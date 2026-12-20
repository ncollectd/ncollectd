// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libexpr/node.h"
#include "libexpr/parser.h"
#define YYSTYPE EXPR_YYSTYPE
#define YYLTYPE EXPR_YYLTYPE
#include "libexpr/scanner.h"

/* The type of an expression, as far as it is known when it is compiled. */
typedef enum {
    EXPR_TYPE_ANY,
    EXPR_TYPE_SCALAR,  /* Any of the following three. */
    EXPR_TYPE_NUMBER,
    EXPR_TYPE_STRING,
    EXPR_TYPE_BOOLEAN,
    EXPR_TYPE_OBJECT,
    EXPR_TYPE_ARRAY,
} expr_type_kind_t;

typedef struct {
    expr_type_kind_t kind;
    expr_type_kind_t element;  /* Type of the elements of an array. */
    const expr_class_t *class; /* Class of the object, or of the elements. */
} expr_type_t;

/* The variables with the same name hide them. */
static const struct {
    const char *name;
    double value;
} expr_constants[] = {
    { "NAN",     NAN        },
    { "e",       M_E        },
    { "pi",      M_PI       },
    { "pi_2",    M_PI_2     },
    { "pi_4",    M_PI_4     },
    { "log2e",   M_LOG2E    },
    { "log10e",  M_LOG10E   },
    { "ln2",     M_LN2      },
    { "ln10",    M_LN10     },
    { "sqrt2",   M_SQRT2    },
    { "sqrt1_2", M_SQRT1_2  },
};

typedef struct {
    char *name;
    expr_value_t value;
    const expr_prop_t *prop;
} expr_global_t;

struct expr_ctx {
    size_t num;
    expr_global_t *globals;
};

/* Variables defined by the functions that enclose a node. */
struct expr_scope;
typedef struct expr_scope expr_scope_t;
struct expr_scope {
    const char *name;
    expr_type_t type;
    const expr_scope_t *parent;
};

expr_ctx_t *expr_ctx_alloc(void)
{
    return calloc(1, sizeof(expr_ctx_t));
}

void expr_ctx_free(expr_ctx_t *ctx)
{
    if (ctx == NULL)
        return;

    for (size_t i = 0; i < ctx->num; i++)
        free(ctx->globals[i].name);
    free(ctx->globals);
    free(ctx);
}

static const expr_global_t *expr_ctx_lookup(const expr_ctx_t *ctx, const char *name)
{
    if (ctx == NULL)
        return NULL;

    for (size_t i = 0; i < ctx->num; i++) {
        if (strcmp(ctx->globals[i].name, name) == 0)
            return &ctx->globals[i];
    }

    return NULL;
}

static int expr_ctx_append(expr_ctx_t *ctx, const char *name, expr_value_t value,
                           const expr_prop_t *prop)
{
    if ((ctx == NULL) || (name == NULL))
        return -1;

    if (expr_ctx_lookup(ctx, name) != NULL)
        return -1;

    expr_global_t *tmp = realloc(ctx->globals, sizeof(*tmp) * (ctx->num + 1));
    if (tmp == NULL)
        return -1;
    ctx->globals = tmp;

    char *dname = strdup(name);
    if (dname == NULL)
        return -1;

    ctx->globals[ctx->num] = (expr_global_t){.name = dname, .value = value, .prop = prop};
    ctx->num++;

    return 0;
}

int expr_set_value(expr_ctx_t *ctx, const char *name, expr_value_t value)
{
    return expr_ctx_append(ctx, name, value, NULL);
}

int expr_set_global(expr_ctx_t *ctx, const expr_class_t *class, void *ptr)
{
    expr_value_t obj = expr_object(class, ptr);
    if (obj.type != EXPR_VALUE_OBJECT)
        return -1;

    for (size_t i = 0; i < class->props_num; i++) {
        int status = expr_ctx_append(ctx, class->props[i].name, obj, &class->props[i]);
        if (status != 0)
            return -1;
    }

    return 0;
}

const expr_prop_t *expr_class_lookup(const expr_class_t *class, const char *name)
{
    for (size_t i = 0; i < class->props_num; i++) {
        if (strcmp(class->props[i].name, name) == 0)
            return &class->props[i];
    }

    return NULL;
}

void expr_error(expr_parse_result_t *result, int line, int column, const char *fmt, ...)
{
    int len = snprintf(result->error_msg, sizeof(result->error_msg),
                       "line %i column %i: ", line, column);
    if ((len < 0) || ((size_t)len >= sizeof(result->error_msg)))
        return;

    /* The message may be truncated. */
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(result->error_msg + len, sizeof(result->error_msg) - (size_t)len, fmt, ap);
    va_end(ap);
}

void expr_node_free(expr_node_t *node)
{
    if (node == NULL)
        return;

    switch (node->type) {
    case EXPR_LITERAL:
        free(node->literal.string);
        break;
    case EXPR_LIST:
        for (size_t i = 0; i < node->list.num; i++)
            expr_node_free(node->list.ptr[i]);
        free(node->list.ptr);
        break;
    case EXPR_GLOBAL:
    case EXPR_LOCAL:
        break;
    case EXPR_IDENTIFIER:
        free(node->name);
        break;
    case EXPR_MEMBER:
        expr_node_free(node->member.obj);
        free(node->member.name);
        break;
    case EXPR_INDEX:
    case EXPR_AND:
    case EXPR_OR:
    case EXPR_EQL:
    case EXPR_NQL:
    case EXPR_LT:
    case EXPR_GT:
    case EXPR_LTE:
    case EXPR_GTE:
    case EXPR_IN:
    case EXPR_ADD:
    case EXPR_SUB:
    case EXPR_MUL:
    case EXPR_DIV:
    case EXPR_MOD:
    case EXPR_BIT_AND:
    case EXPR_BIT_OR:
    case EXPR_BIT_XOR:
    case EXPR_BIT_LSHIFT:
    case EXPR_BIT_RSHIFT:
    case EXPR_DEFAULT:
        expr_node_free(node->left);
        expr_node_free(node->right);
        break;
    case EXPR_BIT_NOT:
    case EXPR_NOT:
    case EXPR_MINUS:
        expr_node_free(node->arg);
        break;
    case EXPR_MATCH:
    case EXPR_NMATCH:
        expr_node_free(node->regex_expr);
        regfree(&node->regex);
        break;
    case EXPR_IF:
        expr_node_free(node->cond);
        expr_node_free(node->cond_then);
        expr_node_free(node->cond_else);
        break;
    case EXPR_CALL:
        expr_node_free(node->call.args);
        free(node->call.var);
        expr_node_free(node->call.body);
        break;
    }

    free(node);
}

static const expr_type_t expr_type_any = {.kind = EXPR_TYPE_ANY};
static const expr_type_t expr_type_number = {.kind = EXPR_TYPE_NUMBER};
static const expr_type_t expr_type_string = {.kind = EXPR_TYPE_STRING};
static const expr_type_t expr_type_boolean = {.kind = EXPR_TYPE_BOOLEAN};

static expr_type_t expr_type_object(const expr_class_t *class)
{
    return (expr_type_t){.kind = class == NULL ? EXPR_TYPE_ANY : EXPR_TYPE_OBJECT,
                         .class = class};
}

/* If the class is NULL it is an array of scalars. */
static expr_type_t expr_type_array(const expr_class_t *class)
{
    return (expr_type_t){.kind = EXPR_TYPE_ARRAY,
                         .element = class == NULL ? EXPR_TYPE_SCALAR : EXPR_TYPE_OBJECT,
                         .class = class};
}

static expr_type_t expr_type_prop(const expr_prop_t *prop)
{
    switch (prop->type) {
    case EXPR_PROP_NUMBER:
        return expr_type_number;
    case EXPR_PROP_STRING:
        return expr_type_string;
    case EXPR_PROP_BOOLEAN:
        return expr_type_boolean;
    case EXPR_PROP_OBJECT:
        return expr_type_object(prop->class);
    case EXPR_PROP_ARRAY:
        return expr_type_array(prop->class);
    }

    return expr_type_any;
}

static expr_type_t expr_type_value(const expr_value_t *value)
{
    switch (value->type) {
    case EXPR_VALUE_UNDEFINED:
        break;
    case EXPR_VALUE_INTEGER:
    case EXPR_VALUE_NUMBER:
        return expr_type_number;
    case EXPR_VALUE_STRING:
        return expr_type_string;
    case EXPR_VALUE_BOOLEAN:
        return expr_type_boolean;
    case EXPR_VALUE_OBJECT:
        return expr_type_object(value->object.class);
    case EXPR_VALUE_ARRAY:
        return expr_type_array(value->array.class);
    }

    return expr_type_any;
}

static expr_type_t expr_type_element(expr_type_t type)
{
    if (type.kind != EXPR_TYPE_ARRAY)
        return expr_type_any;
    return (expr_type_t){.kind = type.element, .class = type.class};
}

static bool expr_type_is_scalar(expr_type_t type)
{
    return (type.kind == EXPR_TYPE_SCALAR) || (type.kind == EXPR_TYPE_NUMBER) ||
           (type.kind == EXPR_TYPE_STRING) || (type.kind == EXPR_TYPE_BOOLEAN);
}

static expr_type_t expr_type_join(expr_type_t a, expr_type_t b)
{
    if ((a.kind == b.kind) && (a.element == b.element) && (a.class == b.class))
        return a;
    if (expr_type_is_scalar(a) && expr_type_is_scalar(b))
        return (expr_type_t){.kind = EXPR_TYPE_SCALAR};
    return expr_type_any;
}

/* Returns the string if the node is a literal string, otherwise NULL. */
static const char *expr_literal_string(const expr_node_t *node)
{
    if ((node->type != EXPR_LITERAL) || (node->literal.value.type != EXPR_VALUE_STRING))
        return NULL;
    return node->literal.value.string;
}

static bool expr_string_is_number(const char *str)
{
    return !isnan(expr_value_to_number(expr_string(str)));
}

/* A literal string used where a number is needed. */
static int expr_check_number(const expr_node_t *node, expr_parse_result_t *result)
{
    const char *str = expr_literal_string(node);
    if ((str == NULL) || expr_string_is_number(str))
        return 0;

    expr_error(result, node->line, node->column, "the string '%s' is not a number", str);
    return -1;
}

/* Compare a literal string with a value that it can never be equal to. */
static int expr_check_cmp(const expr_node_t *node, expr_type_t type, expr_parse_result_t *result)
{
    const char *str = expr_literal_string(node);
    if (str == NULL)
        return 0;

    if ((type.kind == EXPR_TYPE_NUMBER) && !expr_string_is_number(str)) {
        expr_error(result, node->line, node->column,
                   "the string '%s' can not be compared with a number", str);
        return -1;
    }

    if ((type.kind == EXPR_TYPE_BOOLEAN) && (strcmp(str, "true") != 0) &&
        (strcmp(str, "false") != 0)) {
        expr_error(result, node->line, node->column,
                   "the string '%s' can not be compared with a boolean", str);
        return -1;
    }

    return 0;
}

static int expr_check_scalar(const expr_node_t *node, expr_type_t type, const char *use,
                             expr_parse_result_t *result)
{
    if ((type.kind == EXPR_TYPE_ANY) || expr_type_is_scalar(type))
        return 0;

    expr_error(result, node->line, node->column, "an %s can not be used as a %s",
               type.kind == EXPR_TYPE_OBJECT ? "object" : "array", use);
    return -1;
}

static int expr_resolve(expr_node_t *node, const expr_ctx_t *ctx, const expr_scope_t *scope,
                        expr_parse_result_t *result, expr_type_t *type);

/* Resolve an operand that has to be a scalar. */
static int expr_resolve_scalar(expr_node_t *node, const expr_ctx_t *ctx,
                               const expr_scope_t *scope, expr_parse_result_t *result,
                               expr_type_t *type)
{
    if (expr_resolve(node, ctx, scope, result, type) != 0)
        return -1;
    return expr_check_scalar(node, *type, "value", result);
}

static int expr_resolve_number(expr_node_t *node, const expr_ctx_t *ctx,
                               const expr_scope_t *scope, expr_parse_result_t *result)
{
    expr_type_t type = expr_type_any;
    if (expr_resolve_scalar(node, ctx, scope, result, &type) != 0)
        return -1;
    return expr_check_number(node, result);
}

static int expr_resolve_condition(expr_node_t *node, const expr_ctx_t *ctx,
                                  const expr_scope_t *scope, expr_parse_result_t *result)
{
    expr_type_t type = expr_type_any;
    if (expr_resolve(node, ctx, scope, result, &type) != 0)
        return -1;
    return expr_check_scalar(node, type, "condition", result);
}

static int expr_resolve_array(expr_node_t *node, const expr_ctx_t *ctx, const expr_scope_t *scope,
                              expr_parse_result_t *result, expr_type_t *type)
{
    if (expr_resolve(node, ctx, scope, result, type) != 0)
        return -1;
    if ((type->kind != EXPR_TYPE_ANY) && (type->kind != EXPR_TYPE_ARRAY)) {
        expr_error(result, node->line, node->column, "it is not an array");
        return -1;
    }
    return 0;
}

static int expr_resolve_cmp(expr_node_t *node, const expr_ctx_t *ctx, const expr_scope_t *scope,
                            expr_parse_result_t *result)
{
    expr_type_t left = expr_type_any;
    expr_type_t right = expr_type_any;
    if (expr_resolve_scalar(node->left, ctx, scope, result, &left) != 0)
        return -1;
    if (expr_resolve_scalar(node->right, ctx, scope, result, &right) != 0)
        return -1;
    if (expr_check_cmp(node->left, right, result) != 0)
        return -1;
    return expr_check_cmp(node->right, left, result);
}

static int expr_resolve_in(expr_node_t *node, const expr_ctx_t *ctx, const expr_scope_t *scope,
                           expr_parse_result_t *result)
{
    expr_type_t value = expr_type_any;
    expr_type_t array = expr_type_any;
    if (expr_resolve_scalar(node->left, ctx, scope, result, &value) != 0)
        return -1;
    if (expr_resolve_array(node->right, ctx, scope, result, &array) != 0)
        return -1;

    expr_type_t element = expr_type_element(array);
    if (expr_check_scalar(node->right, element, "value in the array", result) != 0)
        return -1;
    if (expr_check_cmp(node->left, element, result) != 0)
        return -1;

    if (node->right->type == EXPR_LIST) {
        for (size_t i = 0; i < node->right->list.num; i++) {
            if (expr_check_cmp(node->right->list.ptr[i], value, result) != 0)
                return -1;
        }
    }

    return 0;
}

static int expr_resolve_identifier(expr_node_t *node, const expr_ctx_t *ctx,
                                   const expr_scope_t *scope, expr_parse_result_t *result,
                                   expr_type_t *type)
{
    char *name = node->name;

    size_t depth = 0;
    for (; scope != NULL; scope = scope->parent) {
        if (strcmp(scope->name, name) == 0) {
            node->type = EXPR_LOCAL;
            node->local = depth;
            *type = scope->type;
            free(name);
            return 0;
        }
        depth++;
    }

    const expr_global_t *global = expr_ctx_lookup(ctx, name);
    if (global != NULL) {
        node->type = EXPR_GLOBAL;
        node->global.value = global->value;
        node->global.prop = global->prop;
        *type = global->prop != NULL ? expr_type_prop(global->prop)
                                     : expr_type_value(&global->value);
        free(name);
        return 0;
    }

    for (size_t i = 0; i < sizeof(expr_constants)/sizeof(expr_constants[0]); i++) {
        if (strcmp(expr_constants[i].name, name) == 0) {
            node->type = EXPR_LITERAL;
            node->literal.value = expr_number(expr_constants[i].value);
            node->literal.string = NULL;
            *type = expr_type_number;
            free(name);
            return 0;
        }
    }

    expr_error(result, node->line, node->column, "unknown variable '%s'", name);
    return -1;
}

static int expr_resolve_member(expr_node_t *node, const expr_ctx_t *ctx,
                               const expr_scope_t *scope, expr_parse_result_t *result,
                               expr_type_t *type)
{
    const char *name = node->member.name;

    expr_type_t obj = expr_type_any;
    if (expr_resolve(node->member.obj, ctx, scope, result, &obj) != 0)
        return -1;

    switch (obj.kind) {
    case EXPR_TYPE_ANY:
        *type = expr_type_any;
        return 0;
    case EXPR_TYPE_NUMBER:
    case EXPR_TYPE_BOOLEAN:
        expr_error(result, node->line, node->column, "'%s': it is not the property of an object",
                   name);
        return -1;
    case EXPR_TYPE_SCALAR:
    case EXPR_TYPE_STRING:
    case EXPR_TYPE_ARRAY:
        if (strcmp(name, "length") != 0) {
            expr_error(result, node->line, node->column, "unknown property '%s' of %s", name,
                       obj.kind == EXPR_TYPE_ARRAY ? "an array" : "a string");
            return -1;
        }
        *type = expr_type_number;
        return 0;
    case EXPR_TYPE_OBJECT:
        break;
    }

    const expr_prop_t *prop = expr_class_lookup(obj.class, name);
    if (prop == NULL) {
        expr_error(result, node->line, node->column, "unknown property '%s' of '%s'",
                   name, obj.class->name);
        return -1;
    }

    node->member.class = obj.class;
    node->member.prop = prop;
    *type = expr_type_prop(prop);
    return 0;
}

static int expr_check_network(const expr_node_t *call, expr_parse_result_t *result)
{
    if (strcmp(call->call.func->name, "incidr") != 0)
        return 0;

    const expr_node_t *node = call->call.args->list.ptr[1];
    const char *str = expr_literal_string(node);
    if ((str == NULL) || expr_network_is_valid(str))
        return 0;

    expr_error(result, node->line, node->column, "invalid network '%s'", str);
    return -1;
}

static int expr_resolve_call(expr_node_t *node, const expr_ctx_t *ctx, const expr_scope_t *scope,
                             expr_parse_result_t *result, expr_type_t *type)
{
    const expr_func_t *func = node->call.func;
    expr_node_t *args = node->call.args;
    *type = func->is_boolean ? expr_type_boolean : expr_type_number;

    if (func->type == EXPR_FUNC_DEFINED) {
        expr_type_t arg = expr_type_any;
        return expr_resolve(args->list.ptr[0], ctx, scope, result, &arg);
    }

    if (func->type == EXPR_FUNC_CALL) {
        for (size_t i = 0; i < args->list.num; i++) {
            expr_type_t arg = expr_type_any;
            if (expr_resolve_scalar(args->list.ptr[i], ctx, scope, result, &arg) != 0)
                return -1;
        }
        return expr_check_network(node, result);
    }

    if (!expr_func_is_aggregate(func) || (args->list.num > 1)) {
        for (size_t i = 0; i < args->list.num; i++) {
            if (expr_resolve_number(args->list.ptr[i], ctx, scope, result) != 0)
                return -1;
        }
        return 0;
    }

    expr_type_t array = expr_type_any;
    if (expr_resolve_array(args->list.ptr[0], ctx, scope, result, &array) != 0)
        return -1;
    if (func->type == EXPR_FUNC_FILTER)
        *type = array;

    expr_node_t *value_node = args->list.ptr[0];
    expr_type_t value = expr_type_element(array);
    if (node->call.body != NULL) {
        expr_scope_t body_scope = {.name = node->call.var, .type = value, .parent = scope};
        value_node = node->call.body;
        if (expr_resolve(value_node, ctx, &body_scope, result, &value) != 0)
            return -1;
    }

    /* The value of each element. */
    switch (func->type) {
    case EXPR_FUNC_ANY:
    case EXPR_FUNC_ALL:
    case EXPR_FUNC_COUNT:
    case EXPR_FUNC_FILTER:
        return expr_check_scalar(value_node, value, "condition", result);
    default:
        break;
    }

    if (expr_check_scalar(value_node, value, "value", result) != 0)
        return -1;
    return expr_check_number(value_node, result);
}

/* Replace the identifiers with the variable that they refer to, and check the
 * type of the operands. It has to be done when the tree is complete: the parser
 * reduces the body of a function before the function itself, when its variable
 * is not known yet. */
static int expr_resolve(expr_node_t *node, const expr_ctx_t *ctx, const expr_scope_t *scope,
                        expr_parse_result_t *result, expr_type_t *type)
{
    *type = expr_type_any;

    switch (node->type) {
    case EXPR_LITERAL:
        *type = expr_type_value(&node->literal.value);
        return 0;
    case EXPR_LIST: {
        expr_type_t element = {.kind = EXPR_TYPE_SCALAR};
        for (size_t i = 0; i < node->list.num; i++) {
            expr_type_t next = expr_type_any;
            if (expr_resolve(node->list.ptr[i], ctx, scope, result, &next) != 0)
                return -1;
            element = i == 0 ? next : expr_type_join(element, next);
        }
        /* The type of the elements of the nested arrays is not kept. */
        if (element.kind == EXPR_TYPE_ARRAY)
            element = expr_type_any;
        *type = (expr_type_t){
            .kind = EXPR_TYPE_ARRAY, .element = element.kind, .class = element.class
        };
        return 0;
    }
    case EXPR_IDENTIFIER:
        return expr_resolve_identifier(node, ctx, scope, result, type);
    case EXPR_GLOBAL:
    case EXPR_LOCAL:
        /* They do not exist before this function. */
        return 0;
    case EXPR_MEMBER:
        return expr_resolve_member(node, ctx, scope, result, type);
    case EXPR_INDEX: {
        expr_type_t array = expr_type_any;
        if (expr_resolve_array(node->left, ctx, scope, result, &array) != 0)
            return -1;
        *type = expr_type_element(array);

        expr_type_t idx = expr_type_any;
        if (expr_resolve_scalar(node->right, ctx, scope, result, &idx) != 0)
            return -1;
        if ((idx.kind == EXPR_TYPE_STRING) || (idx.kind == EXPR_TYPE_BOOLEAN)) {
            expr_error(result, node->right->line, node->right->column,
                       "the index of an array has to be a number");
            return -1;
        }
        return 0;
    }
    case EXPR_IN:
        *type = expr_type_boolean;
        return expr_resolve_in(node, ctx, scope, result);
    case EXPR_AND:
    case EXPR_OR:
        *type = expr_type_boolean;
        if (expr_resolve_condition(node->left, ctx, scope, result) != 0)
            return -1;
        return expr_resolve_condition(node->right, ctx, scope, result);
    case EXPR_NOT:
        *type = expr_type_boolean;
        return expr_resolve_condition(node->arg, ctx, scope, result);
    case EXPR_EQL:
    case EXPR_NQL:
    case EXPR_LT:
    case EXPR_GT:
    case EXPR_LTE:
    case EXPR_GTE:
        *type = expr_type_boolean;
        return expr_resolve_cmp(node, ctx, scope, result);
    case EXPR_ADD:
    case EXPR_SUB:
    case EXPR_MUL:
    case EXPR_DIV:
    case EXPR_MOD:
    case EXPR_BIT_AND:
    case EXPR_BIT_OR:
    case EXPR_BIT_XOR:
    case EXPR_BIT_LSHIFT:
    case EXPR_BIT_RSHIFT:
        *type = expr_type_number;
        if (expr_resolve_number(node->left, ctx, scope, result) != 0)
            return -1;
        return expr_resolve_number(node->right, ctx, scope, result);
    case EXPR_BIT_NOT:
    case EXPR_MINUS:
        *type = expr_type_number;
        return expr_resolve_number(node->arg, ctx, scope, result);
    case EXPR_MATCH:
    case EXPR_NMATCH: {
        expr_type_t operand = expr_type_any;
        *type = expr_type_boolean;
        return expr_resolve_scalar(node->regex_expr, ctx, scope, result, &operand);
    }
    case EXPR_DEFAULT: {
        expr_type_t left = expr_type_any;
        expr_type_t right = expr_type_any;
        if (expr_resolve(node->left, ctx, scope, result, &left) != 0)
            return -1;
        if (expr_resolve(node->right, ctx, scope, result, &right) != 0)
            return -1;
        *type = expr_type_join(left, right);
        return 0;
    }
    case EXPR_IF: {
        expr_type_t cond_then = expr_type_any;
        expr_type_t cond_else = expr_type_any;
        if (expr_resolve_condition(node->cond, ctx, scope, result) != 0)
            return -1;
        if (expr_resolve(node->cond_then, ctx, scope, result, &cond_then) != 0)
            return -1;
        if (expr_resolve(node->cond_else, ctx, scope, result, &cond_else) != 0)
            return -1;
        *type = expr_type_join(cond_then, cond_else);
        return 0;
    }
    case EXPR_CALL:
        return expr_resolve_call(node, ctx, scope, result, type);
    }

    return -1;
}

static void expr_set_error(char *errbuf, size_t errbuf_size, const char *msg)
{
    if ((errbuf != NULL) && (errbuf_size > 0))
        snprintf(errbuf, errbuf_size, "%s", msg);
}

/* The scanner does not return an error when it can not allocate memory. */
static YY_BUFFER_STATE expr_scan_string(const char *str, yyscan_t scanner)
{
    jmp_buf env;
    if (setjmp(env) != 0) {
        expr_yyset_extra(NULL, scanner);
        return NULL;
    }

    expr_yyset_extra(&env, scanner);
    YY_BUFFER_STATE buffer = expr_yy_scan_string(str, scanner);
    expr_yyset_extra(NULL, scanner);
    return buffer;
}

expr_t *expr_compile(const expr_ctx_t *ctx, const char *str, char *errbuf, size_t errbuf_size)
{
    expr_set_error(errbuf, errbuf_size, "");

    if (str == NULL) {
        expr_set_error(errbuf, errbuf_size, "missing expression");
        return NULL;
    }

    expr_t *expr = calloc(1, sizeof(*expr));
    if (expr == NULL) {
        expr_set_error(errbuf, errbuf_size, "out of memory");
        return NULL;
    }

    yyscan_t scanner;
    if (expr_yylex_init(&scanner) != 0) {
        expr_set_error(errbuf, errbuf_size, "out of memory");
        free(expr);
        return NULL;
    }

    YY_BUFFER_STATE buffer = expr_scan_string(str, scanner);
    if (buffer == NULL) {
        expr_set_error(errbuf, errbuf_size, "out of memory");
        expr_yylex_destroy(scanner);
        free(expr);
        return NULL;
    }

    expr_type_t type = expr_type_any;
    expr_parse_result_t result = {0};
    int status = expr_yyparse(scanner, &result);

    expr_yy_delete_buffer(buffer, scanner);
    expr_yylex_destroy(scanner);

    if ((status == 0) && (result.root != NULL))
        status = expr_resolve(result.root, ctx, NULL, &result, &type);
    else
        status = -1;

    if (status == 0)
        status = expr_check_scalar(result.root, type, "result", &result);

    if (status != 0) {
        expr_set_error(errbuf, errbuf_size,
                       result.error_msg[0] != '\0' ? result.error_msg : "out of memory");
        expr_node_free(result.root);
        free(expr);
        return NULL;
    }

    expr->root = result.root;

    return expr;
}

void expr_free(expr_t *expr)
{
    if (expr == NULL)
        return;

    expr_node_free(expr->root);
    free(expr);
}
