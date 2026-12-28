// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Benchmark of a database with the storage in disk:
 *
 *   bench_libmdb_flush [series [hosts [points [flushes [directory]]]]]
 *
 * Every host is a client that inserts its series with a list, a point of
 * every one of them every 10 seconds. After the points of a flush have been
 * inserted the memory is flushed to a data file. It measures:
 *
 * - the insertion, with the WAL, and the bytes of the WAL of every point;
 * - the flush: its time, and the bytes of its file of every point;
 * - the merges: the one of the files of every six flushes, and the one of
 *   all the files of the day after it ends;
 * - some queries that read the files, with them in the cache of the system
 *   and without them, before the merge of the day and after it: all the
 *   points of a series, a metric of all the hosts and 100 metrics of a
 *   host;
 * - the time to open the database again.
 *
 * All the points are of one day: the flushes and their points are not more
 * than the ones that it has.
 *
 * The database is in a new directory of the given one, that is deleted at
 * the end.
 */

#include "ncollectd.h"
#include "libmdb/io.h"
#include "libmdb/mdb.h"

#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TIME_START 1798070400000ULL /* the first second of a day */
#define INTERVAL 10000

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void fail(const char *what)
{
    fprintf(stderr, "%s failed\n", what);
    exit(EXIT_FAILURE);
}

/* Delete a directory with all that it has. */
static void remove_tree(const char *path)
{
    DIR *dir = opendir(path);

    if (dir != NULL) {
        struct dirent *entry = NULL;
        while ((entry = readdir(dir)) != NULL) {
            char name[4600];
            struct stat st;

            if ((strcmp(entry->d_name, ".") == 0) || (strcmp(entry->d_name, "..") == 0))
                continue;
            snprintf(name, sizeof(name), "%s/%s", path, entry->d_name);
            if ((lstat(name, &st) == 0) && S_ISDIR(st.st_mode))
                remove_tree(name);
            else
                unlink(name);
        }
        closedir(dir);
    }

    rmdir(path);
}

/* Ask the system to forget the pages of the files of a directory: they are
 * read from the disk. Returns their bytes. */
static double forget_tree(const char *path)
{
    double bytes = 0;
    DIR *dir = opendir(path);

    if (dir == NULL)
        return 0;

    struct dirent *entry = NULL;
    while ((entry = readdir(dir)) != NULL) {
        char name[4600];
        struct stat st;

        if ((strcmp(entry->d_name, ".") == 0) || (strcmp(entry->d_name, "..") == 0))
            continue;
        snprintf(name, sizeof(name), "%s/%s", path, entry->d_name);
        if (lstat(name, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            bytes += forget_tree(name);
        } else {
            mdb_io_file_t *file = NULL;
            bytes += (double)st.st_size;
            if (mdb_io_open(mdb_io_posix(), name, MDB_IO_READ, &file) == 0) {
                mdb_io_advise(file, 0, 0, MDB_IO_ADVISE_DONTNEED);
                mdb_io_close(file);
            }
        }
    }
    closedir(dir);

    return bytes;
}

/* The clock of the database: the time of the points that are inserted */
static uint64_t bench_now = TIME_START;

static uint64_t bench_clock(__attribute__((unused)) void *data)
{
    return bench_now;
}

static mdb_t *database(const char *path)
{
    mdb_t *mdb = mdb_alloc();
    char *copy = strdup(path);
    mdb_config_t config = {.storage = MDB_STORAGE_DISK, .path = copy, .index = MDB_INDEX_GLOBAL};

    if ((mdb == NULL) || (copy == NULL) || (mdb_config(mdb, &config) != 0) ||
        (mdb_init(mdb) != 0))
        fail("mdb_init");
    free(copy);
    /* the flushes and the merges are the ones of the benchmark */
    mdb_set_flush_thread(mdb, false);
    mdb_set_maintain_thread(mdb, false);
    mdb_set_clock(mdb, bench_clock, NULL);

    return mdb;
}

/* The value of the point of a series at a round: most of the series are
 * counters, and the other ones gauges with two decimals. */
static bool series_is_counter(uint64_t metric)
{
    return (metric % 10) < 7;
}

static mdb_point_value_t series_value(uint64_t host, uint64_t metric, uint64_t round)
{
    mdb_point_value_t value;

    if (series_is_counter(metric))
        value.uint64 = 1000 * metric + round * (1 + (host + metric) % 50);
    else
        value.float64 = (double)(2000 + (long)((host * 7 + metric * 13 + round * 3) % 41) - 20) /
                        100.0;

    return value;
}

typedef struct {
    double seconds;
    size_t series;
    double points; /* values that the result has */
    uint64_t strips;
    uint64_t bytes;
} query_t;

/* A query: the average of every series of the selector in ranges of five
 * minutes, in all the time of the points. */
static query_t query(mdb_t *mdb, const char *selector, uint64_t end)
{
    metric_match_t match = {0};
    if (metric_match_unmarshal(&match, selector) != 0)
        fail("metric_match_unmarshal");

    mdb_stats_t before;
    mdb_stats_t after;
    mdb_stats(mdb, &before);

    int error = 0;
    double start = now();
    mql_timeseries_set_t *set = mdb_fetch_range(mdb, NULL, MQL_CF_AVG, 0, &match, 300000, 0,
                                                TIME_START + 300000, end, 300000, &error);
    query_t result = {.seconds = now() - start};
    metric_match_reset(&match);
    if (set == NULL) {
        fprintf(stderr, "the query of %s failed: %s\n", selector, strerror(error));
        exit(EXIT_FAILURE);
    }

    mdb_stats(mdb, &after);
    result.series = set->num;
    for (size_t i = 0; i < set->num; i++) {
        for (size_t r = 0; r < set->ptr[i]->num; r++) {
            if (mql_bitmap_get(set->ptr[i]->valid, r))
                result.points++;
        }
    }
    result.strips = after.query_strips - before.query_strips;
    result.bytes = after.query_bytes - before.query_bytes;
    mql_timeseries_set_free(set);

    return result;
}

static void query_print(const char *name, query_t cold, query_t warm)
{
    printf("  %s %6zu series, %7" PRIu64 " strips, %8.1f KB: %8.1f ms cold, %8.1f ms in "
           "cache\n", name, warm.series, warm.strips, (double)warm.bytes / 1e3,
           cold.seconds * 1e3, warm.seconds * 1e3);
    if ((cold.points != warm.points) || (warm.points == 0))
        fail("the values of the query");
}

/* Do the merges that are due, and say what they did. total is the number
 * of points of the files of a merge. */
static void merge_print(mdb_t *mdb, const char *name, double total)
{
    mdb_stats_t before;
    mdb_stats_t after;

    mdb_stats(mdb, &before);
    double start = now();
    if (mdb_maintain(mdb) != 0)
        fail("mdb_maintain");
    double seconds = now() - start;
    mdb_stats(mdb, &after);

    if (after.merges == before.merges)
        return;

    double in = (double)(after.merge_bytes_read - before.merge_bytes_read);
    double out = (double)(after.merge_bytes_written - before.merge_bytes_written);
    printf("%s %8.2f s, %5.2f M points per second, %5.0f ns per point; %.1f MB in, %.1f MB "
           "out, %.2f bytes per point, %.0f MB/s, %" PRIu64 " files left\n", name, seconds,
           total / seconds / 1e6, seconds * 1e9 / total, in / 1e6, out / 1e6, out / total,
           (in + out) / seconds / 1e6, after.data_files);
}

int main(int argc, char **argv)
{
    uint64_t series = argc > 1 ? strtoull(argv[1], NULL, 10) : 300000;
    uint64_t hosts = argc > 2 ? strtoull(argv[2], NULL, 10) : 300;
    uint64_t points = argc > 3 ? strtoull(argv[3], NULL, 10) : 120;
    uint64_t flushes = argc > 4 ? strtoull(argv[4], NULL, 10) : 3;
    const char *dir = argc > 5 ? argv[5] : ".";

    if ((series == 0) || (hosts == 0) || (hosts > series) || (points == 0) || (flushes == 0) ||
        ((series / hosts) < 100) || ((points * flushes * INTERVAL) >= 86400000)) {
        fprintf(stderr, "Usage: %s [series [hosts [points [flushes [directory]]]]], with 100 "
                        "metrics or more in every host and the points of a day at most\n",
                argv[0]);
        return 2;
    }

    uint64_t metrics = series / hosts;
    series = metrics * hosts;

    char path[4096];
    char data[4200];
    snprintf(path, sizeof(path), "%s/bench_libmdb_flush.%d", dir, (int)getpid());
    snprintf(data, sizeof(data), "%s/data", path);

    printf("%" PRIu64 " series: %" PRIu64 " metrics of %" PRIu64 " hosts, %" PRIu64
           " flushes of %" PRIu64 " points of every series\n\n", series, metrics, hosts, flushes,
           points);

    mdb_t *mdb = database(path);
    if ((mdb_load_index(mdb) != 0) || (mdb_load_data(mdb) != 0) || (mdb_replay_journal(mdb) != 0))
        fail("opening the database");

    /* The series of every host, and its list */
    mdb_metric_id_t *ids = malloc(metrics * sizeof(*ids));
    mdb_value_type_t *types = malloc(metrics * sizeof(*types));
    mdb_point_value_t *values = malloc(metrics * sizeof(*values));
    mdb_list_t **lists = calloc(hosts, sizeof(*lists));
    if ((ids == NULL) || (types == NULL) || (values == NULL) || (lists == NULL))
        fail("malloc");

    double start = now();
    for (uint64_t h = 0; h < hosts; h++) {
        char host[32];
        snprintf(host, sizeof(host), "host%05" PRIu64, h);
        for (uint64_t m = 0; m < metrics; m++) {
            char metric[32];
            label_set_t labels = {0};
            snprintf(metric, sizeof(metric), "metric_%05" PRIu64, m);
            if ((label_set_add(&labels, true, "host", host) != 0) ||
                (mdb_register_metric(mdb, metric, &labels, INTERVAL, &ids[m]) != 0))
                fail("mdb_register_metric");
            label_set_reset(&labels);
            types[m] = series_is_counter(m) ? MDB_VALUE_TYPE_COUNTER_UINT64
                                            : MDB_VALUE_TYPE_GAUGE_FLOAT64;
        }
        if (mdb_list_create(mdb, metrics, ids, types, INTERVAL, &lists[h]) != 0)
            fail("mdb_list_create");
    }
    printf("register  %8.2f s, %.2f M series per second\n\n", now() - start,
           (double)series / (now() - start) / 1e6);

    uint64_t round = 0;
    mdb_stats_t stats;
    for (uint64_t f = 0; f < flushes; f++) {
        double total = (double)series * (double)points;

        start = now();
        for (uint64_t p = 0; p < points; p++, round++) {
            for (uint64_t h = 0; h < hosts; h++) {
                for (uint64_t m = 0; m < metrics; m++)
                    values[m] = series_value(h, m, round);
                bench_now = TIME_START + round * INTERVAL;
                if (mdb_insert_list(mdb, lists[h], TIME_START + round * INTERVAL, values, NULL,
                                    NULL) != 0)
                    fail("mdb_insert_list");
            }
        }
        double seconds = now() - start;
        mdb_stats(mdb, &stats);
        printf("insert    %8.2f s, %5.2f M points per second, %5.0f ns per point; WAL %7.1f "
               "MB, %.2f bytes per point\n", seconds, total / seconds / 1e6, seconds * 1e9 / total,
               (double)stats.wal_bytes / 1e6, (double)stats.wal_bytes / total);

        uint64_t bytes = stats.flush_bytes;
        start = now();
        if (mdb_flush(mdb) != 0)
            fail("mdb_flush");
        seconds = now() - start;
        mdb_stats(mdb, &stats);
        bytes = stats.flush_bytes - bytes;
        printf("flush     %8.2f s, %5.2f M points per second, %5.0f ns per point; file %6.1f "
               "MB, %.2f bytes per point, %.0f MB/s\n", seconds, total / seconds / 1e6,
               seconds * 1e9 / total, (double)bytes / 1e6, (double)bytes / total,
               (double)bytes / seconds / 1e6);

        /* the merge of the files of six flushes, when there are */
        merge_print(mdb, "merge 1  ", total * 6);
    }

    if (stats.points_inserted != (series * points * flushes))
        fail("the points of the database");

    /* The queries: the points are in the files, and the last ones of every
     * series in memory */
    uint64_t end = TIME_START + (round - 1) * INTERVAL;
    char one[128];
    char metric[128];
    char panel[128];
    snprintf(one, sizeof(one), "metric_%05" PRIu64 "{host=\"host%05" PRIu64 "\"}", metrics / 2,
             hosts / 2);
    snprintf(metric, sizeof(metric), "metric_%05" PRIu64, metrics / 3);
    /* the metrics that end in a digit: one of every ten of a host, 100 with
     * 1000 metrics */
    snprintf(panel, sizeof(panel), "{host=\"host%05" PRIu64 "\"}", hosts / 3);

    mdb_stats(mdb, &stats);
    printf("\nqueries: the average of every 5 minutes of %.1f hours, with %" PRIu64
           " data files\n", (double)(round * INTERVAL) / 3600e3, stats.data_files);
    double file_bytes = forget_tree(data);
    query_t cold = query(mdb, one, end);
    query_print("a series             ", cold, query(mdb, one, end));
    forget_tree(data);
    cold = query(mdb, metric, end);
    query_print("a metric of all hosts", cold, query(mdb, metric, end));
    forget_tree(data);
    cold = query(mdb, panel, end);
    query_print("all the metrics of a host", cold, query(mdb, panel, end));

    /* The day ends: an hour after it all its files are merged in one */
    bench_now = TIME_START + 86400000 + 3600000;
    printf("\n");
    merge_print(mdb, "merge 2  ", (double)series * (double)points * (double)flushes);

    mdb_stats(mdb, &stats);
    printf("\nqueries after the merge of the day, with %" PRIu64 " data files\n",
           stats.data_files);
    file_bytes = forget_tree(data);
    cold = query(mdb, one, end);
    query_print("a series             ", cold, query(mdb, one, end));
    forget_tree(data);
    cold = query(mdb, metric, end);
    query_print("a metric of all hosts", cold, query(mdb, metric, end));
    forget_tree(data);
    cold = query(mdb, panel, end);
    query_print("all the metrics of a host", cold, query(mdb, panel, end));

    /* Stop it, and open it again */
    for (uint64_t h = 0; h < hosts; h++)
        mdb_list_free(mdb, lists[h]);
    start = now();
    if (mdb_shutdown(mdb) != 0)
        fail("mdb_shutdown");
    printf("\nshutdown  %8.2f s\n", now() - start);
    mdb_free(mdb);

    forget_tree(path);
    mdb = database(path);
    start = now();
    if (mdb_load_index(mdb) != 0)
        fail("mdb_load_index");
    double loaded = now();
    if (mdb_load_data(mdb) != 0)
        fail("mdb_load_data");
    double opened = now();
    if (mdb_replay_journal(mdb) != 0)
        fail("mdb_replay_journal");
    printf("open      %8.2f s the series, %.2f s the data files (%.0f MB in %" PRIu64
           " files), %.2f s the WAL\n", loaded - start, opened - loaded, file_bytes / 1e6,
           (mdb_stats(mdb, &stats), stats.data_files), now() - opened);

    cold = query(mdb, one, end);
    query_print("a series             ", cold, query(mdb, one, end));

    mdb_free(mdb);
    free(ids);
    free(types);
    free(values);
    free(lists);
    remove_tree(path);

    return EXIT_SUCCESS;
}
