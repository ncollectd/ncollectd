/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Expression evaluator. The syntax is documented in ncollectd-expr(5).
 *
 * Values are passed by value and never own memory: strings, objects and arrays
 * are references to data of the caller, which has to be valid until the result
 * of the evaluation is no longer used. There is nothing to free in a value.
 */

typedef enum {
    EXPR_VALUE_UNDEFINED,
    EXPR_VALUE_INTEGER,
    EXPR_VALUE_NUMBER,
    EXPR_VALUE_STRING,
    EXPR_VALUE_BOOLEAN,
    EXPR_VALUE_OBJECT,
    EXPR_VALUE_ARRAY,
} expr_value_type_t;

struct expr_value;
typedef struct expr_value expr_value_t;

struct expr_class;
typedef struct expr_class expr_class_t;

/* Returns the value of a property. The magic number is the one set in the
 * property definition, so the same getter can be used for several of them. */
typedef expr_value_t expr_getter_t(void *obj, int magic);

/* Returns an element of an array, idx is always less than the array length. */
typedef expr_value_t expr_index_t(void *data, size_t idx);

typedef enum {
    EXPR_PROP_NUMBER,
    EXPR_PROP_STRING,
    EXPR_PROP_BOOLEAN,
    EXPR_PROP_OBJECT,
    EXPR_PROP_ARRAY,
} expr_prop_type_t;

/* The type of the property is used to check the expression when it is compiled.
 * The getter can always return an undefined value. */
typedef struct {
    const char *name;
    expr_getter_t *get;
    int magic;
    expr_prop_type_t type;
    const expr_class_t *class;
} expr_prop_t;

struct expr_class {
    const char *name;
    const expr_prop_t *props;
    size_t props_num;
};

/* An integer or a number. */
#define EXPR_GETTER_NUMBER(prop_name, prop_get, prop_magic)             \
    { .name = (prop_name), .get = (prop_get), .magic = (prop_magic),    \
      .type = EXPR_PROP_NUMBER }

#define EXPR_GETTER_STRING(prop_name, prop_get, prop_magic)             \
    { .name = (prop_name), .get = (prop_get), .magic = (prop_magic),    \
      .type = EXPR_PROP_STRING }

#define EXPR_GETTER_BOOLEAN(prop_name, prop_get, prop_magic)            \
    { .name = (prop_name), .get = (prop_get), .magic = (prop_magic),    \
      .type = EXPR_PROP_BOOLEAN }

#define EXPR_GETTER_OBJECT(prop_name, prop_get, prop_magic, prop_class) \
    { .name = (prop_name), .get = (prop_get), .magic = (prop_magic),    \
      .type = EXPR_PROP_OBJECT, .class = (prop_class) }

/* The class is the one of the elements, NULL if they are not objects. */
#define EXPR_GETTER_ARRAY(prop_name, prop_get, prop_magic, prop_class)  \
    { .name = (prop_name), .get = (prop_get), .magic = (prop_magic),    \
      .type = EXPR_PROP_ARRAY, .class = (prop_class) }

#define EXPR_CLASS(class_name, class_props)              \
    { .name = (class_name), .props = (class_props),      \
      .props_num = sizeof(class_props)/sizeof((class_props)[0]) }

struct expr_value {
    expr_value_type_t type;
    union {
        int64_t integer;
        double number;
        bool boolean;
        const char *string;
        struct {
            const expr_class_t *class;
            void *ptr;
        } object;
        struct {
            const expr_class_t *class; /* class of the elements, or NULL */
            expr_index_t *index;
            void *data;
            size_t size;               /* size of each element if index is NULL */
            size_t length;
            const void *list;          /* private, array created by the expression */
            const void *frame;
        } array;
    };
};

static inline expr_value_t expr_undefined(void)
{
    return (expr_value_t){.type = EXPR_VALUE_UNDEFINED};
}

static inline expr_value_t expr_number(double number)
{
    return (expr_value_t){.type = EXPR_VALUE_NUMBER, .number = number};
}

static inline expr_value_t expr_integer(int64_t integer)
{
    return (expr_value_t){.type = EXPR_VALUE_INTEGER, .integer = integer};
}

/* The numbers that do not fit in a signed integer lose precision. */
static inline expr_value_t expr_unsigned(uint64_t number)
{
    if (number > INT64_MAX)
        return expr_number((double)number);
    return expr_integer((int64_t)number);
}

static inline expr_value_t expr_boolean(bool boolean)
{
    return (expr_value_t){.type = EXPR_VALUE_BOOLEAN, .boolean = boolean};
}

/* A NULL string is an undefined value. */
static inline expr_value_t expr_string(const char *string)
{
    if (string == NULL)
        return expr_undefined();
    return (expr_value_t){.type = EXPR_VALUE_STRING, .string = string};
}

/* A NULL object is an undefined value. */
static inline expr_value_t expr_object(const expr_class_t *class, void *ptr)
{
    if ((class == NULL) || (ptr == NULL))
        return expr_undefined();
    return (expr_value_t){.type = EXPR_VALUE_OBJECT, .object = {.class = class, .ptr = ptr}};
}

/* Array of objects: length contiguous structs of the given size. */
static inline expr_value_t expr_array(const expr_class_t *class, void *data,
                                      size_t length, size_t size)
{
    if ((class == NULL) || (data == NULL))
        length = 0;
    return (expr_value_t){.type = EXPR_VALUE_ARRAY,
                          .array = {.class = class, .data = data, .size = size, .length = length}};
}

/* Array of any other thing: the elements are obtained with a function. The class
 * is the one of the elements, NULL if they are not objects. */
static inline expr_value_t expr_array_index(const expr_class_t *class, expr_index_t *index,
                                            void *data, size_t length)
{
    if (index == NULL)
        length = 0;
    return (expr_value_t){.type = EXPR_VALUE_ARRAY,
                          .array = {.class = class, .index = index,
                                    .data = data, .length = length}};
}

/* False if the value is undefined, an object or an array. */
bool expr_value_to_bool(expr_value_t value);
/* Returns NaN if the value can not be converted to a number. */
double expr_value_to_number(expr_value_t value);

/* Global variables for the expressions. */
struct expr_ctx;
typedef struct expr_ctx expr_ctx_t;

expr_ctx_t *expr_ctx_alloc(void);
void expr_ctx_free(expr_ctx_t *ctx);

/* Define a global variable. Fails if the variable already exists. The name is
 * copied, but the data referenced by the value is not. Data that changes
 * between evaluations must be accessible through an object. */
int expr_set_value(expr_ctx_t *ctx, const char *name, expr_value_t value);

static inline int expr_set_number(expr_ctx_t *ctx, const char *name, double number)
{
    return expr_set_value(ctx, name, expr_number(number));
}

static inline int expr_set_integer(expr_ctx_t *ctx, const char *name, int64_t integer)
{
    return expr_set_value(ctx, name, expr_integer(integer));
}

static inline int expr_set_boolean(expr_ctx_t *ctx, const char *name, bool boolean)
{
    return expr_set_value(ctx, name, expr_boolean(boolean));
}

static inline int expr_set_string(expr_ctx_t *ctx, const char *name, const char *string)
{
    return expr_set_value(ctx, name, expr_string(string));
}

static inline int expr_set_object(expr_ctx_t *ctx, const char *name,
                                  const expr_class_t *class, void *ptr)
{
    return expr_set_value(ctx, name, expr_object(class, ptr));
}

/* Define all the properties of the object as global variables. */
int expr_set_global(expr_ctx_t *ctx, const expr_class_t *class, void *ptr);

struct expr;
typedef struct expr expr_t;

/* Compile an expression. The context (that can be NULL) is only used during the
 * compilation. On error returns NULL and a message is written to errbuf. */
expr_t *expr_compile(const expr_ctx_t *ctx, const char *str, char *errbuf, size_t errbuf_size);
void expr_free(expr_t *expr);

/* The result is never an object or an array.
 * Does not modify the expression, so it can be evaluated by several threads. */
expr_value_t expr_eval(const expr_t *expr);
