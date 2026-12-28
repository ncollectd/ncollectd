# The benchmarks of libmdb: they are built with "make build_benchmarks" and
# run with "make bench". The ones that read the metrics of a host need
# -DBENCH_DUMP=<file>.

# Benchmark of the compression of the blocks with a dump of real metrics:
#   zstd -dc host.om.zst | bench_libmdb_codec
add_executable(bench_libmdb_codec EXCLUDE_FROM_ALL codec_bench.c)
target_link_libraries(bench_libmdb_codec libmdb libmql libmetric libxson libutils m)
add_benchmark_dump(bench_libmdb_codec 3000000)

# Benchmark of the insertion by list, by ID and by name, with one and with
# two threads, and of what the locks of the series cost:
#   bench_libmdb_insert [series [points-per-list [rounds [directory]]]]
add_executable(bench_libmdb_insert EXCLUDE_FROM_ALL insert_bench.c)
target_link_libraries(bench_libmdb_insert libmdb libmql libtest libmetric libxson libutils m
                                          Threads::Threads)
add_benchmark(bench_libmdb_insert)
# the same with the storage in disk
add_custom_target(run_bench_libmdb_insert_disk
                  COMMAND bench_libmdb_insert 100000 45 64 ${CMAKE_CURRENT_BINARY_DIR}
                  USES_TERMINAL VERBATIM COMMENT "Benchmark bench_libmdb_insert, in disk")
ncollectd_add_run(bench bench_libmdb_insert_disk)

# Benchmark of the two reverse indexes with many series, without their
# points: their memory, and the time of the selectors and of the removals.
# With 15000 hosts and 1000 metrics they are 15 millions of series, and 6 GiB
# of memory:
#   bench_libmdb_rindex [hosts [metrics [metric|global]]]
add_executable(bench_libmdb_rindex EXCLUDE_FROM_ALL rindex_bench.c)
target_link_libraries(bench_libmdb_rindex libmdb libmql libtest libmetric libxson libutils m)
add_benchmark(bench_libmdb_rindex 15000 100)

# Benchmark of the two reverse indexes in a database, with the same series:
# what every one has, and the time to register the series, of some selectors
# and of the lists of names:
#   bench_libmdb_index [hosts [metrics]]
add_executable(bench_libmdb_index EXCLUDE_FROM_ALL index_bench.c)
target_link_libraries(bench_libmdb_index libmdb libmql libtest libmetric libxson libutils m)
add_benchmark(bench_libmdb_index)

# Benchmark of the data files with many series: what the directory and the
# present series need, and the time to write, to open and to find a series:
#   bench_libmdb_datafile [series [points [hosts [path]]]]
add_executable(bench_libmdb_datafile EXCLUDE_FROM_ALL datafile_bench.c)
target_link_libraries(bench_libmdb_datafile libmdb m)
add_benchmark(bench_libmdb_datafile 1000000 120 1000 ${CMAKE_CURRENT_BINARY_DIR})

# Benchmark of the catalog of a database in disk: what registering the
# series costs with it, its size and the time to open the database:
#   bench_libmdb_catalog [series [hosts [path]]]
add_executable(bench_libmdb_catalog EXCLUDE_FROM_ALL catalog_bench.c)
target_link_libraries(bench_libmdb_catalog libmdb libmql libtest libmetric libxson libutils m
                                           Threads::Threads)
add_benchmark(bench_libmdb_catalog 1000000 1000 ${CMAKE_CURRENT_BINARY_DIR})

# Benchmark of a database in disk: the insertion with the WAL, the flush of
# the memory to a data file, some queries that read the files, and the time
# to open the database:
#   bench_libmdb_flush [series [hosts [points [flushes [directory]]]]]
add_executable(bench_libmdb_flush EXCLUDE_FROM_ALL flush_bench.c)
target_link_libraries(bench_libmdb_flush libmdb libmql libtest libmetric libxson libutils m
                                         Threads::Threads)
add_benchmark(bench_libmdb_flush 300000 300 120 3 ${CMAKE_CURRENT_BINARY_DIR})

# Benchmark of the state sets with the metrics of a host: every state as a
# series, as they were stored before, and every set as a series:
#   zstd -dc host.om.zst | head -n 3000000 | bench_libmdb_state_set [directory]
add_executable(bench_libmdb_state_set EXCLUDE_FROM_ALL state_set_bench.c)
target_link_libraries(bench_libmdb_state_set libmdb libmql libtest libmetric libxson libutils m
                                             Threads::Threads)
add_benchmark_dump(bench_libmdb_state_set 3000000 ${CMAKE_CURRENT_BINARY_DIR})

# Benchmark of the WAL with the metrics of a host: the bytes of every point
# and what it costs to write it and to read it, in every kind of record:
#   zstd -dc host.om.zst | head -n 3000000 | bench_libmdb_wal [-f] [-x PREFIX] [directory]
add_executable(bench_libmdb_wal EXCLUDE_FROM_ALL wal_bench.c)
target_link_libraries(bench_libmdb_wal libmdb m)
add_benchmark_dump(bench_libmdb_wal 3000000 ${CMAKE_CURRENT_BINARY_DIR})
