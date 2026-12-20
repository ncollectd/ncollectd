// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* accept4() and pipe2() */
#endif

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/un.h>
#include <arpa/inet.h>

#include <sys/stat.h>
#include <grp.h>

#include "libutils/common.h"
#include "libhttp/parser.h"
#include "libhttp/httpd.h"
#include "libhttp/internal.h"
#include "libutils/buf.h"

/* Size of the reads while receiving the request head or a chunked body. */
#define BUFFER_SIZE      4096
/* Maximum size of the reads while receiving a body with Content-Length. */
#define BODY_READ_SIZE   65536
/* Maximum number of headers in a request. */
#define HEADER_SIZE      64
/* Maximum values of httpd_config_t: the size of the request line plus the
 * headers is handled as an int by the parser (and the buffer can have
 * BUFFER_SIZE bytes more), and the sizes computed from the size of the body
 * cannot overflow. */
#define LIMIT_MAX_REQUEST_SIZE ((size_t)INT_MAX - BUFFER_SIZE)
#define LIMIT_MAX_BODY_SIZE    (SIZE_MAX / 2)
/* Maximum timeout (one year): a deadline is the current time plus a timeout
 * (plus the time earned with min_rate, which has the same limit), and that
 * sum cannot overflow. */
#define LIMIT_MAX_TIMEOUT      TIME_T_TO_CDTIME_T(365 * 24 * 3600)

/* Default values of httpd_config_t. */
#define DEFAULT_MAX_REQUEST_SIZE 65536
#define DEFAULT_MAX_BODY_SIZE    (16 * 1024 * 1024)
#define DEFAULT_HEAD_TIMEOUT     TIME_T_TO_CDTIME_T(30)
#define DEFAULT_BODY_TIMEOUT     TIME_T_TO_CDTIME_T(60)
#define DEFAULT_RESPONSE_TIMEOUT TIME_T_TO_CDTIME_T(60)
#define DEFAULT_LINGER_TIMEOUT   TIME_T_TO_CDTIME_T(2)
#define DEFAULT_MIN_RATE         4096
#define DEFAULT_MAX_ACCEPT       64
#define DEFAULT_MAX_CLIENTS      256
#define DEFAULT_BACKLOG          128
/* The number of sockets given to poll() is handled as an int. */
#define LIMIT_MAX_CLIENTS        ((size_t)INT_MAX / 2)
#define DEFAULT_KEEPALIVE_TIMEOUT TIME_T_TO_CDTIME_T(5)
#define DEFAULT_KEEPALIVE_MAX_REQUESTS 1000

/* Maximum size of the pieces of content asked to the callback of
 * httpd_response_stream(). As a chunk its size is written with four
 * hexadecimal digits. */
#define STREAM_CHUNK_SIZE    16384
/* Maximum number of pieces of a stream sent to a client that accepts them
 * without blocking before handling the other clients. */
#define STREAM_BURST         16
/* Maximum number of requests received together (pipelining) answered to a
 * client before handling the other clients. */
#define PIPELINE_BURST       16
/* Attempts to find a port that is free in all the addresses, see
 * httpd_listen_tcp(). */
#define LISTEN_PORT_ATTEMPTS 8
/* A buffer larger than this is not kept for the next request of a persistent
 * connection. */
#define KEEP_BUFFER_SIZE     65536

/* Maximum size of the buffer used to look up a group. */
#define GROUP_BUFFER_MAX_SIZE (1024 * 1024)
/* Time without accepting connections after running out of resources. */
#define ACCEPT_PAUSE         TIME_T_TO_CDTIME_T(1)
typedef struct httpd_client_s httpd_client_t;

typedef enum {
    /* Reading the request line and the headers. */
    HTTPD_CLIENT_STATE_READ_REQUEST,
    /* Reading a body delimited by Content-Length. */
    HTTPD_CLIENT_STATE_READ_DATA,
    /* Reading a body with Transfer-Encoding: chunked. */
    HTTPD_CLIENT_STATE_READ_CHUNKED,
    /* The request is complete and the callback must be called. */
    HTTPD_CLIENT_STATE_DISPATCH,
    /* Sending the response: bout followed by the content taken. */
    HTTPD_CLIENT_STATE_WRITE_RESPONSE,
    /* The response was sent: the write side is shut down and the input is
     * discarded until the client closes (lingering close, RFC 9112 section
     * 9.6). Closing a socket with unread input (the rest of a request that
     * got an early response, a pipelined request, a CRLF after the body)
     * resets the connection, which can destroy the response. */
    HTTPD_CLIENT_STATE_LINGER,
    /* The connection must be closed. */
    HTTPD_CLIENT_STATE_CLOSE
} httpd_client_state_t;

struct httpd_client_s {
    httpd_client_state_t state;
    int fd;
    const httpd_config_t *config;
    http_parse_header_t headers[HEADER_SIZE];
    http_parse_request_t request;
    http_chunked_decoder_t decoder;
    size_t offset_data;    /* offset of the body in bin */
    /* The request target is split in place into the path and the query for the callbacks,
     * see httpd_client_target(): their offsets in bin. */
    bool target_split;
    size_t path_offset;
    size_t query_offset;
    bool has_query;
    size_t max_body_size;  /* limit of the body of this request, see httpd_head_cb_t */
    size_t content_length; /* expected size of the body (READ_DATA) */
    size_t body_len;       /* size of the (decoded) body received */
    size_t bin_last_len;
    size_t bout_written;   /* bytes of the response (bout plus taken) already sent */
    size_t interim_left;   /* bytes of the 100 (Continue) response not sent yet */
    bool head;             /* the request method is HEAD */
    bool line_checked;     /* the request line has been validated */
    /* The connection is kept open after the response, for another request. */
    bool keepalive;
    /* Waiting for the first byte of the next request of a persistent
     * connection, with the deadline of keepalive_timeout. */
    bool keepalive_wait;
    /* bin holds data of the next request that has not been parsed: it was
     * received with the previous request (pipelining). */
    bool pending;
    /* A request is in progress: from its first byte until it is reported by
     * httpd_client_complete(). */
    bool in_request;
    bool timed_out;        /* the connection is closed because of a timeout */
    /* Byte of the next request replaced by the '\0' that follows the content
     * given to the callback. */
    bool has_saved;
    char saved;
    size_t saved_offset;
    size_t requests;       /* requests completed in this connection */
    /* Data of the request for httpd_client_complete(). */
    char *target;          /* copy of the request target, if there is a complete_cb */
    int status_code;       /* status code of the response queued */
    size_t bytes_in;       /* bytes received since the start of the request */
    size_t bytes_out;      /* bytes of the response sent */
    cdtime_t request_start;
    int family;            /* address family of the listen socket */
    struct sockaddr_storage address; /* address of the client */
    socklen_t address_len;
    bool responded;        /* there is a response in bout */
    cdtime_t deadline;     /* limit for the current state */
    cdtime_t callback_time; /* time spent in the callback in this iteration */
    buf_t bin;
    buf_t bout;
    /* Content of a response given with httpd_response_take(): it is sent
     * after bout and it belongs to the client until it is freed. */
    void *taken;
    size_t taken_len;
    http_free_cb_t taken_free;
    /* Content of a response given with httpd_response_stream(): its pieces
     * are put in bout after the headers have been sent. */
    httpd_content_cb_t stream_cb;
    void *stream_data;
    http_free_cb_t stream_free;
    bool stream;           /* the response is a stream that has not ended */
    bool stream_chunked;   /* it is sent with the chunked transfer coding */
};

struct httpd_listen_s {
    size_t num;
    int *fds;
    int *families; /* address family of every socket */
};

struct httpd_s {
    /* Set by httpd_stop() and cleared by the httpd_loop() that it stops. */
    atomic_bool stop;

    httpd_config_t config;

    /* Self-pipe used by httpd_stop() to wake up poll(). */
    int wake_fds[2];

    cdtime_t accept_resume;

    /* Time spent in the callbacks of the clients that have been closed since
     * it was last added to the deadlines of the other clients. */
    cdtime_t callback_time;

    /* pfds layout: [0, listeners) are the listen sockets, pfds[listeners] is
     * the wake up pipe and [first_client, npfds) are the client slots. Free
     * slots have fd == -1 and are ignored by poll(). */
    size_t listeners;
    int *families; /* address family of every listen socket */
    size_t first_client;
    size_t npfds;
    struct pollfd *pfds;

    size_t nclients;
    size_t max_clients;
    httpd_client_t **clients;
};

/* Accepts a connection, the new socket is non-blocking and close-on-exec.
 * The address of the client is stored in address. */
static int httpd_accept_fd(int listen_fd, struct sockaddr_storage *address, socklen_t *address_len)
{
#ifdef HAVE_ACCEPT4
    *address_len = sizeof(*address);
    int fd = accept4(listen_fd, (struct sockaddr *)address, address_len,
                     SOCK_NONBLOCK | SOCK_CLOEXEC);
    if ((fd >= 0) || (errno != ENOSYS))
        return fd;
#endif
    *address_len = sizeof(*address);
    int afd = accept(listen_fd, (struct sockaddr *)address, address_len);
    if (afd < 0)
        return -1;

    if (http_fd_setup(afd) != 0) {
        int err = errno;
        close(afd);
        errno = err;
        return -1;
    }

    return afd;
}

/* Creates a non-blocking and close-on-exec pipe. */
static int httpd_pipe(int fds[2])
{
#ifdef HAVE_PIPE2
    if (pipe2(fds, O_NONBLOCK | O_CLOEXEC) == 0)
        return 0;
    if (errno != ENOSYS)
        return -1;
#endif
    if (pipe(fds) != 0)
        return -1;

    if ((http_fd_setup(fds[0]) != 0) || (http_fd_setup(fds[1]) != 0)) {
        int err = errno;
        close(fds[0]);
        close(fds[1]);
        errno = err;
        return -1;
    }

    return 0;
}

/* Writes the current date as an IMF-fixdate (RFC 9110 section 5.6.7), e.g.
 * "Sun, 06 Nov 1994 08:49:37 GMT". The names are not taken from the locale. */
static int httpd_put_date(buf_t *buf)
{
    static const char days[7][4] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char months[12][4] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                       "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    time_t now = time(NULL);
    struct tm tm = {0};
    if (gmtime_r(&now, &tm) == NULL)
        return -1;

    if ((tm.tm_wday < 0) || (tm.tm_wday > 6) || (tm.tm_mon < 0) || (tm.tm_mon > 11))
        return -1;

    char date[64];
    int len = snprintf(date, sizeof(date), "Date: %s, %02d %s %04d %02d:%02d:%02d GMT\r\n",
                       days[tm.tm_wday], tm.tm_mday, months[tm.tm_mon], tm.tm_year + 1900,
                       tm.tm_hour, tm.tm_min, tm.tm_sec);
    if ((len <= 0) || ((size_t)len >= sizeof(date)))
        return -1;

    return buf_put(buf, date, (size_t)len);
}

static bool header_value_is(const http_parse_header_t *header, const char *value)
{
    size_t len = strlen(value);
    if (header->value_len != len)
        return false;
    return strncasecmp(header->value, value, len) == 0;
}

/* Frees the memory of a buffer that has grown too much, keeping its data if
 * it is small. */
static void httpd_buf_trim(buf_t *buf)
{
    if ((buf->size <= KEEP_BUFFER_SIZE) || (buf->pos > BUFFER_SIZE))
        return;

    if (buf->pos == 0) {
        free(buf->ptr);
        *buf = BUF_CREATE;
        return;
    }

    uint8_t *ptr = realloc(buf->ptr, 2 * BUFFER_SIZE);
    if (ptr != NULL) {
        buf->ptr = ptr;
        buf->size = 2 * BUFFER_SIZE;
    }
}

httpd_listen_t *httpd_listen_init(void)
{
    return calloc(1, sizeof(httpd_listen_t));
}

void httpd_listen_free(httpd_listen_t *httpd_listen)
{
    if (httpd_listen == NULL)
        return;

    for (size_t i = 0; i < httpd_listen->num; i++)
        close(httpd_listen->fds[i]);

    free(httpd_listen->fds);
    free(httpd_listen->families);
    free(httpd_listen);
}

/* Frees the content of the response that belongs to the server. */
static void httpd_client_release(httpd_client_t *client)
{
    if ((client->taken != NULL) && (client->taken_free != NULL))
        client->taken_free(client->taken);
    client->taken = NULL;
    client->taken_len = 0;
    client->taken_free = NULL;

    if ((client->stream_cb != NULL) && (client->stream_free != NULL))
        client->stream_free(client->stream_data);
    client->stream_cb = NULL;
    client->stream_data = NULL;
    client->stream_free = NULL;
    client->stream = false;
    client->stream_chunked = false;
}

static void httpd_client_free(httpd_client_t *client)
{
    if (client == NULL)
        return;

    buf_destroy(&client->bin);
    buf_destroy(&client->bout);
    httpd_client_release(client);
    free(client->target);
    free(client);
}

static httpd_client_t *httpd_client_alloc(int fd, const httpd_config_t *config)
{
    httpd_client_t *client = calloc(1, sizeof(httpd_client_t));
    if (client == NULL)
        return NULL;

    client->fd = fd;
    client->config = config;
    client->state = HTTPD_CLIENT_STATE_READ_REQUEST;
    client->deadline = http_clock() + config->head_timeout;
    client->request.headers = client->headers;
    client->request.num_headers = STATIC_ARRAY_SIZE(client->headers);

    if (buf_resize(&client->bin, BUFFER_SIZE) != 0) {
        httpd_client_free(client);
        return NULL;
    }

    return client;
}

const struct sockaddr *httpd_request_address(const httpd_request_t *request,
                                             socklen_t *address_len)
{
    if ((request == NULL) || (request->client == NULL))
        return NULL;

    const httpd_client_t *client = request->client;

    if (address_len != NULL)
        *address_len = client->address_len;

    return (const struct sockaddr *)&client->address;
}

int httpd_request_credentials(const httpd_request_t *request, uid_t *uid, gid_t *gid)
{
    const httpd_client_t *client = request != NULL ? request->client : NULL;

    /* For other sockets the system can return credentials that mean
     * nothing instead of an error. */
    if ((client == NULL) || (client->family != AF_UNIX)) {
        errno = ENOTSUP;
        return -1;
    }

#if defined(__linux__) && defined(SO_PEERCRED)
    struct ucred cred = {0};
    socklen_t len = sizeof(cred);
    if (getsockopt(client->fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0)
        return -1;
    if (len != sizeof(cred)) {
        errno = ENOTSUP;
        return -1;
    }
    if (uid != NULL)
        *uid = cred.uid;
    if (gid != NULL)
        *gid = cred.gid;
    return 0;
#elif defined(HAVE_GETPEEREID)
    uid_t peer_uid = 0;
    gid_t peer_gid = 0;
    if (getpeereid(client->fd, &peer_uid, &peer_gid) != 0)
        return -1;
    if (uid != NULL)
        *uid = peer_uid;
    if (gid != NULL)
        *gid = peer_gid;
    return 0;
#else
    (void)uid;
    (void)gid;
    errno = ENOTSUP;
    return -1;
#endif
}

/* Extends the deadline of the body of the request or of the response for
 * the bytes transferred: see min_rate in httpd_config_t. timeout is the one
 * of the current step (body_timeout or response_timeout). The time earned is
 * not accumulated without limit: the deadline is never further than the
 * timeout plus the time of this transfer at min_rate, so a fast transfer
 * cannot be used later to keep the connection idle for a long time. The time
 * of this transfer is kept because the progress is seen in pieces (a read,
 * or what the socket buffer accepts in a write), and a client at min_rate
 * needs that time for a piece of this size. */
static void httpd_client_progress(httpd_client_t *client, size_t bytes, cdtime_t timeout)
{
    double seconds = (double)bytes / (double)client->config->min_rate;
    /* Checked before the conversion: a double that does not fit in a
     * cdtime_t cannot be converted. */
    cdtime_t earned = seconds < (double)CDTIME_T_TO_TIME_T(LIMIT_MAX_TIMEOUT)
                      ? DOUBLE_TO_CDTIME_T(seconds) : LIMIT_MAX_TIMEOUT;
    cdtime_t deadline = client->deadline + earned;
    cdtime_t limit = http_clock() + timeout + earned;
    client->deadline = deadline < limit ? deadline : limit;
}

/* Writes in bout the status line and the headers of the response. If the
 * response has content to send after them, has_content is set to true and
 * content_length holds its size. The response is not queued: see
 * httpd_response_queue(). Returns 0 on success or -1 on error. */
static int httpd_response_head(httpd_client_t *client, int status_code,
                               const http_header_view_t *headers, const void *content,
                               size_t *content_len, bool *has_content, bool stream)
{
    size_t content_length = *content_len;

    /* Only one response can be sent for a request. */
    if ((client == NULL) || client->responded)
        return -1;

    /* The version of a response is the highest one supported by the server,
     * not the version of the request (RFC 9110 section 2.5): the message is
     * valid for a HTTP/1.0 client, because it is delimited by Content-Length
     * and the connection is closed. */
    const char *sversion = http_version_str(HTTP_VERSION_1_1);

    /* Interim responses (1xx) cannot be the response of a request. */
    if (status_code < 200)
        return -1;

    const char *status_reason = http_status_reason(status_code);
    if (status_reason == NULL)
       return -1;

    /* The Content-Length header would announce a content that is not sent. */
    if ((content == NULL) && (content_length > 0))
        return -1;

    /* It is only set in the client at the end: if this function fails the
     * callback can send another response. */
    bool keepalive = client->keepalive;

    if (headers != NULL) {
        for (size_t i = 0; i < headers->num; i++) {
            const char *name = headers->ptr[i].name;
            const char *value = headers->ptr[i].value;
            if ((name == NULL) || (value == NULL) || !http_header_is_valid(name, value))
                return -1;
            if ((strcasecmp(name, "Connection") == 0) &&
                http_header_has_token(value, strlen(value), "close"))
                keepalive = false;
        }
    }

    /* A stream is sent in chunks, which do not exist in HTTP/1.0: there its
     * end is the end of the connection. */
    bool chunked = stream && (client->request.http_version == HTTP_VERSION_1_1);
    if (stream && !chunked)
        keepalive = false;

    /* These responses never have a body (RFC 9110 section 6.4.1). */
    bool no_body = (status_code == 204) || (status_code == 304);

    /* A 205 response cannot have content either, but unlike the previous
     * ones it is delimited as usual: it says that its length is zero (RFC
     * 9110 section 15.3.6). */
    if (status_code == 205)
        content_length = 0;

    buf_t *bout = &client->bout;
    buf_reset(bout);

    int status = 0;
    status |= buf_put(bout, sversion, strlen(sversion));
    status |= buf_putchar(bout, ' ');
    status |= buf_putitoa(bout, status_code);
    status |= buf_putchar(bout, ' ');
    status |= buf_put(bout, status_reason, strlen(status_reason));
    status |= buf_put(bout, "\r\n", 2);

    /* A failure to generate the date is not an error: the header is optional
     * for a server without a reliable clock (RFC 9110 section 6.6.1). */
    if ((headers == NULL) || (http_header_view_get(headers, "Date") == NULL))
        (void)httpd_put_date(bout);

    if (headers != NULL) {
        for (size_t i = 0; i < headers->num; i++) {
            const char *name = headers->ptr[i].name;
            /* The framing of the message is handled here. */
            if ((strcasecmp(name, "Content-Length") == 0) ||
                (strcasecmp(name, "Connection") == 0) ||
                (strcasecmp(name, "Transfer-Encoding") == 0))
                continue;
            status |= buf_put(bout, name, strlen(name));
            status |= buf_put(bout, ": ", 2);
            status |= buf_put(bout, headers->ptr[i].value, strlen(headers->ptr[i].value));
            status |= buf_put(bout, "\r\n", 2);
        }
    }

    /* A 205 response has no content, also when it is a stream. */
    bool has_stream = stream && (status_code != 205);

    if (no_body) {
        /* no framing headers */
    } else if (has_stream) {
        if (chunked)
            status |= buf_putstr(bout, "Transfer-Encoding: chunked\r\n");
    } else {
        status |= buf_put(bout, "Content-Length: ", strlen("Content-Length: "));
        status |= buf_putitoa(bout, (int64_t)content_length);
        status |= buf_put(bout, "\r\n", 2);
    }

    /* A persistent connection is the default in HTTP/1.1, and what a
     * HTTP/1.0 client has to be told. */
    if (!keepalive) {
        status |= buf_putstr(bout, "Connection: close\r\n");
    } else if (client->request.http_version != HTTP_VERSION_1_1) {
        status |= buf_putstr(bout, "Connection: keep-alive\r\n");
    }
    status |= buf_put(bout, "\r\n", 2);

    if (status != 0) {
        buf_reset(bout);
        return -1;
    }

    client->keepalive = keepalive;
    client->status_code = status_code;

    /* The response to a HEAD request has the headers of the GET response,
     * but not the content. */
    if (stream) {
        *has_content = !no_body && !client->head && has_stream;
    } else {
        *has_content = !no_body && !client->head && (content != NULL) && (content_length > 0);
    }
    *content_len = content_length;

    return 0;
}

/* Queues the response built in bout (and in taken). */
static void httpd_response_queue(httpd_client_t *client)
{
    client->responded = true;
    client->bout_written = 0;
    client->state = HTTPD_CLIENT_STATE_WRITE_RESPONSE;
    client->deadline = http_clock() + client->config->response_timeout;
}

/* The connection of a request given to a callback, NULL if there is none. */
static inline httpd_client_t *httpd_request_client(httpd_request_t *request)
{
    return request != NULL ? request->client : NULL;
}

static int httpd_client_response(httpd_client_t *client, int status_code,
                                 const http_header_view_t *headers,
                                 const void *content, size_t content_length)
{
    bool has_content = false;
    if (httpd_response_head(client, status_code, headers, content, &content_length,
                            &has_content, false) != 0)
        return -1;

    /* The content is copied after the headers. */
    if (has_content && (buf_put(&client->bout, content, content_length) != 0)) {
        buf_reset(&client->bout);
        return -1;
    }

    httpd_response_queue(client);

    return 0;
}

int httpd_response(httpd_request_t *request, int status_code, const http_header_view_t *headers,
                   const void *content, size_t content_length)
{
    return httpd_client_response(httpd_request_client(request), status_code, headers,
                                 content, content_length);
}

int httpd_response_take(httpd_request_t *request, int status_code,
                        const http_header_view_t *headers, void *content, size_t content_length,
                        http_free_cb_t free_cb)
{
    httpd_client_t *client = httpd_request_client(request);

    bool has_content = false;
    if (httpd_response_head(client, status_code, headers, content, &content_length,
                            &has_content, false) != 0)
        return -1;

    /* From here the content belongs to the server. If it is not sent (a
     * response without content or to a HEAD request) it is not needed. */
    if (has_content) {
        client->taken = content;
        client->taken_len = content_length;
        client->taken_free = free_cb;
    } else if ((content != NULL) && (free_cb != NULL)) {
        free_cb(content);
    }

    httpd_response_queue(client);

    return 0;
}

int httpd_response_text(httpd_request_t *request, int status_code, const char *content_type,
                        const char *text)
{
    size_t len = text != NULL ? strlen(text) : 0;
    if (len == 0)
        return httpd_response(request, status_code, NULL, NULL, 0);

    http_header_t headers[] = {
        { .name = "Content-Type", .value = content_type != NULL ? content_type : "text/plain" }
    };
    http_header_view_t view = HTTP_HEADER_VIEW(headers);

    return httpd_response(request, status_code, &view, text, len);
}

int httpd_response_stream(httpd_request_t *request, int status_code,
                          const http_header_view_t *headers, httpd_content_cb_t content_cb,
                          void *user_data, http_free_cb_t free_cb)
{
    httpd_client_t *client = httpd_request_client(request);

    if (content_cb == NULL)
        return -1;

    bool has_content = false;
    size_t content_length = 0;
    if (httpd_response_head(client, status_code, headers, NULL, &content_length,
                            &has_content, true) != 0)
        return -1;

    /* From here user_data belongs to the server. If there is no content to send
     * (a response without content or to a HEAD request) it is not needed. */
    if (has_content) {
        client->stream_cb = content_cb;
        client->stream_data = user_data;
        client->stream_free = free_cb;
        client->stream = true;
        client->stream_chunked = client->request.http_version == HTTP_VERSION_1_1;
    } else if (free_cb != NULL) {
        free_cb(user_data);
    }

    httpd_response_queue(client);

    return 0;
}

/* Responds with an error generated by the server. The connection is closed
 * after it: the rest of the request is not read, or it is not known where it
 * ends. */
static void httpd_client_error(httpd_client_t *client, int status_code)
{
    client->keepalive = false;
    if (httpd_client_response(client, status_code, NULL, NULL, 0) != 0)
        client->state = HTTPD_CLIENT_STATE_CLOSE;
}

/* Reports the end of the request in progress, if there is one. */
static void httpd_client_complete(httpd_client_t *client, httpd_result_t result)
{
    if (!client->in_request)
        return;
    client->in_request = false;

    if (client->config->complete_cb != NULL) {
        /* In a persistent connection the data received after the request
         * belongs to the next one. */
        size_t request_size = client->bytes_in;
        if (client->keepalive) {
            size_t end = client->offset_data + client->body_len;
            size_t len = buf_len(&client->bin);
            size_t next = len > end ? len - end : 0;
            request_size -= next < request_size ? next : request_size;
        }

        httpd_complete_t complete = {
            .address = (const struct sockaddr *)&client->address,
            .address_len = client->address_len,
            .method = client->target != NULL ? client->request.http_method
                                             : HTTP_METHOD_UNKNOWN,
            .target = client->target,
            .status_code = client->responded ? client->status_code : 0,
            .request_size = request_size,
            .response_size = client->bytes_out,
            .duration = http_clock() - client->request_start,
            .result = result,
        };

        cdtime_t start = http_clock();
        client->config->complete_cb(&complete, client->config->complete_data);
        client->callback_time += http_clock() - start;
    }

    free(client->target);
    client->target = NULL;
}

/* Prepares a persistent connection for its next request, after a response. */
static void httpd_client_next(httpd_client_t *client)
{
    buf_t *bin = &client->bin;

    /* What was received after the request is the start of the next one. */
    size_t end = client->offset_data + client->body_len;
    size_t len = buf_len(bin);
    size_t next = len > end ? len - end : 0;

    if (client->has_saved)
        bin->ptr[client->saved_offset] = (uint8_t)client->saved;
    client->has_saved = false;

    /* Some clients send a CRLF after the body, which is not part of it: it
     * is not the start of a request to wait for (RFC 9112 section 2.2). */
    while ((next > 0) && ((bin->ptr[end] == '\r') || (bin->ptr[end] == '\n'))) {
        end++;
        next--;
    }

    if (next > 0)
        memmove(bin->ptr, bin->ptr + end, next);
    bin->pos = next;

    /* The memory of a large request or response is not kept while waiting. */
    httpd_buf_trim(bin);
    httpd_buf_trim(&client->bout);

    client->request.num_headers = STATIC_ARRAY_SIZE(client->headers);
    client->decoder = (http_chunked_decoder_t){0};
    client->offset_data = 0;
    client->content_length = 0;
    client->body_len = 0;
    client->bin_last_len = 0;
    client->interim_left = 0;
    client->head = false;
    client->target_split = false;
    client->has_query = false;
    client->line_checked = false;
    client->keepalive = false;
    client->responded = false;
    client->status_code = 0;
    client->bytes_in = next;
    client->bytes_out = 0;
    client->requests++;

    client->state = HTTPD_CLIENT_STATE_READ_REQUEST;

    cdtime_t now = http_clock();
    if (next > 0) {
        client->pending = true;
        client->in_request = true;
        client->request_start = now;
        client->deadline = now + client->config->head_timeout;
    } else {
        client->keepalive_wait = true;
        client->deadline = now + client->config->keepalive_timeout;
    }
}

/* Puts in bout the next piece of the content of a stream. Returns 0 on
 * success or -1 on error. */
static int httpd_client_stream(httpd_client_t *client)
{
    buf_t *bout = &client->bout;

    buf_reset(bout);
    client->bout_written = 0;

    /* A chunk is its size in hexadecimal, CRLF, the data and CRLF: the size
     * is written with four digits when the size of the data is known. */
    size_t prefix = client->stream_chunked ? HTTP_CHUNK_HEAD_SIZE : 0;
    if (buf_avail(bout) < prefix + STREAM_CHUNK_SIZE + 2) {
        if (buf_resize(bout, prefix + STREAM_CHUNK_SIZE + 2) != 0)
            return -1;
    }

    char *data = (char *)bout->ptr + prefix;

    cdtime_t start = http_clock();
    ssize_t size = client->stream_cb(data, STREAM_CHUNK_SIZE, client->stream_data);
    client->callback_time += http_clock() - start;

    if ((size < 0) || (size > STREAM_CHUNK_SIZE))
        return -1;

    if (size == 0) {
        client->stream = false;
        /* The last chunk, without trailers. */
        if (client->stream_chunked)
            return buf_put(bout, "0\r\n\r\n", 5) != 0 ? -1 : 0;
        return 0;
    }

    if (client->stream_chunked) {
        http_chunk_head((char *)bout->ptr, (size_t)size);
        data[size] = '\r';
        data[size + 1] = '\n';
        bout->pos = prefix + (size_t)size + 2;
    } else {
        bout->pos = (size_t)size;
    }

    return 0;
}

/* Reads up to size bytes at the end of buf. Returns the number of bytes
 * read, 0 if there is no data available or -1 on error or end of file. */
static ssize_t httpd_read(int fd, buf_t *buf, size_t size)
{
    if (buf_avail(buf) < size) {
        if (buf_resize(buf, size) != 0)
            return -1;
    }

    while (true) {
        ssize_t rsize = read(fd, buf->ptr + buf->pos, size);
        if (rsize > 0) {
            buf->pos += rsize;
            return rsize;
        }
        if (rsize == 0)
            return -1;
        if (errno == EINTR)
            continue;
        if (http_errno_would_block(errno))
            return 0;
        return -1;
    }
}

static const char httpd_continue[] = "HTTP/1.1 100 Continue\r\n\r\n";

/* Sends without blocking what is left of the 100 (Continue) response. What
 * the socket does not accept is sent when it is writable, and always before
 * the response: a part of it would be the start of an invalid message. */
static void httpd_client_interim(httpd_client_t *client)
{
    size_t len = sizeof(httpd_continue) - 1;

    while (client->interim_left > 0) {
        ssize_t wsize = send(client->fd, httpd_continue + (len - client->interim_left),
                             client->interim_left, MSG_NOSIGNAL);
        if (wsize < 0) {
            if (errno == EINTR)
                continue;
            if (http_errno_would_block(errno))
                return;
            client->interim_left = 0;
            client->state = HTTPD_CLIENT_STATE_CLOSE;
            return;
        }
        client->interim_left -= (size_t)wsize;
        client->bytes_out += (size_t)wsize;
    }
}

/* Sends the pending part of the response without blocking. */
static void httpd_client_write(httpd_client_t *client)
{
    if (client->interim_left > 0) {
        httpd_client_interim(client);
        if ((client->interim_left > 0) || (client->state == HTTPD_CLIENT_STATE_CLOSE))
            return;
    }

    for (int burst = 0; ; burst++) {
        size_t head_len = buf_len(&client->bout);
        size_t len = head_len + client->taken_len;

        while (client->bout_written < len) {
            /* The headers and the content taken are sent together: with two
             * writes the second one can be delayed by the Nagle algorithm. */
            struct iovec iov[2];
            int iovcnt = 0;
            size_t written = client->bout_written;
            if (written < head_len) {
                iov[iovcnt].iov_base = client->bout.ptr + written;
                iov[iovcnt].iov_len = head_len - written;
                iovcnt++;
            }
            size_t taken_written = written > head_len ? written - head_len : 0;
            if (taken_written < client->taken_len) {
                iov[iovcnt].iov_base = (char *)client->taken + taken_written;
                iov[iovcnt].iov_len = client->taken_len - taken_written;
                iovcnt++;
            }

            struct msghdr msg = {.msg_iov = iov, .msg_iovlen = iovcnt};
            ssize_t wsize = sendmsg(client->fd, &msg, MSG_NOSIGNAL);
            if (wsize < 0) {
                if (errno == EINTR)
                    continue;
                if (http_errno_would_block(errno))
                    return;
                client->state = HTTPD_CLIENT_STATE_CLOSE;
                return;
            }
            client->bout_written += wsize;
            client->bytes_out += (size_t)wsize;
            httpd_client_progress(client, (size_t)wsize, client->config->response_timeout);
        }

        if (!client->stream)
            break;

        /* A client that reads fast cannot keep the server in this loop: the
         * socket is still writable, so the stream goes on in the next
         * iteration of httpd_loop(), after the other clients. */
        if (burst >= STREAM_BURST)
            return;

        if (httpd_client_stream(client) != 0) {
            client->state = HTTPD_CLIENT_STATE_CLOSE;
            return;
        }
    }

    /* The response has been sent: do not keep its memory while waiting for
     * the client. */
    buf_reset(&client->bout);
    httpd_client_release(client);
    client->bout_written = 0;

    httpd_client_complete(client, HTTPD_RESULT_SENT);

    if (client->keepalive) {
        httpd_client_next(client);
        return;
    }

    /* Lingering close: the client gets the end of the response and the
     * socket is closed when it closes its side (or after a timeout). If the
     * client has already closed, it is detected in the first read. */
    shutdown(client->fd, SHUT_WR);
    client->state = HTTPD_CLIENT_STATE_LINGER;
    client->deadline = http_clock() + client->config->linger_timeout;
}

/* Discards the input until the client closes the connection. */
static void httpd_client_linger(httpd_client_t *client)
{
    char buffer[BUFFER_SIZE];

    for (int i = 0; i < 16; i++) {
        ssize_t rsize = read(client->fd, buffer, sizeof(buffer));
        if (rsize > 0)
            continue;
        if ((rsize < 0) && (errno == EINTR))
            continue;
        if ((rsize < 0) && http_errno_would_block(errno))
            return;
        client->state = HTTPD_CLIENT_STATE_CLOSE;
        return;
    }
}

/* Decodes size bytes of chunked data received after the decoded body. */
static void httpd_client_chunked(httpd_client_t *client, size_t size)
{
    char *data = (char *)client->bin.ptr + client->offset_data + client->body_len;

    ssize_t rest = http_decode_chunked(&client->decoder, data, &size);

    client->body_len += size;
    /* At the end of the body the data that follows it is kept after the
     * decoded body: it is the next request of a persistent connection. */
    client->bin.pos = client->offset_data + client->body_len + (rest > 0 ? (size_t)rest : 0);

    /* The decoder also fails when the chunk extensions or the trailers are
     * too long: they do not count as body. */
    if (rest == -1) {
        httpd_client_error(client, 400);
    } else if (client->body_len > client->max_body_size) {
        httpd_client_error(client, 413);
    } else if (rest >= 0) {
        client->state = HTTPD_CLIENT_STATE_DISPATCH;
    }
}

/* Tells the client to send the body (RFC 9110 section 10.1.1). */
static void httpd_client_continue(httpd_client_t *client)
{
    client->interim_left = sizeof(httpd_continue) - 1;
    httpd_client_interim(client);
}

/* Returns true if the request target has one of the forms of RFC 9112
 * section 3.2. */
static bool httpd_target_is_valid(http_method_t method, const char *target, size_t len)
{
    if (len == 0)
        return false;

    /* authority-form: only for CONNECT (and CONNECT only has this form). */
    if (method == HTTP_METHOD_CONNECT)
        return memchr(target, '/', len) == NULL;

    /* origin-form */
    if (target[0] == '/')
        return true;

    /* asterisk-form: only for OPTIONS. */
    if ((len == 1) && (target[0] == '*'))
        return method == HTTP_METHOD_OPTIONS;

    /* absolute-form: scheme "://" ... */
    if (!(((target[0] >= 'a') && (target[0] <= 'z')) || ((target[0] >= 'A') && (target[0] <= 'Z'))))
        return false;
    size_t i = 1;
    for (; i < len; i++) {
        char c = target[i];
        if (!(((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) ||
              ((c >= '0') && (c <= '9')) || (c == '+') || (c == '-') || (c == '.')))
            break;
    }
    /* There must be something after "://". */
    return (len - i > 3) && (memcmp(target + i, "://", 3) == 0);
}

/* Fills the request given to the callbacks, without its content: the strings
 * are in bin and the headers are copied to the set, which the caller frees
 * after the callback. The request target is split in place the first time.
 * Returns 0 on success or -1 if there is no memory. */
static int httpd_client_build_request(httpd_client_t *client, httpd_request_t *request,
                                      http_header_set_t *headers)
{
    /* bin may have been reallocated after parsing: use the offsets, not the
     * parsed pointers. */
    char *base = (char *)client->bin.ptr;

    if (!client->target_split) {
        /* The request target is followed by the space that precedes the
         * version: replace it to give a string to the callback. */
        char *target = base + client->request.path_offset;
        target[client->request.path_len] = '\0';

        /* The target was validated: what does not start with '/' and is not
         * "*" is an absolute URI, except in CONNECT, which has no path. */
        char *path = target;
        char *query = NULL;
        if (client->request.http_method != HTTP_METHOD_CONNECT) {
            if ((target[0] != '/') && (strcmp(target, "*") != 0)) {
                char *authority = strstr(target, "://");
                if (authority != NULL)
                    path = authority + 3 + strcspn(authority + 3, "/?");
            }
            query = strchr(path, '?');
            if (query != NULL) {
                *query = '\0';
                query++;
            }
        }

        client->target_split = true;
        client->path_offset = (size_t)(path - base);
        client->has_query = query != NULL;
        client->query_offset = query != NULL ? (size_t)(query - base) : 0;
    }

    for (size_t i = 0; i < client->request.num_headers; i++) {
        http_parse_header_t *header = &client->request.headers[i];
        int status = http_header_append(headers,
                                        base + header->name_offset, header->name_len,
                                        base + header->value_offset, header->value_len);
        if (status != 0) {
            http_header_reset(headers);
            return -1;
        }
    }

    *request = (httpd_request_t){
        .version = client->request.http_version,
        .method = client->request.http_method,
        .path = base + client->path_offset,
        .query = client->has_query ? base + client->query_offset : NULL,
        .headers = headers,
        .client = client,
    };

    return 0;
}

/* Calls the callback of the headers of a request, see httpd_head_cb_t.
 * Returns true if the request goes on, or false if it ends here: its
 * response has been queued, or the connection must be closed. */
static bool httpd_client_head(httpd_client_t *client)
{
    http_header_set_t headers = {0};
    httpd_request_t request = {0};
    if (httpd_client_build_request(client, &request, &headers) != 0) {
        httpd_client_error(client, 500);
        return false;
    }

    /* A response sent from the callback ends the connection: the body of the
     * request is not read. */
    bool keepalive = client->keepalive;
    client->keepalive = false;

    size_t max_body_size = client->max_body_size;

    cdtime_t start = http_clock();
    int status_code = client->config->head_cb(&request, &max_body_size, client->config->head_data);
    client->callback_time += http_clock() - start;

    http_header_reset(&headers);

    if (client->responded)
        return false;

    if (status_code != 0) {
        /* A status code that cannot be sent is an error of the callback. */
        if (httpd_client_response(client, status_code, NULL, NULL, 0) != 0)
            httpd_client_error(client, 500);
        return false;
    }

    client->keepalive = keepalive;
    client->max_body_size = max_body_size < LIMIT_MAX_BODY_SIZE ? max_body_size
                                                                : LIMIT_MAX_BODY_SIZE;

    return true;
}

/* Called when the request line and the headers have been parsed: validates
 * the request and finds out how the body is delimited (RFC 9112 section 6.3).
 * head_len is the size of the request line plus the headers. */
static void httpd_client_request(httpd_client_t *client, size_t head_len)
{
    http_parse_request_t *request = &client->request;

    client->offset_data = head_len;
    client->body_len = 0;

    const char *base = (const char *)client->bin.ptr;

    /* The parser is lenient with the syntax, the server is not: what another
     * HTTP implementation in the path (e.g. a proxy) could understand in a
     * different way is rejected (request smuggling). */

    /* The lines must end with CRLF. A header cannot contain a LF and the
     * parser rejects a CR that is not followed by a LF, so every LF found
     * here is the end of a line. */
    for (size_t i = 0; i < head_len; i++) {
        if ((base[i] == '\n') && ((i == 0) || (base[i - 1] != '\r'))) {
            httpd_client_error(client, 400);
            return;
        }
    }

    /* The elements of the request line are separated by a single space
     * (RFC 9112 section 3). */
    if ((request->path_offset != request->method_offset + request->method_len + 1) ||
        (base[request->path_offset + request->path_len + 1] == ' ')) {
        httpd_client_error(client, 400);
        return;
    }

    /* The parser only accepts the major version 1. A higher minor version is
     * handled as the highest one supported (RFC 9110 section 2.5). */
    if (request->http_version == HTTP_VERSION_UNKNOWN)
        request->http_version = HTTP_VERSION_1_1;

    if (request->http_method == HTTP_METHOD_UNKNOWN) {
        httpd_client_error(client, 501);
        return;
    }

    if (!httpd_target_is_valid(request->http_method, base + request->path_offset,
                                                     request->path_len)) {
        httpd_client_error(client, 400);
        return;
    }

    client->head = request->http_method == HTTP_METHOD_HEAD;

    /* The callback of the request can modify the target. */
    if (client->config->complete_cb != NULL) {
        free(client->target);
        client->target = strndup(base + request->path_offset, request->path_len);
    }

    /* Persistent connections are the default in HTTP/1.1 and an extension in
     * HTTP/1.0 (RFC 9112 section 9.3). */
    bool keepalive = request->http_version == HTTP_VERSION_1_1;

    bool chunked = false;
    bool has_content_length = false;
    bool expect_continue = false;
    size_t content_length = 0;
    size_t num_host = 0;

    for (size_t i = 0; i < request->num_headers; i++) {
        const http_parse_header_t *header = &request->headers[i];

        /* Obsolete line folding must be rejected (RFC 9112 section 5.2). */
        if (header->name == NULL) {
            httpd_client_error(client, 400);
            return;
        }

        if (http_header_name_is(header->name, header->name_len, "Transfer-Encoding")) {
            /* chunked is the only transfer coding supported. */
            if (chunked || !header_value_is(header, "chunked")) {
                httpd_client_error(client, 501);
                return;
            }
            chunked = true;
        } else if (http_header_name_is(header->name, header->name_len, "Content-Length")) {
            size_t value = 0;
            if (http_parse_content_length(header->value, header->value_len, &value) != 0) {
                httpd_client_error(client, 400);
                return;
            }
            /* Several Content-Length headers with different values. */
            if (has_content_length && (value != content_length)) {
                httpd_client_error(client, 400);
                return;
            }
            has_content_length = true;
            content_length = value;
        } else if (http_header_name_is(header->name, header->name_len, "Host")) {
            num_host++;
        } else if (http_header_name_is(header->name, header->name_len, "Expect")) {
            if (!header_value_is(header, "100-continue")) {
                httpd_client_error(client, 417);
                return;
            }
            expect_continue = request->http_version == HTTP_VERSION_1_1;
        } else if (http_header_name_is(header->name, header->name_len, "Connection")) {
            if (http_header_has_token(header->value, header->value_len, "close")) {
                keepalive = false;
            } else if ((request->http_version == HTTP_VERSION_1_0) &&
                       http_header_has_token(header->value, header->value_len, "keep-alive")) {
                keepalive = true;
            }
        }
    }

    /* The response to the last request allowed in the connection closes it. */
    client->keepalive = keepalive &&
                        (client->requests + 1 < client->config->keepalive_max_requests);

    /* A 1.1 request must have exactly one Host header and no request can
     * have more than one (RFC 9112 section 3.2). */
    if ((num_host > 1) || ((num_host == 0) && (request->http_version == HTTP_VERSION_1_1))) {
        httpd_client_error(client, 400);
        return;
    }

    /* A message with both headers is ambiguous (request smuggling), and
     * Transfer-Encoding does not exist in HTTP/1.0 (RFC 9112 section 6.1). */
    if (chunked && (has_content_length || (request->http_version == HTTP_VERSION_1_0))) {
        httpd_client_error(client, 400);
        return;
    }

    client->max_body_size = client->config->max_body_size;

    /* The callback decides before the body is read, and before the client is
     * told to send it. */
    if ((client->config->head_cb != NULL) && !httpd_client_head(client))
        return;

    if (content_length > client->max_body_size) {
        httpd_client_error(client, 413);
        return;
    }

    /* Part of the body that has been read with the headers. */
    size_t extra = buf_len(&client->bin) - head_len;

    if (chunked) {
        client->decoder = (http_chunked_decoder_t){.consume_trailer = 1};
        client->state = HTTPD_CLIENT_STATE_READ_CHUNKED;
        client->deadline = http_clock() + client->config->body_timeout;
        if (expect_continue && (extra == 0))
            httpd_client_continue(client);
        if (client->state == HTTPD_CLIENT_STATE_READ_CHUNKED)
            httpd_client_chunked(client, extra);
        return;
    }

    if (extra >= content_length) {
        client->body_len = content_length;
        client->state = HTTPD_CLIENT_STATE_DISPATCH;
        return;
    }

    /* The memory for the body is allocated as it is received, not here: the
     * Content-Length is only what the client says it is going to send. */
    client->content_length = content_length;
    client->body_len = extra;
    client->state = HTTPD_CLIENT_STATE_READ_DATA;
    client->deadline = http_clock() + client->config->body_timeout;
    if (expect_continue && (extra == 0))
        httpd_client_continue(client);
}

/* Parses the request received in bin, if it is complete. */
static void httpd_client_parse(httpd_client_t *client)
{
    /* While the request is incomplete the parser only looks for the end
     * of the headers in the new data (last_len != 0), so it does not
     * find the errors until then. The request line is validated as soon
     * as it is complete, with a full parse: what is not HTTP, or a
     * version that is not supported, is answered right now instead of
     * keeping the connection until the timeout. The first bytes are
     * skipped because the request can be preceded by an empty line. */
    size_t last_len = client->bin_last_len;
    if (!client->line_checked && (buf_len(&client->bin) > 2) &&
        (memchr(client->bin.ptr + 2, '\n', buf_len(&client->bin) - 2) != NULL)) {
        client->line_checked = true;
        last_len = 0;
    }

    /* num_headers is an in/out parameter: restore the capacity before each call */
    client->request.num_headers = STATIC_ARRAY_SIZE(client->headers);
    int status = http_parse_request(&client->request, (char *)client->bin.ptr,
                                    buf_len(&client->bin), last_len);
    client->bin_last_len = buf_len(&client->bin);
    if ((status > 0) && ((size_t)status > client->config->max_request_size)) {
        /* The request is complete, but it came in a read that went over
         * the limit. */
        bool target = client->request.path_offset + client->request.path_len >=
                      client->config->max_request_size;
        httpd_client_error(client, target ? 414 : 431);
    } else if (status > 0) {
        httpd_client_request(client, (size_t)status);
    } else if (status == -3) {
        /* too many headers */
        httpd_client_error(client, 431);
    } else if (status == -4) {
        /* another major version, e.g. HTTP/2.0 */
        httpd_client_error(client, 505);
    } else if (status != -2) {
        httpd_client_error(client, 400);
    } else if (buf_len(&client->bin) >= client->config->max_request_size) {
        /* The request is incomplete and it is already too long: if the
         * request line has not ended it is the target that is too long.
         * The first bytes are skipped because the request can be
         * preceded by an empty line. */
        size_t len = buf_len(&client->bin);
        bool request_line = (len > 2) &&
                            (memchr(client->bin.ptr + 2, '\n', len - 2) != NULL);
        httpd_client_error(client, request_line ? 431 : 414);
    }
}

static void httpd_client_read(httpd_client_t *client)
{
    switch (client->state) {
    case HTTPD_CLIENT_STATE_READ_REQUEST: {
        ssize_t rsize = httpd_read(client->fd, &client->bin, BUFFER_SIZE);
        if (rsize < 0) {
            client->state = HTTPD_CLIENT_STATE_CLOSE;
            return;
        }
        if (rsize == 0)
            return;
        client->bytes_in += (size_t)rsize;

        cdtime_t now = http_clock();
        if (!client->in_request) {
            client->in_request = true;
            client->request_start = now;
        }
        /* The first byte of a request after the wait of a persistent
         * connection: from here it has the time of any other request. */
        if (client->keepalive_wait) {
            client->keepalive_wait = false;
            client->deadline = now + client->config->head_timeout;
        }

        client->pending = false;
        httpd_client_parse(client);
    }   break;
    case HTTPD_CLIENT_STATE_READ_DATA: {
        size_t remaining = client->content_length - client->body_len;
        size_t size = remaining < BODY_READ_SIZE ? remaining : BODY_READ_SIZE;
        /* The buffer never grows beyond the size of the body (plus the final
         * '\0'). */
        if (http_buf_reserve(&client->bin, size, remaining + 1) != 0) {
            httpd_client_error(client, 500);
            return;
        }
        ssize_t rsize = httpd_read(client->fd, &client->bin, size);
        if (rsize < 0) {
            client->state = HTTPD_CLIENT_STATE_CLOSE;
            return;
        }
        client->body_len += rsize;
        client->bytes_in += (size_t)rsize;
        httpd_client_progress(client, (size_t)rsize, client->config->body_timeout);
        if (client->body_len >= client->content_length)
            client->state = HTTPD_CLIENT_STATE_DISPATCH;
    }   break;
    case HTTPD_CLIENT_STATE_READ_CHUNKED: {
        /* In this state the body is not larger than max_body_size: the
         * buffer does not grow much beyond it (plus the final '\0'). */
        size_t max_avail = client->max_body_size - client->body_len + BUFFER_SIZE + 1;
        if (http_buf_reserve(&client->bin, BUFFER_SIZE, max_avail) != 0) {
            httpd_client_error(client, 500);
            return;
        }
        ssize_t rsize = httpd_read(client->fd, &client->bin, BUFFER_SIZE);
        if (rsize < 0) {
            client->state = HTTPD_CLIENT_STATE_CLOSE;
            return;
        }
        if (rsize > 0) {
            client->bytes_in += (size_t)rsize;
            httpd_client_progress(client, (size_t)rsize, client->config->body_timeout);
            httpd_client_chunked(client, (size_t)rsize);
        }
    }   break;
    default:
        break;
    }
}

/* Calls the callback with the complete request. */
static void httpd_client_dispatch(httpd_client_t *client, httpd_request_cb_t request_cb,
                                  void *user_data)
{
    if (request_cb == NULL) {
        httpd_client_error(client, 404);
        return;
    }

    /* The content is always followed by a '\0' as a safety net for the
     * callbacks, it is not included in content_length. */
    size_t content_end = client->offset_data + client->body_len;
    if (content_end >= client->bin.size) {
        if (buf_resize(&client->bin, 1) != 0) {
            httpd_client_error(client, 500);
            return;
        }
    }
    /* It can be the first byte of the next request (pipelining): it is
     * restored after the response. */
    if (content_end < buf_len(&client->bin)) {
        client->has_saved = true;
        client->saved = (char)client->bin.ptr[content_end];
        client->saved_offset = content_end;
    }
    client->bin.ptr[content_end] = '\0';

    http_header_set_t headers = {0};
    httpd_request_t request = {0};
    if (httpd_client_build_request(client, &request, &headers) != 0) {
        httpd_client_error(client, 500);
        return;
    }
    request.content = client->body_len > 0 ? client->bin.ptr + client->offset_data : NULL;
    request.content_length = client->body_len;

    cdtime_t start = http_clock();

    request_cb(&request, user_data);

    /* The other clients are not served while the callback runs: see
     * httpd_loop(). */
    client->callback_time += http_clock() - start;

    http_header_reset(&headers);

    /* The callback must always generate a response. */
    if (!client->responded) {
        if (httpd_client_response(client, 500, NULL, NULL, 0) != 0)
            client->state = HTTPD_CLIENT_STATE_CLOSE;
    }
}

/* Does what can be done without waiting for the client: calls the callback
 * of a complete request, sends its response (most of them can be sent right
 * now) and, in a persistent connection, goes on with the requests that were
 * received with the previous one. */
static void httpd_client_advance(httpd_client_t *client, httpd_request_cb_t request_cb,
                                 void *user_data)
{
    for (int burst = 0; ; burst++) {
        /* There is data of the next request, received with the previous one. */
        if ((client->state == HTTPD_CLIENT_STATE_READ_REQUEST) && client->pending) {
            /* A client that sends many requests together cannot keep the
             * server in this loop: it is left pending and the requests go on
             * in the next iteration of httpd_loop(), after the other
             * clients. */
            if (burst >= PIPELINE_BURST)
                return;
            client->pending = false;
            httpd_client_parse(client);
        }

        if (client->state == HTTPD_CLIENT_STATE_DISPATCH)
            httpd_client_dispatch(client, request_cb, user_data);

        if (client->state != HTTPD_CLIENT_STATE_WRITE_RESPONSE)
            return;
        httpd_client_write(client);

        if ((client->state != HTTPD_CLIENT_STATE_READ_REQUEST) || !client->pending)
            return;
    }
}

/* Handles the poll() events of a client. */
static void httpd_client_event(httpd_client_t *client, short revents,
                               httpd_request_cb_t request_cb, void *user_data)
{
    if (revents & (POLLERR | POLLNVAL)) {
        client->state = HTTPD_CLIENT_STATE_CLOSE;
        return;
    }

    switch (client->state) {
    case HTTPD_CLIENT_STATE_READ_REQUEST:
    case HTTPD_CLIENT_STATE_READ_DATA:
    case HTTPD_CLIENT_STATE_READ_CHUNKED:
        if ((client->interim_left > 0) && (revents & POLLOUT)) {
            httpd_client_interim(client);
            if (client->state == HTTPD_CLIENT_STATE_CLOSE)
                return;
        }
        if (!(revents & (POLLIN | POLLHUP)))
            return;
        httpd_client_read(client);
        httpd_client_advance(client, request_cb, user_data);
        break;
    case HTTPD_CLIENT_STATE_WRITE_RESPONSE:
        if (revents & POLLHUP) {
            client->state = HTTPD_CLIENT_STATE_CLOSE;
        } else if (revents & POLLOUT) {
            httpd_client_write(client);
            httpd_client_advance(client, request_cb, user_data);
        }
        break;
    case HTTPD_CLIENT_STATE_LINGER:
        if (revents & (POLLIN | POLLHUP))
            httpd_client_linger(client);
        break;
    case HTTPD_CLIENT_STATE_DISPATCH:
    case HTTPD_CLIENT_STATE_CLOSE:
        break;
    }
}

/* Called when the deadline of the current state has expired. */
static void httpd_client_timeout(httpd_client_t *client)
{
    switch (client->state) {
    case HTTPD_CLIENT_STATE_READ_REQUEST:
        /* Do not answer to connections that have not sent anything. */
        if (buf_len(&client->bin) == 0) {
            client->state = HTTPD_CLIENT_STATE_CLOSE;
            break;
        }
    /* fall through */
    case HTTPD_CLIENT_STATE_READ_DATA:
    case HTTPD_CLIENT_STATE_READ_CHUNKED:
        httpd_client_error(client, 408);
        if (client->state == HTTPD_CLIENT_STATE_WRITE_RESPONSE)
            httpd_client_write(client);
        break;
    default:
        client->timed_out = true;
        client->state = HTTPD_CLIENT_STATE_CLOSE;
        break;
    }
}

static void httpd_client_close(httpd_t *httpd, size_t i)
{
    /* A request that has not ended. */
    httpd_client_complete(httpd->clients[i], httpd->clients[i]->timed_out ? HTTPD_RESULT_TIMEOUT
                                                                          : HTTPD_RESULT_ABORTED);
    /* The time of its callbacks is still added to the deadlines of the other
     * clients, see httpd_loop(). */
    httpd->callback_time += httpd->clients[i]->callback_time;
    close(httpd->pfds[i].fd);
    httpd->pfds[i].fd = -1;
    httpd->pfds[i].events = 0;
    httpd->pfds[i].revents = 0;
    httpd_client_free(httpd->clients[i]);
    httpd->clients[i] = NULL;
    httpd->nclients--;
}

/* Errors of accept() that belong to the connection that was being accepted,
 * not to the listen socket: the connection was aborted, or in Linux an
 * error of the network that was pending on the new socket (accept(2)). The
 * next connection can be accepted. */
static bool httpd_accept_errno_is_transient(int err)
{
    switch (err) {
    case ECONNABORTED:
    case EPROTO:
    case ENOPROTOOPT:
    case ENETDOWN:
    case ENETUNREACH:
    case EHOSTUNREACH:
    case EOPNOTSUPP:
#ifdef EHOSTDOWN
    case EHOSTDOWN:
#endif
#ifdef ENONET
    case ENONET:
#endif
        return true;
    default:
        return false;
    }
}

/* Accepts the pending connections of a listen socket. When the socket is
 * shared with other servers there can be none left: another server has
 * accepted them. */
static void httpd_accept(httpd_t *httpd, int listen_fd, int family)
{
    for (size_t n = 0; (n < httpd->config.max_accept) &&
                       (httpd->nclients < httpd->max_clients); n++) {
        struct sockaddr_storage address = {0};
        socklen_t address_len = 0;
        int fd = httpd_accept_fd(listen_fd, &address, &address_len);
        if (fd < 0) {
            if ((errno == EINTR) || httpd_accept_errno_is_transient(errno))
                continue;
            if (http_errno_would_block(errno))
                return;
            /* Usually the process is out of file descriptors: stop accepting
             * for a while instead of spinning on a listener that is ready. */
            httpd->accept_resume = http_clock() + ACCEPT_PAUSE;
            return;
        }

        http_fd_nosigpipe(fd);
        if (family != AF_UNIX)
            http_fd_nodelay(fd);

        size_t slot = httpd->first_client;
        while ((slot < httpd->npfds) && (httpd->pfds[slot].fd != -1))
            slot++;

        httpd_client_t *client = slot < httpd->npfds ? httpd_client_alloc(fd, &httpd->config) : NULL;
        if (client == NULL) {
            /* Out of memory: like in the accept errors, do not spin on a
             * listener that is still ready. */
            close(fd);
            httpd->accept_resume = http_clock() + ACCEPT_PAUSE;
            return;
        }

        /* The client of a unix socket has no address if it did not bind its
         * socket, and some systems return nothing at all: the family is
         * always set. */
        if (address_len > (socklen_t)sizeof(address))
            address_len = (socklen_t)sizeof(address);
        if (address_len < (socklen_t)(offsetof(struct sockaddr, sa_family) +
                                      sizeof(address.ss_family))) {
            address = (struct sockaddr_storage){0};
            address_len = (socklen_t)(offsetof(struct sockaddr, sa_family) +
                                      sizeof(address.ss_family));
        }
        address.ss_family = (sa_family_t)family;
        client->family = family;
        client->address = address;
        client->address_len = address_len;

        httpd->clients[slot] = client;
        httpd->pfds[slot].fd = fd;
        httpd->pfds[slot].events = POLLIN;
        httpd->pfds[slot].revents = 0;
        httpd->nclients++;
    }
}

/* Returns the timeout of poll(): the time (ms) until the next deadline, or
 * -1 if there is nothing to wait for but events. pending is set to true if
 * a client has requests that can be handled without waiting for an event,
 * see httpd_client_advance(): the timeout is 0. */
static int httpd_poll_timeout(const httpd_t *httpd, cdtime_t now, bool accept_paused,
                              bool *pending)
{
    cdtime_t next = accept_paused ? httpd->accept_resume : 0;

    *pending = false;

    if (httpd->nclients > 0) {
        for (size_t i = httpd->first_client; i < httpd->npfds; i++) {
            const httpd_client_t *client = httpd->clients[i];
            if (client == NULL)
                continue;
            if (client->pending) {
                *pending = true;
                return 0;
            }
            if ((next == 0) || (client->deadline < next))
                next = client->deadline;
        }
    }

    if (next == 0)
        return -1;
    if (next <= now)
        return 0;

    /* Rounded up, to not wake up just before the deadline. */
    uint64_t wait = CDTIME_T_TO_MS(next - now) + 1;
    return wait > INT_MAX ? INT_MAX : (int)wait;
}

int httpd_loop(httpd_t *httpd)
{
    if (httpd == NULL) {
        errno = EINVAL;
        return -1;
    }

    httpd_request_cb_t request_cb = httpd->config.request_cb;
    void *user_data = httpd->config.request_data;

    /* A stop is for one call: the server can be run again. */
    while (!atomic_exchange(&httpd->stop, false)) {
        cdtime_t now = http_clock();

        /* When there are no free slots, or after an accept error, the new
         * connections wait in the backlog of the listen sockets. */
        bool accept_paused = now < httpd->accept_resume;
        short listen_events = 0;
        if (!accept_paused && (httpd->nclients < httpd->max_clients))
            listen_events = POLLIN;
        for (size_t i = 0; i < httpd->listeners; i++)
            httpd->pfds[i].events = listen_events;

        /* Sleep until the next deadline. Without clients there are none:
         * until there is a connection or httpd_stop() is called. */
        bool pending = false;
        int timeout = httpd_poll_timeout(httpd, now, accept_paused, &pending);

        int result = poll(httpd->pfds, httpd->npfds, timeout);
        if (result < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }

        /* The deadlines are checked against the time when poll() returned,
         * not the current time: the callbacks called below can take a long
         * time, and the data received meanwhile from other clients has not
         * been read yet, so they cannot be considered timed out. For the same
         * reason the time spent in the callbacks is added below to the
         * deadlines of the other clients. */
        now = http_clock();

        if ((result > 0) || pending) {
            /* Time spent in the callbacks in this iteration, and in the ones
             * of the clients closed in the previous one (e.g. complete_cb). */
            cdtime_t stalled = httpd->callback_time;
            httpd->callback_time = 0;

            /* An error in a listen socket or in the pipe (e.g. it has been
             * closed) is reported in every poll(), also when its events are
             * not requested: without this check the loop would spin. */
            for (size_t i = 0; i <= httpd->listeners; i++) {
                if (httpd->pfds[i].revents & (POLLERR | POLLNVAL)) {
                    errno = httpd->pfds[i].revents & POLLNVAL ? EBADF : EIO;
                    return -1;
                }
            }

            if (httpd->pfds[httpd->listeners].revents != 0) {
                char buffer[64];
                while (read(httpd->wake_fds[0], buffer, sizeof(buffer)) > 0) {
                    /* discard */
                }
            }

            for (size_t i = httpd->first_client; i < httpd->npfds; i++) {
                httpd_client_t *client = httpd->clients[i];
                if (client == NULL)
                    continue;
                if (httpd->pfds[i].revents != 0) {
                    httpd_client_event(client, httpd->pfds[i].revents, request_cb, user_data);
                    httpd->pfds[i].revents = 0;
                } else if (client->pending) {
                    httpd_client_advance(client, request_cb, user_data);
                }
            }

            /* Also the time of the callbacks called after the events of the
             * previous iteration (e.g. complete_cb after a timeout). */
            for (size_t i = httpd->first_client; i < httpd->npfds; i++) {
                if (httpd->clients[i] != NULL)
                    stalled += httpd->clients[i]->callback_time;
            }

            /* While a callback runs the server does not read from the other
             * clients nor write to them, so that time does not count for
             * their deadlines: what they sent in time is still in the
             * socket, or they could not send it because the server was not
             * reading, and only a part of it is read in every iteration. The
             * deadline of the client of the callback was set after it. */
            if (stalled > 0) {
                for (size_t i = httpd->first_client; i < httpd->npfds; i++) {
                    httpd_client_t *client = httpd->clients[i];
                    if (client == NULL)
                        continue;
                    client->deadline += stalled - client->callback_time;
                    client->callback_time = 0;
                }
            }

            /* The connections are accepted after handling the clients: if
             * the listen sockets are shared, the servers that were not busy
             * with a callback have already accepted the pending connections,
             * instead of leaving them waiting for this server. */
            for (size_t i = 0; i < httpd->listeners; i++) {
                if (httpd->pfds[i].revents & POLLIN)
                    httpd_accept(httpd, httpd->pfds[i].fd, httpd->families[i]);
            }
        }

        if (httpd->nclients == 0)
            continue;

        /* Check the deadlines, close the finished connections and set the
         * events to wait for according to the state of every client. */
        for (size_t i = httpd->first_client; i < httpd->npfds; i++) {
            httpd_client_t *client = httpd->clients[i];
            if (client == NULL)
                continue;

            if ((client->state != HTTPD_CLIENT_STATE_CLOSE) && (now >= client->deadline))
                httpd_client_timeout(client);

            if (client->state == HTTPD_CLIENT_STATE_CLOSE) {
                httpd_client_close(httpd, i);
            } else if (client->state == HTTPD_CLIENT_STATE_WRITE_RESPONSE) {
                httpd->pfds[i].events = POLLOUT;
            } else if (client->pending) {
                /* Its next request is already in bin: nothing is read until
                 * it has been handled, see httpd_client_advance(). */
                httpd->pfds[i].events = 0;
            } else if (client->interim_left > 0) {
                httpd->pfds[i].events = POLLIN | POLLOUT;
            } else {
                httpd->pfds[i].events = POLLIN;
            }
        }
    }

    return 0;
}

static int httpd_listen_append(httpd_listen_t *httpd_listen, int fd, int family)
{
    int *tmp = realloc(httpd_listen->fds, sizeof(httpd_listen->fds[0]) * (httpd_listen->num + 1));
    if (tmp == NULL) {
        errno = ENOMEM;
        return -1;
    }

    httpd_listen->fds = tmp;

    int *families = realloc(httpd_listen->families,
                            sizeof(httpd_listen->families[0]) * (httpd_listen->num + 1));
    if (families == NULL) {
        errno = ENOMEM;
        return -1;
    }
    httpd_listen->families = families;

    /* The last step that can fail: on error the socket of the caller is left
     * as it was, see httpd_listen_add_fd(). */
    if (http_fd_setup(fd) != 0)
        return -1;

    httpd_listen->fds[httpd_listen->num] = fd;
    httpd_listen->families[httpd_listen->num] = family;
    httpd_listen->num++;

    return 0;
}


/* Returns 1 if a server is listening in the unix socket of that address, 0
 * if there is none (the socket file was left by a server that has ended) or
 * -1 if it cannot be known (errno is set). */
static int httpd_unix_in_use(const struct sockaddr_un *sa)
{
    /* Non-blocking: the backlog of a server that is busy can be full. */
    int fd = http_socket(PF_UNIX, SOCK_STREAM, 0, true);
    if (fd < 0)
        return -1;

    int in_use = -1;
    int err = 0;
    if (connect(fd, (const struct sockaddr *)sa, sizeof(*sa)) == 0) {
        in_use = 1;
    } else if ((errno == EINPROGRESS) || (errno == EINTR) || http_errno_would_block(errno)) {
        in_use = 1;
    } else if (errno == ECONNREFUSED) {
        in_use = 0;
    } else {
        err = errno;
    }

    close(fd);
    errno = err;

    return in_use;
}

/* Gives the socket file to a group. Returns 0 on success or -1 on error
 * (errno is set): EINVAL if there is no such group. */
static int httpd_unix_chgrp(const char *path, const char *group)
{
    long int grbuf_max = sysconf(_SC_GETGR_R_SIZE_MAX);
    size_t grbuf_size = grbuf_max > 0 ? (size_t)grbuf_max : 4096;
    char *grbuf = NULL;
    struct group *g = NULL;
    struct group sg;
    int err = 0;

    /* The size is only a hint: the buffer grows while it is too small
     * for the group (ERANGE). */
    while (true) {
        char *tmp = realloc(grbuf, grbuf_size);
        if (tmp == NULL) {
            err = ENOMEM;
            break;
        }
        grbuf = tmp;

        err = getgrnam_r(group, &sg, grbuf, grbuf_size, &g);
        if ((err != ERANGE) || (grbuf_size >= GROUP_BUFFER_MAX_SIZE))
            break;
        grbuf_size *= 2;
    }

    if ((err == 0) && (g == NULL))
        err = EINVAL;
    if ((err == 0) && (chown(path, (uid_t)-1, g->gr_gid) != 0))
        err = errno;

    free(grbuf);

    if (err != 0) {
        errno = err;
        return -1;
    }

    return 0;
}

int httpd_listen_unix(httpd_listen_t *httpd_listen, const httpd_listen_unix_t *options)
{
    if ((httpd_listen == NULL) || (options == NULL) || (options->path == NULL)) {
        errno = EINVAL;
        return -1;
    }

    const char *file = options->path;
    mode_t perms = options->perms != 0 ? options->perms : (S_IRUSR | S_IWUSR);
    int backlog = options->backlog > 0 ? options->backlog : DEFAULT_BACKLOG;

    struct sockaddr_un sa = {0};
    if (strlen(file) >= sizeof(sa.sun_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    sa.sun_family = AF_UNIX;
    sstrncpy(sa.sun_path, file, sizeof(sa.sun_path));

    if (options->remove_stale) {
        /* Only a socket left by a previous run is deleted, never a file of
         * another type that happens to be in a wrong path. If it cannot be
         * deleted the error is the one of bind(). */
        struct stat st = {0};
        if (lstat(sa.sun_path, &st) == 0) {
            if (!S_ISSOCK(st.st_mode)) {
                errno = EEXIST;
                return -1;
            }
            /* Deleting the socket of a server that is running would leave
             * it without clients, and nobody would notice. */
            int in_use = httpd_unix_in_use(&sa);
            if (in_use > 0) {
                errno = EADDRINUSE;
                return -1;
            }
            if ((in_use < 0) && (errno != ENOENT))
                return -1;
            (void)unlink(sa.sun_path);
        }
    }

    int fd = http_socket(PF_UNIX, SOCK_STREAM, 0, false);
    if (fd < 0)
        return -1;

    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        int err = errno;
        close(fd);
        errno = err;
        return -1;
    }

    /* From here the socket file exists: it is removed on error. The group
     * is set before listen(), so no connection can be accepted before the
     * ownership and the permissions are in place. */
    if ((chmod(sa.sun_path, perms) != 0) ||
        ((options->group != NULL) && (httpd_unix_chgrp(sa.sun_path, options->group) != 0)) ||
        (listen(fd, backlog) != 0) ||
        (httpd_listen_append(httpd_listen, fd, AF_UNIX) != 0)) {
        int err = errno;
        close(fd);
        unlink(sa.sun_path);
        errno = err;
        return -1;
    }

    return 0;
}

/* The port of an address (in network byte order), NULL if it has none. */
static in_port_t *httpd_address_port(struct sockaddr_storage *address)
{
    if (address->ss_family == AF_INET)
        return &((struct sockaddr_in *)(void *)address)->sin_port;
    if (address->ss_family == AF_INET6)
        return &((struct sockaddr_in6 *)(void *)address)->sin6_port;
    return NULL;
}

/* Opens a socket for every address of the list. With the port 0 the system
 * chooses the port of the first socket, which is the one of the others: if
 * it is not free in one of their addresses conflict is set to true and the
 * function returns. Returns the number of sockets opened; the error of the
 * last address that could not be opened, if any, is stored in err. */
static size_t httpd_listen_tcp_open(httpd_listen_t *httpd_listen, const struct addrinfo *ai_list,
                                    int backlog, bool *conflict, int *err)
{
    size_t nlisten = 0;
    /* The port chosen by the system. */
    in_port_t port = 0;

    for (const struct addrinfo *ai = ai_list; ai != NULL; ai = ai->ai_next) {
        struct sockaddr_storage address = {0};
        if (ai->ai_addrlen > sizeof(address)) {
            *err = EAFNOSUPPORT;
            continue;
        }
        memcpy(&address, ai->ai_addr, ai->ai_addrlen);

        in_port_t *address_port = httpd_address_port(&address);
        bool any_port = (address_port != NULL) && (*address_port == 0);
        bool same_port = any_port && (port != 0);
        if (same_port)
            *address_port = port;

        int fd = http_socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol, false);
        if (fd < 0) {
            *err = errno;
            continue;
        }

#ifdef IPV6_V6ONLY
        /* Use the same dual-stack behaviour on every platform: the IPv4
         * address is bound with its own socket. Where it cannot be set the
         * socket is used as it is. */
        if (ai->ai_family == AF_INET6)
            (void)setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &(int){1}, sizeof(int));
#endif

        bool bound = false;
        socklen_t len = sizeof(address);
        if ((setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &(int){1}, sizeof(int)) == 0) &&
            (bind(fd, (struct sockaddr *)&address, ai->ai_addrlen) == 0)) {
            bound = true;
        }
        if (!bound && same_port && (errno == EADDRINUSE)) {
            close(fd);
            *conflict = true;
            return nlisten;
        }
        if (!bound || (listen(fd, backlog) != 0) ||
            (any_port && !same_port &&
             (getsockname(fd, (struct sockaddr *)&address, &len) != 0)) ||
            (httpd_listen_append(httpd_listen, fd, ai->ai_family) != 0)) {
            *err = errno;
            close(fd);
            continue;
        }

        if (any_port && !same_port) {
            address_port = httpd_address_port(&address);
            if (address_port != NULL)
                port = *address_port;
        }

        nlisten++;
    }

    return nlisten;
}

int httpd_listen_tcp(httpd_listen_t *httpd_listen, const httpd_listen_tcp_t *options)
{
    if ((httpd_listen == NULL) || (options == NULL) || (options->service == NULL)) {
        errno = EINVAL;
        return -1;
    }

    int backlog = options->backlog > 0 ? options->backlog : DEFAULT_BACKLOG;

    struct addrinfo ai_hints = {
        .ai_family = AF_UNSPEC,
        /* Without AI_ADDRCONFIG: it makes the lookup fail in a host that only
         * has the loopback interface configured (e.g. a container). */
        .ai_flags = AI_PASSIVE,
        .ai_protocol = IPPROTO_TCP,
        .ai_socktype = SOCK_STREAM,
    };

    struct addrinfo *ai_list = NULL;
    int status = getaddrinfo(options->node, options->service, &ai_hints, &ai_list);
    if (status != 0) {
        if (status == EAI_MEMORY) {
            errno = ENOMEM;
        } else if (status != EAI_SYSTEM) {
            errno = EADDRNOTAVAIL;
        }
        return -1;
    }

    /* The sockets that httpd_listen already had are not touched. */
    size_t first = httpd_listen->num;
    size_t nlisten = 0;
    int err = EADDRNOTAVAIL;
    for (int attempt = 0; attempt < LISTEN_PORT_ATTEMPTS; attempt++) {
        bool conflict = false;
        nlisten = httpd_listen_tcp_open(httpd_listen, ai_list, backlog, &conflict, &err);
        if (!conflict)
            break;

        /* The port chosen by the system is not free in all the addresses:
         * try again with another one. */
        while (httpd_listen->num > first) {
            httpd_listen->num--;
            close(httpd_listen->fds[httpd_listen->num]);
        }
        nlisten = 0;
        err = EADDRINUSE;
    }

    freeaddrinfo(ai_list);

    if (nlisten == 0) {
        errno = err;
        return -1;
    }

    return 0;
}

int httpd_listen_add_fd(httpd_listen_t *httpd_listen, int fd)
{
    if (httpd_listen == NULL) {
        errno = EINVAL;
        return -1;
    }

    if (fd < 0) {
        errno = EBADF;
        return -1;
    }

    int type = 0;
    socklen_t len = sizeof(type);
    if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) != 0)
        return -1;
    if (type != SOCK_STREAM) {
        errno = EPROTOTYPE;
        return -1;
    }

#ifdef SO_ACCEPTCONN
    int listening = 0;
    len = sizeof(listening);
    if ((getsockopt(fd, SOL_SOCKET, SO_ACCEPTCONN, &listening, &len) == 0) && (listening == 0)) {
        errno = EINVAL;
        return -1;
    }
#endif

    struct sockaddr_storage address = {0};
    len = sizeof(address);
    if (getsockname(fd, (struct sockaddr *)&address, &len) != 0)
        return -1;

    int family = address.ss_family;
    if ((family != AF_INET) && (family != AF_INET6) && (family != AF_UNIX)) {
        errno = EAFNOSUPPORT;
        return -1;
    }

    return httpd_listen_append(httpd_listen, fd, family);
}

size_t httpd_listen_num(const httpd_listen_t *httpd_listen)
{
    return httpd_listen != NULL ? httpd_listen->num : 0;
}

int httpd_listen_address(const httpd_listen_t *httpd_listen, size_t index,
                         struct sockaddr *address, socklen_t *address_len)
{
    if ((httpd_listen == NULL) || (address == NULL) || (address_len == NULL) ||
        (index >= httpd_listen->num)) {
        errno = EINVAL;
        return -1;
    }

    return getsockname(httpd_listen->fds[index], address, address_len) != 0 ? -1 : 0;
}

void httpd_stop(httpd_t *httpd)
{
    if (httpd == NULL)
        return;

    /* It can be called from a signal handler: keep the errno of the
     * interrupted code. */
    int saved_errno = errno;

    httpd->stop = true;

    /* Wake up poll(). If the pipe is full there is already a wake up pending. */
    ssize_t status = write(httpd->wake_fds[1], "", 1);
    (void)status;

    errno = saved_errno;
}

void httpd_free(httpd_t *httpd)
{
    if (httpd == NULL)
        return;

    /* Client slots are sparse in [first_client, npfds); listener fds are
     * owned and closed by httpd_listen_free. */
    if (httpd->clients != NULL) {
        for (size_t i = httpd->first_client; i < httpd->npfds; i++) {
            if (httpd->clients[i] == NULL)
                continue;
            if (httpd->clients[i]->fd >= 0)
                close(httpd->clients[i]->fd);
            httpd_client_free(httpd->clients[i]);
        }
    }
    free(httpd->clients);

    free(httpd->pfds);
    free(httpd->families);

    close(httpd->wake_fds[0]);
    close(httpd->wake_fds[1]);

    free(httpd);
}

httpd_t *httpd_init(httpd_listen_t *httpd_listen, const httpd_config_t *config)
{
    if ((httpd_listen == NULL) || (httpd_listen->num == 0)) {
        errno = EINVAL;
        return NULL;
    }

    httpd_t *httpd = calloc(1, sizeof(*httpd));
    if (httpd == NULL) {
        errno = ENOMEM;
        return NULL;
    }

    if (config != NULL)
        httpd->config = *config;
    if (httpd->config.max_clients == 0)
        httpd->config.max_clients = DEFAULT_MAX_CLIENTS;
    if (httpd->config.max_clients > LIMIT_MAX_CLIENTS)
        httpd->config.max_clients = LIMIT_MAX_CLIENTS;
    if (httpd->config.max_request_size == 0)
        httpd->config.max_request_size = DEFAULT_MAX_REQUEST_SIZE;
    if (httpd->config.max_request_size > LIMIT_MAX_REQUEST_SIZE)
        httpd->config.max_request_size = LIMIT_MAX_REQUEST_SIZE;
    if (httpd->config.max_body_size == 0)
        httpd->config.max_body_size = DEFAULT_MAX_BODY_SIZE;
    if (httpd->config.max_body_size > LIMIT_MAX_BODY_SIZE)
        httpd->config.max_body_size = LIMIT_MAX_BODY_SIZE;
    if (httpd->config.head_timeout == 0)
        httpd->config.head_timeout = DEFAULT_HEAD_TIMEOUT;
    if (httpd->config.head_timeout > LIMIT_MAX_TIMEOUT)
        httpd->config.head_timeout = LIMIT_MAX_TIMEOUT;
    if (httpd->config.body_timeout == 0)
        httpd->config.body_timeout = DEFAULT_BODY_TIMEOUT;
    if (httpd->config.body_timeout > LIMIT_MAX_TIMEOUT)
        httpd->config.body_timeout = LIMIT_MAX_TIMEOUT;
    if (httpd->config.response_timeout == 0)
        httpd->config.response_timeout = DEFAULT_RESPONSE_TIMEOUT;
    if (httpd->config.response_timeout > LIMIT_MAX_TIMEOUT)
        httpd->config.response_timeout = LIMIT_MAX_TIMEOUT;
    if (httpd->config.linger_timeout == 0)
        httpd->config.linger_timeout = DEFAULT_LINGER_TIMEOUT;
    if (httpd->config.linger_timeout > LIMIT_MAX_TIMEOUT)
        httpd->config.linger_timeout = LIMIT_MAX_TIMEOUT;
    if (httpd->config.max_accept == 0)
        httpd->config.max_accept = DEFAULT_MAX_ACCEPT;
    if (httpd->config.min_rate == 0)
        httpd->config.min_rate = DEFAULT_MIN_RATE;
    if (httpd->config.keepalive_timeout == 0)
        httpd->config.keepalive_timeout = DEFAULT_KEEPALIVE_TIMEOUT;
    if (httpd->config.keepalive_timeout > LIMIT_MAX_TIMEOUT)
        httpd->config.keepalive_timeout = LIMIT_MAX_TIMEOUT;
    if (httpd->config.keepalive_max_requests == 0)
        httpd->config.keepalive_max_requests = DEFAULT_KEEPALIVE_MAX_REQUESTS;

    httpd->listeners = httpd_listen->num;
    httpd->first_client = httpd->listeners + 1;
    httpd->max_clients = httpd->config.max_clients;
    httpd->npfds = httpd->first_client + httpd->max_clients;

    if (httpd_pipe(httpd->wake_fds) != 0) {
        int err = errno;
        free(httpd);
        errno = err;
        return NULL;
    }

    httpd->pfds = calloc(httpd->npfds, sizeof(httpd->pfds[0]));
    httpd->clients = calloc(httpd->npfds, sizeof(httpd->clients[0]));
    httpd->families = calloc(httpd->listeners, sizeof(httpd->families[0]));
    if ((httpd->pfds == NULL) || (httpd->clients == NULL) || (httpd->families == NULL)) {
        httpd_free(httpd);
        errno = ENOMEM;
        return NULL;
    }

    for (size_t i = 0; i < httpd->listeners; i++) {
        httpd->pfds[i].fd = httpd_listen->fds[i];
        httpd->pfds[i].events = POLLIN;
        httpd->families[i] = httpd_listen->families[i];
    }

    httpd->pfds[httpd->listeners].fd = httpd->wake_fds[0];
    httpd->pfds[httpd->listeners].events = POLLIN;

    for (size_t i = httpd->first_client; i < httpd->npfds; i++)
        httpd->pfds[i].fd = -1;

    return httpd;
}
