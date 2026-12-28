// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Runner for the query language tests.
 *
 * The test files use the format of the PromQL tests of Prometheus:
 *
 *   load <interval>
 *     <series> <values>
 *     ...
 *
 *   clear
 *
 *   eval instant at <time> <expr>
 *     <series> <value>
 *     ...
 *
 *   eval range from <start> to <end> step <step> <expr>
 *     <series> <values>
 *     ...
 *
 *   sort <order>                               order of the result of the next eval:
 *                                              "value" or "on(label, ...)", followed
 *                                              by ":desc" for the reverse order
 *   eval_ordered instant at <time> <expr>      the order of the series is checked
 *   eval_fail instant at <time> <expr>         the query must fail
 *     error <text>                             the error message must contain the text
 *     at <line>:<column>-<line>:<column>       position of the error in the query,
 *                                              from its first to its last character
 *
 * The values are numbers separated by spaces, '_' for a missing sample or
 * an expansion 'a+bxn' (a, a+b, a+2b ... n+1 values), 'a-bxn', 'axn' and '_xn'.
 * A result with only a number is a series without labels with that value in
 * all the steps, the result of an expression made only of numbers.
 *
 * In the results a NaN is a value and '_' is a step without sample, a series
 * without any sample is not expected in the result.
 *
 *   lookback <duration>                        set the lookback of the queries
 *                                              for the rest of the file
 *
 *   consolidation <function>                   set the default consolidation function of
 *                                              the selectors for the rest of the file
 *
 *   timeout <duration>                         set the maximum time of the evaluation
 *                                              of a query for the rest of the file
 *
 *   max_samples <number>                       set the maximum number of samples that a
 *                                              query can have in memory, 0 for the default
 *
 * Instant queries are evaluated with a step of 5 minutes, that is the range
 * of the consolidation functions without an explicit range. */

#include "ncollectd.h"
#include "libutils/common.h"
#include "libutils/strbuf.h"
#include "libmdb/mdb.h"
#include "libmql/mql.h"
#include "libmql/util.h"

#include <math.h>
#include <ctype.h>

#define TEST_INSTANT_STEP   (5 * 60 * 1000)
#define TEST_MEMORY_POINTS  16384
#define TEST_EPSILON        1e-6

typedef enum {
    EVAL_OK,
    EVAL_ORDERED,
    EVAL_FAIL,
} eval_mode_e;

typedef struct {
    char *name;
    label_set_t labels;
    size_t num;
    double *values;
    bool *missing;       /* the value is a missing sample: '_' */
    bool matched;
} test_series_t;

typedef struct {
    const char *file;
    int line;            /* line of the eval */
    eval_mode_e mode;
    bool range;
    uint64_t start;
    uint64_t end;
    uint64_t step;
    char *expr;
    bool has_number;
    double number;       /* a result that is only a number: a series without labels */
    size_t num;
    test_series_t *series;
    char *error;         /* text expected in the error of a query that must fail */
    bool has_loc;        /* the position of the error is checked */
    int loc[4];          /* first line, first column, last line, last column */
} test_eval_t;

static mql_cf_e default_cf = MQL_CF_LAST;
static uint64_t query_lookback; /* 0 is the default lookback of the database */
static uint64_t query_timeout;  /* 0 is the default timeout of the database */
static mql_sort_t query_sort;   /* order of the result of the next eval */
static int test_count;
static int test_failed;
static bool verbose;

static char *trim(char *str)
{
    while (isspace((unsigned char)*str))
        str++;

    size_t len = strlen(str);
    while ((len > 0) && isspace((unsigned char)str[len - 1]))
        str[--len] = '\0';

    return str;
}

/* Split the next word of the string */
static char *next_word(char **str)
{
    char *start = *str;
    while (isspace((unsigned char)*start))
        start++;

    if (*start == '\0') {
        *str = start;
        return NULL;
    }

    char *end = start;
    while ((*end != '\0') && !isspace((unsigned char)*end))
        end++;

    if (*end != '\0')
        *(end++) = '\0';

    *str = end;

    return start;
}

static int parse_time(const char *str, uint64_t *ms)
{
    char *end = NULL;
    double seconds = strtod(str, &end);
    if ((end != str) && (*end == '\0')) {
        if (seconds < 0)
            return -1;
        *ms = (uint64_t)llround(seconds * 1000.0);
        return 0;
    }

    int64_t duration = 0;
    if (mql_parse_duration(str, &duration) != 0)
        return -1;

    *ms = (uint64_t)duration;

    return 0;
}

static int parse_number(const char *str, size_t len, double *number)
{
    char buffer[64];
    if ((len == 0) || (len >= sizeof(buffer)))
        return -1;

    memcpy(buffer, str, len);
    buffer[len] = '\0';

    char *end = NULL;
    *number = strtod(buffer, &end);
    if ((end == buffer) || (*end != '\0'))
        return -1;

    return 0;
}

static int values_append(test_series_t *series, double value, bool missing)
{
    double *tmp = realloc(series->values, (series->num + 1) * sizeof(*tmp));
    if (tmp == NULL)
        return -1;
    series->values = tmp;

    bool *mtmp = realloc(series->missing, (series->num + 1) * sizeof(*mtmp));
    if (mtmp == NULL)
        return -1;
    series->missing = mtmp;

    series->values[series->num] = value;
    series->missing[series->num] = missing;
    series->num++;

    return 0;
}

/* Parse a sequence of values: numbers, '_' and expansions */
static int parse_values(char *str, test_series_t *series)
{
    char *item = NULL;

    while ((item = next_word(&str)) != NULL) {
        size_t len = strlen(item);
        char *x = NULL;

        /* Hexadecimal numbers are not used in the values */
        if (strcasecmp(item, "inf") && strcasecmp(item, "+inf") && strcasecmp(item, "-inf"))
            x = strchr(item, 'x');

        if (x == NULL) {
            double value = NAN;
            bool missing = strcmp(item, "_") == 0;
            if (!missing) {
                if (parse_number(item, len, &value) != 0)
                    return -1;
            }
            if (values_append(series, value, missing) != 0)
                return -1;
            continue;
        }

        char *end = NULL;
        long count = strtol(x + 1, &end, 10);
        if ((end == (x + 1)) || (*end != '\0') || (count < 0))
            return -1;

        size_t left = (size_t)(x - item);
        double base = NAN;
        double inc = 0.0;

        if ((left == 1) && (item[0] == '_')) {
            /* '_xN' are N missing samples */
            for (long i = 0; i < count; i++) {
                if (values_append(series, NAN, true) != 0)
                    return -1;
            }
            continue;
        }

        /* Find the sign of the increment: the last sign that is not an exponent */
        size_t sign = 0;
        for (size_t i = left; i > 1; i--) {
            char c = item[i - 1];
            if (((c == '+') || (c == '-')) && (tolower((unsigned char)item[i - 2]) != 'e')) {
                sign = i - 1;
                break;
            }
        }

        if (sign > 0) {
            if (parse_number(item, sign, &base) != 0)
                return -1;
            if (parse_number(item + sign, left - sign, &inc) != 0)
                return -1;
        } else {
            if (parse_number(item, left, &base) != 0)
                return -1;
        }

        for (long i = 0; i <= count; i++) {
            if (values_append(series, base + inc * (double)i, false) != 0)
                return -1;
        }
    }

    return 0;
}

/* Parse "name{label="value",...} values" */
static int parse_series(char *line, test_series_t *series)
{
    memset(series, 0, sizeof(*series));

    char *ptr = line;
    char *start = ptr;
    while ((*ptr != '\0') && (*ptr != '{') && !isspace((unsigned char)*ptr))
        ptr++;

    if (ptr != start) {
        series->name = sstrndup(start, (size_t)(ptr - start));
        if (series->name == NULL)
            return -1;
    }

    if (*ptr == '{') {
        ptr++;
        while (true) {
            while (isspace((unsigned char)*ptr) || (*ptr == ','))
                ptr++;
            if (*ptr == '}') {
                ptr++;
                break;
            }

            start = ptr;
            while (isalnum((unsigned char)*ptr) || (*ptr == '_'))
                ptr++;
            if (ptr == start)
                return -1;
            char *name = sstrndup(start, (size_t)(ptr - start));

            while (isspace((unsigned char)*ptr))
                ptr++;
            if (*ptr != '=') {
                free(name);
                return -1;
            }
            ptr++;
            while (isspace((unsigned char)*ptr))
                ptr++;

            char quote = *ptr;
            if ((quote != '"') && (quote != '\'')) {
                free(name);
                return -1;
            }
            ptr++;

            strbuf_t buf = STRBUF_CREATE;
            while ((*ptr != '\0') && (*ptr != quote)) {
                if ((*ptr == '\\') && (ptr[1] != '\0'))
                    ptr++;
                strbuf_putchar(&buf, *ptr);
                ptr++;
            }
            if (*ptr != quote) {
                free(name);
                strbuf_destroy(&buf);
                return -1;
            }
            ptr++;

            if (strcmp(name, "__name__") == 0) {
                free(series->name);
                series->name = buf.ptr != NULL ? strdup(buf.ptr) : NULL;
            } else {
                label_set_add(&series->labels, true, name, buf.ptr != NULL ? buf.ptr : "");
            }

            free(name);
            strbuf_destroy(&buf);
        }
    }

    if ((series->name == NULL) && (series->labels.num == 0) && (ptr == line))
        return -1;

    return parse_values(ptr, series);
}

static void series_reset(test_series_t *series)
{
    free(series->name);
    label_set_reset(&series->labels);
    free(series->values);
    free(series->missing);
    memset(series, 0, sizeof(*series));
}

static void eval_reset(test_eval_t *eval)
{
    free(eval->expr);
    free(eval->error);
    for (size_t i = 0; i < eval->num; i++)
        series_reset(&eval->series[i]);
    free(eval->series);
    memset(eval, 0, sizeof(*eval));
}

static void print_series_name(FILE *fp, const char *name, const label_set_t *labels)
{
    fprintf(fp, "%s{", name != NULL ? name : "");
    for (size_t i = 0; i < labels->num; i++)
        fprintf(fp, "%s%s=\"%s\"", i > 0 ? "," : "", labels->ptr[i].name, labels->ptr[i].value);
    fprintf(fp, "}");
}

static void print_value(FILE *fp, bool has, double value)
{
    if (!has)
        fprintf(fp, " _");
    else if (isnan(value))
        fprintf(fp, " NaN");
    else
        fprintf(fp, " %.17g", value);
}

static bool almost_equal(double a, double b)
{
    if (isnan(a) || isnan(b))
        return isnan(a) && isnan(b);

    if (a == b)
        return true;

    if (isinf(a) || isinf(b))
        return false;

    double diff = fabs(a - b);
    double max = fmax(fabs(a), fabs(b));

    if (max < 1e-300)
        return diff < 1e-300;

    return (diff / max) < TEST_EPSILON;
}

static bool same_series(const test_series_t *expected, const mql_timeseries_t *ts)
{
    const char *name1 = expected->name != NULL ? expected->name : "";
    const char *name2 = ts->name != NULL ? ts->name : "";

    if (strcmp(name1, name2) != 0)
        return false;

    if (expected->labels.num != ts->labels.num)
        return false;

    for (size_t i = 0; i < ts->labels.num; i++) {
        if (strcmp(expected->labels.ptr[i].name, ts->labels.ptr[i].name) != 0)
            return false;
        if (strcmp(expected->labels.ptr[i].value, ts->labels.ptr[i].value) != 0)
            return false;
    }

    return true;
}

static void eval_failed(test_eval_t *eval, const char *reason, mql_value_t *value)
{
    test_failed++;

    printf("not ok %d - %s:%d: %s\n", test_count, eval->file, eval->line, eval->expr);
    printf("    %s\n", reason);

    if (eval->mode == EVAL_FAIL)
        return;

    printf("    expected:\n");
    if (eval->has_number)
        printf("        {} %.17g (all the steps)\n", eval->number);
    for (size_t i = 0; i < eval->num; i++) {
        printf("        ");
        print_series_name(stdout, eval->series[i].name, &eval->series[i].labels);
        for (size_t j = 0; j < eval->series[i].num; j++)
            print_value(stdout, !eval->series[i].missing[j], eval->series[i].values[j]);
        printf("\n");
    }

    printf("    got:\n");
    if (value == NULL)
        return;

    switch (value->kind) {
    case MQL_VALUE_NONE:
        break;
    case MQL_VALUE_STRING:
        printf("        string \"%s\"\n", value->string);
        break;
    case MQL_VALUE_SERIES:
        for (size_t i = 0; i < value->series.num; i++) {
            mql_timeseries_t *ts = value->series.ptr[i];
            printf("        ");
            print_series_name(stdout, ts->name, &ts->labels);
            for (size_t j = 0; j < ts->num; j++)
                print_value(stdout, mql_timeseries_has(ts, j), ts->value[j]);
            printf("\n");
        }
        break;
    }
}

static void run_eval(mdb_t *mdb, test_eval_t *eval)
{
    char errbuf[512] = "";
    char reason[1024];

    test_count++;

    mql_status_t status = {0};
    mql_value_t *value = NULL;

    if (mql_parser(eval->expr, &status) != 0) {
        ssnprintf(errbuf, sizeof(errbuf), "parse error: %s", status.errmsg);
    } else {
        if (eval->range)
            value = mql_eval_range_ms(mdb_source(mdb), status.root, eval->start, eval->end, eval->step,
                                      default_cf, query_lookback, &query_sort,
                                      errbuf, sizeof(errbuf));
        else
            value = mql_eval_ms(mdb_source(mdb), status.root, eval->start, TEST_INSTANT_STEP,
                                default_cf, query_lookback, &query_sort,
                                errbuf, sizeof(errbuf));
        mql_node_free(status.root);
    }

    if (eval->mode == EVAL_FAIL) {
        if (value != NULL) {
            eval_failed(eval, "the query must fail", value);
        } else if ((eval->error != NULL) && (strstr(errbuf, eval->error) == NULL)) {
            ssnprintf(reason, sizeof(reason), "expected the error '%s' got '%s'",
                                              eval->error, errbuf);
            eval_failed(eval, reason, NULL);
        } else if (eval->has_loc && ((eval->loc[0] != status.first_line) ||
                                     (eval->loc[1] != status.first_column) ||
                                     (eval->loc[2] != status.last_line) ||
                                     (eval->loc[3] != status.last_column))) {
            ssnprintf(reason, sizeof(reason), "expected the error at %d:%d-%d:%d got %d:%d-%d:%d",
                      eval->loc[0], eval->loc[1], eval->loc[2], eval->loc[3],
                      status.first_line, status.first_column,
                      status.last_line, status.last_column);
            eval_failed(eval, reason, NULL);
        } else if (verbose) {
            printf("ok %d - %s:%d: %s (%s)\n", test_count, eval->file, eval->line,
                                              eval->expr, errbuf);
        }
        mql_value_free(value);
        return;
    }

    if (value == NULL) {
        ssnprintf(reason, sizeof(reason), "query failed: %s", errbuf);
        eval_failed(eval, reason, NULL);
        return;
    }

    size_t rows = 1;
    if (eval->range)
        rows = (eval->end - eval->start) / eval->step + 1;

    bool ok = true;
    reason[0] = '\0';

    if (eval->has_number) {
        mql_timeseries_t *ts = value->kind == MQL_VALUE_SERIES ? mql_value_single(value) : NULL;
        if ((ts == NULL) || (ts->name != NULL)) {
            ok = false;
            ssnprintf(reason, sizeof(reason), "expected only a series without labels");
        } else {
            for (size_t j = 0; ok && (j < rows); j++) {
                if (!mql_timeseries_has(ts, j) || !almost_equal(eval->number, ts->value[j])) {
                    ok = false;
                    ssnprintf(reason, sizeof(reason), "wrong value in the step %zu", j);
                }
            }
        }
    } else if (value->kind != MQL_VALUE_SERIES) {
        ok = false;
        ssnprintf(reason, sizeof(reason), "expected a vector");
    } else {
        mql_timeseries_set_t *set = &value->series;

        for (size_t i = 0; ok && (i < set->num); i++) {
            mql_timeseries_t *ts = set->ptr[i];
            test_series_t *expected = NULL;

            if (ts->num != rows) {
                ok = false;
                ssnprintf(reason, sizeof(reason), "series %zu has %zu values, expected %zu",
                                                  i, ts->num, rows);
                break;
            }

            for (size_t j = 0; j < eval->num; j++) {
                if (!eval->series[j].matched && same_series(&eval->series[j], ts)) {
                    expected = &eval->series[j];
                    if ((eval->mode == EVAL_ORDERED) && (j != i)) {
                        ok = false;
                        ssnprintf(reason, sizeof(reason),
                                  "series %zu of the result expected at position %zu", i, j);
                    }
                    break;
                }
            }

            if (!ok)
                break;

            if (expected == NULL) {
                ok = false;
                ssnprintf(reason, sizeof(reason), "unexpected series %zu in the result", i);
                break;
            }

            expected->matched = true;

            for (size_t j = 0; j < rows; j++) {
                bool want_has = (j < expected->num) && !expected->missing[j];
                bool got_has = mql_timeseries_has(ts, j);
                if (want_has != got_has) {
                    ok = false;
                    ssnprintf(reason, sizeof(reason), "series %zu value %zu: %s", i, j,
                              want_has ? "expected a sample" : "unexpected sample");
                    break;
                }
                if (want_has && !almost_equal(expected->values[j], ts->value[j])) {
                    ok = false;
                    ssnprintf(reason, sizeof(reason),
                              "series %zu value %zu: expected %.17g got %.17g",
                              i, j, expected->values[j], ts->value[j]);
                    break;
                }
            }
        }

        for (size_t j = 0; ok && (j < eval->num); j++) {
            if (!eval->series[j].matched) {
                ok = false;
                ssnprintf(reason, sizeof(reason), "expected series %zu not found in the result", j);
            }
        }
    }

    if (!ok)
        eval_failed(eval, reason, value);
    else if (verbose)
        printf("ok %d - %s:%d: %s\n", test_count, eval->file, eval->line, eval->expr);

    mql_value_free(value);
}

/* The reverse index of the database of the tests: the results are the same
 * ones with all of them. */
static mdb_index_type_t index_type = MDB_INDEX_METRIC;

static mdb_t *test_mdb_new(void)
{
    mdb_t *mdb = mdb_alloc();
    if (mdb == NULL)
        return NULL;

    mdb_config_t config = { .memory_points = TEST_MEMORY_POINTS,
                            .query_timeout = query_timeout,
                            .index = index_type };
    mdb_config(mdb, &config);

    if (mdb_init(mdb) != 0) {
        mdb_free(mdb);
        return NULL;
    }

    return mdb;
}

static int load_series(mdb_t *mdb, uint64_t interval, char *line)
{
    test_series_t series;

    if ((parse_series(line, &series) != 0) || (series.name == NULL)) {
        series_reset(&series);
        return -1;
    }

    int status = 0;
    for (size_t i = 0; i < series.num; i++) {
        if (series.missing[i])
            continue;
        status |= mdb_insert_metric(mdb, series.name, &series.labels, (uint64_t)i * interval,
                                    interval, MDB_VALUE_GAUGE_FLOAT64(series.values[i]));
    }

    series_reset(&series);

    return status;
}

static int parse_eval(test_eval_t *eval, char *args)
{
    char *kind = next_word(&args);
    if (kind == NULL)
        return -1;

    if (strcmp(kind, "instant") == 0) {
        char *at = next_word(&args);
        char *time = next_word(&args);
        if ((at == NULL) || (time == NULL) || (strcmp(at, "at") != 0))
            return -1;
        if (parse_time(time, &eval->start) != 0)
            return -1;
        eval->end = eval->start;
    } else if (strcmp(kind, "range") == 0) {
        char *from = next_word(&args);
        char *start = next_word(&args);
        char *to = next_word(&args);
        char *end = next_word(&args);
        char *step = next_word(&args);
        char *step_time = next_word(&args);
        if ((step_time == NULL) || (strcmp(from, "from") != 0) || (strcmp(to, "to") != 0) ||
            (strcmp(step, "step") != 0))
            return -1;
        if ((parse_time(start, &eval->start) != 0) || (parse_time(end, &eval->end) != 0) ||
            (parse_time(step_time, &eval->step) != 0))
            return -1;
        if ((eval->step == 0) || (eval->end < eval->start))
            return -1;
        eval->range = true;
    } else {
        return -1;
    }

    eval->expr = strdup(trim(args));
    if ((eval->expr == NULL) || (eval->expr[0] == '\0'))
        return -1;

    return 0;
}

static int parse_expected(test_eval_t *eval, char *line)
{
    if (eval->mode == EVAL_FAIL) {
        if (strncmp(line, "error ", 6) == 0) {
            free(eval->error);
            eval->error = strdup(trim(line + 6));
            return eval->error != NULL ? 0 : -1;
        }
        if (strncmp(line, "at ", 3) == 0) {
            if (sscanf(line + 3, "%d:%d-%d:%d", &eval->loc[0], &eval->loc[1],
                                                &eval->loc[2], &eval->loc[3]) != 4)
                return -1;
            eval->has_loc = true;
            return 0;
        }
        return -1;
    }

    /* A number alone is a series without labels with that value */
    char *end = NULL;
    double number = strtod(line, &end);
    if ((end != line) && (*end == '\0')) {
        eval->has_number = true;
        eval->number = number;
        return 0;
    }

    test_series_t *tmp = realloc(eval->series, (eval->num + 1) * sizeof(*tmp));
    if (tmp == NULL)
        return -1;
    eval->series = tmp;

    test_series_t *series = &eval->series[eval->num];

    if (parse_series(line, series) != 0) {
        series_reset(series);
        return -1;
    }

    /* A series without samples does not exist */
    bool empty = true;
    for (size_t i = 0; i < series->num; i++) {
        if (!series->missing[i])
            empty = false;
    }
    if (empty) {
        series_reset(series);
        return 0;
    }

    eval->num++;

    return 0;
}

static int run_file(const char *path)
{
    FILE *fp = fopen(path, "r");
    if (fp == NULL) {
        fprintf(stderr, "Cannot open '%s': %s\n", path, strerror(errno));
        return -1;
    }

    const char *file = strrchr(path, '/');
    file = file != NULL ? file + 1 : path;

    mdb_t *mdb = test_mdb_new();
    if (mdb == NULL) {
        fclose(fp);
        return -1;
    }

    enum { STATE_NONE, STATE_LOAD, STATE_EVAL } state = STATE_NONE;
    test_eval_t eval = {0};
    uint64_t interval = 0;
    char buffer[8192];
    int lineno = 0;
    int ret = 0;

    while (true) {
        char *line = fgets(buffer, sizeof(buffer), fp);
        bool indented = false;

        if (line != NULL) {
            lineno++;
            indented = isspace((unsigned char)line[0]);
            line = trim(line);
            if (line[0] == '#')
                continue;
        }

        /* The body of a command ends with an empty line or with the next command */
        if ((line == NULL) || (line[0] == '\0') || !indented) {
            if (state == STATE_EVAL) {
                run_eval(mdb, &eval);
                eval_reset(&eval);
                mql_sort_reset(&query_sort);
            }
            state = STATE_NONE;
            if (line == NULL)
                break;
            if (line[0] == '\0')
                continue;
        }

        if (indented && (state == STATE_LOAD)) {
            if (load_series(mdb, interval, line) != 0) {
                fprintf(stderr, "%s:%d: invalid series: '%s'\n", file, lineno, line);
                ret = -1;
                break;
            }
            continue;
        }

        if (indented && (state == STATE_EVAL)) {
            if (parse_expected(&eval, line) != 0) {
                fprintf(stderr, "%s:%d: invalid expected result: '%s'\n", file, lineno, line);
                ret = -1;
                break;
            }
            continue;
        }

        char *args = line;
        char *cmd = next_word(&args);

        if (strcmp(cmd, "clear") == 0) {
            mdb_free(mdb);
            mdb = test_mdb_new();
            if (mdb == NULL) {
                ret = -1;
                break;
            }
        } else if (strcmp(cmd, "lookback") == 0) {
            char *arg = next_word(&args);
            if ((arg == NULL) || (parse_time(arg, &query_lookback) != 0)) {
                fprintf(stderr, "%s:%d: invalid lookback\n", file, lineno);
                ret = -1;
                break;
            }
        } else if (strcmp(cmd, "timeout") == 0) {
            char *arg = next_word(&args);
            if ((arg == NULL) || (parse_time(arg, &query_timeout) != 0)) {
                fprintf(stderr, "%s:%d: invalid timeout\n", file, lineno);
                ret = -1;
                break;
            }
            mdb_set_query_timeout(mdb, query_timeout);
        } else if (strcmp(cmd, "sort") == 0) {
            mql_sort_reset(&query_sort);
            if (mql_sort_parse(trim(args), &query_sort) != 0) {
                fprintf(stderr, "%s:%d: invalid sort\n", file, lineno);
                ret = -1;
                break;
            }
        } else if (strcmp(cmd, "consolidation") == 0) {
            char *arg = next_word(&args);
            if ((arg == NULL) || !mql_cfunc_get(arg, &default_cf)) {
                fprintf(stderr, "%s:%d: invalid consolidation\n", file, lineno);
                ret = -1;
                break;
            }
        } else if (strcmp(cmd, "max_samples") == 0) {
            char *arg = next_word(&args);
            if (arg == NULL) {
                fprintf(stderr, "%s:%d: invalid max_samples\n", file, lineno);
                ret = -1;
                break;
            }
            mql_max_samples_set((size_t)strtoull(arg, NULL, 10));
        } else if (strcmp(cmd, "load") == 0) {
            char *arg = next_word(&args);
            if ((arg == NULL) || (parse_time(arg, &interval) != 0) || (interval == 0)) {
                fprintf(stderr, "%s:%d: invalid load interval\n", file, lineno);
                ret = -1;
                break;
            }
            state = STATE_LOAD;
        } else if (strncmp(cmd, "eval", 4) == 0) {
            eval.file = file;
            eval.line = lineno;
            if (strcmp(cmd, "eval") == 0) {
                eval.mode = EVAL_OK;
            } else if (strcmp(cmd, "eval_ordered") == 0) {
                eval.mode = EVAL_ORDERED;
            } else if (strcmp(cmd, "eval_fail") == 0) {
                eval.mode = EVAL_FAIL;
            } else {
                fprintf(stderr, "%s:%d: unknown command '%s'\n", file, lineno, cmd);
                ret = -1;
                break;
            }
            if (parse_eval(&eval, args) != 0) {
                fprintf(stderr, "%s:%d: invalid eval command\n", file, lineno);
                ret = -1;
                break;
            }
            state = STATE_EVAL;
        } else {
            fprintf(stderr, "%s:%d: unknown command '%s'\n", file, lineno, cmd);
            ret = -1;
            break;
        }
    }

    eval_reset(&eval);
    default_cf = MQL_CF_LAST;
    query_lookback = 0;
    query_timeout = 0;
    mql_sort_reset(&query_sort);
    mql_max_samples_set(0);
    if (mdb != NULL)
        mdb_free(mdb);
    fclose(fp);

    return ret;
}

int main(int argc, char **argv)
{
    int first = 1;

    if ((argc > first) && (strcmp(argv[first], "-v") == 0)) {
        verbose = true;
        first++;
    }

    if (((argc - first) > 1) && (strcmp(argv[first], "-i") == 0)) {
        if (mdb_index_type_parse(argv[first + 1], &index_type) != 0) {
            fprintf(stderr, "Unknown index '%s'.\n", argv[first + 1]);
            return 2;
        }
        first += 2;
    }

    if (first >= argc) {
        fprintf(stderr, "Usage: %s [-v] [-i metric|global] <file.test> ...\n", argv[0]);
        return 2;
    }

    int errors = 0;

    for (int i = first; i < argc; i++) {
        int before_count = test_count;
        int before_failed = test_failed;

        if (run_file(argv[i]) != 0)
            errors++;

        printf("# %s: %d tests, %d failed\n", argv[i], test_count - before_count,
                                              test_failed - before_failed);
    }

    printf("# total: %d tests, %d failed, %d files with errors\n",
           test_count, test_failed, errors);

    return ((test_failed == 0) && (errors == 0)) ? 0 : 1;
}
