// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "libmdb/block.h"
#include "libtest/testing.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TIME_START 1577836800123ULL

static uint64_t rnd_state = 0x9e3779b97f4a7c15ULL;

static uint64_t rnd(void)
{
    rnd_state ^= rnd_state << 13;
    rnd_state ^= rnd_state >> 7;
    rnd_state ^= rnd_state << 17;
    return rnd_state;
}

/* Builds a block and checks that it has the same points, with all their bits.
 * The block is returned to check its sizes, NULL if something fails. */
static mdb_block_t *roundtrip(mdb_value_type_t type, size_t num, const uint64_t *times,
                              const mdb_point_value_t *values)
{
    mdb_block_t *block = mdb_block_encode(type, num, times, values);
    if (block == NULL)
        return NULL;

    uint64_t *dtimes = malloc(num * sizeof(*dtimes));
    mdb_point_value_t *dvalues = malloc(num * sizeof(*dvalues));
    double *doubles = malloc(num * sizeof(*doubles));
    /* a copy with the exact size, to find with the sanitizers a read after it */
    mdb_block_t *copy = malloc(mdb_block_size(block));
    bool ok = (dtimes != NULL) && (dvalues != NULL) && (doubles != NULL) && (copy != NULL);

    if (ok) {
        memcpy(copy, block, mdb_block_size(block));

        ok = (block->num == num) && (block->type == type) && (block->time == times[0]) &&
             (mdb_block_last_time(block) == times[num - 1]);
    }

    if (ok)
        ok = mdb_block_decode(copy, dtimes, dvalues) == 0;
    if (ok)
        ok = memcmp(times, dtimes, num * sizeof(*times)) == 0;
    for (size_t i = 0; ok && (i < num); i++) {
        switch (type) {
        case MDB_VALUE_TYPE_INFO:
            ok = dvalues[i].uint64 == 1;
            break;
        default:
            ok = dvalues[i].uint64 == values[i].uint64;
            break;
        }
    }

    /* only the times, only the values and the values as doubles */
    if (ok) {
        memset(dtimes, 0, num * sizeof(*dtimes));
        ok = mdb_block_decode(copy, dtimes, NULL) == 0;
    }
    if (ok)
        ok = memcmp(times, dtimes, num * sizeof(*times)) == 0;
    if (ok)
        ok = mdb_block_decode(copy, NULL, dvalues) == 0;
    if (ok)
        ok = mdb_block_decode_double(copy, NULL, doubles) == 0;
    if (ok)
        ok = mdb_block_decode_double(copy, dtimes, doubles) == 0;
    for (size_t i = 0; ok && (i < num); i++) {
        double expect = mdb_point_value_double(type, dvalues[i]);
        ok = memcmp(&expect, &doubles[i], sizeof(expect)) == 0;
    }

    free(dtimes);
    free(dvalues);
    free(doubles);
    free(copy);

    if (!ok) {
        free(block);
        return NULL;
    }

    return block;
}

static void regular_times(uint64_t *times, size_t num, uint64_t interval)
{
    for (size_t i = 0; i < num; i++)
        times[i] = TIME_START + i * interval;
}

DEF_TEST(header)
{
    /* the header of every block: it is paid by its points */
    EXPECT_EQ_INT(20, offsetof(mdb_block_t, data));

    return 0;
}

DEF_TEST(counter_uint64)
{
    uint64_t times[MDB_BLOCK_POINTS];
    mdb_point_value_t values[MDB_BLOCK_POINTS];

    regular_times(times, MDB_BLOCK_POINTS, 5000);

    /* over 2^53 a double does not have all the integers: the block does */
    uint64_t value = ((uint64_t)1 << 60) + 1;
    for (size_t i = 0; i < MDB_BLOCK_POINTS; i++) {
        value += 1000 + (rnd() % 16);
        values[i].uint64 = value;
    }

    mdb_block_t *block = roundtrip(MDB_VALUE_TYPE_COUNTER_UINT64, MDB_BLOCK_POINTS,
                                   times, values);
    OK(block != NULL);
    EXPECT_EQ_INT(MDB_CODEC_VALUE_INT, block->codec);
    EXPECT_EQ_INT(MDB_CODEC_INT_CONST_DELTA, block->data[0]);
    EXPECT_EQ_INT(4, block->time_size);
    EXPECT_EQ_INT(MDB_CODEC_INT_DELTA_FOR, block->data[block->time_size]);
    OK(block->value_size <= (13 + (127 * 4 + 7) / 8));
    EXPECT_EQ_UINT64(TIME_START, block->time);
    EXPECT_EQ_UINT64(127 * 5000, block->span);
    /* 16 bytes per point without compression */
    OK(mdb_block_size(block) < (MDB_BLOCK_POINTS * 16 / 15));
    free(block);

    /* a counter that does not change */
    for (size_t i = 0; i < MDB_BLOCK_POINTS; i++)
        values[i].uint64 = 12345;
    block = roundtrip(MDB_VALUE_TYPE_COUNTER_UINT64, MDB_BLOCK_POINTS, times, values);
    OK(block != NULL);
    EXPECT_EQ_INT(MDB_CODEC_INT_CONST, block->data[block->time_size]);
    EXPECT_EQ_INT(20 + 4 + 4, mdb_block_size(block));
    free(block);

    /* one point */
    block = roundtrip(MDB_VALUE_TYPE_COUNTER_UINT64, 1, times, values);
    OK(block != NULL);
    EXPECT_EQ_UINT64(0, block->span);
    free(block);

    return 0;
}

DEF_TEST(gauge_int64)
{
    uint64_t times[MDB_BLOCK_POINTS];
    mdb_point_value_t values[MDB_BLOCK_POINTS];

    /* times in milliseconds with jitter */
    for (size_t i = 0; i < MDB_BLOCK_POINTS; i++)
        times[i] = TIME_START + i * 5000 + (rnd() % 8);

    for (size_t i = 0; i < MDB_BLOCK_POINTS; i++)
        values[i].int64 = (int64_t)(rnd() % 200) - 100;

    mdb_block_t *block = roundtrip(MDB_VALUE_TYPE_GAUGE_INT64, MDB_BLOCK_POINTS,
                                   times, values);
    OK(block != NULL);
    EXPECT_EQ_INT(MDB_CODEC_VALUE_INT, block->codec);
    EXPECT_EQ_INT(MDB_CODEC_INT_DELTA_FOR, block->data[0]);
    OK(block->time_size <= (6 + (127 * 4 + 7) / 8));
    EXPECT_EQ_INT(MDB_CODEC_INT_FOR, block->data[block->time_size]);
    EXPECT_EQ_INT(1 + 2 + 1 + MDB_BLOCK_POINTS, block->value_size);
    free(block);

    /* the limits of the type */
    for (size_t i = 0; i < MDB_BLOCK_POINTS; i++)
        values[i].int64 = (i & 1) ? INT64_MIN : INT64_MAX;
    values[5].int64 = 0;
    values[6].int64 = -1;
    block = roundtrip(MDB_VALUE_TYPE_GAUGE_INT64, MDB_BLOCK_POINTS, times, values);
    OK(block != NULL);
    free(block);

    /* the values as doubles keep their sign */
    values[0].int64 = -42;
    values[1].int64 = 42;
    block = mdb_block_encode(MDB_VALUE_TYPE_GAUGE_INT64, 2, times, values);
    OK(block != NULL);
    double doubles[2];
    EXPECT_EQ_INT(0, mdb_block_decode_double(block, NULL, doubles));
    EXPECT_EQ_DOUBLE(-42.0, doubles[0]);
    EXPECT_EQ_DOUBLE(42.0, doubles[1]);
    free(block);

    return 0;
}

DEF_TEST(float64)
{
    uint64_t times[MDB_BLOCK_POINTS];
    mdb_point_value_t values[MDB_BLOCK_POINTS];

    regular_times(times, MDB_BLOCK_POINTS, 5000);

    /* doubles with all their bits different: without compression */
    for (size_t i = 0; i < MDB_BLOCK_POINTS; i++)
        values[i].uint64 = rnd();
    values[0].float64 = NAN;
    values[1].float64 = INFINITY;
    values[2].float64 = -INFINITY;
    values[3].float64 = -0.0;
    values[4].float64 = 0.0;
    values[5].float64 = 5e-324;

    mdb_block_t *block = roundtrip(MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_BLOCK_POINTS,
                                   times, values);
    OK(block != NULL);
    EXPECT_EQ_INT(MDB_CODEC_VALUE_FLOAT_RAW, block->codec);
    EXPECT_EQ_INT(MDB_BLOCK_POINTS * 8, block->value_size);

    double doubles[MDB_BLOCK_POINTS];
    EXPECT_EQ_INT(0, mdb_block_decode_double(block, NULL, doubles));
    OK(isnan(doubles[0]));
    OK(isinf(doubles[1]) && (doubles[1] > 0));
    OK(isinf(doubles[2]) && (doubles[2] < 0));
    OK((doubles[3] == 0.0) && signbit(doubles[3]));
    OK((doubles[4] == 0.0) && !signbit(doubles[4]));
    free(block);

    /* a double that does not change is one integer: its 64 bits or, if it
     * was a decimal number, its digits */
    for (size_t i = 0; i < MDB_BLOCK_POINTS; i++)
        values[i].float64 = 0.25;
    block = roundtrip(MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_BLOCK_POINTS, times, values);
    OK(block != NULL);
    EXPECT_EQ_INT(MDB_CODEC_VALUE_ALP, block->codec);
    EXPECT_EQ_INT(3 + 2, block->value_size);
    free(block);

    for (size_t i = 0; i < MDB_BLOCK_POINTS; i++)
        values[i].float64 = M_PI;
    block = roundtrip(MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_BLOCK_POINTS, times, values);
    OK(block != NULL);
    EXPECT_EQ_INT(MDB_CODEC_VALUE_INT, block->codec);
    EXPECT_EQ_INT(MDB_CODEC_INT_CONST, block->data[block->time_size]);
    OK(block->value_size <= 11);
    free(block);

    for (size_t i = 0; i < MDB_BLOCK_POINTS; i++)
        values[i].float64 = NAN;
    block = roundtrip(MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_BLOCK_POINTS, times, values);
    OK(block != NULL);
    EXPECT_EQ_INT(MDB_CODEC_VALUE_INT, block->codec);
    free(block);

    return 0;
}

/* The doubles that were decimal numbers */
DEF_TEST(alp)
{
    uint64_t times[MDB_BLOCK_POINTS];
    mdb_point_value_t values[MDB_BLOCK_POINTS];
    double doubles[MDB_BLOCK_POINTS];

    regular_times(times, MDB_BLOCK_POINTS, 5000);

    /* a gauge with two decimals, from 0.00 to 99.99: 14 bits per point */
    for (size_t i = 0; i < MDB_BLOCK_POINTS; i++)
        values[i].float64 = (double)(rnd() % 10000) / 100.0;
    mdb_block_t *block = roundtrip(MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_BLOCK_POINTS,
                                   times, values);
    OK(block != NULL);
    EXPECT_EQ_INT(MDB_CODEC_VALUE_ALP, block->codec);
    EXPECT_EQ_INT(2, block->data[block->time_size]);
    EXPECT_EQ_INT(0, block->data[block->time_size + 1]);
    EXPECT_EQ_INT(0, block->data[block->time_size + 2]);
    OK(block->value_size <= (3 + 4 + (MDB_BLOCK_POINTS * 14 + 7) / 8));
    EXPECT_EQ_INT(0, mdb_block_decode_double(block, NULL, doubles));
    EXPECT_EQ_DOUBLE(values[0].float64, doubles[0]);
    EXPECT_EQ_DOUBLE(values[MDB_BLOCK_POINTS - 1].float64, doubles[MDB_BLOCK_POINTS - 1]);
    free(block);

    /* a gauge that changes slowly: the deltas of its digits */
    double value = 21.5;
    for (size_t i = 0; i < MDB_BLOCK_POINTS; i++) {
        value = (double)(lround(value * 10.0) + (long)(rnd() % 5) - 2) / 10.0;
        values[i].float64 = value;
    }
    block = roundtrip(MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_BLOCK_POINTS, times, values);
    OK(block != NULL);
    EXPECT_EQ_INT(MDB_CODEC_VALUE_ALP, block->codec);
    EXPECT_EQ_INT(MDB_CODEC_INT_DELTA_FOR, block->data[block->time_size + 3]);
    EXPECT_EQ_INT(1, block->data[block->time_size]);
    OK(block->value_size <= (3 + 6 + (127 * 3 + 7) / 8));
    free(block);

    /* a counter with integers in doubles */
    value = 1e9;
    for (size_t i = 0; i < MDB_BLOCK_POINTS; i++) {
        value += (double)(100 + (rnd() % 8));
        values[i].float64 = value;
    }
    block = roundtrip(MDB_VALUE_TYPE_COUNTER_FLOAT64, MDB_BLOCK_POINTS, times, values);
    OK(block != NULL);
    EXPECT_EQ_INT(MDB_CODEC_VALUE_ALP, block->codec);
    EXPECT_EQ_INT(MDB_CODEC_INT_DELTA_FOR, block->data[block->time_size + 3]);
    EXPECT_EQ_INT(0, block->data[block->time_size]);
    OK(block->value_size <= (3 + 9 + (127 * 3 + 7) / 8));
    free(block);

    /* a counter of seconds with milliseconds */
    uint64_t millis = 86400123;
    for (size_t i = 0; i < MDB_BLOCK_POINTS; i++) {
        millis += 4900 + (rnd() % 200);
        values[i].float64 = (double)millis / 1000.0;
    }
    block = roundtrip(MDB_VALUE_TYPE_COUNTER_FLOAT64, MDB_BLOCK_POINTS, times, values);
    OK(block != NULL);
    EXPECT_EQ_INT(MDB_CODEC_VALUE_ALP, block->codec);
    EXPECT_EQ_INT(3, block->data[block->time_size]);
    OK(block->value_size <= (3 + 9 + (127 * 8 + 7) / 8));
    free(block);

    /* some doubles that are not decimal numbers are exceptions, with all
     * their bits */
    for (size_t i = 0; i < MDB_BLOCK_POINTS; i++)
        values[i].float64 = (double)(rnd() % 1000) / 10.0;
    values[0].float64 = NAN;
    values[1].float64 = -0.0;
    values[50].float64 = INFINITY;
    values[51].float64 = -INFINITY;
    values[100].float64 = M_PI;
    values[127].float64 = 1e300;
    block = roundtrip(MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_BLOCK_POINTS, times, values);
    OK(block != NULL);
    EXPECT_EQ_INT(MDB_CODEC_VALUE_ALP, block->codec);
    EXPECT_EQ_INT(1, block->data[block->time_size]);
    EXPECT_EQ_INT(6, block->data[block->time_size + 1]);
    OK(block->value_size <= (3 + 4 + (MDB_BLOCK_POINTS * 10 + 7) / 8 + 6 * 10));
    EXPECT_EQ_INT(0, mdb_block_decode_double(block, NULL, doubles));
    OK(isnan(doubles[0]));
    OK((doubles[1] == 0.0) && signbit(doubles[1]));
    OK(isinf(doubles[50]) && (doubles[50] > 0));
    OK(doubles[100] == M_PI);
    OK(doubles[127] == 1e300);
    free(block);

    /* negative numbers, zeros and one point */
    for (size_t i = 0; i < MDB_BLOCK_POINTS; i++)
        values[i].float64 = ((double)(rnd() % 2000) - 1000.0) / 1000.0;
    values[3].float64 = 0.0;
    block = roundtrip(MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_BLOCK_POINTS, times, values);
    OK(block != NULL);
    EXPECT_EQ_INT(MDB_CODEC_VALUE_ALP, block->codec);
    free(block);

    values[0].float64 = 0.1;
    block = roundtrip(MDB_VALUE_TYPE_GAUGE_FLOAT64, 1, times, values);
    OK(block != NULL);
    EXPECT_EQ_INT(MDB_CODEC_VALUE_ALP, block->codec);
    free(block);

    /* a block of doubles with an encoding that is not valid */
    for (size_t i = 0; i < 16; i++)
        values[i].float64 = (double)i / 4.0;
    values[5].float64 = NAN;
    block = mdb_block_encode(MDB_VALUE_TYPE_GAUGE_FLOAT64, 16, times, values);
    OK(block != NULL);
    EXPECT_EQ_INT(MDB_CODEC_VALUE_ALP, block->codec);
    uint8_t *data = block->data + block->time_size;
    mdb_point_value_t dvalues[16];
    EXPECT_EQ_INT(0, mdb_block_decode(block, NULL, dvalues));

    data[0] = 19; /* exponent */
    EXPECT_EQ_INT(EINVAL, mdb_block_decode(block, NULL, dvalues));
    data[0] = 2;
    EXPECT_EQ_INT(0, mdb_block_decode(block, NULL, dvalues));
    data[1] = 2; /* exceptions */
    EXPECT_EQ_INT(EINVAL, mdb_block_decode(block, NULL, dvalues));
    data[1] = 16;
    EXPECT_EQ_INT(EINVAL, mdb_block_decode(block, NULL, dvalues));
    data[1] = 1;
    data[block->value_size - 10] = 16; /* position of the exception */
    EXPECT_EQ_INT(EINVAL, mdb_block_decode(block, NULL, dvalues));
    data[block->value_size - 10] = 5;
    block->value_size--;
    EXPECT_EQ_INT(EINVAL, mdb_block_decode(block, NULL, dvalues));
    block->value_size++;
    EXPECT_EQ_INT(0, mdb_block_decode(block, NULL, dvalues));
    block->type = MDB_VALUE_TYPE_GAUGE_INT64;
    EXPECT_EQ_INT(EINVAL, mdb_block_decode(block, NULL, dvalues));
    free(block);

    return 0;
}

/* Any double, with any number of points: the same bits */
DEF_TEST(alp_random)
{
    enum { POINTS = 300 };
    static uint64_t times[POINTS];
    static mdb_point_value_t values[POINTS];
    int fails = 0;
    size_t alp = 0;

    regular_times(times, POINTS, 5000);

    for (size_t round = 0; round < 3000; round++) {
        size_t num = 1 + (rnd() % POINTS);
        int decimals = (int)(rnd() % 19);
        double scale = pow(10.0, decimals);
        uint64_t range = (uint64_t)1 << (rnd() % 60);
        unsigned int odd = (unsigned int)(rnd() % 4);
        double value = 0;

        for (size_t i = 0; i < num; i++) {
            double delta = (double)(int64_t)(rnd() % range) / scale;
            switch (round % 4) {
            case 0: /* gauge */
                value = (rnd() & 1) ? delta : -delta;
                break;
            case 1: /* counter */
                value += delta;
                break;
            case 2: /* from text, like the ones of most of the plugins */
                value = strtod("0", NULL) + delta;
                {
                    char buf[64];
                    snprintf(buf, sizeof(buf), "%.*f", decimals > 15 ? 15 : decimals, value);
                    value = strtod(buf, NULL);
                }
                break;
            default: /* any bits */
                value = 0;
                break;
            }
            values[i].float64 = value;
            if ((round % 4) == 3)
                values[i].uint64 = rnd();
            /* some exceptions */
            if ((odd == 0) && ((rnd() % 16) == 0))
                values[i].uint64 = rnd();
            if ((odd == 1) && ((rnd() % 16) == 0))
                values[i].float64 = (rnd() & 1) ? NAN : -0.0;
        }

        mdb_block_t *block = roundtrip(MDB_VALUE_TYPE_GAUGE_FLOAT64, num, times, values);
        if (block == NULL) {
            fails++;
            continue;
        }
        /* never more than the doubles without compression */
        if (block->value_size > (num * 8))
            fails++;
        if (block->codec == MDB_CODEC_VALUE_ALP)
            alp++;
        free(block);
    }

    EXPECT_EQ_INT(0, fails);
    /* one of every four blocks has any bits, and the numbers of some of the
     * other ones have more digits than a double */
    printf("blocks with ALP: %zu of 3000\n", alp);
    OK(alp > 1200);

    return 0;
}

DEF_TEST(info)
{
    uint64_t times[MDB_BLOCK_POINTS];

    regular_times(times, MDB_BLOCK_POINTS, 60000);

    mdb_block_t *block = roundtrip(MDB_VALUE_TYPE_INFO, MDB_BLOCK_POINTS, times, NULL);
    OK(block != NULL);
    EXPECT_EQ_INT(MDB_CODEC_VALUE_NONE, block->codec);
    EXPECT_EQ_INT(0, block->value_size);
    EXPECT_EQ_INT(20 + 5, mdb_block_size(block));

    double doubles[MDB_BLOCK_POINTS];
    EXPECT_EQ_INT(0, mdb_block_decode_double(block, NULL, doubles));
    EXPECT_EQ_DOUBLE(1.0, doubles[0]);
    EXPECT_EQ_DOUBLE(1.0, doubles[MDB_BLOCK_POINTS - 1]);
    free(block);

    return 0;
}

DEF_TEST(limits)
{
    static uint64_t times[MDB_BLOCK_MAX_POINTS + 1];
    static mdb_point_value_t values[MDB_BLOCK_MAX_POINTS + 1];

    /* the biggest block, with nothing to compress */
    uint64_t time = TIME_START;
    for (size_t i = 0; i <= MDB_BLOCK_MAX_POINTS; i++) {
        time += 1 + (rnd() % 1000);
        times[i] = time;
        values[i].uint64 = rnd();
    }

    mdb_block_t *block = roundtrip(MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_BLOCK_MAX_POINTS,
                                   times, values);
    OK(block != NULL);
    free(block);
    block = roundtrip(MDB_VALUE_TYPE_COUNTER_UINT64, MDB_BLOCK_MAX_POINTS, times, values);
    OK(block != NULL);
    free(block);

    errno = 0;
    OK(mdb_block_encode(MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_BLOCK_MAX_POINTS + 1,
                        times, values) == NULL);
    EXPECT_EQ_INT(EINVAL, errno);
    OK(mdb_block_encode(MDB_VALUE_TYPE_GAUGE_FLOAT64, 0, times, values) == NULL);
    OK(mdb_block_encode(MDB_VALUE_TYPE_GAUGE_FLOAT64, 2, NULL, values) == NULL);
    OK(mdb_block_encode(MDB_VALUE_TYPE_GAUGE_FLOAT64, 2, times, NULL) == NULL);
    OK(mdb_block_encode((mdb_value_type_t)(MDB_VALUE_TYPE_STATE_SET + 1), 2, times, values) == NULL);

    /* the times must grow */
    times[0] = TIME_START;
    times[1] = TIME_START;
    OK(mdb_block_encode(MDB_VALUE_TYPE_GAUGE_INT64, 2, times, values) == NULL);
    times[1] = TIME_START - 1;
    OK(mdb_block_encode(MDB_VALUE_TYPE_GAUGE_INT64, 2, times, values) == NULL);

    /* the last time is less than 2^32 milliseconds after the first one */
    times[1] = TIME_START + UINT32_MAX;
    block = roundtrip(MDB_VALUE_TYPE_GAUGE_INT64, 2, times, values);
    OK(block != NULL);
    EXPECT_EQ_UINT64(UINT32_MAX, block->span);
    free(block);
    times[1] = TIME_START + UINT32_MAX + 1ULL;
    errno = 0;
    OK(mdb_block_encode(MDB_VALUE_TYPE_GAUGE_INT64, 2, times, values) == NULL);
    EXPECT_EQ_INT(EINVAL, errno);

    /* times near the limits of 64 bits */
    times[0] = UINT64_MAX - 10;
    times[1] = UINT64_MAX;
    block = roundtrip(MDB_VALUE_TYPE_GAUGE_INT64, 2, times, values);
    OK(block != NULL);
    free(block);
    times[0] = 0;
    times[1] = 1;
    block = roundtrip(MDB_VALUE_TYPE_GAUGE_INT64, 2, times, values);
    OK(block != NULL);
    free(block);

    return 0;
}

DEF_TEST(invalid)
{
    uint64_t times[16];
    uint64_t dtimes[16];
    mdb_point_value_t values[16];
    mdb_point_value_t dvalues[16];

    regular_times(times, 16, 5000);
    for (size_t i = 0; i < 16; i++)
        values[i].uint64 = i & 1;

    mdb_block_t *block = mdb_block_encode(MDB_VALUE_TYPE_COUNTER_UINT64, 16, times, values);
    OK(block != NULL);
    EXPECT_EQ_INT(MDB_CODEC_VALUE_INT, block->codec);
    EXPECT_EQ_INT(0, mdb_block_decode(block, dtimes, dvalues));
    EXPECT_EQ_INT(EINVAL, mdb_block_decode(NULL, dtimes, dvalues));

    mdb_block_t saved = *block;

    block->num = 0;
    EXPECT_EQ_INT(EINVAL, mdb_block_decode(block, dtimes, dvalues));
    *block = saved;

    /* the span is not the one of the times */
    block->span++;
    EXPECT_EQ_INT(EINVAL, mdb_block_decode(block, dtimes, NULL));
    EXPECT_EQ_INT(0, mdb_block_decode(block, NULL, dvalues));
    *block = saved;

    /* a type and an encoding that do not exist, or that are not for the other */
    block->type = MDB_VALUE_TYPE_STATE_SET + 1;
    EXPECT_EQ_INT(EINVAL, mdb_block_decode(block, dtimes, dvalues));
    *block = saved;
    block->codec = MDB_CODEC_VALUE_ALP + 1;
    EXPECT_EQ_INT(EINVAL, mdb_block_decode(block, dtimes, dvalues));
    block->codec = MDB_CODEC_VALUE_ALP;
    EXPECT_EQ_INT(EINVAL, mdb_block_decode(block, dtimes, dvalues));
    block->codec = MDB_CODEC_VALUE_FLOAT_RAW;
    EXPECT_EQ_INT(EINVAL, mdb_block_decode(block, dtimes, dvalues));
    block->codec = MDB_CODEC_VALUE_NONE;
    EXPECT_EQ_INT(EINVAL, mdb_block_decode(block, dtimes, dvalues));
    *block = saved;
    /* an info has no values */
    block->type = MDB_VALUE_TYPE_INFO;
    EXPECT_EQ_INT(EINVAL, mdb_block_decode(block, dtimes, dvalues));
    *block = saved;
    /* the integers of a counter are the ones of any type that has them */
    block->type = MDB_VALUE_TYPE_STATE_SET;
    EXPECT_EQ_INT(0, mdb_block_decode(block, dtimes, dvalues));
    *block = saved;

    /* sizes that are not the ones of the points */
    block->value_size--;
    EXPECT_EQ_INT(EINVAL, mdb_block_decode(block, dtimes, dvalues));
    *block = saved;
    block->time_size--;
    EXPECT_EQ_INT(EINVAL, mdb_block_decode(block, dtimes, NULL));
    *block = saved;

    EXPECT_EQ_INT(0, mdb_block_decode(block, dtimes, dvalues));
    free(block);

    return 0;
}

/* Size and hash of the blocks of the test of the bytes */
#define BYTES_TOTAL 312148ULL
#define BYTES_HASH 0x37338b617a18eddeULL

#define BYTES_HASH_INIT 0xcbf29ce484222325ULL

/* FNV-1a of 64 bits */
static uint64_t bytes_hash(uint64_t hash, const uint8_t *data, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        hash ^= data[i];
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

static uint64_t bytes_hash_uint64(uint64_t hash, uint64_t value)
{
    uint8_t bytes[8];
    for (size_t i = 0; i < 8; i++)
        bytes[i] = (uint8_t)(value >> (8 * i));
    return bytes_hash(hash, bytes, sizeof(bytes));
}

static uint64_t bytes_rnd(uint64_t *state)
{
    *state ^= *state << 13;
    *state ^= *state >> 7;
    *state ^= *state << 17;
    return *state;
}

/* The bytes of the times and of the values of a block are part of the
 * format of the files: the same points always have the same ones. The
 * expected ones are the ones that the first version of the encoders wrote:
 * when the boolean type and its bitmap were removed and the types and the
 * encodings got their numbers of now, the blocks of the other types were
 * checked to have the bytes of before. */
DEF_TEST(bytes)
{
    static uint64_t times[MDB_BLOCK_MAX_POINTS];
    static mdb_point_value_t values[MDB_BLOCK_MAX_POINTS];
    static const size_t nums[] = {1, 2, 3, 7, 16, 31, 64, 127, 128, 129, 500, 1024,
                                  MDB_BLOCK_MAX_POINTS};

    uint64_t state = 0x2545f4914f6cdd1dULL;
    uint64_t hash = BYTES_HASH_INIT;
    size_t total = 0;
    size_t codecs[MDB_CODEC_VALUE_ALP + 1] = {0};
    int fails = 0;

    for (int type = MDB_VALUE_TYPE_GAUGE_FLOAT64; type <= MDB_VALUE_TYPE_STATE_SET; type++) {
        for (size_t l = 0; l < (sizeof(nums) / sizeof(nums[0])); l++) {
            size_t num = nums[l];

            for (int kind = 0; kind < 6; kind++) {
                /* regular times, times with jitter and times with gaps */
                uint64_t time = TIME_START + (bytes_rnd(&state) % 1000);
                for (size_t i = 0; i < num; i++) {
                    times[i] = time;
                    time += 5000;
                    if ((kind % 3) == 1)
                        time += bytes_rnd(&state) % 16;
                    if (((kind % 3) == 2) && ((bytes_rnd(&state) % 40) == 0))
                        time += 5000 * (1 + (bytes_rnd(&state) % 4));
                }

                /* one after the other: the order of two calls in the same
                 * expression is the one of the compiler */
                uint64_t counter = bytes_rnd(&state);
                counter >>= bytes_rnd(&state) % 64;
                long centi = 2150;
                for (size_t i = 0; i < num; i++) {
                    uint64_t r = bytes_rnd(&state);
                    switch (type) {
                    case MDB_VALUE_TYPE_GAUGE_FLOAT64:
                        if (kind < 2) {
                            /* decimal numbers */
                            centi += (long)(r % 21) - 10;
                            values[i].float64 = (double)centi / 100.0;
                        } else if (kind < 4) {
                            /* decimal numbers, and some values that are not */
                            values[i].float64 = (r % 17) == 0 ? (double)r / 3.0
                                                              : (double)(r % 100000) / 1000.0;
                            if ((r % 97) == 0)
                                values[i].float64 = NAN;
                        } else if (kind == 4) {
                            /* any bits */
                            values[i].uint64 = r;
                        } else {
                            values[i].float64 = 0.5;
                        }
                        break;
                    case MDB_VALUE_TYPE_COUNTER_FLOAT64:
                        counter += 4000 + (r % 1000);
                        values[i].float64 = (double)(counter % 1000000000000ULL) /
                                            (kind < 3 ? 1000.0 : 1.0);
                        break;
                    case MDB_VALUE_TYPE_GAUGE_INT64:
                        values[i].int64 = kind < 3 ? (int64_t)(r % 2000) - 1000
                                                   : (int64_t)(r >> (kind * 9));
                        if (kind == 5)
                            values[i].int64 = -42;
                        break;
                    case MDB_VALUE_TYPE_COUNTER_UINT64:
                        counter += kind == 5 ? 0 : (1000 + (r % (kind < 3 ? 64 : 100000)));
                        if ((kind == 4) && ((r % 50) == 0))
                            counter = r % 1000; /* a reset */
                        values[i].uint64 = counter;
                        break;
                    case MDB_VALUE_TYPE_STATE_SET:
                        /* a mask of more or less states, that changes few
                         * times or never */
                        if ((i == 0) || ((kind < 5) && ((r % (kind < 3 ? 7 : 60)) == 0)))
                            counter = (r >> 4) & ((UINT64_C(1) << (4 + kind * 11)) - 1);
                        values[i].uint64 = counter;
                        break;
                    default:
                        values[i].uint64 = 0;
                        break;
                    }
                }

                mdb_block_t *block = mdb_block_encode((mdb_value_type_t)type, num, times, values);
                if ((block == NULL) || (block->codec > MDB_CODEC_VALUE_ALP)) {
                    fails++;
                    free(block);
                    continue;
                }

                codecs[block->codec]++;
                total += (size_t)block->time_size + block->value_size;

                hash = bytes_hash_uint64(hash, block->time);
                hash = bytes_hash_uint64(hash, block->span);
                hash = bytes_hash_uint64(hash, block->num);
                hash = bytes_hash_uint64(hash, block->time_size);
                hash = bytes_hash_uint64(hash, block->value_size);
                hash = bytes_hash_uint64(hash, block->type);
                hash = bytes_hash_uint64(hash, block->codec);
                hash = bytes_hash(hash, block->data,
                                  (size_t)block->time_size + block->value_size);

                free(block);
            }
        }
    }

    EXPECT_EQ_INT(0, fails);
    /* all the encodings of the values are in the blocks */
    for (int codec = 0; codec <= MDB_CODEC_VALUE_ALP; codec++)
        OK1(codecs[codec] > 0, "blocks of every encoding");

    if (getenv("TEST_DEBUG") != NULL) {
        printf("bytes: %zu bytes, hash 0x%016" PRIx64 "\n", total, hash);
        for (int codec = 0; codec <= MDB_CODEC_VALUE_ALP; codec++)
            printf("bytes: encoding %d: %zu blocks\n", codec, codecs[codec]);
    }

    /* The doubles of the test, and the ones that ALP stores as integers,
     * are calculated with the arithmetic of the machine: with another one
     * than IEEE 754 in double precision, like the x87 one, they are other
     * doubles. A machine always reads the blocks that it wrote. */
#if defined(FLT_EVAL_METHOD) && (FLT_EVAL_METHOD == 0)
    EXPECT_EQ_UINT64(BYTES_TOTAL, total);
    EXPECT_EQ_UINT64(BYTES_HASH, hash);
#endif

    return 0;
}

int main(void)
{
    RUN_TEST(bytes);
    RUN_TEST(header);
    RUN_TEST(counter_uint64);
    RUN_TEST(gauge_int64);
    RUN_TEST(float64);
    RUN_TEST(alp);
    RUN_TEST(alp_random);
    RUN_TEST(info);
    RUN_TEST(limits);
    RUN_TEST(invalid);

    END_TEST;
}
