/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

/* Private definitions of libexpr. */

#pragma once

#include <regex.h>
#include <setjmp.h>

#include "libexpr/expr.h"

typedef enum {
    EXPR_LITERAL,
    EXPR_LIST,

    EXPR_IDENTIFIER, /* Not resolved yet, only exists while compiling. */
    EXPR_GLOBAL,
    EXPR_LOCAL,
    EXPR_MEMBER,
    EXPR_INDEX,

    EXPR_AND,
    EXPR_OR,
    EXPR_NOT,
    EXPR_EQL,
    EXPR_NQL,
    EXPR_LT,
    EXPR_GT,
    EXPR_LTE,
    EXPR_GTE,
    EXPR_IN,
    EXPR_MATCH,
    EXPR_NMATCH,

    EXPR_ADD,
    EXPR_SUB,
    EXPR_MUL,
    EXPR_DIV,
    EXPR_MOD,
    EXPR_MINUS,

    EXPR_BIT_AND,
    EXPR_BIT_OR,
    EXPR_BIT_XOR,
    EXPR_BIT_LSHIFT,
    EXPR_BIT_RSHIFT,
    EXPR_BIT_NOT,

    EXPR_IF,
    EXPR_DEFAULT,
    EXPR_CALL,
} expr_node_type_t;

struct expr_node;
typedef struct expr_node expr_node_t;

struct expr_func;
typedef struct expr_func expr_func_t;

struct expr_node {
    expr_node_type_t type;
    int depth;
    int line;
    int column;
    union {
        struct {
            expr_value_t value;
            char *string;            /* Memory of the value if it is a string. */
        } literal;
        struct {
            size_t num;
            expr_node_t **ptr;
        } list;
        expr_node_t *arg;
        struct {
            expr_node_t *left;
            expr_node_t *right;
        };
        struct {
            expr_node_t *cond;
            expr_node_t *cond_then;
            expr_node_t *cond_else;
        };
        struct {
            expr_node_t *regex_expr;
            regex_t regex;
        };
        char *name;
        struct {
            expr_value_t value;      /* Value of the variable, or the object */
            const expr_prop_t *prop; /* and its property. */
        } global;
        size_t local;                /* Number of scopes to go up. */
        struct {
            expr_node_t *obj;
            char *name;
            /* The property if the class of the object is known. */
            const expr_class_t *class;
            const expr_prop_t *prop;
        } member;
        struct {
            const expr_func_t *func;
            expr_node_t *args;       /* Always a list. */
            char *var;               /* NULL if there is no function argument. */
            expr_node_t *body;
        } call;
    };
};

struct expr {
    expr_node_t *root;
};

/* Maximum depth of the tree, as it is walked with recursive functions. */
#define EXPR_MAX_DEPTH 1000

#define EXPR_ERROR_MSG_SIZE 256

typedef struct {
    expr_node_t *root;
    char error_msg[EXPR_ERROR_MSG_SIZE];
} expr_parse_result_t;

__attribute__((format(printf, 4, 5)))
void expr_error(expr_parse_result_t *result, int line, int column, const char *fmt, ...);

void expr_node_free(expr_node_t *node);

const expr_prop_t *expr_class_lookup(const expr_class_t *class, const char *name);

typedef enum {
    EXPR_FUNC_MATH,    /* Function of the C library. */
    EXPR_FUNC_ROUND,   /* The same, but an integer is returned unchanged. */
    EXPR_FUNC_CALL,    /* Is not called if an argument is undefined. */
    EXPR_FUNC_DEFINED,
    EXPR_FUNC_ANY,
    EXPR_FUNC_ALL,
    EXPR_FUNC_COUNT,
    EXPR_FUNC_SUM,
    EXPR_FUNC_AVG,
    EXPR_FUNC_MAX,
    EXPR_FUNC_MIN,
    EXPR_FUNC_FILTER,
} expr_func_type_t;

#define EXPR_FUNC_MAX_ARGS 2

struct expr_func {
    const char *name;
    expr_func_type_t type;
    size_t min_args;
    size_t max_args; /* At most EXPR_FUNC_MAX_ARGS, except in the functions of arrays. */
    bool is_boolean; /* The result is a boolean, otherwise it is a number. */
    union {
        double (*math1)(double);
        double (*math2)(double, double);
        expr_value_t (*call)(const expr_value_t *args);
    };
};

/* The network is an address with an optional prefix. False if it is not valid. */
bool expr_network_is_valid(const char *network);

const expr_func_t *expr_func_lookup(const char *name);

static inline bool expr_func_is_aggregate(const expr_func_t *func)
{
    return func->type >= EXPR_FUNC_ANY;
}
