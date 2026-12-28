// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/strlist.h"
#include "libmetric/metric.h"
#include "libmetric/metric_match.h"
#include "libmdb/metric_id.h"
#include "libmdb/metric_id_cset.h"
#include "libmdb/mdb_htable.h"
#include "libmdb/index.h"
#include "libmdb/rindex.h"
#include "libmql/util.h"

/* The labels of a series that are in the stack when it is added with its
 * strings: with more of them the array is allocated. */
#define RINDEX_INSERT_LABELS 16

/* The tables of the index have the strings of the pool as keys, and the
 * nodes are their entries: a pointer to a node is valid until the next
 * insert or remove in its table. To search a string that is not a
 * reference, as the ones of a query, first it is searched in the pool: if
 * it is not there no table has it. */
static void *rindex_find(mdb_rindex_t *rindex, const mdb_htable_t *ht, const char *str)
{
    mdb_strpool_ref_t *ref = mdb_strpool_find(rindex->strpool, str);
    if (ref == NULL)
        return NULL;

    /* the entry has its reference of the string */
    void *entry = mdb_htable_find(ht, ref);
    mdb_strpool_unref(rindex->strpool, ref);

    return entry;
}

static inline mdb_rindex_label_value_t *rindex_label_value_get(mdb_rindex_t *rindex,
                                                               const mdb_htable_t *hvalue,
                                                               const char *value)
{
    return rindex_find(rindex, hvalue, value);
}

static inline mdb_rindex_label_t *rindex_label_get(mdb_rindex_t *rindex, const mdb_htable_t *hlabel,
                                                   const char *name)
{
    return rindex_find(rindex, hlabel, name);
}

static inline mdb_rindex_name_t *rindex_name_get(mdb_rindex_t *rindex, const char *name)
{
    return rindex_find(rindex, &rindex->name_table, name);
}

/* The entry of a string in a table, that is added if it does not exist.
 * A new entry takes a reference of the string. */
static void *rindex_getsert(mdb_rindex_t *rindex, mdb_htable_t *ht, mdb_strpool_ref_t *ref,
                            bool *created)
{
    void *entry = mdb_htable_insert(ht, ref, created);
    if ((entry != NULL) && *created && (mdb_strpool_dup(rindex->strpool, ref) == NULL)) {
        mdb_htable_remove(ht, ref);
        *created = false;
        return NULL;
    }

    return entry;
}

static mdb_rindex_label_value_t *rindex_label_value_getsert(mdb_rindex_t *rindex,
                                                            mdb_htable_t *hvalue,
                                                            mdb_strpool_ref_t *value)
{
    bool created = false;
    mdb_rindex_label_value_t *mclv = rindex_getsert(rindex, hvalue, value, &created);
    if (created) {
        rindex->stats.values++;
        rindex->stats.sets++;
    }

    return mclv;
}

static mdb_rindex_label_t *rindex_label_getsert(mdb_rindex_t *rindex, mdb_htable_t *hlabel,
                                                mdb_strpool_ref_t *name)
{
    bool created = false;
    mdb_rindex_label_t *mcl = rindex_getsert(rindex, hlabel, name, &created);
    if (created) {
        mdb_htable_init(&mcl->values, sizeof(mdb_rindex_label_value_t));
        rindex->stats.labels++;
        rindex->stats.sets++;
    }

    return mcl;
}

static mdb_rindex_name_t *rindex_name_getsert(mdb_rindex_t *rindex, mdb_strpool_ref_t *name)
{
    bool created = false;
    mdb_rindex_name_t *mcn = rindex_getsert(rindex, &rindex->name_table, name, &created);
    if (created) {
        mdb_htable_init(&mcn->labels, sizeof(mdb_rindex_label_t));
        rindex->stats.metrics++;
        rindex->stats.sets++;
    }

    return mcn;
}

/* Release what a node has. The node is not freed: it is an entry of a table,
 * or a copy of one that was removed. */
static void rindex_label_value_free(mdb_rindex_t *rindex, mdb_rindex_label_value_t *mclv)
{
    mdb_strpool_unref(rindex->strpool, mclv->lvalue);
    mdb_metric_id_cset_destroy(&mclv->ids);
}

static void rindex_label_free(mdb_rindex_t *rindex, mdb_rindex_label_t *mcl)
{
    /* the walk does not read the strings of the keys */
    uint32_t iter = 0;
    mdb_rindex_label_value_t *mclv = NULL;
    while ((mclv = mdb_htable_next(&mcl->values, &iter)) != NULL)
        rindex_label_value_free(rindex, mclv);

    mdb_htable_destroy(&mcl->values);
    mdb_strpool_unref(rindex->strpool, mcl->lname);
    mdb_metric_id_cset_destroy(&mcl->ids);
}

static void rindex_name_free(mdb_rindex_t *rindex, mdb_rindex_name_t *mcn)
{
    uint32_t iter = 0;
    mdb_rindex_label_t *mcl = NULL;
    while ((mcl = mdb_htable_next(&mcn->labels, &iter)) != NULL)
        rindex_label_free(rindex, mcl);

    mdb_htable_destroy(&mcn->labels);
    mdb_strpool_unref(rindex->strpool, mcn->name);
    mdb_metric_id_cset_destroy(&mcn->ids);
}

/* Add the ID to a set of the index, and count it if it was not there. */
static int rindex_set_insert(mdb_rindex_t *rindex, mdb_metric_id_cset_t *set, mdb_metric_id_t id)
{
    uint32_t num = set->num;

    int status = mdb_metric_id_cset_insert(set, id);
    if (status != 0)
        return status;

    rindex->stats.ids += set->num - num;

    return 0;
}

int mdb_rindex_insert_refs(mdb_rindex_t *rindex, mdb_metric_id_t id, mdb_strpool_ref_t *metric,
                           const mdb_strpool_pair_t *labels, size_t labels_num)
{
    if ((rindex == NULL) || (metric == NULL))
        return -1;

    /* The pointers to the nodes are valid until the next insert in their
     * table: the one of the metric during all the insert, the one of a
     * label until the next label. */
    mdb_rindex_name_t *mcn = rindex_name_getsert(rindex, metric);
    if (mcn == NULL)
        return -1;

    if (rindex_set_insert(rindex, &mcn->ids, id) != 0)
        return -1;

    for (size_t n = 0; n < labels_num; n++) {
        if ((labels == NULL) || (labels[n].name == NULL) || (labels[n].value == NULL))
            return -1;

        mdb_rindex_label_t *mcl = rindex_label_getsert(rindex, &mcn->labels, labels[n].name);
        if (mcl == NULL)
            return -1;

        if (rindex_set_insert(rindex, &mcl->ids, id) != 0)
            return -1;

        mdb_rindex_label_value_t *mclv = rindex_label_value_getsert(rindex, &mcl->values,
                                                                    labels[n].value);
        if (mclv == NULL)
            return -1;

        if (rindex_set_insert(rindex, &mclv->ids, id) != 0)
            return -1;
    }

    return 0;
}

int mdb_rindex_insert_state(mdb_rindex_t *rindex, mdb_metric_id_t id, mdb_strpool_ref_t *metric,
                            mdb_strpool_ref_t *state)
{
    if ((rindex == NULL) || (metric == NULL) || (state == NULL))
        return -1;

    /* the series is in the index: its metric is */
    mdb_rindex_name_t *mcn = mdb_htable_find(&rindex->name_table, metric);
    if (mcn == NULL)
        return -1;

    mdb_rindex_label_t *mcl = rindex_label_getsert(rindex, &mcn->labels, metric);
    if (mcl == NULL)
        return -1;

    if (rindex_set_insert(rindex, &mcl->ids, id) != 0)
        return -1;

    mdb_rindex_label_value_t *mclv = rindex_label_value_getsert(rindex, &mcl->values, state);
    if (mclv == NULL)
        return -1;

    return rindex_set_insert(rindex, &mclv->ids, id) != 0 ? -1 : 0;
}

int mdb_rindex_insert(mdb_rindex_t *rindex, mdb_metric_id_t id, const char *metric,
                      const label_set_t *label)
{
    if ((rindex == NULL) || (metric == NULL))
        return -1;

    size_t num = (label != NULL) ? label->num : 0;

    mdb_strpool_pair_t stack[RINDEX_INSERT_LABELS];
    mdb_strpool_pair_t *pairs = stack;
    if (num > RINDEX_INSERT_LABELS) {
        pairs = malloc(num * sizeof(*pairs));
        if (pairs == NULL)
            return -1;
    }

    /* with a string that the pool cannot have the insert fails */
    mdb_strpool_ref_t *name = mdb_strpool_ref(rindex->strpool, metric);
    for (size_t n = 0; n < num; n++) {
        pairs[n].name = mdb_strpool_ref(rindex->strpool, label->ptr[n].name);
        pairs[n].value = mdb_strpool_ref(rindex->strpool, label->ptr[n].value);
    }

    int status = mdb_rindex_insert_refs(rindex, id, name, pairs, num);

    /* the nodes of the index have their references */
    mdb_strpool_unref(rindex->strpool, name);
    for (size_t n = 0; n < num; n++) {
        mdb_strpool_unref(rindex->strpool, pairs[n].name);
        mdb_strpool_unref(rindex->strpool, pairs[n].value);
    }
    if (pairs != stack)
        free(pairs);

    return status;
}

static int rindex_ref_cmp(const void *a, const void *b)
{
    const mdb_strpool_ref_t *ra = *(mdb_strpool_ref_t * const *)a;
    const mdb_strpool_ref_t *rb = *(mdb_strpool_ref_t * const *)b;

    if (ra < rb)
        return -1;
    return ra > rb ? 1 : 0;
}

size_t mdb_rindex_label_names(mdb_rindex_t *rindex)
{
    if ((rindex == NULL) || (rindex->stats.labels == 0))
        return 0;

    /* a name is only once in the pool: the same name is the same reference */
    size_t num = (size_t)rindex->stats.labels;
    mdb_strpool_ref_t **refs = malloc(num * sizeof(*refs));
    if (refs == NULL)
        return 0;

    size_t n = 0;
    uint32_t names = 0;
    mdb_rindex_name_t *mcn = NULL;
    while ((mcn = mdb_htable_next(&rindex->name_table, &names)) != NULL) {
        uint32_t labels = 0;
        mdb_rindex_label_t *mcl = NULL;
        while (((mcl = mdb_htable_next(&mcn->labels, &labels)) != NULL) && (n < num))
            refs[n++] = mcl->lname;
    }

    qsort(refs, n, sizeof(*refs), rindex_ref_cmp);

    size_t unique = 0;
    for (size_t i = 0; i < n; i++) {
        if ((i == 0) || (refs[i] != refs[i - 1]))
            unique++;
    }

    free(refs);

    return unique;
}

int mdb_rindex_init(mdb_rindex_t *rindex, mdb_strpool_t *strpool)
{
    if (rindex == NULL)
        return EINVAL;

    rindex->strpool = strpool;
    rindex->stats = (mdb_rindex_stats_t){0};

    return mdb_htable_init(&rindex->name_table, sizeof(mdb_rindex_name_t));
}

int mdb_rindex_destroy(mdb_rindex_t *rindex)
{
    if (rindex == NULL)
        return EINVAL;

    uint32_t iter = 0;
    mdb_rindex_name_t *mcn = NULL;
    while ((mcn = mdb_htable_next(&rindex->name_table, &iter)) != NULL)
        rindex_name_free(rindex, mcn);

    mdb_htable_destroy(&rindex->name_table);

    return 0;
}

strlist_t *mdb_rindex_get_metrics(mdb_rindex_t *rindex)
{
    if (rindex == NULL)
        return NULL;

    strlist_t *sl = strlist_alloc(mdb_htable_used(&rindex->name_table));
    if (sl == NULL)
        return NULL;

    uint32_t iter = 0;
    mdb_rindex_name_t *mcn = NULL;
    while ((mcn = mdb_htable_next(&rindex->name_table, &iter)) != NULL)
        strlist_append(sl, mcn->name->str);

    return sl;
}

strlist_t *mdb_rindex_get_metric_labels(mdb_rindex_t *rindex, const char *metric)
{
    if ((rindex == NULL) || (metric == NULL))
        return NULL;

    mdb_rindex_name_t *mcn = rindex_name_get(rindex, metric);
    if (mcn == NULL)
        return NULL;

    strlist_t *sl = strlist_alloc(mdb_htable_used(&mcn->labels));
    if (sl == NULL)
        return NULL;

    uint32_t iter = 0;
    mdb_rindex_label_t *mcl = NULL;
    while ((mcl = mdb_htable_next(&mcn->labels, &iter)) != NULL)
        strlist_append(sl, mcl->lname->str);

    return sl;
}

strlist_t *mdb_rindex_get_metric_label_value(mdb_rindex_t *rindex, const char *metric,
                                             const char *label)
{
    if ((rindex == NULL) || (metric == NULL) || (label == NULL))
        return NULL;

    mdb_rindex_name_t *mcn = rindex_name_get(rindex, metric);
    if (mcn == NULL)
        return NULL;

    mdb_rindex_label_t *mcl = rindex_label_get(rindex, &mcn->labels, label);
    if (mcl == NULL)
        return NULL;

    strlist_t *sl = strlist_alloc(mdb_htable_used(&mcl->values));
    if (sl == NULL)
        return NULL;

    uint32_t iter = 0;
    mdb_rindex_label_value_t *mclv = NULL;
    while ((mclv = mdb_htable_next(&mcl->values, &iter)) != NULL)
        strlist_append(sl, mclv->lvalue->str);

    return sl;
}

int mdb_rindex_metric_ids(mdb_rindex_t *rindex, const char *metric, mdb_metric_id_set_t *ids)
{
    if (ids == NULL)
        return EINVAL;

    mdb_metric_id_set_reset(ids);

    if ((rindex == NULL) || (metric == NULL))
        return 0;

    mdb_rindex_name_t *mcn = rindex_name_get(rindex, metric);

    return mcn != NULL ? mdb_metric_id_cset_decode(ids, &mcn->ids) : 0;
}

/* Restrict the ids with an equal matcher that has a list of values: the ids
 * of the series that have any of them.
 * While all is set the result is all the ids of the metric, that are not
 * in result yet. */
static int rindex_match_label_list(mdb_rindex_t *rindex, mdb_metric_id_set_t *result, bool *all,
                                   mdb_rindex_label_t *mcl, const metric_match_pair_t *pair)
{
    mdb_metric_id_set_t ids = {0};

    for (size_t i = 0; (mcl != NULL) && (i <= pair->list_num); i++) {
        const char *value = (i == 0) ? pair->value.string : pair->list[i - 1].string;
        if (value == NULL)
            continue;

        mdb_rindex_label_value_t *mclv = rindex_label_value_get(rindex, &mcl->values, value);
        if (mclv == NULL)
            continue;

        mdb_metric_id_set_t prev = {0};
        mdb_metric_id_set_swap(&prev, &ids);
        int status = mdb_metric_id_cset_union_set(&ids, &prev, &mclv->ids);
        mdb_metric_id_set_destroy(&prev);
        if (status != 0) {
            mdb_metric_id_set_destroy(&ids);
            return status;
        }
    }

    if (*all) {
        /* the ids of the values of a label are ids of the metric */
        mdb_metric_id_set_swap(result, &ids);
        mdb_metric_id_set_destroy(&ids);
        *all = false;
        return 0;
    }

    mdb_metric_id_set_t prev = {0};
    mdb_metric_id_set_swap(&prev, result);
    int status = mdb_metric_id_set_intersect(result, &prev, &ids);
    mdb_metric_id_set_destroy(&prev);
    mdb_metric_id_set_destroy(&ids);

    return status;
}

/* A matcher of a label that the index can resolve, with what it has for it. */
typedef struct {
    const metric_match_pair_t *pair;
    mdb_rindex_label_t *mcl;
    const mdb_metric_id_cset_t *ids; /* ids of the matcher, NULL with a list of values */
    bool exclude;                    /* the ids are the ones that do not match */
    uint64_t size;                   /* the most ids that the matcher lets pass */
} rindex_matcher_t;

/* Restrict the ids of a metric name with the matchers of the labels that the
 * index can resolve: the equal matchers, with the ids of the label values,
 * and the ones of the existence of a label, with the ids of the label.
 * The rest of matchers are not evaluated here: the result is a superset of the
 * series that match, that must be filtered with the labels of every one, and
 * exact is set to false. */
static int rindex_match_metric_labels(mdb_rindex_t *rindex, mdb_metric_id_set_t *result,
                                      mdb_rindex_name_t *mcn, const metric_match_set_t *match,
                                      bool *exact)
{
    mdb_metric_id_set_reset(result);

    size_t match_num = (match != NULL) ? match->num : 0;
    if (match_num == 0)
        return mdb_metric_id_cset_decode(result, &mcn->ids);

    rindex_matcher_t *matchers = calloc(match_num, sizeof(*matchers));
    if (matchers == NULL)
        return ENOMEM;

    uint32_t metric_size = mdb_metric_id_cset_size(&mcn->ids);

    /* The matchers are sorted by the number of ids that they let pass, to
     * start with the smallest set: the rest only have to look for its ids. */
    size_t num = 0;
    for (size_t i = 0; i < match_num; i++) {
        const metric_match_pair_t *pair = match->ptr[i];
        if (pair == NULL)
            continue;
        if (pair->name == NULL) {
            *exact = false;
            continue;
        }

        rindex_matcher_t matcher = {.pair = pair};
        matcher.mcl = rindex_label_get(rindex, &mcn->labels, pair->name);
        uint32_t label_size = 0;
        if (matcher.mcl != NULL)
            label_size = mdb_metric_id_cset_size(&matcher.mcl->ids);

        if (pair->op == METRIC_MATCH_OP_EQL) {
            /* An empty value is the series without the label, that are not
             * in the sets of its values: the ids are not restricted then,
             * the caller filters them. */
            if (mql_match_value(pair, NULL)) {
                *exact = false;
                continue;
            }

            if (pair->list_num > 0) {
                for (size_t j = 0; (matcher.mcl != NULL) && (j <= pair->list_num); j++) {
                    const char *value = (j == 0) ? pair->value.string : pair->list[j - 1].string;
                    if (value == NULL)
                        continue;
                    mdb_rindex_label_value_t *mclv = rindex_label_value_get(rindex,
                                                                            &matcher.mcl->values,
                                                                            value);
                    if (mclv != NULL)
                        matcher.size += mdb_metric_id_cset_size(&mclv->ids);
                }
            } else {
                mdb_rindex_label_value_t *mclv = NULL;
                if ((matcher.mcl != NULL) && (pair->value.string != NULL))
                    mclv = rindex_label_value_get(rindex, &matcher.mcl->values,
                                                  pair->value.string);
                if (mclv != NULL) {
                    matcher.ids = &mclv->ids;
                    matcher.size = mdb_metric_id_cset_size(&mclv->ids);
                }
            }
        } else if (pair->op == METRIC_MATCH_OP_EXISTS) {
            /* the series with an empty value are in the ids of the label,
             * and they do not match */
            if ((matcher.mcl != NULL) &&
                (rindex_label_value_get(rindex, &matcher.mcl->values, "") != NULL))
                *exact = false;
            /* all the series of the metric have the label: it does not
             * restrict the ids */
            if ((matcher.mcl != NULL) && (label_size == metric_size))
                continue;
            if (matcher.mcl != NULL) {
                matcher.ids = &matcher.mcl->ids;
                matcher.size = label_size;
            }
        } else if (pair->op == METRIC_MATCH_OP_NEXISTS) {
            /* no series of the metric has the label */
            if (matcher.mcl == NULL)
                continue;
            /* A label with an empty value is as a label that does not exist,
             * but its series are in the ids of the label: the caller filters
             * them. */
            if (rindex_label_value_get(rindex, &matcher.mcl->values, "") != NULL) {
                *exact = false;
                continue;
            }
            matcher.ids = &matcher.mcl->ids;
            matcher.exclude = true;
            matcher.size = metric_size - label_size;
        } else {
            *exact = false;
            continue;
        }

        /* no series of the metric can match */
        if (matcher.size == 0) {
            free(matchers);
            return 0;
        }

        size_t pos = num++;
        for (; (pos > 0) && (matchers[pos - 1].size > matcher.size); pos--)
            matchers[pos] = matchers[pos - 1];
        matchers[pos] = matcher;
    }

    /* The result starts as all the ids of the metric. They are not decoded
     * if there is a matcher that restricts them with its ids, that are a
     * subset of them. */
    bool all = true;
    int status = 0;

    for (size_t i = 0; (status == 0) && (i < num); i++) {
        rindex_matcher_t *matcher = &matchers[i];

        if (matcher->ids == NULL) {
            status = rindex_match_label_list(rindex, result, &all, matcher->mcl, matcher->pair);
        } else if (all && !matcher->exclude) {
            status = mdb_metric_id_cset_decode(result, matcher->ids);
            all = false;
        } else {
            if (all) {
                status = mdb_metric_id_cset_decode(result, &mcn->ids);
                all = false;
            }
            if (status == 0) {
                mdb_metric_id_set_t prev = {0};
                mdb_metric_id_set_swap(&prev, result);
                if (matcher->exclude)
                    status = mdb_metric_id_cset_difference_set(result, &prev, matcher->ids);
                else
                    status = mdb_metric_id_cset_intersect_set(result, &prev, matcher->ids);
                mdb_metric_id_set_destroy(&prev);
            }
        }

        if (!all && (mdb_metric_id_size(result) == 0))
            break;
    }

    free(matchers);

    if ((status == 0) && all)
        return mdb_metric_id_cset_decode(result, &mcn->ids);

    return status;
}

static bool rindex_match_name(const metric_match_set_t *match, const char *name)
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

/* Add to the result the ids of a metric name that can match the labels.
 * The ids are appended, not merged, to not copy the result with every metric
 * name: appended is set then, and the result must be sorted at the end of
 * the search. The ids of only one metric name are already sorted. */
static int rindex_search_name(mdb_rindex_t *rindex, mdb_metric_id_set_t *result, bool *appended,
                              mdb_rindex_name_t *mcn, const metric_match_set_t *labels, bool *exact)
{
    if (mdb_metric_id_size(result) == 0)
        return rindex_match_metric_labels(rindex, result, mcn, labels, exact);

    mdb_metric_id_set_t ids = {0};
    int status = rindex_match_metric_labels(rindex, &ids, mcn, labels, exact);
    if ((status == 0) && (ids.num > 0)) {
        if (((uint64_t)result->num + ids.num) > UINT32_MAX)
            status = ENOMEM;
        else if (mdb_metric_id_set_avail(result) < ids.num)
            status = mdb_metric_id_set_resize(result, ids.num);
        if (status == 0) {
            memcpy(result->ptr + result->num, ids.ptr, sizeof(*ids.ptr) * ids.num);
            result->num += ids.num;
            *appended = true;
        }
    }
    mdb_metric_id_set_destroy(&ids);

    return status;
}

/* The ids of several metric names, sorted and once every one: the same name
 * can be twice in a list of names. */
static void rindex_sort_unique(mdb_metric_id_set_t *set)
{
    mdb_metric_id_set_sort(set);

    uint32_t n = 0;
    for (uint32_t i = 0; i < set->num; i++) {
        if ((n == 0) || (set->ptr[i] != set->ptr[n - 1]))
            set->ptr[n++] = set->ptr[i];
    }
    set->num = n;
}

int mdb_rindex_search(mdb_rindex_t *rindex, mdb_metric_id_set_t *result,
                      const metric_match_t *match, bool *exact)
{
    /* the names of the metrics are always resolved: the exact ones are
     * searched, and the other matchers are evaluated with every name */
    bool resolved = true;
    if (exact == NULL)
        exact = &resolved;
    *exact = true;

    if ((result == NULL) || (match == NULL))
        return 0;

    mdb_metric_id_set_reset(result);

    if (rindex == NULL)
        return 0;

    bool appended = false;
    bool has_name = (match->name != NULL) && (match->name->num > 0);
    int status = 0;

    if (has_name && (match->name->num == 1) && (match->name->ptr[0] != NULL) &&
        (match->name->ptr[0]->op == METRIC_MATCH_OP_EQL)) {
        /* The exact names, one or a list of them, are searched in the index. */
        metric_match_pair_t *pair = match->name->ptr[0];
        for (size_t i = 0; (status == 0) && (i <= pair->list_num); i++) {
            const char *name = (i == 0) ? pair->value.string : pair->list[i - 1].string;
            mdb_rindex_name_t *mcn = (name != NULL) ? rindex_name_get(rindex, name) : NULL;
            if (mcn == NULL)
                continue;
            status = rindex_search_name(rindex, result, &appended, mcn, match->labels, exact);
        }
    } else {
        /* There is no exact name: walk all the metric names. */
        uint32_t iter = 0;
        mdb_rindex_name_t *mcn = NULL;
        while ((status == 0) && ((mcn = mdb_htable_next(&rindex->name_table, &iter)) != NULL)) {
            if (has_name && !rindex_match_name(match->name, mcn->name->str))
                continue;
            status = rindex_search_name(rindex, result, &appended, mcn, match->labels, exact);
        }
    }

    if (status != 0) {
        mdb_metric_id_set_reset(result);
        return status;
    }

    if (appended)
        rindex_sort_unique(result);

    return 0;
}

/* A set that has series that are removed: the strings of the name of the
 * metric, of the name of the label and of its value, that are only once in
 * the pool. The one of the metric has no label. */
typedef struct {
    const mdb_strpool_ref_t *name;
    const mdb_strpool_ref_t *lname;
    const mdb_strpool_ref_t *lvalue;
} rindex_node_t;

static int rindex_node_cmp(const void *a, const void *b)
{
    const rindex_node_t *na = a;
    const rindex_node_t *nb = b;

    if (na->name != nb->name)
        return na->name < nb->name ? -1 : 1;
    if (na->lname != nb->lname)
        return na->lname < nb->lname ? -1 : 1;
    if (na->lvalue != nb->lvalue)
        return na->lvalue < nb->lvalue ? -1 : 1;

    return 0;
}

/* Remove the IDs from a set of the index, and count them. The status of
 * the removal is kept in status if it fails: the other sets are done. */
static void rindex_set_remove(mdb_rindex_t *rindex, mdb_metric_id_cset_t *set,
                              const mdb_metric_id_set_t *ids, int *status)
{
    uint32_t removed = 0;

    int ret = mdb_metric_id_cset_remove(set, ids, &removed);
    if (ret != 0)
        *status = ret;

    rindex->stats.ids -= removed;
}

/* Remove a value that has no series. Returns true if it was removed: the
 * other values of the label can be in another slot of their table then. */
static bool rindex_label_value_prune(mdb_rindex_t *rindex, mdb_rindex_label_t *mcl,
                                     mdb_rindex_label_value_t *mclv)
{
    if ((mclv == NULL) || (mclv->ids.num != 0))
        return false;

    /* the table reads the key to remove the entry: it is released after */
    mdb_rindex_label_value_t node = *mclv;
    if (!mdb_htable_remove(&mcl->values, node.lvalue))
        return false;

    rindex->stats.values--;
    rindex->stats.sets--;
    rindex_label_value_free(rindex, &node);

    return true;
}

/* Remove a label that has no series, with the values that it has left.
 * Returns true if it was removed: the other labels of the metric can be in
 * another slot of their table then. */
static bool rindex_label_prune(mdb_rindex_t *rindex, mdb_rindex_name_t *mcn,
                               mdb_rindex_label_t *mcl)
{
    if ((mcl == NULL) || (mcl->ids.num != 0))
        return false;

    mdb_rindex_label_t node = *mcl;
    if (!mdb_htable_remove(&mcn->labels, node.lname))
        return false;

    /* a value of a label without series has none */
    rindex->stats.values -= mdb_htable_used(&node.values);
    rindex->stats.sets -= mdb_htable_used(&node.values);
    rindex->stats.labels--;
    rindex->stats.sets--;
    rindex_label_free(rindex, &node);

    return true;
}

/* Remove a metric that has no series. Returns true if it was removed: the
 * other metrics can be in another slot of their table then. */
static bool rindex_name_prune(mdb_rindex_t *rindex, mdb_rindex_name_t *mcn)
{
    if ((mcn == NULL) || (mcn->ids.num != 0))
        return false;

    mdb_rindex_name_t node = *mcn;
    if (!mdb_htable_remove(&rindex->name_table, node.name))
        return false;

    /* its labels have no series either */
    uint32_t iter = 0;
    mdb_rindex_label_t *mcl = NULL;
    while ((mcl = mdb_htable_next(&node.labels, &iter)) != NULL) {
        rindex->stats.values -= mdb_htable_used(&mcl->values);
        rindex->stats.sets -= mdb_htable_used(&mcl->values);
        rindex->stats.labels--;
        rindex->stats.sets--;
    }

    rindex->stats.metrics--;
    rindex->stats.sets--;
    rindex_name_free(rindex, &node);

    return true;
}

/* All the sets of a label of a metric. */
static void rindex_remove_label(mdb_rindex_t *rindex, mdb_rindex_label_t *mcl,
                                const mdb_metric_id_set_t *ids, int *status)
{
    rindex_set_remove(rindex, &mcl->ids, ids, status);

    /* A value that is removed leaves its slot to another one, that the walk
     * returns after it. A value can be returned twice: it does not have the
     * series the second time. */
    uint32_t iter = 0;
    mdb_rindex_label_value_t *mclv = NULL;
    while ((mclv = mdb_htable_next(&mcl->values, &iter)) != NULL) {
        rindex_set_remove(rindex, &mclv->ids, ids, status);
        if (rindex_label_value_prune(rindex, mcl, mclv))
            iter--;
    }
}

/* All the sets of the index, when the ones that have the series are not
 * known. */
static void rindex_remove_all(mdb_rindex_t *rindex, const mdb_metric_id_set_t *ids, int *status)
{
    uint32_t names = 0;
    mdb_rindex_name_t *mcn = NULL;
    while ((mcn = mdb_htable_next(&rindex->name_table, &names)) != NULL) {
        rindex_set_remove(rindex, &mcn->ids, ids, status);

        uint32_t labels = 0;
        mdb_rindex_label_t *mcl = NULL;
        while ((mcl = mdb_htable_next(&mcn->labels, &labels)) != NULL) {
            rindex_remove_label(rindex, mcl, ids, status);
            if (rindex_label_prune(rindex, mcn, mcl))
                labels--;
        }

        if (rindex_name_prune(rindex, mcn))
            names--;
    }
}

int mdb_rindex_remove(mdb_rindex_t *rindex, mdb_index_t *index, const mdb_metric_id_set_t *ids)
{
    if ((rindex == NULL) || (ids == NULL))
        return EINVAL;

    if (ids->num == 0)
        return 0;

    /* The metrics, and the values of their labels, of the series that are
     * removed: only their sets have them. A series that the index of the
     * series does not have is in sets that are not known: all of them are
     * looked at then. The strings of the series are the keys of the tables
     * only if they are of the same pool. */
    rindex_node_t *nodes = NULL;
    size_t num = 0;
    size_t alloc = 0;
    bool all = (index == NULL) || (index->strpool != rindex->strpool);
    int status = 0;

    for (uint32_t i = 0; !all && (i < ids->num); i++) {
        const mdb_index_metric_t *m = mdb_index_find_id(index, ids->ptr[i]);
        if ((m == NULL) || (m->name == NULL)) {
            all = true;
            break;
        }

        if ((num + m->labels.num + m->states + 1) > alloc) {
            size_t grown = alloc == 0 ? 256 : alloc * 2;
            while (grown < (num + m->labels.num + m->states + 1))
                grown *= 2;
            rindex_node_t *tmp = realloc(nodes, grown * sizeof(*nodes));
            if (tmp == NULL) {
                free(nodes);
                return ENOMEM;
            }
            nodes = tmp;
            alloc = grown;
        }

        /* Only the strings are taken here. Many series have the same ones:
         * every different set is searched once, after they are sorted. */
        nodes[num++] = (rindex_node_t){.name = m->name};
        for (size_t j = 0; j < m->labels.num; j++)
            nodes[num++] = (rindex_node_t){.name = m->name, .lname = m->labels.ptr[j].name,
                                           .lvalue = m->labels.ptr[j].value};

        /* the states of a state set: the values of the label of the metric */
        const mdb_index_state_t *states = mdb_index_metric_states(m);
        for (size_t j = 0; j < m->states; j++)
            nodes[num++] = (rindex_node_t){.name = m->name, .lname = m->name,
                                           .lvalue = states[j].name};
    }

    if (all) {
        free(nodes);
        rindex_remove_all(rindex, ids, &status);
        return status;
    }

    /* The node of a metric is before the ones of its labels, and the ones
     * of a label are together */
    if (num > 1)
        qsort(nodes, num, sizeof(*nodes), rindex_node_cmp);

    /* The node of the metric is valid until the metric is removed, after
     * its last label, and the one of a label until the label is removed,
     * after its last value: their tables do not change before. */
    mdb_rindex_name_t *mcn = NULL;
    mdb_rindex_label_t *mcl = NULL;

    for (size_t i = 0; i < num; i++) {
        const rindex_node_t *node = &nodes[i];
        bool first_name = (i == 0) || (node->name != nodes[i - 1].name);
        bool last_name = ((i + 1) == num) || (nodes[i + 1].name != node->name);

        if (first_name) {
            mcn = mdb_htable_find(&rindex->name_table, node->name);
            mcl = NULL;
            if (mcn != NULL)
                rindex_set_remove(rindex, &mcn->ids, ids, &status);
        }

        if ((mcn != NULL) && (node->lname != NULL)) {
            bool first_label = first_name || (node->lname != nodes[i - 1].lname);
            bool last_label = last_name || (nodes[i + 1].lname != node->lname);

            if (first_label)
                mcl = mdb_htable_find(&mcn->labels, node->lname);

            if ((mcl != NULL) && (first_label || (node->lvalue != nodes[i - 1].lvalue))) {
                mdb_rindex_label_value_t *mclv = mdb_htable_find(&mcl->values, node->lvalue);
                if (mclv != NULL) {
                    rindex_set_remove(rindex, &mclv->ids, ids, &status);
                    rindex_label_value_prune(rindex, mcl, mclv);
                }
            }

            /* the label, after the last one of its values */
            if ((mcl != NULL) && last_label) {
                rindex_set_remove(rindex, &mcl->ids, ids, &status);
                rindex_label_prune(rindex, mcn, mcl);
                mcl = NULL;
            }
        }

        if ((mcn != NULL) && last_name) {
            rindex_name_prune(rindex, mcn);
            mcn = NULL;
        }
    }

    free(nodes);

    return status;
}
