// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Benchmark of the catalog of a database in disk: what registering the
 * series costs with it, what it needs per series, and the time to open the
 * database with them.
 *
 *   bench_libmdb_catalog [series [hosts [path]]]
 *
 * The series are the ones of these hosts, that have the same metrics: every
 * one has the labels hostname, instance and job, and one of every four a
 * device. The database is created in the directory bench_db of path ("." by
 * default) and it is removed at the end.
 */

#include "ncollectd.h"
#include "libmdb/catalog.h"
#include "libmdb/io.h"
#include "libmdb/mdb.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);

    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void fail(const char *what)
{
    fprintf(stderr, "%s failed\n", what);
    exit(1);
}

static mdb_t *database(const char *path, mdb_index_type_t index)
{
    mdb_t *mdb = mdb_alloc();
    char *copy = path != NULL ? strdup(path) : NULL;
    mdb_config_t config = {.storage = path != NULL ? MDB_STORAGE_DISK : MDB_STORAGE_MEMORY,
                           .path = copy, .index = index};

    if ((mdb == NULL) || (mdb_config(mdb, &config) != 0) || (mdb_init(mdb) != 0))
        fail("mdb_init");
    free(copy);

    return mdb;
}

/* Register all the series: every host registers its metrics, one host after
 * another. Returns the seconds. */
static double register_series(mdb_t *mdb, uint64_t hosts, uint64_t metrics)
{
    double start = now();

    for (uint64_t host = 0; host < hosts; host++) {
        char hostname[64];
        char instance[64];
        snprintf(hostname, sizeof(hostname), "srv%05" PRIu64 ".dc%" PRIu64 ".example.com", host,
                 host % 7);
        snprintf(instance, sizeof(instance), "10.%" PRIu64 ".%" PRIu64 ".%" PRIu64 ":9100",
                 host / 65536, (host / 256) % 256, host % 256);

        for (uint64_t metric = 0; metric < metrics; metric++) {
            char name[64];
            char device[32];
            label_pair_t pairs[4];
            size_t num = 0;

            snprintf(name, sizeof(name), "system_metric_%04" PRIu64 "_total", metric / 4);

            /* sorted by name */
            if ((metric % 4) != 0) {
                snprintf(device, sizeof(device), "dev%" PRIu64, metric % 4);
                pairs[num++] = (label_pair_t){.name = (char *)(uintptr_t)"device", .value = device};
            }
            pairs[num++] = (label_pair_t){.name = (char *)(uintptr_t)"hostname", .value = hostname};
            pairs[num++] = (label_pair_t){.name = (char *)(uintptr_t)"instance", .value = instance};
            pairs[num++] = (label_pair_t){.name = (char *)(uintptr_t)"job", .value = (char *)(uintptr_t)"node"};
            label_set_t labels = {.ptr = pairs, .num = num};

            mdb_metric_id_t id = 0;
            if (mdb_register_metric(mdb, name, &labels, 10000, &id) != 0)
                fail("mdb_register_metric");
        }
    }

    return now() - start;
}

static uint64_t file_size(const char *path, bool forget)
{
    mdb_io_file_t *file = NULL;
    uint64_t size = 0;

    if (mdb_io_open(mdb_io_posix(), path, MDB_IO_READ, &file) != 0)
        return 0;

    mdb_io_size(file, &size);
    /* ask the system to forget its pages: it is read from the disk */
    if (forget)
        mdb_io_advise(file, 0, 0, MDB_IO_ADVISE_DONTNEED);
    mdb_io_close(file);

    return size;
}

int main(int argc, char **argv)
{
    uint64_t series = argc > 1 ? strtoull(argv[1], NULL, 10) : 1000000;
    uint64_t hosts = argc > 2 ? strtoull(argv[2], NULL, 10) : 1000;
    const char *dir = argc > 3 ? argv[3] : ".";

    if ((series == 0) || (hosts == 0) || (hosts > series)) {
        fprintf(stderr, "Usage: %s [series [hosts [path]]]\n", argv[0]);
        return 2;
    }

    uint64_t metrics = series / hosts;
    series = metrics * hosts;

    char path[512];
    snprintf(path, sizeof(path), "%s/bench_db", dir);

    printf("%" PRIu64 " series: %" PRIu64 " metrics of %" PRIu64 " hosts\n\n", series, metrics,
           hosts);

    /* What registering them costs, without the disk */
    mdb_t *mdb = database(NULL, MDB_INDEX_GLOBAL);
    double seconds = register_series(mdb, hosts, metrics);
    printf("register, in memory  %8.2f s, %.2f M series per second\n", seconds,
           (double)series / seconds / 1e6);
    mdb_free(mdb);

    mdb = database(path, MDB_INDEX_GLOBAL);
    if (mdb_load_index(mdb) != 0)
        fail("mdb_load_index");
    seconds = register_series(mdb, hosts, metrics);
    printf("register, in disk    %8.2f s, %.2f M series per second\n", seconds,
           (double)series / seconds / 1e6);

    double start = now();
    if (mdb_shutdown(mdb) != 0)
        fail("mdb_shutdown");
    printf("shutdown             %8.2f ms\n", (now() - start) * 1e3);
    mdb_free(mdb);

    char copy[2][600];
    mdb_catalog_path(path, 1, 0, copy[0], sizeof(copy[0]));
    mdb_catalog_path(path, 1, 1, copy[1], sizeof(copy[1]));
    uint64_t size = file_size(copy[0], true);
    file_size(copy[1], true);
    printf("\ncatalog              %12" PRIu64 " bytes every copy, %.1f per series\n", size,
           (double)size / (double)series);

    /* Open the database: read the catalog and build the indexes */
    for (int pass = 0; pass < 2; pass++) {
        mdb = database(path, MDB_INDEX_GLOBAL);
        start = now();
        if (mdb_load_index(mdb) != 0)
            fail("mdb_load_index");
        seconds = now() - start;
        printf("open%s          %8.2f s, %.2f M series per second, %.0f MB/s of catalog\n",
               pass == 0 ? ", cold" : "      ", seconds, (double)series / seconds / 1e6,
               (double)size / seconds / 1e6);

        mdb_stats_t stats;
        if ((mdb_stats(mdb, &stats) != 0) || (stats.series != series))
            fail("the series of the database");
        mdb_free(mdb);
    }

    /* what it left */
    mdb_io_t *io = mdb_io_posix();
    static const char *const dirs[] = {"catalog", "tmp", "wal", "data", "corrupt"};
    char name[700];
    mdb_io_unlink(io, copy[0]);
    mdb_io_unlink(io, copy[1]);
    snprintf(name, sizeof(name), "%s/MANIFEST", path);
    mdb_io_unlink(io, name);
    snprintf(name, sizeof(name), "%s/LOCK", path);
    mdb_io_unlink(io, name);
    for (size_t i = 0; i < (sizeof(dirs) / sizeof(dirs[0])); i++) {
        snprintf(name, sizeof(name), "%s/%s", path, dirs[i]);
        mdb_io_rmdir(io, name);
    }
    if (mdb_io_rmdir(io, path) != 0)
        fprintf(stderr, "%s is not removed\n", path);

    return 0;
}
