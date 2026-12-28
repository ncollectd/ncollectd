// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: Copyright (C) 2011 Cyril Feraudet
// SPDX-FileCopyrightText: Copyright (C) 2012 Florian "octo" Forster
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Cyril Feraudet <cyril at feraudet.com>
// SPDX-FileContributor: Florian "octo" Forster <octo at collectd.org>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/time.h"
#include "libutils/avltree.h"

#ifdef HAVE_SYS_IOCTL_H
#include <sys/ioctl.h>
#endif
#ifdef HAVE_NET_IF_H
#include <net/if.h>
#endif
#ifdef HAVE_LINUX_SOCKIOS_H
#include <linux/sockios.h>
#endif
#ifdef HAVE_LINUX_ETHTOOL_H
#include <linux/ethtool.h>
#endif

#if !defined(KERNEL_LINUX) || !defined(HAVE_LINUX_ETHTOOL_H)
#error "No applicable input method."
#endif

typedef struct {
    char *key;
    char *name;
    metric_type_t type;
    char *help;
    char *unit;
    label_set_t labels;
} interface_map_t;

typedef struct {
    char *device;
    bool mapped_only;
    c_avl_tree_t *map;
    plugin_filter_t *filter;
} interface_t;

static interface_t *interfaces;
static size_t interfaces_num;

static void interface_map_free(interface_map_t *map)
{
    if (map == NULL)
        return;

    free(map->key);
    free(map->name);
    free(map->help);
    free(map->unit);
    label_set_reset(&map->labels);

    free(map);
}

static void interface_reset(interface_t *iface)
{
    if (iface == NULL)
        return;

    free(iface->device);
    iface->device = NULL;

    if (iface->map != NULL) {
        while (true) {
            char *key;
            interface_map_t *map;
            int status = c_avl_pick(iface->map, (void *)&key, (void *)&map);
            if (status != 0)
                break;
            interface_map_free(map);
        }
        c_avl_destroy(iface->map);
        iface->map = NULL;
    }

    plugin_filter_free(iface->filter);
    iface->filter = NULL;
}

static void ethstat_submit_value(interface_t *interface, const char *name, uint64_t value,
                                                         cdtime_t ts)
{
    char fam_name[ETH_GSTRING_LEN + 32];
    int len = ssnprintf(fam_name, sizeof(fam_name), "system_ethstat_%s", name);
    if ((len < 0) || ((size_t)len >= sizeof(fam_name)))
        len = sizeof(fam_name) - 1;

    /* Driver names can contain characters not valid in a metric name
     * (e.g. "[0]: rx_ucast_packets", "rx-0.packets", "port.rx_bytes"):
     * replace them with '_' and collapse consecutive '_'. */
    size_t prefix_len = strlen("system_ethstat_");
    size_t n = prefix_len;
    for (size_t i = prefix_len; i < (size_t)len; i++) {
        char c = fam_name[i];
        if (!isalnum((int)(unsigned char)c))
            c = '_';
        if ((c == '_') && (fam_name[n-1] == '_'))
            continue;
        fam_name[n++] = c;
    }
    while ((n > prefix_len) && (fam_name[n-1] == '_'))
        n--;
    fam_name[n] = '\0';

    if (n == prefix_len)
        return;

    metric_family_t fam = {
        .name = fam_name,
        .type = METRIC_TYPE_COUNTER,
    };

    metric_family_append(&fam, VALUE_COUNTER(value), NULL,
                         &LABEL_PAIR_CONST("device", interface->device), NULL);

    plugin_dispatch_metric_family_filtered(&fam, interface->filter, ts);
}

static int ethstat_read_interface(interface_t *interface)
{
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, /* protocol = */ 0);
    if (fd < 0) {
        PLUGIN_ERROR("Failed to open control socket: %s", STRERRNO);
        return -1;
    }

    struct ethtool_drvinfo drvinfo = {.cmd = ETHTOOL_GDRVINFO};
    struct ifreq req = {.ifr_data = (void *)&drvinfo};

    sstrncpy(req.ifr_name, interface->device, sizeof(req.ifr_name));

    int status = ioctl(fd, SIOCETHTOOL, &req);
    if (status < 0) {
        close(fd);
        PLUGIN_ERROR("Failed to get driver information from %s: %s", interface->device, STRERRNO);
        return -1;
    }

    size_t n_stats = (size_t)drvinfo.n_stats;
    if (n_stats < 1) {
        close(fd);
        PLUGIN_ERROR("No stats available for %s", interface->device);
        return -1;
    }

    /* The kernel recomputes the number of stats on each ioctl and copies that
     * many elements, ignoring the size given by us. Oversize the buffers in
     * case the number grows between the calls (e.g. queues reconfigured). */
    size_t n_alloc = (n_stats * 2) + 64;
    size_t strings_size = sizeof(struct ethtool_gstrings) + (n_alloc * ETH_GSTRING_LEN);
    size_t stats_size = sizeof(struct ethtool_stats) + (n_alloc * sizeof(uint64_t));

    struct ethtool_gstrings *strings = calloc(1, strings_size);
    struct ethtool_stats *stats = calloc(1, stats_size);
    if ((strings == NULL) || (stats == NULL)) {
        close(fd);
        free(strings);
        free(stats);
        PLUGIN_ERROR("malloc failed.");
        return -1;
    }

    strings->cmd = ETHTOOL_GSTRINGS;
    strings->string_set = ETH_SS_STATS;
    strings->len = n_stats;
    req.ifr_data = (void *)strings;
    status = ioctl(fd, SIOCETHTOOL, &req);
    if (status < 0) {
        close(fd);
        free(strings);
        free(stats);
        PLUGIN_ERROR("Cannot get strings from %s: %s", interface->device, STRERRNO);
        return -1;
    }

    stats->cmd = ETHTOOL_GSTATS;
    stats->n_stats = n_stats;
    req.ifr_data = (void *)stats;
    status = ioctl(fd, SIOCETHTOOL, &req);
    if (status < 0) {
        close(fd);
        free(strings);
        free(stats);
        PLUGIN_ERROR("Reading statistics from %s failed: %s", interface->device, STRERRNO);
        return -1;
    }

    /* Use the counts returned by the kernel. */
    n_stats = n_alloc;
    if ((size_t)strings->len < n_stats)
        n_stats = (size_t)strings->len;
    if ((size_t)stats->n_stats < n_stats)
        n_stats = (size_t)stats->n_stats;

    cdtime_t ts = cdtime();

    for (size_t i = 0; i < n_stats; i++) {
        char *stat_name = (char *)&strings->data[i * ETH_GSTRING_LEN];

        stat_name[ETH_GSTRING_LEN-1] = '\0';
        while (isspace((unsigned char)*stat_name))
            stat_name++;

        if (*stat_name == '\0')
            continue;

        PLUGIN_DEBUG("device = '%s': %s = %" PRIu64, interface->device, stat_name,
                                                (uint64_t)stats->data[i]);

        interface_map_t *map = NULL;
        status = c_avl_get(interface->map, stat_name, (void *)&map);
        if (status == 0) {
            if (map != NULL) {
                metric_family_t fam = {
                    .name = map->name,
                    .type = map->type,
                    .help = map->help,
                    .unit = map->unit
                };

                value_t value = {0};
                if (fam.type == METRIC_TYPE_GAUGE) {
                    value = VALUE_GAUGE(stats->data[i]);
                } else if (fam.type == METRIC_TYPE_COUNTER) {
                    value = VALUE_COUNTER(stats->data[i]);
                }

                metric_family_append(&fam, value, &map->labels,
                                     &LABEL_PAIR_CONST("device", interface->device), NULL);

                plugin_dispatch_metric_family_filtered(&fam, interface->filter, ts);
            }
        } else {
            if (!interface->mapped_only)
                ethstat_submit_value(interface, stat_name, (uint64_t)stats->data[i], ts);
        }

    }

    close(fd);
    free(strings);
    free(stats);

    return 0;
}

static int ethstat_read(void)
{
    for (size_t i = 0; i < interfaces_num; i++)
        ethstat_read_interface(&interfaces[i]);

    return 0;
}

static int ethstat_config_interface_map(const config_item_t *ci, interface_t *iface)
{
    interface_map_t *map = calloc(1, sizeof(*map));
    if (map == NULL)
        return -1;

    int status = cf_util_get_string(ci, &map->key);
    if (status != 0) {
        interface_map_free(map);
        return status;
    }

    map->type = METRIC_TYPE_COUNTER;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("metric", child->key) == 0) {
            status = cf_util_get_string(child, &map->name);
        } else if (strcasecmp("type", child->key) == 0) {
            int allow = CONFIG_METRIC_GAUGE | CONFIG_METRIC_COUNTER;
            status = cf_util_get_metric_type(child, allow, &map->type);
        } else if (strcasecmp("help", child->key) == 0) {
            status = cf_util_get_string(child, &map->help);
        } else if (strcasecmp("unit", child->key) == 0) {
            status = cf_util_get_string(child, &map->unit);
        } else if (strcasecmp("label", child->key) == 0) {
            status = cf_util_get_label(child, &map->labels);
        } else {
            PLUGIN_ERROR("The configuration option '%s' in %s:%d is not allowed here.",
                         child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0) {
        interface_map_free(map);
        return -1;
    }

    if (map->name == NULL) {
        PLUGIN_ERROR("Missing metric name.");
        interface_map_free(map);
        return -1;
    }

    status = c_avl_insert(iface->map, map->key, map);
    if (unlikely(status != 0)) {
        PLUGIN_ERROR("avl_insert failed.");
        interface_map_free(map);
        return -1;
    }

    return 0;
}

static int ethstat_config_interface(const config_item_t *ci)
{
    interface_t *tmp = realloc(interfaces, sizeof(*interfaces) * (interfaces_num + 1));
    if (tmp == NULL)
        return -1;
    interfaces = tmp;
    interface_t *interface = &interfaces[interfaces_num];
    interface->device = NULL;
    interface->filter = NULL;
    interface->mapped_only = false;
    interface->map = c_avl_create((int (*)(const void *, const void *))strcmp);
    if (interface->map == NULL)
        return -1;

    int status = cf_util_get_string(ci, &interface->device);
    if (status != 0) {
        interface_reset(interface);
        return status;
    }

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("map", child->key) == 0) {
            status = ethstat_config_interface_map(child, interface);
        } else if (strcasecmp("mapped-only", child->key) == 0) {
            status = cf_util_get_boolean(child, &interface->mapped_only);
        } else if (strcasecmp("filter", child->key) == 0) {
            status = plugin_filter_configure(child, &interface->filter);
        } else {
            PLUGIN_ERROR("The configuration option '%s' in %s:%d is not allowed here.",
                         child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0) {
        interface_reset(interface);
        return -1;
    }

    interfaces_num++;

    PLUGIN_DEBUG("Registered interface %s", interface->device);

    return 0;
}

static int ethstat_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("interface", child->key) == 0) {
            status = ethstat_config_interface(child);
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

static int ethstat_shutdown(void)
{
    if (interfaces == NULL)
        return 0;

    for (size_t i = 0; i < interfaces_num; i++) {
        interface_reset(&interfaces[i]);
    }

    free(interfaces);
    interfaces = NULL;
    interfaces_num = 0;
    return 0;
}

void module_register(void)
{
    plugin_register_config("ethstat", ethstat_config);
    plugin_register_read("ethstat", ethstat_read);
    plugin_register_shutdown("ethstat", ethstat_shutdown);
}
