# Author: Ioannis Brant-Ioannidis

add_executable(fbmq_bench bench_main.cc)
target_link_libraries(fbmq_bench PRIVATE fbmq SQLite3::SQLite3)
if(FBMQ_WITH_POSTGRES)
  target_link_libraries(fbmq_bench PRIVATE PostgreSQL::PostgreSQL)
  target_compile_definitions(fbmq_bench PRIVATE FBMQ_WITH_POSTGRES)
endif()
fbmq_set_ipo(fbmq_bench)
if(NOT MSVC)
  target_compile_options(fbmq_bench PRIVATE
    $<$<CONFIG:Release,RelWithDebInfo>:-O3>)
endif()
