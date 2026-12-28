// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Benchmark of the insertion of points in the database, with one and with
 * two threads:
 *
 *   bench_libmdb_insert [series [points-per-list [rounds [directory]]]]
 *
 * With a directory the databases have their storage in disk, in new
 * directories of it that are deleted at the end: every point is written in
 * the WAL, that a thread synchronizes every second, before it is in memory.
 * Every database is opened again at the end, to know what reading its WAL
 * costs.
 *
 * It registers the series and it inserts in every round a point in every
 * one of them:
 *
 * - by list, like a client that sends the points of its series together,
 *   with the locks of the series and without them (see
 *   mdb_set_series_locks), to know what the locks cost: one lock and one
 *   unlock per point;
 * - in batches, by the ID of every series;
 * - by name and labels, one point at a time.
 *
 * Every list has the series of a client. In the first table the series of
 * a client have consecutive IDs: it registered them together, and they are
 * together in memory. In the second one every client has series with any
 * IDs, like when all of them register their series at the same time: the
 * series of a list are not together in memory, and a batch by ID sorts them
 * to take their locks.
 *
 * With two threads every thread has one of every two lists.
 *
 * The head of a series is sealed in a block every 128 points: with 128
 * rounds, or a multiple, every measure has the same number of them. */

#include "ncollectd.h"
#include "libmdb/mdb.h"

#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TIME_START 1798000000000ULL
#define INTERVAL 10000

typedef enum {
    MODE_LIST,
    MODE_LIST_NOLOCKS,
    MODE_BATCH,
    MODE_NAME,
} bench_mode_t;

static mdb_t *mdb;
static size_t num_series;
static size_t list_points;
static size_t num_lists;
static mdb_metric_id_t *ids;      /* in the order of the lists: list_points every one */
static mdb_list_t **lists;
static uint64_t next_time = TIME_START;
static const char *bench_path; /* where the databases in disk are, or NULL */
static char bench_dir[4096];   /* the one of the database */
static int bench_dirs;
static double bench_points;    /* that the database has in its WAL */

typedef struct {
    size_t first;
    size_t step;
    size_t rounds;
    uint64_t time;
    bench_mode_t mode;
    size_t fails;
} job_t;

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int series_labels(label_set_t *labels, size_t n)
{
    char series[32];
    char host[32];

    snprintf(series, sizeof(series), "%zu", n);
    snprintf(host, sizeof(host), "host%zu", n / list_points);

    *labels = (label_set_t){0};
    int status = label_set_add(labels, true, "hostname", host);
    status |= label_set_add(labels, true, "series", series);
    return status;
}

static void *worker(void *arg)
{
    job_t *job = arg;

    mdb_point_value_t *points = malloc(list_points * sizeof(*points));
    mdb_value_t *values = malloc(list_points * sizeof(*values));
    uint64_t *times = malloc(list_points * sizeof(*times));
    uint8_t *results = malloc(list_points);
    if ((points == NULL) || (values == NULL) || (times == NULL) || (results == NULL)) {
        job->fails++;
        return NULL;
    }

    for (size_t r = 0; r < job->rounds; r++) {
        uint64_t time = job->time + r * INTERVAL;

        for (size_t l = job->first; l < num_lists; l += job->step) {
            size_t first = l * list_points;

            /* most of the values do not change */
            for (size_t i = 0; i < list_points; i++) {
                size_t p = first + i;
                int64_t value = (int64_t)((p % 10) < 7 ? p : p + (r * 13) % 97);
                points[i].int64 = value;
                values[i] = MDB_VALUE_GAUGE_INT64(value);
                times[i] = time;
            }

            int status = 0;

            switch (job->mode) {
            case MODE_LIST:
            case MODE_LIST_NOLOCKS:
                status = mdb_insert_list(mdb, lists[l], time, points, results, NULL);
                break;
            case MODE_BATCH:
                status = mdb_insert_batch(mdb, list_points, ids + first, times, values, INTERVAL,
                                          results, NULL);
                break;
            case MODE_NAME:
                for (size_t i = 0; i < list_points; i++) {
                    /* the series, by its place in the list */
                    label_set_t labels;
                    status |= series_labels(&labels, ids[first + i] - 1);
                    status |= mdb_insert_metric(mdb, "metric", &labels, time, INTERVAL,
                                                values[i]);
                    label_set_reset(&labels);
                    results[i] = MDB_INSERT_OK;
                }
                break;
            }

            if (status != 0)
                job->fails++;
            for (size_t i = 0; i < list_points; i++) {
                if (results[i] != MDB_INSERT_OK)
                    job->fails++;
            }
        }
    }

    free(points);
    free(values);
    free(times);
    free(results);

    return NULL;
}

/* Millions of points per second */
static double run(size_t threads, bench_mode_t mode, size_t rounds)
{
    pthread_t thread[2];
    job_t job[2];

    mdb_set_series_locks(mdb, mode != MODE_LIST_NOLOCKS);

    double start = now();

    for (size_t i = 0; i < threads; i++) {
        job[i] = (job_t){.first = i, .step = threads, .rounds = rounds, .time = next_time,
                         .mode = mode};
        if (pthread_create(&thread[i], NULL, worker, &job[i]) != 0) {
            fprintf(stderr, "pthread_create failed\n");
            exit(EXIT_FAILURE);
        }
    }

    size_t fails = 0;
    for (size_t i = 0; i < threads; i++) {
        pthread_join(thread[i], NULL);
        fails += job[i].fails;
    }

    double elapsed = now() - start;

    mdb_set_series_locks(mdb, true);
    next_time += rounds * INTERVAL;
    bench_points += (double)(num_lists * list_points) * (double)rounds;

    if (fails != 0) {
        fprintf(stderr, "%zu insertions failed\n", fails);
        exit(EXIT_FAILURE);
    }

    return (double)(num_lists * list_points) * (double)rounds / elapsed / 1e6;
}

static void table(const char *title, size_t rounds)
{
    static const struct {
        bench_mode_t mode;
        const char *name;
        size_t reps; /* the best one of them */
    } modes[] = {
        {MODE_LIST_NOLOCKS, "by list, without the locks of the series", 3},
        {MODE_LIST,         "by list                                 ", 3},
        {MODE_BATCH,        "by ID, in batches                       ", 3},
        {MODE_NAME,         "by name and labels                      ", 1},
    };
    double best[4][2] = {{0}};

    printf("\n%s\n", title);

    /* the first heads of all the series */
    run(2, MODE_LIST, rounds);

    for (size_t rep = 0; rep < 3; rep++) {
        for (size_t m = 0; m < 4; m++) {
            if (rep >= modes[m].reps)
                continue;
            for (size_t threads = 1; threads <= 2; threads++) {
                double rate = run(threads, modes[m].mode, rounds);
                if (rate > best[m][threads - 1])
                    best[m][threads - 1] = rate;
            }
        }
    }

    for (size_t m = 0; m < 4; m++)
        printf("  %s  1 thread %6.2f M/s   2 threads %6.2f M/s   x%.2f\n", modes[m].name,
               best[m][0], best[m][1], best[m][1] / best[m][0]);

    printf("  by list with 2 threads: %.0f%% of the speed without the locks of the series\n",
           100.0 * best[1][1] / best[0][1]);
}

/* The lists of the clients: every one has list_points series. With mixed
 * IDs the series of every client are any ones of all of them. */
static void setup(bool mixed)
{
    mdb = mdb_alloc();
    bool ready = mdb != NULL;
    if (ready && (bench_path != NULL)) {
        snprintf(bench_dir, sizeof(bench_dir), "%s/bench_libmdb_insert.%d.%d", bench_path,
                 (int)getpid(), bench_dirs++);
        mdb_config_t config = {.storage = MDB_STORAGE_DISK, .path = bench_dir};
        ready = mdb_config(mdb, &config) == 0;
    }
    if (!ready || (mdb_init(mdb) != 0) || (mdb_load_index(mdb) != 0) ||
        (mdb_replay_journal(mdb) != 0)) {
        fprintf(stderr, "mdb_init failed\n");
        exit(EXIT_FAILURE);
    }
    bench_points = 0;

    for (size_t n = 0; n < num_series; n++) {
        label_set_t labels;
        mdb_metric_id_t id = 0;
        if ((series_labels(&labels, n) != 0) ||
            (mdb_register_metric(mdb, "metric", &labels, INTERVAL, &id) != 0) || (id != (n + 1))) {
            fprintf(stderr, "mdb_register_metric failed\n");
            exit(EXIT_FAILURE);
        }
        label_set_reset(&labels);

        ids[n] = id;
    }

    if (mixed) {
        /* the same order in every run */
        uint64_t state = 0x9e3779b97f4a7c15ULL;
        for (size_t i = num_series - 1; i > 0; i--) {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            size_t j = (size_t)(state % (i + 1));
            mdb_metric_id_t id = ids[i];
            ids[i] = ids[j];
            ids[j] = id;
        }
    }

    mdb_value_type_t *types = malloc(list_points * sizeof(*types));
    if (types == NULL)
        exit(EXIT_FAILURE);
    for (size_t i = 0; i < list_points; i++)
        types[i] = MDB_VALUE_TYPE_GAUGE_INT64;

    for (size_t l = 0; l < num_lists; l++) {
        if (mdb_list_create(mdb, list_points, ids + l * list_points, types, INTERVAL,
                            &lists[l]) != 0) {
            fprintf(stderr, "mdb_list_create failed\n");
            exit(EXIT_FAILURE);
        }
    }

    free(types);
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

/* The bytes of the segments of the WAL of the database. */
static double wal_bytes(void)
{
    char path[4200];
    double bytes = 0;

    snprintf(path, sizeof(path), "%s/wal", bench_dir);
    DIR *dir = opendir(path);
    if (dir == NULL)
        return 0;

    struct dirent *entry = NULL;
    while ((entry = readdir(dir)) != NULL) {
        struct stat st;
        char file[4500];
        snprintf(file, sizeof(file), "%s/%s", path, entry->d_name);
        if ((stat(file, &st) == 0) && S_ISREG(st.st_mode))
            bytes += (double)st.st_size;
    }
    closedir(dir);

    return bytes;
}

static void teardown(void)
{
    for (size_t l = 0; l < num_lists; l++)
        mdb_list_free(mdb, lists[l]);

    if (bench_path != NULL) {
        double start = now();
        if (mdb_shutdown(mdb) != 0)
            fprintf(stderr, "mdb_shutdown failed\n");
        double bytes = wal_bytes();
        printf("  WAL: %.0f MB, %.2f bytes per point; shutdown %.0f ms\n", bytes / 1e6,
               bytes / bench_points, (now() - start) * 1e3);
    }

    mdb_free(mdb);
    mdb = NULL;

    if (bench_path != NULL) {
        /* the database is opened again: its WAL has all the points */
        mdb_t *again = mdb_alloc();
        mdb_config_t config = {.storage = MDB_STORAGE_DISK, .path = bench_dir};
        if ((again == NULL) || (mdb_config(again, &config) != 0) || (mdb_init(again) != 0)) {
            fprintf(stderr, "mdb_init failed\n");
            exit(EXIT_FAILURE);
        }
        double start = now();
        int status = mdb_load_index(again);
        double loaded = now();
        if (status == 0)
            status = mdb_replay_journal(again);
        double replayed = now();
        if (status != 0)
            fprintf(stderr, "the database is not opened again\n");
        else
            printf("  open: %.2f s the series, %.2f s the WAL, %.1f M points per second\n",
                   loaded - start, replayed - loaded, bench_points / (replayed - loaded) / 1e6);
        mdb_free(again);

        remove_tree(bench_dir);
    }
}

int main(int argc, char **argv)
{
    num_series = argc > 1 ? (size_t)strtoull(argv[1], NULL, 10) : 200000;
    list_points = argc > 2 ? (size_t)strtoull(argv[2], NULL, 10) : 45;
    size_t rounds = argc > 3 ? (size_t)strtoull(argv[3], NULL, 10) : 128;

    if ((num_series == 0) || (list_points == 0) || (rounds == 0) ||
        (list_points > num_series)) {
        fprintf(stderr, "usage: %s [series [points-per-list [rounds [directory]]]]\n", argv[0]);
        return EXIT_FAILURE;
    }
    bench_path = argc > 4 ? argv[4] : NULL;

    num_lists = num_series / list_points;
    num_series = num_lists * list_points;

    ids = malloc(num_series * sizeof(*ids));
    lists = calloc(num_lists, sizeof(*lists));
    if ((ids == NULL) || (lists == NULL))
        return EXIT_FAILURE;

    printf("%zu series in %zu lists of %zu, %zu rounds\n", num_series, num_lists, list_points,
           rounds);

    setup(false);
    table("lists of series with consecutive IDs", rounds);
    teardown();

    setup(true);
    table("lists of series with the IDs of the clients mixed", rounds);
    teardown();

    free(ids);
    free(lists);

    return EXIT_SUCCESS;
}
