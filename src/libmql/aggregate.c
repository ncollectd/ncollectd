// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <math.h>

#include "libutils/dtoa.h"
#include "libmql/mql.h"
#include "libmql/node.h"
#include "libmql/value.h"
#include "libmql/util.h"

/* The aggregations are calculated for every step of the query with the series
 * that have a sample in that step. */

typedef struct {
    mql_strmap_t map;
    size_t num;       /* number of groups */
    size_t *group;    /* group of every series */
    size_t *first;    /* first series of every group */
    size_t *next;     /* next series of the same group, SIZE_MAX at the end */
    mql_signature_e mode;
    const mql_labels_t *labels;
    mql_labels_t no_labels;
} mql_agg_groups_t;

static void mql_agg_groups_destroy(mql_agg_groups_t *groups)
{
    mql_strmap_destroy(&groups->map);
    free(groups->group);
    free(groups->first);
    free(groups->next);
}

static int mql_agg_groups_init(mql_agg_groups_t *groups, mql_node_aggregate_t *agg,
                               mql_timeseries_set_t *set)
{
    memset(groups, 0, sizeof(*groups));

    switch (agg->modifier) {
    case MQL_INCLEXCL_NONE:
        groups->mode = MQL_SIGNATURE_ON;
        groups->labels = &groups->no_labels;
        break;
    case MQL_INCLEXCL_ON:
        groups->mode = MQL_SIGNATURE_ON;
        groups->labels = agg->labels != NULL ? agg->labels : &groups->no_labels;
        break;
    case MQL_INCLEXCL_IGNORING:
        /* the name of the metric is a label like the other ones */
        groups->mode = MQL_SIGNATURE_WITHOUT;
        groups->labels = agg->labels != NULL ? agg->labels : &groups->no_labels;
        break;
    }

    groups->group = mql_timeseries_set_groups(set, &groups->map, groups->mode, groups->labels);
    if (groups->group == NULL)
        return -1;

    groups->num = groups->map.used;

    groups->first = malloc((groups->num > 0 ? groups->num : 1) * sizeof(*groups->first));
    groups->next = malloc((set->num > 0 ? set->num : 1) * sizeof(*groups->next));
    if ((groups->first == NULL) || (groups->next == NULL)) {
        mql_agg_groups_destroy(groups);
        return -1;
    }

    for (size_t i = 0; i < groups->num; i++)
        groups->first[i] = SIZE_MAX;

    /* The series of every group are linked in the order of the vector */
    for (size_t i = set->num; i > 0; i--) {
        size_t n = i - 1;
        groups->next[n] = groups->first[groups->group[n]];
        groups->first[groups->group[n]] = n;
    }

    return 0;
}

/* Set the labels of the result of a group from one of its series. */
static int mql_agg_group_labels(mql_agg_groups_t *groups, mql_timeseries_t *dst,
                                const mql_timeseries_t *src)
{
    int status = 0;

    for (size_t i = 0; i < src->labels.num; i++) {
        label_pair_t *pair = &src->labels.ptr[i];
        bool found = mql_labels_has(groups->labels, pair->name);
        if ((groups->mode == MQL_SIGNATURE_ON) && !found)
            continue;
        if ((groups->mode != MQL_SIGNATURE_ON) && found)
            continue;
        status |= label_set_add(&dst->labels, true, pair->name, pair->value);
    }

    /* The name is kept like any other label: if it is in the list of on,
       or if it is not in the list of ignoring. */
    bool named = mql_labels_has(groups->labels, "__name__");
    if ((src->name != NULL) && ((groups->mode == MQL_SIGNATURE_ON) ? named : !named)) {
        dst->name = strdup(src->name);
        if (dst->name == NULL)
            status = -1;
    }

    return status;
}

static inline void kahan_add(double *sum, double *comp, double value)
{
    double t = *sum + value;
    if (isinf(t)) {
        *comp = 0.0;
    } else if (fabs(*sum) >= fabs(value)) {
        *comp += (*sum - t) + value;
    } else {
        *comp += (value - t) + *sum;
    }
    *sum = t;
}

/* sum, avg, min, max, count, group, stddev and stdvar */
static mql_value_t *mql_eval_aggregate_simple(mql_eval_ctx_t *ctx, mql_node_aggregate_t *agg,
                                              mql_value_t *value)
{
    mql_timeseries_set_t *series = &value->series;
    size_t rows = ctx->rows > 0 ? ctx->rows : 1;
    mql_agg_groups_t groups;
    double *count = NULL;
    double *aux = NULL;
    bool *incremental = NULL;
    size_t count_charged = 0;
    size_t aux_charged = 0;
    size_t incremental_charged = 0;
    bool ok = false;

    mql_value_t *rvalue = mql_value_series();
    if (rvalue == NULL) {
        mql_eval_error(ctx, "out of memory");
        return NULL;
    }

    if (mql_agg_groups_init(&groups, agg, series) != 0) {
        mql_eval_error(ctx, "out of memory");
        mql_value_free(rvalue);
        return NULL;
    }

    /* The state of every group in every step is memory of the query, like
       the values of the result: it is in its budget. */
    size_t cells = (groups.num > 0 ? groups.num : 1) * rows;
    count = mql_budget_calloc(ctx->budget, cells, sizeof(*count), &count_charged);
    aux = mql_budget_calloc(ctx->budget, cells, sizeof(*aux), &aux_charged);
    incremental = mql_budget_calloc(ctx->budget, cells, sizeof(*incremental),
                                    &incremental_charged);
    if ((count == NULL) || (aux == NULL) || (incremental == NULL))
        goto done;

    for (size_t g = 0; g < groups.num; g++) {
        mql_timeseries_t *rserie = mql_timeseries_set_add(ctx->budget, &rvalue->series,
                                                          NULL, NULL, rows);
        if (rserie == NULL)
            goto done;
        if (mql_agg_group_labels(&groups, rserie, series->ptr[groups.first[g]]) != 0)
            goto done;
    }

    for (size_t i = 0; i < series->num; i++) {
        mql_timeseries_t *serie = series->ptr[i];
        size_t g = groups.group[i];
        double *result = rvalue->series.ptr[g]->value;
        double *gcount = count + g * rows;
        double *gaux = aux + g * rows;

        for (size_t j = 0; (j < serie->num) && (j < rows); j++) {
            if (!mql_timeseries_has(serie, j))
                continue;

            double v = serie->value[j];

            gcount[j]++;
            if (gcount[j] == 1.0) {
                /* first sample of the group in this step */
                switch (agg->op) {
                case MQL_AGGREGATE_OP_STDDEV:
                case MQL_AGGREGATE_OP_STDVAR:
                    /* The mean is in the result. An infinite value produces
                       a NAN as variance. */
                    result[j] = v;
                    gaux[j] = v * (v - result[j]);
                    break;
                default:
                    result[j] = v;
                    break;
                }
                continue;
            }

            switch (agg->op) {
            case MQL_AGGREGATE_OP_SUM:
                kahan_add(&result[j], &gaux[j], v);
                break;
            case MQL_AGGREGATE_OP_AVG: {
                if (!incremental[g * rows + j]) {
                    double sum = result[j];
                    double comp = gaux[j];
                    kahan_add(&sum, &comp, v);
                    if (!isinf(sum)) {
                        result[j] = sum;
                        gaux[j] = comp;
                        break;
                    }
                    /* The sum overflows: switch to the incremental calculation
                       of the mean for the rest of samples. */
                    incremental[g * rows + j] = true;
                    result[j] = result[j] / (gcount[j] - 1);
                    gaux[j] /= gcount[j] - 1;
                }
                if (isinf(result[j])) {
                    if (isinf(v) && ((result[j] > 0) == (v > 0)))
                        break;
                    if (!isinf(v))
                        break;
                }
                double mean = result[j] + gaux[j];
                kahan_add(&result[j], &gaux[j], v / gcount[j] - mean / gcount[j]);
            }   break;
            case MQL_AGGREGATE_OP_MAX:
                /* A NAN is only the result if all the samples are NAN */
                if ((v > result[j]) || isnan(result[j]))
                    result[j] = v;
                break;
            case MQL_AGGREGATE_OP_MIN:
                if ((v < result[j]) || isnan(result[j]))
                    result[j] = v;
                break;
            case MQL_AGGREGATE_OP_STDDEV:
            case MQL_AGGREGATE_OP_STDVAR: {
                double delta = v - result[j];
                result[j] += delta / gcount[j];
                gaux[j] += delta * (v - result[j]);
            }   break;
            default:
                break;
            }
        }
    }

    for (size_t g = 0; g < groups.num; g++) {
        mql_timeseries_t *rserie = rvalue->series.ptr[g];
        double *result = rserie->value;
        double *gcount = count + g * rows;
        double *gaux = aux + g * rows;

        for (size_t j = 0; j < rows; j++) {
            /* There is a result if there are samples in the step */
            if (gcount[j] == 0.0) {
                mql_timeseries_unset(rserie, j);
                continue;
            }

            mql_bitmap_set(rserie->valid, j);

            switch (agg->op) {
            case MQL_AGGREGATE_OP_SUM:
                result[j] += gaux[j];
                break;
            case MQL_AGGREGATE_OP_AVG:
                if (incremental[g * rows + j])
                    result[j] += gaux[j];
                else
                    result[j] = (result[j] + gaux[j]) / gcount[j];
                break;
            case MQL_AGGREGATE_OP_COUNT:
                result[j] = gcount[j];
                break;
            case MQL_AGGREGATE_OP_GROUP:
                result[j] = 1;
                break;
            case MQL_AGGREGATE_OP_STDVAR:
                result[j] = gaux[j] / gcount[j];
                break;
            case MQL_AGGREGATE_OP_STDDEV:
                result[j] = sqrt(gaux[j] / gcount[j]);
                break;
            default:
                break;
            }
        }
    }

    ok = true;

done:
    mql_agg_groups_destroy(&groups);
    mql_budget_free(ctx->budget, count, count_charged);
    mql_budget_free(ctx->budget, aux, aux_charged);
    mql_budget_free(ctx->budget, incremental, incremental_charged);

    if (!ok) {
        mql_eval_error(ctx, "out of memory");
        mql_value_free(rvalue);
        return NULL;
    }

    return rvalue;
}

static mql_value_t *mql_eval_aggregate_quantile(mql_eval_ctx_t *ctx, mql_node_aggregate_t *agg,
                                                mql_value_t *param, mql_value_t *value)
{
    mql_timeseries_set_t *series = &value->series;
    size_t rows = ctx->rows > 0 ? ctx->rows : 1;
    mql_agg_groups_t groups;
    double *values = NULL;
    bool ok = false;

    mql_value_t *rvalue = mql_value_series();
    if (rvalue == NULL) {
        mql_eval_error(ctx, "out of memory");
        return NULL;
    }

    if (mql_agg_groups_init(&groups, agg, series) != 0) {
        mql_eval_error(ctx, "out of memory");
        mql_value_free(rvalue);
        return NULL;
    }

    values = malloc((series->num > 0 ? series->num : 1) * sizeof(*values));
    if (values == NULL)
        goto done;

    for (size_t g = 0; g < groups.num; g++) {
        mql_timeseries_t *rserie = mql_timeseries_set_add(ctx->budget, &rvalue->series,
                                                          NULL, NULL, rows);
        if (rserie == NULL)
            goto done;
        if (mql_agg_group_labels(&groups, rserie, series->ptr[groups.first[g]]) != 0)
            goto done;

        for (size_t j = 0; j < rows; j++) {
            size_t n = 0;
            for (size_t i = groups.first[g]; i != SIZE_MAX; i = groups.next[i]) {
                mql_timeseries_t *serie = series->ptr[i];
                if (mql_timeseries_has(serie, j))
                    values[n++] = serie->value[j];
            }
            /* the quantile is a constant */
            double q = NAN;
            if ((n > 0) && mql_value_param_at(param, j, &q))
                mql_timeseries_set(rserie, j, mql_quantile(q, n, values));
        }
    }

    ok = true;

done:
    mql_agg_groups_destroy(&groups);
    free(values);

    if (!ok) {
        mql_eval_error(ctx, "out of memory");
        mql_value_free(rvalue);
        return NULL;
    }

    return rvalue;
}

typedef struct {
    double value;
    size_t idx;
} mql_agg_rank_t;

/* The NAN are always the last ones */
static int mql_agg_rank_cmp_desc(const void *a, const void *b)
{
    const mql_agg_rank_t *ra = a;
    const mql_agg_rank_t *rb = b;

    if (isnan(ra->value) != isnan(rb->value))
        return isnan(ra->value) ? 1 : -1;
    if (ra->value > rb->value)
        return -1;
    if (ra->value < rb->value)
        return 1;
    return ra->idx < rb->idx ? -1 : (ra->idx > rb->idx ? 1 : 0);
}

static int mql_agg_rank_cmp_asc(const void *a, const void *b)
{
    const mql_agg_rank_t *ra = a;
    const mql_agg_rank_t *rb = b;

    if (isnan(ra->value) != isnan(rb->value))
        return isnan(ra->value) ? 1 : -1;
    if (ra->value < rb->value)
        return -1;
    if (ra->value > rb->value)
        return 1;
    return ra->idx < rb->idx ? -1 : (ra->idx > rb->idx ? 1 : 0);
}

/* topk and bottomk: the result has the original series with only the samples
 * that are between the k biggest (or smallest) of their group in every step. */
static mql_value_t *mql_eval_aggregate_topk(mql_eval_ctx_t *ctx, mql_node_aggregate_t *agg,
                                            mql_value_t *param, mql_value_t *value)
{
    mql_timeseries_set_t *series = &value->series;
    size_t rows = ctx->rows > 0 ? ctx->rows : 1;
    mql_agg_groups_t groups;

    if (mql_agg_groups_init(&groups, agg, series) != 0) {
        mql_eval_error(ctx, "out of memory");
        return NULL;
    }

    mql_agg_rank_t *rank = malloc((series->num > 0 ? series->num : 1) * sizeof(*rank));
    if (rank == NULL) {
        mql_agg_groups_destroy(&groups);
        mql_eval_error(ctx, "out of memory");
        return NULL;
    }

    for (size_t g = 0; g < groups.num; g++) {
        for (size_t j = 0; j < rows; j++) {
            /* k is a constant */
            double dk = NAN;
            size_t k = 0;
            if (mql_value_param_at(param, j, &dk) && !isnan(dk) && (dk >= 1.0))
                k = dk > (double)series->num ? series->num : (size_t)dk;

            size_t n = 0;
            for (size_t i = groups.first[g]; i != SIZE_MAX; i = groups.next[i]) {
                mql_timeseries_t *serie = series->ptr[i];
                if (mql_timeseries_has(serie, j)) {
                    rank[n].value = serie->value[j];
                    rank[n].idx = i;
                    n++;
                }
            }

            if (n <= k)
                continue;

            qsort(rank, n, sizeof(*rank), agg->op == MQL_AGGREGATE_OP_TOPK ? mql_agg_rank_cmp_desc
                                                                           : mql_agg_rank_cmp_asc);
            for (size_t i = k; i < n; i++)
                mql_timeseries_unset(series->ptr[rank[i].idx], j);
        }
    }

    free(rank);
    mql_agg_groups_destroy(&groups);

    mql_timeseries_set_compact(series);

    mql_value_inc_ref(value);

    return value;
}

/* count_values: a series for every different value of every group, with the
 * value in the label given as parameter and the number of samples as value. */
static mql_value_t *mql_eval_aggregate_count_values(mql_eval_ctx_t *ctx,
                                                    mql_node_aggregate_t *agg,
                                                    mql_value_t *param, mql_value_t *value)
{
    mql_timeseries_set_t *series = &value->series;
    size_t rows = ctx->rows > 0 ? ctx->rows : 1;
    const char *label = param->string;
    mql_agg_groups_t groups;
    mql_strmap_t map = {0};
    strbuf_t buf = STRBUF_CREATE;
    bool ok = false;

    if ((label == NULL) || !mql_islabel(label)) {
        mql_eval_error(ctx, "invalid label name '%s' for 'count_values'",
                            label != NULL ? label : "");
        return NULL;
    }

    /* The name of the metric is not in the labels of a series, and a value
       is not the name of a metric. */
    if (strcmp(label, "__name__") == 0) {
        mql_eval_error(ctx, "the label of 'count_values' cannot be __name__");
        return NULL;
    }

    mql_value_t *rvalue = mql_value_series();
    if (rvalue == NULL) {
        mql_eval_error(ctx, "out of memory");
        return NULL;
    }

    if (mql_agg_groups_init(&groups, agg, series) != 0) {
        mql_eval_error(ctx, "out of memory");
        mql_value_free(rvalue);
        return NULL;
    }

    for (size_t i = 0; i < series->num; i++) {
        mql_timeseries_t *serie = series->ptr[i];

        for (size_t j = 0; (j < serie->num) && (j < rows); j++) {
            if (!mql_timeseries_has(serie, j))
                continue;

            char number[DTOA_MAX];
            if (isnan(serie->value[j])) {
                snprintf(number, sizeof(number), "NaN");
            } else if (isinf(serie->value[j])) {
                snprintf(number, sizeof(number), "%s", serie->value[j] > 0 ? "+Inf" : "-Inf");
            } else {
                size_t len = dtoa(serie->value[j], number, sizeof(number));
                number[len < sizeof(number) ? len : sizeof(number) - 1] = '\0';
            }

            /* The group of the result is given by its final labels, the label
               with the value can overwrite a label of the series. */
            mql_timeseries_t labels = {0};
            int status = mql_agg_group_labels(&groups, &labels, serie);
            status |= label_set_add(&labels.labels, true, label, number);
            /* the name and all the labels */
            status |= mql_timeseries_signature(&buf, &labels, MQL_SIGNATURE_WITHOUT, NULL);
            if (status != 0) {
                free(labels.name);
                label_set_reset(&labels.labels);
                goto done;
            }

            bool isnew = false;
            size_t idx = mql_strmap_getsert(&map, buf.ptr, strbuf_len(&buf), &isnew);
            if (idx == SIZE_MAX) {
                free(labels.name);
                label_set_reset(&labels.labels);
                goto done;
            }

            if (isnew) {
                mql_timeseries_t *rserie = mql_timeseries_set_add(ctx->budget, &rvalue->series,
                                                                  labels.name, &labels.labels,
                                                                  rows);
                if (rserie == NULL) {
                    free(labels.name);
                    label_set_reset(&labels.labels);
                    goto done;
                }
            }

            free(labels.name);
            label_set_reset(&labels.labels);

            mql_timeseries_t *rserie = rvalue->series.ptr[idx];
            mql_timeseries_set(rserie, j, mql_timeseries_has(rserie, j) ? rserie->value[j] + 1 : 1);
        }
    }

    ok = true;

done:
    strbuf_destroy(&buf);
    mql_strmap_destroy(&map);
    mql_agg_groups_destroy(&groups);

    if (!ok) {
        mql_eval_error(ctx, "out of memory");
        mql_value_free(rvalue);
        return NULL;
    }

    return rvalue;
}

mql_value_t *mql_eval_aggregate(mql_eval_ctx_t *ctx, mql_node_aggregate_t *agg,
                                size_t argc, mql_value_t **argv)
{
    /* number of arguments, and how many of them are vectors */
    size_t num = 1;
    size_t vectors = 1;

    switch(agg->op) {
    case MQL_AGGREGATE_OP_AVG:
    case MQL_AGGREGATE_OP_MAX:
    case MQL_AGGREGATE_OP_MIN:
    case MQL_AGGREGATE_OP_STDDEV:
    case MQL_AGGREGATE_OP_STDVAR:
    case MQL_AGGREGATE_OP_SUM:
    case MQL_AGGREGATE_OP_COUNT:
    case MQL_AGGREGATE_OP_GROUP:
        break;
    case MQL_AGGREGATE_OP_BOTTOMK:
    case MQL_AGGREGATE_OP_QUANTILE:
    case MQL_AGGREGATE_OP_TOPK:
        num = 2;
        vectors = 2;
        break;
    case MQL_AGGREGATE_OP_COUNT_VALUES:
        num = 2;
        break;
    }

    if (!mql_eval_check_args(ctx, "aggregation", mql_aggregate_op2str(agg->op), argc, argv,
                             num, num, vectors))
        return NULL;

    switch(agg->op) {
    case MQL_AGGREGATE_OP_AVG:
    case MQL_AGGREGATE_OP_MAX:
    case MQL_AGGREGATE_OP_MIN:
    case MQL_AGGREGATE_OP_STDDEV:
    case MQL_AGGREGATE_OP_STDVAR:
    case MQL_AGGREGATE_OP_SUM:
    case MQL_AGGREGATE_OP_COUNT:
    case MQL_AGGREGATE_OP_GROUP:
        return mql_eval_aggregate_simple(ctx, agg, argv[0]);
    case MQL_AGGREGATE_OP_BOTTOMK:
    case MQL_AGGREGATE_OP_TOPK:
        /* the vector is the first argument of the function */
        return mql_eval_aggregate_topk(ctx, agg, argv[1], argv[0]);
    case MQL_AGGREGATE_OP_COUNT_VALUES:
        return mql_eval_aggregate_count_values(ctx, agg, argv[1], argv[0]);
    case MQL_AGGREGATE_OP_QUANTILE:
        return mql_eval_aggregate_quantile(ctx, agg, argv[1], argv[0]);
    }

    return NULL;
}
