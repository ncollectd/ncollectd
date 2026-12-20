/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <stddef.h>
#include <stdbool.h>

/* Decodes the percent-encoding ("%2F") of src into dst, which must have room for the length of
 * src plus the final '\0': the decoded string is never longer, so it can be decoded in place
 * (dst == src). If form is true a '+' is decoded as a space, as in a query string or in a body of
 * type application/x-www-form-urlencoded; it must be false for the segments of a path. Returns 0
 * on success or -1 if the encoding is not valid (a '%' that is not followed by two hexadecimal
 * digits) or if it encodes a '\0', in which case the content of dst is undefined. */
int http_url_decode(char *dst, const char *src, bool form);

/* A parameter of a query string. */
typedef struct {
    char *key;
    char *value;
} http_query_param_t;

/* Splits in place a query string ("a=1&b=2") or a body of type
 * application/x-www-form-urlencoded: str is modified and the keys and values of params, which are
 * decoded, point into it. A parameter without '=' has an empty value and the empty parameters
 * ("a=1&&b=2") are skipped. num is the capacity of params: the parameters that do not fit are
 * ignored. Returns the number of parameters stored or -1 if the encoding of a parameter is not
 * valid. */
int http_query_split(http_query_param_t *params, size_t num, char *str);

/* Returns the value of the first parameter with that key or NULL if there is none. */
const char *http_query_get(const http_query_param_t *params, size_t num, const char *key);
