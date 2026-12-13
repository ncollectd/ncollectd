/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <stdio.h>
#include "libmql/node.h"
#include "libmql/value.h"
#include "libmql/cfunction.h"
#include "libmql/source.h"
#include "libutils/time.h"

struct mql_node;
typedef struct mql_node mql_node_t;

typedef struct {
    int first_line;
    int first_column;
    int last_line;
    int last_column;
    char errmsg[256];
    mql_node_t *root;
} mql_status_t;

/* Order of the series of the result of a query.
 *
 * The value of an expression is a set of series, without order: the order is
 * not part of the query language, it is how the result is returned. */
typedef enum {
    MQL_SORT_NONE,   /* no order */
    MQL_SORT_VALUE,  /* by the value of the series in the last step of the query: the
                        series without value in that step are the last ones */
    MQL_SORT_LABELS, /* by the values of the labels of the list, in its order, and then
                        by the rest of the labels; __name__ is the name of the metric */
} mql_sort_by_e;

typedef struct {
    mql_sort_by_e by;
    bool desc;
    mql_labels_t *labels;
} mql_sort_t;

/* Parse an order:
 *   value            by value
 *   on(label, ...)   by labels
 * followed by ":desc" for the reverse order (or ":asc").
 * Returns -1 if it is not valid. The order must be freed with mql_sort_reset. */
int mql_sort_parse(const char *str, mql_sort_t *sort);

void mql_sort_reset(mql_sort_t *sort);

typedef struct mql_eval_ctx {
    /* The times of the steps, in milliseconds. They are negative in the steps
       of an expression moved by an offset to before the epoch: there nothing
       has a value, see mql_eval_before_epoch. */
    int64_t start;
    int64_t end;
    uint64_t step;
    uint64_t at_start;  /* start of the query, the time of "at start" */
    uint64_t at_end;    /* end of the query, the time of "at end" */
    uint64_t at_step;   /* step of the query, the value of step(): the step of the
                           context changes inside a range of steps */
    int64_t shift;      /* offset of the expressions that contain the one evaluated */
    uint64_t lookback;  /* lookback of the query: the sample before a range is its base
                           if it is less old than this when the range starts */
    mql_cf_e cf;        /* consolidation function of the selectors without function */
    const mql_sort_t *sort; /* order of the series of the result, or NULL */
    uint64_t rows;
    bool error;
    size_t error_buffer_size;
    char *error_buffer;
    const mql_source_t *source; /* where the selectors read their series */
    mql_budget_t *budget; /* limits of the query, its samples in memory and
                             its deadline, shared by the contexts of its
                             expressions */
} mql_eval_ctx_t;

/* Limits of a query: the length of its text in bytes and the number of steps
 * of a range query. The depth of the expression is limited by
 * MQL_NODE_MAX_DEPTH and the samples in memory by mql_max_samples(). */
#define MQL_QUERY_MAX_LENGTH 4096
#define MQL_QUERY_MAX_ROWS   1000000

/* Parse the query and check the types of its expressions, on success returns
 * 0 and the tree in status->root (free it with mql_node_free), on error
 * status->errmsg has the reason and first_line, first_column, last_line and
 * last_column the position in the query of the token or the expression that
 * is wrong (lines and columns start at 1, all zero if is not known). */
int mql_parser(const char *query, mql_status_t *status);

int mql_node_dump(mql_node_t *root, int max_depth, FILE *stream);

mql_value_t *mql_eval_node(mql_eval_ctx_t *ctx, mql_node_t *node);

/* Evaluate the query at one time, with the series of the source: the one of
 * a database is mdb_source().
 *
 * Every selector consolidates the samples of its range in one value with its
 * consolidation function: metric[<function>(<range>)]. The selectors without
 * function use cf, the default consolidation function of the query: MQL_CF_LAST
 * returns the last sample, like a query language without consolidation, and
 * other functions (MQL_CF_AVG, MQL_CF_MAX ...) are useful when the step is much
 * bigger than the interval of the series. The functions with a parameter
 * (MQL_CF_QUANTILE and MQL_CF_PREDICT_LINEAR) cannot be the default.
 *
 * The selectors without range use the step of the query, or the interval of
 * the series if it is bigger, with all the functions. The sample before a
 * range is the base of rate, increase, delta, irate, idelta, changes and
 * resets when it is less old than the lookback at the start of the range: one
 * that is exactly the lookback old is not used. With a lookback of 0
 * the default one of the source is used.
 *
 * sort is the order of the series of the result, NULL if it does not matter.
 *
 * On error returns NULL and leaves a message in errbuf (if is not NULL). */
mql_value_t *mql_eval(const mql_source_t *source, mql_node_t *node, cdtime_t ts, cdtime_t step, mql_cf_e cf,
                      cdtime_t lookback, const mql_sort_t *sort,
                      char *errbuf, size_t errbuf_size);

/* Evaluate the query from start to end: every series of the result has
 * (end - start) / step + 1 values, the first one for the time start aligned down
 * to the step, and the next ones every step. */
mql_value_t *mql_eval_range(const mql_source_t *source, mql_node_t *node, cdtime_t start, cdtime_t end,
                            cdtime_t step, mql_cf_e cf, cdtime_t lookback,
                            const mql_sort_t *sort, char *errbuf, size_t errbuf_size);

/* Same as mql_eval and mql_eval_range with the times in milliseconds
 * and without any alignment. */
mql_value_t *mql_eval_ms(const mql_source_t *source, mql_node_t *node, uint64_t ts, uint64_t step, mql_cf_e cf,
                         uint64_t lookback, const mql_sort_t *sort,
                         char *errbuf, size_t errbuf_size);

mql_value_t *mql_eval_range_ms(const mql_source_t *source, mql_node_t *node, uint64_t start, uint64_t end,
                               uint64_t step, mql_cf_e cf, uint64_t lookback,
                               const mql_sort_t *sort, char *errbuf, size_t errbuf_size);

static inline int64_t mql_eval_row_time(const mql_eval_ctx_t *ctx, size_t row)
{
    return ctx->start + (int64_t)(row * ctx->step);
}

/* There is nothing before the epoch: remove the values of the steps of the
 * vector whose time is negative. It is called by the expressions that have a
 * value without reading samples (a number, time(), absent() ...), the other
 * ones get it from their operands: an expression has no value in a step
 * before the epoch whatever it is made of. */
void mql_eval_before_epoch(const mql_eval_ctx_t *ctx, mql_value_t *value);

__attribute__((format(printf, 2, 3)))
void mql_eval_error(mql_eval_ctx_t *ctx, const char *format, ...);

/* The deadline of the budget of the query has passed: returns true with the
 * error of the query set. It reads the clock: the loops call it after
 * MQL_DEADLINE_WORK points processed, not in every step. */
bool mql_eval_expired(mql_eval_ctx_t *ctx);

/* The number and the types of the arguments of a function are checked when
 * the query is parsed, by mql_node_validate, that gives the error with its
 * position. This is only the defense of the evaluation against a tree that
 * was not validated: from min to max arguments, vectors the first "vectors"
 * ones and strings the rest. kind is "function" or "aggregation". */
bool mql_eval_check_args(mql_eval_ctx_t *ctx, const char *kind, const char *name,
                         size_t argc, mql_value_t **argv,
                         size_t min, size_t max, size_t vectors);

