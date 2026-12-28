/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libmdb/metric_id.h"

/* Compressed set of metric ids.
 *
 * The representation depends on the number of ids:
 *
 * - One id is in the struct, without any allocation: an index has many sets
 *   with only one id.
 * - Up to METRIC_ID_CSET_BLOCK ids are in a sorted array.
 * - With more ids they are kept sorted in blocks of METRIC_ID_CSET_BLOCK
 *   ids. The last ids are in the tail, that is not compressed. When the tail
 *   is full it is sealed as a block: the first id goes to the index of
 *   blocks and the rest are stored as the difference with the previous id
 *   minus one, packed with a fixed number of bits. The differences that need
 *   more bits are stored apart as exceptions, so the gaps between runs of
 *   ids do not set the bits of the whole block. A block of consecutive ids
 *   needs zero bits per id.
 *
 * The set is made to append ids in increasing order, that is what the index
 * does: the insert of an id that is not the biggest one, and the removal of
 * ids, rebuild the set. The result of the operations is a plain
 * mdb_metric_id_set_t.
 *
 * A set must be initialized with zeros. */

#define METRIC_ID_CSET_INLINE 1
#define METRIC_ID_CSET_BLOCK 128

typedef struct {
    uint32_t num;       /* number of ids of the set */
    union {
        mdb_metric_id_t id; /* the id of a set with only one */
        void *ptr;          /* the array or the blocks of ids */
    };
} mdb_metric_id_cset_t;

static inline uint32_t mdb_metric_id_cset_size(const mdb_metric_id_cset_t *set)
{
    return set->num;
}

/* Memory allocated by the set, without the struct. */
size_t mdb_metric_id_cset_memory(const mdb_metric_id_cset_t *set);

int mdb_metric_id_cset_insert(mdb_metric_id_cset_t *set, mdb_metric_id_t id);

/* Remove from the set all the ids that are in ids: the set is built again,
 * once, if it has any of them. removed, if it is not NULL, is the number of
 * ids that were removed. Returns 0, or ENOMEM: the set is not changed
 * then. */
int mdb_metric_id_cset_remove(mdb_metric_id_cset_t *set, const mdb_metric_id_set_t *ids,
                              uint32_t *removed);

/* The smallest and the biggest id of a set that is not empty. */
mdb_metric_id_t mdb_metric_id_cset_first(const mdb_metric_id_cset_t *set);

mdb_metric_id_t mdb_metric_id_cset_last(const mdb_metric_id_cset_t *set);

bool mdb_metric_id_cset_search(const mdb_metric_id_cset_t *set, mdb_metric_id_t id);

void mdb_metric_id_cset_destroy(mdb_metric_id_cset_t *set);

/* The next functions replace the content of dst, that cannot be one of the
 * sources. */

int mdb_metric_id_cset_decode(mdb_metric_id_set_t *dst, const mdb_metric_id_cset_t *src);

/* Add the ids of src after the ones that dst has: dst is not sorted after
 * it if it had ids that are not before them. */
int mdb_metric_id_cset_decode_append(mdb_metric_id_set_t *dst, const mdb_metric_id_cset_t *src);

int mdb_metric_id_cset_union(mdb_metric_id_set_t *dst, const mdb_metric_id_cset_t *a,
                                               const mdb_metric_id_cset_t *b);

int mdb_metric_id_cset_intersect(mdb_metric_id_set_t *dst, const mdb_metric_id_cset_t *a,
                                                   const mdb_metric_id_cset_t *b);

int mdb_metric_id_cset_union_set(mdb_metric_id_set_t *dst, const mdb_metric_id_set_t *a,
                                                   const mdb_metric_id_cset_t *b);

int mdb_metric_id_cset_intersect_set(mdb_metric_id_set_t *dst, const mdb_metric_id_set_t *a,
                                                       const mdb_metric_id_cset_t *b);

/* The ids of a that are not in b. */
int mdb_metric_id_cset_difference_set(mdb_metric_id_set_t *dst, const mdb_metric_id_set_t *a,
                                                        const mdb_metric_id_cset_t *b);
