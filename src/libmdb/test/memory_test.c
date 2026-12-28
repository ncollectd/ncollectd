// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "libmdb/memory.h"
#include "libmql/cfunction.h"
#include "libmdb/test/sweep.h"
#include "libtest/testing.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define TIME_START 1577836800123ULL
#define INTERVAL 5000

static uint64_t rnd_state = 0x9e3779b97f4a7c15ULL;

static uint64_t rnd(void)
{
    rnd_state ^= rnd_state << 13;
    rnd_state ^= rnd_state >> 7;
    rnd_state ^= rnd_state << 17;
    return rnd_state;
}

static mdb_point_value_t head_value(mdb_memory_t *mem, mdb_memory_entry_t *entry, size_t pos)
{
    uint64_t times[MDB_BLOCK_POINTS];
    mdb_point_value_t values[MDB_BLOCK_POINTS];

    if ((pos >= entry->head_num) || (mdb_memory_entry_head(mem, entry, times, values) != 0))
        return (mdb_point_value_t){.uint64 = UINT64_MAX};

    return values[pos];
}

static bool is_valid(const uint8_t *valid, size_t i)
{
    return (valid[i >> 3] & (1U << (i & 7))) != 0;
}

/* Compares one query with the points that the entry must have: the last
 * ones of the n points that were inserted, sorted by time.
 * Returns the number of results that are not the expected ones. */
static int check_query(mdb_memory_t *mem, mdb_memory_entry_t *entry, size_t n,
                       const uint64_t *times, const double *values,
                       uint64_t start, size_t num, uint64_t step, uint64_t range)
{
    size_t first = n - mdb_memory_entry_points(entry);

    double *last = malloc(num * sizeof(*last));
    double *sum = malloc(num * sizeof(*sum));
    double *count = malloc(num * sizeof(*count));
    double *changes = malloc(num * sizeof(*changes));
    uint8_t *valid = malloc((num + 7) / 8);
    if ((last == NULL) || (sum == NULL) || (count == NULL) || (changes == NULL) ||
        (valid == NULL))
        return -1;

    int fails = 0;

    if (mdb_memory_fetch_range(mem, MQL_CF_SUM, 0, entry, num, sum, NULL, step, start, range,
                               0, 0) != 0)
        fails++;
    if (mdb_memory_fetch_range(mem, MQL_CF_COUNT, 0, entry, num, count, NULL, step, start, range,
                               0, 0) != 0)
        fails++;
    if (mdb_memory_fetch_range(mem, MQL_CF_CHANGES, 0, entry, num, changes, NULL, step, start,
                               range, 0, 0) != 0)
        fails++;
    if (mdb_memory_fetch_range(mem, MQL_CF_LAST, 0, entry, num, last, valid, step, start, range,
                               0, 0) != 0)
        fails++;

    for (size_t i = 0; (fails == 0) && (i < num); i++) {
        uint64_t time = start + i * step;

        /* the window is (time - range, time] */
        size_t points = 0;
        size_t lo = 0;
        double esum = 0;
        double elast = NAN;
        double echanges = 0;
        for (size_t j = first; j < n; j++) {
            if ((times[j] > time) || ((times[j] + range) <= time))
                continue;
            if (points == 0)
                lo = j;
            points++;
            esum += values[j];
            elast = values[j];
            if ((j > first) && (values[j] != values[j - 1]))
                echanges++;
        }

        if (points == 0) {
            if (is_valid(valid, i)) {
                if (getenv("TEST_DEBUG") != NULL)
                    printf("time %zu: valid without points\n", i);
                fails++;
            }
            continue;
        }

        if (!is_valid(valid, i) || (last[i] != elast) || (sum[i] != esum) ||
            (count[i] != (double)points)) {
            if (getenv("TEST_DEBUG") != NULL)
                printf("time %zu: valid %d last %g/%g sum %g/%g count %g/%zu\n", i,
                       (int)is_valid(valid, i), last[i], elast, sum[i], esum, count[i], points);
            fails++;
        }
        /* the point before the window is the base of the changes: a window
         * with the first point of the entry does not have one */
        if ((lo > first) && (changes[i] != echanges)) {
            if (getenv("TEST_DEBUG") != NULL)
                printf("time %zu: changes %g/%g\n", i, changes[i], echanges);
            fails++;
        }
    }

    free(last);
    free(sum);
    free(count);
    free(changes);
    free(valid);

    return fails;
}

static int check_queries(mdb_memory_t *mem, mdb_memory_entry_t *entry, size_t n,
                         const uint64_t *times, const double *values)
{
    size_t first = n - mdb_memory_entry_points(entry);
    uint64_t begin = times[first];
    uint64_t end = times[n - 1];
    size_t num = (size_t)((end - begin) / INTERVAL) + 20;
    int fails = 0;

    /* all the points, from before the first one to after the last one */
    fails += check_query(mem, entry, n, times, values, begin - 10 * INTERVAL, num + 10,
                         INTERVAL, 3 * INTERVAL);
    fails += check_query(mem, entry, n, times, values, begin - 10 * INTERVAL, num + 10,
                         INTERVAL, INTERVAL);
    fails += check_query(mem, entry, n, times, values, begin + 123, num / 7,
                         7 * INTERVAL, 40 * INTERVAL);
    if (end > begin)
        fails += check_query(mem, entry, n, times, values, begin, 2, end - begin, end - begin);

    /* some points, that are in some of the blocks or only in the head */
    for (size_t i = 0; i < 64; i++) {
        size_t pos = first + (rnd() % (n - first));
        uint64_t range = (1 + (rnd() % 300)) * INTERVAL;
        uint64_t step = (1 + (rnd() % 20)) * (INTERVAL / 2);
        fails += check_query(mem, entry, n, times, values, times[pos] + (rnd() % 3),
                             1 + (rnd() % 30), step, range);
    }

    /* one time: of every point near the limits of the blocks */
    for (size_t i = first; i < n; i++) {
        size_t pos = (i - first) % mem->head_length;
        if ((pos > 2) && (pos < (mem->head_length - 3)))
            continue;
        fails += check_query(mem, entry, n, times, values, times[i], 1, 0, 2 * INTERVAL);
        fails += check_query(mem, entry, n, times, values, times[i] - 1, 1, 0, INTERVAL);
    }

    /* before and after all the points */
    fails += check_query(mem, entry, n, times, values, begin - 100 * INTERVAL, 5,
                         INTERVAL, 2 * INTERVAL);
    fails += check_query(mem, entry, n, times, values, end + 100 * INTERVAL, 5,
                         INTERVAL, 2 * INTERVAL);

    return fails;
}

static mdb_value_t test_value(mdb_value_type_t type, size_t i, double *dvalue)
{
    mdb_value_t value = {.type = type};

    switch (type) {
    case MDB_VALUE_TYPE_GAUGE_FLOAT64:
        value.float64 = (double)(rnd() % 1000) / 4.0;
        *dvalue = value.float64;
        break;
    case MDB_VALUE_TYPE_COUNTER_FLOAT64:
        value.float64 = (double)i * 16.0 + (double)(rnd() % 8);
        *dvalue = value.float64;
        break;
    case MDB_VALUE_TYPE_GAUGE_INT64:
        value.int64 = (int64_t)(rnd() % 2000) - 1000;
        *dvalue = (double)value.int64;
        break;
    case MDB_VALUE_TYPE_COUNTER_UINT64:
        value.uint64 = i * 1000 + (rnd() % 100);
        *dvalue = (double)value.uint64;
        break;
    case MDB_VALUE_TYPE_INFO:
        *dvalue = 1.0;
        break;
    case MDB_VALUE_TYPE_STATE_SET: {
        /* A mask that changes few times: it is read as the double that has
         * its bits. Without the bit 62 it is never a NaN, that is not equal
         * to itself. */
        value.uint64 = ((i / 7) * 0x9e3779b97f4a7c15ULL) & ~(UINT64_C(1) << 62);
        mdb_point_value_t point = {.uint64 = value.uint64};
        *dvalue = mdb_point_value_double(type, point);
    }   break;
    }

    return value;
}

/* All the types of values with several numbers of points */
DEF_TEST(blocks)
{
    enum { POINTS = 2000 };
    static uint64_t times[POINTS];
    static double values[POINTS];
    size_t lengths[] = {1, 6, MDB_BLOCK_POINTS, MDB_BLOCK_POINTS + 1, 200, 720, 1500, 5000};

    for (size_t l = 0; l < (sizeof(lengths) / sizeof(lengths[0])); l++) {
        /* the mask of a state set is not a number: nothing is calculated
         * with it (see state_set_test.c) */
        for (int type = MDB_VALUE_TYPE_GAUGE_FLOAT64; type <= MDB_VALUE_TYPE_INFO; type++) {
            mdb_memory_t mem = {.length = lengths[l]};
            OK1(mdb_memory_init(&mem) == 0, "mdb_memory_init");

            mdb_memory_entry_t *entry = mdb_memory_entry_alloc(&mem, INTERVAL);
            OK1(entry != NULL, "mdb_memory_entry_alloc");

            int fails = 0;
            bool jitter = (type & 1) != 0;

            for (size_t i = 0; i < POINTS; i++) {
                times[i] = TIME_START + i * INTERVAL + (jitter ? (rnd() % 16) : 0);
                mdb_value_t value = test_value((mdb_value_type_t)type, i, &values[i]);
                if (mdb_memory_insert(&mem, entry, times[i], INTERVAL, value) != 0)
                    fails++;

                /* the points that are kept: all of them until there are
                 * length, and then never less */
                size_t points = mdb_memory_entry_points(entry);
                size_t n = i + 1;
                if (n <= mem.length) {
                    if (points != n)
                        fails++;
                } else if ((points < mem.length) ||
                           (points > (mem.length + 2 * mem.head_length))) {
                    fails++;
                }

                if (entry->last_time != times[i])
                    fails++;

                /* the queries with some of the points: in the test, less times */
                if ((i % SWEEP_NUM(97, 677)) == 0)
                    fails += check_queries(&mem, entry, n, times, values);
            }

            fails += check_queries(&mem, entry, POINTS, times, values);
            OK1(fails == 0, "points of the entry");

            if (mem.length < POINTS) {
                OK1(entry->blocks_num > 0, "blocks");
                OK1(entry->blocks_num < mem.max_blocks, "blocks in the ring");
            }

            mdb_memory_entry_free(&mem, entry);
        }
    }

    return 0;
}

/* One hour of points every 5 seconds */
DEF_TEST(memory)
{
    mdb_memory_t mem = {.length = 720};
    OK(mdb_memory_init(&mem) == 0);
    EXPECT_EQ_INT(MDB_BLOCK_POINTS, mem.head_length);

    /* a counter of integers, with times in milliseconds with jitter */
    mdb_memory_entry_t *entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);

    uint64_t value = 123456789;
    for (size_t i = 0; i < 5000; i++) {
        value += 1000 + (rnd() % 64);
        OK1(mdb_memory_insert(&mem, entry, TIME_START + i * INTERVAL + (rnd() % 8), INTERVAL,
                              MDB_VALUE_COUNTER_UINT64(value)) == 0, "mdb_memory_insert");
    }

    size_t points = mdb_memory_entry_points(entry);
    size_t size = mdb_memory_entry_size(&mem, entry);
    printf("counter: %zu points in %zu bytes, %.2f bytes per point\n",
           points, size, (double)size / (double)points);
    OK(points >= 720);
    /* 16 bytes per point without compression */
    OK(size < (points * 16 / 3));
    mdb_memory_entry_free(&mem, entry);

    /* a gauge with two decimals that changes slowly, like a temperature */
    entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);
    long centi = 2150;
    for (size_t i = 0; i < 5000; i++) {
        centi += (long)(rnd() % 21) - 10;
        OK1(mdb_memory_insert(&mem, entry, TIME_START + i * INTERVAL + (rnd() % 8), INTERVAL,
                              MDB_VALUE_GAUGE_FLOAT64((double)centi / 100.0)) == 0,
            "mdb_memory_insert");
    }
    points = mdb_memory_entry_points(entry);
    size = mdb_memory_entry_size(&mem, entry);
    printf("gauge with decimals: %zu points in %zu bytes, %.2f bytes per point\n",
           points, size, (double)size / (double)points);
    OK(size < (points * 16 / 3));
    mdb_memory_entry_free(&mem, entry);

    /* a percentage with any value from 0.00 to 100.00 */
    entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);
    for (size_t i = 0; i < 5000; i++)
        OK1(mdb_memory_insert(&mem, entry, TIME_START + i * INTERVAL + (rnd() % 8), INTERVAL,
                              MDB_VALUE_GAUGE_FLOAT64((double)(rnd() % 10001) / 100.0)) == 0,
            "mdb_memory_insert");
    points = mdb_memory_entry_points(entry);
    size = mdb_memory_entry_size(&mem, entry);
    printf("percentage: %zu points in %zu bytes, %.2f bytes per point\n",
           points, size, (double)size / (double)points);
    OK(size < (points * 16 / 3));
    mdb_memory_entry_free(&mem, entry);

    /* a counter of seconds with milliseconds in a double */
    entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);
    uint64_t millis = 86400123;
    for (size_t i = 0; i < 5000; i++) {
        millis += 4000 + (rnd() % 1000);
        OK1(mdb_memory_insert(&mem, entry, TIME_START + i * INTERVAL + (rnd() % 8), INTERVAL,
                              MDB_VALUE_COUNTER_FLOAT64((double)millis / 1000.0)) == 0,
            "mdb_memory_insert");
    }
    points = mdb_memory_entry_points(entry);
    size = mdb_memory_entry_size(&mem, entry);
    printf("counter of seconds: %zu points in %zu bytes, %.2f bytes per point\n",
           points, size, (double)size / (double)points);
    OK(size < (points * 16 / 3));
    mdb_memory_entry_free(&mem, entry);

    /* doubles with any bits: without compression */
    entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);
    for (size_t i = 0; i < 5000; i++)
        OK1(mdb_memory_insert(&mem, entry, TIME_START + i * INTERVAL + (rnd() % 8), INTERVAL,
                              MDB_VALUE_GAUGE_FLOAT64((double)rnd() / 3.0)) == 0,
            "mdb_memory_insert");
    points = mdb_memory_entry_points(entry);
    size = mdb_memory_entry_size(&mem, entry);
    printf("doubles with any bits: %zu points in %zu bytes, %.2f bytes per point\n",
           points, size, (double)size / (double)points);
    OK(size < (points * 16));
    mdb_memory_entry_free(&mem, entry);

    /* a gauge that does not change, with regular times */
    entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);
    for (size_t i = 0; i < 5000; i++)
        OK1(mdb_memory_insert(&mem, entry, TIME_START + i * INTERVAL, INTERVAL,
                              MDB_VALUE_GAUGE_FLOAT64(0.5)) == 0, "mdb_memory_insert");

    points = mdb_memory_entry_points(entry);
    size = mdb_memory_entry_size(&mem, entry);
    printf("constant: %zu points in %zu bytes, %.2f bytes per point\n",
           points, size, (double)size / (double)points);
    OK(size < (points * 16 / 5));
    mdb_memory_entry_free(&mem, entry);

    return 0;
}

/* The integers of 64 bits are stored with all their bits */
DEF_TEST(precision)
{
    mdb_memory_t mem = {.length = 720};
    OK(mdb_memory_init(&mem) == 0);

    mdb_memory_entry_t *entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);

    uint64_t base = ((uint64_t)1 << 62) + 1;
    for (size_t i = 0; i <= MDB_BLOCK_POINTS; i++)
        OK1(mdb_memory_insert(&mem, entry, TIME_START + i * INTERVAL, INTERVAL,
                              MDB_VALUE_COUNTER_UINT64(base + i)) == 0, "mdb_memory_insert");

    EXPECT_EQ_INT(1, entry->blocks_num);
    EXPECT_EQ_INT(1, entry->head_num);
    EXPECT_EQ_UINT64(base + MDB_BLOCK_POINTS, head_value(&mem, entry, 0).uint64);

    mdb_block_t *block = mdb_memory_entry_blocks(&mem, entry)[entry->blocks_start];
    mdb_point_value_t values[MDB_BLOCK_POINTS];
    uint64_t times[MDB_BLOCK_POINTS];
    EXPECT_EQ_INT(MDB_BLOCK_POINTS, block->num);
    EXPECT_EQ_INT(0, mdb_block_decode(block, times, values));
    EXPECT_EQ_UINT64(base, values[0].uint64);
    EXPECT_EQ_UINT64(base + 1, values[1].uint64);
    EXPECT_EQ_UINT64(base + MDB_BLOCK_POINTS - 1, values[MDB_BLOCK_POINTS - 1].uint64);
    EXPECT_EQ_UINT64(TIME_START, times[0]);
    EXPECT_EQ_UINT64(TIME_START + (MDB_BLOCK_POINTS - 1) * INTERVAL,
                     times[MDB_BLOCK_POINTS - 1]);

    mdb_memory_entry_free(&mem, entry);

    return 0;
}

static double fetch_last(mdb_memory_t *mem, mdb_memory_entry_t *entry, uint64_t time)
{
    double value = NAN;
    if (mdb_memory_fetch(mem, MQL_CF_LAST, 0, entry, &value, 0, time, 1, 0) != 0)
        return -1;
    return value;
}

/* Points with the time of the last one, and older points */
DEF_TEST(duplicates)
{
    size_t lengths[] = {6, 720};

    for (size_t l = 0; l < 2; l++) {
        mdb_memory_t mem = {.length = lengths[l]};
        OK(mdb_memory_init(&mem) == 0);

        mdb_memory_entry_t *entry = mdb_memory_entry_alloc(&mem, INTERVAL);
        OK(entry != NULL);

        /* a head that is full is not sealed until there is a new point */
        size_t num = mem.head_length;
        for (size_t i = 0; i < num; i++)
            OK1(mdb_memory_insert(&mem, entry, TIME_START + i * INTERVAL, INTERVAL,
                                  MDB_VALUE_GAUGE_FLOAT64((double)i)) == 0, "mdb_memory_insert");
        uint64_t last = TIME_START + (num - 1) * INTERVAL;

        EXPECT_EQ_INT(0, entry->blocks_num);
        EXPECT_EQ_INT(num, entry->head_num);

        /* the last value wins */
        OK(mdb_memory_insert(&mem, entry, last, INTERVAL, MDB_VALUE_GAUGE_FLOAT64(1000)) == 0);
        EXPECT_EQ_INT(num, mdb_memory_entry_points(entry));
        EXPECT_EQ_DOUBLE(1000, fetch_last(&mem, entry, last));

        /* also with another type */
        OK(mdb_memory_insert(&mem, entry, last, INTERVAL, MDB_VALUE_GAUGE_INT64(-7)) == 0);
        EXPECT_EQ_DOUBLE(-7, fetch_last(&mem, entry, last));
        /* the points of the other type are in a block */
        EXPECT_EQ_INT(num, mdb_memory_entry_points(entry));
        EXPECT_EQ_INT(1, entry->blocks_num);
        EXPECT_EQ_INT(1, entry->head_num);
        EXPECT_EQ_DOUBLE((double)(num - 2), fetch_last(&mem, entry, last - INTERVAL));

        /* an older point is ignored */
        size_t points = mdb_memory_entry_points(entry);
        OK(mdb_memory_insert(&mem, entry, last - 1, INTERVAL, MDB_VALUE_GAUGE_INT64(5)) == 0);
        OK(mdb_memory_insert(&mem, entry, TIME_START, INTERVAL, MDB_VALUE_GAUGE_INT64(5)) == 0);
        EXPECT_EQ_INT(points, mdb_memory_entry_points(entry));
        EXPECT_EQ_UINT64(last, entry->last_time);
        EXPECT_EQ_DOUBLE(-7, fetch_last(&mem, entry, last));

        OK(mdb_memory_insert(&mem, entry, last + 1, INTERVAL, MDB_VALUE_GAUGE_INT64(8)) == 0);
        EXPECT_EQ_INT(points + 1, mdb_memory_entry_points(entry));
        EXPECT_EQ_DOUBLE(8, fetch_last(&mem, entry, last + 1));
        EXPECT_EQ_DOUBLE(-7, fetch_last(&mem, entry, last));

        mdb_memory_entry_free(&mem, entry);
    }

    return 0;
}

/* Points far in time: the times of the head are of 32 bits */
DEF_TEST(gaps)
{
    uint64_t day = 86400000ULL;

    /* with blocks the head is sealed and no point is lost */
    mdb_memory_t mem = {.length = 720};
    OK(mdb_memory_init(&mem) == 0);
    mdb_memory_entry_t *entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);

    uint64_t time = TIME_START;
    for (size_t i = 0; i < 20; i++) {
        OK1(mdb_memory_insert(&mem, entry, time, INTERVAL,
                              MDB_VALUE_GAUGE_FLOAT64((double)i)) == 0, "mdb_memory_insert");
        OK1(fetch_last(&mem, entry, time) == (double)i, "last point");
        /* 20 days, and one time more than 2^32 milliseconds */
        time += (i == 10) ? (60 * day) : (20 * day);
    }
    EXPECT_EQ_INT(20, mdb_memory_entry_points(entry));
    OK(entry->blocks_num >= 6);
    EXPECT_EQ_DOUBLE(0, fetch_last(&mem, entry, TIME_START));
    EXPECT_EQ_DOUBLE(1, fetch_last(&mem, entry, TIME_START + 20 * day));
    EXPECT_EQ_DOUBLE(10, fetch_last(&mem, entry, TIME_START + 200 * day));
    EXPECT_EQ_DOUBLE(11, fetch_last(&mem, entry, TIME_START + 260 * day));
    mdb_memory_entry_free(&mem, entry);

    /* with few points: three of them fit in the 2^32 milliseconds of a block */
    mem = (mdb_memory_t){.length = 3};
    OK(mdb_memory_init(&mem) == 0);
    entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);

    time = TIME_START;
    for (size_t i = 0; i < 20; i++) {
        OK1(mdb_memory_insert(&mem, entry, time, INTERVAL,
                              MDB_VALUE_GAUGE_FLOAT64((double)i)) == 0, "mdb_memory_insert");
        OK1(fetch_last(&mem, entry, time) == (double)i, "last point");
        OK1(entry->head_num <= 3, "points of the head");
        if (i >= 2) {
            OK1(mdb_memory_entry_points(entry) >= 3, "points");
            OK1(mdb_memory_entry_points(entry) <= 6, "points");
            OK1(fetch_last(&mem, entry, time - 20 * day) == (double)(i - 1), "point before");
            OK1(fetch_last(&mem, entry, time - 40 * day) == (double)(i - 2), "oldest point");
        }
        time += 20 * day;
    }
    mdb_memory_entry_free(&mem, entry);

    return 0;
}

DEF_TEST(arguments)
{
    mdb_memory_t mem = {0};
    OK(mdb_memory_init(&mem) != 0);
    OK(mdb_memory_init(NULL) != 0);
    OK(mdb_memory_entry_alloc(&mem, INTERVAL) == NULL);

    mem.length = SIZE_MAX;
    OK(mdb_memory_init(&mem) == 0);
    OK(mem.length == MEMORY_MAX_LENGTH);
    OK(mem.max_blocks <= UINT16_MAX);

    mem = (mdb_memory_t){.length = 720};
    OK(mdb_memory_init(&mem) == 0);
    mdb_memory_entry_t *entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);

    double value = 0;
    OK(mdb_memory_insert(NULL, entry, TIME_START, INTERVAL, MDB_VALUE_GAUGE_FLOAT64(1)) != 0);
    OK(mdb_memory_insert(&mem, NULL, TIME_START, INTERVAL, MDB_VALUE_GAUGE_FLOAT64(1)) != 0);
    OK(mdb_memory_insert(&mem, entry, TIME_START, INTERVAL,
                         (mdb_value_t){.type = MDB_VALUE_TYPE_STATE_SET + 1}) != 0);
    EXPECT_EQ_INT(0, mdb_memory_entry_points(entry));

    /* an entry without points has no results */
    EXPECT_EQ_INT(0, mdb_memory_fetch(&mem, MQL_CF_LAST, 0, entry, &value, 0, TIME_START,
                                      INTERVAL, 0));
    OK(isnan(value));

    mdb_memory_entry_free(&mem, entry);
    mdb_memory_entry_free(&mem, NULL);

    return 0;
}

/* A series with points of several types: every type has its blocks, with
 * its native values, and no point is lost */
DEF_TEST(types)
{
    mdb_memory_t mem = {.length = 720};
    OK(mdb_memory_init(&mem) == 0);
    OK(mem.max_blocks >= 6);

    mdb_memory_entry_t *entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);

    uint64_t time = TIME_START;

    OK(mdb_memory_insert(&mem, entry, time, INTERVAL, MDB_VALUE_GAUGE_INT64(-5)) == 0);
    OK(mdb_memory_insert(&mem, entry, time + INTERVAL, INTERVAL, MDB_VALUE_GAUGE_INT64(7)) == 0);
    EXPECT_EQ_INT(MDB_VALUE_TYPE_GAUGE_INT64, entry->type);
    EXPECT_EQ_INT(0, entry->blocks_num);
    OK(head_value(&mem, entry, 0).int64 == -5);

    OK(mdb_memory_insert(&mem, entry, time + 2 * INTERVAL, INTERVAL,
                         MDB_VALUE_GAUGE_FLOAT64(0.5)) == 0);
    EXPECT_EQ_INT(MDB_VALUE_TYPE_GAUGE_FLOAT64, entry->type);
    EXPECT_EQ_INT(1, entry->blocks_num);
    EXPECT_EQ_INT(1, entry->head_num);
    EXPECT_EQ_INT(3, mdb_memory_entry_points(entry));
    EXPECT_EQ_DOUBLE(-5, fetch_last(&mem, entry, time));
    EXPECT_EQ_DOUBLE(7, fetch_last(&mem, entry, time + INTERVAL));
    EXPECT_EQ_DOUBLE(0.5, fetch_last(&mem, entry, time + 2 * INTERVAL));

    OK(mdb_memory_insert(&mem, entry, time + 3 * INTERVAL, INTERVAL,
                         MDB_VALUE_GAUGE_INT64(-9)) == 0);
    OK(mdb_memory_insert(&mem, entry, time + 4 * INTERVAL, INTERVAL,
                         MDB_VALUE_COUNTER_UINT64(1000)) == 0);
    OK(mdb_memory_insert(&mem, entry, time + 5 * INTERVAL, INTERVAL,
                         MDB_VALUE_GAUGE_INT64(1)) == 0);
    OK(mdb_memory_insert(&mem, entry, time + 6 * INTERVAL, INTERVAL, MDB_VALUE_INFO) == 0);
    OK(mdb_memory_insert(&mem, entry, time + 7 * INTERVAL, INTERVAL,
                         MDB_VALUE_COUNTER_FLOAT64(2.5)) == 0);
    EXPECT_EQ_INT(MDB_VALUE_TYPE_COUNTER_FLOAT64, entry->type);

    /* a block for every change of type */
    EXPECT_EQ_INT(8, mdb_memory_entry_points(entry));
    EXPECT_EQ_INT(6, entry->blocks_num);
    EXPECT_EQ_DOUBLE(-5, fetch_last(&mem, entry, time));
    EXPECT_EQ_DOUBLE(0.5, fetch_last(&mem, entry, time + 2 * INTERVAL));
    EXPECT_EQ_DOUBLE(-9, fetch_last(&mem, entry, time + 3 * INTERVAL));
    EXPECT_EQ_DOUBLE(1000, fetch_last(&mem, entry, time + 4 * INTERVAL));
    EXPECT_EQ_DOUBLE(1, fetch_last(&mem, entry, time + 5 * INTERVAL));
    EXPECT_EQ_DOUBLE(1, fetch_last(&mem, entry, time + 6 * INTERVAL));
    EXPECT_EQ_DOUBLE(2.5, fetch_last(&mem, entry, time + 7 * INTERVAL));

    double sum = 0;
    EXPECT_EQ_INT(0, mdb_memory_fetch(&mem, MQL_CF_SUM, 0, entry, &sum, 0, time + 7 * INTERVAL,
                                      100 * INTERVAL, 0));
    EXPECT_EQ_DOUBLE(-5 + 7 + 0.5 - 9 + 1000 + 1 + 1 + 2.5, sum);

    /* a type that changes in every point fills the ring of blocks with
     * blocks of one point: the oldest ones are freed, and there are less
     * points than the ones that are kept. The last points are always there. */
    for (size_t i = 8; i < 200; i++) {
        mdb_value_t value = (i & 1) ? MDB_VALUE_GAUGE_INT64((int64_t)i)
                                    : MDB_VALUE_GAUGE_FLOAT64((double)i);
        OK1(mdb_memory_insert(&mem, entry, time + i * INTERVAL, INTERVAL, value) == 0,
            "mdb_memory_insert");
        OK1(entry->blocks_num <= mem.max_blocks, "blocks in the ring");
        OK1(fetch_last(&mem, entry, time + i * INTERVAL) == (double)i, "last point");
        if (i > 8)
            OK1(fetch_last(&mem, entry, time + (i - 1) * INTERVAL) == (double)(i - 1),
                "point before");
    }
    EXPECT_EQ_INT(mem.max_blocks + 1, mdb_memory_entry_points(entry));

    mdb_memory_entry_free(&mem, entry);

    mem = (mdb_memory_t){.length = 720};
    OK(mdb_memory_init(&mem) == 0);
    entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);

    uint64_t big = ((uint64_t)1 << 62) + 1;
    OK(mdb_memory_insert(&mem, entry, time, INTERVAL, MDB_VALUE_COUNTER_UINT64(big)) == 0);
    OK(mdb_memory_insert(&mem, entry, time + INTERVAL, INTERVAL,
                         MDB_VALUE_COUNTER_FLOAT64(0.5)) == 0);
    OK(mdb_memory_insert(&mem, entry, time + 2 * INTERVAL, INTERVAL,
                         MDB_VALUE_COUNTER_UINT64(big + 2)) == 0);
    EXPECT_EQ_INT(3, mdb_memory_entry_points(entry));
    EXPECT_EQ_INT(2, entry->blocks_num);
    EXPECT_EQ_INT(MDB_VALUE_TYPE_COUNTER_UINT64, entry->type);
    EXPECT_EQ_UINT64(big + 2, head_value(&mem, entry, 0).uint64);

    mdb_block_t **blocks = mdb_memory_entry_blocks(&mem, entry);
    mdb_point_value_t value = {0};
    EXPECT_EQ_INT(MDB_VALUE_TYPE_COUNTER_UINT64, blocks[0]->type);
    EXPECT_EQ_INT(0, mdb_block_decode(blocks[0], NULL, &value));
    EXPECT_EQ_UINT64(big, value.uint64);
    EXPECT_EQ_INT(MDB_VALUE_TYPE_COUNTER_FLOAT64, blocks[1]->type);
    EXPECT_EQ_DOUBLE(0.5, fetch_last(&mem, entry, time + INTERVAL));

    mdb_memory_entry_free(&mem, entry);

    return 0;
}

/* The head has the same points, in less bytes */
DEF_TEST(head)
{
    mdb_memory_t mem = {.length = 720};
    OK(mdb_memory_init(&mem) == 0);

    /* the points of the head, and of a block, do not depend on the ones
     * that are kept */
    static const size_t lengths[][2] = {{1, 128}, {6, 128}, {32, 128}, {33, 128}, {64, 128},
                                        {100, 128}, {255, 128}, {256, 128}, {720, 128},
                                        {100000, 128}};
    for (size_t i = 0; i < (sizeof(lengths) / sizeof(lengths[0])); i++) {
        mdb_memory_t other = {.length = lengths[i][0]};
        OK1(mdb_memory_init(&other) == 0, "mdb_memory_init");
        OK1(other.head_length == lengths[i][1], "points of the head");
        OK1((other.max_blocks - 2) * other.head_length >= other.length, "blocks");
        OK1(other.max_blocks <= UINT16_MAX, "blocks");
    }

    uint64_t times[MDB_BLOCK_POINTS];
    mdb_point_value_t values[MDB_BLOCK_POINTS];

    for (int type = MDB_VALUE_TYPE_GAUGE_FLOAT64; type <= MDB_VALUE_TYPE_STATE_SET; type++) {
        mdb_memory_entry_t *entry = mdb_memory_entry_alloc(&mem, INTERVAL);
        OK1(entry != NULL, "mdb_memory_entry_alloc");

        size_t empty_size = mdb_memory_entry_size(&mem, entry);
        int fails = 0;

        for (size_t i = 0; i < MDB_BLOCK_POINTS; i++) {
            mdb_value_t value = {.type = (mdb_value_type_t)type};
            uint64_t bits = 0;
            switch (type) {
            case MDB_VALUE_TYPE_GAUGE_FLOAT64:
                value.float64 = i == 7 ? NAN : (i == 8 ? -0.0 : (double)(rnd() % 1000) / 8.0);
                break;
            case MDB_VALUE_TYPE_COUNTER_FLOAT64:
                value.float64 = (double)(i * 1000 + (rnd() % 10)) / 100.0;
                break;
            case MDB_VALUE_TYPE_GAUGE_INT64:
                value.int64 = i == 7 ? INT64_MIN : (i == 8 ? INT64_MAX
                                                           : (int64_t)(rnd() % 100) - 50);
                break;
            case MDB_VALUE_TYPE_COUNTER_UINT64:
                value.uint64 = i == 9 ? 5 : UINT64_MAX - 100000 + i * 100 + (rnd() % 10);
                break;
            default:
                break;
            }
            memcpy(&bits, &value.uint64, sizeof(bits));
            if (type == MDB_VALUE_TYPE_INFO)
                bits = 1;

            uint64_t time = TIME_START + i * INTERVAL + (rnd() % 16);
            if (i == 100)
                time += 3600000; /* a gap of an hour */
            if (i > 100)
                time += 3600000;
            times[i] = time;
            values[i].uint64 = bits;

            if (mdb_memory_insert(&mem, entry, time, INTERVAL, value) != 0)
                fails++;

            /* all the points until now, with all their bits */
            uint64_t htimes[MDB_BLOCK_POINTS];
            mdb_point_value_t hvalues[MDB_BLOCK_POINTS];
            if ((entry->head_num != (i + 1)) ||
                (mdb_memory_entry_head(&mem, entry, htimes, hvalues) != 0) ||
                (memcmp(times, htimes, (i + 1) * sizeof(*times)) != 0) ||
                (memcmp(values, hvalues, (i + 1) * sizeof(*values)) != 0))
                fails++;
        }

        OK1(fails == 0, "points of the head");
        EXPECT_EQ_INT(0, entry->blocks_num);

        OK1(entry->head_used <= entry->head_size, "bytes of the head");
        OK1(mdb_memory_entry_size(&mem, entry) == (empty_size + entry->head_size),
            "size of the entry");
        /* less than 12 bytes per point: its time in 4 bytes and its value */
        OK1(entry->head_size < (MDB_BLOCK_POINTS * 12), "size of the head");
        printf("head of type %d: %d bytes used of %d, %.2f bytes per point\n", type,
               (int)entry->head_used, (int)entry->head_size,
               (double)entry->head_used / MDB_BLOCK_POINTS);

        /* the next point seals them */
        OK1(mdb_memory_insert(&mem, entry, times[MDB_BLOCK_POINTS - 1] + INTERVAL, INTERVAL,
                              (mdb_value_t){.type = (mdb_value_type_t)type}) == 0,
            "mdb_memory_insert");
        EXPECT_EQ_INT(1, entry->blocks_num);
        EXPECT_EQ_INT(1, entry->head_num);

        mdb_block_t *block = mdb_memory_entry_blocks(&mem, entry)[entry->blocks_start];
        uint64_t btimes[MDB_BLOCK_POINTS];
        mdb_point_value_t bvalues[MDB_BLOCK_POINTS];
        OK1(mdb_block_decode(block, btimes, bvalues) == 0, "mdb_block_decode");
        OK1(memcmp(times, btimes, sizeof(times)) == 0, "times of the block");
        OK1(memcmp(values, bvalues, sizeof(values)) == 0, "values of the block");

        mdb_memory_entry_free(&mem, entry);
    }

    return 0;
}

/* With a disk the blocks are kept until they are in a file: the ring grows */
DEF_TEST(ring)
{
    enum { POINTS = 6000 };
    static uint64_t times[POINTS];
    static double values[POINTS];

    mdb_memory_t mem = {.length = 200, .flush = true};
    OK(mdb_memory_init(&mem) == 0);
    EXPECT_EQ_INT(4, mem.max_blocks);

    mdb_memory_entry_t *entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);
    size_t empty_size = mdb_memory_entry_size(&mem, entry);
    EXPECT_EQ_INT(mem.max_blocks, entry->blocks_alloc);
    OK(mdb_memory_entry_blocks(&mem, entry) == entry->ring);

    /* no block is freed, with any number of them */
    int fails = 0;
    for (size_t i = 0; i < POINTS; i++) {
        times[i] = TIME_START + i * INTERVAL;
        mdb_value_t value = test_value(MDB_VALUE_TYPE_GAUGE_FLOAT64, i, &values[i]);
        if (mdb_memory_insert(&mem, entry, times[i], INTERVAL, value) != 0)
            fails++;
        if (mdb_memory_entry_points(entry) != (i + 1))
            fails++;
        if (entry->blocks_flushed != 0)
            fails++;
        if ((i % 577) == 0)
            fails += check_queries(&mem, entry, i + 1, times, values);
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(POINTS, mdb_memory_entry_points(entry));
    EXPECT_EQ_INT((POINTS - 1) / MDB_BLOCK_POINTS, entry->blocks_num);
    OK(entry->blocks_alloc >= entry->blocks_num);
    OK(entry->blocks_alloc > mem.max_blocks);
    OK(mdb_memory_entry_blocks(&mem, entry) != entry->ring);
    OK(mdb_memory_entry_size(&mem, entry) > (empty_size + entry->blocks_alloc * sizeof(void *)));
    EXPECT_EQ_INT(0, check_queries(&mem, entry, POINTS, times, values));

    /* the head is sealed to write its points: it is empty after it, and the
     * points are the same ones */
    size_t blocks = entry->blocks_num;
    OK(mdb_memory_entry_seal(&mem, entry) == 0);
    EXPECT_EQ_INT(0, entry->head_num);
    EXPECT_EQ_INT(blocks + 1, entry->blocks_num);
    EXPECT_EQ_INT(POINTS, mdb_memory_entry_points(entry));
    EXPECT_EQ_INT(0, check_queries(&mem, entry, POINTS, times, values));
    /* nothing to seal */
    OK(mdb_memory_entry_seal(&mem, entry) == 0);
    EXPECT_EQ_INT(blocks + 1, entry->blocks_num);
    blocks = entry->blocks_num;

    /* some of them are in a file: they are freed, the oldest ones first,
     * and the other ones are kept */
    mdb_memory_entry_flushed(&mem, entry, 10);
    EXPECT_EQ_INT(blocks - 10, entry->blocks_num);
    EXPECT_EQ_INT(0, entry->blocks_flushed);
    EXPECT_EQ_INT(POINTS - 10 * MDB_BLOCK_POINTS, mdb_memory_entry_points(entry));
    EXPECT_EQ_INT(0, check_queries(&mem, entry, POINTS, times, values));

    /* all of them: the points that are kept are in memory, in the ring of
     * the entry */
    mdb_memory_entry_flushed(&mem, entry, SIZE_MAX);
    OK(mdb_memory_entry_points(entry) >= mem.length);
    OK(mdb_memory_entry_points(entry) < (mem.length + MDB_BLOCK_POINTS));
    EXPECT_EQ_INT(entry->blocks_num, entry->blocks_flushed);
    OK(entry->blocks_num < mem.max_blocks);
    EXPECT_EQ_INT(mem.max_blocks, entry->blocks_alloc);
    OK(mdb_memory_entry_blocks(&mem, entry) == entry->ring);
    EXPECT_EQ_INT(0, check_queries(&mem, entry, POINTS, times, values));
    /* nothing more to flush */
    blocks = entry->blocks_num;
    mdb_memory_entry_flushed(&mem, entry, 3);
    EXPECT_EQ_INT(blocks, entry->blocks_num);
    EXPECT_EQ_INT(blocks, entry->blocks_flushed);

    /* the next points after a block that is flushed: the new block is not */
    uint64_t time = times[POINTS - 1];
    for (size_t i = 0; i < (MDB_BLOCK_POINTS + 2); i++) {
        time += INTERVAL;
        OK1(mdb_memory_insert(&mem, entry, time, INTERVAL, MDB_VALUE_GAUGE_FLOAT64(7)) == 0,
            "mdb_memory_insert");
    }
    EXPECT_EQ_INT(2, entry->blocks_num);
    EXPECT_EQ_INT(1, entry->blocks_flushed);
    EXPECT_EQ_DOUBLE(7, fetch_last(&mem, entry, time));
    EXPECT_EQ_DOUBLE(values[POINTS - 1], fetch_last(&mem, entry, times[POINTS - 1]));

    /* and the points that are older than the ones that are kept are not
     * in memory when their block is flushed */
    for (size_t i = 0; i < MDB_BLOCK_POINTS; i++) {
        time += INTERVAL;
        OK1(mdb_memory_insert(&mem, entry, time, INTERVAL, MDB_VALUE_GAUGE_FLOAT64(7)) == 0,
            "mdb_memory_insert");
    }
    EXPECT_EQ_INT(2, entry->blocks_num);
    EXPECT_EQ_INT(0, entry->blocks_flushed);
    OK(isnan(fetch_last(&mem, entry, times[POINTS - 1])));

    mdb_memory_entry_free(&mem, entry);

    /* blocks of one point, that are not flushed, are not freed either */
    entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);
    for (size_t i = 0; i < 100; i++) {
        mdb_value_t value = (i & 1) ? MDB_VALUE_GAUGE_INT64((int64_t)i)
                                    : MDB_VALUE_GAUGE_FLOAT64((double)i);
        OK1(mdb_memory_insert(&mem, entry, TIME_START + i * INTERVAL, INTERVAL, value) == 0,
            "mdb_memory_insert");
    }
    EXPECT_EQ_INT(100, mdb_memory_entry_points(entry));
    EXPECT_EQ_INT(99, entry->blocks_num);
    for (size_t i = 0; i < 100; i++)
        OK1(fetch_last(&mem, entry, TIME_START + i * INTERVAL) == (double)i, "all the points");

    /* when they are flushed the ring has the blocks that it has without disk */
    mdb_memory_entry_flushed(&mem, entry, 50);
    EXPECT_EQ_INT(49, entry->blocks_num);
    EXPECT_EQ_INT(0, entry->blocks_flushed);
    mdb_memory_entry_flushed(&mem, entry, 49);
    EXPECT_EQ_INT(mem.max_blocks, entry->blocks_num);
    EXPECT_EQ_INT(mem.max_blocks, entry->blocks_flushed);
    OK(mdb_memory_entry_blocks(&mem, entry) == entry->ring);
    EXPECT_EQ_DOUBLE(99, fetch_last(&mem, entry, TIME_START + 99 * INTERVAL));
    EXPECT_EQ_DOUBLE(96, fetch_last(&mem, entry, TIME_START + 96 * INTERVAL));
    mdb_memory_entry_free(&mem, entry);

    /* the ring has a limit: the points that do not fit are not stored, and
     * the ones that the entry has are not lost */
    entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);
    size_t stored = 0;
    /* all the blocks of a ring are only filled by the fuzzer */
    for (size_t i = 0; SWEEP && (i < 70000); i++) {
        mdb_value_t value = (i & 1) ? MDB_VALUE_GAUGE_INT64((int64_t)i)
                                    : MDB_VALUE_GAUGE_FLOAT64((double)i);
        if (mdb_memory_insert(&mem, entry, TIME_START + i * INTERVAL, INTERVAL, value) != 0)
            break;
        stored++;
    }
    if (SWEEP) {
        EXPECT_EQ_INT((size_t)UINT16_MAX + 1, stored);
        EXPECT_EQ_INT(stored, mdb_memory_entry_points(entry));
        EXPECT_EQ_INT(UINT16_MAX, entry->blocks_num);
        EXPECT_EQ_UINT64(TIME_START + (stored - 1) * INTERVAL, entry->last_time);
        EXPECT_EQ_DOUBLE((double)(stored - 1), fetch_last(&mem, entry, entry->last_time));
        EXPECT_EQ_DOUBLE(0, fetch_last(&mem, entry, TIME_START));
        /* and there is room again when they are flushed */
        mdb_memory_entry_flushed(&mem, entry, 1000);
        OK(mdb_memory_insert(&mem, entry, TIME_START + stored * INTERVAL, INTERVAL,
                             MDB_VALUE_GAUGE_INT64(-1)) == 0);
        EXPECT_EQ_DOUBLE(-1, fetch_last(&mem, entry, TIME_START + stored * INTERVAL));
    }
    mdb_memory_entry_free(&mem, entry);

    /* nothing is done with them */
    mdb_memory_entry_flushed(NULL, NULL, 1);
    mdb_memory_entry_flushed(&mem, NULL, 1);
    OK(mdb_memory_entry_seal(&mem, NULL) != 0);
    OK(mdb_memory_entry_seal(NULL, NULL) != 0);

    return 0;
}

/* The points of a time are kept, with any number of them */
DEF_TEST(duration)
{
    enum { POINTS = 5000 };
    static uint64_t times[POINTS];
    static double values[POINTS];
    uint64_t hour = 3600000;

    /* One hour of a series with a point every 5 seconds: 720 points, that
     * are many more than the points that are kept. */
    mdb_memory_t mem = {.length = 1, .duration = hour};
    OK(mdb_memory_init(&mem) == 0);
    EXPECT_EQ_INT(3, mem.max_blocks);

    mdb_memory_entry_t *entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);

    int fails = 0;
    for (size_t i = 0; i < POINTS; i++) {
        times[i] = TIME_START + i * INTERVAL;
        mdb_value_t value = test_value(MDB_VALUE_TYPE_GAUGE_FLOAT64, i, &values[i]);
        if (mdb_memory_insert(&mem, entry, times[i], INTERVAL, value) != 0)
            fails++;

        size_t points = mdb_memory_entry_points(entry);
        size_t first = i + 1 - points;
        /* no point of the last hour is freed: the first one that is kept
         * is an hour old, or it is the first one of the series */
        if ((first > 0) && ((times[i] - times[first]) < hour))
            fails++;
        /* and not many more: the hour, and the points of two blocks */
        if (points > (720 + 1 + 2 * MDB_BLOCK_POINTS))
            fails++;
        if ((i % 577) == 0)
            fails += check_queries(&mem, entry, i + 1, times, values);
    }
    EXPECT_EQ_INT(0, fails);
    OK(mdb_memory_entry_points(entry) > 720);
    /* the ring has the blocks of the hour: more than the ones of its points */
    OK(entry->blocks_num > mem.max_blocks);
    OK(entry->blocks_alloc >= entry->blocks_num);
    OK(mdb_memory_entry_blocks(&mem, entry) != entry->ring);
    EXPECT_EQ_INT(0, check_queries(&mem, entry, POINTS, times, values));
    EXPECT_EQ_DOUBLE(values[POINTS - 720], fetch_last(&mem, entry, times[POINTS - 720]));
    mdb_memory_entry_free(&mem, entry);

    /* a slow series, with a point every minute: a block has more than the
     * hour, and only one is kept with the head */
    entry = mdb_memory_entry_alloc(&mem, 12 * INTERVAL);
    OK(entry != NULL);
    for (size_t i = 0; i < 1000; i++) {
        OK1(mdb_memory_insert(&mem, entry, TIME_START + i * 12 * INTERVAL, 12 * INTERVAL,
                              MDB_VALUE_GAUGE_FLOAT64((double)i)) == 0, "mdb_memory_insert");
        OK1(entry->blocks_num <= 2, "blocks of the hour");
        if (i >= 60)
            OK1(fetch_last(&mem, entry, TIME_START + (i - 60) * 12 * INTERVAL) ==
                (double)(i - 60), "point of an hour before");
    }
    EXPECT_EQ_INT(1, entry->blocks_num);
    OK(mdb_memory_entry_blocks(&mem, entry) == entry->ring);
    mdb_memory_entry_free(&mem, entry);

    /* the points and the time: what needs more points is what is kept */
    mdb_memory_t both = {.length = 2000, .duration = 600000};
    OK(mdb_memory_init(&both) == 0);
    entry = mdb_memory_entry_alloc(&both, INTERVAL);
    OK(entry != NULL);
    for (size_t i = 0; i < POINTS; i++)
        OK1(mdb_memory_insert(&both, entry, times[i], INTERVAL,
                              MDB_VALUE_GAUGE_FLOAT64(values[i])) == 0, "mdb_memory_insert");
    OK(mdb_memory_entry_points(entry) >= 2000);
    OK(mdb_memory_entry_points(entry) <= (2000 + 2 * MDB_BLOCK_POINTS));
    mdb_memory_entry_free(&both, entry);

    both = (mdb_memory_t){.length = 100, .duration = 2 * hour};
    OK(mdb_memory_init(&both) == 0);
    entry = mdb_memory_entry_alloc(&both, INTERVAL);
    OK(entry != NULL);
    for (size_t i = 0; i < POINTS; i++)
        OK1(mdb_memory_insert(&both, entry, times[i], INTERVAL,
                              MDB_VALUE_GAUGE_FLOAT64(values[i])) == 0, "mdb_memory_insert");
    OK(mdb_memory_entry_points(entry) > 1440);
    OK(mdb_memory_entry_points(entry) <= (1440 + 1 + 2 * MDB_BLOCK_POINTS));
    mdb_memory_entry_free(&both, entry);

    /* blocks of one point: the ones of the time that is kept are not freed
     * when the ring is full of them */
    mdb_memory_t small = {.length = 1, .duration = 1000 * INTERVAL};
    OK(mdb_memory_init(&small) == 0);
    entry = mdb_memory_entry_alloc(&small, INTERVAL);
    OK(entry != NULL);
    for (size_t i = 0; i < 3000; i++) {
        mdb_value_t value = (i & 1) ? MDB_VALUE_GAUGE_INT64((int64_t)i)
                                    : MDB_VALUE_GAUGE_FLOAT64((double)i);
        OK1(mdb_memory_insert(&small, entry, TIME_START + i * INTERVAL, INTERVAL, value) == 0,
            "mdb_memory_insert");
    }
    OK(mdb_memory_entry_points(entry) > 1000);
    OK(mdb_memory_entry_points(entry) <= 1003);
    for (size_t i = 2000; i < 3000; i++)
        OK1(fetch_last(&small, entry, TIME_START + i * INTERVAL) == (double)i, "all the points");
    OK(isnan(fetch_last(&small, entry, TIME_START + 1990 * INTERVAL)));
    mdb_memory_entry_free(&small, entry);

    /* the ring has a limit: with all its blocks the oldest one is freed,
     * and no point is refused */
    mdb_memory_t forever = {.length = 1, .duration = UINT64_MAX / 2};
    OK(mdb_memory_init(&forever) == 0);
    entry = mdb_memory_entry_alloc(&forever, INTERVAL);
    OK(entry != NULL);
    for (size_t i = 0; i < 70000; i++) {
        mdb_value_t value = (i & 1) ? MDB_VALUE_GAUGE_INT64((int64_t)i)
                                    : MDB_VALUE_GAUGE_FLOAT64((double)i);
        if (mdb_memory_insert(&forever, entry, TIME_START + i * INTERVAL, INTERVAL, value) != 0)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(UINT16_MAX, entry->blocks_num);
    EXPECT_EQ_INT((size_t)UINT16_MAX + 1, mdb_memory_entry_points(entry));
    EXPECT_EQ_DOUBLE(69999, fetch_last(&forever, entry, TIME_START + 69999 * INTERVAL));
    OK(isnan(fetch_last(&forever, entry, TIME_START)));
    mdb_memory_entry_free(&forever, entry);

    return 0;
}

/* A point is stored if it is not older than the last one */
DEF_TEST(accepts)
{
    mdb_memory_t mem = {.length = 64};
    OK(mdb_memory_init(&mem) == 0);
    mdb_memory_entry_t *entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);

    /* any time in an entry without points */
    OK(mdb_memory_entry_accepts(entry, 0));
    OK(mdb_memory_entry_accepts(entry, TIME_START));

    OK(mdb_memory_insert(&mem, entry, TIME_START, INTERVAL, MDB_VALUE_GAUGE_FLOAT64(1)) == 0);
    OK(mdb_memory_entry_accepts(entry, TIME_START + 1));
    OK(mdb_memory_entry_accepts(entry, TIME_START));
    OK(!mdb_memory_entry_accepts(entry, TIME_START - 1));
    OK(!mdb_memory_entry_accepts(entry, 0));

    mdb_memory_entry_free(&mem, entry);

    return 0;
}

/* The points of an entry are copied, and the copy is read without the entry */
DEF_TEST(copy)
{
    enum { POINTS = 700, STEPS = 150 };
    static const mql_cf_e cfs[] = {MQL_CF_LAST, MQL_CF_SUM, MQL_CF_COUNT, MQL_CF_RATE,
                                   MQL_CF_CHANGES, MQL_CF_MAD};

    mdb_memory_t mem = {.length = 400};
    OK(mdb_memory_init(&mem) == 0);

    mdb_memory_copy_t copy = {0};
    static double expect[STEPS];
    static double got[STEPS];
    uint8_t expect_valid[(STEPS + 7) / 8];
    uint8_t got_valid[(STEPS + 7) / 8];
    int fails = 0;

    /* the same copy with several entries, with more and with less points */
    for (int type = MDB_VALUE_TYPE_GAUGE_FLOAT64; type <= MDB_VALUE_TYPE_STATE_SET; type++) {
        mdb_memory_entry_t *entry = mdb_memory_entry_alloc(&mem, INTERVAL);
        OK1(entry != NULL, "mdb_memory_entry_alloc");

        size_t points = type == MDB_VALUE_TYPE_GAUGE_INT64 ? 10 : POINTS;
        uint64_t last = TIME_START;
        for (size_t i = 0; i < points; i++) {
            double dvalue = 0;
            mdb_value_t value = test_value((mdb_value_type_t)type, i, &dvalue);
            last = TIME_START + i * INTERVAL + (rnd() % 16);
            if (mdb_memory_insert(&mem, entry, last, INTERVAL, value) != 0)
                fails++;
        }

        for (size_t q = 0; q < 40; q++) {
            size_t num = 1 + (rnd() % STEPS);
            uint64_t step = (1 + (rnd() % 20)) * (INTERVAL / 2);
            uint64_t range = (q % 5) == 0 ? 0 : (1 + (rnd() % 50)) * INTERVAL;
            uint64_t start = TIME_START + (rnd() % (POINTS * INTERVAL));
            uint64_t lookback = (q % 3) == 0 ? 0 : 5 * INTERVAL;
            mql_cf_e cf = cfs[q % (sizeof(cfs) / sizeof(cfs[0]))];

            if (mdb_memory_fetch_range(&mem, cf, 0, entry, num, expect, expect_valid, step,
                                       start, range, lookback, 0) != 0)
                fails++;

            if (mdb_memory_copy(&mem, entry, num, step, start, range, &copy) != 0)
                fails++;
            if (copy.points > mdb_memory_entry_points(entry))
                fails++;
            if (copy.range != (range == 0 ? MAX(step, (uint64_t)INTERVAL) : range))
                fails++;

            /* the entry changes after the copy */
            if ((q % 4) == 0) {
                last += INTERVAL;
                if (mdb_memory_insert(&mem, entry, last, INTERVAL,
                                      (mdb_value_t){.type = (mdb_value_type_t)type}) != 0)
                    fails++;
            }

            memset(got, 0, sizeof(got));
            memset(got_valid, 0xff, sizeof(got_valid));
            if (mdb_memory_copy_fetch_range(&copy, cf, 0, num, got, got_valid, step, start,
                                            lookback, 0) != 0)
                fails++;
            if (memcmp(expect_valid, got_valid, (num + 7) / 8) != 0)
                fails++;
            for (size_t i = 0; i < num; i++) {
                if (memcmp(&expect[i], &got[i], sizeof(double)) != 0)
                    fails++;
            }
        }

        /* the points of the copy are sorted by time */
        if (mdb_memory_copy(&mem, entry, 2, 100 * POINTS * INTERVAL, TIME_START, 0, &copy) != 0)
            fails++;
        if (copy.points != mdb_memory_entry_points(entry))
            fails++;
        uint64_t *times = malloc(copy.points * sizeof(*times));
        double *values = malloc(copy.points * sizeof(*values));
        if ((times == NULL) || (values == NULL) ||
            (mdb_memory_copy_points(&copy, times, values) != 0))
            fails++;
        for (size_t i = 1; (fails == 0) && (i < copy.points); i++) {
            if (times[i] <= times[i - 1])
                fails++;
        }
        if ((fails == 0) && (times[copy.points - 1] != entry->last_time))
            fails++;
        free(times);
        free(values);

        mdb_memory_entry_free(&mem, entry);
    }
    EXPECT_EQ_INT(0, fails);

    /* an entry without points, and no times */
    mdb_memory_entry_t *entry = mdb_memory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);
    EXPECT_EQ_INT(0, mdb_memory_copy(&mem, entry, 10, INTERVAL, TIME_START, 0, &copy));
    EXPECT_EQ_INT(0, copy.points);
    EXPECT_EQ_INT(0, mdb_memory_copy_fetch_range(&copy, MQL_CF_LAST, 0, 10, got, got_valid,
                                                 INTERVAL, TIME_START, 0, 0));
    OK(isnan(got[0]));
    EXPECT_EQ_INT(0, got_valid[0]);
    EXPECT_EQ_INT(0, mdb_memory_copy(&mem, entry, 0, INTERVAL, TIME_START, 0, &copy));
    EXPECT_EQ_INT(0, copy.points);

    /* the same errors of mdb_memory_fetch_range */
    EXPECT_EQ_INT(EINVAL, mdb_memory_copy(&mem, entry, 2, 0, TIME_START, INTERVAL, &copy));
    EXPECT_EQ_INT(EINVAL, mdb_memory_copy(NULL, entry, 1, 0, TIME_START, INTERVAL, &copy));
    EXPECT_EQ_INT(EINVAL, mdb_memory_copy(&mem, NULL, 1, 0, TIME_START, INTERVAL, &copy));
    EXPECT_EQ_INT(EINVAL, mdb_memory_copy(&mem, entry, 1, 0, TIME_START, INTERVAL, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_memory_copy_fetch_range(NULL, MQL_CF_LAST, 0, 1, got, NULL, 0,
                                                      TIME_START, 0, 0));
    EXPECT_EQ_INT(EINVAL, mdb_memory_copy_fetch_range(&copy, MQL_CF_LAST, 0, 0, NULL, NULL, 0,
                                                      TIME_START, 0, 0));
    EXPECT_EQ_INT(EINVAL, mdb_memory_copy_points(NULL, NULL, NULL));
    mdb_memory_entry_free(&mem, entry);

    /* a series stored without its interval has no range */
    entry = mdb_memory_entry_alloc(&mem, 0);
    OK(entry != NULL);
    OK(mdb_memory_insert(&mem, entry, TIME_START, 0, MDB_VALUE_GAUGE_FLOAT64(1)) == 0);
    EXPECT_EQ_INT(ERANGE, mdb_memory_copy(&mem, entry, 1, 0, TIME_START, 0, &copy));
    EXPECT_EQ_INT(0, mdb_memory_copy(&mem, entry, 1, INTERVAL, TIME_START, 0, &copy));
    EXPECT_EQ_UINT64(INTERVAL, copy.range);
    mdb_memory_entry_free(&mem, entry);

    mdb_memory_copy_destroy(&copy);
    OK(copy.data == NULL);
    EXPECT_EQ_INT(0, copy.alloc);
    mdb_memory_copy_destroy(&copy);
    mdb_memory_copy_destroy(NULL);

    return 0;
}

/* The windows are calculated with any points: of the memory or of a file */
DEF_TEST(windows)
{
    static const uint64_t times[] = {1000, 2000, 3000, 4000, 10000, 11000};
    static const double values[] = {1, 2, 4, 8, 16, 32};
    double v[12];
    uint8_t valid[2];

    for (size_t i = 0; i < 12; i++)
        v[i] = NAN;
    memset(valid, 0, sizeof(valid));

    /* windows of two seconds every second, from 0 to 11000 */
    EXPECT_EQ_INT(0, mdb_memory_windows(MQL_CF_SUM, 0, 6, times, values, NULL, 12, v, valid, 1000,
                                        0, 2000, 0, 0));
    OK(!is_valid(valid, 0));
    OK(isnan(v[0]));
    EXPECT_EQ_DOUBLE(1, v[1]);
    EXPECT_EQ_DOUBLE(3, v[2]);
    EXPECT_EQ_DOUBLE(6, v[3]);
    EXPECT_EQ_DOUBLE(12, v[4]);
    EXPECT_EQ_DOUBLE(8, v[5]);
    OK(!is_valid(valid, 6));
    OK(!is_valid(valid, 9));
    EXPECT_EQ_DOUBLE(16, v[10]);
    EXPECT_EQ_DOUBLE(48, v[11]);

    /* the point before the window, if it is not too old */
    for (size_t i = 0; i < 12; i++)
        v[i] = NAN;
    memset(valid, 0, sizeof(valid));
    EXPECT_EQ_INT(0, mdb_memory_windows(MQL_CF_DELTA, 0, 6, times, values, NULL, 12, v, valid, 1000,
                                        0, 1000, 5000, 0));
    OK(!is_valid(valid, 1));
    EXPECT_EQ_DOUBLE(1, v[2]);
    EXPECT_EQ_DOUBLE(2, v[3]);
    EXPECT_EQ_DOUBLE(4, v[4]);
    /* the point of 4000 is 5 seconds old when the window of 10000 starts */
    OK(!is_valid(valid, 10));
    EXPECT_EQ_DOUBLE(16, v[11]);

    /* no points, and no windows */
    memset(valid, 0, sizeof(valid));
    EXPECT_EQ_INT(0, mdb_memory_windows(MQL_CF_SUM, 0, 0, NULL, NULL, NULL, 12, v, valid, 1000, 0,
                                        2000, 0, 0));
    EXPECT_EQ_INT(0, valid[0]);
    EXPECT_EQ_INT(0, mdb_memory_windows(MQL_CF_SUM, 0, 6, times, values, NULL, 0, v, valid, 1000, 0,
                                        2000, 0, 0));

    return 0;
}

int main(void)
{
    RUN_TEST(blocks);
    RUN_TEST(types);
    RUN_TEST(memory);
    RUN_TEST(precision);
    RUN_TEST(duplicates);
    RUN_TEST(gaps);
    RUN_TEST(head);
    RUN_TEST(arguments);
    RUN_TEST(ring);
    RUN_TEST(duration);
    RUN_TEST(accepts);
    RUN_TEST(copy);
    RUN_TEST(windows);

    END_TEST;
}
