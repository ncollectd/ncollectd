# The fuzzers of the readers of the data files, of the catalog and the
# MANIFEST, and of the WAL (see fuzz.h). The readers are built again for
# them: without looking at the CRC and, if the compiler can, saying what
# they run. They are run with "make fuzz", every one FUZZ_SECONDS, or
#   fuzz_libmdb_datafile -t <seconds>
#   fuzz_libmdb_catalog -t <seconds>
#   fuzz_libmdb_wal -t <seconds>
# and they find more with a build that has the sanitizers.
cmake_push_check_state(RESET)
set(CMAKE_REQUIRED_FLAGS "-fsanitize-coverage=trace-pc")
check_c_source_compiles("
void __sanitizer_cov_trace_pc(void);
void __sanitizer_cov_trace_pc(void) {}
int main(void) { return 0; }" HAVE_SANITIZE_COVERAGE)
cmake_pop_check_state()
add_library(libmdb_fuzzed OBJECT EXCLUDE_FROM_ALL ../datafile.c ../block.c ../codec.c
                                                  ../codec_alp.c ../catalog.c ../manifest.c
                                                  ../wal.c)
target_compile_definitions(libmdb_fuzzed PRIVATE FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
if(HAVE_SANITIZE_COVERAGE)
    target_compile_options(libmdb_fuzzed PRIVATE -fsanitize-coverage=trace-pc)
endif()
add_executable(fuzz_libmdb_datafile EXCLUDE_FROM_ALL datafile_fuzz.c
                                                     $<TARGET_OBJECTS:libmdb_fuzzed>)
target_compile_definitions(fuzz_libmdb_datafile PRIVATE DATAFILE_FUZZ_MAIN)
# With LTO the code is generated when the program is linked, without what
# says what is run
add_executable(fuzz_libmdb_catalog EXCLUDE_FROM_ALL catalog_fuzz.c
                                                    $<TARGET_OBJECTS:libmdb_fuzzed>)
target_compile_definitions(fuzz_libmdb_catalog PRIVATE CATALOG_FUZZ_MAIN)
add_executable(fuzz_libmdb_wal EXCLUDE_FROM_ALL wal_fuzz.c $<TARGET_OBJECTS:libmdb_fuzzed>)
target_compile_definitions(fuzz_libmdb_wal PRIVATE WAL_FUZZ_MAIN)
set_target_properties(libmdb_fuzzed fuzz_libmdb_datafile fuzz_libmdb_catalog fuzz_libmdb_wal
                      PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)
target_link_libraries(fuzz_libmdb_datafile libmdb_iomem libmdb m Threads::Threads)
add_fuzzer(fuzz_libmdb_datafile -t ${FUZZ_SECONDS}
                                -o ${CMAKE_CURRENT_BINARY_DIR}/crash-datafile.bin)
target_link_libraries(fuzz_libmdb_catalog libmdb_iomem libmdb m Threads::Threads)
add_fuzzer(fuzz_libmdb_catalog -t ${FUZZ_SECONDS}
                               -o ${CMAKE_CURRENT_BINARY_DIR}/crash-catalog.bin)
target_link_libraries(fuzz_libmdb_wal libmdb_iomem libmdb m Threads::Threads)
add_fuzzer(fuzz_libmdb_wal -t ${FUZZ_SECONDS} -o ${CMAKE_CURRENT_BINARY_DIR}/crash-wal.bin)

# The other fuzzers, the ones that try all the cases of a test, are built
# with their tests: see ../test/CMakeLists.txt.
