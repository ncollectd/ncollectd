// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "libutils/common.h"

#ifdef HAVE_NETINET_TCP_H
#include <netinet/tcp.h>
#endif

static int test_write_full(int fd, const char *buf, size_t size)
{
    while (size > 0) {
        ssize_t status = write(fd, buf, size);
        if (status < 0) {
            if ((errno == EINTR) || (errno == EAGAIN))
                continue;
            fprintf(stderr, "Failed to write: %s.\n", STRERRNO);
            return -1;
        }
        buf += status;
        size -= (size_t)status;
    }

    return 0;
}

int test_dump_file(char *base_path, char *file, int fdw)
{
    char file_path[PATH_MAX];
    int len = ssnprintf(file_path, sizeof(file_path), "%s/%s", base_path, file);
    if ((len < 0) || ((size_t)len >= sizeof(file_path))) {
        fprintf(stderr, "Path too long: '%s/%s'.\n", base_path, file);
        return -1;
    }

    int fdr = open(file_path, O_RDONLY);
    if (fdr < 0) {
        fprintf(stderr, "Cannot open '%s'.\n", file_path);
        return -1;
    }

    char buffer[8192];
    ssize_t size = 0;
    int ret = 0;
    while ((size = read(fdr, buffer, sizeof(buffer))) != 0) {
        if (size < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "Failed to read '%s': %s.\n", file_path, STRERRNO);
            ret = -1;
            break;
        }
        if (test_write_full(fdw, buffer, (size_t)size) != 0) {
            ret = -1;
            break;
        }
    }

    close(fdr);

    return ret;
}

int test_slow_dump_file(char *base_path, char *file, int fdw)
{
    char file_path[PATH_MAX];
    int len = ssnprintf(file_path, sizeof(file_path), "%s/%s", base_path, file);
    if ((len < 0) || ((size_t)len >= sizeof(file_path))) {
        fprintf(stderr, "Path too long: '%s/%s'.\n", base_path, file);
        return -1;
    }

    int fdr = open(file_path, O_RDONLY);
    if (fdr < 0) {
        fprintf(stderr, "Cannot open '%s'.\n", file_path);
        return -1;
    }

#if defined(SOL_TCP)
    int val = 1;
	setsockopt(fdw, SOL_TCP, TCP_NODELAY, &val, sizeof(val));
#endif

    char buffer[8192];
    ssize_t size = 0;
    int ret = 0;
    while ((size = read(fdr, buffer, sizeof(buffer))) != 0) {
        if (size < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "Failed to read '%s': %s.\n", file_path, STRERRNO);
            ret = -1;
            break;
        }
        for (ssize_t i = 0; i < size; i++) {
            if (test_write_full(fdw, buffer + i, 1) != 0) {
                ret = -1;
                break;
            }
        }
        if (ret != 0)
            break;
    }

    close(fdr);

    return ret;
}
