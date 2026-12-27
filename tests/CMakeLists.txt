# Author: Ioannis Brant-Ioannidis

include(FetchContent)
FetchContent_Declare(googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG v1.17.0
  GIT_SHALLOW TRUE
  EXCLUDE_FROM_ALL)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

add_executable(fbmq_tests
  capi_smoke.c
  capi_test.cc
  conn_string_test.cc
  filter_test.cc
  license_test.cc
  read_test.cc
  safety_test.cc
  sql_test.cc
  time_test.cc)
target_link_libraries(fbmq_tests PRIVATE fbmq GTest::gtest_main)
target_compile_definitions(fbmq_tests PRIVATE
  FBMQ_TESTDATA_DIR="${PROJECT_SOURCE_DIR}/testdata")
if(FBMQ_PCRE2_FOUND)
  target_compile_definitions(fbmq_tests PRIVATE FBMQ_WITH_PCRE2)
endif()

# A real license for the tests that need a usable one: FBMQ_LICENSE at
# configure time (CI: a GitHub secret).
set(FBMQ_TEST_LICENSE "$ENV{FBMQ_LICENSE}")
if(NOT FBMQ_TEST_LICENSE)
  message(WARNING "No real fbmq license: set FBMQ_LICENSE before configuring. Tests that need a usable license will fail.")
endif()

# The DuckDB, MySQL/MariaDB and SQL Server drivers, called directly: no
# license needed. Servers come from FBMQ_TEST_MYSQL, FBMQ_TEST_MARIADB and
# FBMQ_TEST_SQLSERVER in the environment (drivers_test.cc).
if(FBMQ_WITH_DUCKDB OR FBMQ_WITH_MYSQL OR FBMQ_WITH_SQLSERVER)
  add_executable(fbmq_driver_tests drivers_test.cc)
  target_link_libraries(fbmq_driver_tests PRIVATE fbmq GTest::gtest_main)
  if(FBMQ_WITH_DUCKDB)
    target_compile_definitions(fbmq_driver_tests PRIVATE FBMQ_WITH_DUCKDB)
    target_include_directories(fbmq_driver_tests SYSTEM PRIVATE ${FBMQ_DUCKDB_INCLUDE})
  endif()
  if(FBMQ_WITH_MYSQL)
    target_compile_definitions(fbmq_driver_tests PRIVATE FBMQ_WITH_MYSQL)
    target_include_directories(fbmq_driver_tests SYSTEM PRIVATE ${FBMQ_MARIADB_INCLUDE})
  endif()
  if(FBMQ_WITH_SQLSERVER)
    target_compile_definitions(fbmq_driver_tests PRIVATE FBMQ_WITH_SQLSERVER
      "FBMQ_SQLSERVER_ODBC_DRIVER_DEFAULT=\"${FBMQ_SQLSERVER_ODBC_DRIVER_DEFAULT}\"")
  endif()
endif()

include(GoogleTest)
if(TARGET fbmq_driver_tests)
  gtest_discover_tests(fbmq_driver_tests DISCOVERY_MODE PRE_TEST)
endif()
gtest_discover_tests(fbmq_tests
  DISCOVERY_MODE PRE_TEST
  PROPERTIES ENVIRONMENT "FBMQ_LICENSE=${FBMQ_TEST_LICENSE}")

# PostgreSQL: the tests need a server. FBMQ_TEST_POSTGRES at configure time
# names one (a libpq connection string, the user able to create schemas);
# else the tests start their own with initdb and pg_ctl, found next to a
# PostgreSQL install.
if(FBMQ_WITH_POSTGRES)
  add_executable(fbmq_pg_tests postgres_test.cc)
  target_link_libraries(fbmq_pg_tests PRIVATE fbmq PostgreSQL::PostgreSQL
                        GTest::gtest_main)
  if(FBMQ_PCRE2_FOUND)
    target_compile_definitions(fbmq_pg_tests PRIVATE FBMQ_WITH_PCRE2)
  endif()

  set(FBMQ_TEST_POSTGRES "$ENV{FBMQ_TEST_POSTGRES}")
  set(pg_fixture "")
  if(NOT FBMQ_TEST_POSTGRES)
    file(GLOB pg_bins LIST_DIRECTORIES true
         /opt/homebrew/opt/postgresql@*/bin /usr/local/opt/postgresql@*/bin
         /usr/lib/postgresql/*/bin)
    list(SORT pg_bins COMPARE NATURAL ORDER DESCENDING)
    # The server program, not only the client tools (libpq has initdb too).
    find_program(FBMQ_PG_SERVER postgres HINTS ${pg_bins})
    if(FBMQ_PG_SERVER)
      get_filename_component(pg_bin "${FBMQ_PG_SERVER}" DIRECTORY)
      set(pg_dir "${CMAKE_CURRENT_BINARY_DIR}/pg")
      set(pg_port 5433)
      foreach(action start stop)
        add_test(NAME postgres_${action}
                 COMMAND ${CMAKE_COMMAND} -DACTION=${action} -DBIN=${pg_bin}
                         -DDIR=${pg_dir} -DPORT=${pg_port}
                         -P ${CMAKE_CURRENT_SOURCE_DIR}/postgres_server.cmake)
      endforeach()
      set_tests_properties(postgres_start PROPERTIES FIXTURES_SETUP postgres)
      set_tests_properties(postgres_stop PROPERTIES FIXTURES_CLEANUP postgres)
      set(pg_fixture FIXTURES_REQUIRED postgres)
      set(FBMQ_TEST_POSTGRES "host=${pg_dir} port=${pg_port} user=fbmq dbname=postgres")
      message(STATUS "fbmq: PostgreSQL tests start a server with ${pg_bin}")
    else()
      message(WARNING "No PostgreSQL server for the tests: install PostgreSQL or set FBMQ_TEST_POSTGRES before configuring. The PostgreSQL tests will fail.")
    endif()
  endif()

  # Two properties, not one list: gtest_discover_tests of older CMake loses
  # the second item of a list.
  gtest_discover_tests(fbmq_pg_tests
    DISCOVERY_MODE PRE_TEST
    PROPERTIES
      ENVIRONMENT "FBMQ_LICENSE=${FBMQ_TEST_LICENSE}"
      ENVIRONMENT_MODIFICATION "FBMQ_TEST_POSTGRES=set:${FBMQ_TEST_POSTGRES}"
      ${pg_fixture})
endif()
