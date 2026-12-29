/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "libutils/common.h"

/* The ID of a series: an integer of 64 bits of a counter, that is never used
 * again for another series. 0 is not a valid one. It is the only number of a
 * series: the one of the indexes, of the files and of the protocol. */
typedef uint64_t mdb_metric_id_t;

/* A set of IDs: an array sorted by ID, without repeated ones. A new series
 * has the biggest ID, and it is added at the end of its sets. */
typedef struct {
    uint32_t alloc;
    uint32_t num;
    mdb_metric_id_t *ptr;
} mdb_metric_id_set_t;

static inline uint32_t mdb_metric_id_size(const mdb_metric_id_set_t *set)
{
    return set->num;
}

static inline uint32_t mdb_metric_id_set_avail(const mdb_metric_id_set_t *set)
{
    return set->alloc > set->num ? set->alloc - set->num : 0;
}

/* Make room for need IDs more: a set that grows one ID at a time grows a
 * quarter of its size every time. Returns 0, or ENOMEM. */
int mdb_metric_id_set_resize(mdb_metric_id_set_t *set, uint32_t need);

/* Add an ID to the set, that is kept sorted: nothing is done if it is in
 * the set. Returns 0, EINVAL or ENOMEM. */
int mdb_metric_id_set_insert(mdb_metric_id_set_t *set, mdb_metric_id_t id);

int mdb_metric_id_set_cmp(void const *a, void const *b);

static inline bool mdb_metric_id_set_search(const mdb_metric_id_set_t *set, mdb_metric_id_t id)
{
    size_t lo = 0;
    size_t hi = set->num;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (set->ptr[mid] < id)
            lo = mid + 1;
        else
            hi = mid;
    }

    return (lo < set->num) && (set->ptr[lo] == id);
}

/* Add an ID at the end of the set: it is the caller that keeps the set
 * sorted, with mdb_metric_id_set_sort or with IDs that grow. */
static inline int mdb_metric_id_set_append(mdb_metric_id_set_t *set, mdb_metric_id_t id)
{
    if (mdb_metric_id_set_avail(set) < 1) {
        if (mdb_metric_id_set_resize(set, 1) != 0)
            return ENOMEM;
    }
    set->ptr[set->num] = id;
    set->num++;
    return 0;
}

static inline void mdb_metric_id_set_sort(mdb_metric_id_set_t *set)
{
    if (set->num > 1)
        qsort(set->ptr, set->num, sizeof(*set->ptr), mdb_metric_id_set_cmp);
}

static inline void mdb_metric_id_set_swap(mdb_metric_id_set_t *seta, mdb_metric_id_set_t *setb)
{
    mdb_metric_id_set_t set = *seta;
    *seta = *setb;
    *setb = set;
}

/* dst is another set than src. The IDs that dst had are lost. */
int mdb_metric_id_set_clone(mdb_metric_id_set_t *dst, const mdb_metric_id_set_t *src);

/* In these three ones dst is another set than a and b, and the IDs that it
 * had are lost. Return 0 or ENOMEM.
 * The intersection and the difference skip the IDs of a set that are before
 * the next one of the other set: when one of them has many more IDs than
 * the other one, or they are of other ranges, it is not walked, and the
 * cost is the one of the small set and not the one of both. */
int mdb_metric_id_set_union(mdb_metric_id_set_t *dst, const mdb_metric_id_set_t *a,
                            const mdb_metric_id_set_t *b);

int mdb_metric_id_set_intersect(mdb_metric_id_set_t *dst, const mdb_metric_id_set_t *a,
                                const mdb_metric_id_set_t *b);

int mdb_metric_id_set_difference(mdb_metric_id_set_t *dst, const mdb_metric_id_set_t *a,
                                 const mdb_metric_id_set_t *b);

/* Remove from the set all the IDs that are in ids, in one pass: the IDs
 * that are kept are moved once, whatever the number of the ones that are
 * removed, and the IDs of one that are before the next one of the other are
 * skipped, like in the intersection. The memory that is not needed after it
 * is released. Returns the number of IDs removed. */
uint32_t mdb_metric_id_set_remove(mdb_metric_id_set_t *set, const mdb_metric_id_set_t *ids);

static inline void mdb_metric_id_set_reset(mdb_metric_id_set_t *set)
{
    if (set == NULL)
        return;
    set->num = 0;
}

static inline void mdb_metric_id_set_destroy(mdb_metric_id_set_t *set)
{
    if (set == NULL)
        return;

    sfree(&set->ptr);
    set->num = 0;
    set->alloc = 0;
}
