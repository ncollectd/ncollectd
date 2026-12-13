set(LIBMDB_SRC mdb.c mdb.h
               crc32c.c crc32c.h
               strpool.c strpool.h
               metric_id.c metric_id.h
               index.c index.h
               rindex.c rindex.h
               family.c family.h
               strlist.c strlist.h
               fam_list.c fam_list.h
               series_list.c series_list.h
               values_list.c values_list.h
               storage.c storage.h
               inmemory.c inmemory.h
               codec.c codec.h
               codec_alp.c
               codec_stream.c
               block.c block.h
               roaring.c roaring.h)

# The series that the database returns to a query, the consolidation functions
# and the matchers of the selectors are the ones of the query language: libmdb
# uses libmql, and libmql does not know libmdb (see libmql/source.h).
add_library(libmdb STATIC ${LIBMDB_SRC})
set_target_properties(libmdb PROPERTIES PREFIX "")
set_target_properties(libmdb PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(libmdb libmql)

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

add_executable(test_libmdb_inmemory EXCLUDE_FROM_ALL inmemory_test.c)
target_link_libraries(test_libmdb_inmemory libmdb libmql libtest libmetric libxson libutils m)
add_dependencies(build_tests test_libmdb_inmemory)
add_test(NAME test_libmdb_inmemory COMMAND test_libmdb_inmemory)

# Benchmark of the compression of the blocks with a dump of real metrics:
#   zstd -dc host.om.zst | bench_libmdb_codec
add_executable(bench_libmdb_codec EXCLUDE_FROM_ALL codec_bench.c)
target_link_libraries(bench_libmdb_codec libmdb libmql libmetric libxson libutils m)
