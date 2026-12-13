// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/block.h"

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* The sizes of a block are of 16 bits */
_Static_assert((1 + MDB_BLOCK_MAX_POINTS * sizeof(uint64_t)) <= UINT16_MAX,
               "the points of a block do not fit in its sizes");
_Static_assert(sizeof(mdb_point_value_t) == sizeof(uint64_t),
               "the value of a point is not of 64 bits");
_Static_assert(sizeof(double) == sizeof(uint64_t), "double is not of 64 bits");

static bool block_type_valid(uint8_t type)
{
    switch ((mdb_value_type_t)type) {
    case MDB_VALUE_TYPE_GAUGE_FLOAT64:
    case MDB_VALUE_TYPE_GAUGE_INT64:
    case MDB_VALUE_TYPE_COUNTER_UINT64:
    case MDB_VALUE_TYPE_COUNTER_FLOAT64:
    case MDB_VALUE_TYPE_BOOL:
    case MDB_VALUE_TYPE_INFO:
        return true;
    }

    return false;
}

static bool block_type_float(uint8_t type)
{
    return (type == MDB_VALUE_TYPE_GAUGE_FLOAT64) || (type == MDB_VALUE_TYPE_COUNTER_FLOAT64);
}

static size_t block_bitmap_size(size_t num)
{
    return (num + 7) / 8;
}

/* The 64 bits of the value that are stored: only 0 or 1 for a boolean. */
static inline uint64_t block_value_bits(mdb_value_type_t type, mdb_point_value_t value)
{
    if (type == MDB_VALUE_TYPE_BOOL)
        return value.uint64 != 0 ? 1 : 0;

    uint64_t bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

/* Encode the values in out, that has room for num values of 8 bytes and one
 * byte more, two times: the second one to try another encoding. bits has
 * room for 2 * num integers. Returns the size in bytes. */
static size_t block_encode_values(mdb_value_type_t type, size_t num,
                                  const mdb_point_value_t *values, uint64_t *bits,
                                  uint8_t *out, size_t out_size, mdb_codec_value_t *codec)
{
    if (type == MDB_VALUE_TYPE_INFO) {
        *codec = MDB_CODEC_VALUE_NONE;
        return 0;
    }

    for (size_t i = 0; i < num; i++)
        bits[i] = block_value_bits(type, values[i]);

    /* Never 0: it always fits in out */
    size_t size = mdb_codec_int_encode(bits, num, out, out_size);
    *codec = MDB_CODEC_VALUE_INT;

    if (type == MDB_VALUE_TYPE_BOOL) {
        size_t bitmap_size = block_bitmap_size(num);
        if (bitmap_size < size) {
            memset(out, 0, bitmap_size);
            for (size_t i = 0; i < num; i++) {
                if (bits[i] != 0)
                    out[i >> 3] |= (uint8_t)(1U << (i & 7));
            }
            *codec = MDB_CODEC_VALUE_BITMAP;
            size = bitmap_size;
        }
    } else if (block_type_float((uint8_t)type)) {
        /* The doubles that are constant, or that change in few of their
         * bits, are smaller as integers */
        size_t raw_size = num * sizeof(uint64_t);
        if (raw_size <= size) {
            for (size_t i = 0; i < num; i++) {
                for (size_t j = 0; j < sizeof(uint64_t); j++)
                    out[i * sizeof(uint64_t) + j] = (uint8_t)(bits[i] >> (8 * j));
            }
            *codec = MDB_CODEC_VALUE_FLOAT_RAW;
            size = raw_size;
        }

        /* The doubles that were decimal numbers: only if they are smaller */
        uint8_t *alp = out + out_size;
        size_t alp_size = mdb_codec_alp_encode(bits, num, bits + num, alp, size - 1);
        if (alp_size > 0) {
            memcpy(out, alp, alp_size);
            *codec = MDB_CODEC_VALUE_ALP;
            size = alp_size;
        }
    }

    return size;
}

mdb_block_t *mdb_block_encode(mdb_value_type_t type, size_t num,
                              const uint64_t *times, const mdb_point_value_t *values)
{
    if ((num == 0) || (num > MDB_BLOCK_MAX_POINTS) || (times == NULL) ||
        !block_type_valid((uint8_t)type) ||
        ((values == NULL) && (type != MDB_VALUE_TYPE_INFO))) {
        errno = EINVAL;
        return NULL;
    }

    for (size_t i = 1; i < num; i++) {
        if (times[i] <= times[i - 1]) {
            errno = EINVAL;
            return NULL;
        }
    }

    uint64_t span = times[num - 1] - times[0];
    if (span > UINT32_MAX) {
        errno = EINVAL;
        return NULL;
    }

    /* The integers to encode, and the encoded times and values */
    size_t bound = mdb_codec_int_bound(num);
    uint64_t *ints = malloc(2 * num * sizeof(*ints));
    uint8_t *buf = malloc(3 * bound);
    if ((ints == NULL) || (buf == NULL)) {
        free(ints);
        free(buf);
        errno = ENOMEM;
        return NULL;
    }

    /* The time of the first point is in the block: the times since it are
     * smaller integers */
    for (size_t i = 0; i < num; i++)
        ints[i] = times[i] - times[0];

    size_t time_size = mdb_codec_int_encode(ints, num, buf, bound);

    mdb_codec_value_t codec = MDB_CODEC_VALUE_NONE;
    size_t value_size = block_encode_values(type, num, values, ints,
                                            buf + bound, bound, &codec);

    mdb_block_t *block = NULL;
    if ((time_size > 0) && (time_size <= UINT16_MAX) && (value_size <= UINT16_MAX))
        block = malloc(offsetof(mdb_block_t, data) + time_size + value_size);
    if (block == NULL) {
        free(ints);
        free(buf);
        errno = ENOMEM;
        return NULL;
    }

    block->time = times[0];
    block->span = (uint32_t)span;
    block->num = (uint16_t)num;
    block->time_size = (uint16_t)time_size;
    block->value_size = (uint16_t)value_size;
    block->type = (uint8_t)type;
    block->codec = (uint8_t)codec;
    memcpy(block->data, buf, time_size);
    if (value_size > 0)
        memcpy(block->data + time_size, buf + bound, value_size);

    free(ints);
    free(buf);

    return block;
}

/* Decode the 64 bits of every value */
static int block_decode_values(const mdb_block_t *block, uint64_t *bits)
{
    size_t num = block->num;
    const uint8_t *in = block->data + block->time_size;
    size_t in_size = block->value_size;

    switch ((mdb_codec_value_t)block->codec) {
    case MDB_CODEC_VALUE_NONE:
        if ((block->type != MDB_VALUE_TYPE_INFO) || (in_size != 0))
            return EINVAL;
        for (size_t i = 0; i < num; i++)
            bits[i] = 1;
        return 0;
    case MDB_CODEC_VALUE_INT:
        if (block->type == MDB_VALUE_TYPE_INFO)
            return EINVAL;
        if (mdb_codec_int_decode(in, in_size, bits, num) != in_size)
            return EINVAL;
        if (block->type == MDB_VALUE_TYPE_BOOL) {
            for (size_t i = 0; i < num; i++) {
                if (bits[i] > 1)
                    return EINVAL;
            }
        }
        return 0;
    case MDB_CODEC_VALUE_BITMAP:
        if ((block->type != MDB_VALUE_TYPE_BOOL) || (in_size != block_bitmap_size(num)))
            return EINVAL;
        for (size_t i = 0; i < num; i++)
            bits[i] = (in[i >> 3] >> (i & 7)) & 1;
        return 0;
    case MDB_CODEC_VALUE_FLOAT_RAW:
        if (!block_type_float(block->type) || (in_size != (num * sizeof(uint64_t))))
            return EINVAL;
        for (size_t i = 0; i < num; i++) {
            uint64_t value = 0;
            for (size_t j = 0; j < sizeof(uint64_t); j++)
                value |= (uint64_t)in[i * sizeof(uint64_t) + j] << (8 * j);
            bits[i] = value;
        }
        return 0;
    case MDB_CODEC_VALUE_ALP:
        if (!block_type_float(block->type))
            return EINVAL;
        if (mdb_codec_alp_decode(in, in_size, bits, num) != in_size)
            return EINVAL;
        return 0;
    }

    return EINVAL;
}

static int block_decode_times(const mdb_block_t *block, uint64_t *times)
{
    size_t num = block->num;

    if (mdb_codec_int_decode(block->data, block->time_size, times, num) != block->time_size)
        return EINVAL;

    /* The times since the first point: they grow from 0 to the span */
    if ((times[0] != 0) || (times[num - 1] != block->span))
        return EINVAL;
    for (size_t i = 1; i < num; i++) {
        if (times[i] <= times[i - 1])
            return EINVAL;
    }

    for (size_t i = 0; i < num; i++)
        times[i] += block->time;

    return 0;
}

/* values has room for num integers of 64 bits */
static int block_decode(const mdb_block_t *block, uint64_t *times, uint64_t *values)
{
    if ((block == NULL) || (block->num == 0) || (block->num > MDB_BLOCK_MAX_POINTS) ||
        !block_type_valid(block->type))
        return EINVAL;

    if (times != NULL) {
        int status = block_decode_times(block, times);
        if (status != 0)
            return status;
    }

    if (values != NULL)
        return block_decode_values(block, values);

    return 0;
}

int mdb_block_decode(const mdb_block_t *block, uint64_t *times, mdb_point_value_t *values)
{
    /* The union has an integer of 64 bits: its values are set as integers,
     * also the doubles, that are stored with their 64 bits */
    return block_decode(block, times, (uint64_t *)values);
}

int mdb_block_decode_double(const mdb_block_t *block, uint64_t *times, double *values)
{
    int status = block_decode(block, times, (uint64_t *)(void *)values);
    if ((status != 0) || (values == NULL))
        return status;

    mdb_value_type_t type = (mdb_value_type_t)block->type;
    if (block_type_float(block->type))
        return 0;

    for (size_t i = 0; i < block->num; i++) {
        mdb_point_value_t value;
        memcpy(&value, &values[i], sizeof(value));
        double dvalue = mdb_point_value_double(type, value);
        memcpy(&values[i], &dvalue, sizeof(dvalue));
    }

    return 0;
}
