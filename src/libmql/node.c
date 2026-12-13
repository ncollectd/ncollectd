// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <inttypes.h>
#include <stdarg.h>
#include <math.h>

#include "libutils/common.h"
#include "libmql/node.h"
#include "libmql/value.h"
#include "libmql/util.h"

char *mql_node_kind2str(mql_node_e kind)
{
    switch(kind) {
    case MQL_NODE_AGGREGATE:
        return "aggregate";
    case MQL_NODE_BINARY:
        return "binary";
    case MQL_NODE_UNARY:
        return "unary";
    case MQL_NODE_CALL:
        return "call";
    case MQL_NODE_VECTOR:
        return "vector";
    case MQL_NODE_STRING:
        return "string";
    case MQL_NODE_NUMBER:
        return "number";
    }
    return NULL;
}

char *mql_aggregate_op2str(mql_aggregate_op_e op)
{
    switch(op) {
    case MQL_AGGREGATE_OP_AVG:
        return "avg";
    case MQL_AGGREGATE_OP_BOTTOMK:
        return "bottomk";
    case MQL_AGGREGATE_OP_COUNT:
        return "count";
    case MQL_AGGREGATE_OP_COUNT_VALUES:
        return "count_values";
    case MQL_AGGREGATE_OP_GROUP:
        return "group";
    case MQL_AGGREGATE_OP_MAX:
        return "max";
    case MQL_AGGREGATE_OP_MIN:
        return "min";
    case MQL_AGGREGATE_OP_QUANTILE:
        return "quantile";
    case MQL_AGGREGATE_OP_STDDEV:
        return "stddev";
    case MQL_AGGREGATE_OP_STDVAR:
        return "stdvar";
    case MQL_AGGREGATE_OP_SUM:
        return "sum";
    case MQL_AGGREGATE_OP_TOPK:
        return "topk";
    }
    return NULL;
}

char *mql_inclexcl2str(mql_inclexcl_e modifier)
{
    switch (modifier) {
    case MQL_INCLEXCL_NONE:
        return NULL;
    case MQL_INCLEXCL_ON:
        return "on";
    case MQL_INCLEXCL_IGNORING:
        return "ignoring";
    }
    return NULL;
}

char *mql_binary_op2str(mql_binary_op_e op)
{
    switch(op) {
    case MQL_BINARY_OP_ADD:
        return "+";
    case MQL_BINARY_OP_DIV:
        return "/";
    case MQL_BINARY_OP_EQLC:
        return "==";
    case MQL_BINARY_OP_GTE:
        return ">=";
    case MQL_BINARY_OP_GTR:
        return ">";
    case MQL_BINARY_OP_AND:
        return "and";
    case MQL_BINARY_OP_OR:
        return "or";
    case MQL_BINARY_OP_LSS:
        return "<";
    case MQL_BINARY_OP_LTE:
        return "<=";
    case MQL_BINARY_OP_UNLESS:
        return "unless";
    case MQL_BINARY_OP_MOD:
        return "%";
    case MQL_BINARY_OP_MUL:
        return "*";
    case MQL_BINARY_OP_NEQ:
        return "!=";
    case MQL_BINARY_OP_POW:
        return "^";
    case MQL_BINARY_OP_SUB:
        return "-";
    case MQL_BINARY_OP_ATAN2:
        return "atan2";
    case MQL_BINARY_OP_MIN:
        return "clamp_max";
    case MQL_BINARY_OP_MAX:
        return "clamp_min";
    }
    return NULL;
}

char *mql_unary_op2str(mql_unary_op_e op)
{
    switch(op) {
    case MQL_UNARY_OP_ADD:
        return "+";
    case MQL_UNARY_OP_SUB:
        return "-";
    }
    return NULL;
}

char *mql_match_op2str(metric_match_op_t op)
{
    switch(op) {
    case METRIC_MATCH_OP_NONE:
        break;
    case METRIC_MATCH_OP_EQL:
        return "=";
    case METRIC_MATCH_OP_NEQ:
        return "!=";
    case METRIC_MATCH_OP_EQL_REGEX:
        return "=~";
    case METRIC_MATCH_OP_NEQ_REGEX:
        return "!~";
    case METRIC_MATCH_OP_EXISTS:
        return "!=";
    case METRIC_MATCH_OP_NEXISTS:
        return "=";
    }
    return NULL;
}

char *mql_func2str(mql_func_e func)
{
    switch (func) {
    case MQL_FUNC_ABS:
        return "abs";
    case MQL_FUNC_CEIL:
        return "ceil";
    case MQL_FUNC_CLAMP:
        return "clamp";
    case MQL_FUNC_CLAMP_MAX:
        return "clamp_max";
    case MQL_FUNC_CLAMP_MIN:
        return "clamp_min";
    case MQL_FUNC_DAYS_IN_MONTH:
        return "days_in_month";
    case MQL_FUNC_DAY_OF_MONTH:
        return "day_of_month";
    case MQL_FUNC_DAY_OF_WEEK:
        return "day_of_week";
    case MQL_FUNC_EXP:
        return "exp";
    case MQL_FUNC_FLOOR:
        return "floor";
    case MQL_FUNC_HISTOGRAM_QUANTILE:
        return "histogram_quantile";
    case MQL_FUNC_HOUR:
        return "hour";
    case MQL_FUNC_LABEL_REPLACE:
        return "label_replace";
    case MQL_FUNC_LABEL_JOIN:
        return "label_join";
    case MQL_FUNC_LABEL_SET:
        return "label_set";
    case MQL_FUNC_LABEL_COPY:
        return "label_copy";
    case MQL_FUNC_ABSENT:
        return "absent";
    case MQL_FUNC_FILL:
        return "fill";
    case MQL_FUNC_PROJECT:
        return "labels";
    case MQL_FUNC_SHIFT:
        return "offset";
    case MQL_FUNC_LN:
        return "ln";
    case MQL_FUNC_LOG10:
        return "log10";
    case MQL_FUNC_LOG2:
        return "log2";
    case MQL_FUNC_MINUTE:
        return "minute";
    case MQL_FUNC_MONTH:
        return "month";
    case MQL_FUNC_ROUND:
        return "round";
    case MQL_FUNC_SGN:
        return "sgn";
    case MQL_FUNC_SQRT:
        return "sqrt";
    case MQL_FUNC_TIME:
        return "time";
    case MQL_FUNC_YEAR:
        return "year";
    case MQL_FUNC_ACOS:
        return "acos";
    case MQL_FUNC_ACOSH:
        return "acosh";
    case MQL_FUNC_ASIN:
        return "asin";
    case MQL_FUNC_ASINH:
        return "asinh";
    case MQL_FUNC_ATAN:
        return "atan";
    case MQL_FUNC_ATANH:
        return "atanh";
    case MQL_FUNC_COS:
        return "cos";
    case MQL_FUNC_COSH:
        return "cosh";
    case MQL_FUNC_SIN:
        return "sin";
    case MQL_FUNC_SINH:
        return "sinh";
    case MQL_FUNC_TAN:
        return "tan";
    case MQL_FUNC_TANH:
        return "tanh";
    case MQL_FUNC_DEG:
        return "deg";
    case MQL_FUNC_PI:
        return "pi";
    case MQL_FUNC_START:
        return "start";
    case MQL_FUNC_END:
        return "end";
    case MQL_FUNC_STEP:
        return "step";
    case MQL_FUNC_RANGE:
        return "range";
    case MQL_FUNC_MAX_OF:
        return "max_of";
    case MQL_FUNC_MIN_OF:
        return "min_of";
    case MQL_FUNC_RAD:
        return "rad";
    case MQL_FUNC_DAY_OF_YEAR:
        return "day_of_year";
    case MQL_FUNC_ATAN2:
        return "atan2";
    case MQL_FUNC_MOVING:
        return "[:]";
    }

    return NULL;
}

/* Names of the consolidation functions of the selectors */
static const struct {
    char *name;
    mql_cf_e cfunc;
} mql_cfuncs[] = {
    { "last", MQL_CF_LAST },
    { "avg", MQL_CF_AVG },
    { "min", MQL_CF_MIN },
    { "max", MQL_CF_MAX },
    { "sum", MQL_CF_SUM },
    { "mad", MQL_CF_MAD },
    { "stddev", MQL_CF_STDDEV },
    { "stdvar", MQL_CF_STDVAR },
    { "count", MQL_CF_COUNT },
    { "present", MQL_CF_PRESENT },
    { "changes", MQL_CF_CHANGES },
    { "increase", MQL_CF_INCREASE },
    { "resets", MQL_CF_RESETS },
    { "deriv", MQL_CF_DERIV },
    { "delta", MQL_CF_DELTA },
    { "idelta", MQL_CF_IDELTA },
    { "rate", MQL_CF_RATE },
    { "irate", MQL_CF_IRATE },
    { "quantile", MQL_CF_QUANTILE },
    { "predict_linear", MQL_CF_PREDICT_LINEAR },
    { "timestamp", MQL_CF_TIMESTAMP },
};

char *mql_cfunc2str(mql_cf_e cfunc)
{
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(mql_cfuncs); i++) {
        if (mql_cfuncs[i].cfunc == cfunc)
            return mql_cfuncs[i].name;
    }

    return NULL;
}

bool mql_cfunc_get(const char *name, mql_cf_e *cfunc)
{
    if (name == NULL)
        return false;

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(mql_cfuncs); i++) {
        if (strcmp(mql_cfuncs[i].name, name) == 0) {
            if (cfunc != NULL)
                *cfunc = mql_cfuncs[i].cfunc;
            return true;
        }
    }

    return false;
}

bool mql_cfunc_has_arg(mql_cf_e cfunc)
{
    return (cfunc == MQL_CF_QUANTILE) || (cfunc == MQL_CF_PREDICT_LINEAR);
}

bool mql_cfunc_has_base(mql_cf_e cfunc)
{
    return (cfunc == MQL_CF_INCREASE) || (cfunc == MQL_CF_RATE) || (cfunc == MQL_CF_DELTA) ||
           (cfunc == MQL_CF_IDELTA) || (cfunc == MQL_CF_IRATE) ||
           (cfunc == MQL_CF_CHANGES) || (cfunc == MQL_CF_RESETS);
}

bool mql_cfunc_has_scratch(mql_cf_e cfunc)
{
    return (cfunc == MQL_CF_QUANTILE) || (cfunc == MQL_CF_MAD);
}

const char *mql_call2str(const mql_node_call_t *call)
{
    if (call->func == MQL_FUNC_SHIFT)
        return call->at != MQL_AT_NONE ? "at" : "offset";

    return mql_func2str(call->func);
}

mql_node_t *mql_node (mql_node_e kind)
{
    mql_node_t *node = calloc (1, sizeof(*node));
    if (node == NULL) {
        // FIXME
        return NULL;
    }

    node->kind = kind;

    return node;
}

void mql_node_list_free(mql_node_list_t *args)
{
    if (args == NULL)
        return;

    mql_node_free(args->expr);

    if (args->next != NULL)
        mql_node_list_free(args->next);

    free(args);
}

void mql_labels_free(mql_labels_t *labels)
{
    if (labels == NULL)
        return;

    if (labels->labels != NULL) {
        for (int i=0; i < labels->num ; i++) {
            if (labels->labels[i] != NULL)
                free(labels->labels[i]);
        }
        free(labels->labels);
    }

    free(labels);
}

void mql_node_free(mql_node_t *node)
{
    if (node == NULL)
        return;

    switch (node->kind) {
    case MQL_NODE_AGGREGATE:
        mql_node_list_free(node->aggregate.args);
        mql_labels_free(node->aggregate.labels);
        break;
    case MQL_NODE_BINARY:
        mql_node_free(node->binary.lexpr);
        mql_node_free(node->binary.rexpr);
        mql_node_group_mod_free(node->binary.mod);
        break;
    case MQL_NODE_UNARY:
        mql_node_free(node->unary.expr);
        break;
    case MQL_NODE_CALL:
        if (node->call.args != NULL)
            mql_node_list_free(node->call.args);
        mql_node_group_mod_free(node->call.mod);
        mql_const_free(node->call.shift_expr);
        mql_const_free(node->call.window_expr);
        if (node->call.regex != NULL) {
            regfree(node->call.regex);
            free(node->call.regex);
        }
        break;
    case MQL_NODE_VECTOR:
        metric_match_reset(&node->vector.match);
        mql_const_free(node->vector.range_expr);
        mql_const_free(node->vector.offset_expr);
        mql_const_free(node->vector.at_expr);
        break;
    case MQL_NODE_STRING:
        if (node->string != NULL)
            free(node->string);
        break;
    case MQL_NODE_NUMBER:
        break;
    }

    free(node);
}

__attribute__((format(printf, 3, 4)))
static void mql_node_error(char *errbuf, size_t errbuf_size, const char *format, ...)
{
    if ((errbuf == NULL) || (errbuf_size == 0))
        return;

    va_list ap;
    va_start(ap, format);
    vsnprintf(errbuf, errbuf_size, format, ap);
    va_end(ap);
}

void mql_node_group_mod_free(mql_node_group_mod_t *mod)
{
    if (mod == NULL)
        return;

    mql_labels_free(mod->inclexcl_labels);
    free(mod);
}

double mql_binary_arithmetic(mql_binary_op_e op, double lhs, double rhs)
{
    switch (op) {
    case MQL_BINARY_OP_ADD:
        return lhs + rhs;
    case MQL_BINARY_OP_SUB:
        return lhs - rhs;
    case MQL_BINARY_OP_MUL:
        return lhs * rhs;
    case MQL_BINARY_OP_DIV:
        return lhs / rhs;
    case MQL_BINARY_OP_MOD:
        return fmod(lhs, rhs);
    case MQL_BINARY_OP_POW:
        return pow(lhs, rhs);
    case MQL_BINARY_OP_ATAN2:
        return atan2(lhs, rhs);
    case MQL_BINARY_OP_MIN:
        if (isnan(lhs) || isnan(rhs))
            return NAN;
        return fmin(lhs, rhs);
    case MQL_BINARY_OP_MAX:
        if (isnan(lhs) || isnan(rhs))
            return NAN;
        return fmax(lhs, rhs);
    case MQL_BINARY_OP_EQLC:
        return lhs == rhs;
    case MQL_BINARY_OP_NEQ:
        return lhs != rhs;
    case MQL_BINARY_OP_GTR:
        return lhs > rhs;
    case MQL_BINARY_OP_GTE:
        return lhs >= rhs;
    case MQL_BINARY_OP_LSS:
        return lhs < rhs;
    case MQL_BINARY_OP_LTE:
        return lhs <= rhs;
    case MQL_BINARY_OP_AND:
    case MQL_BINARY_OP_OR:
    case MQL_BINARY_OP_UNLESS:
        break;
    }

    return NAN;
}

bool mql_node_constant(const mql_node_t *node, double *number)
{
    if (node == NULL)
        return false;

    switch (node->kind) {
    case MQL_NODE_NUMBER:
        *number = node->number;
        return true;
    case MQL_NODE_UNARY: {
        double value = 0;
        if (!mql_node_constant(node->unary.expr, &value))
            return false;
        *number = node->unary.op == MQL_UNARY_OP_SUB ? -value : value;
        return true;
    }
    case MQL_NODE_BINARY: {
        double lhs = 0;
        double rhs = 0;
        switch (node->binary.op) {
        case MQL_BINARY_OP_ADD:
        case MQL_BINARY_OP_SUB:
        case MQL_BINARY_OP_MUL:
        case MQL_BINARY_OP_DIV:
        case MQL_BINARY_OP_MOD:
        case MQL_BINARY_OP_POW:
            break;
        default:
            return false;
        }
        if (!mql_node_constant(node->binary.lexpr, &lhs))
            return false;
        if (!mql_node_constant(node->binary.rexpr, &rhs))
            return false;
        *number = mql_binary_arithmetic(node->binary.op, lhs, rhs);
        return true;
    }
    case MQL_NODE_CALL:
        /* start(), end(), step() and range() are only known when the query
           is evaluated */
        if ((node->call.func == MQL_FUNC_PI) && (node->call.args == NULL)) {
            *number = M_PI;
            return true;
        }
        if ((node->call.func == MQL_FUNC_MAX_OF) || (node->call.func == MQL_FUNC_MIN_OF)) {
            double a = 0;
            double b = 0;
            if ((node->call.args == NULL) || (node->call.args->next == NULL) ||
                (node->call.args->next->next != NULL))
                return false;
            if (!mql_node_constant(node->call.args->expr, &a) ||
                !mql_node_constant(node->call.args->next->expr, &b))
                return false;
            *number = node->call.func == MQL_FUNC_MAX_OF ? mql_max_of(a, b) : mql_min_of(a, b);
            return true;
        }
        break;
    default:
        break;
    }

    return false;
}

const mql_node_t *mql_node_selector(const mql_node_t *node)
{
    while ((node != NULL) && (node->kind == MQL_NODE_CALL) &&
           ((node->call.func == MQL_FUNC_SHIFT) || (node->call.func == MQL_FUNC_MOVING)))
        node = node->call.args != NULL ? node->call.args->expr : NULL;

    if ((node == NULL) || (node->kind != MQL_NODE_VECTOR))
        return NULL;

    return node;
}

/* Wrap an expression in a node that evaluates it in another time */
static mql_node_t *mql_node_shift(mql_node_t *expr)
{
    mql_node_t *node = mql_node(MQL_NODE_CALL);
    if (node == NULL) {
        mql_node_free(expr);
        return NULL;
    }

    node->call.func = MQL_FUNC_SHIFT;

    /* on error the expression is freed by the list */
    node->call.args = mql_node_list_append(NULL, expr);
    if (node->call.args == NULL) {
        mql_node_free(node);
        return NULL;
    }

    return node;
}

/* <expression> offset <duration>: the expression evaluated the duration
 * before. In a selector it is kept in its node. */
mql_node_t *mql_node_offset(mql_node_t *node, int64_t offset)
{
    if (node == NULL)
        return NULL;

    if (node->kind == MQL_NODE_VECTOR) {
        node->vector.offset += offset;
        node->vector.closed = true;
        return node;
    }

    if ((node->kind == MQL_NODE_CALL) && (node->call.func == MQL_FUNC_SHIFT) &&
        (node->call.at == MQL_AT_NONE)) {
        node->call.offset += offset;
        return node;
    }

    node = mql_node_shift(node);
    if (node != NULL)
        node->call.offset = offset;

    return node;
}

mql_node_t *mql_node_paren(mql_node_t *node)
{
    if ((node != NULL) && (node->kind == MQL_NODE_VECTOR))
        node->vector.closed = true;

    return node;
}

void mql_const_free(mql_const_t *expr)
{
    if (expr == NULL)
        return;

    mql_const_free(expr->lexpr);
    mql_const_free(expr->rexpr);
    free(expr->name);
    free(expr);
}

mql_const_t *mql_const_number(double number)
{
    mql_const_t *expr = calloc(1, sizeof(*expr));
    if (expr == NULL)
        return NULL;

    expr->kind = MQL_CONST_NUMBER;
    expr->number = number;

    return expr;
}

mql_const_t *mql_const_name(const char *name)
{
    if (name == NULL)
        return NULL;

    mql_const_t *expr = calloc(1, sizeof(*expr));
    if (expr == NULL)
        return NULL;

    expr->kind = MQL_CONST_NAME;

    expr->name = strdup(name);
    if (expr->name == NULL) {
        free(expr);
        return NULL;
    }

    return expr;
}

mql_const_t *mql_const_call(const char *name, bool args)
{
    if (name == NULL)
        return NULL;

    if (!args && (strcmp(name, "pi") == 0))
        return mql_const_number(M_PI);

    mql_const_t *expr = calloc(1, sizeof(*expr));
    if (expr == NULL)
        return NULL;

    if (!args && (strcmp(name, "start") == 0))
        expr->kind = MQL_CONST_START;
    else if (!args && (strcmp(name, "end") == 0))
        expr->kind = MQL_CONST_END;
    else if (!args && (strcmp(name, "step") == 0))
        expr->kind = MQL_CONST_STEP;
    else if (!args && (strcmp(name, "range") == 0))
        expr->kind = MQL_CONST_RANGE;
    else
        expr->kind = MQL_CONST_NAME;

    /* the name of a function that is not a constant ends with a parenthesis */
    size_t len = strlen(name);
    expr->name = malloc(len + 2);
    if (expr->name == NULL) {
        free(expr);
        return NULL;
    }
    memcpy(expr->name, name, len);
    expr->name[len] = expr->kind == MQL_CONST_NAME ? '(' : '\0';
    expr->name[len + 1] = '\0';

    return expr;
}

mql_const_t *mql_const_unary(mql_unary_op_e op, mql_const_t *operand)
{
    if (operand == NULL)
        return NULL;

    mql_const_t *expr = calloc(1, sizeof(*expr));
    if (expr == NULL) {
        mql_const_free(operand);
        return NULL;
    }

    /* the unary plus is kept as an addition to zero */
    expr->kind = op == MQL_UNARY_OP_SUB ? MQL_CONST_NEG : MQL_CONST_BINARY;
    if (op != MQL_UNARY_OP_SUB) {
        expr->op = MQL_BINARY_OP_ADD;
        expr->rexpr = mql_const_number(0);
        if (expr->rexpr == NULL) {
            mql_const_free(operand);
            free(expr);
            return NULL;
        }
    }
    expr->lexpr = operand;

    return expr;
}

mql_const_t *mql_const_binary(mql_binary_op_e op, mql_const_t *lexpr, mql_const_t *rexpr)
{
    mql_const_t *expr = (lexpr != NULL) && (rexpr != NULL) ? calloc(1, sizeof(*expr)) : NULL;
    if (expr == NULL) {
        mql_const_free(lexpr);
        mql_const_free(rexpr);
        return NULL;
    }

    expr->kind = MQL_CONST_BINARY;
    expr->op = op;
    expr->lexpr = lexpr;
    expr->rexpr = rexpr;

    return expr;
}

mql_const_t *mql_const_call2(const char *name, mql_const_t *lexpr, mql_const_t *rexpr)
{
    if ((name == NULL) || (lexpr == NULL) || (rexpr == NULL)) {
        mql_const_free(lexpr);
        mql_const_free(rexpr);
        return NULL;
    }

    mql_const_e kind = MQL_CONST_NAME;
    if (strcmp(name, "max_of") == 0)
        kind = MQL_CONST_MAX_OF;
    else if (strcmp(name, "min_of") == 0)
        kind = MQL_CONST_MIN_OF;

    /* another function: it is not a constant, its arguments are not kept */
    if (kind == MQL_CONST_NAME) {
        mql_const_free(lexpr);
        mql_const_free(rexpr);
        return mql_const_call(name, true);
    }

    mql_const_t *expr = calloc(1, sizeof(*expr));
    if (expr == NULL) {
        mql_const_free(lexpr);
        mql_const_free(rexpr);
        return NULL;
    }

    expr->kind = kind;
    expr->lexpr = lexpr;
    expr->rexpr = rexpr;

    return expr;
}

double mql_max_of(double a, double b)
{
    if (isnan(a))
        return b;
    if (isnan(b))
        return a;
    return a > b ? a : b;
}

double mql_min_of(double a, double b)
{
    if (isnan(a))
        return b;
    if (isnan(b))
        return a;
    return a < b ? a : b;
}

bool mql_const_fixed(const mql_const_t *expr)
{
    if (expr == NULL)
        return true;

    if ((expr->kind == MQL_CONST_START) || (expr->kind == MQL_CONST_END) ||
        (expr->kind == MQL_CONST_STEP) || (expr->kind == MQL_CONST_RANGE))
        return false;

    return mql_const_fixed(expr->lexpr) && mql_const_fixed(expr->rexpr);
}

/* The first name of the constant that is not start nor end, or NULL. */
static const char *mql_const_unknown(const mql_const_t *expr)
{
    if (expr == NULL)
        return NULL;

    if (expr->kind == MQL_CONST_NAME)
        return expr->name;

    const char *name = mql_const_unknown(expr->lexpr);
    if (name != NULL)
        return name;

    return mql_const_unknown(expr->rexpr);
}

double mql_const_eval(const mql_const_t *expr, double start, double end, double step)
{
    if (expr == NULL)
        return NAN;

    switch (expr->kind) {
    case MQL_CONST_NUMBER:
        return expr->number;
    case MQL_CONST_START:
        return start;
    case MQL_CONST_END:
        return end;
    case MQL_CONST_STEP:
        return step;
    case MQL_CONST_RANGE:
        return end - start;
    case MQL_CONST_NAME:
        break;
    case MQL_CONST_NEG:
        return -mql_const_eval(expr->lexpr, start, end, step);
    case MQL_CONST_BINARY:
        return mql_binary_arithmetic(expr->op, mql_const_eval(expr->lexpr, start, end, step),
                                               mql_const_eval(expr->rexpr, start, end, step));
    case MQL_CONST_MAX_OF:
        return mql_max_of(mql_const_eval(expr->lexpr, start, end, step),
                          mql_const_eval(expr->rexpr, start, end, step));
    case MQL_CONST_MIN_OF:
        return mql_min_of(mql_const_eval(expr->lexpr, start, end, step),
                          mql_const_eval(expr->rexpr, start, end, step));
    }

    return NAN;
}

/* The error of a name in the brackets that is not a consolidation function.
 * It can be one of the functions of a constant written in another way, that
 * is what the query wanted: without its parentheses, or with arguments that
 * it does not have. args says if the name was followed by a parenthesis. */
static void mql_cfunc_unknown_error(const char *name, bool args,
                                    char *errbuf, size_t errbuf_size)
{
    if ((strcmp(name, "max_of") == 0) || (strcmp(name, "min_of") == 0)) {
        mql_node_error(errbuf, errbuf_size, "'%s()' has two arguments: "
                       "%s(<constant>, <constant>)", name, name);
        return;
    }

    if ((strcmp(name, "start") == 0) || (strcmp(name, "end") == 0) ||
        (strcmp(name, "step") == 0) || (strcmp(name, "range") == 0) ||
        (strcmp(name, "pi") == 0)) {
        if (args)
            mql_node_error(errbuf, errbuf_size, "'%s()' has no arguments", name);
        else
            mql_node_error(errbuf, errbuf_size, "'%s' is not a constant: the function is "
                           "written with its parentheses, %s()", name, name);
        return;
    }

    mql_node_error(errbuf, errbuf_size, "unknown consolidation function '%s'", name);
}

/* How the brackets of a selector with a consolidation function are written. */
static void mql_node_brackets_hint_cfunc(const char *name, mql_cf_e cfunc,
                                         char *errbuf, size_t errbuf_size)
{
    if (mql_cfunc_has_arg(cfunc))
        mql_node_error(errbuf, errbuf_size, "the parameter and the range of the consolidation "
                       "function '%s' are written between parentheses: [%s(<parameter>)] or "
                       "[%s(<parameter>)(<range>)]", name, name, name);
    else
        mql_node_error(errbuf, errbuf_size, "the range of the consolidation function '%s' is "
                       "written between parentheses: [%s(<range>)]", name, name);
}

/* Check that the constant only has numbers and its functions. */
static bool mql_const_check(const mql_const_t *expr, char *errbuf, size_t errbuf_size)
{
    const char *name = mql_const_unknown(expr);
    if (name == NULL)
        return true;

    size_t len = strlen(name);

    if ((len > 0) && (name[len - 1] == '(')) {
        /* a function */
        int flen = (int)(len - 1);
        char func[64] = "";
        ssnprintf(func, sizeof(func), "%.*s", flen, name);
        mql_cf_e cfunc = MQL_CF_LAST;
        if (mql_cfunc_get(func, &cfunc))
            /* x[avg(5m) * 2]: all the range goes inside the parentheses */
            mql_node_brackets_hint_cfunc(func, cfunc, errbuf, errbuf_size);
        else if (strcmp(name, "time(") == 0)
            mql_node_error(errbuf, errbuf_size, "'time()' is not a constant: it changes in "
                           "every step, and a constant has the same value in all of them");
        else
            mql_node_error(errbuf, errbuf_size, "'%.*s()' is not a constant: the functions of "
                           "a constant are start(), end(), step(), range() and pi(), without "
                           "arguments, and max_of() and min_of(), with two constants",
                           flen, name);
    } else if ((strcmp(name, "start") == 0) || (strcmp(name, "end") == 0) ||
               (strcmp(name, "step") == 0) || (strcmp(name, "range") == 0) ||
               (strcmp(name, "pi") == 0)) {
        /* the function without its parentheses */
        mql_node_error(errbuf, errbuf_size, "'%s' is not a constant: the function is written "
                       "with its parentheses, %s()", name, name);
    } else {
        mql_node_error(errbuf, errbuf_size, "'%s' is not a constant: a constant only has "
                       "numbers, durations and the functions start(), end(), step(), range(), "
                       "pi(), max_of() and min_of()", name);
    }

    return false;
}

/* <expression> offset (<constant>). An offset with start or end is added to
 * the fixed one when the query is evaluated. In a selector it is kept in its
 * node, like the fixed one: several of them are added in one constant. */
mql_node_t *mql_node_offset_expr(mql_node_t *node, mql_const_t *expr,
                                 char *errbuf, size_t errbuf_size)
{
    if ((node == NULL) || (expr == NULL)) {
        mql_node_error(errbuf, errbuf_size, "out of memory");
        mql_node_free(node);
        mql_const_free(expr);
        return NULL;
    }

    if (!mql_const_check(expr, errbuf, errbuf_size)) {
        mql_node_free(node);
        mql_const_free(expr);
        return NULL;
    }

    if (mql_const_fixed(expr)) {
        double seconds = mql_const_eval(expr, 0, 0, 0);
        mql_const_free(expr);
        if (!isfinite(seconds)) {
            mql_node_error(errbuf, errbuf_size, "invalid duration");
            mql_node_free(node);
            return NULL;
        }
        if ((fabs(seconds) * 1000.0) > (double)MQL_DURATION_MAX) {
            mql_node_error(errbuf, errbuf_size, "invalid duration: it is too long");
            mql_node_free(node);
            return NULL;
        }
        node = mql_node_offset(node, (int64_t)llround(seconds * 1000.0));
        if (node == NULL)
            mql_node_error(errbuf, errbuf_size, "out of memory");
        return node;
    }

    if (node->kind == MQL_NODE_VECTOR) {
        if (node->vector.offset_expr != NULL) {
            /* takes the ownership of both, on error they are freed */
            mql_const_t *sum = mql_const_binary(MQL_BINARY_OP_ADD, node->vector.offset_expr,
                                                expr);
            node->vector.offset_expr = NULL;
            if (sum == NULL) {
                mql_node_error(errbuf, errbuf_size, "out of memory");
                mql_node_free(node);
                return NULL;
            }
            expr = sum;
        }
        node->vector.offset_expr = expr;
        node->vector.closed = true;
        return node;
    }

    if (!((node->kind == MQL_NODE_CALL) && (node->call.func == MQL_FUNC_SHIFT) &&
          (node->call.at == MQL_AT_NONE) && (node->call.shift_expr == NULL))) {
        node = mql_node_shift(node);
        if (node == NULL) {
            mql_node_error(errbuf, errbuf_size, "out of memory");
            mql_const_free(expr);
            return NULL;
        }
    }

    node->call.shift_expr = expr;

    return node;
}

/* <expression> at (<constant>) */
mql_node_t *mql_node_at_expr(mql_node_t *node, mql_const_t *expr,
                             char *errbuf, size_t errbuf_size)
{
    if ((node == NULL) || (expr == NULL)) {
        mql_node_error(errbuf, errbuf_size, "out of memory");
        mql_node_free(node);
        mql_const_free(expr);
        return NULL;
    }

    if (!mql_const_check(expr, errbuf, errbuf_size)) {
        mql_node_free(node);
        mql_const_free(expr);
        return NULL;
    }

    if (mql_const_fixed(expr)) {
        double seconds = mql_const_eval(expr, 0, 0, 0);
        mql_const_free(expr);
        const char *reason = NULL;
        if (!isfinite(seconds))
            reason = "invalid time for at";
        else if (seconds < 0)
            reason = "invalid time for at: it cannot be negative";
        else if ((seconds * 1000.0) > (double)MQL_DURATION_MAX)
            reason = "invalid time for at: it is out of range";
        if (reason != NULL) {
            mql_node_error(errbuf, errbuf_size, "%s", reason);
            mql_node_free(node);
            return NULL;
        }
        node = mql_node_at(node, seconds);
        if (node == NULL)
            mql_node_error(errbuf, errbuf_size, "out of memory");
        return node;
    }

    /* in a selector it is kept in its node, like a fixed time */
    if ((node->kind == MQL_NODE_VECTOR) && (node->vector.at == MQL_AT_NONE)) {
        node->vector.at = MQL_AT_EXPR;
        node->vector.at_expr = expr;
        node->vector.closed = true;
        return node;
    }

    node = mql_node_shift(node);
    if (node == NULL) {
        mql_node_error(errbuf, errbuf_size, "out of memory");
        mql_const_free(expr);
        return NULL;
    }

    node->call.at = MQL_AT_EXPR;
    node->call.shift_expr = expr;

    return node;
}

/* <expression> at <time>: the expression evaluated in a fixed time, the same
 * for all the steps. In a selector it is kept in its node. */
mql_node_t *mql_node_at(mql_node_t *node, double timestamp)
{
    if (node == NULL)
        return NULL;

    if (!isfinite(timestamp) || (timestamp < 0) ||
        ((timestamp * 1000.0) > (double)MQL_DURATION_MAX)) {
        mql_node_free(node);
        return NULL;
    }

    int64_t at_time = (int64_t)llround(timestamp * 1000.0);

    if ((node->kind == MQL_NODE_VECTOR) && (node->vector.at == MQL_AT_NONE)) {
        node->vector.at = MQL_AT_TIME;
        node->vector.at_time = at_time;
        node->vector.closed = true;
        return node;
    }

    node = mql_node_shift(node);
    if (node != NULL) {
        node->call.at = MQL_AT_TIME;
        node->call.at_time = at_time;
    }

    return node;
}

mql_node_t *mql_node_aggregate (mql_aggregate_op_e op, mql_inclexcl_e mod,
                                mql_labels_t *labels, mql_node_list_t *args)
{
    mql_node_t *node = mql_node(MQL_NODE_AGGREGATE);
    if (node == NULL) {
        mql_labels_free(labels);
        mql_node_list_free(args);
        return NULL;
    }

    node->aggregate.op  = op;
    node->aggregate.modifier = mod;
    node->aggregate.args = args;

    node->aggregate.labels = labels;

    return node;
}

mql_node_t *mql_node_binary (mql_node_t *lexpr, mql_binary_op_e op, mql_node_group_mod_t *mod,
                                                                    mql_node_t *rexpr,
                                                                    char *errbuf, size_t errbuf_size)
{
    /* The types of the operands and the modifiers are checked by mql_node_validate */
    mql_node_t *node = NULL;

    if ((lexpr == NULL) || (rexpr == NULL)) {
        mql_node_error(errbuf, errbuf_size, "out of memory");
    } else {
        node = mql_node(MQL_NODE_BINARY);
        if (node == NULL)
            mql_node_error(errbuf, errbuf_size, "out of memory");
    }

    if (node == NULL) {
        mql_node_free(lexpr);
        mql_node_free(rexpr);
        mql_node_group_mod_free(mod);
        return NULL;
    }

    node->binary.lexpr = lexpr;
    node->binary.op  = op;
    node->binary.mod = mod;
    node->binary.rexpr = rexpr;

    return node;
}

mql_node_t *mql_node_unary (mql_unary_op_e op, mql_node_t *expr)
{
    if (expr == NULL)
        return NULL;

    mql_node_t *node = mql_node(MQL_NODE_UNARY);
    if (node == NULL) {
        mql_node_free(expr);
        return NULL;
    }

    node->unary.op = op;
    node->unary.expr = expr;

    return node;
}

/* The argument n of a list, the first one is 0, or NULL if there is not. */
static const mql_node_t *mql_node_list_get(const mql_node_list_t *list, size_t n)
{
    for (; (list != NULL) && (n > 0); n--)
        list = list->next;

    return list != NULL ? list->expr : NULL;
}

mql_node_t *mql_node_call (char *identifier, mql_inclexcl_e mod, mql_labels_t *labels,
                           mql_node_list_t *args, char *errbuf, size_t errbuf_size)
{
    const mql_function_t *func = mql_function_get (identifier);
    if (func == NULL) {
        mql_node_error(errbuf, errbuf_size, "unknown function '%s'", identifier);
        mql_labels_free(labels);
        mql_node_list_free(args);
        return NULL;
    }

    if (func->aggregate) {
        mql_node_t *node = mql_node_aggregate(func->op, mod, labels, args);
        if (node == NULL)
            mql_node_error(errbuf, errbuf_size, "out of memory");
        return node;
    }

    if ((mod != MQL_INCLEXCL_NONE) && !func->matching) {
        mql_node_error(errbuf, errbuf_size, "function '%s' does not group or match series: "
                       "the modifiers on and ignoring are not allowed", identifier);
        mql_labels_free(labels);
        mql_node_list_free(args);
        return NULL;
    }

    /* labels on (label, ...) (vector) and labels ignoring (label, ...) (vector):
       the projection of the labels of a vector is all in its modifier */
    if ((func->func == MQL_FUNC_PROJECT) && (mod == MQL_INCLEXCL_NONE)) {
        mql_node_error(errbuf, errbuf_size, "function 'labels' needs the modifier on or "
                       "ignoring with the labels: labels on (<labels>) (<vector>)");
        mql_labels_free(labels);
        mql_node_list_free(args);
        return NULL;
    }

    mql_node_t *node = mql_node(MQL_NODE_CALL);
    if (node == NULL) {
        mql_node_error(errbuf, errbuf_size, "out of memory");
        mql_labels_free(labels);
        mql_node_list_free(args);
        return NULL;
    }

    node->call.args = args;
    node->call.func = func->func;

    /* The regular expression of label_replace is compiled only once. If it is
       not valid it is left NULL: mql_node_validate reports the error with the
       position of the argument. */
    if (func->func == MQL_FUNC_LABEL_REPLACE) {
        const mql_node_t *regex = mql_node_list_get(args, 4);
        if ((regex != NULL) && (regex->kind == MQL_NODE_STRING)) {
            node->call.regex = malloc(sizeof(*node->call.regex));
            if ((node->call.regex != NULL) &&
                (mql_regex_compile(regex->string, node->call.regex, NULL, 0) != 0)) {
                free(node->call.regex);
                node->call.regex = NULL;
            }
        }
    }

    if (mod != MQL_INCLEXCL_NONE) {
        /* Function of two vectors: the series are matched like in an operator,
           every series of the first vector with the series of the second one
           that has the same labels. */
        node->call.mod = mql_node_group_mod(false);
        if (node->call.mod == NULL) {
            mql_node_error(errbuf, errbuf_size, "out of memory");
            mql_labels_free(labels);
            mql_node_free(node);
            return NULL;
        }
        mql_node_group_mod_inclexcl(node->call.mod, mod, labels);
    }

    return node;
}

/* The regular expressions match all the value, see mql_regex_match, and a
 * label that does not exist is the same as an empty label. */
metric_match_pair_t *mql_label_matcher(const char *name, metric_match_op_t op, const char *value,
                                       char *errbuf, size_t errbuf_size)
{
    mql_node_error(errbuf, errbuf_size, "out of memory");

    if ((name == NULL) || (value == NULL))
        return NULL;

    switch (op) {
    case METRIC_MATCH_OP_EQL:
        if (value[0] == '\0')
            op = METRIC_MATCH_OP_NEXISTS;
        break;
    case METRIC_MATCH_OP_NEQ:
        if (value[0] == '\0')
            op = METRIC_MATCH_OP_EXISTS;
        break;
    case METRIC_MATCH_OP_EQL_REGEX:
    case METRIC_MATCH_OP_NEQ_REGEX: {
        /* The matcher is built here: metric_match_pair_alloc compiles the
           regular expression with REG_NOSUB, that does not say where the
           match ends. */
        metric_match_pair_t *pair = calloc(1, sizeof(*pair));
        if (pair == NULL)
            return NULL;
        /* without regular expression until it is compiled: nothing to free */
        pair->op = METRIC_MATCH_OP_NONE;
        pair->name = strdup(name);
        regex_t *regex = malloc(sizeof(*regex));
        if ((pair->name == NULL) || (regex == NULL)) {
            free(regex);
            metric_match_pair_free(pair);
            return NULL;
        }
        char reason[128] = "";
        if (mql_regex_compile(value, regex, reason, sizeof(reason)) != 0) {
            mql_node_error(errbuf, errbuf_size, "invalid regular expression '%.64s' for the "
                           "label '%.64s': %s", value, name, reason);
            free(regex);
            metric_match_pair_free(pair);
            return NULL;
        }
        pair->op = op;
        pair->value.regex = regex;
        return pair;
    }   break;
    default:
        break;
    }

    char *dvalue = strdup(value);
    if (dvalue == NULL)
        return NULL;
    metric_match_pair_t *pair = metric_match_pair_alloc(name, op, dvalue);
    free(dvalue);
    return pair;
}

metric_match_pair_t *mql_label_matcher_list(const char *name, metric_match_op_t op,
                                            const mql_labels_t *values,
                                            char *errbuf, size_t errbuf_size)
{
    mql_node_error(errbuf, errbuf_size, "out of memory");

    if (name == NULL)
        return NULL;

    size_t num = ((values != NULL) && (values->num > 0)) ? (size_t)values->num : 0;

    if (num == 0) {
        mql_node_error(errbuf, errbuf_size, "the list of values of the matcher of the label "
                       "'%.64s' is empty", name);
        return NULL;
    }

    if (num == 1)
        return mql_label_matcher(name, op, values->labels[0], errbuf, errbuf_size);

    bool regex = (op == METRIC_MATCH_OP_EQL_REGEX) || (op == METRIC_MATCH_OP_NEQ_REGEX);
    if (!regex && (op != METRIC_MATCH_OP_EQL) && (op != METRIC_MATCH_OP_NEQ))
        return NULL;

    metric_match_pair_t *pair = calloc(1, sizeof(*pair));
    if (pair == NULL)
        return NULL;

    /* The values are added one by one: the ones that the matcher has are
       always valid, to free it with an error in any of them. An empty string
       is a value like the other ones here, the series without the label. */
    pair->op = op;
    pair->name = strdup(name);
    pair->list = calloc(num - 1, sizeof(*pair->list));
    if ((pair->name == NULL) || (pair->list == NULL)) {
        metric_match_pair_free(pair);
        return NULL;
    }

    for (size_t i = 0; i < num; i++) {
        metric_match_value_t value = {0};

        if (regex) {
            value.regex = malloc(sizeof(*value.regex));
            if (value.regex == NULL) {
                metric_match_pair_free(pair);
                return NULL;
            }
            char reason[128] = "";
            if (mql_regex_compile(values->labels[i], value.regex, reason, sizeof(reason)) != 0) {
                mql_node_error(errbuf, errbuf_size, "invalid regular expression '%.64s' for the "
                               "label '%.64s': %s", values->labels[i], name, reason);
                free(value.regex);
                metric_match_pair_free(pair);
                return NULL;
            }
        } else {
            value.string = strdup(values->labels[i]);
            if (value.string == NULL) {
                metric_match_pair_free(pair);
                return NULL;
            }
        }

        if (i == 0)
            pair->value = value;
        else
            pair->list[pair->list_num++] = value;
    }

    return pair;
}

mql_node_t *mql_node_vector (char *metric, metric_match_set_t *match_labels)
{
    if ((metric == NULL) && (match_labels == NULL))
        return NULL;

    mql_node_t *node = mql_node(MQL_NODE_VECTOR);
    if (node == NULL) {
        metric_match_set_free(match_labels);
        return NULL;
    }

    if (metric != NULL) {
        node->vector.match.name = metric_match_set_alloc();
        if (node->vector.match.name == NULL) {
            metric_match_set_free(match_labels);
            mql_node_free(node);
            return NULL;
        }

        metric_match_pair_t *pair = metric_match_pair_alloc("__name__", METRIC_MATCH_OP_EQL,
                                                                        metric);
        if (pair == NULL) {
            metric_match_set_free(match_labels);
            mql_node_free(node);
            return NULL;
        }

        if (metric_match_set_append(node->vector.match.name, pair) != 0) {
            metric_match_pair_free(pair);
            metric_match_set_free(match_labels);
            mql_node_free(node);
            return NULL;
        }

        node->vector.named = true;
    }

    if (match_labels != NULL) {
        node->vector.match.labels = match_labels;

        size_t n = 0;
        for (size_t i = 0; i < match_labels->num; i++) {
            metric_match_pair_t *pair = match_labels->ptr[i];
            if (pair == NULL)
                continue;
            if (strcmp(pair->name, "__name__") == 0) {
                if (node->vector.match.name == NULL) {
                    node->vector.match.name = metric_match_set_alloc();
                    if (node->vector.match.name == NULL) {
                        mql_node_free(node);
                        return NULL;
                    }
                }
                match_labels->ptr[i] = NULL;
                if (metric_match_set_append(node->vector.match.name, pair) != 0) {
                    metric_match_pair_free(pair);
                    mql_node_free(node);
                    return NULL;
                }
                continue;
            }
            match_labels->ptr[i] = NULL;
            match_labels->ptr[n++] = pair;
        }
        match_labels->num = n;
    }

    return node;
}

/* Check the parameter of a consolidation function, the same way in the
 * brackets of a selector and in the ones of a range of steps: the function
 * has a parameter or it does not have it, and its value is valid. */
static bool mql_cfunc_check_param(const char *name, mql_cf_e cfunc, bool has_param, double arg,
                                  bool steps, char *errbuf, size_t errbuf_size)
{
    if (mql_cfunc_has_arg(cfunc) && !has_param) {
        if (steps)
            mql_node_error(errbuf, errbuf_size, "consolidation function '%s' needs a "
                           "parameter: [%s(<parameter>)(<range>):]", name, name);
        else
            mql_node_error(errbuf, errbuf_size, "consolidation function '%s' needs a "
                           "parameter: [%s(<parameter>)] or [%s(<parameter>)(<range>)]",
                           name, name, name);
        return false;
    }

    if (!mql_cfunc_has_arg(cfunc)) {
        if (has_param)
            mql_node_error(errbuf, errbuf_size, "consolidation function '%s' has no "
                                                "parameters", name);
        return !has_param;
    }

    if (isnan(arg)) {
        mql_node_error(errbuf, errbuf_size, "the parameter of a consolidation function "
                                            "cannot be NaN");
        return false;
    }

    if ((cfunc == MQL_CF_QUANTILE) && !((arg >= 0.0) && (arg <= 1.0))) {
        mql_node_error(errbuf, errbuf_size, "the parameter of consolidation function "
                       "'quantile' must be a number from 0 to 1, it is %g", arg);
        return false;
    }

    if ((cfunc == MQL_CF_PREDICT_LINEAR) && !isfinite(arg)) {
        mql_node_error(errbuf, errbuf_size, "the parameter of consolidation function "
                       "'predict_linear' must be a number of seconds");
        return false;
    }

    return true;
}

/* Value in milliseconds of a constant of the range of steps, 0 on error. The
 * value is rounded to milliseconds, like the range of a selector. */
static uint64_t mql_node_steps_ms(mql_const_t *expr, const char *what,
                                  char *errbuf, size_t errbuf_size)
{
    if (!mql_const_check(expr, errbuf, errbuf_size))
        return 0;

    if (!mql_const_fixed(expr)) {
        mql_node_error(errbuf, errbuf_size, "the %s of the steps cannot have start(), "
                       "end(), step() nor range(): the steps are its multiples, that do not "
                       "depend on the query. Without it they are the steps of the query",
                       what);
        return 0;
    }

    double seconds = mql_const_eval(expr, 0, 0, 0);
    if (!isfinite(seconds) || (seconds <= 0) || (llround(fmin(seconds, 1.0) * 1000.0) == 0)) {
        mql_node_error(errbuf, errbuf_size, "invalid %s of the steps: it must be greater "
                                            "than zero", what);
        return 0;
    }

    if ((seconds * 1000.0) > (double)MQL_DURATION_MAX) {
        mql_node_error(errbuf, errbuf_size, "invalid %s of the steps: it is too long", what);
        return 0;
    }

    return (uint64_t)llround(seconds * 1000.0);
}

mql_node_t *mql_node_range(mql_node_t *node, const char *func, mql_const_t *param,
                           mql_const_t *range, bool steps, mql_const_t *resolution,
                           char *errbuf, size_t errbuf_size)
{
    mql_node_t *call = NULL;

    if (node == NULL) {
        mql_node_error(errbuf, errbuf_size, "out of memory");
        goto error;
    }

    if (!steps) {
        /* A selector closed by a second at, that is not kept in its node */
        const mql_node_t *shifted = NULL;
        if ((node->kind == MQL_NODE_CALL) && (node->call.func == MQL_FUNC_SHIFT))
            shifted = mql_node_list_get(node->call.args, 0);
        bool closed = ((node->kind == MQL_NODE_VECTOR) && node->vector.closed &&
                       !node->vector.brackets) ||
                      ((shifted != NULL) && (shifted->kind == MQL_NODE_VECTOR) &&
                       !shifted->vector.brackets);
        if (closed) {
            mql_node_error(errbuf, errbuf_size, "the brackets of a selector go right after "
                           "it: before offset and at, and inside the parentheses, like in "
                           "metric[5m] offset 1h");
            goto error;
        }

        /* only a selector has samples */
        if (node->kind != MQL_NODE_VECTOR) {
            mql_node_error(errbuf, errbuf_size, "only a selector has samples: the range of "
                           "the values of an expression is a range of steps, with a colon "
                           "after it, like in [5m:] or [avg(5m):]");
            goto error;
        }
        return mql_node_brackets(node, func, param, range, errbuf, errbuf_size);
    }

    mql_cf_e cfunc = MQL_CF_LAST;
    double arg = 0.0;

    /* [<function>:]: only the name of a function, without the range */
    if ((func == NULL) && (range != NULL) && (range->kind == MQL_CONST_NAME) &&
        (range->name != NULL) && (strchr(range->name, '(') == NULL) &&
        mql_cfunc_get(range->name, &cfunc)) {
        if (mql_cfunc_has_arg(cfunc))
            mql_node_error(errbuf, errbuf_size, "a range of steps needs a range: "
                           "[%s(<parameter>)(<range>):]", range->name);
        else
            mql_node_error(errbuf, errbuf_size, "a range of steps needs a range: "
                           "[%s(<range>):]", range->name);
        goto error;
    }

    if (func != NULL) {
        if (!mql_cfunc_get(func, &cfunc)) {
            mql_cfunc_unknown_error(func, true, errbuf, errbuf_size);
            goto error;
        }
        /* the function has a parameter or not: its value is checked below */
        if ((mql_cfunc_has_arg(cfunc) != (param != NULL)) &&
            !mql_cfunc_check_param(func, cfunc, param != NULL, 0.0, true, errbuf, errbuf_size))
            goto error;
    }

    if (param != NULL) {
        if (!mql_const_check(param, errbuf, errbuf_size))
            goto error;
        if (!mql_const_fixed(param)) {
            mql_node_error(errbuf, errbuf_size, "the parameter of a consolidation function "
                                                "cannot have start(), end(), step() nor range()");
            goto error;
        }
        arg = mql_const_eval(param, 0, 0, 0);
        if (isnan(arg)) {
            mql_node_error(errbuf, errbuf_size, "the parameter of a consolidation function "
                                                "cannot be NaN");
            goto error;
        }
        /* a parameter without function is a syntax error: func is not NULL */
        if ((func != NULL) &&
            !mql_cfunc_check_param(func, cfunc, true, arg, true, errbuf, errbuf_size))
            goto error;
    }

    /* The range can have start(), end(), step() or range(), like the one of
       a selector: then it is known when the query is evaluated. The
       resolution cannot: with one the steps are its multiples, that do not
       depend on the query. */
    uint64_t window = 0;
    bool window_fixed = true;
    if (!mql_const_check(range, errbuf, errbuf_size))
        goto error;
    if (mql_const_fixed(range)) {
        window = mql_node_steps_ms(range, "range", errbuf, errbuf_size);
        if (window == 0)
            goto error;
    } else {
        window_fixed = false;
    }

    uint64_t resolution_ms = 0;
    if (resolution != NULL) {
        resolution_ms = mql_node_steps_ms(resolution, "resolution", errbuf, errbuf_size);
        if (resolution_ms == 0)
            goto error;
    }

    call = mql_node(MQL_NODE_CALL);
    if (call == NULL) {
        mql_node_error(errbuf, errbuf_size, "out of memory");
        goto error;
    }

    call->call.func = MQL_FUNC_MOVING;
    call->call.cfunc = cfunc;
    call->call.cfunc_set = func != NULL;
    call->call.cfarg = arg;
    call->call.window = window;
    call->call.resolution = resolution_ms;

    /* on error the expression is freed by the list */
    call->call.args = mql_node_list_append(NULL, node);
    node = NULL;
    if (call->call.args == NULL) {
        mql_node_error(errbuf, errbuf_size, "out of memory");
        goto error;
    }

    if (!window_fixed) {
        call->call.window_expr = range;
        range = NULL;
    }

    mql_const_free(param);
    mql_const_free(range);
    mql_const_free(resolution);

    return call;

error:
    mql_node_free(call);
    mql_node_free(node);
    mql_const_free(param);
    mql_const_free(range);
    mql_const_free(resolution);

    return NULL;
}

bool mql_node_brackets_hint(const mql_const_t *expr, char *errbuf, size_t errbuf_size)
{
    mql_cf_e cfunc = MQL_CF_LAST;

    if ((expr == NULL) || (expr->kind != MQL_CONST_NAME) || (expr->name == NULL) ||
        (expr->lexpr != NULL) || (expr->rexpr != NULL))
        return false;

    /* a function without arguments is not the name of a consolidation */
    size_t len = strlen(expr->name);
    if ((len > 0) && (expr->name[len - 1] == '('))
        return false;

    if (!mql_cfunc_get(expr->name, &cfunc)) {
        mql_cfunc_unknown_error(expr->name, false, errbuf, errbuf_size);
        return true;
    }

    mql_node_brackets_hint_cfunc(expr->name, cfunc, errbuf, errbuf_size);

    return true;
}

mql_node_t *mql_node_brackets(mql_node_t *node, const char *func, mql_const_t *param,
                              mql_const_t *range, char *errbuf, size_t errbuf_size)
{
    char *name = NULL;
    mql_cf_e cfunc = MQL_CF_LAST;
    bool has_arg = false;
    double arg = 0.0;
    uint64_t range_ms = 0;

    if (node == NULL) {
        mql_node_error(errbuf, errbuf_size, "out of memory");
        goto error;
    }

    /* [<function>]: only a name is the function, not a range */
    if ((func == NULL) && (range != NULL) && (range->kind == MQL_CONST_NAME) &&
        (range->name != NULL) && (strchr(range->name, '(') == NULL)) {
        name = strdup(range->name);
        if (name == NULL) {
            mql_node_error(errbuf, errbuf_size, "out of memory");
            goto error;
        }
        func = name;
        mql_const_free(range);
        range = NULL;
    }

    /* [<function>(<constant>)]: the parameter, if the function has one */
    if ((func != NULL) && (param == NULL) && (range != NULL) &&
        mql_cfunc_get(func, &cfunc) && mql_cfunc_has_arg(cfunc)) {
        param = range;
        range = NULL;
    }

    if (!mql_const_check(param, errbuf, errbuf_size) ||
        !mql_const_check(range, errbuf, errbuf_size))
        goto error;

    if (param != NULL) {
        if (!mql_const_fixed(param)) {
            mql_node_error(errbuf, errbuf_size, "the parameter of a consolidation function "
                                                "cannot have start(), end(), step() nor range()");
            goto error;
        }
        arg = mql_const_eval(param, 0, 0, 0);
        if (isnan(arg)) {
            mql_node_error(errbuf, errbuf_size, "the parameter of a consolidation function "
                                                "cannot be NaN");
            goto error;
        }
        has_arg = true;
        mql_const_free(param);
        param = NULL;
    }

    if ((range != NULL) && mql_const_fixed(range)) {
        double seconds = mql_const_eval(range, 0, 0, 0);
        if (isnan(seconds)) {
            mql_node_error(errbuf, errbuf_size, "invalid range: it is not a number");
            goto error;
        }
        if (seconds <= 0) {
            mql_node_error(errbuf, errbuf_size, "invalid range: it must be greater than zero");
            goto error;
        }
        if ((seconds * 1000.0) > (double)MQL_DURATION_MAX) {
            mql_node_error(errbuf, errbuf_size, "invalid range: it is too long");
            goto error;
        }
        range_ms = (uint64_t)llround(seconds * 1000.0);
        if (range_ms == 0) {
            mql_node_error(errbuf, errbuf_size, "invalid range: it must be greater than zero");
            goto error;
        }
        mql_const_free(range);
        range = NULL;
    }

    /* takes the ownership of the node and the range */
    node = mql_node_consolidation(node, func, has_arg, arg, range_ms, range,
                                  errbuf, errbuf_size);
    free(name);

    return node;

error:
    free(name);
    mql_node_free(node);
    mql_const_free(param);
    mql_const_free(range);

    return NULL;
}

mql_node_t *mql_node_consolidation (mql_node_t *node, const char *name, bool has_arg,
                                    double arg, uint64_t range, mql_const_t *range_expr,
                                    char *errbuf, size_t errbuf_size)
{
    if (node == NULL) {
        mql_const_free(range_expr);
        return NULL;
    }

    if ((node->kind != MQL_NODE_VECTOR) || node->vector.brackets) {
        if (node->kind == MQL_NODE_VECTOR)
            mql_node_error(errbuf, errbuf_size, "the selector already has brackets: the "
                           "function and the range of its samples are written only once");
        else
            mql_node_error(errbuf, errbuf_size, "only a selector has samples");
        mql_node_free(node);
        mql_const_free(range_expr);
        return NULL;
    }

    node->vector.brackets = true;
    node->vector.range = range;
    node->vector.range_expr = range_expr;

    if (name == NULL)
        return node;

    mql_cf_e cfunc = MQL_CF_LAST;
    if (!mql_cfunc_get(name, &cfunc)) {
        /* only a name, or a name with something between parentheses */
        mql_cfunc_unknown_error(name, has_arg || (range != 0) || (range_expr != NULL),
                                errbuf, errbuf_size);
        mql_node_free(node);
        return NULL;
    }

    if (!mql_cfunc_check_param(name, cfunc, has_arg, arg, false, errbuf, errbuf_size)) {
        mql_node_free(node);
        return NULL;
    }

    node->vector.cfunc = cfunc;
    node->vector.cfunc_set = true;
    node->vector.cfarg = has_arg ? arg : 0.0;

    return node;
}

mql_node_t *mql_node_string (char *string)
{
    mql_node_t *node = mql_node(MQL_NODE_STRING);
    if (node == NULL)
        return NULL;

    node->string = strdup(string);
    if (node->string == NULL) {
        mql_node_free(node);
        return NULL;
    }

    return node;
}

mql_node_t *mql_node_number (double number)
{
    mql_node_t *node = mql_node(MQL_NODE_NUMBER);
    if (node == NULL)
        return NULL;

    node->number = number;

    return node;
}


mql_labels_t *mql_labels_append(mql_labels_t *labels, char *label)
{
    if (labels == NULL) {
        labels = calloc (1, sizeof(*labels));
        if (labels == NULL)
            return NULL;
    }

    /* An empty list of labels: on () */
    if (label == NULL)
        return labels;

    char **tmp = realloc(labels->labels, sizeof(char *)*(labels->num+1));
    if (tmp == NULL) {
        mql_labels_free(labels);
        return NULL;
    }
    labels->labels = tmp;

    labels->labels[labels->num] = strdup(label);
    if (labels->labels[labels->num] == NULL) {
        mql_labels_free(labels);
        return NULL;
    }
    labels->num++;

    return labels;
}

mql_node_group_mod_t *mql_node_group_mod (bool bool_mod)
{
    mql_node_group_mod_t *mod = calloc (1, sizeof(mql_node_group_mod_t));
    if (mod == NULL)
        return NULL;

    mod->bool_mod = bool_mod;
    return mod;
}

mql_node_group_mod_t *mql_node_group_mod_inclexcl(mql_node_group_mod_t *mod, mql_inclexcl_e op,
                                                                             mql_labels_t *labels)
{
    if (mod == NULL)
        return NULL;

    mod->inclexcl_op = op;
    mod->inclexcl_labels = labels;
    return mod;
}

mql_node_group_mod_t *mql_node_group_mod_group(mql_node_group_mod_t *mod, mql_group_e op)
{
    if (mod == NULL)
        return NULL;

    mod->group_op = op;
    return mod;
}

mql_node_list_t *mql_node_list_append(mql_node_list_t *list, mql_node_t *expr)
{
    if (expr == NULL) {
        mql_node_list_free(list);
        return NULL;
    }

    mql_node_list_t *node_list = calloc (1, sizeof(*node_list));
    if (node_list == NULL) {
        mql_node_free(expr);
        mql_node_list_free(list);
        return NULL;
    }
    node_list->expr = expr;

    if (list != NULL) {
        mql_node_list_t *end = list;
        while (end != NULL) {
            if (end->next == NULL)
                break;
            end = end->next;
        }
        end->next = node_list;
        return list;
    }

    return node_list;
}

/* Types of the expressions: a number is a vector. */
typedef enum {
    MQL_TYPE_ERROR  = 0,
    MQL_TYPE_VECTOR = 1,
    MQL_TYPE_STRING = 2,
} mql_type_e;

typedef struct {
    char *errbuf;
    size_t errbuf_size;
    mql_location_t *loc;
} mql_validate_t;

static const char *mql_type2str(unsigned int type)
{
    switch (type) {
    case MQL_TYPE_VECTOR:
        return "vector";
    case MQL_TYPE_STRING:
        return "string";
    default:
        break;
    }
    return "unknown";
}

__attribute__((format(printf, 3, 4)))
static mql_type_e mql_validate_error(mql_validate_t *ctx, const mql_node_t *node,
                                     const char *format, ...)
{
    if ((ctx->errbuf != NULL) && (ctx->errbuf_size > 0)) {
        va_list ap;
        va_start(ap, format);
        vsnprintf(ctx->errbuf, ctx->errbuf_size, format, ap);
        va_end(ap);
    }

    if ((ctx->loc != NULL) && (node != NULL))
        *ctx->loc = node->loc;

    return MQL_TYPE_ERROR;
}

/* The matcher is true for the empty string, that is the value of a label
 * that does not exist: alone it selects all the series. */
static bool mql_match_pair_matches_empty(const metric_match_pair_t *pair)
{
    switch (pair->op) {
    case METRIC_MATCH_OP_NONE:
        break;
    case METRIC_MATCH_OP_EQL:
    case METRIC_MATCH_OP_NEQ:
        if (pair->value.string == NULL)
            return pair->op == METRIC_MATCH_OP_EQL;
        return mql_match_value(pair, "");
    case METRIC_MATCH_OP_EQL_REGEX:
    case METRIC_MATCH_OP_NEQ_REGEX:
        if (pair->value.regex == NULL)
            return pair->op == METRIC_MATCH_OP_EQL_REGEX;
        return mql_match_value(pair, "");
    case METRIC_MATCH_OP_EXISTS:
        return false;
    case METRIC_MATCH_OP_NEXISTS:
        return true;
    }
    return true;
}

static mql_type_e mql_validate_vector(mql_validate_t *ctx, const mql_node_t *node)
{
    const metric_match_set_t *sets[] = { node->vector.match.name, node->vector.match.labels };

    /* The name before the braces is a matcher of __name__: with another one
       the selector would be empty unless both say the same. */
    if (node->vector.named && (sets[0] != NULL) && (sets[0]->num > 1)) {
        const metric_match_pair_t *pair = sets[0]->ptr[0];
        return mql_validate_error(ctx, node, "the name of the metric '%s' cannot be used "
                                  "with a matcher of the label __name__",
                                  (pair != NULL) && (pair->value.string != NULL)
                                  ? pair->value.string : "");
    }

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(sets); i++) {
        if (sets[i] == NULL)
            continue;
        for (size_t j = 0; j < sets[i]->num; j++) {
            const metric_match_pair_t *pair = sets[i]->ptr[j];
            if ((pair != NULL) && !mql_match_pair_matches_empty(pair))
                return MQL_TYPE_VECTOR;
        }
    }

    return mql_validate_error(ctx, node, "vector selector must contain at least one matcher "
                                         "that does not match the empty string");
}

static mql_type_e mql_validate_node(mql_validate_t *ctx, const mql_node_t *node, unsigned int depth);

/* The chain of binary nodes that hangs from the left operand of node, the
 * outermost one first: 'a + b - c' is ((a + b) - c), a chain of two nodes.
 * The operators are left associative, so that a long expression without
 * parentheses is a deep tree only by this side, and it is walked with a
 * loop to not spend a level of the stack per operator. */
const mql_node_t **mql_node_binary_chain(const mql_node_t *node, size_t *num)
{
    size_t n = 0;
    for (const mql_node_t *cur = node; (cur != NULL) && (cur->kind == MQL_NODE_BINARY);
         cur = cur->binary.lexpr)
        n++;

    *num = n;
    if (n == 0)
        return NULL;

    const mql_node_t **chain = malloc(n * sizeof(*chain));
    if (chain == NULL)
        return NULL;

    n = 0;
    for (const mql_node_t *cur = node; (cur != NULL) && (cur->kind == MQL_NODE_BINARY);
         cur = cur->binary.lexpr)
        chain[n++] = cur;

    return chain;
}

/* The value of the expression never has labels, whatever the data is: a
 * number, the time, an aggregation without labels and the operations between
 * them. It is only true when it is sure: an expression that can have labels,
 * like a selector, is not one of them even if its series do not have any. */
static bool mql_node_unlabeled(const mql_node_t *node)
{
    if (node == NULL)
        return false;

    switch (node->kind) {
    case MQL_NODE_NUMBER:
        return true;
    case MQL_NODE_STRING:
    case MQL_NODE_VECTOR:
        return false;
    case MQL_NODE_UNARY:
        return mql_node_unlabeled(node->unary.expr);
    case MQL_NODE_BINARY:
        /* the series of 'and' and 'unless' are the ones of the left side */
        if ((node->binary.op == MQL_BINARY_OP_AND) || (node->binary.op == MQL_BINARY_OP_UNLESS))
            return mql_node_unlabeled(node->binary.lexpr);
        return mql_node_unlabeled(node->binary.lexpr) && mql_node_unlabeled(node->binary.rexpr);
    case MQL_NODE_AGGREGATE:
        switch (node->aggregate.op) {
        case MQL_AGGREGATE_OP_TOPK:
        case MQL_AGGREGATE_OP_BOTTOMK:
            /* the series of the vector */
            return mql_node_unlabeled(mql_node_list_get(node->aggregate.args, 0));
        case MQL_AGGREGATE_OP_COUNT_VALUES:
            /* the label with the value */
            return false;
        default:
            break;
        }
        /* one group without labels: no modifier or an empty list of on */
        return (node->aggregate.modifier == MQL_INCLEXCL_NONE) ||
               ((node->aggregate.modifier == MQL_INCLEXCL_ON) &&
                ((node->aggregate.labels == NULL) || (node->aggregate.labels->num == 0)));
    case MQL_NODE_CALL:
        switch (node->call.func) {
        case MQL_FUNC_TIME:
        case MQL_FUNC_PI:
        case MQL_FUNC_START:
        case MQL_FUNC_END:
        case MQL_FUNC_STEP:
        case MQL_FUNC_RANGE:
        case MQL_FUNC_MAX_OF:
        case MQL_FUNC_MIN_OF:
            return true;
        case MQL_FUNC_ABSENT: {
            /* with a selector it has the labels of its matchers, also when
               the selector is followed by offset, at or a range of steps */
            const mql_node_t *arg = mql_node_list_get(node->call.args, 0);
            return (arg != NULL) && (mql_node_selector(arg) == NULL);
        }
        case MQL_FUNC_LABEL_REPLACE:
        case MQL_FUNC_LABEL_JOIN:
        case MQL_FUNC_LABEL_SET:
        case MQL_FUNC_LABEL_COPY:
        case MQL_FUNC_PROJECT:
        case MQL_FUNC_HISTOGRAM_QUANTILE:
            /* the functions of labels can add them */
            return false;
        case MQL_FUNC_CLAMP:
        case MQL_FUNC_CLAMP_MAX:
        case MQL_FUNC_CLAMP_MIN:
        case MQL_FUNC_ATAN2:
        case MQL_FUNC_FILL:
            /* the labels of any of their vectors */
            for (const mql_node_list_t *arg = node->call.args; arg != NULL; arg = arg->next) {
                if (!mql_node_unlabeled(arg->expr))
                    return false;
            }
            return node->call.args != NULL;
        default:
            /* the functions of a vector, offset, at and the ranges of steps
               keep the labels of their vector: round has a constant after it */
            return mql_node_unlabeled(mql_node_list_get(node->call.args, 0));
        }
    }

    return false;
}

/* The modifiers on and ignoring match the series by their labels. */
static bool mql_mod_matches_labels(const mql_node_group_mod_t *mod)
{
    if ((mod == NULL) || (mod->inclexcl_op == MQL_INCLEXCL_NONE))
        return false;

    /* on () matches all the series with all of them: also one without labels */
    if ((mod->inclexcl_op == MQL_INCLEXCL_ON) &&
        ((mod->inclexcl_labels == NULL) || (mod->inclexcl_labels->num == 0)))
        return false;

    return true;
}

/* With on or ignoring an operand without labels, like a number, is not
 * applied to all the series of the other one: it only matches the series
 * that do not have the labels of the matching, the result is empty or it
 * depends on the labels that the series have. It is a mistake in the query.
 * Two operands without labels match each other with any modifier. */
static mql_type_e mql_validate_unlabeled(mql_validate_t *ctx, const mql_node_group_mod_t *mod,
                                         const mql_node_t *first, const mql_node_t *other,
                                         const char *what, const char *name)
{
    if (!mql_mod_matches_labels(mod))
        return MQL_TYPE_VECTOR;

    bool first_unlabeled = mql_node_unlabeled(first);
    bool other_unlabeled = mql_node_unlabeled(other);
    if (first_unlabeled == other_unlabeled)
        return MQL_TYPE_VECTOR;

    const char *modifier = mod->inclexcl_op == MQL_INCLEXCL_ON ? "on" : "ignoring";

    return mql_validate_error(ctx, first_unlabeled ? first : other, "the modifier '%s' of %s "
                              "'%s' matches the series by their labels, and this expression "
                              "never has labels: without the modifier it is applied to all "
                              "the series", modifier, what, name);
}

/* The name of the metric is never used to match the series of two vectors,
 * to combine different metrics: only on (__name__, ...) uses it. In the list
 * of ignoring it does nothing, and it is not what it seems: in an aggregation
 * and in a projection the same list removes the name. It is a mistake in the
 * query, usually a projection of the operand written without "labels". */
static mql_type_e mql_validate_ignoring_name(mql_validate_t *ctx, const mql_node_t *node,
                                             const mql_node_group_mod_t *mod,
                                             const char *what, const char *name)
{
    if ((mod == NULL) || (mod->inclexcl_op != MQL_INCLEXCL_IGNORING) ||
        !mql_labels_has(mod->inclexcl_labels, "__name__"))
        return MQL_TYPE_VECTOR;

    return mql_validate_error(ctx, node, "the modifier 'ignoring' of %s '%s' cannot have "
                              "__name__: the name of the metric is never used to match the "
                              "series, only on (__name__, ...) uses it. To remove the name "
                              "of an operand: labels ignoring (__name__) (<vector>)",
                              what, name);
}

bool mql_node_clamp_unmatched(const mql_node_call_t *call, const mql_node_t *limit)
{
    if ((call == NULL) || (call->func != MQL_FUNC_CLAMP) || !mql_mod_matches_labels(call->mod))
        return false;

    const mql_node_t *vector = mql_node_list_get(call->args, 0);
    const mql_node_t *min = mql_node_list_get(call->args, 1);
    const mql_node_t *max = mql_node_list_get(call->args, 2);
    if ((vector == NULL) || (min == NULL) || (max == NULL) || ((limit != min) && (limit != max)))
        return false;

    /* a vector without labels is matched with both limits the same way */
    if (mql_node_unlabeled(vector) || !mql_node_unlabeled(limit))
        return false;

    /* the modifier is of the other limit: if none of them has labels it is
       of nothing, a mistake in the query */
    return !mql_node_unlabeled(limit == min ? max : min);
}

static mql_type_e mql_validate_binary_types(mql_validate_t *ctx, const mql_node_t *node,
                                            mql_type_e ltype, mql_type_e rtype)
{
    const mql_node_binary_t *binary = &node->binary;
    const char *op = mql_binary_op2str(binary->op);

    if (ltype == MQL_TYPE_STRING)
        return mql_validate_error(ctx, binary->lexpr, "invalid type for the left operand of "
                                  "'%s': expected vector, got string", op);
    if (rtype == MQL_TYPE_STRING)
        return mql_validate_error(ctx, binary->rexpr, "invalid type for the right operand of "
                                  "'%s': expected vector, got string", op);

    bool is_set = (binary->op == MQL_BINARY_OP_AND) || (binary->op == MQL_BINARY_OP_OR) ||
                  (binary->op == MQL_BINARY_OP_UNLESS);
    bool is_comparison = (binary->op == MQL_BINARY_OP_EQLC) || (binary->op == MQL_BINARY_OP_NEQ) ||
                         (binary->op == MQL_BINARY_OP_GTR) || (binary->op == MQL_BINARY_OP_GTE) ||
                         (binary->op == MQL_BINARY_OP_LSS) || (binary->op == MQL_BINARY_OP_LTE);
    const mql_node_group_mod_t *mod = binary->mod;

    if (mod == NULL)
        return MQL_TYPE_VECTOR;

    if (mod->bool_mod && !is_comparison)
        return mql_validate_error(ctx, node,
                                  "bool modifier can only be used on comparison operators");

    if (is_set && (mod->group_op != MQL_GROUP_NONE))
        return mql_validate_error(ctx, node, "%s is not allowed for '%s' operation",
                                  mod->group_op == MQL_GROUP_LEFT ? "group_left"
                                                                  : "group_right", op);

    if (mql_validate_ignoring_name(ctx, node, mod, "operator", op) == MQL_TYPE_ERROR)
        return MQL_TYPE_ERROR;

    return mql_validate_unlabeled(ctx, mod, binary->lexpr, binary->rexpr, "operator", op);
}

/* The chain of the left operands is one level: only the operands of the
 * chain are nested, in the same order in which they are evaluated. */
static mql_type_e mql_validate_binary(mql_validate_t *ctx, const mql_node_t *node,
                                      unsigned int depth)
{
    size_t num = 0;
    const mql_node_t **chain = mql_node_binary_chain(node, &num);
    if (chain == NULL)
        return mql_validate_error(ctx, node, "out of memory");

    mql_type_e type = mql_validate_node(ctx, chain[num - 1]->binary.lexpr, depth + 1);

    for (size_t i = num; (i > 0) && (type != MQL_TYPE_ERROR); i--) {
        mql_type_e rtype = mql_validate_node(ctx, chain[i - 1]->binary.rexpr, depth + 1);
        if (rtype == MQL_TYPE_ERROR)
            type = MQL_TYPE_ERROR;
        else
            type = mql_validate_binary_types(ctx, chain[i - 1], type, rtype);
    }

    free(chain);

    return type;
}

/* Check the arguments: the argument i must have one of the types of
 * types[i], the arguments after the first num_types ones the types of rest. */
static int mql_validate_args(mql_validate_t *ctx, const mql_node_t *node, const char *kind,
                             const char *name, const mql_node_list_t *args, unsigned int depth,
                             size_t min, size_t max, size_t num_types,
                             const unsigned int *types, unsigned int rest)
{
    size_t argc = 0;
    for (const mql_node_list_t *arg = args; arg != NULL; arg = arg->next)
        argc++;

    if (argc > MQL_ARGS_MAX) {
        mql_validate_error(ctx, node, "too many arguments for %s '%s': the maximum is %d, "
                           "got %zu", kind, name, MQL_ARGS_MAX, argc);
        return -1;
    }

    if ((argc < min) || (argc > max)) {
        if (min == max)
            mql_validate_error(ctx, node, "wrong number of arguments for %s '%s': "
                               "expected %zu, got %zu", kind, name, min, argc);
        else if (max == SIZE_MAX)
            mql_validate_error(ctx, node, "wrong number of arguments for %s '%s': "
                               "expected at least %zu, got %zu", kind, name, min, argc);
        else
            mql_validate_error(ctx, node, "wrong number of arguments for %s '%s': "
                               "expected from %zu to %zu, got %zu", kind, name, min, max, argc);
        return -1;
    }

    size_t i = 0;
    for (const mql_node_list_t *arg = args; arg != NULL; arg = arg->next, i++) {
        mql_type_e type = mql_validate_node(ctx, arg->expr, depth + 1);
        if (type == MQL_TYPE_ERROR)
            return -1;

        unsigned int expected = i < num_types ? types[i] : rest;
        if ((type & expected) == 0) {
            mql_validate_error(ctx, arg->expr, "invalid type for the argument %zu of %s '%s': "
                               "expected %s, got %s", i + 1, kind, name,
                               mql_type2str(expected), mql_type2str(type));
            return -1;
        }
    }

    return 0;
}

/* The parameters of the functions (the k of topk, the quantile, the limits of
 * clamp ...) are not data: they must be constants, a number or an operation
 * between numbers. Check the argument n (the first one is 1) if it exists. */
typedef enum {
    MQL_PARAM_QUANTILE, /* a number from 0 to 1 */
    MQL_PARAM_COUNT,    /* an integer greater than zero */
    MQL_PARAM_POSITIVE, /* a number greater than zero */
} mql_param_e;

/* The value is valid for the kind of parameter, if it is not the message
 * says what the parameter must be. */
static bool mql_param_valid(mql_param_e kind, double number, const char **must)
{
    switch (kind) {
    case MQL_PARAM_QUANTILE:
        *must = "a number from 0 to 1";
        return (number >= 0.0) && (number <= 1.0);
    case MQL_PARAM_COUNT:
        *must = "an integer greater than zero";
        return isfinite(number) && (number >= 1.0) && (number == floor(number));
    case MQL_PARAM_POSITIVE:
        *must = "a number greater than zero";
        return isfinite(number) && (number > 0.0);
    }

    return false;
}

static int mql_validate_constant(mql_validate_t *ctx, const char *name,
                                 const mql_node_list_t *args, size_t n, mql_param_e kind)
{
    const mql_node_list_t *arg = args;
    for (size_t i = 1; (arg != NULL) && (i < n); i++)
        arg = arg->next;

    if (arg == NULL)
        return 0;

    double number = 0.0;
    if (!mql_node_constant(arg->expr, &number)) {
        mql_validate_error(ctx, arg->expr, "the argument %zu of function '%s' must be "
                                           "a constant", n, name);
        return -1;
    }

    /* A value that is not valid is a mistake in the query, not a result */
    const char *must = "";
    if (!mql_param_valid(kind, number, &must)) {
        mql_validate_error(ctx, arg->expr, "the argument %zu of function '%s' must be %s, "
                                           "it is %g", n, name, must, number);
        return -1;
    }

    return 0;
}

/* The vector is always the first argument of a function. The functions that
 * have a parameter are written in other languages with the parameter first,
 * topk(3, vector): a first argument that is what the second one must be, and
 * a second one that is not, is that mistake. The error says the order, the
 * one of the type or of the constant would be of the wrong argument.
 * string is true if the parameter is a string, a constant if it is false. */
static bool mql_validate_swapped(mql_validate_t *ctx, const mql_node_t *node, const char *name,
                                 const mql_node_list_t *args, bool string, const char *param)
{
    if ((args == NULL) || (args->next == NULL) || (args->next->next != NULL))
        return false;

    const mql_node_t *first = args->expr;
    const mql_node_t *second = args->next->expr;
    if ((first == NULL) || (second == NULL) || (second->kind == MQL_NODE_STRING))
        return false;

    double number = 0.0;
    if (string) {
        if (first->kind != MQL_NODE_STRING)
            return false;
    } else if (!mql_node_constant(first, &number) || mql_node_constant(second, &number)) {
        return false;
    }

    mql_validate_error(ctx, node, "the vector is the first argument of function '%s': "
                                  "%s(<vector>, <%s>)", name, name, param);

    return true;
}

static mql_type_e mql_validate_aggregate(mql_validate_t *ctx, const mql_node_t *node,
                                         unsigned int depth)
{
    const mql_node_aggregate_t *agg = &node->aggregate;
    const char *name = mql_aggregate_op2str(agg->op);
    /* The vector is the first argument */
    unsigned int types[2] = { MQL_TYPE_VECTOR, MQL_TYPE_VECTOR };
    size_t num = 1;

    switch (agg->op) {
    case MQL_AGGREGATE_OP_TOPK:
    case MQL_AGGREGATE_OP_BOTTOMK:
    case MQL_AGGREGATE_OP_QUANTILE:
        num = 2;
        break;
    case MQL_AGGREGATE_OP_COUNT_VALUES:
        types[1] = MQL_TYPE_STRING;
        num = 2;
        break;
    default:
        break;
    }

    if (name == NULL)
        return mql_validate_error(ctx, node, "unknown function");

    switch (agg->op) {
    case MQL_AGGREGATE_OP_TOPK:
    case MQL_AGGREGATE_OP_BOTTOMK:
        if (mql_validate_swapped(ctx, node, name, agg->args, false, "k"))
            return MQL_TYPE_ERROR;
        break;
    case MQL_AGGREGATE_OP_QUANTILE:
        if (mql_validate_swapped(ctx, node, name, agg->args, false, "quantile"))
            return MQL_TYPE_ERROR;
        break;
    case MQL_AGGREGATE_OP_COUNT_VALUES:
        if (mql_validate_swapped(ctx, node, name, agg->args, true, "label"))
            return MQL_TYPE_ERROR;
        break;
    default:
        break;
    }

    if (mql_validate_args(ctx, node, "function", name, agg->args, depth,
                          num, num, num, types, 0) != 0)
        return MQL_TYPE_ERROR;

    if (((agg->op == MQL_AGGREGATE_OP_TOPK) || (agg->op == MQL_AGGREGATE_OP_BOTTOMK)) &&
        (mql_validate_constant(ctx, name, agg->args, 2, MQL_PARAM_COUNT) != 0))
        return MQL_TYPE_ERROR;

    if ((agg->op == MQL_AGGREGATE_OP_QUANTILE) &&
        (mql_validate_constant(ctx, name, agg->args, 2, MQL_PARAM_QUANTILE) != 0))
        return MQL_TYPE_ERROR;

    if (agg->op == MQL_AGGREGATE_OP_COUNT_VALUES) {
        const mql_node_t *label = agg->args->next->expr;
        if ((label->kind == MQL_NODE_STRING) && !mql_islabel(label->string))
            return mql_validate_error(ctx, label, "invalid label name '%s' for 'count_values'",
                                      label->string);
        /* the values are not names of metrics */
        if ((label->kind == MQL_NODE_STRING) && (strcmp(label->string, "__name__") == 0))
            return mql_validate_error(ctx, label, "the label of 'count_values' cannot be "
                                      "__name__: a value is not the name of a metric");
    }

    return MQL_TYPE_VECTOR;
}

/* label_replace(vector, dst, replacement, src, regex): the regular expression
 * was compiled when the node was built, and the replacement can only have
 * references to its groups: $N or ${N}, and $$ for a '$'. */
static mql_type_e mql_validate_label_replace(mql_validate_t *ctx, const mql_node_call_t *call)
{
    const mql_node_t *replacement = mql_node_list_get(call->args, 2);
    const mql_node_t *regex = mql_node_list_get(call->args, 4);

    if ((replacement == NULL) || (replacement->kind != MQL_NODE_STRING) ||
        (regex == NULL) || (regex->kind != MQL_NODE_STRING))
        return mql_validate_error(ctx, NULL, "invalid arguments for 'label_replace'");

    if (call->regex == NULL) {
        /* compile it again to know the reason */
        char reason[128] = "";
        regex_t preg;
        if (mql_regex_compile(regex->string, &preg, reason, sizeof(reason)) == 0) {
            regfree(&preg);
            return mql_validate_error(ctx, regex, "out of memory");
        }
        return mql_validate_error(ctx, regex, "invalid regular expression '%s' for "
                                  "'label_replace': %s", regex->string, reason);
    }

    size_t groups = call->regex->re_nsub;

    mql_group_ref_t ref = {0};
    const char *c = replacement->string;
    while (mql_group_ref_next(&c, &ref)) {
        if (!ref.reference)
            continue;
        if (!ref.numeric)
            return mql_validate_error(ctx, replacement, "invalid reference '%.*s' in the "
                                      "replacement of 'label_replace': a group is a number, "
                                      "$N or ${N}, and a '$' is written $$",
                                      (int)ref.len, ref.start);
        if (ref.group > groups)
            return mql_validate_error(ctx, replacement, "invalid reference '%.*s' in the "
                                      "replacement of 'label_replace': the regular "
                                      "expression has %zu group%s", (int)ref.len, ref.start,
                                      groups, groups == 1 ? "" : "s");
    }

    return MQL_TYPE_VECTOR;
}

static mql_type_e mql_validate_call(mql_validate_t *ctx, const mql_node_t *node,
                                    unsigned int depth)
{
    const mql_node_call_t *call = &node->call;
    const char *name = mql_call2str(call);
    /* the parameters are constants: numbers, that are vectors too */
    unsigned int types[3] = { MQL_TYPE_VECTOR, MQL_TYPE_VECTOR, MQL_TYPE_VECTOR };
    unsigned int rest = 0;
    size_t num_types = 1;
    size_t min = 1;
    size_t max = 1;
    mql_type_e result = MQL_TYPE_VECTOR;

    if (name == NULL)
        return mql_validate_error(ctx, node, "unknown function");

    /* offset, at and the brackets of the steps are not functions of the
       language: they follow an expression, that must be a vector */
    if ((call->func == MQL_FUNC_SHIFT) || (call->func == MQL_FUNC_MOVING)) {
        const mql_node_t *expr = mql_node_list_get(call->args, 0);
        mql_type_e type = mql_validate_node(ctx, expr, depth + 1);
        if (type == MQL_TYPE_ERROR)
            return MQL_TYPE_ERROR;
        if (type != MQL_TYPE_VECTOR) {
            if (call->func == MQL_FUNC_MOVING)
                return mql_validate_error(ctx, expr, "invalid type for the expression before "
                                          "the brackets: expected vector, got %s",
                                          mql_type2str(type));
            return mql_validate_error(ctx, expr, "invalid type for the expression before "
                                      "'%s': expected vector, got %s", name,
                                      mql_type2str(type));
        }
        return MQL_TYPE_VECTOR;
    }

    switch (call->func) {
    case MQL_FUNC_TIME:
    case MQL_FUNC_PI:
    case MQL_FUNC_START:
    case MQL_FUNC_END:
    case MQL_FUNC_STEP:
    case MQL_FUNC_RANGE:
        min = 0;
        max = 0;
        break;
    case MQL_FUNC_MAX_OF:
    case MQL_FUNC_MIN_OF:
        min = 2;
        max = 2;
        num_types = 2;
        break;
    case MQL_FUNC_ROUND:
        max = 2;
        num_types = 2;
        break;
    case MQL_FUNC_CLAMP:
        min = 3;
        max = 3;
        num_types = 3;
        break;
    case MQL_FUNC_CLAMP_MAX:
    case MQL_FUNC_CLAMP_MIN:
        min = 2;
        max = 2;
        num_types = 2;
        break;
    case MQL_FUNC_HISTOGRAM_QUANTILE:
        /* vector and quantile */
        min = 2;
        max = 2;
        num_types = 2;
        break;
    case MQL_FUNC_LABEL_COPY:
    case MQL_FUNC_FILL:
        /* two vectors */
        min = 2;
        max = 2;
        num_types = 2;
        break;
    case MQL_FUNC_ATAN2:
        min = 2;
        max = 2;
        num_types = 2;
        break;
    case MQL_FUNC_LABEL_REPLACE:
        min = 5;
        max = 5;
        rest = MQL_TYPE_STRING;
        break;
    case MQL_FUNC_LABEL_JOIN:
        /* at least one label to join: without them it would only remove the
           destination, that is what label_set with an empty value does */
        min = 4;
        max = SIZE_MAX;
        rest = MQL_TYPE_STRING;
        break;
    case MQL_FUNC_LABEL_SET:
        min = 3;
        max = 3;
        rest = MQL_TYPE_STRING;
        break;
    default:
        /* one vector */
        break;
    }

    if ((call->func == MQL_FUNC_HISTOGRAM_QUANTILE) &&
        mql_validate_swapped(ctx, node, name, call->args, false, "quantile"))
        return MQL_TYPE_ERROR;

    if (mql_validate_args(ctx, node, "function", name, call->args, depth,
                          min, max, num_types, types, rest) != 0)
        return MQL_TYPE_ERROR;

    /* The strings that are names of labels: the destination of label_set,
       label_replace and label_join. The name of the metric is __name__. */
    if ((call->func == MQL_FUNC_LABEL_SET) || (call->func == MQL_FUNC_LABEL_REPLACE) ||
        (call->func == MQL_FUNC_LABEL_JOIN)) {
        const mql_node_t *label = call->args->next->expr;
        if ((label->kind == MQL_NODE_STRING) && !mql_islabel(label->string))
            return mql_validate_error(ctx, label, "invalid label name '%s' for '%s'",
                                      label->string, name);
    }

    /* The strings that are names of labels to read: the source of
       label_replace and the sources of label_join. A label that the series
       do not have is valid, a name that no label can have is a mistake. */
    if ((call->func == MQL_FUNC_LABEL_REPLACE) || (call->func == MQL_FUNC_LABEL_JOIN)) {
        const mql_node_list_t *arg = call->args->next->next->next;
        for (; arg != NULL; arg = arg->next) {
            const mql_node_t *label = arg->expr;
            if ((label->kind == MQL_NODE_STRING) && !mql_islabel(label->string))
                return mql_validate_error(ctx, label, "invalid label name '%s' for '%s'",
                                          label->string, name);
            if (call->func == MQL_FUNC_LABEL_REPLACE)
                break;
        }
    }

    /* label_set(vector, "__name__", value): the value is the name of a metric,
       an empty one removes it. In label_replace and label_join the value
       depends on the labels of every series: it is checked when the query is
       evaluated. */
    if (call->func == MQL_FUNC_LABEL_SET) {
        const mql_node_t *label = call->args->next->expr;
        const mql_node_t *value = call->args->next->next->expr;
        if ((label->kind == MQL_NODE_STRING) && (value->kind == MQL_NODE_STRING) &&
            (strcmp(label->string, "__name__") == 0) && (value->string[0] != '\0') &&
            !mql_ismetric(value->string))
            return mql_validate_error(ctx, value, "invalid metric name '%.64s' for "
                                      "'label_set': " MQL_METRIC_NAME_RULE, value->string);
    }

    if (call->func == MQL_FUNC_LABEL_REPLACE) {
        mql_type_e type = mql_validate_label_replace(ctx, call);
        if (type == MQL_TYPE_ERROR)
            return MQL_TYPE_ERROR;
    }

    /* max_of and min_of are functions of two numbers, not of the series of
       two vectors, that have clamp_min and clamp_max: their arguments are
       expressions that never have labels, a number in every step. */
    if ((call->func == MQL_FUNC_MAX_OF) || (call->func == MQL_FUNC_MIN_OF)) {
        size_t n = 1;
        for (const mql_node_list_t *arg = call->args; arg != NULL; arg = arg->next, n++) {
            if (!mql_node_unlabeled(arg->expr))
                return mql_validate_error(ctx, arg->expr, "the argument %zu of function '%s' "
                                          "must be a number: an expression that never has "
                                          "labels, like a constant, time() or an aggregation "
                                          "without labels", n, name);
        }
    }

    /* The functions of two vectors match their series like an operator: the
       first argument with every one of the other ones. */
    switch (call->func) {
    case MQL_FUNC_CLAMP:
    case MQL_FUNC_CLAMP_MAX:
    case MQL_FUNC_CLAMP_MIN:
    case MQL_FUNC_ATAN2:
    case MQL_FUNC_FILL:
    case MQL_FUNC_LABEL_COPY:
        if (mql_validate_ignoring_name(ctx, node, call->mod, "function", name) ==
            MQL_TYPE_ERROR)
            return MQL_TYPE_ERROR;
        for (const mql_node_list_t *arg = call->args->next; arg != NULL; arg = arg->next) {
            /* a limit of clamp without labels when the other one has them */
            if (mql_node_clamp_unmatched(call, arg->expr))
                continue;
            if (mql_validate_unlabeled(ctx, call->mod, call->args->expr, arg->expr,
                                       "function", name) == MQL_TYPE_ERROR)
                return MQL_TYPE_ERROR;
        }
        break;
    default:
        break;
    }

    /* The limits of clamp are vectors, matched with the first argument by
       their labels: a number is a vector too. */
    switch (call->func) {
    case MQL_FUNC_ROUND:
        if (mql_validate_constant(ctx, name, call->args, 2, MQL_PARAM_POSITIVE) != 0)
            return MQL_TYPE_ERROR;
        break;
    case MQL_FUNC_HISTOGRAM_QUANTILE:
        if (mql_validate_constant(ctx, name, call->args, 2, MQL_PARAM_QUANTILE) != 0)
            return MQL_TYPE_ERROR;
        break;
    default:
        break;
    }

    return result;
}

static mql_type_e mql_validate_node(mql_validate_t *ctx, const mql_node_t *node, unsigned int depth)
{
    if (node == NULL)
        return mql_validate_error(ctx, NULL, "missing expression");

    if (depth >= MQL_NODE_MAX_DEPTH)
        return mql_validate_error(ctx, node, "the expression has more than %d nested levels",
                                  MQL_NODE_MAX_DEPTH);

    switch (node->kind) {
    case MQL_NODE_NUMBER:
        return MQL_TYPE_VECTOR;
    case MQL_NODE_STRING:
        return MQL_TYPE_STRING;
    case MQL_NODE_VECTOR:
        return mql_validate_vector(ctx, node);
    case MQL_NODE_UNARY: {
        mql_type_e type = mql_validate_node(ctx, node->unary.expr, depth + 1);
        if (type == MQL_TYPE_STRING)
            return mql_validate_error(ctx, node->unary.expr, "invalid type for the operand of "
                                      "unary '%s': expected vector, got string",
                                      mql_unary_op2str(node->unary.op));
        return type;
    }
    case MQL_NODE_BINARY:
        return mql_validate_binary(ctx, node, depth);
    case MQL_NODE_AGGREGATE:
        return mql_validate_aggregate(ctx, node, depth);
    case MQL_NODE_CALL:
        return mql_validate_call(ctx, node, depth);
    }

    return mql_validate_error(ctx, node, "invalid expression");
}

int mql_node_validate(const mql_node_t *node, char *errbuf, size_t errbuf_size,
                      mql_location_t *loc)
{
    mql_validate_t ctx = { .errbuf = errbuf, .errbuf_size = errbuf_size, .loc = loc };

    if ((errbuf != NULL) && (errbuf_size > 0))
        errbuf[0] = '\0';

    mql_type_e type = mql_validate_node(&ctx, node, 0);
    if (type == MQL_TYPE_ERROR)
        return -1;

    /* The strings are only arguments of functions */
    if (type == MQL_TYPE_STRING) {
        mql_validate_error(&ctx, node, "the result of a query must be a vector, not a string");
        return -1;
    }

    return 0;
}

static void mql_dump_match_pair(metric_match_pair_t *pair, FILE *stream)
{
    switch (pair->op) {
    case METRIC_MATCH_OP_EQL:
    case METRIC_MATCH_OP_NEQ:
        if (pair->list_num > 0) {
            fprintf(stream, "%s%s(\"%s\"", pair->name, mql_match_op2str(pair->op),
                                             pair->value.string);
            for (size_t i = 0; i < pair->list_num; i++)
                fprintf(stream, ",\"%s\"", pair->list[i].string);
            fputs(")", stream);
            break;
        }
        fprintf(stream, "%s%s\"%s\"", pair->name, mql_match_op2str(pair->op),
                                        pair->value.string);
        break;
    case METRIC_MATCH_OP_EQL_REGEX:
    case METRIC_MATCH_OP_NEQ_REGEX:
        if (pair->list_num > 0) {
            fprintf(stream, "%s%s(<regex>", pair->name, mql_match_op2str(pair->op));
            for (size_t i = 0; i < pair->list_num; i++)
                fputs(",<regex>", stream);
            fputs(")", stream);
            break;
        }
        fprintf(stream, "%s%s<regex>", pair->name, mql_match_op2str(pair->op));
        break;
    default:
        fprintf(stream, "%s%s\"\"", pair->name, mql_match_op2str(pair->op));
        break;
    }
}

static int mql_dump_labels(mql_labels_t *labels, FILE *stream)
{
    if (labels == NULL) {
        return 0;
    }

    if (labels->num != 0) {
        fputs("(",stream);
        for (int n=0; n < labels->num; n++) {
            if (n!=0) fputs(",", stream);
            fputs(labels->labels[n], stream);
        }
        fputs(")",stream);
    }
    return 0;
}

static int mql_node_dump_node (int depth, int max_depth, int *parent, int connect,
                               mql_node_t *node, FILE *stream)
{
    if (node == NULL) {
        return 0;
    }
    if (depth >= (max_depth -1)) {
        return 0;
    }

    int children = 0;
    switch (node->kind) {
    case MQL_NODE_AGGREGATE:
        children = node->aggregate.args != NULL ? 1 : 0;
        break;
    case MQL_NODE_BINARY:
        children = (node->binary.lexpr != NULL || node->binary.rexpr != NULL) ? 1 : 0;
        break;
    case MQL_NODE_UNARY:
        children = node->unary.expr != NULL ? 1 : 0;
        break;
    case MQL_NODE_CALL:
        children = node->call.args != NULL ? 1 : 0;
        break;
    case MQL_NODE_VECTOR:
        children = 0;
        break;
    case MQL_NODE_STRING:
        children = 0;
        break;
    case MQL_NODE_NUMBER:
        children = 0;
        break;
    }

    if (connect == 0)
        parent[depth] = 0;

    if (depth == 0) {
         if (children) {
             fputs("•─┬─", stream);
         } else {
             fputs("•───", stream);
         }
    } else {
        for (int n=0; n < depth; n++) {
            if (parent[n]) {
                fputs("│ ", stream);
            } else {
                fputs("  ", stream);
            }
        }
        if (children) {
            if (connect) {
                fputs("├─┬─", stream);
            } else {
                fputs("└─┬─", stream);
            }
        } else {
            if (connect) {
                fputs("├───", stream);
            } else {
                fputs("└───", stream);
            }
        }
    }

    switch (node->kind) {
    case MQL_NODE_AGGREGATE: {
        char *op = mql_aggregate_op2str(node->aggregate.op);
        fprintf(stream, "aggregate(%s", op);
        char *modif = mql_inclexcl2str(node->aggregate.modifier);
        if (modif != NULL) {
            fprintf(stream, " %s", modif);
        }
        mql_dump_labels(node->aggregate.labels, stream);
        fputs(")\n", stream);

        parent[depth+1] = 1;
        mql_node_list_t *args = node->aggregate.args;
        while (args != NULL) {
            connect = args->next == NULL ? 0 : 1;
            mql_node_dump_node(depth+1, max_depth, parent, connect, args->expr, stream);
            args = args->next;
        }
    }   break;
    case MQL_NODE_BINARY:
        fprintf(stream, "binary(%s", mql_binary_op2str(node->binary.op));
        if (node->binary.mod != NULL) {
            if (node->binary.mod->bool_mod) fputs(" bool", stream);

            switch(node->binary.mod->inclexcl_op) {
            case MQL_INCLEXCL_NONE:
                break;
            case MQL_INCLEXCL_IGNORING:
                fputs(" ignoring",stream);
                mql_dump_labels(node->binary.mod->inclexcl_labels, stream);
                break;
            case MQL_INCLEXCL_ON:
                fputs(" on",stream);
                mql_dump_labels(node->binary.mod->inclexcl_labels, stream);
                break;
            }
            switch(node->binary.mod->group_op) {
            case MQL_GROUP_NONE:
                break;
            case MQL_GROUP_LEFT:
                fputs(" group_left",stream);
                break;
            case MQL_GROUP_RIGHT:
                fputs(" group_right",stream);
                break;
            }
        }
        fputs(")\n", stream);

        parent[depth+1] = 1;
        mql_node_dump_node(depth+1, max_depth, parent, 1, node->binary.lexpr, stream);
        mql_node_dump_node(depth+1, max_depth, parent, 0, node->binary.rexpr, stream);
        break;
    case MQL_NODE_UNARY:
        fprintf(stream, "unary(%s)\n", mql_unary_op2str(node->unary.op));
        mql_node_dump_node(depth+1, max_depth, parent, 0, node->unary.expr, stream);
        break;
    case MQL_NODE_CALL: {
        fprintf(stream, "call(%s)\n", mql_call2str(&node->call));
        mql_node_list_t *args = node->call.args;
        parent[depth+1] = 1;
        while (args != NULL) {
            connect = args->next == NULL ? 0 : 1;
            mql_node_dump_node(depth+1, max_depth, parent, connect, args->expr, stream);
            args = args->next;
        }
    }   break;
    case MQL_NODE_VECTOR:
        fprintf(stream, "%s(", node->vector.cfunc_set ? mql_cfunc2str(node->vector.cfunc)
                                                      : "default");
        fprintf (stream, "vector(");
        if (node->vector.match.name != NULL) {
            metric_match_set_t *match_set = node->vector.match.name;
            if ((match_set->num == 1) && (match_set->ptr[0] != NULL) &&
                (match_set->ptr[0]->op == METRIC_MATCH_OP_EQL) &&
                (match_set->ptr[0]->list_num == 0)) {
                fprintf (stream, "%s", match_set->ptr[0]->value.string);
                if ((node->vector.match.labels != NULL) &&
                    (node->vector.match.labels->num > 0)) {
                    fputs ("{", stream);
                    match_set = node->vector.match.labels;
                    for (size_t i=0; i < match_set->num; i++) {
                        metric_match_pair_t *pair = match_set->ptr[i];
                        if (pair == NULL)
                            break;
                        if (i != 0)
                            fprintf(stream, ",");
                        mql_dump_match_pair(pair, stream);
                    }
                    fputs ("}", stream);
                }
            } else {
                fputs ("{", stream);
                for (size_t i=0; i < match_set->num; i++) {
                    metric_match_pair_t *pair = match_set->ptr[i];
                    if (pair == NULL)
                        break;
                    if (i != 0)
                        fprintf(stream, ",");
                    mql_dump_match_pair(pair, stream);
                }
                if (node->vector.match.labels != NULL) {
                    match_set = node->vector.match.labels;
                    for (size_t i=0; i < match_set->num; i++) {
                        metric_match_pair_t *pair = match_set->ptr[i];
                        if (pair == NULL)
                            break;
                        if (i != 0)
                            fprintf(stream, ",");
                        mql_dump_match_pair(pair, stream);
                    }
                }
                fputs ("}", stream);
            }
        } else if (node->vector.match.labels != NULL) {
            fputs ("{", stream);
            metric_match_set_t *match_set = node->vector.match.labels;
            for (size_t i=0; i < match_set->num; i++) {
                metric_match_pair_t *pair = match_set->ptr[i];
                if (pair == NULL)
                    break;
                if (i != 0)
                    fprintf(stream, ",");
                mql_dump_match_pair(pair, stream);
            }
            fputs ("}", stream);
        }
        if (node->vector.range != 0)
            fprintf(stream, "[%"PRIu64"]", node->vector.range);
        if (node->vector.range_expr != NULL)
            fprintf(stream, "[<constant>]");
        if (node->vector.offset != 0)
            fprintf(stream, " offset %"PRId64"ms", node->vector.offset);
        if (node->vector.offset_expr != NULL)
            fprintf(stream, " offset <constant>");
        if (node->vector.at == MQL_AT_TIME)
            fprintf(stream, " at %"PRId64"ms", node->vector.at_time);
        else if (node->vector.at == MQL_AT_EXPR)
            fprintf(stream, " at <constant>");
        fputs ("))\n", stream);
        break;
    case MQL_NODE_STRING:
        fprintf (stream, "string(%s)\n", node->string);
        break;
    case MQL_NODE_NUMBER:
        fprintf (stream, "number(%f)\n", node->number);
        break;
    }

    return 0;
}

int mql_node_dump(mql_node_t *node, int max_depth, FILE *stream)
{
    int parent[max_depth+1];
    memset(parent, 0, (max_depth+1)*sizeof(int));
    return mql_node_dump_node(0, max_depth, parent, 0, node, stream);
}
