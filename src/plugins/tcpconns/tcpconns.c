// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2007,2008 Florian octo Forster
// SPDX-FileCopyrightText: Copyright (C) 2008 Michael Stapelberg
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Florian octo Forster <octo at collectd.org>
// SPDX-FileContributor: Michael Stapelberg <michael+git at stapelberg.de>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/itoa.h"

#ifdef HAVE_SYSCTLBYNAME
#    ifdef HAVE_NET_IF_H
#        include <net/if.h>
#    endif
#    include <netinet/in.h>
#    include <netinet/ip.h>
#    include <netinet/ip6.h>
#elif defined(HAVE_KVM_GETFILES)
#    include <netinet/in.h>
#elif defined(HAVE_LIBKVM_NLIST)
#    include <arpa/inet.h>
#    include <net/route.h>
#    include <netinet/in.h>
#    include <netinet/ip.h>
#elif defined(KERNEL_AIX)
#    include <arpa/inet.h>
#endif

#define TCPCONNS_CFG_PORT 0x01
#define TCPCONNS_CFG_ADDR 0x02

typedef struct {
    uint16_t start;
    uint16_t end;
} inet_port_t;

typedef struct {
    size_t num;
    inet_port_t *ptr;
} inet_ports_t;

typedef struct {
    int flags;
    char *str_port;
    char *str_addr;
    sa_family_t family;
    inet_ports_t ports;
    union {
        struct in_addr in_addr;
        struct in6_addr in6_addr;
    };
    union {
        struct in_addr in_mask;
        struct in6_addr in6_mask;
    };
} inet_addr_t;

typedef struct tcp_counter_s {
    char *name;
    inet_addr_t local;
    inet_addr_t remote;
    uint64_t count[12];
    struct tcp_counter_s *next;
} tcp_counter_t;

static tcp_counter_t *tcp_counter_list_head;
static uint32_t count_total[12];

enum {
    FAM_TCP_ALL_CONNECTIONS,
    FAM_TCP_CONNECTIONS,
    FAM_TCP_MAX
};

static metric_family_t fams[FAM_TCP_MAX] = {
    [FAM_TCP_ALL_CONNECTIONS] = {
        .name = "system_tcp_all_connections",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of TCP connections in the system broken down by state",
    },
    [FAM_TCP_CONNECTIONS] = {
        .name = "system_tcp_connections",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of TCP connections broken down by state",
    }
};

void conn_submit_all(const char *tcp_state[], int tcp_state_min, int tcp_state_max)
{
    for (int i = tcp_state_min; i <= tcp_state_max; i++) {
        metric_family_append(&fams[FAM_TCP_ALL_CONNECTIONS], VALUE_GAUGE(count_total[i]), NULL,
                             &LABEL_PAIR_CONST("state", tcp_state[i]), NULL);
    }

    for (tcp_counter_t *counter = tcp_counter_list_head; counter != NULL; counter = counter->next) {
        for (int i = tcp_state_min; i <= tcp_state_max; i++) {
            label_pair_const_t label_pairs[6];
            size_t label_num = 0;

            label_pairs[label_num++] = LABEL_PAIR_CONST("counter", counter->name);

            /* The labels of a label_set_t must be sorted by name. */
            if (counter->local.str_addr != NULL)
                label_pairs[label_num++] = LABEL_PAIR_CONST("local_addr", counter->local.str_addr);
            if (counter->local.str_port != NULL)
                label_pairs[label_num++] = LABEL_PAIR_CONST("local_port", counter->local.str_port);
            if (counter->remote.str_addr != NULL)
                label_pairs[label_num++] = LABEL_PAIR_CONST("remote_addr", counter->remote.str_addr);
            if (counter->remote.str_port != NULL)
                label_pairs[label_num++] = LABEL_PAIR_CONST("remote_port", counter->remote.str_port);

            label_pairs[label_num++] = LABEL_PAIR_CONST("state", tcp_state[i]);

            label_set_t labels = {
                .num = label_num,
                .ptr = (label_pair_t *)label_pairs
            };

            metric_family_append(&fams[FAM_TCP_CONNECTIONS], VALUE_GAUGE(counter->count[i]),
                                 &labels, NULL);
        }
    }

    plugin_dispatch_metric_family_array(fams, FAM_TCP_MAX, 0);
}

static bool tcpconn_port_cmp(inet_ports_t *ports, uint16_t port)
{
    for (size_t i = 0; i < ports->num; i++) {
        if (ports->ptr[i].end == 0) {
            if (ports->ptr[i].start == port)
                return true;
        } else {
            if ((port >= ports->ptr[i].start) && (port <= ports->ptr[i].end))
                return true;
        }
    }

    return false;
}

static bool tcpconn_cmp(inet_addr_t *iaddr, struct sockaddr *saddr)
{
    struct sockaddr_in mapped_addr;

    /* IPv4 connections of dual-stack sockets are reported as IPv4-mapped IPv6 addresses. */
    if ((saddr->sa_family == AF_INET6) && (iaddr->family == AF_INET)) {
        struct sockaddr_in6 *in6_addr = (struct sockaddr_in6 *)saddr;
        if (IN6_IS_ADDR_V4MAPPED(&in6_addr->sin6_addr)) {
            mapped_addr = (struct sockaddr_in) {
                .sin_family = AF_INET,
                .sin_port   = in6_addr->sin6_port,
            };
            memcpy(&mapped_addr.sin_addr.s_addr, &in6_addr->sin6_addr.s6_addr[12],
                   sizeof(mapped_addr.sin_addr.s_addr));
            saddr = (struct sockaddr *)&mapped_addr;
        }
    }

    if (saddr->sa_family == AF_INET) {
        struct sockaddr_in *in_addr = (struct sockaddr_in *)saddr;
        if (iaddr->flags & TCPCONNS_CFG_ADDR) {
            if (iaddr->family != AF_INET)
                return false;
            if ((iaddr->in_addr.s_addr & iaddr->in_mask.s_addr) !=
                (in_addr->sin_addr.s_addr & iaddr->in_mask.s_addr))
                return false;
        }

        if (iaddr->ports.num > 0) {
            if (!tcpconn_port_cmp(&iaddr->ports, in_addr->sin_port))
                return false;
        }
    } else if (saddr->sa_family == AF_INET6) {
        struct sockaddr_in6 *in6_addr = (struct sockaddr_in6 *)saddr;
        if (iaddr->flags & TCPCONNS_CFG_ADDR) {
            if (iaddr->family != AF_INET6)
                return false;
            for (size_t i = 0; i < 16; i++) {
                if ((iaddr->in6_addr.s6_addr[i] & iaddr->in6_mask.s6_addr[i]) !=
                    (in6_addr->sin6_addr.s6_addr[i] & iaddr->in6_mask.s6_addr[i]))
                    return false;
            }
        }
        if (iaddr->ports.num > 0) {
            if (!tcpconn_port_cmp(&iaddr->ports, in6_addr->sin6_port))
                return false;
        }
    } else {
        return false;
    }

    return true;
}

int conn_handle_ports(struct sockaddr *local, struct sockaddr *remote, uint8_t state,
                      int tcp_state_min, int tcp_state_max)
{
    if ((state > tcp_state_max) || ((tcp_state_min > 0) && (state < tcp_state_min))) {
        PLUGIN_NOTICE("Ignoring connection with unknown state 0x%02" PRIx8 ".", state);
        return -1;
    }

    count_total[state]++;

    for (tcp_counter_t *counter = tcp_counter_list_head; counter != NULL; counter = counter->next) {
        if ((counter->local.flags == 0) && (counter->remote.flags == 0))
            continue;

        if (counter->local.flags != 0) {
            if (!tcpconn_cmp(&counter->local, local))
                continue;
        }

        if (counter->remote.flags != 0) {
            if (!tcpconn_cmp(&counter->remote, remote))
                continue;
        }

        counter->count[state]++;
    }

    return 0;
}

static void tcpconn_free_counter(tcp_counter_t *counter)
{
    if (counter == NULL)
        return;

    free(counter->name);

    free(counter->local.str_port);
    free(counter->local.str_addr);
    free(counter->local.ports.ptr);

    free(counter->remote.str_port);
    free(counter->remote.str_addr);
    free(counter->remote.ports.ptr);

    free(counter);
}

static int inet_port_append(config_item_t *ci, inet_ports_t *ports, int start, int end)
{
    if ((start < 1) || (start > 65535)) {
        PLUGIN_ERROR("Invalid port: %i in %s:%d.", start, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    if ((end != 0) && ((end < 1) || (end > 65535))) {
        PLUGIN_ERROR("Invalid port: %i in %s:%d.", end, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    if ((end != 0) && (start > end)) {
        PLUGIN_ERROR("End port must be larger than start port in %s:%d.",
                     cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    inet_port_t *tmp = realloc(ports->ptr, sizeof(ports->ptr[0]) * (ports->num + 1 ));
    if (tmp == NULL) {
        PLUGIN_ERROR("realloc failed.");
        return -1;
    }

    ports->ptr = tmp;
    ports->ptr[ports->num].start = start;
    ports->ptr[ports->num].end = end;
    ports->num++;

    return 0;
}

static int tcpconn_parse_port(config_item_t *ci, const char *str, int *ret_port)
{
    char *endptr = NULL;
    errno = 0;
    long port = strtol(str, &endptr, 10);
    if ((errno != 0) || (endptr == str) || (*endptr != '\0') || (port < 1) || (port > 65535)) {
        PLUGIN_ERROR("Invalid port '%s' in %s:%d.", str, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    *ret_port = (int)port;
    return 0;
}

static int tcpconn_config_port(config_item_t *ci, inet_addr_t *addr)
{
    if ((ci->values_num != 1) ||
        ((ci->values[0].type != CONFIG_TYPE_STRING) &&
         (ci->values[0].type != CONFIG_TYPE_NUMBER))) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string or numeric argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    inet_ports_t *ports = &addr->ports;

    free(addr->str_port);
    addr->str_port = NULL;
    free(ports->ptr);
    ports->ptr = NULL;
    ports->num = 0;

    if (ci->values[0].type == CONFIG_TYPE_NUMBER) {
        double number = ci->values[0].value.number;
        if (!((number >= 1) && (number <= 65535) && (number == (int)number))) {
            PLUGIN_ERROR("Invalid port: %g in %s:%d.", number, cf_get_file(ci), cf_get_lineno(ci));
            return -1;
        }
        int status = inet_port_append(ci, ports, (int)number, 0);
        if (status != 0)
            return -1;
        char buffer[ITOA_MAX];
        itoa((int)number, buffer);
        addr->str_port = strdup(buffer);
        if (addr->str_port == NULL) {
            PLUGIN_ERROR("strdup failed.");
            return -1;
        }
    } else if (ci->values[0].type == CONFIG_TYPE_STRING) {
        addr->str_port = strdup(ci->values[0].value.string);
        if (addr->str_port == NULL) {
            PLUGIN_ERROR("strdup failed.");
            return -1;
        }

        char *str_ports = strdup(ci->values[0].value.string);
        if (str_ports == NULL) {
            PLUGIN_ERROR("strdup failed.");
            return -1;
        }

        char *start = NULL;
        char *ptr = str_ports;
        char *saveptr = NULL;
        while ((start = strtok_r(ptr, ",", &saveptr)) != NULL) {
            ptr = NULL;

            while (*start == ' ')
                start++;

            char *end = strchr(start, '-');
            if (end == NULL) {
                int nstart = 0;
                if (tcpconn_parse_port(ci, start, &nstart) != 0) {
                    free(str_ports);
                    return -1;
                }
                int status = inet_port_append(ci, ports, nstart, 0);
                if (status != 0) {
                    free(str_ports);
                    return -1;
                }
            } else {
                *end = '\0';
                end++;
                int nstart = 0;
                if (tcpconn_parse_port(ci, start, &nstart) != 0) {
                    free(str_ports);
                    return -1;
                }
                int nend = 0;
                if (tcpconn_parse_port(ci, end, &nend) != 0) {
                    free(str_ports);
                    return -1;
                }
                int status = inet_port_append(ci, ports, nstart, nend);
                if (status != 0) {
                    free(str_ports);
                    return -1;
                }
            }
        }

        free(str_ports);
    }

    if (ports->num == 0) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires at least one valid port.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    addr->flags |= TCPCONNS_CFG_PORT;

    return 0;
}

static int tcpconn_config_addr(config_item_t *ci, inet_addr_t *addr)
{
    char ip_str[256];
    int status = cf_util_get_string_buffer(ci, ip_str, sizeof(ip_str));
    if (status != 0)
        return status;

    if (addr->str_addr != NULL)
        free(addr->str_addr);
    addr->str_addr = strdup(ip_str);
    if (addr->str_addr == NULL) {
        PLUGIN_ERROR("strdup failed.");
        return -1;
    }

    addr->family = AF_INET;
    if (strchr(ip_str, ':') != NULL)
        addr->family = AF_INET6;

    int prefix = -1;
    char *prefix_str = strchr(ip_str, '/');
    if (prefix_str != NULL) {
        *prefix_str = '\0';
        prefix_str++;
        if ((*prefix_str == '\0') || (strlen(prefix_str) > 3)) {
            PLUGIN_ERROR("Invalid address prefix: '%s' in %s:%d.", prefix_str,
                         cf_get_file(ci), cf_get_lineno(ci));
            return -1;
        }

        char *c = prefix_str;
        while (*c != '\0') {
            if (!isdigit((unsigned char)*c)) {
                PLUGIN_ERROR("Invalid address prefix: '%s' in %s:%d.", prefix_str,
                             cf_get_file(ci), cf_get_lineno(ci));
                return -1;
            }
            c++;
        }
        prefix = atoi(prefix_str);
    }

    if (addr->family == AF_INET) {
        if (prefix > 32) {
            PLUGIN_ERROR("Invalid address prefix: '%s' in %s:%d.", prefix_str,
                         cf_get_file(ci), cf_get_lineno(ci));
            return -1;
        }

        if (prefix < 0)
            prefix = 32;

        addr->in_mask.s_addr = 0;
        if (prefix > 0)
            addr->in_mask.s_addr = htonl(UINT32_MAX << (32 - prefix));
    } else if (addr->family == AF_INET6) {
        if (prefix > 128) {
            PLUGIN_ERROR("Invalid address prefix: '%s' in %s:%d.", prefix_str,
                         cf_get_file(ci), cf_get_lineno(ci));
            return -1;
        }

        if (prefix < 0)
            prefix = 128;

        memset(&addr->in6_mask, 0, sizeof(addr->in6_mask));

        for (int i = prefix, j = 0; i > 0; i -= 8, j++) {
            if (i > 8)  {
                addr->in6_mask.s6_addr[j] = 0xff;
            } else {
                addr->in6_mask.s6_addr[j] = (unsigned long)(0xffU << (8 - i));
            }
        }
    }

    if (addr->family == AF_INET) {
        status = inet_pton(addr->family, ip_str, &addr->in_addr);
    } else if (addr->family == AF_INET6) {
        status = inet_pton(addr->family, ip_str, &addr->in6_addr);
    }

    if (status != 1) {
        PLUGIN_ERROR("Cannot convert address: '%s'.", ip_str);
        return -1;
    }

    addr->flags |= TCPCONNS_CFG_ADDR;

    return 0;
}

static int tcpconn_config_counter(config_item_t *ci)
{
    tcp_counter_t *counter = calloc(1, sizeof(*counter));
    if (counter == NULL) {
        return -1;
    }

    int status = cf_util_get_string(ci, &counter->name);
    if (status != 0) {
        PLUGIN_ERROR("Missing counter name.");
        free(counter);
        return status;
    }

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcmp(child->key, "local-ip") == 0) {
            status = tcpconn_config_addr(child, &counter->local);
        } else if (strcmp(child->key, "local-port") == 0) {
            status = tcpconn_config_port(child, &counter->local);
        } else if (strcmp(child->key, "remote-ip") == 0) {
            status = tcpconn_config_addr(child, &counter->remote);
        } else if (strcmp(child->key, "remote-port") == 0) {
            status = tcpconn_config_port(child, &counter->remote);
        } else {
            PLUGIN_ERROR("Option '%s' in %s:%d is not allowed.",
                          child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0) {
        tcpconn_free_counter(counter);
        return -1;
    }

    if ((counter->local.flags == 0) && (counter->remote.flags == 0)) {
        PLUGIN_ERROR("Counter '%s' in %s:%d requires at least one filter option.",
                     counter->name, cf_get_file(ci), cf_get_lineno(ci));
        tcpconn_free_counter(counter);
        return -1;
    }

    if ((counter->local.family != 0) && (counter->remote.family !=0)) {
        if (counter->local.family != counter->remote.family) {
            PLUGIN_ERROR("Counter '%s' in %s:%d mixing IPv4 and IPv6.",
                         counter->name, cf_get_file(ci), cf_get_lineno(ci));
            tcpconn_free_counter(counter);
            return -1;
        }
    }

    counter->next = tcp_counter_list_head;
    tcp_counter_list_head = counter;

    return 0;
}

static int conn_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp(child->key, "counter") == 0) {
            status = tcpconn_config_counter(child);
        } else {
            PLUGIN_ERROR("Option '%s' in %s:%d is not allowed.",
                          child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            return -1;
    }

    return 0;
}

__attribute__(( weak ))
int conn_read(void)
{
    return 0;
}

__attribute__(( weak ))
int conn_init(void)
{
    return 0;
}

__attribute__(( weak ))
int conn_shutdown(void)
{
    return 0;
}

static void conn_reset_counts(void)
{
    memset(&count_total, 0, sizeof(count_total));

    for (tcp_counter_t *counter = tcp_counter_list_head; counter != NULL; counter = counter->next) {
        memset(counter->count, 0, sizeof(counter->count));
    }
}

static int conn_generic_read(void)
{
    conn_reset_counts();

    return conn_read();
}

static int conn_generic_shutdown(void)
{
    tcp_counter_t *counter = tcp_counter_list_head;
    while (counter != NULL) {
        tcp_counter_t *next = counter->next;
        tcpconn_free_counter(counter);
        counter = next;
    }
    tcp_counter_list_head = NULL;

    return conn_shutdown();
}

void module_register(void)
{
    plugin_register_config("tcpconns", conn_config);
    plugin_register_init("tcpconns", conn_init);
    plugin_register_read("tcpconns", conn_generic_read);
    plugin_register_shutdown("tcpconns", conn_generic_shutdown);
}
