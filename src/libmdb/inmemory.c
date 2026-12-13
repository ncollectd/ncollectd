// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/storage.h"
#include "libmdb/inmemory.h"
#include "libmql/cfunction.h"
#include "libmql/util.h"
#include <math.h>
#include <errno.h>

int inmemory_init(inmemory_t *mem)
{
    if ((mem == NULL) || (mem->length == 0))
        return -1;

    if (mem->length > INMEMORY_MAX_LENGTH)
        mem->length = INMEMORY_MAX_LENGTH;

    /* Two blocks have the points that are kept: an entry never has many
     * more points than them, and a block is not too small. */
    mem->head_length = mem->length / 2;
    if (mem->head_length < INMEMORY_MIN_BLOCK_POINTS)
        mem->head_length = INMEMORY_MIN_BLOCK_POINTS;
    if (mem->head_length > MDB_BLOCK_POINTS)
        mem->head_length = MDB_BLOCK_POINTS;

    /* The blocks that have length points when all of them are full, the
     * one that is freed after a new one is added and another one for the
     * blocks that are sealed before they are full. */
    mem->max_blocks = (mem->length + mem->head_length - 1) / mem->head_length + 2;

    return 0;
}

static size_t inmemory_entry_base_size(const inmemory_t *mem)
{
    return sizeof(inmemory_entry_t) + mem->max_blocks * sizeof(mdb_block_t *);
}

inmemory_entry_t *inmemory_entry_alloc(const inmemory_t *mem, uint64_t interval)
{
    if ((mem == NULL) || (mem->head_length == 0))
        return NULL;

    inmemory_entry_t *entry = calloc(1, inmemory_entry_base_size(mem));
    if (entry == NULL)
        return NULL;

    entry->interval = interval;
    entry->type = MDB_VALUE_TYPE_GAUGE_FLOAT64;

    return entry;
}

void inmemory_entry_free(const inmemory_t *mem, inmemory_entry_t *entry)
{
    if ((mem == NULL) || (entry == NULL))
        return;

    mdb_block_t **blocks = inmemory_entry_blocks(mem, entry);
    for (size_t i = 0; i < entry->blocks_num; i++)
        free(blocks[(entry->blocks_start + i) % mem->max_blocks]);

    free(entry->head);
    free(entry);
}

size_t inmemory_entry_size(const inmemory_t *mem, inmemory_entry_t *entry)
{
    if ((mem == NULL) || (entry == NULL))
        return 0;

    size_t size = inmemory_entry_base_size(mem) + entry->head_size;

    mdb_block_t **blocks = inmemory_entry_blocks(mem, entry);
    for (size_t i = 0; i < entry->blocks_num; i++)
        size += mdb_block_size(blocks[(entry->blocks_start + i) % mem->max_blocks]);

    return size;
}

/* How the values of a type are encoded in the head */
static mdb_codec_stream_kind_t inmemory_stream_kind(uint8_t type)
{
    switch ((mdb_value_type_t)type) {
    case MDB_VALUE_TYPE_GAUGE_FLOAT64:
    case MDB_VALUE_TYPE_COUNTER_FLOAT64:
        return MDB_CODEC_STREAM_FLOAT;
    case MDB_VALUE_TYPE_COUNTER_UINT64:
        return MDB_CODEC_STREAM_DELTA2;
    case MDB_VALUE_TYPE_GAUGE_INT64:
    case MDB_VALUE_TYPE_BOOL:
        return MDB_CODEC_STREAM_DELTA;
    case MDB_VALUE_TYPE_INFO:
        break;
    }

    return MDB_CODEC_STREAM_NONE;
}

/* Add a point to the head, that has room for it in its points.
 * Returns -1 if there is no memory for its bytes. */
static int inmemory_head_append(const inmemory_t *mem, inmemory_entry_t *entry,
                                uint64_t time, mdb_point_value_t value)
{
    if (((size_t)entry->head_used + MDB_CODEC_STREAM_MAX_SIZE) > entry->head_size) {
        size_t max_size = mem->head_length * MDB_CODEC_STREAM_MAX_SIZE;
        /* It grows a quarter every time: it is not freed when the head is
         * sealed, and the next heads of the series need the same bytes */
        size_t size = entry->head_size == 0 ? 64
                                            : (size_t)entry->head_size + entry->head_size / 4;
        if (size < ((size_t)entry->head_used + MDB_CODEC_STREAM_MAX_SIZE))
            size = (size_t)entry->head_used + MDB_CODEC_STREAM_MAX_SIZE;
        if (size > max_size)
            size = max_size;
        if (size > UINT16_MAX)
            return -1;

        uint8_t *head = realloc(entry->head, size);
        if (head == NULL)
            return -1;
        entry->head = head;
        entry->head_size = (uint16_t)size;
    }

    if (entry->head_num == 0) {
        entry->head_used = 0;
        entry->head_state = (mdb_codec_stream_t){.time = time};
    }

    size_t size = mdb_codec_stream_encode(&entry->head_state, inmemory_stream_kind(entry->type),
                                          time, value.uint64, entry->head + entry->head_used);
    entry->head_used = (uint16_t)(entry->head_used + size);
    entry->head_num++;

    return 0;
}

int inmemory_entry_head(const inmemory_t *mem, inmemory_entry_t *entry,
                        uint64_t *times, mdb_point_value_t *values)
{
    if ((mem == NULL) || (entry == NULL) || (times == NULL) || (values == NULL))
        return EINVAL;

    size_t num = entry->head_num;
    mdb_codec_stream_kind_t kind = inmemory_stream_kind(entry->type);
    mdb_codec_stream_t state = {.time = entry->head_time};
    size_t pos = 0;

    for (size_t i = 0; i < num; i++) {
        uint64_t value = 0;
        size_t size = mdb_codec_stream_decode(&state, kind, entry->head + pos,
                                              entry->head_used - pos, &times[i], &value);
        if (size == 0)
            return EIO;
        pos += size;
        values[i].uint64 = entry->type == MDB_VALUE_TYPE_INFO ? 1 : value;
    }

    return 0;
}

static void inmemory_drop_block(const inmemory_t *mem, inmemory_entry_t *entry)
{
    mdb_block_t **blocks = inmemory_entry_blocks(mem, entry);
    mdb_block_t *block = blocks[entry->blocks_start];

    entry->blocks_points -= block->num;
    free(block);

    blocks[entry->blocks_start] = NULL;
    entry->blocks_start = (uint16_t)((entry->blocks_start + 1) % mem->max_blocks);
    entry->blocks_num--;
}

static void inmemory_head_reset(inmemory_entry_t *entry)
{
    entry->head_num = 0;
    entry->head_used = 0;
}

/* Seal the points of the head in a new block and leave the head empty. */
static int inmemory_seal(const inmemory_t *mem, inmemory_entry_t *entry)
{
    size_t num = entry->head_num;

    if (num > 0) {
        uint64_t times[MDB_BLOCK_POINTS];
        mdb_point_value_t values[MDB_BLOCK_POINTS];

        if (inmemory_entry_head(mem, entry, times, values) != 0)
            return -1;

        mdb_block_t *block = mdb_block_encode((mdb_value_type_t)entry->type, num,
                                              times, values);
        if (block == NULL)
            return -1;

        if (entry->blocks_num == mem->max_blocks)
            inmemory_drop_block(mem, entry);

        mdb_block_t **blocks = inmemory_entry_blocks(mem, entry);
        blocks[(entry->blocks_start + entry->blocks_num) % mem->max_blocks] = block;
        entry->blocks_num++;
        entry->blocks_points += block->num;

        /* The oldest blocks that are not needed to have length points */
        while (entry->blocks_num > 1) {
            mdb_block_t *oldest = blocks[entry->blocks_start];
            if ((entry->blocks_points - oldest->num) < mem->length)
                break;
            inmemory_drop_block(mem, entry);
        }
    }

    inmemory_head_reset(entry);

    return 0;
}

/* Remove the last point of the head, that is not empty: its points are
 * encoded again without the last one. */
static int inmemory_head_pop(const inmemory_t *mem, inmemory_entry_t *entry)
{
    uint64_t times[MDB_BLOCK_POINTS];
    mdb_point_value_t values[MDB_BLOCK_POINTS];

    if (inmemory_entry_head(mem, entry, times, values) != 0)
        return -1;

    size_t num = (size_t)entry->head_num - 1;
    inmemory_head_reset(entry);
    for (size_t i = 0; i < num; i++) {
        /* they were in the buffer with one point more */
        if (inmemory_head_append(mem, entry, times[i], values[i]) != 0)
            return -1;
    }

    return 0;
}

int inmemory_insert(inmemory_t *mem, inmemory_entry_t *entry,
                    uint64_t time, uint64_t interval, mdb_value_t value)
{
    if ((mem == NULL) || (entry == NULL))
        return -1;

    if (mem->head_length == 0)
        return -1;

    mdb_point_value_t pvalue = {.uint64 = 0};

    switch(value.type) {
    case MDB_VALUE_TYPE_GAUGE_FLOAT64:
    case MDB_VALUE_TYPE_COUNTER_FLOAT64:
        pvalue.float64 = value.float64;
        break;
    case MDB_VALUE_TYPE_GAUGE_INT64:
        pvalue.int64 = value.int64;
        break;
    case MDB_VALUE_TYPE_COUNTER_UINT64:
        pvalue.uint64 = value.uint64;
        break;
    case MDB_VALUE_TYPE_BOOL:
        pvalue.uint64 = value.boolean ? 1 : 0;
        break;
    case MDB_VALUE_TYPE_INFO:
        pvalue.uint64 = 1;
        break;
    default:
        return -1;
    }

    /* The last point of the entry is always in the head: the head is sealed
     * when it is full and there is a new point, never before. */
    if (inmemory_entry_points(entry) > 0) {
        if (time < entry->last_time) /* Out of order points are not supported. */
            return 0;
        if ((time == entry->last_time) && (entry->head_num > 0)) {
            /* Duplicate point: the last value wins. The old one is removed
             * and the new one is stored like any other, it can have another type. */
            if (inmemory_head_pop(mem, entry) != 0)
                return -1;
        }
    }

    /* The head only has points of one type, with times of less than 2^32
     * milliseconds after the first one: the ones of a block. */
    if ((entry->head_num > 0) &&
        ((entry->type != (uint8_t)value.type) || (entry->head_num == mem->head_length) ||
         ((time - entry->head_time) > UINT32_MAX))) {
        if (inmemory_seal(mem, entry) != 0)
            return -1;
    }

    if (entry->head_num == 0) {
        entry->head_time = time;
        entry->type = (uint8_t)value.type;
    }

    if (inmemory_head_append(mem, entry, time, pvalue) != 0)
        return -1;

    entry->last_time = time;
    entry->last_update = time;
    if (interval > 0)
        entry->interval = interval;

    return 0;
}

int inmemory_fetch_range(inmemory_t *mem, mql_cf_e cf, double cfarg, inmemory_entry_t *entry,
                         size_t num, double v[restrict num], uint8_t *valid, uint64_t step,
                         uint64_t start, uint64_t range, uint64_t lookback, uint64_t deadline)
{
    if ((mem == NULL) || (entry == NULL) || (v == NULL))
        return EINVAL;

    for (size_t i = 0; i < num; i++)
        v[i] = NAN;

    if (valid != NULL)
        memset(valid, 0, (num + 7) / 8);

    if (num == 0)
        return 0;

    if ((step == 0) && (num > 1))
        return EINVAL;

    /* A function over time without an explicit range uses the step of the
     * query, or the interval of the metric if it is bigger. */
    if (range == 0)
        range = MAX(step, entry->interval);
    if (range == 0)
        return ERANGE;

    if (inmemory_entry_points(entry) == 0)
        return 0;

    /* The blocks with points of the windows of the query: the ones that end
     * after the first window starts and start before the last one ends, and
     * the block before them, that has the last point before the first window. */
    uint64_t end = start + (num - 1) * step;
    mdb_block_t **blocks = inmemory_entry_blocks(mem, entry);
    size_t first_block = 0;
    size_t last_block = 0; /* the first one that is not read */
    size_t n = entry->head_num;

    for (size_t i = 0; i < entry->blocks_num; i++) {
        mdb_block_t *block = blocks[(entry->blocks_start + i) % mem->max_blocks];
        if (block->time > end)
            break;
        if ((mdb_block_last_time(block) + range) <= start)
            first_block = i;
        last_block = i + 1;
    }

    for (size_t i = first_block; i < last_block; i++)
        n += blocks[(entry->blocks_start + i) % mem->max_blocks]->num;

    if (n == 0)
        return 0;

    /* The functions that sort the points of a window work in an array with
       room for all of them, allocated once for all the windows. */
    bool has_scratch = mql_cfunc_has_scratch(cf);

    uint64_t *ts = malloc(n * sizeof(*ts));
    double *val = malloc(n * sizeof(*val));
    double *scratch = has_scratch ? malloc(n * sizeof(*scratch)) : NULL;
    if ((ts == NULL) || (val == NULL) || (has_scratch && (scratch == NULL))) {
        free(ts);
        free(val);
        free(scratch);
        return ENOMEM;
    }

    n = 0;
    for (size_t i = first_block; i < last_block; i++) {
        mdb_block_t *block = blocks[(entry->blocks_start + i) % mem->max_blocks];
        if (mdb_block_decode_double(block, ts + n, val + n) != 0) {
            free(ts);
            free(val);
            free(scratch);
            return EIO;
        }
        n += block->num;
    }

    if (entry->head_num > 0) {
        mdb_point_value_t head_values[MDB_BLOCK_POINTS];

        if (inmemory_entry_head(mem, entry, ts + n, head_values) != 0) {
            free(ts);
            free(val);
            free(scratch);
            return EIO;
        }
        for (size_t i = 0; i < entry->head_num; i++)
            val[n + i] = mdb_point_value_double((mdb_value_type_t)entry->type, head_values[i]);
        n += entry->head_num;
    }

    size_t lo = 0; /* first point inside the window */
    size_t hi = 0; /* first point after the window */
    size_t work = 0; /* points processed since the clock was read */
    int ret = 0;

    for (size_t i = 0; i < num; i++) {
        uint64_t time = start + i * step;

        /* The window is (time - range, time] */
        while ((hi < n) && (ts[hi] <= time))
            hi++;
        while ((lo < hi) && ((ts[lo] + range) <= time))
            lo++;

        /* The last point before the window is the value of the series when
         * the window starts, like a selector with a range of the lookback sees
         * it: it is not used if it is the lookback old, or older, at that time. After a gap in
         * the series the changes of the time without points are not counted
         * in the first window that has points again. */
        bool has_prev = false;
        double prev_val = NAN;
        uint64_t prev_ts = 0;
        if ((lo > 0) && ((lookback == 0) || ((ts[lo - 1] + range + lookback) > time))) {
            has_prev = true;
            prev_val = val[lo - 1];
            prev_ts = ts[lo - 1];
        }

        double result = NAN;
        if (mql_eval_cfunction(cf, cfarg, has_prev, prev_val, prev_ts,
                               hi - lo, val + lo, ts + lo, scratch, time, &result)) {
            v[i] = result;
            if (valid != NULL)
                valid[i >> 3] |= (uint8_t)(1U << (i & 7));
        }

        /* The work of a step is the points of its window */
        work += hi - lo + 1;
        if (work >= MQL_DEADLINE_WORK) {
            work = 0;
            if (mql_deadline_passed(deadline)) {
                ret = ETIMEDOUT;
                break;
            }
        }
    }

    free(ts);
    free(val);
    free(scratch);

    return ret;
}

int inmemory_fetch(inmemory_t *mem, mql_cf_e cf, double cfarg, inmemory_entry_t *entry,
                   double *v, uint64_t step, uint64_t time, uint64_t range, uint64_t lookback)
{
    if (v == NULL)
        return EINVAL;

    *v = NAN;

    return inmemory_fetch_range(mem, cf, cfarg, entry, 1, v, NULL, step, time, range, lookback,
                                0);
}
