// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/htable.h"
#include "libutils/strlist.h"
#include "libmetric/metric.h"
#include "libmetric/metric_match.h"
#include "libmdb/metric_id.h"
#include "libmdb/index.h"
#include "libmdb/metric_id_cset.h"
#include "libmdb/rindex_global.h"
#include "libmql/util.h"

#define HTABLE_LABEL_SIZE       64
#define HTABLE_LABEL_VALUE_SIZE 4

/* Series whose values are read before they are checked, when the matchers
 * are checked in the candidates. */
#define RINDEX_GLOBAL_CHECK_GROUP 256

/* A regular expression is evaluated in all the values of its label when the
 * candidates are this number of times the values, or more: if not it is
 * evaluated in the candidates. */
#define RINDEX_GLOBAL_WALK_FACTOR 4

static void rindex_global_value_free(void *arg, void *data)
{
    mdb_rindex_global_value_t *value = arg;
    mdb_rindex_global_t *rindex = data;

    if ((value == NULL) || (rindex == NULL))
        return;

    mdb_strpool_unref(rindex->strpool, value->lvalue);
    mdb_metric_id_cset_destroy(&value->ids);
    free(value);
}

static int rindex_global_value_find_cmp(const void *a, const void *b)
{
    const char *str = (const char *)a;
    const mdb_rindex_global_value_t *value = (const mdb_rindex_global_value_t *)b;
    return strcmp(str, value->lvalue->str);
}

static int rindex_global_value_insert_cmp(const void *a, const void *b)
{
    const mdb_rindex_global_value_t *va = (const mdb_rindex_global_value_t *)a;
    const mdb_rindex_global_value_t *vb = (const mdb_rindex_global_value_t *)b;
    return strcmp(va->lvalue->str, vb->lvalue->str);
}

static inline mdb_rindex_global_value_t *rindex_global_value_get(mdb_rindex_global_label_t *label,
                                                                 const char *str)
{
    htable_hash_t hash = htable_hash(str, HTABLE_HASH_INIT);
    return htable_find(&label->values, hash, str, rindex_global_value_find_cmp);
}

static mdb_rindex_global_value_t *rindex_global_value_getsert(mdb_rindex_global_t *rindex,
                                                              mdb_rindex_global_label_t *label,
                                                              const char *str)
{
    htable_hash_t hash = htable_hash(str, HTABLE_HASH_INIT);
    mdb_rindex_global_value_t *value = htable_find(&label->values, hash, str,
                                                   rindex_global_value_find_cmp);
    if (value != NULL)
        return value;

    value = calloc(1, sizeof(*value));
    if (value == NULL)
        return NULL;

    value->lvalue = mdb_strpool_ref(rindex->strpool, str);
    if (value->lvalue == NULL) {
        free(value);
        return NULL;
    }

    if (htable_add(&label->values, hash, value, rindex_global_value_insert_cmp) != 0) {
        mdb_strpool_unref(rindex->strpool, value->lvalue);
        free(value);
        return NULL;
    }

    /* the values of __name__ are the names of the metrics */
    if (label == rindex->name)
        rindex->stats.metrics++;
    else
        rindex->stats.values++;
    rindex->stats.sets++;

    return value;
}

static void rindex_global_label_free(void *arg, void *data)
{
    mdb_rindex_global_label_t *label = arg;
    mdb_rindex_global_t *rindex = data;

    if ((label == NULL) || (rindex == NULL))
        return;

    mdb_strpool_unref(rindex->strpool, label->lname);
    htable_destroy(&label->values, rindex_global_value_free, data);
    mdb_metric_id_cset_destroy(&label->ids);
    free(label);
}

static int rindex_global_label_find_cmp(const void *a, const void *b)
{
    const char *str = (const char *)a;
    const mdb_rindex_global_label_t *label = (const mdb_rindex_global_label_t *)b;
    return strcmp(str, label->lname->str);
}

static int rindex_global_label_insert_cmp(const void *a, const void *b)
{
    const mdb_rindex_global_label_t *la = (const mdb_rindex_global_label_t *)a;
    const mdb_rindex_global_label_t *lb = (const mdb_rindex_global_label_t *)b;
    return strcmp(la->lname->str, lb->lname->str);
}

static inline mdb_rindex_global_label_t *rindex_global_label_get(mdb_rindex_global_t *rindex,
                                                                 const char *name)
{
    htable_hash_t hash = htable_hash(name, HTABLE_HASH_INIT);
    return htable_find(&rindex->label_table, hash, name, rindex_global_label_find_cmp);
}

static mdb_rindex_global_label_t *rindex_global_label_getsert(mdb_rindex_global_t *rindex,
                                                              const char *name)
{
    htable_hash_t hash = htable_hash(name, HTABLE_HASH_INIT);
    mdb_rindex_global_label_t *label = htable_find(&rindex->label_table, hash, name,
                                                   rindex_global_label_find_cmp);
    if (label != NULL)
        return label;

    label = calloc(1, sizeof(*label));
    if (label == NULL)
        return NULL;

    label->lname = mdb_strpool_ref(rindex->strpool, name);
    if (label->lname == NULL) {
        free(label);
        return NULL;
    }

    if (htable_init(&label->values, HTABLE_LABEL_VALUE_SIZE) != 0) {
        mdb_strpool_unref(rindex->strpool, label->lname);
        free(label);
        return NULL;
    }

    if (htable_add(&rindex->label_table, hash, label, rindex_global_label_insert_cmp) != 0) {
        htable_destroy(&label->values, NULL, NULL);
        mdb_strpool_unref(rindex->strpool, label->lname);
        free(label);
        return NULL;
    }

    rindex->stats.labels++;
    rindex->stats.sets++;

    return label;
}

/* Add the ID to a set of the index, and count it if it was not there. */
static int rindex_global_set_insert(mdb_rindex_global_t *rindex, mdb_metric_id_cset_t *set,
                                    mdb_metric_id_t id)
{
    uint32_t num = set->num;

    int status = mdb_metric_id_cset_insert(set, id);
    if (status != 0)
        return status;

    rindex->stats.ids += set->num - num;

    return 0;
}

int mdb_rindex_global_init(mdb_rindex_global_t *rindex, mdb_strpool_t *strpool)
{
    if (rindex == NULL)
        return EINVAL;

    rindex->strpool = strpool;
    rindex->name = NULL;
    rindex->stats = (mdb_rindex_stats_t){0};

    int status = htable_init(&rindex->label_table, HTABLE_LABEL_SIZE);
    if (status != 0)
        return status;

    rindex->name = rindex_global_label_getsert(rindex, RINDEX_GLOBAL_NAME);
    if (rindex->name == NULL) {
        htable_destroy(&rindex->label_table, NULL, NULL);
        return ENOMEM;
    }

    /* it is not a label of the series, and it has no set of its own */
    rindex->stats.labels = 0;
    rindex->stats.sets = 0;

    return 0;
}

int mdb_rindex_global_destroy(mdb_rindex_global_t *rindex)
{
    if (rindex == NULL)
        return EINVAL;

    htable_destroy(&rindex->label_table, rindex_global_label_free, rindex);
    rindex->name = NULL;

    return 0;
}

int mdb_rindex_global_insert(mdb_rindex_global_t *rindex, mdb_metric_id_t id, const char *metric,
                             const label_set_t *label)
{
    if ((rindex == NULL) || (rindex->name == NULL) || (metric == NULL))
        return -1;

    /* The name of the metric is one label more. Its label does not have
     * the set of the series that have it: they are all of them. */
    mdb_rindex_global_value_t *name = rindex_global_value_getsert(rindex, rindex->name, metric);
    if (name == NULL)
        return -1;

    if (rindex_global_set_insert(rindex, &name->ids, id) != 0)
        return -1;

    for (size_t n = 0; (label != NULL) && (n < label->num); n++) {
        label_pair_t *pair = &label->ptr[n];

        if (strcmp(pair->name, RINDEX_GLOBAL_NAME) == 0)
            continue;

        mdb_rindex_global_label_t *rlabel = rindex_global_label_getsert(rindex, pair->name);
        if (rlabel == NULL)
            return -1;

        if (rindex_global_set_insert(rindex, &rlabel->ids, id) != 0)
            return -1;

        mdb_rindex_global_value_t *rvalue = rindex_global_value_getsert(rindex, rlabel,
                                                                        pair->value);
        if (rvalue == NULL)
            return -1;

        if (rindex_global_set_insert(rindex, &rvalue->ids, id) != 0)
            return -1;
    }

    return 0;
}

int mdb_rindex_global_insert_state(mdb_rindex_global_t *rindex, mdb_metric_id_t id,
                                   const char *metric, const char *state)
{
    if ((rindex == NULL) || (rindex->name == NULL) || (metric == NULL) || (state == NULL))
        return -1;

    /* a metric with the name of the label of the names has no label for
     * its states in the index */
    if (strcmp(metric, RINDEX_GLOBAL_NAME) == 0)
        return 0;

    mdb_rindex_global_label_t *rlabel = rindex_global_label_getsert(rindex, metric);
    if (rlabel == NULL)
        return -1;
    rlabel->states = true;

    if (rindex_global_set_insert(rindex, &rlabel->ids, id) != 0)
        return -1;

    mdb_rindex_global_value_t *rvalue = rindex_global_value_getsert(rindex, rlabel, state);
    if (rvalue == NULL)
        return -1;

    return rindex_global_set_insert(rindex, &rvalue->ids, id) != 0 ? -1 : 0;
}

strlist_t *mdb_rindex_global_get_metrics(mdb_rindex_global_t *rindex)
{
    if ((rindex == NULL) || (rindex->name == NULL))
        return NULL;

    htable_t *names = &rindex->name->values;

    strlist_t *sl = strlist_alloc(names->used);
    if (sl == NULL)
        return NULL;

    for (size_t i = 0; i < names->size; i++) {
        mdb_rindex_global_value_t *name = names->tbl[i].data;
        if (name != NULL)
            strlist_append(sl, name->lvalue->str);
    }

    return sl;
}

static int rindex_global_ref_cmp(const void *a, const void *b)
{
    const mdb_strpool_ref_t *ra = *(mdb_strpool_ref_t * const *)a;
    const mdb_strpool_ref_t *rb = *(mdb_strpool_ref_t * const *)b;

    if (ra < rb)
        return -1;
    return ra > rb ? 1 : 0;
}

static int rindex_global_ref_str_cmp(const void *a, const void *b)
{
    const mdb_strpool_ref_t *ra = *(mdb_strpool_ref_t * const *)a;
    const mdb_strpool_ref_t *rb = *(mdb_strpool_ref_t * const *)b;

    return strcmp(ra->str, rb->str);
}

/* The list of the strings, every one once and sorted. A string is only once
 * in the pool: the same one is always the same reference. */
static strlist_t *rindex_global_refs_list(mdb_strpool_ref_t **refs, size_t num)
{
    if (num > 1)
        qsort(refs, num, sizeof(*refs), rindex_global_ref_cmp);

    size_t n = 0;
    for (size_t i = 0; i < num; i++) {
        if ((i == 0) || (refs[i] != refs[n - 1]))
            refs[n++] = refs[i];
    }

    if (n > 1)
        qsort(refs, n, sizeof(*refs), rindex_global_ref_str_cmp);

    strlist_t *sl = strlist_alloc(n);
    if (sl == NULL)
        return NULL;

    for (size_t i = 0; i < n; i++)
        strlist_append(sl, refs[i]->str);

    return sl;
}

strlist_t *mdb_rindex_global_get_metric_labels(mdb_rindex_global_t *rindex, mdb_index_t *index,
                                               const char *metric)
{
    if ((rindex == NULL) || (rindex->name == NULL) || (index == NULL) || (metric == NULL))
        return NULL;

    mdb_rindex_global_value_t *name = rindex_global_value_get(rindex->name, metric);
    if (name == NULL)
        return NULL;

    /* The names of the labels are few: the different ones are kept in an
     * array while the series of the metric are walked. */
    size_t alloc = (size_t)rindex->stats.labels + 1;
    mdb_strpool_ref_t **refs = malloc(alloc * sizeof(*refs));
    if (refs == NULL)
        return NULL;

    mdb_metric_id_set_t ids = {0};
    if (mdb_metric_id_cset_decode(&ids, &name->ids) != 0) {
        mdb_metric_id_set_destroy(&ids);
        free(refs);
        return NULL;
    }

    size_t num = 0;
    for (uint32_t i = 0; i < ids.num; i++) {
        mdb_index_metric_t *m = mdb_index_find_id(index, ids.ptr[i]);
        if (m == NULL)
            continue;

        /* the label of the states of a state set has the name of the metric */
        for (size_t j = 0; j < (m->labels.num + (m->states > 0 ? 1 : 0)); j++) {
            mdb_strpool_ref_t *ref = j < m->labels.num ? m->labels.ptr[j].name : m->name;

            size_t k = 0;
            while ((k < num) && (refs[k] != ref))
                k++;
            if ((k == num) && (num < alloc))
                refs[num++] = ref;
        }
    }

    mdb_metric_id_set_destroy(&ids);

    strlist_t *sl = rindex_global_refs_list(refs, num);

    free(refs);

    return sl;
}

strlist_t *mdb_rindex_global_get_metric_label_value(mdb_rindex_global_t *rindex, mdb_index_t *index,
                                                    const char *metric, const char *label)
{
    if ((rindex == NULL) || (rindex->name == NULL) || (index == NULL) || (metric == NULL) ||
        (label == NULL))
        return NULL;

    mdb_rindex_global_value_t *name = rindex_global_value_get(rindex->name, metric);
    if (name == NULL)
        return NULL;

    /* no series of any metric has the label */
    mdb_rindex_global_label_t *rlabel = rindex_global_label_get(rindex, label);
    if ((rlabel == NULL) || (rlabel == rindex->name))
        return NULL;

    if (name->ids.num == 0)
        return NULL;

    /* One value at most of every series of the metric, or all its states
     * if the label is the one of the states of a state set */
    size_t refs_alloc = (size_t)name->ids.num * (rlabel->states ? INDEX_STATES_MAX : 1);
    mdb_strpool_ref_t **refs = malloc(refs_alloc * sizeof(*refs));
    if (refs == NULL)
        return NULL;

    mdb_metric_id_set_t ids = {0};
    if (mdb_metric_id_cset_decode(&ids, &name->ids) != 0) {
        mdb_metric_id_set_destroy(&ids);
        free(refs);
        return NULL;
    }

    size_t num = 0;
    for (uint32_t i = 0; i < ids.num; i++) {
        mdb_index_metric_t *m = mdb_index_find_id(index, ids.ptr[i]);
        if (m == NULL)
            continue;

        for (size_t j = 0; j < m->labels.num; j++) {
            /* the same name is the same reference */
            if (m->labels.ptr[j].name == rlabel->lname) {
                refs[num++] = m->labels.ptr[j].value;
                break;
            }
        }

        if ((m->states > 0) && (m->name == rlabel->lname)) {
            const mdb_index_state_t *states = mdb_index_metric_states(m);
            for (size_t j = 0; (j < m->states) && (num < refs_alloc); j++)
                refs[num++] = states[j].name;
        }
    }

    mdb_metric_id_set_destroy(&ids);

    strlist_t *sl = num > 0 ? rindex_global_refs_list(refs, num) : NULL;

    free(refs);

    return sl;
}

/* One of the sets that are intersected: a set of the index, that is
 * compressed, or the union of several of them, that is in own. */
typedef struct {
    const mdb_metric_id_cset_t *set; /* NULL if it is own, or if there is none */
    mdb_metric_id_set_t own;
    bool is_own;
} rindex_global_term_t;

static inline uint32_t rindex_global_term_num(const rindex_global_term_t *term)
{
    if (term->is_own)
        return term->own.num;
    return term->set != NULL ? term->set->num : 0;
}

/* The IDs of the term in the result: the ones of own are moved to it, the
 * term is not used after this. */
static int rindex_global_term_copy(mdb_metric_id_set_t *result, rindex_global_term_t *term)
{
    mdb_metric_id_set_reset(result);

    if (term->is_own) {
        mdb_metric_id_set_swap(result, &term->own);
        return 0;
    }

    return term->set != NULL ? mdb_metric_id_cset_decode(result, term->set) : 0;
}

/* The IDs of the result that are in the term, or the ones that are not. */
static int rindex_global_term_apply(mdb_metric_id_set_t *result, const rindex_global_term_t *term,
                                    bool exclude)
{
    mdb_metric_id_set_t prev = {0};
    int status = 0;

    mdb_metric_id_set_swap(&prev, result);

    if (term->is_own) {
        status = exclude ? mdb_metric_id_set_difference(result, &prev, &term->own)
                         : mdb_metric_id_set_intersect(result, &prev, &term->own);
    } else if (term->set != NULL) {
        status = exclude ? mdb_metric_id_cset_difference_set(result, &prev, term->set)
                         : mdb_metric_id_cset_intersect_set(result, &prev, term->set);
    } else if (exclude) {
        mdb_metric_id_set_swap(&prev, result);
    }

    mdb_metric_id_set_destroy(&prev);

    return status;
}

/* The sets of the index that a matcher selects. */
typedef struct {
    size_t num;
    size_t alloc;
    const mdb_metric_id_cset_t **ptr;
} rindex_global_sets_t;

static int rindex_global_sets_add(rindex_global_sets_t *sets, const mdb_metric_id_cset_t *set)
{
    if (set->num == 0)
        return 0;

    if (sets->num == sets->alloc) {
        size_t alloc = sets->alloc == 0 ? 16 : 2 * sets->alloc;
        const mdb_metric_id_cset_t **ptr = realloc(sets->ptr, alloc * sizeof(*ptr));
        if (ptr == NULL)
            return ENOMEM;
        sets->ptr = ptr;
        sets->alloc = alloc;
    }

    sets->ptr[sets->num++] = set;

    return 0;
}

/* The series of any of the sets: the term has none if there are no sets.
 * With only one set it is the one of the index, that is not decoded. */
static int rindex_global_term_union(rindex_global_term_t *term, const rindex_global_sets_t *sets)
{
    term->set = NULL;
    term->is_own = false;

    if (sets->num == 0)
        return 0;

    if (sets->num == 1) {
        term->set = sets->ptr[0];
        return 0;
    }

    uint64_t total = 0;
    for (size_t i = 0; i < sets->num; i++)
        total += sets->ptr[i]->num;
    if (total > UINT32_MAX)
        return ENOMEM;

    mdb_metric_id_set_t *own = &term->own;
    own->num = 0;
    if (own->alloc < total) {
        if (mdb_metric_id_set_resize(own, (uint32_t)total) != 0)
            return ENOMEM;
    }

    /* All their IDs, sorted: a series is only in one of the values of a
     * label, but the same value can be twice in a list of a matcher. */
    for (size_t i = 0; i < sets->num; i++) {
        int status = mdb_metric_id_cset_decode_append(own, sets->ptr[i]);
        if (status != 0)
            return status;
    }

    mdb_metric_id_set_sort(own);

    uint32_t n = 1;
    for (uint32_t i = 1; i < own->num; i++) {
        if (own->ptr[i] != own->ptr[n - 1])
            own->ptr[n++] = own->ptr[i];
    }
    own->num = n;

    term->is_own = true;

    return 0;
}

static bool rindex_global_match_name(const metric_match_set_t *match, const char *name)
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

/* The names of metric are exact: one name or a list of them, that are
 * searched in the index. With other matchers all the names are walked. */
static bool rindex_global_names_exact(const metric_match_set_t *match)
{
    return (match->num == 1) && (match->ptr[0] != NULL) &&
           (match->ptr[0]->op == METRIC_MATCH_OP_EQL);
}

/* The sets of the names of metric that match. */
static int rindex_global_search_names(mdb_rindex_global_t *rindex, rindex_global_sets_t *sets,
                                      const metric_match_set_t *match)
{
    if (rindex_global_names_exact(match)) {
        metric_match_pair_t *pair = match->ptr[0];

        for (size_t i = 0; i <= pair->list_num; i++) {
            const char *str = (i == 0) ? pair->value.string : pair->list[i - 1].string;
            if (str == NULL)
                continue;

            mdb_rindex_global_value_t *name = rindex_global_value_get(rindex->name, str);
            if (name == NULL)
                continue;

            int status = rindex_global_sets_add(sets, &name->ids);
            if (status != 0)
                return status;
        }

        return 0;
    }

    htable_t *names = &rindex->name->values;
    for (size_t i = 0; i < names->size; i++) {
        mdb_rindex_global_value_t *name = names->tbl[i].data;
        if ((name == NULL) || !rindex_global_match_name(match, name->lvalue->str))
            continue;

        int status = rindex_global_sets_add(sets, &name->ids);
        if (status != 0)
            return status;
    }

    return 0;
}

/* The sets of the values of a label that a matcher selects: the values of
 * its list, or the ones that match its regular expression. */
static int rindex_global_search_values(mdb_rindex_global_label_t *label, rindex_global_sets_t *sets,
                                       const metric_match_pair_t *pair)
{
    if (pair->op == METRIC_MATCH_OP_EQL) {
        for (size_t i = 0; i <= pair->list_num; i++) {
            const char *str = (i == 0) ? pair->value.string : pair->list[i - 1].string;
            if (str == NULL)
                continue;

            mdb_rindex_global_value_t *value = rindex_global_value_get(label, str);
            if (value == NULL)
                continue;

            int status = rindex_global_sets_add(sets, &value->ids);
            if (status != 0)
                return status;
        }

        return 0;
    }

    /* the regular expression, once for every value of the label */
    for (size_t i = 0; i < label->values.size; i++) {
        mdb_rindex_global_value_t *value = label->values.tbl[i].data;
        if ((value == NULL) || !mql_match_value(pair, value->lvalue->str))
            continue;

        int status = rindex_global_sets_add(sets, &value->ids);
        if (status != 0)
            return status;
    }

    return 0;
}

/* A matcher that selects several sets of the index: the names of metric,
 * when they are not only one, or the values of a label. */
typedef struct {
    const metric_match_pair_t *pair; /* NULL for the names of metric */
    mdb_rindex_global_label_t *label;
    size_t done; /* its place in the matchers that are resolved */
} rindex_global_many_t;

/* The matchers that the sets of the index resolve: the result has the
 * series of all of them. done has a place for the names of metric, the
 * first one, and one for every matcher of a label: it is set for the ones
 * that are resolved, and the series of the result match them. */
static int rindex_global_resolve(mdb_rindex_global_t *rindex, mdb_metric_id_set_t *result,
                                 const metric_match_t *match, uint8_t *done)
{
    if ((result == NULL) || (match == NULL))
        return 0;

    mdb_metric_id_set_reset(result);

    if ((rindex == NULL) || (rindex->name == NULL))
        return 0;

    bool has_name = (match->name != NULL) && (match->name->num > 0);
    size_t labels = match->labels != NULL ? match->labels->num : 0;

    /* The series that match are in all these sets: one for the name of the
     * metric and one for every matcher of a label that the index resolves. */
    rindex_global_term_t *terms = calloc(1 + labels, sizeof(*terms));
    rindex_global_term_t **order = calloc(1 + labels, sizeof(*order));
    rindex_global_many_t *many = calloc(1 + labels, sizeof(*many));
    if ((terms == NULL) || (order == NULL) || (many == NULL)) {
        free(terms);
        free(order);
        free(many);
        return ENOMEM;
    }

    rindex_global_sets_t sets = {0};
    size_t num = 0;
    size_t num_many = 0;
    bool empty = false; /* a matcher that no series matches */
    int status = 0;

    /* First the matchers that are only one set of the index: an exact name,
     * an exact value of a label, or a label that the series must have. The
     * other ones select several sets, and they are left for later. */
    if (has_name) {
        const metric_match_pair_t *pair = match->name->ptr[0];

        if (rindex_global_names_exact(match->name) && (pair->list_num == 0)) {
            mdb_rindex_global_value_t *name = NULL;
            if (pair->value.string != NULL)
                name = rindex_global_value_get(rindex->name, pair->value.string);
            if ((name == NULL) || (name->ids.num == 0))
                empty = true;
            else
                terms[num++].set = &name->ids;
            done[0] = 1;
        } else {
            many[num_many++] = (rindex_global_many_t){.pair = NULL, .label = rindex->name};
        }
    } else {
        done[0] = 1;
    }

    for (size_t i = 0; !empty && (i < labels); i++) {
        const metric_match_pair_t *pair = match->labels->ptr[i];
        if (pair == NULL) {
            done[1 + i] = 1;
            continue;
        }

        /* The label of the names of the metrics does not have the series
         * with a label of that name: it is checked in the series */
        if ((pair->name == NULL) || (strcmp(pair->name, RINDEX_GLOBAL_NAME) == 0))
            continue;

        /* The rest of matchers are not resolved here. The ones that the
         * series without the label match are of them: those series are not
         * in the sets of the label, so the IDs are not restricted with
         * them. An empty value is the one of the series without the
         * label. */
        if ((pair->op != METRIC_MATCH_OP_EXISTS) && (pair->op != METRIC_MATCH_OP_EQL) &&
            (pair->op != METRIC_MATCH_OP_EQL_REGEX))
            continue;
        if ((pair->op != METRIC_MATCH_OP_EXISTS) && mql_match_value(pair, NULL))
            continue;

        mdb_rindex_global_label_t *label = rindex_global_label_get(rindex, pair->name);
        if ((label == NULL) || (label->ids.num == 0)) {
            empty = true;
            break;
        }

        if (pair->op == METRIC_MATCH_OP_EXISTS) {
            /* the series that have the label, with any value: the ones
             * with an empty value do not match, and they are checked later */
            terms[num++].set = &label->ids;
            mdb_rindex_global_value_t *none = rindex_global_value_get(label, "");
            if ((none == NULL) || (none->ids.num == 0))
                done[1 + i] = 1;
        } else if ((pair->op == METRIC_MATCH_OP_EQL) && (pair->list_num == 0)) {
            mdb_rindex_global_value_t *value = NULL;
            if (pair->value.string != NULL)
                value = rindex_global_value_get(label, pair->value.string);
            if ((value == NULL) || (value->ids.num == 0))
                empty = true;
            else
                terms[num++].set = &value->ids;
            done[1 + i] = 1;
        } else {
            many[num_many++] = (rindex_global_many_t){.pair = pair, .label = label, .done = 1 + i};
        }
    }

    /* The series that can match are, at most, the ones of the smallest set
     * until now. A matcher that selects several sets is resolved with the
     * union of them only if that is less work than to check it in those
     * candidates, that the caller does: when the union has less IDs than
     * them and, to know it, there are less values to look at than them. */
    uint64_t bound = UINT64_MAX;
    for (size_t i = 0; i < num; i++) {
        if (rindex_global_term_num(&terms[i]) < bound)
            bound = rindex_global_term_num(&terms[i]);
    }

    for (size_t i = 0; (status == 0) && !empty && (i < num_many); i++) {
        const metric_match_pair_t *pair = many[i].pair;
        mdb_rindex_global_label_t *label = many[i].label;

        /* An exact list is searched: only a regular expression walks all
         * the values of the label. That is work that is lost if their sets
         * are not used after it: it is only done when the values are much
         * less than the candidates. */
        bool walk = pair == NULL ? !rindex_global_names_exact(match->name)
                                 : (pair->op == METRIC_MATCH_OP_EQL_REGEX);
        if (walk && (((uint64_t)label->values.used * RINDEX_GLOBAL_WALK_FACTOR) > bound))
            continue;

        sets.num = 0;
        if (pair == NULL)
            status = rindex_global_search_names(rindex, &sets, match->name);
        else
            status = rindex_global_search_values(label, &sets, pair);
        if (status != 0)
            break;

        if (sets.num == 0) {
            /* no value matches, and the series without the label do not */
            empty = true;
            break;
        }

        uint64_t total = 0;
        for (size_t j = 0; j < sets.num; j++)
            total += sets.ptr[j]->num;
        if (total > bound)
            continue;

        status = rindex_global_term_union(&terms[num], &sets);
        if (status != 0)
            break;

        if (rindex_global_term_num(&terms[num]) < bound)
            bound = rindex_global_term_num(&terms[num]);
        num++;
        done[many[i].done] = 1;
    }

    if ((status == 0) && !empty) {
        if (num == 0) {
            /* nothing to search in the index: all the series, the ones of
             * all the names of metric */
            sets.num = 0;
            htable_t *names = &rindex->name->values;
            for (size_t i = 0; (status == 0) && (i < names->size); i++) {
                mdb_rindex_global_value_t *name = names->tbl[i].data;
                if (name != NULL)
                    status = rindex_global_sets_add(&sets, &name->ids);
            }
            if (status == 0)
                status = rindex_global_term_union(&terms[0], &sets);
            if (status == 0)
                status = rindex_global_term_copy(result, &terms[0]);
        } else {
            /* The smallest sets first: the result has less IDs every time. */
            for (size_t i = 0; i < num; i++)
                order[i] = &terms[i];
            for (size_t i = 1; i < num; i++) {
                rindex_global_term_t *term = order[i];
                size_t j = i;
                while ((j > 0) && (rindex_global_term_num(order[j - 1]) >
                                   rindex_global_term_num(term))) {
                    order[j] = order[j - 1];
                    j--;
                }
                order[j] = term;
            }

            status = rindex_global_term_copy(result, order[0]);
            for (size_t i = 1; (status == 0) && (i < num) && (result->num > 0); i++)
                status = rindex_global_term_apply(result, order[i], false);
        }
    }

    for (size_t i = 0; i < (1 + labels); i++)
        mdb_metric_id_set_destroy(&terms[i].own);
    free(terms);
    free(order);
    free(many);
    free(sets.ptr);

    return status;
}

/* The results of a matcher for the values that were seen: a value is a
 * string of the pool, that is only once in it, so the same value is the
 * same pointer. The matcher is evaluated once for every different value of
 * the candidates, and not once for every series.
 * The table has room for all the values that there can be, and it does not
 * grow: to allocate it again and again while a query runs costs more than
 * the search. */
typedef struct {
    size_t size; /* a power of two, or 0 */
    unsigned int shift; /* 64 minus the bits of size */
    const void **keys;
    uint8_t *results;
    int8_t none; /* the result without value: -1 if it is not known */
} rindex_global_cache_t;

/* A table for num different values at most: less than half of it is used.
 * Returns 0 or ENOMEM. */
static int rindex_global_cache_init(rindex_global_cache_t *cache, uint64_t num)
{
    cache->none = -1;
    cache->size = 64;
    cache->shift = 64 - 6;
    while ((cache->size / 2) <= num) {
        if (cache->shift <= 32)
            return ENOMEM;
        cache->size *= 2;
        cache->shift--;
    }

    cache->keys = calloc(cache->size, sizeof(*cache->keys));
    cache->results = malloc(cache->size);
    if ((cache->keys == NULL) || (cache->results == NULL)) {
        free(cache->keys);
        free(cache->results);
        cache->keys = NULL;
        cache->results = NULL;
        return ENOMEM;
    }

    return 0;
}

static inline size_t rindex_global_cache_slot(const rindex_global_cache_t *cache, const void *key)
{
    /* The strings are allocated one after another, with the same distance
     * between many of them: the high bits of this product are the ones
     * that spread such keys over all the table. */
    uint64_t hash = ((uint64_t)(uintptr_t)key >> 4) * 0x9e3779b97f4a7c15ULL;
    size_t slot = (size_t)(hash >> cache->shift);

    while ((cache->keys[slot] != NULL) && (cache->keys[slot] != key))
        slot = (slot + 1) & (cache->size - 1);

    return slot;
}

/* What a matcher says of a series whose label has several values, the
 * states of a state set: it is not one of them, one of its states matches,
 * or none does. */
#define RINDEX_GLOBAL_MULTI_NONE 0
#define RINDEX_GLOBAL_MULTI_YES 1
#define RINDEX_GLOBAL_MULTI_NO 2

/* A matcher that is checked in every candidate: the ones of the names of
 * the metrics, all together, or one of a label. */
typedef struct {
    const metric_match_set_t *names; /* NULL if it is of a label */
    const metric_match_pair_t *pair;
    const mdb_strpool_ref_t *lname;      /* the name of its label, NULL if no series has it */
    rindex_global_cache_t cache;
} rindex_global_check_t;

/* The value of the series that the matcher checks: its name, or the value
 * of its label, NULL if the series does not have the label. */
static inline const mdb_strpool_ref_t *rindex_global_check_value(const rindex_global_check_t *check,
                                                                 const mdb_index_metric_t *m)
{
    if (check->names != NULL)
        return m->name;

    if (check->lname != NULL) {
        /* the same name is the same reference */
        for (size_t i = 0; i < m->labels.num; i++) {
            if (m->labels.ptr[i].name == check->lname)
                return m->labels.ptr[i].value;
        }
    }

    return NULL;
}

/* Returns true if the value matches: NULL is the one of a series without
 * the label. */
static bool rindex_global_check_match(rindex_global_check_t *check, const mdb_strpool_ref_t *value)
{
    rindex_global_cache_t *cache = &check->cache;

    if (value == NULL) {
        if (cache->none < 0)
            cache->none = mql_match_value(check->pair, NULL) ? 1 : 0;
        return cache->none > 0;
    }

    size_t slot = rindex_global_cache_slot(cache, value);
    if (cache->keys[slot] == NULL) {
        bool result = check->names != NULL ? rindex_global_match_name(check->names, value->str)
                                           : mql_match_value(check->pair, value->str);
        cache->keys[slot] = value;
        cache->results[slot] = result ? 1 : 0;
    }

    return cache->results[slot] != 0;
}

/* A matcher that the series without the label match: the series of the
 * values that do not match it are removed from the result. Sets resolved
 * if it was done with the sets of the index, and not if to check it in the
 * series of the result is less work. */
static int rindex_global_exclude(mdb_rindex_global_t *rindex, mdb_metric_id_set_t *result,
                                 const metric_match_pair_t *pair, rindex_global_sets_t *sets,
                          bool *resolved)
{
    *resolved = false;

    /* the label of the names of the metrics: see rindex_global_resolve */
    if ((pair->name == NULL) || (strcmp(pair->name, RINDEX_GLOBAL_NAME) == 0))
        return 0;

    mdb_rindex_global_label_t *label = rindex_global_label_get(rindex, pair->name);
    if ((label == NULL) || (label->ids.num == 0)) {
        /* no series has the label: all of them match */
        *resolved = true;
        return 0;
    }

    /* the series that do not match: a set of the index, or several */
    rindex_global_term_t term = {0};
    int status = 0;

    bool only_empty = (pair->op == METRIC_MATCH_OP_NEXISTS) ||
                      ((pair->op == METRIC_MATCH_OP_EQL) && (pair->list_num == 0) &&
                       ((pair->value.string == NULL) || (pair->value.string[0] == '\0')));

    /* The label of the states of a state set: a series has several values
     * of it, and it matches if one of them does. The series of a value that
     * does not match can have another one that does: they are not removed
     * with the sets, they are checked. */
    if (label->states && !only_empty)
        return 0;

    if ((pair->op == METRIC_MATCH_OP_NEQ) && (pair->list_num == 0)) {
        /* only one value does not match */
        mdb_rindex_global_value_t *value = pair->value.string != NULL
                                    ? rindex_global_value_get(label, pair->value.string) : NULL;
        if (value == NULL) {
            *resolved = true;
            return 0;
        }
        term.set = &value->ids;
    } else if (only_empty) {
        /* all the series with the label, if none has it with an empty value */
        mdb_rindex_global_value_t *none = rindex_global_value_get(label, "");
        if ((none != NULL) && (none->ids.num > 0))
            return 0;
        term.set = &label->ids;
    } else {
        /* The values that do not match: they are looked at, and their sets
         * are joined, only when it is less work than the series */
        if (((uint64_t)label->values.used * RINDEX_GLOBAL_WALK_FACTOR) > result->num)
            return 0;

        sets->num = 0;
        uint64_t total = 0;
        for (size_t i = 0; (status == 0) && (i < label->values.size); i++) {
            mdb_rindex_global_value_t *value = label->values.tbl[i].data;
            if ((value == NULL) || mql_match_value(pair, value->lvalue->str))
                continue;
            total += value->ids.num;
            if (total > result->num)
                return 0;
            status = rindex_global_sets_add(sets, &value->ids);
        }
        if (status != 0)
            return status;

        if (sets->num == 0) {
            *resolved = true;
            return 0;
        }

        status = rindex_global_term_union(&term, sets);
        if (status != 0) {
            mdb_metric_id_set_destroy(&term.own);
            return status;
        }
    }

    status = rindex_global_term_apply(result, &term, true);
    mdb_metric_id_set_destroy(&term.own);

    if (status == 0)
        *resolved = true;

    return status;
}

int mdb_rindex_global_search(mdb_rindex_global_t *rindex, mdb_index_t *index,
                             mdb_metric_id_set_t *result, const metric_match_t *match)
{
    if ((result == NULL) || (match == NULL))
        return 0;

    mdb_metric_id_set_reset(result);

    if ((rindex == NULL) || (rindex->name == NULL) || (index == NULL))
        return 0;

    size_t labels = match->labels != NULL ? match->labels->num : 0;

    uint8_t *done = calloc(1 + labels, sizeof(*done));
    rindex_global_check_t *checks = calloc(1 + labels, sizeof(*checks));
    if ((done == NULL) || (checks == NULL)) {
        free(done);
        free(checks);
        return ENOMEM;
    }

    /* The matchers that are sets of series, the smallest ones first */
    int status = rindex_global_resolve(rindex, result, match, done);

    /* The ones that the series without the label match */
    rindex_global_sets_t sets = {0};
    for (size_t i = 0; (status == 0) && (result->num > 0) && (i < labels); i++) {
        const metric_match_pair_t *pair = match->labels->ptr[i];
        if ((done[1 + i] != 0) || (pair == NULL) || !mql_match_value(pair, NULL))
            continue;

        bool resolved = false;
        status = rindex_global_exclude(rindex, result, pair, &sets, &resolved);
        if (resolved)
            done[1 + i] = 1;
    }
    free(sets.ptr);

    /* The rest are checked in the series that are left: every matcher is
     * evaluated once for every different value that they have */
    size_t num = 0;
    if ((status == 0) && (result->num > 0)) {
        if (done[0] == 0) {
            /* the names of the series are names of the index */
            checks[num] = (rindex_global_check_t){.names = match->name};
            status = rindex_global_cache_init(&checks[num++].cache,
                                       MIN((uint64_t)result->num, rindex->name->values.used));
        }
        for (size_t i = 0; (status == 0) && (i < labels); i++) {
            const metric_match_pair_t *pair = match->labels->ptr[i];
            if ((done[1 + i] != 0) || (pair == NULL))
                continue;

            /* the name of the label in the series, if any of them has it */
            mdb_rindex_global_label_t *label = NULL;
            if (pair->name != NULL)
                label = rindex_global_label_get(rindex, pair->name);
            checks[num] = (rindex_global_check_t){.pair = pair};
            if (label != NULL)
                checks[num].lname = label->lname;

            /* The values of the series are values of the label in the
             * index. The ones of a label with the name of the label of the
             * names are not in it: every series can have its own. */
            uint64_t values = 0;
            if (label == rindex->name)
                values = result->num;
            else if ((label != NULL) && label->states)
                /* a state set has all its states checked */
                values = MIN((uint64_t)result->num * INDEX_STATES_MAX, label->values.used);
            else if (label != NULL)
                values = MIN((uint64_t)result->num, label->values.used);
            status = rindex_global_cache_init(&checks[num++].cache, values);
        }
    }

    const mdb_strpool_ref_t **values = NULL;
    /* what a matcher says of a state set whose states it checks: if one of
     * them matches, or none */
    uint8_t *multi = NULL;
    if ((status == 0) && (num > 0)) {
        values = malloc(num * RINDEX_GLOBAL_CHECK_GROUP * sizeof(*values));
        multi = malloc(num * RINDEX_GLOBAL_CHECK_GROUP * sizeof(*multi));
        if ((values == NULL) || (multi == NULL))
            status = ENOMEM;
    }

    if ((status == 0) && (num > 0)) {
        uint32_t kept = 0;

        /* The series are reached in groups, and the values that the
         * matchers check are taken from all the series of a group before
         * any of them is checked. The series of a result are far from one
         * another in the memory, and the processor reads several of them
         * at the same time only if the read of one does not wait for the
         * checks of the one before: four times less time, measured. */
        for (uint32_t pos = 0; pos < result->num; pos += RINDEX_GLOBAL_CHECK_GROUP) {
            uint32_t group = MIN((uint32_t)RINDEX_GLOBAL_CHECK_GROUP, result->num - pos);
            bool found[RINDEX_GLOBAL_CHECK_GROUP];

            for (uint32_t g = 0; g < group; g++) {
                const mdb_index_metric_t *m = mdb_index_find_id(index, result->ptr[pos + g]);
                found[g] = m != NULL;

                for (size_t c = 0; c < num; c++) {
                    const mdb_strpool_ref_t *value = NULL;
                    uint8_t states = RINDEX_GLOBAL_MULTI_NONE;

                    if ((m != NULL) && (m->states > 0) && (checks[c].names == NULL) &&
                        (checks[c].lname == m->name)) {
                        /* The label of the states of a state set: the series
                         * has all of them, and it matches with one */
                        const mdb_index_state_t *names = mdb_index_metric_states(m);
                        states = RINDEX_GLOBAL_MULTI_NO;
                        for (size_t s = 0; s < m->states; s++) {
                            if (rindex_global_check_match(&checks[c], names[s].name)) {
                                states = RINDEX_GLOBAL_MULTI_YES;
                                break;
                            }
                        }
                    } else if (m != NULL) {
                        value = rindex_global_check_value(&checks[c], m);
                    }

                    values[c * RINDEX_GLOBAL_CHECK_GROUP + g] = value;
                    multi[c * RINDEX_GLOBAL_CHECK_GROUP + g] = states;
                    /* its string is read when the matcher is evaluated */
                    if (value != NULL)
                        __builtin_prefetch(value);
                }
            }

            /* what is kept is before what is not read yet */
            for (uint32_t g = 0; g < group; g++) {
                bool matches = found[g];

                for (size_t c = 0; matches && (c < num); c++) {
                    uint8_t states = multi[c * RINDEX_GLOBAL_CHECK_GROUP + g];
                    if (states != RINDEX_GLOBAL_MULTI_NONE)
                        matches = states == RINDEX_GLOBAL_MULTI_YES;
                    else
                        matches = rindex_global_check_match(
                                      &checks[c], values[c * RINDEX_GLOBAL_CHECK_GROUP + g]);
                }

                if (matches)
                    result->ptr[kept++] = result->ptr[pos + g];
            }
        }

        result->num = kept;
    }

    free(values);
    free(multi);

    for (size_t c = 0; c < num; c++) {
        free(checks[c].cache.keys);
        free(checks[c].cache.results);
    }
    free(checks);
    free(done);

    if (status != 0)
        mdb_metric_id_set_reset(result);

    return status;
}

int mdb_rindex_global_metric_ids(mdb_rindex_global_t *rindex, const char *metric,
                                 mdb_metric_id_set_t *ids)
{
    if (ids == NULL)
        return EINVAL;

    mdb_metric_id_set_reset(ids);

    if ((rindex == NULL) || (rindex->name == NULL) || (metric == NULL))
        return 0;

    mdb_rindex_global_value_t *name = rindex_global_value_get(rindex->name, metric);

    return name != NULL ? mdb_metric_id_cset_decode(ids, &name->ids) : 0;
}

/* A value of a label that has series that are removed: the strings of the
 * name of the label and of the value, that are only once in the pool. */
typedef struct {
    const mdb_strpool_ref_t *lname;
    const mdb_strpool_ref_t *lvalue;
} rindex_global_node_t;

static int rindex_global_node_cmp(const void *a, const void *b)
{
    const rindex_global_node_t *na = a;
    const rindex_global_node_t *nb = b;

    if (na->lname != nb->lname)
        return na->lname < nb->lname ? -1 : 1;
    if (na->lvalue != nb->lvalue)
        return na->lvalue < nb->lvalue ? -1 : 1;

    return 0;
}

/* Remove the IDs from a set of the index, and count them. The status of
 * the removal is kept in status if it fails: the other sets are done. */
static void rindex_global_set_remove(mdb_rindex_global_t *rindex, mdb_metric_id_cset_t *set,
                                     const mdb_metric_id_set_t *ids, int *status)
{
    uint32_t removed = 0;

    int ret = mdb_metric_id_cset_remove(set, ids, &removed);
    if (ret != 0)
        *status = ret;

    rindex->stats.ids -= removed;
}

/* Remove a value that has no series. Returns true if it was removed. */
static bool rindex_global_value_prune(mdb_rindex_global_t *rindex, mdb_rindex_global_label_t *label,
                                      mdb_rindex_global_value_t *value)
{
    if ((value == NULL) || (value->ids.num != 0))
        return false;

    htable_hash_t hash = htable_hash(value->lvalue->str, HTABLE_HASH_INIT);
    if (htable_remove(&label->values, hash, value->lvalue->str,
                      rindex_global_value_find_cmp) != value)
        return false;

    if (label == rindex->name)
        rindex->stats.metrics--;
    else
        rindex->stats.values--;
    rindex->stats.sets--;
    rindex_global_value_free(value, rindex);

    return true;
}

/* Remove a label that has no values. Returns true if it was removed. */
static bool rindex_global_label_prune(mdb_rindex_global_t *rindex, mdb_rindex_global_label_t *label)
{
    if ((label == rindex->name) || (label->values.used != 0) || (label->ids.num != 0))
        return false;

    htable_hash_t hash = htable_hash(label->lname->str, HTABLE_HASH_INIT);
    if (htable_remove(&rindex->label_table, hash, label->lname->str,
                      rindex_global_label_find_cmp) != label)
        return false;

    rindex->stats.labels--;
    rindex->stats.sets--;
    rindex_global_label_free(label, rindex);

    return true;
}

int mdb_rindex_global_remove(mdb_rindex_global_t *rindex, mdb_index_t *index,
                             const mdb_metric_id_set_t *ids)
{
    if ((rindex == NULL) || (rindex->name == NULL) || (ids == NULL))
        return EINVAL;

    if (ids->num == 0)
        return 0;

    /* The values of the labels of the series that are removed: only their
     * sets have them. A series that the index of the series does not have
     * is in sets that are not known: all of them are looked at then. */
    rindex_global_node_t *nodes = NULL;
    size_t num = 0;
    size_t alloc = 0;
    bool all = index == NULL;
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
            rindex_global_node_t *tmp = realloc(nodes, grown * sizeof(*nodes));
            if (tmp == NULL) {
                free(nodes);
                return ENOMEM;
            }
            nodes = tmp;
            alloc = grown;
        }

        /* Only the strings are taken here. Many series have the same
         * ones: the label and the value of every different pair are
         * searched once, after they are sorted. */
        nodes[num++] = (rindex_global_node_t){.lname = rindex->name->lname, .lvalue = m->name};

        for (size_t j = 0; j < m->labels.num; j++) {
            /* a label with the name of the one of the names is not in the index */
            if (m->labels.ptr[j].name == rindex->name->lname)
                continue;
            nodes[num++] = (rindex_global_node_t){.lname = m->labels.ptr[j].name,
                                           .lvalue = m->labels.ptr[j].value};
        }

        /* the states of a state set: the values of the label of the metric */
        if ((m->states > 0) && (m->name != rindex->name->lname)) {
            const mdb_index_state_t *states = mdb_index_metric_states(m);
            for (size_t j = 0; j < m->states; j++)
                nodes[num++] = (rindex_global_node_t){.lname = m->name,
                                                      .lvalue = states[j].name};
        }
    }

    if (all) {
        /* every set of the index, in one pass over it and over the IDs */
        free(nodes);

        htable_t *table = &rindex->label_table;
        for (size_t i = 0; i < table->size; i++) {
            mdb_rindex_global_label_t *label = table->tbl[i].data;
            if (label == NULL)
                continue;

            rindex_global_set_remove(rindex, &label->ids, ids, &status);

            /* a value that is removed leaves its place to another one */
            for (size_t j = 0; j < label->values.size;) {
                mdb_rindex_global_value_t *value = label->values.tbl[j].data;
                if (value != NULL)
                    rindex_global_set_remove(rindex, &value->ids, ids, &status);
                if (!rindex_global_value_prune(rindex, label, value))
                    j++;
            }
        }

        /* the labels that have no values now */
        for (size_t i = 0; i < table->size;) {
            mdb_rindex_global_label_t *label = table->tbl[i].data;
            if ((label == NULL) || !rindex_global_label_prune(rindex, label))
                i++;
        }

        return status;
    }

    /* Every set once: the one of the label, and the one of the value */
    if (num > 1)
        qsort(nodes, num, sizeof(*nodes), rindex_global_node_cmp);

    mdb_rindex_global_label_t *label = NULL;

    for (size_t i = 0; i < num; i++) {
        bool first = (i == 0) || (nodes[i].lname != nodes[i - 1].lname);
        bool last = ((i + 1) == num) || (nodes[i + 1].lname != nodes[i].lname);

        if (first)
            label = rindex_global_label_get(rindex, nodes[i].lname->str);
        if (label == NULL)
            continue;

        if (first || (nodes[i].lvalue != nodes[i - 1].lvalue)) {
            mdb_rindex_global_value_t *value = rindex_global_value_get(label, nodes[i].lvalue->str);
            if (value != NULL) {
                rindex_global_set_remove(rindex, &value->ids, ids, &status);
                rindex_global_value_prune(rindex, label, value);
            }
        }

        /* the label, after the last one of its values: it is removed if it
         * has none */
        if (last && (label != rindex->name)) {
            rindex_global_set_remove(rindex, &label->ids, ids, &status);
            rindex_global_label_prune(rindex, label);
            label = NULL;
        }
    }

    free(nodes);

    return status;
}
