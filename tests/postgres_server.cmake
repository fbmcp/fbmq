# Author: Ioannis Brant-Ioannidis

# Starts or stops a throwaway PostgreSQL server for the tests: a new data
# folder, trust login for the user fbmq, no TCP port (only a Unix socket in
# the folder), no fsync.
#
#   cmake -DACTION=start|stop -DBIN=<folder of initdb and pg_ctl>
#         -DDIR=<work folder> -DPORT=<port> -P postgres_server.cmake

set(data "${DIR}/data")
# On macOS the server stops at start-up without a valid locale in LC_ALL.
set(ENV{LC_ALL} C)
if(ACTION STREQUAL "start")
  if(EXISTS "${data}/postmaster.pid")
    execute_process(COMMAND "${BIN}/pg_ctl" -D "${data}" -m immediate -w stop
                    OUTPUT_QUIET ERROR_QUIET)
  endif()
  file(REMOVE_RECURSE "${DIR}")
  file(MAKE_DIRECTORY "${DIR}")
  execute_process(
    COMMAND "${BIN}/initdb" -D "${data}" -U fbmq -A trust -E UTF8
            --locale=C --no-sync
    RESULT_VARIABLE rc OUTPUT_QUIET ERROR_VARIABLE err)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "initdb failed: ${err}")
  endif()
  execute_process(
    COMMAND "${BIN}/pg_ctl" -D "${data}" -l "${DIR}/server.log" -w
            -o "-k '${DIR}' -c listen_addresses='' -p ${PORT} -c fsync=off"
            start
    RESULT_VARIABLE rc OUTPUT_QUIET ERROR_VARIABLE err)
  if(NOT rc EQUAL 0)
    file(READ "${DIR}/server.log" log)
    message(FATAL_ERROR "pg_ctl start failed: ${err}\n${log}")
  endif()
elseif(ACTION STREQUAL "stop")
  execute_process(COMMAND "${BIN}/pg_ctl" -D "${data}" -m fast -w stop
                  OUTPUT_QUIET ERROR_QUIET)
else()
  message(FATAL_ERROR "ACTION must be start or stop")
endif()
