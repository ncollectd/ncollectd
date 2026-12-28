// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "libmdb/storage.h"
#include "libmdb/mdb.h"
#include "libmql/mql.h"
#include "libtest/testing.h"

#include <errno.h>
#include <string.h>

#ifndef STATIC_ARRAY_SIZE
#    define STATIC_ARRAY_SIZE(a) (sizeof(a) / sizeof(*(a)))
#endif

static int insert(mdb_storage_ctx_t *storage, mdb_storage_id_t *sid, mdb_value_type_t type,
                  mdb_point_t *points, size_t size, uint64_t interval)
{
    for (size_t i = 0; i < size; i++) {
        mdb_value_t value = {.type = type};
        switch(type) {
        case MDB_VALUE_TYPE_GAUGE_FLOAT64:
            value.float64 = points[i].value;
            break;
        case MDB_VALUE_TYPE_GAUGE_INT64:
            value.int64 = points[i].value;
            break;
        case MDB_VALUE_TYPE_COUNTER_UINT64:
            value.uint64 =  points[i].value;
            break;
        case MDB_VALUE_TYPE_COUNTER_FLOAT64:
            value.float64 = points[i].value;
            break;
        case MDB_VALUE_TYPE_INFO:
            value.uint64 = 1;
            break;
        case MDB_VALUE_TYPE_STATE_SET:
            value.uint64 = (uint64_t)points[i].value;
            break;
        }

        int status = mdb_storage_insert(storage, sid, points[i].timestamp, interval, value);
        if (status != 0)
            return status;
    }

    return 0;
}

DEF_TEST(storage01)
{
    uint64_t ts_start = 1577836800000;
    uint64_t interval = 10000;
    mdb_point_t points[] = { {ts_start,                10},
                             {ts_start + interval,     20},
                             {ts_start + 2 * interval, 30},
                             {ts_start + 3 * interval, 40},
                             {ts_start + 4 * interval, 50},
                             {ts_start + 5 * interval, 60},
                           };
    size_t points_size = STATIC_ARRAY_SIZE(points);

    mdb_strpool_t *strpool = mdb_strpool_alloc(256);
    OK(strpool != NULL);

    mdb_storage_ctx_t storage = {.type = STORAGE_TYPE_MEMORY, .mem.length = 6};
    OK(mdb_storage_init(&storage, strpool) == 0);

    mdb_storage_id_t sid = {0};
    OK(mdb_storage_id_init(&storage, &sid, interval) == 0);

    OK(insert(&storage, &sid, MDB_VALUE_TYPE_GAUGE_FLOAT64, points, points_size, interval) == 0);

    double value = 0;

    OK(mdb_storage_fetch(&storage, MQL_CF_LAST, 0, &sid, &value, 10000, ts_start, interval,
                         0) == 0);
    OK(value == 10);

    OK(mdb_storage_fetch(&storage, MQL_CF_LAST, 0, &sid, &value, 10000, ts_start + interval, interval, 0) == 0);
    OK(value == 20);

    OK(mdb_storage_fetch(&storage, MQL_CF_LAST, 0, &sid, &value, 10000, ts_start + 5*interval, interval, 0) == 0);
    OK(value == 60);

    OK(mdb_storage_fetch(&storage, MQL_CF_LAST, 0, &sid, &value, 10000, ts_start + 5*interval, 5*interval, 0) == 0);
    OK(value == 60);

    OK(mdb_storage_fetch(&storage, MQL_CF_LAST, 0, &sid, &value, 10000, ts_start + 5*interval, 10*interval, 0) == 0);
    OK(value == 60);

    OK(mdb_storage_fetch(&storage, MQL_CF_MIN, 0, &sid, &value, 10000, ts_start + 5*interval, 4*interval, 0) == 0);
    OK(value == 30);

    OK(mdb_storage_fetch(&storage, MQL_CF_MAX, 0, &sid, &value, 10000, ts_start + 5*interval, 4*interval, 0) == 0);
    OK(value == 60);

    OK(mdb_storage_fetch(&storage, MQL_CF_SUM, 0, &sid, &value, 10000, ts_start + 5*interval, 4*interval, 0) == 0);
    OK(value == 180);

    OK(mdb_storage_fetch(&storage, MQL_CF_AVG, 0, &sid, &value, 10000, ts_start + 5*interval, 4*interval, 0) == 0);
    OK(value == 45);

    OK(mdb_storage_fetch(&storage, MQL_CF_MAD, 0, &sid, &value, 10000, ts_start + 5*interval, 4*interval, 0) == 0);
    OK(value == 10);

    OK(mdb_storage_fetch(&storage, MQL_CF_STDDEV, 0, &sid, &value, 10000, ts_start + 5*interval, 4*interval, 0) == 0);
    OK(value == sqrt(500.0/4.0));

    OK(mdb_storage_fetch(&storage, MQL_CF_STDVAR, 0, &sid, &value, 10000, ts_start + 5*interval, 4*interval, 0) == 0);
    OK(value == 500.0/4.0);

    OK(mdb_storage_fetch(&storage, MQL_CF_COUNT, 0, &sid, &value, 10000, ts_start + 5*interval, 4*interval, 0) == 0);
    OK(value == 4);

    OK(mdb_storage_fetch(&storage, MQL_CF_PRESENT, 0, &sid, &value, 10000, ts_start + 5*interval, 4*interval, 0) == 0);
    OK(value == 1);

    /* The range has the points 30, 40, 50 and 60, and the point before it,
       20, is the value when the range starts: the change from 20 to 30 is
       counted too. */
    OK(mdb_storage_fetch(&storage, MQL_CF_CHANGES, 0, &sid, &value, 10000, ts_start + 5*interval, 4*interval, 0) == 0);
    OK(value == 4);

    OK(mdb_storage_fetch(&storage, MQL_CF_RESETS, 0, &sid, &value, 10000, ts_start + 5*interval, 4*interval, 0) == 0);
    OK(value == 0);

    mdb_storage_id_destroy(&storage, &sid);
    mdb_storage_destroy(&storage);
    mdb_strpool_free(strpool);

    return 0;
}

DEF_TEST(storage02)
{
    uint64_t ts_start = 1577836800000;
    uint64_t interval = 10000;
    mdb_point_t points[] = { {ts_start,                10},
                             {ts_start + interval,     20},
                             {ts_start + 2 * interval, 30},
                             {ts_start + 3 * interval, 40},
                             {ts_start + 4 * interval, 50},
                             {ts_start + 5 * interval, 60},
                             {ts_start + 6 * interval, 70},
                             {ts_start + 7 * interval, 80},
                             {ts_start + 8 * interval, 90},
                             {ts_start + 9 * interval, 100},
                           };
    size_t points_size = STATIC_ARRAY_SIZE(points);

    mdb_strpool_t *strpool = mdb_strpool_alloc(256);
    OK(strpool != NULL);

    mdb_storage_ctx_t storage = {.type = STORAGE_TYPE_MEMORY, .mem.length = 10};
    OK(mdb_storage_init(&storage, strpool) == 0);

    mdb_storage_id_t sid = {0};
    OK(mdb_storage_id_init(&storage, &sid, interval) == 0);

    OK(insert(&storage, &sid, MDB_VALUE_TYPE_GAUGE_FLOAT64, points, points_size, interval) == 0);

    uint64_t q_step = interval;
    uint64_t q_start = ts_start;
    uint64_t q_end = ts_start + 9 * interval;
    uint64_t q_range = interval;

    size_t size = (q_end - q_start) / q_step + 1;

    double *value = malloc(sizeof(double) *  size);
    OK(value != NULL);
    uint8_t valid[2] = {0};

    OK(mdb_storage_fetch_range(&storage, MQL_CF_LAST, 0, &sid, value, valid, size,
                               q_step, q_start, q_range, 0, 0) == 0);
    for (size_t i = 0; i < size; i++)
        OK(value[i] == points[i].value);
    OK(valid[0] == 0xff);
    OK(valid[1] == 0x03);

    /* The first point has no previous point to calculate the increment */
    OK(mdb_storage_fetch_range(&storage, MQL_CF_DELTA, 0, &sid, value, valid, size,
                               q_step, q_start, q_range, 0, 0) == 0);
    OK(isnan(value[0]));
    OK(valid[0] == 0xfe);
    OK(valid[1] == 0x03);
    for (size_t i = 1; i < size; i++)
        OK(value[i] == 10);

    OK(mdb_storage_fetch_range(&storage, MQL_CF_RATE, 0, &sid, value, valid, size,
                               q_step, q_start, q_range, 0, 0) == 0);
    OK(isnan(value[0]));
    for (size_t i = 1; i < size; i++)
        OK(value[i] == 1);

    OK(mdb_storage_fetch_range(&storage, MQL_CF_SUM, 0, &sid, value, valid, size,
                               q_step, q_start, 3 * interval, 0, 0) == 0);
    OK(value[0] == 10);
    OK(value[1] == 30);
    OK(value[2] == 60);
    OK(value[9] == 270);

    /* Query with a step bigger than the interval, before and after the data */
    OK(mdb_storage_fetch_range(&storage, MQL_CF_COUNT, 0, &sid, value, valid, 4,
                               4 * interval, q_start - 4 * interval, 4 * interval, 0, 0) == 0);
    OK(isnan(value[0]));
    OK(value[1] == 1);
    OK(value[2] == 4);
    OK(value[3] == 4);
    OK(valid[0] == 0x0e);

    free(value);

    mdb_storage_id_destroy(&storage, &sid);
    mdb_storage_destroy(&storage);
    mdb_strpool_free(strpool);

    return 0;
}

/* A series that cannot be read is an error with its reason, not a series
 * without samples. */
DEF_TEST(storage03)
{
    uint64_t ts_start = 1577836800000;
    mdb_point_t points[] = { {ts_start, 10}, {ts_start + 10000, 20} };

    mdb_strpool_t *strpool = mdb_strpool_alloc(256);
    OK(strpool != NULL);

    mdb_storage_ctx_t storage = {.type = STORAGE_TYPE_MEMORY, .mem.length = 6};
    OK(mdb_storage_init(&storage, strpool) == 0);

    /* a series stored without its interval */
    mdb_storage_id_t sid = {0};
    OK(mdb_storage_id_init(&storage, &sid, 0) == 0);
    OK(insert(&storage, &sid, MDB_VALUE_TYPE_GAUGE_FLOAT64, points, 2, 0) == 0);

    double value = 0;
    uint8_t valid[1] = {0};

    /* without range, step nor interval there is no range */
    OK(mdb_storage_fetch(&storage, MQL_CF_LAST, 0, &sid, &value, 0, ts_start, 0, 0) == ERANGE);
    OK(mdb_storage_fetch_range(&storage, MQL_CF_LAST, 0, &sid, &value, valid, 1,
                               0, ts_start, 0, 0, 0) == ERANGE);

    /* with any of them there is one */
    OK(mdb_storage_fetch(&storage, MQL_CF_LAST, 0, &sid, &value, 0, ts_start, 10000, 0) == 0);
    OK(value == 10);
    OK(mdb_storage_fetch(&storage, MQL_CF_LAST, 0, &sid, &value, 10000, ts_start, 0, 0) == 0);
    OK(value == 10);

    /* several times need a step */
    double values[2] = {0};
    OK(mdb_storage_fetch_range(&storage, MQL_CF_LAST, 0, &sid, values, valid, 2,
                               0, ts_start, 10000, 0, 0) == EINVAL);

    OK(mdb_storage_fetch(NULL, MQL_CF_LAST, 0, &sid, &value, 10000, ts_start, 0, 0) == EINVAL);
    OK(mdb_storage_fetch(&storage, MQL_CF_LAST, 0, NULL, &value, 10000, ts_start, 0, 0) == EINVAL);

    /* a type of storage that cannot be read */
    mdb_storage_ctx_t other = storage;
    other.type = STORAGE_TYPE_DISK;
    OK(mdb_storage_fetch(&other, MQL_CF_LAST, 0, &sid, &value, 10000, ts_start, 0, 0) == ENOTSUP);
    OK(mdb_storage_fetch_range(&other, MQL_CF_LAST, 0, &sid, &value, valid, 1,
                               10000, ts_start, 0, 0, 0) == ENOTSUP);

    mdb_storage_id_destroy(&storage, &sid);
    mdb_storage_destroy(&storage);
    mdb_strpool_free(strpool);

    return 0;
}

/* The same in a query: it fails, it does not return less series. */
DEF_TEST(storage04)
{
    mdb_t *mdb = mdb_alloc();
    OK(mdb != NULL);
    OK(mdb_init(mdb) == 0);

    /* one series with its interval and another one without it */
    label_set_t labels = {0};
    OK(label_set_add(&labels, true, "host", "a") == 0);
    OK(mdb_insert_metric(mdb, "m", &labels, 60000, 10000, MDB_VALUE_GAUGE_FLOAT64(1)) == 0);
    label_set_reset(&labels);
    OK(label_set_add(&labels, true, "host", "b") == 0);
    OK(mdb_insert_metric(mdb, "m", &labels, 60000, 0, MDB_VALUE_GAUGE_FLOAT64(2)) == 0);
    label_set_reset(&labels);

    char errbuf[256] = "";
    mql_status_t status = {0};

    /* without the step of the query the second series has no range */
    OK(mql_parser("sum(m)", &status) == 0);
    mql_value_t *value = mql_eval_ms(mdb_source(mdb), status.root, 60000, 0, MQL_CF_LAST, 0, NULL,
                                     errbuf, sizeof(errbuf));
    OK(value == NULL);
    OK(strstr(errbuf, "a selector without range needs the step of the query") != NULL);

    /* with the step it has one */
    value = mql_eval_ms(mdb_source(mdb), status.root, 60000, 10000, MQL_CF_LAST, 0, NULL,
                        errbuf, sizeof(errbuf));
    OK(value != NULL);
    OK(value->series.num == 1);
    OK(value->series.ptr[0]->value[0] == 3);
    mql_value_free(value);
    mql_node_free(status.root);

    /* and with the range in the brackets */
    OK(mql_parser("sum(m[1m])", &status) == 0);
    value = mql_eval_ms(mdb_source(mdb), status.root, 60000, 0, MQL_CF_LAST, 0, NULL,
                        errbuf, sizeof(errbuf));
    OK(value != NULL);
    OK(value->series.num == 1);
    OK(value->series.ptr[0]->value[0] == 3);
    mql_value_free(value);
    mql_node_free(status.root);

    /* the series with its interval does not need the step */
    OK(mql_parser("m{host=\"a\"}", &status) == 0);
    value = mql_eval_ms(mdb_source(mdb), status.root, 60000, 0, MQL_CF_LAST, 0, NULL,
                        errbuf, sizeof(errbuf));
    OK(value != NULL);
    OK(value->series.num == 1);
    OK(value->series.ptr[0]->value[0] == 1);
    mql_value_free(value);
    mql_node_free(status.root);

    mdb_free(mdb);

    return 0;
}

int main(void)
{
    RUN_TEST(storage01);

    RUN_TEST(storage02);

    RUN_TEST(storage03);

    RUN_TEST(storage04);

    END_TEST;
}
