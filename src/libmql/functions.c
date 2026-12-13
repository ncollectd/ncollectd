// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include <regex.h>
#include <errno.h>

#include "libmql/mql.h"
#include "libmql/node.h"
#include "libmql/functions.h"
#include "libmql/util.h"

/* The functions return a new value or one of their arguments with the
 * reference count incremented, the caller frees the arguments. */

typedef enum {
    CALL_DAYS_IN_MONTH,
    CALL_DAY_OF_MONTH,
    CALL_DAY_OF_WEEK,
    CALL_DAY_OF_YEAR,
    CALL_HOUR,
    CALL_MINUTE,
    CALL_MONTH,
    CALL_YEAR,
} call_date_e;

/* Longest time of a date, in seconds before or after the epoch: the same
 * limit of the durations and of the times of a query. */
#define MQL_DATE_MAX ((double)(MQL_DURATION_MAX / 1000))

static double get_date(call_date_e call, double timestamp)
{
    if (!isfinite(timestamp))
        return NAN;

    /* The second where the time is: the conversion of a number that does
       not fit in a time_t is undefined. */
    double seconds = floor(timestamp);
    if ((seconds < -MQL_DATE_MAX) || (seconds > MQL_DATE_MAX))
        return NAN;
    if ((sizeof(time_t) < sizeof(int64_t)) &&
        ((seconds < (double)INT32_MIN) || (seconds > (double)INT32_MAX)))
        return NAN;

    time_t ts = (time_t)seconds;
    struct tm tm = {0};
    if (gmtime_r(&ts, &tm) == NULL)
        return NAN;

    double tvalue = 0.0;
    switch(call) {
    case CALL_DAYS_IN_MONTH:
        switch(tm.tm_mon) {
        case 1: {
            int year =  tm.tm_year + 1900;
            tvalue = (((year % 4 == 0) && (year % 100 != 0)) || (year % 400 == 0)) ?  29 : 28;
        }   break;
        case 0:
        case 2:
        case 4:
        case 6:
        case 7:
        case 9:
        case 11:
            tvalue = 31;
            break;
        default:
            tvalue = 30;
            break;
        }
        break;
    case CALL_DAY_OF_MONTH:
        tvalue = tm.tm_mday;
        break;
    case CALL_DAY_OF_WEEK:
        tvalue = tm.tm_wday;
        break;
    case CALL_DAY_OF_YEAR:
        tvalue = tm.tm_yday + 1;
        break;
    case CALL_HOUR:
        tvalue = tm.tm_hour;
        break;
    case CALL_MINUTE:
        tvalue = tm.tm_min;
        break;
    case CALL_MONTH:
        tvalue = tm.tm_mon + 1;
        break;
    case CALL_YEAR:
        tvalue = tm.tm_year + 1900;
        break;
    }

    return tvalue;
}

static inline double mql_row_seconds(mql_eval_ctx_t *ctx, size_t row)
{
    return (double)mql_eval_row_time(ctx, row) / 1000.0;
}

/* The functions of dates have one argument, a vector: its values are times in
 * seconds since the epoch. There is no form without arguments: the date of
 * the time of every step is the one of time(), like in year(time()). */
static mql_value_t *mql_eval_date_vector(mql_eval_ctx_t *ctx, size_t argc, mql_value_t **argv,
                                         char *name, call_date_e call)
{
    if (!mql_eval_check_args(ctx, "function", name, argc, argv, 1, 1, 1))
        return NULL;

    mql_value_t *value = argv[0];

    mql_value_inc_ref(value);
    mql_timeseries_set_t *set = &value->series;
    for (size_t i = 0; i < set->num; i++) {
        mql_timeseries_t *serie = set->ptr[i];
        for (size_t j = 0; j < serie->num; j++) {
            if (mql_timeseries_has(serie, j))
                serie->value[j] = get_date(call, serie->value[j]);
        }
    }

    return value;
}

static mql_value_t *mql_eval_double_vector(mql_eval_ctx_t *ctx, char *name,
                                           size_t argc, mql_value_t **argv, double (*call)(double))
{
    if (!mql_eval_check_args(ctx, "function", name, argc, argv, 1, 1, 1))
        return NULL;

    mql_value_t *value = argv[0];

    mql_value_inc_ref(value);
    mql_timeseries_set_t *set = &value->series;
    for (size_t i = 0; i < set->num; i++) {
        mql_timeseries_t *serie = set->ptr[i];
        for (size_t j = 0; j < serie->num; j++) {
            if (mql_timeseries_has(serie, j))
                serie->value[j] = call(serie->value[j]);
        }
    }

    return value;
}

static mql_value_t *mql_eval_round(mql_eval_ctx_t *ctx, size_t argc, mql_value_t **argv)
{
    if (!mql_eval_check_args(ctx, "function", "round", argc, argv, 1, 2, 2))
        return NULL;

    mql_value_t *value = argv[0];
    mql_value_inc_ref(value);

    mql_timeseries_set_t *set = &value->series;
    for (size_t i = 0; i < set->num; i++) {
        mql_timeseries_t *serie = set->ptr[i];
        for (size_t j = 0; j < serie->num; j++) {
            if (!mql_timeseries_has(serie, j))
                continue;
            /* Ties are solved rounding up */
            double to_nearest = 1.0;
            if ((argc == 2) && !mql_value_param_at(argv[1], j, &to_nearest)) {
                mql_timeseries_unset(serie, j);
                continue;
            }
            double inverse = 1.0 / to_nearest;
            serie->value[j] = floor(serie->value[j] * inverse + 0.5) / inverse;
        }
    }

    return value;
}

typedef struct {
    double upper_bound;
    double count;
} mql_bucket_t;

static int mql_bucket_cmp(const void *a, const void *b)
{
    const mql_bucket_t *ba = a;
    const mql_bucket_t *bb = b;

    if (ba->upper_bound < bb->upper_bound)
        return -1;
    if (ba->upper_bound > bb->upper_bound)
        return 1;
    return 0;
}

/* Quantile of a histogram of cumulative buckets, the buckets are modified. */
static double mql_bucket_quantile(double q, size_t n, mql_bucket_t *buckets)
{
    if (isnan(q))
        return NAN;
    if (q < 0)
        return -INFINITY;
    if (q > 1)
        return INFINITY;
    if (n < 2)
        return NAN;

    qsort(buckets, n, sizeof(*buckets), mql_bucket_cmp);

    /* The highest bound must be +Inf */
    if (!(isinf(buckets[n-1].upper_bound) && (buckets[n-1].upper_bound > 0)))
        return NAN;

    /* Merge the buckets with the same upper bound */
    size_t last = 0;
    for (size_t i = 1; i < n; i++) {
        if (buckets[i].upper_bound == buckets[last].upper_bound) {
            buckets[last].count += buckets[i].count;
        } else {
            last++;
            buckets[last] = buckets[i];
        }
    }
    n = last + 1;

    if (n < 2)
        return NAN;

    /* The counters of the buckets must be monotonic */
    for (size_t i = 1; i < n; i++) {
        if (buckets[i].count < buckets[i-1].count)
            buckets[i].count = buckets[i-1].count;
    }

    double observations = buckets[n-1].count;
    if (observations == 0)
        return NAN;

    double rank = q * observations;

    /* The first bucket that has the rank. The buckets without observations
       do not have it: the quantile 0, whose rank is 0, is the lower limit of
       the first bucket with observations, not a division of 0 by the 0
       observations of an empty first bucket. */
    size_t b = 0;
    while ((b < (n - 1)) && ((buckets[b].count < rank) || (buckets[b].count == 0)))
        b++;

    if (b == (n - 1))
        return buckets[n-2].upper_bound;
    if ((b == 0) && (buckets[0].upper_bound <= 0))
        return buckets[0].upper_bound;

    double bucket_start = 0.0;
    double bucket_end = buckets[b].upper_bound;
    double count = buckets[b].count;
    if (b > 0) {
        bucket_start = buckets[b-1].upper_bound;
        count -= buckets[b-1].count;
        rank -= buckets[b-1].count;
    }

    return bucket_start + (bucket_end - bucket_start) * (rank / count);
}

static mql_value_t *mql_eval_histogram_quantile(mql_eval_ctx_t *ctx, size_t argc,
                                                mql_value_t **argv)
{
    /* histogram_quantile(vector, quantile) */
    if (!mql_eval_check_args(ctx, "function", "histogram_quantile", argc, argv, 2, 2, 2))
        return NULL;

    mql_timeseries_set_t *series = &argv[0]->series;
    size_t rows = ctx->rows > 0 ? ctx->rows : 1;

    char *le_label[] = { "le" };
    mql_labels_t le_labels = { .labels = le_label, .num = 1 };

    mql_strmap_t map = {0};
    size_t *group = NULL;
    size_t *head = NULL;  /* first series of every histogram */
    size_t *next = NULL;  /* next series of the same histogram, SIZE_MAX at the end */
    double *upper_bound = NULL;
    mql_bucket_t *buckets = NULL;
    bool ok = false;

    mql_value_t *rvalue = mql_value_series();
    if (rvalue == NULL) {
        mql_eval_error(ctx, "out of memory");
        return NULL;
    }

    size_t num = series->num > 0 ? series->num : 1;
    upper_bound = malloc(num * sizeof(*upper_bound));
    buckets = malloc(num * sizeof(*buckets));
    group = mql_timeseries_set_groups(series, &map, MQL_SIGNATURE_WITHOUT, &le_labels);
    if ((upper_bound == NULL) || (buckets == NULL) || (group == NULL))
        goto done;

    head = malloc((map.used > 0 ? map.used : 1) * sizeof(*head));
    next = malloc(num * sizeof(*next));
    if ((head == NULL) || (next == NULL))
        goto done;

    for (size_t g = 0; g < map.used; g++)
        head[g] = SIZE_MAX;

    /* The series of every histogram are linked in the order of the vector */
    for (size_t i = series->num; i > 0; i--) {
        size_t n = i - 1;
        next[n] = head[group[n]];
        head[group[n]] = n;
    }

    /* The series without a valid "le" label are ignored */
    for (size_t i = 0; i < series->num; i++) {
        upper_bound[i] = NAN;
        label_pair_t *pair = label_set_read(series->ptr[i]->labels, "le");
        if (pair == NULL)
            continue;
        char *end = NULL;
        double le = strtod(pair->value, &end);
        if ((end == pair->value) || (*end != '\0'))
            continue;
        upper_bound[i] = le;
    }

    for (size_t g = 0; g < map.used; g++) {
        mql_timeseries_t *rserie = NULL;

        for (size_t j = 0; j < rows; j++) {
            size_t n = 0;
            mql_timeseries_t *first = NULL;
            for (size_t i = head[g]; i != SIZE_MAX; i = next[i]) {
                if (isnan(upper_bound[i]))
                    continue;
                mql_timeseries_t *serie = series->ptr[i];
                if (!mql_timeseries_has(serie, j))
                    continue;
                if (first == NULL)
                    first = serie;
                buckets[n].upper_bound = upper_bound[i];
                buckets[n].count = serie->value[j];
                n++;
            }

            if (n == 0)
                continue;

            /* the quantile is a constant */
            double q = NAN;
            if (!mql_value_param_at(argv[1], j, &q))
                continue;

            /* An invalid histogram has a NAN as result */
            double result = mql_bucket_quantile(q, n, buckets);

            if (rserie == NULL) {
                rserie = mql_timeseries_set_add(ctx->budget, &rvalue->series, first->name,
                                                &first->labels, rows);
                if (rserie == NULL)
                    goto done;
                if (label_set_add(&rserie->labels, true, "le", NULL) != 0)
                    goto done;
            }

            mql_timeseries_set(rserie, j, result);
        }
    }

    ok = true;

done:
    mql_strmap_destroy(&map);
    free(group);
    free(head);
    free(next);
    free(upper_bound);
    free(buckets);

    if (!ok) {
        mql_eval_error(ctx, "out of memory");
        mql_value_free(rvalue);
        return NULL;
    }

    return rvalue;
}

static const char *mql_timeseries_label(const mql_timeseries_t *ts, const char *name)
{
    if (strcmp(name, "__name__") == 0)
        return ts->name != NULL ? ts->name : "";

    label_pair_t *pair = label_set_read(ts->labels, name);
    if (pair == NULL)
        return "";

    return pair->value;
}

/* Set a label of the series, __name__ is the name of the metric. Returns 0,
 * -1 if there is no memory or EINVAL if the value is not a valid name of a
 * metric: the series is not changed. */
static int mql_timeseries_set_label(mql_timeseries_t *ts, const char *name, const char *value)
{
    if (strcmp(name, "__name__") == 0) {
        char *dname = NULL;
        if ((value != NULL) && (value[0] != '\0')) {
            if (!mql_ismetric(value))
                return EINVAL;
            dname = strdup(value);
            if (dname == NULL)
                return -1;
        }
        free(ts->name);
        ts->name = dname;
        return 0;
    }

    /* An empty value removes the label */
    if ((value == NULL) || (value[0] == '\0')) {
        if (label_set_read(ts->labels, name) == NULL)
            return 0;
    }

    return label_set_add(&ts->labels, true, name, value);
}

/* The error of mql_timeseries_set_label: value is the one that was not set. */
static void mql_eval_label_error(mql_eval_ctx_t *ctx, int status, const char *func,
                                 const char *value)
{
    if (status == EINVAL)
        mql_eval_error(ctx, "invalid metric name '%.64s' for '%s': " MQL_METRIC_NAME_RULE,
                            value != NULL ? value : "", func);
    else
        mql_eval_error(ctx, "out of memory");
}

/* Expand the references to groups of the regular expression: $1, ${1} and $$.
 * pmatch[0] is the whole match, that is all the value, and pmatch[N] the
 * group N. */
static int mql_regex_expand(strbuf_t *buf, const char *replacement, const char *str,
                            size_t nmatch, regmatch_t *pmatch)
{
    int status = 0;
    mql_group_ref_t ref = {0};

    while (mql_group_ref_next(&replacement, &ref)) {
        if (!ref.reference) {
            status |= strbuf_putstrn(buf, ref.start, ref.len);
            continue;
        }

        /* the references are checked when the query is parsed */
        if (!ref.numeric)
            continue;

        size_t n = ref.group;
        if ((n >= nmatch) || (pmatch[n].rm_so < 0))
            continue;

        /* An empty group has nothing to write: the buffer has no memory until
           something is written in it, and writing nothing there is an error. */
        size_t len = (size_t)(pmatch[n].rm_eo - pmatch[n].rm_so);
        if (len > 0)
            status |= strbuf_putstrn(buf, str + pmatch[n].rm_so, len);
    }

    return status;
}

/* label_replace(vector, dst, replacement, src, regex): the regular expression
 * is compiled in the node when the query is parsed. */
static mql_value_t *mql_eval_label_replace(mql_eval_ctx_t *ctx, const mql_node_call_t *call,
                                           size_t argc, mql_value_t **argv)
{
    if (!mql_eval_check_args(ctx, "function", "label_replace", argc, argv, 5, 5, 1))
        return NULL;

    const char *dst = argv[1]->string;
    const char *replacement = argv[2]->string;
    const char *src = argv[3]->string;

    if (!mql_islabel(dst)) {
        mql_eval_error(ctx, "invalid label name '%s' for 'label_replace'", dst);
        return NULL;
    }

    const regex_t *regex = call->regex;
    if (regex == NULL) {
        mql_eval_error(ctx, "invalid regular expression '%s' for 'label_replace'",
                            argv[4]->string);
        return NULL;
    }

    size_t nmatch = regex->re_nsub + 1;
    regmatch_t *pmatch = calloc(nmatch, sizeof(*pmatch));
    if (pmatch == NULL) {
        mql_eval_error(ctx, "out of memory");
        return NULL;
    }

    mql_value_t *value = argv[0];
    strbuf_t buf = STRBUF_CREATE;
    int status = 0;

    mql_timeseries_set_t *set = &value->series;
    for (size_t i = 0; i < set->num; i++) {
        mql_timeseries_t *serie = set->ptr[i];
        const char *src_value = mql_timeseries_label(serie, src);

        if (!mql_regex_match(regex, src_value, nmatch, pmatch))
            continue;

        strbuf_reset(&buf);
        /* src_value can be freed when the label is set */
        if (mql_regex_expand(&buf, replacement, src_value, nmatch, pmatch) != 0) {
            status = -1;
        } else {
            status = mql_timeseries_set_label(serie, dst, buf.ptr != NULL ? buf.ptr : "");
            /* the replacement is not the name of a metric: with its value */
            if (status == EINVAL)
                mql_eval_label_error(ctx, status, "label_replace", buf.ptr);
        }
        if (status != 0)
            break;
    }

    strbuf_destroy(&buf);
    free(pmatch);

    /* the series that now have the same labels are pieces of one series */
    if ((status == 0) && (mql_timeseries_set_merge(set, NULL) != 0))
        status = -1;

    if (status != 0) {
        mql_eval_error(ctx, "out of memory");
        return NULL;
    }

    mql_value_inc_ref(value);

    return value;
}

/* label_set(vector, "label", "value"): set a label of all the series, an
 * empty value removes it. The name of the metric is the label __name__. */
static mql_value_t *mql_eval_label_set(mql_eval_ctx_t *ctx, size_t argc, mql_value_t **argv)
{
    if (!mql_eval_check_args(ctx, "function", "label_set", argc, argv, 3, 3, 1))
        return NULL;

    const char *dst = argv[1]->string;
    if (!mql_islabel(dst)) {
        mql_eval_error(ctx, "invalid label name '%s' for 'label_set'", dst);
        return NULL;
    }

    mql_value_t *value = argv[0];
    mql_timeseries_set_t *set = &value->series;
    for (size_t i = 0; i < set->num; i++) {
        /* the name of a metric is checked when the query is parsed */
        int status = mql_timeseries_set_label(set->ptr[i], dst, argv[2]->string);
        if (status != 0) {
            mql_eval_label_error(ctx, status, "label_set", argv[2]->string);
            return NULL;
        }
    }

    /* the series that now have the same labels are pieces of one series */
    if (mql_timeseries_set_merge(set, NULL) != 0) {
        mql_eval_error(ctx, "out of memory");
        return NULL;
    }

    mql_value_inc_ref(value);

    return value;
}

static mql_value_t *mql_eval_label_join(mql_eval_ctx_t *ctx, size_t argc, mql_value_t **argv)
{
    if (!mql_eval_check_args(ctx, "function", "label_join", argc, argv, 4, MQL_ARGS_MAX, 1))
        return NULL;

    const char *dst = argv[1]->string;
    const char *separator = argv[2]->string;

    if (!mql_islabel(dst)) {
        mql_eval_error(ctx, "invalid label name '%s' for 'label_join'", dst);
        return NULL;
    }

    mql_value_t *value = argv[0];
    strbuf_t buf = STRBUF_CREATE;
    int status = 0;

    mql_timeseries_set_t *set = &value->series;
    for (size_t i = 0; i < set->num; i++) {
        mql_timeseries_t *serie = set->ptr[i];

        strbuf_reset(&buf);
        for (size_t k = 3; k < argc; k++) {
            const char *src_value = mql_timeseries_label(serie, argv[k]->string);
            if ((k > 3) && (separator[0] != '\0'))
                status |= strbuf_putstr(&buf, separator);
            if (src_value[0] != '\0')
                status |= strbuf_putstr(&buf, src_value);
        }

        if (status == 0) {
            status = mql_timeseries_set_label(serie, dst, buf.ptr != NULL ? buf.ptr : "");
            /* the labels joined are not the name of a metric: with its value */
            if (status == EINVAL)
                mql_eval_label_error(ctx, status, "label_join", buf.ptr);
        }
        if (status != 0)
            break;
    }

    strbuf_destroy(&buf);

    /* the series that now have the same labels are pieces of one series */
    if ((status == 0) && (mql_timeseries_set_merge(set, NULL) != 0))
        status = -1;

    if (status != 0) {
        mql_eval_error(ctx, "out of memory");
        return NULL;
    }

    mql_value_inc_ref(value);

    return value;
}

static inline double sgn (double val)
{
    if (val < 0)
        return -1;
    if (val > 0)
        return 1;
    return val;
}

/* Time of every step in seconds */
static mql_value_t *mql_eval_time(mql_eval_ctx_t *ctx, size_t argc,
                                  mql_value_t **argv)
{
    if (!mql_eval_check_args(ctx, "function", "time", argc, argv, 0, 0, 0))
        return NULL;

    /* a series without labels with the time of every step */
    mql_value_t *value = mql_value_number(ctx->budget, 0, ctx->rows);
    if (value == NULL) {
        mql_eval_error(ctx, "out of memory");
        return NULL;
    }

    mql_timeseries_t *serie = value->series.ptr[0];
    for (size_t i = 0; i < serie->num; i++)
        serie->value[i] = mql_row_seconds(ctx, i);

    /* there is no time before the epoch */
    mql_eval_before_epoch(ctx, value);

    return value;
}

static inline double deg (double val)
{
    return val * (180.0/M_PI);
}

static mql_value_t *mql_eval_pi(mql_eval_ctx_t *ctx, size_t argc,
                                mql_value_t **argv)
{
    if (!mql_eval_check_args(ctx, "function", "pi", argc, argv, 0, 0, 0))
        return NULL;

    mql_value_t *value = mql_value_number(ctx->budget, M_PI, ctx->rows);
    if (value == NULL) {
        mql_eval_error(ctx, "out of memory");
        return NULL;
    }

    mql_eval_before_epoch(ctx, value);

    return value;
}

/* max_of(a, b) and min_of(a, b): the bigger and the smaller of two numbers
 * in every step. The arguments are vectors with one series without labels,
 * checked when the query is parsed: there is a result in the steps where
 * both have a value, a series without labels and without name. */
static mql_value_t *mql_eval_of(mql_eval_ctx_t *ctx, const char *name, bool max,
                                size_t argc, mql_value_t **argv)
{
    if (!mql_eval_check_args(ctx, "function", name, argc, argv, 2, 2, 2))
        return NULL;

    mql_value_t *value = mql_value_number(ctx->budget, NAN, ctx->rows);
    if (value == NULL) {
        mql_eval_error(ctx, "out of memory");
        return NULL;
    }

    mql_timeseries_t *serie = value->series.ptr[0];
    for (size_t j = 0; j < serie->num; j++) {
        double a = NAN;
        double b = NAN;
        if (mql_value_param_at(argv[0], j, &a) && mql_value_param_at(argv[1], j, &b))
            serie->value[j] = max ? mql_max_of(a, b) : mql_min_of(a, b);
        else
            mql_timeseries_unset(serie, j);
    }

    return value;
}

/* The start, the end, the step and the range of the query in seconds: the
 * same value in all the steps, also inside an expression evaluated in
 * another time. */
static mql_value_t *mql_eval_query_time(mql_eval_ctx_t *ctx, const char *name, uint64_t time,
                                        size_t argc, mql_value_t **argv)
{
    if (!mql_eval_check_args(ctx, "function", name, argc, argv, 0, 0, 0))
        return NULL;

    mql_value_t *value = mql_value_number(ctx->budget, (double)time / 1000.0, ctx->rows);
    if (value == NULL) {
        mql_eval_error(ctx, "out of memory");
        return NULL;
    }

    mql_eval_before_epoch(ctx, value);

    return value;
}

static inline double rad (double val)
{
    return val * (M_PI/180.0);
}

mql_value_t *mql_eval_function(mql_eval_ctx_t *ctx, const mql_node_call_t *call,
                               size_t argc, mql_value_t **argv)
{
    switch(call->func) {
    case MQL_FUNC_ABS:
        return mql_eval_double_vector(ctx, "abs", argc, argv, fabs);
    case MQL_FUNC_CEIL:
        return mql_eval_double_vector(ctx, "ceil", argc, argv, ceil);
    case MQL_FUNC_CLAMP:
    case MQL_FUNC_CLAMP_MAX:
    case MQL_FUNC_CLAMP_MIN:
        /* evaluated by mql_eval_node */
        break;
    case MQL_FUNC_DAYS_IN_MONTH:
        return mql_eval_date_vector(ctx, argc, argv, "days_in_month", CALL_DAYS_IN_MONTH);
    case MQL_FUNC_DAY_OF_MONTH:
        return mql_eval_date_vector(ctx, argc, argv, "day_of_month", CALL_DAY_OF_MONTH);
    case MQL_FUNC_DAY_OF_WEEK:
        return mql_eval_date_vector(ctx, argc, argv, "day_of_week", CALL_DAY_OF_WEEK);
    case MQL_FUNC_DAY_OF_YEAR:
        return mql_eval_date_vector(ctx, argc, argv, "day_of_year", CALL_DAY_OF_YEAR);
    case MQL_FUNC_EXP:
        return mql_eval_double_vector(ctx, "exp", argc, argv, exp);
    case MQL_FUNC_FLOOR:
        return mql_eval_double_vector(ctx, "floor", argc, argv, floor);
    case MQL_FUNC_HISTOGRAM_QUANTILE:
        return mql_eval_histogram_quantile(ctx, argc, argv);
    case MQL_FUNC_HOUR:
        return mql_eval_date_vector(ctx, argc, argv, "hour", CALL_HOUR);
    case MQL_FUNC_LABEL_REPLACE:
        return mql_eval_label_replace(ctx, call, argc, argv);
    case MQL_FUNC_LABEL_JOIN:
        return mql_eval_label_join(ctx, argc, argv);
    case MQL_FUNC_LABEL_SET:
        return mql_eval_label_set(ctx, argc, argv);
    case MQL_FUNC_PROJECT:
    case MQL_FUNC_SHIFT:
    case MQL_FUNC_LABEL_COPY:
    case MQL_FUNC_ABSENT:
    case MQL_FUNC_FILL:
        /* evaluated by mql_eval_node */
        break;
    case MQL_FUNC_LN:
        return mql_eval_double_vector(ctx, "ln", argc, argv, log);
    case MQL_FUNC_LOG10:
        return mql_eval_double_vector(ctx, "log10", argc, argv, log10);
    case MQL_FUNC_LOG2:
        return mql_eval_double_vector(ctx, "log2", argc, argv, log2);
    case MQL_FUNC_MINUTE:
        return mql_eval_date_vector(ctx, argc, argv, "minute", CALL_MINUTE);
    case MQL_FUNC_MONTH:
        return mql_eval_date_vector(ctx, argc, argv, "month", CALL_MONTH);
    case MQL_FUNC_ROUND:
        return mql_eval_round(ctx, argc, argv);
    case MQL_FUNC_SGN:
        return mql_eval_double_vector(ctx, "sgn", argc, argv, sgn);
    case MQL_FUNC_SQRT:
        return mql_eval_double_vector(ctx, "sqrt", argc, argv, sqrt);
    case MQL_FUNC_TIME:
        return mql_eval_time(ctx, argc, argv);
    case MQL_FUNC_YEAR:
        return mql_eval_date_vector(ctx, argc, argv, "year", CALL_YEAR);
    case MQL_FUNC_ACOS:
        return mql_eval_double_vector(ctx, "acos", argc, argv, acos);
    case MQL_FUNC_ACOSH:
        return mql_eval_double_vector(ctx, "acosh", argc, argv, acosh);
    case MQL_FUNC_ASIN:
        return mql_eval_double_vector(ctx, "asin", argc, argv, asin);
    case MQL_FUNC_ASINH:
        return mql_eval_double_vector(ctx, "asinh", argc, argv, asinh);
    case MQL_FUNC_ATAN:
        return mql_eval_double_vector(ctx, "atan", argc, argv, atan);
    case MQL_FUNC_ATANH:
        return mql_eval_double_vector(ctx, "atanh", argc, argv, atanh);
    case MQL_FUNC_COS:
        return mql_eval_double_vector(ctx, "cos", argc, argv, cos);
    case MQL_FUNC_COSH:
        return mql_eval_double_vector(ctx, "cosh", argc, argv, cosh);
    case MQL_FUNC_SIN:
        return mql_eval_double_vector(ctx, "sin", argc, argv, sin);
    case MQL_FUNC_SINH:
        return mql_eval_double_vector(ctx, "sinh", argc, argv, sinh);
    case MQL_FUNC_TAN:
        return mql_eval_double_vector(ctx, "tan", argc, argv, tan);
    case MQL_FUNC_TANH:
        return mql_eval_double_vector(ctx, "tanh", argc, argv, tanh);
    case MQL_FUNC_DEG:
        return mql_eval_double_vector(ctx, "deg", argc, argv, deg);
    case MQL_FUNC_PI:
        return mql_eval_pi(ctx, argc, argv);
    case MQL_FUNC_START:
        return mql_eval_query_time(ctx, "start", ctx->at_start, argc, argv);
    case MQL_FUNC_END:
        return mql_eval_query_time(ctx, "end", ctx->at_end, argc, argv);
    case MQL_FUNC_STEP:
        return mql_eval_query_time(ctx, "step", ctx->at_step, argc, argv);
    case MQL_FUNC_RANGE:
        return mql_eval_query_time(ctx, "range", ctx->at_end - ctx->at_start, argc, argv);
    case MQL_FUNC_MAX_OF:
        return mql_eval_of(ctx, "max_of", true, argc, argv);
    case MQL_FUNC_MIN_OF:
        return mql_eval_of(ctx, "min_of", false, argc, argv);
    case MQL_FUNC_RAD:
        return mql_eval_double_vector(ctx, "rad", argc, argv, rad);
    case MQL_FUNC_ATAN2:
    case MQL_FUNC_MOVING:
        /* evaluated by mql_eval_node */
        break;
    }

    return NULL;
}

const mql_function_t * mql_function_get (char *identifier)
{
    size_t len = strlen(identifier);

    const struct mql_function_table *entry = mql_function_table_get_key(identifier, len);
    if (entry == NULL)
        return NULL;

    return &entry->function;
}
