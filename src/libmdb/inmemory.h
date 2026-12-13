/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libmdb/strpool.h"
#include "libmdb/mdb.h"
#include "libmdb/block.h"

/* Minimum number of points of a block: with less of them the header of the
 * block is bigger than its points. */
#define INMEMORY_MIN_BLOCK_POINTS 16

/* length is the number of points per metric that are kept, set before
 * inmemory_init, that calculates the other ones. */
typedef struct {
    size_t length;
    size_t head_length; /* points of the head, and of a block: half of length,
                           from INMEMORY_MIN_BLOCK_POINTS to MDB_BLOCK_POINTS */
    size_t max_blocks;  /* sealed blocks of an entry */
} inmemory_t;

/* Maximum number of points per metric: more than them are not kept. */
#define INMEMORY_MAX_LENGTH ((size_t)MDB_BLOCK_POINTS * 16384)

/* The points of a metric. All the times are in milliseconds.
 *
 * The newest points are in the head, with their native values, that are of
 * the type of the entry: head_num points, at most mem->head_length, and
 * head_time is the time of the first one.
 *
 * When the head is full, and there is a new point, it is sealed in a new
 * block (see mdb_block_t) and it is left empty: the blocks are in a ring
 * buffer of mem->max_blocks pointers, where blocks_start is the position of
 * the oldest one, and the oldest block is freed when without it the blocks
 * still have mem->length points or more. An entry that is full has from
 * length to length + 2 * head_length points: with the default sizes, from
 * length to two times length.
 *
 * The head is also sealed before it is full if a point has another type of
 * value, every block has one, or if its time is more than 2^32 milliseconds
 * (some 49 days) after the first point of the head, the limit of a block.
 * The last point of the entry is always in the head.
 * These blocks have less points, and the ring only has room for two blocks
 * more than the ones that are needed: a series that changes its type many
 * times, in every point for example, has less than length points, one per
 * block at least.
 *
 * The points of the head are compressed in head, a buffer of head_size
 * bytes that grows when it is needed, with head_used bytes used: every
 * point is encoded after the one before it when it is stored (see
 * mdb_codec_stream_t), and head_state is the state of the encoder after the
 * last one. To read them, or to remove the last one, all of them are
 * decoded.
 *
 * The memory of the entry has after it the pointers to the blocks. */
typedef struct {
    uint64_t last_time;
    uint64_t last_update;
    uint64_t interval;
    uint64_t head_time;
    uint32_t blocks_points; /* points in the sealed blocks */
    uint16_t head_num;
    uint16_t blocks_start;
    uint16_t blocks_num;
    uint8_t  type;          /* mdb_value_type_t of the points of the head */
    uint16_t head_used;
    uint16_t head_size;
    uint8_t *head;
    mdb_codec_stream_t head_state;
    mdb_block_t *blocks[];
} inmemory_entry_t;

static inline mdb_block_t **inmemory_entry_blocks(const inmemory_t *mem, inmemory_entry_t *entry)
{
    (void)mem;
    return entry->blocks;
}

/* Number of points of the entry. */
static inline size_t inmemory_entry_points(const inmemory_entry_t *entry)
{
    return (size_t)entry->blocks_points + entry->head_num;
}

/* Calculate the sizes of the entries from mem->length, that must be set.
 * It is called before the first entry is allocated. */
int inmemory_init(inmemory_t *mem);

/* Copy the entry->head_num points of the head, sorted by time. The arrays
 * have room for mem->head_length points. Returns 0, EIO if the head cannot
 * be decoded or EINVAL if an argument is NULL. */
int inmemory_entry_head(const inmemory_t *mem, inmemory_entry_t *entry,
                        uint64_t *times, mdb_point_value_t *values);

inmemory_entry_t *inmemory_entry_alloc(const inmemory_t *mem, uint64_t interval);

void inmemory_entry_free(const inmemory_t *mem, inmemory_entry_t *entry);

/* Bytes of memory of the entry, with its blocks. */
size_t inmemory_entry_size(const inmemory_t *mem, inmemory_entry_t *entry);

/* A point with the time of the last one replaces it, and an older one is
 * ignored. Returns 0, or -1 if there is no memory to seal the head: the
 * point is not stored then. */
int inmemory_insert(inmemory_t *mem, inmemory_entry_t *entry,
                    uint64_t time, uint64_t interval, mdb_value_t value);

/* Calculate the consolidation function cf over the points in (time - range, time].
 * If range is 0 the range is the maximum of the step and the interval of the entry.
 * The last point before the window is also given to the function (the base of
 * rate, increase, delta, irate, idelta, changes and resets) if when the window starts it is less
 * old than lookback (0 for no limit): one that is exactly lookback old is not
 * given, like the first limit of a window.
 * The value is NAN if there is no result.
 * Returns 0, or the reason why the points could not be read: ERANGE if there
 * is no range (the range, the step and the interval of the entry are 0),
 * ENOMEM if there is no memory, EIO if a block cannot be decoded and EINVAL
 * if the arguments are not valid. */
int inmemory_fetch(inmemory_t *mem, mql_cf_e cf, double cfarg, inmemory_entry_t *entry,
                   double *v, uint64_t step, uint64_t time, uint64_t range, uint64_t lookback);

/* Same as inmemory_fetch for num times: start, start + step, start + 2 * step ...
 * valid is a bitmap of num bits (can be NULL): the bit n is set if there is
 * a result for the time n, that can be a NAN.
 * deadline is a time of mql_clock_ms, or 0 to not have one: if it passes
 * ETIMEDOUT is returned.
 * Only the blocks with points of the times of the query are decoded. */
int inmemory_fetch_range(inmemory_t *mem, mql_cf_e cf, double cfarg, inmemory_entry_t *entry,
                         size_t num,  double v[restrict num], uint8_t *valid, uint64_t step,
                         uint64_t start, uint64_t range, uint64_t lookback, uint64_t deadline);
