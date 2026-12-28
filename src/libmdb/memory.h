/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libmdb/strpool.h"
#include "libmdb/mdb.h"
#include "libmdb/block.h"

/* Counters of the blocks of all the entries: the entries of several threads
 * change them, with atomic operations. */
typedef struct {
    uint64_t sealed; /* blocks that were sealed */
    uint64_t freed;  /* blocks that are not in memory any more */
} mdb_memory_stats_t;

/* What is kept in memory of every metric, the memory window: its last
 * length points, and its points of the last duration milliseconds if it is
 * not 0. Both of them are kept: the points of the one that has more.
 * length is set before mdb_memory_init, that calculates head_length and
 * max_blocks. duration, flush and stats are also set before it. */
typedef struct {
    size_t length;
    uint64_t duration;  /* milliseconds before the last point of the metric
                           that are kept, 0 to only keep length points */
    size_t head_length; /* points of the head, and of a block: MDB_BLOCK_POINTS */
    size_t max_blocks;  /* sealed blocks of an entry: it only has more of them
                           while it has blocks that are not flushed */
    bool flush;         /* the sealed blocks are written to a file: they are
                           kept until mdb_memory_entry_flushed says that they
                           are in one. Without it there is no disk, and a
                           block is like a flushed one since it is sealed. */
    uint64_t partition; /* milliseconds of a partition of the files, 0 if
                           there are none: a block only has points of one */
    mdb_memory_stats_t *stats; /* where the blocks are counted, or NULL */
} mdb_memory_t;

/* Maximum number of points per metric: more than them are not kept. */
#define MEMORY_MAX_LENGTH ((size_t)MDB_BLOCK_POINTS * 16384)

/* The points of a metric. All the times are in milliseconds.
 *
 * The newest points are in the head, with their native values, that are of
 * the type of the entry: head_num points, at most mem->head_length, and
 * head_time is the time of the first one. The size of the head, and of the
 * blocks, does not depend on the points that are kept.
 *
 * When the head is full, and there is a new point, it is sealed in a new
 * block (see mdb_block_t) and it is left empty: the blocks are in a ring
 * buffer of blocks_alloc pointers, where blocks_start is the position of
 * the oldest one. The first blocks_flushed blocks, the oldest ones, are
 * flushed: only they can be freed, the oldest one first.
 *
 * The oldest block is freed when it is flushed and without it the entry
 * still has what is kept: mem->length points or more in its blocks and, with
 * mem->duration, points of all that time before its last point. An entry
 * that is full has from length to length + 2 * head_length points, or the
 * points of the duration and of the time of two blocks more.
 *
 * The head is also sealed before it is full if a point has another type of
 * value, every block has one, or if its time is more than 2^32 milliseconds
 * (some 49 days) after the first point of the head, the limit of a block.
 * The last point of the entry is always in the head.
 * These blocks have less points, and the ring only has room for two blocks
 * more than the ones that length points need, mem->max_blocks: when it has
 * them the oldest one is freed if it is flushed and the duration does not
 * need it. A series that changes its type many times, in every point for
 * example, has less than length points, one per block at least.
 *
 * A block that is not flushed, or that has points of the duration that is
 * kept, is not freed: if the ring is full of them it grows, and it is small
 * again when they are not needed. The ring has a limit, 65535 blocks: with
 * all of them the oldest one is freed if it is flushed, also if it has
 * points of the duration.
 *
 * The points of the head are compressed in head, a buffer of head_size
 * bytes that grows when it is needed, with head_used bytes used: every
 * point is encoded after the one before it when it is stored (see
 * mdb_codec_stream_t), and head_state is the state of the encoder after the
 * last one. To read them, or to remove the last one, all of them are
 * decoded.
 *
 * The memory of the entry has after it the mem->max_blocks pointers of the
 * ring, that are the ones of blocks until the ring grows.
 *
 * With files an entry can have no points in memory and have its last time:
 * the one of its last point in the files (MEMORY_HAS_LAST). A point of
 * that time, or of the last one of a head that was sealed to write it, is
 * stored as another point: who reads takes the last one of them. */
#define MEMORY_HAS_LAST 1   /* last_time is the time of the last point */
#define MEMORY_FORGOT 2     /* it forgot its last point (see
                               mdb_memory_entry_reset) and it has no new one
                               yet: it is not a series without points */

typedef struct {
    uint64_t last_time;
    uint64_t last_update;
    uint64_t interval;
    uint64_t head_time;
    uint32_t blocks_points; /* points in the sealed blocks */
    uint16_t head_num;
    uint16_t blocks_start;
    uint16_t blocks_num;
    uint16_t blocks_flushed;
    uint16_t blocks_alloc;
    uint16_t blocks_flushing; /* blocks after the flushed ones that a flush
                                 is writing (see mdb_memory_entry_flush_begin) */
    uint8_t  type;          /* mdb_value_type_t of the points of the head */
    uint8_t  flags;         /* MEMORY_HAS_LAST, MEMORY_FORGOT */
    uint16_t head_used;
    uint16_t head_size;
    uint8_t *head;
    mdb_codec_stream_t head_state;
    mdb_block_t **blocks;
    mdb_block_t *ring[];
} mdb_memory_entry_t;

/* The ring of blocks: the block i, from the oldest one, is in the position
 * (entry->blocks_start + i) % entry->blocks_alloc. */
static inline mdb_block_t **mdb_memory_entry_blocks(const mdb_memory_t *mem,
                                                    mdb_memory_entry_t *entry)
{
    (void)mem;
    return entry->blocks;
}

/* Number of points of the entry. */
static inline size_t mdb_memory_entry_points(const mdb_memory_entry_t *entry)
{
    return (size_t)entry->blocks_points + entry->head_num;
}

/* Calculate the sizes of the entries from mem->length, that must be set.
 * It is called before the first entry is allocated. */
int mdb_memory_init(mdb_memory_t *mem);

/* Copy the entry->head_num points of the head, sorted by time. The arrays
 * have room for mem->head_length points. Returns 0, EIO if the head cannot
 * be decoded or EINVAL if an argument is NULL. */
int mdb_memory_entry_head(const mdb_memory_t *mem, mdb_memory_entry_t *entry,
                          uint64_t *times, mdb_point_value_t *values);

mdb_memory_entry_t *mdb_memory_entry_alloc(const mdb_memory_t *mem, uint64_t interval);

void mdb_memory_entry_free(const mdb_memory_t *mem, mdb_memory_entry_t *entry);

/* Bytes of memory of the entry, with its blocks. */
size_t mdb_memory_entry_size(const mdb_memory_t *mem, mdb_memory_entry_t *entry);

/* Says if a point with this time is stored: it is not older than the last
 * point of the entry. With the time of the last one it replaces it. */
static inline bool mdb_memory_entry_accepts(const mdb_memory_entry_t *entry, uint64_t time)
{
    return ((entry->flags & MEMORY_HAS_LAST) == 0) || (time >= entry->last_time);
}

/* The series has a point of this time that is not in memory: it is in a
 * file. The last time of the entry is not before it after this. */
static inline void mdb_memory_entry_set_last(mdb_memory_entry_t *entry, uint64_t time)
{
    if (((entry->flags & MEMORY_HAS_LAST) == 0) || (time > entry->last_time)) {
        entry->last_time = time;
        entry->flags |= MEMORY_HAS_LAST;
        entry->flags &= (uint8_t)~MEMORY_FORGOT;
    }
}

/* A point with the time of the last one replaces it, and an older one is
 * ignored (see mdb_memory_entry_accepts). Returns 0, or -1 if there is no
 * memory to seal the head: the point is not stored then. */
int mdb_memory_insert(mdb_memory_t *mem, mdb_memory_entry_t *entry,
                      uint64_t time, uint64_t interval, mdb_value_t value);

/* Seal the points of the head in a block, like a new point does when the
 * head is full: to write them to a file. Returns 0, or -1 if there is no
 * memory. */
int mdb_memory_entry_seal(const mdb_memory_t *mem, mdb_memory_entry_t *entry);

/* The num oldest blocks that were not flushed are in a file now: they are
 * freed when they are not needed to have the points that are kept. */
void mdb_memory_entry_flushed(const mdb_memory_t *mem, mdb_memory_entry_t *entry, size_t num);

/* A flush starts to write the entry: its head is sealed, and the blocks
 * that are not flushed, the ones that it returns, are the ones that the
 * flush writes. They are not freed nor changed until
 * mdb_memory_entry_flush_end, so they are read without the lock of the
 * series: mdb_memory_entry_unflushed gives every one of them, from 0, with
 * the lock. Returns their number, 0 if there is nothing to write or if the
 * head cannot be sealed (status, if it is not NULL, is -1 then). */
size_t mdb_memory_entry_flush_begin(const mdb_memory_t *mem, mdb_memory_entry_t *entry,
                                    int *status);

static inline const mdb_block_t *mdb_memory_entry_unflushed(const mdb_memory_entry_t *entry,
                                                            size_t n)
{
    return entry->blocks[((size_t)entry->blocks_start + entry->blocks_flushed + n) %
                         entry->blocks_alloc];
}

/* The blocks that the flush took are in a file: see mdb_memory_entry_flushed.
 * It does nothing if the entry was not in the flush. */
void mdb_memory_entry_flush_end(const mdb_memory_t *mem, mdb_memory_entry_t *entry);

/* Says if the entry has no point that is only in memory: its head has no
 * points and all its blocks are flushed. Without files a block is flushed
 * since it is sealed. */
static inline bool mdb_memory_entry_flushed_all(const mdb_memory_entry_t *entry)
{
    return (entry->head_num == 0) && (entry->blocks_flushed == entry->blocks_num) &&
           (entry->blocks_flushing == 0);
}

/* Free the blocks and the bytes of the head of an entry that has all its
 * points in a file: a series that does not get points anymore does not
 * need them in memory. It keeps its last time, so its points are read from
 * the files and a point before it is refused. Returns false, and does
 * nothing, if it has a point that is only in memory. */
bool mdb_memory_entry_release(const mdb_memory_t *mem, mdb_memory_entry_t *entry);

/* Free the oldest blocks of the entry that are flushed and only have points
 * before a time: the ones of the partitions that the retention deleted,
 * that are not read from the files anymore. */
void mdb_memory_entry_expire(const mdb_memory_t *mem, mdb_memory_entry_t *entry, uint64_t before);

/* The entry forgets its points and its last time: it accepts points of any
 * time after it. It is for a series whose last point is in the future, when
 * the clock went back. With force its points that are only in memory are
 * lost; without it, it returns false and does nothing if it has some. */
bool mdb_memory_entry_reset(const mdb_memory_t *mem, mdb_memory_entry_t *entry, bool force);

/* A copy of the points of an entry that a query needs, compressed like they
 * are in the entry: it is taken with the lock of the series, and the points
 * are decoded without it. The same copy can be used for several entries, one
 * after the other: its memory is used again. It starts with all its fields
 * set to 0.
 *
 * data has the blocks, every one in a position that is a multiple of 8, and
 * after them the bytes of the head. */
typedef struct {
    uint64_t interval;  /* of the entry */
    uint64_t range;     /* of the windows: the one that was asked for, or the
                           one of a query without range */
    uint64_t first_time; /* of the oldest point that the entry has in memory,
                            in the copy or not, if has_points */
    bool has_points;
    uint64_t head_time;
    size_t points;      /* points of its blocks and of its head */
    size_t blocks_num;
    size_t head_offset;
    uint16_t head_num;
    uint16_t head_used;
    uint8_t type;       /* mdb_value_type_t of the points of the head */
    size_t alloc;
    uint8_t *data;
} mdb_memory_copy_t;

/* Copy the points of the entry that are needed to calculate the windows of
 * range milliseconds that end in the num times start, start + step,
 * start + 2 * step ...: the blocks with points of those windows, the block
 * before them, that has the last point before the first window, and the
 * head. If range is 0 the range is the maximum of the step and the interval
 * of the entry.
 * Returns 0, ERANGE if there is no range (the range, the step and the
 * interval of the entry are 0), ENOMEM if there is no memory and EINVAL if
 * the arguments are not valid. With files (mem->flush) the interval of an
 * entry that has none is the one that the files have: its copy without
 * range has 0 as its range and all the points of the entry, and who uses
 * it calculates the range. */
int mdb_memory_copy(const mdb_memory_t *mem, mdb_memory_entry_t *entry, size_t num, uint64_t step,
                    uint64_t start, uint64_t range, mdb_memory_copy_t *copy);

/* Free the memory of the copy. */
void mdb_memory_copy_destroy(mdb_memory_copy_t *copy);

/* Decode the copy->points points of the copy, sorted by time, with their
 * values as doubles. Returns 0, or EIO if a block or the head cannot be
 * decoded. */
int mdb_memory_copy_points(const mdb_memory_copy_t *copy, uint64_t *times, double *values);

/* The same, with only one point for every time: with files the last point
 * of a block can have the time of the first one of the next block, or of
 * the head, that replaced it. num is the number of points that are left in
 * the arrays, that have room for copy->points. */
int mdb_memory_copy_decode(const mdb_memory_copy_t *copy, uint64_t *times, double *values,
                           size_t *num);

/* Calculate the consolidation function cf over the n points, sorted by time,
 * that are in every one of the num windows (time - range, time], for the
 * times start, start + step, start + 2 * step ...
 * The last point before the window is also given to the function (the base of
 * rate, increase, delta, irate, idelta, changes and resets) if when the window starts it is less
 * old than lookback (0 for no limit): one that is exactly lookback old is not
 * given, like the first limit of a window.
 * The points can be the ones of the memory, of the files or of both of them.
 * v has num values, NAN if there is no result, and valid is a bitmap of num
 * bits (can be NULL): the bit n is set if there is a result for the time n,
 * that can be a NAN. Both of them are set by the caller before. scratch has
 * room for n doubles if the function needs it (see mql_cfunc_has_scratch).
 * deadline is a time of mql_clock_ms, or 0 to not have one: if it passes
 * ETIMEDOUT is returned. Returns 0 if not. */
int mdb_memory_windows(mql_cf_e cf, double cfarg, size_t n, const uint64_t *times,
                       const double *values, double *scratch, size_t num, double v[restrict num],
                       uint8_t *valid, uint64_t step, uint64_t start, uint64_t range,
                       uint64_t lookback, uint64_t deadline);

/* Same as mdb_memory_fetch_range with the points of a copy of the entry, that
 * was made with the same num, step, start and range: it does not need the
 * lock of the series. */
int mdb_memory_copy_fetch_range(const mdb_memory_copy_t *copy, mql_cf_e cf, double cfarg,
                                size_t num, double v[restrict num], uint8_t *valid, uint64_t step,
                                uint64_t start, uint64_t lookback, uint64_t deadline);

/* Where the values of the windows of a series go: v and valid have room
 * for all the windows, as the ones of mdb_memory_copy_fetch_range. The series
 * of a state set has one for every state that is asked for, the one of bit:
 * the value of every point is then the bit of its mask, 1 if the state is
 * enabled and 0 if it is not. bit is -1 for the values of the points. */
typedef struct {
    double *v;
    uint8_t *valid;
    int bit;
    uint64_t since; /* the state has no points before this time: it was
                       added to the series then */
} mdb_memory_out_t;

/* The same of mdb_memory_copy_fetch_range for all the outs of a series: its
 * points are decoded once. */
int mdb_memory_copy_fetch_range_outs(const mdb_memory_copy_t *copy, mql_cf_e cf, double cfarg,
                                     size_t num, const mdb_memory_out_t *outs, size_t outs_num,
                                     uint64_t step, uint64_t start, uint64_t lookback,
                                     uint64_t deadline);

/* The windows of all the outs of a series, with its n points sorted by
 * time: the values of val are changed. The outs have no values before:
 * mdb_memory_outs_reset. */
int mdb_memory_outs_windows(mql_cf_e cf, double cfarg, size_t n, const uint64_t *ts, double *val,
                            size_t num, const mdb_memory_out_t *outs, size_t outs_num,
                            uint64_t step, uint64_t start, uint64_t range, uint64_t lookback,
                            uint64_t deadline);

/* No window of the outs has a value. */
void mdb_memory_outs_reset(const mdb_memory_out_t *outs, size_t outs_num, size_t num);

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
int mdb_memory_fetch(mdb_memory_t *mem, mql_cf_e cf, double cfarg, mdb_memory_entry_t *entry,
                     double *v, uint64_t step, uint64_t time, uint64_t range, uint64_t lookback);

/* Same as mdb_memory_fetch for num times: start, start + step, start + 2 * step ...
 * valid is a bitmap of num bits (can be NULL): the bit n is set if there is
 * a result for the time n, that can be a NAN.
 * deadline is a time of mql_clock_ms, or 0 to not have one: if it passes
 * ETIMEDOUT is returned.
 * Only the blocks with points of the times of the query are decoded. */
int mdb_memory_fetch_range(mdb_memory_t *mem, mql_cf_e cf, double cfarg, mdb_memory_entry_t *entry,
                           size_t num,  double v[restrict num], uint8_t *valid, uint64_t step,
                           uint64_t start, uint64_t range, uint64_t lookback, uint64_t deadline);
