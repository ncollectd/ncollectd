// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libexpr/value.h"

static expr_value_t expr_string_numeric(const char *str)
{
    if ((str == NULL) || (*str == '\0'))
        return expr_number(NAN);

    errno = 0;
    char *endptr = NULL;
    long long integer = strtoll(str, &endptr, 10);
    if ((errno == 0) && (endptr != str) && (*endptr == '\0'))
        return expr_integer(integer);

    errno = 0;
    endptr = NULL;
    double number = strtod(str, &endptr);
    if ((errno != 0) || (endptr == str) || (*endptr != '\0'))
        return expr_number(NAN);

    return expr_number(number);
}

expr_value_t expr_value_numeric(expr_value_t value)
{
    switch (value.type) {
    case EXPR_VALUE_INTEGER:
    case EXPR_VALUE_NUMBER:
        return value;
    case EXPR_VALUE_STRING:
        return expr_string_numeric(value.string);
    case EXPR_VALUE_BOOLEAN:
        return expr_integer(value.boolean ? 1 : 0);
    case EXPR_VALUE_UNDEFINED:
    case EXPR_VALUE_OBJECT:
    case EXPR_VALUE_ARRAY:
        break;
    }

    return expr_undefined();
}

double expr_value_to_number(expr_value_t value)
{
    value = expr_value_numeric(value);
    if (value.type == EXPR_VALUE_INTEGER)
        return (double)value.integer;
    if (value.type == EXPR_VALUE_NUMBER)
        return value.number;
    return NAN;
}

expr_tristate_t expr_value_to_tristate(expr_value_t value)
{
    bool boolean = false;

    switch (value.type) {
    case EXPR_VALUE_UNDEFINED:
    case EXPR_VALUE_OBJECT:
    case EXPR_VALUE_ARRAY:
        return EXPR_UNKNOWN;
    case EXPR_VALUE_INTEGER:
        boolean = value.integer != 0;
        break;
    case EXPR_VALUE_NUMBER:
        boolean = !isnan(value.number) && (value.number != 0.0);
        break;
    case EXPR_VALUE_STRING:
        boolean = (value.string != NULL) && (value.string[0] != '\0');
        break;
    case EXPR_VALUE_BOOLEAN:
        boolean = value.boolean;
        break;
    }

    return boolean ? EXPR_TRUE : EXPR_FALSE;
}

bool expr_value_to_bool(expr_value_t value)
{
    return expr_value_to_tristate(value) == EXPR_TRUE;
}

const char *expr_value_to_string(expr_value_t value, char buffer[static EXPR_STRING_BUFFER])
{
    switch (value.type) {
    case EXPR_VALUE_INTEGER:
        snprintf(buffer, EXPR_STRING_BUFFER, "%" PRId64, value.integer);
        return buffer;
    case EXPR_VALUE_NUMBER:
        dtoa(value.number, buffer, EXPR_STRING_BUFFER);
        return buffer;
    case EXPR_VALUE_STRING:
        return value.string;
    case EXPR_VALUE_BOOLEAN:
        return value.boolean ? "true" : "false";
    case EXPR_VALUE_UNDEFINED:
    case EXPR_VALUE_OBJECT:
    case EXPR_VALUE_ARRAY:
        break;
    }

    return "";
}

bool expr_value_to_bits(expr_value_t value, uint64_t *bits)
{
    if (value.type == EXPR_VALUE_INTEGER) {
        *bits = (uint64_t)value.integer;
        return true;
    }

    if (value.type != EXPR_VALUE_NUMBER)
        return false;

    /* These are also false with NaN. */
    if ((value.number >= 0) && (value.number < 0x1p64)) {
        *bits = (uint64_t)value.number;
        return true;
    }

    if ((value.number < 0) && (value.number >= -0x1p63)) {
        *bits = (uint64_t)(int64_t)value.number;
        return true;
    }

    return false;
}

static expr_cmp_t expr_number_cmp(double lnum, double rnum)
{
    if (isnan(lnum) || isnan(rnum))
        return EXPR_CMP_UNORDERED;
    if (lnum < rnum)
        return EXPR_CMP_LESS;
    if (lnum > rnum)
        return EXPR_CMP_GREATER;
    return EXPR_CMP_EQUAL;
}

static expr_cmp_t expr_integer_cmp(int64_t lnum, int64_t rnum)
{
    if (lnum < rnum)
        return EXPR_CMP_LESS;
    if (lnum > rnum)
        return EXPR_CMP_GREATER;
    return EXPR_CMP_EQUAL;
}

/* Without converting the integer to double, that could lose precision. */
static expr_cmp_t expr_integer_number_cmp(int64_t lnum, double rnum)
{
    if (isnan(rnum))
        return EXPR_CMP_UNORDERED;
    if (rnum >= 0x1p63)
        return EXPR_CMP_LESS;
    if (rnum < -0x1p63)
        return EXPR_CMP_GREATER;

    double rint = trunc(rnum);
    expr_cmp_t cmp = expr_integer_cmp(lnum, (int64_t)rint);
    if (cmp != EXPR_CMP_EQUAL)
        return cmp;
    return expr_number_cmp(rint, rnum);
}

static expr_cmp_t expr_cmp_reverse(expr_cmp_t cmp)
{
    if (cmp == EXPR_CMP_LESS)
        return EXPR_CMP_GREATER;
    if (cmp == EXPR_CMP_GREATER)
        return EXPR_CMP_LESS;
    return cmp;
}

static expr_tristate_t expr_value_cmp_boolean(expr_value_t value)
{
    if (value.type != EXPR_VALUE_STRING)
        return expr_value_to_tristate(value);

    if (strcmp(value.string, "true") == 0)
        return EXPR_TRUE;
    if (strcmp(value.string, "false") == 0)
        return EXPR_FALSE;
    return EXPR_UNKNOWN;
}

expr_cmp_t expr_value_cmp(expr_value_t lval, expr_value_t rval)
{
    if (!expr_value_is_scalar(lval) || !expr_value_is_scalar(rval))
        return EXPR_CMP_UNDEFINED;

    if ((lval.type == EXPR_VALUE_STRING) && (rval.type == EXPR_VALUE_STRING))
        return expr_integer_cmp(strcmp(lval.string, rval.string), 0);

    if ((lval.type == EXPR_VALUE_BOOLEAN) || (rval.type == EXPR_VALUE_BOOLEAN)) {
        expr_tristate_t lbool = expr_value_cmp_boolean(lval);
        expr_tristate_t rbool = expr_value_cmp_boolean(rval);
        if ((lbool == EXPR_UNKNOWN) || (rbool == EXPR_UNKNOWN))
            return EXPR_CMP_UNORDERED;
        return expr_integer_cmp(lbool == EXPR_TRUE, rbool == EXPR_TRUE);
    }

    lval = expr_value_numeric(lval);
    rval = expr_value_numeric(rval);

    if (lval.type == EXPR_VALUE_INTEGER) {
        if (rval.type == EXPR_VALUE_INTEGER)
            return expr_integer_cmp(lval.integer, rval.integer);
        return expr_integer_number_cmp(lval.integer, rval.number);
    }

    if (rval.type == EXPR_VALUE_INTEGER)
        return expr_cmp_reverse(expr_integer_number_cmp(rval.integer, lval.number));
    return expr_number_cmp(lval.number, rval.number);
}
