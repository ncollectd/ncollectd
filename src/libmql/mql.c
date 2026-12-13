// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <string.h>
#include <stdio.h>

#define YYSTYPE MQL_YYSTYPE
#define YYLTYPE MQL_YYLTYPE

#include "libmql/mql.h"
#include "libmql/node.h"
#include "libmql/value.h"
#include "libmql/util.h"
#include "libmql/parser.h"
#include "libmql/scanner.h"

int mql_parser(const char *query, mql_status_t *status)
{
    yyscan_t scanner;
    YY_BUFFER_STATE buffer;

    if ((query == NULL) || (status == NULL))
        return -1;

    status->root = NULL;
    status->errmsg[0] = '\0';
    status->first_line = 0;
    status->first_column = 0;
    status->last_line = 0;
    status->last_column = 0;

    if (strlen(query) > MQL_QUERY_MAX_LENGTH) {
        snprintf(status->errmsg, sizeof(status->errmsg),
                 "the query is longer than %d bytes", MQL_QUERY_MAX_LENGTH);
        return -1;
    }

    mql_scanner_pos_t pos = { .line = 1, .column = 1 };

    if (mql_yylex_init_extra(&pos, &scanner) != 0) {
        snprintf(status->errmsg, sizeof(status->errmsg), "out of memory");
        return -1;
    }

    buffer = mql_yy_scan_string(query, scanner);

    int ret = mql_yyparse(scanner, status);

    mql_yy_delete_buffer(buffer, scanner);
    mql_yylex_destroy(scanner);

    if ((ret != 0) || (status->root == NULL)) {
        if (status->errmsg[0] == '\0')
            snprintf(status->errmsg, sizeof(status->errmsg), "syntax error");
        mql_node_free(status->root);
        status->root = NULL;
        return -1;
    }

    mql_location_t loc = {0};
    if (mql_node_validate(status->root, status->errmsg, sizeof(status->errmsg), &loc) != 0) {
        status->first_line = loc.first_line;
        status->first_column = loc.first_column;
        status->last_line = loc.last_line;
        status->last_column = loc.last_column;
        mql_node_free(status->root);
        status->root = NULL;
        return -1;
    }

    return  0;
}

void mql_sort_reset(mql_sort_t *sort)
{
    if (sort == NULL)
        return;

    mql_labels_free(sort->labels);
    memset(sort, 0, sizeof(*sort));
}

int mql_sort_parse(const char *str, mql_sort_t *sort)
{
    if ((str == NULL) || (sort == NULL))
        return -1;

    memset(sort, 0, sizeof(*sort));

    char buffer[1024];
    size_t len = strlen(str);
    if (len >= sizeof(buffer))
        return -1;
    memcpy(buffer, str, len + 1);

    /* the direction */
    char *colon = strrchr(buffer, ':');
    if (colon != NULL) {
        char *dir = colon + 1;
        while (*dir == ' ')
            dir++;
        if (strcmp(dir, "desc") == 0)
            sort->desc = true;
        else if (strcmp(dir, "asc") != 0)
            return -1;
        *colon = '\0';
    }

    char *ptr = buffer;
    while (*ptr == ' ')
        ptr++;
    len = strlen(ptr);
    while ((len > 0) && (ptr[len - 1] == ' '))
        ptr[--len] = '\0';

    if (strcmp(ptr, "value") == 0) {
        sort->by = MQL_SORT_VALUE;
        return 0;
    }

    if (strncmp(ptr, "on", 2) != 0)
        return -1;
    ptr += 2;
    while (*ptr == ' ')
        ptr++;
    len = strlen(ptr);
    if ((len < 2) || (ptr[0] != '(') || (ptr[len - 1] != ')'))
        return -1;
    ptr[len - 1] = '\0';
    ptr++;

    sort->by = MQL_SORT_LABELS;

    while (true) {
        char *comma = strchr(ptr, ',');
        if (comma != NULL)
            *comma = '\0';

        while (*ptr == ' ')
            ptr++;
        len = strlen(ptr);
        while ((len > 0) && (ptr[len - 1] == ' '))
            ptr[--len] = '\0';

        if (len > 0) {
            if (!mql_islabel(ptr)) {
                mql_sort_reset(sort);
                return -1;
            }
            sort->labels = mql_labels_append(sort->labels, ptr);
            if (sort->labels == NULL) {
                mql_sort_reset(sort);
                return -1;
            }
        } else if (comma != NULL) {
            mql_sort_reset(sort);
            return -1;
        }

        if (comma == NULL)
            break;
        ptr = comma + 1;
    }

    return 0;
}

/* The name and the labels of a series as they are written in a query,
 * name{label="value", ...}, to say it in an error. */
static int mql_timeseries_name(strbuf_t *buf, const mql_timeseries_t *ts)
{
    int status = 0;

    if (ts->name != NULL)
        status |= strbuf_putstr(buf, ts->name);
    status |= strbuf_putchar(buf, '{');
    for (size_t i = 0; i < ts->labels.num; i++) {
        if (i > 0)
            status |= strbuf_putchar(buf, ',');
        status |= strbuf_putstr(buf, ts->labels.ptr[i].name);
        status |= strbuf_putstr(buf, "=\"");
        status |= strbuf_putstr(buf, ts->labels.ptr[i].value);
        status |= strbuf_putchar(buf, '"');
    }
    status |= strbuf_putchar(buf, '}');

    return status;
}

/* The result cannot have two samples for the same step in series with
 * the same name and labels. */
static int mql_eval_check_duplicates(mql_eval_ctx_t *ctx, mql_timeseries_set_t *set)
{
    bool duplicates = false;

    if (mql_timeseries_set_merge(set, &duplicates) != 0) {
        mql_eval_error(ctx, "out of memory");
        return -1;
    }

    if (duplicates) {
        /* Say which series and when: the error depends on the data, the same
           query is valid in the steps where only one of them has a value. */
        size_t first = 0;
        size_t second = 0;
        size_t row = 0;
        strbuf_t buf = STRBUF_CREATE;
        if (mql_timeseries_set_overlap(set, &first, &second, &row) &&
            (mql_timeseries_name(&buf, set->ptr[first]) == 0))
            mql_eval_error(ctx, "vector cannot contain metrics with the same labelset: two "
                                "series have a value in the step of the time %.15g, %s",
                                (double)mql_eval_row_time(ctx, row) / 1000.0, buf.ptr);
        else
            mql_eval_error(ctx, "vector cannot contain metrics with the same labelset");
        strbuf_destroy(&buf);
        return -1;
    }

    return 0;
}

/* Clean the result of the evaluation:
 * - the series without values are removed.
 */
static mql_value_t *mql_eval_result(mql_eval_ctx_t *ctx, mql_value_t *value)
{
    /* The budget is of the evaluation that ends here, the result has to be
       out of it before returning. */
    mql_budget_t *budget = ctx->budget;
    ctx->budget = NULL;

    /* An allocation refused by the budget is reported by the code that failed
       as out of memory: tell the real reason. */
    if (mql_budget_exhausted(budget)) {
        mql_value_free(value);
        ctx->error = true;
        if ((ctx->error_buffer != NULL) && (ctx->error_buffer_size > 0))
            snprintf(ctx->error_buffer, ctx->error_buffer_size,
                     "the query needs more than %zu samples in memory",
                     budget != NULL ? budget->limit : mql_max_samples());
        return NULL;
    }

    mql_value_budget_detach(value);

    if (ctx->error) {
        mql_value_free(value);
        return NULL;
    }

    if (value == NULL) {
        mql_eval_error(ctx, "evaluation failed");
        return NULL;
    }

    if (value->kind == MQL_VALUE_SERIES) {
        mql_timeseries_set_compact(&value->series);
        if (mql_eval_check_duplicates(ctx, &value->series) != 0) {
            mql_value_free(value);
            return NULL;
        }

        /* The order of the series is not part of the value of the expression */
        int status = 0;
        if ((ctx->sort != NULL) && (ctx->sort->by == MQL_SORT_VALUE))
            status = mql_timeseries_set_sort_by_value(&value->series, ctx->sort->desc);
        else if ((ctx->sort != NULL) && (ctx->sort->by == MQL_SORT_LABELS))
            status = mql_timeseries_set_sort_by_labels(&value->series, ctx->sort->labels,
                                                       ctx->sort->desc);
        if (status != 0) {
            mql_eval_error(ctx, "out of memory");
            mql_value_free(value);
            return NULL;
        }
    }

    return value;
}

/* The functions with a parameter cannot be the default of the selectors */
static int mql_eval_check_cf(mql_eval_ctx_t *ctx)
{
    const char *name = mql_cfunc2str(ctx->cf);

    if (name == NULL) {
        mql_eval_error(ctx, "unknown default consolidation function");
        return -1;
    }

    if (mql_cfunc_has_arg(ctx->cf)) {
        mql_eval_error(ctx, "'%s' cannot be the default consolidation function: "
                            "it needs a parameter", name);
        return -1;
    }

    return 0;
}

/* The values of the source, or the defaults if it does not have them. */
static uint64_t mql_source_lookback(const mql_source_t *source)
{
    uint64_t lookback = (source->lookback != NULL) ? source->lookback(source->data) : 0;
    return lookback > 0 ? lookback : MQL_DEFAULT_LOOKBACK;
}

static uint64_t mql_source_query_timeout(const mql_source_t *source)
{
    uint64_t timeout = (source->query_timeout != NULL) ? source->query_timeout(source->data) : 0;
    return timeout > 0 ? timeout : MQL_DEFAULT_QUERY_TIMEOUT;
}

mql_value_t *mql_eval_ms(const mql_source_t *source, mql_node_t *node, uint64_t ts, uint64_t step, mql_cf_e cf,
                         uint64_t lookback, const mql_sort_t *sort,
                         char *errbuf, size_t errbuf_size)
{
    if ((errbuf != NULL) && (errbuf_size > 0))
        errbuf[0] = '\0';

    mql_eval_ctx_t ctx = {
        .start = (int64_t)ts,
        .end = (int64_t)ts,
        .step = step,
        .rows = 1,
        .cf = cf,
        .sort = sort,
        .error_buffer = errbuf,
        .error_buffer_size = errbuf_size,
        .source = source,
    };

    if ((source == NULL) || (source->fetch == NULL) || (node == NULL)) {
        mql_eval_error(&ctx, "missing source of series or query");
        return NULL;
    }

    /* the lookback is read only once: it is the same in all the query */
    ctx.lookback = lookback > 0 ? lookback : mql_source_lookback(source);

    if (mql_eval_check_cf(&ctx) != 0)
        return NULL;

    ctx.at_start = (uint64_t)ctx.start;
    ctx.at_end = (uint64_t)ctx.end;
    ctx.at_step = ctx.step;

    mql_budget_t budget;
    mql_budget_init(&budget);
    /* the time of the evaluation starts now */
    mql_budget_set_timeout(&budget, mql_source_query_timeout(source));
    ctx.budget = &budget;

    return mql_eval_result(&ctx, mql_eval_node(&ctx, node));
}

mql_value_t *mql_eval_range_ms(const mql_source_t *source, mql_node_t *node, uint64_t start, uint64_t end,
                               uint64_t step, mql_cf_e cf, uint64_t lookback,
                               const mql_sort_t *sort, char *errbuf, size_t errbuf_size)
{
    if ((errbuf != NULL) && (errbuf_size > 0))
        errbuf[0] = '\0';

    mql_eval_ctx_t ctx = {
        .start = (int64_t)start,
        .end = (int64_t)end,
        .step = step,
        .rows = 1,
        .cf = cf,
        .sort = sort,
        .error_buffer = errbuf,
        .error_buffer_size = errbuf_size,
        .source = source,
    };

    if ((source == NULL) || (source->fetch == NULL) || (node == NULL)) {
        mql_eval_error(&ctx, "missing source of series or query");
        return NULL;
    }

    /* the lookback is read only once: it is the same in all the query */
    ctx.lookback = lookback > 0 ? lookback : mql_source_lookback(source);

    if (mql_eval_check_cf(&ctx) != 0)
        return NULL;

    if (step == 0) {
        mql_eval_error(&ctx, "the step of the query cannot be zero");
        return NULL;
    }

    if (end < start) {
        mql_eval_error(&ctx, "the end of the query is before the start");
        return NULL;
    }

    if (((end - start) / step) >= MQL_QUERY_MAX_ROWS) {
        mql_eval_error(&ctx, "the query has more than %d steps", MQL_QUERY_MAX_ROWS);
        return NULL;
    }

    ctx.rows = (end - start) / step + 1;
    ctx.end = (int64_t)(start + (ctx.rows - 1) * step);

    ctx.at_start = (uint64_t)ctx.start;
    ctx.at_end = (uint64_t)ctx.end;
    ctx.at_step = ctx.step;

    mql_budget_t budget;
    mql_budget_init(&budget);
    /* the time of the evaluation starts now */
    mql_budget_set_timeout(&budget, mql_source_query_timeout(source));
    ctx.budget = &budget;

    return mql_eval_result(&ctx, mql_eval_node(&ctx, node));
}

mql_value_t *mql_eval(const mql_source_t *source, mql_node_t *node, cdtime_t ts, cdtime_t step, mql_cf_e cf,
                      cdtime_t lookback, const mql_sort_t *sort,
                      char *errbuf, size_t errbuf_size)
{
    return mql_eval_ms(source, node, CDTIME_T_TO_MS(ts), CDTIME_T_TO_MS(step), cf,
                       CDTIME_T_TO_MS(lookback), sort, errbuf, errbuf_size);
}

mql_value_t *mql_eval_range(const mql_source_t *source, mql_node_t *node, cdtime_t start, cdtime_t end,
                            cdtime_t step, mql_cf_e cf, cdtime_t lookback,
                            const mql_sort_t *sort, char *errbuf, size_t errbuf_size)
{
    uint64_t start_ms = CDTIME_T_TO_MS(start);
    uint64_t end_ms = CDTIME_T_TO_MS(end);
    uint64_t step_ms = CDTIME_T_TO_MS(step);

    /* Align the range of the query with the step */
    if (step_ms > 0) {
        start_ms -= start_ms % step_ms;
        if ((end_ms % step_ms) != 0)
            end_ms += step_ms - end_ms % step_ms;
    }

    return mql_eval_range_ms(source, node, start_ms, end_ms, step_ms, cf,
                             CDTIME_T_TO_MS(lookback), sort, errbuf, errbuf_size);
}

void mql_eval_before_epoch(const mql_eval_ctx_t *ctx, mql_value_t *value)
{
    if ((ctx == NULL) || (value == NULL) || (value->kind != MQL_VALUE_SERIES))
        return;

    if (ctx->start >= 0)
        return;

    for (size_t i = 0; i < value->series.num; i++) {
        mql_timeseries_t *serie = value->series.ptr[i];
        if (serie == NULL)
            continue;
        for (size_t j = 0; (j < serie->num) && (mql_eval_row_time(ctx, j) < 0); j++)
            mql_timeseries_unset(serie, j);
    }
}

bool mql_eval_expired(mql_eval_ctx_t *ctx)
{
    if ((ctx == NULL) || !mql_budget_expired(ctx->budget))
        return false;

    mql_eval_error(ctx, "the query took more than %g seconds",
                        (double)ctx->budget->timeout / 1000.0);

    return true;
}

bool mql_eval_check_args(mql_eval_ctx_t *ctx, const char *kind, const char *name,
                         size_t argc, mql_value_t **argv,
                         size_t min, size_t max, size_t vectors)
{
    bool valid = (argc >= min) && (argc <= max);

    for (size_t i = 0; valid && (i < argc); i++) {
        mql_value_e expected = i < vectors ? MQL_VALUE_SERIES : MQL_VALUE_STRING;
        valid = (argv[i] != NULL) && (argv[i]->kind == expected);
    }

    if (!valid)
        mql_eval_error(ctx, "invalid arguments for %s '%s'", kind, name);

    return valid;
}

__attribute__((format(printf, 2, 3)))
void mql_eval_error(mql_eval_ctx_t *ctx, const char *format, ...)
{
    if (ctx == NULL)
        return;

    /* Keep the first error */
    if (ctx->error)
        return;

    ctx->error = true;

    if ((ctx->error_buffer != NULL) && (ctx->error_buffer_size > 0)) {
        va_list ap;
        va_start(ap, format);
        vsnprintf(ctx->error_buffer, ctx->error_buffer_size, format, ap);
        va_end(ap);
    }
}
