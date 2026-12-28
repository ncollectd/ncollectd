/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <pthread.h>

#include "libmetric/metric.h"
#include "libmetric/metric_match.h"
#include "libutils/htable.h"
#include "libmdb/metric_id.h"
#include "libmdb/series_list.h"
#include "libmdb/values_list.h"
#include "libmdb/storage.h"
#include "libmdb/strpool.h"

/* The name and the value of a label: strings of the pool. */
typedef mdb_strpool_pair_t mdb_index_metric_label_pair_t;

typedef struct {
    size_t num;
    mdb_index_metric_label_pair_t *ptr;
} mdb_index_metric_label_set_t;

/* A state of a series that is a state set: its name, and when it was added
 * to the series, in milliseconds. The bit of a state in the mask that is
 * the value of a point is its place in the states of the series. */
typedef struct {
    mdb_strpool_ref_t *name;
    uint64_t time;
} mdb_index_state_t;

/* A name of metric and its number, that sorts the series in the files of
 * the database: the first name has the 1. The numbers are given in order,
 * and a name keeps its number while the index has it. saved is for the
 * owner of the index: the catalog of the database has the name. */
typedef struct {
    mdb_strpool_ref_t *name;
    uint32_t number;
    bool saved;
} mdb_index_name_t;

/* The index does not have more names of metrics than this. */
#define INDEX_NAMES_MAX (1U << 24)

/* A series: its ID, its name, its labels and its points.
 *
 * The index is not thread safe, its user takes the locks: one for the index,
 * to find the series and to add or remove them, and the one of every series
 * (lock), for its points (sid) and for refs and purged. The functions of the
 * index do not take the lock of a series: they only create it and destroy
 * it with the series.
 *
 * The ID, the name and the labels do not change while the series is in the
 * index: with the lock of the index they are read without the lock of the
 * series.
 *
 * refs counts the pointers to the series that are kept without the lock of
 * the index: who has one checks purged, with the lock of the series, before
 * it uses the series. A series that is purged has no name, no labels and no
 * points: only this struct is left, with its ID and its lock, until nobody
 * points to it.
 *
 * metric is the number of its name, and created the time when the series
 * was added, in seconds: they are kept when the series is purged.
 *
 * A series that is a state set has states of them: they are after its
 * labels, in the same array (see mdb_index_metric_states), so the other series
 * do not have anything for them. They are only added, with the lock of the
 * index for writing. */
typedef struct {
    mdb_metric_id_t id;
    mdb_strpool_ref_t *name;
    mdb_index_metric_label_set_t labels;
    mdb_storage_id_t sid;
    uint32_t metric;
    uint32_t created;
    uint32_t refs;
    bool purged;
    uint8_t states;
    pthread_mutex_t lock;
} mdb_index_metric_t;

/* The states of a series, m->states of them, in the order of their bits. */
static inline const mdb_index_state_t *mdb_index_metric_states(const mdb_index_metric_t *m)
{
    return (const mdb_index_state_t *)(const void *)(m->labels.ptr + m->labels.num);
}

/* The series by name and labels, to register them, and by ID. */
typedef struct {
    mdb_strpool_t *strpool;
    mdb_metric_id_t next_id;  /* ID of the next new series: they are not used again */
    htable_t metric_table;    /* mdb_index_metric_t */
    htable_t id_table;        /* mdb_index_metric_t */
    htable_t name_table;      /* mdb_index_name_t */
    mdb_index_name_t **names; /* by their number: names[0] is not used */
    uint32_t names_num;       /* the next number */
    uint32_t names_alloc;
} mdb_index_t;

int mdb_index_init(mdb_index_t *index, mdb_strpool_t *strpool);

/* Free all the series, also the ones that have references. */
int mdb_index_destroy(mdb_index_t *index, mdb_storage_ctx_t *storage);

/* Number of series. */
static inline size_t mdb_index_size(const mdb_index_t *index)
{
    return index->id_table.used;
}

/* The labels are sorted by name, like label_set_add leaves them. */
mdb_index_metric_t *mdb_index_find(mdb_index_t *index, const char *metric,
                                   const label_set_t *labels);

/* The series with this ID, NULL if there is none: 0 is never the ID of a
 * series. */
mdb_index_metric_t *mdb_index_find_id(mdb_index_t *index, mdb_metric_id_t id);

/* Returns the series with this name and these labels: if there is none a new
 * one, with the next ID and without points (see mdb_storage_id_init), is added.
 * NULL if there is no memory. */
mdb_index_metric_t *mdb_index_insert(mdb_index_t *index, const char *metric,
                                     const label_set_t *labels);

/* Add a series that is not in the index, with this ID, or with the next one
 * if id is 0. Its name has its number, or the next one if it is new. Returns
 * NULL with errno set: EEXIST if there is a series with the ID or with the
 * name and the labels, ERANGE if there are too many names, and ENOMEM. */
mdb_index_metric_t *mdb_index_insert_id(mdb_index_t *index, mdb_metric_id_t id, const char *metric,
                                        const label_set_t *labels, uint32_t created);

/* The name of metric with this name or with this number, NULL if the index
 * does not have it. */
mdb_index_name_t *mdb_index_name_find(mdb_index_t *index, const char *name);

mdb_index_name_t *mdb_index_name_number(mdb_index_t *index, uint32_t number);

/* Add a name with its number, the ones that the catalog has: the next new
 * name has a number after it. Returns 0, EEXIST if the index has the name or
 * the number, ERANGE if the number is 0 or too big, or ENOMEM. */
int mdb_index_name_set(mdb_index_t *index, const char *name, uint32_t number);

/* The states of a state set. */
#define INDEX_STATES_MAX 64

/* Add num states to a series, after the ones that it has. Returns 0, ENOSPC
 * if it would have more than INDEX_STATES_MAX, or ENOMEM: no state is added
 * then. */
int mdb_index_metric_states_add(mdb_index_t *index, mdb_index_metric_t *m, const char *const *names,
                                size_t num, uint64_t time);

/* The bit of a state of a series: -1 if it does not have it. hint is the
 * bit that it is expected to have: the states are searched from it. */
int mdb_index_metric_state_find(const mdb_index_metric_t *m, const char *name, size_t hint);

/* Take the series out of the index: nobody finds it after this, and a new
 * series with its name and its labels has another ID. The series is not
 * changed. Returns 0, or ENOENT if it is not in the index. */
int mdb_index_remove(mdb_index_t *index, mdb_index_metric_t *m);

/* Free the name, the labels and the points of a series that is not in the
 * index (see mdb_index_remove) and mark it as purged. Returns true if it has no
 * references: the caller frees it then with mdb_index_metric_free, and if not
 * who releases the last reference does it. */
bool mdb_index_metric_purge(mdb_index_t *index, mdb_storage_ctx_t *storage, mdb_index_metric_t *m);

/* A pointer more to the series, kept without the lock of the index. */
static inline void mdb_index_metric_ref(mdb_index_metric_t *m)
{
    m->refs++;
}

/* Release a reference. Returns true if it was the last one of a series that
 * is purged: the caller frees it then with mdb_index_metric_free. */
static inline bool mdb_index_metric_unref(mdb_index_metric_t *m)
{
    if (m->refs > 0)
        m->refs--;
    return m->purged && (m->refs == 0);
}

/* Free a series that is purged and has no references: nobody has its lock,
 * and nobody can take it. */
void mdb_index_metric_free(mdb_index_metric_t *m);

/* All the series, sorted by ID: the order in which they were added. */
mdb_series_list_t *mdb_index_get_series(mdb_index_t *index);
