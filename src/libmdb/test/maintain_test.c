// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* The life of the data and of the series of a database in disk: the merges
 * of its data files, the retention, the series that are removed with it and
 * the ones that are deleted, and the rules of the times of the points. */

#include "ncollectd.h"
#include "libutils/time.h"
#include "libmetric/metric.h"
#include "libmdb/mdb.h"
#include "libmdb/test/io_mem.h"
#include "libmdb/mdb_priv.h"
#include "libmdb/test/sweep.h"
#include "libmql/mql.h"
#include "libtest/testing.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* The first day of the tests, 2020-01-01 UTC */
#define T0 1577836800000ULL
#define DAY 86400000ULL
#define HOUR 3600000ULL
#define MINUTE 60000ULL
#define STEP MINUTE

#define SERIES 64

static mdb_index_type_t run_index = MDB_INDEX_METRIC;

/* The clock of the databases of the tests */
static uint64_t test_now;

static uint64_t fake_clock(__attribute__((unused)) void *data)
{
    return __atomic_load_n(&test_now, __ATOMIC_RELAXED);
}

/* A database in disk, in the files of io, and another one only in memory
 * that gets the same points and keeps all of them: what the first one
 * answers is what the second one does. */
typedef struct {
    mdb_io_t *io;
    mdb_config_t config;
    size_t flush_strips;
    mdb_t *mdb;
    mdb_t *twin;
    mdb_metric_id_t ids[SERIES];
    mdb_metric_id_t twin_ids[SERIES];
} db_t;

static mdb_t *db_open(db_t *db, mdb_io_t *io)
{
    mdb_t *mdb = mdb_alloc();
    if (mdb == NULL)
        return NULL;

    char path[] = "db";
    mdb_config_t config = db->config;
    config.storage = MDB_STORAGE_DISK;
    config.path = path;
    config.index = run_index;

    if ((mdb_config(mdb, &config) != 0) || (mdb_set_io(mdb, io) != 0) || (mdb_init(mdb) != 0)) {
        mdb_free(mdb);
        return NULL;
    }

    /* what the threads do is done by the tests */
    mdb_set_sync_thread(mdb, false);
    mdb_set_flush_thread(mdb, false);
    mdb_set_maintain_thread(mdb, false);
    mdb_set_clock(mdb, fake_clock, NULL);
    if (db->flush_strips > 0)
        mdb_set_flush_strips(mdb, db->flush_strips);

    if ((mdb_load_index(mdb) != 0) || (mdb_load_data(mdb) != 0) ||
        (mdb_replay_journal(mdb) != 0)) {
        mdb_free(mdb);
        return NULL;
    }

    return mdb;
}

static int db_start(db_t *db)
{
    db->io = mdb_io_mem_new();
    if (db->io == NULL)
        return -1;

    db->mdb = db_open(db, db->io);
    if (db->mdb == NULL)
        return -1;

    db->twin = mdb_alloc();
    mdb_config_t config = {.storage = MDB_STORAGE_MEMORY, .memory_points = 40000,
                           .index = run_index};
    if ((db->twin == NULL) || (mdb_config(db->twin, &config) != 0) || (mdb_init(db->twin) != 0))
        return -1;

    return 0;
}

static void db_stop(db_t *db)
{
    mdb_free(db->mdb);
    mdb_free(db->twin);
    if (db->io != NULL)
        mdb_io_mem_free(db->io);
    memset(db, 0, sizeof(*db));
}

/* Close the database and open it again. */
static int db_reopen(db_t *db)
{
    int status = mdb_shutdown(db->mdb);
    mdb_free(db->mdb);
    db->mdb = db_open(db, db->io);

    return (status == 0) && (db->mdb != NULL) ? 0 : -1;
}

static void series_name(size_t n, char *metric, size_t metric_size, label_set_t *labels)
{
    char host[32];

    snprintf(metric, metric_size, "m%zu", n % 3);
    snprintf(host, sizeof(host), "h%zu", n);
    label_set_add(labels, true, "host", host);
    if ((n % 2) == 0)
        label_set_add(labels, true, "dev", "sda");
}

/* Register the series n in both databases. Returns what the one in disk
 * returns. */
static int db_register(db_t *db, size_t n)
{
    char metric[32];
    label_set_t labels = {0};

    series_name(n, metric, sizeof(metric), &labels);
    int status = mdb_register_metric(db->mdb, metric, &labels, STEP, &db->ids[n]);
    if (db->twin != NULL)
        mdb_register_metric(db->twin, metric, &labels, STEP, &db->twin_ids[n]);
    label_set_reset(&labels);

    return status;
}

static double series_value(size_t n, uint64_t time)
{
    return (double)(n * 1000) + (double)((time / STEP) % 100000) / 8.0;
}

/* A point of this time in the num series from first, in both databases.
 * Returns the number of them that the one in disk did not store. */
static size_t db_points(db_t *db, size_t first, size_t num, uint64_t time)
{
    mdb_metric_id_t ids[SERIES];
    uint64_t times[SERIES];
    mdb_value_t values[SERIES];
    uint8_t results[SERIES];
    size_t fails = 0;

    for (size_t i = 0; i < num; i++) {
        ids[i] = db->ids[first + i];
        times[i] = time;
        values[i] = MDB_VALUE_GAUGE_FLOAT64(series_value(first + i, time));
    }

    if (mdb_insert_batch(db->mdb, num, ids, times, values, STEP, results, NULL) != 0)
        return num;
    for (size_t i = 0; i < num; i++)
        fails += results[i] != MDB_INSERT_OK ? 1 : 0;

    if (db->twin != NULL) {
        for (size_t i = 0; i < num; i++)
            ids[i] = db->twin_ids[first + i];
        mdb_insert_batch(db->twin, num, ids, times, values, STEP, NULL, NULL);
    }

    return fails;
}

/* What happens with a point of a series in the database in disk. */
static mdb_insert_result_t db_point(db_t *db, size_t n, uint64_t time)
{
    mdb_value_t value = MDB_VALUE_GAUGE_FLOAT64(series_value(n, time));
    uint8_t res = MDB_INSERT_ERROR;

    if (mdb_insert_batch(db->mdb, 1, &db->ids[n], &time, &value, STEP, &res, NULL) != 0)
        return MDB_INSERT_ERROR;

    return (mdb_insert_result_t)res;
}

static uint64_t hash_bytes(uint64_t hash, const void *data, size_t size)
{
    const uint8_t *bytes = data;

    for (size_t i = 0; i < size; i++) {
        hash ^= bytes[i];
        hash *= 0x100000001b3ULL;
    }

    return hash;
}

/* What a database answers to a query of all its series: a number that is
 * of the series that have a value, with their names, their labels and
 * their values. UINT64_MAX if the query fails. */
static uint64_t db_query(mdb_t *mdb, const char *selector, mql_cf_e cf, uint64_t range,
                         uint64_t from, uint64_t to, uint64_t step, size_t *ret_series,
                         size_t *ret_values)
{
    uint64_t state = 1;
    size_t series = 0;
    size_t values = 0;
    metric_match_t match = {0};

    if (metric_match_unmarshal(&match, selector) != 0) {
        metric_match_reset(&match);
        return UINT64_MAX;
    }

    int error = 0;
    /* the base of a function is not a point of the days before */
    mql_timeseries_set_t *set = mdb_fetch_range(mdb, NULL, cf, 0, &match, range, 10 * STEP, from,
                                                to, step, &error);
    metric_match_reset(&match);

    if ((set == NULL) && (error != 0))
        return UINT64_MAX;

    for (size_t i = 0; (set != NULL) && (i < set->num); i++) {
        const mql_timeseries_t *ts = set->ptr[i];
        uint64_t hash = 0xcbf29ce484222325ULL;
        bool any = false;

        hash = hash_bytes(hash, ts->name, strlen(ts->name) + 1);
        for (size_t l = 0; l < ts->labels.num; l++) {
            hash = hash_bytes(hash, ts->labels.ptr[l].name, strlen(ts->labels.ptr[l].name) + 1);
            hash = hash_bytes(hash, ts->labels.ptr[l].value, strlen(ts->labels.ptr[l].value) + 1);
        }
        for (size_t r = 0; r < ts->num; r++) {
            if (!mql_bitmap_get(ts->valid, r))
                continue;
            any = true;
            values++;
            hash = hash_bytes(hash, &r, sizeof(r));
            hash = hash_bytes(hash, &ts->value[r], sizeof(ts->value[r]));
        }

        if (any) {
            series++;
            state += hash | 1;
        }
    }

    mql_timeseries_set_free(set);

    if (ret_series != NULL)
        *ret_series = series;
    if (ret_values != NULL)
        *ret_values = values;

    return state;
}

/* Number of series that have a value in a time range, and number of values. */
static size_t db_series(mdb_t *mdb, const char *selector, uint64_t from, uint64_t to,
                        size_t *values)
{
    size_t series = 0;

    if (db_query(mdb, selector, MQL_CF_LAST, STEP, from, to, STEP, &series, values) ==
        UINT64_MAX)
        return SIZE_MAX;

    return series;
}

/* The series of the three metrics of the tests that have a value in a time
 * range, and the number of values. */
static size_t db_all(mdb_t *mdb, uint64_t from, uint64_t to, size_t *values)
{
    static const char *const metrics[] = {"m0", "m1", "m2"};
    size_t series = 0;

    if (values != NULL)
        *values = 0;

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(metrics); i++) {
        size_t num = 0;
        size_t found = db_series(mdb, metrics[i], from, to, &num);
        if (found == SIZE_MAX)
            return SIZE_MAX;
        series += found;
        if (values != NULL)
            *values += num;
    }

    return series;
}

/* What a database has in a time range: a number that is of every value of
 * every series of the three metrics. UINT64_MAX if it cannot be read. */
static uint64_t db_state(mdb_t *mdb, uint64_t from, uint64_t to, size_t *values)
{
    static const char *const metrics[] = {"m0", "m1", "m2"};
    uint64_t state = 0;

    if (values != NULL)
        *values = 0;

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(metrics); i++) {
        size_t num = 0;
        uint64_t one = db_query(mdb, metrics[i], MQL_CF_LAST, STEP, from, to, STEP, NULL, &num);
        if (one == UINT64_MAX)
            return UINT64_MAX;
        state = state * 31 + one;
        if (values != NULL)
            *values += num;
    }

    return state;
}

/* Remove the series n of the database in disk. */
static int db_delete(db_t *db, size_t n)
{
    char metric[32];
    label_set_t labels = {0};

    series_name(n, metric, sizeof(metric), &labels);
    int status = mdb_delete_metric(db->mdb, metric, &labels);
    label_set_reset(&labels);

    return status;
}

/* Both databases answer the same in a time range: every point, and some
 * functions over ranges. Returns the number of queries that are not the
 * same. */
static int db_differ(db_t *db, uint64_t from, uint64_t to)
{
    static const struct {
        const char *selector;
        mql_cf_e cf;
        uint64_t range;
        uint64_t step;
    } queries[] = {
        {"m0", MQL_CF_LAST, STEP, STEP},
        {"m1", MQL_CF_LAST, STEP, STEP},
        {"m2", MQL_CF_LAST, STEP, STEP},
        {"m1", MQL_CF_SUM, 10 * STEP, 7 * STEP},
        {"{dev=\"sda\"}", MQL_CF_MAX, 45 * STEP, 30 * STEP},
        {"m0{host!=\"h3\"}", MQL_CF_COUNT, 3 * HOUR, 2 * HOUR},
        {"m2", MQL_CF_DELTA, 5 * STEP, 5 * STEP},
    };
    int fails = 0;

    for (size_t q = 0; q < STATIC_ARRAY_SIZE(queries); q++) {
        size_t disk_values = 0;
        size_t twin_values = 0;
        uint64_t disk = db_query(db->mdb, queries[q].selector, queries[q].cf, queries[q].range,
                                 from, to, queries[q].step, NULL, &disk_values);
        uint64_t twin = db_query(db->twin, queries[q].selector, queries[q].cf, queries[q].range,
                                 from, to, queries[q].step, NULL, &twin_values);
        if ((disk == UINT64_MAX) || (disk != twin)) {
            printf("query %zu: %zu values in disk and %zu in memory\n", q, disk_values,
                   twin_values);
            fails++;
        }
    }

    return fails;
}

static const char *names(mdb_io_t *io, const char *path)
{
    static char buf[4][1024];
    static unsigned int which;
    mdb_io_list_t list = {0};
    char *out = buf[which++ % 4];
    size_t len = 0;

    out[0] = '\0';
    if (mdb_io_list(io, path, &list) == 0) {
        for (size_t i = 0; i < list.num; i++) {
            int n = snprintf(out + len, sizeof(buf[0]) - len, "%s%s", i > 0 ? " " : "",
                             list.entries[i].name);
            if ((n < 0) || ((size_t)n >= (sizeof(buf[0]) - len)))
                break;
            len += (size_t)n;
        }
    }
    mdb_io_list_free(&list);

    return out;
}

static size_t entries(mdb_io_t *io, const char *path)
{
    mdb_io_list_t list = {0};
    size_t num = 0;

    if (mdb_io_list(io, path, &list) == 0)
        num = list.num;
    mdb_io_list_free(&list);

    return num;
}

static mdb_stats_t db_stats(mdb_t *mdb)
{
    mdb_stats_t stats = {0};
    mdb_stats(mdb, &stats);
    return stats;
}

/* The reverse index of the database is the one of a new database that only
 * has the series from 0 to num whose place in live is set: what the series
 * that were removed had in it is not there. Returns what is different. */
static int db_index_differ(db_t *db, size_t num, const bool *live)
{
    mdb_t *fresh = mdb_alloc();
    mdb_config_t config = {.storage = MDB_STORAGE_MEMORY, .index = run_index};
    int fails = 0;

    if ((fresh == NULL) || (mdb_config(fresh, &config) != 0) || (mdb_init(fresh) != 0)) {
        mdb_free(fresh);
        return 1;
    }

    for (size_t n = 0; n < num; n++) {
        char metric[32];
        label_set_t labels = {0};
        mdb_metric_id_t id = 0;

        if (!live[n])
            continue;
        series_name(n, metric, sizeof(metric), &labels);
        if (mdb_register_metric(fresh, metric, &labels, STEP, &id) != 0)
            fails++;
        label_set_reset(&labels);
    }

    mdb_stats_t want = db_stats(fresh);
    mdb_stats_t have = db_stats(db->mdb);
    mdb_free(fresh);

    if ((want.series != have.series) || (want.metrics != have.metrics) ||
        (want.labels != have.labels) || (want.label_values != have.label_values) ||
        (want.index_sets != have.index_sets) || (want.index_ids != have.index_ids)) {
        printf("the index has %" PRIu64 " series, %" PRIu64 " metrics, %" PRIu64 " labels, %"
               PRIu64 " values, %" PRIu64 " sets and %" PRIu64 " IDs, and the one of its "
               "series %" PRIu64 ", %" PRIu64 ", %" PRIu64 ", %" PRIu64 ", %" PRIu64 " and %"
               PRIu64 "\n", have.series, have.metrics, have.labels, have.label_values,
               have.index_sets, have.index_ids, want.series, want.metrics, want.labels,
               want.label_values, want.index_sets, want.index_ids);
        fails++;
    }

    return fails;
}

/* Number of data files that the MANIFEST of the database has. */
static size_t db_manifest_files(mdb_t *mdb)
{
    mdb_manifest_t manifest = {0};
    size_t num = SIZE_MAX;

    if (mdb_base_manifest(mdb->base, &manifest) == 0)
        num = manifest.data_num;
    mdb_manifest_reset(&manifest);

    return num;
}

/* Number of strips of all the data files of the database. */
static uint64_t db_strips(mdb_t *mdb)
{
    mdb_fileset_t *files = mdb_files_get(mdb);
    uint64_t strips = 0;

    for (size_t i = 0; (files != NULL) && (i < files->num); i++)
        strips += mdb_datafile_info(files->files[i]->file)->strips;
    mdb_fileset_unref(files);

    return strips;
}

/* The files of the flushes of a day are merged when they are six, and all
 * the files of the day an hour after it ends: the database answers the
 * same before and after every merge. */
DEF_TEST(merge)
{
    db_t db = {.flush_strips = 8};
    test_now = T0;
    OK(db_start(&db) == 0);

    int fails = 0;
    for (size_t n = 0; n < 30; n++)
        fails += db_register(&db, n) != 0 ? 1 : 0;
    EXPECT_EQ_INT(0, fails);

    uint64_t time = T0;
    for (size_t flush = 0; flush < 13; flush++) {
        for (size_t k = 0; k < 10; k++) {
            time += STEP;
            test_now = time;
            fails += (int)db_points(&db, 0, 30, time);
        }

        /* before the merge and after it */
        fails += mdb_flush(db.mdb) != 0 ? 1 : 0;
        fails += db_differ(&db, T0, time);
        fails += mdb_maintain(db.mdb) != 0 ? 1 : 0;
        fails += db_differ(&db, T0, time);

        if (flush == 4) {
            /* five flushes, of four files every one: they are not merged */
            EXPECT_EQ_INT(20, entries(db.io, "db/data/20200101"));
            EXPECT_EQ_UINT64(0, db_stats(db.mdb).merges);
        } else if (flush == 5) {
            EXPECT_EQ_STR("L1-00000001-00000006-0000.dat L1-00000001-00000006-0001.dat "
                          "L1-00000001-00000006-0002.dat L1-00000001-00000006-0003.dat",
                          names(db.io, "db/data/20200101"));
            EXPECT_EQ_UINT64(1, db_stats(db.mdb).merges);
            EXPECT_EQ_UINT64(4, db_stats(db.mdb).data_files);
            EXPECT_EQ_INT(4, db_manifest_files(db.mdb));
            /* a strip per series, and not six */
            EXPECT_EQ_UINT64(30, db_strips(db.mdb));
        } else if (flush == 10) {
            /* the merged ones, and five flushes more */
            EXPECT_EQ_INT(4 + 20, entries(db.io, "db/data/20200101"));
        } else if (flush == 11) {
            EXPECT_EQ_INT(8, entries(db.io, "db/data/20200101"));
            EXPECT_EQ_UINT64(2, db_stats(db.mdb).merges);
            EXPECT_EQ_UINT64(60, db_strips(db.mdb));
        }
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(12, entries(db.io, "db/data/20200101"));
    EXPECT_EQ_INT(0, entries(db.io, "db/tmp"));

    /* The day ends: an hour after it all its files are one, in four chunks */
    test_now = T0 + DAY + HOUR - 1;
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_INT(12, entries(db.io, "db/data/20200101"));

    test_now = T0 + DAY + HOUR;
    EXPECT_EQ_INT(0, db_differ(&db, T0, time));
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("L2-00000001-0000000d-0000.dat L2-00000001-0000000d-0001.dat "
                  "L2-00000001-0000000d-0002.dat L2-00000001-0000000d-0003.dat",
                  names(db.io, "db/data/20200101"));
    EXPECT_EQ_INT(0, db_differ(&db, T0, time));

    mdb_stats_t stats = db_stats(db.mdb);
    EXPECT_EQ_UINT64(3, stats.merges);
    EXPECT_EQ_UINT64(0, stats.merge_failures);
    EXPECT_EQ_UINT64(0, stats.merge_unknown);
    EXPECT_EQ_UINT64(4, stats.data_files);
    EXPECT_EQ_INT(4, db_manifest_files(db.mdb));
    EXPECT_EQ_UINT64(T0, stats.data_oldest);
    EXPECT_EQ_UINT64(30, db_strips(db.mdb));
    OK(stats.merge_bytes_read > 0);
    OK(stats.merge_bytes_written > 0);

    /* nothing more to do */
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_UINT64(3, db_stats(db.mdb).merges);

    /* it is the same database when it is opened again */
    OK(db_reopen(&db) == 0);
    EXPECT_EQ_INT(4, entries(db.io, "db/data/20200101"));
    EXPECT_EQ_INT(4, db_manifest_files(db.mdb));
    EXPECT_EQ_UINT64(4, db_stats(db.mdb).data_files);
    EXPECT_EQ_INT(0, entries(db.io, "db/tmp"));
    EXPECT_EQ_INT(0, db_differ(&db, T0, time));
    EXPECT_EQ_UINT64(T0, db_stats(db.mdb).data_oldest);
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_INT(4, entries(db.io, "db/data/20200101"));

    /* without disk there is nothing to do */
    OK(mdb_maintain(db.twin) == 0);
    OK(mdb_maintain(NULL) != 0);

    db_stop(&db);

    return 0;
}

/* The bytes of the data files of a level of the database. */
static uint64_t level_bytes(mdb_t *mdb, uint8_t level, size_t *num)
{
    mdb_fileset_t *files = mdb_files_get(mdb);
    uint64_t bytes = 0;

    *num = 0;
    for (size_t i = 0; (files != NULL) && (i < files->num); i++) {
        if (files->files[i]->data.level == level) {
            bytes += files->files[i]->data.size;
            (*num)++;
        }
    }
    mdb_fileset_unref(files);

    return bytes;
}

/* Points that come for a day that was merged: their files are merged with
 * it when they are enough, and not for a few points. */
DEF_TEST(late)
{
    enum { MANY = 60000 };
    db_t db = {0};
    test_now = T0 + DAY + 2 * HOUR;
    OK(db_start(&db) == 0);

    /* a day with many series, that is merged */
    int fails = 0;
    for (size_t n = 0; n < MANY; n++) {
        char host[32];
        label_set_t labels = {0};
        mdb_metric_id_t id = 0;

        snprintf(host, sizeof(host), "h%zu", n);
        label_set_add(&labels, true, "host", host);
        if ((mdb_register_metric(db.mdb, "many", &labels, STEP, &id) != 0) ||
            (mdb_insert_metric_id(db.mdb, id, T0 + HOUR, STEP,
                                  MDB_VALUE_GAUGE_FLOAT64((double)n)) != 0))
            fails++;
        label_set_reset(&labels);
    }
    EXPECT_EQ_INT(0, fails);
    OK(mdb_flush(db.mdb) == 0);
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("L2-00000001-00000001-0000.dat", names(db.io, "db/data/20200101"));

    /* Five flushes with points of that day of other series: they are few
     * bytes, and they stay as they are */
    size_t num = 0;
    uint64_t merged = level_bytes(db.mdb, 2, &num);
    EXPECT_EQ_INT(1, num);

    for (size_t n = 0; n < 5; n++) {
        OK1(db_register(&db, n) == 0, "register");
        OK1(db_point(&db, n, T0 + 2 * HOUR) == MDB_INSERT_OK, "point");
        OK1(mdb_flush(db.mdb) == 0, "flush");
        OK1(mdb_maintain(db.mdb) == 0, "maintain");
    }
    uint64_t late = level_bytes(db.mdb, 0, &num);
    EXPECT_EQ_INT(5, num);
    OK((late * MDB_MERGE_LATE_RATIO) < merged);
    EXPECT_EQ_UINT64(1, db_stats(db.mdb).merges);

    EXPECT_EQ_INT(MANY, db_series(db.mdb, "many", T0 + HOUR, T0 + HOUR, NULL));
    EXPECT_EQ_INT(5, db_all(db.mdb, T0 + 2 * HOUR, T0 + 2 * HOUR, NULL));

    /* the sixth one */
    OK(db_register(&db, 5) == 0);
    OK(db_point(&db, 5, T0 + 2 * HOUR) == MDB_INSERT_OK);
    OK(mdb_flush(db.mdb) == 0);
    EXPECT_EQ_INT(7, entries(db.io, "db/data/20200101"));
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("L2-00000001-00000007-0000.dat", names(db.io, "db/data/20200101"));
    EXPECT_EQ_UINT64(2, db_stats(db.mdb).merges);
    EXPECT_EQ_INT(MANY, db_series(db.mdb, "many", T0 + HOUR, T0 + HOUR, NULL));
    EXPECT_EQ_INT(6, db_all(db.mdb, T0 + 2 * HOUR, T0 + 2 * HOUR, NULL));
    EXPECT_EQ_UINT64(MANY + 6, db_strips(db.mdb));

    /* One with many bytes is merged alone: the points of half of the series */
    fails = 0;
    for (size_t n = 0; n < MANY / 2; n++) {
        if (mdb_insert_metric_id(db.mdb, (mdb_metric_id_t)(n + 1), T0 + 3 * HOUR, STEP,
                                 MDB_VALUE_GAUGE_FLOAT64(1.0)) != 0)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    OK(mdb_flush(db.mdb) == 0);
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("L2-00000001-00000008-0000.dat", names(db.io, "db/data/20200101"));
    EXPECT_EQ_UINT64(3, db_stats(db.mdb).merges);
    EXPECT_EQ_INT(MANY / 2, db_series(db.mdb, "many", T0 + 3 * HOUR, T0 + 3 * HOUR, NULL));

    db_stop(&db);

    return 0;
}

static uint64_t day_start(size_t day)
{
    return T0 + day * DAY;
}

/* The points of a day of the series from first: five of them, an hour
 * after the day starts, and a flush. */
static int db_day(db_t *db, size_t day, size_t first, size_t num)
{
    int fails = 0;

    for (size_t k = 0; k < 5; k++) {
        uint64_t time = day_start(day) + HOUR + k * STEP;
        test_now = time;
        fails += (int)db_points(db, first, num, time);
    }
    fails += mdb_flush(db->mdb) != 0 ? 1 : 0;

    return fails;
}

/* The retention by time: the partitions of its days and one more are kept,
 * and the series whose last point was in one that is deleted are removed. */
DEF_TEST(retention_time)
{
    db_t db = {.config = {.retention_time = 2 * DAY}};
    test_now = T0;
    OK(db_start(&db) == 0);

    /* Series from 0 to 9 with points every day; from 10 to 14 only the
     * first day; from 15 to 19 the first two ones; and the 20 never has a
     * point */
    for (size_t n = 0; n <= 20; n++)
        OK1(db_register(&db, n) == 0, "register");

    EXPECT_EQ_INT(0, db_day(&db, 0, 0, 20));
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_UINT64(0, db_stats(db.mdb).retention_floor);
    /* any old point is accepted: nothing was deleted */
    OK(db_register(&db, 21) == 0);
    EXPECT_EQ_INT(MDB_INSERT_OK, db_point(&db, 21, T0 - 30 * DAY));
    OK(mdb_flush(db.mdb) == 0);
    EXPECT_EQ_STR("20191202 20200101", names(db.io, "db/data"));
    /* the day of the points of the flush is the oldest one now */
    EXPECT_EQ_UINT64(T0 - 30 * DAY, db_stats(db.mdb).data_oldest);

    EXPECT_EQ_INT(0, db_day(&db, 1, 0, 10));
    EXPECT_EQ_INT(0, db_day(&db, 1, 15, 5));
    OK(mdb_maintain(db.mdb) == 0);
    /* Three partitions, the ones that are kept: a point before them would
     * be of the next one that is deleted */
    EXPECT_EQ_STR("20191202 20200101 20200102", names(db.io, "db/data"));
    EXPECT_EQ_UINT64(T0 - 30 * DAY, db_stats(db.mdb).retention_floor);
    EXPECT_EQ_INT(MDB_INSERT_EXPIRED, db_point(&db, 21, T0 - 60 * DAY));
    EXPECT_EQ_UINT64(1, mdb_rejected(db.mdb, MDB_INSERT_EXPIRED));
    EXPECT_EQ_UINT64(0, db_stats(db.mdb).partitions_deleted);
    EXPECT_EQ_UINT64(0, db_stats(db.mdb).series_removed);

    /* The third day: the old partition is deleted, and its series with it */
    EXPECT_EQ_INT(0, db_day(&db, 2, 0, 10));
    EXPECT_EQ_STR("20191202 20200101 20200102 20200103", names(db.io, "db/data"));
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("20200101 20200102 20200103", names(db.io, "db/data"));
    mdb_stats_t stats = db_stats(db.mdb);
    EXPECT_EQ_UINT64(1, stats.partitions_deleted);
    EXPECT_EQ_UINT64(1, stats.series_removed);
    EXPECT_EQ_UINT64(T0, stats.retention_floor);
    EXPECT_EQ_UINT64(T0, stats.data_oldest);
    EXPECT_EQ_UINT64(21, stats.series);
    EXPECT_EQ_INT(MDB_INSERT_UNKNOWN_ID, db_point(&db, 21, day_start(2) + HOUR));
    EXPECT_EQ_INT(MDB_INSERT_EXPIRED, db_point(&db, 0, T0 - 1));
    EXPECT_EQ_INT(0, db_differ(&db, T0, day_start(3)));

    /* The fourth day: the first one is deleted. The series that only had
     * points in it are removed, and the one that never had one: it was
     * added before the time that is kept. */
    EXPECT_EQ_INT(0, db_day(&db, 3, 0, 10));
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("20200102 20200103 20200104", names(db.io, "db/data"));
    EXPECT_EQ_INT(3, db_manifest_files(db.mdb));
    stats = db_stats(db.mdb);
    EXPECT_EQ_UINT64(3, stats.data_files);
    EXPECT_EQ_UINT64(2, stats.partitions_deleted);
    EXPECT_EQ_UINT64(1 + 6, stats.series_removed);
    EXPECT_EQ_UINT64(15, stats.series);
    EXPECT_EQ_UINT64(day_start(1), stats.retention_floor);
    EXPECT_EQ_UINT64(day_start(1), stats.data_oldest);

    /* the index is the one of the series that are left: from 0 to 9, and
     * from 15 to 19 */
    bool live[22] = {false};
    for (size_t n = 0; n < 20; n++)
        live[n] = (n < 10) || (n >= 15);
    EXPECT_EQ_INT(0, db_index_differ(&db, 22, live));

    for (size_t n = 10; n < 15; n++)
        OK1(db_point(&db, n, test_now) == MDB_INSERT_UNKNOWN_ID, "a series that was removed");
    EXPECT_EQ_INT(MDB_INSERT_UNKNOWN_ID, db_point(&db, 20, test_now));
    EXPECT_EQ_INT(MDB_INSERT_OK, db_point(&db, 15, test_now));
    EXPECT_EQ_INT(MDB_INSERT_EXPIRED, db_point(&db, 0, day_start(1) - 1));

    /* the points of the day that was deleted are not read, and the ones of
     * the other days are */
    EXPECT_EQ_INT(0, db_all(db.mdb, T0, day_start(1) - 1, NULL));
    EXPECT_EQ_INT(15, db_all(db.mdb, day_start(1), day_start(2), NULL));
    /* the last day has a point that the database in memory does not have */
    EXPECT_EQ_INT(0, db_differ(&db, day_start(1) + STEP, day_start(3)));

    /* no selector finds the series that were removed, and their names and
     * values are not in the index */
    stats = db_stats(db.mdb);
    EXPECT_EQ_UINT64(3, stats.metrics);
    metric_match_t match = {0};
    OK(metric_match_unmarshal(&match, "{host=\"h12\"}") == 0);
    int error = 0;
    mql_timeseries_set_t *set = mdb_fetch_range(db.mdb, NULL, MQL_CF_LAST, 0, &match, STEP, 0,
                                                T0, day_start(4), HOUR, &error);
    EXPECT_EQ_INT(0, error);
    OK((set == NULL) || (set->num == 0));
    mql_timeseries_set_free(set);
    metric_match_reset(&match);

    /* A series that is registered again is a new one, with another ID */
    mdb_metric_id_t old = db.ids[12];
    OK(db_register(&db, 12) == 0);
    OK(db.ids[12] > old);
    OK(db.ids[12] > db.ids[21]);
    EXPECT_EQ_INT(MDB_INSERT_OK, db_point(&db, 12, test_now));

    /* The database is opened again: the series that were removed are not
     * there, and the retention is the same after its first run */
    OK(db_reopen(&db) == 0);
    EXPECT_EQ_UINT64(16, db_stats(db.mdb).series);
    EXPECT_EQ_UINT64(0, db_stats(db.mdb).retention_floor);
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_UINT64(day_start(1), db_stats(db.mdb).retention_floor);
    EXPECT_EQ_UINT64(0, db_stats(db.mdb).series_removed);
    EXPECT_EQ_INT(MDB_INSERT_UNKNOWN_ID, db_point(&db, 20, test_now));
    EXPECT_EQ_INT(MDB_INSERT_EXPIRED, db_point(&db, 0, day_start(1) - 1));
    /* the last day has points that the database in memory does not have */
    EXPECT_EQ_INT(0, db_differ(&db, day_start(1) + STEP, day_start(3)));
    EXPECT_EQ_STR("20200102 20200103 20200104", names(db.io, "db/data"));

    /* A database that is stopped keeps what it has: a month later nothing
     * is deleted, until the new days have data */
    test_now = day_start(3) + 30 * DAY;
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("20200102 20200103 20200104", names(db.io, "db/data"));
    EXPECT_EQ_UINT64(15 + 1, db_stats(db.mdb).series);

    db_stop(&db);

    return 0;
}

/* The retention by the bytes of the directory, and by the free space of
 * its file system. */
DEF_TEST(retention_size)
{
    db_t db = {0};
    test_now = T0;
    OK(db_start(&db) == 0);

    for (size_t n = 0; n < 10; n++)
        OK1(db_register(&db, n) == 0, "register");
    for (size_t day = 0; day < 5; day++)
        OK1(db_day(&db, day, 0, 10) == 0, "day");
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("20200101 20200102 20200103 20200104 20200105", names(db.io, "db/data"));

    uint64_t bytes = db_stats(db.mdb).data_bytes;
    uint64_t day_bytes = bytes / 5;
    OK(bytes > 0);

    /* The same database with a limit: three days of data, and the bytes of
     * its WAL and of its catalog, that are less than a day of it */
    OK(mdb_shutdown(db.mdb) == 0);
    mdb_free(db.mdb);
    db.config.retention_size = 4 * day_bytes - 1;
    db.mdb = db_open(&db, db.io);
    OK(db.mdb != NULL);

    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("20200103 20200104 20200105", names(db.io, "db/data"));
    mdb_stats_t stats = db_stats(db.mdb);
    EXPECT_EQ_UINT64(2, stats.partitions_deleted);
    EXPECT_EQ_UINT64(day_start(2), stats.retention_floor);
    EXPECT_EQ_UINT64(day_start(2), stats.data_oldest);
    EXPECT_EQ_UINT64(3 * day_bytes, stats.data_bytes);
    EXPECT_EQ_INT(MDB_INSERT_EXPIRED, db_point(&db, 0, day_start(2) - 1));
    EXPECT_EQ_INT(0, db_differ(&db, day_start(2) + STEP, day_start(5)));
    /* the series are the same ones: all of them have points that are kept */
    EXPECT_EQ_UINT64(10, stats.series);

    /* A limit that is less than the day of now: all the other ones are
     * deleted, and it is not */
    OK(mdb_shutdown(db.mdb) == 0);
    mdb_free(db.mdb);
    db.config.retention_size = 1;
    db.mdb = db_open(&db, db.io);
    OK(db.mdb != NULL);
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("20200105", names(db.io, "db/data"));
    EXPECT_EQ_INT(0, db_differ(&db, day_start(4) + STEP, day_start(5)));
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("20200105", names(db.io, "db/data"));

    /* The free space: with less than the one that is asked for the oldest
     * partition is deleted, also without another retention */
    OK(mdb_shutdown(db.mdb) == 0);
    mdb_free(db.mdb);
    db.config.retention_size = 0;
    db.config.min_free_space = 1000000;
    db.mdb = db_open(&db, db.io);
    OK(db.mdb != NULL);

    for (size_t day = 5; day < 8; day++)
        OK1(db_day(&db, day, 0, 10) == 0, "day");
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("20200105 20200106 20200107 20200108", names(db.io, "db/data"));

    mdb_io_mem_set_free_space(db.io, 1000000 - 1);
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("20200106 20200107 20200108", names(db.io, "db/data"));
    EXPECT_EQ_UINT64(day_start(5), db_stats(db.mdb).retention_floor);

    /* without room for a day more, two of them */
    mdb_io_mem_set_free_space(db.io, 1000000 - day_bytes - 1);
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("20200108", names(db.io, "db/data"));
    EXPECT_EQ_INT(0, db_differ(&db, day_start(7) + STEP, day_start(8)));

    /* and the one of now is kept */
    mdb_io_mem_set_free_space(db.io, 0);
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("20200108", names(db.io, "db/data"));

    db_stop(&db);

    return 0;
}

/* A series that is deleted: nobody finds it, its ID is not known, and its
 * strips are not in the files that a merge writes. */
DEF_TEST(delete)
{
    db_t db = {0};
    test_now = T0;
    OK(db_start(&db) == 0);

    for (size_t n = 0; n < 24; n++)
        OK1(db_register(&db, n) == 0, "register");

    uint64_t time = T0;
    for (size_t flush = 0; flush < 3; flush++) {
        for (size_t k = 0; k < 5; k++) {
            time += STEP;
            test_now = time;
            OK1(db_points(&db, 0, 24, time) == 0, "points");
        }
        OK1(mdb_flush(db.mdb) == 0, "flush");
    }
    EXPECT_EQ_UINT64(72, db_strips(db.mdb));

    /* a list with series that are deleted */
    mdb_value_type_t types[4] = {MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_VALUE_TYPE_GAUGE_FLOAT64,
                                 MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_VALUE_TYPE_GAUGE_FLOAT64};
    mdb_metric_id_t list_ids[4] = {db.ids[0], db.ids[1], db.ids[2], db.ids[3]};
    mdb_list_t *list = NULL;
    OK(mdb_list_create(db.mdb, 4, list_ids, types, STEP, &list) == 0);

    /* one series, by its name and its labels */
    char metric[32];
    label_set_t labels = {0};
    series_name(1, metric, sizeof(metric), &labels);
    OK(mdb_delete_metric(db.mdb, metric, &labels) == 0);
    OK(mdb_delete_metric(db.twin, metric, &labels) == 0);
    /* it is not there anymore: nothing is done */
    OK(mdb_delete_metric(db.mdb, metric, &labels) == 0);
    OK(mdb_delete_metric(db.mdb, "nothing", &labels) == 0);
    OK(mdb_delete_metric(db.mdb, NULL, &labels) != 0);
    OK(mdb_delete_metric(NULL, metric, &labels) != 0);
    label_set_reset(&labels);

    mdb_stats_t stats = db_stats(db.mdb);
    EXPECT_EQ_UINT64(23, stats.series);
    EXPECT_EQ_UINT64(1, stats.series_removed);
    EXPECT_EQ_UINT64(23, db_stats(db.twin).series);
    EXPECT_EQ_INT(MDB_INSERT_UNKNOWN_ID, db_point(&db, 1, time + STEP));
    EXPECT_EQ_INT(0, db_differ(&db, T0, time));
    EXPECT_EQ_INT(23, db_all(db.mdb, T0, time, NULL));

    /* The series that match: with a selector that the index resolves, and
     * with one that it does not */
    metric_match_t match = {0};
    OK(metric_match_unmarshal(&match, "m2{dev=\"sda\"}") == 0);
    OK(mdb_delete_metric_match(db.mdb, &match) == 0);
    OK(mdb_delete_metric_match(db.twin, &match) == 0);
    metric_match_reset(&match);
    /* 2, 8, 14 and 20 */
    EXPECT_EQ_UINT64(19, db_stats(db.mdb).series);

    OK(metric_match_unmarshal(&match, "m1{host!=\"h4\"}") == 0);
    OK(mdb_delete_metric_match(db.mdb, &match) == 0);
    OK(mdb_delete_metric_match(db.twin, &match) == 0);
    /* nothing matches now */
    OK(mdb_delete_metric_match(db.mdb, &match) == 0);
    OK(mdb_delete_metric_match(db.mdb, NULL) != 0);
    OK(mdb_delete_metric_match(NULL, &match) != 0);
    metric_match_reset(&match);
    /* 7, 10, 13, 16, 19 and 22 */
    stats = db_stats(db.mdb);
    EXPECT_EQ_UINT64(13, stats.series);
    EXPECT_EQ_UINT64(11, stats.series_removed);
    EXPECT_EQ_UINT64(13, db_stats(db.twin).series);
    EXPECT_EQ_INT(0, db_differ(&db, T0, time));

    /* the reverse index is the one of the series that are left */
    bool live[24];
    for (size_t n = 0; n < 24; n++)
        live[n] = (n != 1) && !(((n % 3) == 2) && ((n % 2) == 0)) &&
                  !(((n % 3) == 1) && (n != 4));
    EXPECT_EQ_INT(0, db_index_differ(&db, 24, live));

    /* The database is killed: the series that were removed are in its WAL,
     * and they are not there when it is opened */
    OK(mdb_sync(db.mdb) == 0);
    mdb_io_t *killed = mdb_io_mem_clone(db.io);
    OK(killed != NULL);
    mdb_t *after = db_open(&db, killed);
    OK(after != NULL);
    EXPECT_EQ_UINT64(13, db_stats(after).series);
    EXPECT_EQ_INT(13, db_all(after, T0, time, NULL));
    EXPECT_EQ_INT(11, after->removed.num);
    mdb_value_t gone_value = MDB_VALUE_GAUGE_FLOAT64(1.0);
    uint64_t gone_time = time + STEP;
    uint8_t gone = MDB_INSERT_OK;
    OK(mdb_insert_batch(after, 1, &db.ids[2], &gone_time, &gone_value, STEP, &gone, NULL) == 0);
    EXPECT_EQ_INT(MDB_INSERT_UNKNOWN_ID, gone);
    mdb_free(after);
    mdb_io_mem_free(killed);

    /* the points of the list: the ones of the series that are left */
    mdb_point_value_t values[4] = {{.float64 = 1.0}, {.float64 = 2.0}, {.float64 = 3.0},
                                   {.float64 = 4.0}};
    uint8_t results[4] = {0};
    time += STEP;
    test_now = time;
    OK(mdb_insert_list(db.mdb, list, time, values, results, NULL) == 0);
    EXPECT_EQ_INT(MDB_INSERT_OK, results[0]);
    EXPECT_EQ_INT(MDB_INSERT_UNKNOWN_ID, results[1]);
    EXPECT_EQ_INT(MDB_INSERT_UNKNOWN_ID, results[2]);
    EXPECT_EQ_INT(MDB_INSERT_OK, results[3]);
    mdb_list_free(db.mdb, list);

    /* A series that is registered again is a new one, without the points
     * of the one that was deleted */
    mdb_metric_id_t old = db.ids[1];
    OK(db_register(&db, 1) == 0);
    OK(db.ids[1] > db.ids[23]);
    OK(db.ids[1] != old);
    EXPECT_EQ_INT(0, db_series(db.mdb, "{host=\"h1\"}", T0, time, NULL));
    EXPECT_EQ_INT(MDB_INSERT_OK, db_point(&db, 1, time));
    EXPECT_EQ_INT(1, db_series(db.mdb, "{host=\"h1\"}", T0, time, NULL));

    /* The files have the strips of the series that were deleted. The
     * database is opened again, and it writes its catalog again: it still
     * knows which ones they are */
    EXPECT_EQ_UINT64(72, db_strips(db.mdb));
    OK(db_reopen(&db) == 0);
    EXPECT_EQ_UINT64(14, db_stats(db.mdb).series);
    EXPECT_EQ_INT(11, db.mdb->removed.num);

    pthread_rwlock_rdlock(&db.mdb->lock_index);
    EXPECT_EQ_INT(0, mdb_catalog_rewrite(db.mdb));
    pthread_rwlock_unlock(&db.mdb->lock_index);
    OK(db_reopen(&db) == 0);
    EXPECT_EQ_UINT64(14, db_stats(db.mdb).series);
    EXPECT_EQ_INT(11, db.mdb->removed.num);

    /* A merge does not write them: the day ends */
    test_now = T0 + DAY + HOUR;
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_INT(1, entries(db.io, "db/data/20200101"));
    stats = db_stats(db.mdb);
    EXPECT_EQ_UINT64(1, stats.merges);
    EXPECT_EQ_UINT64(0, stats.merge_unknown);
    EXPECT_EQ_UINT64(14, db_strips(db.mdb));
    EXPECT_EQ_INT(14, db_all(db.mdb, T0, time, NULL));

    /* and when no file has their strips they are forgotten */
    OK(db_reopen(&db) == 0);
    EXPECT_EQ_INT(0, db.mdb->removed.num);
    EXPECT_EQ_UINT64(14, db_stats(db.mdb).series);

    db_stop(&db);

    return 0;
}

/* A query that is reading the files of a day that the retention deletes:
 * they are deleted when it ends, and their directory after it. */
DEF_TEST(held)
{
    db_t db = {.config = {.retention_time = DAY}};
    test_now = T0;
    OK(db_start(&db) == 0);

    for (size_t n = 0; n < 6; n++)
        OK1(db_register(&db, n) == 0, "register");
    EXPECT_EQ_INT(0, db_day(&db, 0, 0, 6));
    EXPECT_EQ_INT(0, db_day(&db, 1, 0, 6));

    /* what a query has while it reads */
    mdb_fileset_t *held = mdb_files_get(db.mdb);
    OK(held != NULL);
    EXPECT_EQ_INT(2, held->num);

    EXPECT_EQ_INT(0, db_day(&db, 2, 0, 6));
    OK(mdb_maintain(db.mdb) == 0);

    /* the database does not have the day, and its file is still there */
    EXPECT_EQ_UINT64(1, db_stats(db.mdb).partitions_deleted);
    EXPECT_EQ_UINT64(2, db_stats(db.mdb).data_files);
    EXPECT_EQ_INT(2, db_manifest_files(db.mdb));
    EXPECT_EQ_STR("20200101 20200102 20200103", names(db.io, "db/data"));
    EXPECT_EQ_INT(1, entries(db.io, "db/data/20200101"));
    EXPECT_EQ_INT(0, db_all(db.mdb, T0, day_start(1) - 1, NULL));

    /* the query reads it to its end */
    mdb_fileset_read_t read_points = {0};
    const mdb_index_metric_t *m = NULL;
    pthread_rwlock_rdlock(&db.mdb->lock_index);
    m = mdb_index_find_id(&db.mdb->index, db.ids[0]);
    uint32_t metric = m != NULL ? m->metric : 0;
    pthread_rwlock_unlock(&db.mdb->lock_index);
    EXPECT_EQ_INT(0, mdb_fileset_read(held, metric, db.ids[0], T0, day_start(1), UINT64_MAX, 0,
                                      UINT64_MAX, 0, &read_points));
    EXPECT_EQ_INT(5, read_points.num);
    mdb_fileset_read_destroy(&read_points);

    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("20200101 20200102 20200103", names(db.io, "db/data"));

    /* it ends: the file is deleted, and the next run deletes its directory */
    mdb_fileset_unref(held);
    EXPECT_EQ_INT(0, entries(db.io, "db/data/20200101"));
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("20200102 20200103", names(db.io, "db/data"));
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("20200102 20200103", names(db.io, "db/data"));

    db_stop(&db);

    return 0;
}

/* The catalog is written again when it has more series that were removed
 * than series: it does not grow forever. */
DEF_TEST(compact)
{
    enum { GONE = 1100, LEFT = 40 };
    db_t db = {0};
    test_now = T0;
    OK(db_start(&db) == 0);
    mdb_free(db.twin);
    db.twin = NULL;

    int fails = 0;
    for (size_t n = 0; n < (GONE + LEFT); n++) {
        char host[32];
        label_set_t labels = {0};
        mdb_metric_id_t id = 0;

        snprintf(host, sizeof(host), "h%zu", n);
        label_set_add(&labels, true, "group", n < GONE ? "gone" : "left");
        label_set_add(&labels, true, "host", host);
        if ((mdb_register_metric(db.mdb, "compact", &labels, STEP, &id) != 0) ||
            (mdb_insert_metric_id(db.mdb, id, T0 + STEP, STEP,
                                  MDB_VALUE_GAUGE_FLOAT64((double)n)) != 0))
            fails++;
        label_set_reset(&labels);
    }
    EXPECT_EQ_INT(0, fails);
    OK(mdb_flush(db.mdb) == 0);
    EXPECT_EQ_STR("00000001-0.cat 00000001-1.cat", names(db.io, "db/catalog"));

    metric_match_t match = {0};
    OK(metric_match_unmarshal(&match, "compact{group=\"gone\"}") == 0);
    OK(mdb_delete_metric_match(db.mdb, &match) == 0);
    metric_match_reset(&match);
    EXPECT_EQ_UINT64(LEFT, db_stats(db.mdb).series);
    EXPECT_EQ_UINT64(GONE, db.mdb->catalog_removals);

    /* The files have the strips of the series that were removed: the
     * catalog has to say that they were, and it is not written again */
    test_now = T0 + 2 * STEP;
    OK(mdb_flush(db.mdb) == 0);
    EXPECT_EQ_STR("00000001-0.cat 00000001-1.cat", names(db.io, "db/catalog"));

    /* the day is merged, without them, and the database is opened again:
     * no file has them */
    test_now = T0 + DAY + HOUR;
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_UINT64(LEFT, db_strips(db.mdb));
    OK(db_reopen(&db) == 0);
    EXPECT_EQ_INT(0, db.mdb->removed.num);
    EXPECT_EQ_UINT64(GONE, db.mdb->catalog_removals);
    EXPECT_EQ_STR("00000001-0.cat 00000001-1.cat", names(db.io, "db/catalog"));

    uint64_t size = 0;
    mdb_io_file_t *file = NULL;
    OK(mdb_io_open(db.io, "db/catalog/00000001-0.cat", 0, &file) == 0);
    OK(mdb_io_size(file, &size) == 0);
    mdb_io_close(file);

    /* the next flush writes the catalog again, with the series that are left */
    OK(mdb_flush(db.mdb) == 0);
    EXPECT_EQ_STR("00000002-0.cat 00000002-1.cat", names(db.io, "db/catalog"));
    EXPECT_EQ_UINT64(0, db.mdb->catalog_removals);

    uint64_t compacted = 0;
    OK(mdb_io_open(db.io, "db/catalog/00000002-0.cat", 0, &file) == 0);
    OK(mdb_io_size(file, &compacted) == 0);
    mdb_io_close(file);
    OK(compacted * 4 < size);

    /* and it is the one that is read */
    OK(db_reopen(&db) == 0);
    EXPECT_EQ_UINT64(LEFT, db_stats(db.mdb).series);
    EXPECT_EQ_UINT64(0, db.mdb->catalog_removals);
    EXPECT_EQ_INT(LEFT, db_series(db.mdb, "compact", T0 + STEP, T0 + STEP, NULL));
    OK(mdb_flush(db.mdb) == 0);
    EXPECT_EQ_STR("00000002-0.cat 00000002-1.cat", names(db.io, "db/catalog"));

    db_stop(&db);

    return 0;
}

/* The rules of the times of the points: the future, and the limits of the
 * series. */
DEF_TEST(rules)
{
    db_t db = {.config = {.max_series = 6, .max_label_length = 12}};
    test_now = T0 + HOUR;
    OK(db_start(&db) == 0);

    for (size_t n = 0; n < 4; n++)
        OK1(db_register(&db, n) == 0, "register");

    /* ten minutes after the clock, and not more */
    EXPECT_EQ_INT(MDB_INSERT_OK, db_point(&db, 0, test_now));
    EXPECT_EQ_INT(MDB_INSERT_OK, db_point(&db, 0, test_now + 10 * MINUTE));
    EXPECT_EQ_INT(MDB_INSERT_FUTURE, db_point(&db, 0, test_now + 10 * MINUTE + 1));
    EXPECT_EQ_INT(MDB_INSERT_FUTURE, db_point(&db, 1, test_now + 400 * DAY));
    EXPECT_EQ_UINT64(2, mdb_rejected(db.mdb, MDB_INSERT_FUTURE));
    /* the other ways of inserting */
    EXPECT_EQ_INT(ERANGE, mdb_insert_metric_id(db.mdb, db.ids[1], test_now + HOUR, STEP,
                                               MDB_VALUE_GAUGE_FLOAT64(1.0)));
    EXPECT_EQ_INT(0, mdb_insert_metric_id(db.mdb, db.ids[1], test_now, STEP,
                                          MDB_VALUE_GAUGE_FLOAT64(1.0)));
    label_set_t labels = {0};
    char metric[32];
    series_name(2, metric, sizeof(metric), &labels);
    EXPECT_EQ_INT(ERANGE, mdb_insert_metric(db.mdb, metric, &labels, test_now + HOUR, STEP,
                                            MDB_VALUE_GAUGE_FLOAT64(1.0)));
    EXPECT_EQ_INT(0, mdb_insert_metric(db.mdb, metric, &labels, test_now, STEP,
                                       MDB_VALUE_GAUGE_FLOAT64(1.0)));
    label_set_reset(&labels);
    EXPECT_EQ_UINT64(4, mdb_rejected(db.mdb, MDB_INSERT_FUTURE));

    /* without disk only the last point of the series is looked at */
    mdb_value_t value = MDB_VALUE_GAUGE_FLOAT64(1.0);
    uint64_t future = test_now + 400 * DAY;
    uint8_t res = MDB_INSERT_ERROR;
    OK(mdb_insert_batch(db.twin, 1, &db.twin_ids[3], &future, &value, STEP, &res, NULL) == 0);
    EXPECT_EQ_INT(MDB_INSERT_OK, res);

    /* The limit of the series: the ones that the database has */
    OK(db_register(&db, 4) == 0);
    OK(db_register(&db, 5) == 0);
    EXPECT_EQ_INT(ENOSPC, db_register(&db, 6));
    EXPECT_EQ_INT(0, db.ids[6]);
    EXPECT_EQ_UINT64(1, db_stats(db.mdb).series_rejected);
    /* one that it has is found */
    OK(db_register(&db, 3) == 0);
    /* a point of a series that is not added is not stored */
    series_name(7, metric, sizeof(metric), &labels);
    OK(mdb_insert_metric(db.mdb, metric, &labels, test_now, STEP,
                         MDB_VALUE_GAUGE_FLOAT64(1.0)) != 0);
    EXPECT_EQ_UINT64(2, db_stats(db.mdb).series_rejected);
    EXPECT_EQ_UINT64(6, db_stats(db.mdb).series);

    label_set_reset(&labels);

    /* with one less there is room for another one */
    OK(db_delete(&db, 7) == 0);
    OK(db_delete(&db, 5) == 0);
    OK(db_register(&db, 6) == 0);
    EXPECT_EQ_UINT64(6, db_stats(db.mdb).series);

    /* The limit of the names and of the values: 12 bytes */
    OK(db_delete(&db, 0) == 0);
    mdb_metric_id_t id = 0;
    OK(label_set_add(&labels, true, "host", "a-long-value") == 0);
    EXPECT_EQ_INT(0, mdb_register_metric(db.mdb, "metric_of_12", &labels, STEP, &id));
    OK(id != 0);
    label_set_reset(&labels);

    OK(db_delete(&db, 1) == 0);
    uint64_t rejected = db_stats(db.mdb).series_rejected;
    OK(label_set_add(&labels, true, "host", "a-long-value1") == 0);
    EXPECT_EQ_INT(ENOSPC, mdb_register_metric(db.mdb, "metric", &labels, STEP, &id));
    label_set_reset(&labels);
    OK(label_set_add(&labels, true, "a_long_label1", "v") == 0);
    EXPECT_EQ_INT(ENOSPC, mdb_register_metric(db.mdb, "metric", &labels, STEP, &id));
    EXPECT_EQ_INT(ENOSPC, mdb_register_metric(db.mdb, "metric_of_13_", NULL, STEP, &id));
    label_set_reset(&labels);
    EXPECT_EQ_UINT64(rejected + 3, db_stats(db.mdb).series_rejected);

    db_stop(&db);

    /* another tolerance of the future */
    db = (db_t){.config = {.future_tolerance = 2 * HOUR}};
    test_now = T0 + HOUR;
    OK(db_start(&db) == 0);
    OK(db_register(&db, 0) == 0);
    EXPECT_EQ_INT(MDB_INSERT_OK, db_point(&db, 0, test_now + 2 * HOUR));
    EXPECT_EQ_INT(MDB_INSERT_FUTURE, db_point(&db, 0, test_now + 2 * HOUR + 1));
    db_stop(&db);

    return 0;
}

/* The clock goes back: the last points of the series are in the future.
 * The series forget them when they are in a data file, and they get the
 * points of the new times. */
DEF_TEST(clock)
{
    db_t db = {0};
    test_now = T0 + 6 * HOUR;
    OK(db_start(&db) == 0);
    mdb_free(db.twin);
    db.twin = NULL;

    for (size_t n = 0; n < 6; n++)
        OK1(db_register(&db, n) == 0, "register");

    uint64_t time = T0 + 6 * HOUR;
    for (size_t k = 0; k < 20; k++) {
        time += STEP;
        test_now = time;
        OK1(db_points(&db, 0, 6, time) == 0, "points");
    }
    uint64_t ahead = time;

    /* Two hours back. A point before the last one is late if the last one
     * is not in the future: only the tolerance back */
    test_now = ahead - 5 * MINUTE;
    EXPECT_EQ_INT(MDB_INSERT_LATE, db_point(&db, 0, test_now));

    test_now = ahead - 2 * HOUR;
    /* the points are not in a file: they are sent again later */
    EXPECT_EQ_INT(MDB_INSERT_RETRY, db_point(&db, 0, test_now));
    EXPECT_EQ_INT(6, db_points(&db, 0, 6, test_now));
    EXPECT_EQ_UINT64(7, mdb_rejected(db.mdb, MDB_INSERT_RETRY));
    EXPECT_EQ_UINT64(0, db_stats(db.mdb).clock_resets);

    /* after a flush they are accepted */
    OK(mdb_flush(db.mdb) == 0);
    EXPECT_EQ_INT(0, db_points(&db, 0, 5, test_now));
    EXPECT_EQ_UINT64(5, db_stats(db.mdb).clock_resets);
    /* and after them the rules are the ones of always */
    EXPECT_EQ_INT(MDB_INSERT_LATE, db_point(&db, 0, test_now - 1));
    EXPECT_EQ_INT(MDB_INSERT_OK, db_point(&db, 0, test_now + STEP));
    EXPECT_EQ_UINT64(5, db_stats(db.mdb).clock_resets);

    /* The new points are read. The ones that the series had are in the
     * future: they are in the files, for when the clock gets there. */
    size_t values = 0;
    EXPECT_EQ_INT(5, db_all(db.mdb, test_now, test_now, &values));
    EXPECT_EQ_INT(5, values);
    EXPECT_EQ_INT(5, db_all(db.mdb, test_now - HOUR, test_now + STEP, &values));
    EXPECT_EQ_INT(6, values);

    /* The database is killed: the points that were accepted after the jump
     * are in its WAL, and they are there when it is opened */
    mdb_io_t *killed = mdb_io_mem_clone(db.io);
    OK(killed != NULL);
    uint64_t jump = test_now;
    mdb_t *after = db_open(&db, killed);
    OK(after != NULL);
    EXPECT_EQ_INT(5, db_all(after, jump, jump, &values));
    EXPECT_EQ_INT(1, db_series(after, "{host=\"h0\"}", jump + STEP, jump + STEP, &values));

    /* The series 5 did not get a point after the jump. In the database that
     * was opened its last point, that is the one of the files, is in the
     * future, and it has nothing in memory: it forgets it at once */
    mdb_value_t value = MDB_VALUE_GAUGE_FLOAT64(5.0);
    uint8_t res = MDB_INSERT_ERROR;
    OK(mdb_insert_batch(after, 1, &db.ids[5], &jump, &value, STEP, &res, NULL) == 0);
    EXPECT_EQ_INT(MDB_INSERT_OK, res);
    EXPECT_EQ_UINT64(1, db_stats(after).clock_resets);
    EXPECT_EQ_INT(6, db_all(after, jump, jump, &values));
    OK(mdb_shutdown(after) == 0);
    mdb_free(after);
    mdb_io_mem_free(killed);

    /* The points of both times are in the files of the day: a merge sorts
     * them, and they are read the same. A day later the series have nothing
     * in memory, and all their points are read from the files: also the
     * ones that were in the future. */
    OK(mdb_flush(db.mdb) == 0);
    test_now = T0 + DAY + HOUR;
    OK(mdb_flush(db.mdb) == 0);
    EXPECT_EQ_UINT64(6, db_stats(db.mdb).series_released);
    size_t before_values = 0;
    uint64_t before = db_state(db.mdb, T0, T0 + 8 * HOUR, &before_values);
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_INT(1, entries(db.io, "db/data/20200101"));
    EXPECT_EQ_UINT64(1, db_stats(db.mdb).merges);
    size_t after_values = 0;
    uint64_t merged = db_state(db.mdb, T0, T0 + 8 * HOUR, &after_values);
    OK(before != UINT64_MAX);
    EXPECT_EQ_UINT64(before, merged);
    EXPECT_EQ_INT(before_values, after_values);
    /* 20 points of 6 series before the jump, one of 5 series and one more
     * of a series after it */
    EXPECT_EQ_INT(120 + 5 + 1, after_values);

    db_stop(&db);

    return 0;
}

/* A series that does not get points leaves the memory of its points, and
 * it is read from the files. */
DEF_TEST(release)
{
    db_t db = {0};
    test_now = T0 + HOUR;
    OK(db_start(&db) == 0);

    for (size_t n = 0; n < 10; n++)
        OK1(db_register(&db, n) == 0, "register");

    uint64_t time = T0 + HOUR;
    for (size_t k = 0; k < 300; k++) {
        time += STEP;
        test_now = time;
        OK1(db_points(&db, 0, 10, time) == 0, "points");
    }
    OK(mdb_flush(db.mdb) == 0);
    mdb_stats_t stats = db_stats(db.mdb);
    EXPECT_EQ_UINT64(0, stats.series_released);
    OK(stats.blocks >= 10);

    /* Half of the series go on, and the other ones do not: 40 minutes
     * later, two flushes, they have nothing in memory */
    uint64_t idle = time;
    for (size_t k = 0; k < 41; k++) {
        time += STEP;
        test_now = time;
        OK1(db_points(&db, 0, 5, time) == 0, "points");
        if (k == 20) {
            OK(mdb_flush(db.mdb) == 0);
            EXPECT_EQ_UINT64(0, db_stats(db.mdb).series_released);
        }
    }
    uint64_t blocks = db_stats(db.mdb).blocks;
    OK(mdb_flush(db.mdb) == 0);
    stats = db_stats(db.mdb);
    EXPECT_EQ_UINT64(5, stats.series_released);
    OK(stats.blocks < blocks);

    pthread_rwlock_rdlock(&db.mdb->lock_index);
    for (size_t n = 0; n < 10; n++) {
        const mdb_index_metric_t *m = mdb_index_find_id(&db.mdb->index, db.ids[n]);
        OK1(m != NULL, "series");
        if (m == NULL)
            continue;
        const mdb_memory_entry_t *entry = m->sid.entry;
        if (n < 5) {
            OK1(entry->blocks_num > 0, "blocks of a series with points");
        } else {
            OK1((entry->blocks_num == 0) && (entry->head == NULL) && (entry->head_num == 0),
                "nothing in memory");
            OK1(entry->last_time == idle, "its last time");
        }
    }
    pthread_rwlock_unlock(&db.mdb->lock_index);

    /* it is done once */
    OK(mdb_flush(db.mdb) == 0);
    EXPECT_EQ_UINT64(5, db_stats(db.mdb).series_released);

    /* their points are read, and the rules are the same for them */
    EXPECT_EQ_INT(0, db_differ(&db, T0 + HOUR, time));
    EXPECT_EQ_INT(MDB_INSERT_LATE, db_point(&db, 7, idle - 1));
    EXPECT_EQ_INT(0, db_points(&db, 5, 5, time));
    EXPECT_EQ_INT(0, db_differ(&db, T0 + HOUR, time));
    OK(mdb_flush(db.mdb) == 0);
    EXPECT_EQ_INT(0, db_differ(&db, T0 + HOUR, time));

    db_stop(&db);

    return 0;
}

/* A data file that is damaged is set aside when it is merged, and the
 * other ones are merged without it. And a merge that has no room. */
DEF_TEST(damaged)
{
    db_t db = {0};
    test_now = T0;
    OK(db_start(&db) == 0);

    for (size_t n = 0; n < 12; n++)
        OK1(db_register(&db, n) == 0, "register");

    uint64_t time = T0;
    for (size_t flush = 0; flush < 6; flush++) {
        for (size_t k = 0; k < 5; k++) {
            time += STEP;
            test_now = time;
            OK1(db_points(&db, 0, 12, time) == 0, "points");
        }
        OK1(mdb_flush(db.mdb) == 0, "flush");
    }
    EXPECT_EQ_INT(6, entries(db.io, "db/data/20200101"));

    /* no room for the merge: the files stay as they are, and it is not an
     * error */
    mdb_io_mem_set_free_space(db.io, 1000);
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_INT(6, entries(db.io, "db/data/20200101"));
    EXPECT_EQ_UINT64(0, db_stats(db.mdb).merges);
    EXPECT_EQ_INT(0, db_differ(&db, T0, time));
    mdb_io_mem_set_free_space(db.io, UINT64_MAX);

    /* a bit of a strip of the third file */
    mdb_io_file_t *file = NULL;
    uint8_t byte = 0;
    OK(mdb_io_open(db.io, "db/data/20200101/L0-00000003-00000003-0000.dat", MDB_IO_WRITE,
                   &file) == 0);
    OK(mdb_io_pread_all(file, &byte, 1, 4096 + 20) == 0);
    byte ^= 0x04;
    OK(mdb_io_pwrite(file, &byte, 1, 4096 + 20) == 0);
    mdb_io_close(file);

    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("L0-00000003-00000003-0000.dat", names(db.io, "db/corrupt"));
    /* the other five are not enough for a merge */
    EXPECT_EQ_INT(5, entries(db.io, "db/data/20200101"));
    mdb_stats_t stats = db_stats(db.mdb);
    EXPECT_EQ_UINT64(1, stats.files_set_aside);
    EXPECT_EQ_UINT64(1, stats.merge_failures);
    EXPECT_EQ_UINT64(0, stats.merges);
    EXPECT_EQ_UINT64(5, stats.data_files);
    EXPECT_EQ_INT(0, entries(db.io, "db/tmp"));

    /* the points of the other files are read */
    size_t values = 0;
    EXPECT_EQ_INT(12, db_all(db.mdb, T0, time, &values));
    EXPECT_EQ_INT(12 * 25, values);

    /* a flush more: they are merged */
    for (size_t k = 0; k < 5; k++) {
        time += STEP;
        test_now = time;
        OK1(db_points(&db, 0, 12, time) == 0, "points");
    }
    OK(mdb_flush(db.mdb) == 0);
    OK(mdb_maintain(db.mdb) == 0);
    EXPECT_EQ_STR("L1-00000001-00000007-0000.dat", names(db.io, "db/data/20200101"));
    EXPECT_EQ_UINT64(1, db_stats(db.mdb).merges);
    EXPECT_EQ_INT(12, db_all(db.mdb, T0, time, &values));
    EXPECT_EQ_INT(12 * 30, values);

    /* and it is the database that is opened */
    OK(db_reopen(&db) == 0);
    EXPECT_EQ_INT(12, db_all(db.mdb, T0, time, &values));
    EXPECT_EQ_INT(12 * 30, values);
    EXPECT_EQ_STR("L0-00000003-00000003-0000.dat", names(db.io, "db/corrupt"));

    db_stop(&db);

    return 0;
}

/* What the tests of the power and of the faults do: two days of points of
 * some series, with six flushes in the second one, and then the
 * maintenance, that deletes the first day and merges the second one. */
enum { CUT_SERIES = 12 };

static int cut_fill(db_t *db)
{
    int fails = 0;

    for (size_t n = 0; n < CUT_SERIES; n++)
        fails += db_register(db, n) != 0 ? 1 : 0;

    fails += db_day(db, 0, 0, CUT_SERIES);
    fails += db_day(db, 1, 0, CUT_SERIES);
    fails += db_day(db, 2, 0, CUT_SERIES);

    uint64_t time = day_start(3);
    for (size_t flush = 0; flush < 6; flush++) {
        for (size_t k = 0; k < 4; k++) {
            time += STEP;
            test_now = time;
            fails += (int)db_points(db, 0, CUT_SERIES, time);
        }
        fails += mdb_flush(db->mdb) != 0 ? 1 : 0;
    }

    return fails;
}

/* What the database has of the days that are kept. */
static uint64_t cut_state(mdb_t *mdb, size_t *values)
{
    return db_state(mdb, day_start(1) + STEP, day_start(3) + HOUR, values);
}

typedef struct {
    db_t *db;
    uint64_t state;
    uint64_t ops;
    uint64_t looked;
    int fails;
    bool busy;
} cut_t;

/* The power is cut after an operation of the files: the database that is
 * opened has all the points of the days that are kept. */
static void cut_hook(void *ctx, mdb_io_t *io, const mdb_io_mem_op_t *op)
{
    cut_t *cut = ctx;

    if (cut->busy || !mdb_io_mem_kind_writes(op->kind))
        return;

    cut->ops++;
    if (!SWEEP_PICK(cut->ops, 5))
        return;

    cut->busy = true;

    mdb_io_t *after = mdb_io_mem_clone(io);
    mdb_io_mem_enum_t all = {0};
    if ((after == NULL) || (mdb_io_mem_crash(after, mdb_io_mem_choose_enum, &all) != 0)) {
        cut->fails++;
    } else {
        uint64_t now = test_now;
        mdb_t *mdb = db_open(cut->db, after);
        if (mdb == NULL) {
            printf("after the operation %" PRIu64 " the database is not opened\n", cut->ops);
            cut->fails++;
        } else {
            size_t values = 0;
            if (cut_state(mdb, &values) != cut->state) {
                printf("after the operation %" PRIu64 " the database has %zu values\n", cut->ops,
                       values);
                cut->fails++;
            }
            /* and it does what was left to do */
            if ((mdb_maintain(mdb) != 0) || (cut_state(mdb, &values) != cut->state)) {
                printf("after the operation %" PRIu64 " and the maintenance the database has "
                       "%zu values\n", cut->ops, values);
                cut->fails++;
            }
            mdb_free(mdb);
        }
        test_now = now;
        cut->looked++;
    }
    if (after != NULL)
        mdb_io_mem_free(after);

    cut->busy = false;
}

DEF_TEST(power)
{
    db_t db = {.config = {.retention_time = 2 * DAY}, .flush_strips = 5};
    test_now = T0;
    OK(db_start(&db) == 0);
    EXPECT_EQ_INT(0, cut_fill(&db));
    EXPECT_EQ_STR("20200101 20200102 20200103 20200104", names(db.io, "db/data"));
    /* the WAL is durable: what the database has is what it is opened with */
    OK(mdb_sync(db.mdb) == 0);

    size_t values = 0;
    cut_t cut = {.db = &db, .state = cut_state(db.mdb, &values)};
    OK(cut.state != UINT64_MAX);
    EXPECT_EQ_INT(CUT_SERIES * (5 + 5 + 24), values);

    mdb_io_mem_hook(db.io, cut_hook, &cut);
    OK(mdb_maintain(db.mdb) == 0);
    mdb_io_mem_hook(db.io, NULL, NULL);

    EXPECT_EQ_INT(0, cut.fails);
    OK(cut.looked > 5);
    EXPECT_EQ_STR("20200102 20200103 20200104", names(db.io, "db/data"));
    EXPECT_EQ_INT(3, entries(db.io, "db/data/20200104"));
    EXPECT_EQ_UINT64(cut.state, cut_state(db.mdb, NULL));

    db_stop(&db);

    return 0;
}

/* Every operation of the files of the maintenance fails: nothing is lost,
 * and the next run does what was left. */
DEF_TEST(faults)
{
    uint64_t ops = 0;
    uint64_t state = 0;
    {
        db_t db = {.config = {.retention_time = 2 * DAY}, .flush_strips = 5};
        test_now = T0;
        OK(db_start(&db) == 0);
        EXPECT_EQ_INT(0, cut_fill(&db));
        state = cut_state(db.mdb, NULL);
        uint64_t before = mdb_io_mem_ops(db.io);
        OK(mdb_maintain(db.mdb) == 0);
        ops = mdb_io_mem_ops(db.io) - before;
        db_stop(&db);
    }
    OK(ops > 30);
    OK(state != UINT64_MAX);

    size_t failed = 0;
    for (uint64_t op = 1; op <= ops; op++) {
        if (!SWEEP_PICK(op, 7))
            continue;

        db_t db = {.config = {.retention_time = 2 * DAY}, .flush_strips = 5};
        test_now = T0;
        OK1(db_start(&db) == 0, "db_start");
        OK1(cut_fill(&db) == 0, "fill");

        mdb_io_mem_fault(db.io, op, MDB_IO_MEM_FAULT_ERROR, EIO, false);
        int status = mdb_maintain(db.mdb);
        bool fired = mdb_io_mem_fault_fired(db.io);
        mdb_io_mem_fault(db.io, 0, MDB_IO_MEM_FAULT_ERROR, 0, false);
        if (status != 0)
            failed++;
        OK1(fired, "the fault");

        /* what it has, the run that ends it, and the database that is
         * opened after it */
        OK1(cut_state(db.mdb, NULL) == state, "the points after the fault");
        OK1(mdb_maintain(db.mdb) == 0, "the maintenance again");
        OK1(cut_state(db.mdb, NULL) == state, "the points after the maintenance");
        /* a file that could not be deleted is deleted when the database is
         * opened: it is not in the MANIFEST */
        OK1(db_reopen(&db) == 0, "open");
        OK1(cut_state(db.mdb, NULL) == state, "the points when it is opened");
        OK1(entries(db.io, "db/tmp") == 0, "tmp");
        OK1(strcmp(names(db.io, "db/data"), "20200102 20200103 20200104") == 0, "the days");
        OK1(entries(db.io, "db/data/20200104") == 3, "the files of the day");

        db_stop(&db);
    }
    OK(failed > 3);

    return 0;
}

/* The thread of the maintenance: it runs after every flush. */
DEF_TEST(thread)
{
    test_now = T0;
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);

    mdb_t *mdb = mdb_alloc();
    OK(mdb != NULL);
    char path[] = "db";
    mdb_config_t config = {.storage = MDB_STORAGE_DISK, .path = path, .index = run_index};
    OK(mdb_config(mdb, &config) == 0);
    OK(mdb_set_io(mdb, io) == 0);
    OK(mdb_init(mdb) == 0);
    mdb_set_flush_thread(mdb, false);
    mdb_set_clock(mdb, fake_clock, NULL);
    OK(mdb_load_index(mdb) == 0);
    OK(mdb_load_data(mdb) == 0);
    OK(mdb_replay_journal(mdb) == 0);

    mdb_metric_id_t id = 0;
    OK(mdb_register_metric(mdb, "thread", NULL, STEP, &id) == 0);
    for (size_t flush = 0; flush < 6; flush++) {
        OK1(mdb_insert_metric_id(mdb, id, T0 + flush * STEP, STEP,
                                 MDB_VALUE_GAUGE_FLOAT64(1.0)) == 0, "point");
        OK1(mdb_flush(mdb) == 0, "flush");
    }

    /* it is asked for after the flush: it is done soon */
    bool merged = false;
    for (int i = 0; !merged && (i < 500); i++) {
        struct timespec wait = {.tv_nsec = 10000000};
        nanosleep(&wait, NULL);
        mdb_stats_t stats = {0};
        mdb_stats(mdb, &stats);
        merged = stats.merges == 1;
    }
    OK(merged);

    OK(mdb_shutdown(mdb) == 0);
    EXPECT_EQ_STR("L1-00000001-00000006-0000.dat", names(io, "db/data/20200101"));
    mdb_free(mdb);
    mdb_io_mem_free(io);

    return 0;
}

/* Threads that insert, read, flush, do the maintenance and delete series at
 * the same time, while the clock goes through several days: the retention
 * deletes days and removes series, and the files are merged. At the end
 * the database has every point that was stored of the days that are kept. */
enum { TW_WRITERS = 2, TW_SERIES = 6, TW_TICKS = 700 };
#define TW_TICK (10 * MINUTE)

typedef struct {
    mdb_t *mdb;
    size_t thread;
    bool *stop;
    mdb_metric_id_t ids[TW_SERIES];
    uint64_t times[TW_TICKS + 1];
    size_t num;
    int fails;
} tw_t;

static bool tw_stopped(const tw_t *tw)
{
    return __atomic_load_n(tw->stop, __ATOMIC_RELAXED);
}

static void *tw_writer(void *arg)
{
    tw_t *tw = arg;
    uint64_t last = 0;

    while (!tw_stopped(tw)) {
        uint64_t now = __atomic_load_n(&test_now, __ATOMIC_RELAXED);
        if ((now == last) || (tw->num > TW_TICKS)) {
            sched_yield();
            continue;
        }
        last = now;

        uint64_t times[TW_SERIES];
        mdb_value_t values[TW_SERIES];
        uint8_t results[TW_SERIES];
        for (size_t i = 0; i < TW_SERIES; i++) {
            times[i] = now;
            values[i] = MDB_VALUE_GAUGE_FLOAT64((double)(tw->thread * 100 + i));
        }

        if (mdb_insert_batch(tw->mdb, TW_SERIES, tw->ids, times, values, TW_TICK, results,
                             NULL) != 0) {
            tw->fails++;
            continue;
        }
        for (size_t i = 0; i < TW_SERIES; i++)
            tw->fails += results[i] != MDB_INSERT_OK ? 1 : 0;
        tw->times[tw->num++] = now;
    }

    return NULL;
}

static void *tw_reader(void *arg)
{
    tw_t *tw = arg;

    while (!tw_stopped(tw)) {
        uint64_t now = __atomic_load_n(&test_now, __ATOMIC_RELAXED);
        if (db_series(tw->mdb, "tw", now - 12 * HOUR, now, NULL) == SIZE_MAX)
            tw->fails++;
        tw->num++;
    }

    return NULL;
}

static void *tw_flusher(void *arg)
{
    tw_t *tw = arg;

    while (!tw_stopped(tw)) {
        if (mdb_flush(tw->mdb) != 0)
            tw->fails++;
        tw->num++;
        struct timespec wait = {.tv_nsec = 300000};
        nanosleep(&wait, NULL);
    }

    return NULL;
}

static void *tw_maintainer(void *arg)
{
    tw_t *tw = arg;

    while (!tw_stopped(tw)) {
        if (mdb_maintain(tw->mdb) != 0)
            tw->fails++;
        tw->num++;
        struct timespec wait = {.tv_nsec = 300000};
        nanosleep(&wait, NULL);
    }

    return NULL;
}

/* Series that are added, get a point and are deleted. */
static void *tw_deleter(void *arg)
{
    tw_t *tw = arg;

    while (!tw_stopped(tw)) {
        char host[32];
        label_set_t labels = {0};
        mdb_metric_id_t id = 0;

        snprintf(host, sizeof(host), "d%zu", tw->num % 5);
        if ((label_set_add(&labels, true, "host", host) != 0) ||
            (mdb_register_metric(tw->mdb, "gone", &labels, TW_TICK, &id) != 0)) {
            tw->fails++;
        } else {
            uint64_t now = __atomic_load_n(&test_now, __ATOMIC_RELAXED);
            /* the clock can go on between both: a point of this time is not
             * late, and it is not of the future */
            int status = mdb_insert_metric_id(tw->mdb, id, now, TW_TICK,
                                              MDB_VALUE_GAUGE_FLOAT64(1.0));
            if ((status != 0) && (status != ERANGE))
                tw->fails++;
            if (mdb_delete_metric(tw->mdb, "gone", &labels) != 0)
                tw->fails++;
        }
        label_set_reset(&labels);
        tw->num++;
    }

    return NULL;
}

DEF_TEST(threads)
{
    db_t db = {.config = {.retention_time = DAY}, .flush_strips = 4};
    test_now = T0;
    OK(db_start(&db) == 0);
    mdb_free(db.twin);
    db.twin = NULL;

    bool stop = false;
    static tw_t writers[TW_WRITERS];
    static tw_t others[4];
    pthread_t threads[TW_WRITERS + 4];
    void *(*const mains[4])(void *) = {tw_reader, tw_flusher, tw_maintainer, tw_deleter};

    for (size_t w = 0; w < TW_WRITERS; w++) {
        writers[w] = (tw_t){.mdb = db.mdb, .thread = w, .stop = &stop};
        for (size_t i = 0; i < TW_SERIES; i++) {
            char host[32];
            label_set_t labels = {0};
            snprintf(host, sizeof(host), "w%zu_%zu", w, i);
            OK1(label_set_add(&labels, true, "host", host) == 0, "label");
            OK1(mdb_register_metric(db.mdb, "tw", &labels, TW_TICK, &writers[w].ids[i]) == 0,
                "register");
            label_set_reset(&labels);
        }
    }

    for (size_t w = 0; w < TW_WRITERS; w++)
        OK1(pthread_create(&threads[w], NULL, tw_writer, &writers[w]) == 0, "pthread_create");
    for (size_t i = 0; i < 4; i++) {
        others[i] = (tw_t){.mdb = db.mdb, .stop = &stop};
        OK1(pthread_create(&threads[TW_WRITERS + i], NULL, mains[i], &others[i]) == 0,
            "pthread_create");
    }

    /* almost five days, in ticks of ten minutes */
    for (uint64_t tick = 1; tick <= TW_TICKS; tick++) {
        __atomic_store_n(&test_now, T0 + tick * TW_TICK, __ATOMIC_RELAXED);
        struct timespec wait = {.tv_nsec = 1000000};
        nanosleep(&wait, NULL);
    }
    /* the last tick is inserted */
    struct timespec wait = {.tv_nsec = 20000000};
    nanosleep(&wait, NULL);

    __atomic_store_n(&stop, true, __ATOMIC_RELAXED);
    for (size_t i = 0; i < (TW_WRITERS + 4); i++)
        OK1(pthread_join(threads[i], NULL) == 0, "pthread_join");

    for (size_t w = 0; w < TW_WRITERS; w++) {
        EXPECT_EQ_INT(0, writers[w].fails);
        OK(writers[w].num > (TW_TICKS / 4));
    }
    for (size_t i = 0; i < 4; i++) {
        EXPECT_EQ_INT(0, others[i].fails);
        OK(others[i].num > 10);
    }

    OK(mdb_flush(db.mdb) == 0);
    OK(mdb_maintain(db.mdb) == 0);

    mdb_stats_t stats = db_stats(db.mdb);
    OK(stats.partitions_deleted >= 2);
    OK(stats.merges >= 3);
    EXPECT_EQ_UINT64(0, stats.merge_failures);
    EXPECT_EQ_UINT64(0, stats.merge_unknown);
    EXPECT_EQ_UINT64(0, stats.files_set_aside);
    EXPECT_EQ_UINT64(0, stats.flush_failures);
    OK(stats.series_removed >= others[3].num - 1);
    EXPECT_EQ_UINT64(day_start(3), stats.retention_floor);

    /* every point that was stored of the days that are kept */
    size_t want = 0;
    for (size_t w = 0; w < TW_WRITERS; w++) {
        for (size_t i = 0; i < writers[w].num; i++)
            want += writers[w].times[i] >= stats.retention_floor ? TW_SERIES : 0;
    }
    OK(want > 0);

    uint64_t end = T0 + TW_TICKS * TW_TICK;
    size_t series = 0;
    size_t values = 0;
    OK(db_query(db.mdb, "tw", MQL_CF_LAST, TW_TICK, stats.retention_floor, end, TW_TICK,
                &series, &values) != UINT64_MAX);
    EXPECT_EQ_INT(TW_WRITERS * TW_SERIES, series);
    EXPECT_EQ_INT(want, values);
    /* and nothing of the days before */
    OK(db_query(db.mdb, "tw", MQL_CF_LAST, TW_TICK, T0, stats.retention_floor - TW_TICK,
                TW_TICK, &series, &values) != UINT64_MAX);
    EXPECT_EQ_INT(0, values);
    EXPECT_EQ_INT(0, db_series(db.mdb, "gone", T0, end, NULL));
    EXPECT_EQ_UINT64(TW_WRITERS * TW_SERIES, stats.series);

    /* the database that is opened is the same one */
    OK(db_reopen(&db) == 0);
    OK(mdb_maintain(db.mdb) == 0);
    OK(db_query(db.mdb, "tw", MQL_CF_LAST, TW_TICK, stats.retention_floor, end, TW_TICK,
                &series, &values) != UINT64_MAX);
    EXPECT_EQ_INT(TW_WRITERS * TW_SERIES, series);
    EXPECT_EQ_INT(want, values);
    EXPECT_EQ_UINT64(TW_WRITERS * TW_SERIES, db_stats(db.mdb).series);
    EXPECT_EQ_INT(0, entries(db.io, "db/tmp"));
    EXPECT_EQ_INT(2, entries(db.io, "db/data"));

    db_stop(&db);

    return 0;
}

int main(void)
{
    static const mdb_index_type_t indexes[] = {MDB_INDEX_METRIC, MDB_INDEX_GLOBAL};

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(indexes); i++) {
        run_index = indexes[i];
        printf("# index %s\n", mdb_index_type_name(run_index));

        RUN_TEST(merge);
        RUN_TEST(late);
        RUN_TEST(retention_time);
        RUN_TEST(retention_size);
        RUN_TEST(delete);
        RUN_TEST(held);
        RUN_TEST(compact);
        RUN_TEST(rules);
        RUN_TEST(clock);
        RUN_TEST(release);
        RUN_TEST(damaged);
        RUN_TEST(threads);
        /* the files do not depend on the index */
        if (i == 0) {
            RUN_TEST(power);
            RUN_TEST(faults);
            RUN_TEST(thread);
        }
    }

    END_TEST;
}
