// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* posix_openpt() */
#endif

#include "ncollectd.h"
#include "libutils/common.h"
#include "libutils/socket.h"
#include "libutils/buf.h"
#include "libhttp/httpd.h"
#include "libhttp/parser.h"
#include "libtest/testing.h"

#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/* Larger than the socket buffers, so it cannot be sent in one write. */
#define BIG_RESPONSE_SIZE (32 * 1024 * 1024)

/* Most of the tests read a response until the server closes the connection:
 * their servers do not keep the connections open. */
static const httpd_config_t http_test_close_config = { .keepalive_max_requests = 1 };

static httpd_listen_t *httpd_listen;
static httpd_t *httpd;
static pthread_t httpd_listen_thread = (pthread_t)0;
static int httpd_port;

/* If it is not NULL the server compares the request received with this
 * request, otherwise the server sends back a description of the request. */
static http_request_t *current_http_request;

/* Content of the requests with a body: binary data that is generated at the start of main(),
 * see http_test_body_init(). */
static unsigned char body[9216];
static size_t body_size = STATIC_ARRAY_SIZE(body);

/* Fills the body with pseudorandom bytes, which include the '\0' and the characters of the
 * protocol (CR, LF). The sequence (xorshift32) is always the same, so a failure can be
 * reproduced. */
static void http_test_body_init(void)
{
    uint32_t state = 2463534242U;

    for (size_t i = 0; i < body_size; i++) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        body[i] = (unsigned char)(state >> 24);
    }
}

static bool http_request_cmp(http_request_t *rq,
                            http_version_t http_version, http_method_t http_method,
                            const char *path, size_t path_len,
                            void *content, size_t content_length)
{
    if (rq->version != http_version)
        return false;

    if (rq->method != http_method)
        return false;

    size_t len = strlen(rq->target);
    if (len != path_len)
        return false;

    if (strncmp(rq->target, path, path_len) != 0)
        return false;

    if (rq->content_length != content_length)
        return false;

    if (rq->content_length != 0) {
        if (memcmp(rq->content, content, content_length) != 0)
            return false;
    }

    return true;
}

/* Number of contents given with httpd_response_take() that the server has
 * freed. */
static atomic_int http_take_freed;

static void http_take_free(void *content)
{
    free(content);
    atomic_fetch_add(&http_take_freed, 1);
}

/* Responses with httpd_response_take(): the content is allocated here and
 * freed by the server with http_take_free(). */
static int httpd_request_take(httpd_request_t *request, const char *path)
{
    if (strcmp(path, "/take/static") == 0) {
        /* a content that is not freed */
        static char content[] = "static";
        return httpd_response_take(request, 200, NULL, content, strlen(content), NULL);
    }

    size_t size = strcmp(path, "/take/big") == 0 ? BIG_RESPONSE_SIZE : 5;
    char *content = malloc(size);
    if (content == NULL)
        return -1;
    memset(content, 'y', size);
    if (size == 5)
        memcpy(content, "taken", 5);

    int status_code = 200;
    if (strcmp(path, "/take/none") == 0) {
        status_code = 204;
    } else if (strcmp(path, "/take/error") == 0) {
        /* a call that fails does not take the content: it can be used in
         * another call */
        int freed = atomic_load(&http_take_freed);
        if ((httpd_response_take(request, 99, NULL, content, size, http_take_free) == 0) ||
            (atomic_load(&http_take_freed) != freed)) {
            return -1;
        }
    }

    int status = httpd_response_take(request, status_code, NULL, content, size, http_take_free);
    if (status != 0)
        free(content);
    return status;
}

/* Handles a request. If it returns without a response (e.g. on error) the
 * server sends a 500 response. */
static int httpd_request_handle(httpd_request_t *request,
                                http_version_t http_version, http_method_t http_method,
                                char *path, size_t path_len, const http_header_set_t *headers,
                                void *content, size_t content_length)
{
    /* the path is a string */
    if (strlen(path) != path_len)
        return httpd_response(request, 500, NULL, NULL, 0);

    if (current_http_request != NULL) {
        bool status = http_request_cmp(current_http_request, http_version, http_method,
                                       path, path_len, content, content_length);
        return httpd_response(request,
                              status ? 200 : 500, NULL, NULL, 0);
    }

    if ((path_len == 4) && (memcmp(path, "/big", 4) == 0)) {
        char *big = malloc(BIG_RESPONSE_SIZE);
        if (big == NULL)
            return httpd_response(request, 500, NULL, NULL, 0);
        memset(big, 'x', BIG_RESPONSE_SIZE);
        int status = httpd_response(request, 200, NULL,
                                    big, BIG_RESPONSE_SIZE);
        free(big);
        return status;
    }

    /* a slow request: the client can send more data before the response */
    if ((path_len == 6) && (memcmp(path, "/sleep", 6) == 0)) {
        usleep(100000);
        return httpd_response(request, 200, NULL, "slept", strlen("slept"));
    }

    /* a request slower than the timeouts of server_slow_callback */
    if ((path_len == 4) && (memcmp(path, "/nap", 4) == 0)) {
        usleep(500000);
        return httpd_response(request, 200, NULL, "slept", strlen("slept"));
    }

    if ((path_len == 7) && (memcmp(path, "/teapot", 7) == 0)) {
        /* an invalid status code is rejected */
        if (httpd_response(request, 99, NULL, NULL, 0) == 0)
            return -1;
        if (httpd_response(request, 600, NULL, NULL, 0) == 0)
            return -1;
        /* an interim status code cannot be the response of a request */
        if (httpd_response(request, 100, NULL, NULL, 0) == 0)
            return -1;
        /* a content length without content */
        if (httpd_response(request, 200, NULL, NULL, 6) == 0)
            return -1;
        return httpd_response(request, 418, NULL, "teapot", strlen("teapot"));
    }

    if ((path_len > 6) && (memcmp(path, "/take/", 6) == 0))
        return httpd_request_take(request, path);

    /* responses that cannot have content: it is not sent */
    if ((path_len == 10) && (memcmp(path, "/nocontent", 10) == 0))
        return httpd_response(request, 204, NULL, "content", strlen("content"));
    if ((path_len == 6) && (memcmp(path, "/reset", 6) == 0))
        return httpd_response(request, 205, NULL, "content", strlen("content"));
    if ((path_len == 12) && (memcmp(path, "/notmodified", 12) == 0))
        return httpd_response(request, 304, NULL, "content", strlen("content"));

    if ((path_len == 8) && (memcmp(path, "/missing", 8) == 0))
        return httpd_response(request, 404, NULL,
                              "not found", strlen("not found"));

    /* Describe the request in the content of the response. */
    const char *method = http_method_str(http_method);
    buf_t buf = BUF_CREATE;
    int status = 0;
    status |= buf_put(&buf, "method=", strlen("method="));
    status |= buf_put(&buf, method, strlen(method));
    status |= buf_put(&buf, " path=", strlen(" path="));
    status |= buf_put(&buf, path, path_len > 64 ? 64 : path_len);
    status |= buf_put(&buf, " length=", strlen(" length="));
    status |= buf_putitoa(&buf, (int64_t)content_length);
    status |= buf_putchar(&buf, '\n');
    for (size_t i = 0; i < headers->num; i++) {
        const char *name = headers->ptr[i].name;
        status |= buf_put(&buf, name, strlen(name));
        status |= buf_put(&buf, ": ", 2);
        status |= buf_put(&buf, headers->ptr[i].value, strlen(headers->ptr[i].value));
        status |= buf_putchar(&buf, '\n');
    }
    if ((content != NULL) && (content_length <= 64)) {
        status |= buf_put(&buf, "content=", strlen("content="));
        status |= buf_put(&buf, content, content_length);
        status |= buf_putchar(&buf, '\n');
    }

    http_header_t rheaders[] = {
        { .name = "Content-Type", .value = "text/plain" },
        { .name = "X-Test", .value = "one" },
        { .name = "X-Test", .value = "two" },
    };
    http_header_view_t rheader_set = HTTP_HEADER_VIEW(rheaders);

    if (status == 0)
        status = httpd_response(request, 200, &rheader_set,
                                buf.ptr, buf_len(&buf));
    buf_destroy(&buf);
    return status;
}

static void httpd_request(httpd_request_t *request, __attribute__((unused)) void *user_data)
{
    /* The handler works with the request target: the path and the query. */
    char *target = request->path;
    char *joined = NULL;
    if (request->query != NULL) {
        size_t size = strlen(request->path) + strlen(request->query) + 2;
        joined = malloc(size);
        if (joined == NULL)
            return;
        ssnprintf(joined, size, "%s?%s", request->path, request->query);
        target = joined;
    }

    (void)httpd_request_handle(request, request->version, request->method, target,
                               strlen(target), request->headers, request->content,
                               request->content_length);
    free(joined);
}

/* Creates a server with the callback of the requests, which is part of its
 * configuration. */
static httpd_t *http_test_init(httpd_listen_t *listen, const httpd_config_t *config,
                               httpd_request_cb_t request_cb, void *user_data)
{
    httpd_config_t copy = {0};
    if (config != NULL)
        copy = *config;
    copy.request_cb = request_cb;
    copy.request_data = user_data;

    return httpd_init(listen, &copy);
}

static void *httpd_server(__attribute__((unused)) void *arg)
{
    httpd_loop(httpd);
    return NULL;
}

/* Opens a listen socket in a port chosen by the system, to avoid conflicts
 * with other tests running in parallel. Returns the port or -1. */
static int http_test_listen(httpd_listen_t *listen, int backlog)
{
    size_t num = httpd_listen_num(listen);

    httpd_listen_tcp_t options = { .node = "127.0.0.1", .service = "0", .backlog = backlog };
    if (httpd_listen_tcp(listen, &options) != 0)
        return -1;

    if (httpd_listen_num(listen) != num + 1)
        return -1;

    struct sockaddr_in sa = {0};
    socklen_t sa_len = sizeof(sa);
    if ((httpd_listen_address(listen, num, (struct sockaddr *)&sa, &sa_len) != 0) ||
        (sa.sin_family != AF_INET))
        return -1;

    return ntohs(sa.sin_port);
}

static int http_test_listen_unix(httpd_listen_t *listen, const char *path, mode_t perms,
                                 bool remove_stale)
{
    httpd_listen_unix_t options = {
        .path = path,
        .backlog = 8,
        .perms = perms,
        .remove_stale = remove_stale,
    };

    return httpd_listen_unix(listen, &options);
}

static int http_server_init(void)
{
    httpd_listen = httpd_listen_init();
    if (httpd_listen == NULL)
        return -1;

    httpd_port = http_test_listen(httpd_listen, 128);
    if (httpd_port <= 0)
        return -1;

    httpd = http_test_init(httpd_listen, &http_test_close_config, httpd_request, NULL);
    if (httpd == NULL)
        return -1;

    if (pthread_create(&httpd_listen_thread, NULL, httpd_server, NULL) != 0)
        return -1;

    return 0;
}

/* Result of the last request of the helpers of the client. */
static http_error_t http_test_error;
/* max_content_length of the clients of the helpers: 0 is the default. */
static size_t http_test_max_content;

/* Sends a request with a client of its own in a connection that is already
 * open, which is not closed. The timeout is in milliseconds, 0 for no
 * limit. Returns 0 on success or -1 on error, which is stored in
 * http_test_error. */
static int http_test_client_fetch(int fd, const http_request_t *request,
                                  http_response_t *response, int timeout)
{
    http_client_config_t config = {
        .timeout = MS_TO_CDTIME_T(timeout),
        .max_content_length = http_test_max_content,
    };

    http_client_t *client = http_client_init(fd, &config);
    if (client == NULL) {
        http_test_error = HTTP_ERROR_NO_MEMORY;
        return -1;
    }

    http_test_error = http_client_fetch(client, request, response);
    http_client_free(client);

    return http_test_error == HTTP_OK ? 0 : -1;
}

static int http_test_client_get(int fd, http_response_t *response, int timeout)
{
    http_request_t request = {
        .method = HTTP_METHOD_GET,
        .target = "/",
        .version = HTTP_VERSION_1_1,
    };

    return http_test_client_fetch(fd, &request, response, timeout);
}

/* A fake server reads the request before sending its response: closing a
 * connection with data that has not been read resets it. */
static void http_fake_read_request(int fd)
{
    char request[1024];
    struct pollfd pfd = {.fd = fd, .events = POLLIN};
    if (poll(&pfd, 1, 5000) > 0)
        (void)recv(fd, request, sizeof(request), 0);
}

static int http_test_fetch(http_method_t method, char *path, void *data, size_t data_size,
                           http_request_t *expect, http_response_t *response)
{
    http_header_t headers[] = {
        { .name = "Host", .value = "localhost" },
        { .name = "X-Request", .value = "test" },
    };
    http_request_t request = {
        .method = method,
        .target = path,
        .version = HTTP_VERSION_1_1,
        .headers.num = STATIC_ARRAY_SIZE(headers),
        .headers.ptr = headers,
        .content_length = data_size,
        .content = data,
    };

    int fd = socket_connect_tcp("127.0.0.1", httpd_port, 0, 0);
    if (fd < 0)
        return -1;

    if (expect != NULL)
        *expect = request;
    current_http_request = expect;
    int status = http_test_client_fetch(fd, &request, response, 5000);
    current_http_request = NULL;

    close(fd);

    return status;
}

static int http_test_get(char *path)
{
    http_request_t expect = {0};
    http_response_t response = {0};

    int status = http_test_fetch(HTTP_METHOD_GET, path, NULL, 0, &expect, &response);
    int status_code = response.status_code;
    http_response_reset(&response);
    if (status != 0)
        return -1;

    return status_code == 200 ? 0 : -1;
}

static int http_test_post(char *path, void *data, size_t data_size)
{
    http_request_t expect = {0};
    http_response_t response = {0};

    int status = http_test_fetch(HTTP_METHOD_POST, path, data, data_size, &expect, &response);
    int status_code = response.status_code;
    http_response_reset(&response);
    if (status != 0)
        return -1;

    return status_code == 200 ? 0 : -1;
}

/* Sends raw data to the server and reads the response until the server
 * closes the connection. Returns the size of the response or -1. */
static ssize_t http_raw(const char *request, size_t request_len, char *response, size_t size)
{
    int fd = socket_connect_tcp("127.0.0.1", httpd_port, 0, 0);
    if (fd < 0)
        return -1;

    if (swrite(fd, request, request_len) != 0) {
        close(fd);
        return -1;
    }

    size_t len = 0;
    while (len < size - 1) {
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        if (poll(&pfd, 1, 5000) <= 0)
            break;
        ssize_t rsize = read(fd, response + len, size - 1 - len);
        if (rsize <= 0)
            break;
        len += (size_t)rsize;
    }
    response[len] = '\0';

    close(fd);

    return (ssize_t)len;
}

/* Returns the status code of the response to a raw request. */
static int http_raw_status(const char *request)
{
    char response[1024];

    if (http_raw(request, strlen(request), response, sizeof(response)) < 12)
        return -1;

    if (strncmp(response, "HTTP/1.1 ", strlen("HTTP/1.1 ")) != 0)
        return -1;

    return atoi(response + strlen("HTTP/1.1 "));
}

/* Sends a request to a slow path of the server and, before the response,
 * some data after the request, which the server never reads. Returns how
 * the connection ends after the whole response: 0 if the server closes it
 * or the errno of the read (e.g. ECONNRESET). */
static int http_raw_trailing(const char *request, const char *trailing, size_t *response_len)
{
    int fd = socket_connect_tcp("127.0.0.1", httpd_port, 0, 0);
    if (fd < 0)
        return -1;

    *response_len = 0;

    if (swrite(fd, request, strlen(request)) != 0) {
        close(fd);
        return -1;
    }
    usleep(30000);
    if (swrite(fd, trailing, strlen(trailing)) != 0) {
        close(fd);
        return -1;
    }

    int end = -1;
    while (true) {
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        if (poll(&pfd, 1, 5000) <= 0)
            break;
        char buffer[1024];
        ssize_t rsize = read(fd, buffer, sizeof(buffer));
        if (rsize > 0) {
            *response_len += (size_t)rsize;
            continue;
        }
        end = rsize == 0 ? 0 : errno;
        break;
    }

    close(fd);

    return end;
}

typedef struct {
    int fd;
    int count;
    useconds_t interval;
} http_drip_t;

/* Fake server that sends a response very slowly: a byte every interval. */
static void *http_drip_thread(void *arg)
{
    http_drip_t *drip = arg;

    http_fake_read_request(drip->fd);

    char head[64];
    int len = ssnprintf(head, sizeof(head), "HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n",
                                            drip->count);
    if (swrite(drip->fd, head, (size_t)len) != 0)
        return NULL;

    for (int i = 0; i < drip->count; i++) {
        if (send(drip->fd, "x", 1, MSG_NOSIGNAL) != 1)
            break;
        usleep(drip->interval);
    }

    return NULL;
}

/* Reads the response of a fake server to a GET request. If close_server is
 * false the connection is kept open after sending the response. */
static int http_test_response(const char *data, bool close_server, http_response_t *response)
{
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0)
        return -1;

    if (swrite(fds[1], data, strlen(data)) != 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }

    if (close_server)
        close(fds[1]);

    int status = http_test_client_get(fds[0], response, 500);

    if (!close_server)
        close(fds[1]);
    close(fds[0]);

    return status;
}

DEF_TEST(success)
{
    EXPECT_EQ_INT(0, http_test_get("/path/to/test"));
    EXPECT_EQ_INT(0, http_test_post("/path/to/test", NULL, 0));
    EXPECT_EQ_INT(0, http_test_post("/path/to/test", body, body_size > 1024 ? 1024 : body_size));
    EXPECT_EQ_INT(0, http_test_post("/path/to/test", body, body_size > 4096 ? 4096 : body_size));
    EXPECT_EQ_INT(0, http_test_post("/path/to/test", body, body_size));

    /* A request line longer than the read buffer. */
    char path[6000];
    memset(path, 'a', sizeof(path));
    path[0] = '/';
    path[sizeof(path) - 1] = '\0';
    EXPECT_EQ_INT(0, http_test_get(path));

    return 0;
}

DEF_TEST(method)
{
    for (http_method_t method = HTTP_METHOD_GET; method <= HTTP_METHOD_CONNECT; method++) {
        const char *smethod = http_method_str(method);
        CHECK_NOT_NULL(smethod);

        char buf[64];
        ssnprintf(buf, sizeof(buf), "%s / HTTP/1.1\r\n\r\n", smethod);

        http_parse_header_t headers[4];
        http_parse_request_t request = {0};
        request.headers = headers;
        request.num_headers = STATIC_ARRAY_SIZE(headers);
        EXPECT_EQ_INT((int)strlen(buf), http_parse_request(&request, buf, strlen(buf), 0));
        EXPECT_EQ_INT(method, request.http_method);
    }

    return 0;
}

static int parse_request(const char *buf, http_parse_request_t *request,
                         http_parse_header_t *headers, size_t num_headers)
{
    memset(request, 0, sizeof(*request));
    request->headers = headers;
    request->num_headers = num_headers;
    return http_parse_request(request, buf, strlen(buf), 0);
}

DEF_TEST(parse_request)
{
    http_parse_header_t headers[4];
    http_parse_request_t request;

    const char *buf = "GET /path?a=b HTTP/1.1\r\nHost: example.com\r\nX-Other:  value \t\r\n\r\nrest";
    EXPECT_EQ_INT((int)strlen(buf) - 4, parse_request(buf, &request, headers, 4));
    EXPECT_EQ_INT(HTTP_METHOD_GET, request.http_method);
    EXPECT_EQ_INT(HTTP_VERSION_1_1, request.http_version);
    EXPECT_EQ_INT(9, (int)request.path_len);
    OK(memcmp(buf + request.path_offset, "/path?a=b", 9) == 0);
    EXPECT_EQ_INT(2, (int)request.num_headers);
    EXPECT_EQ_INT(4, (int)headers[0].name_len);
    OK(memcmp(buf + headers[0].name_offset, "Host", 4) == 0);
    EXPECT_EQ_INT(11, (int)headers[0].value_len);
    OK(memcmp(buf + headers[0].value_offset, "example.com", 11) == 0);
    EXPECT_EQ_INT(7, (int)headers[1].name_len);
    OK(memcmp(buf + headers[1].name_offset, "X-Other", 7) == 0);
    /* leading and trailing whitespace is removed from the value */
    EXPECT_EQ_INT(5, (int)headers[1].value_len);
    OK(memcmp(buf + headers[1].value_offset, "value", 5) == 0);

    /* header names are case insensitive */
    OK(http_header_name_is("content-length", 14, "Content-Length"));
    OK(http_header_name_is("CONTENT-LENGTH", 14, "Content-Length"));
    OK(!http_header_name_is("Content-Lengt", 13, "Content-Length"));
    OK(!http_header_name_is("Content-Length", 13, "Content-Length"));
    OK(!http_header_name_is(NULL, 0, "Content-Length"));

    /* HTTP/1.0 and line terminators without CR */
    EXPECT_EQ_INT(24, parse_request("GET / HTTP/1.0\nHost: a\n\n", &request, headers, 4));
    EXPECT_EQ_INT(HTTP_VERSION_1_0, request.http_version);
    EXPECT_EQ_INT(1, (int)request.num_headers);

    /* unknown minor version and unknown method are reported, not rejected */
    OK(parse_request("GET / HTTP/1.2\r\n\r\n", &request, headers, 4) > 0);
    EXPECT_EQ_INT(HTTP_VERSION_UNKNOWN, request.http_version);
    OK(parse_request("PROPFIND / HTTP/1.1\r\n\r\n", &request, headers, 4) > 0);
    EXPECT_EQ_INT(HTTP_METHOD_UNKNOWN, request.http_method);

    /* obsolete line folding is reported as a header without name */
    OK(parse_request("GET / HTTP/1.1\r\nX-A: 1\r\n 2\r\n\r\n", &request, headers, 4) > 0);
    EXPECT_EQ_INT(2, (int)request.num_headers);
    OK(headers[1].name == NULL);

    /* incomplete requests */
    EXPECT_EQ_INT(-2, parse_request("", &request, headers, 4));
    EXPECT_EQ_INT(-2, parse_request("GET", &request, headers, 4));
    EXPECT_EQ_INT(-2, parse_request("GET / HTTP/1.1\r\n", &request, headers, 4));
    EXPECT_EQ_INT(-2, parse_request("GET / HTTP/1.1\r\nHost: a\r\n", &request, headers, 4));
    EXPECT_EQ_INT(-2, parse_request("GET / HTTP", &request, headers, 4));
    EXPECT_EQ_INT(-2, parse_request("GET / HTTP/1.1", &request, headers, 4));

    /* a request line that has ended without a complete version is not
     * incomplete: more data cannot fix it */
    EXPECT_EQ_INT(-1, parse_request("GET / HTTP\r\n\r\n", &request, headers, 4));
    EXPECT_EQ_INT(-1, parse_request("GET / HTTP\r\n", &request, headers, 4));
    EXPECT_EQ_INT(-1, parse_request("GET / H\n", &request, headers, 4));
    EXPECT_EQ_INT(-1, parse_request("GET / \r\n\r\n", &request, headers, 4));

    /* invalid requests */
    EXPECT_EQ_INT(-1, parse_request("GET / HTTP/1x0\r\n\r\n", &request, headers, 4));
    /* a valid version with another major version */
    EXPECT_EQ_INT(-4, parse_request("GET / HTTP/2.0\r\n\r\n", &request, headers, 4));
    EXPECT_EQ_INT(-4, parse_request("GET / HTTP/0.9\r\n\r\n", &request, headers, 4));
    EXPECT_EQ_INT(-1, parse_request("GET / HTTP/2\r\n\r\n\r\n", &request, headers, 4));
    EXPECT_EQ_INT(-1, parse_request("GET / HTTP/2.x\r\n\r\n", &request, headers, 4));
    EXPECT_EQ_INT(-1, parse_request("GET / XTTP/1.1\r\n\r\n", &request, headers, 4));
    EXPECT_EQ_INT(-1, parse_request("G\x01T / HTTP/1.1\r\n\r\n", &request, headers, 4));
    EXPECT_EQ_INT(-1, parse_request("GET /\x7f HTTP/1.1\r\n\r\n", &request, headers, 4));
    EXPECT_EQ_INT(-1, parse_request("GET / HTTP/1.1\r\nHost : a\r\n\r\n", &request, headers, 4));
    EXPECT_EQ_INT(-1, parse_request("GET / HTTP/1.1\r\n: a\r\n\r\n", &request, headers, 4));
    EXPECT_EQ_INT(-1, parse_request("GET / HTTP/1.1\r\nA: a\rb\r\n\r\n", &request, headers, 4));
    EXPECT_EQ_INT(-1, parse_request("GET / HTTP/1.1\r\n fold\r\n\r\n", &request, headers, 4));

    /* too many headers */
    buf = "GET / HTTP/1.1\r\nA: 1\r\nB: 2\r\nC: 3\r\nD: 4\r\n\r\n";
    EXPECT_EQ_INT((int)strlen(buf), parse_request(buf, &request, headers, 4));
    EXPECT_EQ_INT(4, (int)request.num_headers);
    EXPECT_EQ_INT(-3, parse_request(buf, &request, headers, 3));

    /* a request received byte by byte */
    buf = "POST /write HTTP/1.1\r\nContent-Length: 3\r\n\r\n";
    size_t len = strlen(buf);
    size_t last_len = 0;
    for (size_t i = 1; i <= len; i++) {
        memset(&request, 0, sizeof(request));
        request.headers = headers;
        request.num_headers = STATIC_ARRAY_SIZE(headers);
        int status = http_parse_request(&request, buf, i, last_len);
        last_len = i;
        if (i < len) {
            if (status != -2)
                EXPECT_EQ_INT(-2, status);
        } else {
            EXPECT_EQ_INT((int)len, status);
        }
    }
    EXPECT_EQ_INT(HTTP_METHOD_POST, request.http_method);

    return 0;
}

DEF_TEST(parse_response)
{
    http_parse_header_t headers[4];
    http_parse_response_t response = {.headers = headers, .num_headers = 4};

    const char *buf = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n";
    EXPECT_EQ_INT((int)strlen(buf), http_parse_response(&response, buf, strlen(buf), 0));
    EXPECT_EQ_INT(HTTP_VERSION_1_1, response.http_version);
    EXPECT_EQ_INT(404, response.status);
    EXPECT_EQ_INT(9, (int)response.msg_len);
    OK(memcmp(response.msg, "Not Found", 9) == 0);
    EXPECT_EQ_INT(1, (int)response.num_headers);
    OK(memcmp(buf + response.msg_offset, "Not Found", 9) == 0);
    OK(memcmp(buf + headers[0].name_offset, "Content-Length", 14) == 0);
    OK(memcmp(buf + headers[0].value_offset, "0", 1) == 0);

    /* too many headers */
    response.num_headers = 0;
    EXPECT_EQ_INT(-3, http_parse_response(&response, buf, strlen(buf), 0));
    response.num_headers = 4;

    /* the reason phrase is optional */
    response.num_headers = 4;
    buf = "HTTP/1.0 200\r\n\r\n";
    EXPECT_EQ_INT((int)strlen(buf), http_parse_response(&response, buf, strlen(buf), 0));
    EXPECT_EQ_INT(HTTP_VERSION_1_0, response.http_version);
    EXPECT_EQ_INT(200, response.status);
    EXPECT_EQ_INT(0, (int)response.msg_len);

    response.num_headers = 4;
    EXPECT_EQ_INT(-2, http_parse_response(&response, "HTTP/1.1 200 OK\r\n", 17, 0));
    response.num_headers = 4;
    EXPECT_EQ_INT(-2, http_parse_response(&response, "HTTP/1.1 20", 11, 0));
    response.num_headers = 4;
    /* a status line that has ended without a complete version or status code */
    EXPECT_EQ_INT(-1, http_parse_response(&response, "HTTP/1.1 2\n\n", 12, 0));
    response.num_headers = 4;
    EXPECT_EQ_INT(-1, http_parse_response(&response, "HTTP\r\n\r\n", 8, 0));
    response.num_headers = 4;
    EXPECT_EQ_INT(-1, http_parse_response(&response, "HTTP/1.1 2x0 OK\r\n\r\n", 19, 0));
    response.num_headers = 4;
    EXPECT_EQ_INT(-1, http_parse_response(&response, "HTTP/1.1 200OK\r\n\r\n", 18, 0));
    response.num_headers = 4;
    EXPECT_EQ_INT(-1, http_parse_response(&response, "FTP/1.1 200 OK\r\n\r\n", 18, 0));

    /* status codes */
    EXPECT_EQ_STR("OK", http_status_reason(200));
    EXPECT_EQ_STR("Not Found", http_status_reason(404));
    /* codes without a standard reason phrase use the name of the class */
    EXPECT_EQ_STR("Client Error", http_status_reason(418));
    EXPECT_EQ_STR("Successful", http_status_reason(299));
    OK(http_status_reason(0) == NULL);
    OK(http_status_reason(99) == NULL);
    OK(http_status_reason(600) == NULL);

    return 0;
}

static ssize_t decode_chunked(const char *data, size_t step, bool consume_trailer,
                              char *out, size_t out_size, size_t *out_len)
{
    http_chunked_decoder_t decoder = {.consume_trailer = consume_trailer ? 1 : 0};
    size_t data_len = strlen(data);
    size_t len = 0;
    ssize_t ret = -2;

    for (size_t pos = 0; (pos < data_len) && (ret == -2); pos += step) {
        size_t size = data_len - pos < step ? data_len - pos : step;
        if (len + size > out_size)
            return -1;
        memcpy(out + len, data + pos, size);
        ret = http_decode_chunked(&decoder, out + len, &size);
        len += size;
    }

    *out_len = len;
    return ret;
}

DEF_TEST(chunked)
{
    char out[256];
    size_t len = 0;

    const char *data = "5\r\nhello\r\n6;ext=1\r\n world\r\n0\r\n\r\n";
    for (size_t step = 1; step <= strlen(data); step++) {
        ssize_t ret = decode_chunked(data, step, true, out, sizeof(out), &len);
        if ((ret != 0) || (len != 11) || (memcmp(out, "hello world", 11) != 0)) {
            EXPECT_EQ_INT(0, (int)ret);
            EXPECT_EQ_INT(11, (int)len);
            OK(memcmp(out, "hello world", 11) == 0);
        }
    }
    OK(true);

    /* hexadecimal sizes and trailers */
    data = "A\r\n0123456789\r\n0\r\nX-Trailer: 1\r\n\r\n";
    EXPECT_EQ_INT(0, (int)decode_chunked(data, 7, true, out, sizeof(out), &len));
    EXPECT_EQ_INT(10, (int)len);
    OK(memcmp(out, "0123456789", 10) == 0);

    /* data after the last chunk is not consumed */
    data = "1\r\na\r\n0\r\n\r\nNEXT";
    EXPECT_EQ_INT(4, (int)decode_chunked(data, strlen(data), true, out, sizeof(out), &len));
    EXPECT_EQ_INT(1, (int)len);
    OK(memcmp(out + len, "NEXT", 4) == 0);

    /* incomplete */
    EXPECT_EQ_INT(-2, (int)decode_chunked("5\r\nhel", 100, true, out, sizeof(out), &len));
    EXPECT_EQ_INT(3, (int)len);
    EXPECT_EQ_INT(-2, (int)decode_chunked("1\r\na\r\n0\r\n", 100, true, out, sizeof(out), &len));

    /* invalid */
    EXPECT_EQ_INT(-1, (int)decode_chunked("x\r\n", 100, true, out, sizeof(out), &len));
    EXPECT_EQ_INT(-1, (int)decode_chunked("5x\r\nhello\r\n", 100, true, out, sizeof(out), &len));
    EXPECT_EQ_INT(-1, (int)decode_chunked("2\r\nabc\r\n", 100, true, out, sizeof(out), &len));
    EXPECT_EQ_INT(-1, (int)decode_chunked("11111111111111111\r\n", 100, true,
                                          out, sizeof(out), &len));

    /* the lines must end with CRLF */
    const char *invalid[] = {
        "5\nhello\r\n0\r\n\r\n",            /* bare LF after the chunk size */
        "5;ext\nhello\r\n0\r\n\r\n",        /* bare LF after the extension */
        "5\r\rhello\r\n0\r\n\r\n",         /* CR without LF */
        "5\r\nhello\n0\r\n\r\n",            /* bare LF after the data */
        "5\r\nhello\r\r\n0\r\n\r\n",      /* several CR after the data */
        "5\r\nhello\r\n0\n\r\n",            /* bare LF after the last chunk */
        "5\r\nhello\r\n0\r\n\n",            /* bare LF at the end */
        "5\r\nhello\r\n0\r\nX-A: 1\n\r\n", /* bare LF in the trailers */
        "5;a\x01" "b\r\nhello\r\n0\r\n\r\n", /* control character in the extension */
        "5\r\nhello\r\n0\r\nX-A: \x7f\r\n\r\n", /* control character in the trailers */
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(invalid); i++) {
        for (size_t step = 1; step <= strlen(invalid[i]); step++) {
            ssize_t ret = decode_chunked(invalid[i], step, true, out, sizeof(out), &len);
            if (ret != -1) {
                EXPECT_EQ_INT((int)i, -1);
                EXPECT_EQ_INT(-1, (int)ret);
            }
        }
    }

    /* BWS after the chunk size and HTAB in the extensions and trailers */
    data = "5 \t\r\nhello\r\n1;a=\"b\tc\"\r\n!\r\n0\r\nX-A:\t1\r\n\r\n";
    for (size_t step = 1; step <= strlen(data); step++) {
        ssize_t ret = decode_chunked(data, step, true, out, sizeof(out), &len);
        if ((ret != 0) || (len != 6) || (memcmp(out, "hello!", 6) != 0)) {
            EXPECT_EQ_INT(0, (int)ret);
            EXPECT_EQ_INT(6, (int)len);
        }
    }

    /* the chunk extensions plus the trailers of the whole content are
     * limited, the mandatory framing of the chunks is not */
    {
        size_t size = 6 * 100000 + 5 + 2 * HTTP_CHUNKED_OVERHEAD_MAX;
        char *big = malloc(size + 1);
        char *big_out = malloc(size + 1);
        CHECK_NOT_NULL(big);
        CHECK_NOT_NULL(big_out);
        size_t big_len = 0;

        /* a content sent in chunks of a byte */
        char *ptr = big;
        for (int i = 0; i < 100000; i++, ptr += 6)
            memcpy(ptr, "1\r\na\r\n", 6);
        strcpy(ptr, "0\r\n\r\n");
        EXPECT_EQ_INT(0, (int)decode_chunked(big, 4096, true, big_out, size, &big_len));
        EXPECT_EQ_INT(100000, (int)big_len);

        /* a chunk extension as long as the limit, and a byte longer */
        memcpy(big, "1;", 2);
        memset(big + 2, 'e', HTTP_CHUNKED_OVERHEAD_MAX);
        strcpy(big + 1 + HTTP_CHUNKED_OVERHEAD_MAX, "\r\na\r\n0\r\n\r\n");
        EXPECT_EQ_INT(0, (int)decode_chunked(big, 4096, true, big_out, size, &big_len));
        EXPECT_EQ_INT(1, (int)big_len);
        strcpy(big + 2 + HTTP_CHUNKED_OVERHEAD_MAX, "\r\na\r\n0\r\n\r\n");
        EXPECT_EQ_INT(-1, (int)decode_chunked(big, 4096, true, big_out, size, &big_len));

        /* the limit is for the whole content: many short extensions */
        ptr = big;
        for (int i = 0; i < HTTP_CHUNKED_OVERHEAD_MAX / 8; i++, ptr += 14)
            memcpy(ptr, "1;ext=val\r\na\r\n", 14);
        strcpy(ptr, "0\r\n\r\n");
        EXPECT_EQ_INT(0, (int)decode_chunked(big, 4096, true, big_out, size, &big_len));
        strcpy(ptr, "0;\r\n\r\n");
        EXPECT_EQ_INT(-1, (int)decode_chunked(big, 4096, true, big_out, size, &big_len));

        /* whitespace after the chunk size */
        memcpy(big, "1", 1);
        memset(big + 1, ' ', HTTP_CHUNKED_OVERHEAD_MAX + 1);
        strcpy(big + 2 + HTTP_CHUNKED_OVERHEAD_MAX, "\r\na\r\n0\r\n\r\n");
        EXPECT_EQ_INT(-1, (int)decode_chunked(big, 4096, true, big_out, size, &big_len));

        /* trailers */
        const char *last = "1\r\na\r\n0\r\n";
        size_t last_len = strlen(last);
        memcpy(big, last, last_len);
        memset(big + last_len, 't', HTTP_CHUNKED_OVERHEAD_MAX);
        memcpy(big + last_len, "X-A: ", 5);
        strcpy(big + last_len + HTTP_CHUNKED_OVERHEAD_MAX, "\r\n\r\n");
        EXPECT_EQ_INT(0, (int)decode_chunked(big, 4096, true, big_out, size, &big_len));
        strcpy(big + last_len + HTTP_CHUNKED_OVERHEAD_MAX, "t\r\n\r\n");
        EXPECT_EQ_INT(-1, (int)decode_chunked(big, 4096, true, big_out, size, &big_len));

        free(big);
        free(big_out);
    }

    /* without consume_trailer it ends after the line of the last chunk */
    data = "1\r\na\r\n0\r\n\r\n";
    EXPECT_EQ_INT(2, (int)decode_chunked(data, strlen(data), false, out, sizeof(out), &len));
    EXPECT_EQ_INT(1, (int)len);

    return 0;
}

DEF_TEST(header_set)
{
    http_header_set_t set = {0};

    EXPECT_EQ_INT(0, http_header_append(&set, "Accept", 6, "text/plain", 10));
    EXPECT_EQ_INT(0, http_header_append(&set, "X-One", 5, "1", 1));
    EXPECT_EQ_INT(0, http_header_append(&set, "Set-Cookie", 10, "a=1", 3));
    EXPECT_EQ_INT(3, (int)set.num);
    EXPECT_EQ_STR("text/plain", http_header_get(&set, "Accept"));
    EXPECT_EQ_STR("1", http_header_get(&set, "x-one"));
    OK(http_header_get(&set, "X-Two") == NULL);
    OK(http_header_get(&set, NULL) == NULL);
    OK(http_header_get(&set, "Host") == NULL);

    /* repeated headers are combined */
    EXPECT_EQ_INT(0, http_header_append(&set, "Accept", 6, "text/html", 9));
    EXPECT_EQ_INT(0, http_header_append(&set, "x-ONE", 5, "2", 1));
    EXPECT_EQ_INT(3, (int)set.num);
    EXPECT_EQ_STR("text/plain, text/html", http_header_get(&set, "Accept"));
    EXPECT_EQ_STR("1, 2", http_header_get(&set, "X-One"));

    /* a name that is a prefix of another name is a different header */
    EXPECT_EQ_INT(0, http_header_append(&set, "X-On", 4, "3", 1));
    EXPECT_EQ_INT(4, (int)set.num);
    EXPECT_EQ_STR("3", http_header_get(&set, "X-On"));

    /* except Set-Cookie */
    EXPECT_EQ_INT(0, http_header_append(&set, "Set-Cookie", 10, "b=2", 3));
    EXPECT_EQ_INT(5, (int)set.num);
    EXPECT_EQ_STR("a=1", http_header_get(&set, "Set-Cookie"));

    /* a header needs a name */
    EXPECT_EQ_INT(-1, http_header_append(&set, NULL, 0, "1", 1));
    EXPECT_EQ_INT(-1, http_header_append(&set, "", 0, "1", 1));
    EXPECT_EQ_INT(5, (int)set.num);

    http_header_reset(&set);
    EXPECT_EQ_INT(0, (int)set.num);

    OK(http_header_is_valid("X-Name", "value with spaces"));
    OK(http_header_is_valid(NULL, ""));
    OK(!http_header_is_valid("X Name", "value"));
    OK(!http_header_is_valid("X-Name:", "value"));
    OK(!http_header_is_valid("", "value"));
    OK(!http_header_is_valid("X-Name", "value\r\nX-Injected: 1"));
    OK(!http_header_is_valid(NULL, "value\n"));
    OK(!http_header_is_valid(NULL, "value\r"));
    OK(!http_header_is_valid("X-Name", "val\x01ue"));
    OK(!http_header_is_valid("X-Name", "value\x7f"));
    OK(http_header_is_valid("X-Name", "value\twith a tab and \xc3\xb1"));

    OK(http_header_has_token("close", 5, "close"));
    OK(http_header_has_token("TE,\t Close ,x", 13, "close"));
    OK(http_header_has_token("keep-alive, close", 10, "keep-alive"));
    OK(!http_header_has_token("keep-alive, close", 10, "close"));
    OK(!http_header_has_token("closed, not-close", 17, "close"));
    OK(!http_header_has_token("", 0, "close"));
    OK(!http_header_has_token(NULL, 0, "close"));
    OK(!http_header_has_token("close", 5, NULL));

    return 0;
}

DEF_TEST(server_errors)
{
    EXPECT_EQ_INT(200, http_raw_status("GET / HTTP/1.1\r\nHost: a\r\n\r\n"));

    /* malformed requests */
    EXPECT_EQ_INT(400, http_raw_status("\x01\x02 garbage\r\n\r\n"));
    EXPECT_EQ_INT(505, http_raw_status("GET / HTTP/2.0\r\n\r\n"));
    EXPECT_EQ_INT(505, http_raw_status("PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n"));
    EXPECT_EQ_INT(400, http_raw_status("GET / HTTP/2\r\nHost: a\r\n\r\n"));
    EXPECT_EQ_INT(400, http_raw_status("GET / HTTP/1.1\r\nHost : a\r\n\r\n"));
    EXPECT_EQ_INT(400, http_raw_status("GET / HTTP/1.1\r\nHost: a\r\nX-A: 1\r\n folded\r\n\r\n"));

    /* a request line without a complete version is rejected right away,
     * the server does not wait for more data until the timeout */
    EXPECT_EQ_INT(400, http_raw_status("GET / HTTP\r\n\r\n"));
    EXPECT_EQ_INT(400, http_raw_status("GET / H\r\n"));

    /* the lines must end with CRLF */
    EXPECT_EQ_INT(400, http_raw_status("GET / HTTP/1.1\nHost: a\n\n"));
    EXPECT_EQ_INT(400, http_raw_status("GET / HTTP/1.1\r\nHost: a\n\r\n"));
    EXPECT_EQ_INT(400, http_raw_status("GET / HTTP/1.1\r\nHost: a\r\n\n"));
    EXPECT_EQ_INT(400, http_raw_status("\nGET / HTTP/1.1\r\nHost: a\r\n\r\n"));
    EXPECT_EQ_INT(200, http_raw_status("\r\nGET / HTTP/1.1\r\nHost: a\r\n\r\n"));

    /* a single space between the elements of the request line */
    EXPECT_EQ_INT(400, http_raw_status("GET  / HTTP/1.1\r\nHost: a\r\n\r\n"));
    EXPECT_EQ_INT(400, http_raw_status("GET /  HTTP/1.1\r\nHost: a\r\n\r\n"));

    /* the forms of the request target */
    EXPECT_EQ_INT(400, http_raw_status("GET foo HTTP/1.1\r\nHost: a\r\n\r\n"));
    EXPECT_EQ_INT(400, http_raw_status("GET * HTTP/1.1\r\nHost: a\r\n\r\n"));
    EXPECT_EQ_INT(400, http_raw_status("GET http:/a HTTP/1.1\r\nHost: a\r\n\r\n"));
    EXPECT_EQ_INT(400, http_raw_status("GET http:// HTTP/1.1\r\nHost: a\r\n\r\n"));
    EXPECT_EQ_INT(400, http_raw_status("GET 1http://a/ HTTP/1.1\r\nHost: a\r\n\r\n"));
    EXPECT_EQ_INT(400, http_raw_status("CONNECT /path HTTP/1.1\r\nHost: a\r\n\r\n"));
    EXPECT_EQ_INT(200, http_raw_status("OPTIONS * HTTP/1.1\r\nHost: a\r\n\r\n"));
    EXPECT_EQ_INT(200, http_raw_status("GET http://a/path?q=1 HTTP/1.1\r\nHost: a\r\n\r\n"));
    EXPECT_EQ_INT(200, http_raw_status("CONNECT a:80 HTTP/1.1\r\nHost: a\r\n\r\n"));

    /* Host is required in 1.1 and it cannot be repeated */
    EXPECT_EQ_INT(400, http_raw_status("GET / HTTP/1.1\r\n\r\n"));
    EXPECT_EQ_INT(400, http_raw_status("GET / HTTP/1.1\r\nX-A: 1\r\n\r\n"));
    EXPECT_EQ_INT(400, http_raw_status("GET / HTTP/1.1\r\nHost: a\r\nhost: b\r\n\r\n"));
    EXPECT_EQ_INT(400, http_raw_status("GET / HTTP/1.0\r\nHost: a\r\nHost: a\r\n\r\n"));

    /* invalid Content-Length */
    EXPECT_EQ_INT(400, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: abc\r\n\r\nhello"));
    EXPECT_EQ_INT(400, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 5x\r\n\r\nhello"));
    EXPECT_EQ_INT(400, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: -1\r\n\r\nhello"));
    EXPECT_EQ_INT(400, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: +5\r\n\r\nhello"));
    EXPECT_EQ_INT(400, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nContent-Length:\r\n\r\nhello"));
    EXPECT_EQ_INT(400, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n"
                                       "Content-Length: 3\r\n\r\nhello"));
    EXPECT_EQ_INT(200, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n"
                                       "Content-Length: 5\r\n\r\nhello"));

    /* Transfer-Encoding */
    EXPECT_EQ_INT(400, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n"
                                       "Content-Length: 5\r\n\r\n5\r\nhello\r\n0\r\n\r\n"));
    EXPECT_EQ_INT(400, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n"
                                       "zz\r\n"));
    EXPECT_EQ_INT(400, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n"
                                       "5\nhello\r\n0\r\n\r\n"));
    EXPECT_EQ_INT(400, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n"
                                       "5\r\nhello\n0\r\n\r\n"));
    /* the chunk size can only be followed by a chunk extension */
    EXPECT_EQ_INT(400, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n"
                                       "5 junk\r\nhello\r\n0\r\n\r\n"));
    EXPECT_EQ_INT(200, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n"
                                       "5 ; ext=1\r\nhello\r\n0\r\n\r\n"));
    EXPECT_EQ_INT(501, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: gzip\r\n\r\n"));
    /* there is no Transfer-Encoding in HTTP/1.0 */
    EXPECT_EQ_INT(400, http_raw_status("POST / HTTP/1.0\r\nTransfer-Encoding: chunked\r\n\r\n"
                                       "5\r\nhello\r\n0\r\n\r\n"));

    /* limits */
    EXPECT_EQ_INT(413, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 99999999\r\n\r\n"));
    EXPECT_EQ_INT(413, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\n"
                                       "Content-Length: 99999999999999999999999999\r\n\r\n"));

    /* the optional framing of a chunked body is limited: a chunk extension
     * or a trailer that never ends. A body sent in tiny chunks is valid. */
    {
        const char *head = "POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n";
        size_t head_len = strlen(head);
        size_t size = head_len + 400000;
        char *chunked = malloc(size + 1);
        CHECK_NOT_NULL(chunked);

        memcpy(chunked, head, head_len);
        memcpy(chunked + head_len, "5;", 2);
        memset(chunked + head_len + 2, 'a', 200000);
        strcpy(chunked + head_len + 2 + 200000, "\r\nhello\r\n0\r\n\r\n");
        EXPECT_EQ_INT(400, http_raw_status(chunked));

        const char *trailer = "5\r\nhello\r\n0\r\nX-A: ";
        size_t trailer_len = strlen(trailer);
        memcpy(chunked + head_len, trailer, trailer_len);
        memset(chunked + head_len + trailer_len, 'a', 200000);
        strcpy(chunked + head_len + trailer_len + 200000, "\r\n\r\n");
        EXPECT_EQ_INT(400, http_raw_status(chunked));

        char *ptr = chunked + head_len;
        for (int i = 0; i < 50000; i++, ptr += 6)
            memcpy(ptr, "1\r\na\r\n", 6);
        strcpy(ptr, "0\r\n\r\n");
        EXPECT_EQ_INT(200, http_raw_status(chunked));

        /* the same body in chunks of a reasonable size */
        ptr = chunked + head_len;
        for (int i = 0; i < 500; i++, ptr += 106) {
            memcpy(ptr, "64\r\n", 4);
            memset(ptr + 4, 'a', 100);
            memcpy(ptr + 104, "\r\n", 2);
        }
        strcpy(ptr, "0\r\n\r\n");
        EXPECT_EQ_INT(200, http_raw_status(chunked));

        free(chunked);
    }

    char *request = malloc(70000 + 64);
    CHECK_NOT_NULL(request);
    memcpy(request, "GET /", 5);
    memset(request + 5, 'a', 70000);
    strcpy(request + 5 + 70000, " HTTP/1.1\r\nHost: a\r\n\r\n");
    int status = http_raw_status(request);
    EXPECT_EQ_INT(414, status);

    /* the same with a header instead of the request target */
    memcpy(request, "GET / HTTP/1.1\r\nHost: a\r\nX-Long: ", 33);
    memset(request + 33, 'a', 70000);
    strcpy(request + 33 + 70000, "\r\n\r\n");
    status = http_raw_status(request);
    EXPECT_EQ_INT(431, status);

    size_t len = (size_t)ssnprintf(request, 64, "GET / HTTP/1.1\r\nHost: a\r\n");
    for (int i = 0; i < 65; i++)
        len += (size_t)ssnprintf(request + len, 64, "X-Header-%d: 1\r\n", i);
    ssnprintf(request + len, 64, "\r\n");
    status = http_raw_status(request);
    EXPECT_EQ_INT(431, status);

    /* a syntax error in the last header allowed is not "too many headers" */
    len = (size_t)ssnprintf(request, 64, "GET / HTTP/1.1\r\nHost: a\r\n");
    for (int i = 0; i < 62; i++)
        len += (size_t)ssnprintf(request + len, 64, "X-Header-%d: 1\r\n", i);
    ssnprintf(request + len, 64, "X-Bad : 1\r\n\r\n");
    status = http_raw_status(request);
    free(request);
    EXPECT_EQ_INT(400, status);

    /* unsupported */
    EXPECT_EQ_INT(501, http_raw_status("get / HTTP/1.1\r\nHost: a\r\n\r\n"));
    EXPECT_EQ_INT(501, http_raw_status("PROPFIND / HTTP/1.1\r\nHost: a\r\n\r\n"));
    EXPECT_EQ_INT(417, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n"
                                       "Expect: something\r\n\r\nhello"));

    /* the server is still working */
    EXPECT_EQ_INT(200, http_raw_status("GET / HTTP/1.1\r\nHost: a\r\n\r\n"));

    return 0;
}

DEF_TEST(server_requests)
{
    char response[4096];
    const char *request;

    /* repeated headers */
    request = "GET /path HTTP/1.1\r\nHost: a\r\nAccept: a/b\r\nX-Foo: 1\r\naccept: c/d\r\nx-foo: 2\r\n\r\n";
    OK(http_raw(request, strlen(request), response, sizeof(response)) > 0);
    OK(strncmp(response, "HTTP/1.1 200 OK\r\n", 17) == 0);
    OK(strstr(response, "\r\nConnection: close\r\n") != NULL);
    OK(strstr(response, "\r\nContent-Type: text/plain\r\n") != NULL);
    OK(strstr(response, "\r\nX-Test: one\r\n") != NULL);
    OK(strstr(response, "method=GET path=/path length=0\n") != NULL);
    OK(strstr(response, "\nAccept: a/b, c/d\n") != NULL);
    OK(strstr(response, "\nX-Foo: 1, 2\n") != NULL);

    /* the Date header: "Date: Sun, 06 Nov 1994 08:49:37 GMT" */
    const char *date = strstr(response, "\r\nDate: ");
    CHECK_NOT_NULL(date);
    date += strlen("\r\nDate: ");
    const char *date_end = strstr(date, "\r\n");
    CHECK_NOT_NULL(date_end);
    EXPECT_EQ_INT(29, (int)(date_end - date));
    OK(date[3] == ',');
    OK(strncmp(date_end - 4, " GMT", 4) == 0);

    /* a 1.0 request does not need the Host header; the version of the
     * response is the one of the server, not the one of the request */
    request = "GET / HTTP/1.0\r\n\r\n";
    OK(http_raw(request, strlen(request), response, sizeof(response)) > 0);
    OK(strncmp(response, "HTTP/1.1 200 OK\r\n", 17) == 0);
    OK(strstr(response, "\r\nConnection: close\r\n") != NULL);

    /* a higher minor version is handled as 1.1 */
    request = "GET /path HTTP/1.2\r\nHost: a\r\n\r\n";
    OK(http_raw(request, strlen(request), response, sizeof(response)) > 0);
    OK(strncmp(response, "HTTP/1.1 200 OK\r\n", 17) == 0);
    request = "GET /path HTTP/1.2\r\n\r\n";
    OK(http_raw(request, strlen(request), response, sizeof(response)) > 0);
    OK(strncmp(response, "HTTP/1.1 400 Bad Request\r\n", 26) == 0);

    /* invalid calls to httpd_response() do not prevent the right one */
    request = "GET /teapot HTTP/1.1\r\nHost: a\r\n\r\n";
    OK(http_raw(request, strlen(request), response, sizeof(response)) > 0);
    OK(strncmp(response, "HTTP/1.1 418 ", 13) == 0);
    OK(strstr(response, "\r\nContent-Length: 6\r\n") != NULL);
    OK(strstr(response, "\r\n\r\nteapot") != NULL);

    /* the responses that cannot have content are sent without the content
     * given by the callback: 204 and 304 without Content-Length, 205 with a
     * Content-Length of 0 */
    request = "GET /nocontent HTTP/1.1\r\nHost: a\r\n\r\n";
    ssize_t nlen = http_raw(request, strlen(request), response, sizeof(response));
    OK(nlen > 4);
    OK(strncmp(response, "HTTP/1.1 204 No Content\r\n", 25) == 0);
    OK(strstr(response, "Content-Length") == NULL);
    OK(strcmp(response + nlen - 4, "\r\n\r\n") == 0);
    request = "GET /notmodified HTTP/1.1\r\nHost: a\r\n\r\n";
    nlen = http_raw(request, strlen(request), response, sizeof(response));
    OK(nlen > 4);
    OK(strncmp(response, "HTTP/1.1 304 Not Modified\r\n", 27) == 0);
    OK(strstr(response, "Content-Length") == NULL);
    OK(strcmp(response + nlen - 4, "\r\n\r\n") == 0);
    request = "GET /reset HTTP/1.1\r\nHost: a\r\n\r\n";
    nlen = http_raw(request, strlen(request), response, sizeof(response));
    OK(nlen > 4);
    OK(strncmp(response, "HTTP/1.1 205 Reset Content\r\n", 28) == 0);
    OK(strstr(response, "\r\nContent-Length: 0\r\n") != NULL);
    OK(strcmp(response + nlen - 4, "\r\n\r\n") == 0);

    /* content with Content-Length */
    request = "POST /write HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n\r\nhello";
    OK(http_raw(request, strlen(request), response, sizeof(response)) > 0);
    OK(strstr(response, "method=POST path=/write length=5\n") != NULL);
    OK(strstr(response, "\ncontent=hello\n") != NULL);

    /* chunked content */
    request = "POST /write HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n"
              "3;x=1\r\nabc\r\n4\r\ndefg\r\n0\r\nX-Trailer: 1\r\n\r\n";
    OK(http_raw(request, strlen(request), response, sizeof(response)) > 0);
    OK(strncmp(response, "HTTP/1.1 200 OK\r\n", 17) == 0);
    OK(strstr(response, "method=POST path=/write length=7\n") != NULL);
    OK(strstr(response, "\ncontent=abcdefg\n") != NULL);

    /* the response to HEAD has no content */
    request = "HEAD /path HTTP/1.1\r\nHost: a\r\n\r\n";
    ssize_t len = http_raw(request, strlen(request), response, sizeof(response));
    OK(len > 4);
    OK(strncmp(response, "HTTP/1.1 200 OK\r\n", 17) == 0);
    OK(strstr(response, "\r\nContent-Length: ") != NULL);
    OK(strstr(response, "\r\nContent-Length: 0\r\n") == NULL);
    OK(strcmp(response + len - 4, "\r\n\r\n") == 0);
    OK(strstr(response, "method=") == NULL);

    /* a response with content and a status code other than 200 */
    request = "GET /missing HTTP/1.1\r\nHost: a\r\n\r\n";
    OK(http_raw(request, strlen(request), response, sizeof(response)) > 0);
    OK(strncmp(response, "HTTP/1.1 404 Not Found\r\n", 24) == 0);
    OK(strstr(response, "\r\n\r\nnot found") != NULL);

    return 0;
}

DEF_TEST(server_expect_continue)
{
    int fd = socket_connect_tcp("127.0.0.1", httpd_port, 0, 0);
    OK(fd >= 0);

    const char *request = "POST /write HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\nExpect: 100-continue\r\n\r\n";
    EXPECT_EQ_INT(0, swrite(fd, request, strlen(request)));

    /* the server asks for the content */
    char response[1024];
    const char *interim = "HTTP/1.1 100 Continue\r\n\r\n";
    struct pollfd pfd = {.fd = fd, .events = POLLIN};
    EXPECT_EQ_INT(1, poll(&pfd, 1, 5000));
    EXPECT_EQ_INT((int)strlen(interim), (int)read(fd, response, strlen(interim)));
    OK(memcmp(response, interim, strlen(interim)) == 0);

    EXPECT_EQ_INT(0, swrite(fd, "hello", 5));

    size_t len = 0;
    while (len < sizeof(response) - 1) {
        if (poll(&pfd, 1, 5000) <= 0)
            break;
        ssize_t rsize = read(fd, response + len, sizeof(response) - 1 - len);
        if (rsize <= 0)
            break;
        len += (size_t)rsize;
    }
    response[len] = '\0';
    close(fd);

    OK(strncmp(response, "HTTP/1.1 200 OK\r\n", 17) == 0);
    OK(strstr(response, "\ncontent=hello\n") != NULL);

    return 0;
}

/* Clients that are idle or in the middle of a request must not block the server. */
DEF_TEST(server_pending_clients)
{
    int fds[8];
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(fds); i++) {
        fds[i] = socket_connect_tcp("127.0.0.1", httpd_port, 0, 0);
        OK(fds[i] >= 0);
        /* half of the clients send an incomplete request */
        const char *request = (i % 2) == 0 ? "GET /slow HTTP/1.1\r\nHost: a\r\n\r\n" : "GET /slow HTT";
        EXPECT_EQ_INT(0, swrite(fds[i], request, strlen(request)));
    }

    cdtime_t start = cdtime();
    EXPECT_EQ_INT(0, http_test_get("/path/to/test"));
    EXPECT_EQ_INT(0, http_test_post("/path/to/test", body, body_size));
    OK(CDTIME_T_TO_MS(cdtime() - start) < 2000);

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(fds); i++)
        close(fds[i]);

    return 0;
}

/* A client that does not read a response larger than the socket buffers
 * must not block the server, and gets the whole response when it reads. */
DEF_TEST(server_slow_reader)
{
    int fd = socket_connect_tcp("127.0.0.1", httpd_port, 0, 0);
    OK(fd >= 0);

    const char *request = "GET /big HTTP/1.1\r\nHost: a\r\n\r\n";
    EXPECT_EQ_INT(0, swrite(fd, request, strlen(request)));

    /* wait until the server is sending the response */
    struct pollfd pfd = {.fd = fd, .events = POLLIN};
    EXPECT_EQ_INT(1, poll(&pfd, 1, 5000));

    cdtime_t start = cdtime();
    for (int i = 0; i < 4; i++) {
        EXPECT_EQ_INT(0, http_test_get("/path/to/test"));
        EXPECT_EQ_INT(0, http_test_post("/path/to/test", body, body_size));
    }
    OK(CDTIME_T_TO_MS(cdtime() - start) < 2000);

    /* now read the response, until the server closes the connection */
    size_t size = BIG_RESPONSE_SIZE + 4096;
    char *response = malloc(size);
    CHECK_NOT_NULL(response);
    size_t len = 0;
    while (len < size) {
        pfd.revents = 0;
        if (poll(&pfd, 1, 10000) <= 0)
            break;
        ssize_t rsize = read(fd, response + len, size - len);
        if (rsize <= 0)
            break;
        len += (size_t)rsize;
    }
    close(fd);
    OK((len > 12) && (strncmp(response, "HTTP/1.1 200 ", strlen("HTTP/1.1 200 ")) == 0));
    const char *content = len > 0 ? memstr(response, len, "\r\n\r\n") : NULL;
    OK(content != NULL);
    bool same = content != NULL;
    if (content != NULL) {
        content += 4;
        size_t content_length = len - (size_t)(content - response);
        EXPECT_EQ_INT(BIG_RESPONSE_SIZE, (int)content_length);
        for (size_t i = 0; i < content_length; i++) {
            if (content[i] != 'x') {
                same = false;
                break;
            }
        }
    }
    free(response);
    OK(same);

    return 0;
}

/* The connection is not reset when the server closes it with data that it
 * has not read: the client sees the end of the response. */
DEF_TEST(server_lingering_close)
{
    size_t len = 0;

    /* a CRLF after the content */
    EXPECT_EQ_INT(0, http_raw_trailing("POST /sleep HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n\r\n"
                                       "hello", "\r\n", &len));
    OK(len > 0);

    /* a second request in the same connection, which is not answered */
    EXPECT_EQ_INT(0, http_raw_trailing("GET /sleep HTTP/1.1\r\nHost: a\r\n\r\n",
                                       "GET / HTTP/1.1\r\nHost: a\r\n\r\n", &len));
    OK(len > 0);

    /* the server is not left waiting for those clients */
    EXPECT_EQ_INT(0, http_test_get("/path"));

    return 0;
}

/* Waits until the server has freed count contents. */
static bool http_take_wait(int count)
{
    for (int i = 0; (i < 400) && (atomic_load(&http_take_freed) < count); i++)
        usleep(5000);
    return atomic_load(&http_take_freed) == count;
}

/* The content of httpd_response_take() is sent without a copy and it is
 * freed by the server, once, whatever happens with the response. */
DEF_TEST(server_response_take)
{
    http_response_t response = {0};
    int freed = atomic_load(&http_take_freed);

    EXPECT_EQ_INT(0, http_test_fetch(HTTP_METHOD_GET, "/take/small", NULL, 0, NULL, &response));
    EXPECT_EQ_INT(200, response.status_code);
    EXPECT_EQ_STR("5", http_header_get(&response.headers, "Content-Length"));
    EXPECT_EQ_STR("taken", response.content);
    http_response_reset(&response);
    OK(http_take_wait(++freed));

    /* the response to HEAD has the Content-Length but not the content,
     * which is freed without being sent */
    EXPECT_EQ_INT(0, http_test_fetch(HTTP_METHOD_HEAD, "/take/small", NULL, 0, NULL, &response));
    EXPECT_EQ_INT(200, response.status_code);
    EXPECT_EQ_STR("5", http_header_get(&response.headers, "Content-Length"));
    EXPECT_EQ_INT(0, (int)response.content_length);
    http_response_reset(&response);
    OK(http_take_wait(++freed));

    /* a response that cannot have content */
    EXPECT_EQ_INT(0, http_test_fetch(HTTP_METHOD_GET, "/take/none", NULL, 0, NULL, &response));
    EXPECT_EQ_INT(204, response.status_code);
    EXPECT_EQ_INT(0, (int)response.content_length);
    http_response_reset(&response);
    OK(http_take_wait(++freed));

    /* a failed call does not take the content: the next one does */
    EXPECT_EQ_INT(0, http_test_fetch(HTTP_METHOD_GET, "/take/error", NULL, 0, NULL, &response));
    EXPECT_EQ_INT(200, response.status_code);
    EXPECT_EQ_STR("taken", response.content);
    http_response_reset(&response);
    OK(http_take_wait(++freed));

    /* without a free callback the content is not freed */
    EXPECT_EQ_INT(0, http_test_fetch(HTTP_METHOD_GET, "/take/static", NULL, 0, NULL, &response));
    EXPECT_EQ_INT(200, response.status_code);
    EXPECT_EQ_STR("static", response.content);
    http_response_reset(&response);

    /* a content sent in many writes, after the headers */
    EXPECT_EQ_INT(0, http_test_fetch(HTTP_METHOD_GET, "/take/big", NULL, 0, NULL, &response));
    EXPECT_EQ_INT(200, response.status_code);
    EXPECT_EQ_INT(BIG_RESPONSE_SIZE, (int)response.content_length);
    if (response.content_length == BIG_RESPONSE_SIZE) {
        bool same = true;
        for (size_t i = 0; i < BIG_RESPONSE_SIZE; i++)
            same = same && (((const char *)response.content)[i] == 'y');
        OK(same);
    }
    http_response_reset(&response);
    OK(http_take_wait(++freed));

    /* a client that leaves in the middle of the response */
    int fd = socket_connect_tcp("127.0.0.1", httpd_port, 0, 0);
    OK(fd >= 0);
    const char *request = "GET /take/big HTTP/1.1\r\nHost: a\r\n\r\n";
    EXPECT_EQ_INT(0, swrite(fd, request, strlen(request)));
    char buffer[1024];
    OK(read(fd, buffer, sizeof(buffer)) > 0);
    close(fd);
    OK(http_take_wait(++freed));

    /* the server is still working */
    EXPECT_EQ_INT(0, http_test_get("/path"));

    return 0;
}

/* Sends a POST with a chunked body of size bytes, in chunks of 64 KiB, and
 * returns the status code of the response. */
static int http_raw_chunked(size_t size)
{
    const char *head = "POST /path HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n";
    const size_t chunk = 65536;
    size_t head_len = strlen(head);

    char *request = malloc(head_len + (size / chunk + 1) * (chunk + 16) + 16);
    if (request == NULL)
        return -1;

    size_t len = head_len;
    memcpy(request, head, head_len);
    for (size_t sent = 0; sent < size; ) {
        size_t n = size - sent < chunk ? size - sent : chunk;
        len += (size_t)sprintf(request + len, "%zx\r\n", n);
        memset(request + len, 'x', n);
        len += n;
        memcpy(request + len, "\r\n", 2);
        len += 2;
        sent += n;
    }
    memcpy(request + len, "0\r\n\r\n", 5);
    len += 5;

    char response[1024];
    ssize_t rsize = http_raw(request, len, response, sizeof(response));
    free(request);

    if ((rsize < 12) || (strncmp(response, "HTTP/1.1 ", strlen("HTTP/1.1 ")) != 0))
        return -1;

    return atoi(response + strlen("HTTP/1.1 "));
}

/* A large chunked body: the buffer of the request grows up to the limit of
 * the body (16 MiB by default). */
DEF_TEST(server_chunked_body)
{
    EXPECT_EQ_INT(200, http_raw_chunked(1));
    EXPECT_EQ_INT(200, http_raw_chunked(100000));
    EXPECT_EQ_INT(200, http_raw_chunked(16 * 1024 * 1024));
    EXPECT_EQ_INT(413, http_raw_chunked(16 * 1024 * 1024 + 1));

    return 0;
}

static void *httpd_config_server(void *arg)
{
    httpd_loop(arg);
    return NULL;
}

DEF_TEST(server_config)
{

    httpd_listen_t *listen_config = httpd_listen_init();
    CHECK_NOT_NULL(listen_config);
    int port = http_test_listen(listen_config, 8);
    OK(port > 0);

    /* the fields that are 0 have their default value */
    httpd_config_t config = {
        .max_request_size = 256,
        .max_body_size = 10,
        .head_timeout = MS_TO_CDTIME_T(200),
        .keepalive_max_requests = 1,
    };
    httpd_t *httpd_config = http_test_init(listen_config, &config, httpd_request, NULL);
    CHECK_NOT_NULL(httpd_config);

    pthread_t thread;
    EXPECT_EQ_INT(0, pthread_create(&thread, NULL, httpd_config_server, httpd_config));

    /* http_raw() connects to httpd_port */
    int saved_port = httpd_port;
    httpd_port = port;

    EXPECT_EQ_INT(200, http_raw_status("GET / HTTP/1.1\r\nHost: a\r\n\r\n"));

    /* max_body_size */
    EXPECT_EQ_INT(200, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 10\r\n\r\n"
                                       "0123456789"));
    EXPECT_EQ_INT(413, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 11\r\n\r\n"
                                       "0123456789a"));
    EXPECT_EQ_INT(413, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n"
                                       "b\r\n0123456789a\r\n0\r\n\r\n"));

    /* max_request_size */
    char request[1024];
    memcpy(request, "GET /", 5);
    memset(request + 5, 'a', 400);
    strcpy(request + 5 + 400, " HTTP/1.1\r\nHost: a\r\n\r\n");
    EXPECT_EQ_INT(414, http_raw_status(request));
    const char *head = "GET / HTTP/1.1\r\nHost: a\r\nX-A: ";
    size_t head_len = strlen(head);
    memcpy(request, head, head_len);
    memset(request + head_len, 'a', 400);
    strcpy(request + head_len + 400, "\r\n\r\n");
    EXPECT_EQ_INT(431, http_raw_status(request));

    /* head_timeout: the server wakes up at the deadline */
    cdtime_t start = cdtime();
    EXPECT_EQ_INT(408, http_raw_status("GET / HTTP/1.1\r\nHost: a\r\n"));
    cdtime_t elapsed = cdtime() - start;
    OK(elapsed >= MS_TO_CDTIME_T(190));
    OK(elapsed < MS_TO_CDTIME_T(700));

    httpd_port = saved_port;

    httpd_stop(httpd_config);
    pthread_join(thread, NULL);
    httpd_free(httpd_config);

    /* limits that are too large are lowered: the sizes computed from them
     * do not overflow */
    config = (httpd_config_t){
        .keepalive_max_requests = 1,
        .max_request_size = SIZE_MAX,
        .max_body_size = SIZE_MAX,
        /* and the timeouts: the deadlines (the current time plus the
         * timeout) do not overflow, which would be a deadline in the past */
        .head_timeout = CDTIME_DOOMSDAY - TIME_T_TO_CDTIME_T(10),
        .body_timeout = CDTIME_DOOMSDAY - TIME_T_TO_CDTIME_T(10),
        .response_timeout = CDTIME_DOOMSDAY - TIME_T_TO_CDTIME_T(10),
        .linger_timeout = CDTIME_DOOMSDAY - TIME_T_TO_CDTIME_T(10),
        .min_rate = 1,
    };
    httpd_config = http_test_init(listen_config, &config, httpd_request, NULL);
    CHECK_NOT_NULL(httpd_config);
    EXPECT_EQ_INT(0, pthread_create(&thread, NULL, httpd_config_server, httpd_config));
    httpd_port = port;

    EXPECT_EQ_INT(200, http_raw_status("GET / HTTP/1.1\r\nHost: a\r\n\r\n"));
    EXPECT_EQ_INT(200, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 10\r\n\r\n"
                                       "0123456789"));
    EXPECT_EQ_INT(200, http_raw_chunked(20 * 1024 * 1024));
    /* a body that cannot exist */
    EXPECT_EQ_INT(413, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\n"
                                       "Content-Length: 18446744073709551615\r\n\r\nhello"));
    EXPECT_EQ_INT(200, http_raw_status("GET / HTTP/1.1\r\nHost: a\r\n\r\n"));

    httpd_port = saved_port;

    httpd_stop(httpd_config);
    pthread_join(thread, NULL);
    httpd_free(httpd_config);

    /* a server whose listen socket has been closed fails, it does not spin */
    httpd_config = http_test_init(listen_config, &http_test_close_config,
                                        httpd_request, NULL);
    CHECK_NOT_NULL(httpd_config);
    httpd_listen_free(listen_config);
    EXPECT_EQ_INT(-1, httpd_loop(httpd_config));
    httpd_free(httpd_config);

    return 0;
}

/* Reads from fd until the server closes and returns the status code of the
 * response, or -1. fd is closed. */
static int http_fd_status(int fd)
{
    char response[1024];
    size_t len = 0;
    while (len < sizeof(response) - 1) {
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        if (poll(&pfd, 1, 5000) <= 0)
            break;
        ssize_t rsize = read(fd, response + len, sizeof(response) - 1 - len);
        if (rsize <= 0)
            break;
        len += (size_t)rsize;
    }
    response[len] = '\0';
    close(fd);

    if ((len < 12) || (strncmp(response, "HTTP/1.1 ", strlen("HTTP/1.1 ")) != 0))
        return -1;

    return atoi(response + strlen("HTTP/1.1 "));
}

/* Sends first and then, little by little, rest: a piece every interval.
 * Returns the status code of the response. The server can answer before
 * everything is sent. */
static int http_raw_paced(const char *first, const char *rest, size_t rest_len,
                          size_t piece, useconds_t interval)
{
    int fd = socket_connect_tcp("127.0.0.1", httpd_port, 0, 0);
    if (fd < 0)
        return -1;

    if (swrite(fd, first, strlen(first)) != 0) {
        close(fd);
        return -1;
    }

    for (size_t sent = 0; sent < rest_len; ) {
        usleep(interval);
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        if (poll(&pfd, 1, 0) > 0)
            break;
        size_t len = rest_len - sent < piece ? rest_len - sent : piece;
        if (send(fd, rest + sent, len, MSG_NOSIGNAL) != (ssize_t)len)
            break;
        sent += len;
    }

    return http_fd_status(fd);
}

/* Sends a request and reads the response slowly: up to piece bytes every
 * interval. Returns the size of the response received, or -1. */
static ssize_t http_raw_slow_read(const char *request, size_t piece, useconds_t interval)
{
    int fd = socket_connect_tcp("127.0.0.1", httpd_port, 0, 0);
    if (fd < 0)
        return -1;

    char *buffer = malloc(piece);
    if ((buffer == NULL) || (swrite(fd, request, strlen(request)) != 0)) {
        free(buffer);
        close(fd);
        return -1;
    }

    ssize_t total = 0;
    while (true) {
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        if (poll(&pfd, 1, 5000) <= 0)
            break;
        usleep(interval);
        ssize_t rsize = read(fd, buffer, piece);
        if (rsize <= 0)
            break;
        total += rsize;
    }

    free(buffer);
    close(fd);
    return total;
}

/* The request line is validated as soon as it is complete, also when it
 * arrives in several reads: the server does not wait for the end of the
 * headers (or for the timeout, 30s here) to answer. */
DEF_TEST(server_request_line)
{
    cdtime_t start = cdtime();

    const char *rest = "T / HGTP/1.1\r\n";
    EXPECT_EQ_INT(400, http_raw_paced("GE", rest, strlen(rest), strlen(rest), 30000));
    rest = "TP/2.0\r\n";
    EXPECT_EQ_INT(505, http_raw_paced("GET / HT", rest, strlen(rest), strlen(rest), 30000));
    rest = "\x16\x03\x01 / HTTP/1.1\r\n";
    EXPECT_EQ_INT(400, http_raw_paced("\r\n", rest, strlen(rest), strlen(rest), 30000));
    /* byte by byte */
    rest = "ET /\x01 HTTP/1.1\r\nHost: a\r\n";
    EXPECT_EQ_INT(400, http_raw_paced("G", rest, strlen(rest), 1, 2000));

    OK(cdtime() - start < TIME_T_TO_CDTIME_T(4));

    /* valid requests that arrive in several reads */
    rest = "st: a\r\n\r\n";
    EXPECT_EQ_INT(200, http_raw_paced("GET / HTTP/1.1\r\nHo", rest, strlen(rest), strlen(rest), 30000));
    rest = "ET /path HTTP/1.1\r\nHost: a\r\nX-A: b\r\n\r\n";
    EXPECT_EQ_INT(200, http_raw_paced("G", rest, strlen(rest), 1, 2000));
    rest = "GET /path HTTP/1.1\r\nHost: a\r\n\r\n";
    EXPECT_EQ_INT(200, http_raw_paced("\r\n", rest, strlen(rest), 3, 2000));

    return 0;
}

/* body_timeout and response_timeout are extended for the bytes transferred:
 * only the clients slower than min_rate get the timeout. */
DEF_TEST(server_min_rate)
{

    httpd_listen_t *listen_rate = httpd_listen_init();
    CHECK_NOT_NULL(listen_rate);
    int port = http_test_listen(listen_rate, 8);
    OK(port > 0);

    const size_t size = 100000;
    char *content = malloc(size);
    CHECK_NOT_NULL(content);
    memset(content, 'x', size);
    char head[128];
    ssnprintf(head, sizeof(head),
              "POST /body HTTP/1.1\r\nHost: a\r\nContent-Length: %zu\r\n\r\n", size);
    const char *chunked_head = "POST /body HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n";
    char *chunked = malloc(size + 64);
    CHECK_NOT_NULL(chunked);
    size_t chunked_len = (size_t)sprintf(chunked, "%zx\r\n", size);
    memcpy(chunked + chunked_len, content, size);
    memcpy(chunked + chunked_len + size, "\r\n0\r\n\r\n", 7);
    chunked_len += size + 7;

    int saved_port = httpd_port;

    /* min_rate: 100000 bytes per second, and SIZE_MAX for fixed timeouts */
    size_t rates[] = {100000, SIZE_MAX};
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(rates); i++) {
        bool fixed = rates[i] == SIZE_MAX;
        httpd_config_t config = {
            .body_timeout = MS_TO_CDTIME_T(200),
            .response_timeout = MS_TO_CDTIME_T(200),
            .min_rate = rates[i],
            .keepalive_max_requests = 1,
        };
        httpd_t *httpd_rate = http_test_init(listen_rate, &config, httpd_request, NULL);
        CHECK_NOT_NULL(httpd_rate);
        pthread_t thread;
        EXPECT_EQ_INT(0, pthread_create(&thread, NULL, httpd_config_server, httpd_rate));
        httpd_port = port;

        /* a body that takes 500ms at 200000 bytes per second */
        int status = http_raw_paced(head, content, size, 10000, 50000);
        int status_chunked = http_raw_paced(chunked_head, chunked, chunked_len, 10000, 50000);

        /* a body at 20 bytes per second: the timeout is not extended */
        cdtime_t start = cdtime();
        int status_slow = http_raw_paced(head, content, 100, 1, 50000);
        cdtime_t elapsed = cdtime() - start;

        /* half of the body in 50ms and then nothing: the time earned with
         * it (500ms) cannot be used to stay idle, only the one of the last
         * piece (100ms) */
        cdtime_t start_stall = cdtime();
        int status_stall = http_raw_paced(head, content, size / 2, 10000, 10000);
        cdtime_t elapsed_stall = cdtime() - start_stall;

        /* a response of 32 MiB read in more than 200ms */
        ssize_t response_len = http_raw_slow_read("GET /big HTTP/1.1\r\nHost: a\r\n\r\n",
                                                  2 * 1024 * 1024, 50000);

        httpd_port = saved_port;
        httpd_stop(httpd_rate);
        pthread_join(thread, NULL);
        httpd_free(httpd_rate);

        EXPECT_EQ_INT(fixed ? 408 : 200, status);
        EXPECT_EQ_INT(fixed ? 408 : 200, status_chunked);
        EXPECT_EQ_INT(408, status_slow);
        OK(elapsed >= MS_TO_CDTIME_T(190));
        OK(elapsed < MS_TO_CDTIME_T(900));
        EXPECT_EQ_INT(408, status_stall);
        OK(elapsed_stall >= MS_TO_CDTIME_T(190));
        OK(elapsed_stall < MS_TO_CDTIME_T(550));
        if (fixed) {
            OK(response_len < BIG_RESPONSE_SIZE);
        } else {
            OK(response_len > BIG_RESPONSE_SIZE);
        }
    }

    free(content);
    free(chunked);
    httpd_listen_free(listen_rate);

    return 0;
}

typedef struct {
    int marker;
    int calls;
} http_info_t;

/* Checks the user data and the information of the client: "/unix" is
 * requested through the unix socket and "/tcp" through the TCP socket. */
static void httpd_info_request(httpd_request_t *request, void *user_data)
{
    const char *path = request->path;
    http_info_t *info = user_data;
    bool ok = (info != NULL) && (info->marker == 12345);
    if (ok)
        info->calls++;

    socklen_t address_len = 0;
    const struct sockaddr *address = httpd_request_address(request, &address_len);
    ok = ok && (address != NULL) && (httpd_request_address(request, NULL) == address);

    uid_t uid = (uid_t)-1;
    gid_t gid = (gid_t)-1;

    if (!ok) {
        /* fails below */
    } else if (strcmp(path, "/unix") == 0) {
        ok = (address->sa_family == AF_UNIX) && (address_len >= (socklen_t)sizeof(sa_family_t));
#if defined(__linux__) || defined(HAVE_GETPEEREID)
        ok = ok && (httpd_request_credentials(request, &uid, &gid) == 0) &&
             (uid == geteuid()) && (gid == getegid()) &&
             (httpd_request_credentials(request, NULL, NULL) == 0);
#endif
    } else if (strcmp(path, "/tcp") == 0) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)(const void *)address;
        ok = (address->sa_family == AF_INET) && (address_len == (socklen_t)sizeof(*sin)) &&
             (sin->sin_addr.s_addr == htonl(INADDR_LOOPBACK)) && (sin->sin_port != 0);
        /* there are no credentials in a TCP connection */
        errno = 0;
        ok = ok && (httpd_request_credentials(request, &uid, &gid) == -1) && (errno == ENOTSUP) &&
             (uid == (uid_t)-1);
    } else {
        ok = false;
    }

    httpd_response(request, ok ? 200 : 500, NULL, NULL, 0);
}

static void *httpd_info_server(void *arg)
{
    httpd_loop(arg);
    return NULL;
}

/* The callback gets the user data of http_test_init() and it can ask for the
 * address and the credentials of the client. */
DEF_TEST(server_client_info)
{
    char dir[] = "/tmp/test_libhttp_XXXXXX";
    CHECK_NOT_NULL(mkdtemp(dir));
    char path[128];
    ssnprintf(path, sizeof(path), "%s/httpd.sock", dir);


    /* a server with a unix socket and a TCP socket */
    httpd_listen_t *listen_info = httpd_listen_init();
    CHECK_NOT_NULL(listen_info);
    EXPECT_EQ_INT(0, http_test_listen_unix(listen_info, path, 0600, false));
    int port = http_test_listen(listen_info, 8);
    OK(port > 0);

    http_info_t info = {.marker = 12345};
    httpd_t *httpd_info = http_test_init(listen_info, &http_test_close_config,
                                        httpd_info_request, &info);
    CHECK_NOT_NULL(httpd_info);

    pthread_t thread;
    EXPECT_EQ_INT(0, pthread_create(&thread, NULL, httpd_info_server, httpd_info));

    const char *unix_request = "GET /unix HTTP/1.1\r\nHost: a\r\n\r\n";
    int unix_status = -1;
    int fd = socket_connect_unix_stream(path, 0);
    if ((fd >= 0) && (swrite(fd, unix_request, strlen(unix_request)) == 0)) {
        unix_status = http_fd_status(fd);
    } else if (fd >= 0) {
        close(fd);
    }

    int saved_port = httpd_port;
    httpd_port = port;
    int tcp_status = http_raw_status("GET /tcp HTTP/1.1\r\nHost: a\r\n\r\n");
    /* the socket does not match the path */
    int other_status = http_raw_status("GET /unix HTTP/1.1\r\nHost: a\r\n\r\n");
    httpd_port = saved_port;

    httpd_stop(httpd_info);
    pthread_join(thread, NULL);
    httpd_free(httpd_info);
    httpd_listen_free(listen_info);

    EXPECT_EQ_INT(200, unix_status);
    EXPECT_EQ_INT(200, tcp_status);
    EXPECT_EQ_INT(500, other_status);
    EXPECT_EQ_INT(3, info.calls);

    /* outside a request there is no client */
    OK(httpd_request_address(NULL, NULL) == NULL);
    EXPECT_EQ_INT(-1, httpd_request_credentials(NULL, NULL, NULL));

    EXPECT_EQ_INT(0, unlink(path));
    EXPECT_EQ_INT(0, rmdir(dir));

    return 0;
}

static void *http_nap_client_thread(void *arg)
{
    int *status = arg;
    *status = http_raw_status("GET /nap HTTP/1.1\r\nHost: a\r\n\r\n");
    return NULL;
}

/* While the callback of a request runs the server does not read from the
 * other clients: that time does not count for their timeouts. */
DEF_TEST(server_slow_callback)
{

    httpd_listen_t *listen_slow = httpd_listen_init();
    CHECK_NOT_NULL(listen_slow);
    int port = http_test_listen(listen_slow, 8);
    OK(port > 0);

    /* the callback of /nap takes 500ms, more than the timeouts */
    httpd_config_t config = {
        .head_timeout = MS_TO_CDTIME_T(300),
        .body_timeout = MS_TO_CDTIME_T(300),
        .keepalive_max_requests = 1,
    };
    httpd_t *httpd_slow = http_test_init(listen_slow, &config, httpd_request, NULL);
    CHECK_NOT_NULL(httpd_slow);

    pthread_t thread;
    EXPECT_EQ_INT(0, pthread_create(&thread, NULL, httpd_config_server, httpd_slow));

    /* http_raw() connects to httpd_port */
    int saved_port = httpd_port;
    httpd_port = port;

    /* a body that needs several reads */
    size_t size = 1024 * 1024;
    char *content = malloc(size);
    CHECK_NOT_NULL(content);
    memset(content, 'x', size);

    /* a client is waiting for the body when the slow request arrives */
    int fd = socket_connect_tcp("127.0.0.1", httpd_port, 0, 0);
    OK(fd >= 0);
    char head[128];
    int head_len = ssnprintf(head, sizeof(head),
                             "POST /body HTTP/1.1\r\nHost: a\r\nContent-Length: %zu\r\n\r\n", size);
    EXPECT_EQ_INT(0, swrite(fd, head, (size_t)head_len));
    usleep(30000);

    /* nothing is checked until the thread ends: a failed check returns */
    int nap_status = -1;
    pthread_t nap_thread;
    EXPECT_EQ_INT(0, pthread_create(&nap_thread, NULL, http_nap_client_thread, &nap_status));
    usleep(30000);

    /* the body is sent in time, while the server is in the callback */
    int body_status = swrite(fd, content, size);

    char response[1024];
    size_t len = 0;
    while (len < sizeof(response) - 1) {
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        if (poll(&pfd, 1, 5000) <= 0)
            break;
        ssize_t rsize = read(fd, response + len, sizeof(response) - 1 - len);
        if (rsize <= 0)
            break;
        len += (size_t)rsize;
    }
    response[len] = '\0';
    close(fd);

    pthread_join(nap_thread, NULL);
    EXPECT_EQ_INT(200, nap_status);
    EXPECT_EQ_INT(0, body_status);
    OK(strncmp(response, "HTTP/1.1 200 ", strlen("HTTP/1.1 200 ")) == 0);

    /* the timeouts still work: only the time of the callbacks is excluded */
    cdtime_t start = cdtime();
    EXPECT_EQ_INT(408, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 10\r\n\r\n"));
    cdtime_t elapsed = cdtime() - start;
    OK(elapsed >= MS_TO_CDTIME_T(290));
    OK(elapsed < MS_TO_CDTIME_T(800));

    free(content);

    httpd_port = saved_port;

    httpd_stop(httpd_slow);
    pthread_join(thread, NULL);
    httpd_free(httpd_slow);
    httpd_listen_free(listen_slow);

    return 0;
}

#define SHARED_SERVERS 4

typedef struct {
    useconds_t delay;
    int status;
} http_slow_client_t;

static void *http_slow_client_thread(void *arg)
{
    http_slow_client_t *slow = arg;

    usleep(slow->delay);
    slow->status = http_raw_status("GET /sleep HTTP/1.1\r\nHost: a\r\n\r\n");

    return NULL;
}

/* Several servers, each one in its own thread, share a listen socket: slow
 * requests are served at the same time. */
DEF_TEST(server_shared_listen)
{

    httpd_listen_t *listen_shared = httpd_listen_init();
    CHECK_NOT_NULL(listen_shared);
    int port = http_test_listen(listen_shared, 8);
    OK(port > 0);

    httpd_config_t config = { .max_accept = 1, .keepalive_max_requests = 1 };
    httpd_t *servers[SHARED_SERVERS];
    pthread_t threads[SHARED_SERVERS];
    for (size_t i = 0; i < SHARED_SERVERS; i++) {
        servers[i] = http_test_init(listen_shared, &config, httpd_request, NULL);
        CHECK_NOT_NULL(servers[i]);
        EXPECT_EQ_INT(0, pthread_create(&threads[i], NULL, httpd_config_server, servers[i]));
    }

    /* http_raw() connects to httpd_port */
    int saved_port = httpd_port;
    httpd_port = port;

    /* every request takes 100ms: one after another they would need 400ms */
    http_slow_client_t clients[SHARED_SERVERS];
    pthread_t client_threads[SHARED_SERVERS];
    cdtime_t start = cdtime();
    for (size_t i = 0; i < SHARED_SERVERS; i++) {
        clients[i] = (http_slow_client_t){.delay = (useconds_t)(i * 10000), .status = -1};
        EXPECT_EQ_INT(0, pthread_create(&client_threads[i], NULL,
                                        http_slow_client_thread, &clients[i]));
    }
    for (size_t i = 0; i < SHARED_SERVERS; i++) {
        pthread_join(client_threads[i], NULL);
        EXPECT_EQ_INT(200, clients[i].status);
    }
    cdtime_t elapsed = cdtime() - start;
    OK(elapsed >= MS_TO_CDTIME_T(100));
    OK(elapsed < MS_TO_CDTIME_T(300));

    /* many requests: all of them are answered, whichever server accepts them */
    for (int i = 0; i < 100; i++)
        EXPECT_EQ_INT(200, http_raw_status("GET / HTTP/1.1\r\nHost: a\r\n\r\n"));

    httpd_port = saved_port;

    for (size_t i = 0; i < SHARED_SERVERS; i++)
        httpd_stop(servers[i]);
    for (size_t i = 0; i < SHARED_SERVERS; i++) {
        pthread_join(threads[i], NULL);
        httpd_free(servers[i]);
    }
    httpd_listen_free(listen_shared);

    return 0;
}

/* The timeout is a limit for the whole operation, also when the data
 * arrives little by little. */
DEF_TEST(client_timeout)
{
    /* faster and slower than the resolution of the timeout (1ms) */
    useconds_t intervals[] = {200, 700, 3000};

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(intervals); i++) {
        int fds[2];
        EXPECT_EQ_INT(0, socketpair(AF_UNIX, SOCK_STREAM, 0, fds));

        /* it would take more than a second to send the response */
        http_drip_t drip = {.fd = fds[1], .count = 1000000 / (int)intervals[i] + 1000,
                            .interval = intervals[i]};
        pthread_t thread;
        EXPECT_EQ_INT(0, pthread_create(&thread, NULL, http_drip_thread, &drip));

        http_response_t response = {0};
        cdtime_t start = cdtime();
        EXPECT_EQ_INT(-1, http_test_client_get(fds[0], &response, 200));
        EXPECT_EQ_INT(HTTP_ERROR_TIMEOUT, http_test_error);
        cdtime_t elapsed = cdtime() - start;
        OK(elapsed >= MS_TO_CDTIME_T(190));
        OK(elapsed < MS_TO_CDTIME_T(600));
        OK(response.content == NULL);

        close(fds[0]);
        pthread_join(thread, NULL);
        close(fds[1]);
    }

    /* without timeout there is no limit: a slow response is read whole */
    int fds[2];
    EXPECT_EQ_INT(0, socketpair(AF_UNIX, SOCK_STREAM, 0, fds));
    http_drip_t drip = {.fd = fds[1], .count = 40, .interval = 10000};
    pthread_t thread;
    EXPECT_EQ_INT(0, pthread_create(&thread, NULL, http_drip_thread, &drip));
    http_response_t response = {0};
    EXPECT_EQ_INT(0, http_test_client_get(fds[0], &response, 0));
    EXPECT_EQ_INT(40, (int)response.content_length);
    http_response_reset(&response);
    close(fds[0]);
    pthread_join(thread, NULL);
    close(fds[1]);

    return 0;
}

DEF_TEST(server_unix_socket)
{
    char dir[] = "/tmp/test_libhttp_XXXXXX";
    CHECK_NOT_NULL(mkdtemp(dir));

    char path[128];
    ssnprintf(path, sizeof(path), "%s/httpd.sock", dir);

    /* a file that is not a socket is never deleted */
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    OK(fd >= 0);
    close(fd);

    httpd_listen_t *listen_unix = httpd_listen_init();
    CHECK_NOT_NULL(listen_unix);
    EXPECT_EQ_INT(-1, http_test_listen_unix(listen_unix, path, 0600, true));
    struct stat st = {0};
    EXPECT_EQ_INT(0, lstat(path, &st));
    OK(S_ISREG(st.st_mode));
    EXPECT_EQ_INT(0, unlink(path));

    EXPECT_EQ_INT(0, http_test_listen_unix(listen_unix, path, 0600, true));
    EXPECT_EQ_INT(0, lstat(path, &st));
    OK(S_ISSOCK(st.st_mode));
    EXPECT_EQ_INT(0600, (int)(st.st_mode & 0777));
    httpd_listen_free(listen_unix);

    /* the socket of a previous run is only replaced if it is asked for */
    listen_unix = httpd_listen_init();
    CHECK_NOT_NULL(listen_unix);
    EXPECT_EQ_INT(-1, http_test_listen_unix(listen_unix, path, 0600, false));
    EXPECT_EQ_INT(0, lstat(path, &st));
    EXPECT_EQ_INT(0, http_test_listen_unix(listen_unix, path, 0640, true));
    EXPECT_EQ_INT(0, lstat(path, &st));
    OK(S_ISSOCK(st.st_mode));
    EXPECT_EQ_INT(0640, (int)(st.st_mode & 0777));

    /* the socket of a server that is listening is never replaced */
    httpd_listen_t *listen_other = httpd_listen_init();
    CHECK_NOT_NULL(listen_other);
    int other_status = http_test_listen_unix(listen_other, path, 0600, true);
    int other_errno = errno;
    EXPECT_EQ_INT(-1, other_status);
    EXPECT_EQ_INT(EADDRINUSE, other_errno);
    EXPECT_EQ_INT(0, httpd_listen_num(listen_other));
    httpd_listen_free(listen_other);
    EXPECT_EQ_INT(0, lstat(path, &st));
    OK(S_ISSOCK(st.st_mode));
    EXPECT_EQ_INT(0640, (int)(st.st_mode & 0777));

    /* a server without clients can be stopped at any time */
    httpd_t *httpd_unix = http_test_init(listen_unix, &http_test_close_config,
                                        httpd_request, NULL);
    CHECK_NOT_NULL(httpd_unix);
    httpd_stop(httpd_unix);
    EXPECT_EQ_INT(0, httpd_loop(httpd_unix));
    httpd_free(httpd_unix);
    httpd_listen_free(listen_unix);

    EXPECT_EQ_INT(0, unlink(path));
    EXPECT_EQ_INT(0, rmdir(dir));

    return 0;
}

DEF_TEST(client_fetch)
{
    http_response_t response = {0};

    EXPECT_EQ_INT(0, http_test_fetch(HTTP_METHOD_POST, "/path?q=1", "hello", 5, NULL, &response));
    EXPECT_EQ_INT(200, response.status_code);
    EXPECT_EQ_INT(HTTP_VERSION_1_1, response.version);
    EXPECT_EQ_STR("text/plain", http_header_get(&response.headers, "Content-Type"));
    EXPECT_EQ_STR("close", http_header_get(&response.headers, "Connection"));
    /* headers that are not in the list of known headers */
    EXPECT_EQ_STR("one, two", http_header_get(&response.headers, "x-test"));
    CHECK_NOT_NULL(response.content);
    EXPECT_EQ_INT((int)strlen(response.content), (int)response.content_length);
    OK(strstr(response.content, "method=POST path=/path?q=1 length=5\n") != NULL);
    OK(strstr(response.content, "\nHost: localhost\n") != NULL);
    OK(strstr(response.content, "\nX-Request: test\n") != NULL);
    OK(strstr(response.content, "\nContent-Length: 5\n") != NULL);
    OK(strstr(response.content, "\ncontent=hello\n") != NULL);
    http_response_reset(&response);
    OK(response.content == NULL);
    EXPECT_EQ_INT(0, (int)response.headers.num);
    /* nothing of the response is left */
    EXPECT_EQ_INT(0, response.status_code);
    EXPECT_EQ_INT(HTTP_VERSION_UNKNOWN, response.version);

    /* a GET request has no Content-Length */
    EXPECT_EQ_INT(0, http_test_fetch(HTTP_METHOD_GET, "/path", NULL, 0, NULL, &response));
    EXPECT_EQ_INT(200, response.status_code);
    CHECK_NOT_NULL(response.content);
    OK(strstr(response.content, "Content-Length") == NULL);
    http_response_reset(&response);

    /* the response to HEAD has Content-Length but not content */
    EXPECT_EQ_INT(0, http_test_fetch(HTTP_METHOD_HEAD, "/path", NULL, 0, NULL, &response));
    EXPECT_EQ_INT(200, response.status_code);
    OK(response.content == NULL);
    EXPECT_EQ_INT(0, (int)response.content_length);
    CHECK_NOT_NULL(http_header_get(&response.headers, "Content-Length"));
    http_response_reset(&response);

    /* the content of an error */
    EXPECT_EQ_INT(0, http_test_fetch(HTTP_METHOD_GET, "/missing", NULL, 0, NULL, &response));
    EXPECT_EQ_INT(404, response.status_code);
    EXPECT_EQ_STR("not found", response.content);
    http_response_reset(&response);

    /* a status code without a standard reason phrase */
    EXPECT_EQ_INT(0, http_test_fetch(HTTP_METHOD_GET, "/teapot", NULL, 0, NULL, &response));
    EXPECT_EQ_INT(418, response.status_code);
    EXPECT_EQ_STR("teapot", response.content);
    http_response_reset(&response);

    /* the response to a request rejected before reading its content */
    size_t size = 17 * 1024 * 1024;
    char *data = calloc(1, size);
    CHECK_NOT_NULL(data);
    int status = http_test_fetch(HTTP_METHOD_POST, "/path", data, size, NULL, &response);
    free(data);
    EXPECT_EQ_INT(0, status);
    EXPECT_EQ_INT(413, response.status_code);
    http_response_reset(&response);

    /* a response that is used again without being reset: the previous one
     * is freed */
    EXPECT_EQ_INT(0, http_test_fetch(HTTP_METHOD_GET, "/first", NULL, 0, NULL, &response));
    int num_headers = (int)response.headers.num;
    EXPECT_EQ_INT(0, http_test_fetch(HTTP_METHOD_GET, "/second", NULL, 0, NULL, &response));
    EXPECT_EQ_INT(num_headers, (int)response.headers.num);
    EXPECT_EQ_STR("one, two", http_header_get(&response.headers, "x-test"));
    OK((response.content != NULL) && (strstr(response.content, " path=/second ") != NULL));
    http_response_reset(&response);

    /* invalid requests are not sent */
    EXPECT_EQ_INT(-1, http_test_fetch(HTTP_METHOD_CONNECT, "a:80", NULL, 0, NULL, &response));
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_REQUEST, http_test_error);
    EXPECT_EQ_INT(-1, http_test_fetch(HTTP_METHOD_GET, "/with space", NULL, 0, NULL, &response));
    EXPECT_EQ_INT(-1, http_test_fetch(HTTP_METHOD_GET, "", NULL, 0, NULL, &response));
    EXPECT_EQ_INT(-1, http_test_fetch(HTTP_METHOD_UNKNOWN, "/", NULL, 0, NULL, &response));

    return 0;
}

DEF_TEST(client_response)
{
    http_response_t response = {0};

    /* Content-Length */
    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello",
                                        false, &response));
    EXPECT_EQ_INT(200, response.status_code);
    EXPECT_EQ_INT(5, (int)response.content_length);
    EXPECT_EQ_STR("hello", response.content);
    http_response_reset(&response);

    /* chunked */
    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                                        "5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n", false, &response));
    EXPECT_EQ_INT(11, (int)response.content_length);
    EXPECT_EQ_STR("hello world", response.content);
    http_response_reset(&response);

    /* until the server closes the connection */
    EXPECT_EQ_INT(0, http_test_response("HTTP/1.0 200 OK\r\nX-Custom: value\r\n\r\nhello",
                                        true, &response));
    EXPECT_EQ_INT(HTTP_VERSION_1_0, response.version);
    EXPECT_EQ_INT(5, (int)response.content_length);
    EXPECT_EQ_STR("hello", response.content);
    EXPECT_EQ_STR("value", http_header_get(&response.headers, "X-Custom"));
    http_response_reset(&response);

    /* interim responses are skipped */
    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 100 Continue\r\n\r\n"
                                        "HTTP/1.1 103 Early Hints\r\nLink: </a>\r\n\r\n"
                                        "HTTP/1.1 201 Created\r\nContent-Length: 2\r\n\r\nok",
                                        false, &response));
    EXPECT_EQ_INT(201, response.status_code);
    EXPECT_EQ_STR("ok", response.content);
    OK(http_header_get(&response.headers, "Link") == NULL);
    http_response_reset(&response);

    /* responses without content */
    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 204 No Content\r\n\r\n", false, &response));
    EXPECT_EQ_INT(204, response.status_code);
    OK(response.content == NULL);
    http_response_reset(&response);
    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 304 Not Modified\r\nContent-Length: 10\r\n\r\n",
                                        false, &response));
    EXPECT_EQ_INT(304, response.status_code);
    OK(response.content == NULL);
    http_response_reset(&response);
    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n",
                                        false, &response));
    OK(response.content == NULL);
    http_response_reset(&response);

    /* unknown status code and repeated headers */
    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 418 I'm a teapot\r\nContent-Length: 3\r\n"
                                        "Set-Cookie: a=1\r\nSet-Cookie: b=2\r\n"
                                        "Vary: Accept\r\nVary: Origin\r\n\r\nabc",
                                        false, &response));
    /* the status code is kept as received */
    EXPECT_EQ_INT(418, response.status_code);
    EXPECT_EQ_INT(4, (int)response.headers.num);
    EXPECT_EQ_STR("Accept, Origin", http_header_get(&response.headers, "Vary"));
    http_response_reset(&response);

    /* the lines of a folded header are joined with a space */
    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 200 OK\r\nX-Folded: one\r\n two\r\n\t three \r\n"
                                        "X-Empty:\r\n value\r\nContent-Length:\r\n 3\r\n\r\nabc",
                                        false, &response));
    EXPECT_EQ_INT(3, (int)response.headers.num);
    EXPECT_EQ_STR("one two three", http_header_get(&response.headers, "X-Folded"));
    EXPECT_EQ_STR("value", http_header_get(&response.headers, "X-Empty"));
    EXPECT_EQ_STR("abc", response.content);
    http_response_reset(&response);

    /* chunked must be the final transfer coding, as a whole element */
    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip , Chunked \r\n\r\n"
                                        "3\r\nabc\r\n0\r\n\r\n", false, &response));
    EXPECT_EQ_STR("abc", response.content);
    http_response_reset(&response);
    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 200 OK\r\nTransfer-Encoding: xchunked\r\n\r\n"
                                        "3\r\nabc\r\n0\r\n\r\n", true, &response));
    EXPECT_EQ_STR("3\r\nabc\r\n0\r\n\r\n", response.content);
    http_response_reset(&response);
    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked, gzip\r\n\r\n"
                                        "raw", true, &response));
    EXPECT_EQ_STR("raw", response.content);
    http_response_reset(&response);

    /* a chunked content with a bare LF is rejected */
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                                         "3\nabc\r\n0\r\n\r\n", false, &response));

    /* headers longer than the read buffer */
    char *data = malloc(16384);
    CHECK_NOT_NULL(data);
    size_t len = (size_t)ssnprintf(data, 64, "HTTP/1.1 200 OK\r\nX-Long: ");
    memset(data + len, 'x', 10000);
    strcpy(data + len + 10000, "\r\nContent-Length: 2\r\n\r\nok");
    int status = http_test_response(data, false, &response);
    free(data);
    EXPECT_EQ_INT(0, status);
    EXPECT_EQ_STR("ok", response.content);
    const char *value = http_header_get(&response.headers, "X-Long");
    CHECK_NOT_NULL(value);
    EXPECT_EQ_INT(10000, (int)strlen(value));
    http_response_reset(&response);

    /* errors: nothing has to be freed */
    EXPECT_EQ_INT(-1, http_test_response("garbage\r\n\r\n", false, &response));
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nContent-Length: x\r\n\r\n",
                                         false, &response));
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nContent-Length: 1\r\n"
                                         "Content-Length: 2\r\n\r\nab", false, &response));
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                                         "zz\r\n", false, &response));
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                                         "5 junk\r\nhello\r\n0\r\n\r\n", false, &response));
    /* status codes out of range */
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 099 Low\r\nContent-Length: 0\r\n\r\n",
                                         false, &response));
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 600 High\r\nContent-Length: 0\r\n\r\n",
                                         false, &response));
    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 599 Last\r\nContent-Length: 0\r\n\r\n",
                                        false, &response));
    EXPECT_EQ_INT(599, response.status_code);
    http_response_reset(&response);
    /* the connection is closed before the end of the response */
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nContent-Le", true, &response));
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhel",
                                         true, &response));
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                                         "5\r\nhel", true, &response));
    /* timeout waiting for the rest of the response */
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhel",
                                         false, &response));
    OK(response.content == NULL);
    EXPECT_EQ_INT(0, (int)response.headers.num);

    return 0;
}

/* Fake server that sends a head followed by size bytes of content. */
typedef struct {
    int fd;
    const char *head;
    size_t size;
} http_bulk_t;

static void *http_bulk_thread(void *arg)
{
    http_bulk_t *bulk = arg;
    char block[65536];
    memset(block, 'x', sizeof(block));

    http_fake_read_request(bulk->fd);

    if (swrite(bulk->fd, bulk->head, strlen(bulk->head)) == 0) {
        for (size_t sent = 0; sent < bulk->size; ) {
            size_t len = bulk->size - sent < sizeof(block) ? bulk->size - sent : sizeof(block);
            ssize_t wsize = send(bulk->fd, block, len, MSG_NOSIGNAL);
            if (wsize <= 0)
                break;
            sent += (size_t)wsize;
        }
    }

    close(bulk->fd);
    return NULL;
}

/* Reads a response with size bytes of content sent by a fake server. */
static int http_test_bulk(const char *head, size_t size, http_response_t *response)
{
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0)
        return -1;

    http_bulk_t bulk = { .fd = fds[1], .head = head, .size = size };
    pthread_t thread;
    if (pthread_create(&thread, NULL, http_bulk_thread, &bulk) != 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }

    int status = http_test_client_get(fds[0], response, 30000);

    close(fds[0]);
    pthread_join(thread, NULL);

    return status;
}

typedef struct {
    int fd;
    const char *data;
    size_t size;
} http_send_t;

static void *http_send_thread(void *arg)
{
    http_send_t *send_data = arg;
    http_fake_read_request(send_data->fd);
    (void)swrite(send_data->fd, send_data->data, send_data->size);
    close(send_data->fd);
    return NULL;
}

/* A content sent in chunks of a byte is valid, whatever its size is. */
DEF_TEST(client_small_chunks)
{
    const char *head = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n";
    size_t head_len = strlen(head);
    const int chunks = 100000;

    char *data = malloc(head_len + (size_t)chunks * 6 + 16);
    CHECK_NOT_NULL(data);
    memcpy(data, head, head_len);
    char *ptr = data + head_len;
    for (int i = 0; i < chunks; i++, ptr += 6)
        memcpy(ptr, "1\r\na\r\n", 6);
    memcpy(ptr, "0\r\n\r\n", 5);
    ptr += 5;

    int fds[2];
    EXPECT_EQ_INT(0, socketpair(AF_UNIX, SOCK_STREAM, 0, fds));
    http_send_t send_data = { .fd = fds[1], .data = data, .size = (size_t)(ptr - data) };
    pthread_t thread;
    EXPECT_EQ_INT(0, pthread_create(&thread, NULL, http_send_thread, &send_data));

    http_response_t response = {0};
    EXPECT_EQ_INT(0, http_test_client_get(fds[0], &response, 30000));
    EXPECT_EQ_INT(200, response.status_code);
    EXPECT_EQ_INT(chunks, (int)response.content_length);
    OK((response.content != NULL) && (strlen(response.content) == (size_t)chunks));
    http_response_reset(&response);

    close(fds[0]);
    pthread_join(thread, NULL);
    free(data);

    return 0;
}

/* The reason of a failure is the error returned. */
DEF_TEST(client_errno)
{
    http_response_t response = {0};

    /* The connection is closed before the response, in the headers and in
     * the content. */
    EXPECT_EQ_INT(-1, http_test_response("", true, &response));
    EXPECT_EQ_INT(HTTP_ERROR_CLOSED, http_test_error);
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nContent-Le", true, &response));
    EXPECT_EQ_INT(HTTP_ERROR_CLOSED, http_test_error);
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhel",
                                         true, &response));
    EXPECT_EQ_INT(HTTP_ERROR_CLOSED, http_test_error);
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                                         "5\r\nhel", true, &response));
    EXPECT_EQ_INT(HTTP_ERROR_CLOSED, http_test_error);

    /* The server does not send the rest of the response. */
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhel",
                                         false, &response));
    EXPECT_EQ_INT(HTTP_ERROR_TIMEOUT, http_test_error);

    /* Responses that are not valid. */
    EXPECT_EQ_INT(-1, http_test_response("SSH-2.0-OpenSSH\r\n", true, &response));
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_RESPONSE, http_test_error);
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 999 Unknown\r\n\r\n", true, &response));
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_RESPONSE, http_test_error);
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nContent-Length: 5x\r\n\r\nhello",
                                         true, &response));
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_RESPONSE, http_test_error);
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
                                         "Content-Length: 6\r\n\r\nhello", true, &response));
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_RESPONSE, http_test_error);
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                                         "5 junk\r\nhello\r\n0\r\n\r\n", true, &response));
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_RESPONSE, http_test_error);

    /* Headers that are too long. */
    EXPECT_EQ_INT(-1, http_test_bulk("HTTP/1.1 200 OK\r\nX-Long: ", 128 * 1024, &response));
    EXPECT_EQ_INT(HTTP_ERROR_TOO_LARGE, http_test_error);

    /* Too many headers: 64 are accepted. */
    {
        buf_t many = BUF_CREATE;
        int status = buf_put(&many, "HTTP/1.1 200 OK\r\n", strlen("HTTP/1.1 200 OK\r\n"));
        for (int i = 0; i < 63; i++) {
            char header[32];
            int len = ssnprintf(header, sizeof(header), "X-H%d: v\r\n", i);
            status |= buf_put(&many, header, (size_t)len);
        }
        size_t pos = buf_len(&many);
        status |= buf_put(&many, "Content-Length: 0\r\n\r\n", strlen("Content-Length: 0\r\n\r\n") + 1);
        EXPECT_EQ_INT(0, status);
        EXPECT_EQ_INT(0, http_test_response((char *)many.ptr, true, &response));
        EXPECT_EQ_INT(64, (int)response.headers.num);
        http_response_reset(&response);

        many.pos = pos;
        status |= buf_put(&many, "X-Last: v\r\nContent-Length: 0\r\n\r\n",
                          strlen("X-Last: v\r\nContent-Length: 0\r\n\r\n") + 1);
        EXPECT_EQ_INT(0, status);
        EXPECT_EQ_INT(-1, http_test_response((char *)many.ptr, true, &response));
        EXPECT_EQ_INT(HTTP_ERROR_TOO_LARGE, http_test_error);
        buf_destroy(&many);
    }

    /* A request that is not valid is not sent. */
    int fds[2];
    EXPECT_EQ_INT(0, socketpair(AF_UNIX, SOCK_STREAM, 0, fds));
    http_client_t *client = http_client_init(fds[0], NULL);
    CHECK_NOT_NULL(client);

    http_request_t request = {
        .method = HTTP_METHOD_GET, .target = "/a b", .version = HTTP_VERSION_1_1
    };
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_REQUEST, http_client_fetch(client, &request, &response));
    request.target = "/";
    request.version = HTTP_VERSION_UNKNOWN;
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_REQUEST, http_client_fetch(client, &request, &response));

    /* No request can have more than one Host header. */
    http_header_t host_headers[] = {
        { .name = "Accept", .value = "*/*" },
        { .name = "host", .value = "localhost" },
        { .name = "Host", .value = "localhost" },
    };
    request = (http_request_t){
        .method = HTTP_METHOD_GET, .target = "/", .version = HTTP_VERSION_1_1,
        .headers.num = 3, .headers.ptr = host_headers,
    };
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_REQUEST, http_client_fetch(client, &request, &response));
    request.version = HTTP_VERSION_1_0;
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_REQUEST, http_client_fetch(client, &request, &response));

    /* A header that cannot be written and headers without an array. */
    http_header_t bad_headers[] = {
        { .name = "X-Bad", .value = "a\r\nb" },
    };
    request = (http_request_t){
        .method = HTTP_METHOD_GET, .target = "/", .version = HTTP_VERSION_1_1,
        .headers = HTTP_HEADER_VIEW(bad_headers),
    };
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_REQUEST, http_client_fetch(client, &request, &response));
    request.headers.ptr = NULL;
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_REQUEST, http_client_fetch(client, &request, &response));

    /* A content length without content. */
    request = (http_request_t){
        .method = HTTP_METHOD_POST, .target = "/", .version = HTTP_VERSION_1_1,
        .headers.num = 2, .headers.ptr = host_headers,
        .content = NULL, .content_length = 5,
    };
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_REQUEST, http_client_fetch(client, &request, &response));

    EXPECT_EQ_INT(HTTP_ERROR_INVALID_REQUEST, http_client_fetch(NULL, &request, &response));
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_REQUEST, http_client_fetch(client, NULL, &response));
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_REQUEST, http_client_fetch(client, &request, NULL));

    /* Nothing was sent by the invalid requests, so the connection can still
     * be used. The valid ones: with the Host header of the request and with
     * the one of the client, which is the first header. */
    OK(http_client_is_open(client));
    const char *ok_response = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";
    EXPECT_EQ_INT(0, swrite(fds[1], ok_response, strlen(ok_response)));
    request.content = "hello";
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    http_response_reset(&response);
    OK(http_client_is_open(client));

    EXPECT_EQ_INT(0, swrite(fds[1], ok_response, strlen(ok_response)));
    request = (http_request_t){
        .method = HTTP_METHOD_GET, .target = "/", .version = HTTP_VERSION_1_0,
        .headers.num = 1, .headers.ptr = host_headers,
    };
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    http_response_reset(&response);
    http_client_free(client);

    const char *sent = "POST / HTTP/1.1\r\nAccept: */*\r\nhost: localhost\r\n"
                       "Content-Length: 5\r\n\r\nhello"
                       "GET / HTTP/1.0\r\nHost: localhost\r\nAccept: */*\r\n\r\n";
    char received[256] = "";
    ssize_t received_len = recv(fds[1], received, sizeof(received) - 1, MSG_DONTWAIT);
    EXPECT_EQ_INT((int)strlen(sent), (int)received_len);
    EXPECT_EQ_STR(sent, received);

    /* The host of the client. */
    http_client_config_t config = { .host = "example.com:8080" };
    client = http_client_init(fds[0], &config);
    CHECK_NOT_NULL(client);
    EXPECT_EQ_INT(0, swrite(fds[1], ok_response, strlen(ok_response)));
    request = (http_request_t){
        .method = HTTP_METHOD_GET, .target = "/", .version = HTTP_VERSION_1_1,
    };
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    http_response_reset(&response);
    http_client_free(client);

    sent = "GET / HTTP/1.1\r\nHost: example.com:8080\r\n\r\n";
    memset(received, 0, sizeof(received));
    received_len = recv(fds[1], received, sizeof(received) - 1, MSG_DONTWAIT);
    EXPECT_EQ_INT((int)strlen(sent), (int)received_len);
    EXPECT_EQ_STR(sent, received);

    close(fds[0]);
    close(fds[1]);

    OK(response.content == NULL);
    EXPECT_EQ_INT(0, (int)response.headers.num);

    /* Every error has a description. */
    for (int error = HTTP_OK; error <= HTTP_ERROR_ABORTED; error++) {
        const char *str = http_strerror((http_error_t)error);
        OK((str != NULL) && (str[0] != '\0'));
        for (int other = HTTP_OK; other < error; other++)
            OK(strcmp(str, http_strerror((http_error_t)other)) != 0);
    }
    CHECK_NOT_NULL(http_strerror((http_error_t)1000));

    return 0;
}

/* The maximum size of the content is set in the client. */
DEF_TEST(client_max_content)
{
    const size_t mib = 1024 * 1024;
    char head[128];

    /* The default limit is 64 MiB, whatever delimits the content. */
    http_response_t response = {0};
    ssnprintf(head, sizeof(head), "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\n\r\n", 64 * mib);
    EXPECT_EQ_INT(0, http_test_bulk(head, 64 * mib, &response));
    EXPECT_EQ_INT(1, response.content_length == 64 * mib);
    http_response_reset(&response);

    ssnprintf(head, sizeof(head), "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\n\r\n", 64 * mib + 1);
    EXPECT_EQ_INT(-1, http_test_bulk(head, 64 * mib + 1, &response));
    EXPECT_EQ_INT(HTTP_ERROR_TOO_LARGE, http_test_error);

    /* Also when the content is delimited by the end of the connection. */
    EXPECT_EQ_INT(0, http_test_bulk("HTTP/1.1 200 OK\r\n\r\n", 64 * mib, &response));
    EXPECT_EQ_INT(1, response.content_length == 64 * mib);
    http_response_reset(&response);
    EXPECT_EQ_INT(-1, http_test_bulk("HTTP/1.1 200 OK\r\n\r\n", 64 * mib + 1, &response));
    EXPECT_EQ_INT(HTTP_ERROR_TOO_LARGE, http_test_error);

    /* A larger limit. */
    http_test_max_content = 80 * mib;
    ssnprintf(head, sizeof(head), "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\n\r\n", 72 * mib);
    EXPECT_EQ_INT(0, http_test_bulk(head, 72 * mib, &response));
    EXPECT_EQ_INT(1, response.content_length == 72 * mib);
    EXPECT_EQ_INT('x', ((char *)response.content)[72 * mib - 1]);
    EXPECT_EQ_INT('\0', ((char *)response.content)[72 * mib]);

    http_response_reset(&response);

    /* A content delimited by the end of the connection. */
    http_test_max_content = mib;
    EXPECT_EQ_INT(0, http_test_bulk("HTTP/1.1 200 OK\r\n\r\n", mib, &response));
    EXPECT_EQ_INT(1, response.content_length == mib);
    http_response_reset(&response);
    EXPECT_EQ_INT(-1, http_test_bulk("HTTP/1.1 200 OK\r\n\r\n", mib + 1, &response));
    EXPECT_EQ_INT(HTTP_ERROR_TOO_LARGE, http_test_error);

    /* A smaller limit, also for a chunked content and for a content
     * delimited by the end of the connection that comes with the headers. */
    http_test_max_content = 4;
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\n\r\nhello", true, &response));
    EXPECT_EQ_INT(HTTP_ERROR_TOO_LARGE, http_test_error);
    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 200 OK\r\n\r\nhell", true, &response));
    EXPECT_EQ_INT(4, (int)response.content_length);
    http_response_reset(&response);
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello",
                                         true, &response));
    EXPECT_EQ_INT(HTTP_ERROR_TOO_LARGE, http_test_error);
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                                         "5\r\nhello\r\n0\r\n\r\n", true, &response));
    EXPECT_EQ_INT(HTTP_ERROR_TOO_LARGE, http_test_error);
    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nhell",
                                        true, &response));
    EXPECT_EQ_INT(4, (int)response.content_length);
    http_response_reset(&response);

    /* The Content-Length of a response without content is not limited. */
    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 304 Not Modified\r\nContent-Length: 5\r\n\r\n",
                                        true, &response));
    EXPECT_EQ_INT(0, (int)response.content_length);
    http_response_reset(&response);

    /* No limit: a Content-Length that cannot be allocated is not allocated
     * before receiving the content. */
    http_test_max_content = SIZE_MAX;
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\n"
                                         "Content-Length: 18446744073709551615\r\n\r\nhello",
                                         true, &response));
    EXPECT_EQ_INT(HTTP_ERROR_TOO_LARGE, http_test_error);
    EXPECT_EQ_INT(-1, http_test_response("HTTP/1.1 200 OK\r\n"
                                         "Content-Length: 1099511627776\r\n\r\nhello",
                                         true, &response));
    EXPECT_EQ_INT(HTTP_ERROR_CLOSED, http_test_error);

    http_test_max_content = 0;

    return 0;
}

/* The connection can also be a fd that is not a socket: a pseudo terminal. */
DEF_TEST(client_not_socket)
{
    const char data[] = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello";
    http_response_t response = {0};

    int master = posix_openpt(O_RDWR | O_NOCTTY);
    if ((master < 0) || (grantpt(master) != 0) || (unlockpt(master) != 0)) {
        /* there are no pseudo terminals in this system */
        if (master >= 0)
            close(master);
        return 0;
    }
    const char *name = ptsname(master);
    CHECK_NOT_NULL(name);
    int slave = open(name, O_RDWR | O_NOCTTY);
    OK(slave >= 0);

    /* the data is not changed by the terminal */
    struct termios tio;
    EXPECT_EQ_INT(0, tcgetattr(slave, &tio));
    cfmakeraw(&tio);
    EXPECT_EQ_INT(0, tcsetattr(slave, TCSANOW, &tio));

    EXPECT_EQ_INT(0, swrite(slave, data, strlen(data)));

    EXPECT_EQ_INT(0, http_test_client_get(master, &response, 500));
    EXPECT_EQ_INT(200, response.status_code);
    EXPECT_EQ_INT(5, (int)response.content_length);
    EXPECT_EQ_STR("hello", response.content);
    http_response_reset(&response);

    const char *sent = "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n";
    char received[128] = "";
    ssize_t received_len = read(slave, received, sizeof(received) - 1);
    EXPECT_EQ_INT((int)strlen(sent), (int)received_len);
    EXPECT_EQ_STR(sent, received);

    /* Nothing else arrives: the deadline is honoured. */
    EXPECT_EQ_INT(-1, http_test_client_get(master, &response, 100));
    EXPECT_EQ_INT(HTTP_ERROR_TIMEOUT, http_test_error);

    close(slave);
    close(master);

    return 0;
}

/* What follows the content is not part of the response. */
DEF_TEST(client_trailing_data)
{
    http_response_t response = {0};

    /* Received with the headers. */
    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nab\r\n",
                                        true, &response));
    EXPECT_EQ_INT(2, (int)response.content_length);
    EXPECT_EQ_STR("ab", response.content);
    http_response_reset(&response);

    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\nextra",
                                        true, &response));
    EXPECT_EQ_INT(0, (int)response.content_length);
    OK(response.content == NULL);
    http_response_reset(&response);

    /* Received after the headers: the result is the same. */
    EXPECT_EQ_INT(0, http_test_bulk("HTTP/1.1 200 OK\r\nContent-Length: 100000\r\n\r\n",
                                    100000 + 4096, &response));
    EXPECT_EQ_INT(100000, (int)response.content_length);
    EXPECT_EQ_INT('\0', ((char *)response.content)[100000]);
    http_response_reset(&response);

    EXPECT_EQ_INT(0, http_test_response("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                                        "2\r\nab\r\n0\r\n\r\nextra", true, &response));
    EXPECT_EQ_INT(2, (int)response.content_length);
    EXPECT_EQ_STR("ab", response.content);
    http_response_reset(&response);

    /* A response with both framing headers: its content is the chunked one,
     * but the connection is not used again. */
    http_request_t request = {
        .method = HTTP_METHOD_GET, .target = "/", .version = HTTP_VERSION_1_1,
    };
    http_request_t invalid = request;
    invalid.target = "";
    const char *responses[] = {
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nab\r\n0\r\n\r\n",
        "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nTransfer-Encoding: chunked\r\n\r\n"
        "2\r\nab\r\n0\r\n\r\n",
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(responses); i++) {
        int fds[2];
        EXPECT_EQ_INT(0, socketpair(AF_UNIX, SOCK_STREAM, 0, fds));
        EXPECT_EQ_INT(0, swrite(fds[1], responses[i], strlen(responses[i])));
        http_client_t *client = http_client_init(fds[0], NULL);
        CHECK_NOT_NULL(client);
        EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
        EXPECT_EQ_STR("ab", response.content);
        http_response_reset(&response);
        EXPECT_EQ_INT(i == 0, http_client_is_open(client));
        if (i != 0) {
            /* the request is checked before the connection */
            EXPECT_EQ_INT(HTTP_ERROR_INVALID_REQUEST,
                          http_client_fetch(client, &invalid, &response));
            EXPECT_EQ_INT(HTTP_ERROR_NOT_CONNECTED,
                          http_client_fetch(client, &request, &response));
        }
        http_client_free(client);
        close(fds[0]);
        close(fds[1]);
    }

    return 0;
}

/* Waits until a counter incremented by the server reaches a value. */
static bool http_take_wait_counter(atomic_int *counter, int count)
{
    for (int i = 0; (i < 400) && (atomic_load(counter) < count); i++)
        usleep(5000);
    return atomic_load(counter) == count;
}

DEF_TEST(url)
{
    char buf[64];

    EXPECT_EQ_INT(0, http_url_decode(buf, "a%20b%2Fc+d", false));
    EXPECT_EQ_STR("a b/c+d", buf);
    EXPECT_EQ_INT(0, http_url_decode(buf, "a%20b%2fc+d", true));
    EXPECT_EQ_STR("a b/c d", buf);
    EXPECT_EQ_INT(0, http_url_decode(buf, "", true));
    EXPECT_EQ_STR("", buf);

    /* in place */
    char inplace[] = "%41%42%43";
    EXPECT_EQ_INT(0, http_url_decode(inplace, inplace, false));
    EXPECT_EQ_STR("ABC", inplace);

    /* invalid encodings, also at the end of the string */
    EXPECT_EQ_INT(-1, http_url_decode(buf, "a%zzb", false));
    EXPECT_EQ_INT(-1, http_url_decode(buf, "a%4", false));
    EXPECT_EQ_INT(-1, http_url_decode(buf, "a%", false));
    EXPECT_EQ_INT(-1, http_url_decode(buf, "a%00b", false));
    EXPECT_EQ_INT(-1, http_url_decode(NULL, "a", false));
    EXPECT_EQ_INT(-1, http_url_decode(buf, NULL, false));

    http_query_param_t params[4];

    char query[] = "query=up%7Bjob%3D%22a%22%7D&time=1+2&&flag&empty=&a=b=c";
    /* the parameters that do not fit are ignored */
    EXPECT_EQ_INT(4, http_query_split(params, 4, query));
    EXPECT_EQ_STR("query", params[0].key);
    EXPECT_EQ_STR("up{job=\"a\"}", params[0].value);
    EXPECT_EQ_STR("time", params[1].key);
    EXPECT_EQ_STR("1 2", params[1].value);
    EXPECT_EQ_STR("flag", params[2].key);
    EXPECT_EQ_STR("", params[2].value);
    EXPECT_EQ_STR("empty", params[3].key);
    EXPECT_EQ_STR("", params[3].value);

    EXPECT_EQ_STR("1 2", http_query_get(params, 4, "time"));
    EXPECT_EQ_STR("", http_query_get(params, 4, "flag"));
    OK(http_query_get(params, 4, "missing") == NULL);
    OK(http_query_get(params, 4, NULL) == NULL);
    OK(http_query_get(NULL, 0, "time") == NULL);

    /* only the first '=' separates the key from the value */
    char equals[] = "a=b=c&%3D=%26";
    EXPECT_EQ_INT(2, http_query_split(params, 4, equals));
    EXPECT_EQ_STR("a", params[0].key);
    EXPECT_EQ_STR("b=c", params[0].value);
    EXPECT_EQ_STR("=", params[1].key);
    EXPECT_EQ_STR("&", params[1].value);

    char empty[] = "";
    EXPECT_EQ_INT(0, http_query_split(params, 4, empty));
    EXPECT_EQ_INT(0, http_query_split(params, 4, NULL));

    char invalid[] = "a=1&b=%zz";
    EXPECT_EQ_INT(-1, http_query_split(params, 4, invalid));
    char invalid_key[] = "%=1";
    EXPECT_EQ_INT(-1, http_query_split(params, 4, invalid_key));

    return 0;
}

/* A server of its own for a test. */
typedef struct {
    httpd_listen_t *listen;
    httpd_t *httpd;
    pthread_t thread;
    int port;
} http_fixture_t;

static void *http_fixture_thread(void *arg)
{
    http_fixture_t *fixture = arg;
    httpd_loop(fixture->httpd);
    return NULL;
}

static int http_fixture_start(http_fixture_t *fixture, const httpd_config_t *config,
                              httpd_request_cb_t request_cb, void *user_data)
{
    *fixture = (http_fixture_t){0};

    fixture->listen = httpd_listen_init();
    if (fixture->listen == NULL)
        return -1;

    fixture->port = http_test_listen(fixture->listen, 16);
    if (fixture->port > 0)
        fixture->httpd = http_test_init(fixture->listen,
                                    config != NULL ? config : &http_test_close_config,
                                    request_cb, user_data);
    if ((fixture->httpd == NULL) ||
        (pthread_create(&fixture->thread, NULL, http_fixture_thread, fixture) != 0)) {
        httpd_free(fixture->httpd);
        httpd_listen_free(fixture->listen);
        return -1;
    }

    return 0;
}

static void http_fixture_stop(http_fixture_t *fixture)
{
    httpd_stop(fixture->httpd);
    pthread_join(fixture->thread, NULL);
    httpd_free(fixture->httpd);
    httpd_listen_free(fixture->listen);
}

/* Size of the content of the streams of the tests: several pieces. */
#define STREAM_TEST_SIZE 100000

typedef struct {
    size_t size;
    size_t sent;
    bool fail;
} http_stream_t;

static atomic_int http_stream_freed;

static char http_stream_byte(size_t offset)
{
    return (char)('a' + (offset % 26));
}

/* The content is generated in pieces of different sizes. */
static ssize_t http_stream_content(char *buf, size_t size, void *data)
{
    http_stream_t *stream = data;

    if (stream->fail && (stream->sent >= STREAM_TEST_SIZE / 2))
        return -1;

    size_t len = stream->size - stream->sent;
    if (len > size)
        len = size;
    if (len > 1 + (stream->sent % 7000))
        len = 1 + (stream->sent % 7000);

    for (size_t i = 0; i < len; i++)
        buf[i] = http_stream_byte(stream->sent + i);
    stream->sent += len;

    return (ssize_t)len;
}

static void http_stream_free(void *data)
{
    free(data);
    atomic_fetch_add(&http_stream_freed, 1);
}

static bool http_stream_check(const char *content, size_t len)
{
    if (len != STREAM_TEST_SIZE)
        return false;
    for (size_t i = 0; i < len; i++) {
        if (content[i] != http_stream_byte(i))
            return false;
    }
    return true;
}

static void http_api_item(httpd_request_t *request, void *user_data)
{
    char text[256];
    ssnprintf(text, sizeof(text), "item=%s params=%zu method=%s data=%s",
              request->params[0], request->num_params, http_method_str(request->method),
              (const char *)user_data);
    httpd_response_text(request, 200, NULL, text);
}

static void http_api_items(httpd_request_t *request, __attribute__((unused)) void *user_data)
{
    char text[256];
    ssnprintf(text, sizeof(text), "items params=%zu path=%s", request->num_params, request->path);
    httpd_response_text(request, 200, NULL, text);
}

static void http_api_pair(httpd_request_t *request, __attribute__((unused)) void *user_data)
{
    char text[256];
    ssnprintf(text, sizeof(text), "a=%s b=%s", request->params[0], request->params[1]);
    httpd_response_text(request, 200, NULL, text);
}

static void http_api_head(httpd_request_t *request, __attribute__((unused)) void *user_data)
{
    http_header_t headers[] = {
        { .name = "X-Handler", .value = "head" }
    };
    http_header_view_t header_set = HTTP_HEADER_VIEW(headers);
    httpd_response(request, 200, &header_set, NULL, 0);
}

static const httpd_route_t http_api_routes[] = {
    { HTTPD_METHOD(GET),                      "/item/{}",       http_api_item  },
    { HTTPD_METHOD(PUT),                      "/item/{}",       http_api_item  },
    { HTTPD_METHOD(GET) | HTTPD_METHOD(POST), "/items",         http_api_items },
    { HTTPD_METHOD(GET),                      "/a/{}/b/{}",     http_api_pair  },
    { HTTPD_METHOD(GET),                      "/both",          http_api_items },
    { HTTPD_METHOD(HEAD),                     "/both",          http_api_head  },
    { HTTPD_METHOD(POST),                     "/post",          http_api_items },
    { HTTPD_METHOD(GET),                      "/",              http_api_items },
    /* never matches: too many parameters */
    { HTTPD_METHOD(GET), "/{}/{}/{}/{}/{}/{}/{}/{}/{}",         http_api_items },
    /* ignored */
    { HTTPD_METHOD(GET),                      NULL,             http_api_items },
    { HTTPD_METHOD(GET),                      "/nohandler",     NULL           },
};

static void httpd_api_request(httpd_request_t *request, void *user_data)
{
    const char *path = request->path;

    if ((strcmp(path, "/split") == 0) || (strcmp(path, "*") == 0) || (path[0] == '\0') ||
        (request->method == HTTP_METHOD_CONNECT)) {
        char text[256];
        ssnprintf(text, sizeof(text), "path=%s query=%s length=%zu params=%zu", path,
                  request->query != NULL ? request->query : "(none)", request->content_length,
                  request->num_params);
        httpd_response_text(request, 200, NULL, text);
        return;
    }

    if (strcmp(path, "/text/html") == 0) {
        httpd_response_text(request, 201, "text/html", "<p>hi</p>");
        return;
    }

    if (strcmp(path, "/text/empty") == 0) {
        httpd_response_text(request, 200, "text/html", NULL);
        return;
    }

    if (strcmp(path, "/close") == 0) {
        http_header_t headers[] = {
            { .name = "Connection", .value = "Keep-Alive, Close" }
        };
        http_header_view_t header_set = HTTP_HEADER_VIEW(headers);
        httpd_response(request, 200, &header_set, "bye", 3);
        return;
    }

    if (strncmp(path, "/stream", strlen("/stream")) == 0) {
        http_stream_t *stream = calloc(1, sizeof(*stream));
        if (stream == NULL)
            return;
        stream->size = STREAM_TEST_SIZE;
        stream->fail = strcmp(path, "/stream/fail") == 0;

        int status_code = 200;
        if (strcmp(path, "/stream/none") == 0) {
            status_code = 204;
        } else if (strcmp(path, "/stream/reset") == 0) {
            status_code = 205;
        } else if (strcmp(path, "/stream/error") == 0) {
            /* a call that fails does not take the data */
            int freed = atomic_load(&http_stream_freed);
            if ((httpd_response_stream(request, 99, NULL, http_stream_content, stream,
                                       http_stream_free) == 0) ||
                (httpd_response_stream(request, 200, NULL, NULL, stream,
                                       http_stream_free) == 0) ||
                (atomic_load(&http_stream_freed) != freed)) {
                return;
            }
        }

        http_header_t headers[] = {
            { .name = "Content-Type", .value = "text/plain" },
            /* the framing is not of the callback */
            { .name = "Content-Length", .value = "5" },
        };
        http_header_view_t header_set = HTTP_HEADER_VIEW(headers);
        if (httpd_response_stream(request, status_code, &header_set, http_stream_content, stream,
                                  http_stream_free) != 0)
            free(stream);
        return;
    }

    httpd_route(http_api_routes, STATIC_ARRAY_SIZE(http_api_routes), request, user_data);
}

/* Sends a request in a connection that is already open and reads its
 * response. */
static int http_fd_fetch(int fd, http_method_t method, char *path, const char *content,
                         http_response_t *response)
{
    http_header_t headers[] = {
        { .name = "Host", .value = "localhost" },
    };
    http_request_t request = {
        .method = method,
        .target = path,
        .version = HTTP_VERSION_1_1,
        .headers.num = STATIC_ARRAY_SIZE(headers),
        .headers.ptr = headers,
        .content_length = content != NULL ? strlen(content) : 0,
        .content = content,
    };

    return http_test_client_fetch(fd, &request, response, 5000);
}

/* A request in a new connection. Returns the status code of the response or
 * -1, and a copy of its content in content, if it is not NULL. */
static int http_port_fetch(int port, http_method_t method, char *path, const char *content,
                           char *response_content, size_t size)
{
    if (response_content != NULL)
        response_content[0] = '\0';

    int fd = socket_connect_tcp("127.0.0.1", port, 0, 0);
    if (fd < 0)
        return -1;

    http_response_t response = {0};
    int status = http_fd_fetch(fd, method, path, content, &response);
    close(fd);
    if (status != 0)
        return -1;

    if ((response_content != NULL) && (response.content != NULL))
        sstrncpy(response_content, response.content, size);
    int status_code = response.status_code;
    http_response_reset(&response);

    return status_code;
}

/* Reads from a connection until the server closes it (eof is true) or it
 * sends nothing for a while. */
static size_t http_fd_read(int fd, char *buf, size_t size, int wait_ms, bool *eof)
{
    size_t len = 0;

    *eof = false;
    while (len < size - 1) {
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        if (poll(&pfd, 1, wait_ms) <= 0)
            break;
        ssize_t rsize = read(fd, buf + len, size - 1 - len);
        if (rsize <= 0) {
            *eof = true;
            break;
        }
        len += (size_t)rsize;
    }
    buf[len] = '\0';

    return len;
}

static int http_count(const char *str, const char *needle)
{
    int count = 0;
    for (const char *ptr = strstr(str, needle); ptr != NULL; ptr = strstr(ptr + 1, needle))
        count++;
    return count;
}

/* The request given to the callback: the target is split in the path and
 * the query. Responses with a text. */
DEF_TEST(server_request)
{
    http_fixture_t fixture;
    char data[] = "data";
    EXPECT_EQ_INT(0, http_fixture_start(&fixture, NULL, httpd_api_request, data));

    int saved_port = httpd_port;
    httpd_port = fixture.port;

    char content[512];
    EXPECT_EQ_INT(200, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/split?x=1&y=%20?z",
                                       NULL, content, sizeof(content)));
    EXPECT_EQ_STR("path=/split query=x=1&y=%20?z length=0 params=0", content);
    EXPECT_EQ_INT(200, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/split",
                                       NULL, content, sizeof(content)));
    EXPECT_EQ_STR("path=/split query=(none) length=0 params=0", content);
    /* an empty query is not the same as no query */
    EXPECT_EQ_INT(200, http_port_fetch(fixture.port, HTTP_METHOD_POST, "/split?",
                                       "12345", content, sizeof(content)));
    EXPECT_EQ_STR("path=/split query= length=5 params=0", content);

    /* the other forms of the request target */
    EXPECT_EQ_INT(200, http_port_fetch(fixture.port, HTTP_METHOD_GET,
                                       "http://example.com:80/split?a=b", NULL,
                                       content, sizeof(content)));
    EXPECT_EQ_STR("path=/split query=a=b length=0 params=0", content);
    EXPECT_EQ_INT(200, http_port_fetch(fixture.port, HTTP_METHOD_GET, "http://example.com?a=/b",
                                       NULL, content, sizeof(content)));
    EXPECT_EQ_STR("path= query=a=/b length=0 params=0", content);
    EXPECT_EQ_INT(200, http_port_fetch(fixture.port, HTTP_METHOD_GET, "http://example.com",
                                       NULL, content, sizeof(content)));
    EXPECT_EQ_STR("path= query=(none) length=0 params=0", content);
    EXPECT_EQ_INT(200, http_port_fetch(fixture.port, HTTP_METHOD_OPTIONS, "*",
                                       NULL, content, sizeof(content)));
    EXPECT_EQ_STR("path=* query=(none) length=0 params=0", content);
    /* CONNECT is not a method of the client: it is sent as it is */
    int connect_fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(connect_fd >= 0);
    const char *connect_request = "CONNECT example.com:443 HTTP/1.1\r\nHost: a\r\n"
                                  "Connection: close\r\n\r\n";
    EXPECT_EQ_INT(0, swrite(connect_fd, connect_request, strlen(connect_request)));
    char connect_response[1024];
    bool connect_eof = false;
    OK(http_fd_read(connect_fd, connect_response, sizeof(connect_response), 2000,
                    &connect_eof) > 0);
    OK(strncmp(connect_response, "HTTP/1.1 200 ", strlen("HTTP/1.1 200 ")) == 0);
    OK(strstr(connect_response, "path=example.com:443 query=(none) length=0 params=0") != NULL);
    close(connect_fd);
    EXPECT_EQ_INT(-1, http_port_fetch(fixture.port, HTTP_METHOD_CONNECT, "example.com:443",
                                      NULL, content, sizeof(content)));
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_REQUEST, http_test_error);

    /* text responses */
    char response[1024];
    const char *request = "GET /text/html HTTP/1.1\r\nHost: a\r\n\r\n";
    OK(http_raw(request, strlen(request), response, sizeof(response)) > 0);
    OK(strncmp(response, "HTTP/1.1 201 ", strlen("HTTP/1.1 201 ")) == 0);
    OK(strstr(response, "\r\nContent-Type: text/html\r\n") != NULL);
    OK(strstr(response, "\r\nContent-Length: 9\r\n") != NULL);
    OK(strstr(response, "\r\n\r\n<p>hi</p>") != NULL);

    request = "GET /split HTTP/1.1\r\nHost: a\r\n\r\n";
    OK(http_raw(request, strlen(request), response, sizeof(response)) > 0);
    OK(strstr(response, "\r\nContent-Type: text/plain\r\n") != NULL);

    /* without text there is no content */
    request = "GET /text/empty HTTP/1.1\r\nHost: a\r\n\r\n";
    OK(http_raw(request, strlen(request), response, sizeof(response)) > 0);
    OK(strncmp(response, "HTTP/1.1 200 ", strlen("HTTP/1.1 200 ")) == 0);
    OK(strstr(response, "Content-Type") == NULL);
    OK(strstr(response, "\r\nContent-Length: 0\r\n") != NULL);

    httpd_port = saved_port;
    http_fixture_stop(&fixture);

    EXPECT_EQ_INT(-1, httpd_response_text(NULL, 200, NULL, "text"));

    return 0;
}

DEF_TEST(server_route)
{
    http_fixture_t fixture;
    char data[] = "data";
    EXPECT_EQ_INT(0, http_fixture_start(&fixture, NULL, httpd_api_request, data));

    int saved_port = httpd_port;
    httpd_port = fixture.port;

    char content[512];

    /* the handler gets the captured segment, decoded, and the user data */
    EXPECT_EQ_INT(200, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/item/one",
                                       NULL, content, sizeof(content)));
    EXPECT_EQ_STR("item=one params=1 method=GET data=data", content);
    EXPECT_EQ_INT(200, http_port_fetch(fixture.port, HTTP_METHOD_PUT, "/item/a%3Ab+c%20d?q=1",
                                       "x", content, sizeof(content)));
    EXPECT_EQ_STR("item=a:b+c d params=1 method=PUT data=data", content);
    EXPECT_EQ_INT(200, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/item/..a",
                                       NULL, content, sizeof(content)));
    EXPECT_EQ_STR("item=..a params=1 method=GET data=data", content);
    EXPECT_EQ_INT(200, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/a/1/b/2",
                                       NULL, content, sizeof(content)));
    EXPECT_EQ_STR("a=1 b=2", content);

    /* the request is not changed, and the empty segments are ignored */
    EXPECT_EQ_INT(200, http_port_fetch(fixture.port, HTTP_METHOD_POST, "//items/",
                                       NULL, content, sizeof(content)));
    EXPECT_EQ_STR("items params=0 path=//items/", content);
    EXPECT_EQ_INT(200, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/",
                                       NULL, content, sizeof(content)));
    EXPECT_EQ_STR("items params=0 path=/", content);

    /* no route for the path */
    EXPECT_EQ_INT(404, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/item", NULL, NULL, 0));
    EXPECT_EQ_INT(404, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/item/a/b", NULL, NULL, 0));
    EXPECT_EQ_INT(404, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/Items", NULL, NULL, 0));
    EXPECT_EQ_INT(404, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/item2/a", NULL, NULL, 0));
    EXPECT_EQ_INT(404, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/nohandler", NULL, NULL, 0));
    EXPECT_EQ_INT(404, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/1/2/3/4/5/6/7/8/9",
                                       NULL, NULL, 0));
    EXPECT_EQ_INT(404, http_port_fetch(fixture.port, HTTP_METHOD_GET,
                                       "/1/2/3/4/5/6/7/8/9/10/11/12/13/14/15/16/17/18/19/20/21/22"
                                       "/23/24/25/26/27/28/29/30/31/32/33", NULL, NULL, 0));

    /* a captured segment that cannot be decoded */
    EXPECT_EQ_INT(400, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/item/a%zz",
                                       NULL, NULL, 0));
    EXPECT_EQ_INT(400, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/a/1/b/%00",
                                       NULL, NULL, 0));

    /* a captured segment that is not a name inside a directory once decoded */
    EXPECT_EQ_INT(400, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/item/a%2Fb",
                                       NULL, NULL, 0));
    EXPECT_EQ_INT(400, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/item/%2F",
                                       NULL, NULL, 0));
    EXPECT_EQ_INT(400, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/item/..",
                                       NULL, NULL, 0));
    EXPECT_EQ_INT(400, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/item/%2e%2E",
                                       NULL, NULL, 0));
    EXPECT_EQ_INT(400, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/item/.",
                                       NULL, NULL, 0));
    EXPECT_EQ_INT(400, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/a/1/b/%2E",
                                       NULL, NULL, 0));

    /* the path has routes, but not for the method: the response tells the
     * methods of all its routes */
    char response[1024];
    const char *request = "DELETE /item/one HTTP/1.1\r\nHost: a\r\n\r\n";
    OK(http_raw(request, strlen(request), response, sizeof(response)) > 0);
    OK(strncmp(response, "HTTP/1.1 405 ", strlen("HTTP/1.1 405 ")) == 0);
    OK(strstr(response, "\r\nAllow: GET, PUT, HEAD\r\n") != NULL);

    request = "GET /post HTTP/1.1\r\nHost: a\r\n\r\n";
    OK(http_raw(request, strlen(request), response, sizeof(response)) > 0);
    OK(strncmp(response, "HTTP/1.1 405 ", strlen("HTTP/1.1 405 ")) == 0);
    OK(strstr(response, "\r\nAllow: POST\r\n") != NULL);
    EXPECT_EQ_INT(405, http_raw_status("HEAD /post HTTP/1.1\r\nHost: a\r\n\r\n"));

    /* a route for GET handles HEAD: the content is not sent */
    request = "HEAD /item/one HTTP/1.1\r\nHost: a\r\n\r\n";
    OK(http_raw(request, strlen(request), response, sizeof(response)) > 0);
    OK(strncmp(response, "HTTP/1.1 200 ", strlen("HTTP/1.1 200 ")) == 0);
    OK(strstr(response, "\r\nContent-Length: 39\r\n") != NULL);
    OK(strstr(response, "item=") == NULL);

    /* unless there is a route for HEAD */
    request = "HEAD /both HTTP/1.1\r\nHost: a\r\n\r\n";
    OK(http_raw(request, strlen(request), response, sizeof(response)) > 0);
    OK(strstr(response, "\r\nX-Handler: head\r\n") != NULL);
    request = "GET /both HTTP/1.1\r\nHost: a\r\n\r\n";
    OK(http_raw(request, strlen(request), response, sizeof(response)) > 0);
    OK(strstr(response, "X-Handler") == NULL);
    OK(strstr(response, "items params=0 path=/both") != NULL);

    httpd_port = saved_port;
    http_fixture_stop(&fixture);

    return 0;
}

DEF_TEST(server_stream)
{
    http_fixture_t fixture;
    EXPECT_EQ_INT(0, http_fixture_start(&fixture, NULL, httpd_api_request, NULL));

    int saved_port = httpd_port;
    httpd_port = fixture.port;

    atomic_store(&http_stream_freed, 0);

    /* HTTP/1.1: the content is sent in chunks */
    int fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    http_response_t response = {0};
    EXPECT_EQ_INT(0, http_fd_fetch(fd, HTTP_METHOD_GET, "/stream", NULL, &response));
    close(fd);
    EXPECT_EQ_INT(200, response.status_code);
    EXPECT_EQ_STR("chunked", http_header_get(&response.headers, "Transfer-Encoding"));
    EXPECT_EQ_STR("text/plain", http_header_get(&response.headers, "Content-Type"));
    OK(http_header_get(&response.headers, "Content-Length") == NULL);
    OK(http_stream_check(response.content, response.content_length));
    http_response_reset(&response);
    OK(http_take_wait_counter(&http_stream_freed, 1));

    /* HTTP/1.0: the content ends with the connection */
    size_t size = STREAM_TEST_SIZE + 1024;
    char *raw = malloc(size);
    CHECK_NOT_NULL(raw);
    const char *request = "GET /stream HTTP/1.0\r\n\r\n";
    ssize_t len = http_raw(request, strlen(request), raw, size);
    OK(len > STREAM_TEST_SIZE);
    OK(strncmp(raw, "HTTP/1.1 200 ", strlen("HTTP/1.1 200 ")) == 0);
    OK(strstr(raw, "Transfer-Encoding") == NULL);
    OK(strstr(raw, "Content-Length") == NULL);
    OK(strstr(raw, "\r\nConnection: close\r\n") != NULL);
    char *raw_body = strstr(raw, "\r\n\r\n");
    OK(raw_body != NULL);
    if (raw_body != NULL)
        OK(http_stream_check(raw_body + 4, (size_t)len - (size_t)(raw_body + 4 - raw)));
    OK(http_take_wait_counter(&http_stream_freed, 2));

    /* HEAD: the headers of the GET response without content, the callback
     * of the content is not needed */
    request = "HEAD /stream HTTP/1.1\r\nHost: a\r\n\r\n";
    len = http_raw(request, strlen(request), raw, size);
    OK(len > 0);
    OK(strstr(raw, "\r\nTransfer-Encoding: chunked\r\n") != NULL);
    OK((len > 4) && (strcmp(raw + len - 4, "\r\n\r\n") == 0));
    OK(http_take_wait_counter(&http_stream_freed, 3));

    /* responses that cannot have content */
    request = "GET /stream/none HTTP/1.1\r\nHost: a\r\n\r\n";
    len = http_raw(request, strlen(request), raw, size);
    OK(strncmp(raw, "HTTP/1.1 204 ", strlen("HTTP/1.1 204 ")) == 0);
    OK(strstr(raw, "Transfer-Encoding") == NULL);
    OK(strstr(raw, "Content-Length") == NULL);
    OK((len > 4) && (strcmp(raw + len - 4, "\r\n\r\n") == 0));
    OK(http_take_wait_counter(&http_stream_freed, 4));

    request = "GET /stream/reset HTTP/1.1\r\nHost: a\r\n\r\n";
    len = http_raw(request, strlen(request), raw, size);
    OK(strncmp(raw, "HTTP/1.1 205 ", strlen("HTTP/1.1 205 ")) == 0);
    OK(strstr(raw, "Transfer-Encoding") == NULL);
    OK(strstr(raw, "\r\nContent-Length: 0\r\n") != NULL);
    OK((len > 4) && (strcmp(raw + len - 4, "\r\n\r\n") == 0));
    OK(http_take_wait_counter(&http_stream_freed, 5));

    /* the calls that fail do not take the data */
    EXPECT_EQ_INT(200, http_port_fetch(fixture.port, HTTP_METHOD_GET, "/stream/error",
                                       NULL, NULL, 0));
    OK(http_take_wait_counter(&http_stream_freed, 6));

    /* the callback fails in the middle of the content: the client knows
     * that the response is not complete */
    fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    EXPECT_EQ_INT(-1, http_fd_fetch(fd, HTTP_METHOD_GET, "/stream/fail", NULL, &response));
    OK((http_test_error == HTTP_ERROR_CLOSED) || (http_test_error == HTTP_ERROR_INVALID_RESPONSE));
    close(fd);
    http_response_reset(&response);
    OK(http_take_wait_counter(&http_stream_freed, 7));

    free(raw);

    httpd_port = saved_port;
    http_fixture_stop(&fixture);

    EXPECT_EQ_INT(7, atomic_load(&http_stream_freed));
    EXPECT_EQ_INT(-1, httpd_response_stream(NULL, 200, NULL, http_stream_content, NULL, NULL));

    return 0;
}

DEF_TEST(server_keepalive)
{
    http_fixture_t fixture;
    httpd_config_t config = {
        .keepalive_timeout = MS_TO_CDTIME_T(400),
        .keepalive_max_requests = 3,
    };
    EXPECT_EQ_INT(0, http_fixture_start(&fixture, &config, httpd_api_request, NULL));

    int saved_port = httpd_port;
    httpd_port = fixture.port;

    char raw[4096];
    bool eof = false;

    /* several requests in a connection, up to the limit: the response to
     * the last one closes it */
    int fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    http_response_t response = {0};
    EXPECT_EQ_INT(0, http_fd_fetch(fd, HTTP_METHOD_GET, "/item/1", NULL, &response));
    EXPECT_EQ_INT(200, response.status_code);
    OK(http_header_get(&response.headers, "Connection") == NULL);
    OK((response.content != NULL) && (strncmp(response.content, "item=1 ", 7) == 0));
    http_response_reset(&response);
    /* a body and a larger response in between */
    EXPECT_EQ_INT(0, http_fd_fetch(fd, HTTP_METHOD_POST, "/split?a", "0123456789", &response));
    EXPECT_EQ_INT(200, response.status_code);
    OK(http_header_get(&response.headers, "Connection") == NULL);
    EXPECT_EQ_STR("path=/split query=a length=10 params=0", response.content);
    http_response_reset(&response);
    EXPECT_EQ_INT(0, http_fd_fetch(fd, HTTP_METHOD_GET, "/item/3", NULL, &response));
    EXPECT_EQ_INT(200, response.status_code);
    EXPECT_EQ_STR("close", http_header_get(&response.headers, "Connection"));
    OK((response.content != NULL) && (strncmp(response.content, "item=3 ", 7) == 0));
    http_response_reset(&response);
    EXPECT_EQ_INT(0, (int)http_fd_read(fd, raw, sizeof(raw), 2000, &eof));
    OK(eof);
    close(fd);

    /* a stream does not end the connection in HTTP/1.1 */
    fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    EXPECT_EQ_INT(0, http_fd_fetch(fd, HTTP_METHOD_GET, "/stream", NULL, &response));
    OK(http_header_get(&response.headers, "Connection") == NULL);
    OK(http_stream_check(response.content, response.content_length));
    http_response_reset(&response);
    EXPECT_EQ_INT(0, http_fd_fetch(fd, HTTP_METHOD_HEAD, "/item/2", NULL, &response));
    EXPECT_EQ_INT(200, response.status_code);
    OK(http_header_get(&response.headers, "Connection") == NULL);
    http_response_reset(&response);
    close(fd);

    /* the client asks to close the connection */
    const char *request = "GET /item/1 HTTP/1.1\r\nHost: a\r\nConnection: TE, close\r\n\r\n";
    OK(http_raw(request, strlen(request), raw, sizeof(raw)) > 0);
    OK(strstr(raw, "\r\nConnection: close\r\n") != NULL);

    /* the callback asks to close the connection */
    request = "GET /close HTTP/1.1\r\nHost: a\r\n\r\n";
    OK(http_raw(request, strlen(request), raw, sizeof(raw)) > 0);
    OK(strstr(raw, "\r\nConnection: close\r\n") != NULL);
    EXPECT_EQ_INT(1, http_count(raw, "Connection:"));
    OK(strstr(raw, "\r\n\r\nbye") != NULL);

    /* an error of the server closes the connection */
    request = "GET /item/1 HTTP/1.1\r\n\r\n";
    OK(http_raw(request, strlen(request), raw, sizeof(raw)) > 0);
    OK(strncmp(raw, "HTTP/1.1 400 ", strlen("HTTP/1.1 400 ")) == 0);
    OK(strstr(raw, "\r\nConnection: close\r\n") != NULL);

    /* HTTP/1.0: the connection is closed unless the client asks for it */
    request = "GET /item/1 HTTP/1.0\r\n\r\n";
    OK(http_raw(request, strlen(request), raw, sizeof(raw)) > 0);
    OK(strstr(raw, "\r\nConnection: close\r\n") != NULL);

    fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    request = "GET /item/1 HTTP/1.0\r\nConnection: Keep-Alive\r\n\r\n";
    EXPECT_EQ_INT(0, swrite(fd, request, strlen(request)));
    OK(http_fd_read(fd, raw, sizeof(raw), 150, &eof) > 0);
    OK(!eof);
    OK(strstr(raw, "\r\nConnection: keep-alive\r\n") != NULL);
    OK(strstr(raw, "item=1 ") != NULL);
    /* but a stream needs the end of the connection */
    request = "GET /stream/none HTTP/1.0\r\nConnection: keep-alive\r\n\r\n";
    EXPECT_EQ_INT(0, swrite(fd, request, strlen(request)));
    OK(http_fd_read(fd, raw, sizeof(raw), 2000, &eof) > 0);
    OK(eof);
    OK(strncmp(raw, "HTTP/1.1 204 ", strlen("HTTP/1.1 204 ")) == 0);
    OK(strstr(raw, "\r\nConnection: close\r\n") != NULL);
    close(fd);

    /* pipelining: the requests are sent together and answered in order. The
     * first one has a body, followed by a CRLF that is not part of it */
    fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    request = "POST /split?first HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n\r\nhello\r\n"
              "GET /item/second HTTP/1.1\r\nHost: a\r\n\r\n"
              "GET /split?third HTTP/1.1\r\nHost: a\r\n\r\n";
    EXPECT_EQ_INT(0, swrite(fd, request, strlen(request)));
    OK(http_fd_read(fd, raw, sizeof(raw), 2000, &eof) > 0);
    OK(eof);
    EXPECT_EQ_INT(3, http_count(raw, "HTTP/1.1 200 "));
    char *first = strstr(raw, "path=/split query=first length=5");
    char *second = strstr(raw, "item=second ");
    char *third = strstr(raw, "path=/split query=third length=0");
    OK((first != NULL) && (second != NULL) && (third != NULL));
    OK((first < second) && (second < third));
    EXPECT_EQ_INT(1, http_count(raw, "Connection: close"));
    close(fd);

    /* the same with a chunked body, and a request that arrives in pieces */
    fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    request = "POST /split?first HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n"
              "3\r\nabc\r\n4\r\ndefg\r\n0\r\n\r\n"
              "GET /item/sec";
    EXPECT_EQ_INT(0, swrite(fd, request, strlen(request)));
    OK(http_fd_read(fd, raw, sizeof(raw), 150, &eof) > 0);
    OK(!eof);
    EXPECT_EQ_INT(1, http_count(raw, "HTTP/1.1 "));
    OK(strstr(raw, "path=/split query=first length=7") != NULL);
    request = "ond HTTP/1.1\r\nHost: a\r\n\r\n";
    EXPECT_EQ_INT(0, swrite(fd, request, strlen(request)));
    OK(http_fd_read(fd, raw, sizeof(raw), 150, &eof) > 0);
    OK(!eof);
    OK(strstr(raw, "item=second ") != NULL);

    /* the connection is closed when the client does not send another
     * request in time, without a response */
    EXPECT_EQ_INT(0, (int)http_fd_read(fd, raw, sizeof(raw), 3000, &eof));
    OK(eof);
    close(fd);

    httpd_port = saved_port;
    http_fixture_stop(&fixture);

    return 0;
}

/* With the default configuration the connections are persistent. */
DEF_TEST(server_keepalive_default)
{
    http_fixture_t fixture;
    httpd_config_t config = {0};
    EXPECT_EQ_INT(0, http_fixture_start(&fixture, &config, httpd_api_request, NULL));

    char raw[4096];
    bool eof = false;

    int fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    const char *request = "GET /item/1 HTTP/1.1\r\nHost: a\r\n\r\n";
    for (int i = 0; i < 3; i++) {
        EXPECT_EQ_INT(0, swrite(fd, request, strlen(request)));
        OK(http_fd_read(fd, raw, sizeof(raw), 150, &eof) > 0);
        OK(!eof);
        OK(strncmp(raw, "HTTP/1.1 200 ", strlen("HTTP/1.1 200 ")) == 0);
        OK(strstr(raw, "Connection:") == NULL);
        OK(strstr(raw, "item=1 ") != NULL);
    }

    /* it is still open after a while, and the client can end it */
    EXPECT_EQ_INT(0, (int)http_fd_read(fd, raw, sizeof(raw), 1000, &eof));
    OK(!eof);
    request = "GET /item/2 HTTP/1.1\r\nHost: a\r\nConnection: close\r\n\r\n";
    EXPECT_EQ_INT(0, swrite(fd, request, strlen(request)));
    OK(http_fd_read(fd, raw, sizeof(raw), 2000, &eof) > 0);
    OK(eof);
    OK(strstr(raw, "\r\nConnection: close\r\n") != NULL);
    OK(strstr(raw, "item=2 ") != NULL);
    close(fd);

    /* the same with the client */
    fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    http_client_t *client = http_client_init(fd, NULL);
    CHECK_NOT_NULL(client);
    http_request_t client_request = {
        .method = HTTP_METHOD_GET, .target = "/item/3", .version = HTTP_VERSION_1_1,
    };
    for (int i = 0; i < 3; i++) {
        http_response_t response = {0};
        EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &client_request, &response));
        EXPECT_EQ_INT(200, response.status_code);
        http_response_reset(&response);
        OK(http_client_is_open(client));
    }
    http_client_free(client);
    close(fd);

    /* More requests together than the server answers to a client at once:
     * none is lost, also when the client has closed its side. */
    buf_t requests = BUF_CREATE;
    int num_requests = 100;
    for (int i = 0; i < num_requests; i++) {
        char line[128];
        int len = ssnprintf(line, sizeof(line), "GET /split?n%d HTTP/1.1\r\nHost: a\r\n%s\r\n",
                            i, i + 1 == num_requests ? "Connection: close\r\n" : "");
        EXPECT_EQ_INT(0, buf_put(&requests, line, (size_t)len));
    }
    fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    EXPECT_EQ_INT(0, swrite(fd, requests.ptr, buf_len(&requests)));
    EXPECT_EQ_INT(0, shutdown(fd, SHUT_WR));
    buf_destroy(&requests);
    size_t all_size = 64 * 1024;
    char *all = malloc(all_size);
    CHECK_NOT_NULL(all);
    OK(http_fd_read(fd, all, all_size, 2000, &eof) > 0);
    OK(eof);
    EXPECT_EQ_INT(num_requests, http_count(all, "HTTP/1.1 200 "));
    char *previous = all;
    for (int i = 0; (i < num_requests) && (previous != NULL); i++) {
        char query[32];
        ssnprintf(query, sizeof(query), " query=n%d ", i);
        previous = strstr(previous, query);
    }
    OK(previous != NULL);
    free(all);
    close(fd);

    http_fixture_stop(&fixture);

    return 0;
}

DEF_TEST(server_listen)
{
    httpd_listen_t *listen_fd = httpd_listen_init();
    CHECK_NOT_NULL(listen_fd);
    EXPECT_EQ_INT(0, httpd_listen_num(listen_fd));
    EXPECT_EQ_INT(0, httpd_listen_num(NULL));

    struct sockaddr_storage address = {0};
    socklen_t address_len = sizeof(address);
    EXPECT_EQ_INT(-1, httpd_listen_address(listen_fd, 0, (struct sockaddr *)&address,
                                           &address_len));

    /* what is not a listening socket is rejected and still belongs to the
     * caller */
    EXPECT_EQ_INT(-1, httpd_listen_add_fd(listen_fd, -1));
    EXPECT_EQ_INT(-1, httpd_listen_add_fd(NULL, 0));
    int fds[2];
    EXPECT_EQ_INT(0, pipe(fds));
    EXPECT_EQ_INT(-1, httpd_listen_add_fd(listen_fd, fds[0]));
    EXPECT_EQ_INT(0, close(fds[0]));
    EXPECT_EQ_INT(0, close(fds[1]));
    int udp = socket(AF_INET, SOCK_DGRAM, 0);
    OK(udp >= 0);
    EXPECT_EQ_INT(-1, httpd_listen_add_fd(listen_fd, udp));
    EXPECT_EQ_INT(0, close(udp));

    struct sockaddr_in sa = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    OK(fd >= 0);
    EXPECT_EQ_INT(0, bind(fd, (struct sockaddr *)&sa, sizeof(sa)));
#ifdef SO_ACCEPTCONN
    EXPECT_EQ_INT(-1, httpd_listen_add_fd(listen_fd, fd));
#endif
    EXPECT_EQ_INT(0, httpd_listen_num(listen_fd));

    /* a socket opened by the caller */
    EXPECT_EQ_INT(0, listen(fd, 8));
    EXPECT_EQ_INT(0, httpd_listen_add_fd(listen_fd, fd));
    EXPECT_EQ_INT(1, httpd_listen_num(listen_fd));
    OK((fcntl(fd, F_GETFL, 0) & O_NONBLOCK) != 0);
    OK((fcntl(fd, F_GETFD, 0) & FD_CLOEXEC) != 0);

    address_len = sizeof(address);
    EXPECT_EQ_INT(0, httpd_listen_address(listen_fd, 0, (struct sockaddr *)&address,
                                          &address_len));
    EXPECT_EQ_INT(AF_INET, address.ss_family);
    EXPECT_EQ_INT((int)sizeof(struct sockaddr_in), (int)address_len);
    int port = ntohs(((struct sockaddr_in *)(void *)&address)->sin_port);
    OK(port > 0);

    /* and another one opened by the library, in a port of the system */
    int port2 = http_test_listen(listen_fd, 8);
    OK(port2 > 0);
    OK(port2 != port);
    EXPECT_EQ_INT(2, httpd_listen_num(listen_fd));

    EXPECT_EQ_INT(-1, httpd_listen_address(listen_fd, 2, (struct sockaddr *)&address,
                                           &address_len));
    EXPECT_EQ_INT(-1, httpd_listen_address(listen_fd, -1, (struct sockaddr *)&address,
                                           &address_len));
    EXPECT_EQ_INT(-1, httpd_listen_address(listen_fd, 0, NULL, &address_len));
    EXPECT_EQ_INT(-1, httpd_listen_address(listen_fd, 0, (struct sockaddr *)&address, NULL));
    EXPECT_EQ_INT(-1, httpd_listen_address(NULL, 0, (struct sockaddr *)&address, &address_len));

    /* the server works with both */
    httpd_t *httpd_fd = http_test_init(listen_fd, &http_test_close_config,
                                        httpd_request, NULL);
    CHECK_NOT_NULL(httpd_fd);
    pthread_t thread;
    EXPECT_EQ_INT(0, pthread_create(&thread, NULL, httpd_config_server, httpd_fd));

    int saved_port = httpd_port;
    httpd_port = port;
    EXPECT_EQ_INT(200, http_raw_status("GET / HTTP/1.1\r\nHost: a\r\n\r\n"));
    httpd_port = port2;
    EXPECT_EQ_INT(200, http_raw_status("GET / HTTP/1.1\r\nHost: a\r\n\r\n"));
    httpd_port = saved_port;

    httpd_stop(httpd_fd);
    pthread_join(thread, NULL);
    httpd_free(httpd_fd);
    /* closes the socket of the caller */
    httpd_listen_free(listen_fd);
    errno = 0;
    EXPECT_EQ_INT(-1, fcntl(fd, F_GETFD, 0));
    EXPECT_EQ_INT(EBADF, errno);

    /* a port chosen by the system is the same in all the addresses */
    httpd_listen_t *listen_any = httpd_listen_init();
    CHECK_NOT_NULL(listen_any);
    httpd_listen_tcp_t any_options = { .service = "0" };
    EXPECT_EQ_INT(0, httpd_listen_tcp(listen_any, &any_options));
    int any_port = 0;
    for (size_t i = 0; i < httpd_listen_num(listen_any); i++) {
        struct sockaddr_storage any = {0};
        socklen_t any_len = sizeof(any);
        EXPECT_EQ_INT(0, httpd_listen_address(listen_any, i, (struct sockaddr *)&any, &any_len));
        int any_family_port = any.ss_family == AF_INET6
                              ? ntohs(((struct sockaddr_in6 *)(void *)&any)->sin6_port)
                              : ntohs(((struct sockaddr_in *)(void *)&any)->sin_port);
        OK(any_family_port > 0);
        if (i == 0)
            any_port = any_family_port;
        EXPECT_EQ_INT(any_port, any_family_port);
    }
    httpd_listen_free(listen_any);

    return 0;
}

#define HTTP_COMPLETES_MAX 16

typedef struct {
    int marker;
    int num;
    httpd_complete_t items[HTTP_COMPLETES_MAX];
    char targets[HTTP_COMPLETES_MAX][64];
    int families[HTTP_COMPLETES_MAX];
} http_completes_t;

/* Called from the thread of the server: the test reads the data after
 * stopping it. */
static void http_complete(const httpd_complete_t *complete, void *user_data)
{
    http_completes_t *completes = user_data;

    if ((completes->marker != 12345) || (completes->num >= HTTP_COMPLETES_MAX))
        return;

    int n = completes->num++;
    completes->items[n] = *complete;
    completes->items[n].target = NULL;
    completes->items[n].address = NULL;
    if (complete->target != NULL) {
        sstrncpy(completes->targets[n], complete->target, sizeof(completes->targets[n]));
        completes->items[n].target = completes->targets[n];
    }
    completes->families[n] = complete->address != NULL ? complete->address->sa_family : -1;
}

DEF_TEST(server_complete)
{
    http_completes_t completes = {.marker = 12345};
    http_fixture_t fixture;
    httpd_config_t config = {
        .head_timeout = MS_TO_CDTIME_T(300),
        .keepalive_timeout = MS_TO_CDTIME_T(300),
        .complete_cb = http_complete,
        .complete_data = &completes,
    };
    EXPECT_EQ_INT(0, http_fixture_start(&fixture, &config, httpd_api_request, NULL));

    int saved_port = httpd_port;
    httpd_port = fixture.port;

    char raw[4096];
    bool eof = false;

    /* 0 and 1: two requests in a connection, received together */
    int fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    const char *first = "POST /split?a=1 HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n\r\nhello";
    const char *second = "GET /item/x HTTP/1.1\r\nHost: a\r\nConnection: close\r\n\r\n";
    ssnprintf(raw, sizeof(raw), "%s%s", first, second);
    EXPECT_EQ_INT(0, swrite(fd, raw, strlen(raw)));
    size_t len = http_fd_read(fd, raw, sizeof(raw), 2000, &eof);
    OK(eof);
    close(fd);
    char *second_response = len > 0 ? strstr(raw + 1, "HTTP/1.1 ") : NULL;
    OK(second_response != NULL);
    size_t first_len = second_response != NULL ? (size_t)(second_response - raw) : 0;

    /* 2: an error of the server, the request is not HTTP */
    const char *garbage = "garbage\r\n\r\n";
    size_t garbage_len = (size_t)http_raw(garbage, strlen(garbage), raw, sizeof(raw));
    OK(strncmp(raw, "HTTP/1.1 400 ", strlen("HTTP/1.1 400 ")) == 0);

    /* 3: an error of the server with a valid request line */
    EXPECT_EQ_INT(400, http_raw_status("GET /nohost?q HTTP/1.1\r\n\r\n"));

    /* 4: a request that is not completed in time */
    EXPECT_EQ_INT(408, http_raw_status("GET /slow HTTP/1.1\r\nHost:"));

    /* 5: the content of the response fails */
    fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    http_response_t response = {0};
    EXPECT_EQ_INT(-1, http_fd_fetch(fd, HTTP_METHOD_GET, "/stream/fail", NULL, &response));
    close(fd);
    http_response_reset(&response);

    /* 6: the client closes the connection in the middle of the request */
    fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    const char *partial = "POST /partial HTTP/1.1\r\nHost: a\r\nContent-Length: 100\r\n\r\nabc";
    EXPECT_EQ_INT(0, swrite(fd, partial, strlen(partial)));
    usleep(100000);
    close(fd);
    usleep(100000);

    /* nothing: a connection that does not send anything, and one that is
     * closed while it waits for another request */
    fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    EXPECT_EQ_INT(0, (int)http_fd_read(fd, raw, sizeof(raw), 2000, &eof));
    OK(eof);
    close(fd);

    /* 7 */
    fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    EXPECT_EQ_INT(0, http_fd_fetch(fd, HTTP_METHOD_HEAD, "/item/y", NULL, &response));
    http_response_reset(&response);
    EXPECT_EQ_INT(0, (int)http_fd_read(fd, raw, sizeof(raw), 2000, &eof));
    OK(eof);
    close(fd);

    httpd_port = saved_port;
    http_fixture_stop(&fixture);

    EXPECT_EQ_INT(8, completes.num);
    for (int i = 0; i < completes.num; i++)
        EXPECT_EQ_INT(AF_INET, completes.families[i]);

    const httpd_complete_t *complete = &completes.items[0];
    EXPECT_EQ_INT(HTTP_METHOD_POST, complete->method);
    EXPECT_EQ_STR("/split?a=1", complete->target);
    EXPECT_EQ_INT(200, complete->status_code);
    EXPECT_EQ_INT(HTTPD_RESULT_SENT, complete->result);
    EXPECT_EQ_INT((int)strlen(first), (int)complete->request_size);
    EXPECT_EQ_INT((int)first_len, (int)complete->response_size);

    complete = &completes.items[1];
    EXPECT_EQ_INT(HTTP_METHOD_GET, complete->method);
    EXPECT_EQ_STR("/item/x", complete->target);
    EXPECT_EQ_INT(200, complete->status_code);
    EXPECT_EQ_INT(HTTPD_RESULT_SENT, complete->result);
    EXPECT_EQ_INT((int)strlen(second), (int)complete->request_size);
    EXPECT_EQ_INT((int)(len - first_len), (int)complete->response_size);

    complete = &completes.items[2];
    EXPECT_EQ_INT(HTTP_METHOD_UNKNOWN, complete->method);
    OK(complete->target == NULL);
    EXPECT_EQ_INT(400, complete->status_code);
    EXPECT_EQ_INT(HTTPD_RESULT_SENT, complete->result);
    EXPECT_EQ_INT((int)strlen(garbage), (int)complete->request_size);
    EXPECT_EQ_INT((int)garbage_len, (int)complete->response_size);

    complete = &completes.items[3];
    EXPECT_EQ_INT(HTTP_METHOD_GET, complete->method);
    EXPECT_EQ_STR("/nohost?q", complete->target);
    EXPECT_EQ_INT(400, complete->status_code);
    EXPECT_EQ_INT(HTTPD_RESULT_SENT, complete->result);

    complete = &completes.items[4];
    EXPECT_EQ_INT(HTTP_METHOD_UNKNOWN, complete->method);
    OK(complete->target == NULL);
    EXPECT_EQ_INT(408, complete->status_code);
    EXPECT_EQ_INT(HTTPD_RESULT_SENT, complete->result);
    OK(complete->duration >= MS_TO_CDTIME_T(250));
    OK(complete->duration < MS_TO_CDTIME_T(3000));

    complete = &completes.items[5];
    EXPECT_EQ_INT(HTTP_METHOD_GET, complete->method);
    EXPECT_EQ_STR("/stream/fail", complete->target);
    EXPECT_EQ_INT(200, complete->status_code);
    EXPECT_EQ_INT(HTTPD_RESULT_ABORTED, complete->result);
    OK(complete->response_size >= STREAM_TEST_SIZE / 2);
    OK(complete->response_size < STREAM_TEST_SIZE);

    complete = &completes.items[6];
    EXPECT_EQ_INT(HTTP_METHOD_POST, complete->method);
    EXPECT_EQ_STR("/partial", complete->target);
    EXPECT_EQ_INT(0, complete->status_code);
    EXPECT_EQ_INT(HTTPD_RESULT_ABORTED, complete->result);
    EXPECT_EQ_INT((int)strlen(partial), (int)complete->request_size);
    EXPECT_EQ_INT(0, (int)complete->response_size);

    complete = &completes.items[7];
    EXPECT_EQ_INT(HTTP_METHOD_HEAD, complete->method);
    EXPECT_EQ_STR("/item/y", complete->target);
    EXPECT_EQ_INT(200, complete->status_code);
    EXPECT_EQ_INT(HTTPD_RESULT_SENT, complete->result);

    return 0;
}

/* The options of the listen sockets and the limit of clients. */
DEF_TEST(server_options)
{
    char dir[] = "/tmp/test_libhttp_XXXXXX";
    CHECK_NOT_NULL(mkdtemp(dir));
    char path[128];
    ssnprintf(path, sizeof(path), "%s/httpd.sock", dir);

    httpd_listen_t *listen_options = httpd_listen_init();
    CHECK_NOT_NULL(listen_options);

    /* a server needs a listen socket */
    OK(http_test_init(listen_options, NULL, httpd_request, NULL) == NULL);
    OK(http_test_init(NULL, NULL, httpd_request, NULL) == NULL);
    EXPECT_EQ_INT(-1, httpd_loop(NULL));

    EXPECT_EQ_INT(-1, httpd_listen_unix(listen_options, NULL));
    EXPECT_EQ_INT(-1, httpd_listen_unix(listen_options, &(httpd_listen_unix_t){0}));
    EXPECT_EQ_INT(-1, httpd_listen_unix(NULL, &(httpd_listen_unix_t){.path = path}));
    httpd_listen_tcp_t tcp_options = { .node = "127.0.0.1", .service = "0" };
    EXPECT_EQ_INT(-1, httpd_listen_tcp(NULL, &tcp_options));

    /* the errors are not logged: they are in errno */
    httpd_listen_tcp_t bad_options = { .node = "127.0.0.1", .service = "no-such-service" };
    int listen_status = httpd_listen_tcp(listen_options, &bad_options);
    int listen_errno = errno;
    EXPECT_EQ_INT(-1, listen_status);
    EXPECT_EQ_INT(EADDRNOTAVAIL, listen_errno);
    listen_status = httpd_listen_tcp(listen_options, NULL);
    listen_errno = errno;
    EXPECT_EQ_INT(-1, listen_status);
    EXPECT_EQ_INT(EINVAL, listen_errno);
    httpd_listen_unix_t bad_unix = { .path = path, .group = "no-such-group-of-the-test" };
    listen_status = httpd_listen_unix(listen_options, &bad_unix);
    listen_errno = errno;
    EXPECT_EQ_INT(-1, listen_status);
    EXPECT_EQ_INT(EINVAL, listen_errno);
    struct stat bad_st = {0};
    EXPECT_EQ_INT(-1, stat(path, &bad_st));
    httpd_t *httpd_none = httpd_init(listen_options, NULL);
    listen_errno = errno;
    OK(httpd_none == NULL);
    EXPECT_EQ_INT(EINVAL, listen_errno);
    EXPECT_EQ_INT(0, httpd_listen_num(listen_options));

    /* the default values: only the owner can connect */
    EXPECT_EQ_INT(0, httpd_listen_unix(listen_options, &(httpd_listen_unix_t){.path = path}));
    struct stat st = {0};
    EXPECT_EQ_INT(0, stat(path, &st));
    OK(S_ISSOCK(st.st_mode));
    EXPECT_EQ_INT(0600, (int)(st.st_mode & 07777));

    /* the default backlog */
    EXPECT_EQ_INT(0, httpd_listen_tcp(listen_options, &tcp_options));
    EXPECT_EQ_INT(2, httpd_listen_num(listen_options));
    struct sockaddr_in sa = {0};
    socklen_t sa_len = sizeof(sa);
    EXPECT_EQ_INT(0, httpd_listen_address(listen_options, 1, (struct sockaddr *)&sa, &sa_len));
    int port = ntohs(sa.sin_port);
    OK(port > 0);

    /* a server with a single client and without callback */
    httpd_config_t config = {
        .max_clients = 1,
        .head_timeout = MS_TO_CDTIME_T(400),
        .keepalive_max_requests = 1,
    };
    httpd_t *httpd_options = http_test_init(listen_options, &config, NULL, NULL);
    CHECK_NOT_NULL(httpd_options);
    pthread_t thread;
    EXPECT_EQ_INT(0, pthread_create(&thread, NULL, httpd_config_server, httpd_options));

    /* the first client keeps the only slot until its timeout */
    int idle = socket_connect_tcp("127.0.0.1", port, 0, 0);
    OK(idle >= 0);
    EXPECT_EQ_INT(0, swrite(idle, "GET /", 5));
    usleep(50000);

    /* the second one waits in the backlog, it is not rejected */
    int saved_port = httpd_port;
    httpd_port = port;
    cdtime_t start = cdtime();
    EXPECT_EQ_INT(404, http_raw_status("GET / HTTP/1.1\r\nHost: a\r\n\r\n"));
    uint64_t elapsed = CDTIME_T_TO_MS(cdtime() - start);
    OK(elapsed >= 250);
    OK(elapsed < 4000);
    EXPECT_EQ_INT(408, http_fd_status(idle));

    /* also through the unix socket */
    int unix_status = -1;
    const char *request = "GET / HTTP/1.1\r\nHost: a\r\n\r\n";
    int fd = socket_connect_unix_stream(path, 0);
    if ((fd >= 0) && (swrite(fd, request, strlen(request)) == 0)) {
        unix_status = http_fd_status(fd);
    } else if (fd >= 0) {
        close(fd);
    }
    EXPECT_EQ_INT(404, unix_status);

    httpd_stop(httpd_options);
    pthread_join(thread, NULL);

    /* a server that was stopped can be run again, and a stop that comes
     * before the loop is for the next one */
    EXPECT_EQ_INT(0, pthread_create(&thread, NULL, httpd_config_server, httpd_options));
    EXPECT_EQ_INT(404, http_raw_status("GET / HTTP/1.1\r\nHost: a\r\n\r\n"));
    httpd_stop(httpd_options);
    pthread_join(thread, NULL);
    httpd_stop(httpd_options);
    EXPECT_EQ_INT(0, httpd_loop(httpd_options));
    httpd_port = saved_port;

    httpd_free(httpd_options);
    httpd_listen_free(listen_options);

    unlink(path);
    rmdir(dir);

    return 0;
}

/* A client uses its connection for several requests while the server keeps
 * it open. */
DEF_TEST(client_connection)
{
    http_fixture_t fixture;
    httpd_config_t config = {
        .keepalive_timeout = MS_TO_CDTIME_T(300),
        .keepalive_max_requests = 3,
    };
    EXPECT_EQ_INT(0, http_fixture_start(&fixture, &config, httpd_api_request, NULL));

    http_client_config_t client_config = {
        .host = "test.example",
        .timeout = TIME_T_TO_CDTIME_T(5),
    };
    http_response_t response = {0};

    int fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    http_client_t *client = http_client_init(fd, &client_config);
    CHECK_NOT_NULL(client);
    OK(http_client_is_open(client));

    http_request_t request = {
        .method = HTTP_METHOD_GET, .target = "/item/1", .version = HTTP_VERSION_1_1,
    };
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    EXPECT_EQ_INT(200, response.status_code);
    OK(http_client_is_open(client));

    /* the content can be taken out of the response */
    size_t length = 0;
    char *content = http_response_take_content(&response, &length);
    CHECK_NOT_NULL(content);
    EXPECT_EQ_INT(38, (int)length);
    EXPECT_EQ_STR("item=1 params=1 method=GET data=(null)", content);
    OK(response.content == NULL);
    EXPECT_EQ_INT(0, (int)response.content_length);
    OK(response.headers.num > 0);
    /* there is nothing else to take */
    length = 1;
    OK(http_response_take_content(&response, &length) == NULL);
    EXPECT_EQ_INT(0, (int)length);
    http_response_reset(&response);
    free(content);

    /* a response without content and a request with content */
    request.method = HTTP_METHOD_HEAD;
    request.target = "/item/2";
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    EXPECT_EQ_INT(200, response.status_code);
    OK(response.content == NULL);
    OK(http_response_take_content(&response, NULL) == NULL);
    http_response_reset(&response);
    OK(http_client_is_open(client));

    /* the server closes the connection after its last request */
    request = (http_request_t){
        .method = HTTP_METHOD_POST, .target = "/split?x", .version = HTTP_VERSION_1_1,
        .content = "abc", .content_length = 3,
    };
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    EXPECT_EQ_STR("path=/split query=x length=3 params=0", response.content);
    EXPECT_EQ_STR("close", http_header_get(&response.headers, "Connection"));
    http_response_reset(&response);
    OK(!http_client_is_open(client));

    EXPECT_EQ_INT(HTTP_ERROR_NOT_CONNECTED, http_client_fetch(client, &request, &response));
    OK(response.content == NULL);
    EXPECT_EQ_INT(0, (int)response.headers.num);
    http_client_free(client);
    close(fd);

    /* the request asks to close the connection */
    fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    client = http_client_init(fd, &client_config);
    CHECK_NOT_NULL(client);
    http_header_t close_headers[] = {
        { .name = "Connection", .value = "TE, Close" },
    };
    request = (http_request_t){
        .method = HTTP_METHOD_GET, .target = "/item/1", .version = HTTP_VERSION_1_1,
        .headers = HTTP_HEADER_VIEW(close_headers),
    };
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    EXPECT_EQ_INT(200, response.status_code);
    http_response_reset(&response);
    OK(!http_client_is_open(client));
    http_client_free(client);
    close(fd);

    /* a chunked response does not end the connection, and the server can
     * close a connection that waits: the next request fails */
    fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    client = http_client_init(fd, &client_config);
    CHECK_NOT_NULL(client);
    request = (http_request_t){
        .method = HTTP_METHOD_GET, .target = "/stream", .version = HTTP_VERSION_1_1,
    };
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    OK(http_stream_check(response.content, response.content_length));
    http_response_reset(&response);
    OK(http_client_is_open(client));
    request.target = "/item/1";
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    http_response_reset(&response);
    OK(http_client_is_open(client));
    usleep(700000);
    OK(http_client_fetch(client, &request, &response) != HTTP_OK);
    OK(!http_client_is_open(client));
    OK(response.content == NULL);
    http_client_free(client);
    close(fd);

    /* a HTTP/1.0 request: the server closes the connection */
    fd = socket_connect_tcp("127.0.0.1", fixture.port, 0, 0);
    OK(fd >= 0);
    client = http_client_init(fd, &client_config);
    CHECK_NOT_NULL(client);
    request.version = HTTP_VERSION_1_0;
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    EXPECT_EQ_INT(200, response.status_code);
    http_response_reset(&response);
    OK(!http_client_is_open(client));
    http_client_free(client);
    close(fd);

    http_fixture_stop(&fixture);

    /* the Host header of the client, in the server that shows the headers */
    fd = socket_connect_tcp("127.0.0.1", httpd_port, 0, 0);
    OK(fd >= 0);
    client = http_client_init(fd, &client_config);
    CHECK_NOT_NULL(client);
    request = (http_request_t){
        .method = HTTP_METHOD_GET, .target = "/host", .version = HTTP_VERSION_1_1,
    };
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    OK((response.content != NULL) && (strstr(response.content, "\nHost: test.example\n") != NULL));
    http_response_reset(&response);
    /* this server does not keep the connections */
    OK(!http_client_is_open(client));
    http_client_free(client);
    close(fd);

    /* a response followed by data that is not part of it */
    int fds[2];
    EXPECT_EQ_INT(0, socketpair(AF_UNIX, SOCK_STREAM, 0, fds));
    const char *data = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nokHTTP/1.1 200 OK\r\n";
    EXPECT_EQ_INT(0, swrite(fds[1], data, strlen(data)));
    client = http_client_init(fds[0], NULL);
    CHECK_NOT_NULL(client);
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    EXPECT_EQ_STR("ok", response.content);
    http_response_reset(&response);
    OK(!http_client_is_open(client));
    http_client_free(client);
    close(fds[0]);
    close(fds[1]);

    http_client_free(NULL);
    OK(!http_client_is_open(NULL));
    OK(http_response_take_content(NULL, &length) == NULL);

    return 0;
}

/* What the callback of the headers has seen. */
typedef struct {
    atomic_int calls;
    atomic_int errors;
} http_head_t;

/* Maximum size of the body in the server of server_head. */
#define HTTP_HEAD_MAX_BODY 16

static int http_head_cb(httpd_request_t *request, size_t *max_body_size, void *user_data)
{
    http_head_t *head = user_data;
    atomic_fetch_add(&head->calls, 1);

    /* The request has its headers, but not its content, and the limit is the
     * one of the server. */
    if ((request->content != NULL) || (request->content_length != 0) ||
        (request->num_params != 0) || (*max_body_size != HTTP_HEAD_MAX_BODY) ||
        (http_header_get(request->headers, "Host") == NULL) ||
        (httpd_request_address(request, NULL) == NULL)) {
        atomic_fetch_add(&head->errors, 1);
        return 500;
    }

    if (strcmp(request->path, "/deny") == 0)
        return 403;

    /* an invalid status code */
    if (strcmp(request->path, "/bad") == 0)
        return 99;

    /* The response of the callback is the one that is sent. */
    if (strcmp(request->path, "/auth") == 0) {
        http_header_t headers[] = {
            { .name = "WWW-Authenticate", .value = "Basic realm=\"test\"" },
        };
        http_header_view_t view = HTTP_HEADER_VIEW(headers);
        if (httpd_response(request, 401, &view, "who?", 4) != 0)
            atomic_fetch_add(&head->errors, 1);
        return 0;
    }

    if (strcmp(request->path, "/small") == 0) {
        *max_body_size = 4;
    } else if (strcmp(request->path, "/large") == 0) {
        *max_body_size = 1024;
    } else if (strcmp(request->path, "/query") == 0) {
        if ((request->query == NULL) || (strcmp(request->query, "a=1") != 0))
            atomic_fetch_add(&head->errors, 1);
    }

    return 0;
}

/* Number of requests that got to the request callback of server_head. */
static atomic_int http_head_requests;

static void http_head_request(httpd_request_t *request, void *user_data)
{
    atomic_fetch_add(&http_head_requests, 1);
    httpd_request(request, user_data);
}

/* The callback of the headers decides before the body is read. */
DEF_TEST(server_head)
{
    httpd_listen_t *listen_head = httpd_listen_init();
    CHECK_NOT_NULL(listen_head);
    int port = http_test_listen(listen_head, 8);
    OK(port > 0);

    http_head_t head = {0};
    httpd_config_t config = {
        .keepalive_max_requests = 1,
        .max_body_size = HTTP_HEAD_MAX_BODY,
        .head_cb = http_head_cb,
        .head_data = &head,
    };
    httpd_t *httpd_head = http_test_init(listen_head, &config, http_head_request, NULL);
    CHECK_NOT_NULL(httpd_head);

    pthread_t thread;
    EXPECT_EQ_INT(0, pthread_create(&thread, NULL, httpd_info_server, httpd_head));

    int saved_port = httpd_port;
    httpd_port = port;
    atomic_store(&http_head_requests, 0);

    char response[2048];

    /* a request that goes on: the request callback gets its target and its body */
    const char *request = "POST /query?a=1 HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n\r\nhello";
    ssize_t len = http_raw(request, strlen(request), response, sizeof(response) - 1);
    OK(len > 0);
    response[len > 0 ? len : 0] = '\0';
    OK(strncmp(response, "HTTP/1.1 200 ", 13) == 0);
    OK(strstr(response, " path=/query?a=1 length=5\n") != NULL);
    OK(strstr(response, "\ncontent=hello\n") != NULL);
    EXPECT_EQ_INT(1, atomic_load(&head.calls));
    EXPECT_EQ_INT(1, atomic_load(&http_head_requests));

    /* a request that is rejected: the client that waits is not told to send
     * the body, the request callback is not called and the connection is
     * closed */
    request = "POST /deny HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\nExpect: 100-continue\r\n\r\n";
    len = http_raw(request, strlen(request), response, sizeof(response) - 1);
    OK(len > 0);
    response[len > 0 ? len : 0] = '\0';
    OK(strncmp(response, "HTTP/1.1 403 ", 13) == 0);
    OK(strstr(response, "100 Continue") == NULL);
    OK(strstr(response, "\r\nConnection: close\r\n") != NULL);
    OK(strstr(response, "\r\nContent-Length: 0\r\n") != NULL);
    EXPECT_EQ_INT(2, atomic_load(&head.calls));
    EXPECT_EQ_INT(1, atomic_load(&http_head_requests));

    /* the same when the body was sent with the headers */
    EXPECT_EQ_INT(403, http_raw_status("POST /deny HTTP/1.1\r\nHost: a\r\n"
                                       "Content-Length: 5\r\n\r\nhello"));
    EXPECT_EQ_INT(403, http_raw_status("GET /deny HTTP/1.1\r\nHost: a\r\n\r\n"));
    EXPECT_EQ_INT(1, atomic_load(&http_head_requests));

    /* the response of the callback */
    request = "POST /auth HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n\r\nhello";
    len = http_raw(request, strlen(request), response, sizeof(response) - 1);
    OK(len > 0);
    response[len > 0 ? len : 0] = '\0';
    OK(strncmp(response, "HTTP/1.1 401 ", 13) == 0);
    OK(strstr(response, "\r\nWWW-Authenticate: Basic realm=\"test\"\r\n") != NULL);
    OK(strstr(response, "\r\nConnection: close\r\n") != NULL);
    OK((len > 4) && (strcmp(response + len - 4, "who?") == 0));
    EXPECT_EQ_INT(1, atomic_load(&http_head_requests));

    /* a status code that cannot be sent */
    EXPECT_EQ_INT(500, http_raw_status("GET /bad HTTP/1.1\r\nHost: a\r\n\r\n"));
    EXPECT_EQ_INT(1, atomic_load(&http_head_requests));

    /* the limit of the body: the one of the server */
    EXPECT_EQ_INT(200, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 16\r\n\r\n"
                                       "0123456789abcdef"));
    EXPECT_EQ_INT(413, http_raw_status("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 17\r\n\r\n"
                                       "0123456789abcdefg"));
    /* a lower one */
    EXPECT_EQ_INT(200, http_raw_status("POST /small HTTP/1.1\r\nHost: a\r\n"
                                       "Content-Length: 4\r\n\r\n0123"));
    EXPECT_EQ_INT(413, http_raw_status("POST /small HTTP/1.1\r\nHost: a\r\n"
                                       "Content-Length: 5\r\n\r\n01234"));
    EXPECT_EQ_INT(200, http_raw_status("POST /small HTTP/1.1\r\nHost: a\r\n"
                                       "Transfer-Encoding: chunked\r\n\r\n4\r\n0123\r\n0\r\n\r\n"));
    EXPECT_EQ_INT(413, http_raw_status("POST /small HTTP/1.1\r\nHost: a\r\n"
                                       "Transfer-Encoding: chunked\r\n\r\n"
                                       "5\r\n01234\r\n0\r\n\r\n"));
    /* and a higher one */
    request = "POST /large HTTP/1.1\r\nHost: a\r\nContent-Length: 32\r\n\r\n"
              "0123456789abcdef0123456789abcdef";
    len = http_raw(request, strlen(request), response, sizeof(response) - 1);
    OK(len > 0);
    response[len > 0 ? len : 0] = '\0';
    OK(strncmp(response, "HTTP/1.1 200 ", 13) == 0);
    OK(strstr(response, " path=/large length=32\n") != NULL);
    EXPECT_EQ_INT(200, http_raw_status("POST /large HTTP/1.1\r\nHost: a\r\n"
                                       "Transfer-Encoding: chunked\r\n\r\n"
                                       "14\r\n0123456789abcdef0123\r\n0\r\n\r\n"));

    /* the requests rejected by the server do not get to the callback */
    int calls = atomic_load(&head.calls);
    EXPECT_EQ_INT(400, http_raw_status("GET / HTTP/1.1\r\n\r\n"));
    EXPECT_EQ_INT(calls, atomic_load(&head.calls));

    /* a request that goes on is told to send its body after the callback */
    int fd = socket_connect_tcp("127.0.0.1", port, 0, 0);
    OK(fd >= 0);
    request = "POST /small HTTP/1.1\r\nHost: a\r\nContent-Length: 4\r\n"
              "Expect: 100-continue\r\n\r\n";
    EXPECT_EQ_INT(0, swrite(fd, request, strlen(request)));
    const char *interim = "HTTP/1.1 100 Continue\r\n\r\n";
    struct pollfd pfd = {.fd = fd, .events = POLLIN};
    EXPECT_EQ_INT(1, poll(&pfd, 1, 5000));
    EXPECT_EQ_INT((int)strlen(interim), (int)read(fd, response, strlen(interim)));
    OK(memcmp(response, interim, strlen(interim)) == 0);
    EXPECT_EQ_INT(calls + 1, atomic_load(&head.calls));
    EXPECT_EQ_INT(0, swrite(fd, "0123", 4));
    EXPECT_EQ_INT(200, http_fd_status(fd));

    httpd_port = saved_port;

    httpd_stop(httpd_head);
    pthread_join(thread, NULL);
    httpd_free(httpd_head);
    httpd_listen_free(listen_head);

    EXPECT_EQ_INT(0, atomic_load(&head.errors));

    return 0;
}

/* A client that opens its connections. */
DEF_TEST(client_connect)
{
    char dir[] = "/tmp/test_libhttp_XXXXXX";
    CHECK_NOT_NULL(mkdtemp(dir));
    char path[128];
    ssnprintf(path, sizeof(path), "%s/httpd.sock", dir);

    /* a server with a unix socket and a TCP socket that closes the
     * connections that wait for a request very soon */
    httpd_listen_t *listen_connect = httpd_listen_init();
    CHECK_NOT_NULL(listen_connect);
    EXPECT_EQ_INT(0, http_test_listen_unix(listen_connect, path, 0600, false));
    int port = http_test_listen(listen_connect, 8);
    OK(port > 0);

    httpd_config_t config = { .keepalive_timeout = MS_TO_CDTIME_T(100) };
    httpd_t *httpd_connect = http_test_init(listen_connect, &config, httpd_request, NULL);
    CHECK_NOT_NULL(httpd_connect);

    pthread_t thread;
    EXPECT_EQ_INT(0, pthread_create(&thread, NULL, httpd_info_server, httpd_connect));

    http_client_config_t client_config = { .timeout = TIME_T_TO_CDTIME_T(5) };
    http_request_t request = {
        .method = HTTP_METHOD_GET, .target = "/one", .version = HTTP_VERSION_1_1,
    };
    http_response_t response = {0};

    /* The unix socket: the connection is opened by the first request. */
    http_client_t *client = http_client_init_unix(path, &client_config);
    CHECK_NOT_NULL(client);
    OK(!http_client_is_open(client));
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    EXPECT_EQ_INT(200, response.status_code);
    OK((response.content != NULL) && (strstr(response.content, " path=/one ") != NULL));
    OK((response.content != NULL) && (strstr(response.content, "\nHost: localhost\n") != NULL));
    http_response_reset(&response);
    /* it is kept for the next one */
    OK(http_client_is_open(client));
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    http_response_reset(&response);
    OK(http_client_is_open(client));

    /* The server closes the connection that waits: a request that can be
     * repeated is sent in a new connection. */
    usleep(400000);
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    EXPECT_EQ_INT(200, response.status_code);
    http_response_reset(&response);
    OK(http_client_is_open(client));

    /* One that cannot be repeated fails, and the next request has a new
     * connection. */
    usleep(400000);
    request.method = HTTP_METHOD_POST;
    request.content = "hello";
    request.content_length = 5;
    EXPECT_EQ_INT(HTTP_ERROR_CLOSED, http_client_fetch(client, &request, &response));
    EXPECT_EQ_INT(0, http_client_errno(client));
    OK(!http_client_is_open(client));
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    OK((response.content != NULL) && (strstr(response.content, "\ncontent=hello\n") != NULL));
    http_response_reset(&response);

    /* The request asks to close the connection. */
    http_header_t close_headers[] = {
        { .name = "Connection", .value = "close" },
    };
    request = (http_request_t){
        .method = HTTP_METHOD_GET, .target = "/", .version = HTTP_VERSION_1_1,
        .headers = HTTP_HEADER_VIEW(close_headers),
    };
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    http_response_reset(&response);
    OK(!http_client_is_open(client));
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    http_response_reset(&response);
    http_client_free(client);

    /* The TCP socket: the Host header has the port of the server. */
    request = (http_request_t){
        .method = HTTP_METHOD_GET, .target = "/tcp", .version = HTTP_VERSION_1_1,
    };
    char service[16];
    ssnprintf(service, sizeof(service), "%d", port);
    char host_header[64];
    ssnprintf(host_header, sizeof(host_header), "\nHost: 127.0.0.1:%d\n", port);
    client = http_client_init_tcp("127.0.0.1", service, &client_config);
    CHECK_NOT_NULL(client);
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    EXPECT_EQ_INT(200, response.status_code);
    OK((response.content != NULL) && (strstr(response.content, host_header) != NULL));
    http_response_reset(&response);
    OK(http_client_is_open(client));
    usleep(400000);
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    http_response_reset(&response);
    http_client_free(client);

    /* the host of the configuration */
    http_client_config_t host_config = { .host = "example.com" };
    client = http_client_init_tcp("localhost", service, &host_config);
    CHECK_NOT_NULL(client);
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    OK((response.content != NULL) && (strstr(response.content, "\nHost: example.com\n") != NULL));
    http_response_reset(&response);
    http_client_free(client);

    httpd_stop(httpd_connect);
    pthread_join(thread, NULL);
    httpd_free(httpd_connect);
    httpd_listen_free(listen_connect);

    /* Nobody listens: the error of the socket, every time. */
    client = http_client_init_tcp("127.0.0.1", service, &client_config);
    CHECK_NOT_NULL(client);
    for (int i = 0; i < 2; i++) {
        EXPECT_EQ_INT(HTTP_ERROR_SOCKET, http_client_fetch(client, &request, &response));
        EXPECT_EQ_INT(ECONNREFUSED, http_client_errno(client));
        OK(!http_client_is_open(client));
    }
    /* a request that is not valid is not an error of the socket */
    request.target = "/a b";
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_REQUEST, http_client_fetch(client, &request, &response));
    EXPECT_EQ_INT(0, http_client_errno(client));
    request.target = "/";
    http_client_free(client);

    client = http_client_init_unix(path, &client_config);
    CHECK_NOT_NULL(client);
    EXPECT_EQ_INT(HTTP_ERROR_SOCKET, http_client_fetch(client, &request, &response));
    EXPECT_EQ_INT(ECONNREFUSED, http_client_errno(client));
    EXPECT_EQ_INT(0, unlink(path));
    EXPECT_EQ_INT(HTTP_ERROR_SOCKET, http_client_fetch(client, &request, &response));
    EXPECT_EQ_INT(ENOENT, http_client_errno(client));
    http_client_free(client);
    EXPECT_EQ_INT(0, rmdir(dir));

    /* A service that does not exist, or that is not a port: it is looked up
     * without the network, to send its port in the Host header. */
    OK(http_client_init_tcp("127.0.0.1", "no-such-service", &client_config) == NULL);
    OK(http_client_init_tcp("127.0.0.1", "0", &client_config) == NULL);
    OK(http_client_init_tcp("127.0.0.1", "65536", &client_config) == NULL);
    OK(http_client_init_tcp("127.0.0.1", "80a", &client_config) == NULL);
    client = http_client_init_tcp("127.0.0.1", "65535", &client_config);
    CHECK_NOT_NULL(client);
    http_client_free(client);

    /* Arguments that are not valid. */
    char long_path[512];
    memset(long_path, 'a', sizeof(long_path) - 1);
    long_path[sizeof(long_path) - 1] = '\0';
    OK(http_client_init_unix(long_path, NULL) == NULL);
    OK(http_client_init_unix(NULL, NULL) == NULL);
    OK(http_client_init_tcp(NULL, "80", NULL) == NULL);
    OK(http_client_init_tcp("", "80", NULL) == NULL);
    OK(http_client_init_tcp("bad\r\nhost", "80", NULL) == NULL);

    /* The error of the socket of a client with a connection of the caller. */
    client = http_client_init(-1, NULL);
    CHECK_NOT_NULL(client);
    EXPECT_EQ_INT(0, http_client_errno(client));
    EXPECT_EQ_INT(HTTP_ERROR_SOCKET, http_client_fetch(client, &request, &response));
    EXPECT_EQ_INT(EBADF, http_client_errno(client));
    http_client_free(client);
    EXPECT_EQ_INT(0, http_client_errno(NULL));

    OK(response.content == NULL);

    return 0;
}

/* The content of a request generated in pieces. */
typedef struct {
    size_t size;      /* size of the content */
    size_t piece;     /* maximum size of a piece */
    size_t sent;
    size_t fail_at;   /* the callback fails after this size, if it is not 0 */
} http_test_source_t;

static ssize_t http_test_source(char *buf, size_t size, void *data)
{
    http_test_source_t *source = data;

    if ((source->fail_at != 0) && (source->sent >= source->fail_at))
        return -1;

    size_t len = source->size - source->sent;
    if (len > size)
        len = size;
    if (len > source->piece)
        len = source->piece;
    for (size_t i = 0; i < len; i++)
        buf[i] = (char)('a' + ((source->sent + i) % 26));
    source->sent += len;

    return (ssize_t)len;
}

/* The content of a response received in pieces. */
typedef struct {
    buf_t buf;
    size_t size;
    size_t calls;
    int status_code;
    bool keep;         /* keep the content in buf */
    bool other;        /* a byte that is not 'x' */
    size_t fail_at;    /* the callback fails after this size, if it is not 0 */
} http_test_sink_t;

static int http_test_sink(const http_response_t *response, const void *buf, size_t size,
                          void *data)
{
    http_test_sink_t *sink = data;

    sink->calls++;
    sink->status_code = response->status_code;
    sink->size += size;
    for (size_t i = 0; i < size; i++) {
        if (((const char *)buf)[i] != 'x')
            sink->other = true;
    }
    if (sink->keep && (buf_put(&sink->buf, buf, size) != 0))
        return -1;
    if ((sink->fail_at != 0) && (sink->size >= sink->fail_at))
        return -1;

    return 0;
}

/* Sends a GET request in a socket pair whose other side has already sent
 * the response, and maybe closed. The content is given to the sink. */
static http_error_t http_test_stream_response(const char *data, bool close_server,
                                              http_response_t *response, http_test_sink_t *sink)
{
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0)
        return HTTP_ERROR_SOCKET;

    http_error_t error = HTTP_ERROR_SOCKET;
    if (swrite(fds[1], data, strlen(data)) == 0) {
        if (close_server) {
            close(fds[1]);
            fds[1] = -1;
        }
        http_client_config_t config = { .timeout = MS_TO_CDTIME_T(500), .max_content_length = 4 };
        http_client_t *client = http_client_init(fds[0], &config);
        if (client != NULL) {
            http_request_t request = {
                .method = HTTP_METHOD_GET, .target = "/", .version = HTTP_VERSION_1_1,
            };
            error = http_client_fetch_stream(client, &request, response, http_test_sink, sink);
            http_client_free(client);
        }
    }

    close(fds[0]);
    if (fds[1] >= 0)
        close(fds[1]);

    return error;
}

/* Contents that are not in memory: the one of the request is generated by a
 * callback and the one of the response is given to another one. */
DEF_TEST(client_stream)
{
    char service[16];
    ssnprintf(service, sizeof(service), "%d", httpd_port);
    http_client_config_t config = {
        .timeout = TIME_T_TO_CDTIME_T(30),
        /* it does not apply to the content given to a callback */
        .max_content_length = 1024,
    };
    http_client_t *client = http_client_init_tcp("127.0.0.1", service, &config);
    CHECK_NOT_NULL(client);

    http_response_t response = {0};

    /* The content of the request: small pieces, several chunks and none. */
    http_test_source_t source = { .size = 11, .piece = 3 };
    http_request_t request = {
        .method = HTTP_METHOD_POST, .target = "/stream", .version = HTTP_VERSION_1_1,
        .content_cb = http_test_source, .content_data = &source,
    };
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    EXPECT_EQ_INT(200, response.status_code);
    OK((response.content != NULL) && (strstr(response.content, " length=11\n") != NULL));
    OK((response.content != NULL) &&
       (strstr(response.content, "\nTransfer-Encoding: chunked\n") != NULL));
    OK((response.content != NULL) && (strstr(response.content, "\ncontent=abcdefghijk\n") != NULL));
    OK((response.content != NULL) && (strstr(response.content, "\nContent-Length:") == NULL));
    http_response_reset(&response);

    source = (http_test_source_t){ .size = 100000, .piece = SIZE_MAX };
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    OK((response.content != NULL) && (strstr(response.content, " length=100000\n") != NULL));
    EXPECT_EQ_INT(100000, (int)source.sent);
    http_response_reset(&response);

    source = (http_test_source_t){ .size = 0, .piece = 1 };
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    OK((response.content != NULL) && (strstr(response.content, " length=0\n") != NULL));
    http_response_reset(&response);

    /* the callback fails: at the start and after a part of the content */
    source = (http_test_source_t){ .size = 100000, .piece = SIZE_MAX, .fail_at = 20000 };
    EXPECT_EQ_INT(HTTP_ERROR_ABORTED, http_client_fetch(client, &request, &response));
    OK(!http_client_is_open(client));
    OK(response.content == NULL);
    /* the client can be used after the error */
    source = (http_test_source_t){ .size = 5, .piece = 5 };
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch(client, &request, &response));
    OK((response.content != NULL) && (strstr(response.content, "\ncontent=abcde\n") != NULL));
    http_response_reset(&response);

    /* a callback with a content, or in a request without chunks */
    request.content = "hello";
    request.content_length = 5;
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_REQUEST, http_client_fetch(client, &request, &response));
    request.content = NULL;
    request.content_length = 0;
    request.version = HTTP_VERSION_1_0;
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_REQUEST, http_client_fetch(client, &request, &response));

    /* The content of a response larger than the limit of the client, which
     * is delimited by its length. */
    request = (http_request_t){
        .method = HTTP_METHOD_GET, .target = "/big", .version = HTTP_VERSION_1_1,
    };
    EXPECT_EQ_INT(HTTP_ERROR_TOO_LARGE, http_client_fetch(client, &request, &response));

    http_test_sink_t sink = {0};
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch_stream(client, &request, &response,
                                                    http_test_sink, &sink));
    EXPECT_EQ_INT(200, response.status_code);
    EXPECT_EQ_INT(200, sink.status_code);
    OK(sink.size == BIG_RESPONSE_SIZE);
    OK(sink.calls > 1);
    OK(!sink.other);
    OK(response.content == NULL);
    EXPECT_EQ_INT(0, (int)response.content_length);
    OK(http_header_get(&response.headers, "Content-Length") != NULL);
    http_response_reset(&response);

    /* the callback stops */
    sink = (http_test_sink_t){ .fail_at = 100000 };
    EXPECT_EQ_INT(HTTP_ERROR_ABORTED, http_client_fetch_stream(client, &request, &response,
                                                               http_test_sink, &sink));
    OK(sink.size < BIG_RESPONSE_SIZE);
    OK(!http_client_is_open(client));
    EXPECT_EQ_INT(0, (int)response.headers.num);

    /* a response without content: the callback is not called */
    request.target = "/nocontent";
    sink = (http_test_sink_t){0};
    EXPECT_EQ_INT(HTTP_OK, http_client_fetch_stream(client, &request, &response,
                                                    http_test_sink, &sink));
    EXPECT_EQ_INT(204, response.status_code);
    EXPECT_EQ_INT(0, (int)sink.calls);
    http_response_reset(&response);

    EXPECT_EQ_INT(HTTP_ERROR_INVALID_REQUEST,
                  http_client_fetch_stream(client, &request, &response, NULL, NULL));
    http_client_free(client);

    /* A content in chunks. */
    sink = (http_test_sink_t){ .keep = true };
    EXPECT_EQ_INT(HTTP_OK, http_test_stream_response(
                               "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                               "5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n", false, &response, &sink));
    EXPECT_EQ_INT(11, (int)sink.size);
    OK((buf_len(&sink.buf) == 11) && (memcmp(sink.buf.ptr, "hello world", 11) == 0));
    OK(response.content == NULL);
    http_response_reset(&response);
    buf_destroy(&sink.buf);

    /* A content delimited by the end of the connection. */
    sink = (http_test_sink_t){ .keep = true };
    EXPECT_EQ_INT(HTTP_OK, http_test_stream_response("HTTP/1.0 200 OK\r\n\r\nhello world", true,
                                                     &response, &sink));
    OK((buf_len(&sink.buf) == 11) && (memcmp(sink.buf.ptr, "hello world", 11) == 0));
    http_response_reset(&response);
    buf_destroy(&sink.buf);

    /* A content that is not complete: the callback got a part of it. */
    sink = (http_test_sink_t){ .keep = true };
    EXPECT_EQ_INT(HTTP_ERROR_CLOSED, http_test_stream_response(
                                         "HTTP/1.1 200 OK\r\nContent-Length: 11\r\n\r\nhello",
                                         true, &response, &sink));
    OK((buf_len(&sink.buf) == 5) && (memcmp(sink.buf.ptr, "hello", 5) == 0));
    buf_destroy(&sink.buf);
    sink = (http_test_sink_t){ .keep = true };
    EXPECT_EQ_INT(HTTP_ERROR_INVALID_RESPONSE, http_test_stream_response(
                                         "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                                         "5\r\nhello\r\nzz\r\n", true, &response, &sink));
    buf_destroy(&sink.buf);

    OK(response.content == NULL);
    EXPECT_EQ_INT(0, (int)response.headers.num);

    return 0;
}

int main(void)
{
    http_test_body_init();

    if (http_server_init() != 0) {
        printf("Failed to start the http server.\n");
        return 1;
    }

    RUN_TEST(method);
    RUN_TEST(parse_request);
    RUN_TEST(parse_response);
    RUN_TEST(chunked);
    RUN_TEST(header_set);
    RUN_TEST(success);
    RUN_TEST(server_errors);
    RUN_TEST(server_requests);
    RUN_TEST(server_expect_continue);
    RUN_TEST(server_pending_clients);
    RUN_TEST(server_slow_reader);
    RUN_TEST(server_lingering_close);
    RUN_TEST(server_response_take);
    RUN_TEST(server_chunked_body);
    RUN_TEST(server_config);
    RUN_TEST(server_slow_callback);
    RUN_TEST(server_request_line);
    RUN_TEST(server_min_rate);
    RUN_TEST(server_client_info);
    RUN_TEST(server_shared_listen);
    RUN_TEST(server_unix_socket);
    RUN_TEST(url);
    RUN_TEST(server_request);
    RUN_TEST(server_route);
    RUN_TEST(server_stream);
    RUN_TEST(server_keepalive);
    RUN_TEST(server_keepalive_default);
    RUN_TEST(server_listen);
    RUN_TEST(server_complete);
    RUN_TEST(server_options);
    RUN_TEST(server_head);
    RUN_TEST(client_fetch);
    RUN_TEST(client_timeout);
    RUN_TEST(client_response);
    RUN_TEST(client_errno);
    RUN_TEST(client_small_chunks);
    RUN_TEST(client_max_content);
    RUN_TEST(client_trailing_data);
    RUN_TEST(client_not_socket);
    RUN_TEST(client_connection);
    RUN_TEST(client_connect);
    RUN_TEST(client_stream);

    httpd_stop(httpd);
    pthread_join(httpd_listen_thread, NULL);
    httpd_free(httpd);
    httpd_listen_free(httpd_listen);

    END_TEST;
}
