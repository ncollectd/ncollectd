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

static void index_metric_id_reset(index_metric_id_t *set)
{
    if (set == NULL)
        return;

    free(set->ptr);
    set->ptr = NULL;
    set->alloc = 0;
    set->num = 0;
}

static inline int index_metric_id_resize(index_metric_id_t *set, size_t need)
{
    size_t new_size = set->num + need;
    if (new_size == 1) {
        new_size = 1024;
    } else {
        new_size = 1 << (64 - __builtin_clzl(new_size - 1));
    }

    index_metric_t **new_ptr = realloc(set->ptr, sizeof(*set->ptr) * new_size);
    if (new_ptr == NULL)
        return ENOMEM;

    set->ptr = new_ptr;
    set->alloc = new_size;

    return 0;
}

static inline int index_metric_id_avail(index_metric_id_t *set)
{
    return set->alloc > set->num ? (int)(set->alloc - set->num) : 0;
}

static int index_metric_alloc(index_metric_id_t *set, metric_id_t *id, index_metric_t **mc)
{
    if (index_metric_id_avail(set) < 1) {
        if (index_metric_id_resize(set, 1) != 0)
            return ENOMEM;
    }

    index_metric_t *m = calloc(1, sizeof(*m));
    if (m == NULL) {
        return ENOMEM;
    }

    set->ptr[set->num] = m;
    *mc = m;
    *id = set->num;
    set->num++;

    return 0;
}

static void index_metric_free(void *arg1, void *arg2)
{
    index_metric_t *mcm = arg1;
    storage_t *st = arg2;

    if (mcm == NULL)
        return;

    strpool_unref(st->strpool, mcm->name);
    for (size_t i = 0; i <  mcm->labels.num; i++) {
        index_metric_label_pair_t *pair = &mcm->labels.ptr[i];
        strpool_unref(st->strpool, pair->name);
        strpool_unref(st->strpool, pair->value);
    }
    free(mcm->labels.ptr);
    storage_id_destroy(st, &mcm->sid);
    free(mcm);
}

#define STR_GS "\035\0"
#define STR_RS "\036\0"

static int index_insert_cmp(const void *a, const void *b)
{
    const index_metric_t *mcma = (const index_metric_t *)a;
    const index_metric_t *mcmb = (const index_metric_t *)b;

    int cmp = strcmp(mcma->name->str, mcmb->name->str);
    if (cmp != 0)
        return cmp;

    if (mcma->labels.num != mcmb->labels.num)
        return mcma->labels.num - mcmb->labels.num;

    for (size_t i = 0; i <  mcma->labels.num; i++) {
        index_metric_label_pair_t *paira = &mcma->labels.ptr[i];
        index_metric_label_pair_t *pairb = &mcmb->labels.ptr[i];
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
    char *name;
    label_set_t labels;
} find_metric_t;

static int index_find_cmp(const void *a, const void *b)
{
    const find_metric_t *mf = (const find_metric_t *)a;
    const index_metric_t *mi = (const index_metric_t *)b;

    int cmp = strcmp(mf->name, mi->name->str);
    if (cmp != 0)
        return cmp;

    if (mf->labels.num != mi->labels.num)
        return mf->labels.num - mi->labels.num;

    for (size_t i = 0; i <  mf->labels.num; i++) {
        label_pair_t *fpair = &mf->labels.ptr[i];
        index_metric_label_pair_t *ipair = &mi->labels.ptr[i];

        cmp = strcmp(fpair->name, ipair->name->str);
        if (cmp != 0)
            return cmp;
        cmp = strcmp(fpair->value, ipair->value->str);
        if (cmp != 0)
            return cmp;
    }

    return 0;
}

index_metric_t *index_find(mdb_index_t *index, char *metric, label_set_t *labels)
{
    find_metric_t mf = {
        .name = metric,
        .labels = (label_set_t) {
            .num = 0,
            .ptr = NULL
        }
    };

    htable_hash_t hash = htable_hash(metric, HTABLE_HASH_INIT);
    if (labels != NULL) {
        mf.labels.num = labels->num;
        mf.labels.ptr = labels->ptr;
        for (size_t i = 0; i < labels->num; i++) {
            label_pair_t *pair = &labels->ptr[i];
            hash = htable_hash(STR_GS, hash);
            hash = htable_hash(pair->name, hash);
            hash = htable_hash(STR_RS, hash);
            hash = htable_hash(pair->value, hash);
        }
    }

    index_metric_t *mcm = htable_find(&index->metric_table, hash, &mf, index_find_cmp);
    if (mcm != NULL)
        return mcm;

    return NULL;
}

index_metric_t *index_insert(mdb_index_t *index, char *metric, label_set_t *labels)
{
    find_metric_t mf = {
        .name = metric,
        .labels = (label_set_t) {
            .num = 0,
            .ptr = NULL
        }
    };

    htable_hash_t hash = htable_hash(metric, HTABLE_HASH_INIT);
    if (labels != NULL) {
        mf.labels.num = labels->num;
        mf.labels.ptr = labels->ptr;
        for (size_t i = 0; i < labels->num; i++) {
            label_pair_t *pair = &labels->ptr[i];
            hash = htable_hash(STR_GS, hash);
            hash = htable_hash(pair->name, hash);
            hash = htable_hash(STR_RS, hash);
            hash = htable_hash(pair->value, hash);
        }
    }

    index_metric_t *mcm = htable_find(&index->metric_table, hash, &mf, index_find_cmp);
    if (mcm != NULL) {
        return mcm;
    }

    metric_id_t id = 0;
    int status = index_metric_alloc(&index->set, &id, &mcm);
    if (status != 0) {
        return NULL;
    }

    // set metric data
    mcm->name = strpool_ref(index->strpool, metric);
    if (mcm->name == NULL)
        return NULL;

    if (labels != NULL) {
        mcm->labels.num = labels->num;
        mcm->labels.ptr = calloc(mcm->labels.num, sizeof(mcm->labels.ptr[0]));
        if (mcm->labels.ptr == NULL) {
            // FIXME
        }
        for (size_t i = 0; i < mcm->labels.num; i++) {
            label_pair_t *pair = &labels->ptr[i];
            index_metric_label_pair_t *ipair = &mcm->labels.ptr[i];

            ipair->name = strpool_ref(index->strpool, pair->name);
            ipair->value = strpool_ref(index->strpool, pair->value);
            if ((ipair->name == NULL) || (ipair->value == NULL)) {
                // FIXME
            }
        }
    }

    mcm->id = id;

    // FIXME mc->interval

    status = htable_add(&index->metric_table, hash, mcm, index_insert_cmp);
    if (status != 0) {
        // ERROR FIXME
        return NULL;
    }

    return mcm;
}

int index_init(mdb_index_t *index, strpool_t *strpool)
{
    index->strpool = strpool;
    htable_init(&index->metric_table, HTABLE_METRIC_SIZE);
    return 0;
}

int index_destroy(mdb_index_t *index, storage_t *storage)
{
    htable_destroy(&index->metric_table, index_metric_free, storage);
    index_metric_id_reset(&index->set);
    return 0;
}

mdb_series_list_t *index_get_series(mdb_index_t *index)
{
    mdb_series_list_t *sl = calloc(1, sizeof(*sl));
    if (sl == NULL)
        return NULL;

    sl->num = index->set.num;
    sl->ptr = NULL;

    if (sl->num == 0)
        return sl;

    mdb_series_t *s = calloc(index->set.num, sizeof(*s));
    if (s == NULL) {
        free(sl);
        return NULL;
    }

    sl->ptr = s;

    for (size_t i =0, n=0; i < index->set.alloc; i++) {
        index_metric_t *m = index->set.ptr[i];
        if (m != NULL) {
            s[n].name = (m->name != NULL) ? strdup(m->name->str) : NULL;
            for (size_t j = 0; j <  m->labels.num; j++) {
                label_set_add(&s[n].labels, true, m->labels.ptr[j].name->str,
                                                  m->labels.ptr[j].value->str);
            }

            n++;
            if (n == index->set.num)
                break;
        }
    }

    return sl;
}

mql_timeseries_set_t *index_get_series_ids(mdb_index_t *index, metric_id_set_t *ids)
{
    if (ids == NULL)
        return NULL;

    mql_timeseries_set_t *set = mql_timeseries_set_alloc(ids->num);
    if (set == NULL)
        return NULL;

    for (size_t i=0, n=0; i < ids->num; i++) {
        metric_id_t id = ids->ptr[i];
        if (id >= index->set.num)
            continue;
        index_metric_t *m = index->set.ptr[id];
        if (m != NULL) {
            set->ptr[n]->name = (m->name != NULL) ? strdup(m->name->str) : NULL;
//            label_set_clone(&set->ptr[n]->labels, m->label);
            for (size_t j = 0; j <  m->labels.num; j++) {
                label_set_add(&set->ptr[n]->labels, true, m->labels.ptr[j].name->str,
                                                          m->labels.ptr[j].value->str);
            }
            set->ptr[n]->sid = (void *)&m->sid;
            n++;
        }
    }

    /* The entries without metric are skipped by the caller (sid == NULL). */

    return set;
}
