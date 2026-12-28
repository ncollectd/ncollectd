/* SPDX-License-Identifier: GPL-2.0-only OR MIT                     */
/* SPDX-FileCopyrightText: Copyright (c) 2020-2025 Samuel Ugochukwu */
/* SPDX-FileContributor: Samuel Ugochukwu <sammycageagle@gmail.com> */

#ifndef XVG_UTILS_H
#define XVG_UTILS_H

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <float.h>
#include <math.h>

#define XVG_IS_NUM(c) ((c) >= '0' && (c) <= '9')
#define XVG_IS_ALPHA(c) (((c) >= 'a' && (c) <= 'z') || ((c) >= 'A' && (c) <= 'Z'))
#define XVG_IS_ALNUM(c) (XVG_IS_ALPHA(c) || XVG_IS_NUM(c))
#define XVG_IS_WS(c) ((c) == ' ' || (c) == '\t' || (c) == '\n' || (c) == '\r')

#define xvg_min(a, b) ((a) < (b) ? (a) : (b))
#define xvg_max(a, b) ((a) > (b) ? (a) : (b))
#define xvg_clamp(v, lo, hi) ((v) < (lo) ? (lo) : ((v) > (hi) ? (hi) : (v)))

#define xvg_alpha(c) (((c) >> 24) & 0xff)
#define xvg_red(c) (((c) >> 16) & 0xff)
#define xvg_green(c) (((c) >> 8) & 0xff)
#define xvg_blue(c) (((c) >> 0) & 0xff)

#define xvg_array_init(array) \
    do { \
        (array).data = NULL; \
        (array).size = 0; \
        (array).capacity = 0; \
    } while(0)

/* Returns the data with room for count items more. Without memory it is the same data, and
 * the capacity does not change. */
static inline void *xvg_array_grow(void *data, int size, int count, size_t item_size,
                                   int *capacity)
{
    if (count <= *capacity - size)
        return data;

    int64_t wanted = (int64_t)size + count;
    int64_t newcapacity = *capacity == 0 ? 8 : *capacity;
    while (newcapacity < wanted)
        newcapacity *= 2;
    if ((newcapacity > INT_MAX) || ((uint64_t)newcapacity > SIZE_MAX / item_size))
        return data;

    void *newdata = realloc(data, (size_t)newcapacity * item_size);
    if (newdata == NULL)
        return data;
    *capacity = (int)newcapacity;
    return newdata;
}

/* Make room for count items more. It is false if there is no memory: the array is as it was,
 * and nothing can be added. */
#define xvg_array_ensure(array, count) \
    ((array).data = xvg_array_grow((array).data, (array).size, count, \
                                   sizeof((array).data[0]), &(array).capacity), \
     (count) <= (array).capacity - (array).size)

/* It is false if there is no memory: nothing is added. The new data can be the one of the same
 * array: it is read after making room for it. */
#define xvg_array_append_data(array, newdata, count) \
    (((newdata) == NULL) || ((count) <= 0) || \
     (xvg_array_ensure(array, count) && \
      (memcpy((array).data + (array).size, newdata, (count) * sizeof((newdata)[0])), \
       (array).size += (count), true)))

#define xvg_array_append(array, other) xvg_array_append_data(array, (other).data, (other).size)
#define xvg_array_clear(array) ((array).size = 0)
#define xvg_array_destroy(array) free((array).data)

static inline uint32_t xvg_premultiply_argb(uint32_t color)
{
    uint32_t a = xvg_alpha(color);
    uint32_t r = xvg_red(color);
    uint32_t g = xvg_green(color);
    uint32_t b = xvg_blue(color);
    if(a != 255) {
        r = (r * a) / 255;
        g = (g * a) / 255;
        b = (b * a) / 255;
    }

    return (a << 24) | (r << 16) | (g << 8) | (b);
}

static inline bool xvg_parse_number(const char **begin, const char *end, float *number)
{
    const char *it = *begin;
    float integer = 0;
    float fraction = 0;
    float exponent = 0;
    int sign = 1;
    int expsign = 1;

    if(it < end && *it == '+') {
        ++it;
    } else if(it < end && *it == '-') {
        ++it;
        sign = -1;
    }

    if(it >= end || (*it != '.' && !XVG_IS_NUM(*it)))
        return false;
    if(XVG_IS_NUM(*it)) {
        do {
            integer = 10.f * integer + (*it++ - '0');
        } while(it < end && XVG_IS_NUM(*it));
    }

    if(it < end && *it == '.') {
        ++it;
        if(it >= end || !XVG_IS_NUM(*it))
            return false;
        float divisor = 1.f;
        do {
            fraction = 10.f * fraction + (*it++ - '0');
            divisor *= 10.f;
        } while(it < end && XVG_IS_NUM(*it));
        fraction /= divisor;
    }

    if(it < end && (*it == 'e' || *it == 'E')) {
        ++it;
        if(it < end && *it == '+') {
            ++it;
        } else if(it < end && *it == '-') {
            ++it;
            expsign = -1;
        }

        if(it >= end || !XVG_IS_NUM(*it))
            return false;
        do {
            exponent = 10 * exponent + (*it++ - '0');
        } while(it < end && XVG_IS_NUM(*it));
    }

    *begin = it;
    *number = sign * (integer + fraction);
    if(exponent)
        *number *= powf(10.f, expsign * exponent);
    return *number >= -FLT_MAX && *number <= FLT_MAX;
}

static inline bool xvg_skip_delim(const char **begin, const char *end, const char delim)
{
    const char *it = *begin;
    if(it < end && *it == delim) {
        *begin = it + 1;
        return true;
    }

    return false;
}

static inline bool xvg_skip_string(const char **begin, const char *end, const char *data)
{
    const char *it = *begin;
    while(it < end && *data && *it == *data) {
        ++data;
        ++it;
    }

    if(*data == '\0') {
        *begin = it;
        return true;
    }

    return false;
}

static inline bool xvg_skip_ws(const char **begin, const char *end)
{
    const char *it = *begin;
    while(it < end && XVG_IS_WS(*it))
        ++it;
    *begin = it;
    return it < end;
}

static inline bool xvg_skip_ws_and_delim(const char **begin, const char *end, char delim)
{
    const char *it = *begin;
    if(xvg_skip_ws(&it, end)) {
        if(!xvg_skip_delim(&it, end, delim))
            return false;
        xvg_skip_ws(&it, end);
    } else {
        return false;
    }

    *begin = it;
    return it < end;
}

static inline bool xvg_skip_ws_and_comma(const char **begin, const char *end)
{
    return xvg_skip_ws_and_delim(begin, end, ',');
}

static inline bool xvg_skip_ws_or_delim(const char **begin, const char *end, char delim,
                                        bool *has_delim)
{
    const char *it = *begin;
    if(has_delim)
        *has_delim = false;
    if(xvg_skip_ws(&it, end)) {
        if(xvg_skip_delim(&it, end, delim)) {
            if(has_delim)
                *has_delim = true;
            xvg_skip_ws(&it, end);
        }
    }

    if(it == *begin)
        return false;
    *begin = it;
    return it < end;
}

static inline bool xvg_skip_ws_or_comma(const char **begin, const char *end, bool *has_comma)
{
    return xvg_skip_ws_or_delim(begin, end, ',', has_comma);
}

#endif // XVG_UTILS_H
