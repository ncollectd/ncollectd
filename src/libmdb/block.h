/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libmdb/mdb.h"
#include "libmdb/codec.h"

/* Points per block, and of the head without compression of a series. */
#define MDB_BLOCK_POINTS 128

/* Maximum number of points of a block: without compression its timestamps
 * and its values fit in the 16 bits of their sizes. */
#define MDB_BLOCK_MAX_POINTS 4096

/* Native value of a point: its type is the one of its block or of its series.
 * MDB_VALUE_TYPE_BOOL is 0 or 1 in uint64 and MDB_VALUE_TYPE_INFO has no
 * value: it is 1 in uint64 when a block is decoded. */
typedef union {
    double   float64;
    uint64_t uint64;
    int64_t  int64;
} mdb_point_value_t;

/* Sealed block of points: it does not change, and its points are sorted by
 * time, that grows in all of them.
 * All the times are in milliseconds, with no loss of precision.
 * data has the sequence of integers (see mdb_codec_int_t) of the time of
 * every point since the first one, time_size bytes, and after it the values,
 * value_size bytes, with the encoding of codec:
 *
 *   MDB_CODEC_VALUE_NONE       nothing
 *   MDB_CODEC_VALUE_INT        sequence of integers with the 64 bits of
 *                              every value, also when they are doubles
 *   MDB_CODEC_VALUE_BITMAP     one bit per point, the least significant first
 *   MDB_CODEC_VALUE_FLOAT_RAW  doubles of 8 bytes, little endian
 *   MDB_CODEC_VALUE_ALP        doubles that were decimal numbers, as integers
 *                              (see mdb_codec_alp_encode)
 *
 * The doubles are stored with the encoding that needs less bytes of the last
 * three ones, and they are decoded with all their bits.
 */
typedef struct {
    uint64_t time;        /* time of the first point, in milliseconds */
    uint32_t span;        /* time of the last point - time, in milliseconds */
    uint16_t num;         /* number of points, at least one */
    uint16_t time_size;
    uint16_t value_size;
    uint8_t  type;        /* mdb_value_type_t */
    uint8_t  codec;       /* mdb_codec_value_t */
    uint8_t  data[];
} mdb_block_t;

/* Size in bytes of the block. */
static inline size_t mdb_block_size(const mdb_block_t *block)
{
    return offsetof(mdb_block_t, data) + (size_t)block->time_size + (size_t)block->value_size;
}

/* Time of the last point of the block, in milliseconds. */
static inline uint64_t mdb_block_last_time(const mdb_block_t *block)
{
    return block->time + block->span;
}

/* The value as the double that the queries use: an integer with more than
 * 53 bits is rounded here, not in the block. */
static inline double mdb_point_value_double(mdb_value_type_t type, mdb_point_value_t value)
{
    switch (type) {
    case MDB_VALUE_TYPE_GAUGE_FLOAT64:
    case MDB_VALUE_TYPE_COUNTER_FLOAT64:
        return value.float64;
    case MDB_VALUE_TYPE_GAUGE_INT64:
        return (double)value.int64;
    case MDB_VALUE_TYPE_COUNTER_UINT64:
        return (double)value.uint64;
    case MDB_VALUE_TYPE_BOOL:
        return value.uint64 != 0 ? 1.0 : 0.0;
    case MDB_VALUE_TYPE_INFO:
        return 1.0;
    }

    return 0.0;
}

/* Build a block with num points, from 1 to MDB_BLOCK_MAX_POINTS. The times
 * are in milliseconds: they must grow in every point and the last one must
 * be less than 2^32 milliseconds after the first one. values is not used
 * with MDB_VALUE_TYPE_INFO.
 * Returns NULL, with errno set, if the points are not valid (EINVAL) or
 * there is no memory (ENOMEM). The block is freed with free(). */
mdb_block_t *mdb_block_encode(mdb_value_type_t type, size_t num,
                              const uint64_t *times, const mdb_point_value_t *values);

/* Decode the block->num points of the block. times or values can be NULL to
 * not decode them. Returns 0, or EINVAL if the block is not valid. */
int mdb_block_decode(const mdb_block_t *block, uint64_t *times, mdb_point_value_t *values);

/* Same as mdb_block_decode with the values as doubles. */
int mdb_block_decode_double(const mdb_block_t *block, uint64_t *times, double *values);
