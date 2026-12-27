# Author: Ioannis Brant-Ioannidis

add_executable(fbmq_bench bench_main.cc)
target_link_libraries(fbmq_bench PRIVATE fbmq SQLite3::SQLite3)
if(FBMQ_WITH_POSTGRES)
  target_link_libraries(fbmq_bench PRIVATE PostgreSQL::PostgreSQL)
  target_compile_definitions(fbmq_bench PRIVATE FBMQ_WITH_POSTGRES)
endif()
if(FBMQ_WITH_DUCKDB)
  target_compile_definitions(fbmq_bench PRIVATE FBMQ_WITH_DUCKDB)
  target_include_directories(fbmq_bench SYSTEM PRIVATE ${FBMQ_DUCKDB_INCLUDE})
endif()
if(FBMQ_WITH_MYSQL)
  target_compile_definitions(fbmq_bench PRIVATE FBMQ_WITH_MYSQL)
  target_include_directories(fbmq_bench SYSTEM PRIVATE ${FBMQ_MARIADB_INCLUDE})
endif()
if(FBMQ_WITH_SQLSERVER)
  target_compile_definitions(fbmq_bench PRIVATE FBMQ_WITH_SQLSERVER
    "FBMQ_SQLSERVER_ODBC_DRIVER_DEFAULT=\"${FBMQ_SQLSERVER_ODBC_DRIVER_DEFAULT}\"")
endif()
fbmq_set_ipo(fbmq_bench)
target_compile_options(fbmq_bench PRIVATE
  $<$<CONFIG:Release,RelWithDebInfo>:-O3>)
