/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <stdbool.h>
#include <regex.h>

#include "libmetric/metric_match.h"
#include "libmql/cfunction.h"

struct mql_node;
typedef struct mql_node mql_node_t;

struct mql_value;
typedef struct mql_value mql_value_t;

struct mql_eval_ctx;
typedef struct mql_eval_ctx mql_eval_ctx_t;

typedef struct mql_labels {
    char **labels;
    int num;
} mql_labels_t;

typedef struct mql_node_list {
    mql_node_t *expr;
    struct mql_node_list *next;
} mql_node_list_t;

typedef enum {
    MQL_AGGREGATE_OP_AVG,
    MQL_AGGREGATE_OP_BOTTOMK,
    MQL_AGGREGATE_OP_COUNT,
    MQL_AGGREGATE_OP_COUNT_VALUES,
    MQL_AGGREGATE_OP_GROUP,
    MQL_AGGREGATE_OP_MAX,
    MQL_AGGREGATE_OP_MIN,
    MQL_AGGREGATE_OP_QUANTILE,
    MQL_AGGREGATE_OP_STDDEV,
    MQL_AGGREGATE_OP_STDVAR,
    MQL_AGGREGATE_OP_SUM,
    MQL_AGGREGATE_OP_TOPK
} mql_aggregate_op_e;

/* The list of labels of an aggregation, of the matching of an operator or
 * of a projection says the labels that are kept (on) or the ones that are
 * removed (ignoring). */
typedef enum {
    MQL_INCLEXCL_NONE,
    MQL_INCLEXCL_IGNORING,
    MQL_INCLEXCL_ON
} mql_inclexcl_e;

typedef struct {
    mql_aggregate_op_e op;
    mql_node_list_t *args;
    mql_inclexcl_e modifier;
    mql_labels_t *labels;
} mql_node_aggregate_t;

typedef enum {
    MQL_BINARY_OP_ADD,
    MQL_BINARY_OP_DIV,
    MQL_BINARY_OP_EQLC,
    MQL_BINARY_OP_GTE,
    MQL_BINARY_OP_GTR,
    MQL_BINARY_OP_AND,
    MQL_BINARY_OP_OR,
    MQL_BINARY_OP_LSS,
    MQL_BINARY_OP_LTE,
    MQL_BINARY_OP_UNLESS,
    MQL_BINARY_OP_MOD,
    MQL_BINARY_OP_MUL,
    MQL_BINARY_OP_NEQ,
    MQL_BINARY_OP_POW,
    MQL_BINARY_OP_SUB,
    /* internal: functions of two vectors, there are no operators */
    MQL_BINARY_OP_ATAN2, /* atan2(y, x) */
    MQL_BINARY_OP_MIN,   /* clamp_max(vector, max) */
    MQL_BINARY_OP_MAX    /* clamp_min(vector, min) */
} mql_binary_op_e;

typedef enum {
    MQL_GROUP_NONE,
    MQL_GROUP_LEFT,  /* the same that without it: the left side is the one that
                        can have several series */
    MQL_GROUP_RIGHT
} mql_group_e;

typedef struct {
    bool bool_mod;
    mql_inclexcl_e inclexcl_op;
    mql_labels_t *inclexcl_labels;
    mql_group_e group_op;
} mql_node_group_mod_t;

typedef struct {
    mql_binary_op_e op;
    mql_node_t *lexpr;
    mql_node_t *rexpr;
    mql_node_group_mod_t *mod;
    /* internal: a function of two vectors evaluated as an operation between
       its first argument and another one. The name of the function and the
       number of that argument, to name them in the errors: NULL and 0 in an
       operator. */
    const char *func;
    int func_arg;
} mql_node_binary_t;

typedef enum {
    MQL_UNARY_OP_ADD,
    MQL_UNARY_OP_SUB
} mql_unary_op_e;

typedef struct {
    mql_unary_op_e op;
    mql_node_t *expr;
} mql_node_unary_t;

typedef enum {
    MQL_FUNC_ABS,
    MQL_FUNC_CEIL,
    MQL_FUNC_CLAMP,
    MQL_FUNC_CLAMP_MAX,
    MQL_FUNC_CLAMP_MIN,
    MQL_FUNC_DAYS_IN_MONTH,
    MQL_FUNC_DAY_OF_MONTH,
    MQL_FUNC_DAY_OF_WEEK,
    MQL_FUNC_EXP,
    MQL_FUNC_FLOOR,
    MQL_FUNC_HISTOGRAM_QUANTILE,
    MQL_FUNC_HOUR,
    MQL_FUNC_LABEL_REPLACE,
    MQL_FUNC_LABEL_JOIN,
    MQL_FUNC_LN,
    MQL_FUNC_LOG10,
    MQL_FUNC_LOG2,
    MQL_FUNC_MINUTE,
    MQL_FUNC_MONTH,
    MQL_FUNC_ROUND,
    MQL_FUNC_SGN,
    MQL_FUNC_SQRT,
    MQL_FUNC_TIME,
    MQL_FUNC_YEAR,
    MQL_FUNC_ACOS,
    MQL_FUNC_ACOSH,
    MQL_FUNC_ASIN,
    MQL_FUNC_ASINH,
    MQL_FUNC_ATAN,
    MQL_FUNC_ATANH,
    MQL_FUNC_COS,
    MQL_FUNC_COSH,
    MQL_FUNC_SIN,
    MQL_FUNC_SINH,
    MQL_FUNC_TAN,
    MQL_FUNC_TANH,
    MQL_FUNC_DEG,
    MQL_FUNC_PI,
    MQL_FUNC_START,
    MQL_FUNC_END,
    MQL_FUNC_STEP,    /* step(): the step of the query */
    MQL_FUNC_RANGE,   /* range(): end() - start() */
    MQL_FUNC_MAX_OF,  /* max_of(a, b): the bigger of two numbers */
    MQL_FUNC_MIN_OF,  /* min_of(a, b): the smaller of two numbers */
    MQL_FUNC_RAD,
    MQL_FUNC_DAY_OF_YEAR,
    MQL_FUNC_ATAN2,
    MQL_FUNC_MOVING,
    MQL_FUNC_LABEL_SET,
    MQL_FUNC_LABEL_COPY,
    MQL_FUNC_ABSENT,
    MQL_FUNC_FILL,
    MQL_FUNC_PROJECT, /* labels on (labels) (vector), labels ignoring (labels) (vector) */
    MQL_FUNC_SHIFT,   /* internal: expression offset <duration>, expression at <time> */
} mql_func_e;

/* A function of the language. The vector is always its first argument.
 *
 * The modifiers on and ignoring say the labels that are used to group or to
 * match the series, like in the operators:
 *   <function> on (label, ...) (arguments)
 *   <function> ignoring (label, ...) (arguments)
 * They are accepted by:
 * - the aggregations, functions over the series of a vector: the series with
 *   the same labels are one group. Without modifier there is only one group.
 * - the functions of two vectors (atan2, clamp, label_copy ...): the series
 *   of the two vectors are matched like in an operator. Every series of the
 *   first vector is matched with the series of the other vector that has the
 *   same labels. Without modifier two series match when one has all the
 *   labels of the other one. */
typedef struct {
    mql_func_e func;
    bool aggregate;          /* the function is an aggregation */
    mql_aggregate_op_e op;   /* operation of the aggregation */
    bool matching;           /* the function matches the series of two vectors */
} mql_function_t;

typedef enum {
    MQL_AT_NONE,
    MQL_AT_TIME,  /* at <time>: a time that is known when the query is parsed */
    MQL_AT_EXPR,  /* at <constant> with start(), end(), step() or range(): the
                     time is known when the query is evaluated, the constant is
                     in at_expr of the selector or in shift_expr of the call */
} mql_at_e;

/* A constant: numbers and durations with the arithmetic operators, the unary
 * signs and parentheses, and the functions without arguments that have the
 * same value in all the steps: pi(), and start() and end(), the start and the
 * end of the query in seconds. With these two its value is only known when
 * the query is evaluated.
 * The durations are numbers of seconds. */
typedef enum {
    MQL_CONST_NUMBER,
    MQL_CONST_START,
    MQL_CONST_END,
    MQL_CONST_STEP,   /* step(): the step of the query, in seconds */
    MQL_CONST_RANGE,  /* range(): end() - start() */
    MQL_CONST_MAX_OF, /* max_of(lexpr, rexpr) */
    MQL_CONST_MIN_OF, /* min_of(lexpr, rexpr) */
    MQL_CONST_NAME,   /* an identifier or a function that is not a constant:
                         an error */
    MQL_CONST_NEG,
    MQL_CONST_BINARY,
} mql_const_e;

typedef struct mql_const {
    mql_const_e kind;
    double number;
    char *name;        /* the identifier of start, end and the unknown names */
    mql_binary_op_e op;
    struct mql_const *lexpr;
    struct mql_const *rexpr;
} mql_const_t;

/* A call to a function. The brackets with a colon after an expression,
 * <expression>[<function>(<range>):<resolution>], are the function
 * MQL_FUNC_MOVING: a consolidation function applied to the values of the
 * expression in the steps of the range, not to the samples of a series like
 * in a selector. The expression is evaluated every resolution, in the times
 * that are multiples of it, or in the steps of the query without it. */
typedef struct {
    mql_func_e func;
    /* MQL_FUNC_MOVING */
    mql_cf_e cfunc;
    bool cfunc_set;      /* the brackets have a function, if not it is the
                            default one of the query */
    double cfarg;        /* parameter of the consolidation function */
    uint64_t window;     /* range, in milliseconds, 0 if it is window_expr */
    mql_const_t *window_expr; /* range with start(), end(), step() or range(),
                                 in seconds: it is known when the query is
                                 evaluated, like the one of a selector. NULL
                                 if the range is fixed */
    uint64_t resolution; /* in milliseconds, 0 for the step of the query */
    mql_node_list_t *args;
    mql_node_group_mod_t *mod;   /* labels of on and ignoring, or NULL */
    /* MQL_FUNC_LABEL_REPLACE: the regular expression, compiled when the query
       is parsed. NULL if it is not valid: the validation reports it. */
    regex_t *regex;
    /* MQL_FUNC_SHIFT: the expression evaluated in another time */
    int64_t offset;   /* milliseconds */
    mql_at_e at;
    int64_t at_time;  /* milliseconds */
    /* A constant with start or end, in seconds: the time of MQL_AT_EXPR, or
       with MQL_AT_NONE an offset that is added to the fixed one. */
    mql_const_t *shift_expr;
} mql_node_call_t;

/* A selector reads the samples of the series that match and consolidates the
 * samples of the range of every step in one value:
 *
 *   metric{matchers}[<function>(<range>)]
 *
 * Without function the default consolidation function of the query is used,
 * that is "last" if it is not changed. Without range the functions use the
 * step of the query, or the interval of the series if it is bigger.
 *
 * The offset and the time of at of a selector are kept in its node, also the
 * ones with start or end, that are only known when the query is evaluated.
 * The brackets go right after the selector: after an offset, an at or a
 * parenthesis the selector is closed and it cannot have them. */
typedef struct {
    mql_cf_e cfunc;
    bool cfunc_set;   /* the selector has a consolidation function */
    bool named;       /* the selector is written with the name of the metric */
    double cfarg;     /* parameter of the consolidation function */
    metric_match_t match;
    int64_t offset;   /* milliseconds */
    mql_const_t *offset_expr; /* offset with start or end, in seconds, that is
                                 added to the fixed one, or NULL */
    uint64_t range;   /* milliseconds, 0 if there is no range */
    mql_const_t *range_expr; /* range with start or end, in seconds, or NULL */
    bool brackets;    /* the selector already has brackets */
    bool closed;      /* the selector cannot have brackets: it is followed by
                         an offset or an at, or it is between parentheses */
    mql_at_e at;
    int64_t at_time;  /* milliseconds */
    mql_const_t *at_expr; /* time of MQL_AT_EXPR, in seconds */
} mql_node_vector_t;

typedef enum {
    MQL_NODE_AGGREGATE,
    MQL_NODE_BINARY,
    MQL_NODE_UNARY,
    MQL_NODE_CALL,
    MQL_NODE_VECTOR,
    MQL_NODE_STRING,
    MQL_NODE_NUMBER,
} mql_node_e;

/* Position in the text of the query, lines and columns start at 1,
 * all zero if is not known. */
typedef struct {
    int first_line;
    int first_column;
    int last_line;
    int last_column;
} mql_location_t;

/* A duration of the query: its time in milliseconds, where it is the time of
 * a range, an offset or an at, and its seconds without rounding, the number
 * that it is in an expression. */
typedef struct {
    uint64_t ms;
    double seconds;
} mql_duration_t;

/* Line and column of the next character that the scanner reads. */
typedef struct {
    int line;
    int column;
    const char *error; /* reason of the last invalid token, or NULL */
    char errbuf[48];   /* to write the reason when it has a part of the query */
    /* The tokens after group_left and group_right, to explain the syntax
       error of a list of labels after them, that they do not have. */
    int group;         /* 0, or the place after one of them: 1 after the word,
                          2 inside its parentheses, 3 after them */
    bool group_right;  /* the word was group_right */
    int group_labels;  /* names read inside the parentheses */
    bool group_list;   /* the last token read is where a list of labels after
                          the word stops being a valid expression */
} mql_scanner_pos_t;

/* Maximum number of arguments of a function. */
#define MQL_ARGS_MAX 64

/* Maximum depth of the tree of a query. */
#define MQL_NODE_MAX_DEPTH 256

typedef struct mql_node {
    mql_node_e kind;
    mql_location_t loc;
    union {
        mql_node_aggregate_t aggregate;
        mql_node_binary_t binary;
        mql_node_unary_t unary;
        mql_node_call_t call;
        mql_node_vector_t vector;
        char *string;
        double number;
    };
} mql_node_t;

mql_labels_t *mql_labels_append(mql_labels_t *labels, char *label);

mql_node_group_mod_t *mql_node_group_mod (bool bool_mod);

mql_node_group_mod_t *mql_node_group_mod_inclexcl(mql_node_group_mod_t *mod, mql_inclexcl_e op,
                                                                             mql_labels_t *labels);

mql_node_group_mod_t *mql_node_group_mod_group(mql_node_group_mod_t *mod, mql_group_e op);


mql_node_t *mql_node_offset(mql_node_t *node, int64_t offset);

/* An expression between parentheses: a selector cannot have brackets after
 * them. Returns the same node. */
mql_node_t *mql_node_paren(mql_node_t *node);

/* The functions that build constants take the ownership of their arguments,
 * on error the arguments are freed and NULL is returned. */
mql_const_t *mql_const_number(double number);

/* start, end, or a name that is not a constant. */
mql_const_t *mql_const_name(const char *name);

/* A function in a constant: start(), end() and pi(), without arguments. The
 * other ones, and all of them with arguments, are kept as an error, see
 * mql_const_check. */
mql_const_t *mql_const_call(const char *name, bool args);

mql_const_t *mql_const_unary(mql_unary_op_e op, mql_const_t *expr);

mql_const_t *mql_const_binary(mql_binary_op_e op, mql_const_t *lexpr, mql_const_t *rexpr);

void mql_const_free(mql_const_t *expr);

/* A function with two arguments in a constant: max_of() and min_of(). The
 * other ones are kept as an error, see mql_const_check. Takes the ownership
 * of the arguments. */
mql_const_t *mql_const_call2(const char *name, mql_const_t *lexpr, mql_const_t *rexpr);

/* The bigger and the smaller of two numbers: a NaN is only the result if both
 * are NaN, like in the aggregations max and min. */
double mql_max_of(double a, double b);
double mql_min_of(double a, double b);

/* The constant does not have start(), end(), step() nor range(), the values
 * of the query: its value is known. */
bool mql_const_fixed(const mql_const_t *expr);

/* Value of the constant: start, end and step are the ones of the query, in
 * seconds. */
double mql_const_eval(const mql_const_t *expr, double start, double end, double step);

/* <expression> offset (<constant>) and <expression> at (<constant>): the
 * constants are numbers of seconds. */
mql_node_t *mql_node_offset_expr(mql_node_t *node, mql_const_t *expr,
                                 char *errbuf, size_t errbuf_size);

mql_node_t *mql_node_at_expr(mql_node_t *node, mql_const_t *expr,
                             char *errbuf, size_t errbuf_size);

/* The brackets of a selector:
 *   [<range>]                       func and param are NULL
 *   [<function>]                    the range is the name of the function
 *   [<function>(<range>)]
 *   [<function>(<param>)]           the range is the parameter, if the function
 *                                   has one
 *   [<function>(<param>)(<range>)]
 * The range and the parameter are constants. */
mql_node_t *mql_node_brackets(mql_node_t *node, const char *func, mql_const_t *param,
                              mql_const_t *range, char *errbuf, size_t errbuf_size);

/* The brackets after an expression. Without steps they are the ones of a
 * selector, see mql_node_brackets. With steps, a colon after the range, they
 * consolidate the values of the expression in the steps of the range:
 * resolution is the time between them, or NULL for the step of the query.
 * Takes the ownership of the node and the constants. */
mql_node_t *mql_node_range(mql_node_t *node, const char *func, mql_const_t *param,
                           mql_const_t *range, bool steps, mql_const_t *resolution,
                           char *errbuf, size_t errbuf_size);

/* The brackets have something after the name of a consolidation function,
 * like in [<function> <range>]: write in errbuf how the range is written and
 * return true. Returns false if the constant is not only a name. */
bool mql_node_brackets_hint(const mql_const_t *expr, char *errbuf, size_t errbuf_size);

mql_node_t *mql_node_aggregate (mql_aggregate_op_e op, mql_inclexcl_e mod,
                                mql_labels_t *labels, mql_node_list_t *args);

mql_node_t *mql_node_binary (mql_node_t *lexpr, mql_binary_op_e op, mql_node_group_mod_t *mod,
                                                mql_node_t *rexpr,
                                                char *errbuf, size_t errbuf_size);

mql_node_t *mql_node_unary (mql_unary_op_e op, mql_node_t *expr);

/* The binary nodes chained by the left operand of node, node first, in an
 * array of num elements to free. NULL if there is no memory. */
const mql_node_t **mql_node_binary_chain(const mql_node_t *node, size_t *num);

mql_node_t *mql_node_vector (char *metric, metric_match_set_t *labels_match);

/* Set the consolidation of a selector: the name of the function (NULL for the
 * default one), its parameter if has_arg, and the range (0 if there is none). */
mql_node_t *mql_node_consolidation (mql_node_t *expr, const char *name, bool has_arg,
                                    double arg, uint64_t range, mql_const_t *range_expr,
                                    char *errbuf, size_t errbuf_size);

/* <expression> at <time>, a time in seconds that is not negative. */
mql_node_t *mql_node_at (mql_node_t *node, double timestamp);

/* The functions that build nodes take the ownership of their arguments,
 * on error the arguments are freed, NULL is returned and
 * a message is left in errbuf (if is not NULL). */
mql_node_t *mql_node_call (char *identifier, mql_inclexcl_e mod, mql_labels_t *labels,
                           mql_node_list_t *args, char *errbuf, size_t errbuf_size);

/* A matcher of a selector. Returns NULL, with the reason in errbuf (if it is
 * not NULL), if the regular expression is not valid or there is no memory. */
/* A matcher with a list of values between parentheses: label=("a", "b").
 * The operators = and =~ match when any of the values matches, and != and !~
 * when none of them does. A list with one value is the matcher of that
 * value, and an empty list is an error. The list is not freed. */
metric_match_pair_t *mql_label_matcher_list(const char *name, metric_match_op_t op,
                                            const mql_labels_t *values,
                                            char *errbuf, size_t errbuf_size);

metric_match_pair_t *mql_label_matcher(const char *name, metric_match_op_t op, const char *value,
                                       char *errbuf, size_t errbuf_size);

void mql_labels_free(mql_labels_t *labels);

void mql_node_list_free(mql_node_list_t *args);

void mql_node_group_mod_free(mql_node_group_mod_t *mod);

/* The selector of the expression: the expression is a selector, or a selector
 * followed by offset, at and ranges of steps, that do not change its series,
 * like metric{label="value"}[5m:] or metric at 5 at 6. The brackets of the
 * samples, the first offset and the first at are in the node of the selector.
 * Returns NULL for any other expression: a function or an operator over a
 * selector is not one. */
const mql_node_t *mql_node_selector(const mql_node_t *node);

/* clamp(vector, min, max) has one modifier for its two limits. A limit that
 * never has labels, like a number, cannot be matched by labels: it is applied
 * to all the series, without the modifier, that is only for the other limit:
 * clamp on (host) (vector, limit, 100) is
 * clamp_max(clamp_min on (host) (vector, limit), 100).
 * Returns true if the limit, the argument 2 or 3 of the call, is one of them. */
bool mql_node_clamp_unmatched(const mql_node_call_t *call, const mql_node_t *limit);

/* Evaluate an expression made only of numbers, returns false if is not constant. */
bool mql_node_constant(const mql_node_t *node, double *number);

double mql_binary_arithmetic(mql_binary_op_e op, double lhs, double rhs);

char *mql_func2str(mql_func_e func);

/* Name of the function of a call. */
const char *mql_call2str(const mql_node_call_t *call);

char *mql_binary_op2str(mql_binary_op_e op);

mql_node_t *mql_node_string (char *string);

mql_node_t *mql_node_number (double number);

mql_node_list_t *mql_node_list_append(mql_node_list_t *list, mql_node_t *expr);

/* Check the types and the number of arguments of the operators and functions,
 * the selectors and the depth of the tree, the tree is not modified.
 * On error returns -1, leaves the reason in errbuf and the position of the
 * expression that is wrong in loc (if they are not NULL). */
int mql_node_validate(const mql_node_t *node, char *errbuf, size_t errbuf_size,
                      mql_location_t *loc);

void mql_node_free(mql_node_t *node);

const mql_function_t * mql_function_get (char *identifier);

char *mql_aggregate_op2str(mql_aggregate_op_e op);

/* The functions return a new value or one of the arguments with the reference
 * count incremented, the caller keeps the ownership of the arguments. */
mql_value_t *mql_eval_function(mql_eval_ctx_t *ctx, const mql_node_call_t *call,
                               size_t argc, mql_value_t **argv);

mql_value_t *mql_eval_aggregate(mql_eval_ctx_t *ctx, mql_node_aggregate_t *agg,
                                size_t argc, mql_value_t **argv);

/* Quantile with linear interpolation of the values that are not NAN, a NAN
 * if all of them are. The content of val is changed. */
double mql_quantile(double q, size_t n, double *val);
