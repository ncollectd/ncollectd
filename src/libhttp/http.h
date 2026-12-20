/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <sys/types.h>

#include "libhttp/header.h"
#include "libutils/time.h"

typedef enum {
    HTTP_METHOD_UNKNOWN,
    HTTP_METHOD_GET,
    HTTP_METHOD_PUT,
    HTTP_METHOD_POST,
    HTTP_METHOD_HEAD,
    HTTP_METHOD_PATCH,
    HTTP_METHOD_TRACE,
    HTTP_METHOD_DELETE,
    HTTP_METHOD_OPTIONS,
    HTTP_METHOD_CONNECT
} http_method_t;

typedef enum {
    HTTP_VERSION_UNKNOWN,
    HTTP_VERSION_1_0,
    HTTP_VERSION_1_1
} http_version_t;

/* The callbacks of the client and of the server get the pointer that they were registered with
 * (user_data) as their last argument. */

/* Callback that frees data given to the library, e.g. free(). */
typedef void (*http_free_cb_t)(void *data);

/* Callback that generates the content of a request, see content_cb in http_request_t. It stores
 * up to size bytes in buf and returns their number; it returns 0 at the end of the content or -1
 * on error, in which case the request fails with HTTP_ERROR_ABORTED. */
typedef ssize_t (*http_content_cb_t)(char *buf, size_t size, void *user_data);

/* A request to send. Everything belongs to the caller and it is only read. */
typedef struct {
    http_method_t method;
    /* The request target, e.g. "/path?query": the server splits it into the path and the query
     * of httpd_request_t. */
    const char *target;
    http_version_t version;
    /* The Content-Length header is generated from content_length and the Host header from the
     * host of the client if it is not here, see http_client_config_t. */
    http_header_view_t headers;
    const void *content;
    size_t content_length;
    /* If it is not NULL the content of the request is not in content, which must be NULL: it is
     * generated in pieces by this callback, called with content_data, for a content of unknown
     * size or too large to be in memory. It is sent with the chunked transfer coding, which
     * needs a HTTP/1.1 request. */
    http_content_cb_t content_cb;
    void *content_data;
} http_request_t;

/* A response received. It starts zero initialized and it is freed with http_response_reset(). */
typedef struct {
    http_version_t version;
    int status_code;                /* status code as received, e.g. 404 */
    http_header_set_t headers;
    /* The content is NULL if there is none, otherwise it is allocated and followed by a '\0'
     * that is not included in content_length. */
    void *content;
    size_t content_length;
} http_response_t;

/* Returns the reason phrase of a status code (e.g. "Not Found" for 404).
 * For codes without a standard phrase it returns the name of their class,
 * or NULL if status_code is not a valid status code (100-599). */
const char *http_status_reason(int status_code);

/* Returns the name of a method (e.g. "GET") or NULL if it is not valid. */
const char *http_method_str(http_method_t method);

/* Returns the name of a version (e.g. "HTTP/1.1") or NULL if it is not valid. */
const char *http_version_str(http_version_t version);

/* Frees the headers and the content of a response and sets its fields to
 * zero, so it can be used for another response. */
void http_response_reset(http_response_t *response);

/* Takes the content out of a response: returns it, with its length in content_length if it is
 * not NULL, and leaves the response without content. It belongs to the caller, which frees it
 * with free(); the rest of the response is still freed with http_response_reset(). Returns NULL
 * if the response has no content. */
void *http_response_take_content(http_response_t *response, size_t *content_length);

/* Result of the functions of the client. */
typedef enum {
    HTTP_OK = 0,
    /* The timeout of the client expired. */
    HTTP_ERROR_TIMEOUT,
    /* The request is not valid and nothing was sent: the method (CONNECT is not supported by the
     * client), the version, the target or a header, more than one Host header, a content_length
     * without content, or a content_cb with content or in a request that is not HTTP/1.1. */
    HTTP_ERROR_INVALID_REQUEST,
    /* The response is not valid HTTP. */
    HTTP_ERROR_INVALID_RESPONSE,
    /* The headers of the response are too long (64 KiB) or too many (64), or its content is
     * larger than max_content_length. */
    HTTP_ERROR_TOO_LARGE,
    /* The server closed the connection before the end of the response. */
    HTTP_ERROR_CLOSED,
    /* Nothing was sent: the connection given to http_client_init() cannot be used for another
     * request, see http_client_is_open(). */
    HTTP_ERROR_NOT_CONNECTED,
    HTTP_ERROR_NO_MEMORY,
    /* Any other error of the socket, also while connecting (e.g. ECONNREFUSED): see
     * http_client_errno(). */
    HTTP_ERROR_SOCKET,
    /* The name of the server could not be resolved, see http_client_init_tcp() and
     * http_client_errno(). */
    HTTP_ERROR_RESOLVE,
    /* A callback of the caller failed: content_cb of the request or the callback of
     * http_client_fetch_stream(). */
    HTTP_ERROR_ABORTED
} http_error_t;

/* Returns a description of an error, which is never NULL. For HTTP_ERROR_SOCKET and
 * HTTP_ERROR_RESOLVE it does not tell the error of the system, see http_client_errno(). */
const char *http_strerror(http_error_t error);

/* Options of a client. A field with the value 0 has its default value, so a zero initialized
 * http_client_config_t is the default configuration. */
typedef struct {
    /* Value of the Host header of the requests that do not have one. It is copied. The default
     * is the server of http_client_init_tcp() (with its port, if it is not 80) and "localhost"
     * for the other clients. */
    const char *host;
    /* Maximum time for a request and its response (default: no limit). It is a deadline for
     * the whole http_client_fetch(), which is not extended when data arrives. It includes the
     * time to connect, when the client does it. */
    cdtime_t timeout;
    /* Maximum time to connect to one address of the server, for the clients that connect
     * (default: no limit other than timeout). A server can have several addresses: with this
     * limit one that does not answer leaves time for the next ones. */
    cdtime_t connect_timeout;
    /* Maximum size of the content of a response (default: 64 MiB), SIZE_MAX for no limit. A
     * response with a larger content is an error (HTTP_ERROR_TOO_LARGE). */
    size_t max_content_length;
} http_client_config_t;

struct http_client_s;
typedef struct http_client_s http_client_t;

/* Creates a client for a connection that is already open: fd is a stream socket connected to
 * the server, blocking or non-blocking. The client does not own it: the caller closes it after
 * http_client_free(). config is copied, if it is NULL the default configuration is used. In the
 * systems without MSG_NOSIGNAL the SO_NOSIGPIPE option of the socket is set. Returns NULL if
 * there is no memory. */
http_client_t *http_client_init(int fd, const http_client_config_t *config);

/* Creates a client that connects to the unix socket of path. It does not connect here: the
 * connection is opened by http_client_fetch() when there is none, so its errors are the ones of
 * that function, and it belongs to the client, which closes it. The connection is kept between
 * the requests while the server allows it, and a new one is opened when it does not: such a
 * client can always be used for another request, also after an error. path and config are
 * copied. Returns NULL if there is no memory or if path is too long for the address of a
 * socket. */
http_client_t *http_client_init_unix(const char *path, const http_client_config_t *config);

/* The same for a TCP server: node is its name or its address and service is its port or the name
 * of a service, "80" if it is NULL. The addresses of the name are tried in order until one
 * accepts the connection. The time to resolve the name is not limited by the timeouts. It also
 * returns NULL if node is empty or it cannot be sent in a Host header, or if service is not a
 * port (1-65535) nor the name of a service known by the system. */
http_client_t *http_client_init_tcp(const char *node, const char *service,
                                    const http_client_config_t *config);

/* Frees the client and closes its connection if it was opened by the client. */
void http_client_free(http_client_t *client);

/* Sends a request and reads its response into a http_response_t, which must be zero initialized
 * or hold a previous response, which is freed first. On success (HTTP_OK) the response must be
 * freed with http_response_reset(); on error it is left empty.
 * The content of the response is delimited as the method of the request and the response say:
 * Content-Length, chunked or the end of the connection, and none in the response to HEAD. The
 * lines of a folded header are joined with a space and the interim responses (1xx) are skipped.
 *
 * The connection can be used for several requests, one after another, while the server keeps it
 * open, see http_client_is_open(). The server can also close a connection that is waiting for a
 * request at any time: in that case the next request fails with HTTP_ERROR_CLOSED, or with
 * HTTP_ERROR_SOCKET, and it can be sent again in a new connection if that is safe for the
 * method. A client that connects (http_client_init_unix() or http_client_init_tcp()) does that
 * by itself: when a connection that was waiting fails before any byte of the response, the
 * request is sent once more in a new connection if its method is idempotent (GET, HEAD, PUT,
 * DELETE, OPTIONS or TRACE) and it has no content_cb, whose content cannot be generated again. */
http_error_t http_client_fetch(http_client_t *client, const http_request_t *request,
                               http_response_t *response);

/* Callback that receives the content of a response, see http_client_fetch_stream(): size bytes
 * of buf, which is only valid during the call. response has the status code and the headers,
 * e.g. to handle the content of an error in another way. It returns 0 to go on or another value
 * to stop, in which case the request fails with HTTP_ERROR_ABORTED. */
typedef int (*http_sink_cb_t)(const http_response_t *response, const void *buf, size_t size,
                              void *user_data);

/* Like http_client_fetch(), for a content of unknown size or too large to be in memory: the
 * content of the response is not stored in the response, it is given in pieces to sink_cb,
 * called with user_data, as it is received. max_content_length does not apply. On success the
 * response has the status code and the headers, and no content. On error the callback may have
 * been called with a part of the content. */
http_error_t http_client_fetch_stream(http_client_t *client, const http_request_t *request,
                                      http_response_t *response, http_sink_cb_t sink_cb,
                                      void *user_data);

/* Returns the error of the system if the last request of the client failed with
 * HTTP_ERROR_SOCKET (the errno of the socket, see strerror()) or with HTTP_ERROR_RESOLVE (the
 * error of getaddrinfo(), see gai_strerror()), otherwise 0. */
int http_client_errno(const http_client_t *client);

/* Returns true if the connection can be used for another request. It is false after a response
 * that ends the connection: one with "Connection: close", to a request with that header, of
 * HTTP/1.0 without "Connection: keep-alive", delimited by the end of the connection, with both
 * the Transfer-Encoding and the Content-Length headers, followed by data that is not part of it
 * or received before the whole request was sent. It is also false
 * after an error other than HTTP_ERROR_INVALID_REQUEST. Then http_client_fetch() fails with
 * HTTP_ERROR_NOT_CONNECTED: the client must be freed and created again with a new connection. For a
 * client that connects it only tells if it has a connection that is waiting for a request: the
 * next request opens one if it is false. */
bool http_client_is_open(const http_client_t *client);
