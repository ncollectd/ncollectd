// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmql/mql.h"

#include <math.h>

/* Consolidation functions.
 *
 * Every function receives the n points of the window (time - range, time],
 * sorted by time, and the last point before the window if there is one and
 * is not too old (see mdb_memory_fetch_range): it is the value that the series
 * had when the window starts, the base of rate, increase, delta, irate and
 * idelta.
 * An empty window never produces a value, a NAN is a value like any other. */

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

static double cf_avg(size_t n, const double *val)
{
    double sum = val[0];
    double comp = 0.0;
    size_t i = 1;

    for (; i < n; i++) {
        double nsum = sum;
        double ncomp = comp;
        kahan_add(&nsum, &ncomp, val[i]);
        if (isinf(nsum))
            break;
        sum = nsum;
        comp = ncomp;
    }

    if (i == n)
        return (sum + comp) / (double)n;

    /* The sum overflows: calculate the mean incrementally. */
    double mean = sum / (double)i;
    comp /= (double)i;

    for (; i < n; i++) {
        double count = (double)(i + 1);
        if (isinf(mean)) {
            if (isinf(val[i]) && ((mean > 0) == (val[i] > 0)))
                continue;
            if (!isinf(val[i]) && !isnan(val[i]))
                continue;
        }
        double current = mean + comp;
        kahan_add(&mean, &comp, val[i] / count - current / count);
    }

    return mean + comp;
}

static double cf_sum(size_t n, const double *val)
{
    double sum = 0.0;
    double comp = 0.0;

    for (size_t i = 0; i < n; i++)
        kahan_add(&sum, &comp, val[i]);

    return sum + comp;
}

static double cf_min(size_t n, const double *val)
{
    double min = val[0];

    for (size_t i = 1; i < n; i++) {
        if ((val[i] < min) || isnan(min))
            min = val[i];
    }

    return min;
}

static double cf_max(size_t n, const double *val)
{
    double max = val[0];

    for (size_t i = 1; i < n; i++) {
        if ((val[i] > max) || isnan(max))
            max = val[i];
    }

    return max;
}

static double cf_stdvar(size_t n, const double *val)
{
    double count = 0.0;
    double mean = 0.0;
    double aux = 0.0;

    for (size_t i = 0; i < n; i++) {
        count++;
        double delta = val[i] - mean;
        mean += delta / count;
        aux += delta * (val[i] - mean);
    }

    return aux / count;
}

static int cf_double_cmp(const void *a, const void *b)
{
    double da = *(const double *)a;
    double db = *(const double *)b;

    if (isnan(da))
        return isnan(db) ? 0 : -1;
    if (isnan(db))
        return 1;
    if (da < db)
        return -1;
    if (da > db)
        return 1;
    return 0;
}

/* Quantile of the values using linear interpolation, the values are sorted in
 * place. The NAN are not values to order: the quantile is the one of the
 * other values, and a NAN is only the result if all of them are NAN, like in
 * the minimum and the maximum. Then the quantile 0 is the minimum and the
 * quantile 1 the maximum. */
double mql_quantile(double q, size_t n, double *val)
{
    if ((n == 0) || isnan(q))
        return NAN;
    if (q < 0)
        return -INFINITY;
    if (q > 1)
        return INFINITY;

    /* the values that are numbers, at the start of the array */
    size_t numbers = 0;
    for (size_t i = 0; i < n; i++) {
        if (!isnan(val[i]))
            val[numbers++] = val[i];
    }
    if (numbers == 0)
        return NAN;
    n = numbers;

    qsort(val, n, sizeof(*val), cf_double_cmp);

    double rank = q * ((double)n - 1.0);
    size_t lower = (size_t)fmax(0, floor(rank));
    size_t upper = (size_t)fmin((double)n - 1.0, (double)lower + 1.0);
    double weight = rank - floor(rank);

    /* The quantile is one of the values: there is nothing to interpolate, and
       the product of an infinite next value by a weight of zero is a NAN. */
    if (weight == 0.0)
        return val[lower];

    return val[lower] * (1.0 - weight) + val[upper] * weight;
}

/* The points are sorted in sval, an array of the caller with room for them:
   the points of the window are not changed. */
static double cf_quantile(double q, size_t n, const double *val, double *sval)
{
    memcpy(sval, val, n * sizeof(*sval));

    return mql_quantile(q, n, sval);
}

/* Median absolute deviation, sval is used like in cf_quantile. */
static double cf_mad(size_t n, const double *val, double *sval)
{
    memcpy(sval, val, n * sizeof(*sval));
    double median = mql_quantile(0.5, n, sval);

    for (size_t i = 0; i < n; i++)
        sval[i] = fabs(val[i] - median);

    return mql_quantile(0.5, n, sval);
}

/* Number of times that the value changes, counting from the last point before
 * the window. If there is no previous point the first point in the window is
 * the base. Returns false if there are not enough points. */
static bool cf_changes(double prev_val, bool has_prev, size_t n, const double *val,
                       double *result)
{
    size_t start = 0;
    double last = prev_val;

    if (!has_prev) {
        if (n < 2)
            return false;
        last = val[0];
        start = 1;
    }

    double changes = 0;

    for (size_t i = start; i < n; i++) {
        if ((val[i] != last) && !(isnan(val[i]) && isnan(last)))
            changes++;
        last = val[i];
    }

    *result = changes;

    return true;
}

/* The value of a counter decreases because it starts again from zero.
 * A small decrease, of less than an eighth of the previous value, is a
 * partial reset: the counter lost a part of its value and continues from the
 * new one, like the sum of the counters of several processes when one of them
 * starts again. It is not a reset. The storage does not keep the points out
 * of order nor the duplicated ones: they are not the reason of a decrease. */
static inline bool counter_reset(double prev, double val)
{
    double diff = val - prev;

    return (diff < 0) && ((-diff * 8) >= prev);
}

/* Increment between two consecutive values of a counter. A partial reset is
 * not counted, and the next increment is counted from its value: the
 * increment of 100, 99, 101 is 2. */
static inline double counter_delta(double prev, double val)
{
    double diff = val - prev;
    if (diff < 0)
        return counter_reset(prev, val) ? val : 0;
    return diff;
}

/* Number of resets of the counter, the ones that increase counts, since the
 * last point before the window. If there is no previous point the first point
 * in the window is the base. Returns false if there are not enough points. */
static bool cf_resets(double prev_val, bool has_prev, size_t n, const double *val,
                      double *result)
{
    size_t start = 0;
    double last = prev_val;

    if (!has_prev) {
        if (n < 2)
            return false;
        last = val[0];
        start = 1;
    }

    double resets = 0;

    for (size_t i = start; i < n; i++) {
        if (counter_reset(last, val[i]))
            resets++;
        last = val[i];
    }

    *result = resets;

    return true;
}

/* Increase of the counter since the last point before the window.
 * If there is no previous point the first point in the window is the base.
 * Returns false if there are not enough points. */
static bool cf_increase(double prev_val, bool has_prev, uint64_t prev_ts,
                        size_t n, const double *val, const uint64_t *ts,
                        double *increase, uint64_t *base_ts)
{
    size_t start = 0;
    double last = prev_val;
    *base_ts = prev_ts;

    if (!has_prev) {
        if (n < 2)
            return false;
        last = val[0];
        *base_ts = ts[0];
        start = 1;
    }

    double sum = 0.0;

    for (size_t i = start; i < n; i++) {
        sum += counter_delta(last, val[i]);
        last = val[i];
    }

    *increase = sum;

    return true;
}

/* Increase per second: the increase divided by the time between the base and
 * the last point of the window, where it happened, not by the range. It is
 * the slope between points that exist, without extrapolation: the rate of a
 * series that stops does not decrease while its last point is in the window. */
static bool cf_rate(double prev_val, bool has_prev, uint64_t prev_ts,
                    size_t n, const double *val, const uint64_t *ts, double *result)
{
    uint64_t base_ts = 0;
    double increase = 0.0;

    if (!cf_increase(prev_val, has_prev, prev_ts, n, val, ts, &increase, &base_ts))
        return false;

    if (ts[n-1] <= base_ts)
        return false;

    *result = increase / (((double)(ts[n-1] - base_ts)) / 1000.0);

    return true;
}

static bool cf_delta(double prev_val, bool has_prev, size_t n, const double *val, double *result)
{
    if (!has_prev) {
        if (n < 2)
            return false;
        *result = val[n-1] - val[0];
        return true;
    }

    *result = val[n-1] - prev_val;

    return true;
}

static bool cf_irate(double prev_val, bool has_prev, uint64_t prev_ts,
                     size_t n, const double *val, const uint64_t *ts, double *result)
{
    if (n >= 2) {
        prev_val = val[n-2];
        prev_ts = ts[n-2];
    } else if (!has_prev) {
        return false;
    }

    if (ts[n-1] <= prev_ts)
        return false;

    *result = counter_delta(prev_val, val[n-1]) / (((double)(ts[n-1] - prev_ts)) / 1000.0);

    return true;
}

static bool cf_idelta(double prev_val, bool has_prev, size_t n, const double *val, double *result)
{
    if (n >= 2) {
        *result = val[n-1] - val[n-2];
        return true;
    }

    if (!has_prev)
        return false;

    *result = val[n-1] - prev_val;

    return true;
}

/* Least squares linear regression, the intercept is calculated for intercept_ts.
 * Returns false if there are less than two points. */
static bool linear_regression(size_t n, const double *val, const uint64_t *ts,
                              uint64_t intercept_ts, double *slope, double *intercept)
{
    if (n < 2)
        return false;

    double sum_x = 0.0;
    double sum_y = 0.0;
    double sum_xy = 0.0;
    double sum_x2 = 0.0;
    bool constant = true;

    for (size_t i = 0; i < n; i++) {
        if ((i > 0) && (val[i] != val[0]))
            constant = false;
        double x = ((double)ts[i] - (double)intercept_ts) / 1000.0;
        sum_x += x;
        sum_y += val[i];
        sum_xy += x * val[i];
        sum_x2 += x * x;
    }

    if (constant) {
        if (isinf(val[0])) {
            *slope = NAN;
            *intercept = NAN;
        } else {
            *slope = 0.0;
            *intercept = val[0];
        }
        return true;
    }

    double dn = (double)n;
    double cov_xy = sum_xy - sum_x * sum_y / dn;
    double var_x = sum_x2 - sum_x * sum_x / dn;

    *slope = cov_xy / var_x;
    *intercept = sum_y / dn - *slope * sum_x / dn;

    return true;
}

static bool cf_deriv(size_t n, const double *val, const uint64_t *ts, double *result)
{
    double slope = 0.0;
    double intercept = 0.0;

    /* The first point is used as intercept time to avoid precision problems. */
    if (!linear_regression(n, val, ts, ts[0], &slope, &intercept))
        return false;

    *result = slope;

    return true;
}

static bool cf_predict_linear(double duration, size_t n, const double *val,
                              const uint64_t *ts, uint64_t now, double *result)
{
    double slope = 0.0;
    double intercept = 0.0;

    if (!linear_regression(n, val, ts, now, &slope, &intercept))
        return false;

    *result = slope * duration + intercept;

    return true;
}

bool mql_eval_cfunction(mql_cf_e cfunc, double arg, bool has_prev, double prev_val,
                        uint64_t prev_ts, size_t n, const double *val, const uint64_t *ts,
                        double *scratch, uint64_t now, double *result)
{
    *result = NAN;

    if ((n == 0) || (val == NULL) || (ts == NULL))
        return false;

    /* the caller gives the array of the functions that need it */
    if (mql_cfunc_has_scratch(cfunc) && (scratch == NULL))
        return false;

    switch(cfunc) {
    case MQL_CF_LAST:
        *result = val[n-1];
        return true;
    case MQL_CF_AVG:
        *result = cf_avg(n, val);
        return true;
    case MQL_CF_MIN:
        *result = cf_min(n, val);
        return true;
    case MQL_CF_MAX:
        *result = cf_max(n, val);
        return true;
    case MQL_CF_SUM:
        *result = cf_sum(n, val);
        return true;
    case MQL_CF_MAD:
        *result = cf_mad(n, val, scratch);
        return true;
    case MQL_CF_STDDEV:
        *result = sqrt(cf_stdvar(n, val));
        return true;
    case MQL_CF_STDVAR:
        *result = cf_stdvar(n, val);
        return true;
    case MQL_CF_COUNT:
        *result = (double)n;
        return true;
    case MQL_CF_PRESENT:
        *result = 1;
        return true;
    case MQL_CF_CHANGES:
        return cf_changes(prev_val, has_prev, n, val, result);
    case MQL_CF_INCREASE: {
        uint64_t base_ts = 0;
        return cf_increase(prev_val, has_prev, prev_ts, n, val, ts, result, &base_ts);
    }
    case MQL_CF_RESETS:
        return cf_resets(prev_val, has_prev, n, val, result);
    case MQL_CF_DERIV:
        return cf_deriv(n, val, ts, result);
    case MQL_CF_DELTA:
        return cf_delta(prev_val, has_prev, n, val, result);
    case MQL_CF_IDELTA:
        return cf_idelta(prev_val, has_prev, n, val, result);
    case MQL_CF_RATE:
        return cf_rate(prev_val, has_prev, prev_ts, n, val, ts, result);
    case MQL_CF_IRATE:
        return cf_irate(prev_val, has_prev, prev_ts, n, val, ts, result);
    case MQL_CF_QUANTILE:
        *result = cf_quantile(arg, n, val, scratch);
        return true;
    case MQL_CF_TIMESTAMP:
        *result = (double)ts[n-1] / 1000.0;
        return true;
    case MQL_CF_PREDICT_LINEAR:
        return cf_predict_linear(arg, n, val, ts, now, result);
    }

    return false;
}
