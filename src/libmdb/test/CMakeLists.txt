# The functional tests of libmdb: they are built with "make build_tests" and
# run with ctest.

# The files in memory of the tests, that cut the power and inject errors
# (see io_mem.h): they are not in the library. The fuzzers use them too.
add_library(libmdb_iomem STATIC EXCLUDE_FROM_ALL io_mem.c io_mem.h)
set_target_properties(libmdb_iomem PROPERTIES PREFIX "")
target_link_libraries(libmdb_iomem libmdb Threads::Threads)

add_executable(test_libmdb_io EXCLUDE_FROM_ALL io_test.c)
target_link_libraries(test_libmdb_io libmdb_iomem libmdb libmql libtest libmetric libxson libutils m
                                     Threads::Threads)
add_dependencies(build_tests test_libmdb_io)
add_test(NAME test_libmdb_io COMMAND test_libmdb_io)

add_executable(test_libmdb_manifest EXCLUDE_FROM_ALL manifest_test.c)
target_link_libraries(test_libmdb_manifest libmdb_iomem libmdb libmql libtest libmetric libxson
                                           libutils m Threads::Threads)
add_dependencies(build_tests test_libmdb_manifest)
add_test(NAME test_libmdb_manifest COMMAND test_libmdb_manifest)

add_executable(test_libmdb_catalog EXCLUDE_FROM_ALL catalog_test.c)
target_link_libraries(test_libmdb_catalog libmdb_iomem libmdb libmql libtest libmetric libxson
                                          libutils m Threads::Threads)
add_dependencies(build_tests test_libmdb_catalog)
add_test(NAME test_libmdb_catalog COMMAND test_libmdb_catalog)

add_executable(test_libmdb_wal EXCLUDE_FROM_ALL wal_test.c)
target_link_libraries(test_libmdb_wal libmdb_iomem libmdb libmql libtest libmetric libxson
                                      libutils m Threads::Threads)
add_dependencies(build_tests test_libmdb_wal)
add_test(NAME test_libmdb_wal COMMAND test_libmdb_wal)

add_executable(test_libmdb_base EXCLUDE_FROM_ALL base_test.c)
target_link_libraries(test_libmdb_base libmdb_iomem libmdb libmql libtest libmetric libxson
                                       libutils m Threads::Threads)
add_dependencies(build_tests test_libmdb_base)
add_test(NAME test_libmdb_base COMMAND test_libmdb_base)

add_executable(test_libmdb_datafile EXCLUDE_FROM_ALL datafile_test.c)
target_link_libraries(test_libmdb_datafile libmdb_iomem libmdb libmql libtest libmetric libxson
                                           libutils m Threads::Threads)
add_dependencies(build_tests test_libmdb_datafile)
add_test(NAME test_libmdb_datafile COMMAND test_libmdb_datafile)

# The test of mdbtool, that is built with the library: with the files that
# these tests write.
add_test(NAME test_libmdb_tool
         COMMAND ${CMAKE_COMMAND} -DTOOL=$<TARGET_FILE:mdbtool>
                                  -DTEST=$<TARGET_FILE:test_libmdb_datafile>
                                  -DBASE_TEST=$<TARGET_FILE:test_libmdb_base>
                                  -DWAL_TEST=$<TARGET_FILE:test_libmdb_wal>
                                  -DDIR=${CMAKE_CURRENT_BINARY_DIR}
                                  -DEXPECT=${CMAKE_CURRENT_SOURCE_DIR}/mdb_tool_test.txt
                                  -P ${CMAKE_CURRENT_SOURCE_DIR}/mdb_tool_test.cmake)

add_executable(test_libmdb_crc32c EXCLUDE_FROM_ALL crc32c_test.c)
target_link_libraries(test_libmdb_crc32c libmdb libmql libtest libmetric libxson libutils m)
add_dependencies(build_tests test_libmdb_crc32c)
add_test(NAME test_libmdb_crc32c COMMAND test_libmdb_crc32c)

add_executable(test_libmdb_metric_id EXCLUDE_FROM_ALL metric_id_test.c)
target_link_libraries(test_libmdb_metric_id libmdb libmql libtest libmetric libxson libutils m)
add_dependencies(build_tests test_libmdb_metric_id)
add_test(NAME test_libmdb_metric_id COMMAND test_libmdb_metric_id)

add_executable(test_libmdb_metric_id_cset EXCLUDE_FROM_ALL metric_id_cset_test.c)
target_link_libraries(test_libmdb_metric_id_cset libmdb libmql libtest libmetric libxson libutils m)
add_dependencies(build_tests test_libmdb_metric_id_cset)
add_test(NAME test_libmdb_metric_id_cset COMMAND test_libmdb_metric_id_cset)

add_executable(test_libmdb_index EXCLUDE_FROM_ALL index_test.c)
target_link_libraries(test_libmdb_index libmdb libmql libtest libmetric libxson libutils m)
add_dependencies(build_tests test_libmdb_index)
add_test(NAME test_libmdb_index COMMAND test_libmdb_index)

# The two reverse indexes: the test is the same one, built for every one
foreach(kind rindex rindex_global)
    add_executable(test_libmdb_${kind} EXCLUDE_FROM_ALL ${kind}_test.c)
    target_link_libraries(test_libmdb_${kind} libmdb libmql libtest libmetric libxson libutils m)
    add_dependencies(build_tests test_libmdb_${kind})
    add_test(NAME test_libmdb_${kind} COMMAND test_libmdb_${kind})
endforeach()

add_executable(test_libmdb_maintain EXCLUDE_FROM_ALL maintain_test.c)
target_link_libraries(test_libmdb_maintain libmdb_iomem libmdb libmql libtest libmetric libxson
                                           libutils m Threads::Threads)
add_dependencies(build_tests test_libmdb_maintain)
add_test(NAME test_libmdb_maintain COMMAND test_libmdb_maintain)

add_executable(test_libmdb_state_set EXCLUDE_FROM_ALL state_set_test.c)
target_link_libraries(test_libmdb_state_set libmdb_iomem libmdb libmql libtest libmetric libxson
                                            libutils m Threads::Threads)
add_dependencies(build_tests test_libmdb_state_set)
add_test(NAME test_libmdb_state_set COMMAND test_libmdb_state_set)

add_executable(test_libmdb_merge EXCLUDE_FROM_ALL merge_test.c)
target_link_libraries(test_libmdb_merge libmdb_iomem libmdb libmql libtest libmetric libxson
                                        libutils m Threads::Threads)
add_dependencies(build_tests test_libmdb_merge)
add_test(NAME test_libmdb_merge COMMAND test_libmdb_merge)

add_executable(test_libmdb_retention EXCLUDE_FROM_ALL retention_test.c)
target_link_libraries(test_libmdb_retention libmdb libmql libtest libmetric libxson libutils m)
add_dependencies(build_tests test_libmdb_retention)
add_test(NAME test_libmdb_retention COMMAND test_libmdb_retention)

add_executable(test_libmdb_mdb_htable EXCLUDE_FROM_ALL mdb_htable_test.c)
target_link_libraries(test_libmdb_mdb_htable libmdb libmql libtest libmetric libxson libutils m)
add_dependencies(build_tests test_libmdb_mdb_htable)
add_test(NAME test_libmdb_mdb_htable COMMAND test_libmdb_mdb_htable)

add_executable(test_libmdb_strpool EXCLUDE_FROM_ALL strpool_test.c)
target_link_libraries(test_libmdb_strpool libmdb libmql libtest libmetric libxson libutils m
                                          Threads::Threads)
add_dependencies(build_tests test_libmdb_strpool)
add_test(NAME test_libmdb_strpool COMMAND test_libmdb_strpool)

# the test of the options reads them from a configuration: it uses libconfig
add_executable(test_libmdb_mdb EXCLUDE_FROM_ALL mdb_test.c)
target_link_libraries(test_libmdb_mdb libmdb_iomem libmdb libmql libtest libconfig libmetric
                                      libxson libutils m Threads::Threads)
add_dependencies(build_tests test_libmdb_mdb)
add_test(NAME test_libmdb_mdb COMMAND test_libmdb_mdb)

add_executable(test_libmdb_storage EXCLUDE_FROM_ALL storage_test.c)
# libtest uses libmetric and libutils: with static libraries they must be after it
target_link_libraries(test_libmdb_storage libmdb libmql libtest libmetric libxson libutils m)
add_dependencies(build_tests test_libmdb_storage)
add_test(NAME test_libmdb_storage COMMAND test_libmdb_storage)

add_executable(test_libmdb_codec EXCLUDE_FROM_ALL codec_test.c)
target_link_libraries(test_libmdb_codec libmdb libmql libtest libmetric libxson libutils m)
add_dependencies(build_tests test_libmdb_codec)
add_test(NAME test_libmdb_codec COMMAND test_libmdb_codec)

add_executable(test_libmdb_block EXCLUDE_FROM_ALL block_test.c)
target_link_libraries(test_libmdb_block libmdb libmql libtest libmetric libxson libutils m)
add_dependencies(build_tests test_libmdb_block)
add_test(NAME test_libmdb_block COMMAND test_libmdb_block)

add_executable(test_libmdb_memory EXCLUDE_FROM_ALL memory_test.c)
target_link_libraries(test_libmdb_memory libmdb libmql libtest libmetric libxson libutils m)
add_dependencies(build_tests test_libmdb_memory)
add_test(NAME test_libmdb_memory COMMAND test_libmdb_memory)

# The fuzzers that try all the cases of something: every bit of a file
# changed, the power cut after every operation of the files, every one of
# those operations failing, and many selectors and removals in the index.
# They are these functional tests, built again with TEST_SWEEP to try all
# the cases and not only some of them (see sweep.h): they take minutes, and
# the tests do not. They are run with "make fuzz".
foreach(sweep codec memory datafile catalog wal base merge maintain metric_id_cset
              mdb_htable rindex rindex_global mdb state_set)
    add_executable(fuzz_libmdb_${sweep}_sweep EXCLUDE_FROM_ALL ${sweep}_test.c)
    target_compile_definitions(fuzz_libmdb_${sweep}_sweep PRIVATE TEST_SWEEP=1)
    target_link_libraries(fuzz_libmdb_${sweep}_sweep libmdb_iomem libmdb libmql libtest
                                                     libconfig libmetric libxson libutils m
                                                     Threads::Threads)
    add_fuzzer(fuzz_libmdb_${sweep}_sweep)
endforeach()
