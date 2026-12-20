// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <math.h>
#include <string.h>

#include "libexpr/node.h"
#include "libexpr/value.h"

/* Values of the variables defined by the functions that are being evaluated. */
struct expr_frame;
typedef struct expr_frame expr_frame_t;
struct expr_frame {
    expr_value_t value;
    const expr_frame_t *parent;
};

static expr_value_t eval(const expr_node_t *node, const expr_frame_t *frame);

static expr_tristate_t eval_tristate(const expr_node_t *node, const expr_frame_t *frame)
{
    return expr_value_to_tristate(eval(node, frame));
}

/* An array created by the expression: a list, or a call to filter. Only has a
 * reference to the node, and the elements are evaluated when they are used. It
 * can not outlive the frame: the value of the body of a function is never
 * returned by the function. */
static expr_value_t expr_array_node(const expr_node_t *node, const expr_frame_t *frame)
{
    return (expr_value_t){.type = EXPR_VALUE_ARRAY, .array = {.list = node, .frame = frame}};
}

/* Returns false to stop. */
typedef bool expr_array_cb_t(expr_value_t value, void *data);

/* The value of an element in the functions of arrays. */
static expr_value_t eval_body(const expr_node_t *call, expr_value_t value,
                              const expr_frame_t *frame)
{
    if (call->call.body == NULL)
        return value;

    expr_frame_t body_frame = {.value = value, .parent = frame};
    return eval(call->call.body, &body_frame);
}

typedef struct {
    const expr_node_t *call;
    const expr_frame_t *frame;
    expr_array_cb_t *callback;
    void *data;
} expr_filter_t;

static bool expr_filter_cb(expr_value_t value, void *data)
{
    expr_filter_t *filter = data;

    if (!expr_value_to_bool(eval_body(filter->call, value, filter->frame)))
        return true;
    return filter->callback(value, filter->data);
}

static bool expr_array_is_filter(const expr_value_t *array)
{
    const expr_node_t *node = array->array.list;
    return (node != NULL) && (node->type == EXPR_CALL);
}

/* Walk the array in order, the only way to know the elements of a filter. */
static void expr_array_foreach(const expr_value_t *array, expr_array_cb_t *callback, void *data);

static bool expr_count_cb(__attribute__((unused)) expr_value_t value, void *data)
{
    size_t *count = data;
    (*count)++;
    return true;
}

static size_t expr_array_length(const expr_value_t *array)
{
    if (expr_array_is_filter(array)) {
        size_t count = 0;
        expr_array_foreach(array, expr_count_cb, &count);
        return count;
    }

    if (array->array.list != NULL) {
        const expr_node_t *list = array->array.list;
        return list->list.num;
    }

    return array->array.length;
}

typedef struct {
    size_t idx;
    expr_value_t value;
} expr_nth_t;

static bool expr_nth_cb(expr_value_t value, void *data)
{
    expr_nth_t *nth = data;

    if (nth->idx == 0) {
        nth->value = value;
        return false;
    }

    nth->idx--;
    return true;
}

static expr_value_t expr_array_get(const expr_value_t *array, uint64_t idx)
{
    if (expr_array_is_filter(array)) {
        if (idx > SIZE_MAX)
            return expr_undefined();
        expr_nth_t nth = {.idx = (size_t)idx, .value = expr_undefined()};
        expr_array_foreach(array, expr_nth_cb, &nth);
        return nth.value;
    }

    if (idx >= expr_array_length(array))
        return expr_undefined();

    if (array->array.list != NULL) {
        const expr_node_t *list = array->array.list;
        return eval(list->list.ptr[idx], array->array.frame);
    }

    if (array->array.index != NULL)
        return array->array.index(array->array.data, (size_t)idx);

    return expr_object(array->array.class, (char *)array->array.data + idx * array->array.size);
}

static void expr_array_foreach(const expr_value_t *array, expr_array_cb_t *callback, void *data)
{
    if (expr_array_is_filter(array)) {
        const expr_node_t *call = array->array.list;
        expr_filter_t filter = {
            .call = call, .frame = array->array.frame, .callback = callback, .data = data
        };
        expr_value_t source = eval(call->call.args->list.ptr[0], filter.frame);
        if (source.type == EXPR_VALUE_ARRAY)
            expr_array_foreach(&source, expr_filter_cb, &filter);
        return;
    }

    size_t length = expr_array_length(array);
    for (size_t i = 0; i < length; i++) {
        if (!callback(expr_array_get(array, i), data))
            return;
    }
}

static expr_value_t eval_member(const expr_node_t *node, const expr_frame_t *frame)
{
    expr_value_t obj = eval(node->member.obj, frame);

    if (obj.type == EXPR_VALUE_ARRAY) {
        if (strcmp(node->member.name, "length") == 0)
            return expr_unsigned(expr_array_length(&obj));
        return expr_undefined();
    }

    if (obj.type == EXPR_VALUE_STRING) {
        if (strcmp(node->member.name, "length") == 0)
            return expr_unsigned(strlen(obj.string));
        return expr_undefined();
    }

    if (obj.type != EXPR_VALUE_OBJECT)
        return expr_undefined();

    const expr_prop_t *prop = node->member.prop;
    if ((prop == NULL) || (obj.object.class != node->member.class)) {
        prop = expr_class_lookup(obj.object.class, node->member.name);
        if (prop == NULL)
            return expr_undefined();
    }

    return prop->get(obj.object.ptr, prop->magic);
}

static expr_value_t eval_index(const expr_node_t *node, const expr_frame_t *frame)
{
    expr_value_t array = eval(node->left, frame);
    if (array.type != EXPR_VALUE_ARRAY)
        return expr_undefined();

    expr_value_t idx = eval(node->right, frame);
    if (idx.type == EXPR_VALUE_NUMBER) {
        /* Also false when the index is NaN. */
        if (!((idx.number >= 0) && (idx.number < 0x1p63)) || (idx.number != floor(idx.number)))
            return expr_undefined();
        idx = expr_integer((int64_t)idx.number);
    }

    if ((idx.type != EXPR_VALUE_INTEGER) || (idx.integer < 0))
        return expr_undefined();

    return expr_array_get(&array, (uint64_t)idx.integer);
}

static expr_value_t eval_match(const expr_node_t *node, const expr_frame_t *frame)
{
    expr_value_t value = eval(node->regex_expr, frame);
    if (!expr_value_is_scalar(value))
        return expr_undefined();

    char buffer[EXPR_STRING_BUFFER];
    bool match = regexec(&node->regex, expr_value_to_string(value, buffer), 0, NULL, 0) == 0;

    return expr_boolean(node->type == EXPR_MATCH ? match : !match);
}

static expr_value_t eval_and(const expr_node_t *node, const expr_frame_t *frame)
{
    expr_tristate_t left = eval_tristate(node->left, frame);
    if (left == EXPR_FALSE)
        return expr_boolean(false);

    expr_tristate_t right = eval_tristate(node->right, frame);
    return expr_tristate(right == EXPR_TRUE ? left : right);
}

static expr_value_t eval_or(const expr_node_t *node, const expr_frame_t *frame)
{
    expr_tristate_t left = eval_tristate(node->left, frame);
    if (left == EXPR_TRUE)
        return expr_boolean(true);

    expr_tristate_t right = eval_tristate(node->right, frame);
    return expr_tristate(right == EXPR_FALSE ? left : right);
}

static expr_value_t eval_not(const expr_node_t *node, const expr_frame_t *frame)
{
    expr_tristate_t value = eval_tristate(node->arg, frame);
    if (value == EXPR_UNKNOWN)
        return expr_undefined();
    return expr_boolean(value == EXPR_FALSE);
}

static expr_value_t eval_cmp(const expr_node_t *node, const expr_frame_t *frame)
{
    expr_value_t lval = eval(node->left, frame);
    expr_value_t rval = eval(node->right, frame);
    expr_cmp_t cmp = expr_value_cmp(lval, rval);
    if (cmp == EXPR_CMP_UNDEFINED)
        return expr_undefined();

    switch (node->type) {
    case EXPR_EQL:
        return expr_boolean(cmp == EXPR_CMP_EQUAL);
    case EXPR_NQL:
        return expr_boolean(cmp != EXPR_CMP_EQUAL);
    case EXPR_LT:
        return expr_boolean(cmp == EXPR_CMP_LESS);
    case EXPR_GT:
        return expr_boolean(cmp == EXPR_CMP_GREATER);
    case EXPR_LTE:
        return expr_boolean((cmp == EXPR_CMP_LESS) || (cmp == EXPR_CMP_EQUAL));
    case EXPR_GTE:
        return expr_boolean((cmp == EXPR_CMP_GREATER) || (cmp == EXPR_CMP_EQUAL));
    default:
        break;
    }

    return expr_undefined();
}

typedef struct {
    expr_value_t value;
    expr_tristate_t found;
} expr_in_t;

static bool expr_in_cb(expr_value_t value, void *data)
{
    expr_in_t *in = data;

    expr_cmp_t cmp = expr_value_cmp(in->value, value);
    if (cmp == EXPR_CMP_EQUAL) {
        in->found = EXPR_TRUE;
        return false;
    }

    if (cmp == EXPR_CMP_UNDEFINED)
        in->found = EXPR_UNKNOWN;
    return true;
}

static expr_value_t eval_in(const expr_node_t *node, const expr_frame_t *frame)
{
    expr_value_t value = eval(node->left, frame);
    expr_value_t array = eval(node->right, frame);
    if (!expr_value_is_scalar(value) || (array.type != EXPR_VALUE_ARRAY))
        return expr_undefined();

    expr_in_t in = {.value = value, .found = EXPR_FALSE};
    expr_array_foreach(&array, expr_in_cb, &in);

    return expr_tristate(in.found);
}

/* The result is an integer if it can be represented, otherwise is a double. */
static expr_value_t expr_value_add(expr_value_t lval, expr_value_t rval)
{
    int64_t integer = 0;
    if ((lval.type == EXPR_VALUE_INTEGER) && (rval.type == EXPR_VALUE_INTEGER) &&
        !__builtin_add_overflow(lval.integer, rval.integer, &integer))
        return expr_integer(integer);

    return expr_number(expr_value_to_number(lval) + expr_value_to_number(rval));
}

static bool eval_integer_arithmetic(expr_node_type_t type, int64_t lnum, int64_t rnum,
                                    int64_t *result)
{
    switch (type) {
    case EXPR_SUB:
        return !__builtin_sub_overflow(lnum, rnum, result);
    case EXPR_MUL:
        return !__builtin_mul_overflow(lnum, rnum, result);
    case EXPR_DIV:
        /* INT64_MIN / -1 overflows. */
        if ((rnum == 0) || (rnum == -1) || ((lnum % rnum) != 0))
            return false;
        *result = lnum / rnum;
        return true;
    case EXPR_MOD:
        if (rnum == 0)
            return false;
        *result = rnum == -1 ? 0 : lnum % rnum;
        return true;
    default:
        break;
    }

    return false;
}

static expr_value_t eval_arithmetic(const expr_node_t *node, const expr_frame_t *frame)
{
    expr_value_t lval = expr_value_numeric(eval(node->left, frame));
    expr_value_t rval = expr_value_numeric(eval(node->right, frame));
    if ((lval.type == EXPR_VALUE_UNDEFINED) || (rval.type == EXPR_VALUE_UNDEFINED))
        return expr_undefined();

    if (node->type == EXPR_ADD)
        return expr_value_add(lval, rval);

    int64_t integer = 0;
    if ((lval.type == EXPR_VALUE_INTEGER) && (rval.type == EXPR_VALUE_INTEGER) &&
        eval_integer_arithmetic(node->type, lval.integer, rval.integer, &integer))
        return expr_integer(integer);

    double lnum = expr_value_to_number(lval);
    double rnum = expr_value_to_number(rval);

    switch (node->type) {
    case EXPR_SUB:
        return expr_number(lnum - rnum);
    case EXPR_MUL:
        return expr_number(lnum * rnum);
    case EXPR_DIV:
        return expr_number(rnum == 0 ? NAN : lnum / rnum);
    case EXPR_MOD:
        return expr_number(rnum == 0 ? NAN : fmod(lnum, rnum));
    default:
        break;
    }

    return expr_undefined();
}

static expr_value_t eval_bitwise(const expr_node_t *node, const expr_frame_t *frame)
{
    expr_value_t lval = expr_value_numeric(eval(node->left, frame));
    expr_value_t rval = expr_value_numeric(eval(node->right, frame));
    if ((lval.type == EXPR_VALUE_UNDEFINED) || (rval.type == EXPR_VALUE_UNDEFINED))
        return expr_undefined();

    uint64_t lbits = 0;
    uint64_t rbits = 0;
    if (!expr_value_to_bits(lval, &lbits) || !expr_value_to_bits(rval, &rbits))
        return expr_number(NAN);

    switch (node->type) {
    case EXPR_BIT_AND:
        return expr_integer((int64_t)(lbits & rbits));
    case EXPR_BIT_OR:
        return expr_integer((int64_t)(lbits | rbits));
    case EXPR_BIT_XOR:
        return expr_integer((int64_t)(lbits ^ rbits));
    default:
        break;
    }

    bool negative = (int64_t)lbits < 0;
    if ((int64_t)rbits < 0)
        return expr_number(NAN);

    if (node->type == EXPR_BIT_LSHIFT)
        return expr_integer(rbits >= 64 ? 0 : (int64_t)(lbits << rbits));

    /* Keep the sign of the number. */
    if (rbits >= 64)
        return expr_integer(negative ? -1 : 0);
    return expr_integer((int64_t)(negative ? ~(~lbits >> rbits) : lbits >> rbits));
}

static expr_value_t eval_minus(const expr_node_t *node, const expr_frame_t *frame)
{
    expr_value_t value = expr_value_numeric(eval(node->arg, frame));
    if (value.type == EXPR_VALUE_UNDEFINED)
        return value;
    if ((value.type == EXPR_VALUE_INTEGER) && (value.integer != INT64_MIN))
        return expr_integer(-value.integer);
    return expr_number(-expr_value_to_number(value));
}

static expr_value_t eval_bit_not(const expr_node_t *node, const expr_frame_t *frame)
{
    expr_value_t value = expr_value_numeric(eval(node->arg, frame));
    if (value.type == EXPR_VALUE_UNDEFINED)
        return value;

    uint64_t bits = 0;
    if (!expr_value_to_bits(value, &bits))
        return expr_number(NAN);
    return expr_integer((int64_t)~bits);
}

/* NaN if one of the values is NaN, whatever the order. */
static expr_value_t expr_value_max_min(expr_func_type_t type, expr_value_t lval, expr_value_t rval)
{
    expr_cmp_t cmp = expr_value_cmp(lval, rval);
    if (cmp == EXPR_CMP_UNORDERED)
        return expr_number(NAN);
    if (cmp == (type == EXPR_FUNC_MAX ? EXPR_CMP_LESS : EXPR_CMP_GREATER))
        return rval;
    return lval;
}

typedef struct {
    const expr_node_t *call;
    const expr_frame_t *frame;
    bool is_args;        /* The elements are the arguments of the function. */
    size_t count;        /* Elements for which the value is true. */
    size_t defined;
    expr_value_t result;
    bool done;           /* The result does not depend on the other elements. */
} expr_aggregate_t;

static bool expr_aggregate_done(expr_aggregate_t *agg, expr_value_t result)
{
    agg->result = result;
    agg->done = true;
    return false;
}

static bool expr_aggregate_cb(expr_value_t value, void *data)
{
    expr_aggregate_t *agg = data;
    expr_func_type_t type = agg->call->call.func->type;

    value = eval_body(agg->call, value, agg->frame);

    if ((type == EXPR_FUNC_ANY) || (type == EXPR_FUNC_ALL) || (type == EXPR_FUNC_COUNT)) {
        expr_tristate_t tristate = expr_value_to_tristate(value);
        if (tristate == EXPR_UNKNOWN)
            return true;
        if ((tristate == EXPR_TRUE) && (type == EXPR_FUNC_ANY))
            return expr_aggregate_done(agg, expr_boolean(true));
        if ((tristate == EXPR_FALSE) && (type == EXPR_FUNC_ALL))
            return expr_aggregate_done(agg, expr_boolean(false));
        if (tristate == EXPR_TRUE)
            agg->count++;
        agg->defined++;
        return true;
    }

    value = expr_value_numeric(value);
    if (value.type == EXPR_VALUE_UNDEFINED) {
        if (agg->is_args)
            return expr_aggregate_done(agg, value);
        return true;
    }

    if ((type == EXPR_FUNC_SUM) || (type == EXPR_FUNC_AVG))
        agg->result = expr_value_add(agg->result, value);
    else
        agg->result = agg->defined == 0 ? value : expr_value_max_min(type, agg->result, value);
    agg->defined++;

    return true;
}

static expr_value_t eval_aggregate(const expr_node_t *node, const expr_frame_t *frame)
{
    const expr_func_t *func = node->call.func;
    const expr_node_t *args = node->call.args;

    /* With several arguments, they are the elements of the array. In this case
     * the undefined values are not ignored, like in the other functions. */
    bool is_args = args->list.num > 1;
    expr_value_t array = is_args ? expr_array_node(args, frame) : eval(args->list.ptr[0], frame);
    if (array.type != EXPR_VALUE_ARRAY)
        return expr_undefined();

    if (func->type == EXPR_FUNC_FILTER)
        return expr_array_node(node, frame);

    expr_aggregate_t agg = {
        .call = node, .frame = frame, .is_args = is_args, .result = expr_integer(0)
    };
    expr_array_foreach(&array, expr_aggregate_cb, &agg);
    if (agg.done)
        return agg.result;

    switch (func->type) {
    case EXPR_FUNC_ANY:
        return expr_boolean(false);
    case EXPR_FUNC_ALL:
        /* Without data it is not known if the condition is fulfilled. */
        return agg.defined == 0 ? expr_undefined() : expr_boolean(true);
    case EXPR_FUNC_COUNT:
        return expr_unsigned(agg.count);
    case EXPR_FUNC_SUM:
        return agg.result;
    case EXPR_FUNC_AVG:
        if (agg.defined == 0)
            return expr_undefined();
        return expr_number(expr_value_to_number(agg.result) / (double)agg.defined);
    case EXPR_FUNC_MAX:
    case EXPR_FUNC_MIN:
        return agg.defined == 0 ? expr_undefined() : agg.result;
    default:
        break;
    }

    return expr_undefined();
}

static expr_value_t eval_call(const expr_node_t *node, const expr_frame_t *frame)
{
    const expr_func_t *func = node->call.func;
    if (expr_func_is_aggregate(func))
        return eval_aggregate(node, frame);

    const expr_node_t *list = node->call.args;
    expr_value_t args[EXPR_FUNC_MAX_ARGS] = {{0}};
    for (size_t i = 0; (i < list->list.num) && (i < EXPR_FUNC_MAX_ARGS); i++) {
        args[i] = eval(list->list.ptr[i], frame);
        if ((func->type != EXPR_FUNC_DEFINED) && !expr_value_is_scalar(args[i]))
            return expr_undefined();
    }

    switch (func->type) {
    case EXPR_FUNC_DEFINED:
        return expr_boolean(args[0].type != EXPR_VALUE_UNDEFINED);
    case EXPR_FUNC_CALL:
        return func->call(args);
    case EXPR_FUNC_ROUND:
        args[0] = expr_value_numeric(args[0]);
        if (args[0].type == EXPR_VALUE_INTEGER)
            return args[0];
        return expr_number(func->math1(expr_value_to_number(args[0])));
    case EXPR_FUNC_MATH:
        if (func->max_args == 1)
            return expr_number(func->math1(expr_value_to_number(args[0])));
        return expr_number(func->math2(expr_value_to_number(args[0]),
                                       expr_value_to_number(args[1])));
    default:
        break;
    }

    return expr_undefined();
}

static expr_value_t eval(const expr_node_t *node, const expr_frame_t *frame)
{
    switch (node->type) {
    case EXPR_LITERAL:
        return node->literal.value;
    case EXPR_LIST:
        return expr_array_node(node, frame);
    case EXPR_IDENTIFIER:
        break;
    case EXPR_GLOBAL:
        if (node->global.prop != NULL)
            return node->global.prop->get(node->global.value.object.ptr, node->global.prop->magic);
        return node->global.value;
    case EXPR_LOCAL:
        for (size_t i = 0; (i < node->local) && (frame != NULL); i++)
            frame = frame->parent;
        if (frame == NULL)
            break;
        return frame->value;
    case EXPR_MEMBER:
        return eval_member(node, frame);
    case EXPR_INDEX:
        return eval_index(node, frame);
    case EXPR_AND:
        return eval_and(node, frame);
    case EXPR_OR:
        return eval_or(node, frame);
    case EXPR_NOT:
        return eval_not(node, frame);
    case EXPR_EQL:
    case EXPR_NQL:
    case EXPR_LT:
    case EXPR_GT:
    case EXPR_LTE:
    case EXPR_GTE:
        return eval_cmp(node, frame);
    case EXPR_IN:
        return eval_in(node, frame);
    case EXPR_MATCH:
    case EXPR_NMATCH:
        return eval_match(node, frame);
    case EXPR_ADD:
    case EXPR_SUB:
    case EXPR_MUL:
    case EXPR_DIV:
    case EXPR_MOD:
        return eval_arithmetic(node, frame);
    case EXPR_BIT_AND:
    case EXPR_BIT_OR:
    case EXPR_BIT_XOR:
    case EXPR_BIT_LSHIFT:
    case EXPR_BIT_RSHIFT:
        return eval_bitwise(node, frame);
    case EXPR_MINUS:
        return eval_minus(node, frame);
    case EXPR_BIT_NOT:
        return eval_bit_not(node, frame);
    case EXPR_IF:
        return eval(eval_tristate(node->cond, frame) == EXPR_TRUE ? node->cond_then
                                                                  : node->cond_else, frame);
    case EXPR_DEFAULT: {
        expr_value_t value = eval(node->left, frame);
        return value.type == EXPR_VALUE_UNDEFINED ? eval(node->right, frame) : value;
    }
    case EXPR_CALL:
        return eval_call(node, frame);
    }

    return expr_undefined();
}

expr_value_t expr_eval(const expr_t *expr)
{
    if (expr == NULL)
        return expr_undefined();

    expr_value_t value = eval(expr->root, NULL);
    /* It can only happen when the type is not known by the compiler. */
    return expr_value_is_scalar(value) ? value : expr_undefined();
}
