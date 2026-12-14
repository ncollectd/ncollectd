// SPDX-License-Identifier: GPL-2.0-only

#include <stddef.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/un.h>
#include <arpa/inet.h>

#include <sys/stat.h>
#include <sys/un.h>
#include <grp.h>

#include "libhttp/parser.h"
#include "libhttp/httpd.h"
#include "libutils/common.h"
#include "libutils/buf.h"

#include "log.h"

#define STATIC_ARRAY_SIZE(a) (sizeof(a) / sizeof(*(a)))

#define BUFFER_SIZE      4096
#define REQUEST_MAX_SIZE 65536
#define HEADER_SIZE      64
#define BODY_MAX_SIZE    (16 * 1024 * 1024)
/* Maximum time a client may stay idle before the connection is closed. */
#define CLIENT_IDLE_TIMEOUT TIME_T_TO_CDTIME_T(30)
/* Maximum poll() timeout (ms) while there are connected clients. */
#define POLL_CHECK_INTERVAL 1000

typedef enum {
    HTTPD_CLIENT_STATE_READ_REQUEST,
    HTTPD_CLIENT_STATE_READ_DATA,
    HTTPD_CLIENT_STATE_DONE
} httpd_client_state_t;

struct httpd_client_s {
    union {
        struct sockaddr_un su;
        struct sockaddr_in in;
        struct sockaddr_in6 in6;
    };
    httpd_client_state_t state;
    int fd;
    http_parse_header_t headers[HEADER_SIZE];
    http_parse_request_t request;
    size_t offset_data;
    ssize_t content_length;
    size_t bin_last_len;
    cdtime_t last_activity;
    buf_t bin;
    buf_t bout;
};

struct httpd_listen_s {
    int num;
    int *fds;
};

struct httpd_s {
    int timeout;

    atomic_bool run;

    int listeners;

    size_t npfds_max;
    struct pollfd *pfds;

    size_t nclients;
    httpd_client_t **clients;
};

/* Parse a decimal integer with an optional sign. On error errno is set to
 * EINVAL (empty or non numeric) or ERANGE (overflow). */
static ssize_t parse_integer(const char *number, size_t length)
{
    ssize_t sign = 1;
    const unsigned char *pos = (const unsigned char *)number;
    const unsigned char *end = pos + length;

    if ((pos < end) && ((*pos == '-') || (*pos == '+'))) {
        if (*pos == '-')
            sign = -1;
        pos++;
    }

    if (pos == end) {
        errno = EINVAL;
        return 0;
    }

    ssize_t ret = 0;
    while (pos < end) {
        if ((*pos < '0') || (*pos > '9')) {
            errno = EINVAL;
            return 0;
        }
        ssize_t digit = *pos++ - '0';
        if (ret > (SSIZE_MAX - digit) / 10) {
            errno = ERANGE;
            return sign == 1 ? SSIZE_MAX : -SSIZE_MAX;
        }
        ret = ret * 10 + digit;
    }

    return sign * ret;
}

httpd_listen_t *httpd_listen_init(void)
{
    httpd_listen_t *httpd_listen = calloc(1, sizeof(*httpd_listen));
    if (httpd_listen == NULL) {
// FIXME ERROR
        return NULL;
    }

    return httpd_listen;
}

void httpd_listen_free(httpd_listen_t *httpd_listen)
{
    if (httpd_listen == NULL)
        return;

    for (int i = 0; i < httpd_listen->num; i++) {
        close(httpd_listen->fds[i]);
    }

    free(httpd_listen->fds);
    free(httpd_listen);
}

static void httpd_client_free(httpd_client_t *client)
{
    if (client == NULL)
        return;

    buf_destroy(&client->bin);
    buf_destroy(&client->bout);
    free(client);
}

static httpd_client_t *httpd_client_alloc(int fd)
{
    httpd_client_t *client = calloc(1, sizeof(httpd_client_t));
    if (client == NULL)
        return NULL;

    client->fd = fd;
    client->state = HTTPD_CLIENT_STATE_READ_REQUEST;
    client->content_length = -1;
    client->last_activity = cdtime();
    client->request.headers = client->headers;
    client->request.num_headers = STATIC_ARRAY_SIZE(client->headers);

    int status = buf_resize(&client->bin, BUFFER_SIZE);
    if (status != 0) {
        httpd_client_free(client);
        return NULL;
    }

    status = buf_resize(&client->bout, BUFFER_SIZE);
    if (status != 0) {
        httpd_client_free(client);
        return NULL;
    }

    return client;
}

/* Returns the request Content-Length, -1 if there is none or < -1 if the
 * request body cannot be delimited unambiguously (RFC 7230 section 3.3.3). */
static ssize_t httpd_client_get_content_length(httpd_client_t *client)
{
    ssize_t content_length = -1;

    for (size_t i = 0; i < client->request.num_headers; i++) {
        /* Transfer-Encoding (chunked) bodies are not supported. */
        if (client->request.headers[i].header == HTTP_HEADER_TRANSFER_ENCODING)
            return -2;

        if (client->request.headers[i].header == HTTP_HEADER_CONTENT_LENGTH) {
            ssize_t value = parse_integer(client->request.headers[i].value,
                                          client->request.headers[i].value_len);
            /* Several Content-Length headers with different values. */
            if ((content_length >= 0) && (value != content_length))
                return -2;
            content_length = value;
        }
    }

    return content_length;
}

#define WRITE_TIMEOUT 10000

ssize_t httpd_write(int fd,  buf_t *buf)
{
    size_t len = buf_len(buf);
    size_t written = 0;

    while (written < len) {
        ssize_t wsize = write(fd, buf->ptr + written, len - written);
        if (wsize < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN) {
                /* The client socket is non-blocking: wait until it is writable. */
                struct pollfd pfd = {.fd = fd, .events = POLLOUT};
                int status = poll(&pfd, 1, WRITE_TIMEOUT);
                if ((status > 0) || ((status < 0) && (errno == EINTR)))
                    continue;
                if (status == 0)
                    ERROR("Timeout writing http response.");
                else
                    ERROR("poll failed: %s", STRERRNO);
                return -1;
            }
            ERROR("write failed: %s", STRERRNO);
            return -1;
        }
        written += wsize;
    }

    return written;
}

int httpd_response(httpd_client_t *client, http_version_t version, http_status_code_t status_code,
                   http_header_set_t *headers, void *content, size_t content_length)
{
    const char *sversion = http_get_version(version);
    if (sversion == NULL)
       return -1;

    const int nstatus_code = http_get_status(status_code);

    const char *status_reason = http_get_status_reason(status_code);
    if (status_reason == NULL)
       return -1;

    int status = 0;
    status |= buf_put(&client->bout, sversion, strlen(sversion));
    status |= buf_putchar(&client->bout, ' ');
    status |= buf_putitoa(&client->bout, nstatus_code);
    status |= buf_putchar(&client->bout, ' ');
    status |= buf_put(&client->bout, status_reason, strlen(status_reason));
    status |= buf_put(&client->bout, "\r\n", 2);

    if (headers != NULL) {
        for (size_t i=0; i < headers->num; i++) {
            const char *header = http_get_header(headers->ptr[i].header_name);
            if (header != NULL) {
                status |= buf_put(&client->bout, header, strlen(header));
                status |= buf_put(&client->bout, ": ", 2);
                status |= buf_put(&client->bout, headers->ptr[i].value,
                                                 strlen(headers->ptr[i].value));
                status |= buf_put(&client->bout, "\r\n", 2);
            }
        }
    }

    const char *header = http_get_header(HTTP_HEADER_CONTENT_LENGTH);
    if (header != NULL) {
        status |= buf_put(&client->bout, header, strlen(header));
        status |= buf_put(&client->bout, ": ", 2);
        status |= buf_putitoa(&client->bout, content_length);
        status |= buf_put(&client->bout, "\r\n", 2);
    }

    /* The connection is always closed after the response. */
    header = http_get_header(HTTP_HEADER_CONNECTION);
    if (header != NULL) {
        status |= buf_put(&client->bout, header, strlen(header));
        status |= buf_put(&client->bout, ": close\r\n", 9);
    }

    status |= buf_put(&client->bout, "\r\n", 2);

    if ((content != NULL) && (content_length > 0))
        status |= buf_put(&client->bout, content, content_length);

    if (status != 0)
        return status;

    if (httpd_write(client->fd, &client->bout) < 0)
        return -1;

    return 0;
}

ssize_t httpd_read(int fd, buf_t *buf, size_t min_size)
{
    ssize_t size = 0;
    while (true) {
        if (buf_avail(buf) < min_size) {
            if (buf_resize(buf, min_size) != 0)
                return -1;
        }

        size_t avail = buf_avail(buf);
        ssize_t rsize = read(fd, buf->ptr + buf->pos, avail);
        if (rsize < 0) {
            if (errno == EINTR)
                continue;
        // if ((errno == EAGAIN) || (errno == EWOULDBLOCK)) {
            if (errno == EAGAIN) {
        // XXX
            }
            return rsize;
        } else if (rsize == 0) {
            return size;
        }

        buf->pos += rsize;
        size += rsize;

        return size;
    }

    return size;
}

int httpd_client_read(httpd_client_t *client)
{
    client->last_activity = cdtime();

    switch (client->state) {
    case HTTPD_CLIENT_STATE_READ_REQUEST: {
        ssize_t rsize = httpd_read(client->fd, &client->bin, BUFFER_SIZE);
        if (rsize <= 0)
            return -1;
/* returns number of bytes consumed if successful, -2 if request is partial, -1 if failed */
// const char *buf, size_t len, size_t last_len);
        /* num_headers is an in/out parameter: restore the capacity before each call */
        client->request.num_headers = STATIC_ARRAY_SIZE(client->headers);
        int status = http_parse_request(&client->request, (char *)client->bin.ptr,
                                        buf_len(&client->bin), client->bin_last_len);
        client->bin_last_len = buf_len(&client->bin);
        if (status > 0) {
            client->content_length = httpd_client_get_content_length(client);
            if (client->content_length < -1) {
                httpd_response(client, HTTP_VERSION_1_1, HTTP_STATUS_400, NULL, NULL, 0);
                return -1;
            }
            if (client->content_length > BODY_MAX_SIZE)
                return -1; // RequestBodyTooLarge
            if (client->content_length > 0)
                client->state = HTTPD_CLIENT_STATE_READ_DATA;
            else
                client->state = HTTPD_CLIENT_STATE_DONE; // FIXME
            client->offset_data = status;

            if (client->state == HTTPD_CLIENT_STATE_READ_DATA) {
                if (client->content_length > 0) {
                    ssize_t readed = (ssize_t)(buf_len(&client->bin) - client->offset_data);
                    if (readed >= client->content_length) {
                        client->state = HTTPD_CLIENT_STATE_DONE;
                        return 0;
                    }
                }
            }

            return status;
//            break; /* successfully parsed the request */
        } else if (status == -1) {
//            return ParseError;
            if (client->request.num_headers == STATIC_ARRAY_SIZE(client->headers))
                httpd_response(client, HTTP_VERSION_1_1, HTTP_STATUS_431, NULL, NULL, 0);
            return -1;
        }
        /* request is incomplete, continue the loop */
//        assert(pret == -2);
        if (buf_len(&client->bin) >= REQUEST_MAX_SIZE)
            return -1; // RequestIsTooLongError;
    }   break;
    case HTTPD_CLIENT_STATE_READ_DATA: {
        ssize_t rsize = httpd_read(client->fd, &client->bin, BUFFER_SIZE);
        if (rsize <= 0) {
            client->state = HTTPD_CLIENT_STATE_DONE;
            return -1;
        } else if (client->content_length > 0) {
            ssize_t readed = (ssize_t)(buf_len(&client->bin) - client->offset_data);
            if (readed >= client->content_length) {
                client->state = HTTPD_CLIENT_STATE_DONE;
                return 0;
            }
        }
    }   break;
    case HTTPD_CLIENT_STATE_DONE:
        break;
    }
    return 0;
}

int httpd_loop(httpd_t *httpd, httpd_request_t request_cb)
{
    while (httpd->run) {
        int timeout = httpd->timeout;
        if ((httpd->nclients > 0) && ((timeout < 0) || (timeout > POLL_CHECK_INTERVAL)))
            timeout = POLL_CHECK_INTERVAL;

        /* Client slots are not contiguous: poll the whole array, free slots
         * have fd == -1 and are ignored by poll(). */
        int result = poll(httpd->pfds, httpd->npfds_max, timeout);
        if (result > 0) {
            for (int i = 0; i < httpd->listeners; i++) {
                if (httpd->pfds[i].revents & POLLIN) {
                    struct sockaddr_in cliaddr;
                    socklen_t addrlen = sizeof(cliaddr);

                    int client_socket = accept(httpd->pfds[i].fd, (struct sockaddr *)&cliaddr, &addrlen);
                    if (client_socket < 0) {
                        if ((errno != EINTR) && (errno != EAGAIN) && (errno != EWOULDBLOCK) &&
                            (errno != ECONNABORTED))
                            ERROR("accept failed: %s", STRERRNO);
                        continue;
                    }

                    size_t j;
                    for (j = httpd->listeners; j < httpd->npfds_max; j++) {
                        if (httpd->pfds[j].fd == -1) {
                            int flags = fcntl (client_socket, F_GETFL, 0);
                            if (flags == -1)
                                flags = 0;
                            int status = fcntl (client_socket, F_SETFL, flags | O_NONBLOCK);
                            if (status < 0) {

                            }
                            httpd->clients[j] = httpd_client_alloc(client_socket);
                            if (httpd->clients[j] != NULL) {
                                httpd->pfds[j].fd = client_socket;
                                httpd->pfds[j].events = POLLIN;
                                httpd->nclients++;
                            } else {
                                close(client_socket);
                            }
                            break;
                        }
                    }
                    if (j == httpd->npfds_max) {
                        if (client_socket >= 0)
                            close(client_socket);
                    }
                }
            }
            for (size_t i = httpd->listeners; i < httpd->npfds_max; i++) {
                if ((httpd->pfds[i].fd >= 0) && !(httpd->pfds[i].revents & POLLIN) &&
                    (httpd->pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL))) {
                    close(httpd->pfds[i].fd);
                    httpd->pfds[i].fd = -1;
                    httpd->pfds[i].events = 0;
                    httpd->pfds[i].revents = 0;
                    httpd_client_free(httpd->clients[i]);
                    httpd->clients[i] = NULL;
                    httpd->nclients--;
                    continue;
                }
                if ((httpd->pfds[i].fd > 0) && (httpd->pfds[i].revents & POLLIN)) {
                    int status = httpd_client_read(httpd->clients[i]);
                    if (status == -1) {
                        close(httpd->pfds[i].fd);
                        httpd->pfds[i].fd = -1;
                        httpd->pfds[i].events = 0;
                        httpd->pfds[i].revents = 0;
                        httpd_client_free(httpd->clients[i]);
                        httpd->clients[i] = NULL;
                        httpd->nclients--;
#if 0
                    } else if (status == 0) {
                        close(httpd->pfds[i].fd);
                        httpd->pfds[i].fd = -1;
                        httpd->pfds[i].events = 0;
                        httpd->pfds[i].revents = 0;
                        httpd_client_free(httpd->clients[i]);
                        httpd->clients[i] = NULL;
                        httpd->nclients--;
#endif
                    } else {
                        if (httpd->clients[i]->state == HTTPD_CLIENT_STATE_DONE) {


                            if (request_cb != NULL) {
                                httpd_client_t *client = httpd->clients[i];
                                /* bin may have been reallocated after parsing:
                                 * use the offsets, not the parsed pointers. */
                                http_header_set_t headers = {0};
                                for (size_t h = 0; h < client->request.num_headers; h++) {
                                    http_parse_header_t *ph = &client->request.headers[h];
                                    if (ph->name == NULL)
                                        continue; /* obsolete line folding */
                                    http_header_append(&headers, ph->header,
                                                       (const char *)client->bin.ptr + ph->name_offset,
                                                       ph->name_len,
                                                       (const char *)client->bin.ptr + ph->value_offset,
                                                       ph->value_len);
                                }
#if  0
                                if (client->request.path_len > 0){
                                    client->request.path[client->request.path_len-1] = '\0';
                                } else {
                                    client->request.path = NULL;
                                }
#endif
                                if (client->content_length > 0) {
                                    request_cb(client, client->request.http_version,
                                               client->request.http_method,
                                               (const char *)client->bin.ptr + client->request.path_offset,
                                               client->request.path_len,
                                               &headers,
                                               client->bin.ptr + client->offset_data,
                                               client->content_length);
                                } else {
                                    request_cb(client, client->request.http_version,
                                               client->request.http_method,
                                               (const char *)client->bin.ptr + client->request.path_offset,
                                               client->request.path_len,
                                               &headers, NULL, 0);
                                }
                                http_header_reset(&headers);
                            }

                            close(httpd->pfds[i].fd);
                            httpd->pfds[i].fd = -1;
                            httpd->pfds[i].events = 0;
                            httpd->pfds[i].revents = 0;
                            httpd_client_free(httpd->clients[i]);
                            httpd->clients[i] = NULL;
                            httpd->nclients--;
                        }
                    }
                }
            }
        }

        if (httpd->nclients > 0) {
            cdtime_t now = cdtime();
            for (size_t i = httpd->listeners; i < httpd->npfds_max; i++) {
                httpd_client_t *client = httpd->clients[i];
                if ((client == NULL) || (httpd->pfds[i].fd < 0))
                    continue;
                if ((now < client->last_activity) ||
                    ((now - client->last_activity) < CLIENT_IDLE_TIMEOUT))
                    continue;
                close(httpd->pfds[i].fd);
                httpd->pfds[i].fd = -1;
                httpd->pfds[i].events = 0;
                httpd->pfds[i].revents = 0;
                httpd_client_free(client);
                httpd->clients[i] = NULL;
                httpd->nclients--;
            }
        }
    }

    return 0;
}

static int httpd_listen_add(httpd_listen_t *httpd_listen, int fd)
{
    int *tmp = realloc(httpd_listen->fds, sizeof(httpd_listen->fds[0]) * (httpd_listen->num + 1));
    if (tmp == NULL) {
// FIXME
        return -1;
    }

    httpd_listen->fds = tmp;
    httpd_listen->fds[httpd_listen->num] = fd;
    httpd_listen->num++;

    return 0;
}

int httpd_open_unix_socket(httpd_listen_t *httpd_listen, char const *file, int backlog,
                                           char const *group, int perms, bool delete)
{
    struct sockaddr_un sa = {0};
    if (strlen(file) >= sizeof(sa.sun_path)) {
        ERROR("Socket path \"%s\" is too long (max %zu bytes).", file, sizeof(sa.sun_path) - 1);
        return -1;
    }

    int fd = socket(PF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        ERROR("socket failed: %s", STRERRNO);
        return -1;
    }

    sa.sun_family = AF_UNIX;
    sstrncpy(sa.sun_path, file, sizeof(sa.sun_path));

    DEBUG("socket path = %s", sa.sun_path);

    if (delete) {
        errno = 0;
        int status = unlink(sa.sun_path);
        if ((status != 0) && (errno != ENOENT)) {
            WARNING("Deleting socket file \"%s\" failed: %s", sa.sun_path, STRERRNO);
        } else if (status == 0) {
            DEBUG("Successfully deleted socket file \"%s\".", sa.sun_path);
        }
    }

    int status = bind(fd, (struct sockaddr *)&sa, sizeof(sa));
    if (status != 0) {
        ERROR("bind failed: %s", STRERRNO);
        close(fd);
        return -1;
    }

    status = chmod(sa.sun_path, perms);
    if (status == -1) {
        ERROR("chmod failed: %s", STRERRNO);
        close(fd);
        return -1;
    }

    /* Set the group before listen(), so no connection can be accepted
     * before ownership and permissions are in place. */
    if (group != NULL) {
        long int grbuf_size = sysconf(_SC_GETGR_R_SIZE_MAX);
        if (grbuf_size <= 0)
            grbuf_size = sysconf(_SC_PAGESIZE);
        if (grbuf_size <= 0)
            grbuf_size = 4096;

        struct group *g = NULL;
        char grbuf[grbuf_size];
        struct group sg;
        status = getgrnam_r(group, &sg, grbuf, sizeof(grbuf), &g);
        if (status != 0) {
            WARNING("getgrnam_r (%s) failed: %s", group, STRERROR(status));
        } else if (g == NULL) {
            WARNING("No such group: `%s'", group);
        } else if (chown(sa.sun_path, (uid_t)-1, g->gr_gid) != 0) {
            WARNING("chown (%s, -1, %i) failed: %s", sa.sun_path, (int)g->gr_gid, STRERRNO);
        }
    }

    status = listen(fd, backlog);
    if (status != 0) {
        ERROR("listen failed: %s", STRERRNO);
        close(fd);
        return -1;
    }

    if (httpd_listen_add(httpd_listen, fd) != 0) {
        close(fd);
        return -1;
    }

    return 0;
}

int httpd_open_socket(httpd_listen_t *httpd_listen, const char *node, const char *service, int backlog)
{
    struct addrinfo ai_hints = {
        .ai_family = AF_UNSPEC,
        .ai_flags = AI_ADDRCONFIG | AI_PASSIVE,
        .ai_protocol = IPPROTO_TCP,
        .ai_socktype = SOCK_STREAM,
    };

    struct addrinfo *ai_list = NULL;
    int status = getaddrinfo(node, service, &ai_hints, &ai_list);
    if (status != 0) {
        ERROR("getaddrinfo (%s, %s) failed: %s", (node == NULL) ? "(null)" : node,
              (service == NULL) ? "(null)" : service, gai_strerror(status));
        return -1;
    }

    int nlisten = 0;
    for (struct addrinfo *ai = ai_list; ai != NULL; ai = ai->ai_next) {
        int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            ERROR("socket(2) failed: %s", STRERRNO);
            continue;
        }

        if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &(int){1}, sizeof(int)) != 0) {
            ERROR("setsockopt(SO_REUSEADDR) failed: %s", STRERRNO);
            close(fd);
            continue;
        }

#ifdef IPV6_V6ONLY
        /* Use the same dual-stack behaviour on every platform: the IPv4
         * address is bound with its own socket. */
        if (ai->ai_family == AF_INET6) {
            if (setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &(int){1}, sizeof(int)) != 0)
                WARNING("setsockopt(IPV6_V6ONLY) failed: %s", STRERRNO);
        }
#endif

        if (bind(fd, ai->ai_addr, ai->ai_addrlen) == -1) {
            ERROR("bind: %s", STRERRNO);
            close(fd);
            continue;
        }

        status = listen(fd, backlog);
        if (status != 0) {
            ERROR("listen failed: %s", STRERRNO);
            close(fd);
            continue;
        }

        if (httpd_listen_add(httpd_listen, fd) != 0) {
            ERROR("Failed to add listen socket.");
            close(fd);
            continue;
        }

        nlisten++;
    }

    freeaddrinfo(ai_list);

    if (nlisten == 0)
        return -1;

    return 0;
}

void httpd_stop(httpd_t *httpd)
{
    if (httpd == NULL)
        return;

    httpd->run = false;
}

void httpd_free(httpd_t *httpd)
{
    if (httpd == NULL)
        return;

    /* Client slots are sparse in [listeners, npfds_max); listener fds are
     * owned and closed by httpd_listen_free. */
    if (httpd->clients != NULL) {
        for (size_t i = httpd->listeners; i < httpd->npfds_max; i++) {
            if (httpd->clients[i] == NULL)
                continue;
            if (httpd->clients[i]->fd >= 0)
                close(httpd->clients[i]->fd);
            httpd_client_free(httpd->clients[i]);
        }
    }
    free(httpd->clients);

    free(httpd->pfds);

    free(httpd);
}

httpd_t *httpd_init(httpd_listen_t *httpd_listen, int max, int timeout)
{
    if (httpd_listen == NULL)
        return NULL;

    if (httpd_listen->num >= max)
        return NULL;

    httpd_t *httpd = calloc(1,sizeof(*httpd));
    if (httpd == NULL)
        return NULL;

    httpd->run = true;
    httpd->timeout = timeout;
    httpd->npfds_max = max;
    httpd->nclients  = 0;

    httpd->pfds = malloc(sizeof(httpd->pfds[0])*max);
    if (httpd->pfds == NULL) {
        free(httpd);
        return NULL;
    }

    for (int i = 0; i < httpd_listen->num; i++) {
        httpd->pfds[i].fd = httpd_listen->fds[i];
        httpd->pfds[i].events = POLLIN;
    }

    httpd->listeners = httpd_listen->num;

    for (int i = httpd_listen->num; i < max; i++) {
        httpd->pfds[i].fd = -1;
        httpd->pfds[i].events = 0;
        httpd->pfds[i].revents = 0;
    }

    httpd->clients = calloc(max, sizeof(httpd->clients[0]));
    if (httpd->clients == NULL) {
        free(httpd->pfds);
        free(httpd);
        return NULL;;
    }

    return httpd;
}
