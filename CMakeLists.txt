# Author: Ioannis Brant-Ioannidis

cmake_minimum_required(VERSION 3.24)

project(fbmq
  VERSION 4.0.0
  DESCRIPTION "Fast bare metal database reader"
  LANGUAGES C CXX)

option(FBMQ_BUILD_TESTS "Build the GoogleTest unit tests" ${PROJECT_IS_TOP_LEVEL})
option(FBMQ_BUILD_BENCH "Build the benchmark harness" ${PROJECT_IS_TOP_LEVEL})
option(FBMQ_BUILD_SHARED "Also build the shared library" ON)
option(FBMQ_LTO "Enable link-time optimisation in release builds" ON)
option(FBMQ_WITH_SQLITE "Build the SQLite driver" ON)
option(FBMQ_WITH_POSTGRES "Build the PostgreSQL driver (libpq)" ON)
option(FBMQ_WITH_SQLSERVER "Build the SQL Server driver (ODBC)" ON)
option(FBMQ_WITH_MYSQL "Build the MySQL/MariaDB driver (MariaDB Connector/C)" ON)
option(FBMQ_WITH_DUCKDB "Build the DuckDB driver" ON)
set(FBMQ_BUILD_FUZZERS OFF)
string(TIMESTAMP FBMQ_BUILD_EPOCH_DEFAULT "%s" UTC)
set(FBMQ_BUILD_EPOCH "${FBMQ_BUILD_EPOCH_DEFAULT}" CACHE STRING
  "UTC build epoch seconds for license clock-skew floor")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

include(cmake/FbmqFlags.cmake)
include(cmake/FbmqHardening.cmake)
include(cmake/Pcre2.cmake)

# ---------------------------------------------------------------------------
# Drivers.
# ---------------------------------------------------------------------------
if(FBMQ_WITH_SQLITE)
  # Homebrew's SQLite is newer than the one macOS ships.
  if(APPLE AND EXISTS /opt/homebrew/opt/sqlite)
    list(PREPEND CMAKE_PREFIX_PATH /opt/homebrew/opt/sqlite)
  endif()
  find_package(SQLite3 REQUIRED)
  # CMake before 4.3 names the target SQLite::SQLite3.
  if(NOT TARGET SQLite3::SQLite3)
    add_library(SQLite3::SQLite3 ALIAS SQLite::SQLite3)
  endif()
  message(STATUS "fbmq: SQLite ${SQLite3_VERSION}")
endif()
if(FBMQ_WITH_POSTGRES)
  # Homebrew keeps libpq out of the default paths.
  if(APPLE)
    foreach(p /opt/homebrew/opt/libpq /usr/local/opt/libpq)
      if(EXISTS ${p})
        list(PREPEND CMAKE_PREFIX_PATH ${p})
      endif()
    endforeach()
  endif()
  find_package(PostgreSQL REQUIRED)
  # libpq 17 delivers rows in chunks (PQsetChunkedRowsMode); older libpq
  # only row by row, which is far slower. libpq 17 talks to every server
  # version, and postgresql.org's packages have it for every platform.
  if(PostgreSQL_VERSION_STRING VERSION_LESS 17)
    message(FATAL_ERROR "fbmq needs libpq 17 or newer, found ${PostgreSQL_VERSION_STRING}. Install a newer libpq or set FBMQ_WITH_POSTGRES=OFF.")
  endif()
  message(STATUS "fbmq: libpq ${PostgreSQL_VERSION_STRING}")
endif()

if(FBMQ_WITH_SQLSERVER)
  if(APPLE)
    foreach(p /opt/homebrew/opt/unixodbc /usr/local/opt/unixodbc)
      if(EXISTS ${p})
        list(PREPEND CMAKE_PREFIX_PATH ${p})
      endif()
    endforeach()
  endif()
  find_package(ODBC REQUIRED)
  # The ODBC driver fbmq loads, unless FBMQ_SQLSERVER_ODBC_DRIVER names
  # another at run time: FreeTDS's library when it is found, else the
  # driver registered as "FreeTDS" in odbcinst.ini.
  find_library(FBMQ_TDSODBC NAMES tdsodbc
    PATHS /opt/homebrew/lib /usr/local/lib /usr/lib/x86_64-linux-gnu/odbc
          /usr/lib/aarch64-linux-gnu/odbc /usr/lib64 /usr/lib)
  if(FBMQ_TDSODBC)
    set(FBMQ_SQLSERVER_ODBC_DRIVER_DEFAULT "${FBMQ_TDSODBC}")
  else()
    set(FBMQ_SQLSERVER_ODBC_DRIVER_DEFAULT "FreeTDS")
  endif()
  message(STATUS "fbmq: ODBC ${ODBC_LIBRARIES}, SQL Server driver ${FBMQ_SQLSERVER_ODBC_DRIVER_DEFAULT}")
endif()
if(FBMQ_WITH_MYSQL)
  if(APPLE)
    foreach(p /opt/homebrew/opt/mariadb-connector-c /usr/local/opt/mariadb-connector-c)
      if(EXISTS ${p})
        list(PREPEND CMAKE_PREFIX_PATH ${p})
      endif()
    endforeach()
  endif()
  find_path(FBMQ_MARIADB_INCLUDE mysql.h PATH_SUFFIXES mariadb)
  find_library(FBMQ_MARIADB_LIB NAMES mariadb PATH_SUFFIXES mariadb)
  if(NOT FBMQ_MARIADB_INCLUDE OR NOT FBMQ_MARIADB_LIB)
    message(FATAL_ERROR "fbmq needs MariaDB Connector/C for the MySQL driver. Install it or set FBMQ_WITH_MYSQL=OFF.")
  endif()
  message(STATUS "fbmq: MariaDB Connector/C ${FBMQ_MARIADB_LIB}")
endif()
if(FBMQ_WITH_DUCKDB)
  if(APPLE)
    foreach(p /opt/homebrew/opt/duckdb /usr/local/opt/duckdb)
      if(EXISTS ${p})
        list(PREPEND CMAKE_PREFIX_PATH ${p})
      endif()
    endforeach()
  endif()
  find_path(FBMQ_DUCKDB_INCLUDE duckdb.h)
  find_library(FBMQ_DUCKDB_LIB NAMES duckdb)
  if(NOT FBMQ_DUCKDB_INCLUDE OR NOT FBMQ_DUCKDB_LIB)
    message(FATAL_ERROR "fbmq needs libduckdb for the DuckDB driver. Install it or set FBMQ_WITH_DUCKDB=OFF.")
  endif()
  message(STATUS "fbmq: DuckDB ${FBMQ_DUCKDB_LIB}")
endif()

# ---------------------------------------------------------------------------
# Library sources.
# ---------------------------------------------------------------------------
set(FBMQ_SOURCES
  src/capi/fbmq_c.cc
  src/core/conn_string.cc
  src/core/names.cc
  src/core/time.cc
  src/engine/filter.cc
  src/engine/filter_compile.cc
  src/engine/regex.cc
  src/engine/session.cc
  src/engine/sql.cc
  src/license/ed25519_verify.cc
  src/license/license.cc
)
if(FBMQ_WITH_SQLITE)
  list(APPEND FBMQ_SOURCES src/drivers/sqlite.cc)
endif()
if(FBMQ_WITH_POSTGRES)
  list(APPEND FBMQ_SOURCES src/drivers/postgres.cc)
endif()
if(FBMQ_WITH_SQLSERVER)
  list(APPEND FBMQ_SOURCES src/drivers/sqlserver.cc)
endif()
if(FBMQ_WITH_MYSQL)
  list(APPEND FBMQ_SOURCES src/drivers/mysql.cc)
endif()
if(FBMQ_WITH_DUCKDB)
  list(APPEND FBMQ_SOURCES src/drivers/duckdb.cc)
endif()

# Compiled once, reused by the static and the shared library.
add_library(fbmq_objects OBJECT ${FBMQ_SOURCES})
target_include_directories(fbmq_objects PRIVATE
  ${PROJECT_SOURCE_DIR}/include
  ${PROJECT_SOURCE_DIR})
target_compile_definitions(fbmq_objects PRIVATE
  FBMQ_BUILDING_LIBRARY
  FBMQ_BUILD_EPOCH=${FBMQ_BUILD_EPOCH})
if(FBMQ_WITH_SQLITE)
  target_compile_definitions(fbmq_objects PRIVATE FBMQ_WITH_SQLITE)
  target_link_libraries(fbmq_objects PRIVATE SQLite3::SQLite3)
endif()
if(FBMQ_WITH_POSTGRES)
  target_compile_definitions(fbmq_objects PRIVATE FBMQ_WITH_POSTGRES)
  target_link_libraries(fbmq_objects PRIVATE PostgreSQL::PostgreSQL)
endif()
if(FBMQ_WITH_SQLSERVER)
  target_compile_definitions(fbmq_objects PRIVATE FBMQ_WITH_SQLSERVER
    "FBMQ_SQLSERVER_ODBC_DRIVER_DEFAULT=\"${FBMQ_SQLSERVER_ODBC_DRIVER_DEFAULT}\"")
  target_link_libraries(fbmq_objects PRIVATE ODBC::ODBC)
endif()
if(FBMQ_WITH_MYSQL)
  target_compile_definitions(fbmq_objects PRIVATE FBMQ_WITH_MYSQL)
  target_include_directories(fbmq_objects SYSTEM PRIVATE ${FBMQ_MARIADB_INCLUDE})
  target_link_libraries(fbmq_objects PRIVATE ${FBMQ_MARIADB_LIB})
endif()
if(FBMQ_WITH_DUCKDB)
  target_compile_definitions(fbmq_objects PRIVATE FBMQ_WITH_DUCKDB)
  target_include_directories(fbmq_objects SYSTEM PRIVATE ${FBMQ_DUCKDB_INCLUDE})
  target_link_libraries(fbmq_objects PRIVATE ${FBMQ_DUCKDB_LIB})
endif()
fbmq_set_library_flags(fbmq_objects)
set_source_files_properties(
  src/license/license.cc
  src/license/ed25519_verify.cc
  PROPERTIES COMPILE_OPTIONS "${FBMQ_OBFUSCATE_FLAGS}")
fbmq_use_pcre2(fbmq_objects PRIVATE)

find_package(Threads REQUIRED)

# Tests and benchmarks also include internal headers from src/.
function(fbmq_add_library name kind)
  add_library(${name} ${kind} $<TARGET_OBJECTS:fbmq_objects>)
  target_include_directories(${name} PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}>
    $<INSTALL_INTERFACE:include>)
  target_link_libraries(${name} PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
  if(FBMQ_WITH_SQLITE)
    target_link_libraries(${name} PUBLIC SQLite3::SQLite3)
  endif()
  if(FBMQ_WITH_POSTGRES)
    target_link_libraries(${name} PUBLIC PostgreSQL::PostgreSQL)
  endif()
  if(FBMQ_WITH_SQLSERVER)
    target_link_libraries(${name} PUBLIC ODBC::ODBC)
  endif()
  if(FBMQ_WITH_MYSQL)
    target_link_libraries(${name} PUBLIC ${FBMQ_MARIADB_LIB})
  endif()
  if(FBMQ_WITH_DUCKDB)
    target_link_libraries(${name} PUBLIC ${FBMQ_DUCKDB_LIB})
  endif()
  if(FBMQ_PCRE2_FOUND)
    target_link_libraries(${name} PUBLIC ${FBMQ_PCRE2_LIBRARY})
  endif()
  fbmq_set_link_flags(${name})
endfunction()

fbmq_add_library(fbmq STATIC)
add_library(fbmq::fbmq ALIAS fbmq)
if(WIN32)
  set_target_properties(fbmq PROPERTIES OUTPUT_NAME fbmq_static)
endif()

if(FBMQ_BUILD_SHARED)
  fbmq_add_library(fbmq_shared SHARED)
  fbmq_hide_pcre2_symbols(fbmq_shared)
  target_compile_definitions(fbmq_shared INTERFACE FBMQ_SHARED)
  set_target_properties(fbmq_shared PROPERTIES
    OUTPUT_NAME fbmq
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR})
  add_library(fbmq::fbmq_shared ALIAS fbmq_shared)
endif()

# ---------------------------------------------------------------------------
# Install layout: include/fbmq/*.h, lib/, bin/.
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
install(DIRECTORY include/fbmq DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(TARGETS fbmq ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
if(FBMQ_BUILD_SHARED)
  install(TARGETS fbmq_shared
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()
install(FILES LICENSE DESTINATION .)

# ---------------------------------------------------------------------------
# Tests and benchmarks.
# ---------------------------------------------------------------------------
if(FBMQ_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
if(FBMQ_BUILD_BENCH)
  add_subdirectory(bench)
endif()
