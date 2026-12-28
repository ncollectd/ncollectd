/* SPDX-License-Identifier: GPL-2.0-only OR ISC         */
/* Copyright (c) 2007-2014, Lloyd Hilaiel <me@lloyd.io> */
/* From  http://github.com/lloyd/yajl                   */
#pragma once

#include "libxson/common.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#define JSON_BUF_INIT_SIZE 2048

/**
 * json_buf is a buffer with exponential growth.  the buffer ensures that
 * you are always null padded.
 *
 * Without memory the buffer fails: it keeps what it has, that can be
 * nothing, and nothing else is added to it until it is cleared.  So a text
 * can be made in many steps, and json_buf_failed is asked only at the end,
 * before the text is used.
 */

static inline bool json_buf_ensure_available(json_buf_t *buf, size_t want)
{
    assert(buf != NULL);

    if (buf->failed)
        return false;

    /* first call */
    if (buf->data == NULL) {
        buf->data = malloc(JSON_BUF_INIT_SIZE);
        if (buf->data == NULL) {
            buf->failed = true;
            return false;
        }
        buf->len = JSON_BUF_INIT_SIZE;
        buf->data[0] = 0;
    }

    size_t need = buf->len;

    while (want >= (need - buf->used)) need <<= 1;

    if (need != buf->len) {
        unsigned char *data = realloc(buf->data, need);
        if (data == NULL) {
            buf->failed = true;
            return false;
        }
        buf->data = data;
        buf->len = need;
    }

    return true;
}

static inline void json_buf_free(json_buf_t *buf)
{
    assert(buf != NULL);
    if (buf->data)
        free(buf->data);
}

static inline void json_buf_append(json_buf_t *buf, const void * data, size_t len)
{
    if (!json_buf_ensure_available(buf, len))
        return;
    if (len > 0) {
        assert(data != NULL);
        memcpy(buf->data + buf->used, data, len);
        buf->used += len;
        buf->data[buf->used] = 0;
    }
}

static inline void json_buf_clear(json_buf_t *buf)
{
    buf->used = 0;
    buf->failed = false;
    if (buf->data)
        buf->data[buf->used] = 0;
}

/* there was no memory for a part of the text since the buffer was cleared */
static inline bool json_buf_failed(const json_buf_t *buf)
{
    return buf->failed;
}

static inline const unsigned char * json_buf_data(json_buf_t *buf)
{
    return buf->data;
}

static inline size_t json_buf_len(json_buf_t *buf)
{
    return buf->used;
}

static inline void json_buf_truncate(json_buf_t *buf, size_t len)
{
    assert(len <= buf->used);
    buf->used = len;
}
