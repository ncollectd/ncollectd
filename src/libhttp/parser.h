/* SPDX-License-Identifier: GPL-2.0-only OR MIT                     */
/* SPDX-FileCopyrightText: Copyright (c) 2009-2014 Kazuho Oku       */
/* SPDX-FileCopyrightText: Copyright (c) 2009-2014 Tokuhiro Matsuno */
/* SPDX-FileCopyrightText: Copyright (c) 2009-2014 Daisuke Murase   */
/* SPDX-FileCopyrightText: Copyright (c) 2009-2014 Shigeo Mitsunari */
/* SPDX-FileContributor: Kazuho Oku                                 */
/* SPDX-FileContributor: Tokuhiro Matsuno                           */
/* SPDX-FileContributor: Daisuke Murase                             */
/* SPDX-FileContributor: Shigeo Mitsunari                           */

#pragma once

#include <sys/types.h>

#include "libhttp/header.h"
#include "libhttp/http.h"

/* contains name and value of a header (name == NULL if is a continuing line
 * of a multiline header). The pointers refer to the parsed buffer; the
 * offsets are relative to its start and remain valid if the buffer is
 * reallocated. */

typedef struct {
    const char *name;
    size_t name_offset;
    size_t name_len;
    const char *value;
    size_t value_offset;
    size_t value_len;
} http_parse_header_t;

typedef struct {
    http_method_t http_method;
    const char *method;
    size_t method_offset;
    size_t method_len;
    const char *path;
    size_t path_offset;
    size_t path_len;
    http_version_t http_version;
    int minor_version;
    http_parse_header_t *headers;
    size_t num_headers;
} http_parse_request_t;

/* returns number of bytes consumed if successful, -2 if request is partial,
 * -3 if there are more headers than the capacity of the headers array,
 * -4 if the version is valid but its major version is not 1 (e.g. HTTP/2.0),
 * -1 if failed.
 * If last_len is not 0 it is the length of the buffer in the previous call,
 * which returned -2: nothing is parsed (and no error is found) until the
 * end of the headers arrives.
 * num_headers is an in/out parameter: on input it must hold the capacity of
 * the headers array and on output it holds the number of parsed headers, so
 * it must be reset to the capacity before every call (also on retries). */
int http_parse_request(http_parse_request_t *request,
                       const char *buf, size_t len, size_t last_len);

typedef struct {
    http_version_t http_version;
    int minor_version;
    int status;
    const char *msg;
    size_t msg_offset;
    size_t msg_len;
    http_parse_header_t *headers;
    size_t num_headers;
} http_parse_response_t;

/* ditto */
int http_parse_response(http_parse_response_t *response,
                        const char *_buf, size_t len, size_t last_len);

/* Maximum size of the optional framing of a chunked content: the whitespace
 * after the chunk sizes, the chunk extensions and the trailers of the whole
 * content. They are discarded while decoding, so they are not limited by the
 * maximum size of the content. The mandatory framing (the chunk size and the
 * two CRLF of every chunk) is not counted: a content sent in small chunks is
 * valid, whatever its size is. */
#define HTTP_CHUNKED_OVERHEAD_MAX 65536

/* should be zero-filled before start */
typedef struct {
    size_t bytes_left_in_chunk; /* number of bytes left in current chunk */
    size_t _overhead;           /* size of the optional framing consumed */
    char consume_trailer;       /* if trailing headers should be consumed */
    char _hex_count;
    char _state;
} http_chunked_decoder_t;

/* the function rewrites the buffer given as (buf, bufsz) removing the chunked-
 * encoding headers.  When the function returns without an error, bufsz is
 * updated to the length of the decoded data available.  Applications should
 * repeatedly call the function while it returns -2 (incomplete) every time
 * supplying newly arrived data.  If the end of the chunked-encoded data is
 * found, the function returns a non-negative number indicating the number of
 * octets left undecoded, that starts from the offset returned by `*bufsz`.
 * Returns -1 on error. The lines must end with CRLF, the chunk size can only
 * be followed by a chunk extension (";...") and control characters are not
 * allowed in the chunk extensions nor in the trailers. It is also an error if
 * the chunk extensions plus the trailers are longer than
 * HTTP_CHUNKED_OVERHEAD_MAX.
 */
ssize_t http_decode_chunked(http_chunked_decoder_t *decoder, char *buf, size_t *bufsz);
