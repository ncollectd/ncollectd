// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/time.h"
#include "libmetric/metric.h"
#include "libmdb/mdb.h"
#include "libmdb/mdb_config.h"
#include "libmdb/test/io_mem.h"
#include "libmdb/mdb_priv.h"
#include "libmdb/test/sweep.h"
#include "libmql/mql.h"
#include "libmql/node.h"
#include "libtest/testing.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define THREADS 4
#define FAMILIES 2000

#define TIME_START 1577836800000ULL
#define INTERVAL 10000

/* All the tests are run with every reverse index: they have the same
 * results with both of them. */
static mdb_index_type_t run_index = MDB_INDEX_METRIC;

/* A database with the index of the run, that keeps the points per series
 * that are given, or the default ones with 0. */
static mdb_t *test_mdb_new(size_t memory_points)
{
    mdb_t *mdb = mdb_alloc();
    if (mdb == NULL)
        return NULL;

    mdb_config_t config = {.memory_points = memory_points, .index = run_index};
    if ((mdb_config(mdb, &config) != 0) || (mdb_init(mdb) != 0)) {
        mdb_free(mdb);
        return NULL;
    }

    return mdb;
}

/* The threads of a test start their work at the same time: when all of
 * them are running. */
static bool threads_start;

static void threads_wait(void)
{
    while (!__atomic_load_n(&threads_start, __ATOMIC_RELAXED))
        sched_yield();
}

static void threads_go(bool go)
{
    __atomic_store_n(&threads_start, go, __ATOMIC_RELAXED);
}

/* The result of a function over the points of the series of a selector, in
 * the range that ends in the time. NULL if the query fails. */
static mql_timeseries_set_t *fetch(mdb_t *mdb, const char *selector, mql_cf_e cf, uint64_t range,
                                   uint64_t time)
{
    metric_match_t match = {0};
    if (metric_match_unmarshal(&match, selector) != 0) {
        metric_match_reset(&match);
        return NULL;
    }

    mql_timeseries_set_t *set = mdb_fetch(mdb, cf, 0, &match, range, 0, time, 0);
    metric_match_reset(&match);

    return set;
}

/* The same with a selector of the query language, that has all its
 * matchers: the regular expressions and the labels without value. */
static mql_timeseries_set_t *fetch_selector(mdb_t *mdb, const char *selector, mql_cf_e cf,
                                            uint64_t range, uint64_t time)
{
    mql_status_t status = {0};
    if (mql_parser(selector, &status) != 0)
        return NULL;

    mql_timeseries_set_t *set = NULL;
    if (status.root->kind == MQL_NODE_VECTOR)
        set = mdb_fetch(mdb, cf, 0, &status.root->vector.match, range, 0, time, 0);

    mql_node_free(status.root);

    return set;
}

/* The same for a selector of one series: returns the number of series of
 * the result, -1 if the query fails, and the value of the first one, NAN if
 * it has no result. */
static int fetch_one(mdb_t *mdb, const char *selector, mql_cf_e cf, uint64_t range,
                     uint64_t time, double *value)
{
    *value = NAN;

    mql_timeseries_set_t *set = fetch(mdb, selector, cf, range, time);
    if (set == NULL)
        return -1;

    int num = (int)set->num;
    if ((num > 0) && (set->ptr[0]->num == 1) && mql_bitmap_get(set->ptr[0]->valid, 0))
        *value = set->ptr[0]->value[0];

    mql_timeseries_set_free(set);

    return num;
}

typedef struct {
    mdb_t *mdb;
    size_t id;
    size_t fails;
} thread_arg_t;

/* New families, with a new series every one, like the read threads of
 * ncollectd insert them the first time. */
static void *thread_families(void *arg)
{
    thread_arg_t *ta = arg;

    for (size_t i = 0; i < FAMILIES; i++) {
        char name[64];
        char help[64];
        char host[32];
        snprintf(name, sizeof(name), "metric_t%zu_f%zu", ta->id, i);
        snprintf(help, sizeof(help), "help of %zu %zu", ta->id, i);
        snprintf(host, sizeof(host), "host%zu_%zu", ta->id, i);

        metric_family_t fam = {.name = name, .help = help, .type = METRIC_TYPE_GAUGE};
        metric_t m = {.value = VALUE_GAUGE(1.0), .time = TIME_T_TO_CDTIME_T(1000 + i),
                      .interval = TIME_T_TO_CDTIME_T(10)};
        if (metric_label_set(&m, "hostname", host) != 0)
            ta->fails++;
        /* the same labels in all the threads */
        if (metric_label_set(&m, "job", "test") != 0)
            ta->fails++;
        if (metric_family_metric_append(&fam, m) != 0)
            ta->fails++;
        metric_reset(&m, METRIC_TYPE_GAUGE);

        if (mdb_insert_metric_family(ta->mdb, &fam) != 0)
            ta->fails++;
        metric_family_metric_reset(&fam);
    }

    return NULL;
}

/* The families and the series have their own locks, and both of them store
 * their strings in the same pool. */
DEF_TEST(families_threads)
{
    mdb_t *mdb = test_mdb_new(0);
    OK(mdb != NULL);

    pthread_t threads[THREADS];
    thread_arg_t args[THREADS];

    for (size_t i = 0; i < THREADS; i++) {
        args[i] = (thread_arg_t){.mdb = mdb, .id = i};
        OK1(pthread_create(&threads[i], NULL, thread_families, &args[i]) == 0,
            "pthread_create");
    }

    size_t fails = 0;
    for (size_t i = 0; i < THREADS; i++) {
        OK1(pthread_join(threads[i], NULL) == 0, "pthread_join");
        fails += args[i].fails;
    }
    EXPECT_EQ_INT(0, fails);

    strlist_t *metrics = mdb_get_metrics(mdb);
    OK(metrics != NULL);
    EXPECT_EQ_INT(THREADS * FAMILIES, metrics->size);
    strlist_free(metrics);

    mdb_family_metric_list_t *families = mdb_get_metric_family(mdb);
    OK(families != NULL);
    EXPECT_EQ_INT(THREADS * FAMILIES, families->num);
    mdb_family_metric_list_free(families);

    mdb_series_list_t *series = mdb_get_series(mdb);
    OK(series != NULL);
    EXPECT_EQ_INT(THREADS * FAMILIES, series->num);
    for (size_t i = 0; i < series->num; i++) {
        OK1(series->ptr[i].name != NULL, "name of the series");
        OK1(series->ptr[i].labels.num == 2, "labels of the series");
    }
    mdb_series_list_free(series);

    mdb_free(mdb);

    return 0;
}

/* A series is registered once: its ID is always the same one */
DEF_TEST(register)
{
    mdb_t *mdb = test_mdb_new(0);
    OK(mdb != NULL);

    label_set_t labels = {0};
    OK(label_set_add(&labels, true, "hostname", "a") == 0);

    mdb_metric_id_t id = 0;
    OK(mdb_register_metric(mdb, "cpu", &labels, INTERVAL, &id) == 0);
    /* the first ID: 0 is not one */
    EXPECT_EQ_UINT64(1, id);

    mdb_metric_id_t again = 0;
    OK(mdb_register_metric(mdb, "cpu", &labels, INTERVAL, &again) == 0);
    EXPECT_EQ_UINT64(id, again);

    /* other labels, another name and no labels are other series */
    label_set_t other = {0};
    OK(label_set_add(&other, true, "hostname", "b") == 0);
    mdb_metric_id_t id2 = 0;
    OK(mdb_register_metric(mdb, "cpu", &other, INTERVAL, &id2) == 0);
    EXPECT_EQ_UINT64(2, id2);
    mdb_metric_id_t id3 = 0;
    OK(mdb_register_metric(mdb, "mem", &labels, INTERVAL, &id3) == 0);
    EXPECT_EQ_UINT64(3, id3);
    mdb_metric_id_t id4 = 0;
    OK(mdb_register_metric(mdb, "cpu", NULL, INTERVAL, &id4) == 0);
    EXPECT_EQ_UINT64(4, id4);
    label_set_t empty = {0};
    again = 0;
    OK(mdb_register_metric(mdb, "cpu", &empty, INTERVAL, &again) == 0);
    EXPECT_EQ_UINT64(id4, again);

    EXPECT_EQ_INT(EINVAL, mdb_register_metric(NULL, "cpu", &labels, INTERVAL, &again));
    EXPECT_EQ_INT(EINVAL, mdb_register_metric(mdb, NULL, &labels, INTERVAL, &again));
    EXPECT_EQ_INT(EINVAL, mdb_register_metric(mdb, "cpu", &labels, INTERVAL, NULL));

    /* a series without points is a series: the queries find it */
    double value = 0;
    EXPECT_EQ_INT(1, fetch_one(mdb, "cpu{hostname=\"a\"}", MQL_CF_LAST, 0, TIME_START, &value));
    OK(isnan(value));
    EXPECT_EQ_INT(0, fetch_one(mdb, "cpu{hostname=\"c\"}", MQL_CF_LAST, 0, TIME_START, &value));

    /* the insertion by name is in the series that was registered */
    OK(mdb_insert_metric(mdb, "cpu", &labels, TIME_START, INTERVAL,
                         MDB_VALUE_GAUGE_FLOAT64(5)) == 0);
    EXPECT_EQ_INT(1, fetch_one(mdb, "cpu{hostname=\"a\"}", MQL_CF_LAST, 0, TIME_START, &value));
    EXPECT_EQ_DOUBLE(5, value);
    again = 0;
    OK(mdb_register_metric(mdb, "cpu", &labels, INTERVAL, &again) == 0);
    EXPECT_EQ_UINT64(id, again);

    /* and a series that is new when a point is inserted by name has the
     * next ID */
    OK(mdb_insert_metric(mdb, "disk", NULL, TIME_START, INTERVAL,
                         MDB_VALUE_GAUGE_INT64(7)) == 0);
    again = 0;
    OK(mdb_register_metric(mdb, "disk", NULL, INTERVAL, &again) == 0);
    EXPECT_EQ_UINT64(5, again);

    mdb_series_list_t *series = mdb_get_series(mdb);
    OK(series != NULL);
    EXPECT_EQ_INT(5, series->num);
    /* in the order of their IDs */
    EXPECT_EQ_STR("cpu", series->ptr[0].name);
    EXPECT_EQ_STR("mem", series->ptr[2].name);
    EXPECT_EQ_STR("disk", series->ptr[4].name);
    mdb_series_list_free(series);

    label_set_reset(&labels);
    label_set_reset(&other);
    mdb_free(mdb);

    return 0;
}

/* The points that are not stored have their reason */
DEF_TEST(insert_id)
{
    mdb_t *mdb = test_mdb_new(0);
    OK(mdb != NULL);

    label_set_t labels = {0};
    OK(label_set_add(&labels, true, "hostname", "a") == 0);
    mdb_metric_id_t id = 0;
    OK(mdb_register_metric(mdb, "cpu", &labels, INTERVAL, &id) == 0);

    double value = 0;
    OK(mdb_insert_metric_id(mdb, id, TIME_START, INTERVAL, MDB_VALUE_GAUGE_FLOAT64(1)) == 0);
    EXPECT_EQ_INT(1, fetch_one(mdb, "cpu", MQL_CF_LAST, 0, TIME_START, &value));
    EXPECT_EQ_DOUBLE(1, value);

    /* with the time of the last point: it replaces it */
    OK(mdb_insert_metric_id(mdb, id, TIME_START, INTERVAL, MDB_VALUE_GAUGE_FLOAT64(2)) == 0);
    EXPECT_EQ_INT(1, fetch_one(mdb, "cpu", MQL_CF_LAST, 0, TIME_START, &value));
    EXPECT_EQ_DOUBLE(2, value);
    EXPECT_EQ_INT(1, fetch_one(mdb, "cpu", MQL_CF_COUNT, 100 * INTERVAL, TIME_START, &value));
    EXPECT_EQ_DOUBLE(1, value);
    EXPECT_EQ_UINT64(0, mdb_rejected(mdb, MDB_INSERT_LATE));

    /* an older point is not stored, and who inserts it knows it */
    EXPECT_EQ_INT(ERANGE, mdb_insert_metric_id(mdb, id, TIME_START - 1, INTERVAL,
                                               MDB_VALUE_GAUGE_FLOAT64(3)));
    EXPECT_EQ_UINT64(1, mdb_rejected(mdb, MDB_INSERT_LATE));
    EXPECT_EQ_INT(1, fetch_one(mdb, "cpu", MQL_CF_COUNT, 100 * INTERVAL, TIME_START, &value));
    EXPECT_EQ_DOUBLE(1, value);
    EXPECT_EQ_INT(1, fetch_one(mdb, "cpu", MQL_CF_LAST, 0, TIME_START, &value));
    EXPECT_EQ_DOUBLE(2, value);

    /* by name too */
    EXPECT_EQ_INT(ERANGE, mdb_insert_metric(mdb, "cpu", &labels, TIME_START - INTERVAL,
                                            INTERVAL, MDB_VALUE_GAUGE_FLOAT64(3)));
    EXPECT_EQ_UINT64(2, mdb_rejected(mdb, MDB_INSERT_LATE));
    OK(mdb_insert_metric(mdb, "cpu", &labels, TIME_START + INTERVAL, INTERVAL,
                         MDB_VALUE_GAUGE_FLOAT64(4)) == 0);
    EXPECT_EQ_INT(1, fetch_one(mdb, "cpu", MQL_CF_COUNT, 100 * INTERVAL,
                               TIME_START + INTERVAL, &value));
    EXPECT_EQ_DOUBLE(2, value);

    /* an ID without series */
    EXPECT_EQ_INT(ENOENT, mdb_insert_metric_id(mdb, id + 1, TIME_START, INTERVAL,
                                               MDB_VALUE_GAUGE_FLOAT64(1)));
    EXPECT_EQ_INT(ENOENT, mdb_insert_metric_id(mdb, 0, TIME_START, INTERVAL,
                                               MDB_VALUE_GAUGE_FLOAT64(1)));
    EXPECT_EQ_INT(ENOENT, mdb_insert_metric_id(mdb, ((mdb_metric_id_t)1 << 32) + id, TIME_START,
                                               INTERVAL, MDB_VALUE_GAUGE_FLOAT64(1)));
    EXPECT_EQ_UINT64(3, mdb_rejected(mdb, MDB_INSERT_UNKNOWN_ID));

    /* a value without type */
    mdb_value_t invalid = {.type = MDB_VALUE_TYPE_STATE_SET + 1};
    EXPECT_EQ_INT(EINVAL, mdb_insert_metric_id(mdb, id, TIME_START + 2 * INTERVAL, INTERVAL,
                                               invalid));
    EXPECT_EQ_INT(EINVAL, mdb_insert_metric(mdb, "cpu", &labels, TIME_START + 2 * INTERVAL,
                                            INTERVAL, invalid));
    EXPECT_EQ_INT(EINVAL, mdb_insert_metric_id(NULL, id, TIME_START, INTERVAL,
                                               MDB_VALUE_GAUGE_FLOAT64(1)));
    EXPECT_EQ_INT(EINVAL, mdb_insert_metric(mdb, NULL, &labels, TIME_START, INTERVAL,
                                            MDB_VALUE_GAUGE_FLOAT64(1)));

    /* the points that are stored are not counted, and the other results
     * were not used */
    EXPECT_EQ_UINT64(0, mdb_rejected(mdb, MDB_INSERT_OK));
    EXPECT_EQ_UINT64(0, mdb_rejected(mdb, MDB_INSERT_FUTURE));
    EXPECT_EQ_UINT64(0, mdb_rejected(mdb, MDB_INSERT_EXPIRED));
    EXPECT_EQ_UINT64(0, mdb_rejected(mdb, MDB_INSERT_ERROR));
    EXPECT_EQ_UINT64(0, mdb_rejected(mdb, MDB_INSERT_RESULTS));
    EXPECT_EQ_UINT64(0, mdb_rejected(NULL, MDB_INSERT_LATE));

    /* a family with a point that is not stored is not an error */
    metric_family_t fam = {.name = "cpu", .type = METRIC_TYPE_GAUGE};
    metric_t m = {.value = VALUE_GAUGE(9.0), .time = MS_TO_CDTIME_T(TIME_START),
                  .interval = MS_TO_CDTIME_T(INTERVAL)};
    OK(metric_label_set(&m, "hostname", "a") == 0);
    OK(metric_family_metric_append(&fam, m) == 0);
    m.time = MS_TO_CDTIME_T(TIME_START + 2 * INTERVAL);
    OK(metric_family_metric_append(&fam, m) == 0);
    metric_reset(&m, METRIC_TYPE_GAUGE);
    OK(mdb_insert_metric_family(mdb, &fam) == 0);
    metric_family_metric_reset(&fam);
    EXPECT_EQ_UINT64(3, mdb_rejected(mdb, MDB_INSERT_LATE));
    EXPECT_EQ_INT(1, fetch_one(mdb, "cpu", MQL_CF_COUNT, 100 * INTERVAL,
                               TIME_START + 2 * INTERVAL, &value));
    EXPECT_EQ_DOUBLE(3, value);
    EXPECT_EQ_INT(1, fetch_one(mdb, "cpu", MQL_CF_LAST, 0, TIME_START + 2 * INTERVAL, &value));
    EXPECT_EQ_DOUBLE(9, value);

    label_set_reset(&labels);
    mdb_free(mdb);

    return 0;
}

/* Several points in one call, every one with its result */
DEF_TEST(batch)
{
    enum { SERIES = 300, POINTS = SERIES + 20 };

    mdb_t *mdb = test_mdb_new(0);
    OK(mdb != NULL);

    static mdb_metric_id_t series[SERIES];
    for (size_t i = 0; i < SERIES; i++) {
        char n[16];
        snprintf(n, sizeof(n), "%zu", i);
        label_set_t labels = {0};
        OK1(label_set_add(&labels, true, "n", n) == 0, "label_set_add");
        OK1(mdb_register_metric(mdb, "m", &labels, INTERVAL, &series[i]) == 0,
            "mdb_register_metric");
        label_set_reset(&labels);
    }

    static mdb_metric_id_t ids[POINTS];
    static uint64_t times[POINTS];
    static mdb_value_t values[POINTS];
    static uint8_t results[POINTS];
    uint64_t ticket = 77;

    /* a point of every series, and some IDs without series between them
     * and after them */
    for (size_t i = 0; i < POINTS; i++) {
        bool unknown = ((i % 16) == 5) || (i >= SERIES);
        ids[i] = unknown ? (mdb_metric_id_t)(1000000 + i) : series[i];
        times[i] = TIME_START;
        values[i] = MDB_VALUE_GAUGE_FLOAT64((double)i);
        results[i] = 0xff;
    }
    /* the first series, three times: the last one of the same time wins */
    ids[1] = series[0];
    ids[2] = series[0];
    values[2] = MDB_VALUE_GAUGE_FLOAT64(1234);

    OK(mdb_insert_batch(mdb, POINTS, ids, times, values, INTERVAL, results, &ticket) == 0);
    /* without disk nothing is durable */
    EXPECT_EQ_UINT64(0, ticket);

    int fails = 0;
    size_t unknown = 0;
    for (size_t i = 0; i < POINTS; i++) {
        bool known = (i <= 2) || (((i % 16) != 5) && (i < SERIES));
        if (results[i] != (known ? MDB_INSERT_OK : MDB_INSERT_UNKNOWN_ID))
            fails++;
        if (!known)
            unknown++;
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_UINT64(unknown, mdb_rejected(mdb, MDB_INSERT_UNKNOWN_ID));
    EXPECT_EQ_UINT64(0, mdb_rejected(mdb, MDB_INSERT_LATE));

    double value = 0;
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"0\"}", MQL_CF_LAST, 0, TIME_START, &value));
    EXPECT_EQ_DOUBLE(1234, value);
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"0\"}", MQL_CF_COUNT, INTERVAL, TIME_START, &value));
    EXPECT_EQ_DOUBLE(1, value);
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"7\"}", MQL_CF_LAST, 0, TIME_START, &value));
    EXPECT_EQ_DOUBLE(7, value);
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"299\"}", MQL_CF_LAST, 0, TIME_START, &value));
    EXPECT_EQ_DOUBLE(299, value);
    /* its point had an ID without series */
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"5\"}", MQL_CF_LAST, 0, TIME_START, &value));
    OK(isnan(value));

    /* several points of a series, in their order: the ones that are older
     * than the one before them are not stored */
    ids[0] = series[9];
    times[0] = TIME_START + INTERVAL;
    values[0] = MDB_VALUE_GAUGE_FLOAT64(10);
    ids[1] = series[9];
    times[1] = TIME_START + 2 * INTERVAL;
    values[1] = MDB_VALUE_GAUGE_FLOAT64(20);
    ids[2] = series[9];
    times[2] = TIME_START + INTERVAL;
    values[2] = MDB_VALUE_GAUGE_FLOAT64(30);
    ids[3] = series[10];
    times[3] = TIME_START - 1;
    values[3] = MDB_VALUE_GAUGE_FLOAT64(40);
    ids[4] = series[9];
    times[4] = TIME_START + 3 * INTERVAL;
    values[4] = MDB_VALUE_GAUGE_FLOAT64(50);
    /* a value that is not valid */
    ids[5] = series[11];
    times[5] = TIME_START + INTERVAL;
    values[5] = (mdb_value_t){.type = MDB_VALUE_TYPE_STATE_SET + 1};
    memset(results, 0xff, sizeof(results));

    OK(mdb_insert_batch(mdb, 6, ids, times, values, INTERVAL, results, NULL) == 0);
    EXPECT_EQ_INT(MDB_INSERT_OK, results[0]);
    EXPECT_EQ_INT(MDB_INSERT_OK, results[1]);
    EXPECT_EQ_INT(MDB_INSERT_LATE, results[2]);
    EXPECT_EQ_INT(MDB_INSERT_LATE, results[3]);
    EXPECT_EQ_INT(MDB_INSERT_OK, results[4]);
    EXPECT_EQ_INT(MDB_INSERT_ERROR, results[5]);
    /* only the results of the points of the call are written */
    EXPECT_EQ_INT(0xff, results[6]);
    EXPECT_EQ_UINT64(2, mdb_rejected(mdb, MDB_INSERT_LATE));
    EXPECT_EQ_UINT64(1, mdb_rejected(mdb, MDB_INSERT_ERROR));

    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"9\"}", MQL_CF_COUNT, 100 * INTERVAL,
                               TIME_START + 3 * INTERVAL, &value));
    EXPECT_EQ_DOUBLE(4, value);
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"9\"}", MQL_CF_SUM, 100 * INTERVAL,
                               TIME_START + 3 * INTERVAL, &value));
    EXPECT_EQ_DOUBLE(9 + 10 + 20 + 50, value);
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"10\"}", MQL_CF_COUNT, 100 * INTERVAL,
                               TIME_START + 3 * INTERVAL, &value));
    EXPECT_EQ_DOUBLE(1, value);

    /* the IDs of a batch in any order: every point has the result of its
     * place in the batch */
    for (size_t i = 0; i < 200; i++) {
        ids[i] = series[250 - i];
        times[i] = TIME_START + INTERVAL + i;
        values[i] = MDB_VALUE_GAUGE_FLOAT64((double)(1000 + i));
    }
    /* one that is not a series, and one that is older than its last point */
    ids[40] = 7777777;
    times[100] = TIME_START - 5;
    memset(results, 0xff, sizeof(results));
    OK(mdb_insert_batch(mdb, 200, ids, times, values, INTERVAL, results, NULL) == 0);
    for (size_t i = 0; i < 200; i++) {
        uint8_t expect = i == 40 ? MDB_INSERT_UNKNOWN_ID
                                 : (i == 100 ? MDB_INSERT_LATE : MDB_INSERT_OK);
        if (results[i] != expect)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(0xff, results[200]);
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"250\"}", MQL_CF_LAST, 0, TIME_START + INTERVAL,
                               &value));
    EXPECT_EQ_DOUBLE(1000, value);
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"51\"}", MQL_CF_LAST, 0, TIME_START + INTERVAL + 199,
                               &value));
    EXPECT_EQ_DOUBLE(1199, value);
    /* the series of the point that was not stored has the one that it had */
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"150\"}", MQL_CF_COUNT, 100 * INTERVAL,
                               TIME_START + 2 * INTERVAL, &value));
    EXPECT_EQ_DOUBLE(1, value);
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"150\"}", MQL_CF_LAST, 0, TIME_START, &value));
    EXPECT_EQ_DOUBLE(150, value);
    EXPECT_EQ_UINT64(3, mdb_rejected(mdb, MDB_INSERT_LATE));

    /* the results are not needed */
    ids[0] = series[20];
    times[0] = TIME_START + INTERVAL;
    values[0] = MDB_VALUE_GAUGE_INT64(-8);
    OK(mdb_insert_batch(mdb, 1, ids, times, values, INTERVAL, NULL, NULL) == 0);
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"20\"}", MQL_CF_LAST, 0, TIME_START + INTERVAL,
                               &value));
    EXPECT_EQ_DOUBLE(-8, value);

    /* no points */
    ticket = 77;
    OK(mdb_insert_batch(mdb, 0, NULL, NULL, NULL, INTERVAL, NULL, &ticket) == 0);
    EXPECT_EQ_UINT64(0, ticket);

    EXPECT_EQ_INT(EINVAL, mdb_insert_batch(NULL, 1, ids, times, values, INTERVAL, NULL, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_insert_batch(mdb, 1, NULL, times, values, INTERVAL, NULL, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_insert_batch(mdb, 1, ids, NULL, values, INTERVAL, NULL, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_insert_batch(mdb, 1, ids, times, NULL, INTERVAL, NULL, NULL));

    mdb_free(mdb);

    return 0;
}

/* Series that are inserted together, with points of the same time */
DEF_TEST(list)
{
    enum { SERIES = 7, UNKNOWN = 3 };

    mdb_t *mdb = test_mdb_new(0);
    OK(mdb != NULL);

    /* a series of every type of value, and an ID without series */
    static const mdb_value_type_t types[SERIES] = {
        MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_VALUE_TYPE_GAUGE_INT64, MDB_VALUE_TYPE_COUNTER_UINT64,
        MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_VALUE_TYPE_COUNTER_FLOAT64, MDB_VALUE_TYPE_GAUGE_INT64,
        MDB_VALUE_TYPE_INFO,
    };
    mdb_metric_id_t ids[SERIES];
    for (size_t i = 0; i < SERIES; i++) {
        char n[16];
        snprintf(n, sizeof(n), "%zu", i);
        label_set_t labels = {0};
        OK1(label_set_add(&labels, true, "n", n) == 0, "label_set_add");
        OK1(mdb_register_metric(mdb, "m", &labels, INTERVAL, &ids[i]) == 0,
            "mdb_register_metric");
        label_set_reset(&labels);
    }
    ids[UNKNOWN] = 424242;

    mdb_list_t *list = NULL;
    OK(mdb_list_create(mdb, SERIES, ids, types, INTERVAL, &list) == 0);
    OK(list != NULL);
    EXPECT_EQ_INT(SERIES, mdb_list_size(list));
    EXPECT_EQ_INT(0, mdb_list_size(NULL));

    uint64_t big = ((uint64_t)1 << 62) + 1;
    mdb_point_value_t values[SERIES] = {
        {.float64 = 1.5}, {.int64 = -3}, {.uint64 = big}, {.float64 = 99}, {.float64 = 2.5},
        {.uint64 = 1}, {.uint64 = 0},
    };
    static const double expect[SERIES] = {1.5, -3, 4611686018427387904.0, NAN, 2.5, 1, 1};
    uint8_t results[SERIES + 1];
    uint64_t ticket = 77;

    memset(results, 0xff, sizeof(results));
    OK(mdb_insert_list(mdb, list, TIME_START, values, results, &ticket) == 0);
    EXPECT_EQ_UINT64(0, ticket);
    for (size_t i = 0; i < SERIES; i++)
        OK1(results[i] == (i == UNKNOWN ? MDB_INSERT_UNKNOWN_ID : MDB_INSERT_OK),
            "result of every point");
    EXPECT_EQ_INT(0xff, results[SERIES]);
    EXPECT_EQ_UINT64(1, mdb_rejected(mdb, MDB_INSERT_UNKNOWN_ID));

    /* every value with its type */
    mql_timeseries_set_t *set = fetch(mdb, "m", MQL_CF_LAST, 0, TIME_START);
    OK(set != NULL);
    EXPECT_EQ_INT(SERIES, set->num);
    for (size_t i = 0; i < set->num; i++) {
        /* the result is sorted by its labels */
        label_pair_t *pair = label_set_read(set->ptr[i]->labels, "n");
        OK1(pair != NULL, "label of the series");
        size_t n = (size_t)atoi(pair->value);
        if (n == UNKNOWN) {
            OK1(!mql_bitmap_get(set->ptr[i]->valid, 0), "series without points");
        } else {
            OK1(mql_bitmap_get(set->ptr[i]->valid, 0), "series with a point");
            OK1(set->ptr[i]->value[0] == expect[n], "value of the series");
        }
    }
    mql_timeseries_set_free(set);

    /* the next points, and an integer that is 0 */
    values[0].float64 = 2.5;
    values[5].uint64 = 0;
    OK(mdb_insert_list(mdb, list, TIME_START + INTERVAL, values, NULL, NULL) == 0);
    double value = 0;
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"0\"}", MQL_CF_SUM, 10 * INTERVAL,
                               TIME_START + INTERVAL, &value));
    EXPECT_EQ_DOUBLE(4, value);
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"5\"}", MQL_CF_LAST, 0, TIME_START + INTERVAL,
                               &value));
    EXPECT_EQ_DOUBLE(0, value);
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"6\"}", MQL_CF_COUNT, 10 * INTERVAL,
                               TIME_START + INTERVAL, &value));
    EXPECT_EQ_DOUBLE(2, value);

    /* points that are older than the last ones: none is stored */
    OK(mdb_insert_list(mdb, list, TIME_START, values, results, NULL) == 0);
    for (size_t i = 0; i < SERIES; i++)
        OK1(results[i] == (i == UNKNOWN ? MDB_INSERT_UNKNOWN_ID : MDB_INSERT_LATE),
            "result of every point");
    EXPECT_EQ_UINT64(SERIES - 1, mdb_rejected(mdb, MDB_INSERT_LATE));
    EXPECT_EQ_UINT64(3, mdb_rejected(mdb, MDB_INSERT_UNKNOWN_ID));
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"6\"}", MQL_CF_COUNT, 10 * INTERVAL,
                               TIME_START + INTERVAL, &value));
    EXPECT_EQ_DOUBLE(2, value);

    /* another list with some of the series, in another order: the points of
     * a series are the ones of both lists */
    mdb_metric_id_t ids2[3] = {ids[4], ids[0], ids[1]};
    mdb_value_type_t types2[3] = {MDB_VALUE_TYPE_COUNTER_FLOAT64, MDB_VALUE_TYPE_GAUGE_FLOAT64,
                                  MDB_VALUE_TYPE_GAUGE_FLOAT64};
    mdb_list_t *list2 = NULL;
    OK(mdb_list_create(mdb, 3, ids2, types2, INTERVAL, &list2) == 0);
    mdb_point_value_t values2[3] = {{.float64 = 3.5}, {.float64 = 8}, {.float64 = 0.25}};
    OK(mdb_insert_list(mdb, list2, TIME_START + 2 * INTERVAL, values2, results, NULL) == 0);
    EXPECT_EQ_INT(MDB_INSERT_OK, results[0]);
    EXPECT_EQ_INT(MDB_INSERT_OK, results[1]);
    EXPECT_EQ_INT(MDB_INSERT_OK, results[2]);
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"0\"}", MQL_CF_SUM, 10 * INTERVAL,
                               TIME_START + 2 * INTERVAL, &value));
    EXPECT_EQ_DOUBLE(12, value);
    /* a series can have points of another type than the ones that it had */
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"1\"}", MQL_CF_SUM, 10 * INTERVAL,
                               TIME_START + 2 * INTERVAL, &value));
    EXPECT_EQ_DOUBLE(-3 - 3 + 0.25, value);
    /* and the first list sees the points of the second one */
    OK(mdb_insert_list(mdb, list, TIME_START + 2 * INTERVAL, values, results, NULL) == 0);
    EXPECT_EQ_INT(MDB_INSERT_OK, results[0]);
    OK(mdb_insert_list(mdb, list, TIME_START + INTERVAL, values, results, NULL) == 0);
    EXPECT_EQ_INT(MDB_INSERT_LATE, results[0]);
    EXPECT_EQ_INT(MDB_INSERT_LATE, results[2]);
    mdb_list_free(mdb, list2);

    /* the same series twice in a list: the last value of the same time
     * wins, like in a batch */
    mdb_metric_id_t ids3[4] = {ids[1], ids[0], ids[1], ids[0]};
    mdb_value_type_t types3[4] = {MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_VALUE_TYPE_GAUGE_FLOAT64,
                                  MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_VALUE_TYPE_GAUGE_FLOAT64};
    mdb_list_t *list3 = NULL;
    OK(mdb_list_create(mdb, 4, ids3, types3, INTERVAL, &list3) == 0);
    EXPECT_EQ_INT(4, mdb_list_size(list3));
    mdb_point_value_t values3[4] = {{.float64 = 10}, {.float64 = 20}, {.float64 = 30},
                                    {.float64 = 40}};
    memset(results, 0xff, sizeof(results));
    OK(mdb_insert_list(mdb, list3, TIME_START + 3 * INTERVAL, values3, results, NULL) == 0);
    for (size_t i = 0; i < 4; i++)
        OK1(results[i] == MDB_INSERT_OK, "result of every point");
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"1\"}", MQL_CF_LAST, 0, TIME_START + 3 * INTERVAL,
                               &value));
    EXPECT_EQ_DOUBLE(30, value);
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"0\"}", MQL_CF_LAST, 0, TIME_START + 3 * INTERVAL,
                               &value));
    EXPECT_EQ_DOUBLE(40, value);
    EXPECT_EQ_INT(1, fetch_one(mdb, "m{n=\"0\"}", MQL_CF_COUNT, INTERVAL / 2,
                               TIME_START + 3 * INTERVAL, &value));
    EXPECT_EQ_DOUBLE(1, value);
    mdb_list_free(mdb, list3);

    /* a list without series */
    mdb_list_t *empty = NULL;
    OK(mdb_list_create(mdb, 0, NULL, NULL, INTERVAL, &empty) == 0);
    OK(empty != NULL);
    EXPECT_EQ_INT(0, mdb_list_size(empty));
    OK(mdb_insert_list(mdb, empty, TIME_START, NULL, NULL, NULL) == 0);
    mdb_list_free(mdb, empty);

    /* arguments that are not valid */
    mdb_value_type_t invalid[SERIES];
    memcpy(invalid, types, sizeof(invalid));
    invalid[2] = MDB_VALUE_TYPE_STATE_SET + 1;
    mdb_list_t *none = list;
    EXPECT_EQ_INT(EINVAL, mdb_list_create(mdb, SERIES, ids, invalid, INTERVAL, &none));
    OK(none == NULL);
    EXPECT_EQ_INT(EINVAL, mdb_list_create(NULL, SERIES, ids, types, INTERVAL, &none));
    EXPECT_EQ_INT(EINVAL, mdb_list_create(mdb, SERIES, NULL, types, INTERVAL, &none));
    EXPECT_EQ_INT(EINVAL, mdb_list_create(mdb, SERIES, ids, NULL, INTERVAL, &none));
    EXPECT_EQ_INT(EINVAL, mdb_list_create(mdb, SERIES, ids, types, INTERVAL, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_insert_list(NULL, list, TIME_START, values, NULL, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_insert_list(mdb, NULL, TIME_START, values, NULL, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_insert_list(mdb, list, TIME_START, NULL, NULL, NULL));

    mdb_list_free(mdb, list);
    mdb_list_free(mdb, NULL);
    mdb_list_free(NULL, NULL);
    mdb_free(mdb);

    return 0;
}

#define LIST_SERIES 200
#define LIST_SAMPLES 300

typedef struct {
    mdb_t *mdb;
    size_t id;
    size_t fails;
    bool *stop;
} insert_arg_t;

/* Every thread registers its series, at the same time than the other ones,
 * and it inserts its samples with a list. */
static void *thread_list(void *arg)
{
    insert_arg_t *ia = arg;
    mdb_metric_id_t ids[LIST_SERIES];
    mdb_value_type_t types[LIST_SERIES];
    mdb_point_value_t values[LIST_SERIES];
    uint8_t results[LIST_SERIES];

    threads_wait();

    for (size_t i = 0; i < LIST_SERIES; i++) {
        char thread[16];
        char n[16];
        snprintf(thread, sizeof(thread), "%zu", ia->id);
        snprintf(n, sizeof(n), "%zu", i);
        label_set_t labels = {0};
        if ((label_set_add(&labels, true, "thread", thread) != 0) ||
            (label_set_add(&labels, true, "n", n) != 0) ||
            (mdb_register_metric(ia->mdb, "m", &labels, INTERVAL, &ids[i]) != 0))
            ia->fails++;
        label_set_reset(&labels);
        types[i] = (i % 2) == 0 ? MDB_VALUE_TYPE_GAUGE_FLOAT64 : MDB_VALUE_TYPE_COUNTER_UINT64;
    }

    mdb_list_t *list = NULL;
    if (mdb_list_create(ia->mdb, LIST_SERIES, ids, types, INTERVAL, &list) != 0) {
        ia->fails++;
        return NULL;
    }

    for (size_t s = 0; s < LIST_SAMPLES; s++) {
        for (size_t i = 0; i < LIST_SERIES; i++) {
            if ((i % 2) == 0)
                values[i].float64 = (double)(s + i);
            else
                values[i].uint64 = s * 1000 + i;
        }
        if (mdb_insert_list(ia->mdb, list, TIME_START + s * INTERVAL, values, results,
                            NULL) != 0)
            ia->fails++;
        for (size_t i = 0; i < LIST_SERIES; i++) {
            if (results[i] != MDB_INSERT_OK)
                ia->fails++;
        }
    }

    mdb_list_free(ia->mdb, list);

    return NULL;
}

/* Queries of all the series while they are registered and inserted */
static void *thread_query(void *arg)
{
    insert_arg_t *ia = arg;
    uint64_t end = TIME_START + LIST_SAMPLES * INTERVAL;

    while (!__atomic_load_n(ia->stop, __ATOMIC_RELAXED)) {
        mql_timeseries_set_t *set = fetch(ia->mdb, "m", MQL_CF_COUNT, 2 * LIST_SAMPLES * INTERVAL,
                                          end);
        if (set == NULL) {
            ia->fails++;
            continue;
        }
        if (set->num > (THREADS * LIST_SERIES))
            ia->fails++;
        for (size_t i = 0; i < set->num; i++) {
            mql_timeseries_t *ts = set->ptr[i];
            if ((ts->name == NULL) || (strcmp(ts->name, "m") != 0) || (ts->labels.num != 2))
                ia->fails++;
            if (mql_bitmap_get(ts->valid, 0) && (ts->value[0] > LIST_SAMPLES))
                ia->fails++;
        }
        mql_timeseries_set_free(set);

        /* and one series, by its labels */
        double value = 0;
        if (fetch_one(ia->mdb, "m{thread=\"1\",n=\"7\"}", MQL_CF_LAST, 0, end, &value) < 0)
            ia->fails++;
    }

    return NULL;
}

/* New series, with other names, while the other threads insert */
static void *thread_register(void *arg)
{
    insert_arg_t *ia = arg;
    size_t n = 0;

    while (!__atomic_load_n(ia->stop, __ATOMIC_RELAXED)) {
        char name[32];
        snprintf(name, sizeof(name), "other%zu", n++ % 5000);
        if (mdb_insert_metric(ia->mdb, name, NULL, TIME_START + n, INTERVAL,
                              MDB_VALUE_GAUGE_INT64((int64_t)n)) != 0)
            ia->fails++;
    }

    return NULL;
}

DEF_TEST(threads_lists)
{
    mdb_t *mdb = test_mdb_new(2 * LIST_SAMPLES);
    OK(mdb != NULL);

    pthread_t threads[THREADS + 2];
    insert_arg_t args[THREADS + 2];
    bool stop = false;

    threads_go(false);
    for (size_t i = 0; i < (THREADS + 2); i++) {
        args[i] = (insert_arg_t){.mdb = mdb, .id = i, .stop = &stop};
        void *(*start)(void *) = i < THREADS ? thread_list
                                             : (i == THREADS ? thread_query : thread_register);
        OK1(pthread_create(&threads[i], NULL, start, &args[i]) == 0, "pthread_create");
    }
    threads_go(true);

    size_t fails = 0;
    for (size_t i = 0; i < (THREADS + 2); i++) {
        if (i == THREADS)
            __atomic_store_n(&stop, true, __ATOMIC_RELAXED);
        OK1(pthread_join(threads[i], NULL) == 0, "pthread_join");
        fails += args[i].fails;
    }
    EXPECT_EQ_INT(0, fails);

    /* all the points of all the series are there */
    uint64_t end = TIME_START + (LIST_SAMPLES - 1) * INTERVAL;
    mql_timeseries_set_t *set = fetch(mdb, "m", MQL_CF_COUNT, 2 * LIST_SAMPLES * INTERVAL, end);
    OK(set != NULL);
    EXPECT_EQ_INT(THREADS * LIST_SERIES, set->num);
    for (size_t i = 0; i < set->num; i++) {
        if (!mql_bitmap_get(set->ptr[i]->valid, 0) || (set->ptr[i]->value[0] != LIST_SAMPLES))
            fails++;
    }
    mql_timeseries_set_free(set);
    EXPECT_EQ_INT(0, fails);

    set = fetch(mdb, "m{thread=\"2\"}", MQL_CF_LAST, 0, end);
    OK(set != NULL);
    EXPECT_EQ_INT(LIST_SERIES, set->num);
    for (size_t i = 0; i < set->num; i++) {
        label_pair_t *pair = label_set_read(set->ptr[i]->labels, "n");
        size_t n = pair != NULL ? (size_t)atoi(pair->value) : 0;
        double expect = (n % 2) == 0 ? (double)(LIST_SAMPLES - 1 + n)
                                     : (double)((LIST_SAMPLES - 1) * 1000 + n);
        if ((pair == NULL) || (set->ptr[i]->value[0] != expect))
            fails++;
    }
    mql_timeseries_set_free(set);
    EXPECT_EQ_INT(0, fails);

    EXPECT_EQ_UINT64(0, mdb_rejected(mdb, MDB_INSERT_LATE));
    EXPECT_EQ_UINT64(0, mdb_rejected(mdb, MDB_INSERT_UNKNOWN_ID));

    mdb_free(mdb);

    return 0;
}

#define SAME_SERIES 16
#define SAME_POINTS 20000
#define SAME_THREADS 4

typedef struct {
    mdb_t *mdb;
    size_t id;
    size_t fails;
    mdb_metric_id_t ids[SAME_SERIES];
    size_t stored[SAME_SERIES];
} same_arg_t;

/* The clock of the threads: every batch has a new time */
static uint64_t same_clock;

/* The threads insert in the same series, half of them with batches by ID and
 * the other half with a list, and every one has the series in another order:
 * the locks of the series of a batch are taken in the same order by all of
 * them. The times of all the threads are the ones of the same clock: a
 * thread that has an older time than the one that another thread has
 * already inserted loses its points. */
static void *thread_same(void *arg)
{
    same_arg_t *sa = arg;
    uint64_t times[SAME_SERIES];
    mdb_value_t values[SAME_SERIES];
    mdb_point_value_t points[SAME_SERIES];
    mdb_value_type_t types[SAME_SERIES];
    uint8_t results[SAME_SERIES];
    mdb_list_t *list = NULL;
    bool by_list = (sa->id % 2) == 1;

    for (size_t i = 0; i < SAME_SERIES; i++)
        types[i] = MDB_VALUE_TYPE_GAUGE_FLOAT64;
    if (by_list &&
        (mdb_list_create(sa->mdb, SAME_SERIES, sa->ids, types, INTERVAL, &list) != 0)) {
        sa->fails++;
        return NULL;
    }

    threads_wait();

    for (size_t p = 0; p < SAME_POINTS; p++) {
        uint64_t time = TIME_START + __atomic_add_fetch(&same_clock, 1, __ATOMIC_RELAXED);
        int status = 0;

        if (by_list) {
            for (size_t i = 0; i < SAME_SERIES; i++)
                points[i].float64 = 1;
            status = mdb_insert_list(sa->mdb, list, time, points, results, NULL);
        } else {
            for (size_t i = 0; i < SAME_SERIES; i++) {
                times[i] = time;
                values[i] = MDB_VALUE_GAUGE_FLOAT64(1);
            }
            status = mdb_insert_batch(sa->mdb, SAME_SERIES, sa->ids, times, values, INTERVAL,
                                      results, NULL);
        }
        if (status != 0)
            sa->fails++;

        for (size_t i = 0; i < SAME_SERIES; i++) {
            if (results[i] == MDB_INSERT_OK)
                sa->stored[i]++;
            else if (results[i] != MDB_INSERT_LATE)
                sa->fails++;
        }
    }

    mdb_list_free(sa->mdb, list);

    return NULL;
}

/* Several threads that insert in the same series: the points that are
 * stored are the ones that the threads were told, and no thread waits for
 * another one forever: if the locks of the series of a batch were taken in
 * the order of the batch this test would not end.
 *
 * With ThreadSanitizer the tests of this file need
 * TSAN_OPTIONS=detect_deadlocks=0: a batch has the locks of all its series,
 * and its detector of the order of the locks only follows 64 locks of a
 * thread. */
DEF_TEST(threads_same_series)
{
    /* all the points are kept */
    mdb_t *mdb = test_mdb_new(2 * SAME_THREADS * SAME_POINTS);
    OK(mdb != NULL);

    pthread_t threads[SAME_THREADS];
    static same_arg_t args[SAME_THREADS];
    mdb_metric_id_t ids[SAME_SERIES];
    /* where the series n is in the array of every thread */
    static size_t place[SAME_THREADS][SAME_SERIES];

    for (size_t i = 0; i < SAME_SERIES; i++) {
        char n[16];
        snprintf(n, sizeof(n), "%zu", i);
        label_set_t labels = {0};
        OK1(label_set_add(&labels, true, "n", n) == 0, "label_set_add");
        OK1(mdb_register_metric(mdb, "m", &labels, INTERVAL, &ids[i]) == 0,
            "mdb_register_metric");
        label_set_reset(&labels);
    }

    threads_go(false);
    same_clock = 0;
    for (size_t t = 0; t < SAME_THREADS; t++) {
        args[t].mdb = mdb;
        args[t].id = t;
        args[t].fails = 0;
        memset(args[t].stored, 0, sizeof(args[t].stored));
        for (size_t i = 0; i < SAME_SERIES; i++) {
            /* the order of the IDs, the opposite one and two other ones */
            size_t n = i;
            if (t == 1)
                n = SAME_SERIES - 1 - i;
            else if (t == 2)
                n = (i * 5 + 3) % SAME_SERIES;
            else if (t == 3)
                n = (i * 11 + 7) % SAME_SERIES;
            args[t].ids[i] = ids[n];
            place[t][n] = i;
        }
        OK1(pthread_create(&threads[t], NULL, thread_same, &args[t]) == 0, "pthread_create");
    }
    threads_go(true);

    size_t fails = 0;
    for (size_t t = 0; t < SAME_THREADS; t++) {
        OK1(pthread_join(threads[t], NULL) == 0, "pthread_join");
        fails += args[t].fails;
    }
    EXPECT_EQ_INT(0, fails);

    uint64_t end = TIME_START + SAME_THREADS * SAME_POINTS;
    mql_timeseries_set_t *set = fetch(mdb, "m", MQL_CF_COUNT, 100 * SAME_POINTS, end);
    OK(set != NULL);
    EXPECT_EQ_INT(SAME_SERIES, set->num);
    size_t late = 0;
    for (size_t i = 0; i < set->num; i++) {
        label_pair_t *pair = label_set_read(set->ptr[i]->labels, "n");
        size_t n = pair != NULL ? (size_t)atoi(pair->value) : 0;
        size_t stored = 0;
        for (size_t t = 0; t < SAME_THREADS; t++)
            stored += args[t].stored[place[t][n]];
        if ((pair == NULL) || !mql_bitmap_get(set->ptr[i]->valid, 0) ||
            (set->ptr[i]->value[0] != (double)stored))
            fails++;
        /* the first point of a series is always stored */
        if (stored == 0)
            fails++;
        late += SAME_THREADS * SAME_POINTS - stored;
    }
    mql_timeseries_set_free(set);
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_UINT64(late, mdb_rejected(mdb, MDB_INSERT_LATE));
    /* a batch has the locks of all its series: all its points are stored,
     * or none of them */
    EXPECT_EQ_INT(0, late % SAME_SERIES);
    printf("same series: %zu points of %d not stored, older than the last one\n", late,
           SAME_THREADS * SAME_POINTS * SAME_SERIES);

    mdb_free(mdb);

    return 0;
}

static int str_cmp(const void *a, const void *b)
{
    return strcmp(*(char * const *)a, *(char * const *)b);
}

/* The list has these strings, in any order, and it is freed */
static bool strlist_is(strlist_t *sl, size_t num, ...)
{
    if (sl == NULL)
        return false;

    bool equal = sl->size == num;

    if (equal && (num > 1))
        qsort(sl->ptr, sl->size, sizeof(*sl->ptr), str_cmp);

    va_list ap;
    va_start(ap, num);
    for (size_t i = 0; i < num; i++) {
        const char *str = va_arg(ap, const char *);
        if (equal && (strcmp(sl->ptr[i], str) != 0))
            equal = false;
    }
    va_end(ap);

    strlist_free(sl);

    return equal;
}

static int insert_labels(mdb_t *mdb, const char *metric, const char *host, const char *dev,
                         uint64_t time, double value)
{
    label_set_t labels = {0};
    int status = 0;

    if (host != NULL)
        status |= label_set_add(&labels, true, "host", host);
    if (dev != NULL)
        status |= label_set_add(&labels, true, "dev", dev);
    status |= mdb_insert_metric(mdb, metric, &labels, time, INTERVAL,
                                MDB_VALUE_GAUGE_FLOAT64(value));
    label_set_reset(&labels);

    return status;
}

/* The names of the metrics, of their labels and of their values, and the
 * series of a selector: the same ones with every index */
DEF_TEST(index)
{
    mdb_t *mdb = test_mdb_new(0);
    OK(mdb != NULL);

    OK(strlist_is(mdb_get_metrics(mdb), 0));

    OK(insert_labels(mdb, "disk", "a", "sda", TIME_START, 1) == 0);
    OK(insert_labels(mdb, "disk", "a", "sdb", TIME_START, 2) == 0);
    OK(insert_labels(mdb, "disk", "b", "sda", TIME_START, 3) == 0);
    OK(insert_labels(mdb, "load", "a", NULL, TIME_START, 4) == 0);
    OK(insert_labels(mdb, "load", "c", NULL, TIME_START, 5) == 0);
    OK(insert_labels(mdb, "uptime", NULL, NULL, TIME_START, 6) == 0);

    OK(strlist_is(mdb_get_metrics(mdb), 3, "disk", "load", "uptime"));

    char disk[] = "disk";
    char load[] = "load";
    char uptime[] = "uptime";
    char nope[] = "nope";
    char host[] = "host";
    char dev[] = "dev";

    OK(strlist_is(mdb_get_metric_label(mdb, disk), 2, "dev", "host"));
    OK(strlist_is(mdb_get_metric_label(mdb, load), 1, "host"));
    OK(strlist_is(mdb_get_metric_label(mdb, uptime), 0));
    OK(mdb_get_metric_label(mdb, nope) == NULL);

    OK(strlist_is(mdb_get_metric_label_value(mdb, disk, host), 2, "a", "b"));
    OK(strlist_is(mdb_get_metric_label_value(mdb, disk, dev), 2, "sda", "sdb"));
    OK(strlist_is(mdb_get_metric_label_value(mdb, load, host), 2, "a", "c"));
    /* a label of other metrics, a label of no metric and a metric that
     * does not exist */
    OK(mdb_get_metric_label_value(mdb, load, dev) == NULL);
    OK(mdb_get_metric_label_value(mdb, load, nope) == NULL);
    OK(mdb_get_metric_label_value(mdb, nope, host) == NULL);
    OK(mdb_get_metric_label_value(mdb, uptime, host) == NULL);

    /* the series of a selector */
    static const struct {
        const char *selector;
        size_t series;
        double sum;
    } selectors[] = {
        {"disk", 3, 6},
        {"disk{host=\"a\"}", 2, 3},
        {"disk{host=\"a\",dev=\"sdb\"}", 1, 2},
        {"disk{host=\"c\"}", 0, 0},
        {"{host=\"a\"}", 3, 7},
        {"{dev=\"sda\"}", 2, 4},
        {"{host=\"a\",dev=\"sda\"}", 1, 1},
        {"{host=~\"a|c\"}", 4, 12},
        {"{host!=\"a\",__name__=~\".+\"}", 3, 14},
        {"{host=\"\",__name__=~\".+\"}", 1, 6},
        {"{dev=\"\",host=\"a\"}", 1, 4},
        {"{dev!=\"\"}", 3, 6},
        {"{host=(\"b\",\"c\",\"nope\")}", 2, 8},
        {"{__name__=~\"lo.*|up.*\"}", 3, 15},
        {"{__name__=\"load\",host=\"c\"}", 1, 5},
        {"nope", 0, 0},
        {"{nolabel=\"x\"}", 0, 0},
    };

    int fails = 0;
    for (size_t i = 0; i < (sizeof(selectors) / sizeof(selectors[0])); i++) {
        mql_timeseries_set_t *set = fetch_selector(mdb, selectors[i].selector, MQL_CF_LAST, 0,
                                                   TIME_START);
        if (set == NULL) {
            printf("selector '%s' failed\n", selectors[i].selector);
            fails++;
            continue;
        }

        double sum = 0;
        for (size_t j = 0; j < set->num; j++)
            sum += set->ptr[j]->value[0];
        if ((set->num != selectors[i].series) || (sum != selectors[i].sum)) {
            printf("selector '%s': %zu series that sum %g\n", selectors[i].selector, set->num,
                   sum);
            fails++;
        }

        mql_timeseries_set_free(set);
    }
    EXPECT_EQ_INT(0, fails);

    mdb_free(mdb);

    return 0;
}

/* What the database has, and what it has done */
DEF_TEST(stats)
{
    /* only one point of every series is kept: the blocks are freed */
    mdb_t *mdb = test_mdb_new(1);
    OK(mdb != NULL);

    mdb_stats_t stats;
    memset(&stats, 0xff, sizeof(stats));
    OK(mdb_stats(mdb, &stats) == 0);
    EXPECT_EQ_UINT64(0, stats.series);
    EXPECT_EQ_UINT64(0, stats.metrics);
    EXPECT_EQ_UINT64(0, stats.labels);
    EXPECT_EQ_UINT64(0, stats.label_values);
    EXPECT_EQ_UINT64(0, stats.families);
    EXPECT_EQ_UINT64(0, stats.index_ids);
    EXPECT_EQ_UINT64(0, stats.blocks);
    EXPECT_EQ_UINT64(0, stats.series_created);
    EXPECT_EQ_UINT64(0, stats.points_inserted);
    EXPECT_EQ_UINT64(0, stats.blocks_sealed);
    EXPECT_EQ_UINT64(0, stats.blocks_freed);
    EXPECT_EQ_UINT64(0, stats.queries);
    for (size_t i = 0; i < MDB_INSERT_RESULTS; i++)
        OK1(stats.points_rejected[i] == 0, "points that were not stored");

    /* three metrics, two labels and five values of them: the hosts a, b and
     * c and the devices sda and sdb */
    OK(insert_labels(mdb, "disk", "a", "sda", TIME_START, 1) == 0);
    OK(insert_labels(mdb, "disk", "a", "sdb", TIME_START, 2) == 0);
    OK(insert_labels(mdb, "disk", "b", "sda", TIME_START, 3) == 0);
    OK(insert_labels(mdb, "load", "a", NULL, TIME_START, 4) == 0);
    OK(insert_labels(mdb, "load", "c", NULL, TIME_START, 5) == 0);
    OK(insert_labels(mdb, "uptime", NULL, NULL, TIME_START, 6) == 0);

    OK(mdb_stats(mdb, &stats) == 0);
    EXPECT_EQ_UINT64(6, stats.series);
    EXPECT_EQ_UINT64(3, stats.metrics);
    EXPECT_EQ_UINT64(2, stats.labels);
    if (run_index == MDB_INDEX_GLOBAL) {
        /* the host a is of two metrics, and it is one value */
        EXPECT_EQ_UINT64(5, stats.label_values);
        /* the sets of the 3 names, of the 2 labels and of their 5 values */
        EXPECT_EQ_UINT64(3 + 2 + 5, stats.index_sets);
    } else {
        /* the host a is of two metrics: once in every one of them */
        EXPECT_EQ_UINT64(2 + 2 + 2, stats.label_values);
        EXPECT_EQ_UINT64(3 + 3 + 6, stats.index_sets);
    }
    /* every series in the set of its name, and its 8 labels in the set of
     * the label and in the one of its value */
    EXPECT_EQ_UINT64(6 + 2 * 8, stats.index_ids);
    /* the names of the metrics, of the labels and of their values, and
     * the name of the label of the names in its index */
    EXPECT_EQ_UINT64(3 + 2 + 5 + (run_index == MDB_INDEX_GLOBAL ? 1 : 0), stats.strings);
    EXPECT_EQ_UINT64(0, stats.families);
    EXPECT_EQ_UINT64(6, stats.series_created);
    EXPECT_EQ_UINT64(6, stats.points_inserted);
    EXPECT_EQ_UINT64(0, stats.blocks);

    /* the points of all the ways to insert, the stored ones and the other
     * ones */
    mdb_metric_id_t id = 0;
    label_set_t labels = {0};
    OK(mdb_register_metric(mdb, "uptime", NULL, INTERVAL, &id) == 0);
    EXPECT_EQ_UINT64(6, id);
    OK(mdb_register_metric(mdb, "boot", NULL, INTERVAL, &id) == 0);
    EXPECT_EQ_UINT64(7, id);

    OK(mdb_insert_metric_id(mdb, id, TIME_START, INTERVAL, MDB_VALUE_GAUGE_INT64(1)) == 0);
    EXPECT_EQ_INT(ERANGE, mdb_insert_metric_id(mdb, id, TIME_START - 1, INTERVAL,
                                               MDB_VALUE_GAUGE_INT64(1)));
    EXPECT_EQ_INT(ENOENT, mdb_insert_metric_id(mdb, 99, TIME_START, INTERVAL,
                                               MDB_VALUE_GAUGE_INT64(1)));
    EXPECT_EQ_INT(ERANGE, insert_labels(mdb, "uptime", NULL, NULL, TIME_START - 1, 6));

    mdb_metric_id_t ids[4] = {id, 6, 99, id};
    uint64_t times[4] = {TIME_START + 1, TIME_START + 1, TIME_START + 1, TIME_START};
    mdb_value_t values[4] = {MDB_VALUE_GAUGE_INT64(1), MDB_VALUE_GAUGE_INT64(2),
                             MDB_VALUE_GAUGE_INT64(3), MDB_VALUE_GAUGE_INT64(4)};
    OK(mdb_insert_batch(mdb, 4, ids, times, values, INTERVAL, NULL, NULL) == 0);

    mdb_value_type_t types[3] = {MDB_VALUE_TYPE_GAUGE_INT64, MDB_VALUE_TYPE_GAUGE_INT64,
                                 MDB_VALUE_TYPE_GAUGE_INT64};
    mdb_point_value_t points[3] = {{.int64 = 5}, {.int64 = 6}, {.int64 = 7}};
    mdb_list_t *list = NULL;
    OK(mdb_list_create(mdb, 3, ids, types, INTERVAL, &list) == 0);
    OK(mdb_insert_list(mdb, list, TIME_START + 2, points, NULL, NULL) == 0);
    OK(mdb_insert_list(mdb, list, TIME_START + 2, points, NULL, NULL) == 0);
    OK(mdb_insert_list(mdb, list, TIME_START, points, NULL, NULL) == 0);
    mdb_list_free(mdb, list);

    metric_family_t fam = {.name = "temp", .help = "temperature", .type = METRIC_TYPE_GAUGE};
    metric_t m = {.value = VALUE_GAUGE(9.0), .time = MS_TO_CDTIME_T(TIME_START),
                  .interval = MS_TO_CDTIME_T(INTERVAL)};
    OK(metric_label_set(&m, "host", "a") == 0);
    OK(metric_family_metric_append(&fam, m) == 0);
    OK(metric_family_metric_append(&fam, m) == 0);
    m.time = MS_TO_CDTIME_T(TIME_START - 1);
    OK(metric_family_metric_append(&fam, m) == 0);
    metric_reset(&m, METRIC_TYPE_GAUGE);
    OK(mdb_insert_metric_family(mdb, &fam) == 0);
    metric_family_metric_reset(&fam);

    OK(mdb_stats(mdb, &stats) == 0);
    EXPECT_EQ_UINT64(8, stats.series);
    EXPECT_EQ_UINT64(5, stats.metrics);
    EXPECT_EQ_UINT64(2, stats.labels);
    EXPECT_EQ_UINT64(1, stats.families);
    EXPECT_EQ_UINT64(8, stats.series_created);
    /* 6 before, 1 by ID, 2 of the batch, 2 + 2 of the list and 2 of the family */
    EXPECT_EQ_UINT64(6 + 1 + 2 + 4 + 2, stats.points_inserted);
    /* 2 before the batch, 1 of the batch, 2 of the list and 1 of the family */
    EXPECT_EQ_UINT64(2 + 1 + 2 + 1, stats.points_rejected[MDB_INSERT_LATE]);
    /* 1 by ID, 1 of the batch and 3 of the list */
    EXPECT_EQ_UINT64(1 + 1 + 3, stats.points_rejected[MDB_INSERT_UNKNOWN_ID]);
    EXPECT_EQ_UINT64(0, stats.points_rejected[MDB_INSERT_OK]);
    EXPECT_EQ_UINT64(0, stats.points_rejected[MDB_INSERT_ERROR]);
    EXPECT_EQ_UINT64(stats.points_rejected[MDB_INSERT_LATE], mdb_rejected(mdb, MDB_INSERT_LATE));
    label_set_reset(&labels);

    /* a point of another type than the ones of the head seals it: the
     * integer of the batch after the double of uptime */
    EXPECT_EQ_UINT64(1, stats.blocks_sealed);
    EXPECT_EQ_UINT64(0, stats.blocks_freed);
    EXPECT_EQ_UINT64(1, stats.blocks);

    /* the blocks: a head of 128 points is sealed with the next point, and
     * the block is freed when another one has the points that are kept */
    for (size_t i = 1; i <= 300; i++)
        OK1(insert_labels(mdb, "load", "a", NULL, TIME_START + i * INTERVAL, 1) == 0,
            "mdb_insert_metric");
    OK(mdb_stats(mdb, &stats) == 0);
    EXPECT_EQ_UINT64(1 + 2, stats.blocks_sealed);
    EXPECT_EQ_UINT64(1, stats.blocks_freed);
    EXPECT_EQ_UINT64(2, stats.blocks);
    EXPECT_EQ_UINT64(15 + 300, stats.points_inserted);

    /* the queries: the selectors that are read, with their series and
     * their points */
    EXPECT_EQ_UINT64(0, stats.queries);
    mql_timeseries_set_t *set = fetch(mdb, "disk", MQL_CF_LAST, 0, TIME_START);
    OK(set != NULL);
    mql_timeseries_set_free(set);
    set = fetch(mdb, "nope", MQL_CF_LAST, 0, TIME_START);
    OK(set != NULL);
    mql_timeseries_set_free(set);
    OK(mdb_stats(mdb, &stats) == 0);
    EXPECT_EQ_UINT64(2, stats.queries);
    EXPECT_EQ_UINT64(0, stats.queries_failed);
    EXPECT_EQ_UINT64(3, stats.query_series);
    EXPECT_EQ_UINT64(3, stats.query_points);

    /* the points of the block and of the head of a series */
    set = fetch(mdb, "load{host=\"a\"}", MQL_CF_COUNT, 1000 * INTERVAL,
                TIME_START + 300 * INTERVAL);
    OK(set != NULL);
    EXPECT_EQ_INT(1, set->num);
    EXPECT_EQ_DOUBLE(128 + 45, set->ptr[0]->value[0]);
    mql_timeseries_set_free(set);
    OK(mdb_stats(mdb, &stats) == 0);
    EXPECT_EQ_UINT64(3, stats.queries);
    EXPECT_EQ_UINT64(4, stats.query_series);
    EXPECT_EQ_UINT64(3 + 128 + 45, stats.query_points);

    /* a query that fails: a series without interval has no range */
    OK(mdb_register_metric(mdb, "norange", NULL, 0, &id) == 0);
    OK(mdb_insert_metric_id(mdb, id, TIME_START, 0, MDB_VALUE_GAUGE_INT64(1)) == 0);
    OK(fetch(mdb, "norange", MQL_CF_LAST, 0, TIME_START) == NULL);
    OK(mdb_stats(mdb, &stats) == 0);
    EXPECT_EQ_UINT64(4, stats.queries);
    EXPECT_EQ_UINT64(1, stats.queries_failed);
    EXPECT_EQ_UINT64(4, stats.query_series);

    EXPECT_EQ_INT(EINVAL, mdb_stats(NULL, &stats));
    EXPECT_EQ_INT(EINVAL, mdb_stats(mdb, NULL));

    mdb_free(mdb);

    return 0;
}

/* Number of points of the series a that are in memory, -1 if the query fails */
static double memory_count(mdb_t *mdb, uint64_t range, uint64_t time)
{
    double value = 0;
    if (fetch_one(mdb, "a", MQL_CF_COUNT, range, time, &value) != 1)
        return -1;
    return value;
}

/* What is kept in memory of every series: its last points and, or, the
 * points of a time */
DEF_TEST(memory)
{
    enum { POINTS = 3000 };
    uint64_t second = 1000;
    uint64_t last = TIME_START + (POINTS - 1) * second;

    static const struct {
        size_t points;
        uint64_t duration;
        double min;
        double max;
    } windows[] = {
        /* by default 64 points: they are freed in blocks of 128 */
        {0, 0, 64, 64 + 256},
        {1, 0, 1, 1 + 256},
        {1000, 0, 1000, 1000 + 256},
        /* ten minutes of a series with a point every second */
        {1, 600 * 1000, 601, 601 + 256},
        {0, 600 * 1000, 601, 601 + 256},
        /* both of them: the one that has more points */
        {1000, 600 * 1000, 1000, 1000 + 256},
        {100, 1200 * 1000, 1201, 1201 + 256},
        /* all the points */
        {1, 3600 * 1000, POINTS, POINTS},
        {5000, 0, POINTS, POINTS},
    };

    int fails = 0;
    for (size_t w = 0; w < (sizeof(windows) / sizeof(windows[0])); w++) {
        mdb_t *mdb = mdb_alloc();
        OK1(mdb != NULL, "mdb_alloc");
        mdb_config_t config = {.storage = MDB_STORAGE_MEMORY, .index = run_index,
                               .memory_points = windows[w].points,
                               .memory_duration = windows[w].duration};
        OK1(mdb_config(mdb, &config) == 0, "mdb_config");
        OK1(mdb_init(mdb) == 0, "mdb_init");

        for (size_t i = 0; i < POINTS; i++) {
            if (mdb_insert_metric(mdb, "a", NULL, TIME_START + i * second, second,
                                  MDB_VALUE_GAUGE_INT64((int64_t)i)) != 0)
                fails++;
        }

        double points = memory_count(mdb, 2 * POINTS * second, last);
        if ((points < windows[w].min) || (points > windows[w].max)) {
            printf("%zu points and %" PRIu64 " ms: %g points in memory, want from %g to %g\n",
                   windows[w].points, windows[w].duration, points, windows[w].min,
                   windows[w].max);
            fails++;
        }

        /* the points of the time that is kept are all there */
        if (windows[w].duration > 0) {
            double want = (double)(windows[w].duration / second);
            if (want > POINTS)
                want = POINTS;
            if (memory_count(mdb, windows[w].duration, last) != want)
                fails++;
        }

        mdb_free(mdb);
    }
    EXPECT_EQ_INT(0, fails);

    return 0;
}

/* The options of the databases in disk of the tests: the points that they
 * keep in memory, 0 for the default ones, and the thread that synchronizes
 * the WAL, that they do not have if it is not asked for: the operations
 * of their files are then always the same ones. */
static size_t disk_memory_points;
static bool disk_sync_thread;
static bool disk_flush_thread;
static uint64_t disk_wal_sync;
static uint64_t disk_wal_size;
static uint64_t disk_query_read;
static size_t disk_flush_strips;

/* The time of the first step of the tests of the WAL and of the flush: in
 * some of them the steps are of two days. */
static uint64_t journal_base = TIME_START;

/* A test starts with the options that it does not set as they are by
 * default: one that failed before could not leave them so. */
static void disk_defaults(void)
{
    disk_memory_points = 0;
    disk_sync_thread = false;
    disk_flush_thread = false;
    disk_wal_sync = 0;
    disk_wal_size = 0;
    disk_query_read = 0;
    disk_flush_strips = 0;
    journal_base = TIME_START;
}

/* A database with the storage in disk, in the files of io: it is not
 * open. */
static mdb_t *disk_new(mdb_io_t *io)
{
    mdb_t *mdb = mdb_alloc();
    if (mdb == NULL)
        return NULL;

    char path[] = "db";
    mdb_config_t config = {.storage = MDB_STORAGE_DISK, .path = path, .index = run_index,
                           .memory_points = disk_memory_points, .wal_sync = disk_wal_sync,
                           .wal_size = disk_wal_size, .query_read = disk_query_read};
    if ((mdb_config(mdb, &config) != 0) || (mdb_set_io(mdb, io) != 0) || (mdb_init(mdb) != 0)) {
        mdb_free(mdb);
        return NULL;
    }
    mdb_set_sync_thread(mdb, disk_sync_thread);
    mdb_set_flush_thread(mdb, disk_flush_thread);
    mdb_set_flush_strips(mdb, disk_flush_strips);
    /* the files are the ones of the flushes: the merges, the retention and
     * what they do with the series are in maintain_test.c */
    mdb_set_maintain_thread(mdb, false);

    return mdb;
}

/* The database open: with its series and with the points of its WAL. */
static mdb_t *disk_open(mdb_io_t *io)
{
    mdb_t *mdb = disk_new(io);

    if ((mdb != NULL) && ((mdb_load_index(mdb) != 0) || (mdb_load_data(mdb) != 0) ||
                          (mdb_replay_journal(mdb) != 0))) {
        mdb_free(mdb);
        return NULL;
    }

    return mdb;
}

enum { DISK_SERIES = 40 };

/* The series number n of the tests of the disk: one of three metrics. Its
 * ID is 0 if it is not registered. */
static mdb_metric_id_t disk_register(mdb_t *mdb, size_t n)
{
    char metric[32];
    char host[32];
    label_set_t labels = {0};
    mdb_metric_id_t id = 0;

    snprintf(metric, sizeof(metric), "disk_metric_%zu", n % 3);
    snprintf(host, sizeof(host), "host%zu", n);

    if ((label_set_add(&labels, true, "host", host) != 0) ||
        (((n % 2) == 0) && (label_set_add(&labels, true, "dev", "sda") != 0)) ||
        (mdb_register_metric(mdb, metric, &labels, INTERVAL, &id) != 0))
        id = 0;
    label_set_reset(&labels);

    return id;
}

static const char *disk_names(mdb_io_t *io, const char *path)
{
    static char buf[512];
    mdb_io_list_t list = {0};
    size_t len = 0;

    buf[0] = '\0';
    if (mdb_io_list(io, path, &list) == 0) {
        for (size_t i = 0; i < list.num; i++) {
            int n = snprintf(buf + len, sizeof(buf) - len, "%s%s", i > 0 ? " " : "",
                             list.entries[i].name);
            if ((n < 0) || ((size_t)n >= (sizeof(buf) - len)))
                break;
            len += (size_t)n;
        }
    }
    mdb_io_list_free(&list);

    return buf;
}

static int disk_flip(mdb_io_t *io, const char *path, uint64_t offset)
{
    mdb_io_file_t *file = NULL;
    uint8_t byte = 0;

    int status = mdb_io_open(io, path, MDB_IO_WRITE, &file);
    if (status != 0)
        return status;

    status = mdb_io_pread_all(file, &byte, 1, offset);
    if (status == 0) {
        byte ^= 0x08;
        status = mdb_io_pwrite(file, &byte, 1, offset);
    }
    mdb_io_close(file);

    return status;
}

/* The series and the families of a database in disk are the same ones,
 * with their IDs, when it is opened again */
DEF_TEST(disk)
{
    disk_defaults();
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    mdb_metric_id_t ids[DISK_SERIES] = {0};

    mdb_t *mdb = disk_new(io);
    OK(mdb != NULL);
    /* it is not open */
    EXPECT_EQ_INT(0, disk_register(mdb, 0));
    OK(mdb_load_index(mdb) == 0);
    OK(mdb_load_index(mdb) != 0);
    OK(mdb_set_io(mdb, io) != 0);
    EXPECT_EQ_STR("LOCK MANIFEST catalog corrupt data tmp wal", disk_names(io, "db"));
    /* its data files are read before its WAL, and only once */
    OK(mdb_replay_journal(mdb) != 0);
    OK(mdb_load_data(mdb) == 0);
    OK(mdb_load_data(mdb) != 0);
    /* and its WAL is not read */
    EXPECT_EQ_INT(0, disk_register(mdb, 0));
    OK(mdb_replay_journal(mdb) == 0);

    /* a new database: the IDs from 1 */
    int fails = 0;
    for (size_t n = 0; n < 20; n++) {
        ids[n] = disk_register(mdb, n);
        if (ids[n] != (n + 1))
            fails++;
        if (disk_register(mdb, n) != ids[n])
            fails++;
        if (mdb_insert_metric_id(mdb, ids[n], TIME_START, INTERVAL,
                                 MDB_VALUE_GAUGE_FLOAT64((double)n)) != 0)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);

    /* a family, with the series of its metric, and one without help */
    char name[] = "disk_family";
    char help[] = "What it measures.";
    char unit[] = "bytes";
    metric_family_t fam = {.name = name, .help = help, .unit = unit, .type = METRIC_TYPE_COUNTER};
    metric_t m = {.value = VALUE_COUNTER(5), .time = TIME_T_TO_CDTIME_T(TIME_START / 1000),
                  .interval = TIME_T_TO_CDTIME_T(10)};
    EXPECT_EQ_INT(0, metric_label_set(&m, "host", "family_host"));
    EXPECT_EQ_INT(0, metric_family_metric_append(&fam, m));
    metric_reset(&m, METRIC_TYPE_COUNTER);
    EXPECT_EQ_INT(0, mdb_insert_metric_family(mdb, &fam));
    EXPECT_EQ_INT(0, mdb_insert_metric_family(mdb, &fam));
    metric_family_metric_reset(&fam);
    char other_name[] = "disk_other";
    metric_family_t other = {.name = other_name, .type = METRIC_TYPE_GAUGE};
    EXPECT_EQ_INT(0, mdb_insert_metric_family(mdb, &other));

    mdb_stats_t stats;
    EXPECT_EQ_INT(0, mdb_stats(mdb, &stats));
    EXPECT_EQ_UINT64(21, stats.series);
    EXPECT_EQ_UINT64(4, stats.metrics);

    /* Only one has the database */
    mdb_t *second = disk_new(io);
    OK(second != NULL);
    OK(mdb_load_index(second) != 0);
    mdb_free(second);

    OK(mdb_shutdown(mdb) == 0);
    EXPECT_EQ_INT(0, mdb_io_mem_pending(io));
    mdb_free(mdb);
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));

    /* It is opened again: the same series with the same IDs, in the
     * indexes too, and with their points, that are in the WAL. */
    mdb = disk_open(io);
    OK(mdb != NULL);
    EXPECT_EQ_INT(0, mdb_stats(mdb, &stats));
    EXPECT_EQ_UINT64(21, stats.series);
    EXPECT_EQ_UINT64(4, stats.metrics);
    EXPECT_EQ_UINT64(0, stats.series_created);
    for (size_t n = 0; n < 20; n++) {
        if (disk_register(mdb, n) != ids[n])
            fails++;
    }
    EXPECT_EQ_INT(0, fails);

    /* strlist_is frees the list */
    char metric_one[] = "disk_metric_1";
    char metric_zero[] = "disk_metric_0";
    char label_host[] = "host";
    OK(strlist_is(mdb_get_metric_label_value(mdb, metric_one, label_host), 7, "host1", "host10",
                  "host13", "host16", "host19", "host4", "host7"));
    OK(strlist_is(mdb_get_metric_label(mdb, metric_zero), 2, "dev", "host"));

    double value = 0;
    EXPECT_EQ_INT(1, fetch_one(mdb, "disk_metric_1{host=\"host4\"}", MQL_CF_LAST, 60000,
                               TIME_START + 1000, &value));
    EXPECT_EQ_DOUBLE(4, value);
    EXPECT_EQ_INT(1, fetch_one(mdb, "{host=\"family_host\"}", MQL_CF_LAST, 60000,
                               TIME_START + 1000, &value));
    EXPECT_EQ_DOUBLE(5, value);
    EXPECT_EQ_INT(0, mdb_insert_metric_id(mdb, ids[4], TIME_START + 500, INTERVAL,
                                          MDB_VALUE_GAUGE_FLOAT64(44)));
    EXPECT_EQ_INT(1, fetch_one(mdb, "disk_metric_1{host=\"host4\"}", MQL_CF_LAST, 60000,
                               TIME_START + 1000, &value));
    EXPECT_EQ_DOUBLE(44, value);
    EXPECT_EQ_INT(1, fetch_one(mdb, "{host=\"host4\"}", MQL_CF_LAST, 60000, TIME_START + 1000,
                               &value));

    mdb_family_metric_list_t *families = mdb_get_metric_family(mdb);
    OK(families != NULL);
    EXPECT_EQ_INT(2, families->num);
    size_t found = 0;
    for (size_t i = 0; i < families->num; i++) {
        mdb_family_metric_t *f = &families->ptr[i];
        if (strcmp(f->name, "disk_family") == 0) {
            EXPECT_EQ_STR("What it measures.", f->help);
            EXPECT_EQ_STR("bytes", f->unit);
            EXPECT_EQ_INT(METRIC_TYPE_COUNTER, f->type);
            found++;
        } else if (strcmp(f->name, "disk_other") == 0) {
            OK(f->help == NULL);
            OK(f->unit == NULL);
            EXPECT_EQ_INT(METRIC_TYPE_GAUGE, f->type);
            found++;
        }
    }
    EXPECT_EQ_INT(2, found);
    mdb_family_metric_list_free(families);

    /* The new series have IDs after all the ones that the database could
     * give before: its reserve */
    for (size_t n = 20; n < 30; n++) {
        ids[n] = disk_register(mdb, n);
        if (ids[n] != (65537 + (n - 20)))
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(0, mdb_stats(mdb, &stats));
    EXPECT_EQ_UINT64(10, stats.series_created);

    /* The process ends without the shutdown: what it wrote is in the
     * files. If the power is cut too, the series that were not durable
     * are lost, and their IDs are not given again. */
    mdb_free(mdb);
    mdb_io_t *cut = mdb_io_mem_clone(io);
    OK(cut != NULL);
    EXPECT_EQ_INT(0, mdb_io_mem_crash(cut, NULL, NULL));

    mdb = disk_open(io);
    OK(mdb != NULL);
    EXPECT_EQ_INT(0, mdb_stats(mdb, &stats));
    EXPECT_EQ_UINT64(31, stats.series);
    for (size_t n = 0; n < 30; n++) {
        if (disk_register(mdb, n) != ids[n])
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    OK(mdb_shutdown(mdb) == 0);
    mdb_free(mdb);

    mdb = disk_open(cut);
    OK(mdb != NULL);
    EXPECT_EQ_INT(0, mdb_stats(mdb, &stats));
    EXPECT_EQ_UINT64(21, stats.series);
    for (size_t n = 0; n < 30; n++) {
        mdb_metric_id_t id = disk_register(mdb, n);
        if (n < 20 ? (id != ids[n]) : (id != (2 * 65536 + 1 + (n - 20))))
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    mdb_free(mdb);
    mdb_io_mem_free(cut);

    /* A copy of the catalog with damage: nothing is lost, and the catalog
     * is written again with another number */
    EXPECT_EQ_STR("00000001-0.cat 00000001-1.cat", disk_names(io, "db/catalog"));
    EXPECT_EQ_INT(0, disk_flip(io, "db/catalog/00000001-0.cat", 100));
    mdb = disk_open(io);
    OK(mdb != NULL);
    EXPECT_EQ_STR("00000002-0.cat 00000002-1.cat", disk_names(io, "db/catalog"));
    for (size_t n = 0; n < 30; n++) {
        if (disk_register(mdb, n) != ids[n])
            fails++;
    }
    for (size_t n = 30; n < DISK_SERIES; n++) {
        ids[n] = disk_register(mdb, n);
        if (ids[n] <= ids[29])
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    OK(mdb_shutdown(mdb) == 0);
    mdb_free(mdb);

    mdb = disk_open(io);
    OK(mdb != NULL);
    for (size_t n = 0; n < DISK_SERIES; n++) {
        if (disk_register(mdb, n) != ids[n])
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    families = mdb_get_metric_family(mdb);
    OK(families != NULL);
    EXPECT_EQ_INT(2, families->num);
    mdb_family_metric_list_free(families);
    mdb_free(mdb);

    /* The same block of both copies: its series are lost, and the other
     * ones are not. The WAL had them until the flush of a shutdown deleted
     * it: the data files have their points, that nobody finds. */
    cut = mdb_io_mem_clone(io);
    OK(cut != NULL);
    EXPECT_EQ_INT(0, disk_flip(cut, "db/catalog/00000002-0.cat", 100));
    EXPECT_EQ_INT(0, disk_flip(cut, "db/catalog/00000002-1.cat", 101));
    mdb = disk_new(cut);
    OK(mdb != NULL);
    OK(mdb_load_index(mdb) == 0);
    EXPECT_EQ_INT(0, mdb_stats(mdb, &stats));
    OK(stats.series < 41);
    uint64_t left = stats.series;
    EXPECT_EQ_STR("00000003-0.cat 00000003-1.cat", disk_names(cut, "db/catalog"));
    OK(mdb_load_data(mdb) == 0);
    OK(mdb_replay_journal(mdb) == 0);
    EXPECT_EQ_INT(0, mdb_stats(mdb, &stats));
    EXPECT_EQ_UINT64(left, stats.series);
    OK(mdb_shutdown(mdb) == 0);
    mdb_free(mdb);
    mdb_io_mem_free(cut);

    /* A MANIFEST with damage: the database is not opened, and nothing is
     * deleted */
    cut = mdb_io_mem_clone(io);
    OK(cut != NULL);
    EXPECT_EQ_INT(0, disk_flip(cut, "db/MANIFEST", 12));
    mdb = disk_new(cut);
    OK(mdb != NULL);
    OK(mdb_load_index(mdb) != 0);
    OK(mdb_load_data(mdb) != 0);
    OK(mdb_replay_journal(mdb) != 0);
    EXPECT_EQ_INT(0, disk_register(mdb, 0));
    mdb_free(mdb);
    EXPECT_EQ_STR("LOCK MANIFEST catalog corrupt data tmp wal", disk_names(cut, "db"));
    EXPECT_EQ_STR("00000002-0.cat 00000002-1.cat", disk_names(cut, "db/catalog"));
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(cut));
    mdb_io_mem_free(cut);

    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    return 0;
}

/* Several threads insert new families, with a new series every one, in a
 * database in disk: all of them are there when it is opened again */
DEF_TEST(disk_threads)
{
    disk_defaults();
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    mdb_t *mdb = disk_open(io);
    OK(mdb != NULL);

    pthread_t threads[THREADS];
    thread_arg_t args[THREADS];

    for (size_t i = 0; i < THREADS; i++) {
        args[i] = (thread_arg_t){.mdb = mdb, .id = i};
        OK1(pthread_create(&threads[i], NULL, thread_families, &args[i]) == 0,
            "pthread_create");
    }

    size_t fails = 0;
    for (size_t i = 0; i < THREADS; i++) {
        OK1(pthread_join(threads[i], NULL) == 0, "pthread_join");
        fails += args[i].fails;
    }
    EXPECT_EQ_INT(0, fails);

    mdb_series_list_t *before = mdb_get_series(mdb);
    OK(before != NULL);
    EXPECT_EQ_INT(THREADS * FAMILIES, before->num);

    OK(mdb_shutdown(mdb) == 0);
    mdb_free(mdb);

    mdb = disk_open(io);
    OK(mdb != NULL);

    mdb_family_metric_list_t *families = mdb_get_metric_family(mdb);
    OK(families != NULL);
    EXPECT_EQ_INT(THREADS * FAMILIES, families->num);
    mdb_family_metric_list_free(families);

    /* the series, by their IDs, are the same ones */
    mdb_series_list_t *after = mdb_get_series(mdb);
    OK(after != NULL);
    EXPECT_EQ_INT(THREADS * FAMILIES, after->num);
    for (size_t i = 0; (i < after->num) && (i < before->num); i++) {
        if ((strcmp(after->ptr[i].name, before->ptr[i].name) != 0) ||
            (after->ptr[i].labels.num != 2) ||
            (strcmp(after->ptr[i].labels.ptr[0].value, before->ptr[i].labels.ptr[0].value) != 0))
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    mdb_series_list_free(after);
    mdb_series_list_free(before);

    mdb_free(mdb);
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    return 0;
}

typedef struct {
    mdb_metric_id_t ids[DISK_SERIES];
    bool given[DISK_SERIES];
    bool durable[DISK_SERIES];
    mdb_metric_id_t max_id;
    uint64_t state;
    size_t states;
    size_t failed; /* the database is not opened */
    size_t lost;   /* a series that was durable has not its ID */
    size_t reused; /* a series has the ID that another one had */
    char first[160];
} disk_power_t;

static void disk_power_look(disk_power_t *power, mdb_io_t *after, const mdb_io_mem_op_t *op)
{
    const char *what = NULL;

    power->states++;

    mdb_t *mdb = disk_open(after);
    if (mdb == NULL) {
        power->failed++;
        what = "the database is not opened";
    } else {
        for (size_t n = 0; n < DISK_SERIES; n++) {
            mdb_metric_id_t id = disk_register(mdb, n);
            if (power->durable[n] && (id != power->ids[n])) {
                power->lost++;
                what = "a series is lost";
            }
            /* its ID, or one that no series had */
            if ((id == 0) || ((id != power->ids[n]) && (id <= power->max_id))) {
                power->reused++;
                what = "an ID is given again";
            }
        }
        mdb_free(mdb);
    }

    if ((what != NULL) && (power->first[0] == '\0'))
        snprintf(power->first, sizeof(power->first), "%s after %s of %s", what,
                 op != NULL ? mdb_io_mem_kind_name(op->kind) : "the end",
                 op != NULL ? op->path : "all");
}

static void disk_power_hook(void *ctx, mdb_io_t *io, const mdb_io_mem_op_t *op)
{
    disk_power_t *power = ctx;

    if (!mdb_io_mem_kind_writes(op->kind))
        return;

    /* all is lost, nothing is lost, and what the generator says */
    for (int n = 0; n < 5; n++) {
        mdb_io_t *after = mdb_io_mem_clone(io);
        int status = ENOMEM;

        if (after != NULL)
            status = n == 0 ? mdb_io_mem_crash(after, NULL, NULL)
                   : n == 1 ? 0
                            : mdb_io_mem_crash(after, mdb_io_mem_choose_random, &power->state);
        if (status != 0)
            power->failed++;
        else
            disk_power_look(power, after, op);
        mdb_io_mem_free(after);
    }
}

static int disk_power_register(mdb_t *mdb, disk_power_t *power, size_t first, size_t last)
{
    for (size_t n = first; n < last; n++) {
        power->given[n] = true;
        power->ids[n] = disk_register(mdb, n);
        if (power->ids[n] == 0)
            return -1;
        if (power->ids[n] > power->max_id)
            power->max_id = power->ids[n];
    }

    return 0;
}

/* The power is cut after every operation of a database that registers
 * series, is closed and is opened again: it is always opened, the series
 * that were durable have their IDs, and no ID is of two series */
DEF_TEST(disk_power)
{
    disk_defaults();
    static disk_power_t power;
    memset(&power, 0, sizeof(power));
    power.state = 0x3c6ef372fe94f82bULL;

    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    mdb_io_mem_hook(io, disk_power_hook, &power);

    mdb_t *mdb = disk_open(io);
    OK(mdb != NULL);
    EXPECT_EQ_INT(0, disk_power_register(mdb, &power, 0, 10));
    OK(mdb_shutdown(mdb) == 0);
    for (size_t n = 0; n < 10; n++)
        power.durable[n] = true;
    EXPECT_EQ_INT(0, disk_power_register(mdb, &power, 10, 15));
    /* without the shutdown */
    mdb_free(mdb);

    mdb = disk_open(io);
    OK(mdb != NULL);
    for (size_t n = 0; n < 15; n++)
        OK1(disk_register(mdb, n) == power.ids[n], "the ID of the series");
    EXPECT_EQ_INT(0, disk_power_register(mdb, &power, 15, 25));
    OK(mdb_shutdown(mdb) == 0);
    for (size_t n = 0; n < 25; n++)
        power.durable[n] = true;
    mdb_free(mdb);

    mdb_io_mem_hook(io, NULL, NULL);
    disk_power_hook(&power, io, &(mdb_io_mem_op_t){.kind = MDB_IO_MEM_SYNC, .path = "the end"});

    printf("%" PRIu64 " operations, %zu states. %s\n", mdb_io_mem_ops(io), power.states,
           power.first);
    OK(power.states > 200);
    EXPECT_EQ_INT(0, power.failed);
    EXPECT_EQ_INT(0, power.lost);
    EXPECT_EQ_INT(0, power.reused);

    mdb_io_mem_free(io);

    return 0;
}

/* The tests of the WAL. Their points are in the steps of a grid, and their
 * databases keep all of them in memory: what a database has is what its
 * queries return. */
enum {
    JMETRICS = 3,
    JSERIES = 12,
    JLIST = 6,
    JSTEPS = 256,
    JSTEP = 1000,
    JOPS = 120,
    JKILL = 45,
    JSHUT = 85,
    JDAMAGE_OPS = 70,
    JFLUSH = 13, /* operations between two flushes */
};

static const char *const journal_selectors[] = {"journal_metric_0", "journal_metric_1",
                                                "journal_metric_2", "journal_new",
                                                "journal_extra"};

static uint64_t journal_time(int step)
{
    return journal_base + (uint64_t)step * JSTEP;
}

static uint64_t journal_hash(uint64_t hash, const void *data, size_t size)
{
    const uint8_t *bytes = data;

    for (size_t i = 0; i < size; i++) {
        hash ^= bytes[i];
        hash *= 0x100000001b3ULL;
    }

    return hash;
}

/* A query of the tests: a function over the points of every series of the
 * selectors, in the ranges that end in all the steps. */
typedef struct {
    mql_cf_e cf;
    uint64_t range;
    uint64_t lookback;
    uint64_t step;
    int first; /* the step of the first time */
    int last;
} journal_query_t;

static const journal_query_t journal_query_state = {.cf = MQL_CF_LAST, .range = JSTEP,
                                                    .step = JSTEP, .last = JSTEPS - 1};

/* The result of a query: a number that is of all the series with a value,
 * with their names, their labels and the values of all their times. A
 * series without values is not of it. UINT64_MAX if the query fails. */
static uint64_t journal_query(mdb_t *mdb, const journal_query_t *query, size_t *ret_points)
{
    uint64_t state = 1;
    size_t points = 0;

    for (size_t s = 0; s < (sizeof(journal_selectors) / sizeof(journal_selectors[0])); s++) {
        metric_match_t match = {0};
        if (metric_match_unmarshal(&match, journal_selectors[s]) != 0) {
            metric_match_reset(&match);
            return UINT64_MAX;
        }

        int error = 0;
        mql_timeseries_set_t *set = mdb_fetch_range(mdb, NULL, query->cf, 0, &match,
                                                    query->range, query->lookback,
                                                    journal_time(query->first),
                                                    journal_time(query->last), query->step,
                                                    &error);
        metric_match_reset(&match);
        if (set == NULL) {
            if (error != 0)
                return UINT64_MAX;
            continue;
        }

        for (size_t i = 0; i < set->num; i++) {
            const mql_timeseries_t *ts = set->ptr[i];
            uint64_t hash = 0xcbf29ce484222325ULL;
            bool any = false;

            hash = journal_hash(hash, ts->name, strlen(ts->name) + 1);
            for (size_t l = 0; l < ts->labels.num; l++) {
                hash = journal_hash(hash, ts->labels.ptr[l].name,
                                    strlen(ts->labels.ptr[l].name) + 1);
                hash = journal_hash(hash, ts->labels.ptr[l].value,
                                    strlen(ts->labels.ptr[l].value) + 1);
            }
            for (size_t r = 0; r < ts->num; r++) {
                if (!mql_bitmap_get(ts->valid, r))
                    continue;
                any = true;
                points++;
                hash = journal_hash(hash, &r, sizeof(r));
                hash = journal_hash(hash, &ts->value[r], sizeof(ts->value[r]));
            }

            /* the order of the series does not change it */
            if (any)
                state += hash | 1;
        }

        mql_timeseries_set_free(set);
    }

    if (ret_points != NULL)
        *ret_points = points;

    return state;
}

/* The points that a database has: the value of every step of every
 * series. */
static uint64_t journal_state_points(mdb_t *mdb, size_t *ret_points)
{
    return journal_query(mdb, &journal_query_state, ret_points);
}

static uint64_t journal_state(mdb_t *mdb)
{
    return journal_state_points(mdb, NULL);
}

/* The series number n: one of the metrics, with its host. 0 if it is not
 * registered. */
static mdb_metric_id_t journal_register(mdb_t *mdb, size_t n)
{
    char metric[32];
    char host[32];
    label_set_t labels = {0};
    mdb_metric_id_t id = 0;

    snprintf(metric, sizeof(metric), "journal_metric_%zu", n % JMETRICS);
    snprintf(host, sizeof(host), "h%zu", n);

    if ((label_set_add(&labels, true, "host", host) != 0) ||
        (mdb_register_metric(mdb, metric, &labels, JSTEP, &id) != 0))
        id = 0;
    label_set_reset(&labels);

    return id;
}

/* What a test does with a database: its operations are always the same
 * ones, in the same order, if the database answers the same. */
typedef struct {
    mdb_t *mdb;
    uint64_t rnd;
    size_t ops;
    size_t families;
    size_t registered;
    mdb_metric_id_t ids[JSERIES];
    size_t reg_op[JSERIES];
    int head[JSERIES]; /* the step of the last point of the series, -1 if none */
    mdb_list_t *list;  /* of the first JLIST series */
    bool failed;       /* the database refused something that it has to accept */
} journal_t;

static void journal_init(journal_t *j)
{
    memset(j, 0, sizeof(*j));
    j->rnd = 0x2545f4914f6cdd1dULL;
    for (size_t n = 0; n < JSERIES; n++)
        j->head[n] = -1;
}

static uint64_t journal_rnd(journal_t *j)
{
    j->rnd ^= j->rnd << 13;
    j->rnd ^= j->rnd >> 7;
    j->rnd ^= j->rnd << 17;

    return j->rnd;
}

static double journal_value(journal_t *j)
{
    return (double)(journal_rnd(j) % 100000) / 8.0;
}

static int journal_list(journal_t *j)
{
    mdb_value_type_t types[JLIST];

    for (size_t i = 0; i < JLIST; i++)
        types[i] = MDB_VALUE_TYPE_GAUGE_FLOAT64;

    return mdb_list_create(j->mdb, JLIST, j->ids, types, JSTEP, &j->list);
}

static int journal_open(journal_t *j, mdb_io_t *io)
{
    j->mdb = disk_open(io);
    if (j->mdb == NULL)
        return -1;

    if (j->registered >= JLIST)
        return journal_list(j);

    return 0;
}

static void journal_close(journal_t *j)
{
    if (j->mdb == NULL)
        return;

    if (j->list != NULL)
        mdb_list_free(j->mdb, j->list);
    j->list = NULL;
    mdb_free(j->mdb);
    j->mdb = NULL;
}

static void journal_point(journal_t *j, size_t n, int step, int result)
{
    if (result == MDB_INSERT_OK) {
        if (step > j->head[n])
            j->head[n] = step;
    } else if (result != MDB_INSERT_LATE) {
        j->failed = true;
    }
}

/* The family of a metric: with a point more of every one of its series, or
 * without points. */
static int journal_family(journal_t *j, size_t f, bool points)
{
    char name[32];
    char help[] = "A metric of the tests of the journal.";
    snprintf(name, sizeof(name), "journal_metric_%zu", f);
    metric_family_t fam = {.name = name, .help = help, .type = METRIC_TYPE_GAUGE};
    int status = 0;

    for (size_t n = 0; points && (n < j->registered); n++) {
        if ((n % JMETRICS) != f)
            continue;

        char host[32];
        snprintf(host, sizeof(host), "h%zu", n);
        int step = j->head[n] + 1;
        metric_t m = {.value = VALUE_GAUGE(journal_value(j)),
                      .time = TIME_T_TO_CDTIME_T((time_t)(journal_time(step) / 1000)),
                      .interval = TIME_T_TO_CDTIME_T(JSTEP / 1000)};
        if ((metric_label_set(&m, "host", host) != 0) ||
            (metric_family_metric_append(&fam, m) != 0))
            status = -1;
        metric_reset(&m, METRIC_TYPE_GAUGE);
        j->head[n] = step;
    }

    if (mdb_insert_metric_family(j->mdb, &fam) != 0)
        status = -1;
    metric_family_metric_reset(&fam);

    return status;
}

/* An operation. Without multi every one writes one record in the WAL, or
 * none: the definition of a list, that is written before its first sample,
 * changes nothing. With multi some of them write several records. */
static void journal_op(journal_t *j, bool multi)
{
    mdb_t *mdb = j->mdb;
    size_t op = j->ops++;

    if (j->families < JMETRICS) {
        if (journal_family(j, j->families, false) != 0)
            j->failed = true;
        else
            j->families++;
        return;
    }

    if ((j->registered < JSERIES) && ((j->registered < 3) || ((op % 3) == 0))) {
        size_t n = j->registered;
        j->ids[n] = journal_register(mdb, n);
        if (j->ids[n] == 0) {
            j->failed = true;
            return;
        }
        j->reg_op[n] = op;
        j->registered++;
        if ((j->registered == JLIST) && (journal_list(j) != 0))
            j->failed = true;
        return;
    }

    uint64_t r = journal_rnd(j);
    size_t n = (size_t)(r % j->registered);
    unsigned int when = (unsigned int)((r >> 16) % 8);
    unsigned int kind = (unsigned int)((r >> 24) % (multi ? 7 : 5));

    /* the next step of the series, the last one again, that replaces its
     * point, or one before, that is refused */
    int step = j->head[n] + 1;
    if ((when == 0) && (j->head[n] >= 0))
        step = j->head[n];
    else if ((when == 1) && (j->head[n] >= 2))
        step = j->head[n] - 2;

    if ((kind == 3) && (j->list == NULL))
        kind = 0;

    switch (kind) {
    case 0: {
        int status = mdb_insert_metric_id(mdb, j->ids[n], journal_time(step), JSTEP,
                                          MDB_VALUE_GAUGE_FLOAT64(journal_value(j)));
        journal_point(j, n, step, status == 0 ? MDB_INSERT_OK
                               : status == ERANGE ? MDB_INSERT_LATE : MDB_INSERT_ERROR);
    }   break;
    case 1: {
        /* a batch with its IDs sorted: some series, at the same time */
        mdb_metric_id_t ids[4];
        uint64_t times[4];
        mdb_value_t values[4];
        uint8_t results[4];
        size_t series[4];
        size_t num = 0;
        int last = -1;
        for (size_t s = n; (s < j->registered) && (num < 4); s += 2) {
            series[num++] = s;
            if (j->head[s] > last)
                last = j->head[s];
        }
        for (size_t i = 0; i < num; i++) {
            ids[i] = j->ids[series[i]];
            times[i] = journal_time(last + 1 - (when == 1 ? 1 : 0));
            values[i] = MDB_VALUE_GAUGE_FLOAT64(journal_value(j));
        }
        if (mdb_insert_batch(mdb, num, ids, times, values, JSTEP, results, NULL) != 0)
            j->failed = true;
        for (size_t i = 0; i < num; i++)
            journal_point(j, series[i], last + 1 - (when == 1 ? 1 : 0), results[i]);
    }   break;
    case 2: {
        /* a batch without order: a series with several points, one of them
         * twice and one that is late, and another series between them */
        size_t other = (n + 1) % j->registered;
        size_t series[5] = {n, other, n, n, n};
        int steps[5] = {step, j->head[other] + 1, step + 1, step + 1, step - 1};
        mdb_metric_id_t ids[5];
        uint64_t times[5];
        mdb_value_t values[5];
        uint8_t results[5];
        size_t num = step >= 1 ? 5 : 4;
        for (size_t i = 0; i < num; i++) {
            ids[i] = j->ids[series[i]];
            times[i] = journal_time(steps[i]);
            values[i] = MDB_VALUE_GAUGE_FLOAT64(journal_value(j));
        }
        if (mdb_insert_batch(mdb, num, ids, times, values, JSTEP, results, NULL) != 0)
            j->failed = true;
        for (size_t i = 0; i < num; i++)
            journal_point(j, series[i], steps[i], results[i]);
    }   break;
    case 3: {
        /* a sample of the list: all its points are accepted, or only some */
        mdb_point_value_t values[JLIST];
        uint8_t results[JLIST];
        int lstep = j->head[(r >> 32) % JLIST] + 1;
        for (size_t i = 0; i < JLIST; i++)
            values[i].float64 = journal_value(j);
        if (mdb_insert_list(mdb, j->list, journal_time(lstep), values, results, NULL) != 0)
            j->failed = true;
        for (size_t i = 0; i < JLIST; i++)
            journal_point(j, i, lstep, results[i]);
    }   break;
    case 4:
        if (journal_family(j, n % JMETRICS, true) != 0)
            j->failed = true;
        break;
    case 5: {
        /* a new series, by its name, with its first point */
        char host[32];
        label_set_t labels = {0};
        snprintf(host, sizeof(host), "x%zu", op);
        if ((label_set_add(&labels, true, "host", host) != 0) ||
            (mdb_insert_metric(mdb, "journal_new", &labels, journal_time((int)(op % JSTEPS)),
                               JSTEP, MDB_VALUE_GAUGE_FLOAT64(journal_value(j))) != 0))
            j->failed = true;
        label_set_reset(&labels);
    }   break;
    default: {
        /* a family with two new series: the first time it is new too */
        char name[] = "journal_extra";
        metric_family_t fam = {.name = name, .type = METRIC_TYPE_GAUGE};
        for (size_t i = 0; i < 2; i++) {
            char host[32];
            snprintf(host, sizeof(host), "e%zu_%zu", op, i);
            metric_t m = {.value = VALUE_GAUGE(journal_value(j)),
                          .time = TIME_T_TO_CDTIME_T((time_t)(journal_time((int)(op % JSTEPS))
                                                              / 1000)),
                          .interval = TIME_T_TO_CDTIME_T(JSTEP / 1000)};
            if ((metric_label_set(&m, "host", host) != 0) ||
                (metric_family_metric_append(&fam, m) != 0))
                j->failed = true;
            metric_reset(&m, METRIC_TYPE_GAUGE);
        }
        if (mdb_insert_metric_family(mdb, &fam) != 0)
            j->failed = true;
        metric_family_metric_reset(&fam);
    }   break;
    }
}

/* The files as they are when the process is killed: all that it wrote,
 * without its open files and its locks. */
static mdb_io_t *journal_killed(mdb_io_t *io)
{
    return mdb_io_mem_clone(io);
}

static uint64_t journal_file_size(mdb_io_t *io, const char *path)
{
    mdb_io_file_t *file = NULL;
    uint64_t size = 0;

    if (mdb_io_open(io, path, MDB_IO_READ, &file) != 0)
        return 0;
    if (mdb_io_size(file, &size) != 0)
        size = 0;
    mdb_io_close(file);

    return size;
}

static int journal_truncate(mdb_io_t *io, const char *path, uint64_t size)
{
    mdb_io_file_t *file = NULL;

    int status = mdb_io_open(io, path, MDB_IO_WRITE, &file);
    if (status != 0)
        return status;

    status = mdb_io_truncate(file, size);
    if (status == 0)
        status = mdb_io_sync(file);
    mdb_io_close(file);

    return status;
}

static int journal_flip(mdb_io_t *io, const char *path, uint64_t offset, unsigned int bit)
{
    mdb_io_file_t *file = NULL;
    uint8_t byte = 0;

    int status = mdb_io_open(io, path, MDB_IO_WRITE, &file);
    if (status != 0)
        return status;

    status = mdb_io_pread_all(file, &byte, 1, offset);
    if (status == 0) {
        byte ^= (uint8_t)(1U << bit);
        status = mdb_io_pwrite(file, &byte, 1, offset);
    }
    if (status == 0)
        status = mdb_io_sync(file);
    mdb_io_close(file);

    return status;
}

typedef struct {
    uint64_t told;
    size_t calls;
    size_t wrong;
} journal_durable_t;

static void journal_durable(void *data, uint64_t ticket)
{
    journal_durable_t *durable = data;

    /* the tickets grow */
    if (ticket <= durable->told)
        durable->wrong++;
    durable->told = ticket;
    durable->calls++;
}

/* All that a database accepted is there when its process is killed, after
 * every operation: its series, its families and its points, the ones that
 * were replaced and not the ones that were refused */
DEF_TEST(journal)
{
    disk_defaults();
    disk_memory_points = 1024;
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);

    static journal_t j;
    journal_init(&j);

    /* Nothing is registered and nothing is inserted until the WAL is read */
    j.mdb = disk_new(io);
    OK(j.mdb != NULL);
    OK(mdb_replay_journal(j.mdb) != 0);
    OK(mdb_load_index(j.mdb) == 0);
    OK(mdb_load_data(j.mdb) == 0);
    EXPECT_EQ_INT(0, journal_register(j.mdb, 0));
    EXPECT_EQ_UINT64(0, mdb_ticket(j.mdb));
    EXPECT_EQ_STR("00000001.wal", disk_names(io, "db/wal"));
    OK(mdb_replay_journal(j.mdb) == 0);
    OK(mdb_replay_journal(j.mdb) != 0);
    EXPECT_EQ_STR("00000001.wal 00000002.wal", disk_names(io, "db/wal"));
    EXPECT_EQ_INT(0, mdb_io_mem_pending(io));

    int fails = 0;
    size_t points = 0;
    for (size_t op = 0; op < 150; op++) {
        journal_op(&j, true);
        uint64_t live = journal_state_points(j.mdb, &points);
        mdb_stats_t live_stats;
        if ((live == UINT64_MAX) || (mdb_stats(j.mdb, &live_stats) != 0))
            fails++;

        /* in the test, after some of the operations */
        if (!SWEEP_PICK(op, 5) && (op > 12))
            continue;

        mdb_io_t *copy = journal_killed(io);
        mdb_t *after = copy != NULL ? disk_open(copy) : NULL;
        mdb_stats_t stats;
        if ((after == NULL) || (journal_state(after) != live) ||
            (mdb_stats(after, &stats) != 0) || (stats.series != live_stats.series) ||
            (stats.metrics != live_stats.metrics)) {
            printf("after the operation %zu what is read is not what the database had\n", op);
            fails++;
        }
        mdb_free(after);
        mdb_io_mem_free(copy);
    }
    OK(!j.failed);
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(JSERIES, j.registered);
    OK(points > 300);
    OK(mdb_rejected(j.mdb, MDB_INSERT_LATE) > 10);
    EXPECT_EQ_UINT64(0, mdb_rejected(j.mdb, MDB_INSERT_ERROR));
    mdb_stats_t before;
    EXPECT_EQ_INT(0, mdb_stats(j.mdb, &before));
    OK(before.series > JSERIES + 20);
    printf("%zu points of %" PRIu64 " series in %" PRIu64 " bytes of WAL\n", points,
           before.series, journal_file_size(io, "db/wal/00000002.wal"));

    /* The tickets: what was inserted is durable after the next
     * synchronization */
    static journal_durable_t told;
    memset(&told, 0, sizeof(told));
    EXPECT_EQ_INT(0, mdb_on_durable(j.mdb, journal_durable, &told));
    uint64_t ticket = mdb_ticket(j.mdb);
    OK(ticket > 150);
    EXPECT_EQ_UINT64(0, mdb_durable(j.mdb));
    OK(mdb_sync(j.mdb) == 0);
    EXPECT_EQ_UINT64(ticket, mdb_durable(j.mdb));
    EXPECT_EQ_UINT64(ticket, told.told);
    EXPECT_EQ_INT(1, told.calls);

    mdb_metric_id_t batch_ids[2] = {j.ids[0], j.ids[1]};
    uint64_t batch_times[2] = {journal_time(200), journal_time(200)};
    mdb_value_t batch_values[2] = {MDB_VALUE_GAUGE_FLOAT64(1), MDB_VALUE_GAUGE_FLOAT64(2)};
    uint64_t batch_ticket = 0;
    EXPECT_EQ_INT(0, mdb_insert_batch(j.mdb, 2, batch_ids, batch_times, batch_values, JSTEP,
                                      NULL, &batch_ticket));
    EXPECT_EQ_UINT64(ticket + 1, batch_ticket);
    mdb_point_value_t list_values[JLIST];
    for (size_t i = 0; i < JLIST; i++)
        list_values[i].float64 = (double)i;
    uint64_t list_ticket = 0;
    EXPECT_EQ_INT(0, mdb_insert_list(j.mdb, j.list, journal_time(201), list_values, NULL,
                                     &list_ticket));
    EXPECT_EQ_UINT64(ticket + 2, list_ticket);
    EXPECT_EQ_UINT64(list_ticket, mdb_ticket(j.mdb));
    /* points that are refused have no ticket: nothing is written */
    uint64_t late_ticket = 99;
    uint64_t wal_bytes = journal_file_size(io, "db/wal/00000002.wal");
    EXPECT_EQ_INT(0, mdb_insert_batch(j.mdb, 2, batch_ids, batch_times, batch_values, JSTEP,
                                      NULL, &late_ticket));
    EXPECT_EQ_UINT64(0, late_ticket);
    EXPECT_EQ_UINT64(wal_bytes, journal_file_size(io, "db/wal/00000002.wal"));
    /* and the ones that replace a point have it */
    batch_times[0] = journal_time(201);
    batch_times[1] = journal_time(201);
    EXPECT_EQ_INT(0, mdb_insert_batch(j.mdb, 2, batch_ids, batch_times, batch_values, JSTEP,
                                      NULL, &late_ticket));
    EXPECT_EQ_UINT64(ticket + 3, late_ticket);
    EXPECT_EQ_UINT64(ticket, mdb_durable(j.mdb));
    EXPECT_EQ_INT(1, mdb_io_mem_pending(io));
    OK(mdb_sync(j.mdb) == 0);
    EXPECT_EQ_UINT64(ticket + 3, mdb_durable(j.mdb));
    EXPECT_EQ_UINT64(ticket + 3, told.told);
    EXPECT_EQ_INT(2, told.calls);
    /* nothing new: the function is not called */
    OK(mdb_sync(j.mdb) == 0);
    EXPECT_EQ_INT(2, told.calls);
    EXPECT_EQ_INT(0, told.wrong);
    EXPECT_EQ_INT(0, mdb_on_durable(j.mdb, NULL, NULL));

    /* What is durable is there if the power is cut, and the rest is not */
    EXPECT_EQ_INT(0, mdb_insert_metric_id(j.mdb, j.ids[2], journal_time(210), JSTEP,
                                          MDB_VALUE_GAUGE_FLOAT64(7)));
    mdb_io_t *cut = mdb_io_mem_clone(io);
    OK(cut != NULL);
    EXPECT_EQ_INT(0, mdb_io_mem_crash(cut, NULL, NULL));
    mdb_t *after = disk_open(cut);
    OK(after != NULL);
    double value = 0;
    EXPECT_EQ_INT(1, fetch_one(after, "journal_metric_1{host=\"h1\"}", MQL_CF_LAST, JSTEP,
                               journal_time(201), &value));
    EXPECT_EQ_DOUBLE(2, value);
    EXPECT_EQ_INT(1, fetch_one(after, "journal_metric_2{host=\"h2\"}", MQL_CF_LAST, JSTEP,
                               journal_time(210), &value));
    OK(isnan(value));
    mdb_free(after);
    mdb_io_mem_free(cut);

    /* With the shutdown all is durable, in a data file: the WAL that had
     * it is deleted, and the database is opened again with all of it. Every
     * start has its segment of the WAL. */
    uint64_t live = journal_state(j.mdb);
    OK(mdb_shutdown(j.mdb) == 0);
    EXPECT_EQ_INT(0, mdb_io_mem_pending(io));
    EXPECT_EQ_UINT64(mdb_ticket(j.mdb), mdb_durable(j.mdb));
    EXPECT_EQ_STR("00000003.wal", disk_names(io, "db/wal"));
    EXPECT_EQ_STR("20200101", disk_names(io, "db/data"));
    EXPECT_EQ_STR("L0-00000001-00000001-0000.dat", disk_names(io, "db/data/20200101"));
    EXPECT_EQ_STR("", disk_names(io, "db/tmp"));
    journal_close(&j);
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));

    EXPECT_EQ_INT(0, journal_open(&j, io));
    EXPECT_EQ_UINT64(live, journal_state(j.mdb));
    EXPECT_EQ_STR("00000003.wal 00000004.wal", disk_names(io, "db/wal"));
    mdb_stats_t stats;
    EXPECT_EQ_INT(0, mdb_stats(j.mdb, &stats));
    EXPECT_EQ_UINT64(before.series, stats.series);
    EXPECT_EQ_UINT64(0, stats.series_created);
    EXPECT_EQ_UINT64(1, stats.data_files);
    /* nothing of it is in memory: the queries read the file */
    EXPECT_EQ_UINT64(0, stats.blocks);
    OK(stats.query_strips > 0);
    OK(stats.query_bytes > 0);
    EXPECT_EQ_UINT64(0, stats.query_damaged);
    for (size_t n = 0; n < JSERIES; n++) {
        if (journal_register(j.mdb, n) != j.ids[n])
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    mdb_family_metric_list_t *families = mdb_get_metric_family(j.mdb);
    OK(families != NULL);
    EXPECT_EQ_INT(JMETRICS + 1, families->num);
    mdb_family_metric_list_free(families);

    /* and it goes on: its lists are defined again in the new segment */
    for (size_t n = 0; n < JSERIES; n++)
        j.head[n] = 211;
    for (size_t op = 0; op < 30; op++)
        journal_op(&j, true);
    OK(!j.failed);
    live = journal_state(j.mdb);
    journal_close(&j);
    EXPECT_EQ_INT(0, journal_open(&j, io));
    EXPECT_EQ_UINT64(live, journal_state(j.mdb));
    EXPECT_EQ_STR("00000003.wal 00000004.wal 00000005.wal", disk_names(io, "db/wal"));
    journal_close(&j);

    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);
    disk_memory_points = 0;

    return 0;
}

/* What a run of operations leaves after every one of them. */
typedef struct {
    uint64_t hash[JOPS + 1];
    uint64_t size[JOPS + 1]; /* of the segment of the WAL, without restarts */
    mdb_metric_id_t ids[JSERIES];
    size_t reg_op[JSERIES];
    size_t registered;
} journal_expect_t;

typedef struct {
    journal_expect_t *record;       /* what the run leaves is written here */
    const journal_expect_t *expect; /* what it has to leave */
    bool restarts;  /* the process is killed in an operation, and stopped in another */
    size_t flush;   /* operations between two flushes, 0 for none */
    size_t flushes; /* the ones that were done */
    size_t done;    /* operations that ended */
    bool busy;      /* one more started */
    size_t durable; /* operations whose points are durable */
    uint64_t rnd;
    bool quick;    /* after every operation, only all that is not durable is lost */
    size_t states;
    size_t failed; /* the database is not opened */
    size_t lost;   /* something that was durable is not there */
    size_t wrong;  /* what is there is not the first part of what was written */
    size_t moved;  /* a series that was durable has another ID */
    char first[160];
} journal_run_t;

/* The operations of a run, with a synchronization every seven. Returns -1
 * when the database fails. */
static int journal_run(mdb_io_t *io, journal_run_t *run, size_t ops)
{
    static journal_t j;
    journal_init(&j);
    int status = 0;

    for (size_t op = 0; op < ops; op++) {
        if ((op == 0) || (run->restarts && ((op == JKILL) || (op == JSHUT)))) {
            if (op == JSHUT) {
                if (mdb_shutdown(j.mdb) != 0) {
                    status = -1;
                    break;
                }
                run->durable = op;
            }
            journal_close(&j);
            if (journal_open(&j, io) != 0) {
                status = -1;
                break;
            }
            /* all that the WAL had was read, and it is durable */
            run->durable = op;
            /* a query that cannot read a file fails: it does not say that
             * the series have less points */
            uint64_t state = run->expect != NULL ? journal_state(j.mdb) : 0;
            if ((run->expect != NULL) && (state != UINT64_MAX) &&
                (state != run->expect->hash[op]))
                run->wrong++;
        }

        run->busy = true;
        journal_op(&j, false);
        if (j.failed) {
            status = -1;
            break;
        }
        run->busy = false;
        run->done = op + 1;

        if (run->record != NULL) {
            run->record->hash[op + 1] = journal_state(j.mdb);
            run->record->size[op + 1] = journal_file_size(io, "db/wal/00000002.wal");
        }

        if ((op % 7) == 6) {
            if (mdb_sync(j.mdb) != 0) {
                status = -1;
                break;
            }
            run->durable = op + 1;
        }

        /* A flush that fails loses nothing, and the database goes on: it
         * is done later. One that ends has made durable all the points. */
        if ((run->flush > 0) && ((op % run->flush) == (run->flush - 1)) &&
            (mdb_flush(j.mdb) == 0)) {
            run->durable = op + 1;
            run->flushes++;
        }
    }

    if (run->record != NULL) {
        run->record->hash[0] = 1;
        run->record->size[0] = 48;
        memcpy(run->record->ids, j.ids, sizeof(j.ids));
        memcpy(run->record->reg_op, j.reg_op, sizeof(j.reg_op));
        run->record->registered = j.registered;
    }

    journal_close(&j);

    return status;
}

/* The database of the files after a power cut, or after a failure: it has
 * what was written until an operation, that is not before the last one
 * that was durable. */
static void journal_look(journal_run_t *run, mdb_io_t *after, const char *when,
                         const char *path)
{
    const journal_expect_t *expect = run->expect;
    const char *what = NULL;

    run->states++;

    mdb_t *mdb = disk_open(after);
    if (mdb == NULL) {
        run->failed++;
        what = "the database is not opened";
    } else {
        uint64_t state = journal_state(mdb);
        size_t last = run->done + (run->busy ? 1 : 0);
        bool found = false;
        bool before = false;
        for (size_t k = 0; k <= last; k++) {
            if (expect->hash[k] != state)
                continue;
            if (k >= run->durable)
                found = true;
            else
                before = true;
        }
        if (!found && before) {
            run->lost++;
            what = "points that were durable are lost";
        } else if (!found) {
            run->wrong++;
            what = "the points are not the first ones that were written";
        }

        for (size_t n = 0; n < expect->registered; n++) {
            if ((expect->reg_op[n] < run->durable) &&
                (journal_register(mdb, n) != expect->ids[n])) {
                run->moved++;
                what = "a series that was durable has not its ID";
            }
        }

        /* and it is the same if it is opened once more */
        if ((run->states % 4) == 0) {
            mdb_free(mdb);
            mdb = disk_open(after);
            if ((mdb == NULL) || (journal_state(mdb) != state)) {
                run->wrong++;
                what = "the second start reads another thing";
            }
        }
        mdb_free(mdb);
    }

    if ((what != NULL) && (run->first[0] == '\0'))
        snprintf(run->first, sizeof(run->first), "%s after %s of %s (%zu operations, %zu "
                 "durable)", what, when, path, run->done, run->durable);
}

static void journal_power_hook(void *ctx, mdb_io_t *io, const mdb_io_mem_op_t *op)
{
    journal_run_t *run = ctx;

    if (!mdb_io_mem_kind_writes(op->kind))
        return;

    /* in the test, after some of the operations */
    if (!SWEEP_PICK(op->number, 5))
        return;

    /* all is lost, nothing is lost, and what the generator says */
    for (int n = 0; n < (run->quick ? 1 : SWEEP_NUM(5, 3)); n++) {
        mdb_io_t *after = mdb_io_mem_clone(io);
        int status = ENOMEM;

        if (after != NULL)
            status = n == 0 ? mdb_io_mem_crash(after, NULL, NULL)
                   : n == 1 ? 0
                            : mdb_io_mem_crash(after, mdb_io_mem_choose_random, &run->rnd);
        if (status != 0)
            run->failed++;
        else
            journal_look(run, after, mdb_io_mem_kind_name(op->kind), op->path);
        mdb_io_mem_free(after);
    }
}

static int journal_power_run(journal_run_t *run, const journal_expect_t *expect, uint64_t skip)
{
    memset(run, 0, sizeof(*run));
    run->expect = expect;
    run->quick = skip > 0;
    run->restarts = true;
    run->flush = JFLUSH;
    run->rnd = 0x6a09e667f3bcc909ULL;

    mdb_io_t *io = mdb_io_mem_new();
    if (io == NULL)
        return -1;

    if (skip > 0)
        mdb_io_mem_fault(io, skip, MDB_IO_MEM_FAULT_SKIP, 0, false);
    mdb_io_mem_hook(io, journal_power_hook, run);
    int status = journal_run(io, run, JOPS);
    mdb_io_mem_hook(io, NULL, NULL);
    mdb_io_mem_free(io);

    return status;
}

typedef struct {
    size_t num;
    uint64_t numbers[256];
    char names[256][48];
} journal_syncs_t;

static void journal_syncs_hook(void *ctx, __attribute__((unused)) mdb_io_t *io,
                               const mdb_io_mem_op_t *op)
{
    journal_syncs_t *syncs = ctx;

    if (((op->kind != MDB_IO_MEM_SYNC) && (op->kind != MDB_IO_MEM_SYNC_DIR)) ||
        (syncs->num >= 256) || (strstr(op->path, "wal") == NULL))
        return;

    syncs->numbers[syncs->num] = op->number;
    snprintf(syncs->names[syncs->num], sizeof(syncs->names[0]), "%s of %s",
             mdb_io_mem_kind_name(op->kind), op->path);
    syncs->num++;
}

/* The power is cut after every operation of a database that inserts,
 * flushes, is killed, is opened, is stopped and is opened again: it has all
 * that was durable, and what it has is always the first part of what was
 * written */
DEF_TEST(journal_power)
{
    disk_defaults();
    /* the points that are in a file are not kept in memory: they are read
     * from it */
    disk_memory_points = 1;

    /* what the same operations leave without cuts */
    static journal_expect_t expect;
    static journal_run_t run;
    memset(&expect, 0, sizeof(expect));
    memset(&run, 0, sizeof(run));
    run.record = &expect;
    run.restarts = true;
    run.flush = JFLUSH;
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    EXPECT_EQ_INT(0, journal_run(io, &run, JOPS));
    mdb_io_mem_free(io);
    EXPECT_EQ_INT(JSERIES, expect.registered);
    OK(expect.hash[JOPS] != expect.hash[JOPS / 2]);

    /* its operations of the files, and the synchronizations of the WAL */
    static journal_syncs_t syncs;
    memset(&syncs, 0, sizeof(syncs));
    memset(&run, 0, sizeof(run));
    run.expect = &expect;
    run.restarts = true;
    run.flush = JFLUSH;
    io = mdb_io_mem_new();
    OK(io != NULL);
    mdb_io_mem_hook(io, journal_syncs_hook, &syncs);
    EXPECT_EQ_INT(0, journal_run(io, &run, JOPS));
    EXPECT_EQ_INT(0, run.wrong);
    uint64_t ops = mdb_io_mem_ops(io);
    mdb_io_mem_free(io);
    /* the flushes of the run, and the one of its shutdown */
    size_t flushes = run.flushes + 1;
    EXPECT_EQ_INT(JOPS / JFLUSH + 1, flushes);

    EXPECT_EQ_INT(0, journal_power_run(&run, &expect, 0));
    printf("%" PRIu64 " operations, %zu states. %s\n", ops, run.states, run.first);
    OK(run.states > SWEEP_NUM(1000, 100));
    EXPECT_EQ_INT(0, run.failed);
    EXPECT_EQ_INT(0, run.lost);
    EXPECT_EQ_INT(0, run.wrong);
    EXPECT_EQ_INT(0, run.moved);

    /* Without one of the synchronizations of the WAL something that was
     * durable is lost. The ones that are not needed:
     * - the one of the header of the segment that every start creates: it
     *   is durable with its first records, and a segment without header
     *   that is not the one of the MANIFEST is as if it had not been
     *   created. The one of a segment that a flush creates is needed: its
     *   MANIFEST has it;
     * - the last one of the segment that a flush leaves: it is for the
     *   points that others insert in the new segment while the flush runs,
     *   that are not durable before it, and nobody does it here (see the
     *   test flush_threads);
     * - the one of the directory after a flush deletes the segments that
     *   it wrote in a file: the next start deletes them again.
     * It is looked with one index: it is the same code. And only by the
     * fuzzer: it is this run once for every synchronization. */
    if (SWEEP && (run_index == MDB_INDEX_METRIC)) {
        size_t seen = 0;
        for (size_t i = 0; i < syncs.num; i++) {
            OK1(journal_power_run(&run, &expect, syncs.numbers[i]) == 0, "journal_power_run");
            if ((run.lost > 0) || (run.failed > 0) || (run.wrong > 0) || (run.moved > 0))
                seen++;
            else
                printf("without the %s (operation %" PRIu64 ") nothing is seen\n",
                       syncs.names[i], syncs.numbers[i]);
        }
        printf("%zu synchronizations of the WAL: without %zu of them something is wrong\n",
               syncs.num, seen);
        OK(syncs.num >= JOPS / 7);
        EXPECT_EQ_INT(syncs.num - 3 - 2 * flushes, seen);
    }

    disk_memory_points = 0;

    return 0;
}

/* The segment of the WAL that was written when the process is killed, cut
 * in any byte and with any bit changed: the database has what was written
 * before */
DEF_TEST(journal_damage)
{
    disk_defaults();
    disk_memory_points = 1024;
    static const char segment[] = "db/wal/00000002.wal";

    static journal_expect_t expect;
    static journal_run_t run;
    memset(&expect, 0, sizeof(expect));
    memset(&run, 0, sizeof(run));
    run.record = &expect;
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    EXPECT_EQ_INT(0, journal_run(io, &run, JDAMAGE_OPS));
    EXPECT_EQ_STR("00000001.wal 00000002.wal", disk_names(io, "db/wal"));
    size_t size = (size_t)journal_file_size(io, segment);
    EXPECT_EQ_UINT64(expect.size[JDAMAGE_OPS], size);
    OK(size > 1000);

    /* the operations that are whole in the first bytes */
    size_t fails = 0;
    size_t opens = 0;
    for (size_t cut = 48; cut <= size; cut++) {
        /* in the test the ones of the first records, and some more */
        if ((cut > 150) && (cut != size) && !SWEEP_PICK(cut, 37))
            continue;

        size_t want = 0;
        while ((want < JDAMAGE_OPS) && (expect.size[want + 1] <= cut))
            want++;

        mdb_io_t *copy = mdb_io_mem_clone(io);
        OK1(copy != NULL, "mdb_io_mem_clone");
        if (journal_truncate(copy, segment, cut) != 0)
            fails++;
        mdb_t *mdb = disk_open(copy);
        opens++;
        if ((mdb == NULL) || (journal_state(mdb) != expect.hash[want])) {
            printf("cut at %zu: not the first %zu operations\n", cut, want);
            fails++;
        }
        /* its series are there: they are in the catalog too */
        for (size_t n = 0; (mdb != NULL) && (n < expect.registered); n++) {
            if (journal_register(mdb, n) != expect.ids[n])
                fails++;
        }
        mdb_free(mdb);
        mdb_io_mem_free(copy);
    }
    EXPECT_EQ_INT(0, fails);

    /* every bit: in the test, a bit of some bytes */
    for (size_t offset = 48; offset < size; offset++) {
        size_t want = 0;
        while ((want < JDAMAGE_OPS) && (expect.size[want + 1] <= offset))
            want++;

        for (unsigned int bit = 0; bit < 8; bit++) {
            if (!SWEEP && (!SWEEP_PICK(offset, 43) || (bit != ((offset / 43) % 8))))
                continue;

            mdb_io_t *copy = mdb_io_mem_clone(io);
            OK1(copy != NULL, "mdb_io_mem_clone");
            if (journal_flip(copy, segment, offset, bit) != 0)
                fails++;
            mdb_t *mdb = disk_open(copy);
            opens++;
            if ((mdb == NULL) || (journal_state(mdb) != expect.hash[want])) {
                printf("bit %u of the byte %zu: not the first %zu operations\n", bit, offset,
                       want);
                fails++;
            }
            mdb_free(mdb);
            mdb_io_mem_free(copy);
        }
    }
    EXPECT_EQ_INT(0, fails);
    printf("%zu bytes of WAL, %zu databases opened\n", size, opens);

    /* A segment that is not the first one without its header: it is as if
     * it had not been written, and it is deleted */
    mdb_io_t *copy = mdb_io_mem_clone(io);
    OK(copy != NULL);
    EXPECT_EQ_INT(0, journal_flip(copy, segment, 20, 3));
    mdb_t *mdb = disk_open(copy);
    OK(mdb != NULL);
    EXPECT_EQ_UINT64(expect.hash[0], journal_state(mdb));
    EXPECT_EQ_STR("00000001.wal 00000003.wal", disk_names(copy, "db/wal"));
    for (size_t n = 0; n < expect.registered; n++) {
        if (journal_register(mdb, n) != expect.ids[n])
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    mdb_free(mdb);
    mdb_io_mem_free(copy);

    copy = mdb_io_mem_clone(io);
    OK(copy != NULL);
    EXPECT_EQ_INT(0, journal_truncate(copy, segment, 10));
    mdb = disk_open(copy);
    OK(mdb != NULL);
    EXPECT_EQ_UINT64(expect.hash[0], journal_state(mdb));
    EXPECT_EQ_STR("00000001.wal 00000003.wal", disk_names(copy, "db/wal"));
    mdb_free(mdb);
    mdb_io_mem_free(copy);

    /* A segment before it that ends without its close: the ones after it
     * are not read, and they are deleted */
    copy = mdb_io_mem_clone(io);
    OK(copy != NULL);
    EXPECT_EQ_INT(0, journal_flip(copy, "db/wal/00000001.wal", 58, 0));
    mdb = disk_open(copy);
    OK(mdb != NULL);
    EXPECT_EQ_UINT64(expect.hash[0], journal_state(mdb));
    EXPECT_EQ_STR("00000001.wal 00000003.wal", disk_names(copy, "db/wal"));
    mdb_free(mdb);
    /* and the next start reads the first one, with its close, and the new one */
    mdb = disk_open(copy);
    OK(mdb != NULL);
    EXPECT_EQ_STR("00000001.wal 00000003.wal 00000004.wal", disk_names(copy, "db/wal"));
    mdb_free(mdb);
    mdb_io_mem_free(copy);

    /* The first segment without its header, or without its file: it is not
     * the WAL of the MANIFEST, and the database is not opened. A segment of
     * a version that is not known is not deleted. */
    copy = mdb_io_mem_clone(io);
    OK(copy != NULL);
    EXPECT_EQ_INT(0, journal_flip(copy, "db/wal/00000001.wal", 20, 3));
    mdb = disk_new(copy);
    OK(mdb != NULL);
    OK(mdb_load_index(mdb) != 0);
    OK(mdb_replay_journal(mdb) != 0);
    mdb_free(mdb);
    EXPECT_EQ_INT(0, journal_flip(copy, "db/wal/00000001.wal", 20, 3));
    uint8_t version[4] = {9, 0, 0, 0};
    mdb_io_file_t *file = NULL;
    EXPECT_EQ_INT(0, mdb_io_open(copy, segment, MDB_IO_WRITE, &file));
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, version, sizeof(version), 8));
    EXPECT_EQ_INT(0, mdb_io_close(file));
    mdb = disk_new(copy);
    OK(mdb != NULL);
    OK(mdb_load_index(mdb) == 0);
    OK(mdb_load_data(mdb) == 0);
    OK(mdb_replay_journal(mdb) != 0);
    /* its series are known, and no new one is registered */
    EXPECT_EQ_UINT64(expect.ids[0], journal_register(mdb, 0));
    EXPECT_EQ_UINT64(0, journal_register(mdb, JSERIES + 1));
    mdb_free(mdb);
    EXPECT_EQ_STR("00000001.wal 00000002.wal", disk_names(copy, "db/wal"));
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(copy));
    mdb_io_mem_free(copy);

    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);
    disk_memory_points = 0;

    return 0;
}

typedef struct {
    size_t num;
    char names[2048][56];
} journal_ops_t;

static void journal_ops_hook(void *ctx, __attribute__((unused)) mdb_io_t *io,
                             const mdb_io_mem_op_t *op)
{
    journal_ops_t *ops = ctx;

    if (ops->num < 2048)
        snprintf(ops->names[ops->num++], sizeof(ops->names[0]), "%s of %s",
                 mdb_io_mem_kind_name(op->kind), op->path);
}

/* Every operation of the files fails, one by one: the database refuses
 * what it cannot write, and after it is opened again it has what was
 * written before, with and without a power cut */
DEF_TEST(journal_faults)
{
    disk_defaults();
    disk_memory_points = 1;

    static journal_expect_t expect;
    static journal_run_t run;
    memset(&expect, 0, sizeof(expect));
    memset(&run, 0, sizeof(run));
    run.record = &expect;
    run.restarts = true;
    run.flush = JFLUSH;
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    EXPECT_EQ_INT(0, journal_run(io, &run, JOPS));
    mdb_io_mem_free(io);

    /* the operations of the files of the run */
    memset(&run, 0, sizeof(run));
    run.expect = &expect;
    run.restarts = true;
    run.flush = JFLUSH;
    static journal_ops_t names;
    memset(&names, 0, sizeof(names));
    io = mdb_io_mem_new();
    OK(io != NULL);
    mdb_io_mem_hook(io, journal_ops_hook, &names);
    EXPECT_EQ_INT(0, journal_run(io, &run, JOPS));
    uint64_t ops = mdb_io_mem_ops(io);
    mdb_io_mem_free(io);
    EXPECT_EQ_UINT64(ops, names.num);

    size_t fails = 0;
    size_t returned = 0;
    for (int fault = 0; fault < 2; fault++) {
        for (uint64_t n = 1; n <= ops; n++) {
            /* in the test some of them, not the same ones with both faults */
            if (!SWEEP_PICK(n + (uint64_t)fault * 5, 11))
                continue;

            memset(&run, 0, sizeof(run));
            run.expect = &expect;
            run.restarts = true;
            run.flush = JFLUSH;

            io = mdb_io_mem_new();
            OK1(io != NULL, "mdb_io_mem_new");
            mdb_io_mem_fault(io, n, fault == 0 ? MDB_IO_MEM_FAULT_ERROR : MDB_IO_MEM_FAULT_SHORT,
                             fault == 0 ? EIO : ENOSPC, false);
            if (journal_run(io, &run, JOPS) != 0)
                returned++;
            else if ((fault == 0) && (run_index == MDB_INDEX_METRIC))
                printf("the failure of the %s (operation %" PRIu64 ") does not stop the run\n",
                       names.names[n - 1], n);
            mdb_io_mem_fault(io, 0, MDB_IO_MEM_FAULT_ERROR, 0, false);
            if (mdb_io_mem_open_files(io) != 0)
                fails++;

            for (int cut = 0; cut < 2; cut++) {
                mdb_io_t *after = mdb_io_mem_clone(io);
                OK1(after != NULL, "mdb_io_mem_clone");
                if ((cut == 1) && (mdb_io_mem_crash(after, NULL, NULL) != 0))
                    fails++;
                /* without the cut nothing of what ended is lost */
                size_t durable = run.durable;
                if (cut == 0)
                    run.durable = run.done;
                journal_look(&run, after, cut == 0 ? "a failure" : "a failure and a cut", "");
                run.durable = durable;
                mdb_io_mem_free(after);
            }

            if ((run.failed > 0) || (run.lost > 0) || (run.wrong > 0) || (run.moved > 0)) {
                printf("fault %d at the operation %" PRIu64 " (%s): %s\n", fault, n,
                       names.names[n - 1], run.first);
                fails++;
            }

            mdb_io_mem_free(io);
        }
    }
    printf("%" PRIu64 " operations: %zu of the %" PRIu64 " failures stop the run\n", ops,
           returned, 2 * ops);
    EXPECT_EQ_INT(0, fails);
    /* A flush that fails does not stop the run: the database goes on, and
     * the flush is done later. Nor the failure of a read of a copy of the
     * catalog, nor the one of a write of it, that is written again in the
     * next flush, and the one of a read of a data file is the one of a
     * query of the test. */
    OK(returned > SWEEP_NUM(ops / 2, ops / 30));

    /* A write of the WAL that fails: the point is refused and it is not in
     * memory, and nothing more is accepted until a flush writes in a data
     * file what the memory has */
    io = mdb_io_mem_new();
    OK(io != NULL);
    static journal_t j;
    journal_init(&j);
    EXPECT_EQ_INT(0, journal_open(&j, io));
    for (size_t op = 0; op < 40; op++)
        journal_op(&j, false);
    OK(!j.failed);
    OK(mdb_sync(j.mdb) == 0);
    uint64_t live = journal_state(j.mdb);
    uint64_t durable = mdb_durable(j.mdb);

    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_SHORT, ENOSPC, false);
    EXPECT_EQ_INT(ENOMEM, mdb_insert_metric_id(j.mdb, j.ids[0], journal_time(220), JSTEP,
                                               MDB_VALUE_GAUGE_FLOAT64(1)));
    EXPECT_EQ_INT(ENOMEM, mdb_insert_metric_id(j.mdb, j.ids[1], journal_time(220), JSTEP,
                                               MDB_VALUE_GAUGE_FLOAT64(1)));
    mdb_metric_id_t ids[2] = {j.ids[0], j.ids[1]};
    uint64_t times[2] = {journal_time(221), journal_time(221)};
    mdb_value_t values[2] = {MDB_VALUE_GAUGE_FLOAT64(1), MDB_VALUE_GAUGE_FLOAT64(2)};
    uint8_t results[2] = {0, 0};
    uint64_t ticket = 99;
    EXPECT_EQ_INT(0, mdb_insert_batch(j.mdb, 2, ids, times, values, JSTEP, results, &ticket));
    EXPECT_EQ_INT(MDB_INSERT_ERROR, results[0]);
    EXPECT_EQ_INT(MDB_INSERT_ERROR, results[1]);
    EXPECT_EQ_UINT64(0, ticket);
    mdb_point_value_t list_values[JLIST] = {{0}};
    uint8_t list_results[JLIST] = {0};
    EXPECT_EQ_INT(0, mdb_insert_list(j.mdb, j.list, journal_time(222), list_values,
                                     list_results, NULL));
    EXPECT_EQ_INT(MDB_INSERT_ERROR, list_results[0]);
    EXPECT_EQ_INT(MDB_INSERT_ERROR, list_results[JLIST - 1]);
    OK(journal_family(&j, 0, true) != 0);
    EXPECT_EQ_UINT64(4 + JLIST + JSERIES / JMETRICS, mdb_rejected(j.mdb, MDB_INSERT_ERROR));
    /* a new series is not registered */
    label_set_t labels = {0};
    EXPECT_EQ_INT(0, label_set_add(&labels, true, "host", "new"));
    mdb_metric_id_t id = 0;
    OK(mdb_register_metric(j.mdb, "journal_metric_0", &labels, JSTEP, &id) != 0);
    EXPECT_EQ_UINT64(0, id);
    label_set_reset(&labels);
    EXPECT_EQ_UINT64(live, journal_state(j.mdb));
    OK(mdb_sync(j.mdb) != 0);
    EXPECT_EQ_UINT64(durable, mdb_durable(j.mdb));
    mdb_stats_t stats;
    EXPECT_EQ_INT(0, mdb_stats(j.mdb, &stats));
    EXPECT_EQ_UINT64(1, stats.wal_failures);
    EXPECT_EQ_UINT64(0, stats.flushes);

    /* if the process is killed now it has what it had */
    mdb_io_t *copy = mdb_io_mem_clone(io);
    OK(copy != NULL);
    mdb_t *after = disk_open(copy);
    OK(after != NULL);
    EXPECT_EQ_UINT64(live, journal_state(after));
    mdb_free(after);
    mdb_io_mem_free(copy);

    /* The flush: all that the memory has is in a file, and it is durable.
     * The WAL starts in another segment, and the points are accepted. */
    OK(mdb_flush(j.mdb) == 0);
    EXPECT_EQ_INT(0, mdb_stats(j.mdb, &stats));
    EXPECT_EQ_UINT64(1, stats.flushes);
    EXPECT_EQ_UINT64(1, stats.data_files);
    OK(stats.flush_points > 30);
    EXPECT_EQ_UINT64(mdb_ticket(j.mdb), mdb_durable(j.mdb));
    EXPECT_EQ_UINT64(live, journal_state(j.mdb));
    EXPECT_EQ_INT(0, mdb_insert_metric_id(j.mdb, j.ids[0], journal_time(220), JSTEP,
                                          MDB_VALUE_GAUGE_FLOAT64(1)));
    OK(mdb_sync(j.mdb) == 0);
    live = journal_state(j.mdb);
    copy = mdb_io_mem_clone(io);
    OK(copy != NULL);
    EXPECT_EQ_INT(0, mdb_io_mem_crash(copy, NULL, NULL));
    after = disk_open(copy);
    OK(after != NULL);
    EXPECT_EQ_UINT64(live, journal_state(after));
    mdb_free(after);
    mdb_io_mem_free(copy);

    /* With the disk full the flush fails too: nothing is accepted and
     * nothing is lost, and the flush is done when there is room again */
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, ENOSPC, true);
    EXPECT_EQ_INT(ENOMEM, mdb_insert_metric_id(j.mdb, j.ids[0], journal_time(230), JSTEP,
                                               MDB_VALUE_GAUGE_FLOAT64(2)));
    OK(mdb_flush(j.mdb) != 0);
    OK(mdb_flush(j.mdb) != 0);
    EXPECT_EQ_INT(ENOMEM, mdb_insert_metric_id(j.mdb, j.ids[0], journal_time(230), JSTEP,
                                               MDB_VALUE_GAUGE_FLOAT64(2)));
    mdb_io_mem_fault(io, 0, MDB_IO_MEM_FAULT_ERROR, 0, false);
    EXPECT_EQ_UINT64(live, journal_state(j.mdb));
    EXPECT_EQ_INT(0, mdb_stats(j.mdb, &stats));
    EXPECT_EQ_UINT64(2, stats.flush_failures);
    EXPECT_EQ_UINT64(1, stats.data_files);
    EXPECT_EQ_STR("", disk_names(io, "db/tmp"));
    copy = mdb_io_mem_clone(io);
    OK(copy != NULL);
    after = disk_open(copy);
    OK(after != NULL);
    EXPECT_EQ_UINT64(live, journal_state(after));
    mdb_free(after);
    mdb_io_mem_free(copy);

    OK(mdb_flush(j.mdb) == 0);
    EXPECT_EQ_INT(0, mdb_insert_metric_id(j.mdb, j.ids[0], journal_time(230), JSTEP,
                                          MDB_VALUE_GAUGE_FLOAT64(2)));
    live = journal_state(j.mdb);
    OK(mdb_shutdown(j.mdb) == 0);
    journal_close(&j);

    EXPECT_EQ_INT(0, journal_open(&j, io));
    EXPECT_EQ_UINT64(live, journal_state(j.mdb));
    journal_close(&j);
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    disk_memory_points = 0;

    return 0;
}

enum { JTHREADS = 4, JTHREAD_OPS = 600, JTHREAD_SERIES = 8 };

typedef struct {
    mdb_t *mdb;
    size_t id;
    const mdb_metric_id_t *ids;
    mdb_list_t *list;
    int fails;
    uint64_t ticket;
} journal_thread_t;

/* Points of the same series that all the threads insert, with times that
 * are near: some of them replace the ones of another thread, and some are
 * late. Every thread has its values. */
static void *journal_thread(void *arg)
{
    journal_thread_t *t = arg;
    uint64_t rnd = 0x9e3779b97f4a7c15ULL * (t->id + 1);

    threads_wait();

    for (size_t i = 0; i < JTHREAD_OPS; i++) {
        rnd ^= rnd << 13;
        rnd ^= rnd >> 7;
        rnd ^= rnd << 17;

        size_t n = (size_t)(rnd % JTHREAD_SERIES);
        uint64_t time = journal_time((int)(i / 4 + (rnd >> 8) % 5));
        double value = (double)(t->id * 1000000 + i);
        int status = 0;

        switch ((rnd >> 16) % 4) {
        case 0:
            status = mdb_insert_metric_id(t->mdb, t->ids[n], time, JSTEP,
                                          MDB_VALUE_GAUGE_FLOAT64(value));
            break;
        case 1: {
            mdb_metric_id_t ids[3];
            uint64_t times[3];
            mdb_value_t values[3];
            for (size_t k = 0; k < 3; k++) {
                ids[k] = t->ids[(n + k * 3) % JTHREAD_SERIES];
                times[k] = time + (k % 2) * JSTEP;
                values[k] = MDB_VALUE_GAUGE_FLOAT64(value + (double)k / 4);
            }
            status = mdb_insert_batch(t->mdb, 3, ids, times, values, JSTEP, NULL, &t->ticket);
        }   break;
        case 2: {
            mdb_point_value_t values[JTHREAD_SERIES];
            for (size_t k = 0; k < JTHREAD_SERIES; k++)
                values[k].float64 = value + (double)k / 16;
            status = mdb_insert_list(t->mdb, t->list, time, values, NULL, &t->ticket);
        }   break;
        default: {
            char metric[32];
            char host[32];
            label_set_t labels = {0};
            snprintf(metric, sizeof(metric), "journal_metric_%zu", n % JMETRICS);
            snprintf(host, sizeof(host), "h%zu", n);
            status = label_set_add(&labels, true, "host", host);
            if (status == 0)
                status = mdb_insert_metric(t->mdb, metric, &labels, time, JSTEP,
                                           MDB_VALUE_GAUGE_FLOAT64(value));
            label_set_reset(&labels);
        }   break;
        }

        if ((status != 0) && (status != ERANGE))
            t->fails++;
    }

    return NULL;
}

/* Several threads insert in the same series, while the thread of the WAL
 * synchronizes it: the database has the same points before and after its
 * WAL is read */
DEF_TEST(journal_threads)
{
    disk_defaults();
    disk_memory_points = 1024;
    disk_sync_thread = true;
    disk_wal_sync = 1;

    size_t fails = 0;
    for (int round = 0; round < 6; round++) {
        mdb_io_t *io = mdb_io_mem_new();
        OK1(io != NULL, "mdb_io_mem_new");
        mdb_t *mdb = disk_open(io);
        OK1(mdb != NULL, "disk_open");

        mdb_metric_id_t ids[JTHREAD_SERIES];
        mdb_value_type_t types[JTHREAD_SERIES];
        for (size_t n = 0; n < JTHREAD_SERIES; n++) {
            ids[n] = journal_register(mdb, n);
            types[n] = MDB_VALUE_TYPE_GAUGE_FLOAT64;
            if (ids[n] == 0)
                fails++;
        }
        mdb_list_t *list = NULL;
        OK1(mdb_list_create(mdb, JTHREAD_SERIES, ids, types, JSTEP, &list) == 0,
            "mdb_list_create");

        pthread_t threads[JTHREADS];
        journal_thread_t args[JTHREADS];
        threads_go(false);
        for (size_t i = 0; i < JTHREADS; i++) {
            args[i] = (journal_thread_t){.mdb = mdb, .id = i + 1, .ids = ids, .list = list};
            OK1(pthread_create(&threads[i], NULL, journal_thread, &args[i]) == 0,
                "pthread_create");
        }
        threads_go(true);
        uint64_t ticket = 0;
        for (size_t i = 0; i < JTHREADS; i++) {
            OK1(pthread_join(threads[i], NULL) == 0, "pthread_join");
            fails += (size_t)args[i].fails;
            if (args[i].ticket > ticket)
                ticket = args[i].ticket;
        }

        size_t points = 0;
        uint64_t live = journal_state_points(mdb, &points);
        if ((live == UINT64_MAX) || (points < 500))
            fails++;

        /* the thread makes durable what was inserted */
        if (round == 0) {
            for (int wait = 0; (wait < 5000) && (mdb_durable(mdb) < ticket); wait++)
                usleep(1000);
            OK(ticket > 0);
            OK(mdb_durable(mdb) >= ticket);
            printf("%zu points in memory\n", points);
        }

        /* the process is killed, or it is stopped */
        if (((round % 2) == 1) && (mdb_shutdown(mdb) != 0))
            fails++;
        mdb_list_free(mdb, list);
        mdb_free(mdb);

        for (int start = 0; start < 2; start++) {
            mdb = disk_open(io);
            if ((mdb == NULL) || (journal_state(mdb) != live)) {
                printf("round %d: what is read is not what the database had\n", round);
                fails++;
            }
            mdb_free(mdb);
        }

        if (mdb_io_mem_open_files(io) != 0)
            fails++;
        mdb_io_mem_free(io);
    }
    EXPECT_EQ_INT(0, fails);

    disk_memory_points = 0;
    disk_sync_thread = false;
    disk_wal_sync = 0;

    return 0;
}

/* The queries of a database in disk have the same results that the ones of
 * a database in memory that has all the points: the same operations are
 * done in both, and the one in disk flushes, is killed and is stopped. Its
 * points are of two days, in several files of every one. */
static const journal_query_t flush_queries[] = {
    {.cf = MQL_CF_LAST, .range = JSTEP, .step = JSTEP, .last = JSTEPS - 1},
    {.cf = MQL_CF_AVG, .range = 30000, .step = JSTEP, .last = JSTEPS - 1},
    {.cf = MQL_CF_COUNT, .range = 100000, .step = 7000, .first = 3, .last = 250},
    {.cf = MQL_CF_MAX, .range = 20000, .lookback = 300000, .step = 7000, .last = JSTEPS - 1},
    {.cf = MQL_CF_RATE, .range = 60000, .lookback = 300000, .step = JSTEP, .last = JSTEPS - 1},
    {.cf = MQL_CF_INCREASE, .range = 45000, .lookback = 10000, .step = 3000, .first = 50,
     .last = 200},
    {.cf = MQL_CF_DELTA, .range = 5000, .step = 5000, .first = 90, .last = 130},
    {.cf = MQL_CF_CHANGES, .range = 250000, .lookback = 1, .step = 50000, .last = JSTEPS - 1},
    /* without range: the step, or the interval of every series */
    {.cf = MQL_CF_LAST, .lookback = 300000, .step = 500, .first = 20, .last = 120},
    {.cf = MQL_CF_LAST, .lookback = 300000, .step = 9000, .last = JSTEPS - 1},
    /* only one time, without step */
    {.cf = MQL_CF_LAST, .lookback = 300000, .first = 150, .last = 150},
    {.cf = MQL_CF_RATE, .range = 40000, .first = 101, .last = 101},
};

static size_t flush_compare(mdb_t *disk, mdb_t *memory, size_t op, bool all)
{
    size_t queries = all ? sizeof(flush_queries) / sizeof(flush_queries[0]) : 1;
    size_t fails = 0;

    for (size_t q = 0; q < queries; q++) {
        size_t disk_points = 0;
        size_t memory_points = 0;
        uint64_t in_disk = journal_query(disk, &flush_queries[q], &disk_points);
        uint64_t in_memory = journal_query(memory, &flush_queries[q], &memory_points);
        if ((in_disk == UINT64_MAX) || (in_disk != in_memory)) {
            printf("operation %zu, query %zu: %zu values in disk and %zu in memory\n", op, q,
                   disk_points, memory_points);
            fails++;
        }
    }

    return fails;
}

static const char *flush_names(mdb_io_t *io, const char *path)
{
    static char copy[512];
    snprintf(copy, sizeof(copy), "%s", disk_names(io, path));
    return copy;
}

DEF_TEST(flush)
{
    disk_defaults();
    disk_memory_points = 1;
    disk_flush_strips = 5;
    /* the step 100 is the first one of a day */
    journal_base = TIME_START + 86400000 - 100 * JSTEP;

    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);

    static journal_t disk;
    static journal_t memory;
    journal_init(&disk);
    journal_init(&memory);
    EXPECT_EQ_INT(0, journal_open(&disk, io));
    memory.mdb = test_mdb_new(4096);
    OK(memory.mdb != NULL);

    size_t fails = 0;
    size_t flushes = 0;
    mdb_stats_t stats;
    for (size_t op = 0; op < 210; op++) {
        journal_op(&disk, true);
        journal_op(&memory, true);
        fails += flush_compare(disk.mdb, memory.mdb, op, (op % 9) == 8);

        if ((op % 11) == 10) {
            if (mdb_flush(disk.mdb) != 0)
                fails++;
            flushes++;
            /* the memory only keeps the last block of every series */
            if ((mdb_stats(disk.mdb, &stats) != 0) || (stats.blocks > stats.series))
                fails++;
            fails += flush_compare(disk.mdb, memory.mdb, op, true);
        }

        if ((op == 70) || (op == 140)) {
            /* it is killed, or it is stopped: it has no points in memory */
            if ((op == 140) && (mdb_shutdown(disk.mdb) != 0))
                fails++;
            journal_close(&disk);
            if (journal_open(&disk, io) != 0)
                fails++;
            OK1(disk.mdb != NULL, "journal_open");
            fails += flush_compare(disk.mdb, memory.mdb, op, true);
        }
    }
    OK(!disk.failed);
    OK(!memory.failed);
    EXPECT_EQ_INT(0, fails);

    EXPECT_EQ_INT(0, mdb_stats(disk.mdb, &stats));
    EXPECT_EQ_UINT64(flushes - 12, stats.flushes);
    EXPECT_EQ_UINT64(0, stats.flush_failures);
    OK(stats.data_files > flushes);
    OK(stats.query_strips > 1000);
    EXPECT_EQ_UINT64(0, stats.query_damaged);
    printf("%" PRIu64 " data files with %" PRIu64 " bytes; the queries read %" PRIu64
           " strips\n", stats.data_files, stats.data_bytes, stats.query_strips);

    /* The files: the points of every day in its directory, and a flush in
     * several files of a few strips. All of them are right. */
    EXPECT_EQ_STR("20200101 20200102", flush_names(io, "db/data"));
    OK(strstr(flush_names(io, "db/data/20200101"), "L0-00000002-00000002-0001.dat") != NULL);
    EXPECT_EQ_STR("", flush_names(io, "db/tmp"));

    mdb_fileset_t *files = mdb_files_get(disk.mdb);
    OK(files != NULL);
    size_t first_day = 0;
    size_t second_day = 0;
    size_t chunks = 0;
    size_t last_chunks = 0;
    for (size_t i = 0; i < files->num; i++) {
        const mdb_datafile_info_t *info = mdb_datafile_info(files->files[i]->file);
        if ((mdb_datafile_check(io, files->files[i]->path, info->params.uuid, NULL, NULL) != 0) ||
            (info->strips > 5) || (info->params.level != 0) ||
            (info->time_min < files->files[i]->start) ||
            (info->time_max >= files->files[i]->end))
            fails++;
        if (files->files[i]->data.partition == 20200101)
            first_day++;
        if (files->files[i]->data.partition == 20200102)
            second_day++;
        if (files->files[i]->data.chunk > 0)
            chunks++;
        if (info->last_chunk)
            last_chunks++;
    }
    EXPECT_EQ_INT(files->num, first_day + second_day);
    OK(first_day > 10);
    OK(second_day > 10);
    OK(chunks > 20);
    /* every flush has a last file in every day that it has points of */
    OK(last_chunks >= flushes);
    OK(last_chunks <= 2 * flushes);
    mdb_fileset_unref(files);
    EXPECT_EQ_INT(0, fails);

    /* What a query can read of the files */
    journal_close(&disk);
    disk_query_read = 300;
    EXPECT_EQ_INT(0, journal_open(&disk, io));
    metric_match_t match = {0};
    EXPECT_EQ_INT(0, metric_match_unmarshal(&match, "journal_metric_0"));
    int error = 0;
    mql_timeseries_set_t *set = mdb_fetch_range(disk.mdb, NULL, MQL_CF_LAST, 0, &match, JSTEP,
                                                0, journal_time(0), journal_time(JSTEPS - 1),
                                                JSTEP, &error);
    OK(set == NULL);
    EXPECT_EQ_INT(EFBIG, error);
    /* and all the selectors of a query, with its budget */
    mql_budget_t budget;
    mql_budget_init(&budget);
    disk_query_read = 0;
    journal_close(&disk);
    EXPECT_EQ_INT(0, journal_open(&disk, io));
    set = mdb_fetch_range(disk.mdb, &budget, MQL_CF_LAST, 0, &match, JSTEP, 0, journal_time(0),
                          journal_time(JSTEPS - 1), JSTEP, &error);
    OK(set != NULL);
    mql_timeseries_set_free(set);
    OK(budget.read > 300);
    EXPECT_EQ_INT(0, mdb_stats(disk.mdb, &stats));
    EXPECT_EQ_UINT64(budget.read, stats.query_bytes);
    metric_match_reset(&match);

    journal_close(&disk);
    mdb_list_free(memory.mdb, memory.list);
    mdb_free(memory.mdb);
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    disk_memory_points = 0;
    disk_flush_strips = 0;
    journal_base = TIME_START;

    return 0;
}

/* The families of a read of a plugin, with the metrics of some hosts at a
 * step: gauges, and a counter. */
static int read_families(metric_family_t *fams, size_t hosts, int step, bool times)
{
    static char names[2][32] = {"journal_metric_0", "journal_metric_1"};
    int status = 0;

    fams[0] = (metric_family_t){.name = names[0], .type = METRIC_TYPE_GAUGE};
    fams[1] = (metric_family_t){.name = names[1], .type = METRIC_TYPE_COUNTER};

    for (size_t f = 0; f < 2; f++) {
        for (size_t h = 0; h < hosts; h++) {
            char host[32];
            snprintf(host, sizeof(host), "r%zu", h);
            /* with times, the metrics of a host are a step before */
            int at = times && (h == 1) ? step - 1 : step;
            metric_t m = {.time = TIME_T_TO_CDTIME_T((time_t)(journal_time(at) / 1000)),
                          .interval = TIME_T_TO_CDTIME_T(JSTEP / 1000)};
            if (f == 0)
                m.value = VALUE_GAUGE((double)(step * 10 + (int)h) / 4.0);
            else
                m.value = VALUE_COUNTER((uint64_t)(step * 100 + (int)h));
            status |= metric_label_set(&m, "host", host);
            status |= metric_family_metric_append(&fams[f], m);
            metric_reset(&m, fams[f].type);
        }
    }

    return status;
}

/* The families of a read are inserted together: with the storage in disk
 * as a sample of the list of the read, that is kept from a read to the
 * next one. The database has the same points that one in memory. */
DEF_TEST(family_batch)
{
    disk_defaults();
    disk_memory_points = 1024;

    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    mdb_t *disk = disk_open(io);
    OK(disk != NULL);
    mdb_t *memory = test_mdb_new(1024);
    OK(memory != NULL);

    static const char wal[] = "db/wal/00000002.wal";
    metric_family_t fams[2];
    metric_family_t *array[2] = {&fams[0], &fams[1]};
    mdb_list_t *list = NULL;
    mdb_list_t *none = NULL;
    uint64_t ticket = 0;
    uint64_t sizes[8] = {0};
    int fails = 0;

    /* Three reads with the same series: the list is the same one, and the
     * second and the third need less bytes than the first, that has the
     * series and the definition of the list */
    const mdb_list_t *first = NULL;
    for (int step = 0; step < 3; step++) {
        EXPECT_EQ_INT(0, read_families(fams, 6, step, false));
        EXPECT_EQ_INT(0, mdb_insert_metric_family_array(disk, array, 2, &list, &ticket));
        OK(list != NULL);
        OK(ticket > 0);
        if (step == 0)
            first = list;
        OK(list == first);
        EXPECT_EQ_INT(12, mdb_list_size(list));
        /* in memory there is no list */
        EXPECT_EQ_INT(0, mdb_insert_metric_family_array(memory, array, 2, &none, &ticket));
        OK(none == NULL);
        EXPECT_EQ_UINT64(0, ticket);
        metric_family_metric_reset(&fams[0]);
        metric_family_metric_reset(&fams[1]);
        sizes[step] = journal_file_size(io, wal);
    }
    OK((sizes[2] - sizes[1]) > 0);
    OK((sizes[2] - sizes[1]) < 150);
    OK((sizes[1] - sizes[0]) < 150);

    /* without a list, a record of points: more bytes */
    EXPECT_EQ_INT(0, read_families(fams, 6, 3, false));
    EXPECT_EQ_INT(0, mdb_insert_metric_family_array(disk, array, 2, NULL, &ticket));
    EXPECT_EQ_INT(0, mdb_insert_metric_family_array(memory, array, 2, NULL, NULL));
    metric_family_metric_reset(&fams[0]);
    metric_family_metric_reset(&fams[1]);
    sizes[3] = journal_file_size(io, wal);
    OK((sizes[3] - sizes[2]) > (sizes[2] - sizes[1]));

    /* Metrics with different times are not a sample of a list: the list is
     * not touched */
    EXPECT_EQ_INT(0, read_families(fams, 6, 5, true));
    EXPECT_EQ_INT(0, mdb_insert_metric_family_array(disk, array, 2, &list, &ticket));
    EXPECT_EQ_INT(0, mdb_insert_metric_family_array(memory, array, 2, NULL, NULL));
    metric_family_metric_reset(&fams[0]);
    metric_family_metric_reset(&fams[1]);
    OK(list == first);

    /* Other series: another list. And the families one after another. */
    EXPECT_EQ_INT(0, read_families(fams, 9, 6, false));
    mdb_family_batch_t batch;
    mdb_family_batch_init(disk, &batch);
    EXPECT_EQ_INT(0, mdb_family_batch_add(&batch, &fams[0]));
    EXPECT_EQ_INT(0, mdb_family_batch_add(&batch, &fams[1]));
    EXPECT_EQ_INT(18, batch.num);
    EXPECT_EQ_INT(0, mdb_family_batch_insert(&batch, &list, &ticket));
    EXPECT_EQ_INT(0, batch.num);
    OK(list != NULL);
    EXPECT_EQ_INT(18, mdb_list_size(list));
    mdb_family_batch_init(memory, &batch);
    EXPECT_EQ_INT(0, mdb_family_batch_add(&batch, &fams[0]));
    EXPECT_EQ_INT(0, mdb_family_batch_add(&batch, &fams[1]));
    EXPECT_EQ_INT(0, batch.num);
    EXPECT_EQ_INT(0, mdb_family_batch_insert(&batch, NULL, NULL));
    metric_family_metric_reset(&fams[0]);
    metric_family_metric_reset(&fams[1]);

    /* a read that is late: its points are refused, in both */
    EXPECT_EQ_INT(0, read_families(fams, 9, 2, false));
    EXPECT_EQ_INT(0, mdb_insert_metric_family_array(disk, array, 2, &list, &ticket));
    EXPECT_EQ_UINT64(0, ticket);
    EXPECT_EQ_INT(0, mdb_insert_metric_family_array(memory, array, 2, NULL, NULL));
    metric_family_metric_reset(&fams[0]);
    metric_family_metric_reset(&fams[1]);
    EXPECT_EQ_UINT64(mdb_rejected(memory, MDB_INSERT_LATE), mdb_rejected(disk, MDB_INSERT_LATE));
    OK(mdb_rejected(disk, MDB_INSERT_LATE) >= 12);

    fails += (int)flush_compare(disk, memory, 0, true);
    mdb_stats_t in_disk;
    mdb_stats_t in_memory;
    EXPECT_EQ_INT(0, mdb_stats(disk, &in_disk));
    EXPECT_EQ_INT(0, mdb_stats(memory, &in_memory));
    EXPECT_EQ_UINT64(18, in_disk.series);
    EXPECT_EQ_UINT64(in_memory.series, in_disk.series);
    EXPECT_EQ_UINT64(in_memory.points_inserted, in_disk.points_inserted);
    EXPECT_EQ_UINT64(in_memory.families, in_disk.families);

    /* it is killed: the same points when it starts, and after a flush */
    mdb_list_free(disk, list);
    mdb_free(disk);
    disk = disk_open(io);
    OK(disk != NULL);
    fails += (int)flush_compare(disk, memory, 1, true);
    OK(mdb_flush(disk) == 0);
    fails += (int)flush_compare(disk, memory, 2, true);
    EXPECT_EQ_INT(0, fails);

    /* nothing to insert, and what is not valid */
    list = NULL;
    EXPECT_EQ_INT(0, mdb_insert_metric_family_array(disk, array, 0, &list, &ticket));
    OK(list == NULL);
    EXPECT_EQ_INT(EINVAL, mdb_insert_metric_family_array(NULL, array, 2, NULL, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_insert_metric_family_array(disk, NULL, 2, NULL, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_family_batch_add(NULL, &fams[0]));
    EXPECT_EQ_INT(EINVAL, mdb_family_batch_insert(NULL, NULL, NULL));

    mdb_free(disk);
    mdb_free(memory);
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    return 0;
}

/* A data file with damage: a strip, a page of its directory, its footer,
 * or no file */
DEF_TEST(flush_damage)
{
    disk_defaults();
    disk_memory_points = 1;
    static const char file[] = "db/data/20200101/L0-00000001-00000001-0000.dat";

    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    static journal_t j;
    journal_init(&j);
    EXPECT_EQ_INT(0, journal_open(&j, io));
    for (size_t op = 0; op < 60; op++)
        journal_op(&j, false);
    OK(!j.failed);
    OK(mdb_flush(j.mdb) == 0);
    for (size_t op = 0; op < 30; op++)
        journal_op(&j, false);
    uint64_t live = journal_state(j.mdb);
    size_t live_points = 0;
    journal_state_points(j.mdb, &live_points);
    OK(mdb_shutdown(j.mdb) == 0);
    journal_close(&j);
    EXPECT_EQ_STR("L0-00000001-00000001-0000.dat L0-00000002-00000002-0000.dat",
                  flush_names(io, "db/data/20200101"));

    /* A strip: the query has the points of the other ones, and says it */
    mdb_io_t *copy = mdb_io_mem_clone(io);
    OK(copy != NULL);
    EXPECT_EQ_INT(0, journal_flip(copy, file, 4096 + 20, 2));
    mdb_t *mdb = disk_open(copy);
    OK(mdb != NULL);
    size_t points = 0;
    uint64_t state = journal_state_points(mdb, &points);
    OK(state != UINT64_MAX);
    OK(state != live);
    OK(points < live_points);
    OK(points > live_points / 2);
    mdb_stats_t stats;
    EXPECT_EQ_INT(0, mdb_stats(mdb, &stats));
    EXPECT_EQ_UINT64(1, stats.query_damaged);
    EXPECT_EQ_UINT64(2, stats.data_files);
    /* the points that come are accepted, and are read */
    EXPECT_EQ_INT(0, mdb_insert_metric_id(mdb, j.ids[0], journal_time(240), JSTEP,
                                          MDB_VALUE_GAUGE_FLOAT64(5)));
    OK(mdb_shutdown(mdb) == 0);
    mdb_free(mdb);
    mdb_io_mem_free(copy);

    /* Its footer, or no file: it is set aside, the MANIFEST does not have
     * it, and the database has the points of the other ones */
    for (int missing = 0; missing < 2; missing++) {
        copy = mdb_io_mem_clone(io);
        OK(copy != NULL);
        if (missing == 0) {
            uint64_t size = journal_file_size(copy, file);
            OK(size > 8192);
            EXPECT_EQ_INT(0, journal_flip(copy, file, size - 4096 + 100, 1));
        } else {
            EXPECT_EQ_INT(0, mdb_io_unlink(copy, file));
            EXPECT_EQ_INT(0, mdb_io_sync_dir(copy, "db/data/20200101"));
        }
        mdb = disk_open(copy);
        OK(mdb != NULL);
        EXPECT_EQ_INT(0, mdb_stats(mdb, &stats));
        EXPECT_EQ_UINT64(1, stats.data_files);
        state = journal_state_points(mdb, &points);
        OK(state != UINT64_MAX);
        OK(points < live_points);
        OK(points > 0);
        EXPECT_EQ_STR("L0-00000002-00000002-0000.dat", flush_names(copy, "db/data/20200101"));
        EXPECT_EQ_STR(missing == 0 ? "L0-00000001-00000001-0000.dat" : "",
                      flush_names(copy, "db/corrupt"));
        mdb_free(mdb);
        EXPECT_EQ_INT(0, mdb_io_mem_pending(copy));
        /* and it is opened again without it */
        mdb = disk_open(copy);
        OK(mdb != NULL);
        EXPECT_EQ_UINT64(state, journal_state(mdb));
        mdb_free(mdb);
        EXPECT_EQ_INT(0, mdb_io_mem_open_files(copy));
        mdb_io_mem_free(copy);
    }

    /* A file of a flush that did not write its MANIFEST, and one of it that
     * was not ended: they are deleted when the database starts */
    copy = mdb_io_mem_clone(io);
    OK(copy != NULL);
    EXPECT_EQ_INT(0, mdb_io_rename(copy, file, "db/data/20200101/L0-00000007-00000007-0000.dat"));
    mdb_io_file_t *tmp = NULL;
    EXPECT_EQ_INT(0, mdb_io_open(copy, "db/tmp/flush-00000007-20200101-0001.dat",
                                 MDB_IO_WRITE | MDB_IO_CREATE, &tmp));
    EXPECT_EQ_INT(0, mdb_io_close(tmp));
    mdb = disk_open(copy);
    OK(mdb != NULL);
    EXPECT_EQ_STR("L0-00000002-00000002-0000.dat", flush_names(copy, "db/data/20200101"));
    EXPECT_EQ_STR("", flush_names(copy, "db/tmp"));
    EXPECT_EQ_STR("", flush_names(copy, "db/corrupt"));
    mdb_free(mdb);
    mdb_io_mem_free(copy);

    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);
    disk_memory_points = 0;

    return 0;
}

/* In the fuzzer the threads insert many points between two flushes, some
 * blocks of every series: a query that does not look at the memory and at
 * the files in their order does not find some of them. */
enum {
    FTHREADS = 3,
    FTHREAD_POINTS = SWEEP_NUM(20000, 800),
    FTHREAD_PAUSE = SWEEP_NUM(32, 8),      /* points between two pauses of a thread */
    FTHREAD_FLUSH = SWEEP_NUM(2000, 300),  /* microseconds between two flushes */
    FTHREAD_ROUNDS = SWEEP_NUM(3, 1),
    FTHREAD_CUTS = 150,
};

typedef struct {
    mdb_t *mdb;
    size_t id;
    mdb_metric_id_t ids[2];
    size_t inserted; /* points that were accepted (atomic) */
    size_t durable;  /* the ones of them that the database said that are durable (atomic) */
    size_t retries;
    int fails;
} flush_thread_t;

static bool flush_threads_stop;

/* Every thread has two series, and inserts a point in both with a batch:
 * the point number n has the time of the step n, and n is its value. What
 * the database refuses because it cannot have it now is sent again. */
static void *flush_thread(void *arg)
{
    flush_thread_t *t = arg;
    uint64_t *tickets = calloc(FTHREAD_POINTS, sizeof(*tickets));
    if (tickets == NULL) {
        t->fails++;
        return NULL;
    }

    threads_wait();

    size_t acked = 0;
    for (size_t n = 0; n < FTHREAD_POINTS;) {
        uint64_t times[2] = {journal_time((int)n), journal_time((int)n)};
        mdb_value_t values[2] = {MDB_VALUE_GAUGE_FLOAT64((double)n),
                                 MDB_VALUE_GAUGE_FLOAT64((double)n)};
        uint8_t results[2] = {0, 0};

        if (mdb_insert_batch(t->mdb, 2, t->ids, times, values, JSTEP, results,
                             &tickets[n]) != 0)
            t->fails++;

        if ((results[0] == MDB_INSERT_OK) && (results[1] == MDB_INSERT_OK)) {
            n++;
            __atomic_store_n(&t->inserted, n, __ATOMIC_RELEASE);
            /* not all at once: the flushes and the cuts are between them */
            if ((n % FTHREAD_PAUSE) == 0)
                usleep(60);
        } else if ((results[0] == MDB_INSERT_RETRY) && (results[1] == MDB_INSERT_RETRY)) {
            t->retries++;
            sched_yield();
        } else {
            t->fails++;
            break;
        }

        /* the points with a ticket that is durable */
        uint64_t durable = mdb_durable(t->mdb);
        while ((acked < n) && (tickets[acked] <= durable))
            acked++;
        __atomic_store_n(&t->durable, acked, __ATOMIC_RELEASE);
    }

    free(tickets);

    return NULL;
}

static void *flush_thread_flusher(void *arg)
{
    mdb_t *mdb = arg;
    size_t fails = 0;

    threads_wait();

    while (!__atomic_load_n(&flush_threads_stop, __ATOMIC_RELAXED)) {
        if (mdb_flush(mdb) != 0)
            fails++;
        /* the other threads insert between two flushes */
        usleep(FTHREAD_FLUSH);
    }

    return fails == 0 ? NULL : arg;
}

/* The points of the series of a thread that the database has: the first
 * num points, without holes, in both series. Returns num, or SIZE_MAX if
 * they are not so. With same, both series have the same points: the two of
 * every batch. If not, num is of the one that has less: a query reads the
 * series one after another, while they are inserted. */
static size_t flush_thread_points_of(mdb_t *mdb, size_t id, bool same)
{
    char selector[64];
    metric_match_t match = {0};
    snprintf(selector, sizeof(selector), "flush_thread_%zu", id);
    if (metric_match_unmarshal(&match, selector) != 0) {
        metric_match_reset(&match);
        return SIZE_MAX;
    }

    int error = 0;
    mql_timeseries_set_t *set = mdb_fetch_range(mdb, NULL, MQL_CF_LAST, 0, &match, JSTEP, 0,
                                                journal_time(0),
                                                journal_time(FTHREAD_POINTS - 1), JSTEP, &error);
    metric_match_reset(&match);
    if (set == NULL)
        return SIZE_MAX;

    size_t num = SIZE_MAX;
    for (size_t s = 0; s < set->num; s++) {
        const mql_timeseries_t *ts = set->ptr[s];
        size_t n = 0;
        while ((n < ts->num) && mql_bitmap_get(ts->valid, n) && (ts->value[n] == (double)n))
            n++;
        /* nothing after its first points */
        for (size_t r = n; r < ts->num; r++) {
            if (mql_bitmap_get(ts->valid, r))
                n = SIZE_MAX;
        }
        if (same && (s > 0) && (n != num))
            n = SIZE_MAX;
        if ((s == 0) || (n == SIZE_MAX) || (n < num))
            num = n;
        if (num == SIZE_MAX)
            break;
    }
    /* After a power cut a series that was not durable is not there: it
     * has no points, and the other one of its batches has none */
    if ((set->num > 2) || ((set->num < 2) && (num != 0) && (set->num != 0)))
        num = SIZE_MAX;
    else if (set->num == 0)
        num = 0;

    mql_timeseries_set_free(set);

    return num;
}

static size_t flush_thread_points(mdb_t *mdb, size_t id)
{
    return flush_thread_points_of(mdb, id, true);
}

/* A thread that reads the series of the others while they are inserted and
 * flushed: it always finds their first points, without holes, and never
 * less than before. A flush moves the points from the memory to a file
 * while it reads. */
static void *flush_thread_reader(void *arg)
{
    mdb_t *mdb = arg;
    size_t seen[FTHREADS] = {0};
    size_t fails = 0;

    threads_wait();

    while (!__atomic_load_n(&flush_threads_stop, __ATOMIC_RELAXED)) {
        for (size_t i = 0; i < FTHREADS; i++) {
            size_t num = flush_thread_points_of(mdb, i, false);
            if ((num == SIZE_MAX) || (num < seen[i])) {
                if (fails == 0)
                    printf("a query finds %zu points of the thread %zu, after %zu\n", num, i,
                           seen[i]);
                fails++;
            } else {
                seen[i] = num;
            }
        }
    }

    return fails == 0 ? NULL : arg;
}

/* Several threads insert while another one flushes without rest, and the
 * thread of the WAL synchronizes it: batches are being written every time
 * that the segment changes. The process is killed and the power is cut at
 * any time: the database has the first points of every series, without
 * holes, all the ones that it had accepted when it is killed and all the
 * ones that it had said that were durable when the power is cut. */
DEF_TEST(flush_threads)
{
    disk_defaults();
    disk_memory_points = 1;
    disk_sync_thread = true;
    disk_wal_sync = 1;
    /* a segment with any record is full: while a flush runs the points
     * are refused, and are sent again */
    disk_wal_size = 49;

    size_t fails = 0;
    size_t cuts = 0;
    size_t retries = 0;
    uint64_t rnd = 0x510e527fade682d1ULL;

    for (int round = 0; round < FTHREAD_ROUNDS; round++) {
        mdb_io_t *io = mdb_io_mem_new();
        OK1(io != NULL, "mdb_io_mem_new");
        mdb_t *mdb = disk_open(io);
        OK1(mdb != NULL, "disk_open");

        pthread_t threads[FTHREADS];
        pthread_t flusher;
        pthread_t reader;
        static flush_thread_t args[FTHREADS];
        memset(args, 0, sizeof(args));
        for (size_t i = 0; i < FTHREADS; i++) {
            args[i].mdb = mdb;
            args[i].id = i;
            for (size_t s = 0; s < 2; s++) {
                char metric[64];
                label_set_t labels = {0};
                snprintf(metric, sizeof(metric), "flush_thread_%zu", i);
                if ((label_set_add(&labels, true, "series", s == 0 ? "a" : "b") != 0) ||
                    (mdb_register_metric(mdb, metric, &labels, JSTEP, &args[i].ids[s]) != 0))
                    fails++;
                label_set_reset(&labels);
            }
        }

        threads_go(false);
        __atomic_store_n(&flush_threads_stop, false, __ATOMIC_RELAXED);
        for (size_t i = 0; i < FTHREADS; i++)
            OK1(pthread_create(&threads[i], NULL, flush_thread, &args[i]) == 0,
                "pthread_create");
        OK1(pthread_create(&flusher, NULL, flush_thread_flusher, mdb) == 0, "pthread_create");
        OK1(pthread_create(&reader, NULL, flush_thread_reader, mdb) == 0, "pthread_create");
        threads_go(true);

        /* The files at any time, while they run */
        bool running = true;
        for (int cut = 0; running && (cut < FTHREAD_CUTS); cut++) {
            size_t inserted[FTHREADS];
            size_t durable[FTHREADS];
            /* what was accepted and what was durable before the files are
             * looked at: they have it */
            running = false;
            for (size_t i = 0; i < FTHREADS; i++) {
                durable[i] = __atomic_load_n(&args[i].durable, __ATOMIC_ACQUIRE);
                inserted[i] = __atomic_load_n(&args[i].inserted, __ATOMIC_ACQUIRE);
                if (inserted[i] < FTHREAD_POINTS)
                    running = true;
            }

            mdb_io_t *copy = mdb_io_mem_clone(io);
            OK1(copy != NULL, "mdb_io_mem_clone");
            bool power = (cut % 2) == 1;
            if (power && (mdb_io_mem_crash(copy, mdb_io_mem_choose_random, &rnd) != 0))
                fails++;

            /* without the threads of the database that reads them */
            disk_sync_thread = false;
            mdb_t *after = disk_open(copy);
            disk_sync_thread = true;
            if (after == NULL) {
                printf("round %d, cut %d: the database is not opened\n", round, cut);
                fails++;
            } else {
                for (size_t i = 0; i < FTHREADS; i++) {
                    size_t num = flush_thread_points(after, i);
                    size_t least = power ? durable[i] : inserted[i];
                    if ((num == SIZE_MAX) || (num < least)) {
                        printf("round %d, cut %d (%s): the thread %zu has %zu points, and %zu "
                               "were %s\n", round, cut, power ? "power" : "kill", i, num, least,
                               power ? "durable" : "accepted");
                        fails++;
                    }
                }
                mdb_free(after);
            }
            mdb_io_mem_free(copy);
            cuts++;

            usleep(1000);
        }

        for (size_t i = 0; i < FTHREADS; i++) {
            OK1(pthread_join(threads[i], NULL) == 0, "pthread_join");
            fails += (size_t)args[i].fails;
            retries += args[i].retries;
            if ((args[i].fails != 0) || (args[i].inserted != FTHREAD_POINTS)) {
                printf("round %d: the thread %zu inserted %zu points, with %d failures\n",
                       round, i, args[i].inserted, args[i].fails);
                fails++;
            }
        }
        __atomic_store_n(&flush_threads_stop, true, __ATOMIC_RELAXED);
        void *flusher_failed = NULL;
        OK1(pthread_join(flusher, &flusher_failed) == 0, "pthread_join");
        if (flusher_failed != NULL) {
            printf("round %d: a flush failed\n", round);
            fails++;
        }
        void *reader_failed = NULL;
        OK1(pthread_join(reader, &reader_failed) == 0, "pthread_join");
        if (reader_failed != NULL)
            fails++;

        /* all the points, before and after it is stopped or killed */
        for (size_t i = 0; i < FTHREADS; i++) {
            size_t num = flush_thread_points(mdb, i);
            if (num != FTHREAD_POINTS) {
                printf("round %d: the thread %zu has %zu points at the end\n", round, i, num);
                fails++;
            }
        }
        mdb_stats_t stats;
        if ((mdb_stats(mdb, &stats) != 0) || (stats.flushes < 3) || (stats.flush_failures > 0)) {
            printf("round %d: %" PRIu64 " flushes, %" PRIu64 " failed\n", round, stats.flushes,
                   stats.flush_failures);
            fails++;
        }
        if (round == 0)
            printf("%" PRIu64 " flushes, %" PRIu64 " files, %" PRIu64 " points refused to be "
                   "sent again\n", stats.flushes, stats.data_files,
                   mdb_rejected(mdb, MDB_INSERT_RETRY));
        if (((round % 2) == 1) && (mdb_shutdown(mdb) != 0))
            fails++;
        mdb_free(mdb);

        mdb = disk_open(io);
        OK1(mdb != NULL, "disk_open");
        for (size_t i = 0; i < FTHREADS; i++) {
            size_t num = flush_thread_points(mdb, i);
            if (num != FTHREAD_POINTS) {
                printf("round %d: the thread %zu has %zu points after the start\n", round, i,
                       num);
                fails++;
            }
        }
        mdb_free(mdb);

        if (mdb_io_mem_open_files(io) != 0)
            fails++;
        mdb_io_mem_free(io);
    }
    printf("%zu times that the process was killed or the power was cut\n", cuts);
    EXPECT_EQ_INT(0, fails);
    OK(!SWEEP || (retries > 0));

    disk_memory_points = 0;
    disk_sync_thread = false;
    disk_wal_sync = 0;
    disk_wal_size = 0;

    return 0;
}

/* A batch that arrives while a flush writes its file. The flush takes the
 * points of the series as it gets to them: of that batch, the point of a
 * series that it had not got to, and not the one of a series that it had
 * written. After a power cut the batch is whole: its record is durable
 * before the file is one of the database. */
#define FBATCH_SERIES 600 /* more than the ones that a flush takes together */
#define FBATCH_POINTS 100 /* of every series: more bytes than the ones that
                             the writer of a file keeps before it writes */

typedef struct {
    mdb_t *mdb;
    mdb_metric_id_t ids[2];
    bool done;
    int status;
    uint8_t results[2];
} flush_batch_t;

static void flush_batch_hook(void *ctx, __attribute__((unused)) mdb_io_t *io,
                             const mdb_io_mem_op_t *op)
{
    flush_batch_t *fb = ctx;

    /* The first bytes of the data file: it has the first series, and the
     * flush has not got to the last ones */
    if (fb->done || (op->kind != MDB_IO_MEM_PWRITE) || (strstr(op->path, "/tmp/flush-") == NULL))
        return;
    fb->done = true;

    uint64_t times[2] = {journal_time(FBATCH_POINTS), journal_time(FBATCH_POINTS)};
    mdb_value_t values[2] = {MDB_VALUE_GAUGE_FLOAT64(1), MDB_VALUE_GAUGE_FLOAT64(1)};
    fb->status = mdb_insert_batch(fb->mdb, 2, fb->ids, times, values, JSTEP, fb->results, NULL);
}

DEF_TEST(flush_batch)
{
    bool sync_thread = disk_sync_thread;
    bool flush_thread = disk_flush_thread;
    disk_sync_thread = false;
    disk_flush_thread = false;

    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    mdb_t *mdb = disk_open(io);
    OK(mdb != NULL);

    /* the series of a metric, that a flush writes in the order of their IDs */
    static mdb_metric_id_t ids[FBATCH_SERIES];
    static uint64_t times[FBATCH_SERIES];
    static mdb_value_t values[FBATCH_SERIES];
    int fails = 0;
    for (size_t n = 0; n < FBATCH_SERIES; n++) {
        char number[16];
        label_set_t labels = {0};
        snprintf(number, sizeof(number), "%zu", n);
        if ((label_set_add(&labels, true, "n", number) != 0) ||
            (mdb_register_metric(mdb, "flush_batch", &labels, JSTEP, &ids[n]) != 0))
            fails++;
        label_set_reset(&labels);
    }
    /* points with values that are not compressed */
    uint64_t state = 0x2545f4914f6cdd1dULL;
    for (int step = 0; step < FBATCH_POINTS; step++) {
        for (size_t n = 0; n < FBATCH_SERIES; n++) {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            times[n] = journal_time(step);
            values[n] = MDB_VALUE_GAUGE_FLOAT64((double)(state >> 11) / 7.0);
        }
        if (mdb_insert_batch(mdb, FBATCH_SERIES, ids, times, values, JSTEP, NULL, NULL) != 0)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);

    /* a batch of the first series and the last one, while the file is written */
    flush_batch_t fb = {.mdb = mdb, .ids = {ids[0], ids[FBATCH_SERIES - 1]}};
    mdb_io_mem_hook(io, flush_batch_hook, &fb);
    EXPECT_EQ_INT(0, mdb_flush(mdb));
    mdb_io_mem_hook(io, NULL, NULL);
    OK(fb.done);
    EXPECT_EQ_INT(0, fb.status);
    EXPECT_EQ_INT(MDB_INSERT_OK, fb.results[0]);
    EXPECT_EQ_INT(MDB_INSERT_OK, fb.results[1]);

    /* the file has the point of the batch of the last series only */
    mdb_stats_t stats;
    EXPECT_EQ_INT(0, mdb_stats(mdb, &stats));
    EXPECT_EQ_UINT64(1, stats.flushes);
    EXPECT_EQ_UINT64(FBATCH_SERIES * FBATCH_POINTS + 1, stats.flush_points);

    /* The power is cut, and all that is not durable is lost: the two series
     * have the point */
    mdb_io_t *copy = mdb_io_mem_clone(io);
    OK(copy != NULL);
    EXPECT_EQ_INT(0, mdb_io_mem_crash(copy, NULL, NULL));
    mdb_t *after = disk_open(copy);
    OK(after != NULL);
    double first = 0;
    double last = 0;
    char selector[64];
    EXPECT_EQ_INT(1, fetch_one(after, "flush_batch{n=\"0\"}", MQL_CF_COUNT,
                               2 * FBATCH_POINTS * JSTEP, journal_time(FBATCH_POINTS), &first));
    snprintf(selector, sizeof(selector), "flush_batch{n=\"%d\"}", FBATCH_SERIES - 1);
    EXPECT_EQ_INT(1, fetch_one(after, selector, MQL_CF_COUNT, 2 * FBATCH_POINTS * JSTEP,
                               journal_time(FBATCH_POINTS), &last));
    EXPECT_EQ_DOUBLE(FBATCH_POINTS + 1, last);
    EXPECT_EQ_DOUBLE(FBATCH_POINTS + 1, first);
    mdb_free(after);
    mdb_io_mem_free(copy);

    /* and in the database that goes on */
    EXPECT_EQ_INT(1, fetch_one(mdb, "flush_batch{n=\"0\"}", MQL_CF_COUNT,
                               2 * FBATCH_POINTS * JSTEP, journal_time(FBATCH_POINTS), &first));
    EXPECT_EQ_DOUBLE(FBATCH_POINTS + 1, first);
    EXPECT_EQ_INT(1, fetch_one(mdb, selector, MQL_CF_COUNT, 2 * FBATCH_POINTS * JSTEP,
                               journal_time(FBATCH_POINTS), &last));
    EXPECT_EQ_DOUBLE(FBATCH_POINTS + 1, last);

    EXPECT_EQ_INT(0, mdb_shutdown(mdb));
    mdb_free(mdb);
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    disk_sync_thread = sync_thread;
    disk_flush_thread = flush_thread;

    return 0;
}

/* The thread of the database flushes when the segment of the WAL has the
 * bytes of its limit, without waiting for its time */
DEF_TEST(flush_thread)
{
    disk_defaults();
    disk_flush_thread = true;
    disk_wal_size = 2000;

    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    static journal_t j;
    journal_init(&j);
    EXPECT_EQ_INT(0, journal_open(&j, io));

    mdb_stats_t stats;
    for (size_t op = 0; op < 100; op++)
        journal_op(&j, false);
    OK(!j.failed);
    EXPECT_EQ_INT(0, mdb_stats(j.mdb, &stats));
    OK(stats.wal_bytes > 2000);
    EXPECT_EQ_UINT64(0, stats.flushes);
    uint64_t live = journal_state(j.mdb);

    /* Who synchronizes the WAL sees its size, and asks for the flush: here
     * it is not its thread, that would do it while the points are
     * inserted, and they would be refused until the flush ends. */
    OK(mdb_sync(j.mdb) == 0);
    for (int wait = 0; (wait < 10000) && (stats.flushes == 0); wait++) {
        usleep(1000);
        EXPECT_EQ_INT(0, mdb_stats(j.mdb, &stats));
    }
    EXPECT_EQ_UINT64(1, stats.flushes);
    EXPECT_EQ_UINT64(1, stats.data_files);
    OK(stats.wal_bytes < 2000);
    OK(stats.flush_points > 100);
    OK(stats.flush_strips >= JSERIES);
    OK(stats.flush_bytes == stats.data_bytes);
    EXPECT_EQ_UINT64(live, journal_state(j.mdb));

    journal_close(&j);
    EXPECT_EQ_INT(0, journal_open(&j, io));
    EXPECT_EQ_UINT64(live, journal_state(j.mdb));
    journal_close(&j);
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    disk_flush_thread = false;
    disk_wal_size = 0;

    return 0;
}

/* The options of a block of a configuration file */
static int config_block(const char *text, mdb_config_t *config)
{
    char *buffer = strdup(text);
    if (buffer == NULL)
        return -2;

    config_item_t *root = config_parse_buffer(buffer, strlen(buffer));
    free(buffer);
    if (root == NULL)
        return -2;

    int status = -2;
    if (root->children_num == 1)
        status = mdb_config_block(root->children, config);

    config_free(root);

    return status;
}

DEF_TEST(config)
{
    mdb_config_t config = {0};

    /* the names of the indexes */
    EXPECT_EQ_STR("metric", mdb_index_type_name(MDB_INDEX_METRIC));
    EXPECT_EQ_STR("global", mdb_index_type_name(MDB_INDEX_GLOBAL));
    OK(mdb_index_type_name((mdb_index_type_t)7) == NULL);
    mdb_index_type_t type = MDB_INDEX_METRIC;
    OK(mdb_index_type_parse("global", &type) == 0);
    EXPECT_EQ_INT(MDB_INDEX_GLOBAL, type);
    OK(mdb_index_type_parse("Metric", &type) == 0);
    EXPECT_EQ_INT(MDB_INDEX_METRIC, type);
    EXPECT_EQ_INT(EINVAL, mdb_index_type_parse("other", &type));
    EXPECT_EQ_INT(EINVAL, mdb_index_type_parse(NULL, &type));
    EXPECT_EQ_INT(EINVAL, mdb_index_type_parse("global", NULL));

    /* the ones of what is kept in disk, and of the limits */
    mdb_config_t kept = {0};
    EXPECT_EQ_INT(0, config_block("database {\n"
                                  "    path \"/var/lib/ncollectd/db\"\n"
                                  "    retention-time 30d\n"
                                  "    retention-size 200GiB\n"
                                  "    min-free-space 5GiB\n"
                                  "    future-tolerance 2m\n"
                                  "    merge-io-limit 20MiB\n"
                                  "    max-series 15000000\n"
                                  "    max-label-length 1024\n"
                                  "}\n", &kept));
    EXPECT_EQ_UINT64(30 * 86400000ULL, kept.retention_time);
    EXPECT_EQ_UINT64(200ULL << 30, kept.retention_size);
    EXPECT_EQ_UINT64(5ULL << 30, kept.min_free_space);
    EXPECT_EQ_UINT64(120000, kept.future_tolerance);
    EXPECT_EQ_UINT64(20ULL << 20, kept.merge_io_limit);
    EXPECT_EQ_UINT64(15000000, kept.max_series);
    EXPECT_EQ_INT(1024, kept.max_label_length);
    EXPECT_EQ_INT(MDB_STORAGE_DISK, mdb_config_storage(&kept));
    mdb_config_reset(&kept);
    /* they are not zero: without them there is no limit */
    OK(config_block("database {\n    retention-time 0\n}\n", &kept) != 0);
    OK(config_block("database {\n    retention-size 0\n}\n", &kept) != 0);
    OK(config_block("database {\n    min-free-space 0\n}\n", &kept) != 0);
    OK(config_block("database {\n    max-series 0\n}\n", &kept) != 0);
    OK(config_block("database {\n    max-label-length 0\n}\n", &kept) != 0);
    OK(config_block("database {\n    merge-io-limit fast\n}\n", &kept) != 0);
    mdb_config_reset(&kept);

    /* all the options */
    EXPECT_EQ_INT(0, config_block("database {\n"
                                  "    memory-points 720\n"
                                  "    lookback 10m\n"
                                  "    query-timeout 2.5\n"
                                  "    index global\n"
                                  "}\n", &config));
    EXPECT_EQ_INT(720, config.memory_points);
    EXPECT_EQ_UINT64(600000, config.lookback);
    EXPECT_EQ_UINT64(2500, config.query_timeout);
    EXPECT_EQ_INT(MDB_INDEX_GLOBAL, config.index);
    OK(config.path == NULL);

    /* without storage and without path: only in memory */
    EXPECT_EQ_INT(MDB_STORAGE_DEFAULT, config.storage);
    EXPECT_EQ_INT(MDB_STORAGE_MEMORY, mdb_config_storage(&config));
    EXPECT_EQ_UINT64(0, config.memory_duration);

    /* the ones that are not in the block are not changed */
    EXPECT_EQ_INT(0, config_block("database {\n"
                                  "    index \"metric\"\n"
                                  "}\n", &config));
    EXPECT_EQ_INT(720, config.memory_points);
    EXPECT_EQ_UINT64(600000, config.lookback);
    EXPECT_EQ_INT(MDB_INDEX_METRIC, config.index);

    EXPECT_EQ_INT(0, config_block("database {\n}\n", &config));
    EXPECT_EQ_INT(720, config.memory_points);

    /* where the points are stored, and what is kept in memory */
    EXPECT_EQ_STR("memory", mdb_storage_name(MDB_STORAGE_MEMORY));
    EXPECT_EQ_STR("disk", mdb_storage_name(MDB_STORAGE_DISK));
    OK(mdb_storage_name(MDB_STORAGE_DEFAULT) == NULL);
    mdb_storage_t storage = MDB_STORAGE_DEFAULT;
    OK(mdb_storage_parse("disk", &storage) == 0);
    EXPECT_EQ_INT(MDB_STORAGE_DISK, storage);
    OK(mdb_storage_parse("Memory", &storage) == 0);
    EXPECT_EQ_INT(MDB_STORAGE_MEMORY, storage);
    EXPECT_EQ_INT(EINVAL, mdb_storage_parse("tape", &storage));
    EXPECT_EQ_INT(EINVAL, mdb_storage_parse(NULL, &storage));
    EXPECT_EQ_INT(EINVAL, mdb_storage_parse("disk", NULL));
    EXPECT_EQ_INT(MDB_STORAGE_MEMORY, mdb_config_storage(NULL));

    mdb_config_t memory = {0};
    EXPECT_EQ_INT(0, config_block("database {\n"
                                  "    storage memory\n"
                                  "    memory-points 100\n"
                                  "    memory-duration 1h\n"
                                  "}\n", &memory));
    EXPECT_EQ_INT(MDB_STORAGE_MEMORY, memory.storage);
    EXPECT_EQ_INT(MDB_STORAGE_MEMORY, mdb_config_storage(&memory));
    EXPECT_EQ_INT(100, memory.memory_points);
    EXPECT_EQ_UINT64(3600000, memory.memory_duration);
    OK(memory.path == NULL);

    /* a path is the storage in disk, if the block does not say another one */
    mdb_config_t disk = {0};
    EXPECT_EQ_INT(0, config_block("database {\n"
                                  "    path \"/var/lib/ncollectd/mdb\"\n"
                                  "    memory-duration 90\n"
                                  "    wal-sync 2\n"
                                  "    wal-size 64MiB\n"
                                  "    flush-interval 5m\n"
                                  "    query-max-read 4096\n"
                                  "}\n", &disk));
    EXPECT_EQ_UINT64(2000, disk.wal_sync);
    EXPECT_EQ_UINT64(64 * 1024 * 1024, disk.wal_size);
    EXPECT_EQ_UINT64(300000, disk.flush_interval);
    EXPECT_EQ_UINT64(4096, disk.query_read);
    EXPECT_EQ_STR("/var/lib/ncollectd/mdb", disk.path);
    EXPECT_EQ_INT(MDB_STORAGE_DEFAULT, disk.storage);
    EXPECT_EQ_INT(MDB_STORAGE_DISK, mdb_config_storage(&disk));
    EXPECT_EQ_UINT64(90000, disk.memory_duration);

    EXPECT_EQ_INT(0, config_block("database {\n"
                                  "    storage disk\n"
                                  "    path \"/other\"\n"
                                  "}\n", &disk));
    EXPECT_EQ_STR("/other", disk.path);
    EXPECT_EQ_INT(MDB_STORAGE_DISK, disk.storage);
    EXPECT_EQ_INT(MDB_STORAGE_DISK, mdb_config_storage(&disk));

    /* the path is not used with the storage in memory */
    EXPECT_EQ_INT(0, config_block("database {\n"
                                  "    storage memory\n"
                                  "}\n", &disk));
    EXPECT_EQ_STR("/other", disk.path);
    EXPECT_EQ_INT(MDB_STORAGE_MEMORY, mdb_config_storage(&disk));

    /* the storage in disk needs its path */
    mdb_config_t nopath = {0};
    EXPECT_EQ_INT(-1, config_block("database {\n    storage disk\n}\n", &nopath));
    mdb_config_reset(&nopath);
    EXPECT_EQ_INT(-1, config_block("database {\n    storage tape\n}\n", &nopath));
    EXPECT_EQ_INT(-1, config_block("database {\n    storage 1\n}\n", &nopath));
    EXPECT_EQ_INT(-1, config_block("database {\n    path \"\"\n}\n", &nopath));
    EXPECT_EQ_INT(-1, config_block("database {\n    path 5\n}\n", &nopath));
    EXPECT_EQ_INT(-1, config_block("database {\n    memory-duration 0\n}\n", &nopath));
    EXPECT_EQ_INT(-1, config_block("database {\n    memory-duration long\n}\n", &nopath));
    EXPECT_EQ_INT(-1, config_block("database {\n    wal-sync 0\n}\n", &nopath));
    EXPECT_EQ_INT(-1, config_block("database {\n    wal-size 0\n}\n", &nopath));
    EXPECT_EQ_INT(-1, config_block("database {\n    wal-size big\n}\n", &nopath));
    EXPECT_EQ_INT(-1, config_block("database {\n    flush-interval 0\n}\n", &nopath));
    EXPECT_EQ_INT(-1, config_block("database {\n    query-max-read 0\n}\n", &nopath));
    EXPECT_EQ_UINT64(0, nopath.wal_size);
    EXPECT_EQ_UINT64(0, nopath.flush_interval);
    EXPECT_EQ_UINT64(0, nopath.query_read);
    EXPECT_EQ_UINT64(0, nopath.wal_sync);
    EXPECT_EQ_INT(MDB_STORAGE_DEFAULT, nopath.storage);
    OK(nopath.path == NULL);
    EXPECT_EQ_UINT64(0, nopath.memory_duration);

    /* With the storage in disk nothing is inserted until the database of
     * the directory is open, and a directory that cannot be created is not
     * a database: another one only in memory is used. */
    disk.storage = MDB_STORAGE_DISK;
    free(disk.path);
    disk.path = strdup("/proc/none/mdb");
    OK(disk.path != NULL);
    mdb_t *db = mdb_alloc();
    OK(db != NULL);
    OK(mdb_config(db, &disk) == 0);
    OK(mdb_load_index(db) != 0);
    OK(mdb_init(db) == 0);
    OK(insert_labels(db, "disk", "a", "sda", TIME_START, 1) != 0);
    OK(mdb_load_index(db) != 0);
    OK(mdb_replay_journal(db) != 0);
    OK(insert_labels(db, "disk", "a", "sda", TIME_START, 1) != 0);
    OK(mdb_shutdown(db) == 0);
    mdb_free(db);

    disk.storage = MDB_STORAGE_MEMORY;
    db = mdb_alloc();
    OK(db != NULL);
    OK(mdb_config(db, &disk) == 0);
    OK(mdb_init(db) == 0);
    /* and it is not created twice */
    OK(mdb_init(db) != 0);
    /* in memory there is nothing to open, and no WAL */
    OK(mdb_load_index(db) == 0);
    OK(mdb_replay_journal(db) == 0);
    OK(mdb_sync(db) == 0);
    EXPECT_EQ_UINT64(0, mdb_ticket(db));
    EXPECT_EQ_UINT64(0, mdb_durable(db));
    OK(insert_labels(db, "disk", "a", "sda", TIME_START, 1) == 0);
    OK(mdb_shutdown(db) == 0);
    mdb_free(db);

    /* a storage in disk without path, and a storage that does not exist */
    db = mdb_alloc();
    OK(db != NULL);
    mdb_config_t invalid_storage = {.storage = MDB_STORAGE_DISK};
    OK(mdb_config(db, &invalid_storage) != 0);
    invalid_storage = (mdb_config_t){.storage = (mdb_storage_t)9};
    OK(mdb_config(db, &invalid_storage) != 0);
    mdb_free(db);

    mdb_config_reset(&disk);
    OK(disk.path == NULL);
    mdb_config_reset(&memory);

    /* the options that are not valid */
    mdb_config_t other = {0};
    EXPECT_EQ_INT(-1, config_block("database {\n    memory-points 0\n}\n", &other));
    EXPECT_EQ_INT(-1, config_block("database {\n    memory-points -5\n}\n", &other));
    EXPECT_EQ_INT(-1, config_block("database {\n    memory-points many\n}\n", &other));
    EXPECT_EQ_INT(-1, config_block("database {\n    lookback 0\n}\n", &other));
    EXPECT_EQ_INT(-1, config_block("database {\n    lookback soon\n}\n", &other));
    EXPECT_EQ_INT(-1, config_block("database {\n    query-timeout 0\n}\n", &other));
    EXPECT_EQ_INT(-1, config_block("database {\n    index other\n}\n", &other));
    EXPECT_EQ_INT(-1, config_block("database {\n    index 3\n}\n", &other));
    EXPECT_EQ_INT(-1, config_block("database {\n    unknown 1\n}\n", &other));
    EXPECT_EQ_INT(0, other.memory_points);
    EXPECT_EQ_UINT64(0, other.lookback);
    EXPECT_EQ_UINT64(0, other.query_timeout);
    EXPECT_EQ_INT(MDB_INDEX_METRIC, other.index);
    EXPECT_EQ_INT(-1, mdb_config_block(NULL, &other));

    /* the database with the options of the block */
    mdb_t *mdb = mdb_alloc();
    OK(mdb != NULL);
    config.index = MDB_INDEX_GLOBAL;
    OK(mdb_config(mdb, &config) == 0);
    OK(mdb_init(mdb) == 0);
    EXPECT_EQ_UINT64(600000, mdb_get_lookback(mdb));
    EXPECT_EQ_UINT64(2500, mdb_get_query_timeout(mdb));

    OK(insert_labels(mdb, "disk", "a", "sda", TIME_START, 1) == 0);
    OK(insert_labels(mdb, "load", "a", NULL, TIME_START, 1) == 0);
    mdb_stats_t stats;
    OK(mdb_stats(mdb, &stats) == 0);
    /* the index of all the metrics: the host a is only one value */
    EXPECT_EQ_UINT64(2, stats.label_values);

    /* after mdb_init the index is not changed: the lookback is */
    mdb_config_t late = {.index = MDB_INDEX_METRIC, .lookback = 1000};
    OK(mdb_config(mdb, &late) == 0);
    EXPECT_EQ_UINT64(1000, mdb_get_lookback(mdb));
    OK(insert_labels(mdb, "temp", "a", NULL, TIME_START, 1) == 0);
    OK(mdb_stats(mdb, &stats) == 0);
    EXPECT_EQ_UINT64(2, stats.label_values);
    EXPECT_EQ_UINT64(3, stats.metrics);

    /* an index that does not exist */
    mdb_config_t invalid = {.index = (mdb_index_type_t)7};
    OK(mdb_config(mdb, &invalid) != 0);
    OK(mdb_config(mdb, NULL) != 0);
    OK(mdb_config(NULL, &config) != 0);

    mdb_free(mdb);

    mdb_config_reset(&config);
    EXPECT_EQ_INT(0, config.memory_points);
    EXPECT_EQ_INT(MDB_INDEX_METRIC, config.index);
    mdb_config_reset(NULL);

    return 0;
}

int main(void)
{
    /* the same tests with every reverse index */
    for (int i = 0; i < 2; i++) {
        run_index = i == 0 ? MDB_INDEX_METRIC : MDB_INDEX_GLOBAL;
        printf("Index %s\n", mdb_index_type_name(run_index));

        RUN_TEST(families_threads);
        RUN_TEST(register);
        RUN_TEST(insert_id);
        RUN_TEST(batch);
        RUN_TEST(list);
        RUN_TEST(index);
        RUN_TEST(stats);
        RUN_TEST(memory);
        RUN_TEST(disk);
        RUN_TEST(disk_threads);
        RUN_TEST(disk_power);
        RUN_TEST(journal);
        RUN_TEST(flush);
        RUN_TEST(family_batch);
        /* The ones that are of the files, and not of the indexes: in the
         * test with one index, and with both in the fuzzer */
        if (SWEEP || (run_index == MDB_INDEX_METRIC)) {
            RUN_TEST(journal_power);
            RUN_TEST(journal_damage);
            RUN_TEST(journal_faults);
            RUN_TEST(journal_threads);
            RUN_TEST(flush_damage);
            RUN_TEST(flush_threads);
            RUN_TEST(flush_batch);
            RUN_TEST(flush_thread);
        }
        RUN_TEST(threads_lists);
        RUN_TEST(threads_same_series);
    }

    RUN_TEST(config);

    END_TEST;
}
