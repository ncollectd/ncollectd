// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <stdint.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>

#include "libutils/common.h"
#include "libhttp/http.h"
#include "libhttp/parser.h"
#include "libhttp/internal.h"
#include "libutils/buf.h"

/* Size of the reads. */
#define HTTP_BUFFER_SIZE 4096
/* Maximum size of the status line plus the headers of a response. */
#define HTTP_HEAD_MAX_SIZE 65536
/* Maximum number of headers in a response. */
#define HTTP_HEADERS_MAX 64
/* Maximum number of interim (1xx) responses before the final response. */
#define HTTP_INTERIM_MAX 16
/* Default maximum size of the content of a response, see
 * max_content_length in http_client_config_t. */
#define HTTP_CONTENT_MAX_SIZE (64 * 1024 * 1024)
/* Maximum size of the reads while receiving a content with Content-Length. */
#define HTTP_BODY_READ_SIZE 65536

/* Maximum size of the pieces of content asked to content_cb of a request. As
 * a chunk its size is written with four hexadecimal digits. */
#define HTTP_STREAM_CHUNK_SIZE 16384
/* Time between the attempts to connect to a unix socket whose backlog is
 * full. */
#define HTTP_CONNECT_RETRY_MS 10

/* How the client opens its connections. */
typedef enum {
    /* It does not: the connection was given to http_client_init(). */
    HTTP_CONNECT_NONE,
    HTTP_CONNECT_UNIX,
    HTTP_CONNECT_TCP
} http_connect_t;

struct http_client_s {
    /* -1 if there is no connection. It only belongs to the client, which
     * closes it, if it was opened by the client. */
    int fd;
    http_connect_t connect;
    char *path;    /* HTTP_CONNECT_UNIX */
    char *node;    /* HTTP_CONNECT_TCP */
    char *service;
    char *host;
    cdtime_t timeout;
    cdtime_t connect_timeout;
    size_t max_content;
    /* The connection can be used for another request. */
    bool open;
    /* Error of the system of the last request: its errno if it failed with
     * HTTP_ERROR_SOCKET, the error of getaddrinfo() with HTTP_ERROR_RESOLVE. */
    int err;
};

/* Where the content of a response is given as it is received, instead of
 * being stored in the response. */
typedef struct {
    http_sink_cb_t cb;
    void *data;
} http_sink_t;

void http_response_reset(http_response_t *response)
{
    if (response == NULL)
        return;

    http_header_reset(&(response->headers));
    free(response->content);

    /* Nothing of the previous response is left. */
    *response = (http_response_t){0};
}

void *http_response_take_content(http_response_t *response, size_t *content_length)
{
    if (content_length != NULL)
        *content_length = 0;

    if (response == NULL)
        return NULL;

    void *content = response->content;
    if ((content != NULL) && (content_length != NULL))
        *content_length = response->content_length;

    response->content = NULL;
    response->content_length = 0;

    return content;
}

/* Waits until fd is ready for events or until the deadline (0 means no
 * limit). After the deadline it fails with ETIMEDOUT even if fd is ready. */
static int http_wait(int fd, short events, cdtime_t deadline)
{
    while (true) {
        struct pollfd pfd = {.fd = fd, .events = events};
        int wait = -1;

        if (deadline != 0) {
            cdtime_t now = http_clock();
            if (now >= deadline) {
                errno = ETIMEDOUT;
                return -1;
            }
            /* At least 1ms, to not spin when less than that remains. */
            uint64_t remaining = CDTIME_T_TO_MS(deadline - now);
            if (remaining < 1)
                remaining = 1;
            if (remaining > INT_MAX)
                remaining = INT_MAX;
            wait = (int)remaining;
        }

        int status = poll(&pfd, 1, wait);
        if (status > 0)
            return 0;
        if ((status < 0) && (errno != EINTR))
            return -1;
        /* Interrupted or timed out: check the deadline again. */
    }
}

/* Writes the head of a message followed by its body (if body_len > 0). They
 * are sent together: with two writes the second one can be delayed by the
 * Nagle algorithm until the peer acknowledges the first one. The deadline is
 * honoured with blocking and non-blocking sockets, because the data is always
 * sent without blocking. */
static int http_write(int fd, const void *head, size_t head_len,
                              const void *body, size_t body_len, cdtime_t deadline)
{
    size_t count = head_len + body_len;
    size_t written = 0;
    bool is_socket = true;

    while (written < count) {
        struct iovec iov[2];
        int iovcnt = 0;

        /* iov_base is not const, but the data is never modified. */
        if (written < head_len) {
            iov[iovcnt].iov_base = (void *)((uintptr_t)head + written);
            iov[iovcnt].iov_len = head_len - written;
            iovcnt++;
        }
        size_t body_written = written > head_len ? written - head_len : 0;
        if (body_written < body_len) {
            iov[iovcnt].iov_base = (void *)((uintptr_t)body + body_written);
            iov[iovcnt].iov_len = body_len - body_written;
            iovcnt++;
        }

        ssize_t wsize = 0;
        if (is_socket) {
            /* MSG_NOSIGNAL: avoid SIGPIPE if the peer has closed the connection. */
            struct msghdr msg = {.msg_iov = iov, .msg_iovlen = iovcnt};
            wsize = sendmsg(fd, &msg, MSG_NOSIGNAL | MSG_DONTWAIT);
            if ((wsize < 0) && (errno == ENOTSOCK)) {
                is_socket = false;
                continue;
            }
        } else {
            if (http_wait(fd, POLLOUT, deadline) != 0)
                return -1;
            wsize = writev(fd, iov, iovcnt);
        }

        if (wsize < 0) {
            if (errno == EINTR)
                continue;
            if (http_errno_would_block(errno)) {
                if (http_wait(fd, POLLOUT, deadline) != 0)
                    return -1;
                continue;
            }
            return -1;
        }
        written += (size_t)wsize;
    }

    return 0;
}

/* Returns the number of bytes read, 0 on end of file or -1 on error. Like in
 * http_write(), the data of a socket is read without blocking, so the
 * deadline does not depend on the socket being non-blocking: a blocking read
 * after a spurious wake up of poll() would not return until data arrives. */
static ssize_t http_read(int fd, void *buf, size_t count, cdtime_t deadline)
{
    bool is_socket = true;

    while (true) {
        if (http_wait(fd, POLLIN, deadline) != 0)
            return -1;

        ssize_t rsize = 0;
        if (is_socket) {
            rsize = recv(fd, buf, count, MSG_DONTWAIT);
            if ((rsize < 0) && (errno == ENOTSOCK)) {
                is_socket = false;
                rsize = read(fd, buf, count);
            }
        } else {
            rsize = read(fd, buf, count);
        }

        if ((rsize < 0) && ((errno == EINTR) || http_errno_would_block(errno)))
            continue;
        return rsize;
    }
}

static bool http_method_has_content(http_method_t method)
{
    switch (method) {
    case HTTP_METHOD_POST:
    case HTTP_METHOD_PUT:
    case HTTP_METHOD_PATCH:
        return true;
    default:
        return false;
    }
}

static bool http_method_is_idempotent(http_method_t method)
{
    switch (method) {
    case HTTP_METHOD_GET:
    case HTTP_METHOD_HEAD:
    case HTTP_METHOD_PUT:
    case HTTP_METHOD_DELETE:
    case HTTP_METHOD_OPTIONS:
    case HTTP_METHOD_TRACE:
        return true;
    default:
        return false;
    }
}

/* Returns true if the request can be sent. has_host is set to true if it
 * has a Host header and close_after if it asks to close the connection. */
static bool http_request_is_valid(const http_request_t *request, bool *has_host,
                                  bool *close_after)
{
    if (http_method_str(request->method) == NULL)
        return false;

    /* A successful response to CONNECT has no content and it turns the
     * connection into a tunnel (RFC 9110 section 9.3.6), which is not
     * supported. */
    if (request->method == HTTP_METHOD_CONNECT)
        return false;

    if (http_version_str(request->version) == NULL)
        return false;

    /* The request target cannot have spaces or control characters. */
    if ((request->target == NULL) || (request->target[0] == '\0'))
        return false;
    for (const unsigned char *c = (const unsigned char *)request->target; *c != '\0'; c++) {
        if ((*c <= ' ') || (*c == 0x7f))
            return false;
    }

    if ((request->headers.num > 0) && (request->headers.ptr == NULL))
        return false;

    size_t num_host = 0;
    for (size_t i = 0; i < request->headers.num; i++) {
        const http_header_t *header = &request->headers.ptr[i];
        if ((header->name == NULL) || (header->value == NULL) ||
            !http_header_is_valid(header->name, header->value))
            return false;
        if (strcasecmp(header->name, "Host") == 0) {
            num_host++;
        } else if ((strcasecmp(header->name, "Connection") == 0) &&
                   http_header_has_token(header->value, strlen(header->value), "close")) {
            *close_after = true;
        }
    }

    /* No request can have more than one Host header (RFC 9112 section 3.2):
     * a server answers 400. */
    if (num_host > 1)
        return false;
    *has_host = num_host > 0;

    /* The Content-Length header would announce a content that is not sent. */
    if ((request->content == NULL) && (request->content_length > 0))
        return false;

    /* The content of the callback is the only one, and it is sent in chunks,
     * which do not exist in HTTP/1.0. */
    if ((request->content_cb != NULL) &&
        ((request->content != NULL) || (request->version != HTTP_VERSION_1_1)))
        return false;

    return true;
}

/* Sends the head of a request followed by the content generated by its
 * callback, in chunks. Returns 0 on success or -1 on error (errno is set):
 * ECANCELED if it is the callback that failed. */
static int http_send_stream(int fd, const void *head, size_t head_len,
                            const http_request_t *request, cdtime_t deadline)
{
    /* A chunk is its size in hexadecimal, CRLF, the data and CRLF. */
    size_t prefix = HTTP_CHUNK_HEAD_SIZE;
    char *chunk = malloc(prefix + HTTP_STREAM_CHUNK_SIZE + 2);
    if (chunk == NULL) {
        errno = ENOMEM;
        return -1;
    }

    int status = 0;
    while (true) {
        char *data = chunk + prefix;
        ssize_t size = request->content_cb(data, HTTP_STREAM_CHUNK_SIZE, request->content_data);
        if ((size < 0) || (size > HTTP_STREAM_CHUNK_SIZE)) {
            errno = ECANCELED;
            status = -1;
            break;
        }

        /* The head is sent with the first chunk, see http_write(). */
        if (size == 0) {
            /* The last chunk, without trailers. */
            status = http_write(fd, head, head_len, "0\r\n\r\n", 5, deadline);
            break;
        }

        http_chunk_head(chunk, (size_t)size);
        data[size] = '\r';
        data[size + 1] = '\n';

        status = http_write(fd, head, head_len, chunk, prefix + (size_t)size + 2, deadline);
        if (status != 0)
            break;
        head_len = 0;
    }

    int err = errno;
    free(chunk);
    errno = err;

    return status;
}

/* Sends a request that is valid, see http_request_is_valid(). host is the
 * value of the Host header if the request has none (has_host). Returns 0 on
 * success or -1 on error (errno is set). */
static int http_send_request(int fd, const http_request_t *request, const char *host,
                             bool has_host, cdtime_t deadline)
{
    const char *smethod = http_method_str(request->method);
    const char *sversion = http_version_str(request->version);

    int status = 0;
    buf_t buf = BUF_CREATE;

    status |= buf_put(&buf, smethod, strlen(smethod));
    status |= buf_putchar(&buf, ' ');
    status |= buf_put(&buf, request->target, strlen(request->target));
    status |= buf_putchar(&buf, ' ');
    status |= buf_put(&buf, sversion, strlen(sversion));
    status |= buf_put(&buf, "\r\n", 2);

    /* A 1.1 request must have a Host header, and it is the first one by
     * convention (RFC 9110 section 7.2). */
    if (!has_host) {
        status |= buf_put(&buf, "Host: ", strlen("Host: "));
        status |= buf_put(&buf, host, strlen(host));
        status |= buf_put(&buf, "\r\n", 2);
    }

    for (size_t i = 0; i < request->headers.num; i++) {
        const http_header_t *header = &request->headers.ptr[i];
        /* The framing of the message is handled here. */
        if ((strcasecmp(header->name, "Content-Length") == 0) ||
            (strcasecmp(header->name, "Transfer-Encoding") == 0))
            continue;
        status |= buf_put(&buf, header->name, strlen(header->name));
        status |= buf_put(&buf, ": ", 2);
        status |= buf_put(&buf, header->value, strlen(header->value));
        status |= buf_put(&buf, "\r\n", 2);
    }

    bool has_content = request->content_length > 0;

    if (request->content_cb != NULL) {
        status |= buf_putstr(&buf, "Transfer-Encoding: chunked\r\n");
    } else if (has_content || http_method_has_content(request->method)) {
        status |= buf_put(&buf, "Content-Length: ", strlen("Content-Length: "));
        status |= buf_putitoa(&buf, has_content ? (int64_t)request->content_length : 0);
        status |= buf_put(&buf, "\r\n", 2);
    }

    status |= buf_put(&buf, "\r\n", 2);
    if (status != 0) {
        buf_destroy(&buf);
        errno = ENOMEM;
        return -1;
    }

    if (request->content_cb != NULL) {
        status = http_send_stream(fd, buf.ptr, buf_len(&buf), request, deadline);
    } else {
        status = http_write(fd, buf.ptr, buf_len(&buf), request->content,
                                has_content ? request->content_length : 0, deadline);
    }
    int err = errno;
    buf_destroy(&buf);
    errno = err;

    return status != 0 ? -1 : 0;
}

/* Returns true if chunked is the final transfer coding of the list. */
static bool http_is_chunked(const char *value, size_t value_len)
{
    /* the last element of the list */
    const char *start = value;
    for (size_t i = 0; i < value_len; i++) {
        if (value[i] == ',')
            start = value + i + 1;
    }
    const char *end = value + value_len;

    while ((start < end) && http_is_ows(*start))
        start++;
    while ((end > start) && http_is_ows(*(end - 1)))
        end--;

    size_t len = strlen("chunked");
    if ((size_t)(end - start) != len)
        return false;
    return strncasecmp(start, "chunked", len) == 0;
}

/* Reads at the end of buf. max_len is the maximum length of the data that
 * the caller accepts in buf (the caller checks it): the buffer does not grow
 * much beyond it. Returns the number of bytes read, 0 on end of file or -1
 * on error (errno is set). */
static ssize_t http_read_buf(int fd, buf_t *buf, size_t max_len, cdtime_t deadline)
{
    /* Keep a spare byte for the final '\0' of the content. */
    size_t size = HTTP_BUFFER_SIZE + 1;
    size_t max_avail = max_len > buf_len(buf) ? max_len - buf_len(buf) + size : size;
    if (http_buf_reserve(buf, size, max_avail) != 0) {
        errno = ENOMEM;
        return -1;
    }

    ssize_t rsize = http_read(fd, buf->ptr + buf->pos, HTTP_BUFFER_SIZE, deadline);
    if (rsize > 0)
        buf->pos += rsize;

    return rsize;
}

/* Reads the status line and the headers of the final response into buf.
 * Returns their size or -1 on error (errno is set). */
static int http_read_response_head(int fd, buf_t *buf, http_parse_response_t *parse_response,
                                   size_t max_headers, cdtime_t deadline, bool *received)
{
    size_t last_len = 0;
    int interim = 0;
    bool need_read = true;

    while (true) {
        if (need_read) {
            if (buf_len(buf) >= HTTP_HEAD_MAX_SIZE) {
                errno = EMSGSIZE;
                return -1;
            }
            ssize_t rsize = http_read_buf(fd, buf, HTTP_HEAD_MAX_SIZE, deadline);
            if (rsize < 0)
                return -1;
            if (rsize == 0) {
                /* The connection was closed before the end of the headers. */
                errno = ECONNRESET;
                return -1;
            }
            *received = true;
        }

        /* num_headers is an in/out parameter: restore the capacity before each call */
        parse_response->num_headers = max_headers;
        int status = http_parse_response(parse_response, (char *)buf->ptr, buf_len(buf), last_len);
        if (status == -2) {
            /* the response is incomplete */
            last_len = buf_len(buf);
            need_read = true;
            continue;
        }

        /* too many headers: like the headers that are too long */
        if (status == -3) {
            errno = EMSGSIZE;
            return -1;
        }

        /* invalid response */
        if (status <= 0) {
            errno = EBADMSG;
            return -1;
        }

        /* The status codes have five classes (RFC 9110 section 15). */
        if ((parse_response->status < 100) || (parse_response->status > 599)) {
            errno = EBADMSG;
            return -1;
        }

        if ((parse_response->status >= 100) && (parse_response->status < 200) &&
            (parse_response->status != 101)) {
            /* Interim response (e.g. 100 Continue): discard it, the final
             * response follows (RFC 9110 section 15.2). */
            if (++interim > HTTP_INTERIM_MAX) {
                errno = EBADMSG;
                return -1;
            }
            memmove(buf->ptr, buf->ptr + status, buf_len(buf) - (size_t)status);
            buf->pos -= (size_t)status;
            last_len = 0;
            need_read = buf_len(buf) == 0;
            continue;
        }

        return status;
    }
}

/* Gives to the callback of the sink the first len bytes of buf, which is left
 * empty. Returns 0 on success or -1 if the callback fails (errno is
 * ECANCELED). */
static int http_sink_write(const http_sink_t *sink, const http_response_t *response, buf_t *buf,
                           size_t len)
{
    if ((len > 0) && (sink->cb(response, buf->ptr, len, sink->data) != 0)) {
        errno = ECANCELED;
        return -1;
    }

    buf->pos = 0;

    return 0;
}

/* Reads a response. head is true if it is the response to a HEAD request and
 * max_content is the maximum size of its content. If sink is not NULL the
 * content is given to its callback as it is received, without a maximum
 * size, and the response has none. reusable is set to true if the connection
 * can be used for another request after the response, and received if any
 * byte of the response was received. Returns 0 on success or -1 on error
 * (errno is set). */
static int http_read_response(int fd, http_response_t *response, cdtime_t deadline, bool head,
                              size_t max_content, const http_sink_t *sink, bool *reusable,
                              bool *received)
{
    /* With a sink the buffer only has the piece of content being received. */
    size_t max_buf = sink != NULL ? 0 : max_content;

    http_parse_header_t parse_headers[HTTP_HEADERS_MAX] = {0};
    http_parse_response_t parse_response = {.headers = parse_headers};
    buf_t buf = BUF_CREATE;

    int head_len = http_read_response_head(fd, &buf, &parse_response,
                                           STATIC_ARRAY_SIZE(parse_headers), deadline, received);
    if (head_len < 0) {
        int head_err = errno;
        buf_destroy(&buf);
        errno = head_err;
        return -1;
    }

    response->version = parse_response.http_version;
    response->status_code = parse_response.status;

    /* Persistent connections are the default in HTTP/1.1 and an extension in
     * HTTP/1.0 (RFC 9112 section 9.3). The protocol of the connection is
     * another one after a 101 response. */
    bool keepalive = parse_response.http_version == HTTP_VERSION_1_1;
    if (parse_response.status == 101)
        keepalive = false;
    /* Data received after the response: it is not part of it and the
     * connection cannot be trusted for another response. */
    bool trailing = false;

    /* errno of the error label. */
    int err = EBADMSG;

    bool chunked = false;
    bool has_transfer_encoding = false;
    bool has_content_length = false;
    size_t content_length = 0;

    /* Value of a header with obsolete line folding. */
    buf_t folded = BUF_CREATE;

    for (size_t i = 0; i < parse_response.num_headers ; ++i) {
        const http_parse_header_t *header = &parse_response.headers[i];

        /* The continuation lines are handled with their header: the parser
         * does not return one as the first header. */
        if (header->name == NULL)
            continue;

        const char *hvalue = header->value;
        size_t hvalue_len = header->value_len;

        /* Obsolete line folding: the lines are joined with a space before
         * interpreting the value (RFC 9112 section 5.2). */
        if ((i + 1 < parse_response.num_headers) && (parse_response.headers[i + 1].name == NULL)) {
            buf_reset(&folded);
            int status = buf_put(&folded, hvalue, hvalue_len);
            for (; (i + 1 < parse_response.num_headers) &&
                   (parse_response.headers[i + 1].name == NULL); i++) {
                const http_parse_header_t *cont = &parse_response.headers[i + 1];
                const char *cvalue = cont->value;
                size_t cvalue_len = cont->value_len;
                while ((cvalue_len > 0) && http_is_ows(*cvalue)) {
                    cvalue++;
                    cvalue_len--;
                }
                if (cvalue_len == 0)
                    continue;
                if (buf_len(&folded) > 0)
                    status |= buf_putchar(&folded, ' ');
                status |= buf_put(&folded, cvalue, cvalue_len);
            }
            if (status != 0) {
                buf_destroy(&folded);
                err = ENOMEM;
                goto error;
            }
            hvalue = (const char *)folded.ptr;
            hvalue_len = buf_len(&folded);
        }

        int status = http_header_append(&response->headers, header->name, header->name_len,
                                                            hvalue, hvalue_len);
        if (status != 0) {
            buf_destroy(&folded);
            err = ENOMEM;
            goto error;
        }

        if (http_header_name_is(header->name, header->name_len, "Transfer-Encoding")) {
            has_transfer_encoding = true;
            chunked = http_is_chunked(hvalue, hvalue_len);
        } else if (http_header_name_is(header->name, header->name_len, "Content-Length")) {
            size_t value = 0;
            if ((http_parse_content_length(hvalue, hvalue_len, &value) != 0) ||
                (has_content_length && (value != content_length))) {
                buf_destroy(&folded);
                goto error;
            }
            has_content_length = true;
            content_length = value;
        } else if (http_header_name_is(header->name, header->name_len, "Connection")) {
            /* The value is not a string: use the one stored in the set, which
             * has all the Connection headers of the response. */
            const char *connection = http_header_get(&response->headers, "Connection");
            if (connection == NULL) {
                /* not possible */
            } else if (http_header_has_token(connection, strlen(connection), "close")) {
                keepalive = false;
            } else if ((parse_response.http_version == HTTP_VERSION_1_0) &&
                       http_header_has_token(connection, strlen(connection), "keep-alive")) {
                keepalive = true;
            }
        }
    }

    buf_destroy(&folded);

    /* A response with both headers may be an attempt of response splitting
     * (RFC 9112 section 6.3): what follows it in the connection cannot be
     * trusted. */
    if (has_transfer_encoding && has_content_length)
        keepalive = false;

    /* Content-Length is ignored if there is a Transfer-Encoding and in the
     * responses without content. */
    bool no_content = head || (parse_response.status == 101) || (parse_response.status == 204) ||
                              (parse_response.status == 304);
    if (has_content_length && !has_transfer_encoding && !no_content && (sink == NULL) &&
        (content_length > max_content)) {
        err = EMSGSIZE;
        goto error;
    }

    /* Keep only the part of the content read with the headers: the parsed
     * pointers are not valid after this point. */
    size_t body_len = buf_len(&buf) - (size_t)head_len;
    memmove(buf.ptr, buf.ptr + head_len, body_len);
    buf.pos = body_len;

    /* How the content is delimited: RFC 9112 section 6.3. A read that returns
     * 0 is the end of the connection, which is only the end of the content
     * in the last case. */
    if (no_content) {
        trailing = body_len > 0;
        body_len = 0;
    } else if (chunked) {
        http_chunked_decoder_t decoder = {.consume_trailer = 1};
        size_t size = body_len;
        body_len = 0;
        while (true) {
            ssize_t rest = http_decode_chunked(&decoder, (char *)buf.ptr + body_len, &size);
            body_len += size;
            buf.pos = body_len;
            if (rest == -1)
                goto error;
            if (sink != NULL) {
                /* What follows the last chunk is not needed. */
                if (http_sink_write(sink, response, &buf, body_len) != 0) {
                    err = errno;
                    goto error;
                }
                body_len = 0;
            } else if (body_len > max_content) {
                err = EMSGSIZE;
                goto error;
            }
            if (rest >= 0) {
                trailing = rest > 0;
                break;
            }
            ssize_t rsize = http_read_buf(fd, &buf, max_buf, deadline);
            if (rsize <= 0) {
                err = rsize < 0 ? errno : ECONNRESET;
                goto error;
            }
            size = (size_t)rsize;
        }
    } else if (has_content_length && !has_transfer_encoding) {
        /* What follows the content is not part of the response: it is
         * ignored, like the data that follows the last chunk. */
        if (body_len > content_length) {
            trailing = true;
            body_len = content_length;
        }
        buf.pos = body_len;
        /* Size of the content received: with a sink it is not in the buffer. */
        size_t content_len = body_len;
        if (sink != NULL) {
            if (http_sink_write(sink, response, &buf, body_len) != 0) {
                err = errno;
                goto error;
            }
            body_len = 0;
        }
        /* The memory is allocated as the content is received, not from the
         * Content-Length: it is only what the server says it is going to
         * send. */
        while (content_len < content_length) {
            size_t remaining = content_length - content_len;
            size_t size = remaining < HTTP_BODY_READ_SIZE ? remaining : HTTP_BODY_READ_SIZE;
            /* Keep a spare byte for the final '\0' of the content. The
             * buffer never grows beyond the size of the content. */
            if (http_buf_reserve(&buf, size + 1, sink != NULL ? size + 1 : remaining + 1) != 0) {
                err = ENOMEM;
                goto error;
            }
            ssize_t rsize = http_read(fd, buf.ptr + body_len, size, deadline);
            if (rsize <= 0) {
                err = rsize < 0 ? errno : ECONNRESET;
                goto error;
            }
            content_len += (size_t)rsize;
            body_len += (size_t)rsize;
            buf.pos = body_len;
            if (sink != NULL) {
                if (http_sink_write(sink, response, &buf, body_len) != 0) {
                    err = errno;
                    goto error;
                }
                body_len = 0;
            }
        }
    } else {
        /* The content ends when the server closes the connection. The part
         * read with the headers can already be over the limit. */
        keepalive = false;
        while (true) {
            if (sink != NULL) {
                if (http_sink_write(sink, response, &buf, body_len) != 0) {
                    err = errno;
                    goto error;
                }
                body_len = 0;
            } else if (body_len > max_content) {
                err = EMSGSIZE;
                goto error;
            }
            ssize_t rsize = http_read_buf(fd, &buf, max_buf, deadline);
            if (rsize < 0) {
                err = errno;
                goto error;
            }
            if (rsize == 0)
                break;
            body_len = buf_len(&buf);
        }
    }

    *reusable = keepalive && !trailing;

    if (body_len == 0) {
        buf_destroy(&buf);
        response->content = NULL;
        response->content_length = 0;
        return 0;
    }

    /* The buffer always has room for the final '\0'. */
    buf.ptr[body_len] = '\0';
    response->content = buf.ptr;
    response->content_length = body_len;

    return 0;

error:
    buf_destroy(&buf);
    http_response_reset(response);
    errno = err;
    return -1;
}

/* Allocates a client without a connection. host is the default value of the
 * Host header. */
static http_client_t *http_client_alloc(const http_client_config_t *config, const char *host)
{
    http_client_t *client = calloc(1, sizeof(*client));
    if (client == NULL)
        return NULL;

    client->fd = -1;

    if ((config != NULL) && (config->host != NULL))
        host = config->host;
    client->host = strdup(host);
    if (client->host == NULL) {
        free(client);
        return NULL;
    }

    client->timeout = config != NULL ? config->timeout : 0;
    client->connect_timeout = config != NULL ? config->connect_timeout : 0;

    /* Limit of the content: it is kept below SIZE_MAX, so the sizes computed
     * from it cannot overflow. */
    client->max_content = config != NULL ? config->max_content_length : 0;
    if (client->max_content == 0)
        client->max_content = HTTP_CONTENT_MAX_SIZE;
    if (client->max_content > SIZE_MAX / 2)
        client->max_content = SIZE_MAX / 2;

    return client;
}

http_client_t *http_client_init(int fd, const http_client_config_t *config)
{
    http_client_t *client = http_client_alloc(config, "localhost");
    if (client == NULL)
        return NULL;

    client->fd = fd;
    client->open = true;

    /* Where there is no MSG_NOSIGNAL, a write to a connection closed by the
     * server would kill the process with SIGPIPE. */
    http_fd_nosigpipe(fd);

    return client;
}

http_client_t *http_client_init_unix(const char *path, const http_client_config_t *config)
{
    if ((path == NULL) || (strlen(path) >= sizeof(((struct sockaddr_un *)0)->sun_path)))
        return NULL;

    http_client_t *client = http_client_alloc(config, "localhost");
    if (client == NULL)
        return NULL;

    client->connect = HTTP_CONNECT_UNIX;
    client->path = strdup(path);
    if (client->path == NULL) {
        http_client_free(client);
        return NULL;
    }

    return client;
}

/* Returns the port of a service, which is a number or a name (e.g. "http"),
 * or -1 if it is not valid. A name is looked up in the database of services
 * of the system, without using the network. */
static int http_service_port(const char *service)
{
    int port = 0;
    const char *c = service;
    for (; (*c >= '0') && (*c <= '9'); c++) {
        port = port * 10 + (*c - '0');
        if (port > 65535)
            return -1;
    }
    if (*c == '\0')
        return port > 0 ? port : -1;

    struct addrinfo hints = {
        .ai_family = AF_UNSPEC,
        .ai_socktype = SOCK_STREAM,
        .ai_flags = AI_PASSIVE,
    };
    struct addrinfo *addresses = NULL;
    if (getaddrinfo(NULL, service, &hints, &addresses) != 0)
        return -1;

    port = -1;
    for (struct addrinfo *ai = addresses; (ai != NULL) && (port < 0); ai = ai->ai_next) {
        if (ai->ai_family == AF_INET) {
            port = ntohs(((struct sockaddr_in *)(void *)ai->ai_addr)->sin_port);
        } else if (ai->ai_family == AF_INET6) {
            port = ntohs(((struct sockaddr_in6 *)(void *)ai->ai_addr)->sin6_port);
        }
    }
    freeaddrinfo(addresses);

    return port > 0 ? port : -1;
}

http_client_t *http_client_init_tcp(const char *node, const char *service,
                                    const http_client_config_t *config)
{
    if ((node == NULL) || (node[0] == '\0'))
        return NULL;

    if ((service == NULL) || (service[0] == '\0'))
        service = "80";

    /* The Host header has the port, which is always a number, if it is not
     * the default one of the protocol (RFC 9110 section 7.2), and an IPv6
     * address is written in brackets. */
    int port = http_service_port(service);
    if (port < 0)
        return NULL;
    bool has_port = port != 80;
    bool brackets = (strchr(node, ':') != NULL) && (node[0] != '[');
    buf_t host = BUF_CREATE;
    int status = 0;
    if (brackets)
        status |= buf_putchar(&host, '[');
    status |= buf_put(&host, node, strlen(node));
    if (brackets)
        status |= buf_putchar(&host, ']');
    if (has_port) {
        status |= buf_putchar(&host, ':');
        status |= buf_putitoa(&host, port);
    }
    status |= buf_putchar(&host, '\0');
    /* A name that cannot be a header is not sent: the requests need their
     * own Host header. */
    if ((status != 0) || !http_header_is_valid(NULL, (char *)host.ptr)) {
        buf_destroy(&host);
        return NULL;
    }

    http_client_t *client = http_client_alloc(config, (char *)host.ptr);
    buf_destroy(&host);
    if (client == NULL)
        return NULL;

    client->connect = HTTP_CONNECT_TCP;
    client->node = strdup(node);
    client->service = strdup(service);
    if ((client->node == NULL) || (client->service == NULL)) {
        http_client_free(client);
        return NULL;
    }

    return client;
}

/* Closes the connection of a client that opens its connections. */
static void http_client_close(http_client_t *client)
{
    if ((client->connect != HTTP_CONNECT_NONE) && (client->fd >= 0)) {
        close(client->fd);
        client->fd = -1;
    }
    client->open = false;
}

void http_client_free(http_client_t *client)
{
    if (client == NULL)
        return;

    http_client_close(client);
    free(client->path);
    free(client->node);
    free(client->service);
    free(client->host);
    free(client);
}

bool http_client_is_open(const http_client_t *client)
{
    return (client != NULL) && client->open;
}

int http_client_errno(const http_client_t *client)
{
    return client != NULL ? client->err : 0;
}

/* The error of a failed operation of the socket, from its errno. */
static http_error_t http_error_from_errno(int err)
{
    switch (err) {
    case ETIMEDOUT:
        return HTTP_ERROR_TIMEOUT;
    case EBADMSG:
        return HTTP_ERROR_INVALID_RESPONSE;
    case EMSGSIZE:
        return HTTP_ERROR_TOO_LARGE;
    case ECONNRESET:
    case EPIPE:
        return HTTP_ERROR_CLOSED;
    case ENOMEM:
        return HTTP_ERROR_NO_MEMORY;
    case ECANCELED:
        return HTTP_ERROR_ABORTED;
    default:
        return HTTP_ERROR_SOCKET;
    }
}

/* The error of the client for an errno, which is kept for
 * http_client_errno() and left in errno. */
static http_error_t http_client_error(http_client_t *client, int err)
{
    http_error_t error = http_error_from_errno(err);
    if (error == HTTP_ERROR_SOCKET)
        client->err = err;
    errno = err;
    return error;
}

/* Connects a non-blocking socket before the deadline (0 means no limit).
 * Returns 0 on success or -1 on error (errno is set). */
static int http_connect(int fd, const struct sockaddr *address, socklen_t address_len,
                        cdtime_t deadline)
{
    while (true) {
        if (connect(fd, address, address_len) == 0)
            return 0;

        /* The connection goes on, also after a signal: its result is the
         * error of the socket when it is writable. */
        if ((errno == EINPROGRESS) || (errno == EINTR)) {
            if (http_wait(fd, POLLOUT, deadline) != 0)
                return -1;
            int err = 0;
            socklen_t len = sizeof(err);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0)
                return -1;
            if (err != 0) {
                errno = err;
                return -1;
            }
            return 0;
        }

        /* A unix socket whose backlog is full: there is nothing to wait
         * for, the connection must be tried again. */
        if ((address->sa_family != AF_UNIX) || !http_errno_would_block(errno))
            return -1;
        if ((deadline != 0) && (http_clock() >= deadline)) {
            errno = ETIMEDOUT;
            return -1;
        }
        (void)poll(NULL, 0, HTTP_CONNECT_RETRY_MS);
    }
}

/* Opens the connection of a client that has none, before the deadline of the
 * request (0 means no limit). */
static http_error_t http_client_connect(http_client_t *client, cdtime_t deadline)
{
    /* The limit for an address of the server. */
    cdtime_t timeout = client->connect_timeout;

    if (client->connect == HTTP_CONNECT_UNIX) {
        struct sockaddr_un sa = {.sun_family = AF_UNIX};
        /* The length of the path was checked when the client was created. */
        strncpy(sa.sun_path, client->path, sizeof(sa.sun_path) - 1);

        int fd = http_socket(AF_UNIX, SOCK_STREAM, 0, true);
        if (fd < 0)
            return http_client_error(client, errno);

        cdtime_t limit = timeout > 0 ? http_clock() + timeout : 0;
        if ((deadline != 0) && ((limit == 0) || (deadline < limit)))
            limit = deadline;
        if (http_connect(fd, (struct sockaddr *)&sa, sizeof(sa), limit) != 0) {
            int err = errno;
            close(fd);
            return http_client_error(client, err);
        }

        client->fd = fd;
        return HTTP_OK;
    }

    struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM};
#ifdef AI_ADDRCONFIG
    hints.ai_flags = AI_ADDRCONFIG;
#endif
    struct addrinfo *addresses = NULL;
    int gai = getaddrinfo(client->node, client->service, &hints, &addresses);
    if (gai != 0) {
        client->err = gai;
        return HTTP_ERROR_RESOLVE;
    }

    /* The error of the last address that was tried. */
    int err = EHOSTUNREACH;
    int fd = -1;
    for (struct addrinfo *ai = addresses; ai != NULL; ai = ai->ai_next) {
        /* An address has the time of the request that is left, at most. */
        cdtime_t now = http_clock();
        if ((deadline != 0) && (now >= deadline)) {
            err = ETIMEDOUT;
            break;
        }
        cdtime_t limit = timeout > 0 ? now + timeout : 0;
        if ((deadline != 0) && ((limit == 0) || (deadline < limit)))
            limit = deadline;

        fd = http_socket(ai->ai_family, SOCK_STREAM, ai->ai_protocol, true);
        if (fd < 0) {
            err = errno;
            continue;
        }
        if (http_connect(fd, ai->ai_addr, ai->ai_addrlen, limit) == 0) {
            http_fd_nodelay(fd);
            break;
        }
        err = errno;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(addresses);

    if (fd < 0)
        return http_client_error(client, err);

    client->fd = fd;
    return HTTP_OK;
}

/* Sends a request that is valid and reads its response in the connection of
 * the client, which is left open if it can be used for another request.
 * received is set to true if any byte of the response was received. */
static http_error_t http_client_exchange(http_client_t *client, const http_request_t *request,
                                         http_response_t *response, const http_sink_t *sink,
                                         bool has_host, bool close_after, cdtime_t deadline,
                                         bool *received)
{
    errno = 0;
    int status = http_send_request(client->fd, request, client->host, has_host, deadline);

    /* Whatever happens from here, the connection is only used again after a
     * complete response that allows it. */
    client->open = false;

    /* The server may have closed the connection after sending an early
     * response (e.g. 413) without reading the whole request: try to
     * read it. */
    bool sent = status == 0;
    if (!sent && (errno != EPIPE) && (errno != ECONNRESET))
        return http_client_error(client, errno);

    bool reusable = false;
    status = http_read_response(client->fd, response, deadline,
                                request->method == HTTP_METHOD_HEAD, client->max_content, sink,
                                &reusable, received);
    if (status != 0)
        return http_client_error(client, errno);

    client->open = sent && reusable && !close_after;

    return HTTP_OK;
}

/* sink is NULL to store the content in the response. */
static http_error_t http_client_request(http_client_t *client, const http_request_t *request,
                                        http_response_t *response, const http_sink_t *sink)
{
    if ((client == NULL) || (request == NULL) || (response == NULL))
        return HTTP_ERROR_INVALID_REQUEST;

    client->err = 0;

    /* A response that was used before: its headers would be mixed with the
     * new ones and its content would be lost. */
    http_response_reset(response);

    bool has_host = false;
    bool close_after = false;
    if (!http_request_is_valid(request, &has_host, &close_after))
        return HTTP_ERROR_INVALID_REQUEST;

    bool connects = client->connect != HTTP_CONNECT_NONE;
    if (!client->open && !connects)
        return HTTP_ERROR_NOT_CONNECTED;

    /* A single deadline for the request and the response: it is computed
     * once and it is not extended when data arrives. */
    cdtime_t deadline = client->timeout > 0 ? http_clock() + client->timeout : 0;

    for (int attempt = 0; ; attempt++) {
        /* A connection that was waiting since the previous request: the
         * server may have closed it. */
        bool reused = client->open;
        if (!client->open) {
            http_client_close(client);
            http_error_t error = http_client_connect(client, deadline);
            if (error != HTTP_OK)
                return error;
            http_fd_nosigpipe(client->fd);
        }

        bool received = false;
        http_error_t error = http_client_exchange(client, request, response, sink, has_host,
                                                  close_after, deadline, &received);
        /* The server waits for the client to close a connection that it
         * does not keep open. */
        if (connects && !client->open) {
            int err = errno;
            http_client_close(client);
            errno = err;
        }

        /* The request is sent again if it is known that the server did not
         * handle it, or if handling it twice is the same. */
        bool retry = (error == HTTP_ERROR_CLOSED) && connects && reused && (attempt == 0) &&
                     !received && (request->content_cb == NULL) &&
                     http_method_is_idempotent(request->method);
        if (!retry)
            return error;
    }
}

http_error_t http_client_fetch(http_client_t *client, const http_request_t *request,
                               http_response_t *response)
{
    return http_client_request(client, request, response, NULL);
}

http_error_t http_client_fetch_stream(http_client_t *client, const http_request_t *request,
                                      http_response_t *response, http_sink_cb_t sink_cb,
                                      void *user_data)
{
    if (sink_cb == NULL)
        return HTTP_ERROR_INVALID_REQUEST;

    http_sink_t sink = {.cb = sink_cb, .data = user_data};

    return http_client_request(client, request, response, &sink);
}
