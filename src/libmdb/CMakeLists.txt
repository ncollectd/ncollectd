set(LIBMDB_SRC mdb.c mdb.h
               mdb_config.c mdb_config.h
               crc32c.c crc32c.h
               io.c io.h
               datafile.c datafile.h
               manifest.c manifest.h
               catalog.c catalog.h
               wal.c wal.h
               base.c base.h
               fileset.c fileset.h
               flush.c mdb_priv.h
               strpool.c strpool.h
               mdb_htable.c mdb_htable.h
               retention.c retention.h
               merge.c merge.h
               maintain.c
               metric_id.c metric_id.h
               metric_id_cset.c metric_id_cset.h
               index.c index.h
               rindex.c rindex.h
               rindex_global.c rindex_global.h
               family.c family.h
               strlist.c strlist.h
               fam_list.c fam_list.h
               series_list.c series_list.h
               values_list.c values_list.h
               storage.c storage.h
               memory.c memory.h
               codec.c codec.h
               le.h varint.h
               codec_alp.c
               codec_stream.c
               block.c block.h)

# The series that the database returns to a query, the consolidation functions
# and the matchers of the selectors are the ones of the query language: libmdb
# uses libmql, and libmql does not know libmdb (see libmql/source.h).
add_library(libmdb STATIC ${LIBMDB_SRC})
set_target_properties(libmdb PROPERTIES PREFIX "")
set_target_properties(libmdb PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(libmdb libmql libcompress)

# The tool that checks and dumps the files of a database. It is not built with
# the daemon nor installed until the storage in disk is finished: it is
# built with the tests, that use it.
add_executable(mdbtool EXCLUDE_FROM_ALL mdb_tool.c)
target_link_libraries(mdbtool libmdb m)
add_dependencies(build_tests mdbtool)

# The tests, the fuzzers and the benchmarks of the library: every kind in
# its directory, with what builds it and runs it.
add_subdirectory(test)
add_subdirectory(fuzz)
add_subdirectory(bench)
