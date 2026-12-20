/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

/* Private functions to convert and compare values. */

#pragma once

#include "libexpr/expr.h"
#include "libutils/dtoa.h"

/* The result of a condition: with undefined values it is not known. */
typedef enum {
    EXPR_FALSE,
    EXPR_TRUE,
    EXPR_UNKNOWN,
} expr_tristate_t;

expr_tristate_t expr_value_to_tristate(expr_value_t value);

static inline expr_value_t expr_tristate(expr_tristate_t tristate)
{
    if (tristate == EXPR_UNKNOWN)
        return expr_undefined();
    return expr_boolean(tristate == EXPR_TRUE);
}

static inline bool expr_value_is_scalar(expr_value_t value)
{
    return (value.type == EXPR_VALUE_INTEGER) || (value.type == EXPR_VALUE_NUMBER) ||
           (value.type == EXPR_VALUE_STRING) || (value.type == EXPR_VALUE_BOOLEAN);
}

/* Convert a scalar to an integer or a number, any other value is undefined. */
expr_value_t expr_value_numeric(expr_value_t value);

/* A double, or an integer of 64 bits with sign. */
#define EXPR_STRING_BUFFER DTOA_MAX

/* Convert a scalar to a string, the buffer is used for the numbers. */
const char *expr_value_to_string(expr_value_t value, char buffer[static EXPR_STRING_BUFFER]);

/* The two's complement representation of a number, false if it does not fit. */
bool expr_value_to_bits(expr_value_t value, uint64_t *bits);

typedef enum {
    EXPR_CMP_LESS,
    EXPR_CMP_EQUAL,
    EXPR_CMP_GREATER,
    EXPR_CMP_UNORDERED, /* Different, but neither less nor greater. */
    EXPR_CMP_UNDEFINED,
} expr_cmp_t;

expr_cmp_t expr_value_cmp(expr_value_t lval, expr_value_t rval);
