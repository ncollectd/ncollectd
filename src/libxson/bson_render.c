// SPDX-License-Identifier: GPL-2.0-only

#include "ncollectd.h"
#include "libxson/bson.h"
#include "libxson/render.h"
#include "libxson/bson_render.h"

#include <stdbool.h>
#include <stdlib.h>

/* The render writes in a strbuf_t, that is for strings.  The binary data is
 * written with a buf_t that shares the memory of the strbuf_t: strbuf2buf gets
 * the buf_t from the strbuf_t and buf2strbuf gives the memory, that can be
 * reallocated, and the new length back to the strbuf_t. */
void render_bson_init(xson_render_t *r)
{
    strbuf2buf(&r->bbuf, r->buf);
}

/* the strbuf_t can be changed between the calls to the render */
static size_t render_bson_begin(xson_render_t *r)
{
    strbuf2buf(&r->bbuf, r->buf);
    return r->bbuf.pos;
}

/* pos is the length of the buffer before the element was written */
static int render_bson_end(xson_render_t *r, size_t pos, int status)
{
    if (status != 0)
        r->bbuf.pos = pos;

    buf2strbuf(r->buf, &r->bbuf);
    return status;
}

/* put a number of 1, 2, 4 or 8 bytes in network byte order */
static int render_bson_number(xson_render_t *r, uint64_t n, size_t size)
{
    uint8_t data[8];

    for (size_t i = 0; i < size; i++)
        data[i] = (uint8_t)(n >> (8 * (size - 1 - i)));

    return buf_put(&r->bbuf, data, size);
}

/* put the type with the size in bytes of the number that follows it, and the number */
static int render_bson_type_number(xson_render_t *r, bson_type_t type, uint64_t n)
{
    size_t size = 8;

    if (n <= UINT8_MAX)
        size = 1;
    else if (n <= UINT16_MAX)
        size = 2;
    else if (n <= UINT32_MAX)
        size = 4;

    int status = buf_putuint8(&r->bbuf, (uint8_t)(type | size));
    status |= render_bson_number(r, n, size);
    return status;
}

/* size is the number of values of an array or the number
 * of key value pairs of a map, it is optional */
int render_bson_open(xson_render_t *r, xson_render_block_t type, ssize_t size)
{
    int status = 0;
    size_t pos = render_bson_begin(r);

    switch(type){
    case XSON_RENDER_BLOCK_MAP:
        if (size <= 0)
            status |= buf_putuint8(&r->bbuf, BSON_STYPE_MAP);
        else
            status |= render_bson_type_number(r, BSON_TYPE_MAP, (uint64_t)size);
        break;
    case XSON_RENDER_BLOCK_ARRAY:
        if (size <= 0)
            status |= buf_putuint8(&r->bbuf, BSON_STYPE_ARRAY);
        else
            status |= render_bson_type_number(r, BSON_TYPE_ARRAY, (uint64_t)size);
        break;
    }

    return render_bson_end(r, pos, status);
}

int render_bson_close(xson_render_t *r, xson_render_block_t type)
{
    int status = 0;
    size_t pos = render_bson_begin(r);

    switch(type){
    case XSON_RENDER_BLOCK_MAP:
        status |= buf_putuint8(&r->bbuf, BSON_STYPE_MAP_END);
        break;
    case XSON_RENDER_BLOCK_ARRAY:
        status |= buf_putuint8(&r->bbuf, BSON_STYPE_ARRAY_END);
        break;
    }

    return render_bson_end(r, pos, status);
}

int render_bson_key(xson_render_t *r, xson_render_key_type_t type, xson_render_key_t k)
{
    int status = 0;
    size_t pos = render_bson_begin(r);

    size_t size = 0;

    switch(type) {
    case XSON_RENDER_KEY_TYPE_STRING:
        size = strlen(k.string);
        break;
    case XSON_RENDER_KEY_TYPE_IOV:
        for (int i = 0; i < k.iovcnt; i++) {
            size += k.iov[i].iov_len;
        }
        break;
    }

    status |= render_bson_type_number(r, BSON_TYPE_KEY, size);

    switch(type) {
    case XSON_RENDER_KEY_TYPE_STRING:
        status |= buf_put(&r->bbuf, k.string, size);
        break;
    case XSON_RENDER_KEY_TYPE_IOV:
        for (int i = 0; i < k.iovcnt; i++) {
            status |= buf_put(&r->bbuf, k.iov[i].iov_base, k.iov[i].iov_len);
        }
        break;
    }

    return render_bson_end(r, pos, status);
}

int render_bson_value(xson_render_t *r, xson_render_value_type_t type, xson_render_value_t v)
{
    int status = 0;
    size_t pos = render_bson_begin(r);

    switch(type) {
    case XSON_RENDER_VALUE_TYPE_NULL:
        status |= buf_putuint8(&r->bbuf, BSON_STYPE_NULL);
        break;
    case XSON_RENDER_VALUE_TYPE_STRING:
    case XSON_RENDER_VALUE_TYPE_IOV: {
        size_t size = 0;

        if (type == XSON_RENDER_VALUE_TYPE_STRING) {
            size = strlen(v.string);
        } else {
            for (int i = 0; i < v.iovcnt; i++) {
                size += v.iov[i].iov_len;
            }
        }

        status |= render_bson_type_number(r, BSON_TYPE_STRING, size);

        if (type == XSON_RENDER_VALUE_TYPE_STRING) {
            status |= buf_put(&r->bbuf, v.string, size);
        } else {
            for (int i = 0; i < v.iovcnt; i++) {
                status |= buf_put(&r->bbuf, v.iov[i].iov_base, v.iov[i].iov_len);
            }
        }
    }   break;
    case XSON_RENDER_VALUE_TYPE_FLOAT: {
        uint32_t n = 0;
        memcpy(&n, &v.fnumber, sizeof(n));
        status |= buf_putuint8(&r->bbuf, BSON_STYPE_FLOAT);
        status |= render_bson_number(r, n, sizeof(n));
    }   break;
    case XSON_RENDER_VALUE_TYPE_DOUBLE: {
        uint64_t n = 0;
        memcpy(&n, &v.dnumber, sizeof(n));
        status |= buf_putuint8(&r->bbuf, BSON_STYPE_DOUBLE);
        status |= render_bson_number(r, n, sizeof(n));
    }   break;
    case XSON_RENDER_VALUE_TYPE_INTEGER: {
        /* the integers are signed, see xson_render_integer */
        int64_t n = v.inumber;

        if ((n >= INT8_MIN) && (n <= INT8_MAX)) {
            status |= buf_putuint8(&r->bbuf, BSON_STYPE_INT8);
            status |= render_bson_number(r, (uint64_t)n, 1);
        } else if ((n >= INT16_MIN) && (n <= INT16_MAX)) {
            status |= buf_putuint8(&r->bbuf, BSON_STYPE_INT16);
            status |= render_bson_number(r, (uint64_t)n, 2);
        } else if ((n >= INT32_MIN) && (n <= INT32_MAX)) {
            status |= buf_putuint8(&r->bbuf, BSON_STYPE_INT32);
            status |= render_bson_number(r, (uint64_t)n, 4);
        } else {
            status |= buf_putuint8(&r->bbuf, BSON_STYPE_INT64);
            status |= render_bson_number(r, (uint64_t)n, 8);
        }
    }   break;
    case XSON_RENDER_VALUE_TYPE_UINTEGER:
        status |= render_bson_type_number(r, BSON_TYPE_UINT, v.unumber);
        break;
    case XSON_RENDER_VALUE_TYPE_TRUE:
        status |= buf_putuint8(&r->bbuf, BSON_STYPE_TRUE);
        break;
    case XSON_RENDER_VALUE_TYPE_FALSE:
        status |= buf_putuint8(&r->bbuf, BSON_STYPE_FALSE);
        break;
    }

    return render_bson_end(r, pos, status);
}
