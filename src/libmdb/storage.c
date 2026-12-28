// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/storage.h"
#include "libmdb/memory.h"
#include "libmql/cfunction.h"
#include "libmql/util.h"
#include <math.h>
#include <errno.h>

int mdb_storage_init(mdb_storage_ctx_t *storage, mdb_strpool_t *strpool)
{
    if (storage == NULL)
        return -1;

    storage->strpool = strpool;

    if (storage->mem.length == 0)
        storage->mem.length = STORAGE_MEMORY_DEFAULT_LENGTH;
    storage->type = STORAGE_TYPE_MEMORY;

    return mdb_memory_init(&storage->mem);
}

void mdb_storage_destroy(mdb_storage_ctx_t *storage)
{
    if (storage == NULL)
        return;

    return;
}

void mdb_storage_id_destroy(mdb_storage_ctx_t *storage, mdb_storage_id_t *sid)
{
    if ((storage == NULL) || (sid == NULL))
        return;

    if (storage->type == STORAGE_TYPE_MEMORY) {
        mdb_memory_entry_free(&storage->mem, sid->entry);
        sid->entry = NULL;
    }
}

int mdb_storage_id_init(mdb_storage_ctx_t *storage, mdb_storage_id_t *sid, uint64_t interval)
{
    if ((storage == NULL) || (sid == NULL))
        return 0;

    if (storage->type == STORAGE_TYPE_MEMORY) {
        sid->entry = mdb_memory_entry_alloc(&storage->mem, interval);
        return sid->entry != NULL ? 0 : ENOMEM;
    }

    return 0;
}

int mdb_storage_insert(mdb_storage_ctx_t *storage, mdb_storage_id_t *sid,
                       uint64_t time, uint64_t interval, mdb_value_t value)
{
    if ((storage == NULL) || (sid == NULL))
        return -1;

    if (storage->type == STORAGE_TYPE_MEMORY)
        return mdb_memory_insert(&storage->mem, sid->entry, time, interval, value);

    return 0;
}

int mdb_storage_fetch(mdb_storage_ctx_t *storage, mql_cf_e cf, double cfarg, mdb_storage_id_t *sid,
                      double *v, uint64_t step, uint64_t time, uint64_t range, uint64_t lookback)
{
    if ((storage == NULL) || (sid == NULL))
        return EINVAL;

    if (storage->type == STORAGE_TYPE_MEMORY)
        return mdb_memory_fetch(&storage->mem, cf, cfarg, sid->entry, v, step, time, range,
                                lookback);

    /* a storage that cannot be read does not have series without samples */
    return ENOTSUP;
}

int mdb_storage_fetch_range(mdb_storage_ctx_t *storage, mql_cf_e cf, double cfarg,
                            mdb_storage_id_t *sid, double *v, uint8_t *valid, size_t num,
                            uint64_t step, uint64_t start, uint64_t range, uint64_t lookback,
                            uint64_t deadline)
{
    if ((storage == NULL) || (sid == NULL))
        return EINVAL;

    if (storage->type == STORAGE_TYPE_MEMORY)
        return mdb_memory_fetch_range(&storage->mem, cf, cfarg, sid->entry, num, v, valid,
                                      step, start, range, lookback, deadline);

    /* a storage that cannot be read does not have series without samples */
    return ENOTSUP;
}

int mdb_storage_copy(mdb_storage_ctx_t *storage, mdb_storage_id_t *sid, size_t num, uint64_t step,
                     uint64_t start, uint64_t range, mdb_storage_copy_t *copy)
{
    if ((storage == NULL) || (sid == NULL) || (copy == NULL))
        return EINVAL;

    if (storage->type == STORAGE_TYPE_MEMORY)
        return mdb_memory_copy(&storage->mem, sid->entry, num, step, start, range, &copy->mem);

    /* a storage that cannot be read does not have series without samples */
    return ENOTSUP;
}

int mdb_storage_copy_fetch_range(mdb_storage_ctx_t *storage, mql_cf_e cf, double cfarg,
                                 const mdb_storage_copy_t *copy, double *v, uint8_t *valid,
                                 size_t num, uint64_t step, uint64_t start, uint64_t lookback,
                                 uint64_t deadline)
{
    if (v == NULL)
        return EINVAL;

    mdb_storage_out_t out = {.v = v, .valid = valid, .bit = -1};

    return mdb_storage_copy_fetch_range_outs(storage, cf, cfarg, copy, &out, 1, num, step, start,
                                             lookback, deadline);
}

int mdb_storage_copy_fetch_range_outs(mdb_storage_ctx_t *storage, mql_cf_e cf, double cfarg,
                                      const mdb_storage_copy_t *copy, const mdb_storage_out_t *outs,
                                      size_t outs_num, size_t num, uint64_t step, uint64_t start,
                                      uint64_t lookback, uint64_t deadline)
{
    if ((storage == NULL) || (copy == NULL))
        return EINVAL;

    if (storage->type == STORAGE_TYPE_MEMORY)
        return mdb_memory_copy_fetch_range_outs(&copy->mem, cf, cfarg, num, outs, outs_num, step,
                                                start, lookback, deadline);

    return ENOTSUP;
}

void mdb_storage_copy_destroy(mdb_storage_copy_t *copy)
{
    if (copy == NULL)
        return;

    mdb_memory_copy_destroy(&copy->mem);
}

int mdb_storage_copy_fetch_range_files(mdb_storage_ctx_t *storage, const mdb_fileset_t *files,
                                       mdb_fileset_read_t *read, uint32_t metric, uint64_t id,
                                       mql_cf_e cf, double cfarg, const mdb_storage_copy_t *copy,
                                       double *v, uint8_t *valid, size_t num, uint64_t step,
                                       uint64_t start, uint64_t lookback, uint64_t max_bytes,
                                       uint64_t deadline, size_t *points)
{
    if (v == NULL)
        return EINVAL;

    mdb_storage_out_t out = {.v = v, .valid = valid, .bit = -1};

    return mdb_storage_copy_fetch_range_files_outs(storage, files, read, metric, id, cf, cfarg,
                                                   copy, &out, 1, num, step, start, lookback,
                                                   max_bytes, deadline, points);
}

int mdb_storage_copy_fetch_range_files_outs(mdb_storage_ctx_t *storage, const mdb_fileset_t *files,
                                            mdb_fileset_read_t *read, uint32_t metric, uint64_t id,
                                            mql_cf_e cf, double cfarg,
                                            const mdb_storage_copy_t *copy,
                                            const mdb_storage_out_t *outs, size_t outs_num,
                                            size_t num, uint64_t step, uint64_t start,
                                            uint64_t lookback, uint64_t max_bytes,
                                            uint64_t deadline, size_t *points)
{
    if ((storage == NULL) || (copy == NULL) || (read == NULL) || (outs == NULL) ||
        (outs_num == 0))
        return EINVAL;

    const mdb_memory_copy_t *mem = &copy->mem;
    bool has_files = (files != NULL) && (files->num > 0);

    if (points != NULL)
        *points = 0;

    mdb_memory_outs_reset(outs, outs_num, num);

    if (num == 0)
        return 0;

    /* A series without interval in memory: the one of its last strip */
    uint64_t range = mem->range;
    if (range == 0) {
        uint64_t interval = 0;
        if (has_files) {
            int status = mdb_fileset_interval(files, metric, id, read, &interval);
            if (status != 0)
                return status;
        }
        range = MAX(step, interval);
        if (range == 0)
            return ERANGE;
    }

    /* The first window is (from, start]. If the memory has a point that is
     * not after from it has all the points of the windows, and the last
     * one before them: its points are the last ones of the series. */
    uint64_t from = start > range ? start - range : 0;
    uint64_t to = start + (num - 1) * step;

    read->num = 0;
    if (has_files && (!mem->has_points || (mem->first_time > from))) {
        int status = mdb_fileset_read(files, metric, id, from, to,
                                      mem->has_points ? mem->first_time : UINT64_MAX, lookback,
                                      max_bytes, deadline, read);
        if (status != 0)
            return status;
    }

    if ((read->num == 0) && (mem->range != 0)) {
        if (points != NULL)
            *points = mem->points;
        return mdb_memory_copy_fetch_range_outs(mem, cf, cfarg, num, outs, outs_num, step, start,
                                                lookback, deadline);
    }

    size_t n = read->num + mem->points;
    if (n == 0)
        return 0;

    uint64_t *ts = malloc(n * sizeof(*ts));
    double *val = malloc(n * sizeof(*val));
    if ((ts == NULL) || (val == NULL)) {
        free(ts);
        free(val);
        return ENOMEM;
    }

    /* the points of the files, and after them the ones of the memory */
    if (read->num > 0) {
        memcpy(ts, read->times, read->num * sizeof(*ts));
        memcpy(val, read->values, read->num * sizeof(*val));
    }

    int ret = 0;
    size_t mem_num = 0;
    if (mem->points > 0)
        ret = mdb_memory_copy_decode(mem, ts + read->num, val + read->num, &mem_num);
    n = read->num + mem_num;

    if (ret == 0)
        ret = mdb_memory_outs_windows(cf, cfarg, n, ts, val, num, outs, outs_num, step, start,
                                      range, lookback, deadline);

    free(ts);
    free(val);

    if (points != NULL)
        *points = n;

    return ret;
}
