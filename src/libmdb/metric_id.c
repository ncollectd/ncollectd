// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/metric_id.h"

int mdb_metric_id_set_cmp(void const *a, void const *b)
{
    mdb_metric_id_t const *ida = a;
    mdb_metric_id_t const *idb = b;

    if (*ida < *idb)
        return -1;
    else if (*ida > *idb)
        return 1;
    else
        return 0;
}

int mdb_metric_id_set_resize(mdb_metric_id_set_t *set, uint32_t need)
{
    /* At least a quarter more: adding the IDs one by one does not copy the
     * set every time, and not much memory is left unused in the big ones. */
    uint32_t grow = set->num / 4;
    if (grow < 4)
        grow = 4;
    if (need < grow)
        need = grow;

    if (need > (UINT32_MAX - set->num))
        return ENOMEM;
    uint32_t new_size = set->num + need;

    mdb_metric_id_t *new_ptr = realloc(set->ptr, sizeof(*set->ptr) * new_size);
    if (new_ptr == NULL)
        return ENOMEM;

    set->ptr = new_ptr;
    set->alloc = new_size;

    return 0;
}

int mdb_metric_id_set_insert(mdb_metric_id_set_t *set, mdb_metric_id_t id)
{
    if (set == NULL)
        return EINVAL;

    /* a new series has the biggest ID: it is the last one */
    if ((set->num > 0) && (id <= set->ptr[set->num - 1])) {
        if (mdb_metric_id_set_search(set, id))
            return 0;
    }

    if (mdb_metric_id_set_avail(set) < 1) {
        if (mdb_metric_id_set_resize(set, 1) != 0)
            return ENOMEM;
    }

    if ((set->num == 0) || (id > set->ptr[set->num - 1])) {
        set->ptr[set->num++] = id;
        return 0;
    }

    /* the first ID that is bigger */
    uint32_t lo = 0;
    uint32_t hi = set->num;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (set->ptr[mid] < id)
            lo = mid + 1;
        else
            hi = mid;
    }

    memmove(set->ptr + lo + 1, set->ptr + lo, sizeof(*set->ptr) * (set->num - lo));
    set->ptr[lo] = id;
    set->num++;

    return 0;
}

int mdb_metric_id_set_clone(mdb_metric_id_set_t *dst, const mdb_metric_id_set_t *src)
{
    if ((dst == NULL) || (src == NULL))
        return EINVAL;

    dst->num = 0;

    if (src->num == 0)
        return 0;

    if (dst->alloc < src->num) {
        if (mdb_metric_id_set_resize(dst, src->num) != 0)
            return ENOMEM;
    }

    memcpy(dst->ptr, src->ptr, sizeof(*src->ptr) * src->num);
    dst->num = src->num;

    return 0;
}

int mdb_metric_id_set_union(mdb_metric_id_set_t *dst, const mdb_metric_id_set_t *a,
                            const mdb_metric_id_set_t *b)
{
    if (a->num > (UINT32_MAX - b->num))
        return ENOMEM;
    uint32_t num = a->num + b->num;

    dst->num = 0;
    if (dst->alloc < num) {
        if (mdb_metric_id_set_resize(dst, num) != 0)
            return ENOMEM;
    }

    uint32_t i = 0, j = 0, n = 0;
    while ((i < a->num) && (j < b->num)) {
        if (a->ptr[i] < b->ptr[j]) {
            dst->ptr[n++] = a->ptr[i++];
        } else if (b->ptr[j] < a->ptr[i]) {
            dst->ptr[n++] = b->ptr[j++];
        } else { /* if a->ptr[i] == b->ptr[j] */
            dst->ptr[n++] = b->ptr[j++];
            i++;
        }
    }

    if (i < a->num) {
        memcpy(dst->ptr + n, a->ptr + i, sizeof(*dst->ptr) * (a->num - i));
        n += a->num - i;
    }

    if (j < b->num) {
        memcpy(dst->ptr + n, b->ptr + j, sizeof(*dst->ptr) * (b->num - j));
        n += b->num - j;
    }

    dst->num = n;
    return 0;
}

/* The place of the first ID after start that is not less than id, num if
 * there is none: the one of start is less than id. The IDs are looked at 1,
 * 2, 4... places after start, and then with a binary search between the
 * last two: to skip n IDs costs log(n), and to skip one costs one
 * comparison.
 *
 * The operations of two sets skip like this the IDs of one that are before
 * the next ID of the other one. When a set has many more IDs than the other
 * one, or its IDs are of another range, it is not walked: the cost is the
 * one of the small set, and not the one of both. */
static inline uint32_t metric_id_skip(const mdb_metric_id_t *ptr, uint32_t num, uint32_t start,
                                      mdb_metric_id_t id)
{
    /* ptr[lo] is less than id, and ptr[hi] is not if hi is not num */
    uint32_t lo = start;
    uint32_t hi = start + 1;
    uint32_t step = 1;
    while ((hi < num) && (ptr[hi] < id)) {
        lo = hi;
        step *= 2;
        hi = (num - hi) > step ? hi + step : num;
    }

    lo++;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (ptr[mid] < id)
            lo = mid + 1;
        else
            hi = mid;
    }

    return lo;
}

/* Copy num IDs: they are few most of the times. src is after dst if they
 * are of the same array. */
static inline void metric_id_move(mdb_metric_id_t *dst, const mdb_metric_id_t *src, uint32_t num)
{
    if (num < 8) {
        for (uint32_t i = 0; i < num; i++)
            dst[i] = src[i];
    } else {
        memmove(dst, src, sizeof(*dst) * num);
    }
}

int mdb_metric_id_set_intersect(mdb_metric_id_set_t *dst, const mdb_metric_id_set_t *a,
                                const mdb_metric_id_set_t *b)
{
    uint32_t num = a->num < b->num ? a->num : b->num;

    dst->num = 0;
    if (dst->alloc < num) {
        if (mdb_metric_id_set_resize(dst, num) != 0)
            return ENOMEM;
    }

    uint32_t i = 0, j = 0, n = 0;
    while ((i < a->num) && (j < b->num)) {
        if (a->ptr[i] < b->ptr[j]) {
            i = metric_id_skip(a->ptr, a->num, i, b->ptr[j]);
        } else if (b->ptr[j] < a->ptr[i]) {
            j = metric_id_skip(b->ptr, b->num, j, a->ptr[i]);
        } else { /* a->ptr[i] == b->ptr[j] */
            dst->ptr[n++] = b->ptr[j++];
            i++;
        }
    }

    dst->num = n;
    return 0;
}

int mdb_metric_id_set_difference(mdb_metric_id_set_t *dst, const mdb_metric_id_set_t *a,
                                 const mdb_metric_id_set_t *b)
{
    uint32_t num = a->num;

    dst->num = 0;
    if (dst->alloc < num) {
        if (mdb_metric_id_set_resize(dst, num) != 0)
            return ENOMEM;
    }

    uint32_t i = 0, j = 0, n = 0;
    while ((i < a->num) && (j < b->num)) {
        if (a->ptr[i] < b->ptr[j]) {
            /* the IDs of a before the next one of b are copied at once */
            uint32_t next = metric_id_skip(a->ptr, a->num, i, b->ptr[j]);
            metric_id_move(dst->ptr + n, a->ptr + i, next - i);
            n += next - i;
            i = next;
        } else if (b->ptr[j] < a->ptr[i]) {
            j = metric_id_skip(b->ptr, b->num, j, a->ptr[i]);
        } else { /* a->ptr[i] == b->ptr[j] */
            i++;
            j++;
        }
    }

    if (i < a->num) {
        memcpy(dst->ptr + n, a->ptr + i, sizeof(*dst->ptr) * (a->num - i));
        n += a->num - i;
    }

    dst->num = n;
    return 0;
}

uint32_t mdb_metric_id_set_remove(mdb_metric_id_set_t *set, const mdb_metric_id_set_t *ids)
{
    if ((set == NULL) || (ids == NULL) || (set->num == 0) || (ids->num == 0))
        return 0;

    uint32_t i = 0, j = 0, n = 0;
    while ((i < set->num) && (j < ids->num)) {
        if (set->ptr[i] < ids->ptr[j]) {
            /* The IDs of the set before the next one that is removed are
             * moved at once: they stay where they are until the first one
             * is removed. */
            uint32_t next = metric_id_skip(set->ptr, set->num, i, ids->ptr[j]);
            if (n != i)
                metric_id_move(set->ptr + n, set->ptr + i, next - i);
            n += next - i;
            i = next;
        } else if (ids->ptr[j] < set->ptr[i]) {
            j = metric_id_skip(ids->ptr, ids->num, j, set->ptr[i]);
        } else {
            i++;
            j++;
        }
    }

    if (n == i)
        return 0;

    if (i < set->num) {
        memmove(set->ptr + n, set->ptr + i, sizeof(*set->ptr) * (set->num - i));
        n += set->num - i;
    }

    uint32_t removed = set->num - n;
    set->num = n;

    if (n == 0) {
        mdb_metric_id_set_destroy(set);
    } else if (n < (set->alloc / 2)) {
        /* if it fails the set has the memory that it had */
        mdb_metric_id_t *ptr = realloc(set->ptr, sizeof(*set->ptr) * n);
        if (ptr != NULL) {
            set->ptr = ptr;
            set->alloc = n;
        }
    }

    return removed;
}
