// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2007,2008 Florian octo Forster
// SPDX-FileCopyrightText: Copyright (C) 2008 Michael Stapelberg
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Florian octo Forster <octo at collectd.org>
// SPDX-FileContributor: Michael Stapelberg <michael+git at stapelberg.de>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socketvar.h>

#include "plugins/tcpconns/tcpconns.h"

#pragma GCC diagnostic ignored "-Wcast-align"

static const char *tcp_state[] = {
    "CLOSED",    "LISTEN",      "SYN_SENT",
    "SYN_RECV",  "ESTABLISHED", "CLOSE_WAIT",
    "FIN_WAIT1", "CLOSING",     "LAST_ACK",
    "FIN_WAIT2", "TIME_WAIT"};

#define TCP_STATE_LISTEN 1
#define TCP_STATE_MIN 0
#define TCP_STATE_MAX 10

struct netinfo_conn {
    uint32_t unknown1[2];
    uint16_t dstport;
    uint16_t unknown2;
    struct in6_addr dstaddr;
    uint16_t srcport;
    uint16_t unknown3;
    struct in6_addr srcaddr;
    uint32_t unknown4[36];
    uint16_t tcp_state;
    uint16_t unknown5[7];
};

struct netinfo_header {
    unsigned int proto;
    unsigned int size;
};

#define NETINFO_TCP 3
extern int netinfo(int proto, void *data, int *size, int n);

int conn_read(void)
{
    int size = netinfo(NETINFO_TCP, 0, 0, 0);
    if (size < 0) {
        PLUGIN_ERROR("netinfo failed return: %i", size);
        return -1;
    }

    if (size == 0) {
        conn_submit_all(tcp_state, TCP_STATE_MIN, TCP_STATE_MAX);
        return 0;
    }

    if (((size_t)size < sizeof(struct netinfo_header)) ||
        (((size_t)size - sizeof(struct netinfo_header)) % sizeof(struct netinfo_conn) != 0)) {
        PLUGIN_ERROR("invalid buffer size");
        return -1;
    }

    void *data = malloc((size_t)size);
    if (data == NULL) {
        PLUGIN_ERROR("malloc failed");
        return -1;
    }

    int buf_size = size;
    if (netinfo(NETINFO_TCP, data, &buf_size, 0) < 0) {
        PLUGIN_ERROR("netinfo failed");
        free(data);
        return -1;
    }

    if ((buf_size < 0) || (buf_size > size) ||
        ((size_t)buf_size < sizeof(struct netinfo_header))) {
        PLUGIN_ERROR("invalid buffer size");
        free(data);
        return -1;
    }

    struct netinfo_header *header = (struct netinfo_header *)data;
    size_t max_nconn = ((size_t)buf_size - sizeof(struct netinfo_header)) /
                       sizeof(struct netinfo_conn);
    size_t nconn = header->size;
    if (nconn > max_nconn)
        nconn = max_nconn;

    struct netinfo_conn *conn = (struct netinfo_conn *)((unsigned char *)data +
                                                        sizeof(struct netinfo_header));

    for (size_t i = 0; i < nconn; conn++, i++) {
        struct sockaddr_storage saddr_storage = {0};
        struct sockaddr_storage daddr_storage = {0};

        if (IN6_IS_ADDR_V4MAPPED(&conn->srcaddr)) {
            struct sockaddr_in *saddr = (struct sockaddr_in *)&saddr_storage;
            saddr->sin_family = AF_INET;
            saddr->sin_port = conn->srcport;
            memcpy(&saddr->sin_addr.s_addr, &conn->srcaddr.s6_addr[12],
                   sizeof(saddr->sin_addr.s_addr));
        } else {
            struct sockaddr_in6 *saddr = (struct sockaddr_in6 *)&saddr_storage;
            saddr->sin6_family = AF_INET6;
            saddr->sin6_port = conn->srcport;
            memcpy(saddr->sin6_addr.s6_addr, conn->srcaddr.s6_addr,
                   sizeof(saddr->sin6_addr.s6_addr));
        }

        if (IN6_IS_ADDR_V4MAPPED(&conn->dstaddr)) {
            struct sockaddr_in *daddr = (struct sockaddr_in *)&daddr_storage;
            daddr->sin_family = AF_INET;
            daddr->sin_port = conn->dstport;
            memcpy(&daddr->sin_addr.s_addr, &conn->dstaddr.s6_addr[12],
                   sizeof(daddr->sin_addr.s_addr));
        } else {
            struct sockaddr_in6 *daddr = (struct sockaddr_in6 *)&daddr_storage;
            daddr->sin6_family = AF_INET6;
            daddr->sin6_port = conn->dstport;
            memcpy(daddr->sin6_addr.s6_addr, conn->dstaddr.s6_addr,
                   sizeof(daddr->sin6_addr.s6_addr));
        }

        conn_handle_ports((struct sockaddr *)&saddr_storage, (struct sockaddr *)&daddr_storage,
                          conn->tcp_state, TCP_STATE_MIN, TCP_STATE_MAX);
    }

    free(data);

    conn_submit_all(tcp_state, TCP_STATE_MIN, TCP_STATE_MAX);

    return 0;
}
