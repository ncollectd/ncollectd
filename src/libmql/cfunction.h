/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* The consolidation functions: how the samples of the range of a selector,
 * or the values of a range of steps, are reduced to one value per step.
 * They are part of the language, and they are evaluated by the source of the
 * series, that has the samples, with mql_eval_cfunction. */
typedef enum {
    MQL_CF_LAST,
    MQL_CF_AVG,
    MQL_CF_MIN,
    MQL_CF_MAX,
    MQL_CF_SUM,
    MQL_CF_MAD,
    MQL_CF_STDDEV,
    MQL_CF_STDVAR,
    MQL_CF_COUNT,
    MQL_CF_PRESENT,
    MQL_CF_CHANGES,
    MQL_CF_INCREASE,
    MQL_CF_RESETS,
    MQL_CF_DERIV,
    MQL_CF_DELTA,
    MQL_CF_IDELTA,
    MQL_CF_RATE,
    MQL_CF_IRATE,
    MQL_CF_QUANTILE,       /* metric[quantile(q)(range)] */
    MQL_CF_PREDICT_LINEAR, /* metric[predict_linear(seconds)(range)] */
    MQL_CF_TIMESTAMP,      /* time in seconds of the last sample of the range */
} mql_cf_e;

/* Consolidation function with that name, returns false if there is none. */
bool mql_cfunc_get(const char *name, mql_cf_e *cfunc);

/* The consolidation function has a parameter. */
bool mql_cfunc_has_arg(mql_cf_e cfunc);

/* The consolidation function uses the last point before the window. */
bool mql_cfunc_has_base(mql_cf_e cfunc);

/* The consolidation function sorts the points of the window: it needs an
 * array to work, see mql_eval_cfunction. */
bool mql_cfunc_has_scratch(mql_cf_e cfunc);

char *mql_cfunc2str(mql_cf_e cfunc);

/* Consolidation function over the n points of the window (now - range, now].
 * prev_val and prev_ts are the last point before the window, if has_prev:
 * the storage only gives it if it is less old than the lookback when the
 * window starts.
 * scratch is an array of the caller with room for the n points, where the
 * functions that sort them work (see mql_cfunc_has_scratch): it is allocated
 * once for all the windows of a series, and its memory is of the caller, that
 * knows what to do if there is none. The other functions do not use it, it
 * can be NULL.
 * Returns false if there is no result for the window. */
bool mql_eval_cfunction(mql_cf_e cfunc, double arg, bool has_prev, double prev_val,
                        uint64_t prev_ts, size_t n, const double *val, const uint64_t *ts,
                        double *scratch, uint64_t now, double *result);
