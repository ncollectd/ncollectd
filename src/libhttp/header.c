// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "libutils/common.h"
#include "libhttp/header.h"
#include "libhttp/internal.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdbool.h>

bool http_header_name_is(const char *name, size_t name_len, const char *header)
{
    if ((name == NULL) || (header == NULL))
        return false;

    if (strlen(header) != name_len)
        return false;

    return strncasecmp(name, header, name_len) == 0;
}

bool http_header_has_token(const char *value, size_t value_len, const char *token)
{
    if ((value == NULL) || (token == NULL))
        return false;

    size_t token_len = strlen(token);
    size_t i = 0;

    while (i < value_len) {
        while ((i < value_len) && (http_is_ows(value[i]) || (value[i] == ',')))
            i++;
        size_t start = i;
        while ((i < value_len) && (value[i] != ','))
            i++;
        size_t end = i;
        while ((end > start) && http_is_ows(value[end - 1]))
            end--;
        if ((end - start == token_len) && (strncasecmp(value + start, token, token_len) == 0))
            return true;
    }

    return false;
}

/* The names and the values are const in http_header_t because the arrays of
 * the caller (see http_header_view_t) usually have string literals, but the
 * ones of a set are allocated here. */
static inline void *http_header_owned(const char *str)
{
    return (void *)(uintptr_t)str;
}

/* Returns the separator used to combine repeated headers (RFC 9110 section
 * 5.3), or NULL if the header must be kept as separate entries. */
static const char *http_header_separator(const char *name, size_t name_len)
{
    if (http_header_name_is(name, name_len, "Set-Cookie"))
        return NULL;

    if (http_header_name_is(name, name_len, "Cookie"))
        return "; ";

    return ", ";
}

int http_header_append(http_header_set_t *set, const char *name, size_t name_len,
                                               const char *value, size_t value_len)
{
    if ((name == NULL) || (name_len == 0))
        return -1;

    if (value == NULL)
        value_len = 0;

    const char *sep = http_header_separator(name, name_len);
    if (sep != NULL) {
        for (size_t i = 0; i < set->num; i++) {
            if (!http_header_name_is(name, name_len, set->ptr[i].name))
                continue;

            /* Repeated header: combine the values in order. */
            size_t old_len = set->ptr[i].value != NULL ? strlen(set->ptr[i].value) : 0;
            size_t sep_len = strlen(sep);
            char *tmp = realloc(http_header_owned(set->ptr[i].value),
                                old_len + sep_len + value_len + 1);
            if (tmp == NULL)
                return -1;
            memcpy(tmp + old_len, sep, sep_len);
            if (value_len > 0)
                memcpy(tmp + old_len + sep_len, value, value_len);
            tmp[old_len + sep_len + value_len] = '\0';
            set->ptr[i].value = tmp;
            return 0;
        }
    }

    char *value_dup = sstrndup(value != NULL ? value : "", value_len);
    if (value_dup == NULL)
       return -1;

    char *name_dup = sstrndup(name, name_len);
    if (name_dup == NULL) {
        free(value_dup);
        return -1;
    }

    http_header_t *tmp = realloc(set->ptr, sizeof(set->ptr[0])*(set->num+1));
    if (tmp == NULL) {
        free(name_dup);
        free(value_dup);
        return -1;
    }

    set->ptr = tmp;
    set->ptr[set->num].name = name_dup;
    set->ptr[set->num].value = value_dup;
    set->num++;

    return 0;
}

const char *http_header_view_get(const http_header_view_t *view, const char *name)
{
    if ((view == NULL) || (name == NULL))
        return NULL;

    for (size_t i = 0; i < view->num; i++) {
        if ((view->ptr[i].name != NULL) && (strcasecmp(view->ptr[i].name, name) == 0))
            return view->ptr[i].value;
    }

    return NULL;
}

const char *http_header_get(const http_header_set_t *set, const char *name)
{
    if (set == NULL)
        return NULL;

    http_header_view_t view = http_header_set_view(set);
    return http_header_view_get(&view, name);
}

/* A header name must be a token and a value cannot contain control
 * characters other than HTAB (RFC 9110 section 5.5): with CR or LF the message
 * framing could be broken (header injection). */
bool http_header_is_valid(const char *name, const char *value)
{
    if (name != NULL) {
        if (*name == '\0')
            return false;
        for (const unsigned char *c = (const unsigned char *)name; *c != '\0'; c++) {
            if ((*c <= ' ') || (*c >= 0x7f) || (strchr("\"(),/:;<=>?@[\\]{}", *c) != NULL))
                return false;
        }
    }

    if (value != NULL) {
        for (const unsigned char *c = (const unsigned char *)value; *c != '\0'; c++) {
            if (((*c < ' ') && (*c != '\t')) || (*c == 0x7f))
                return false;
        }
    }

    return true;
}

void http_header_reset(http_header_set_t *set)
{
    for (size_t i=0; i < set->num; i++) {
        free(http_header_owned(set->ptr[i].name));
        free(http_header_owned(set->ptr[i].value));
    }
    free(set->ptr);
    set->ptr = NULL;
    set->num = 0;
}
