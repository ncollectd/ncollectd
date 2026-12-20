// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <stddef.h>
#include <stdbool.h>
#include <string.h>

#include "libhttp/url.h"

static inline int http_hex_value(unsigned char c)
{
    if ((c >= '0') && (c <= '9'))
        return c - '0';
    if ((c >= 'a') && (c <= 'f'))
        return c - 'a' + 10;
    if ((c >= 'A') && (c <= 'F'))
        return c - 'A' + 10;
    return -1;
}

int http_url_decode(char *dst, const char *src, bool form)
{
    if ((dst == NULL) || (src == NULL))
        return -1;

    const unsigned char *s = (const unsigned char *)src;
    unsigned char *d = (unsigned char *)dst;

    while (*s != '\0') {
        if (*s == '%') {
            /* The end of the string is not a digit: it is never read beyond it. */
            int high = http_hex_value(s[1]);
            if (high < 0)
                return -1;
            int low = http_hex_value(s[2]);
            if (low < 0)
                return -1;
            unsigned char c = (unsigned char)((high << 4) | low);
            /* It would cut the string for the caller, hiding the rest. */
            if (c == '\0')
                return -1;
            *d++ = c;
            s += 3;
        } else if (form && (*s == '+')) {
            *d++ = ' ';
            s++;
        } else {
            *d++ = *s++;
        }
    }

    *d = '\0';

    return 0;
}

int http_query_split(http_query_param_t *params, size_t num, char *str)
{
    if (str == NULL)
        return 0;

    size_t n = 0;
    char *key = str;

    while (key != NULL) {
        char *next = strchr(key, '&');
        if (next != NULL) {
            *next = '\0';
            next++;
        }

        if ((key[0] != '\0') && (n < num)) {
            /* The '=' is looked up before decoding: an encoded one ("%3D") is part of the key
             * or of the value. A parameter without it has an empty value: the end of the key. */
            char *value = strchr(key, '=');
            if (value != NULL) {
                *value = '\0';
                value++;
            } else {
                value = key + strlen(key);
            }

            if ((http_url_decode(key, key, true) != 0) ||
                (http_url_decode(value, value, true) != 0))
                return -1;

            params[n].key = key;
            params[n].value = value;
            n++;
        }

        key = next;
    }

    return (int)n;
}

const char *http_query_get(const http_query_param_t *params, size_t num, const char *key)
{
    if ((params == NULL) || (key == NULL))
        return NULL;

    for (size_t i = 0; i < num; i++) {
        if (strcmp(params[i].key, key) == 0)
            return params[i].value;
    }

    return NULL;
}
