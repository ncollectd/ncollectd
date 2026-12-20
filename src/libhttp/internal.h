/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

/* Helpers shared by the client and the server, they are not part of the API. */

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdbool.h>
#include <stddef.h>
#include <time.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>

#include "libutils/common.h"
#include "libutils/time.h"
#include "libutils/buf.h"

/* Flag of send() to not raise SIGPIPE if the peer has closed the connection.
 * Where it does not exist see http_fd_nosigpipe(). */
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#ifndef MSG_DONTWAIT
#define MSG_DONTWAIT 0
#endif

static inline bool http_errno_would_block(int err)
{
#if defined(EWOULDBLOCK) && (EWOULDBLOCK != EAGAIN)
    if (err == EWOULDBLOCK)
        return true;
#endif
    return err == EAGAIN;
}

/* Optional whitespace of a header value (RFC 9110 section 5.6.3). */
static inline bool http_is_ows(char c)
{
    return (c == ' ') || (c == '\t');
}

/* Sets the O_NONBLOCK and FD_CLOEXEC flags. Returns 0 on success or -1 on
 * error (errno is set). */
static inline int http_fd_setup(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if ((flags == -1) || (fcntl(fd, F_SETFL, flags | O_NONBLOCK) == -1))
        return -1;

    flags = fcntl(fd, F_GETFD, 0);
    if ((flags == -1) || (fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == -1))
        return -1;

    return 0;
}

/* Creates a socket that is close-on-exec and, if nonblock is true,
 * non-blocking. The flags are set atomically if possible: another thread
 * can fork and exec at any time. Returns the socket or -1 on error (errno is
 * set). */
static inline int http_socket(int domain, int type, int protocol, bool nonblock)
{
    int fd = -1;

#if defined(SOCK_CLOEXEC) && defined(SOCK_NONBLOCK)
    fd = socket(domain, type | SOCK_CLOEXEC | (nonblock ? SOCK_NONBLOCK : 0), protocol);
    if ((fd >= 0) || (errno != EINVAL))
        return fd;
#endif

    fd = socket(domain, type, protocol);
    if (fd < 0)
        return -1;

    int flags = fcntl(fd, F_GETFD, 0);
    bool done = (flags != -1) && (fcntl(fd, F_SETFD, flags | FD_CLOEXEC) != -1);
    if (done && nonblock) {
        flags = fcntl(fd, F_GETFL, 0);
        done = (flags != -1) && (fcntl(fd, F_SETFL, flags | O_NONBLOCK) != -1);
    }
    if (!done) {
        int err = errno;
        close(fd);
        errno = err;
        return -1;
    }

    return fd;
}

/* Size of the head of a chunk written by http_chunk_head(). */
#define HTTP_CHUNK_HEAD_SIZE 6

/* Writes the head of a chunk of the chunked transfer coding: the size of its
 * data, which is 0xffff at most, with four hexadecimal digits and CRLF. */
static inline void http_chunk_head(char *head, size_t size)
{
    static const char digits[] = "0123456789abcdef";
    head[0] = digits[(size >> 12) & 0xf];
    head[1] = digits[(size >> 8) & 0xf];
    head[2] = digits[(size >> 4) & 0xf];
    head[3] = digits[size & 0xf];
    head[4] = '\r';
    head[5] = '\n';
}

/* In the systems without MSG_NOSIGNAL (macOS, some BSD) the signal is
 * disabled with an option of the socket. It does nothing in the other
 * systems, or if fd is not a socket. */
static inline void http_fd_nosigpipe(int fd)
{
#ifdef SO_NOSIGPIPE
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &(int){1}, sizeof(int));
#else
    (void)fd;
#endif
}

/* Disables the Nagle algorithm in a TCP socket. The messages are sent in as
 * few writes as possible, but the pieces of a stream are written one by one:
 * with the algorithm a small one (e.g. the last chunk) waits until the peer
 * acknowledges the previous one, which the peer can delay. */
static inline void http_fd_nodelay(int fd)
{
#ifdef TCP_NODELAY
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &(int){1}, sizeof(int));
#else
    (void)fd;
#endif
}

/* Makes room for size bytes at the end of buf. The buffer is doubled, because
 * buf_resize() only adds a page to a large buffer: a reallocation for every
 * read of a large content, which is quadratic where realloc() has to copy
 * the data. max_avail is the maximum room that can be needed (never less
 * than size), to not allocate memory beyond the limit of the content.
 * Returns 0 on success or -1 if there is no memory. */
static inline int http_buf_reserve(buf_t *buf, size_t size, size_t max_avail)
{
    if (buf_avail(buf) >= size)
        return 0;

    size_t need = buf->size > size ? buf->size : size;
    if (need > max_avail)
        need = max_avail;
    if (need < size)
        need = size;

    return buf_resize(buf, need) != 0 ? -1 : 0;
}

/* Parses a Content-Length value, which is not '\0' terminated: 1*DIGIT (RFC
 * 9110 section 8.6). On overflow the value is saturated to SIZE_MAX. Returns
 * 0 on success or -1 if it is not a number. */
int http_parse_content_length(const char *number, size_t length, size_t *value);

/* Time used for the timeouts and the deadlines. Unlike cdtime() it is not
 * affected by changes of the system clock (when a monotonic clock is
 * available), so it can only be compared with other values returned by this
 * function. */
static inline cdtime_t http_clock(void)
{
#if defined(HAVE_CLOCK_GETTIME) && defined(CLOCK_MONOTONIC)
    struct timespec ts = {0, 0};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        return TIMESPEC_TO_CDTIME_T(&ts);
#endif
    return cdtime();
}

