# The fuzzers of the readers of the data files, of the catalog and the
# MANIFEST, and of the WAL (see libtest/fuzz.h). They are run with "make
# fuzz", every one FUZZ_SECONDS, or
#   fuzz_libmdb_datafile -t <seconds>
#   fuzz_libmdb_catalog -t <seconds>
#   fuzz_libmdb_wal -t <seconds>
# and they find more with a build that has the sanitizers. The inputs that
# they keep are in the directories corpus-*, and the next "make fuzz" starts
# with them.
add_fuzzed_library(libmdb_fuzzed ../datafile.c ../block.c ../codec.c ../codec_alp.c ../catalog.c
                                 ../manifest.c ../wal.c)
add_input_fuzzer(fuzz_libmdb_datafile datafile_fuzz.c libmdb_fuzzed
                                      libmdb_iomem libmdb m Threads::Threads)
add_input_fuzzer(fuzz_libmdb_catalog catalog_fuzz.c libmdb_fuzzed
                                     libmdb_iomem libmdb m Threads::Threads)
add_input_fuzzer(fuzz_libmdb_wal wal_fuzz.c libmdb_fuzzed
                                 libmdb_iomem libmdb m Threads::Threads)

# The other fuzzers, the ones that try all the cases of a test, are built
# with their tests: see ../test/CMakeLists.txt.
