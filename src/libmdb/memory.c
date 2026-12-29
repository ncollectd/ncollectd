// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/common.h"
#include "libmdb/storage.h"
#include "libmdb/memory.h"
#include "libmql/cfunction.h"
#include "libmql/util.h"
#include <math.h>
#include <errno.h>

int mdb_memory_init(mdb_memory_t *mem)
{
    if ((mem == NULL) || (mem->length == 0))
        return -1;

    if (mem->length > MEMORY_MAX_LENGTH)
        mem->length = MEMORY_MAX_LENGTH;

    /* The head, and a block, always have the same points: the size of the
     * blocks of the files does not depend on the points that are kept in
     * memory. */
    mem->head_length = MDB_BLOCK_POINTS;

    /* The blocks that have length points when all of them are full, the
     * one that is freed after a new one is added and another one for the
     * blocks that are sealed before they are full. */
    mem->max_blocks = (mem->length + mem->head_length - 1) / mem->head_length + 2;

    return 0;
}

static size_t memory_entry_base_size(const mdb_memory_t *mem)
{
    return sizeof(mdb_memory_entry_t) + mem->max_blocks * sizeof(mdb_block_t *);
}

mdb_memory_entry_t *mdb_memory_entry_alloc(const mdb_memory_t *mem, uint64_t interval)
{
    if ((mem == NULL) || (mem->head_length == 0))
        return NULL;

    mdb_memory_entry_t *entry = calloc(1, memory_entry_base_size(mem));
    if (entry == NULL)
        return NULL;

    entry->interval = interval;
    entry->type = MDB_VALUE_TYPE_GAUGE_FLOAT64;
    entry->blocks = entry->ring;
    entry->blocks_alloc = (uint16_t)mem->max_blocks;

    return entry;
}

void mdb_memory_entry_free(const mdb_memory_t *mem, mdb_memory_entry_t *entry)
{
    if ((mem == NULL) || (entry == NULL))
        return;

    for (size_t i = 0; i < entry->blocks_num; i++)
        free(entry->blocks[(entry->blocks_start + i) % entry->blocks_alloc]);
    if ((mem->stats != NULL) && (entry->blocks_num > 0))
        __atomic_add_fetch(&mem->stats->freed, entry->blocks_num, __ATOMIC_RELAXED);

    if (entry->blocks != entry->ring)
        free(entry->blocks);
    free(entry->head);
    free(entry);
}

size_t mdb_memory_entry_size(const mdb_memory_t *mem, mdb_memory_entry_t *entry)
{
    if ((mem == NULL) || (entry == NULL))
        return 0;

    size_t size = memory_entry_base_size(mem) + entry->head_size;

    if (entry->blocks != entry->ring)
        size += entry->blocks_alloc * sizeof(mdb_block_t *);

    for (size_t i = 0; i < entry->blocks_num; i++)
        size += mdb_block_size(entry->blocks[(entry->blocks_start + i) % entry->blocks_alloc]);

    return size;
}

/* How the values of a type are encoded in the head */
static mdb_codec_stream_kind_t memory_stream_kind(uint8_t type)
{
    switch ((mdb_value_type_t)type) {
    case MDB_VALUE_TYPE_GAUGE_FLOAT64:
    case MDB_VALUE_TYPE_COUNTER_FLOAT64:
        return MDB_CODEC_STREAM_FLOAT;
    case MDB_VALUE_TYPE_COUNTER_UINT64:
        return MDB_CODEC_STREAM_DELTA2;
    case MDB_VALUE_TYPE_GAUGE_INT64:
    case MDB_VALUE_TYPE_STATE_SET:
        /* a mask that changes few times */
        return MDB_CODEC_STREAM_DELTA;
    case MDB_VALUE_TYPE_INFO:
        break;
    }

    return MDB_CODEC_STREAM_NONE;
}

/* Add a point to the head, that has room for it in its points.
 * Returns -1 if there is no memory for its bytes. */
static int memory_head_append(const mdb_memory_t *mem, mdb_memory_entry_t *entry,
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

    size_t size = mdb_codec_stream_encode(&entry->head_state, memory_stream_kind(entry->type),
                                          time, value.uint64, entry->head + entry->head_used);
    entry->head_used = (uint16_t)(entry->head_used + size);
    entry->head_num++;

    return 0;
}

/* Decode the num points of a head: of an entry or of a copy of it. */
static int memory_head_decode(uint8_t type, uint64_t head_time, size_t num,
                              const uint8_t *head, size_t head_used,
                              uint64_t *times, mdb_point_value_t *values)
{
    mdb_codec_stream_kind_t kind = memory_stream_kind(type);
    mdb_codec_stream_t state = {.time = head_time};
    size_t pos = 0;

    for (size_t i = 0; i < num; i++) {
        uint64_t value = 0;
        size_t size = mdb_codec_stream_decode(&state, kind, head + pos, head_used - pos,
                                              &times[i], &value);
        if (size == 0)
            return EIO;
        pos += size;
        values[i].uint64 = type == MDB_VALUE_TYPE_INFO ? 1 : value;
    }

    return 0;
}

int mdb_memory_entry_head(const mdb_memory_t *mem, mdb_memory_entry_t *entry,
                          uint64_t *times, mdb_point_value_t *values)
{
    if ((mem == NULL) || (entry == NULL) || (times == NULL) || (values == NULL))
        return EINVAL;

    return memory_head_decode(entry->type, entry->head_time, entry->head_num,
                              entry->head, entry->head_used, times, values);
}

static void memory_drop_block(const mdb_memory_t *mem, mdb_memory_entry_t *entry)
{
    mdb_block_t *block = entry->blocks[entry->blocks_start];

    entry->blocks_points -= block->num;
    free(block);
    if (mem->stats != NULL)
        __atomic_add_fetch(&mem->stats->freed, 1, __ATOMIC_RELAXED);

    entry->blocks[entry->blocks_start] = NULL;
    entry->blocks_start = (uint16_t)((entry->blocks_start + 1) % entry->blocks_alloc);
    entry->blocks_num--;
    if (entry->blocks_flushed > 0)
        entry->blocks_flushed--;
}

/* Move the blocks to another ring, of alloc pointers, that has room for all
 * of them: the oldest block is its first one. The ring that is left is
 * freed if it is not the one of the entry. */
static void memory_ring_move(mdb_memory_entry_t *entry, mdb_block_t **ring, size_t alloc)
{
    mdb_block_t **blocks = entry->blocks;

    for (size_t i = 0; i < entry->blocks_num; i++)
        ring[i] = blocks[(entry->blocks_start + i) % entry->blocks_alloc];
    for (size_t i = entry->blocks_num; i < alloc; i++)
        ring[i] = NULL;

    if (blocks != entry->ring)
        free(blocks);

    entry->blocks = ring;
    entry->blocks_start = 0;
    entry->blocks_alloc = (uint16_t)alloc;
}

/* The oldest block has points of the time that is kept: without it the
 * points that are left do not start that time before the last point. */
static bool memory_duration_needs(const mdb_memory_t *mem, mdb_memory_entry_t *entry)
{
    if ((mem->duration == 0) || (entry->blocks_num == 0))
        return false;

    /* the first point that is left: the one of the next block, or of the head */
    uint64_t first = entry->head_time;
    if (entry->blocks_num > 1)
        first = entry->blocks[(entry->blocks_start + 1) % entry->blocks_alloc]->time;
    else if (entry->head_num == 0)
        return true;

    return (entry->last_time < first) || ((entry->last_time - first) < mem->duration);
}

/* Make room in the ring for a block more. The oldest blocks are freed if
 * they are flushed and the duration does not need them: if not, the ring
 * grows. */
static int memory_ring_room(const mdb_memory_t *mem, mdb_memory_entry_t *entry)
{
    while ((entry->blocks_num >= mem->max_blocks) && (entry->blocks_flushed > 0) &&
           !memory_duration_needs(mem, entry))
        memory_drop_block(mem, entry);

    if (entry->blocks_num < mem->max_blocks) {
        /* the ring of the entry is enough again */
        if (entry->blocks != entry->ring)
            memory_ring_move(entry, entry->ring, mem->max_blocks);
        return 0;
    }

    if (entry->blocks_num < entry->blocks_alloc)
        return 0;

    size_t alloc = (size_t)entry->blocks_alloc * 2;
    if (alloc > UINT16_MAX)
        alloc = UINT16_MAX;
    if (alloc <= entry->blocks_num) {
        /* The ring cannot grow more: only a block that is not flushed is
         * kept then. */
        if (entry->blocks_flushed == 0)
            return -1;
        memory_drop_block(mem, entry);
        return 0;
    }

    mdb_block_t **ring = malloc(alloc * sizeof(*ring));
    if (ring == NULL)
        return -1;

    memory_ring_move(entry, ring, alloc);

    return 0;
}

/* Free the oldest blocks that are flushed and are not needed to have
 * length points, nor the points of the duration. */
static void memory_drop_flushed(const mdb_memory_t *mem, mdb_memory_entry_t *entry)
{
    while ((entry->blocks_num > 1) && (entry->blocks_flushed > 0)) {
        mdb_block_t *oldest = entry->blocks[entry->blocks_start];
        if ((entry->blocks_points - oldest->num) < mem->length)
            break;
        if (memory_duration_needs(mem, entry))
            break;
        memory_drop_block(mem, entry);
    }
}

static void memory_head_reset(mdb_memory_entry_t *entry)
{
    entry->head_num = 0;
    entry->head_used = 0;
}

/* Seal the points of the head in a new block and leave the head empty. With
 * partitions a block does not have points of two of them: the head is
 * sealed in a block for every partition that it has points of. */
static int memory_seal(const mdb_memory_t *mem, mdb_memory_entry_t *entry)
{
    size_t num = entry->head_num;

    if (num > 0) {
        uint64_t times[MDB_BLOCK_POINTS];
        mdb_point_value_t values[MDB_BLOCK_POINTS];

        if (mdb_memory_entry_head(mem, entry, times, values) != 0)
            return -1;

        size_t first = 0;
        while (first < num) {
            size_t last = num;
            if (mem->partition > 0) {
                uint64_t partition = times[first] / mem->partition;
                last = first + 1;
                while ((last < num) && ((times[last] / mem->partition) == partition))
                    last++;
            }

            mdb_block_t *block = mdb_block_encode((mdb_value_type_t)entry->type, last - first,
                                                  times + first, values + first);
            if ((block == NULL) || (memory_ring_room(mem, entry) != 0)) {
                free(block);
                /* the points that are in a block are not in the head */
                if (first > 0) {
                    memory_head_reset(entry);
                    entry->head_time = times[first];
                    for (size_t i = first; i < num; i++) {
                        if (memory_head_append(mem, entry, times[i], values[i]) != 0)
                            break;
                    }
                }
                return -1;
            }

            entry->blocks[(entry->blocks_start + entry->blocks_num) % entry->blocks_alloc] =
                block;
            entry->blocks_num++;
            entry->blocks_points += block->num;
            if (mem->stats != NULL)
                __atomic_add_fetch(&mem->stats->sealed, 1, __ATOMIC_RELAXED);

            first = last;
        }

        /* without disk there is nothing to wait for */
        if (!mem->flush)
            entry->blocks_flushed = entry->blocks_num;

        memory_drop_flushed(mem, entry);
    }

    memory_head_reset(entry);

    return 0;
}

size_t mdb_memory_entry_flush_begin(const mdb_memory_t *mem, mdb_memory_entry_t *entry, int *status)
{
    if (status != NULL)
        *status = 0;

    if ((mem == NULL) || (entry == NULL))
        return 0;

    entry->blocks_flushing = 0;

    if (memory_seal(mem, entry) != 0) {
        if (status != NULL)
            *status = -1;
        return 0;
    }

    entry->blocks_flushing = (uint16_t)(entry->blocks_num - entry->blocks_flushed);

    return entry->blocks_flushing;
}

void mdb_memory_entry_flush_end(const mdb_memory_t *mem, mdb_memory_entry_t *entry)
{
    if ((mem == NULL) || (entry == NULL) || (entry->blocks_flushing == 0))
        return;

    size_t num = entry->blocks_flushing;
    entry->blocks_flushing = 0;
    mdb_memory_entry_flushed(mem, entry, num);
}

int mdb_memory_entry_seal(const mdb_memory_t *mem, mdb_memory_entry_t *entry)
{
    if ((mem == NULL) || (entry == NULL))
        return -1;

    return memory_seal(mem, entry);
}

void mdb_memory_entry_flushed(const mdb_memory_t *mem, mdb_memory_entry_t *entry, size_t num)
{
    if ((mem == NULL) || (entry == NULL))
        return;

    size_t pending = (size_t)entry->blocks_num - entry->blocks_flushed;
    if (num > pending)
        num = pending;
    entry->blocks_flushed = (uint16_t)(entry->blocks_flushed + num);

    /* the blocks that were kept only until they were in a file */
    while ((entry->blocks_num > mem->max_blocks) && (entry->blocks_flushed > 0) &&
           !memory_duration_needs(mem, entry))
        memory_drop_block(mem, entry);
    memory_drop_flushed(mem, entry);

    if ((entry->blocks != entry->ring) && (entry->blocks_num <= mem->max_blocks))
        memory_ring_move(entry, entry->ring, mem->max_blocks);
}

/* Remove the last point of the head, that is not empty: its points are
 * encoded again without the last one. */
/* Free all the blocks, and the bytes of the head: the entry is as a new
 * one, with the ring that it has after it. */
static void memory_entry_empty(const mdb_memory_t *mem, mdb_memory_entry_t *entry)
{
    /* all of them are freed, also the ones that are not flushed */
    entry->blocks_flushed = entry->blocks_num;
    entry->blocks_flushing = 0;
    while (entry->blocks_num > 0)
        memory_drop_block(mem, entry);

    if (entry->blocks != entry->ring)
        memory_ring_move(entry, entry->ring, mem->max_blocks);

    sfree(&entry->head);
    entry->head_size = 0;
    memory_head_reset(entry);
}

bool mdb_memory_entry_release(const mdb_memory_t *mem, mdb_memory_entry_t *entry)
{
    if ((mem == NULL) || (entry == NULL) || !mdb_memory_entry_flushed_all(entry))
        return false;

    memory_entry_empty(mem, entry);

    return true;
}

void mdb_memory_entry_expire(const mdb_memory_t *mem, mdb_memory_entry_t *entry, uint64_t before)
{
    if ((mem == NULL) || (entry == NULL))
        return;

    while ((entry->blocks_num > 0) && (entry->blocks_flushed > 0) &&
           (entry->blocks_flushing == 0) &&
           (mdb_block_last_time(entry->blocks[entry->blocks_start]) < before))
        memory_drop_block(mem, entry);

    if ((entry->blocks != entry->ring) && (entry->blocks_num <= mem->max_blocks))
        memory_ring_move(entry, entry->ring, mem->max_blocks);
}

bool mdb_memory_entry_reset(const mdb_memory_t *mem, mdb_memory_entry_t *entry, bool force)
{
    if ((mem == NULL) || (entry == NULL))
        return false;

    if (!force && !mdb_memory_entry_flushed_all(entry))
        return false;

    memory_entry_empty(mem, entry);
    entry->flags &= (uint8_t)~MEMORY_HAS_LAST;
    entry->flags |= MEMORY_FORGOT;
    entry->last_time = 0;

    return true;
}

static int memory_head_pop(const mdb_memory_t *mem, mdb_memory_entry_t *entry)
{
    uint64_t times[MDB_BLOCK_POINTS];
    mdb_point_value_t values[MDB_BLOCK_POINTS];

    if (mdb_memory_entry_head(mem, entry, times, values) != 0)
        return -1;

    size_t num = (size_t)entry->head_num - 1;
    memory_head_reset(entry);
    for (size_t i = 0; i < num; i++) {
        /* they were in the buffer with one point more */
        if (memory_head_append(mem, entry, times[i], values[i]) != 0)
            return -1;
    }

    return 0;
}

int mdb_memory_insert(mdb_memory_t *mem, mdb_memory_entry_t *entry,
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
    case MDB_VALUE_TYPE_INFO:
        pvalue.uint64 = 1;
        break;
    case MDB_VALUE_TYPE_STATE_SET:
        pvalue.uint64 = value.uint64;
        break;
    default:
        return -1;
    }

    /* Without files the last point of the entry is always in the head: the
     * head is sealed when it is full and there is a new point, never
     * before. With them a flush seals it too, and the last point can be in
     * a block or only in a file: a point with its time is then one more. */
    if ((entry->flags & MEMORY_HAS_LAST) != 0) {
        if (time < entry->last_time) /* Out of order points are not supported. */
            return 0;
        if ((time == entry->last_time) && (entry->head_num > 0)) {
            /* Duplicate point: the last value wins. The old one is removed
             * and the new one is stored like any other, it can have another type. */
            if (memory_head_pop(mem, entry) != 0)
                return -1;
        }
    }

    /* The head only has points of one type, with times of less than 2^32
     * milliseconds after the first one: the ones of a block. */
    if ((entry->head_num > 0) &&
        ((entry->type != (uint8_t)value.type) || (entry->head_num == mem->head_length) ||
         ((time - entry->head_time) > UINT32_MAX))) {
        if (memory_seal(mem, entry) != 0)
            return -1;
    }

    if (entry->head_num == 0) {
        entry->head_time = time;
        entry->type = (uint8_t)value.type;
    }

    if (memory_head_append(mem, entry, time, pvalue) != 0)
        return -1;

    entry->last_time = time;
    entry->last_update = time;
    entry->flags |= MEMORY_HAS_LAST;
    entry->flags &= (uint8_t)~MEMORY_FORGOT;
    if (interval > 0)
        entry->interval = interval;

    return 0;
}

/* A block of a copy starts in a position that is a multiple of 8: it has
 * integers of 64 bits. */
static inline size_t memory_copy_align(size_t size)
{
    return (size + 7) & ~(size_t)7;
}

int mdb_memory_copy(const mdb_memory_t *mem, mdb_memory_entry_t *entry, size_t num, uint64_t step,
                    uint64_t start, uint64_t range, mdb_memory_copy_t *copy)
{
    if ((mem == NULL) || (entry == NULL) || (copy == NULL))
        return EINVAL;

    copy->interval = entry->interval;
    copy->range = range;
    copy->has_points = mdb_memory_entry_points(entry) > 0;
    copy->first_time = entry->blocks_num > 0 ? entry->blocks[entry->blocks_start]->time
                                             : entry->head_time;
    copy->head_time = entry->head_time;
    copy->points = 0;
    copy->blocks_num = 0;
    copy->head_offset = 0;
    copy->head_num = 0;
    copy->head_used = 0;
    copy->type = entry->type;

    if (num == 0)
        return 0;

    if ((step == 0) && (num > 1))
        return EINVAL;

    /* A function over time without an explicit range uses the step of the
     * query, or the interval of the metric if it is bigger. With files the
     * interval of a series without points in memory is in its last strip:
     * the copy has no range then, and it has all the points. */
    bool all = false;
    if ((range == 0) && mem->flush && (entry->interval == 0))
        all = true;
    else if (range == 0)
        range = MAX(step, entry->interval);
    if ((range == 0) && !all)
        return ERANGE;
    copy->range = range;

    if (mdb_memory_entry_points(entry) == 0)
        return 0;

    /* The blocks with points of the windows of the query: the ones that end
     * after the first window starts and start before the last one ends, and
     * the block before them, that has the last point before the first window. */
    uint64_t end = start + (num - 1) * step;
    size_t first_block = 0;
    size_t last_block = 0; /* the first one that is not read */
    size_t size = 0;

    for (size_t i = 0; i < entry->blocks_num; i++) {
        mdb_block_t *block = entry->blocks[(entry->blocks_start + i) % entry->blocks_alloc];
        if (!all && (block->time > end))
            break;
        if (!all && ((mdb_block_last_time(block) + range) <= start))
            first_block = i;
        last_block = i + 1;
    }

    for (size_t i = first_block; i < last_block; i++) {
        mdb_block_t *block = entry->blocks[(entry->blocks_start + i) % entry->blocks_alloc];
        size += memory_copy_align(mdb_block_size(block));
    }
    size += entry->head_used;

    if (size > copy->alloc) {
        /* it is used for other entries after this one: not much bigger */
        size_t alloc = size + size / 4;
        uint8_t *data = realloc(copy->data, alloc);
        if (data == NULL)
            return ENOMEM;
        copy->data = data;
        copy->alloc = alloc;
    }

    size_t offset = 0;
    for (size_t i = first_block; i < last_block; i++) {
        mdb_block_t *block = entry->blocks[(entry->blocks_start + i) % entry->blocks_alloc];
        memcpy(copy->data + offset, block, mdb_block_size(block));
        offset += memory_copy_align(mdb_block_size(block));
        copy->points += block->num;
    }
    copy->blocks_num = last_block - first_block;

    copy->head_offset = offset;
    copy->head_num = entry->head_num;
    copy->head_used = entry->head_used;
    if (entry->head_used > 0)
        memcpy(copy->data + offset, entry->head, entry->head_used);
    copy->points += entry->head_num;

    return 0;
}

void mdb_memory_copy_destroy(mdb_memory_copy_t *copy)
{
    if (copy == NULL)
        return;

    free(copy->data);
    *copy = (mdb_memory_copy_t){0};
}

/* The num points that were decoded after the first n ones: if the first of
 * them has the time of the last one before, it replaces it. Returns the
 * number of points that there are. */
static size_t memory_copy_join(uint64_t *times, double *values, size_t n, size_t num,
                               bool unique)
{
    if (unique && (n > 0) && (num > 0) && (times[n] == times[n - 1])) {
        memmove(times + n - 1, times + n, num * sizeof(*times));
        memmove(values + n - 1, values + n, num * sizeof(*values));
        return n + num - 1;
    }

    return n + num;
}

int mdb_memory_copy_decode(const mdb_memory_copy_t *copy, uint64_t *times, double *values,
                           size_t *num)
{
    if ((copy == NULL) || (times == NULL) || (values == NULL))
        return EINVAL;

    bool unique = num != NULL;
    size_t n = 0;
    size_t offset = 0;

    for (size_t i = 0; i < copy->blocks_num; i++) {
        /* the position is a multiple of 8, and the one of data is the one
         * of malloc */
        const mdb_block_t *block = (const mdb_block_t *)(const void *)(copy->data + offset);
        if (mdb_block_decode_double(block, times + n, values + n) != 0)
            return EIO;
        n = memory_copy_join(times, values, n, block->num, unique);
        offset += memory_copy_align(mdb_block_size(block));
    }

    if (copy->head_num > 0) {
        mdb_point_value_t head_values[MDB_BLOCK_POINTS];

        if (copy->head_num > MDB_BLOCK_POINTS)
            return EIO;

        if (memory_head_decode(copy->type, copy->head_time, copy->head_num,
                               copy->data + copy->head_offset, copy->head_used,
                               times + n, head_values) != 0)
            return EIO;
        for (size_t i = 0; i < copy->head_num; i++)
            values[n + i] = mdb_point_value_double((mdb_value_type_t)copy->type, head_values[i]);
        n = memory_copy_join(times, values, n, copy->head_num, unique);
    }

    if (num != NULL)
        *num = n;

    return 0;
}

int mdb_memory_copy_points(const mdb_memory_copy_t *copy, uint64_t *times, double *values)
{
    return mdb_memory_copy_decode(copy, times, values, NULL);
}

int mdb_memory_windows(mql_cf_e cf, double cfarg, size_t n, const uint64_t *times,
                       const double *values, double *scratch, size_t num, double v[restrict num],
                       uint8_t *valid, uint64_t step, uint64_t start, uint64_t range,
                       uint64_t lookback, uint64_t deadline)
{
    size_t lo = 0; /* first point inside the window */
    size_t hi = 0; /* first point after the window */
    size_t work = 0; /* points processed since the clock was read */

    for (size_t i = 0; i < num; i++) {
        uint64_t time = start + i * step;

        /* The window is (time - range, time] */
        while ((hi < n) && (times[hi] <= time))
            hi++;
        while ((lo < hi) && ((times[lo] + range) <= time))
            lo++;

        /* The last point before the window is the value of the series when
         * the window starts, like a selector with a range of the lookback sees
         * it: it is not used if it is the lookback old, or older, at that time. After a gap in
         * the series the changes of the time without points are not counted
         * in the first window that has points again. */
        bool has_prev = false;
        double prev_val = NAN;
        uint64_t prev_ts = 0;
        if ((lo > 0) && ((lookback == 0) || ((times[lo - 1] + range + lookback) > time))) {
            has_prev = true;
            prev_val = values[lo - 1];
            prev_ts = times[lo - 1];
        }

        double result = NAN;
        if (mql_eval_cfunction(cf, cfarg, has_prev, prev_val, prev_ts,
                               hi - lo, values + lo, times + lo, scratch, time, &result)) {
            v[i] = result;
            if (valid != NULL)
                valid[i >> 3] |= (uint8_t)(1U << (i & 7));
        }

        /* The work of a step is the points of its window */
        work += hi - lo + 1;
        if (work >= MQL_DEADLINE_WORK) {
            work = 0;
            if (mql_deadline_passed(deadline))
                return ETIMEDOUT;
        }
    }

    return 0;
}

int mdb_memory_outs_windows(mql_cf_e cf, double cfarg, size_t n, const uint64_t *ts, double *val,
                            size_t num, const mdb_memory_out_t *outs, size_t outs_num,
                            uint64_t step, uint64_t start, uint64_t range, uint64_t lookback,
                            uint64_t deadline)
{
    if (n == 0)
        return 0;

    /* The functions that sort the points of a window work in an array with
       room for all of them, allocated once for all the windows. */
    bool has_scratch = mql_cfunc_has_scratch(cf);
    double *scratch = has_scratch ? malloc(n * sizeof(*scratch)) : NULL;
    /* The values of a state, when the masks are needed for the next one */
    double *state = outs_num > 1 ? malloc(n * sizeof(*state)) : NULL;
    if ((has_scratch && (scratch == NULL)) || ((outs_num > 1) && (state == NULL))) {
        free(scratch);
        free(state);
        return ENOMEM;
    }

    int ret = 0;
    for (size_t o = 0; (ret == 0) && (o < outs_num); o++) {
        double *values = val;
        /* the points before the state was added to the series are not
         * points of the state */
        size_t first = 0;

        if (outs[o].bit >= 0) {
            while ((first < n) && (ts[first] < outs[o].since))
                first++;
            if (state != NULL)
                values = state;
            for (size_t i = first; i < n; i++)
                values[i] = mdb_state_set_enabled(val[i], (unsigned int)outs[o].bit);
        }

        if (first < n)
            ret = mdb_memory_windows(cf, cfarg, n - first, ts + first, values + first, scratch,
                                     num, outs[o].v, outs[o].valid, step, start, range, lookback,
                                     deadline);
    }

    free(scratch);
    free(state);

    return ret;
}

void mdb_memory_outs_reset(const mdb_memory_out_t *outs, size_t outs_num, size_t num)
{
    for (size_t o = 0; o < outs_num; o++) {
        for (size_t i = 0; i < num; i++)
            outs[o].v[i] = NAN;
        if (outs[o].valid != NULL)
            memset(outs[o].valid, 0, (num + 7) / 8);
    }
}

int mdb_memory_copy_fetch_range(const mdb_memory_copy_t *copy, mql_cf_e cf, double cfarg,
                                size_t num, double v[restrict num], uint8_t *valid, uint64_t step,
                                uint64_t start, uint64_t lookback, uint64_t deadline)
{
    if (v == NULL)
        return EINVAL;

    mdb_memory_out_t out = {.v = v, .valid = valid, .bit = -1};

    return mdb_memory_copy_fetch_range_outs(copy, cf, cfarg, num, &out, 1, step, start, lookback,
                                            deadline);
}

int mdb_memory_copy_fetch_range_outs(const mdb_memory_copy_t *copy, mql_cf_e cf, double cfarg,
                                     size_t num, const mdb_memory_out_t *outs, size_t outs_num,
                                     uint64_t step, uint64_t start, uint64_t lookback,
                                     uint64_t deadline)
{
    if ((copy == NULL) || (outs == NULL) || (outs_num == 0))
        return EINVAL;

    mdb_memory_outs_reset(outs, outs_num, num);

    size_t n = copy->points;
    if ((num == 0) || (n == 0))
        return 0;

    uint64_t *ts = malloc(n * sizeof(*ts));
    double *val = malloc(n * sizeof(*val));
    if ((ts == NULL) || (val == NULL)) {
        free(ts);
        free(val);
        return ENOMEM;
    }

    int ret = mdb_memory_copy_decode(copy, ts, val, &n);
    if (ret == 0)
        ret = mdb_memory_outs_windows(cf, cfarg, n, ts, val, num, outs, outs_num, step, start,
                                      copy->range, lookback, deadline);

    free(ts);
    free(val);

    return ret;
}

int mdb_memory_fetch_range(mdb_memory_t *mem, mql_cf_e cf, double cfarg, mdb_memory_entry_t *entry,
                           size_t num, double v[restrict num], uint8_t *valid, uint64_t step,
                           uint64_t start, uint64_t range, uint64_t lookback, uint64_t deadline)
{
    if ((mem == NULL) || (entry == NULL) || (v == NULL))
        return EINVAL;

    for (size_t i = 0; i < num; i++)
        v[i] = NAN;

    if (valid != NULL)
        memset(valid, 0, (num + 7) / 8);

    mdb_memory_copy_t copy = {0};

    int ret = mdb_memory_copy(mem, entry, num, step, start, range, &copy);
    if (ret == 0)
        ret = mdb_memory_copy_fetch_range(&copy, cf, cfarg, num, v, valid, step, start, lookback,
                                          deadline);

    mdb_memory_copy_destroy(&copy);

    return ret;
}

int mdb_memory_fetch(mdb_memory_t *mem, mql_cf_e cf, double cfarg, mdb_memory_entry_t *entry,
                     double *v, uint64_t step, uint64_t time, uint64_t range, uint64_t lookback)
{
    if (v == NULL)
        return EINVAL;

    *v = NAN;

    return mdb_memory_fetch_range(mem, cf, cfarg, entry, 1, v, NULL, step, time, range, lookback,
                                  0);
}
