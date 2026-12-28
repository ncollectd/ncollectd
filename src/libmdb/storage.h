/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libmdb/strpool.h"
#include "libmdb/mdb.h"

#include "libmdb/memory.h"
#include "libmdb/fileset.h"

/* Number of points per metric kept in memory by default: some 5 minutes
 * with a point every 5 seconds. */
#define STORAGE_MEMORY_DEFAULT_LENGTH 64

typedef struct {
    mdb_memory_entry_t *entry;
} mdb_storage_id_t;

typedef enum {
    STORAGE_TYPE_MEMORY,
    STORAGE_TYPE_DISK
} mdb_storage_type_t;

typedef struct {
    mdb_strpool_t *strpool;
    mdb_storage_type_t type;
    mdb_memory_t mem;
} mdb_storage_ctx_t;

int mdb_storage_init(mdb_storage_ctx_t *storage, mdb_strpool_t *strpool);

void mdb_storage_destroy(mdb_storage_ctx_t *storage);

void mdb_storage_id_destroy(mdb_storage_ctx_t *storage, mdb_storage_id_t *sid);

int mdb_storage_id_init(mdb_storage_ctx_t *storage, mdb_storage_id_t *sid, uint64_t interval);

/* The points of a series (sid) are read and written with the lock of the
 * series, that the caller has: mdb_storage_accepts, mdb_storage_insert, mdb_storage_copy,
 * mdb_storage_fetch and mdb_storage_fetch_range. */

/* Says what happens with a point of this time if it is inserted in the
 * series: MDB_INSERT_OK if it is stored, or the reason why it is not.
 * Without disk a point is only refused if it is older than the last one of
 * its series. */
static inline mdb_insert_result_t mdb_storage_accepts(const mdb_storage_ctx_t *storage,
                                                      const mdb_storage_id_t *sid, uint64_t time)
{
    if ((storage == NULL) || (sid == NULL) || (sid->entry == NULL))
        return MDB_INSERT_ERROR;

    return mdb_memory_entry_accepts(sid->entry, time) ? MDB_INSERT_OK : MDB_INSERT_LATE;
}

/* Returns 0, or -1 if the point is not stored: its value is not valid or
 * there is no memory. An older point than the last one is ignored, see
 * mdb_storage_accepts. */
int mdb_storage_insert(mdb_storage_ctx_t *storage, mdb_storage_id_t *sid,
                       uint64_t time, uint64_t interval, mdb_value_t value);

/* The last point before the range is the base of some consolidation functions
 * when it is less old than lookback at the start of the range, 0 for no limit.
 * Returns 0, or the reason why the series could not be read: ERANGE if there
 * is no range (the range, the step and the interval of the series are 0),
 * ENOMEM if there is no memory, ENOTSUP if the type of the storage cannot be
 * read and EINVAL if the arguments are not valid. */
int mdb_storage_fetch(mdb_storage_ctx_t *storage, mql_cf_e cf, double cfarg, mdb_storage_id_t *sid,
                      double *v, uint64_t step, uint64_t time, uint64_t range, uint64_t lookback);

/* valid is a bitmap of num bits (can be NULL) with the values that have a result.
 * deadline is a time of mql_clock_ms, or 0 to not have one: if it passes
 * ETIMEDOUT is returned. */
int mdb_storage_fetch_range(mdb_storage_ctx_t *storage, mql_cf_e cf, double cfarg,
                            mdb_storage_id_t *sid, double *v, uint8_t *valid, size_t num,
                            uint64_t step, uint64_t start, uint64_t range, uint64_t lookback,
                            uint64_t deadline);

/* The points of a series that a query needs: they are copied with the lock
 * of the series (mdb_storage_copy), and the result of the query is calculated
 * with the copy and without the lock (mdb_storage_copy_fetch_range), that has
 * the same result than mdb_storage_fetch_range.
 * A copy starts with all its fields set to 0, and it can be used for several
 * series, one after the other, before it is destroyed. */
typedef struct {
    mdb_memory_copy_t mem;
} mdb_storage_copy_t;

/* Returns 0, or ERANGE, ENOMEM, ENOTSUP or EINVAL like mdb_storage_fetch_range. */
int mdb_storage_copy(mdb_storage_ctx_t *storage, mdb_storage_id_t *sid, size_t num, uint64_t step,
                     uint64_t start, uint64_t range, mdb_storage_copy_t *copy);

/* num, step and start are the ones of the copy. */
int mdb_storage_copy_fetch_range(mdb_storage_ctx_t *storage, mql_cf_e cf, double cfarg,
                                 const mdb_storage_copy_t *copy, double *v, uint8_t *valid,
                                 size_t num, uint64_t step, uint64_t start, uint64_t lookback,
                                 uint64_t deadline);

/* Where the values of the windows of a series go, see mdb_memory_out_t: the
 * series of a state set has one for every state that is asked for. */
typedef mdb_memory_out_t mdb_storage_out_t;

/* The same for all the outs of a series: its points are decoded once. */
int mdb_storage_copy_fetch_range_outs(mdb_storage_ctx_t *storage, mql_cf_e cf, double cfarg,
                                      const mdb_storage_copy_t *copy, const mdb_storage_out_t *outs,
                                      size_t outs_num, size_t num, uint64_t step, uint64_t start,
                                      uint64_t lookback, uint64_t deadline);

/* Number of points of the copy: the ones that the query reads. */
static inline size_t mdb_storage_copy_points(const mdb_storage_copy_t *copy)
{
    return copy->mem.points;
}

void mdb_storage_copy_destroy(mdb_storage_copy_t *copy);

/* The same result of mdb_storage_copy_fetch_range for a series that also has
 * points in the data files (can be NULL): the points that the copy of its
 * memory does not have are read from them. metric and id are the key of
 * the series in the files, and read is the memory to read them, that is
 * used for several series (see mdb_fileset_read).
 * Only what is before the oldest point that the series has in memory is
 * read from the files: the memory has the last points of the series.
 * max_bytes is what can be read of the files: EFBIG if it is not enough.
 * points, if it is not NULL, is the number of points that were read. */
int mdb_storage_copy_fetch_range_files(mdb_storage_ctx_t *storage, const mdb_fileset_t *files,
                                       mdb_fileset_read_t *read, uint32_t metric, uint64_t id,
                                       mql_cf_e cf, double cfarg, const mdb_storage_copy_t *copy,
                                       double *v, uint8_t *valid, size_t num, uint64_t step,
                                       uint64_t start, uint64_t lookback, uint64_t max_bytes,
                                       uint64_t deadline, size_t *points);

/* The same for all the outs of a series: its points are read once of the
 * files, and decoded once. */
int mdb_storage_copy_fetch_range_files_outs(mdb_storage_ctx_t *storage, const mdb_fileset_t *files,
                                            mdb_fileset_read_t *read, uint32_t metric, uint64_t id,
                                            mql_cf_e cf, double cfarg,
                                            const mdb_storage_copy_t *copy,
                                            const mdb_storage_out_t *outs, size_t outs_num,
                                            size_t num, uint64_t step, uint64_t start,
                                            uint64_t lookback, uint64_t max_bytes,
                                            uint64_t deadline, size_t *points);
