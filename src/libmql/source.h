/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <stdint.h>

#include "libmetric/metric_match.h"
#include "libmql/cfunction.h"
#include "libmql/value.h"

/* The source of the series of a query: where the selectors read them.
 * The language does not know how the series are stored, a database gives its
 * source to mql_eval (see mdb_source). */

/* Default lookback and maximum time of the evaluation of a query, in
 * milliseconds, of a source that does not say its own ones. */
#define MQL_DEFAULT_LOOKBACK      (5 * 60 * 1000)
#define MQL_DEFAULT_QUERY_TIMEOUT (30 * 1000)

/* What a selector reads: the series that match, with one value per step from
 * start to end (both included, in milliseconds): the result of the
 * consolidation function cf over the samples in (time - range, time].
 * cfarg is the parameter of the consolidation functions that have one.
 * With range 0 the range is the step, or the interval of every series if it
 * is bigger: the source is who knows it.
 * The last sample before the range is the base of some consolidation
 * functions (see mql_cfunc_has_base) when it is less old than lookback at
 * the start of the range, 0 for no limit. */
typedef struct {
    mql_cf_e cf;
    double cfarg;
    const metric_match_t *match;
    uint64_t range;
    uint64_t lookback;
    uint64_t start;
    uint64_t end;
    uint64_t step;
} mql_fetch_t;

typedef struct mql_source {
    /* Passed to the functions of the source */
    void *data;

    /* The series of a selector. The steps that have a result are set in the
     * bitmap "valid" of every series, and the series are allocated with the
     * budget of the query (it can be NULL), that also has its deadline.
     * The matchers are evaluated with mql_match_value and the consolidation
     * functions with mql_eval_cfunction.
     * If it returns NULL the reason is left in error (if it is not NULL):
     * ERANGE if a series has no range (the range, the step and the interval
     * of the series are 0), ENOMEM if there is no memory or the budget does
     * not have enough samples, ENOTSUP if the storage cannot be read, EIO if
     * the search of the series fails, ETIMEDOUT if the deadline passes,
     * EFBIG if the query would read more bytes of the files of the source
     * than the ones that it allows, and EINVAL if the arguments are not
     * valid. A series that cannot be read is
     * an error, it is never returned without samples. */
    mql_timeseries_set_t *(*fetch)(void *data, mql_budget_t *budget, const mql_fetch_t *fetch,
                                   int *error);

    /* Lookback of the queries that do not say their own one, in milliseconds.
     * NULL for MQL_DEFAULT_LOOKBACK. */
    uint64_t (*lookback)(void *data);

    /* Maximum time of the evaluation of a query, in milliseconds.
     * NULL for MQL_DEFAULT_QUERY_TIMEOUT. */
    uint64_t (*query_timeout)(void *data);
} mql_source_t;
