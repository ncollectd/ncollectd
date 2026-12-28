// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/time.h"
#include "libutils/strbuf.h"
#include "libutils/htable.h"
#include "libmetric/label_set.h"
#include "libmetric/metric.h"
#include "libmdb/metric_id.h"
#include "libmdb/index.h"
#include "libmdb/series_list.h"

#define HTABLE_METRIC_SIZE      256

#define STR_GS "\035\0"
#define STR_RS "\036\0"

/* The same hash for the labels of a metric and for the ones of a series */
static htable_hash_t index_hash_labels(const char *metric, const label_set_t *labels)
{
    htable_hash_t hash = htable_hash(metric, HTABLE_HASH_INIT);

    for (size_t i = 0; (labels != NULL) && (i < labels->num); i++) {
        label_pair_t *pair = &labels->ptr[i];
        hash = htable_hash(STR_GS, hash);
        hash = htable_hash(pair->name, hash);
        hash = htable_hash(STR_RS, hash);
        hash = htable_hash(pair->value, hash);
    }

    return hash;
}

static htable_hash_t index_hash_metric(const mdb_index_metric_t *m)
{
    htable_hash_t hash = htable_hash(m->name->str, HTABLE_HASH_INIT);

    for (size_t i = 0; i < m->labels.num; i++) {
        mdb_index_metric_label_pair_t *pair = &m->labels.ptr[i];
        hash = htable_hash(STR_GS, hash);
        hash = htable_hash(pair->name->str, hash);
        hash = htable_hash(STR_RS, hash);
        hash = htable_hash(pair->value->str, hash);
    }

    return hash;
}

/* The IDs are consecutive numbers: the ones of the series that are added
 * together are together in the table. */
static inline htable_hash_t index_hash_id(mdb_metric_id_t id)
{
    return (htable_hash_t)(id ^ (id >> 32));
}

static int index_id_find_cmp(const void *a, const void *b)
{
    const mdb_metric_id_t *id = a;
    const mdb_index_metric_t *m = b;

    return *id == m->id ? 0 : 1;
}

static int index_id_insert_cmp(const void *a, const void *b)
{
    const mdb_index_metric_t *ma = a;
    const mdb_index_metric_t *mb = b;

    return ma->id == mb->id ? 0 : 1;
}

/* Release the strings of the series, that are not used after it. */
static void index_metric_strings_unref(mdb_index_t *index, mdb_index_metric_t *m)
{
    mdb_strpool_unref(index->strpool, m->name);
    m->name = NULL;

    const mdb_index_state_t *states = mdb_index_metric_states(m);
    for (size_t i = 0; i < m->states; i++)
        mdb_strpool_unref(index->strpool, states[i].name);
    m->states = 0;

    for (size_t i = 0; i < m->labels.num; i++) {
        mdb_index_metric_label_pair_t *pair = &m->labels.ptr[i];
        mdb_strpool_unref(index->strpool, pair->name);
        mdb_strpool_unref(index->strpool, pair->value);
    }
    free(m->labels.ptr);
    m->labels.ptr = NULL;
    m->labels.num = 0;
}

_Static_assert(sizeof(mdb_index_state_t) == sizeof(mdb_index_metric_label_pair_t),
               "a state does not have the size of a label");

int mdb_index_metric_states_add(mdb_index_t *index, mdb_index_metric_t *m, const char *const *names,
                                size_t num, uint64_t time)
{
    if ((index == NULL) || (m == NULL) || ((names == NULL) && (num > 0)))
        return EINVAL;

    if (num == 0)
        return 0;

    if ((num > INDEX_STATES_MAX) || (((size_t)m->states + num) > INDEX_STATES_MAX))
        return ENOSPC;

    /* the references before the array changes: if one fails nothing does */
    mdb_strpool_ref_t *refs[INDEX_STATES_MAX];
    for (size_t i = 0; i < num; i++) {
        refs[i] = names[i] != NULL ? mdb_strpool_ref(index->strpool, names[i]) : NULL;
        if (refs[i] == NULL) {
            for (size_t j = 0; j < i; j++)
                mdb_strpool_unref(index->strpool, refs[j]);
            return names[i] == NULL ? EINVAL : ENOMEM;
        }
    }

    size_t total = m->labels.num + m->states + num;
    mdb_index_metric_label_pair_t *ptr = realloc(m->labels.ptr, total * sizeof(*ptr));
    if (ptr == NULL) {
        for (size_t i = 0; i < num; i++)
            mdb_strpool_unref(index->strpool, refs[i]);
        return ENOMEM;
    }
    m->labels.ptr = ptr;

    mdb_index_state_t *states = (mdb_index_state_t *)(void *)(ptr + m->labels.num);
    for (size_t i = 0; i < num; i++)
        states[m->states + i] = (mdb_index_state_t){.name = refs[i], .time = time};
    m->states = (uint8_t)(m->states + num);

    return 0;
}

int mdb_index_metric_state_find(const mdb_index_metric_t *m, const char *name, size_t hint)
{
    if ((m == NULL) || (name == NULL) || (m->states == 0))
        return -1;

    const mdb_index_state_t *states = mdb_index_metric_states(m);

    /* who sends them does it in the same order most of the times */
    if ((hint < m->states) && (strcmp(states[hint].name->str, name) == 0))
        return (int)hint;

    for (size_t i = 0; i < m->states; i++) {
        if (strcmp(states[i].name->str, name) == 0)
            return (int)i;
    }

    return -1;
}

static int index_name_find_cmp(const void *a, const void *b)
{
    const char *name = a;
    const mdb_index_name_t *iname = b;

    return strcmp(name, iname->name->str);
}

static int index_name_insert_cmp(const void *a, const void *b)
{
    const mdb_index_name_t *ina = a;
    const mdb_index_name_t *inb = b;

    return strcmp(ina->name->str, inb->name->str);
}

mdb_index_name_t *mdb_index_name_find(mdb_index_t *index, const char *name)
{
    if ((index == NULL) || (name == NULL))
        return NULL;

    return htable_find(&index->name_table, htable_hash(name, HTABLE_HASH_INIT), name,
                       index_name_find_cmp);
}

mdb_index_name_t *mdb_index_name_number(mdb_index_t *index, uint32_t number)
{
    if ((index == NULL) || (number == 0) || (number >= index->names_num))
        return NULL;

    return index->names[number];
}

/* Add a name that the index does not have, with a number that no name has. */
static mdb_index_name_t *index_name_add(mdb_index_t *index, const char *name, uint32_t number)
{
    if ((number == 0) || (number >= INDEX_NAMES_MAX)) {
        errno = ERANGE;
        return NULL;
    }

    if (number >= index->names_alloc) {
        uint32_t alloc = index->names_alloc == 0 ? 64 : index->names_alloc;
        while (alloc <= number)
            alloc *= 2;

        mdb_index_name_t **names = realloc(index->names, alloc * sizeof(*names));
        if (names == NULL) {
            errno = ENOMEM;
            return NULL;
        }
        memset(names + index->names_alloc, 0, (alloc - index->names_alloc) * sizeof(*names));
        index->names = names;
        index->names_alloc = alloc;
    }

    mdb_index_name_t *iname = calloc(1, sizeof(*iname));
    if (iname != NULL)
        iname->name = mdb_strpool_ref(index->strpool, name);
    if ((iname == NULL) || (iname->name == NULL)) {
        free(iname);
        errno = ENOMEM;
        return NULL;
    }
    iname->number = number;

    if (htable_add(&index->name_table, htable_hash(name, HTABLE_HASH_INIT), iname,
                   index_name_insert_cmp) != 0) {
        mdb_strpool_unref(index->strpool, iname->name);
        free(iname);
        errno = ENOMEM;
        return NULL;
    }

    index->names[number] = iname;
    if (number >= index->names_num)
        index->names_num = number + 1;

    return iname;
}

int mdb_index_name_set(mdb_index_t *index, const char *name, uint32_t number)
{
    if ((index == NULL) || (name == NULL))
        return EINVAL;

    if ((mdb_index_name_find(index, name) != NULL) ||
        (mdb_index_name_number(index, number) != NULL))
        return EEXIST;

    return index_name_add(index, name, number) != NULL ? 0 : errno;
}

static void index_name_destroy(void *arg1, void *arg2)
{
    mdb_index_name_t *iname = arg1;
    mdb_index_t *index = arg2;

    if (iname == NULL)
        return;

    mdb_strpool_unref(index->strpool, iname->name);
    free(iname);
}

typedef struct {
    mdb_index_t *index;
    mdb_storage_ctx_t *storage;
} index_destroy_t;

static void index_metric_destroy(void *arg1, void *arg2)
{
    mdb_index_metric_t *m = arg1;
    index_destroy_t *destroy = arg2;

    if (m == NULL)
        return;

    index_metric_strings_unref(destroy->index, m);
    mdb_storage_id_destroy(destroy->storage, &m->sid);
    mdb_index_metric_free(m);
}

static int index_insert_cmp(const void *a, const void *b)
{
    const mdb_index_metric_t *mcma = (const mdb_index_metric_t *)a;
    const mdb_index_metric_t *mcmb = (const mdb_index_metric_t *)b;

    int cmp = strcmp(mcma->name->str, mcmb->name->str);
    if (cmp != 0)
        return cmp;

    if (mcma->labels.num != mcmb->labels.num)
        return mcma->labels.num < mcmb->labels.num ? -1 : 1;

    for (size_t i = 0; i <  mcma->labels.num; i++) {
        mdb_index_metric_label_pair_t *paira = &mcma->labels.ptr[i];
        mdb_index_metric_label_pair_t *pairb = &mcmb->labels.ptr[i];
        cmp = strcmp(paira->name->str, pairb->name->str);
        if (cmp != 0)
            return cmp;
        cmp = strcmp(paira->value->str, pairb->value->str);
        if (cmp != 0)
            return cmp;
    }

    return 0;
}

typedef struct {
    const char *name;
    size_t num;
    const label_pair_t *ptr;
} find_metric_t;

static int index_find_cmp(const void *a, const void *b)
{
    const find_metric_t *mf = (const find_metric_t *)a;
    const mdb_index_metric_t *mi = (const mdb_index_metric_t *)b;

    int cmp = strcmp(mf->name, mi->name->str);
    if (cmp != 0)
        return cmp;

    if (mf->num != mi->labels.num)
        return mf->num < mi->labels.num ? -1 : 1;

    for (size_t i = 0; i <  mf->num; i++) {
        const label_pair_t *fpair = &mf->ptr[i];
        mdb_index_metric_label_pair_t *ipair = &mi->labels.ptr[i];

        cmp = strcmp(fpair->name, ipair->name->str);
        if (cmp != 0)
            return cmp;
        cmp = strcmp(fpair->value, ipair->value->str);
        if (cmp != 0)
            return cmp;
    }

    return 0;
}

mdb_index_metric_t *mdb_index_find(mdb_index_t *index, const char *metric,
                                   const label_set_t *labels)
{
    if ((index == NULL) || (metric == NULL))
        return NULL;

    find_metric_t mf = {
        .name = metric,
        .num = labels != NULL ? labels->num : 0,
        .ptr = labels != NULL ? labels->ptr : NULL,
    };

    htable_hash_t hash = index_hash_labels(metric, labels);

    return htable_find(&index->metric_table, hash, &mf, index_find_cmp);
}

mdb_index_metric_t *mdb_index_find_id(mdb_index_t *index, mdb_metric_id_t id)
{
    if (index == NULL)
        return NULL;

    return htable_find(&index->id_table, index_hash_id(id), &id, index_id_find_cmp);
}

mdb_index_metric_t *mdb_index_insert(mdb_index_t *index, const char *metric,
                                     const label_set_t *labels)
{
    mdb_index_metric_t *m = mdb_index_find(index, metric, labels);
    if (m != NULL)
        return m;

    return mdb_index_insert_id(index, 0, metric, labels, (uint32_t)CDTIME_T_TO_TIME_T(cdtime()));
}

mdb_index_metric_t *mdb_index_insert_id(mdb_index_t *index, mdb_metric_id_t id, const char *metric,
                                        const label_set_t *labels, uint32_t created)
{
    if ((index == NULL) || (metric == NULL)) {
        errno = EINVAL;
        return NULL;
    }

    if (id == 0)
        id = index->next_id;

    if ((mdb_index_find_id(index, id) != NULL) || (mdb_index_find(index, metric, labels) != NULL)) {
        errno = EEXIST;
        return NULL;
    }

    /* The number of its name: the next one if the name is new */
    mdb_index_name_t *iname = mdb_index_name_find(index, metric);
    if (iname == NULL) {
        iname = index_name_add(index, metric, index->names_num == 0 ? 1 : index->names_num);
        if (iname == NULL)
            return NULL;
    }

    errno = ENOMEM;

    mdb_index_metric_t *m = calloc(1, sizeof(*m));
    if (m == NULL)
        return NULL;

    if (pthread_mutex_init(&m->lock, NULL) != 0) {
        free(m);
        return NULL;
    }

    m->metric = iname->number;
    m->created = created;

    m->name = mdb_strpool_ref(index->strpool, metric);
    if (m->name == NULL) {
        mdb_index_metric_free(m);
        return NULL;
    }

    if ((labels != NULL) && (labels->num > 0)) {
        m->labels.ptr = calloc(labels->num, sizeof(m->labels.ptr[0]));
        if (m->labels.ptr == NULL) {
            index_metric_strings_unref(index, m);
            mdb_index_metric_free(m);
            return NULL;
        }
        m->labels.num = labels->num;

        bool fail = false;
        for (size_t i = 0; i < m->labels.num; i++) {
            label_pair_t *pair = &labels->ptr[i];
            mdb_index_metric_label_pair_t *ipair = &m->labels.ptr[i];

            ipair->name = mdb_strpool_ref(index->strpool, pair->name);
            ipair->value = mdb_strpool_ref(index->strpool, pair->value);
            if ((ipair->name == NULL) || (ipair->value == NULL))
                fail = true;
        }

        if (fail) {
            /* a NULL reference is not released */
            index_metric_strings_unref(index, m);
            mdb_index_metric_free(m);
            return NULL;
        }
    }

    m->id = id;

    int status = htable_add(&index->metric_table, index_hash_metric(m), m, index_insert_cmp);
    if (status != 0) {
        index_metric_strings_unref(index, m);
        mdb_index_metric_free(m);
        return NULL;
    }

    status = htable_add(&index->id_table, index_hash_id(m->id), m, index_id_insert_cmp);
    if (status != 0) {
        htable_remove(&index->metric_table, index_hash_metric(m), m, index_insert_cmp);
        index_metric_strings_unref(index, m);
        mdb_index_metric_free(m);
        return NULL;
    }

    /* the ID is used: it is not the one of another series, also if this
     * one is removed */
    if (id >= index->next_id)
        index->next_id = id + 1;

    return m;
}

int mdb_index_remove(mdb_index_t *index, mdb_index_metric_t *m)
{
    if ((index == NULL) || (m == NULL) || (m->name == NULL))
        return ENOENT;

    if (htable_find(&index->id_table, index_hash_id(m->id), &m->id, index_id_find_cmp) != m)
        return ENOENT;

    htable_remove(&index->id_table, index_hash_id(m->id), &m->id, index_id_find_cmp);
    htable_remove(&index->metric_table, index_hash_metric(m), m, index_insert_cmp);

    return 0;
}

bool mdb_index_metric_purge(mdb_index_t *index, mdb_storage_ctx_t *storage, mdb_index_metric_t *m)
{
    index_metric_strings_unref(index, m);
    mdb_storage_id_destroy(storage, &m->sid);
    m->purged = true;

    return m->refs == 0;
}

void mdb_index_metric_free(mdb_index_metric_t *m)
{
    if (m == NULL)
        return;

    pthread_mutex_destroy(&m->lock);
    free(m);
}

int mdb_index_init(mdb_index_t *index, mdb_strpool_t *strpool)
{
    index->strpool = strpool;
    index->next_id = 1;

    int status = htable_init(&index->metric_table, HTABLE_METRIC_SIZE);
    if (status != 0)
        return status;

    status = htable_init(&index->id_table, HTABLE_METRIC_SIZE);
    if (status != 0) {
        htable_destroy(&index->metric_table, NULL, NULL);
        return status;
    }

    status = htable_init(&index->name_table, HTABLE_METRIC_SIZE);
    if (status != 0) {
        htable_destroy(&index->id_table, NULL, NULL);
        htable_destroy(&index->metric_table, NULL, NULL);
        return status;
    }

    index->names = NULL;
    index->names_num = 0;
    index->names_alloc = 0;

    return 0;
}

int mdb_index_destroy(mdb_index_t *index, mdb_storage_ctx_t *storage)
{
    index_destroy_t destroy = {.index = index, .storage = storage};

    /* every series is in both tables */
    htable_destroy(&index->id_table, NULL, NULL);
    htable_destroy(&index->metric_table, index_metric_destroy, &destroy);

    htable_destroy(&index->name_table, index_name_destroy, index);
    free(index->names);
    index->names = NULL;
    index->names_num = 0;
    index->names_alloc = 0;

    return 0;
}

static int index_metric_id_cmp(const void *a, const void *b)
{
    const mdb_index_metric_t *ma = *(mdb_index_metric_t * const *)a;
    const mdb_index_metric_t *mb = *(mdb_index_metric_t * const *)b;

    if (ma->id < mb->id)
        return -1;
    return ma->id > mb->id ? 1 : 0;
}

mdb_series_list_t *mdb_index_get_series(mdb_index_t *index)
{
    mdb_series_list_t *sl = calloc(1, sizeof(*sl));
    if (sl == NULL)
        return NULL;

    size_t num = mdb_index_size(index);
    if (num == 0)
        return sl;

    /* the table has them in the order of their hashes */
    mdb_index_metric_t **metrics = malloc(num * sizeof(*metrics));
    if (metrics == NULL) {
        free(sl);
        return NULL;
    }

    /* A state set is listed as the series of its states, every one with
     * the label of the state, that has the name of the metric. */
    size_t n = 0;
    size_t total = 0;
    htable_iter_t iter = {0};
    mdb_index_metric_t *m = NULL;
    while (((m = htable_next(&index->id_table, &iter)) != NULL) && (n < num)) {
        metrics[n++] = m;
        total += m->states > 0 ? m->states : 1;
    }

    mdb_series_t *s = calloc(total, sizeof(*s));
    if (s == NULL) {
        free(metrics);
        free(sl);
        return NULL;
    }

    qsort(metrics, n, sizeof(*metrics), index_metric_id_cmp);

    size_t out = 0;
    for (size_t i = 0; i < n; i++) {
        m = metrics[i];
        const mdb_index_state_t *states = mdb_index_metric_states(m);
        size_t copies = m->states > 0 ? m->states : 1;

        for (size_t c = 0; c < copies; c++, out++) {
            s[out].name = (m->name != NULL) ? strdup(m->name->str) : NULL;
            for (size_t j = 0; j < m->labels.num; j++) {
                label_set_add(&s[out].labels, true, m->labels.ptr[j].name->str,
                                                    m->labels.ptr[j].value->str);
            }
            if ((m->states > 0) && (m->name != NULL))
                label_set_add(&s[out].labels, true, m->name->str, states[c].name->str);
        }
    }

    free(metrics);

    sl->num = out;
    sl->ptr = s;

    return sl;
}
