// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "libmdb/codec.h"
#include "libmdb/varint.h"
#include "libmdb/test/sweep.h"
#include "libtest/testing.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define MAX_POINTS 1024

#define CODEC_INT_LAST MDB_CODEC_INT_DELTA_PFOR

/* Size and hash of the sequences of the test of the bytes */
#define BYTES_TOTAL 11476186ULL
#define BYTES_HASH 0xc56d542781da1575ULL

static uint64_t rnd_state = 0x9e3779b97f4a7c15ULL;

static uint64_t rnd(void)
{
    rnd_state ^= rnd_state << 13;
    rnd_state ^= rnd_state >> 7;
    rnd_state ^= rnd_state << 17;
    return rnd_state;
}

/* Encodes and decodes the sequence, and checks the limits of both buffers.
 * Returns the size of the encoded sequence, 0 if something fails. */
static size_t roundtrip(const uint64_t *in, size_t n, int *codec)
{
    size_t bound = mdb_codec_int_bound(n);
    if (bound == 0)
        return 0;

    uint8_t *buf = malloc(bound);
    uint8_t *copy = malloc(bound);
    uint64_t *out = malloc((n + 1) * sizeof(*out));
    if ((buf == NULL) || (copy == NULL) || (out == NULL)) {
        free(buf);
        free(copy);
        free(out);
        return 0;
    }

    size_t result = 0;

    size_t size = mdb_codec_int_encode(in, n, buf, bound);
    if ((size == 0) || (size > bound))
        goto error;

    if (codec != NULL)
        *codec = buf[0];

    /* a buffer with the exact size is enough, one byte less is not */
    if (mdb_codec_int_encode(in, n, copy, size) != size)
        goto error;
    if (memcmp(buf, copy, size) != 0)
        goto error;
    if (mdb_codec_int_encode(in, n, copy, size - 1) != 0)
        goto error;

    out[n] = 0x5a5a5a5a5a5a5a5aULL;
    if (mdb_codec_int_decode(buf, size, out, n) != size)
        goto error;
    if (out[n] != 0x5a5a5a5a5a5a5a5aULL)
        goto error;
    if ((n > 0) && (memcmp(in, out, n * sizeof(*in)) != 0))
        goto error;

    /* a sequence that is not complete is not decoded: the copy has the exact
     * size to find with the sanitizers a read after its end */
    for (size_t i = 0; i < size; i++) {
        uint8_t *part = malloc(i == 0 ? 1 : i);
        if (part == NULL)
            goto error;
        memcpy(part, buf, i);
        size_t status = mdb_codec_int_decode(part, i, out, n);
        free(part);
        if (status != 0)
            goto error;
    }

    result = size;

error:
    free(buf);
    free(copy);
    free(out);
    return result;
}

DEF_TEST(empty)
{
    int codec = -1;
    uint64_t value = 0;

    EXPECT_EQ_INT(1, roundtrip(&value, 0, &codec));
    EXPECT_EQ_INT(MDB_CODEC_INT_RAW, codec);

    uint8_t buf[16];
    EXPECT_EQ_INT(1, mdb_codec_int_encode(NULL, 0, buf, sizeof(buf)));
    EXPECT_EQ_INT(1, mdb_codec_int_decode(buf, 1, NULL, 0));

    EXPECT_EQ_INT(0, mdb_codec_int_encode(&value, 1, NULL, 0));
    EXPECT_EQ_INT(0, mdb_codec_int_encode(NULL, 1, buf, sizeof(buf)));
    EXPECT_EQ_INT(0, mdb_codec_int_decode(NULL, 1, &value, 1));
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, 0, &value, 1));
    EXPECT_EQ_INT(0, mdb_codec_int_bound(SIZE_MAX));
    EXPECT_EQ_INT(0, mdb_codec_int_encode(&value, SIZE_MAX, buf, sizeof(buf)));
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, 1, &value, SIZE_MAX));

    return 0;
}

DEF_TEST(constant)
{
    uint64_t in[MAX_POINTS];
    int codec = -1;

    uint64_t values[] = {0, 1, 42, (uint64_t)-1, (uint64_t)INT64_MIN, INT64_MAX,
                         1577836800000ULL};
    for (size_t i = 0; i < (sizeof(values) / sizeof(values[0])); i++) {
        for (size_t j = 0; j < MAX_POINTS; j++)
            in[j] = values[i];

        size_t size = roundtrip(in, MAX_POINTS, &codec);
        OK(size > 0);
        OK(size <= 11);
        EXPECT_EQ_INT(MDB_CODEC_INT_CONST, codec);

        OK(roundtrip(in, 1, &codec) > 0);
        OK(roundtrip(in, 2, &codec) > 0);
        EXPECT_EQ_INT(MDB_CODEC_INT_CONST, codec);
    }

    /* small values in one byte */
    in[0] = 0;
    EXPECT_EQ_INT(2, roundtrip(in, 1, &codec));
    in[0] = (uint64_t)-1;
    EXPECT_EQ_INT(2, roundtrip(in, 1, &codec));

    return 0;
}

DEF_TEST(timestamps)
{
    uint64_t in[MAX_POINTS];
    int codec = -1;

    /* a regular series in milliseconds does not need bits per point */
    for (size_t i = 0; i < 128; i++)
        in[i] = 1577836800000ULL + i * 5000;
    size_t size = roundtrip(in, 128, &codec);
    OK(size > 0);
    OK(size <= 10);
    EXPECT_EQ_INT(MDB_CODEC_INT_CONST_DELTA, codec);

    OK(roundtrip(in, 2, &codec) > 0);
    EXPECT_EQ_INT(MDB_CODEC_INT_CONST_DELTA, codec);

    /* going back */
    for (size_t i = 0; i < 128; i++)
        in[i] = 1577836800000ULL - i * 5000;
    OK(roundtrip(in, 128, &codec) > 0);
    EXPECT_EQ_INT(MDB_CODEC_INT_CONST_DELTA, codec);

    /* with a jitter of +-3 milliseconds: 3 bits per point */
    for (size_t i = 0; i < 128; i++)
        in[i] = 1577836800000ULL + i * 5000 + (rnd() % 7);
    for (size_t i = 0; i < 128; i++)
        in[i] -= 3;
    size = roundtrip(in, 128, &codec);
    OK(size > 0);
    OK(size <= (10 + (127 * 4 + 7) / 8));
    EXPECT_EQ_INT(MDB_CODEC_INT_DELTA_FOR, codec);

    /* a point that is lost: a delta that is constant, in no bits, with one
     * exception. It is less than three runs of deltas. */
    for (size_t i = 0; i < 128; i++)
        in[i] = 1577836800000ULL + (i < 64 ? i : i + 1) * 5000;
    size = roundtrip(in, 128, &codec);
    OK(size > 0);
    EXPECT_EQ_INT(1 + 6 + 1 + 2 + 1 + (1 + 2), size);
    EXPECT_EQ_INT(MDB_CODEC_INT_DELTA_PFOR, codec);

    /* two points that are lost one after the other, three times: three
     * exceptions with the same delta */
    for (size_t i = 0; i < 128; i++)
        in[i] = 1577836800000ULL + (i + 2 * (i / 40)) * 5000;
    size = roundtrip(in, 128, &codec);
    OK(size > 0);
    EXPECT_EQ_INT(1 + 6 + 1 + 2 + 1 + 3 * (1 + 3), size);
    EXPECT_EQ_INT(MDB_CODEC_INT_DELTA_PFOR, codec);

    return 0;
}

DEF_TEST(counters)
{
    uint64_t in[MAX_POINTS];
    int codec = -1;

    /* a counter with a rate that changes a little */
    uint64_t value = 123456789012ULL;
    for (size_t i = 0; i < 128; i++) {
        value += 1000 + (rnd() % 16);
        in[i] = value;
    }
    size_t size = roundtrip(in, 128, &codec);
    OK(size > 0);
    OK(size <= (12 + (127 * 4 + 7) / 8));
    EXPECT_EQ_INT(MDB_CODEC_INT_DELTA_FOR, codec);

    /* a counter with a rate that grows: the deltas of the deltas are small */
    value = 0;
    uint64_t rate = 1000000;
    for (size_t i = 0; i < 128; i++) {
        rate += 5000 + (rnd() % 4);
        value += rate;
        in[i] = value;
    }
    size = roundtrip(in, 128, &codec);
    OK(size > 0);
    OK(size <= (16 + (126 * 2 + 7) / 8));
    EXPECT_EQ_INT(MDB_CODEC_INT_DELTA2_FOR, codec);

    /* a counter that is reset */
    value = 1000000;
    for (size_t i = 0; i < 128; i++) {
        if (i == 100)
            value = 0;
        value += 10 + (rnd() % 4);
        in[i] = value;
    }
    OK(roundtrip(in, 128, &codec) > 0);

    /* a counter that wraps */
    value = UINT64_MAX - 640;
    for (size_t i = 0; i < 128; i++) {
        value += 10 + (rnd() % 4);
        in[i] = value;
    }
    size = roundtrip(in, 128, &codec);
    OK(size > 0);
    OK(size <= (12 + (127 * 2 + 7) / 8));
    EXPECT_EQ_INT(MDB_CODEC_INT_DELTA_FOR, codec);

    return 0;
}

DEF_TEST(gauges)
{
    uint64_t in[MAX_POINTS];
    int codec = -1;

    /* around zero: the base is the minimum as a signed integer */
    for (size_t i = 0; i < 128; i++)
        in[i] = (uint64_t)((int64_t)(rnd() % 16) - 8);
    size_t size = roundtrip(in, 128, &codec);
    OK(size > 0);
    OK(size <= (3 + (128 * 4 + 7) / 8));
    EXPECT_EQ_INT(MDB_CODEC_INT_FOR, codec);

    /* around 2^63: the base is the minimum as an unsigned integer */
    for (size_t i = 0; i < 128; i++)
        in[i] = ((uint64_t)1 << 63) + (rnd() % 16) - 8;
    size = roundtrip(in, 128, &codec);
    OK(size > 0);
    OK(size <= (12 + (128 * 4 + 7) / 8));
    EXPECT_EQ_INT(MDB_CODEC_INT_FOR, codec);

    /* a big value far from zero */
    for (size_t i = 0; i < 128; i++)
        in[i] = 8589934592ULL + (rnd() % 256);
    size = roundtrip(in, 128, &codec);
    OK(size > 0);
    OK(size <= (7 + 128));
    EXPECT_EQ_INT(MDB_CODEC_INT_FOR, codec);

    /* nothing to compress */
    for (size_t i = 0; i < 128; i++)
        in[i] = rnd();
    in[0] = 0;
    in[1] = UINT64_MAX;
    in[2] = (uint64_t)INT64_MIN;
    in[3] = INT64_MAX;
    size = roundtrip(in, 128, &codec);
    OK(size > (128 * 8 - 16));
    OK(size <= (1 + 128 * 8));

    /* one big value: its 8 bytes are less than the integer of variable length */
    in[0] = UINT64_MAX / 3;
    EXPECT_EQ_INT(1 + 8, roundtrip(in, 1, &codec));
    EXPECT_EQ_INT(MDB_CODEC_INT_RAW, codec);

    return 0;
}

DEF_TEST(runs)
{
    uint64_t in[MAX_POINTS];
    uint64_t out[MAX_POINTS];
    uint8_t buf[64];
    int codec = -1;

    /* a state that changes few times */
    for (size_t i = 0; i < 128; i++)
        in[i] = i < 40 ? 3 : (i < 100 ? 7 : 3);
    EXPECT_EQ_INT(1 + 3 * 2, roundtrip(in, 128, &codec));
    EXPECT_EQ_INT(MDB_CODEC_INT_RLE, codec);

    /* big values that change a little: the runs have the difference */
    for (size_t i = 0; i < 128; i++)
        in[i] = 17179869184ULL + (i / 50) * 4096;
    EXPECT_EQ_INT(1 + (6 + 1) + 2 * (2 + 1), roundtrip(in, 128, &codec));
    EXPECT_EQ_INT(MDB_CODEC_INT_RLE, codec);

    /* negative values and the limits of 64 bits */
    for (size_t i = 0; i < 128; i++)
        in[i] = i < 30 ? (uint64_t)-5 : (i < 60 ? UINT64_MAX / 2 : (i < 90 ? 0 : UINT64_MAX));
    OK(roundtrip(in, 128, &codec) > 0);
    EXPECT_EQ_INT(MDB_CODEC_INT_RLE, codec);

    /* runs with more values than the ones of a byte */
    for (size_t i = 0; i < MAX_POINTS; i++)
        in[i] = i < 1000 ? 1000000 : 2000000;
    EXPECT_EQ_INT(1 + (3 + 2) + (3 + 1), roundtrip(in, MAX_POINTS, &codec));
    EXPECT_EQ_INT(MDB_CODEC_INT_RLE, codec);

    /* a counter with a rate that changes two times, and that stops */
    uint64_t value = 5000000000ULL;
    for (size_t i = 0; i < 128; i++) {
        value += i < 50 ? 1500 : (i < 90 ? 0 : 40);
        in[i] = value;
    }
    EXPECT_EQ_INT(1 + 5 + (2 + 1) + (2 + 1) + (1 + 1), roundtrip(in, 128, &codec));
    EXPECT_EQ_INT(MDB_CODEC_INT_DELTA_RLE, codec);

    /* a counter that is reset */
    for (size_t i = 0; i < 128; i++)
        in[i] = (i < 100 ? 1000000 + i : i - 100) * 10;
    /* a delta that is constant with one exception, the reset: it is less
     * than the three runs of the delta, the reset and the delta */
    size_t size = roundtrip(in, 128, &codec);
    EXPECT_EQ_INT(1 + 4 + 1 + 1 + 1 + (1 + 4), size);
    EXPECT_EQ_INT(MDB_CODEC_INT_DELTA_PFOR, codec);

    /* without runs they are not used */
    for (size_t i = 0; i < 128; i++)
        in[i] = 1000 + (i & 1);
    OK(roundtrip(in, 128, &codec) > 0);
    EXPECT_EQ_INT(MDB_CODEC_INT_FOR, codec);

    /* random runs */
    int fails = 0;
    for (size_t round = 0; round < 2000; round++) {
        size_t n = 1 + (rnd() % MAX_POINTS);
        uint64_t mask = ((uint64_t)1 << (rnd() % 64)) - 1;
        bool deltas = (round & 1) != 0;
        uint64_t run_value = rnd() & mask;
        value = rnd();
        for (size_t i = 0; i < n; i++) {
            if ((rnd() % 20) == 0)
                run_value = rnd() & mask;
            value = deltas ? value + run_value : run_value;
            in[i] = value;
        }
        if (roundtrip(in, n, &codec) == 0)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);

    /* runs that are not valid: with no values, or with more values than
     * the ones of the sequence */
    buf[0] = MDB_CODEC_INT_RLE;
    buf[1] = 2; /* value 1 */
    buf[2] = 16;
    EXPECT_EQ_INT(3, mdb_codec_int_decode(buf, 3, out, 16));
    EXPECT_EQ_UINT64(1, out[0]);
    EXPECT_EQ_UINT64(1, out[15]);
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, 3, out, 15));
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, 3, out, 17));
    EXPECT_EQ_INT(1, mdb_codec_int_decode(buf, 3, out, 0));
    buf[2] = 0;
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, 3, out, 16));

    buf[0] = MDB_CODEC_INT_DELTA_RLE;
    buf[1] = 20; /* first 10 */
    buf[2] = 4;  /* delta 2 */
    buf[3] = 15;
    EXPECT_EQ_INT(4, mdb_codec_int_decode(buf, 4, out, 16));
    EXPECT_EQ_UINT64(10, out[0]);
    EXPECT_EQ_UINT64(12, out[1]);
    EXPECT_EQ_UINT64(40, out[15]);
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, 4, out, 15));
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, 4, out, 17));
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, 4, out, 0));
    EXPECT_EQ_INT(2, mdb_codec_int_decode(buf, 4, out, 1));
    EXPECT_EQ_UINT64(10, out[0]);

    return 0;
}

/* Deltas that fit in few bits, but some of them */
DEF_TEST(exceptions)
{
    uint64_t in[MAX_POINTS];
    uint64_t out[MAX_POINTS];
    uint8_t buf[64];
    int codec = -1;

    /* timestamps with a jitter of +-3 milliseconds and a point that is lost:
     * 4 bits per point and one exception, not the 13 bits of the interval */
    for (size_t i = 0; i < 128; i++)
        in[i] = 1577836800000ULL + (i < 64 ? i : i + 1) * 5000 + (rnd() % 7);
    size_t size = roundtrip(in, 128, &codec);
    OK(size > 0);
    EXPECT_EQ_INT(MDB_CODEC_INT_DELTA_PFOR, codec);
    OK(size <= (1 + 6 + 1 + 2 + 1 + (127 * 4 + 7) / 8 + (1 + 3)));

    /* a counter with a rate that changes and that is reset */
    uint64_t value = 987654321000ULL;
    for (size_t i = 0; i < 128; i++) {
        if (i == 77)
            value = 0;
        value += 1000 + (rnd() % 32);
        in[i] = value;
    }
    size = roundtrip(in, 128, &codec);
    OK(size > 0);
    EXPECT_EQ_INT(MDB_CODEC_INT_DELTA_PFOR, codec);
    OK(size <= (1 + 6 + 1 + 2 + 1 + (127 * 5 + 7) / 8 + (1 + 6)));

    /* a gauge with peaks: exceptions of both signs, also the first and the
     * last deltas */
    for (size_t i = 0; i < 128; i++)
        in[i] = 500 + (rnd() % 8);
    in[1] = 90000000;
    in[60] = 70000;
    in[61] = 80000;
    in[127] = 0;
    size = roundtrip(in, 128, &codec);
    OK(size > 0);
    EXPECT_EQ_INT(MDB_CODEC_INT_DELTA_PFOR, codec);
    OK(size <= (1 + 2 + 1 + 1 + 1 + (127 * 4 + 7) / 8 + 6 * (1 + 4)));

    /* without exceptions it is not used */
    for (size_t i = 0; i < 128; i++)
        in[i] = 1577836800000ULL + i * 5000 + (rnd() % 7);
    OK(roundtrip(in, 128, &codec) > 0);
    EXPECT_EQ_INT(MDB_CODEC_INT_DELTA_FOR, codec);

    /* nor when most of the deltas are exceptions */
    for (size_t i = 0; i < 128; i++)
        in[i] = rnd();
    OK(roundtrip(in, 128, &codec) > 0);
    OK(codec != MDB_CODEC_INT_DELTA_PFOR);

    /* few values */
    in[0] = 1000;
    in[1] = 1010;
    in[2] = 1020;
    in[3] = 99999999;
    OK(roundtrip(in, 4, &codec) > 0);
    in[2] = 99999999;
    OK(roundtrip(in, 3, &codec) > 0);

    /* random deltas with random exceptions */
    int fails = 0;
    size_t used = 0;
    for (size_t round = 0; round < 4000; round++) {
        size_t n = 1 + (rnd() % MAX_POINTS);
        uint64_t mask = ((uint64_t)1 << (rnd() % 40)) - 1;
        uint64_t big = ((uint64_t)1 << (1 + (rnd() % 63))) - 1;
        uint64_t odds = 2 + (rnd() % 200);
        uint64_t step = rnd() & mask;
        value = rnd();
        for (size_t i = 0; i < n; i++) {
            value += step + (rnd() & mask);
            if ((rnd() % odds) == 0)
                value += (rnd() & 1) ? (rnd() & big) : (uint64_t)-(rnd() & big);
            in[i] = value;
        }
        /* The test only encodes the first ones. All of them are made: the
         * tests after this one have the same random numbers. */
        if (!SWEEP && (round >= 300))
            continue;
        if (roundtrip(in, n, &codec) == 0)
            fails++;
        if (codec == MDB_CODEC_INT_DELTA_PFOR)
            used++;
    }
    EXPECT_EQ_INT(0, fails);
    printf("sequences with exceptions: %zu of %d\n", used, SWEEP_NUM(4000, 300));
    OK(used > (size_t)SWEEP_NUM(1000, 75));

    /* a sequence by hand: first 100, one exception, base 10, width 0,
     * and the exception in the second delta with 1000 more */
    buf[0] = MDB_CODEC_INT_DELTA_PFOR;
    buf[1] = 200; /* first 100: zigzag 200 in two bytes */
    buf[2] = 1;
    buf[3] = 1;   /* exceptions */
    buf[4] = 20;  /* base 10 */
    buf[5] = 0;   /* width */
    buf[6] = 1;   /* deltas before the exception */
    buf[7] = 0xd0; /* 1000: zigzag 2000 in two bytes */
    buf[8] = 0x0f;
    EXPECT_EQ_INT(9, mdb_codec_int_decode(buf, 9, out, 4));
    EXPECT_EQ_UINT64(100, out[0]);
    EXPECT_EQ_UINT64(110, out[1]);
    EXPECT_EQ_UINT64(1120, out[2]);
    EXPECT_EQ_UINT64(1130, out[3]);
    EXPECT_EQ_INT(9, mdb_codec_int_decode(buf, 9, out, 3));
    EXPECT_EQ_UINT64(1120, out[2]);

    /* the exception after the last delta */
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, 9, out, 2));
    buf[6] = 3;
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, 9, out, 4));
    buf[6] = 2;
    EXPECT_EQ_INT(9, mdb_codec_int_decode(buf, 9, out, 4));
    EXPECT_EQ_UINT64(120, out[2]);
    EXPECT_EQ_UINT64(1130, out[3]);
    /* more exceptions than deltas, and exceptions that are not there */
    buf[3] = 4;
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, 9, out, 4));
    buf[3] = 2;
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, 9, out, 4));
    buf[3] = 0;
    EXPECT_EQ_INT(6, mdb_codec_int_decode(buf, 9, out, 4));
    EXPECT_EQ_UINT64(130, out[3]);
    /* without deltas */
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, 9, out, 1));
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, 9, out, 0));

    return 0;
}

static uint64_t dbl_bits(double value)
{
    uint64_t bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

/* Encodes the points one by one and decodes them. Returns the bytes of all
 * of them, 0 if something fails. */
static size_t stream_roundtrip(mdb_codec_stream_kind_t kind, const uint64_t *times,
                               const uint64_t *values, size_t n)
{
    uint8_t *buf = malloc(n * MDB_CODEC_STREAM_MAX_SIZE);
    if (buf == NULL)
        return 0;

    mdb_codec_stream_t state = {.time = times[0]};
    size_t size = 0;
    for (size_t i = 0; i < n; i++) {
        size_t len = mdb_codec_stream_encode(&state, kind, times[i], values[i], buf + size);
        if ((len == 0) || (len > MDB_CODEC_STREAM_MAX_SIZE)) {
            free(buf);
            return 0;
        }
        size += len;
    }

    /* a copy with the exact size, to find a read after it */
    uint8_t *copy = malloc(size);
    if (copy == NULL) {
        free(buf);
        return 0;
    }
    memcpy(copy, buf, size);
    free(buf);

    bool ok = true;
    state = (mdb_codec_stream_t){.time = times[0]};
    size_t pos = 0;
    for (size_t i = 0; ok && (i < n); i++) {
        uint64_t time = 0;
        uint64_t value = 0;

        /* a point that is not complete is not decoded */
        mdb_codec_stream_t saved = state;
        size_t len = mdb_codec_stream_decode(&state, kind, copy + pos, size - pos,
                                             &time, &value);
        if ((len == 0) || (time != times[i]))
            ok = false;
        else if ((kind != MDB_CODEC_STREAM_NONE) && (value != values[i]))
            ok = false;
        for (size_t j = 0; ok && (j < len); j++) {
            mdb_codec_stream_t part = saved;
            uint8_t *bytes = malloc(j == 0 ? 1 : j);
            if (bytes == NULL)
                return 0;
            memcpy(bytes, copy + pos, j);
            if (mdb_codec_stream_decode(&part, kind, bytes, j, &time, &value) != 0)
                ok = false;
            free(bytes);
        }
        pos += len;
    }
    if (pos != size)
        ok = false;

    free(copy);
    return ok ? size : 0;
}

/* The points that are encoded one by one */
DEF_TEST(stream)
{
    enum { POINTS = 128 };
    uint64_t times[POINTS];
    uint64_t values[POINTS];

    /* regular times and a value that does not change: a byte per point,
     * after the first one */
    for (size_t i = 0; i < POINTS; i++) {
        times[i] = 1577836800000ULL + i * 5000;
        values[i] = 12345;
    }
    /* the first point has its value in 2 bytes and the second one its
     * delta of time in 2 bytes */
    EXPECT_EQ_INT((1 + 2) + (1 + 2) + (POINTS - 2),
                  stream_roundtrip(MDB_CODEC_STREAM_DELTA, times, values, POINTS));
    /* no value */
    EXPECT_EQ_INT(2 + POINTS, stream_roundtrip(MDB_CODEC_STREAM_NONE, times, values, POINTS));

    /* times with jitter: a byte more */
    for (size_t i = 0; i < POINTS; i++)
        times[i] = 1577836800000ULL + i * 5000 + (rnd() % 16);
    size_t size = stream_roundtrip(MDB_CODEC_STREAM_DELTA, times, values, POINTS);
    OK(size > 0);
    OK(size <= (2 * POINTS + 5));

    /* a counter with a rate that changes a little: a byte for its value */
    uint64_t value = 987654321000ULL;
    for (size_t i = 0; i < POINTS; i++) {
        value += 100000 + (rnd() % 32);
        values[i] = value;
    }
    size = stream_roundtrip(MDB_CODEC_STREAM_DELTA2, times, values, POINTS);
    OK(size > 0);
    OK(size <= (3 * POINTS + 12));
    /* with the delta they are three */
    OK(stream_roundtrip(MDB_CODEC_STREAM_DELTA, times, values, POINTS) > (4 * POINTS));

    /* a gauge with two decimals that changes slowly: a byte for its value */
    long centi = 2150;
    for (size_t i = 0; i < POINTS; i++) {
        centi += (long)(rnd() % 21) - 10;
        values[i] = dbl_bits((double)centi / 100.0);
    }
    size = stream_roundtrip(MDB_CODEC_STREAM_FLOAT, times, values, POINTS);
    OK(size > 0);
    OK(size <= (3 * POINTS + 8));

    /* a double that does not change, decimal or not */
    for (size_t i = 0; i < POINTS; i++)
        values[i] = dbl_bits(0.25);
    size = stream_roundtrip(MDB_CODEC_STREAM_FLOAT, times, values, POINTS);
    OK(size > 0);
    OK(size <= (2 * POINTS + 4));
    for (size_t i = 0; i < POINTS; i++)
        values[i] = dbl_bits(1.0 / 3.0);
    size = stream_roundtrip(MDB_CODEC_STREAM_FLOAT, times, values, POINTS);
    OK(size > 0);
    OK(size <= (2 * POINTS + 8));

    /* doubles with more decimals every time, and then one that is not a
     * decimal number: NaN, the infinites and -0.0 with all their bits */
    double doubles[] = {1.0, 2.5, 2.25, 100.0, 0.125, -7.0625, 1e15, 0.001, 3.0, NAN, 0.5, -0.0,
                        0.0, INFINITY, -INFINITY, 1e300, 5e-324, 0.1, 0.1, 0.2};
    size_t num = sizeof(doubles) / sizeof(doubles[0]);
    for (size_t i = 0; i < num; i++)
        values[i] = dbl_bits(doubles[i]);
    OK(stream_roundtrip(MDB_CODEC_STREAM_FLOAT, times, values, num) > 0);
    OK(stream_roundtrip(MDB_CODEC_STREAM_FLOAT, times, values + 9, num - 9) > 0);
    OK(stream_roundtrip(MDB_CODEC_STREAM_FLOAT, times, values + 11, num - 11) > 0);

    /* any times and any values */
    int fails = 0;
    for (size_t round = 0; round < 4000; round++) {
        mdb_codec_stream_kind_t kind = (mdb_codec_stream_kind_t)(round % 4);
        uint64_t tmask = ((uint64_t)1 << (rnd() % 64)) - 1;
        uint64_t vmask = ((uint64_t)1 << (rnd() % 64)) - 1;
        int decimals = (int)(rnd() % 6);
        size_t n = 1 + (rnd() % POINTS);
        uint64_t time = rnd();
        value = rnd();
        for (size_t i = 0; i < n; i++) {
            /* times that go back are also the same ones */
            time += (rnd() & tmask) - (tmask / 4);
            times[i] = time;
            switch (rnd() % 4) {
            case 0:
                break;
            case 1:
                value += rnd() & vmask;
                break;
            case 2:
                value = dbl_bits((double)(int64_t)(rnd() & vmask & 0xffffffffffffULL) /
                                 pow(10.0, decimals));
                break;
            default:
                value = rnd();
                break;
            }
            values[i] = value;
        }
        if (stream_roundtrip(kind, times, values, n) == 0)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);

    /* any bytes are decoded, or not, without reading after them */
    fails = 0;
    for (size_t round = 0; round < 200000; round++) {
        size_t len = 1 + (rnd() % 24);
        uint8_t *data = malloc(len);
        if (data == NULL)
            break;
        for (size_t j = 0; j < len; j++)
            data[j] = (uint8_t)rnd();
        /* the state is not read from the bytes: it is always a valid one */
        mdb_codec_stream_t state = {.time = rnd(), .mode = (uint8_t)(rnd() % 3),
                                    .exponent = (uint8_t)(rnd() % 19)};
        uint64_t time = 0;
        size_t pos = 0;
        while (pos < len) {
            size_t status = mdb_codec_stream_decode(&state,
                                                    (mdb_codec_stream_kind_t)(round % 5),
                                                    data + pos, len - pos, &time, &value);
            if (status == 0)
                break;
            if (status > (len - pos))
                fails++;
            pos += status;
        }
        free(data);
    }
    EXPECT_EQ_INT(0, fails);

    return 0;
}

/* All the widths, with all the numbers of points until two words of bits */
DEF_TEST(widths)
{
    uint64_t in[MAX_POINTS];
    int codec = -1;
    int fails = 0;

    for (unsigned int width = 0; width <= 64; width++) {
        uint64_t mask = width == 64 ? UINT64_MAX : (((uint64_t)1 << width) - 1);

        for (size_t n = 1; n <= 130; n++) {
            /* In the test only the numbers of points around the ones of a
             * word, and some more, are encoded. All the sequences are
             * made: the tests after this one have the same random
             * numbers. */
            bool tried = SWEEP || (n <= 3) || (n >= 126) || ((n % 16) <= 1) || ((n % 16) == 15);

            uint64_t base = rnd();

            /* values */
            for (size_t i = 0; i < n; i++)
                in[i] = base + (rnd() & mask);
            if (tried && (roundtrip(in, n, &codec) == 0))
                fails++;

            /* deltas */
            uint64_t value = rnd();
            for (size_t i = 0; i < n; i++) {
                value += base + (rnd() & mask);
                in[i] = value;
            }
            if (tried && (roundtrip(in, n, &codec) == 0))
                fails++;

            /* deltas of the deltas */
            uint64_t delta = rnd();
            for (size_t i = 0; i < n; i++) {
                delta += base + (rnd() & mask);
                value += delta;
                in[i] = value;
            }
            if (tried && (roundtrip(in, n, &codec) == 0))
                fails++;
        }
    }

    EXPECT_EQ_INT(0, fails);

    /* the limits of every width are stored with it */
    for (unsigned int width = 1; width <= 64; width++) {
        uint64_t mask = width == 64 ? UINT64_MAX : (((uint64_t)1 << width) - 1);

        for (size_t i = 0; i < 100; i++)
            in[i] = 1000 + ((i & 1) ? mask : 0);
        size_t size = roundtrip(in, 100, &codec);
        OK(size > 0);
        /* never more than the frame of reference of the values */
        OK1(size <= (1 + 2 + 1 + (100 * width + 7) / 8), "size of the widths");
        if (width < 8) {
            EXPECT_EQ_INT(1 + 2 + 1 + (100 * width + 7) / 8, size);
            EXPECT_EQ_INT(MDB_CODEC_INT_FOR, codec);
        }
    }

    return 0;
}

DEF_TEST(invalid)
{
    uint64_t in[16];
    uint64_t out[16];
    uint8_t buf[256];

    for (size_t i = 0; i < 16; i++)
        in[i] = 1000 + (rnd() % 256);

    size_t size = mdb_codec_int_encode(in, 16, buf, sizeof(buf));
    OK(size > 0);
    EXPECT_EQ_INT(MDB_CODEC_INT_FOR, buf[0]);
    EXPECT_EQ_INT(8, buf[3]);

    /* a width that does not exist */
    buf[3] = 65;
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, sizeof(buf), out, 16));
    /* a width that needs more bytes than the ones that there are */
    buf[3] = 9;
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, size, out, 16));
    buf[3] = 8;
    EXPECT_EQ_INT(size, mdb_codec_int_decode(buf, sizeof(buf), out, 16));

    /* more points than the encoded ones */
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, size, out, 17));

    /* an encoding that does not exist */
    buf[0] = CODEC_INT_LAST + 1;
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, size, out, 16));
    buf[0] = 255;
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, size, out, 16));

    /* an integer of variable length with more than 64 bits */
    memset(buf, 0xff, sizeof(buf));
    for (int codec = MDB_CODEC_INT_CONST; codec <= CODEC_INT_LAST; codec++) {
        buf[0] = (uint8_t)codec;
        EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, sizeof(buf), out, 16));
    }

    /* the encodings of the deltas without their first points */
    buf[0] = MDB_CODEC_INT_DELTA_FOR;
    memset(buf + 1, 0, sizeof(buf) - 1);
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, sizeof(buf), out, 0));
    buf[0] = MDB_CODEC_INT_DELTA2_FOR;
    EXPECT_EQ_INT(0, mdb_codec_int_decode(buf, sizeof(buf), out, 1));

    /* any sequence of bytes is decoded, or not, without reading after it */
    int fails = 0;
    for (size_t i = 0; i < 200000; i++) {
        size_t len = 1 + (rnd() % 64);
        uint8_t *data = malloc(len);
        if (data == NULL) {
            fails++;
            break;
        }
        for (size_t j = 0; j < len; j++)
            data[j] = (uint8_t)rnd();
        data[0] = (uint8_t)(rnd() % (CODEC_INT_LAST + 2));
        /* most of the times a width that is valid */
        if ((len > 4) && (rnd() & 1))
            data[1 + (rnd() % 4)] = (uint8_t)(rnd() % 65);

        size_t n = rnd() % 17;
        size_t status = mdb_codec_int_decode(data, len, out, n);
        if (status > len)
            fails++;
        free(data);
    }
    EXPECT_EQ_INT(0, fails);

    return 0;
}

/* FNV-1a of 64 bits of all the encoded sequences of a test */
static uint64_t bytes_hash(uint64_t hash, const uint8_t *data, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        hash ^= data[i];
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

#define BYTES_HASH_INIT 0xcbf29ce484222325ULL

static uint64_t bytes_rnd(uint64_t *state)
{
    *state ^= *state << 13;
    *state ^= *state >> 7;
    *state ^= *state << 17;
    return *state;
}

static bool bytes_equal(const uint64_t *in, size_t n, const uint8_t *expect, size_t size)
{
    uint8_t buf[256];
    uint64_t out[32];

    if ((n > 32) || (mdb_codec_int_encode(in, n, buf, sizeof(buf)) != size))
        return false;
    if (memcmp(buf, expect, size) != 0)
        return false;
    /* and the bytes are the integers */
    if (mdb_codec_int_decode(expect, size, out, n) != size)
        return false;
    return (n == 0) || (memcmp(in, out, n * sizeof(*in)) == 0);
}

/* The bytes of the sequences are part of the format of the files: they do
 * not change. The expected ones are the ones that the first version of the
 * encoder wrote. */
DEF_TEST(bytes)
{
    /* CONST: int value */
    static const uint64_t const_in[] = {42, 42, 42};
    static const uint8_t const_bytes[] = {0x01, 0x54};
    OK(bytes_equal(const_in, 3, const_bytes, sizeof(const_bytes)));

    /* CONST_DELTA: int first, int delta */
    static const uint64_t const_delta_in[] = {1000, 1005, 1010, 1015};
    static const uint8_t const_delta_bytes[] = {0x02, 0xd0, 0x0f, 0x0a};
    OK(bytes_equal(const_delta_in, 4, const_delta_bytes, sizeof(const_delta_bytes)));

    /* FOR: int base, byte width, packed (value - base): 3 bits every one,
     * the least significant bit first: 0 5 1 7 2 6 3 4 0 7 */
    static const uint64_t for_in[] = {1000, 1005, 1001, 1007, 1002, 1006, 1003, 1004, 1000,
                                      1007};
    static const uint8_t for_bytes[] = {0x03, 0xd0, 0x0f, 0x03, 0x68, 0x2e, 0x8f, 0x38};
    OK(bytes_equal(for_in, 10, for_bytes, sizeof(for_bytes)));

    /* DELTA_FOR: int first, int base, byte width, packed (delta - base):
     * the deltas are 10 13 11 12 10 13 12 11 13 */
    static const uint64_t delta_for_in[] = {5000, 5010, 5023, 5034, 5046, 5056, 5069, 5081,
                                            5092, 5105};
    static const uint8_t delta_for_bytes[] = {0x04, 0x90, 0x4e, 0x14, 0x02, 0x9c, 0x6c, 0x03};
    OK(bytes_equal(delta_for_in, 10, delta_for_bytes, sizeof(delta_for_bytes)));

    /* RLE: runs of int (value - value of the run before), uint number */
    static const uint64_t rle_in[] = {7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 9, 9, 9, 9, 9, 9, 9, 9,
                                      9, 9, 9, 9};
    static const uint8_t rle_bytes[] = {0x06, 0x0e, 0x0a, 0x04, 0x0c};
    OK(bytes_equal(rle_in, 22, rle_bytes, sizeof(rle_bytes)));

    /* RAW: 8 bytes every value, little endian */
    static const uint64_t raw_in[] = {0x0102030405060708ULL, 0xf1f2f3f4f5f6f7f8ULL};
    static const uint8_t raw_bytes[] = {0x00, 0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01,
                                        0xf8, 0xf7, 0xf6, 0xf5, 0xf4, 0xf3, 0xf2, 0xf1};
    OK(bytes_equal(raw_in, 2, raw_bytes, sizeof(raw_bytes)));

    /* a width of 64 bits, with words of 8 bytes that are not aligned, and
     * every width with every number of bytes after the last word */
    static uint64_t in[MAX_POINTS];
    size_t bound = mdb_codec_int_bound(MAX_POINTS);
    uint8_t *buf = malloc(bound);
    OK(buf != NULL);

    uint64_t state = 0x2545f4914f6cdd1dULL;
    uint64_t hash = BYTES_HASH_INIT;
    size_t total = 0;
    size_t modes[CODEC_INT_LAST + 1] = {0};
    int fails = 0;

    for (unsigned int width = 0; width <= 64; width++) {
        uint64_t mask = width == 64 ? UINT64_MAX : (((uint64_t)1 << width) - 1);

        for (size_t n = 1; n <= 140; n++) {
            for (int kind = 0; kind < 5; kind++) {
                uint64_t base = bytes_rnd(&state);
                uint64_t value = bytes_rnd(&state);
                uint64_t delta = bytes_rnd(&state);

                for (size_t i = 0; i < n; i++) {
                    uint64_t r = bytes_rnd(&state) & mask;
                    switch (kind) {
                    case 0: /* values */
                        in[i] = base + r;
                        break;
                    case 1: /* deltas */
                        value += base + r;
                        in[i] = value;
                        break;
                    case 2: /* deltas of the deltas */
                        delta += base + r;
                        value += delta;
                        in[i] = value;
                        break;
                    case 3: /* deltas with exceptions */
                        value += (base & 0xffff) + r;
                        if ((bytes_rnd(&state) % 23) == 0) {
                            /* one after the other: the order of two calls in
                             * the same expression is the one of the compiler */
                            uint64_t big = bytes_rnd(&state);
                            uint64_t shift = bytes_rnd(&state) % 60;
                            value += big >> shift;
                        }
                        in[i] = value;
                        break;
                    default: /* runs */
                        if ((bytes_rnd(&state) % 9) == 0)
                            value += r;
                        in[i] = value;
                        break;
                    }
                }

                size_t size = mdb_codec_int_encode(in, n, buf, bound);
                if ((size == 0) || (buf[0] > CODEC_INT_LAST)) {
                    fails++;
                    continue;
                }
                modes[buf[0]]++;
                total += size;
                uint8_t len[2] = {(uint8_t)size, (uint8_t)(size >> 8)};
                hash = bytes_hash(hash, len, sizeof(len));
                hash = bytes_hash(hash, buf, size);
            }
        }
    }

    free(buf);

    EXPECT_EQ_INT(0, fails);
    /* all the encodings are in the sequences */
    for (int mode = 0; mode <= CODEC_INT_LAST; mode++)
        OK1(modes[mode] > 0, "sequences of every encoding");

    if (getenv("TEST_DEBUG") != NULL) {
        printf("bytes: %zu bytes, hash 0x%016" PRIx64 "\n", total, hash);
        for (int mode = 0; mode <= CODEC_INT_LAST; mode++)
            printf("bytes: encoding %d: %zu sequences\n", mode, modes[mode]);
    }

    EXPECT_EQ_UINT64(BYTES_TOTAL, total);
    EXPECT_EQ_UINT64(BYTES_HASH, hash);

    return 0;
}

/* The integers of variable length, that the files also use */
DEF_TEST(varint)
{
    uint8_t buf[MDB_VARINT_MAX_SIZE + 2];
    uint64_t value = 0;

    /* 7 bits per byte, the least significant ones first */
    EXPECT_EQ_INT(1, mdb_uvarint_encode(buf, 0));
    EXPECT_EQ_INT(0x00, buf[0]);
    EXPECT_EQ_INT(1, mdb_uvarint_encode(buf, 127));
    EXPECT_EQ_INT(0x7f, buf[0]);
    EXPECT_EQ_INT(2, mdb_uvarint_encode(buf, 128));
    EXPECT_EQ_INT(0x80, buf[0]);
    EXPECT_EQ_INT(0x01, buf[1]);
    EXPECT_EQ_INT(2, mdb_uvarint_encode(buf, 300));
    EXPECT_EQ_INT(0xac, buf[0]);
    EXPECT_EQ_INT(0x02, buf[1]);
    EXPECT_EQ_INT(MDB_VARINT_MAX_SIZE, mdb_uvarint_encode(buf, UINT64_MAX));
    for (size_t i = 0; i < 9; i++)
        OK1(buf[i] == 0xff, "bytes of the maximum");
    EXPECT_EQ_INT(0x01, buf[9]);

    /* the sign in the lowest bit */
    EXPECT_EQ_UINT64(0, mdb_zigzag_encode(0));
    EXPECT_EQ_UINT64(1, mdb_zigzag_encode((uint64_t)-1));
    EXPECT_EQ_UINT64(2, mdb_zigzag_encode(1));
    EXPECT_EQ_UINT64(3, mdb_zigzag_encode((uint64_t)-2));
    EXPECT_EQ_UINT64(UINT64_MAX - 1, mdb_zigzag_encode(INT64_MAX));
    EXPECT_EQ_UINT64(UINT64_MAX, mdb_zigzag_encode((uint64_t)INT64_MIN));
    EXPECT_EQ_INT(1, mdb_varint_encode(buf, (uint64_t)-64));
    EXPECT_EQ_INT(0x7f, buf[0]);
    EXPECT_EQ_INT(2, mdb_varint_encode(buf, 64));
    EXPECT_EQ_INT(0x80, buf[0]);
    EXPECT_EQ_INT(0x01, buf[1]);

    /* the limits of every size, and any value: with its own random numbers,
     * the other tests have the ones that they had */
    uint64_t state = 0x2545f4914f6cdd1dULL;
    int fails = 0;
    for (size_t i = 0; i < 100000; i++) {
        uint64_t in = 0;
        if (i < 64)
            in = (uint64_t)1 << i;
        else if (i < 128)
            in = ((uint64_t)1 << (i - 64)) - 1;
        else {
            uint64_t bits = bytes_rnd(&state);
            in = bits >> (bytes_rnd(&state) % 64);
        }

        size_t bits = in == 0 ? 1 : (size_t)(64 - __builtin_clzll(in));
        size_t size = mdb_uvarint_size(in);
        if (size != ((bits + 6) / 7))
            fails++;

        memset(buf, 0x5a, sizeof(buf));
        if (mdb_uvarint_encode(buf, in) != size)
            fails++;
        if (buf[size] != 0x5a)
            fails++;
        value = ~in;
        /* the bytes after it are not read */
        if ((mdb_uvarint_decode(buf, sizeof(buf), &value) != size) || (value != in))
            fails++;
        if ((mdb_uvarint_decode(buf, size, &value) != size) || (value != in))
            fails++;
        /* it is not decoded if it is not complete */
        for (size_t j = 0; j < size; j++) {
            if (mdb_uvarint_decode(buf, j, &value) != 0)
                fails++;
        }

        size = mdb_varint_size(in);
        if ((mdb_varint_encode(buf, in) != size) || (size > MDB_VARINT_MAX_SIZE))
            fails++;
        value = ~in;
        if ((mdb_varint_decode(buf, size, &value) != size) || (value != in))
            fails++;
        if (mdb_varint_decode(buf, size - 1, &value) != 0)
            fails++;
        if (mdb_zigzag_decode(mdb_zigzag_encode(in)) != in)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);

    /* more than 64 bits: a tenth byte that is not 0 or 1, and more bytes */
    memset(buf, 0xff, sizeof(buf));
    buf[9] = 0x02;
    EXPECT_EQ_INT(0, mdb_uvarint_decode(buf, sizeof(buf), &value));
    buf[9] = 0x81;
    buf[10] = 0x00;
    EXPECT_EQ_INT(0, mdb_uvarint_decode(buf, sizeof(buf), &value));
    buf[9] = 0x00;
    EXPECT_EQ_INT(10, mdb_uvarint_decode(buf, sizeof(buf), &value));
    EXPECT_EQ_UINT64(INT64_MAX, value);

    /* zeros at the end are valid, with less than ten bytes too */
    buf[0] = 0x80;
    buf[1] = 0x80;
    buf[2] = 0x00;
    EXPECT_EQ_INT(3, mdb_uvarint_decode(buf, sizeof(buf), &value));
    EXPECT_EQ_UINT64(0, value);

    return 0;
}

int main(void)
{
    RUN_TEST(varint);
    RUN_TEST(bytes);
    RUN_TEST(empty);
    RUN_TEST(constant);
    RUN_TEST(timestamps);
    RUN_TEST(counters);
    RUN_TEST(gauges);
    RUN_TEST(runs);
    RUN_TEST(exceptions);
    RUN_TEST(stream);
    RUN_TEST(widths);
    RUN_TEST(invalid);

    END_TEST;
}
