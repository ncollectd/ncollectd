# Test of mdbtool with the data file of reference, that the test of the data
# files writes, and with a database that the test of the databases writes:
#   cmake -DTOOL=<mdbtool> -DTEST=<test_libmdb_datafile> -DBASE_TEST=<test_libmdb_base>
#         -DWAL_TEST=<test_libmdb_wal> -DDIR=<directory> -DEXPECT=<mdb_tool_test.txt>
#         -P mdb_tool_test.cmake

set(FILE "${DIR}/mdb_tool_test.dat")
set(DAMAGED "${DIR}/mdb_tool_test_damaged.dat")

function(run)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
    set(status "${status}" PARENT_SCOPE)
    set(out "${out}" PARENT_SCOPE)
    set(err "${err}" PARENT_SCOPE)
endfunction()

run(${TEST} --reference ${FILE})
if(NOT status EQUAL 0)
    message(FATAL_ERROR "the file of reference is not written: ${status}")
endif()

# A file that is right
run(${TOOL} check ${FILE})
if(NOT status EQUAL 0 OR NOT out MATCHES "mdb_tool_test.dat: ok\n$")
    message(FATAL_ERROR "check of the file of reference: ${status}\n${out}${err}")
endif()

# All that it has: the first line is the path of the file
run(${TOOL} dump -s -b -p -e ${FILE})
string(REGEX REPLACE "^file: [^\n]*\n" "" out "${out}")
file(READ ${EXPECT} expect)
if(NOT status EQUAL 0 OR NOT out STREQUAL expect)
    message(FATAL_ERROR "dump of the file of reference: ${status}\n${out}${err}")
endif()

# One of its series, and one that it does not have
run(${TOOL} dump -k 1:300 ${FILE})
if(NOT status EQUAL 0 OR NOT out MATCHES "\nstrip 1:300 interval 60000 offset 4140 size 22 blocks 1 points 1 [^\n]*\n$")
    message(FATAL_ERROR "dump of a series: ${status}\n${out}${err}")
endif()

run(${TOOL} dump -k 1:301 ${FILE})
if(NOT status EQUAL 1 OR NOT err MATCHES "does not have the series 1:301")
    message(FATAL_ERROR "dump of a series that is not in the file: ${status}\n${out}${err}")
endif()

# A file with a bit changed, and one that does not exist
run(${TEST} --damaged ${DAMAGED})
if(NOT status EQUAL 0)
    message(FATAL_ERROR "the damaged file is not written: ${status}")
endif()

run(${TOOL} check ${FILE} ${DAMAGED})
if(NOT status EQUAL 1 OR NOT out MATCHES "mdb_tool_test.dat: ok\n.*the strip of 1:7 at 4096 with 44 bytes is damaged\n.*mdb_tool_test_damaged.dat: the file is damaged\n$")
    message(FATAL_ERROR "check of a damaged file: ${status}\n${out}${err}")
endif()

run(${TOOL} check ${DIR}/mdb_tool_test_none.dat)
if(NOT status EQUAL 1 OR NOT out MATCHES "cannot be opened")
    message(FATAL_ERROR "check of a file that does not exist: ${status}\n${out}${err}")
endif()

run(${TOOL} dump ${DAMAGED})
if(NOT status EQUAL 0)
    message(FATAL_ERROR "dump of the footer of a damaged file: ${status}\n${out}${err}")
endif()

run(${TOOL} dump -p ${DAMAGED})
if(NOT status EQUAL 1 OR NOT err MATCHES "the strip of 1:7 at 4096 cannot be read: it is damaged")
    message(FATAL_ERROR "dump of the points of a damaged file: ${status}\n${out}${err}")
endif()

# A segment of the WAL: the one of reference, that has all the records
if(WAL_TEST)
    set(WAL "${DIR}/mdb_tool_test.wal")

    run(${WAL_TEST} --reference ${WAL})
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "the segment of reference is not written: ${status}")
    endif()

    run(${TOOL} check ${WAL})
    if(NOT status EQUAL 0 OR NOT out MATCHES "mdb_tool_test.wal: ok, segment 00000088, 7 records, 6 points, closed\n$")
        message(FATAL_ERROR "check of the segment of reference: ${status}\n${out}${err}")
    endif()

    run(${TOOL} dump ${WAL})
    string(REGEX REPLACE "^file: [^\n]*\n" "" out "${out}")
    set(expect "size: 284 bytes
uuid: 6f1c2a90-5b7e-4d11-9a3c-0e8d4f2b7a15
segment: 00000088
records: 7
points: 6
close: yes
series 300 metric 1 system_load_1m created 2026-12-23T04:26:40.123Z hostname=\"srv00001\"
family system_load_1m type 1 unit \"\" help \"Load.\"
point 300 1798000000000 2026-12-23T04:26:40.000Z gauge-int64 interval 10000 5
point 301 1798000000000 2026-12-23T04:26:40.000Z gauge-int64 interval 10000 7
point 300 1798000010000 2026-12-23T04:26:50.000Z counter-uint64 interval 10000 1000
point 301 1798000010000 2026-12-23T04:26:50.000Z counter-uint64 interval 10000 2000
point 300 1798000020000 2026-12-23T04:27:00.000Z counter-uint64 interval 10000 1010
point 301 1798000020000 2026-12-23T04:27:00.000Z counter-uint64 interval 10000 2010
removal 301 2026-12-23T04:27:10.000Z
")
    if(NOT status EQUAL 0 OR NOT out STREQUAL expect)
        message(FATAL_ERROR "dump of the segment of reference: ${status}\n${out}${err}")
    endif()

    # The states of a state set: every one with its bit
    run(${WAL_TEST} --states ${WAL})
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "the segment of the states is not written: ${status}")
    endif()

    run(${TOOL} dump ${WAL})
    string(REGEX REPLACE "^file: [^\n]*\n" "" out "${out}")
    set(expect "size: 165 bytes
uuid: 6f1c2a90-5b7e-4d11-9a3c-0e8d4f2b7a15
segment: 00000089
records: 3
points: 0
close: yes
series 300 metric 1 unit_state created 2026-12-23T04:26:40.123Z unit=\"sshd\"
states 300 since always 0=\"active\" 1=\"failed\"
states 300 since 2026-12-23T04:27:40.000Z 2=\"masked\"
")
    if(NOT status EQUAL 0 OR NOT out STREQUAL expect)
        message(FATAL_ERROR "dump of the segment of the states: ${status}\n${out}${err}")
    endif()
endif()

# A database: its MANIFEST, its catalog and its WAL
if(BASE_TEST)
    set(BASE "${DIR}/mdb_tool_test_db")
    file(REMOVE_RECURSE ${BASE})

    run(${BASE_TEST} --base ${BASE})
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "the database is not written: ${status}")
    endif()

    run(${TOOL} check ${BASE})
    if(NOT status EQUAL 0 OR NOT out MATCHES "database 6f1c2a90-5b7e-4d11-9a3c-0e8d4f2b7a15, catalog 00000001, WAL from the segment 00000001, 0 data files\n.*00000001-0.cat: ok, 8 records in 1 blocks\n.*00000001-1.cat: ok, 8 records in 1 blocks\n.*00000001.wal: ok, segment 00000001, 2 records, 2 points, without close\n.*mdb_tool_test_db: ok\n$")
        message(FATAL_ERROR "check of a database: ${status}\n${out}${err}")
    endif()

    run(${TOOL} check ${BASE}/MANIFEST ${BASE}/catalog/00000001-1.cat)
    if(NOT status EQUAL 0 OR NOT out MATCHES "MANIFEST: ok, 0 data files\n.*00000001-1.cat: ok, 8 records in 1 blocks\n$")
        message(FATAL_ERROR "check of a MANIFEST and of a catalog: ${status}\n${out}${err}")
    endif()

    run(${TOOL} dump ${BASE}/MANIFEST)
    if(NOT status EQUAL 0 OR NOT out MATCHES "\nuuid: 6f1c2a90-5b7e-4d11-9a3c-0e8d4f2b7a15\ncreated: 2026-12-23T04:26:40.000Z\npartition: 86400000 ms\nnext sequence: 00000001\nreserve of IDs: 65537\nfirst segment of the WAL: 00000001\ncatalog: 00000001, [0-9]+ bytes synchronized\ndata files: 0\n$")
        message(FATAL_ERROR "dump of a MANIFEST: ${status}\n${out}${err}")
    endif()

    run(${TOOL} dump ${BASE}/catalog/00000001-0.cat)
    if(NOT status EQUAL 0 OR NOT out MATCHES "\nnumber: 00000001\nblocks: 1\nrecords: 8\nmetric 1 metric\nseries 1 metric 1 created 2026-12-23T04:26:40.001Z series=\"1\"\n.*\nremoval 2\nfamily metric type 1 unit \"bytes\" help \"A metric.\"\n$")
        message(FATAL_ERROR "dump of a catalog: ${status}\n${out}${err}")
    endif()

    run(${TOOL} dump ${BASE}/wal/00000001.wal)
    if(NOT status EQUAL 0 OR NOT out MATCHES "\nuuid: 6f1c2a90-5b7e-4d11-9a3c-0e8d4f2b7a15\nsegment: 00000001\nrecords: 2\npoints: 2\nclose: no\nseries 1 metric 1 metric created 2026-12-23T04:26:40.001Z series=\"1\"\npoint 1 1798000001000 2026-12-23T04:26:41.000Z counter-uint64 interval 10000 7\npoint 3 1798000001000 2026-12-23T04:26:41.000Z counter-uint64 interval 10000 9\n$")
        message(FATAL_ERROR "dump of a segment of the WAL: ${status}\n${out}${err}")
    endif()

    # A copy of the catalog with a byte changed, a record of the WAL with
    # another, a segment of another database, no segment and no MANIFEST
    run(${BASE_TEST} --damage ${BASE}/catalog/00000001-1.cat 60)
    run(${TOOL} check ${BASE})
    if(NOT status EQUAL 1 OR NOT out MATCHES "00000001-0.cat: ok, 8 records in 1 blocks\n.*00000001-1.cat: the catalog is damaged\n.*00000001.wal: ok, segment 00000001, 2 records, 2 points, without close\n.*mdb_tool_test_db: the database has damage\n$")
        message(FATAL_ERROR "check of a database with damage: ${status}\n${out}${err}")
    endif()

    run(${BASE_TEST} --damage ${BASE}/wal/00000001.wal 100)
    run(${TOOL} check ${BASE})
    if(NOT status EQUAL 1 OR NOT out MATCHES "00000001.wal: the [0-9]+ bytes after [0-9]+ are not a record\n.*00000001.wal: the segment is damaged, or the power was cut while it was written\n.*mdb_tool_test_db: the database has damage\n$")
        message(FATAL_ERROR "check of a database with damage in its WAL: ${status}\n${out}${err}")
    endif()

    run(${TOOL} dump ${BASE}/wal/00000001.wal)
    if(NOT status EQUAL 0 OR NOT out MATCHES "\nrecords: 1\npoints: 0\nclose: no\ndamaged: the [0-9]+ bytes after [0-9]+ are not a record\nseries 1 metric 1 metric created [^\n]*\n$")
        message(FATAL_ERROR "dump of a segment of the WAL with damage: ${status}\n${out}${err}")
    endif()

    if(WAL_TEST)
        run(${CMAKE_COMMAND} -E copy ${DIR}/mdb_tool_test.wal ${BASE}/wal/00000001.wal)
        run(${TOOL} check ${BASE})
        if(NOT status EQUAL 1 OR NOT out MATCHES "00000001.wal: the segment of the WAL cannot be read: it is not the one of the MANIFEST\n.*mdb_tool_test_db: the database has damage\n$")
            message(FATAL_ERROR "check of a database with the WAL of another: ${status}\n${out}${err}")
        endif()
    endif()

    file(REMOVE ${BASE}/wal/00000001.wal)
    run(${TOOL} check ${BASE})
    if(NOT status EQUAL 1 OR NOT out MATCHES "the segment 00000001 of the WAL, the one of the MANIFEST, is not there\n.*mdb_tool_test_db: the database has damage\n$")
        message(FATAL_ERROR "check of a database without its WAL: ${status}\n${out}${err}")
    endif()

    run(${BASE_TEST} --damage ${BASE}/MANIFEST 10)
    run(${TOOL} check ${BASE})
    if(NOT status EQUAL 1 OR NOT out MATCHES "the MANIFEST cannot be read: it is damaged\n$")
        message(FATAL_ERROR "check of a database without MANIFEST: ${status}\n${out}${err}")
    endif()

    file(REMOVE_RECURSE ${BASE})
endif()

run(${TOOL})
if(NOT status EQUAL 2 OR NOT err MATCHES "^Usage: ")
    message(FATAL_ERROR "without arguments: ${status}\n${out}${err}")
endif()

file(REMOVE ${FILE} ${DAMAGED})
