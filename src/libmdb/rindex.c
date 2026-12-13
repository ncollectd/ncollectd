// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/htable.h"
#include "libutils/strbuf.h"
#include "libutils/dtoa.h"
#include "libutils/strlist.h"
#include "libmetric/metric.h"
#include "libmetric/metric_match.h"
#include "libmdb/metric_id.h"
#include "libmdb/rindex.h"
#include "libmql/util.h"

#include <regex.h>

#define HTABLE_FAMILY_SIZE      256
#define HTABLE_NAME_SIZE        256
#define HTABLE_LABEL_SIZE       4
#define HTABLE_LABEL_VALUE_SIZE 4


#if 0
static int rindex_append_value(__attribute__((unused)) rindex_metric_t *mcm,
                               __attribute__((unused)) cdtime_t interval,
                               __attribute__((unused)) double value,
                               __attribute__((unused)) cdtime_t time)
{

// FIXME
    return 0;
}
#endif

static void rindex_label_value_free(void *arg, void *data)
{
    rindex_label_value_t *mclv = arg;
    if (mclv == NULL)
        return;

    rindex_t *rindex = data;
    if (rindex == NULL)
        return;

    strpool_unref(rindex->strpool, mclv->lvalue);
    metric_id_set_destroy(&mclv->ids);
    free(mclv);
}

static int rindex_label_value_find_cmp(const void *a, const void *b)
{
    const char *str = (const char *)a;
    const rindex_label_value_t *mclv = (const rindex_label_value_t *)b;
    return strcmp(str, mclv->lvalue->str);
}

static int rindex_label_value_insert_cmp(const void *a, const void *b)
{
    const rindex_label_value_t *mclva = (const rindex_label_value_t *)a;
    const rindex_label_value_t *mclvb = (const rindex_label_value_t *)b;
    return strcmp(mclva->lvalue->str, mclvb->lvalue->str);
}

static inline rindex_label_value_t *rindex_label_value_get(htable_t *hvalue, char *value)
{
    htable_hash_t hash = htable_hash(value, HTABLE_HASH_INIT);
    return htable_find(hvalue, hash, value, rindex_label_value_find_cmp);
}

static rindex_label_value_t *rindex_label_value_getsert(rindex_t *rindex, htable_t *hvalue, char *value)
{
    htable_hash_t hash = htable_hash(value, HTABLE_HASH_INIT);
    rindex_label_value_t *mclv = htable_find(hvalue, hash, value, rindex_label_value_find_cmp);
    if (mclv == NULL) {
        mclv = calloc(1, sizeof(*mclv));
        if (mclv == NULL) {
//            ERROR("calloc failed");
            return NULL;
        }

        mclv->lvalue = strpool_ref(rindex->strpool, value);
        if (mclv->lvalue == NULL) {
//            ERROR("strpool ref failed");
            free(mclv);
            return NULL;
        }

        int status = htable_add(hvalue, hash, mclv, rindex_label_value_insert_cmp);
        if (status != 0) {
            // ERROR FIXME
            return NULL;
        }
    }

    return mclv;
}

static void rindex_label_free(void *arg, void *data)
{
    rindex_label_t *mcl = arg;

    if (arg == NULL)
        return;

    rindex_t *rindex = data;
    if (rindex == NULL)
        return;

    strpool_unref(rindex->strpool, mcl->lname);
    htable_destroy(&mcl->values, rindex_label_value_free, data);
    metric_id_set_destroy(&mcl->ids);
    free(mcl);
}

static int rindex_label_find_cmp(const void *a, const void *b)
{
    const char *str = (const char *)a;
    const rindex_label_t *mcl = (const rindex_label_t *)b;
    return strcmp(str, mcl->lname->str);
}

static int rindex_label_insert_cmp(const void *a, const void *b)
{
    const rindex_label_t *mcla = (const rindex_label_t *)a;
    const rindex_label_t *mclb = (const rindex_label_t *)b;
    return strcmp(mcla->lname->str, mclb->lname->str);
}

static inline rindex_label_t *rindex_label_get(htable_t *hlabel, char *name)

{
    htable_hash_t hash = htable_hash(name, HTABLE_HASH_INIT);
    return htable_find(hlabel, hash, name, rindex_label_find_cmp);
}

static rindex_label_t *rindex_label_getsert(rindex_t *rindex, htable_t *hlabel, char *name)
{
    htable_hash_t hash = htable_hash(name, HTABLE_HASH_INIT);
    rindex_label_t *mcl = htable_find(hlabel, hash, name, rindex_label_find_cmp);
    if (mcl == NULL) {
        mcl = calloc(1, sizeof(*mcl));
        if (mcl == NULL) {
//            ERROR("calloc failed");
            return NULL;
        }

        mcl->lname = strpool_ref(rindex->strpool, name);
        if (mcl->lname == NULL) {
//            ERROR("strpool_ref failed");
            free(mcl);
            return NULL;
        }

        htable_init(&mcl->values, HTABLE_LABEL_VALUE_SIZE); // FIXME error

        int status = htable_add(hlabel, hash, mcl, rindex_label_insert_cmp);
        if (status != 0) {
            // ERROR FIXME
            return NULL;
        }
    }

    return mcl;
}

static void rindex_name_free(void *arg, void *data)
{
    rindex_name_t *mcm = arg;

    if (mcm == NULL)
        return;

    rindex_t *rindex = data;
    if (rindex == NULL)
        return;

    strpool_unref(rindex->strpool, mcm->name);
    htable_destroy(&mcm->labels, rindex_label_free, data);
    metric_id_set_destroy(&mcm->ids);
    free(mcm);
}

static int rindex_name_find_cmp(const void *a, const void *b)
{
    const char *str = (const char *)a;
    const rindex_name_t *mcm = (const rindex_name_t *)b;
    return strcmp(str, mcm->name->str);
}

static int rindex_name_insert_cmp(const void *a, const void *b)
{
    const rindex_name_t *mcma = (const rindex_name_t *)a;
    const rindex_name_t *mcmb = (const rindex_name_t *)b;
    return strcmp(mcma->name->str, mcmb->name->str);
}

static inline rindex_name_t *rindex_name_get(rindex_t *mc, char *name)
{
    htable_hash_t hash = htable_hash(name, HTABLE_HASH_INIT);
    return htable_find(&mc->name_table, hash, name, rindex_name_find_cmp);
}

static rindex_name_t *rindex_name_getsert(rindex_t *mc, const char *name)
{
    htable_hash_t hash = htable_hash(name, HTABLE_HASH_INIT);
    rindex_name_t *mcn = htable_find(&mc->name_table, hash, name, rindex_name_find_cmp);

    if (mcn == NULL) {
        mcn = calloc(1, sizeof(*mcn));
        if (mcn == NULL) {
//            ERROR("calloc failed");
            return NULL;
        }
        mcn->name = strpool_ref(mc->strpool, name); // FIXME strpool
        if (mcn->name == NULL) {
//            ERROR("strpool_ref failed");
            free(mcn);
            return NULL;
        }
        htable_init(&mcn->labels, HTABLE_LABEL_SIZE); // FIXME error

        int status = htable_add(&mc->name_table, hash, mcn, rindex_name_insert_cmp);
        if (status != 0) {
            // ERROR FIXME
            return NULL;
        }
    }

    return mcn;
}

#if 0
static void rindex_metric_free(void *arg)
{
    rindex_metric_t *mcm = arg;

    if (mcm == NULL)
        return;

    free(mcm->name);
    label_set_reset(&mcm->label);
    // rindex_value_list_reset(&mcm->value); // FIXME
    free(mcm);
}
#endif

int rindex_insert(rindex_t *rindex, metric_id_t id, const char *metric, const label_set_t *label)
{
    rindex_name_t *mcn = rindex_name_getsert(rindex, metric);
    if (mcn == NULL)
        return -1;

    // Insert mcm in mcf
    int status = metric_id_set_insert(&mcn->ids, id);
    if (status != 0) {
        return -1;
    }

    for (size_t n = 0 ; (label != NULL) && (n < label->num); n++) {
        label_pair_t *pair = &label->ptr[n];

        rindex_label_t *mcl = rindex_label_getsert(rindex, &mcn->labels, pair->name);
        if (mcl == NULL)
            return -1;

        status = metric_id_set_insert(&mcl->ids, id);
        if (status != 0) {
            return -1;
        }

        rindex_label_value_t *mclv = rindex_label_value_getsert(rindex, &mcl->values, pair->value);
        if (mclv == NULL)
            return -1;

        status = metric_id_set_insert(&mclv->ids, id);
        if (status != 0) {
            return -1;
        }
    }

    return 0;
}

#if 0
static int rindex_insert_value(rindex_t *mc, metric_family_t *fam, metric_t *m,
                                     char *metric_name, size_t metric_name_len,
                                     label_set_t *labels, double value)
{
    rindex_metric_t *mcm = rindex_get(mc, fam, metric_name, metric_name_len, labels);
    if (mcm == NULL) {
        return ENOENT;
    }

    int status = rindex_append_value(mcm, m->interval, value, m->time);

    return status;
}
#endif


int rindex_init(rindex_t *rindex, strpool_t *strpool)
{
    rindex->strpool = strpool;
    htable_init(&rindex->name_table, HTABLE_NAME_SIZE);
    rindex->strpool = strpool;
//    htable_init(&rindex->family_table, HTABLE_FAMILY_SIZE);
//    htable_init(&rindex->metric_table, HTABLE_METRIC_SIZE);
    return 0;
}

int rindex_destroy(rindex_t *rindex)
{
    htable_destroy(&rindex->name_table, rindex_name_free, rindex);
//    htable_destroy(&rindex->family_table, rindex_family_free);
//    htable_destroy(&rindex->metric_table, rindex_metric_free);
    return 0;
}

strlist_t *rindex_get_metrics(rindex_t *rindex)
{
    strlist_t *sl = strlist_alloc(rindex->name_table.used);
    if (sl == NULL)
        return NULL;

    if (rindex->name_table.used == 0)
        return sl;

    for (size_t i=0;  i < rindex->name_table.size; i++) {
        rindex_name_t *mn = rindex->name_table.tbl[i].data;
        if ((mn != NULL) && (mn->name != NULL)) {
            strlist_append(sl, mn->name->str);
        }
    }

    return sl;
}

strlist_t *rindex_get_metric_labels(rindex_t *rindex, char *metric)
{
    htable_hash_t hash = htable_hash(metric, HTABLE_HASH_INIT);
    rindex_name_t *mn = htable_find(&rindex->name_table, hash, metric, rindex_name_find_cmp);
    if (mn == NULL)
        return NULL;


    strlist_t *sl = strlist_alloc(mn->labels.used);
    if (sl == NULL)
        return NULL;

    if (mn->labels.used == 0)
        return sl;

    for (size_t i = 0;  i < mn->labels.size;  i++) {
        rindex_label_t *ml = mn->labels.tbl[i].data;
        if ((ml != NULL) && (ml->lname != NULL))
            strlist_append(sl, ml->lname->str);
    }

    return sl;
}

strlist_t *rindex_get_metric_label_value(rindex_t *rindex, char *metric, char *label)
{
    htable_hash_t hash = htable_hash(metric, HTABLE_HASH_INIT);
    rindex_name_t *mn = htable_find(&rindex->name_table, hash, metric, rindex_name_find_cmp);
    if (mn == NULL)
        return NULL;

    hash = htable_hash(label, HTABLE_HASH_INIT);
    rindex_label_t *ml = htable_find(&mn->labels, hash, label,  rindex_label_find_cmp);
    if (ml == NULL)
        return NULL;

    strlist_t *sl = strlist_alloc(mn->labels.used);
    if (sl == NULL)
        return NULL;

    if (ml->values.used == 0)
        return sl;

    for (size_t i = 0;  i < ml->values.size;  i++) {
        rindex_label_value_t *mlv =  ml->values.tbl[i].data;
        if ((mlv != NULL) && (mlv->lvalue != NULL))
            strlist_append(sl, mlv->lvalue->str);
    }

    return sl;
}

/* Restrict the ids with an equal matcher that has a list of values: the ids
 * of the series that have any of them. An empty value in the list is the
 * series without the label, that are not in the index of its values: the
 * ids are not restricted then, the caller filters them. */
static int rindex_match_label_list(metric_id_set_t *result, rindex_label_t *mcl,
                                                            metric_match_pair_t *pair)
{
    for (size_t i = 0; i <= pair->list_num; i++) {
        const char *value = (i == 0) ? pair->value.string : pair->list[i - 1].string;
        if ((value == NULL) || (value[0] == '\0'))
            return 0;
    }

    metric_id_set_t ids = {0};

    for (size_t i = 0; (mcl != NULL) && (i <= pair->list_num); i++) {
        char *value = (i == 0) ? pair->value.string : pair->list[i - 1].string;
        rindex_label_value_t *mclv = rindex_label_value_get(&mcl->values, value);
        if (mclv == NULL)
            continue;

        metric_id_set_t prev = {0};
        metric_id_set_swap(&prev, &ids);
        int status = metric_id_set_union(&ids, &prev, &mclv->ids);
        metric_id_set_destroy(&prev);
        if (status != 0) {
            metric_id_set_destroy(&ids);
            return status;
        }
    }

    metric_id_set_t prev = {0};
    metric_id_set_swap(&prev, result);
    int status = metric_id_set_intersect(result, &prev, &ids);
    metric_id_set_destroy(&prev);
    metric_id_set_destroy(&ids);

    return status;
}

/* Restrict the ids of a metric name with the equal matchers of the labels.
 * The rest of matchers are not evaluated here: the result is a superset of the
 * metrics that match, that must be filtered with the labels of every metric. */
static int rindex_match_metric_labels(metric_id_set_t *result, rindex_name_t *mcn,
                                                               metric_match_set_t *match)
{
    int status = metric_id_set_clone(result, &mcn->ids);
    if (status != 0)
        return status;

    if (match == NULL)
        return 0;

    for (size_t i = 0; i < match->num; i++) {
        metric_match_pair_t *pair = match->ptr[i];
        if ((pair == NULL) || (pair->op != METRIC_MATCH_OP_EQL))
            continue;

        rindex_label_t *mcl = rindex_label_get(&mcn->labels, pair->name);

        if (pair->list_num > 0) {
            status = rindex_match_label_list(result, mcl, pair);
            if (status != 0)
                return status;
            if (metric_id_size(result) == 0)
                break;
            continue;
        }

        rindex_label_value_t *mclv = NULL;
        if (mcl != NULL)
            mclv = rindex_label_value_get(&mcl->values, pair->value.string);

        if (mclv == NULL) {
            metric_id_set_reset(result);
            return 0;
        }

        metric_id_set_t prev = {0};
        metric_id_set_swap(&prev, result);
        status = metric_id_set_intersect(result, &prev, &mclv->ids);
        metric_id_set_destroy(&prev);
        if (status != 0)
            return status;

        if (metric_id_size(result) == 0)
            break;
    }

    return 0;
}

static bool rindex_match_name(metric_match_set_t *match, const char *name)
{
    for (size_t i = 0; i < match->num; i++) {
        metric_match_pair_t *pair = match->ptr[i];
        if (pair == NULL)
            continue;
        if (!mql_match_value(pair, name))
            return false;
    }

    return true;
}

/* Add to the result the ids of a metric name that can match the labels. */
static int rindex_search_name(metric_id_set_t *result, rindex_name_t *mcn,
                                                       metric_match_set_t *labels)
{
    metric_id_set_t ids = {0};
    int status = rindex_match_metric_labels(&ids, mcn, labels);
    if (status != 0) {
        metric_id_set_destroy(&ids);
        return status;
    }

    if (metric_id_size(&ids) > 0) {
        metric_id_set_t prev = {0};
        metric_id_set_swap(&prev, result);
        status = metric_id_set_union(result, &prev, &ids);
        metric_id_set_destroy(&prev);
    }
    metric_id_set_destroy(&ids);

    return status;
}

/* Search the ids of the metrics that can match.
 * The result is a sorted superset: the metric name and the equal matchers of
 * the labels are resolved with the index, the caller must check the rest. */
int rindex_search(rindex_t *rindex, metric_id_set_t *result, const metric_match_t *match)
{
    if ((result == NULL) || (match == NULL))
        return 0;

    metric_id_set_reset(result);

    bool has_name = (match->name != NULL) && (match->name->num > 0);

    if (has_name && (match->name->num == 1) && (match->name->ptr[0] != NULL) &&
        (match->name->ptr[0]->op == METRIC_MATCH_OP_EQL)) {
        /* The exact names, one or a list of them, are searched in the index.
           The same name can be twice in the list: the union has it once. */
        metric_match_pair_t *pair = match->name->ptr[0];
        for (size_t i = 0; i <= pair->list_num; i++) {
            char *name = (i == 0) ? pair->value.string : pair->list[i - 1].string;
            rindex_name_t *mcn = (name != NULL) ? rindex_name_get(rindex, name) : NULL;
            if (mcn == NULL)
                continue;
            int status = rindex_search_name(result, mcn, match->labels);
            if (status != 0)
                return status;
        }
        return 0;
    }

    /* There is no exact name: walk all the metric names. */
    for (size_t i = 0; i < rindex->name_table.size; i++) {
        rindex_name_t *mcn = rindex->name_table.tbl[i].data;
        if ((mcn == NULL) || (mcn->name == NULL))
            continue;

        if (has_name && !rindex_match_name(match->name, mcn->name->str))
            continue;

        int status = rindex_search_name(result, mcn, match->labels);
        if (status != 0)
            return status;
    }

    return 0;
}
