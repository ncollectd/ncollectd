// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/metric_id.h"
#include "libmdb/metric_id_cset.h"

/* The packed ids are read with loads of 8 bytes, that can pass the end of
 * the block: the data always has this number of bytes allocated after it. */
#define CSET_DATA_PAD 8

/* Data of a block: one byte with the bits per id and the flags of the
 * exceptions, one byte with the number of exceptions if there are, the
 * packed ids and the exceptions, each one with the position and the
 * difference. The differences are packed with 32 bits at most. An exception
 * has its difference with 4 bytes, or with 8 in a block that has a
 * difference that does not fit in 32 bits: the ids are of 64 bits and they
 * are not used again, so two ids of a set can be that far. */
#define CSET_WIDTH_MASK 0x3f
#define CSET_EXCEPTIONS 0x80
#define CSET_EXCEPTIONS_WIDE 0x40
#define CSET_EXCEPTION_SIZE 5
#define CSET_EXCEPTION_SIZE_WIDE 9
#define CSET_WIDTH_MAX 32

typedef struct {
    mdb_metric_id_t first; /* first id of the block */
    uint32_t offset;       /* where the block starts in the data */
} cset_block_t;

/* A set with more ids than a block. */
typedef struct {
    uint32_t blocks_num;
    uint32_t blocks_alloc;
    uint32_t data_len;
    uint32_t data_alloc;
    cset_block_t *blocks;
    uint8_t *data;     /* per block: the bits per id and the packed ids */
    mdb_metric_id_t tail[METRIC_ID_CSET_BLOCK]; /* the last ids, from 1 to a block */
} cset_big_t;

static inline bool cset_is_inline(const mdb_metric_id_cset_t *set)
{
    return set->num <= METRIC_ID_CSET_INLINE;
}

static inline const mdb_metric_id_t *cset_inline_ids(const mdb_metric_id_cset_t *set)
{
    return &set->id;
}

static inline bool cset_is_big(const mdb_metric_id_cset_t *set)
{
    return set->num > METRIC_ID_CSET_BLOCK;
}

/* The size of the array of a set without blocks is not stored. The sizes
 * are 3, 7, 15, 31, 63 and 127 ids, that with the 8 bytes that malloc needs
 * are a power of two, and the size of a block. */
static inline uint32_t cset_array_alloc(uint32_t num)
{
    if (num <= 3)
        return 3;
    uint32_t alloc = (1U << (32 - __builtin_clz(num))) - 1;
    return (alloc > METRIC_ID_CSET_BLOCK) ? METRIC_ID_CSET_BLOCK : alloc;
}

/* The ids of the set that are not in blocks: all of them without blocks. */
static inline const mdb_metric_id_t *cset_tail(const mdb_metric_id_cset_t *set, uint32_t *num)
{
    if (cset_is_inline(set)) {
        *num = set->num;
        return cset_inline_ids(set);
    }

    if (!cset_is_big(set)) {
        *num = set->num;
        return set->ptr;
    }

    const cset_big_t *big = set->ptr;
    *num = set->num - big->blocks_num * METRIC_ID_CSET_BLOCK;
    return big->tail;
}

static inline uint64_t cset_load64(const uint8_t *ptr)
{
    uint64_t value;
    memcpy(&value, ptr, sizeof(value));
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    value = __builtin_bswap64(value);
#endif
    return value;
}

static inline uint32_t cset_load32(const uint8_t *ptr)
{
    uint32_t value;
    memcpy(&value, ptr, sizeof(value));
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    value = __builtin_bswap32(value);
#endif
    return value;
}

static inline uint32_t cset_bits(uint64_t value)
{
    return (value == 0) ? 0 : 64 - (uint32_t)__builtin_clzll(value);
}

/* Compress the tail, that must be full, as a new block. */
static int cset_seal(cset_big_t *set)
{
    const mdb_metric_id_t *ids = set->tail;

    /* A few big differences, as the ones between runs of ids, would set the
     * bits of all the ids of the block. Look for the width with the smallest
     * block when the differences that do not fit are stored as exceptions. */
    uint32_t count[65] = {0};
    for (uint32_t i = 1; i < METRIC_ID_CSET_BLOCK; i++)
        count[cset_bits(ids[i] - ids[i - 1] - 1)]++;

    /* the differences that are always exceptions, with 8 bytes all of them */
    uint32_t wide = 0;
    for (uint32_t w = CSET_WIDTH_MAX + 1; w <= 64; w++)
        wide += count[w];
    uint32_t exception_size = (wide > 0) ? CSET_EXCEPTION_SIZE_WIDE : CSET_EXCEPTION_SIZE;

    uint32_t width = CSET_WIDTH_MAX;
    uint32_t exceptions = wide;
    uint32_t size = UINT32_MAX;
    for (uint32_t w = CSET_WIDTH_MAX + 1, e = wide; w-- > 0; e += count[w]) {
        /* e is the number of differences that need more than w bits */
        uint32_t wsize = 1 + ((METRIC_ID_CSET_BLOCK - 1) * w + 7) / 8;
        if (e > 0)
            wsize += 1 + e * exception_size;
        if (wsize < size) {
            size = wsize;
            width = w;
            exceptions = e;
        }
    }

    if (set->blocks_num == set->blocks_alloc) {
        uint32_t alloc = set->blocks_alloc + set->blocks_alloc / 4 + 4;
        cset_block_t *blocks = realloc(set->blocks, sizeof(*blocks) * alloc);
        if (blocks == NULL)
            return ENOMEM;
        set->blocks = blocks;
        set->blocks_alloc = alloc;
    }

    uint64_t need = (uint64_t)set->data_len + size + CSET_DATA_PAD;
    if (need > set->data_alloc) {
        if (need > UINT32_MAX)
            return ENOMEM;
        uint64_t alloc = need + need / 8;
        if (alloc > UINT32_MAX)
            alloc = UINT32_MAX;
        uint8_t *data = realloc(set->data, alloc);
        if (data == NULL)
            return ENOMEM;
        set->data = data;
        set->data_alloc = alloc;
    }

    uint8_t *out = set->data + set->data_len;
    if (exceptions > 0) {
        *out++ = width | CSET_EXCEPTIONS | ((wide > 0) ? CSET_EXCEPTIONS_WIDE : 0);
        *out++ = exceptions;
    } else {
        *out++ = width;
    }

    uint8_t *exception = out + ((METRIC_ID_CSET_BLOCK - 1) * width + 7) / 8;
    uint64_t mask = (UINT64_C(1) << width) - 1;
    uint64_t acc = 0;
    uint32_t bits = 0;
    for (uint32_t i = 1; i < METRIC_ID_CSET_BLOCK; i++) {
        uint64_t delta = ids[i] - ids[i - 1] - 1;
        if (cset_bits(delta) > width) {
            *exception++ = i;
            for (uint32_t b = 1; b < exception_size; b++)
                *exception++ = (uint8_t)(delta >> (8 * (b - 1)));
        }
        acc |= (delta & mask) << bits;
        bits += width;
        while (bits >= 8) {
            *out++ = (uint8_t)acc;
            acc >>= 8;
            bits -= 8;
        }
    }
    if (bits > 0)
        *out++ = (uint8_t)acc;

    set->blocks[set->blocks_num].first = ids[0];
    set->blocks[set->blocks_num].offset = set->data_len;
    set->blocks_num++;
    set->data_len += size;

    return 0;
}

static void cset_block_decode(const cset_big_t *set, uint32_t block, mdb_metric_id_t *out)
{
    const uint8_t *in = set->data + set->blocks[block].offset;
    uint32_t header = *in++;
    uint32_t width = header & CSET_WIDTH_MASK;
    uint32_t exceptions = (header & CSET_EXCEPTIONS) ? *in++ : 0;
    bool wide = (header & CSET_EXCEPTIONS_WIDE) != 0;
    mdb_metric_id_t id = set->blocks[block].first;

    out[0] = id;

    if (exceptions == 0) {
        if (width == 0) {
            for (uint32_t i = 1; i < METRIC_ID_CSET_BLOCK; i++)
                out[i] = ++id;
            return;
        }

        uint64_t mask = (UINT64_C(1) << width) - 1;
        for (uint32_t i = 1; i < METRIC_ID_CSET_BLOCK; i++) {
            uint32_t bit = (i - 1) * width;
            uint64_t delta = (cset_load64(in + (bit >> 3)) >> (bit & 7)) & mask;
            id += (mdb_metric_id_t)delta + 1;
            out[i] = id;
        }
        return;
    }

    /* The differences are unpacked in the output to set the exceptions
     * before adding them. */
    uint64_t mask = (UINT64_C(1) << width) - 1;
    for (uint32_t i = 1; i < METRIC_ID_CSET_BLOCK; i++) {
        uint32_t bit = (i - 1) * width;
        out[i] = (mdb_metric_id_t)((cset_load64(in + (bit >> 3)) >> (bit & 7)) & mask);
    }

    const uint8_t *exception = in + ((METRIC_ID_CSET_BLOCK - 1) * width + 7) / 8;
    for (uint32_t i = 0; i < exceptions; i++) {
        if (wide) {
            out[exception[0]] = cset_load64(exception + 1);
            exception += CSET_EXCEPTION_SIZE_WIDE;
        } else {
            out[exception[0]] = cset_load32(exception + 1);
            exception += CSET_EXCEPTION_SIZE;
        }
    }

    for (uint32_t i = 1; i < METRIC_ID_CSET_BLOCK; i++) {
        id += out[i] + 1;
        out[i] = id;
    }
}

/* Append an id that is bigger than all the ids of the set. */
static int cset_append(mdb_metric_id_cset_t *set, mdb_metric_id_t id)
{
    uint32_t num = set->num;

    if (num < METRIC_ID_CSET_INLINE) {
        set->id = id;
        set->num++;
        return 0;
    }

    if (num == METRIC_ID_CSET_INLINE) {
        /* the pointer is over the id */
        mdb_metric_id_t *ids = malloc(sizeof(*ids) * cset_array_alloc(num + 1));
        if (ids == NULL)
            return ENOMEM;
        ids[0] = set->id;
        ids[num] = id;
        set->ptr = ids;
        set->num++;
        return 0;
    }

    if (num < METRIC_ID_CSET_BLOCK) {
        mdb_metric_id_t *ids = set->ptr;
        if (num == cset_array_alloc(num)) {
            ids = realloc(ids, sizeof(*ids) * cset_array_alloc(num + 1));
            if (ids == NULL)
                return ENOMEM;
            set->ptr = ids;
        }
        ids[num] = id;
        set->num++;
        return 0;
    }

    if (num == METRIC_ID_CSET_BLOCK) {
        /* the array is full: its ids are the first block */
        cset_big_t *big = calloc(1, sizeof(*big));
        if (big == NULL)
            return ENOMEM;
        memcpy(big->tail, set->ptr, sizeof(big->tail));
        int status = cset_seal(big);
        if (status != 0) {
            free(big->blocks);
            free(big->data);
            free(big);
            return status;
        }
        free(set->ptr);
        set->ptr = big;
        big->tail[0] = id;
        set->num++;
        return 0;
    }

    cset_big_t *big = set->ptr;
    uint32_t tail_num = num - big->blocks_num * METRIC_ID_CSET_BLOCK;
    if (tail_num == METRIC_ID_CSET_BLOCK) {
        int status = cset_seal(big);
        if (status != 0)
            return status;
        tail_num = 0;
    }

    big->tail[tail_num] = id;
    set->num++;

    return 0;
}

/* A set with these ids, that are sorted: the blocks are sealed one after
 * another, without adding the ids one by one. The set is not initialized. */
static int cset_build(mdb_metric_id_cset_t *set, const mdb_metric_id_t *ids, uint32_t num)
{
    memset(set, 0, sizeof(*set));

    if (num <= METRIC_ID_CSET_INLINE) {
        if (num > 0)
            set->id = ids[0];
        set->num = num;
        return 0;
    }

    if (num <= METRIC_ID_CSET_BLOCK) {
        mdb_metric_id_t *array = malloc(sizeof(*array) * cset_array_alloc(num));
        if (array == NULL)
            return ENOMEM;
        memcpy(array, ids, sizeof(*array) * num);
        set->ptr = array;
        set->num = num;
        return 0;
    }

    cset_big_t *big = calloc(1, sizeof(*big));
    if (big == NULL)
        return ENOMEM;

    /* the tail has from 1 to a block of ids */
    uint32_t blocks = (num - 1) / METRIC_ID_CSET_BLOCK;
    for (uint32_t i = 0; i < blocks; i++) {
        memcpy(big->tail, ids + (size_t)i * METRIC_ID_CSET_BLOCK, sizeof(big->tail));
        int status = cset_seal(big);
        if (status != 0) {
            free(big->blocks);
            free(big->data);
            free(big);
            return status;
        }
    }

    uint32_t tail_num = num - blocks * METRIC_ID_CSET_BLOCK;
    memcpy(big->tail, ids + (size_t)blocks * METRIC_ID_CSET_BLOCK, sizeof(*ids) * tail_num);

    set->ptr = big;
    set->num = num;

    return 0;
}

/* First position in [lo, num) with an id that is not lower than the target,
 * looking first near lo. */
static uint32_t cset_lower_bound(const mdb_metric_id_t *ids, uint32_t lo, uint32_t num,
                                 mdb_metric_id_t target)
{
    uint32_t step = 1;
    while ((lo + step <= num) && (ids[lo + step - 1] < target)) {
        lo += step;
        step *= 2;
    }

    uint32_t hi = (lo + step - 1 < num) ? lo + step - 1 : num;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (ids[mid] < target)
            lo = mid + 1;
        else
            hi = mid;
    }

    return lo;
}

/* The iterator sees the set as a list of chunks: the blocks and the tail. */
typedef struct {
    const cset_big_t *big;   /* the blocks, if the set has them */
    const mdb_metric_id_t *tail;
    uint32_t tail_num;
    uint32_t blocks_num;
    const mdb_metric_id_t *ids;  /* ids of the chunk: buf or the tail of the set */
    uint32_t chunks;
    uint32_t chunk;
    uint32_t pos;
    uint32_t num;            /* ids of the chunk, zero at the end of the set */
    mdb_metric_id_t buf[METRIC_ID_CSET_BLOCK];
} cset_iter_t;

static inline mdb_metric_id_t cset_iter_chunk_first(const cset_iter_t *iter, uint32_t chunk)
{
    return (chunk < iter->blocks_num) ? iter->big->blocks[chunk].first : iter->tail[0];
}

static void cset_iter_load(cset_iter_t *iter, uint32_t chunk)
{
    iter->chunk = chunk;
    iter->pos = 0;

    if (chunk >= iter->chunks) {
        iter->num = 0;
    } else if (chunk < iter->blocks_num) {
        cset_block_decode(iter->big, chunk, iter->buf);
        iter->ids = iter->buf;
        iter->num = METRIC_ID_CSET_BLOCK;
    } else {
        iter->ids = iter->tail;
        iter->num = iter->tail_num;
    }
}

static void cset_iter_init(cset_iter_t *iter, const mdb_metric_id_cset_t *set)
{
    iter->big = cset_is_big(set) ? set->ptr : NULL;
    iter->blocks_num = (iter->big != NULL) ? iter->big->blocks_num : 0;
    iter->tail = cset_tail(set, &iter->tail_num);
    iter->ids = iter->buf;
    /* a set that is not empty always has ids in the tail */
    iter->chunks = (set->num > 0) ? iter->blocks_num + 1 : 0;
    cset_iter_load(iter, 0);
}

static inline bool cset_iter_valid(const cset_iter_t *iter)
{
    return iter->pos < iter->num;
}

static inline mdb_metric_id_t cset_iter_get(const cset_iter_t *iter)
{
    return iter->ids[iter->pos];
}

static inline void cset_iter_next(cset_iter_t *iter)
{
    iter->pos++;
    if (iter->pos == iter->num)
        cset_iter_load(iter, iter->chunk + 1);
}

/* Move a valid iterator to the first id that is not lower than the target.
 * Only the chunks that can have the target are decoded. */
static void cset_iter_seek(cset_iter_t *iter, mdb_metric_id_t target)
{
    if (iter->ids[iter->pos] >= target)
        return;

    if (iter->ids[iter->num - 1] >= target) {
        iter->pos = cset_lower_bound(iter->ids, iter->pos + 1, iter->num, target);
        return;
    }

    /* The target is after this chunk: look for the last chunk whose first
     * id is not bigger than the target, first near and then with a binary
     * search. */
    uint32_t bound = 1;
    while ((iter->chunk + bound < iter->chunks) &&
           (cset_iter_chunk_first(iter, iter->chunk + bound) <= target))
        bound *= 2;

    uint32_t lo = iter->chunk + bound / 2 + 1;
    uint32_t hi = (iter->chunk + bound < iter->chunks) ? iter->chunk + bound : iter->chunks;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (cset_iter_chunk_first(iter, mid) <= target)
            lo = mid + 1;
        else
            hi = mid;
    }

    /* lo is the first chunk that starts after the target. If the previous
     * one is the current chunk, the next id is the first one of lo. */
    uint32_t chunk = lo - 1;
    if (chunk == iter->chunk)
        chunk++;

    cset_iter_load(iter, chunk);
    if (iter->num == 0)
        return;

    iter->pos = cset_lower_bound(iter->ids, 0, iter->num, target);
    if (iter->pos == iter->num)
        cset_iter_load(iter, chunk + 1);
}

static int cset_dst_reserve(mdb_metric_id_set_t *dst, uint64_t num)
{
    if (num > UINT32_MAX)
        return ENOMEM;

    dst->num = 0;
    if (dst->alloc < num)
        return mdb_metric_id_set_resize(dst, (uint32_t)num);

    return 0;
}

size_t mdb_metric_id_cset_memory(const mdb_metric_id_cset_t *set)
{
    if (cset_is_inline(set))
        return 0;

    if (!cset_is_big(set))
        return sizeof(mdb_metric_id_t) * cset_array_alloc(set->num);

    const cset_big_t *big = set->ptr;
    return sizeof(*big) + sizeof(*big->blocks) * big->blocks_alloc + big->data_alloc;
}

void mdb_metric_id_cset_destroy(mdb_metric_id_cset_t *set)
{
    if (set == NULL)
        return;

    if (cset_is_big(set)) {
        cset_big_t *big = set->ptr;
        free(big->blocks);
        free(big->data);
        free(big);
    } else if (!cset_is_inline(set)) {
        free(set->ptr);
    }

    memset(set, 0, sizeof(*set));
}

bool mdb_metric_id_cset_search(const mdb_metric_id_cset_t *set, mdb_metric_id_t id)
{
    if (set->num == 0)
        return false;

    cset_iter_t iter;
    cset_iter_init(&iter, set);
    cset_iter_seek(&iter, id);

    return cset_iter_valid(&iter) && (cset_iter_get(&iter) == id);
}

/* All the ids of the set, that is not empty, in out. */
static void cset_decode_ids(const mdb_metric_id_cset_t *src, mdb_metric_id_t *out)
{
    if (cset_is_big(src)) {
        const cset_big_t *big = src->ptr;
        for (uint32_t i = 0; i < big->blocks_num; i++) {
            cset_block_decode(big, i, out);
            out += METRIC_ID_CSET_BLOCK;
        }
    }

    uint32_t tail_num = 0;
    const mdb_metric_id_t *tail = cset_tail(src, &tail_num);
    memcpy(out, tail, sizeof(*out) * tail_num);
}

int mdb_metric_id_cset_decode(mdb_metric_id_set_t *dst, const mdb_metric_id_cset_t *src)
{
    int status = cset_dst_reserve(dst, src->num);
    if (status != 0)
        return status;

    if (src->num == 0)
        return 0;

    cset_decode_ids(src, dst->ptr);
    dst->num = src->num;

    return 0;
}

int mdb_metric_id_cset_decode_append(mdb_metric_id_set_t *dst, const mdb_metric_id_cset_t *src)
{
    if (src->num == 0)
        return 0;

    if (((uint64_t)dst->num + src->num) > UINT32_MAX)
        return ENOMEM;

    if (mdb_metric_id_set_avail(dst) < src->num) {
        if (mdb_metric_id_set_resize(dst, src->num) != 0)
            return ENOMEM;
    }

    cset_decode_ids(src, dst->ptr + dst->num);
    dst->num += src->num;

    return 0;
}

mdb_metric_id_t mdb_metric_id_cset_first(const mdb_metric_id_cset_t *set)
{
    if (set->num == 0)
        return 0;

    if (cset_is_big(set)) {
        /* a set with blocks has one at least */
        const cset_big_t *big = set->ptr;
        return big->blocks[0].first;
    }

    uint32_t num = 0;
    return cset_tail(set, &num)[0];
}

mdb_metric_id_t mdb_metric_id_cset_last(const mdb_metric_id_cset_t *set)
{
    if (set->num == 0)
        return 0;

    /* a set that is not empty always has ids in the tail */
    uint32_t num = 0;
    const mdb_metric_id_t *tail = cset_tail(set, &num);
    return tail[num - 1];
}

/* Insert an id that is not the biggest one: the set is built again. */
static int cset_insert_rebuild(mdb_metric_id_cset_t *set, mdb_metric_id_t id)
{
    mdb_metric_id_set_t ids = {0};

    int status = mdb_metric_id_cset_decode(&ids, set);
    if (status == 0)
        status = mdb_metric_id_set_insert(&ids, id);

    mdb_metric_id_cset_t new_set = {0};
    if (status == 0)
        status = cset_build(&new_set, ids.ptr, ids.num);

    mdb_metric_id_set_destroy(&ids);

    if (status != 0) {
        mdb_metric_id_cset_destroy(&new_set);
        return status;
    }

    mdb_metric_id_cset_destroy(set);
    *set = new_set;

    return 0;
}

int mdb_metric_id_cset_remove(mdb_metric_id_cset_t *set, const mdb_metric_id_set_t *ids,
                              uint32_t *removed)
{
    if (removed != NULL)
        *removed = 0;

    if ((set == NULL) || (ids == NULL) || (set->num == 0) || (ids->num == 0))
        return 0;

    /* the ids that are removed are of another range: nothing is decoded */
    if ((ids->ptr[ids->num - 1] < mdb_metric_id_cset_first(set)) ||
        (ids->ptr[0] > mdb_metric_id_cset_last(set)))
        return 0;

    mdb_metric_id_set_t left = {0};
    int status = mdb_metric_id_cset_decode(&left, set);
    if (status != 0) {
        mdb_metric_id_set_destroy(&left);
        return status;
    }

    uint32_t num = mdb_metric_id_set_remove(&left, ids);
    if (num == 0) {
        mdb_metric_id_set_destroy(&left);
        return 0;
    }

    /* the set with the ids that are left */
    mdb_metric_id_cset_t new_set = {0};
    status = cset_build(&new_set, left.ptr, left.num);

    mdb_metric_id_set_destroy(&left);

    if (status != 0) {
        mdb_metric_id_cset_destroy(&new_set);
        return status;
    }

    mdb_metric_id_cset_destroy(set);
    *set = new_set;

    if (removed != NULL)
        *removed = num;

    return 0;
}

int mdb_metric_id_cset_insert(mdb_metric_id_cset_t *set, mdb_metric_id_t id)
{
    if (set == NULL)
        return EINVAL;

    if (set->num > 0) {
        uint32_t tail_num = 0;
        const mdb_metric_id_t *tail = cset_tail(set, &tail_num);
        mdb_metric_id_t last = tail[tail_num - 1];
        if (id == last)
            return 0;
        if (id < last) {
            if (mdb_metric_id_cset_search(set, id))
                return 0;
            return cset_insert_rebuild(set, id);
        }
    }

    return cset_append(set, id);
}

int mdb_metric_id_cset_union(mdb_metric_id_set_t *dst, const mdb_metric_id_cset_t *a,
                                               const mdb_metric_id_cset_t *b)
{
    int status = cset_dst_reserve(dst, (uint64_t)a->num + b->num);
    if (status != 0)
        return status;

    cset_iter_t ia, ib;
    cset_iter_init(&ia, a);
    cset_iter_init(&ib, b);

    uint32_t n = 0;
    while (cset_iter_valid(&ia) && cset_iter_valid(&ib)) {
        mdb_metric_id_t ida = cset_iter_get(&ia);
        mdb_metric_id_t idb = cset_iter_get(&ib);
        if (ida <= idb) {
            dst->ptr[n++] = ida;
            cset_iter_next(&ia);
            if (ida == idb)
                cset_iter_next(&ib);
        } else {
            dst->ptr[n++] = idb;
            cset_iter_next(&ib);
        }
    }

    for (; cset_iter_valid(&ia); cset_iter_next(&ia))
        dst->ptr[n++] = cset_iter_get(&ia);

    for (; cset_iter_valid(&ib); cset_iter_next(&ib))
        dst->ptr[n++] = cset_iter_get(&ib);

    dst->num = n;

    return 0;
}

int mdb_metric_id_cset_intersect(mdb_metric_id_set_t *dst, const mdb_metric_id_cset_t *a,
                                                   const mdb_metric_id_cset_t *b)
{
    int status = cset_dst_reserve(dst, a->num < b->num ? a->num : b->num);
    if (status != 0)
        return status;

    cset_iter_t ia, ib;
    cset_iter_init(&ia, a);
    cset_iter_init(&ib, b);

    uint32_t n = 0;
    while (cset_iter_valid(&ia) && cset_iter_valid(&ib)) {
        mdb_metric_id_t ida = cset_iter_get(&ia);
        mdb_metric_id_t idb = cset_iter_get(&ib);
        if (ida == idb) {
            dst->ptr[n++] = ida;
            cset_iter_next(&ia);
            cset_iter_next(&ib);
        } else if (ida < idb) {
            cset_iter_seek(&ia, idb);
        } else {
            cset_iter_seek(&ib, ida);
        }
    }

    dst->num = n;

    return 0;
}

int mdb_metric_id_cset_union_set(mdb_metric_id_set_t *dst, const mdb_metric_id_set_t *a,
                                                   const mdb_metric_id_cset_t *b)
{
    int status = cset_dst_reserve(dst, (uint64_t)a->num + b->num);
    if (status != 0)
        return status;

    cset_iter_t ib;
    cset_iter_init(&ib, b);

    uint32_t i = 0, n = 0;
    while ((i < a->num) && cset_iter_valid(&ib)) {
        mdb_metric_id_t ida = a->ptr[i];
        mdb_metric_id_t idb = cset_iter_get(&ib);
        if (ida <= idb) {
            dst->ptr[n++] = ida;
            i++;
            if (ida == idb)
                cset_iter_next(&ib);
        } else {
            dst->ptr[n++] = idb;
            cset_iter_next(&ib);
        }
    }

    if (i < a->num) {
        memcpy(dst->ptr + n, a->ptr + i, sizeof(*dst->ptr) * (a->num - i));
        n += a->num - i;
    }

    for (; cset_iter_valid(&ib); cset_iter_next(&ib))
        dst->ptr[n++] = cset_iter_get(&ib);

    dst->num = n;

    return 0;
}

int mdb_metric_id_cset_intersect_set(mdb_metric_id_set_t *dst, const mdb_metric_id_set_t *a,
                                                       const mdb_metric_id_cset_t *b)
{
    int status = cset_dst_reserve(dst, a->num < b->num ? a->num : b->num);
    if (status != 0)
        return status;

    cset_iter_t ib;
    cset_iter_init(&ib, b);

    uint32_t i = 0, n = 0;
    while ((i < a->num) && cset_iter_valid(&ib)) {
        mdb_metric_id_t ida = a->ptr[i];
        mdb_metric_id_t idb = cset_iter_get(&ib);
        if (ida == idb) {
            dst->ptr[n++] = ida;
            i++;
            cset_iter_next(&ib);
        } else if (ida < idb) {
            i = cset_lower_bound(a->ptr, i + 1, a->num, idb);
        } else {
            cset_iter_seek(&ib, ida);
        }
    }

    dst->num = n;

    return 0;
}

int mdb_metric_id_cset_difference_set(mdb_metric_id_set_t *dst, const mdb_metric_id_set_t *a,
                                                        const mdb_metric_id_cset_t *b)
{
    int status = cset_dst_reserve(dst, a->num);
    if (status != 0)
        return status;

    cset_iter_t ib;
    cset_iter_init(&ib, b);

    uint32_t i = 0, n = 0;
    while ((i < a->num) && cset_iter_valid(&ib)) {
        mdb_metric_id_t ida = a->ptr[i];
        cset_iter_seek(&ib, ida);
        if (!cset_iter_valid(&ib))
            break;
        if (cset_iter_get(&ib) != ida)
            dst->ptr[n++] = ida;
        i++;
    }

    if (i < a->num) {
        memcpy(dst->ptr + n, a->ptr + i, sizeof(*dst->ptr) * (a->num - i));
        n += a->num - i;
    }

    dst->num = n;

    return 0;
}
