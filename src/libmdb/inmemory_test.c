// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "libmdb/inmemory.h"
#include "libmql/cfunction.h"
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

static mdb_point_value_t head_value(inmemory_t *mem, inmemory_entry_t *entry, size_t pos)
{
    uint64_t times[MDB_BLOCK_POINTS];
    mdb_point_value_t values[MDB_BLOCK_POINTS];

    if ((pos >= entry->head_num) || (inmemory_entry_head(mem, entry, times, values) != 0))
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
static int check_query(inmemory_t *mem, inmemory_entry_t *entry, size_t n,
                       const uint64_t *times, const double *values,
                       uint64_t start, size_t num, uint64_t step, uint64_t range)
{
    size_t first = n - inmemory_entry_points(entry);

    double *last = malloc(num * sizeof(*last));
    double *sum = malloc(num * sizeof(*sum));
    double *count = malloc(num * sizeof(*count));
    double *changes = malloc(num * sizeof(*changes));
    uint8_t *valid = malloc((num + 7) / 8);
    if ((last == NULL) || (sum == NULL) || (count == NULL) || (changes == NULL) ||
        (valid == NULL))
        return -1;

    int fails = 0;

    if (inmemory_fetch_range(mem, MQL_CF_SUM, 0, entry, num, sum, NULL, step, start, range,
                             0, 0) != 0)
        fails++;
    if (inmemory_fetch_range(mem, MQL_CF_COUNT, 0, entry, num, count, NULL, step, start, range,
                             0, 0) != 0)
        fails++;
    if (inmemory_fetch_range(mem, MQL_CF_CHANGES, 0, entry, num, changes, NULL, step, start,
                             range, 0, 0) != 0)
        fails++;
    if (inmemory_fetch_range(mem, MQL_CF_LAST, 0, entry, num, last, valid, step, start, range,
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

static int check_queries(inmemory_t *mem, inmemory_entry_t *entry, size_t n,
                         const uint64_t *times, const double *values)
{
    size_t first = n - inmemory_entry_points(entry);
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
    case MDB_VALUE_TYPE_BOOL:
        value.boolean = (rnd() % 3) == 0;
        *dvalue = value.boolean ? 1.0 : 0.0;
        break;
    case MDB_VALUE_TYPE_INFO:
        *dvalue = 1.0;
        break;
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
        for (int type = MDB_VALUE_TYPE_GAUGE_FLOAT64; type <= MDB_VALUE_TYPE_INFO; type++) {
            inmemory_t mem = {.length = lengths[l]};
            OK1(inmemory_init(&mem) == 0, "inmemory_init");

            inmemory_entry_t *entry = inmemory_entry_alloc(&mem, INTERVAL);
            OK1(entry != NULL, "inmemory_entry_alloc");

            int fails = 0;
            bool jitter = (type & 1) != 0;

            for (size_t i = 0; i < POINTS; i++) {
                times[i] = TIME_START + i * INTERVAL + (jitter ? (rnd() % 16) : 0);
                mdb_value_t value = test_value((mdb_value_type_t)type, i, &values[i]);
                if (inmemory_insert(&mem, entry, times[i], INTERVAL, value) != 0)
                    fails++;

                /* the points that are kept: all of them until there are
                 * length, and then never less */
                size_t points = inmemory_entry_points(entry);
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

                if ((i % 97) == 0)
                    fails += check_queries(&mem, entry, n, times, values);
            }

            fails += check_queries(&mem, entry, POINTS, times, values);
            OK1(fails == 0, "points of the entry");

            if (mem.length < POINTS) {
                OK1(entry->blocks_num > 0, "blocks");
                OK1(entry->blocks_num < mem.max_blocks, "blocks in the ring");
            }

            inmemory_entry_free(&mem, entry);
        }
    }

    return 0;
}

/* One hour of points every 5 seconds */
DEF_TEST(memory)
{
    inmemory_t mem = {.length = 720};
    OK(inmemory_init(&mem) == 0);
    EXPECT_EQ_INT(MDB_BLOCK_POINTS, mem.head_length);

    /* a counter of integers, with times in milliseconds with jitter */
    inmemory_entry_t *entry = inmemory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);

    uint64_t value = 123456789;
    for (size_t i = 0; i < 5000; i++) {
        value += 1000 + (rnd() % 64);
        OK1(inmemory_insert(&mem, entry, TIME_START + i * INTERVAL + (rnd() % 8), INTERVAL,
                            MDB_VALUE_COUNTER_UINT64(value)) == 0, "inmemory_insert");
    }

    size_t points = inmemory_entry_points(entry);
    size_t size = inmemory_entry_size(&mem, entry);
    printf("counter: %zu points in %zu bytes, %.2f bytes per point\n",
           points, size, (double)size / (double)points);
    OK(points >= 720);
    /* 16 bytes per point without compression */
    OK(size < (points * 16 / 3));
    inmemory_entry_free(&mem, entry);

    /* a gauge with two decimals that changes slowly, like a temperature */
    entry = inmemory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);
    long centi = 2150;
    for (size_t i = 0; i < 5000; i++) {
        centi += (long)(rnd() % 21) - 10;
        OK1(inmemory_insert(&mem, entry, TIME_START + i * INTERVAL + (rnd() % 8), INTERVAL,
                            MDB_VALUE_GAUGE_FLOAT64((double)centi / 100.0)) == 0,
            "inmemory_insert");
    }
    points = inmemory_entry_points(entry);
    size = inmemory_entry_size(&mem, entry);
    printf("gauge with decimals: %zu points in %zu bytes, %.2f bytes per point\n",
           points, size, (double)size / (double)points);
    OK(size < (points * 16 / 3));
    inmemory_entry_free(&mem, entry);

    /* a percentage with any value from 0.00 to 100.00 */
    entry = inmemory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);
    for (size_t i = 0; i < 5000; i++)
        OK1(inmemory_insert(&mem, entry, TIME_START + i * INTERVAL + (rnd() % 8), INTERVAL,
                            MDB_VALUE_GAUGE_FLOAT64((double)(rnd() % 10001) / 100.0)) == 0,
            "inmemory_insert");
    points = inmemory_entry_points(entry);
    size = inmemory_entry_size(&mem, entry);
    printf("percentage: %zu points in %zu bytes, %.2f bytes per point\n",
           points, size, (double)size / (double)points);
    OK(size < (points * 16 / 3));
    inmemory_entry_free(&mem, entry);

    /* a counter of seconds with milliseconds in a double */
    entry = inmemory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);
    uint64_t millis = 86400123;
    for (size_t i = 0; i < 5000; i++) {
        millis += 4000 + (rnd() % 1000);
        OK1(inmemory_insert(&mem, entry, TIME_START + i * INTERVAL + (rnd() % 8), INTERVAL,
                            MDB_VALUE_COUNTER_FLOAT64((double)millis / 1000.0)) == 0,
            "inmemory_insert");
    }
    points = inmemory_entry_points(entry);
    size = inmemory_entry_size(&mem, entry);
    printf("counter of seconds: %zu points in %zu bytes, %.2f bytes per point\n",
           points, size, (double)size / (double)points);
    OK(size < (points * 16 / 3));
    inmemory_entry_free(&mem, entry);

    /* doubles with any bits: without compression */
    entry = inmemory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);
    for (size_t i = 0; i < 5000; i++)
        OK1(inmemory_insert(&mem, entry, TIME_START + i * INTERVAL + (rnd() % 8), INTERVAL,
                            MDB_VALUE_GAUGE_FLOAT64((double)rnd() / 3.0)) == 0,
            "inmemory_insert");
    points = inmemory_entry_points(entry);
    size = inmemory_entry_size(&mem, entry);
    printf("doubles with any bits: %zu points in %zu bytes, %.2f bytes per point\n",
           points, size, (double)size / (double)points);
    OK(size < (points * 16));
    inmemory_entry_free(&mem, entry);

    /* a gauge that does not change, with regular times */
    entry = inmemory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);
    for (size_t i = 0; i < 5000; i++)
        OK1(inmemory_insert(&mem, entry, TIME_START + i * INTERVAL, INTERVAL,
                            MDB_VALUE_GAUGE_FLOAT64(0.5)) == 0, "inmemory_insert");

    points = inmemory_entry_points(entry);
    size = inmemory_entry_size(&mem, entry);
    printf("constant: %zu points in %zu bytes, %.2f bytes per point\n",
           points, size, (double)size / (double)points);
    OK(size < (points * 16 / 5));
    inmemory_entry_free(&mem, entry);

    return 0;
}

/* The integers of 64 bits are stored with all their bits */
DEF_TEST(precision)
{
    inmemory_t mem = {.length = 720};
    OK(inmemory_init(&mem) == 0);

    inmemory_entry_t *entry = inmemory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);

    uint64_t base = ((uint64_t)1 << 62) + 1;
    for (size_t i = 0; i <= MDB_BLOCK_POINTS; i++)
        OK1(inmemory_insert(&mem, entry, TIME_START + i * INTERVAL, INTERVAL,
                            MDB_VALUE_COUNTER_UINT64(base + i)) == 0, "inmemory_insert");

    EXPECT_EQ_INT(1, entry->blocks_num);
    EXPECT_EQ_INT(1, entry->head_num);
    EXPECT_EQ_UINT64(base + MDB_BLOCK_POINTS, head_value(&mem, entry, 0).uint64);

    mdb_block_t *block = inmemory_entry_blocks(&mem, entry)[entry->blocks_start];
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

    inmemory_entry_free(&mem, entry);

    return 0;
}

static double fetch_last(inmemory_t *mem, inmemory_entry_t *entry, uint64_t time)
{
    double value = NAN;
    if (inmemory_fetch(mem, MQL_CF_LAST, 0, entry, &value, 0, time, 1, 0) != 0)
        return -1;
    return value;
}

/* Points with the time of the last one, and older points */
DEF_TEST(duplicates)
{
    size_t lengths[] = {6, 720};

    for (size_t l = 0; l < 2; l++) {
        inmemory_t mem = {.length = lengths[l]};
        OK(inmemory_init(&mem) == 0);

        inmemory_entry_t *entry = inmemory_entry_alloc(&mem, INTERVAL);
        OK(entry != NULL);

        /* a head that is full is not sealed until there is a new point */
        size_t num = mem.head_length;
        for (size_t i = 0; i < num; i++)
            OK1(inmemory_insert(&mem, entry, TIME_START + i * INTERVAL, INTERVAL,
                                MDB_VALUE_GAUGE_FLOAT64((double)i)) == 0, "inmemory_insert");
        uint64_t last = TIME_START + (num - 1) * INTERVAL;

        EXPECT_EQ_INT(0, entry->blocks_num);
        EXPECT_EQ_INT(num, entry->head_num);

        /* the last value wins */
        OK(inmemory_insert(&mem, entry, last, INTERVAL, MDB_VALUE_GAUGE_FLOAT64(1000)) == 0);
        EXPECT_EQ_INT(num, inmemory_entry_points(entry));
        EXPECT_EQ_DOUBLE(1000, fetch_last(&mem, entry, last));

        /* also with another type */
        OK(inmemory_insert(&mem, entry, last, INTERVAL, MDB_VALUE_GAUGE_INT64(-7)) == 0);
        EXPECT_EQ_DOUBLE(-7, fetch_last(&mem, entry, last));
        /* the points of the other type are in a block */
        EXPECT_EQ_INT(num, inmemory_entry_points(entry));
        EXPECT_EQ_INT(1, entry->blocks_num);
        EXPECT_EQ_INT(1, entry->head_num);
        EXPECT_EQ_DOUBLE((double)(num - 2), fetch_last(&mem, entry, last - INTERVAL));

        /* an older point is ignored */
        size_t points = inmemory_entry_points(entry);
        OK(inmemory_insert(&mem, entry, last - 1, INTERVAL, MDB_VALUE_GAUGE_INT64(5)) == 0);
        OK(inmemory_insert(&mem, entry, TIME_START, INTERVAL, MDB_VALUE_GAUGE_INT64(5)) == 0);
        EXPECT_EQ_INT(points, inmemory_entry_points(entry));
        EXPECT_EQ_UINT64(last, entry->last_time);
        EXPECT_EQ_DOUBLE(-7, fetch_last(&mem, entry, last));

        OK(inmemory_insert(&mem, entry, last + 1, INTERVAL, MDB_VALUE_GAUGE_INT64(8)) == 0);
        EXPECT_EQ_INT(points + 1, inmemory_entry_points(entry));
        EXPECT_EQ_DOUBLE(8, fetch_last(&mem, entry, last + 1));
        EXPECT_EQ_DOUBLE(-7, fetch_last(&mem, entry, last));

        inmemory_entry_free(&mem, entry);
    }

    return 0;
}

/* Points far in time: the times of the head are of 32 bits */
DEF_TEST(gaps)
{
    uint64_t day = 86400000ULL;

    /* with blocks the head is sealed and no point is lost */
    inmemory_t mem = {.length = 720};
    OK(inmemory_init(&mem) == 0);
    inmemory_entry_t *entry = inmemory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);

    uint64_t time = TIME_START;
    for (size_t i = 0; i < 20; i++) {
        OK1(inmemory_insert(&mem, entry, time, INTERVAL,
                            MDB_VALUE_GAUGE_FLOAT64((double)i)) == 0, "inmemory_insert");
        OK1(fetch_last(&mem, entry, time) == (double)i, "last point");
        /* 20 days, and one time more than 2^32 milliseconds */
        time += (i == 10) ? (60 * day) : (20 * day);
    }
    EXPECT_EQ_INT(20, inmemory_entry_points(entry));
    OK(entry->blocks_num >= 6);
    EXPECT_EQ_DOUBLE(0, fetch_last(&mem, entry, TIME_START));
    EXPECT_EQ_DOUBLE(1, fetch_last(&mem, entry, TIME_START + 20 * day));
    EXPECT_EQ_DOUBLE(10, fetch_last(&mem, entry, TIME_START + 200 * day));
    EXPECT_EQ_DOUBLE(11, fetch_last(&mem, entry, TIME_START + 260 * day));
    inmemory_entry_free(&mem, entry);

    /* with few points: three of them fit in the 2^32 milliseconds of a block */
    mem = (inmemory_t){.length = 3};
    OK(inmemory_init(&mem) == 0);
    entry = inmemory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);

    time = TIME_START;
    for (size_t i = 0; i < 20; i++) {
        OK1(inmemory_insert(&mem, entry, time, INTERVAL,
                            MDB_VALUE_GAUGE_FLOAT64((double)i)) == 0, "inmemory_insert");
        OK1(fetch_last(&mem, entry, time) == (double)i, "last point");
        OK1(entry->head_num <= 3, "points of the head");
        if (i >= 2) {
            OK1(inmemory_entry_points(entry) >= 3, "points");
            OK1(inmemory_entry_points(entry) <= 6, "points");
            OK1(fetch_last(&mem, entry, time - 20 * day) == (double)(i - 1), "point before");
            OK1(fetch_last(&mem, entry, time - 40 * day) == (double)(i - 2), "oldest point");
        }
        time += 20 * day;
    }
    inmemory_entry_free(&mem, entry);

    return 0;
}

DEF_TEST(arguments)
{
    inmemory_t mem = {0};
    OK(inmemory_init(&mem) != 0);
    OK(inmemory_init(NULL) != 0);
    OK(inmemory_entry_alloc(&mem, INTERVAL) == NULL);

    mem.length = SIZE_MAX;
    OK(inmemory_init(&mem) == 0);
    OK(mem.length == INMEMORY_MAX_LENGTH);
    OK(mem.max_blocks <= UINT16_MAX);

    mem = (inmemory_t){.length = 720};
    OK(inmemory_init(&mem) == 0);
    inmemory_entry_t *entry = inmemory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);

    double value = 0;
    OK(inmemory_insert(NULL, entry, TIME_START, INTERVAL, MDB_VALUE_GAUGE_FLOAT64(1)) != 0);
    OK(inmemory_insert(&mem, NULL, TIME_START, INTERVAL, MDB_VALUE_GAUGE_FLOAT64(1)) != 0);
    OK(inmemory_insert(&mem, entry, TIME_START, INTERVAL,
                       (mdb_value_t){.type = MDB_VALUE_TYPE_INFO + 1}) != 0);
    EXPECT_EQ_INT(0, inmemory_entry_points(entry));

    /* an entry without points has no results */
    EXPECT_EQ_INT(0, inmemory_fetch(&mem, MQL_CF_LAST, 0, entry, &value, 0, TIME_START,
                                    INTERVAL, 0));
    OK(isnan(value));

    inmemory_entry_free(&mem, entry);
    inmemory_entry_free(&mem, NULL);

    return 0;
}

/* A series with points of several types: every type has its blocks, with
 * its native values, and no point is lost */
DEF_TEST(types)
{
    inmemory_t mem = {.length = 720};
    OK(inmemory_init(&mem) == 0);
    OK(mem.max_blocks >= 6);

    inmemory_entry_t *entry = inmemory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);

    uint64_t time = TIME_START;

    OK(inmemory_insert(&mem, entry, time, INTERVAL, MDB_VALUE_GAUGE_INT64(-5)) == 0);
    OK(inmemory_insert(&mem, entry, time + INTERVAL, INTERVAL, MDB_VALUE_GAUGE_INT64(7)) == 0);
    EXPECT_EQ_INT(MDB_VALUE_TYPE_GAUGE_INT64, entry->type);
    EXPECT_EQ_INT(0, entry->blocks_num);
    OK(head_value(&mem, entry, 0).int64 == -5);

    OK(inmemory_insert(&mem, entry, time + 2 * INTERVAL, INTERVAL,
                       MDB_VALUE_GAUGE_FLOAT64(0.5)) == 0);
    EXPECT_EQ_INT(MDB_VALUE_TYPE_GAUGE_FLOAT64, entry->type);
    EXPECT_EQ_INT(1, entry->blocks_num);
    EXPECT_EQ_INT(1, entry->head_num);
    EXPECT_EQ_INT(3, inmemory_entry_points(entry));
    EXPECT_EQ_DOUBLE(-5, fetch_last(&mem, entry, time));
    EXPECT_EQ_DOUBLE(7, fetch_last(&mem, entry, time + INTERVAL));
    EXPECT_EQ_DOUBLE(0.5, fetch_last(&mem, entry, time + 2 * INTERVAL));

    OK(inmemory_insert(&mem, entry, time + 3 * INTERVAL, INTERVAL,
                       MDB_VALUE_GAUGE_INT64(-9)) == 0);
    OK(inmemory_insert(&mem, entry, time + 4 * INTERVAL, INTERVAL,
                       MDB_VALUE_COUNTER_UINT64(1000)) == 0);
    OK(inmemory_insert(&mem, entry, time + 5 * INTERVAL, INTERVAL, MDB_VALUE_BOOL(true)) == 0);
    OK(inmemory_insert(&mem, entry, time + 6 * INTERVAL, INTERVAL, MDB_VALUE_INFO) == 0);
    OK(inmemory_insert(&mem, entry, time + 7 * INTERVAL, INTERVAL,
                       MDB_VALUE_COUNTER_FLOAT64(2.5)) == 0);
    EXPECT_EQ_INT(MDB_VALUE_TYPE_COUNTER_FLOAT64, entry->type);

    /* a block for every change of type */
    EXPECT_EQ_INT(8, inmemory_entry_points(entry));
    EXPECT_EQ_INT(6, entry->blocks_num);
    EXPECT_EQ_DOUBLE(-5, fetch_last(&mem, entry, time));
    EXPECT_EQ_DOUBLE(0.5, fetch_last(&mem, entry, time + 2 * INTERVAL));
    EXPECT_EQ_DOUBLE(-9, fetch_last(&mem, entry, time + 3 * INTERVAL));
    EXPECT_EQ_DOUBLE(1000, fetch_last(&mem, entry, time + 4 * INTERVAL));
    EXPECT_EQ_DOUBLE(1, fetch_last(&mem, entry, time + 5 * INTERVAL));
    EXPECT_EQ_DOUBLE(1, fetch_last(&mem, entry, time + 6 * INTERVAL));
    EXPECT_EQ_DOUBLE(2.5, fetch_last(&mem, entry, time + 7 * INTERVAL));

    double sum = 0;
    EXPECT_EQ_INT(0, inmemory_fetch(&mem, MQL_CF_SUM, 0, entry, &sum, 0, time + 7 * INTERVAL,
                                    100 * INTERVAL, 0));
    EXPECT_EQ_DOUBLE(-5 + 7 + 0.5 - 9 + 1000 + 1 + 1 + 2.5, sum);

    /* a type that changes in every point fills the ring of blocks with
     * blocks of one point: the oldest ones are freed, and there are less
     * points than the ones that are kept. The last points are always there. */
    for (size_t i = 8; i < 200; i++) {
        mdb_value_t value = (i & 1) ? MDB_VALUE_GAUGE_INT64((int64_t)i)
                                    : MDB_VALUE_GAUGE_FLOAT64((double)i);
        OK1(inmemory_insert(&mem, entry, time + i * INTERVAL, INTERVAL, value) == 0,
            "inmemory_insert");
        OK1(entry->blocks_num <= mem.max_blocks, "blocks in the ring");
        OK1(fetch_last(&mem, entry, time + i * INTERVAL) == (double)i, "last point");
        if (i > 8)
            OK1(fetch_last(&mem, entry, time + (i - 1) * INTERVAL) == (double)(i - 1),
                "point before");
    }
    EXPECT_EQ_INT(mem.max_blocks + 1, inmemory_entry_points(entry));

    inmemory_entry_free(&mem, entry);

    mem = (inmemory_t){.length = 720};
    OK(inmemory_init(&mem) == 0);
    entry = inmemory_entry_alloc(&mem, INTERVAL);
    OK(entry != NULL);

    uint64_t big = ((uint64_t)1 << 62) + 1;
    OK(inmemory_insert(&mem, entry, time, INTERVAL, MDB_VALUE_COUNTER_UINT64(big)) == 0);
    OK(inmemory_insert(&mem, entry, time + INTERVAL, INTERVAL,
                       MDB_VALUE_COUNTER_FLOAT64(0.5)) == 0);
    OK(inmemory_insert(&mem, entry, time + 2 * INTERVAL, INTERVAL,
                       MDB_VALUE_COUNTER_UINT64(big + 2)) == 0);
    EXPECT_EQ_INT(3, inmemory_entry_points(entry));
    EXPECT_EQ_INT(2, entry->blocks_num);
    EXPECT_EQ_INT(MDB_VALUE_TYPE_COUNTER_UINT64, entry->type);
    EXPECT_EQ_UINT64(big + 2, head_value(&mem, entry, 0).uint64);

    mdb_block_t **blocks = inmemory_entry_blocks(&mem, entry);
    mdb_point_value_t value = {0};
    EXPECT_EQ_INT(MDB_VALUE_TYPE_COUNTER_UINT64, blocks[0]->type);
    EXPECT_EQ_INT(0, mdb_block_decode(blocks[0], NULL, &value));
    EXPECT_EQ_UINT64(big, value.uint64);
    EXPECT_EQ_INT(MDB_VALUE_TYPE_COUNTER_FLOAT64, blocks[1]->type);
    EXPECT_EQ_DOUBLE(0.5, fetch_last(&mem, entry, time + INTERVAL));

    inmemory_entry_free(&mem, entry);

    return 0;
}

/* The head has the same points, in less bytes */
DEF_TEST(head)
{
    inmemory_t mem = {.length = 720};
    OK(inmemory_init(&mem) == 0);

    /* the points of the head, and of a block, are half of the ones that
     * are kept, with a minimum and a maximum */
    static const size_t lengths[][2] = {{1, 16}, {6, 16}, {32, 16}, {33, 16}, {64, 32}, {100, 50},
                                        {255, 127}, {256, 128}, {720, 128}, {100000, 128}};
    for (size_t i = 0; i < (sizeof(lengths) / sizeof(lengths[0])); i++) {
        inmemory_t other = {.length = lengths[i][0]};
        OK1(inmemory_init(&other) == 0, "inmemory_init");
        OK1(other.head_length == lengths[i][1], "points of the head");
        OK1((other.max_blocks - 2) * other.head_length >= other.length, "blocks");
        OK1(other.max_blocks <= UINT16_MAX, "blocks");
    }

    uint64_t times[MDB_BLOCK_POINTS];
    mdb_point_value_t values[MDB_BLOCK_POINTS];

    for (int type = MDB_VALUE_TYPE_GAUGE_FLOAT64; type <= MDB_VALUE_TYPE_INFO; type++) {
        inmemory_entry_t *entry = inmemory_entry_alloc(&mem, INTERVAL);
        OK1(entry != NULL, "inmemory_entry_alloc");

        size_t empty_size = inmemory_entry_size(&mem, entry);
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
            case MDB_VALUE_TYPE_BOOL:
                value.boolean = (rnd() & 1) != 0;
                break;
            default:
                break;
            }
            memcpy(&bits, &value.uint64, sizeof(bits));
            if (type == MDB_VALUE_TYPE_BOOL)
                bits = value.boolean ? 1 : 0;
            if (type == MDB_VALUE_TYPE_INFO)
                bits = 1;

            uint64_t time = TIME_START + i * INTERVAL + (rnd() % 16);
            if (i == 100)
                time += 3600000; /* a gap of an hour */
            if (i > 100)
                time += 3600000;
            times[i] = time;
            values[i].uint64 = bits;

            if (inmemory_insert(&mem, entry, time, INTERVAL, value) != 0)
                fails++;

            /* all the points until now, with all their bits */
            uint64_t htimes[MDB_BLOCK_POINTS];
            mdb_point_value_t hvalues[MDB_BLOCK_POINTS];
            if ((entry->head_num != (i + 1)) ||
                (inmemory_entry_head(&mem, entry, htimes, hvalues) != 0) ||
                (memcmp(times, htimes, (i + 1) * sizeof(*times)) != 0) ||
                (memcmp(values, hvalues, (i + 1) * sizeof(*values)) != 0))
                fails++;
        }

        OK1(fails == 0, "points of the head");
        EXPECT_EQ_INT(0, entry->blocks_num);

        OK1(entry->head_used <= entry->head_size, "bytes of the head");
        OK1(inmemory_entry_size(&mem, entry) == (empty_size + entry->head_size),
            "size of the entry");
        /* less than 12 bytes per point: its time in 4 bytes and its value */
        OK1(entry->head_size < (MDB_BLOCK_POINTS * 12), "size of the head");
        printf("head of type %d: %d bytes used of %d, %.2f bytes per point\n", type,
               (int)entry->head_used, (int)entry->head_size,
               (double)entry->head_used / MDB_BLOCK_POINTS);

        /* the next point seals them */
        OK1(inmemory_insert(&mem, entry, times[MDB_BLOCK_POINTS - 1] + INTERVAL, INTERVAL,
                            (mdb_value_t){.type = (mdb_value_type_t)type}) == 0,
            "inmemory_insert");
        EXPECT_EQ_INT(1, entry->blocks_num);
        EXPECT_EQ_INT(1, entry->head_num);

        mdb_block_t *block = inmemory_entry_blocks(&mem, entry)[entry->blocks_start];
        uint64_t btimes[MDB_BLOCK_POINTS];
        mdb_point_value_t bvalues[MDB_BLOCK_POINTS];
        OK1(mdb_block_decode(block, btimes, bvalues) == 0, "mdb_block_decode");
        OK1(memcmp(times, btimes, sizeof(times)) == 0, "times of the block");
        OK1(memcmp(values, bvalues, sizeof(values)) == 0, "values of the block");

        inmemory_entry_free(&mem, entry);
    }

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

    END_TEST;
}
