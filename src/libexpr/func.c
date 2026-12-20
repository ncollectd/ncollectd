// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <arpa/inet.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>

#include "libexpr/node.h"
#include "libexpr/value.h"
#include "libutils/time.h"

static expr_value_t func_random(__attribute__((unused)) const expr_value_t *args)
{
    /* coverity[DC.WEAK_CRYPTO] */
    return expr_integer(random());
}

static expr_value_t func_time(__attribute__((unused)) const expr_value_t *args)
{
    return expr_number(CDTIME_T_TO_DOUBLE(cdtime()));
}

static expr_value_t func_abs(const expr_value_t *args)
{
    expr_value_t num = expr_value_numeric(args[0]);
    if ((num.type == EXPR_VALUE_INTEGER) && (num.integer != INT64_MIN))
        return expr_integer(num.integer < 0 ? -num.integer : num.integer);
    return expr_number(fabs(expr_value_to_number(num)));
}

static expr_value_t func_isnan(const expr_value_t *args)
{
    return expr_boolean(isnan(expr_value_to_number(args[0])));
}

static expr_value_t func_isinf(const expr_value_t *args)
{
    return expr_boolean(isinf(expr_value_to_number(args[0])));
}

static expr_value_t func_isnormal(const expr_value_t *args)
{
    return expr_boolean(isnormal(expr_value_to_number(args[0])));
}

static expr_value_t func_contains(const expr_value_t *args)
{
    char buf0[EXPR_STRING_BUFFER];
    char buf1[EXPR_STRING_BUFFER];
    return expr_boolean(strstr(expr_value_to_string(args[0], buf0),
                               expr_value_to_string(args[1], buf1)) != NULL);
}

static expr_value_t func_startswith(const expr_value_t *args)
{
    char buf0[EXPR_STRING_BUFFER];
    char buf1[EXPR_STRING_BUFFER];
    const char *str = expr_value_to_string(args[0], buf0);
    const char *prefix = expr_value_to_string(args[1], buf1);
    return expr_boolean(strncmp(str, prefix, strlen(prefix)) == 0);
}

static expr_value_t func_endswith(const expr_value_t *args)
{
    char buf0[EXPR_STRING_BUFFER];
    char buf1[EXPR_STRING_BUFFER];
    const char *str = expr_value_to_string(args[0], buf0);
    const char *suffix = expr_value_to_string(args[1], buf1);
    size_t str_len = strlen(str);
    size_t suffix_len = strlen(suffix);
    if (suffix_len > str_len)
        return expr_boolean(false);
    return expr_boolean(strcmp(str + str_len - suffix_len, suffix) == 0);
}

static expr_value_t func_iequals(const expr_value_t *args)
{
    char buf0[EXPR_STRING_BUFFER];
    char buf1[EXPR_STRING_BUFFER];
    return expr_boolean(strcasecmp(expr_value_to_string(args[0], buf0),
                                   expr_value_to_string(args[1], buf1)) == 0);
}

typedef struct {
    int family;
    unsigned int bits;       /* Length of the prefix. */
    uint8_t addr[16];
} expr_network_t;

static bool expr_parse_address(const char *str, expr_network_t *net)
{
    if (inet_pton(AF_INET, str, net->addr) == 1) {
        net->family = AF_INET;
        net->bits = 32;
        return true;
    }

    if (inet_pton(AF_INET6, str, net->addr) == 1) {
        net->family = AF_INET6;
        net->bits = 128;
        return true;
    }

    return false;
}

static bool expr_parse_network(const char *str, expr_network_t *net)
{
    const char *slash = strchr(str, '/');
    if (slash == NULL)
        return expr_parse_address(str, net);

    char addr[INET6_ADDRSTRLEN];
    size_t len = (size_t)(slash - str);
    if (len >= sizeof(addr))
        return false;
    memcpy(addr, str, len);
    addr[len] = '\0';
    if (!expr_parse_address(addr, net))
        return false;

    const char *prefix = slash + 1;
    size_t digits = strspn(prefix, "0123456789");
    if ((digits < 1) || (digits > 3) || (prefix[digits] != '\0'))
        return false;

    unsigned int bits = (unsigned int)strtoul(prefix, NULL, 10);
    if (bits > net->bits)
        return false;
    net->bits = bits;
    return true;
}

bool expr_network_is_valid(const char *network)
{
    expr_network_t net;
    return expr_parse_network(network, &net);
}

/* Undefined if the address or the network are not valid. */
static expr_value_t func_incidr(const expr_value_t *args)
{
    char buf0[EXPR_STRING_BUFFER];
    char buf1[EXPR_STRING_BUFFER];
    expr_network_t addr;
    expr_network_t net;
    if (!expr_parse_address(expr_value_to_string(args[0], buf0), &addr) ||
        !expr_parse_network(expr_value_to_string(args[1], buf1), &net))
        return expr_undefined();

    if (addr.family != net.family)
        return expr_boolean(false);

    size_t bytes = net.bits / 8;
    if (memcmp(addr.addr, net.addr, bytes) != 0)
        return expr_boolean(false);

    unsigned int bits = net.bits % 8;
    if (bits == 0)
        return expr_boolean(true);

    unsigned int mask = (0xffU << (8 - bits)) & 0xffU;
    return expr_boolean(((addr.addr[bytes] ^ net.addr[bytes]) & mask) == 0);
}

#define FUNC_MATH1(fname, func)  {fname, EXPR_FUNC_MATH, 1, 1, false, {.math1 = (func)}}
#define FUNC_MATH2(fname, func)  {fname, EXPR_FUNC_MATH, 2, 2, false, {.math2 = (func)}}
#define FUNC_ROUND(fname, func)  {fname, EXPR_FUNC_ROUND, 1, 1, false, {.math1 = (func)}}
#define FUNC_CALL(fname, nargs, func) {fname, EXPR_FUNC_CALL, nargs, nargs, false, {.call = (func)}}
#define FUNC_BOOL(fname, nargs, func) {fname, EXPR_FUNC_CALL, nargs, nargs, true, {.call = (func)}}
#define FUNC_ARRAY(fname, ftype, max, is_bool) {fname, ftype, 1, max, is_bool, {.call = NULL}}

static const expr_func_t expr_funcs[] = {
    FUNC_ARRAY("any",    EXPR_FUNC_ANY,   1, true),
    FUNC_ARRAY("all",    EXPR_FUNC_ALL,   1, true),
    FUNC_ARRAY("count",  EXPR_FUNC_COUNT, 1, false),
    FUNC_ARRAY("sum",    EXPR_FUNC_SUM,   1, false),
    FUNC_ARRAY("avg",    EXPR_FUNC_AVG,   1, false),
    FUNC_ARRAY("max",    EXPR_FUNC_MAX,   SIZE_MAX, false),
    FUNC_ARRAY("min",    EXPR_FUNC_MIN,   SIZE_MAX, false),
    FUNC_ARRAY("filter", EXPR_FUNC_FILTER, 1, false),
    {"defined", EXPR_FUNC_DEFINED, 1, 1, true, {.call = NULL}},
    FUNC_BOOL("contains",   2, func_contains),
    FUNC_BOOL("startswith", 2, func_startswith),
    FUNC_BOOL("endswith",   2, func_endswith),
    FUNC_BOOL("iequals",    2, func_iequals),
    FUNC_BOOL("incidr",     2, func_incidr),
    FUNC_CALL("random",     0, func_random),
    FUNC_CALL("time",       0, func_time),
    FUNC_CALL("abs",        1, func_abs),
    FUNC_BOOL("isnan",      1, func_isnan),
    FUNC_BOOL("isinf",      1, func_isinf),
    FUNC_BOOL("isnormal",   1, func_isnormal),
    FUNC_ROUND("ceil",  ceil),
    FUNC_ROUND("floor", floor),
    FUNC_ROUND("round", round),
    FUNC_ROUND("trunc", trunc),
    FUNC_MATH1("exp",   exp),
    FUNC_MATH1("expm1", expm1),
    FUNC_MATH1("log",   log),
    FUNC_MATH1("log2",  log2),
    FUNC_MATH1("log10", log10),
    FUNC_MATH1("log1p", log1p),
    FUNC_MATH1("sqrt",  sqrt),
    FUNC_MATH1("cbrt",  cbrt),
    FUNC_MATH1("sin",   sin),
    FUNC_MATH1("cos",   cos),
    FUNC_MATH1("tan",   tan),
    FUNC_MATH1("asin",  asin),
    FUNC_MATH1("acos",  acos),
    FUNC_MATH1("atan",  atan),
    FUNC_MATH1("sinh",  sinh),
    FUNC_MATH1("cosh",  cosh),
    FUNC_MATH1("tanh",  tanh),
    FUNC_MATH1("asinh", asinh),
    FUNC_MATH1("acosh", acosh),
    FUNC_MATH1("atanh", atanh),
    FUNC_MATH2("pow",   pow),
    FUNC_MATH2("hypot", hypot),
    FUNC_MATH2("atan2", atan2),
};

const expr_func_t *expr_func_lookup(const char *name)
{
    for (size_t i = 0; i < sizeof(expr_funcs)/sizeof(expr_funcs[0]); i++) {
        if (strcmp(expr_funcs[i].name, name) == 0)
            return &expr_funcs[i];
    }

    return NULL;
}
