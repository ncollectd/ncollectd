// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <math.h>
#include <errno.h>

#include "libutils/common.h"
#include "libmql/mql.h"
#include "libmql/node.h"
#include "libmql/value.h"
#include "libmql/util.h"

/* The evaluation works with vectors: every time series of a value has one
 * value per step of the query (ctx->rows) and a bitmap with the steps where
 * the series has a sample. A series without any sample does not exist. */

static inline bool mql_binary_is_comparison(mql_binary_op_e op)
{
    switch (op) {
    case MQL_BINARY_OP_EQLC:
    case MQL_BINARY_OP_NEQ:
    case MQL_BINARY_OP_GTR:
    case MQL_BINARY_OP_GTE:
    case MQL_BINARY_OP_LSS:
    case MQL_BINARY_OP_LTE:
        return true;
    default:
        break;
    }
    return false;
}

static inline bool mql_binary_is_set(mql_binary_op_e op)
{
    return (op == MQL_BINARY_OP_AND) || (op == MQL_BINARY_OP_OR) || (op == MQL_BINARY_OP_UNLESS);
}

/* Result of an operation between two samples, returns false if there is no
 * result: a comparison used as a filter that is not true.
 * sample is the value returned by a comparison used as a filter. */
static inline bool mql_binary_value(mql_binary_op_e op, bool comparison, bool bool_mod,
                                    double lhs, double rhs, double sample, double *result)
{
    *result = mql_binary_arithmetic(op, lhs, rhs);

    if (comparison && !bool_mod) {
        if (*result == 0.0)
            return false;
        *result = sample;
    }

    return true;
}

/* Name of the result of an operation between a series of the left operand
 * and a series of the right one. The labels of the result are chosen by the
 * matching, the name does not depend on it:
 *
 * - a filter (a comparison without bool) and the functions that limit their
 *   first argument (clamp_min, clamp_max) return samples of the left operand,
 *   with its name.
 * - a comparison with bool returns 0 or 1, that is not a sample of a metric:
 *   it has no name.
 * - the result of the other operations is a new value: it keeps the name
 *   when only one of the series has it (a metric and a number, or the result
 *   of an aggregation), an operation between two metrics is not any of them
 *   and has no name. The order of the operands does not change it. */
static char *mql_binary_name(mql_binary_op_e op, bool bool_mod,
                             const mql_timeseries_t *lserie, const mql_timeseries_t *rserie)
{
    if (mql_binary_is_comparison(op))
        return bool_mod ? NULL : lserie->name;

    if ((op == MQL_BINARY_OP_MIN) || (op == MQL_BINARY_OP_MAX))
        return lserie->name;

    if ((lserie->name != NULL) && (rserie->name != NULL))
        return NULL;

    return lserie->name != NULL ? lserie->name : rserie->name;
}

/* Operation between a vector and a vector that is only a series without
 * labels (a number, a time, the result of an aggregation without labels ...):
 * the series without labels is applied to all the series of the vector, in
 * the steps where it has a value. The result reuses the vector, with its
 * labels and the name of mql_binary_name.
 * The series without labels is the left operand if swapped is true.
 * A comparison used as filter returns the samples of the left operand. */
static mql_value_t *mql_eval_binary_vector_single(mql_eval_ctx_t *ctx, const mql_node_t *node,
                                                  mql_value_t *vector, mql_value_t *single,
                                                  bool swapped)
{
    mql_binary_op_e op = node->binary.op;
    mql_node_group_mod_t *mod = node->binary.mod;

    bool comparison = mql_binary_is_comparison(op);
    bool bool_mod = (mod != NULL) && mod->bool_mod;

    mql_timeseries_set_t *series = &vector->series;
    const mql_timeseries_t *sserie = single->series.ptr[0];

    for (size_t i = 0; i < series->num; i++) {
        mql_timeseries_t *serie = series->ptr[i];

        char *name = swapped ? mql_binary_name(op, bool_mod, sserie, serie)
                             : mql_binary_name(op, bool_mod, serie, sserie);
        if (name != serie->name) {
            char *dup = name != NULL ? strdup(name) : NULL;
            if ((name != NULL) && (dup == NULL)) {
                mql_eval_error(ctx, "out of memory");
                mql_value_free(vector);
                mql_value_free(single);
                return NULL;
            }
            free(serie->name);
            serie->name = dup;
        }

        for (size_t j = 0; j < serie->num; j++) {
            if (!mql_timeseries_has(serie, j))
                continue;

            double sample = serie->value[j];
            double number = NAN;
            double result = NAN;
            bool has = mql_value_param_at(single, j, &number);
            if (has) {
                if (swapped)
                    has = mql_binary_value(op, comparison, bool_mod, number, sample, number,
                                           &result);
                else
                    has = mql_binary_value(op, comparison, bool_mod, sample, number, sample,
                                           &result);
            }

            if (has)
                serie->value[j] = result;
            else
                mql_timeseries_unset(serie, j);
        }
    }

    mql_timeseries_set_compact(series);

    mql_value_free(single);

    return vector;
}

/* Operators and, or and unless.
 * The series are matched by their signature, for every step:
 *   and:    samples of the left side with samples in the right side.
 *   unless: samples of the left side without samples in the right side.
 *   or:     samples of the left side and the samples of the right side
 *           without samples in the left side. */
static mql_value_t *mql_eval_binary_set(mql_eval_ctx_t *ctx, const mql_node_t *node,
                                        mql_value_t *val1, mql_value_t *val2)
{
    mql_binary_op_e op = node->binary.op;
    mql_node_group_mod_t *mod = node->binary.mod;
    size_t rows = ctx->rows;

    mql_signature_e mode = MQL_SIGNATURE_ALL;
    mql_labels_t *labels = NULL;
    if ((mod != NULL) && (mod->inclexcl_op != MQL_INCLEXCL_NONE)) {
        mode = mod->inclexcl_op == MQL_INCLEXCL_ON ? MQL_SIGNATURE_ON : MQL_SIGNATURE_IGNORING;
        labels = mod->inclexcl_labels;
    }

    /* The series of mask filter the series of base */
    mql_timeseries_set_t *base = op == MQL_BINARY_OP_OR ? &val2->series : &val1->series;
    mql_timeseries_set_t *mask = op == MQL_BINARY_OP_OR ? &val1->series : &val2->series;

    mql_strmap_t map = {0};
    size_t *mask_group = NULL;
    size_t *base_group = NULL;
    bool *present = NULL;
    size_t present_charged = 0;
    bool ok = false;

    mask_group = mql_timeseries_set_groups(mask, &map, mode, labels);
    if (mask_group == NULL)
        goto done;

    size_t ngroups = map.used;

    present = mql_budget_calloc(ctx->budget, (ngroups > 0 ? ngroups : 1) * (rows > 0 ? rows : 1),
                                sizeof(*present), &present_charged);
    if (present == NULL)
        goto done;

    for (size_t i = 0; i < mask->num; i++) {
        mql_timeseries_t *serie = mask->ptr[i];
        bool *gpresent = present + mask_group[i] * rows;
        for (size_t j = 0; (j < serie->num) && (j < rows); j++) {
            if (mql_timeseries_has(serie, j))
                gpresent[j] = true;
        }
    }

    base_group = mql_timeseries_set_groups(base, &map, mode, labels);
    if (base_group == NULL)
        goto done;

    for (size_t i = 0; i < base->num; i++) {
        mql_timeseries_t *serie = base->ptr[i];
        /* Groups that are only in the base don't have any sample in the mask */
        bool *gpresent = base_group[i] < ngroups ? present + base_group[i] * rows : NULL;
        for (size_t j = 0; (j < serie->num) && (j < rows); j++) {
            bool in_mask = (gpresent != NULL) && gpresent[j];
            if (op == MQL_BINARY_OP_AND) {
                if (!in_mask)
                    mql_timeseries_unset(serie, j);
            } else {
                if (in_mask)
                    mql_timeseries_unset(serie, j);
            }
        }
    }

    mql_timeseries_set_compact(base);

    if (op == MQL_BINARY_OP_OR) {
        /* Move the series left in the right side to the end of the left side */
        ok = true;
        for (size_t i = 0; i < base->num; i++) {
            if (mql_timeseries_set_append(mask, base->ptr[i]) != 0) {
                ok = false;
                break;
            }
            base->ptr[i] = NULL;
        }
        /* a series of the right can be the rest of a series of the left */
        if (ok && (mql_timeseries_set_merge(mask, NULL) != 0))
            ok = false;
    } else {
        ok = true;
    }

done:
    mql_strmap_destroy(&map);
    free(mask_group);
    free(base_group);
    mql_budget_free(ctx->budget, present, present_charged);

    if (!ok) {
        mql_eval_error(ctx, "out of memory");
        mql_value_free(val1);
        mql_value_free(val2);
        return NULL;
    }

    mql_value_free(val2);

    return val1;
}

/* One side of a vector matching: the series are grouped by signature. */
typedef struct {
    mql_timeseries_set_t *set;
    size_t *group;   /* group of every series */
    size_t *head;    /* first series of every group, SIZE_MAX if the group is empty */
    size_t *next;    /* next series in the same group, SIZE_MAX at the end */
} mql_match_side_t;

static void mql_match_side_destroy(mql_match_side_t *side)
{
    free(side->group);
    free(side->head);
    free(side->next);
}

static int mql_match_side_link(mql_match_side_t *side, size_t ngroups)
{
    mql_timeseries_set_t *set = side->set;

    side->head = malloc((ngroups > 0 ? ngroups : 1) * sizeof(*side->head));
    side->next = malloc((set->num > 0 ? set->num : 1) * sizeof(*side->next));
    if ((side->head == NULL) || (side->next == NULL))
        return -1;

    for (size_t i = 0; i < ngroups; i++)
        side->head[i] = SIZE_MAX;

    /* Keep the order of the series inside the group */
    for (size_t i = set->num; i > 0; i--) {
        size_t n = i - 1;
        if (set->ptr[n] == NULL) {
            side->next[n] = SIZE_MAX;
            continue;
        }
        side->next[n] = side->head[side->group[n]];
        side->head[side->group[n]] = n;
    }

    return 0;
}

/* Reduce the "one" side of a matching to series with unique signature.
 *
 * Series with the same signature are allowed if they don't have samples for
 * the same step (ie: a label not used in the matching changes its value),
 * in that case the series are merged in the first one.
 * Returns -1 on error and 1 if there are duplicate samples. */
static int mql_match_side_reduce(mql_match_side_t *side, size_t ngroups, size_t rows)
{
    mql_timeseries_set_t *set = side->set;
    int ret = 0;

    size_t *count = calloc(ngroups > 0 ? ngroups : 1, sizeof(*count));
    size_t *first = malloc((ngroups > 0 ? ngroups : 1) * sizeof(*first));
    size_t *next = malloc((set->num > 0 ? set->num : 1) * sizeof(*next));
    bool *used = NULL;

    if ((count == NULL) || (first == NULL) || (next == NULL)) {
        ret = -1;
        goto done;
    }

    /* The series of every group are linked in the order of the vector */
    bool duplicates = false;
    for (size_t i = set->num; i > 0; i--) {
        size_t n = i - 1;
        size_t g = side->group[n];
        next[n] = count[g] == 0 ? SIZE_MAX : first[g];
        first[g] = n;
        if (count[g] > 0)
            duplicates = true;
        count[g]++;
    }

    if (!duplicates)
        goto done;

    used = malloc((rows > 0 ? rows : 1) * sizeof(*used));
    if (used == NULL) {
        ret = -1;
        goto done;
    }

    for (size_t g = 0; g < ngroups; g++) {
        if (count[g] < 2)
            continue;

        memset(used, 0, (rows > 0 ? rows : 1) * sizeof(*used));

        mql_timeseries_t *dst = set->ptr[first[g]];

        for (size_t i = first[g]; i != SIZE_MAX; i = next[i]) {
            mql_timeseries_t *serie = set->ptr[i];

            for (size_t j = 0; (j < serie->num) && (j < rows); j++) {
                if (!mql_timeseries_has(serie, j))
                    continue;
                if (used[j]) {
                    ret = 1;
                    goto done;
                }
                used[j] = true;
            }

            if (i == first[g])
                continue;

            /* Merge the series in the first one of the group */
            for (size_t j = 0; (j < serie->num) && (j < dst->num); j++) {
                if (mql_timeseries_has(serie, j))
                    mql_timeseries_set(dst, j, serie->value[j]);
            }
            mql_timeseries_free(serie);
            set->ptr[i] = NULL;
        }
    }

done:
    free(used);
    free(count);
    free(first);
    free(next);

    return ret;
}

/* Series of a vector with the same names of labels. */
typedef struct {
    mql_timeseries_t *rep; /* a series of the class, for the names of its labels */
    size_t num;
    size_t *member;        /* indexes in the vector of the series of the class */
    /* The members by the values of their labels, built when it is needed */
    bool indexed;
    mql_strmap_t map;
    size_t *head;          /* first member of every signature, a position in member */
    size_t *next;          /* next member with the same signature, SIZE_MAX at the end */
} mql_label_class_t;

typedef struct {
    size_t num;
    mql_label_class_t *cls;
} mql_label_classes_t;

static void mql_label_classes_destroy(mql_label_classes_t *classes)
{
    for (size_t i = 0; i < classes->num; i++) {
        mql_label_class_t *cls = &classes->cls[i];
        free(cls->member);
        free(cls->head);
        free(cls->next);
        mql_strmap_destroy(&cls->map);
    }
    sfree(&classes->cls);
    classes->num = 0;
}

static int mql_label_classes_build(mql_label_classes_t *classes, mql_timeseries_set_t *set)
{
    mql_strmap_t map = {0};
    strbuf_t buf = STRBUF_CREATE;
    size_t *cidx = malloc((set->num > 0 ? set->num : 1) * sizeof(*cidx));
    int ret = -1;

    memset(classes, 0, sizeof(*classes));

    if (cidx == NULL)
        goto done;

    for (size_t i = 0; i < set->num; i++) {
        mql_timeseries_t *serie = set->ptr[i];
        cidx[i] = SIZE_MAX;
        if (serie == NULL)
            continue;

        strbuf_reset(&buf);
        int status = strbuf_putchar(&buf, '\x01');
        for (size_t k = 0; k < serie->labels.num; k++) {
            status |= strbuf_putstr(&buf, serie->labels.ptr[k].name);
            status |= strbuf_putchar(&buf, '\x01');
        }
        if (status != 0)
            goto done;

        cidx[i] = mql_strmap_getsert(&map, buf.ptr, strbuf_len(&buf), NULL);
        if (cidx[i] == SIZE_MAX)
            goto done;
    }

    classes->num = map.used;
    classes->cls = calloc(classes->num > 0 ? classes->num : 1, sizeof(*classes->cls));
    if (classes->cls == NULL) {
        classes->num = 0;
        goto done;
    }

    for (size_t i = 0; i < set->num; i++) {
        if (cidx[i] != SIZE_MAX)
            classes->cls[cidx[i]].num++;
    }

    for (size_t c = 0; c < classes->num; c++) {
        mql_label_class_t *cls = &classes->cls[c];
        cls->member = malloc(cls->num * sizeof(*cls->member));
        if (cls->member == NULL)
            goto done;
        cls->num = 0;
    }

    for (size_t i = 0; i < set->num; i++) {
        if (cidx[i] == SIZE_MAX)
            continue;
        mql_label_class_t *cls = &classes->cls[cidx[i]];
        if (cls->num == 0)
            cls->rep = set->ptr[i];
        cls->member[cls->num++] = i;
    }

    ret = 0;

done:
    if (ret != 0)
        mql_label_classes_destroy(classes);
    mql_strmap_destroy(&map);
    strbuf_destroy(&buf);
    free(cidx);

    return ret;
}

static int mql_label_class_index(mql_label_class_t *cls, mql_timeseries_set_t *set)
{
    if (cls->indexed)
        return 0;

    strbuf_t buf = STRBUF_CREATE;

    cls->head = malloc(cls->num * sizeof(*cls->head));
    cls->next = malloc(cls->num * sizeof(*cls->next));
    if ((cls->head == NULL) || (cls->next == NULL)) {
        strbuf_destroy(&buf);
        return -1;
    }

    for (size_t p = 0; p < cls->num; p++)
        cls->head[p] = SIZE_MAX;

    /* Keep the order of the series with the same signature */
    for (size_t p = cls->num; p > 0; p--) {
        size_t n = p - 1;
        if (mql_timeseries_signature(&buf, set->ptr[cls->member[n]],
                                     MQL_SIGNATURE_ALL, NULL) != 0) {
            strbuf_destroy(&buf);
            return -1;
        }
        size_t idx = mql_strmap_getsert(&cls->map, buf.ptr, strbuf_len(&buf), NULL);
        if (idx == SIZE_MAX) {
            strbuf_destroy(&buf);
            return -1;
        }
        cls->next[n] = cls->head[idx];
        cls->head[idx] = n;
    }

    strbuf_destroy(&buf);
    cls->indexed = true;

    return 0;
}

/* The names of the labels of small are names of labels of big */
static bool mql_label_names_contained(const mql_timeseries_t *small, const mql_timeseries_t *big)
{
    if (small->labels.num > big->labels.num)
        return false;

    for (size_t k = 0; k < small->labels.num; k++) {
        if (label_set_read(big->labels, small->labels.ptr[k].name) == NULL)
            return false;
    }

    return true;
}

/* Called for every pair of series that match: lidx and ridx are the series of
 * the left and the right vector, left_big says if the series of the left is
 * the one that contains the other, and equal that both have the same labels
 * (then left_big is true). Returns a value different of 0 to stop. */
typedef int (*mql_contain_cb_t)(size_t lidx, size_t ridx, bool left_big, bool equal, void *arg);

/* Matching of two vectors without the modifiers on and ignoring: two series
 * match if one of them has all the labels of the other one with the same
 * values ("one contains the other"). The name of the metric is not a label
 * here. With the same labels each one contains the other: the callback says it.
 *
 * - two series with the same labels match, like in a matching by all the labels.
 * - a series without labels (a number, the time, the result of an aggregation
 *   without labels ...) is contained in every series: it matches all of them.
 * - a series with less labels (the result of an aggregation on some labels, a
 *   limit for every host ...) matches the series that have its labels.
 *
 * Returns -1 on error, or the value returned by the callback that stopped. */
static int mql_contain_pairs(mql_timeseries_set_t *lset, mql_timeseries_set_t *rset,
                             mql_contain_cb_t callback, void *arg)
{
    mql_label_classes_t lclasses = {0};
    mql_label_classes_t rclasses = {0};
    strbuf_t buf = STRBUF_CREATE;
    char **names = NULL;
    int ret = -1;

    if ((mql_label_classes_build(&lclasses, lset) != 0) ||
        (mql_label_classes_build(&rclasses, rset) != 0))
        goto done;

    for (size_t cl = 0; cl < lclasses.num; cl++) {
        for (size_t cr = 0; cr < rclasses.num; cr++) {
            mql_label_class_t *lcls = &lclasses.cls[cl];
            mql_label_class_t *rcls = &rclasses.cls[cr];

            bool left_big = mql_label_names_contained(rcls->rep, lcls->rep);
            bool right_big = mql_label_names_contained(lcls->rep, rcls->rep);
            if (!left_big && !right_big)
                continue;
            bool equal = left_big && right_big;

            mql_label_class_t *small = left_big ? rcls : lcls;
            mql_label_class_t *big = left_big ? lcls : rcls;
            mql_timeseries_set_t *small_set = left_big ? rset : lset;
            mql_timeseries_set_t *big_set = left_big ? lset : rset;

            if (mql_label_class_index(small, small_set) != 0)
                goto done;

            /* The labels of the small series are the key of the matching */
            size_t nnames = small->rep->labels.num;
            char **tmp = realloc(names, (nnames > 0 ? nnames : 1) * sizeof(*names));
            if (tmp == NULL)
                goto done;
            names = tmp;
            for (size_t k = 0; k < nnames; k++)
                names[k] = small->rep->labels.ptr[k].name;
            mql_labels_t key = { .labels = names, .num = (int)nnames };

            for (size_t b = 0; b < big->num; b++) {
                size_t bidx = big->member[b];

                if (mql_timeseries_signature(&buf, big_set->ptr[bidx], MQL_SIGNATURE_ON,
                                             &key) != 0)
                    goto done;

                ssize_t idx = mql_strmap_get(&small->map, buf.ptr, strbuf_len(&buf));
                if (idx < 0)
                    continue;

                for (size_t p = small->head[idx]; p != SIZE_MAX; p = small->next[p]) {
                    size_t sidx = small->member[p];
                    int status = callback(left_big ? bidx : sidx, left_big ? sidx : bidx,
                                          left_big, equal, arg);
                    if (status != 0) {
                        ret = status;
                        goto done;
                    }
                }
            }
        }
    }

    ret = 0;

done:
    free(names);
    strbuf_destroy(&buf);
    mql_label_classes_destroy(&lclasses);
    mql_label_classes_destroy(&rclasses);

    return ret;
}

typedef struct {
    size_t *lpartner; /* series of the right contained in every series of the left */
    size_t *rpartner; /* series of the left contained in every series of the right */
    bool *lstrict;    /* the series of the left contains a series with less labels */
    bool *rstrict;    /* the series of the right contains a series with less labels */
    bool *lequal;     /* the series of the left has a partner with the same labels */
    bool *requal;     /* the series of the right has a partner with the same labels */
    bool left;        /* side of the series with more than one partner */
    bool both;        /* several series of both sides with the same labels */
} mql_contain_partners_t;

/* A series can contain only one series of the other vector. Two series with
 * the same labels contain each other: several series of one side, any of
 * them, can have the same labels of one series of the other side, they are
 * the ones that contain it.
 *
 * A pair with the same labels is kept only in the partner of one of its
 * series, but both contain the other: a series with a partner of this kind
 * cannot also contain a series with less labels, whatever the order in which
 * the pairs are found. */
static int mql_contain_partner_cb(size_t lidx, size_t ridx, bool left_big, bool equal,
                                  void *arg)
{
    mql_contain_partners_t *partners = arg;

    if (equal) {
        if (partners->lstrict[lidx]) {
            partners->left = true;
            return 1;
        }
        if (partners->rstrict[ridx]) {
            partners->left = false;
            return 1;
        }
        partners->lequal[lidx] = true;
        partners->requal[ridx] = true;

        if (partners->lpartner[lidx] == SIZE_MAX) {
            partners->lpartner[lidx] = ridx;
        } else if (partners->rpartner[ridx] == SIZE_MAX) {
            partners->rpartner[ridx] = lidx;
        } else {
            partners->both = true;
            return 1;
        }
    } else if (left_big) {
        if ((partners->lpartner[lidx] != SIZE_MAX) || partners->lequal[lidx]) {
            partners->left = true;
            return 1;
        }
        partners->lpartner[lidx] = ridx;
        partners->lstrict[lidx] = true;
    } else {
        if ((partners->rpartner[ridx] != SIZE_MAX) || partners->requal[ridx]) {
            partners->left = false;
            return 1;
        }
        partners->rpartner[ridx] = lidx;
        partners->rstrict[ridx] = true;
    }

    return 0;
}

static void mql_contain_partners_destroy(mql_contain_partners_t *partners)
{
    free(partners->lpartner);
    free(partners->rpartner);
    free(partners->lstrict);
    free(partners->rstrict);
    free(partners->lequal);
    free(partners->requal);
}

/* Find the partner of every series. Returns 1 if a series has two partners. */
static int mql_contain_partners(mql_contain_partners_t *partners,
                                mql_timeseries_set_t *lset, mql_timeseries_set_t *rset)
{
    memset(partners, 0, sizeof(*partners));

    partners->lpartner = malloc((lset->num > 0 ? lset->num : 1) * sizeof(*partners->lpartner));
    partners->rpartner = malloc((rset->num > 0 ? rset->num : 1) * sizeof(*partners->rpartner));
    partners->lstrict = calloc(lset->num > 0 ? lset->num : 1, sizeof(*partners->lstrict));
    partners->rstrict = calloc(rset->num > 0 ? rset->num : 1, sizeof(*partners->rstrict));
    partners->lequal = calloc(lset->num > 0 ? lset->num : 1, sizeof(*partners->lequal));
    partners->requal = calloc(rset->num > 0 ? rset->num : 1, sizeof(*partners->requal));
    if ((partners->lpartner == NULL) || (partners->rpartner == NULL) ||
        (partners->lstrict == NULL) || (partners->rstrict == NULL) ||
        (partners->lequal == NULL) || (partners->requal == NULL))
        return -1;

    for (size_t i = 0; i < lset->num; i++)
        partners->lpartner[i] = SIZE_MAX;
    for (size_t i = 0; i < rset->num; i++)
        partners->rpartner[i] = SIZE_MAX;

    return mql_contain_pairs(lset, rset, mql_contain_partner_cb, partners);
}

/* Operation between two vectors without the modifiers on and ignoring: the
 * series are matched when one contains the other (see mql_contain_pairs).
 * The result has the labels of the series that contains the other one, and
 * the name of mql_binary_name: several series can contain the same series,
 * but a series cannot contain more than one. */
static mql_value_t *mql_eval_binary_contain(mql_eval_ctx_t *ctx, const mql_node_t *node,
                                            mql_value_t *val1, mql_value_t *val2)
{
    mql_binary_op_e op = node->binary.op;
    mql_node_group_mod_t *mod = node->binary.mod;
    size_t rows = ctx->rows;
    bool comparison = mql_binary_is_comparison(op);
    bool bool_mod = (mod != NULL) && mod->bool_mod;
    mql_timeseries_set_t *lset = &val1->series;
    mql_timeseries_set_t *rset = &val2->series;
    mql_contain_partners_t partners = {0};
    mql_value_t *rvalue = NULL;

    int status = mql_contain_partners(&partners, lset, rset);
    if ((status > 0) && partners.both) {
        if (node->binary.func != NULL)
            mql_eval_error(ctx, "found several series with the same labels on the arguments "
                                "1 and %d of function '%s': only one of them can have more "
                                "than one", node->binary.func_arg, node->binary.func);
        else
            mql_eval_error(ctx, "found several series with the same labels on both sides of "
                                "the operation '%s': only one of the sides can have more "
                                "than one", mql_binary_op2str(op));
        goto done;
    }
    if (status > 0) {
        /* a function has arguments, not sides: the left one is the first */
        if (node->binary.func != NULL)
            mql_eval_error(ctx, "found duplicate series on the argument %d for a series of "
                                "the argument %d of function '%s': a series cannot contain "
                                "more than one series of the other argument",
                                partners.left ? node->binary.func_arg : 1,
                                partners.left ? 1 : node->binary.func_arg, node->binary.func);
        else
            mql_eval_error(ctx, "found duplicate series on the %s side for a series of the %s "
                                "side of the operation '%s': a series cannot contain more "
                                "than one series of the other side",
                                partners.left ? "right" : "left",
                                partners.left ? "left" : "right", mql_binary_op2str(op));
        goto done;
    }
    if (status < 0) {
        mql_eval_error(ctx, "out of memory");
        goto done;
    }

    rvalue = mql_value_series();
    if (rvalue == NULL) {
        mql_eval_error(ctx, "out of memory");
        goto done;
    }

    for (size_t n = 0; n < lset->num + rset->num; n++) {
        bool left_big = n < lset->num;
        size_t lidx = left_big ? n : partners.rpartner[n - lset->num];
        size_t ridx = left_big ? partners.lpartner[n] : n - lset->num;
        if ((lidx == SIZE_MAX) || (ridx == SIZE_MAX))
            continue;

        mql_timeseries_t *lserie = lset->ptr[lidx];
        mql_timeseries_t *rserie = rset->ptr[ridx];
        mql_timeseries_t *big = left_big ? lserie : rserie;

        mql_timeseries_t *serie = mql_timeseries_set_add(ctx->budget, &rvalue->series,
                                                         mql_binary_name(op, bool_mod, lserie,
                                                                         rserie),
                                                         &big->labels, rows);
        if (serie == NULL) {
            mql_eval_error(ctx, "out of memory");
            mql_value_free(rvalue);
            rvalue = NULL;
            goto done;
        }

        for (size_t j = 0; j < rows; j++) {
            if (!mql_timeseries_has(lserie, j) || !mql_timeseries_has(rserie, j))
                continue;

            double lhs = lserie->value[j];
            double rhs = rserie->value[j];
            double result = NAN;
            /* a filter returns the sample of the left operand */
            if (mql_binary_value(op, comparison, bool_mod, lhs, rhs, lhs, &result))
                mql_timeseries_set(serie, j, result);
        }
    }

    mql_timeseries_set_compact(&rvalue->series);

done:
    mql_contain_partners_destroy(&partners);
    mql_value_free(val1);
    mql_value_free(val2);

    return rvalue;
}

typedef struct {
    mql_timeseries_set_t *lset;
    mql_timeseries_set_t *rset;
    size_t rows;
    bool *lmatched; /* steps where a series of the left has a partner with a sample */
    bool *rmatched; /* steps where a series of the right has a partner with a sample */
} mql_contain_set_t;

static int mql_contain_set_cb(size_t lidx, size_t ridx,
                              __attribute__((unused)) bool left_big,
                              __attribute__((unused)) bool equal, void *arg)
{
    mql_contain_set_t *cset = arg;
    mql_timeseries_t *lserie = cset->lset->ptr[lidx];
    mql_timeseries_t *rserie = cset->rset->ptr[ridx];

    for (size_t j = 0; j < cset->rows; j++) {
        if (mql_timeseries_has(rserie, j))
            cset->lmatched[lidx * cset->rows + j] = true;
        if (mql_timeseries_has(lserie, j))
            cset->rmatched[ridx * cset->rows + j] = true;
    }

    return 0;
}

/* Operators and, or and unless without the modifiers on and ignoring: a
 * series has a partner in a step if a series of the other vector that it
 * contains, or that contains it, has a sample in the step. */
static mql_value_t *mql_eval_binary_set_contain(mql_eval_ctx_t *ctx, const mql_node_t *node,
                                                mql_value_t *val1, mql_value_t *val2)
{
    mql_binary_op_e op = node->binary.op;
    size_t rows = ctx->rows > 0 ? ctx->rows : 1;
    mql_timeseries_set_t *lset = &val1->series;
    mql_timeseries_set_t *rset = &val2->series;
    mql_contain_set_t cset = { .lset = lset, .rset = rset, .rows = rows };
    size_t lcharged = 0;
    size_t rcharged = 0;
    bool ok = false;

    cset.lmatched = mql_budget_calloc(ctx->budget, (lset->num > 0 ? lset->num : 1) * rows,
                                      sizeof(*cset.lmatched), &lcharged);
    cset.rmatched = mql_budget_calloc(ctx->budget, (rset->num > 0 ? rset->num : 1) * rows,
                                      sizeof(*cset.rmatched), &rcharged);
    if ((cset.lmatched == NULL) || (cset.rmatched == NULL))
        goto done;

    if (mql_contain_pairs(lset, rset, mql_contain_set_cb, &cset) != 0)
        goto done;

    if (op == MQL_BINARY_OP_OR) {
        /* the samples of the right without a partner are added to the left */
        for (size_t i = 0; i < rset->num; i++) {
            mql_timeseries_t *serie = rset->ptr[i];
            for (size_t j = 0; (j < serie->num) && (j < rows); j++) {
                if (cset.rmatched[i * rows + j])
                    mql_timeseries_unset(serie, j);
            }
        }

        mql_timeseries_set_compact(rset);

        ok = true;
        for (size_t i = 0; i < rset->num; i++) {
            if (mql_timeseries_set_append(lset, rset->ptr[i]) != 0) {
                ok = false;
                break;
            }
            rset->ptr[i] = NULL;
        }
        /* a series of the right can be the rest of a series of the left */
        if (ok && (mql_timeseries_set_merge(lset, NULL) != 0))
            ok = false;
    } else {
        for (size_t i = 0; i < lset->num; i++) {
            mql_timeseries_t *serie = lset->ptr[i];
            for (size_t j = 0; (j < serie->num) && (j < rows); j++) {
                bool matched = cset.lmatched[i * rows + j];
                if ((op == MQL_BINARY_OP_AND) ? !matched : matched)
                    mql_timeseries_unset(serie, j);
            }
        }

        mql_timeseries_set_compact(lset);
        ok = true;
    }

done:
    mql_budget_free(ctx->budget, cset.lmatched, lcharged);
    mql_budget_free(ctx->budget, cset.rmatched, rcharged);

    if (!ok) {
        mql_eval_error(ctx, "out of memory");
        mql_value_free(val1);
        mql_value_free(val2);
        return NULL;
    }

    mql_value_free(val2);

    return val1;
}

/* Operation between two vectors with the modifiers on or ignoring: the series
 * with the same labels of on, or with the same labels but the ones of
 * ignoring, are matched.
 *
 * Every series of the left is matched with the series of the right with the
 * same labels, that must be only one: several series of the left can have
 * the same one. The result has the labels of the series of the left and the
 * name of mql_binary_name. With group_right the sides are swapped: the right
 * is the side that can have several series and the one that gives the labels. */
static mql_value_t *mql_eval_binary_vector_vector(mql_eval_ctx_t *ctx, const mql_node_t *node,
                                                  mql_value_t *val1, mql_value_t *val2)
{
    mql_binary_op_e op = node->binary.op;
    mql_node_group_mod_t *mod = node->binary.mod;
    size_t rows = ctx->rows;

    bool comparison = mql_binary_is_comparison(op);
    bool bool_mod = false;
    mql_signature_e mode = MQL_SIGNATURE_ALL;
    mql_labels_t *labels = NULL;
    bool right_many = false;

    if (mod != NULL) {
        bool_mod = mod->bool_mod;
        if (mod->inclexcl_op != MQL_INCLEXCL_NONE) {
            mode = mod->inclexcl_op == MQL_INCLEXCL_ON ? MQL_SIGNATURE_ON
                                                       : MQL_SIGNATURE_IGNORING;
            labels = mod->inclexcl_labels;
        }
        right_many = mod->group_op == MQL_GROUP_RIGHT;
    }

    mql_match_side_t lside = { .set = &val1->series };
    mql_match_side_t rside = { .set = &val2->series };
    mql_match_side_t *many = right_many ? &rside : &lside;
    mql_match_side_t *one = right_many ? &lside : &rside;
    mql_strmap_t map = {0};
    bool ok = false;

    mql_value_t *rvalue = mql_value_series();
    if (rvalue == NULL)
        goto oom;

    lside.group = mql_timeseries_set_groups(lside.set, &map, mode, labels);
    rside.group = mql_timeseries_set_groups(rside.set, &map, mode, labels);
    if ((lside.group == NULL) || (rside.group == NULL))
        goto oom;

    size_t ngroups = map.used;

    /* The "one" side must have only one series per group */
    int status = mql_match_side_reduce(one, ngroups, rows);
    if (status > 0) {
        /* A function has no group_right: its first argument is always the
           one that can have several series. */
        if (node->binary.func != NULL)
            mql_eval_error(ctx, "found duplicate series for the match group on the argument "
                                "%d of function '%s': with the modifier every series of the "
                                "argument 1 is matched with only one series of the argument "
                                "%d, the matching labels must be unique on it",
                                node->binary.func_arg, node->binary.func,
                                node->binary.func_arg);
        else
            mql_eval_error(ctx, "found duplicate series for the match group on the %s side "
                                "of the operation '%s': the matching labels must be unique on "
                                "the %s side%s", right_many ? "left" : "right",
                                mql_binary_op2str(op), right_many ? "left" : "right",
                                right_many ? "" : " (or on the left side with group_right)");
        goto error;
    }
    if (status != 0)
        goto oom;

    if ((mql_match_side_link(&lside, ngroups) != 0) || (mql_match_side_link(&rside, ngroups) != 0))
        goto oom;

    for (size_t g = 0; g < ngroups; g++) {
        size_t o = one->head[g];
        if (o == SIZE_MAX)
            continue;

        mql_timeseries_t *oserie = one->set->ptr[o];

        for (size_t m = many->head[g]; m != SIZE_MAX; m = many->next[m]) {
            mql_timeseries_t *mserie = many->set->ptr[m];

            /* the labels of the series of the "many" side */
            const mql_timeseries_t *lserie = right_many ? oserie : mserie;
            const mql_timeseries_t *rserie = right_many ? mserie : oserie;
            mql_timeseries_t *serie = mql_timeseries_set_add(ctx->budget, &rvalue->series,
                                                             mql_binary_name(op, bool_mod,
                                                                             lserie, rserie),
                                                             &mserie->labels, rows);
            if (serie == NULL)
                goto oom;

            for (size_t j = 0; j < rows; j++) {
                if (!mql_timeseries_has(mserie, j) || !mql_timeseries_has(oserie, j))
                    continue;

                double mval = mserie->value[j];
                double oval = oserie->value[j];
                double lhs = right_many ? oval : mval;
                double rhs = right_many ? mval : oval;
                double result = NAN;
                /* a filter returns the sample of the left operand */
                if (mql_binary_value(op, comparison, bool_mod, lhs, rhs, lhs, &result))
                    mql_timeseries_set(serie, j, result);
            }
        }
    }

    mql_timeseries_set_compact(&rvalue->series);
    ok = true;

oom:
    if (!ok)
        mql_eval_error(ctx, "out of memory");
error:
    mql_match_side_destroy(&lside);
    mql_match_side_destroy(&rside);
    mql_strmap_destroy(&map);

    /* The series merged by the reduce are NULL */
    mql_timeseries_set_compact(&val1->series);
    mql_timeseries_set_compact(&val2->series);
    mql_value_free(val1);
    mql_value_free(val2);

    if (!ok) {
        mql_value_free(rvalue);
        return NULL;
    }

    return rvalue;
}

static mql_value_t *mql_eval_unary(mql_eval_ctx_t *ctx, mql_node_t *node, mql_value_t *val)
{
    if (val->kind == MQL_VALUE_SERIES) {
        if (node->unary.op == MQL_UNARY_OP_SUB) {
            mql_timeseries_set_t *series = &val->series;
            for (size_t i = 0; i < series->num; i++) {
                mql_timeseries_t *serie = series->ptr[i];
                for (size_t j = 0; j < serie->num; j++)
                    serie->value[j] = -serie->value[j];
            }
        }
        return val;
    }

    mql_eval_error(ctx, "unary expression only allowed on expressions of type vector");
    mql_value_free(val);

    return NULL;
}

/* Operation between two values, that are freed.
 * The series of two vectors are matched by their labels. A vector that is
 * only a series without labels is applied to all the series of the other
 * vector, if the operator does not have its own matching. */
static mql_value_t *mql_eval_binary(mql_eval_ctx_t *ctx, const mql_node_t *node,
                                    mql_value_t *lvalue, mql_value_t *rvalue)
{
    if ((lvalue->kind != MQL_VALUE_SERIES) || (rvalue->kind != MQL_VALUE_SERIES)) {
        mql_eval_error(ctx, "binary expression '%s' must contain only vectors",
                            mql_binary_op2str(node->binary.op));
        mql_value_free(lvalue);
        mql_value_free(rvalue);
        return NULL;
    }

    /* A series without samples in the steps of the query is not in the
       vector: a selector returns the series that match, with samples or not. */
    mql_timeseries_set_compact(&lvalue->series);
    mql_timeseries_set_compact(&rvalue->series);

    mql_node_group_mod_t *mod = node->binary.mod;
    bool keyed = (mod != NULL) && (mod->inclexcl_op != MQL_INCLEXCL_NONE);

    if (mql_binary_is_set(node->binary.op)) {
        if (keyed)
            return mql_eval_binary_set(ctx, node, lvalue, rvalue);
        return mql_eval_binary_set_contain(ctx, node, lvalue, rvalue);
    }

    if (keyed)
        return mql_eval_binary_vector_vector(ctx, node, lvalue, rvalue);

    /* The usual case of a vector and a number, or another series without
       labels, that is contained in all the series: the vector is reused. */
    mql_timeseries_t *lsingle = mql_value_single(lvalue);
    mql_timeseries_t *rsingle = mql_value_single(rvalue);
    if ((rsingle != NULL) && (lsingle == NULL))
        return mql_eval_binary_vector_single(ctx, node, lvalue, rvalue, false);
    if ((lsingle != NULL) && (rsingle == NULL)) {
        /* a series of the right without labels is matched like the other ones */
        bool unlabeled = false;
        for (size_t i = 0; i < rvalue->series.num; i++) {
            if (rvalue->series.ptr[i]->labels.num == 0)
                unlabeled = true;
        }
        if (!unlabeled)
            return mql_eval_binary_vector_single(ctx, node, rvalue, lvalue, true);
    }

    return mql_eval_binary_contain(ctx, node, lvalue, rvalue);
}

/* absent(vector): a series with the value 1 in the steps where no series of
 * the vector has a value. It does not have the name of a metric: its value is
 * not a sample. If the vector is a selector the result has the labels of the
 * equal matchers of the selector, to know what is absent: also when the
 * selector is followed by offset, at or a range of steps, see
 * mql_node_selector. */
static mql_value_t *mql_eval_absent(mql_eval_ctx_t *ctx, mql_timeseries_set_t *set,
                                    const mql_node_vector_t *vector)
{
    mql_value_t *value = mql_value_series();
    if (value == NULL) {
        mql_eval_error(ctx, "out of memory");
        return NULL;
    }

    mql_timeseries_t *absent = mql_timeseries_set_add(ctx->budget, &value->series, NULL, NULL,
                                                      ctx->rows);
    if (absent == NULL) {
        mql_eval_error(ctx, "out of memory");
        mql_value_free(value);
        return NULL;
    }

    for (size_t j = 0; j < absent->num; j++)
        mql_timeseries_set(absent, j, 1);

    /* before the epoch nothing has a value, neither the absence of a series */
    mql_eval_before_epoch(ctx, value);

    for (size_t i = 0; (set != NULL) && (i < set->num); i++) {
        mql_timeseries_t *serie = set->ptr[i];
        for (size_t j = 0; (j < serie->num) && (j < absent->num); j++) {
            if (mql_timeseries_has(serie, j))
                mql_timeseries_unset(absent, j);
        }
    }

    if ((vector != NULL) && (vector->match.labels != NULL)) {
        metric_match_set_t *match = vector->match.labels;
        for (size_t i = 0; i < match->num; i++) {
            metric_match_pair_t *pair = match->ptr[i];
            /* A matcher with a list of values does not say which one is absent */
            if ((pair == NULL) || (pair->op != METRIC_MATCH_OP_EQL) || (pair->list_num > 0))
                continue;

            /* A label with more than one matcher is not included */
            bool unique = true;
            for (size_t k = 0; k < match->num; k++) {
                if ((k != i) && (match->ptr[k] != NULL) &&
                    (strcmp(match->ptr[k]->name, pair->name) == 0)) {
                    unique = false;
                    break;
                }
            }

            if (!unique)
                continue;

            /* a name that is not valid for a label is not the one of any series */
            int status = label_set_add(&absent->labels, true, pair->name, pair->value.string);
            if ((status != 0) && (status != EINVAL)) {
                mql_eval_error(ctx, "out of memory");
                mql_value_free(value);
                return NULL;
            }
        }
    }

    return value;
}

/* Value in milliseconds of a constant with start or end, the start and the
 * end of the query in seconds. Returns false, with the error set, if it is not
 * a number between min and max: what is the name of the constant. */
static bool mql_eval_const_ms(mql_eval_ctx_t *ctx, const mql_const_t *expr, const char *what,
                              int64_t min, int64_t max, int64_t *ms)
{
    double seconds = mql_const_eval(expr, (double)ctx->at_start / 1000.0,
                                          (double)ctx->at_end / 1000.0,
                                          (double)ctx->at_step / 1000.0);
    if (!isfinite(seconds)) {
        mql_eval_error(ctx, "invalid %s: its value is not a number", what);
        return false;
    }

    double value = round(seconds * 1000.0);
    if ((value < (double)min) || (value > (double)max)) {
        /* The usual reason of a zero: the difference of the end and the start
           of a query that has only one time. */
        if ((value == 0.0) && (ctx->at_start == ctx->at_end))
            mql_eval_error(ctx, "invalid %s: its value is 0 seconds, start() and end() are "
                                "the same time in a query for only one time", what);
        else
            mql_eval_error(ctx, "invalid %s: its value is %g seconds", what, seconds);
        return false;
    }

    *ms = (int64_t)value;

    return true;
}

/* Change the number of steps of the series of a vector evaluated with less
 * steps than the query: the steps of the series are the steps from skip of
 * the query, or all the steps if repeat is true and the series has only one. */
static int mql_value_expand(mql_eval_ctx_t *ctx, mql_value_t *value, size_t skip, bool repeat)
{
    size_t rows = ctx->rows > 0 ? ctx->rows : 1;

    for (size_t i = 0; i < value->series.num; i++) {
        mql_timeseries_t *serie = value->series.ptr[i];
        if (serie == NULL)
            continue;
        /* the series already has the steps of the query */
        if ((serie->num == rows) && (skip == 0) && (!repeat || (rows == 1)))
            continue;

        double *values = malloc(rows * sizeof(*values));
        uint8_t *valid = mql_bitmap_alloc(rows);
        if ((values == NULL) || (valid == NULL)) {
            free(values);
            free(valid);
            mql_eval_error(ctx, "out of memory");
            return -1;
        }

        for (size_t j = 0; j < rows; j++) {
            values[j] = NAN;
            if (!repeat && (j < skip))
                continue;
            size_t n = repeat ? 0 : j - skip;
            if (mql_timeseries_has(serie, n)) {
                values[j] = serie->value[n];
                mql_bitmap_set(valid, j);
            }
        }

        if (mql_timeseries_resize(serie, rows, values, valid) != 0) {
            free(values);
            free(valid);
            mql_eval_error(ctx, "out of memory");
            return -1;
        }
    }

    return 0;
}

static mql_value_t *mql_eval_vector(mql_eval_ctx_t *ctx, mql_node_vector_t *vector)
{
    size_t rows = ctx->rows > 0 ? ctx->rows : 1;
    uint64_t step = ctx->step;

    mql_value_t *rvalue = mql_value_series();
    if (rvalue == NULL) {
        mql_eval_error(ctx, "out of memory");
        return NULL;
    }

    int64_t start = ctx->start;
    size_t fetch_rows = rows;

    /* With "at" all the steps have the values of a fixed time, moved by the
       offsets of the expressions that contain the selector */
    switch (vector->at) {
    case MQL_AT_NONE:
        break;
    case MQL_AT_TIME:
        start = vector->at_time - ctx->shift;
        fetch_rows = 1;
        break;
    case MQL_AT_EXPR: {
        /* A time with start or end is known now. It cannot be negative, like
           a fixed one: only the offsets outside can move it before the epoch. */
        int64_t time = 0;
        if (!mql_eval_const_ms(ctx, vector->at_expr, "time for at",
                               0, MQL_DURATION_MAX, &time)) {
            mql_value_free(rvalue);
            return NULL;
        }
        start = time - ctx->shift;
        fetch_rows = 1;
    }   break;
    }

    /* A range with start or end is known now */
    uint64_t range = vector->range;
    if (vector->range_expr != NULL) {
        int64_t ms = 0;
        if (!mql_eval_const_ms(ctx, vector->range_expr, "range", 1, MQL_DURATION_MAX, &ms)) {
            mql_value_free(rvalue);
            return NULL;
        }
        range = (uint64_t)ms;
    }

    start -= vector->offset;

    /* An offset with start or end is added to the fixed one */
    if (vector->offset_expr != NULL) {
        int64_t ms = 0;
        if (!mql_eval_const_ms(ctx, vector->offset_expr, "offset",
                               -MQL_DURATION_MAX, MQL_DURATION_MAX, &ms)) {
            mql_value_free(rvalue);
            return NULL;
        }
        start -= ms;
    }

    /* Steps before the epoch never have data */
    size_t skip = 0;
    if (start < 0) {
        if ((step == 0) || (fetch_rows == 1)) {
            skip = fetch_rows;
        } else {
            skip = (size_t)(((uint64_t)(-start) + step - 1) / step);
            if (skip > fetch_rows)
                skip = fetch_rows;
        }
    }

    /* A selector without function uses the default one of the query */
    mql_cf_e cfunc = vector->cfunc_set ? vector->cfunc : ctx->cf;

    mql_timeseries_set_t *set = NULL;
    if (skip < fetch_rows) {
        uint64_t fstart = (uint64_t)(start + (int64_t)(skip * step));
        uint64_t fend = fstart + (fetch_rows - skip - 1) * step;

        /* Without range all the functions use the step of the query, or the
           interval of the series if it is bigger: it is resolved by the
           storage, that knows the interval of every series. */
        int error = 0;
        mql_fetch_t fetch = {
            .cf = cfunc,
            .cfarg = vector->cfarg,
            .match = &vector->match,
            .range = range,
            .lookback = ctx->lookback,
            .start = fstart,
            .end = fend,
            .step = step,
        };
        set = ctx->source->fetch(ctx->source->data, ctx->budget, &fetch, &error);
        if (set == NULL) {
            switch (error) {
            case ETIMEDOUT:
                /* the deadline of the budget: the error says the time */
                if (!mql_eval_expired(ctx))
                    mql_eval_error(ctx, "the query took too much time");
                break;
            case ERANGE:
                /* a query for only one time without step, and a series that
                   was stored without its interval */
                mql_eval_error(ctx, "a selector without range needs the step of the query "
                                    "or the interval of its series: write the range in the "
                                    "brackets, like in metric[5m]");
                break;
            case ENOMEM:
                /* if it is the budget, the error says it at the end */
                mql_eval_error(ctx, "out of memory");
                break;
            case ENOTSUP:
                mql_eval_error(ctx, "the storage of the database cannot be read");
                break;
            case EFBIG:
                mql_eval_error(ctx, "the query reads too much data from the disk: ask for "
                                    "less series or for less time");
                break;
            default:
                mql_eval_error(ctx, "failed to fetch the series from the database");
                break;
            }
            mql_value_free(rvalue);
            return NULL;
        }
    }

    if (set != NULL) {
        for (size_t i = 0; i < set->num; i++)
            set->ptr[i]->sid = NULL;

        rvalue->series = *set;
        free(set);

        /* Expand the values fetched to all the steps of the query: with at
           there is only one time, its value is the one of all the steps. */
        if (mql_value_expand(ctx, rvalue, skip, fetch_rows == 1) != 0) {
            mql_value_free(rvalue);
            return NULL;
        }
    }

    return rvalue;
}

/* The brackets with a colon after an expression, a range of steps:
 *
 *   <expression>[<function>(<range>):<resolution>]
 *
 * apply a consolidation function to the values of the expression inside the
 * range (time - range, time] of every step, the same way that a selector does
 * with the samples of its range.
 *
 * The expression only has values where it is evaluated: every resolution, in
 * the times that are multiples of it, or in the steps of the query if there
 * is no resolution. To have the points of the range of the first steps the
 * expression is evaluated from before the start of the query.
 * The last point before the range is the base of the functions that need it
 * (increase, rate, delta ...) if at the start of the range it is less old
 * than the lookback. */
static mql_value_t *mql_eval_moving(mql_eval_ctx_t *ctx, mql_node_call_t *call)
{
    mql_node_t *expr = call->args != NULL ? call->args->expr : NULL;
    uint64_t window = call->window;

    if (expr == NULL) {
        mql_eval_error(ctx, "invalid range of steps");
        return NULL;
    }

    /* A range with start(), end(), step() or range() is known now */
    if (call->window_expr != NULL) {
        int64_t ms = 0;
        if (!mql_eval_const_ms(ctx, call->window_expr, "range of the steps",
                               1, MQL_DURATION_MAX, &ms))
            return NULL;
        window = (uint64_t)ms;
    }

    if (window == 0) {
        mql_eval_error(ctx, "invalid range of steps");
        return NULL;
    }

    /* Without function it is the default one of the query */
    mql_cf_e cfunc = call->cfunc_set ? call->cfunc : ctx->cf;

    /* Time between the points where the expression is evaluated */
    uint64_t step = call->resolution > 0 ? call->resolution : ctx->step;
    if (step == 0) {
        mql_eval_error(ctx, "a range of steps without resolution needs the step of the query");
        return NULL;
    }

    bool has_base = mql_cfunc_has_base(cfunc);

    /* The steps of the query: the first ones are before the epoch inside an
       expression moved by an offset, they have no value. */
    int64_t qstart = ctx->start;
    int64_t qlast = qstart + (int64_t)((ctx->rows > 0 ? ctx->rows - 1 : 0) * ctx->step);
    if (qlast < 0) {
        mql_value_t *value = mql_value_series();
        if (value == NULL)
            mql_eval_error(ctx, "out of memory");
        return value;
    }

    /* The points go from before the start of the query, to have the window
       of its first step and the time where the base of that step can be, to
       the end of the query. They cannot be before the epoch. */
    uint64_t before = window + (has_base ? ctx->lookback : 0);
    uint64_t first = 0;
    uint64_t last = (uint64_t)qlast;

    mql_eval_ctx_t ectx = *ctx;

    if (call->resolution > 0) {
        /* With a resolution the points are its multiples: they do not depend
           on the start nor on the step of the query. */
        if ((qstart > 0) && ((uint64_t)qstart > before))
            first = (uint64_t)qstart - before;
        first = (first / step) * step;
        last = (last / step) * step;
    } else if (qstart >= 0) {
        /* Without it they are the steps of the query and the ones before */
        uint64_t extra = (before + step - 1) / step;
        if (extra > ((uint64_t)qstart / step))
            extra = (uint64_t)qstart / step;
        first = (uint64_t)qstart - extra * step;
    } else {
        /* the first step of the query that is not before the epoch */
        uint64_t skip = ((uint64_t)(-qstart) + step - 1) / step;
        first = skip * step - (uint64_t)(-qstart);
    }

    if (((last - first) / step) >= MQL_QUERY_MAX_ROWS) {
        mql_eval_error(ctx, "the range of steps needs more than %d steps", MQL_QUERY_MAX_ROWS);
        return NULL;
    }

    ectx.start = (int64_t)first;
    ectx.step = step;
    ectx.rows = (last - first) / step + 1;
    ectx.end = (int64_t)(first + (ectx.rows - 1) * step);

    mql_value_t *input = mql_eval_node(&ectx, expr);
    ctx->error = ctx->error || ectx.error;
    if (input == NULL) {
        mql_eval_error(ctx, "failed to evaluate the argument 1");
        return NULL;
    }

    if (input->kind != MQL_VALUE_SERIES) {
        mql_eval_error(ctx, "a range of steps expects a vector");
        mql_value_free(input);
        return NULL;
    }

    /* The points of a series, its values and their times, are memory of the
       query: they are in its budget. */
    /* The functions that sort the points of a window work in an array with
       room for all of them, allocated once: it is in the budget too. */
    bool has_scratch = mql_cfunc_has_scratch(cfunc);
    size_t val_charged = 0;
    size_t ts_charged = 0;
    size_t scratch_charged = 0;
    mql_value_t *rvalue = mql_value_series();
    double *val = mql_budget_calloc(ctx->budget, ectx.rows, sizeof(*val), &val_charged);
    uint64_t *ts = mql_budget_calloc(ctx->budget, ectx.rows, sizeof(*ts), &ts_charged);
    double *scratch = has_scratch ? mql_budget_calloc(ctx->budget, ectx.rows, sizeof(*scratch),
                                                      &scratch_charged)
                                  : NULL;
    if ((rvalue == NULL) || (val == NULL) || (ts == NULL) ||
        (has_scratch && (scratch == NULL))) {
        mql_eval_error(ctx, "out of memory");
        mql_value_free(rvalue);
        mql_value_free(input);
        mql_budget_free(ctx->budget, val, val_charged);
        mql_budget_free(ctx->budget, ts, ts_charged);
        mql_budget_free(ctx->budget, scratch, scratch_charged);
        return NULL;
    }

    size_t work = 0; /* points processed since the clock was read */
    bool expired = false;

    for (size_t i = 0; (i < input->series.num) && !expired; i++) {
        mql_timeseries_t *serie = input->series.ptr[i];

        /* The steps with a value are the points of the series */
        size_t n = 0;
        for (size_t j = 0; (j < serie->num) && (j < ectx.rows); j++) {
            if (!mql_timeseries_has(serie, j))
                continue;
            val[n] = serie->value[j];
            ts[n] = first + j * ectx.step;
            n++;
        }

        if (n == 0)
            continue;

        mql_timeseries_t *rserie = mql_timeseries_set_add(ctx->budget, &rvalue->series,
                                                          serie->name, &serie->labels,
                                                          ctx->rows);
        if (rserie == NULL) {
            mql_eval_error(ctx, "out of memory");
            mql_value_free(rvalue);
            rvalue = NULL;
            break;
        }

        size_t lo = 0; /* first point inside the window */
        size_t hi = 0; /* first point after the window */

        for (size_t j = 0; j < ctx->rows; j++) {
            /* a step before the epoch has no value */
            int64_t row_time = mql_eval_row_time(ctx, j);
            if (row_time < 0)
                continue;
            uint64_t time = (uint64_t)row_time;

            while ((hi < n) && (ts[hi] <= time))
                hi++;
            while ((lo < hi) && ((ts[lo] + window) <= time))
                lo++;

            bool has_prev = false;
            double prev_val = NAN;
            uint64_t prev_ts = 0;
            if ((lo > 0) && ((ts[lo - 1] + window + ctx->lookback) > time)) {
                has_prev = true;
                prev_val = val[lo - 1];
                prev_ts = ts[lo - 1];
            }

            double result = NAN;
            if (mql_eval_cfunction(cfunc, call->cfarg, has_prev, prev_val, prev_ts,
                                   hi - lo, val + lo, ts + lo, scratch, time, &result))
                mql_timeseries_set(rserie, j, result);

            /* The work of a step is the points of its window */
            work += hi - lo + 1;
            if (work >= MQL_DEADLINE_WORK) {
                work = 0;
                if (mql_eval_expired(ctx)) {
                    expired = true;
                    break;
                }
            }
        }
    }

    if (expired) {
        mql_value_free(rvalue);
        rvalue = NULL;
    }

    mql_budget_free(ctx->budget, val, val_charged);
    mql_budget_free(ctx->budget, ts, ts_charged);
    mql_budget_free(ctx->budget, scratch, scratch_charged);
    mql_value_free(input);

    if (rvalue != NULL)
        mql_timeseries_set_compact(&rvalue->series);

    return rvalue;
}

/* An expression evaluated in another time:
 *   <expression> offset <duration>   the duration before the time of every step
 *   <expression> at <time>           in a fixed time, the same for all the steps:
 *                                    a timestamp in seconds, or a constant
 *                                    like start() or end(), the start and
 *                                    the end of the query
 *
 * The expression is evaluated with the times of the context changed: all the
 * expressions inside it, the selectors and time(), see the new times. */
static mql_value_t *mql_eval_shift(mql_eval_ctx_t *ctx, mql_node_call_t *call)
{
    mql_node_t *expr = call->args != NULL ? call->args->expr : NULL;
    mql_eval_ctx_t ectx = *ctx;
    bool repeat = false;

    if (expr == NULL) {
        mql_eval_error(ctx, "invalid expression");
        return NULL;
    }

    if (call->at != MQL_AT_NONE) {
        int64_t time = call->at_time;
        if ((call->at == MQL_AT_EXPR) &&
                 !mql_eval_const_ms(ctx, call->shift_expr, "time for at",
                                    0, MQL_DURATION_MAX, &time))
            return NULL;

        /* the fixed time is moved by the offsets of the expressions outside */
        time -= ctx->shift;

        /* The expression is evaluated in that time, also if it is before the
           epoch: there its selectors, numbers and functions have no value,
           but an expression with its own fixed time inside (another at) is
           evaluated in that one. The value does not depend on the step of
           the query: it is the same in all of them. */
        ectx.start = time;
        ectx.end = time;
        ectx.rows = 1;
        /* the fixed times inside the expression are also moved by the
           offsets outside */
        ectx.shift = ctx->shift;
        repeat = true;
    } else {
        /* an offset with start or end is added to the fixed one */
        int64_t offset = 0;
        if ((call->shift_expr != NULL) &&
            !mql_eval_const_ms(ctx, call->shift_expr, "offset",
                               -MQL_DURATION_MAX, MQL_DURATION_MAX, &offset))
            return NULL;
        offset += call->offset;

        /* The expression is evaluated in all the steps, also the ones that
           are now before the epoch: there the selectors have no samples and
           the numbers and the functions no value, but an expression with a
           fixed time inside (at) does not depend on the time of the step. */
        ectx.start = ctx->start - offset;
        ectx.end = ctx->end - offset;
        ectx.shift = ctx->shift + offset;
    }

    mql_value_t *value = mql_eval_node(&ectx, expr);
    ctx->error = ctx->error || ectx.error;
    if (value == NULL)
        return NULL;

    if (value->kind != MQL_VALUE_SERIES) {
        mql_eval_error(ctx, "'%s' expects a vector", mql_call2str(call));
        mql_value_free(value);
        return NULL;
    }

    if (mql_value_expand(ctx, value, 0, repeat) != 0) {
        mql_value_free(value);
        return NULL;
    }

    return value;
}

/* Projection of the labels of a vector:
 *   on (label, ...) (vector)        keep only these labels
 *   ignoring (label, ...) (vector)  remove these labels
 * The name of the metric is the label __name__. The series are not reduced:
 * the result can have series with the same labels, that is only valid as the
 * argument of a function that groups them. */
static mql_value_t *mql_eval_project(mql_eval_ctx_t *ctx, mql_node_call_t *call)
{
    mql_node_group_mod_t *mod = call->mod;
    mql_node_t *expr = call->args != NULL ? call->args->expr : NULL;

    if ((mod == NULL) || (expr == NULL)) {
        mql_eval_error(ctx, "invalid projection of labels");
        return NULL;
    }

    mql_value_t *value = mql_eval_node(ctx, expr);
    if (value == NULL)
        return NULL;

    if (value->kind != MQL_VALUE_SERIES) {
        mql_eval_error(ctx, "the projection of labels expects a vector");
        mql_value_free(value);
        return NULL;
    }

    bool on = mod->inclexcl_op == MQL_INCLEXCL_ON;
    const mql_labels_t *labels = mod->inclexcl_labels;
    bool named = mql_labels_has(labels, "__name__");

    mql_timeseries_set_t *set = &value->series;
    for (size_t i = 0; i < set->num; i++) {
        mql_timeseries_t *serie = set->ptr[i];

        if (on ? !named : named)
            mql_timeseries_drop_name(serie);

        label_set_t kept = {0};
        int status = 0;
        for (size_t k = 0; k < serie->labels.num; k++) {
            label_pair_t *pair = &serie->labels.ptr[k];
            bool found = mql_labels_has(labels, pair->name);
            if (on ? found : !found)
                status |= label_set_add(&kept, true, pair->name, pair->value);
        }

        if (status != 0) {
            label_set_reset(&kept);
            mql_eval_error(ctx, "out of memory");
            mql_value_free(value);
            return NULL;
        }

        label_set_reset(&serie->labels);
        serie->labels = kept;
    }

    /* The series that now have the same labels are pieces of one series, like
       after label_set: the ones with a value in the same step are left as
       they are, for a function that groups them. */
    if (mql_timeseries_set_merge(set, NULL) != 0) {
        mql_eval_error(ctx, "out of memory");
        mql_value_free(value);
        return NULL;
    }

    return value;
}

typedef struct {
    size_t lidx;
    size_t ridx;
} mql_pair_t;

typedef struct {
    size_t num;
    size_t alloc;
    mql_pair_t *ptr;
} mql_pair_list_t;

static int mql_pair_list_add(mql_pair_list_t *list, size_t lidx, size_t ridx)
{
    if (list->num == list->alloc) {
        size_t alloc = list->alloc == 0 ? 16 : list->alloc * 2;
        mql_pair_t *tmp = realloc(list->ptr, alloc * sizeof(*tmp));
        if (tmp == NULL)
            return -1;
        list->ptr = tmp;
        list->alloc = alloc;
    }

    list->ptr[list->num].lidx = lidx;
    list->ptr[list->num].ridx = ridx;
    list->num++;

    return 0;
}

static int mql_pair_cmp(const void *a, const void *b)
{
    const mql_pair_t *pa = a;
    const mql_pair_t *pb = b;

    if (pa->lidx != pb->lidx)
        return pa->lidx < pb->lidx ? -1 : 1;
    if (pa->ridx != pb->ridx)
        return pa->ridx < pb->ridx ? -1 : 1;
    return 0;
}

static int mql_pair_all_cb(size_t lidx, size_t ridx,
                           __attribute__((unused)) bool left_big,
                           __attribute__((unused)) bool equal, void *arg)
{
    return mql_pair_list_add(arg, lidx, ridx);
}

static int mql_pair_list_cb(size_t lidx, size_t ridx, bool left_big,
                            __attribute__((unused)) bool equal, void *arg)
{
    /* the series contained in the series of the vector have nothing to add */
    if (left_big)
        return 0;

    return mql_pair_list_add(arg, lidx, ridx);
}

/* label_copy(vector, labels): add to every series of the vector the labels
 * that it does not have of the series of the other vector that matches it.
 * The values and the name of the series are not changed, and in the steps
 * where there is no match the series is returned as it is.
 *
 * The series are matched like in an operator: with on or ignoring by the
 * labels of the modifier, and without them when one contains the other.
 * A series can match several series if they do not have samples in the same
 * step, a label that changes its value with the time: the result is a series
 * for every one, with the steps where it has samples. */
static mql_value_t *mql_eval_label_copy(mql_eval_ctx_t *ctx, mql_node_call_t *call,
                                        mql_value_t *value, mql_value_t *source)
{
    mql_timeseries_set_t *lset = &value->series;
    mql_timeseries_set_t *rset = &source->series;
    mql_node_group_mod_t *mod = call->mod;
    size_t rows = ctx->rows;
    mql_pair_list_t pairs = {0};
    mql_value_t *rvalue = NULL;
    bool *used = NULL;
    bool ok = false;

    mql_timeseries_set_compact(lset);
    mql_timeseries_set_compact(rset);

    if ((mod != NULL) && (mod->inclexcl_op != MQL_INCLEXCL_NONE)) {
        mql_signature_e mode = mod->inclexcl_op == MQL_INCLEXCL_ON ? MQL_SIGNATURE_ON
                                                                   : MQL_SIGNATURE_IGNORING;
        mql_match_side_t lside = { .set = lset };
        mql_match_side_t rside = { .set = rset };
        mql_strmap_t map = {0};

        lside.group = mql_timeseries_set_groups(lset, &map, mode, mod->inclexcl_labels);
        rside.group = mql_timeseries_set_groups(rset, &map, mode, mod->inclexcl_labels);
        if ((lside.group != NULL) && (rside.group != NULL) &&
            (mql_match_side_link(&rside, map.used) == 0)) {
            ok = true;
            for (size_t i = 0; ok && (i < lset->num); i++) {
                for (size_t o = rside.head[lside.group[i]]; o != SIZE_MAX; o = rside.next[o]) {
                    if (mql_pair_list_add(&pairs, i, o) != 0) {
                        ok = false;
                        break;
                    }
                }
            }
        }

        mql_match_side_destroy(&lside);
        mql_match_side_destroy(&rside);
        mql_strmap_destroy(&map);
    } else {
        ok = mql_contain_pairs(lset, rset, mql_pair_list_cb, &pairs) == 0;
    }

    if (ok) {
        rvalue = mql_value_series();
        used = malloc((rows > 0 ? rows : 1) * sizeof(*used));
        if ((rvalue == NULL) || (used == NULL))
            ok = false;
    }

    /* The pairs of a series together */
    if (ok && (pairs.num > 1))
        qsort(pairs.ptr, pairs.num, sizeof(*pairs.ptr), mql_pair_cmp);

    for (size_t p = 0; ok && (p < pairs.num); ) {
        size_t lidx = pairs.ptr[p].lidx;
        mql_timeseries_t *serie = lset->ptr[lidx];

        memset(used, 0, (rows > 0 ? rows : 1) * sizeof(*used));

        for (; (p < pairs.num) && (pairs.ptr[p].lidx == lidx); p++) {
            mql_timeseries_t *from = rset->ptr[pairs.ptr[p].ridx];

            mql_timeseries_t *rserie = mql_timeseries_set_add(ctx->budget, &rvalue->series,
                                                              serie->name, &serie->labels,
                                                              rows);
            if (rserie == NULL) {
                ok = false;
                break;
            }

            size_t added = 0;
            for (size_t k = 0; k < from->labels.num; k++) {
                label_pair_t *pair = &from->labels.ptr[k];
                if (label_set_read(serie->labels, pair->name) != NULL)
                    continue;
                if (label_set_add(&rserie->labels, true, pair->name, pair->value) != 0)
                    ok = false;
                added++;
            }
            if (!ok)
                break;

            /* without labels to add the samples stay in the series */
            if (added == 0)
                continue;

            for (size_t j = 0; (j < rows) && (j < serie->num) && (j < from->num); j++) {
                if (!mql_timeseries_has(serie, j) || !mql_timeseries_has(from, j))
                    continue;
                if (used[j]) {
                    mql_eval_error(ctx, "found duplicate series on the argument 2 of function "
                                        "'label_copy': a series can only get the labels of "
                                        "one series in every step");
                    ok = false;
                    break;
                }
                used[j] = true;
                mql_timeseries_set(rserie, j, serie->value[j]);
            }
            if (!ok)
                break;
        }

        /* the steps with a match are in the new series */
        for (size_t j = 0; ok && (j < rows) && (j < serie->num); j++) {
            if (used[j])
                mql_timeseries_unset(serie, j);
        }
    }

    free(used);
    free(pairs.ptr);

    if (!ok) {
        mql_eval_error(ctx, "out of memory");
        mql_value_free(rvalue);
        return NULL;
    }

    /* The series without a match, and the steps without a match of the other
       ones, are returned as they are */
    mql_timeseries_set_compact(lset);
    for (size_t i = 0; i < lset->num; i++) {
        if (mql_timeseries_set_append(&rvalue->series, lset->ptr[i]) != 0) {
            mql_eval_error(ctx, "out of memory");
            mql_value_free(rvalue);
            return NULL;
        }
        lset->ptr[i] = NULL;
    }

    mql_timeseries_set_compact(&rvalue->series);

    /* two series can get the same labels in different steps */
    if (mql_timeseries_set_merge(&rvalue->series, NULL) != 0) {
        mql_eval_error(ctx, "out of memory");
        mql_value_free(rvalue);
        return NULL;
    }

    return rvalue;
}

/* fill(vector, values): the series of the vector with the steps where they
 * have no sample filled with the sample of the series of the other vector
 * that matches them. The series of the other vector without a match are added
 * to the result as they are.
 *
 *   fill(v, 0)        the steps without sample of every series are 0, and if
 *                     there are no series the result is 0
 *   fill(v, w)        the samples of v, and where there are none the ones of w
 *
 * The series are matched like in an operator: with on or ignoring by the
 * labels of the modifier, and without them when one contains the other.
 * A series of the vector can only match one series. */
static mql_value_t *mql_eval_fill(mql_eval_ctx_t *ctx, mql_node_call_t *call,
                                  mql_value_t *value, mql_value_t *source)
{
    mql_timeseries_set_t *lset = &value->series;
    mql_timeseries_set_t *rset = &source->series;
    mql_node_group_mod_t *mod = call->mod;
    mql_pair_list_t pairs = {0};

    /* The series without samples in the steps of the query are not in the
       vectors: there is nothing to fill in them. */
    mql_timeseries_set_compact(lset);
    mql_timeseries_set_compact(rset);

    bool *matched = calloc(rset->num > 0 ? rset->num : 1, sizeof(*matched));
    bool ok = matched != NULL;

    if (ok && (mod != NULL) && (mod->inclexcl_op != MQL_INCLEXCL_NONE)) {
        mql_signature_e mode = mod->inclexcl_op == MQL_INCLEXCL_ON ? MQL_SIGNATURE_ON
                                                                   : MQL_SIGNATURE_IGNORING;
        mql_match_side_t lside = { .set = lset };
        mql_match_side_t rside = { .set = rset };
        mql_strmap_t map = {0};

        lside.group = mql_timeseries_set_groups(lset, &map, mode, mod->inclexcl_labels);
        rside.group = mql_timeseries_set_groups(rset, &map, mode, mod->inclexcl_labels);
        ok = (lside.group != NULL) && (rside.group != NULL) &&
             (mql_match_side_link(&rside, map.used) == 0);
        for (size_t i = 0; ok && (i < lset->num); i++) {
            for (size_t o = rside.head[lside.group[i]]; o != SIZE_MAX; o = rside.next[o]) {
                if (mql_pair_list_add(&pairs, i, o) != 0) {
                    ok = false;
                    break;
                }
            }
        }

        mql_match_side_destroy(&lside);
        mql_match_side_destroy(&rside);
        mql_strmap_destroy(&map);
    } else if (ok) {
        ok = mql_contain_pairs(lset, rset, mql_pair_all_cb, &pairs) == 0;
    }

    if (!ok) {
        mql_eval_error(ctx, "out of memory");
        free(matched);
        free(pairs.ptr);
        return NULL;
    }

    if (pairs.num > 1)
        qsort(pairs.ptr, pairs.num, sizeof(*pairs.ptr), mql_pair_cmp);

    for (size_t p = 0; p < pairs.num; p++) {
        if ((p > 0) && (pairs.ptr[p].lidx == pairs.ptr[p - 1].lidx)) {
            mql_eval_error(ctx, "found duplicate series on the argument 2 of function "
                                "'fill': a series can only be filled with one series");
            free(matched);
            free(pairs.ptr);
            return NULL;
        }

        mql_timeseries_t *serie = lset->ptr[pairs.ptr[p].lidx];
        mql_timeseries_t *from = rset->ptr[pairs.ptr[p].ridx];

        matched[pairs.ptr[p].ridx] = true;

        for (size_t j = 0; (j < serie->num) && (j < from->num); j++) {
            if (!mql_timeseries_has(serie, j) && mql_timeseries_has(from, j))
                mql_timeseries_set(serie, j, from->value[j]);
        }
    }

    free(pairs.ptr);

    /* The series without a match are the value when there is nothing to fill */
    for (size_t i = 0; i < rset->num; i++) {
        if (matched[i])
            continue;
        if (mql_timeseries_set_append(lset, rset->ptr[i]) != 0) {
            mql_eval_error(ctx, "out of memory");
            free(matched);
            return NULL;
        }
        rset->ptr[i] = NULL;
    }

    free(matched);

    /* a series added can be the rest of a series of the vector */
    if (mql_timeseries_set_merge(lset, NULL) != 0) {
        mql_eval_error(ctx, "out of memory");
        return NULL;
    }

    mql_value_inc_ref(value);

    return value;
}

/* Evaluate the list of arguments, on error the values are freed. */
static int mql_eval_node_list(mql_eval_ctx_t *ctx, mql_node_list_t *args,
                              size_t *argc, mql_value_t **argv)
{
    size_t argc_max = *argc;
    *argc = 0;

    while (args != NULL) {
        if (*argc >= argc_max) {
            mql_eval_error(ctx, "too many arguments");
            mql_value_free_args(*argc, argv);
            *argc = 0;
            return -1;
        }

        argv[*argc] = mql_eval_node(ctx, args->expr);
        if (argv[*argc] == NULL) {
            mql_eval_error(ctx, "failed to evaluate the argument %zu", *argc + 1);
            mql_value_free_args(*argc, argv);
            *argc = 0;
            return -1;
        }

        (*argc)++;
        args = args->next;
    }

    return 0;
}

mql_value_t *mql_eval_node(mql_eval_ctx_t *ctx, mql_node_t *node)
{
    if ((ctx == NULL) || (node == NULL))
        return NULL;

    if (ctx->error)
        return NULL;

    /* every expression is some work: the loops that can be long look at the
       clock by themselves */
    if (mql_eval_expired(ctx))
        return NULL;

    switch (node->kind) {
    case MQL_NODE_AGGREGATE: {
        mql_value_t *argv[MQL_ARGS_MAX] = { NULL };
        size_t argc = MQL_ARGS_MAX;

        if (mql_eval_node_list(ctx, node->aggregate.args, &argc, argv) != 0)
            return NULL;

        mql_value_t *ret = mql_eval_aggregate(ctx, &node->aggregate, argc, argv);

        mql_value_free_args(argc, argv);

        return ret;
    }   break;
    case MQL_NODE_BINARY: {
        /* The chain of the left operands is folded with a loop: a long
         * expression without parentheses does not nest. */
        size_t num = 0;
        const mql_node_t **chain = mql_node_binary_chain(node, &num);
        if (chain == NULL) {
            mql_eval_error(ctx, "out of memory");
            return NULL;
        }

        mql_value_t *lvalue = mql_eval_node(ctx, chain[num - 1]->binary.lexpr);

        for (size_t i = num; (i > 0) && (lvalue != NULL); i--) {
            mql_value_t *rvalue = mql_eval_node(ctx, chain[i - 1]->binary.rexpr);
            if (rvalue == NULL) {
                mql_value_free(lvalue);
                lvalue = NULL;
                break;
            }
            lvalue = mql_eval_binary(ctx, chain[i - 1], lvalue, rvalue);
        }

        free(chain);

        return lvalue;
    }   break;
    case MQL_NODE_UNARY: {
        mql_value_t *uvalue = mql_eval_node(ctx, node->unary.expr);
        if (uvalue == NULL)
            return NULL;
        return mql_eval_unary(ctx, node, uvalue);
    }   break;
    case MQL_NODE_CALL: {
        /* The argument is evaluated with more steps than the query */
        if (node->call.func == MQL_FUNC_MOVING)
            return mql_eval_moving(ctx, &node->call);

        if (node->call.func == MQL_FUNC_PROJECT)
            return mql_eval_project(ctx, &node->call);

        if (node->call.func == MQL_FUNC_SHIFT)
            return mql_eval_shift(ctx, &node->call);

        mql_value_t *argv[MQL_ARGS_MAX] = { NULL };
        size_t argc = MQL_ARGS_MAX;

        if (mql_eval_node_list(ctx, node->call.args, &argc, argv) != 0)
            return NULL;

        mql_value_t *ret = NULL;

        if (node->call.func == MQL_FUNC_ATAN2) {
            /* atan2(y, x): the vectors are matched by their labels like in an
               arithmetic operator. */
            if (argc != 2) {
                mql_eval_error(ctx, "function 'atan2' expects two arguments");
            } else {
                mql_node_t op = { .kind = MQL_NODE_BINARY,
                                  .binary = { .op = MQL_BINARY_OP_ATAN2,
                                              .mod = node->call.mod,
                                              .func = "atan2", .func_arg = 2 } };
                mql_value_t *y = argv[0];
                mql_value_t *x = argv[1];
                /* the operation takes the ownership of the values */
                argv[0] = NULL;
                argv[1] = NULL;
                ret = mql_eval_binary(ctx, &op, y, x);
            }
        } else if (node->call.func == MQL_FUNC_FILL) {
            if ((argc != 2) || (argv[0]->kind != MQL_VALUE_SERIES) ||
                (argv[1]->kind != MQL_VALUE_SERIES))
                mql_eval_error(ctx, "function 'fill' expects two vectors");
            else
                ret = mql_eval_fill(ctx, &node->call, argv[0], argv[1]);
        } else if (node->call.func == MQL_FUNC_ABSENT) {
            /* the selector of the argument, also when it is followed by
               offset, at or a range of steps: they do not change its series */
            const mql_node_t *selector = mql_node_selector(node->call.args != NULL
                                                           ? node->call.args->expr : NULL);
            if ((argc != 1) || (argv[0]->kind != MQL_VALUE_SERIES))
                mql_eval_error(ctx, "function 'absent' expects a vector");
            else
                ret = mql_eval_absent(ctx, &argv[0]->series,
                                      selector != NULL ? &selector->vector : NULL);
        } else if (node->call.func == MQL_FUNC_LABEL_COPY) {
            if ((argc != 2) || (argv[0]->kind != MQL_VALUE_SERIES) ||
                (argv[1]->kind != MQL_VALUE_SERIES))
                mql_eval_error(ctx, "function 'label_copy' expects two vectors");
            else
                ret = mql_eval_label_copy(ctx, &node->call, argv[0], argv[1]);
        } else if ((node->call.func == MQL_FUNC_CLAMP) ||
                   (node->call.func == MQL_FUNC_CLAMP_MIN) ||
                   (node->call.func == MQL_FUNC_CLAMP_MAX)) {
            /* clamp_max(vector, max) is the minimum of the vector and the limit,
               clamp_min(vector, min) the maximum, and clamp(vector, min, max)
               is clamp_max(clamp_min(vector, min), max). The limits are vectors:
               they are matched with the vector by their labels like in an
               arithmetic operator, a number is applied to all the series. */
            size_t expect = node->call.func == MQL_FUNC_CLAMP ? 3 : 2;
            if (argc != expect) {
                mql_eval_error(ctx, "wrong number of arguments for function '%s'",
                                    mql_call2str(&node->call));
            } else {
                /* The modifier of clamp is the one of its two limits, but a
                   limit that never has labels is applied to all the series
                   without it, see mql_node_clamp_unmatched. */
                const mql_node_list_t *limit = node->call.args->next;
                mql_node_t op = { .kind = MQL_NODE_BINARY,
                                  .binary = { .func = mql_call2str(&node->call),
                                              .func_arg = 2 } };
                op.binary.mod = mql_node_clamp_unmatched(&node->call, limit->expr)
                                ? NULL : node->call.mod;
                op.binary.op = node->call.func == MQL_FUNC_CLAMP_MAX ? MQL_BINARY_OP_MIN
                                                                     : MQL_BINARY_OP_MAX;
                /* the operations take the ownership of the values */
                ret = mql_eval_binary(ctx, &op, argv[0], argv[1]);
                argv[0] = NULL;
                argv[1] = NULL;
                if ((ret != NULL) && (node->call.func == MQL_FUNC_CLAMP)) {
                    limit = limit->next;
                    op.binary.mod = mql_node_clamp_unmatched(&node->call, limit->expr)
                                    ? NULL : node->call.mod;
                    op.binary.op = MQL_BINARY_OP_MIN;
                    op.binary.func_arg = 3;
                    ret = mql_eval_binary(ctx, &op, ret, argv[2]);
                    argv[2] = NULL;
                }
            }
        } else {
            ret = mql_eval_function(ctx, &node->call, argc, argv);
        }

        mql_value_free_args(argc, argv);

        if ((ret == NULL) && !ctx->error)
            mql_eval_error(ctx, "failed to evaluate the function '%s'",
                                mql_call2str(&node->call));

        return ret;
    }   break;
    case MQL_NODE_VECTOR:
        return mql_eval_vector(ctx, &node->vector);
        break;
    case MQL_NODE_STRING: {
        mql_value_t *value = mql_value_string(node->string);
        if (value == NULL)
            mql_eval_error(ctx, "out of memory");
        return value;
    }   break;
    case MQL_NODE_NUMBER: {
        mql_value_t *value = mql_value_number(ctx->budget, node->number, ctx->rows);
        if (value == NULL)
            mql_eval_error(ctx, "out of memory");
        /* before the epoch nothing has a value */
        mql_eval_before_epoch(ctx, value);
        return value;
    }   break;
    }

    return NULL;
}
