// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Stress of the budget of samples of the queries with threads.
 *
 * The tests check that the samples are returned to their budget and that
 * the limit is never exceeded when several threads use the same budget or
 * evaluate queries at the same time. The data races and the order of the
 * locks are found running it under ThreadSanitizer:
 *
 *   cmake -DCMAKE_C_FLAGS="-fsanitize=thread -g" ...
 *
 * (in the systems where the sanitizer does not start because of the
 * randomization of the address space, run it with "setarch -R"). */

#include "ncollectd.h"
#include "libutils/common.h"
#include "libmdb/mdb.h"
#include "libmql/mql.h"
#include "libmql/value.h"
#include "libtest/testing.h"

#include <pthread.h>

#define TEST_THREADS      8
#define TEST_LIMIT        1000
#define TEST_RAW_LOOPS    200000
#define TEST_SERIES_LOOPS 20000
#define TEST_EVAL_LOOPS   300
#define TEST_SERIES       4
#define TEST_QUERY        "sum(m) + (m and m) + count(m or n)"

static mql_budget_t test_budget;
static mdb_t *test_mdb;
static int test_errors;
static int test_stop;

static void test_error(const char *msg)
{
    if (__atomic_fetch_add(&test_errors, 1, __ATOMIC_RELAXED) < 10)
        fprintf(stderr, "error: %s\n", msg);
}

/* Charges and releases on a shared budget. */
static void *raw_thread(void *arg)
{
    unsigned int seed = (unsigned int)(size_t)arg;

    for (int i = 0; i < TEST_RAW_LOOPS; i++) {
        size_t samples = (size_t)(rand_r(&seed) % 300) + 1;
        if (!mql_budget_charge(&test_budget, samples))
            continue;
        if (__atomic_load_n(&test_budget.used, __ATOMIC_RELAXED) > TEST_LIMIT)
            test_error("the budget has more samples than its limit");
        mql_budget_release(&test_budget, samples);
    }

    return NULL;
}

/* Series and arrays allocated, resized and freed on a shared budget. */
static void *series_thread(void *arg)
{
    unsigned int seed = (unsigned int)(size_t)arg;

    for (int i = 0; i < TEST_SERIES_LOOPS; i++) {
        size_t rows = (size_t)(rand_r(&seed) % 200) + 1;

        mql_timeseries_t *ts = mql_timeseries_alloc(&test_budget, NULL, NULL, rows);
        size_t charged = 0;
        void *aux = mql_budget_calloc(&test_budget, rows, 1, &charged);

        if (__atomic_load_n(&test_budget.used, __ATOMIC_RELAXED) > TEST_LIMIT)
            test_error("the budget has more samples than its limit");

        if (ts != NULL) {
            size_t half = rows / 2 + 1;
            double *value = malloc(half * sizeof(*value));
            uint8_t *valid = mql_bitmap_alloc(half);
            if ((value == NULL) || (valid == NULL) ||
                (mql_timeseries_resize(ts, half, value, valid) != 0)) {
                free(value);
                free(valid);
            }
            mql_timeseries_free(ts);
        }

        mql_budget_free(&test_budget, aux, charged);
    }

    return NULL;
}

/* Queries at the same time on the same database, every one with its budget:
 * the limit only lets one query fit. The result of a query is alive while
 * the next one is evaluated and is freed after it. */
static void *eval_thread(__attribute__((unused)) void *arg)
{
    mql_status_t status = {0};
    if (mql_parser(TEST_QUERY, &status) != 0) {
        test_error(status.errmsg);
        return NULL;
    }

    mql_value_t *prev = NULL;
    for (int i = 0; i < TEST_EVAL_LOOPS; i++) {
        char errbuf[256] = "";
        mql_value_t *value = mql_eval_range_ms(mdb_source(test_mdb), status.root, 0, 9000, 1000,
                                               MQL_CF_LAST, 0, NULL, errbuf, sizeof(errbuf));
        if (value == NULL) {
            test_error(errbuf);
        } else if ((value->kind != MQL_VALUE_SERIES) || (value->series.num != TEST_SERIES)) {
            test_error("unexpected result of the query");
        } else {
            for (size_t j = 0; j < value->series.num; j++) {
                const mql_timeseries_t *ts = value->series.ptr[j];
                if ((ts->budget != NULL) || (ts->charged != 0))
                    test_error("the result of the query is in a budget");
            }
        }

        mql_value_free(prev);
        prev = value;
    }

    mql_value_free(prev);
    mql_node_free(status.root);

    return NULL;
}

/* New series inserted while the queries run. */
static void *insert_thread(__attribute__((unused)) void *arg)
{
    for (int i = 0; !__atomic_load_n(&test_stop, __ATOMIC_RELAXED); i++) {
        char id[16];
        ssnprintf(id, sizeof(id), "%d", i);

        label_set_t labels = {0};
        label_set_add(&labels, true, "id", id);
        if (mdb_insert_metric(test_mdb, "other", &labels, 1000, 1000,
                              MDB_VALUE_GAUGE_FLOAT64(i)) != 0)
            test_error("failed to insert a series");
        label_set_reset(&labels);
    }

    return NULL;
}

static int run_threads(void *(*func)(void *))
{
    pthread_t threads[TEST_THREADS];
    size_t num = 0;
    int status = 0;

    for (num = 0; num < TEST_THREADS; num++) {
        if (pthread_create(&threads[num], NULL, func, (void *)(num + 1)) != 0) {
            status = -1;
            break;
        }
    }

    for (size_t i = 0; i < num; i++)
        pthread_join(threads[i], NULL);

    return status;
}

DEF_TEST(budget_shared)
{
    mql_max_samples_set(TEST_LIMIT);
    mql_budget_init(&test_budget);
    test_errors = 0;

    OK(test_budget.limit == TEST_LIMIT);

    OK(run_threads(raw_thread) == 0);
    OK(test_errors == 0);
    OK(test_budget.used == 0);

    OK(run_threads(series_thread) == 0);
    OK(test_errors == 0);
    OK(test_budget.used == 0);

    /* The threads ask for more than the limit all the time */
    OK(mql_budget_exhausted(&test_budget));

    mql_max_samples_set(0);

    return 0;
}

DEF_TEST(budget_queries)
{
    test_errors = 0;
    test_stop = 0;

    test_mdb = mdb_alloc();
    OK(test_mdb != NULL);

    mdb_config_t config = { .memory_points = 100 };
    mdb_config(test_mdb, &config);
    OK(mdb_init(test_mdb) == 0);

    int status = 0;
    for (int i = 0; i < TEST_SERIES; i++) {
        char id[16];
        ssnprintf(id, sizeof(id), "%d", i);

        label_set_t labels = {0};
        label_set_add(&labels, true, "id", id);
        for (uint64_t t = 0; t < 10; t++) {
            status |= mdb_insert_metric(test_mdb, "m", &labels, t * 1000, 1000,
                                        MDB_VALUE_GAUGE_FLOAT64(i));
            status |= mdb_insert_metric(test_mdb, "n", &labels, t * 1000, 1000,
                                        MDB_VALUE_GAUGE_FLOAT64(i));
        }
        label_set_reset(&labels);
    }
    OK(status == 0);

    /* The smallest limit with which the query can be evaluated alone */
    mql_status_t qstatus = {0};
    OK(mql_parser(TEST_QUERY, &qstatus) == 0);

    size_t limit = 0;
    for (limit = 1; limit < TEST_LIMIT; limit++) {
        mql_max_samples_set(limit);
        mql_value_t *value = mql_eval_range_ms(mdb_source(test_mdb), qstatus.root, 0, 9000, 1000,
                                               MQL_CF_LAST, 0, NULL, NULL, 0);
        if (value != NULL) {
            mql_value_free(value);
            break;
        }
    }
    mql_node_free(qstatus.root);

    /* at least the samples of the two selectors of an operator */
    OK(limit >= 2 * TEST_SERIES * 10);
    OK(limit < TEST_LIMIT);

    pthread_t inserter;
    OK(pthread_create(&inserter, NULL, insert_thread, NULL) == 0);

    status = run_threads(eval_thread);

    __atomic_store_n(&test_stop, 1, __ATOMIC_RELAXED);
    pthread_join(inserter, NULL);

    mdb_free(test_mdb);
    test_mdb = NULL;
    mql_max_samples_set(0);

    OK(status == 0);
    OK(test_errors == 0);

    return 0;
}

int main(void)
{
    RUN_TEST(budget_shared);

    RUN_TEST(budget_queries);

    END_TEST;
}
