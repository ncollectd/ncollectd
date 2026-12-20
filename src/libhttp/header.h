/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <stddef.h>
#include <stdbool.h>

/* A header is a name and a value. The names are case insensitive. */
typedef struct {
    const char *name;
    const char *value;
} http_header_t;

/* The headers to send in a message: an array of the caller, usually of string literals, that the
 * library only reads. It is another type than http_header_set_t, so the functions that modify or
 * free a set cannot be called with the array of the caller. */
typedef struct {
    size_t num;
    const http_header_t *ptr;
} http_header_view_t;

/* The view of an array of headers, e.g.
 *     http_header_t headers[] = { { "Accept", "text/plain" } };
 *     http_header_view_t view = HTTP_HEADER_VIEW(headers);
 * It must be an array, not a pointer. */
#define HTTP_HEADER_VIEW(array) \
    ((http_header_view_t){ .num = sizeof(array) / sizeof((array)[0]), .ptr = (array) })

/* The headers received in a message, or built with http_header_append(): the set starts zero
 * initialized, its memory is owned by the set and it is freed with http_header_reset(). */
typedef struct {
    size_t num;
    http_header_t *ptr;
} http_header_set_t;

/* Returns the view of a set, to send its headers in another message. It is valid while the set is
 * not modified. */
static inline http_header_view_t http_header_set_view(const http_header_set_t *set)
{
    return (http_header_view_t){ .num = set->num, .ptr = set->ptr };
}

/* Appends a header to the set, name and value do not need to be '\0'
 * terminated. A repeated header is combined with the previous value as a
 * list ("a, b"), except Set-Cookie, which is kept as separate entries. */
int http_header_append(http_header_set_t *set, const char *name, size_t name_len,
                                               const char *value, size_t value_len);

/* Returns the value of the first header with that name (e.g. "Content-Type")
 * or NULL if there is none. */
const char *http_header_get(const http_header_set_t *set, const char *name);

/* The same for a view. */
const char *http_header_view_get(const http_header_view_t *view, const char *name);

/* Returns true if the name of length name_len is the header name. */
bool http_header_name_is(const char *name, size_t name_len, const char *header);

/* Returns true if a header value that is a list of tokens ("a, b"), of length value_len, has that
 * token. The tokens are case insensitive. */
bool http_header_has_token(const char *value, size_t value_len, const char *token);

/* Checks that a header can be written in a message: name (if not NULL) must
 * be a token and value (if not NULL) cannot contain control characters
 * (like CR or LF) other than HTAB. */
bool http_header_is_valid(const char *name, const char *value);

/* Frees the headers of a set and leaves it empty. */
void http_header_reset(http_header_set_t *set);
