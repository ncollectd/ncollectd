// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (C) 2005-2011  Florian octo Forster
// SPDX-FileContributor: Florian octo Forster <octo at collectd.org>
// SPDX-FileContributor: Sebastian tokkee Harl <sh at tokkee.org>

#include "ncollectd.h"
#include "globals.h"
#include "configfile.h"
#include "filter.h"
#include "plugin_internal.h"
#include "notify_rules.h"
#include "libutils/common.h"
#include "libutils/config.h"
#include "libmetric/label_set.h"
#include "libmdb/mdb_config.h"

#include <regex.h>

#ifdef HAVE_WORDEXP_H
#include <wordexp.h>
#endif /* HAVE_WORDEXP_H */

#ifdef HAVE_FNMATCH_H
#include <fnmatch.h>
#endif /* HAVE_FNMATCH_H */

#ifdef HAVE_LIBGEN_H
#include <libgen.h>
#endif /* HAVE_LIBGEN_H */

#define ESCAPE_NULL(str) ((str) == NULL ? "(null)" : (str))

typedef struct cf_callback_s {
    char *type;
    int (*callback)(config_item_t *);
    plugin_ctx_t ctx;
    struct cf_callback_s *next;
} cf_callback_t;

typedef struct {
    const char *key;
    int (*func)(const config_item_t *);
} cf_map_t;

typedef struct cf_global_option_s {
    const char *key;
    char *value;
    bool from_cli; /* value set from CLI */
    const char *def;
    int type;
} cf_global_option_t;

typedef struct {
    char *name;
    regex_t *regex;
    int num;
} cf_cpumap_t;

static int cf_cpumap_num;
static cf_cpumap_t *cf_cpumap;

static cf_control_socket_t cf_control_socket;
static mdb_config_t cf_database;
static cf_queue_t cf_queue_metric;
static cf_queue_t cf_queue_notification;

typedef enum {
    QUEUE_METRICS,
    QUEUE_NOTIFICATIONS
} queue_type_t;

#define QUEUE_METRICS_MEMORY_LIMIT_HIGH       100000
#define QUEUE_METRICS_MEMORY_LIMIT_LOW         75000
#define QUEUE_NOTIFICATIONS_MEMORY_LIMIT_HIGH   1000
#define QUEUE_NOTIFICATIONS_MEMORY_LIMIT_LOW     500

#define QUEUE_METRICS_JOURNAL_PATH        PKGLOCALSTATEDIR "/metrics"
#define QUEUE_NOTIFICATIONS_JOURNAL_PATH  PKGLOCALSTATEDIR "/notifications"
#define QUEUE_JOURNAL_MAX_SIZE            (100ULL*1024*1024)
#define QUEUE_JOURNAL_MAX_AGE             TIME_T_TO_CDTIME_T(60*60*24)
#define QUEUE_JOURNAL_SEGMENT_SIZE        (10ULL*1024*1024)

/* delay, offset and jitter of the global interval. */
static plugin_interval_t cf_default_interval;

static char **plugin_ctx_names;
static size_t plugin_ctx_names_num;

/* Prototypes of callback functions */
static int dispatch_plugindir(const config_item_t *ci);
static int dispatch_interval(const config_item_t *ci);
static int dispatch_label(const config_item_t *ci);
static int dispatch_block_loadplugin(const config_item_t *ci);
static int dispatch_block_plugin(const config_item_t *ci);
static int dispatch_block_cpumap(const config_item_t *ci);
static int dispatch_block_control_socket(const config_item_t *ci);
static int dispatch_block_database(const config_item_t *ci);
static int dispatch_block_metric_queue(const config_item_t *ci);
static int dispatch_block_notifications_queue(const config_item_t *ci);

/* Private variables */
static cf_callback_t *callback_head;

static cf_map_t cf_value_map[] = {
    { "plugin-dir",          dispatch_plugindir                 },
    { "load-plugin",         NULL                               },
    { "plugin",              NULL                               },
    { "interval",            dispatch_interval                  },
    { "label",               dispatch_label                     },
    { "metric-queue",        dispatch_block_metric_queue        },
    { "notification-queue",  dispatch_block_notifications_queue }
};
static int cf_value_map_num = STATIC_ARRAY_SIZE(cf_value_map);

static cf_map_t cf_block_map[] = {
    { "load-plugin",         NULL                               },
    { "plugin",              NULL                               },
    /* Only to report the error, the options are in the same line. */
    { "interval",            dispatch_interval                  },
    { "filter",              filter_global_configure            },
    { "control-socket",      dispatch_block_control_socket      },
    { "database",            dispatch_block_database            },
    { "cpu-map",             dispatch_block_cpumap              },
    { "metric-queue",        dispatch_block_metric_queue        },
    { "notification-queue",  dispatch_block_notifications_queue },
    { "notification-rules",  notify_rules_config                }
};
static int cf_block_map_num = STATIC_ARRAY_SIZE(cf_block_map);

static cf_global_option_t cf_global_options[] = {
    { "base-dir",                   NULL, 0, PKGLOCALSTATEDIR, CONFIG_TYPE_STRING },
    { "pid-file",                   NULL, 0, PIDFILE         , CONFIG_TYPE_STRING },
    { "hostname",                   NULL, 0, NULL            , CONFIG_TYPE_STRING },
    { "fqdn-lookup",                NULL, 0, "true"          , CONFIG_TYPE_BOOLEAN },
    { "interval",                   NULL, 0, NULL            , CONFIG_TYPE_NUMBER | CONFIG_TYPE_DURATION },
    { "read-threads",               NULL, 0, "5"             , CONFIG_TYPE_NUMBER },
    { "notification-rules-threads", NULL, 0, "1"             , CONFIG_TYPE_NUMBER },
    { "auto-load-plugin",           NULL, 0, "false"         , CONFIG_TYPE_BOOLEAN },
    { "collect-internal-stats",     NULL, 0, "false"         , CONFIG_TYPE_BOOLEAN },
    { "pre-cache-filter",           NULL, 0, "pre-cache"     , CONFIG_TYPE_STRING },
    { "post-cache-filter",          NULL, 0, "post-cache"    , CONFIG_TYPE_STRING },
    { "max-read-interval",          NULL, 0, "86400"         , CONFIG_TYPE_NUMBER | CONFIG_TYPE_DURATION },
    { "proc-path",                  NULL, 0, "/proc"         , CONFIG_TYPE_STRING },
    { "sys-path",                   NULL, 0, "/sys"          , CONFIG_TYPE_STRING }
};
static int cf_global_options_num = STATIC_ARRAY_SIZE(cf_global_options);


static char *plugin_name_alloc(const char *name)
{
    char *plugin_name = strdup(name);
    if (plugin_name == NULL) {
        ERROR("strdup failed.");
        return NULL;
    }

    char **tmp = realloc(plugin_ctx_names, sizeof(*tmp) * (plugin_ctx_names_num + 1));
    if (tmp == NULL) {
        free(plugin_name);
        ERROR("realloc failed.");
        return NULL;
    }

    plugin_ctx_names = tmp;
    plugin_ctx_names[plugin_ctx_names_num] = plugin_name;
    plugin_ctx_names_num++;

    return plugin_name;
}

static int dispatch_global_option(const config_item_t *ci, int type)
{
    if (ci->values_num != 1) {
        ERROR("configfile: Global option '%s' in %s:%d needs exactly one argument.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    if (ci->values[0].type & type) {
        switch(ci->values[0].type) {
        case CONFIG_TYPE_STRING:
            return global_option_set(ci->key, ci->values[0].value.string, 0);
        case CONFIG_TYPE_NUMBER:
        case CONFIG_TYPE_DURATION: {
            char tmp[128];
            ssnprintf(tmp, sizeof(tmp), "%lf", ci->values[0].value.number);
            return global_option_set(ci->key, tmp, 0);
        }
        case CONFIG_TYPE_BOOLEAN:
            return global_option_set(ci->key, ci->values[0].value.boolean ? "true" : "false", 0);
        default:
            break;
        }
    }

    ERROR("configfile: Global option '%s' argument has an invalid type in %s:%d.",
          ci->key, cf_get_file(ci), cf_get_lineno(ci));

    return -1;
}

static int dispatch_interval(const config_item_t *ci)
{
    plugin_interval_t pi = {0};

    int status = cf_util_get_interval(ci, &pi);
    if (status != 0)
        return status;

    if (pi.interval != 0) {
        char tmp[128];
        ssnprintf(tmp, sizeof(tmp), "%.9f", CDTIME_T_TO_DOUBLE(pi.interval));
        status = global_option_set("interval", tmp, 0);
        if (status != 0)
            return status;
    }

    plugin_interval_merge(&cf_default_interval, &pi);

    return 0;
}

static int dispatch_plugindir(const config_item_t *ci)
{
    assert(strcasecmp(ci->key, "plugin-dir") == 0);

    if (ci->values_num != 1 || ci->values[0].type != CONFIG_TYPE_STRING) {
        ERROR("configfile: The 'plugin-dir' option in %s:%d needs exactly one string argument.",
              cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    plugin_set_dir(ci->values[0].value.string);
    return 0;
}

static int dispatch_block_loadplugin(const config_item_t *ci)
{
    bool global = false;

    assert(strcasecmp(ci->key, "load-plugin") == 0);

    if (ci->values_num != 1 || ci->values[0].type != CONFIG_TYPE_STRING) {
        ERROR("configfile: The 'load-plugin' block in %s:%d needs exactly one string argument.",
              cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    const char *name = ci->values[0].value.string;

    char *plugin_name = plugin_name_alloc(name);
    if (plugin_name == NULL)
        return -1;

    /* default to the global interval set before loading this plugin */
    plugin_ctx_t ctx = {
        .interval = cf_get_default_plugin_interval(),
        .name = plugin_name,
    };

    int status = 0;
    for (int i = 0; i < ci->children_num; ++i) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("globals", child->key) == 0) {
            status = cf_util_get_boolean(child, &global);
        } else if (strcasecmp("interval", child->key) == 0) {
            status = cf_util_get_interval(child, &ctx.interval);
        } else {
            ERROR("Unknown load-plugin option '%s' for plugin '%s' in %s:%d",
                  child->key, name, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0) {
        free(ctx.name);
        return -1;
    }

    plugin_ctx_t old_ctx = plugin_set_ctx(ctx);
    int ret_val = plugin_load(name, global);
    /* reset to the "global" context */
    plugin_set_ctx(old_ctx);

    return ret_val;
}

static int dispatch_value(config_item_t *ci)
{
    for (int i = 0; i < cf_value_map_num; i++) {
        if (strcasecmp(cf_value_map[i].key, ci->key) == 0) {
            if (cf_value_map[i].func == NULL) {
                return 0;
            } else {
                return cf_value_map[i].func(ci);
            }
        }
    }

    for (int i = 0; i < cf_global_options_num; i++) {
        if (strcasecmp(cf_global_options[i].key, ci->key) == 0) {
            return dispatch_global_option(ci, cf_global_options[i].type);
        }
    }

    ERROR("Unknown global option '%s' in %s:%d",
           ci->key, cf_get_file(ci), cf_get_lineno(ci));

    return -1;
}

static int dispatch_block_plugin(const config_item_t *ci)
{
    assert(strcasecmp(ci->key, "plugin") == 0);

    if (ci->values_num < 1) {
        ERROR("configfile: The 'plugin' block in %s:%d requires arguments.",
               cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }
    if (ci->values[0].type != CONFIG_TYPE_STRING) {
        ERROR("configfile: First argument of 'plugin' block in %s:%d should be a string.",
              cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    char const *plugin_name = ci->values[0].value.string;
    bool plugin_loaded = plugin_is_loaded(plugin_name);

    if (!plugin_loaded && IS_TRUE(global_option_get("auto-load-plugin"))) {
        plugin_ctx_t ctx = {0};

        char *plugin_name_dup = plugin_name_alloc(plugin_name);
        if (plugin_name_dup == NULL)
            return -1;

        /* default to the global interval set before loading this plugin */
        ctx.interval = cf_get_default_plugin_interval();
        ctx.name = plugin_name_dup;

        plugin_ctx_t old_ctx = plugin_set_ctx(ctx);
        int status = plugin_load(plugin_name, /* flags = */ false);
        /* reset to the "global" context */
        plugin_set_ctx(old_ctx);

        if (status != 0) {
            ERROR("Automatically loading plugin '%s' failed with status %i.", plugin_name, status);
            return status;
        }
        plugin_loaded = true;
    }

    if (!plugin_loaded) {
        WARNING("There is configuration for the '%s' plugin, but the plugin isn't "
                "loaded. Please check your configuration.", plugin_name);
        return -1;
    }

    for (cf_callback_t *cb = callback_head; cb != NULL; cb = cb->next) {
        if (strcasecmp(plugin_name, cb->type) == 0) {
            plugin_ctx_t old_ctx = plugin_set_ctx(cb->ctx);
            int ret_val = cb->callback(discard_const(ci));
            plugin_set_ctx(old_ctx);
            return ret_val;
        }
    }

    if (ci->children_num > 0) {
        WARNING("Found a configuration for the '%s' plugin, but "
                "the plugin didn't register a configuration callback.", plugin_name);
        return -1;
    }

    return 0;
}

static int dispatch_block(const config_item_t *ci)
{
    for (int i = 0; i < cf_block_map_num; i++) {
        if (strcasecmp(cf_block_map[i].key, ci->key) == 0) {
            if (cf_block_map[i].func == NULL) {
                return 0;
            } else {
                return cf_block_map[i].func(ci);
            }
        }
    }

    return 0;
}

static int dispatch_label(const config_item_t *ci)
{
    assert(strcasecmp(ci->key, "label") == 0);

    if (ci->values_num != 2) {
        ERROR("configfile: The 'label' in %s:%d option requires two arguments.",
              cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }
    if ((ci->values[0].type != CONFIG_TYPE_STRING) ||
        (ci->values[1].type != CONFIG_TYPE_STRING)) {
        ERROR("configfile: The arguments of 'label' option in %s:%d should be strings.",
              cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    return label_set_add(&labels_g, true, ci->values[0].value.string, ci->values[1].value.string);
}

static int dispatch_cpumap_bind(const config_item_t *ci)
{
    if (ci->values_num != 2) {
        ERROR("configfile: The 'bind' option in %s:%d requires two arguments.",
              cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }
    if ((ci->values[0].type != CONFIG_TYPE_STRING) && (ci->values[0].type != CONFIG_TYPE_REGEX)) {
        ERROR("configfile: The first argument of 'bind' option in %s:%d must be a string or regex.",
              cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    if (ci->values[1].type != CONFIG_TYPE_NUMBER) {
        ERROR("configfile: The seconds argument of 'bind' option in %s:%d must be a number.",
              cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    cf_cpumap_t *tmp = realloc(cf_cpumap, sizeof(*tmp) * (cf_cpumap_num+1));
    if (tmp == NULL) {
        ERROR("configfile: realloc failed.");
        return -1;
    }

    cf_cpumap = tmp;
    cf_cpumap[cf_cpumap_num].name = NULL;
    cf_cpumap[cf_cpumap_num].regex = NULL;
    if (ci->values[0].type == CONFIG_TYPE_STRING) {
        cf_cpumap[cf_cpumap_num].name = strdup(ci->values[0].value.string);
        if (cf_cpumap[cf_cpumap_num].name == NULL) {
            ERROR("configfile: strdup failed.");
            return -1;
        }
    } else {
        cf_cpumap[cf_cpumap_num].regex = calloc(1, sizeof(*cf_cpumap[cf_cpumap_num].regex));
        if (cf_cpumap[cf_cpumap_num].regex == NULL) {
            ERROR("configfile: calloc failed.");
            return -1;
        }

        int status = regcomp(cf_cpumap[cf_cpumap_num].regex, ci->values[0].value.string,
                             REG_EXTENDED);
        if (status != 0) {
            char errbuf[256];
            regerror(status, cf_cpumap[cf_cpumap_num].regex, errbuf, sizeof(errbuf));
            ERROR("regcomp '%s' failed in %s:%d: %s.", ci->values[0].value.string,
                  cf_get_file(ci), cf_get_lineno(ci), errbuf);
            free(cf_cpumap[cf_cpumap_num].regex);
            return -1;
        }
    }

    cf_cpumap[cf_cpumap_num].num = ci->values[1].value.number;
    cf_cpumap_num++;
    return 0;
}

static int dispatch_block_cpumap(const config_item_t *ci)
{
    assert(strcasecmp(ci->key, "cpu-map") == 0);

    int status = 0;
    for (int i = 0; i < ci->children_num; ++i) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("bind", child->key) == 0) {
            status = dispatch_cpumap_bind(child);
        } else {
            ERROR("Unknown cpu-map option '%s' in %s:%d",
                  child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0)
        return -1;

    return 0;
}

static int dispatch_block_control_socket(const config_item_t *ci)
{
    assert(strcasecmp(ci->key, "control-socket") == 0);

    free(cf_control_socket.path);
    cf_control_socket.path = strdup(UNIXSOCKETPATH);
    if (cf_control_socket.path == NULL) {
        ERROR("configfile: strdup failed.");
        return -1;
    }

    free(cf_control_socket.group);
    cf_control_socket.group = strdup(NCOLLECTD_GRP_NAME);
    if (cf_control_socket.group == NULL) {
        ERROR("configfile: strdup failed.");
        return -1;
    }

    cf_control_socket.perms = S_IRWXU | S_IRWXG;
    cf_control_socket.delete = false;
    cf_control_socket.threads = 1;

    int status = 0;
    for (int i = 0; i < ci->children_num; ++i) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("path", child->key) == 0) {
            status = cf_util_get_string(child, &cf_control_socket.path);
        } else if (strcasecmp("group", child->key) == 0) {
            status = cf_util_get_string(child, &cf_control_socket.group);
        } else if (strcasecmp("delete", child->key) == 0) {
            status = cf_util_get_boolean(child, &cf_control_socket.delete);
        } else if (strcasecmp("threads", child->key) == 0) {
            status = cf_util_get_unsigned_int(child, &cf_control_socket.threads);
            if ((status == 0) && ((cf_control_socket.threads < 1) ||
                                  (cf_control_socket.threads > CONTROL_SOCKET_THREADS_MAX))) {
                ERROR("Invalid control-socket 'threads' value in %s:%d: "
                      "it must be between 1 and %d.",
                      cf_get_file(child), cf_get_lineno(child), CONTROL_SOCKET_THREADS_MAX);
                status = -1;
            }
        } else if (strcasecmp("perms", child->key) == 0) {
            char tmp[64];
            status = cf_util_get_string_buffer(child, tmp, sizeof(tmp));
            if (status == 0) {
                char *endptr = NULL;
                errno = 0;
                long perms = strtol(tmp, &endptr, 8);
                if ((errno != 0) || (endptr == tmp) || (*endptr != '\0') ||
                    (perms < 0) || (perms > 07777)) {
                    ERROR("Invalid control-socket 'perms' value '%s' in %s:%d",
                          tmp, cf_get_file(child), cf_get_lineno(child));
                    status = -1;
                } else {
                    cf_control_socket.perms = (int)perms;
                }
            }
        } else {
            ERROR("Unknown control-socket option '%s' in %s:%d",
                  child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0)
        return -1;

    return 0;
}

static int dispatch_block_queue_memory(const config_item_t *ci, queue_type_t type, cf_queue_t *queue)
{
    queue->type = CF_QUEUE_MEMORY;

    if (type == QUEUE_METRICS) {
        queue->memory.limit_high = QUEUE_METRICS_MEMORY_LIMIT_HIGH;
        queue->memory.limit_low = QUEUE_METRICS_MEMORY_LIMIT_LOW;
    } else {
        queue->memory.limit_high = QUEUE_NOTIFICATIONS_MEMORY_LIMIT_HIGH;
        queue->memory.limit_low = QUEUE_NOTIFICATIONS_MEMORY_LIMIT_LOW;
    }

    bool limit_low_set = false;
    int status = 0;
    for (int i = 0; i < ci->children_num; ++i) {
        const config_item_t *child = ci->children + i;

        if (strcasecmp("limit-high", child->key) == 0) {
            int value = 0;
            status = cf_util_get_int(child, &value);
            queue->memory.limit_high = value;
        } else if (strcasecmp("limit-low", child->key) == 0) {
            int value = 0;
            status = cf_util_get_int(child, &value);
            queue->memory.limit_low = value;
            limit_low_set = true;
        } else {
            ERROR("Unknown option '%s' in '%s memory' block in %s:%d",
                  child->key, ci->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            break;

    }

    if (status != 0)
        return -1;

    if (queue->memory.limit_high < 0) {
        ERROR("'limit-high' in '%s memory' block in %s:%d must be positive or zero.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    if (queue->memory.limit_low < 0) {
        ERROR("'limit-low' in '%s memory' block in %s:%d must be positive or zero.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    if (!limit_low_set)
        queue->memory.limit_low = queue->memory.limit_high / 2;

    if (queue->memory.limit_low > queue->memory.limit_high) {
        ERROR("'limit-low' must not be larger than 'limit-high' in '%s memory' block in %s:%d.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    return 0;
}

static int dispatch_queue_journal_sync(const config_item_t *ci, cf_queue_sync_t *sync)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        ERROR("The '%s' option in %s:%d requires exactly one string argument.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    const char *value = ci->values[0].value.string;
    if (strcasecmp(value, "none") == 0) {
        *sync = CF_QUEUE_SYNC_NONE;
    } else if (strcasecmp(value, "periodic") == 0) {
        *sync = CF_QUEUE_SYNC_PERIODIC;
    } else if (strcasecmp(value, "always") == 0) {
        *sync = CF_QUEUE_SYNC_ALWAYS;
    } else {
        ERROR("Invalid value '%s' for the '%s' option in %s:%d, "
              "expected 'none', 'periodic' or 'always'.",
              value, ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    return 0;
}

static int dispatch_queue_journal_compress(const config_item_t *ci, cf_queue_compress_t *compress)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        ERROR("The '%s' option in %s:%d requires exactly one string argument.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    const char *value = ci->values[0].value.string;
    if (strcasecmp(value, "none") == 0) {
        *compress = CF_QUEUE_COMPRESS_NONE;
    } else if (strcasecmp(value, "lz4") == 0) {
        *compress = CF_QUEUE_COMPRESS_LZ4;
    } else {
        ERROR("Invalid value '%s' for the '%s' option in %s:%d, expected 'none' or 'lz4'.",
              value, ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    return 0;
}

static int dispatch_block_queue_journal(const config_item_t *ci, queue_type_t type, cf_queue_t *queue)
{
    queue->type = CF_QUEUE_JOURNAL;

    free(queue->journal.path);
    queue->journal.path = strdup(type == QUEUE_METRICS ? QUEUE_METRICS_JOURNAL_PATH
                                                       : QUEUE_NOTIFICATIONS_JOURNAL_PATH);
    if (queue->journal.path == NULL) {
        ERROR("configfile: strdup failed.");
        return -1;
    }
    queue->journal.max_size = QUEUE_JOURNAL_MAX_SIZE;
    queue->journal.max_age = QUEUE_JOURNAL_MAX_AGE;
    queue->journal.segment_size = QUEUE_JOURNAL_SEGMENT_SIZE;
    queue->journal.sync = CF_QUEUE_SYNC_PERIODIC;
    queue->journal.compress = CF_QUEUE_COMPRESS_NONE;

    int status = 0;
    for (int i = 0; i < ci->children_num; ++i) {
        const config_item_t *child = ci->children + i;

        if (strcasecmp("path", child->key) == 0) {
            status = cf_util_get_string(child, &queue->journal.path);
        } else if (strcasecmp("max-size", child->key) == 0) {
            status = cf_util_get_size(child, &queue->journal.max_size);
        } else if (strcasecmp("max-age", child->key) == 0) {
            status = cf_util_get_cdtime(child, &queue->journal.max_age);
        } else if (strcasecmp("segment-size", child->key) == 0) {
            status = cf_util_get_size(child, &queue->journal.segment_size);
            if ((status == 0) && ((queue->journal.segment_size == 0) ||
                                  (queue->journal.segment_size > UINT32_MAX))) {
                ERROR("The '%s' option in %s:%d must be greater than zero and less than 4GiB.",
                      child->key, cf_get_file(child), cf_get_lineno(child));
                status = -1;
            }
        } else if (strcasecmp("sync", child->key) == 0) {
            status = dispatch_queue_journal_sync(child, &queue->journal.sync);
        } else if (strcasecmp("compress", child->key) == 0) {
            status = dispatch_queue_journal_compress(child, &queue->journal.compress);
        } else {
            ERROR("Unknown option '%s' in '%s journal' block in %s:%d",
                  child->key, ci->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0)
        return -1;

    return 0;
}

static int dispatch_block_queue(const config_item_t *ci, queue_type_t type, cf_queue_t *queue)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        ERROR("'%s' in %s:%d requires the kind of queue as argument: 'memory' or 'journal'.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    if (queue->defined) {
        ERROR("'%s' in %s:%d is already defined, it can only be set once.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    const char *kind = ci->values[0].value.string;

    int status = 0;
    if (strcasecmp("memory", kind) == 0) {
        status = dispatch_block_queue_memory(ci, type, queue);
    } else if (strcasecmp("journal", kind) == 0) {
        status = dispatch_block_queue_journal(ci, type, queue);
    } else {
        ERROR("Unknown kind of queue '%s' for '%s' in %s:%d, expected 'memory' or 'journal'.",
              kind, ci->key, cf_get_file(ci), cf_get_lineno(ci));
        status = -1;
    }

    if (status != 0)
        return -1;

    queue->defined = true;

    return 0;
}

/* The options of the database are the ones of libmdb, that reads them: the
 * same ones in all the programs that have a database. */
static int dispatch_block_database(const config_item_t *ci)
{
    assert(strcasecmp(ci->key, "database") == 0);

    return mdb_config_block(ci, &cf_database);
}

static int dispatch_block_metric_queue(const config_item_t *ci)
{
    assert(strcasecmp(ci->key, "metric-queue") == 0);

    return dispatch_block_queue(ci, QUEUE_METRICS, &cf_queue_metric);
}

static int dispatch_block_notifications_queue(const config_item_t *ci)
{
    assert(strcasecmp(ci->key, "notification-queue") == 0);

    return dispatch_block_queue(ci, QUEUE_NOTIFICATIONS, &cf_queue_notification);
}

static int cf_ci_replace_child(config_item_t *dst, config_item_t *src, int offset)
{
    assert(offset >= 0);
    assert(dst->children_num > offset);

    /* Free the memory used by the replaced child. Usually that's the
     * Include "blah"' statement. */
    config_item_t *temp = dst->children + offset;
    config_free_item(temp);
    temp = NULL;

    /* If (src->children_num == 0) the array size is decreased. If offset
     * is _not_ the last element, (offset < (dst->children_num - 1)), then
     * we need to move the trailing elements before resizing the array. */
    if ((src->children_num == 0) && (offset < (dst->children_num - 1))) {
        int nmemb = dst->children_num - (offset + 1);
        memmove(dst->children + offset, dst->children + offset + 1,
                        sizeof(config_item_t) * nmemb);
    }

    /* Resize the memory containing the children to be big enough to hold
     * all children. */
    if (dst->children_num + src->children_num - 1 == 0) {
        dst->children_num = 0;
        return 0;
    }

    temp = realloc(dst->children, sizeof(config_item_t) *
                                  (dst->children_num + src->children_num - 1));
    if (temp == NULL) {
        ERROR("configfile: realloc failed.");
        return -1;
    }
    dst->children = temp;

    /* If there are children behind the include statement, and they have
     * not yet been moved because (src->children_num == 0), then move them
     * to the end of the list, so that the new children have room before
     * them. */
    if ((src->children_num > 0) && ((dst->children_num - (offset + 1)) > 0)) {
        int nmemb = dst->children_num - (offset + 1);
        int old_offset = offset + 1;
        int new_offset = offset + src->children_num;

        memmove(dst->children + new_offset, dst->children + old_offset,
                        sizeof(config_item_t) * nmemb);
    }

    /* Last but not least: If there are new children, copy them to the
     * memory reserved for them. */
    if (src->children_num > 0)
        memcpy(dst->children + offset, src->children, sizeof(config_item_t) * src->children_num);

    /* Update the number of children. */
    dst->children_num += (src->children_num - 1);

    return 0;
}

static int cf_ci_append_children(config_item_t *dst, config_item_t *src)
{
    config_item_t *temp;

    if ((src == NULL) || (src->children_num == 0))
        return 0;

    temp = realloc(dst->children, sizeof(config_item_t) * (dst->children_num + src->children_num));
    if (temp == NULL) {
        ERROR("configfile: realloc failed.");
        return -1;
    }
    dst->children = temp;

    memcpy(dst->children + dst->children_num, src->children,
                                              sizeof(config_item_t) * src->children_num);
    dst->children_num += src->children_num;

    return 0;
}

#define CF_MAX_DEPTH 8
static config_item_t *cf_read_generic(const char *path, const char *pattern, int depth);

static int cf_include_all(config_item_t *root, int depth)
{
    for (int i = 0; i < root->children_num; i++) {
        char *pattern = NULL;

        if (strcasecmp(root->children[i].key, "include") != 0)
            continue;

        config_item_t *old = root->children + i;

        if ((old->values_num != 1) || (old->values[0].type != CONFIG_TYPE_STRING)) {
            ERROR("configfile: 'include' in %s:%d needs exactly one string argument.",
                  cf_get_file(old), cf_get_lineno(old));
            continue;
        }

        int status = 0;
        for (int j = 0; j < old->children_num; ++j) {
            config_item_t *child = old->children + j;

            if (strcasecmp(child->key, "filter") == 0) {
                status = cf_util_get_string(child, &pattern);
            } else {
                ERROR("configfile: option '%s' in %s:%d not allowed in 'include' block.",
                       child->key, cf_get_file(child), cf_get_lineno(child));
                status = -1;
            }

            if (status != 0)
                break;
        }

        if (status != 0) {
            free(pattern);
            return -1;
        }

        config_item_t *new = cf_read_generic(old->values[0].value.string, pattern, depth + 1);
        free(pattern);
        if (new == NULL)
            return -1;

        /* Now replace the i'th child in 'root' with 'new'. */
        if (cf_ci_replace_child(root, new, i) < 0) {
            free(new->values);
            free(new);
            return -1;
        }

        /* ... and go back to the new i'th child. */
        --i;

        free(new->values);
        free(new);
    }

    return 0;
}

static config_item_t *cf_read_file(const char *file, const char *pattern, int depth)
{
    assert(depth < CF_MAX_DEPTH);

    if (pattern != NULL) {
#if defined(HAVE_FNMATCH_H) && defined(HAVE_LIBGEN_H)
        char *tmp = sstrdup(file);
        char *filename = basename(tmp);

        if ((filename != NULL) && (fnmatch(pattern, filename, 0) != 0)) {
            DEBUG("configfile: Not including '%s' because it does not match pattern '%s'.",
                  filename, pattern);
            free(tmp);
            return NULL;
        }

        free(tmp);
#else
        ERROR("configfile: Cannot apply pattern filter '%s' to file '%s': "
              "functions basename() and / or fnmatch() not available.", pattern, file);
#endif
    }

    config_item_t *root = config_parse_file(file);
    if (root == NULL) {
        ERROR("configfile: Cannot read file '%s'.", file);
        return NULL;
    }

    int status = cf_include_all(root, depth);
    if (status != 0) {
        config_free(root);
        return NULL;
    }

    return root;
}
static int cf_compare_string(const void *p1, const void *p2)
{
    return strcmp(*(const char * const *)p1, *(const char * const *)p2);
}

static config_item_t *cf_read_dir(const char *dir, const char *pattern, int depth)
{
    char **filenames = NULL;
    int filenames_num = 0;

    assert(depth < CF_MAX_DEPTH);

    DIR *dh = opendir(dir);
    if (dh == NULL) {
        ERROR("configfile: opendir failed: %s", STRERRNO);
        return NULL;
    }

    config_item_t *root = calloc(1, sizeof(*root));
    if (root == NULL) {
        ERROR("configfile: calloc failed.");
        closedir(dh);
        return NULL;
    }

    struct dirent *de;
    while ((de = readdir(dh)) != NULL) {
        if ((de->d_name[0] == '.') || (de->d_name[0] == 0))
            continue;

        char name[1024];
        int status = ssnprintf(name, sizeof(name), "%s/%s", dir, de->d_name);
        if ((status < 0) || ((size_t)status >= sizeof(name))) {
            ERROR("configfile: Not including '%s/%s' because its name is too long.",
                   dir, de->d_name);
            closedir(dh);
            for (int i = 0; i < filenames_num; ++i)
                free(filenames[i]);
            free(filenames);
            free(root);
            return NULL;
        }

        ++filenames_num;
        char **tmp = realloc(filenames, filenames_num * sizeof(*filenames));
        if (tmp == NULL) {
            ERROR("configfile: realloc failed.");
            closedir(dh);
            for (int i = 0; i < filenames_num - 1; ++i)
                free(filenames[i]);
            free(filenames);
            free(root);
            return NULL;
        }
        filenames = tmp;

        filenames[filenames_num - 1] = sstrdup(name);
    }

    if (filenames == NULL) {
        closedir(dh);
        return root;
    }

    qsort((void *)filenames, filenames_num, sizeof(*filenames), cf_compare_string);

    for (int i = 0; i < filenames_num; ++i) {
        char *name = filenames[i];
        config_item_t *temp = cf_read_generic(name, pattern, depth + 1);
        if (temp == NULL) {
            /* An error should already have been reported. */
            free(name);
            continue;
        }

        cf_ci_append_children(root, temp);
        free(temp->children);
        free(temp);

        free(name);
    }

    closedir(dh);
    free(filenames);
    return root;
}

/*
 * cf_read_generic
 *
 * Path is stat'ed and either cf_read_file or cf_read_dir is called
 * accordingly.
 *
 * There are two versions of this function: If 'wordexp' exists shell wildcards
 * will be expanded and the function will include all matches found. If
 * 'wordexp' (or, more precisely, its header file) is not available the
 * simpler function is used which does not do any such expansion.
 */
#ifdef HAVE_WORDEXP_H
static config_item_t *cf_read_generic(const char *path, const char *pattern, int depth)
{
    if (depth >= CF_MAX_DEPTH) {
        ERROR("configfile: Not including '%s' because the maximum nesting depth has been reached.",
               path);
        return NULL;
    }

    size_t path_len = strlen(path);

    if (path_len > (PATH_MAX-1)) {
        ERROR("configfile: path '%s' exceeds PATH_MAX.", path);
        return NULL;
    }

    char path_spc[2 * PATH_MAX];
    size_t n,m;
    for (n = 0, m = 0; n < path_len; n++) {
        if ((path[n] == ' ') && ((n == 0) || ((n > 0) && (path[n-1] != '\\')))) {
            path_spc[m++] = '\\';
            path_spc[m++] = ' ';
        } else {
            path_spc[m++] = path[n];
        }
    }
    path_spc[m] = '\0';

    wordexp_t we;
    int status = wordexp(path_spc, &we, WRDE_NOCMD);
    if (status != 0) {
        ERROR("configfile: wordexp (%s) failed.", path);
        return NULL;
    }

    config_item_t *root = calloc(1, sizeof(*root));
    if (root == NULL) {
        wordfree(&we);
        ERROR("configfile: calloc failed.");
        return NULL;
    }

    /* wordexp() might return a sorted list already. That's not
     * documented though, so let's make sure we get what we want. */
    qsort((void *)we.we_wordv, we.we_wordc, sizeof(*we.we_wordv), cf_compare_string);

    for (size_t i = 0; i < we.we_wordc; i++) {
        config_item_t *temp;
        struct stat statbuf;

        const char *path_ptr = we.we_wordv[i];

        status = stat(path_ptr, &statbuf);
        if (status != 0) {
            WARNING("configfile: stat (%s) failed: %s", path_ptr, STRERRNO);
            continue;
        }

        if (S_ISREG(statbuf.st_mode)) {
            temp = cf_read_file(path_ptr, pattern, depth);
        } else if (S_ISDIR(statbuf.st_mode)) {
            temp = cf_read_dir(path_ptr, pattern, depth);
        } else {
            WARNING("configfile: %s is neither a file nor a directory.", path);
            continue;
        }

        if (temp == NULL) {
            config_free(root);
            wordfree(&we);
            return NULL;
        }

        cf_ci_append_children(root, temp);
        free(temp->children);
        free(temp);
    }

    wordfree(&we);

    return root;
}
#else
static config_item_t *cf_read_generic(const char *path, const char *pattern, int depth)
{
    if (depth >= CF_MAX_DEPTH) {
        ERROR("configfile: Not including '%s' because the maximum "
              "nesting depth has been reached.", path);
        return NULL;
    }

    struct stat statbuf;
    int status = stat(path, &statbuf);
    if (status != 0) {
        ERROR("configfile: stat (%s) failed: %s", path, STRERRNO);
        return NULL;
    }

    if (S_ISREG(statbuf.st_mode))
        return cf_read_file(path, pattern, depth);
    else if (S_ISDIR(statbuf.st_mode))
        return cf_read_dir(path, pattern, depth);

    ERROR("configfile: %s is neither a file nor a directory.", path);
    return NULL;
}
#endif

int global_option_set(const char *option, const char *value, bool from_cli)
{
    DEBUG("option = %s; value = %s;", option, value);

    int i;
    for (i = 0; i < cf_global_options_num; i++)
        if (strcasecmp(cf_global_options[i].key, option) == 0)
            break;

    if (i >= cf_global_options_num) {
        ERROR("configfile: Cannot set unknown global option '%s'.", option);
        return -1;
    }

    if (cf_global_options[i].from_cli && (!from_cli)) {
        DEBUG("configfile: Ignoring %s '%s' option because "
              "it was overridden by a command-line option.", option, value);
        return 0;
    }

    free(cf_global_options[i].value);

    if (value != NULL)
        cf_global_options[i].value = strdup(value);
    else
        cf_global_options[i].value = NULL;

    cf_global_options[i].from_cli = from_cli;

    return 0;
}

const char *global_option_get(const char *option)
{
    int i;
    for (i = 0; i < cf_global_options_num; i++)
        if (strcasecmp(cf_global_options[i].key, option) == 0)
            break;

    if (i >= cf_global_options_num) {
        ERROR("configfile: Cannot get unknown global option '%s'.", option);
        return NULL;
    }

    return (cf_global_options[i].value != NULL) ? cf_global_options[i].value
                                                : cf_global_options[i].def;
}

long global_option_get_long(const char *option, long default_value)
{
    const char *str = global_option_get(option);
    if (NULL == str)
        return default_value;

    errno = 0;
    long value = strtol(str, /* endptr = */ NULL, /* base = */ 0);
    if (errno != 0)
        return default_value;

    return value;
}

cdtime_t global_option_get_time(const char *name, cdtime_t def)
{
    char const *optstr = global_option_get(name);
    if (optstr == NULL)
        return def;

    errno = 0;
    char *endptr = NULL;
    double v = strtod(optstr, &endptr);
    if ((endptr == NULL) || (endptr == optstr) || (*endptr != 0) || (errno != 0) || (v <= 0.0)) {
        ERROR("configfile: Invalid value '%s' for global option '%s', using default %.3f.",
              optstr, name, CDTIME_T_TO_DOUBLE(def));
        return def;
    }

    return DOUBLE_TO_CDTIME_T(v);
}

int global_option_get_cpumap(const char *name)
{
    if (cf_cpumap == NULL)
        return -1;

    for(int i=0; i < cf_cpumap_num; i++) {
        if (cf_cpumap[i].name != NULL) {
            if (strcasecmp(cf_cpumap[i].name, name) == 0)
                return cf_cpumap[i].num;
        }
        if (cf_cpumap[i].regex != NULL) {
            if (regexec(cf_cpumap[i].regex, name, 0, NULL, 0) == 0)
                return cf_cpumap[i].num;
        }
    }

    return -1;
}

cf_queue_t *global_option_get_metric_queue(void)
{
    return &cf_queue_metric;
}

cf_queue_t *global_option_get_notification_queue(void)
{
    return &cf_queue_notification;
}

cf_control_socket_t *global_option_get_control_socket(void)
{
    return &cf_control_socket;
}

mdb_config_t *global_option_get_database(void)
{
    return &cf_database;
}

cdtime_t cf_get_default_interval(void)
{
    return global_option_get_time("interval", DOUBLE_TO_CDTIME_T(NCOLLECTD_DEFAULT_INTERVAL));
}

plugin_interval_t cf_get_default_plugin_interval(void)
{
    plugin_interval_t pi = cf_default_interval;

    pi.interval = cf_get_default_interval();

    return pi;
}

void cf_unregister_all(void)
{
    cf_callback_t *this = callback_head;
    while (this != NULL) {
        cf_callback_t *next = this->next;
        free(this->type);
        free(this);
        this = next;
    }
    callback_head = NULL;
}

void cf_unregister(const char *type)
{
    for (cf_callback_t *prev = NULL, *this = callback_head;
             this != NULL; prev = this, this = this->next)
        if (strcasecmp(this->type, type) == 0) {
            if (prev == NULL)
                callback_head = this->next;
            else
                prev->next = this->next;

            free(this->type);
            free(this);
            break;
        }
}

int cf_register(const char *type, int (*callback)(config_item_t *))
{
    cf_callback_t *new = malloc(sizeof(*new));
    if (new == NULL)
        return -1;

    new->type = strdup(type);
    if (new->type == NULL) {
        free(new);
        return -1;
    }

    new->callback = callback;
    new->next = NULL;

    new->ctx = plugin_get_ctx();

    if (callback_head == NULL) {
        callback_head = new;
    } else {
        cf_callback_t *last = callback_head;
        while (last->next != NULL)
            last = last->next;
        last->next = new;
    }

    return 0;
}

config_item_t *cf_read(const char *filename)
{
    config_item_t *conf = cf_read_generic(filename, /* pattern = */ NULL, /* depth = */ 0);
    if (conf == NULL) {
        ERROR("Unable to read config file %s.", filename);
        return NULL;
    } else if (conf->children_num == 0) {
        ERROR("Configuration file %s is empty.", filename);
        config_free(conf);
        return NULL;
    }

    return conf;
}

int cf_config_globals(config_item_t *conf)
{
    int status = 0;

    for (int i = 0; i < conf->children_num; i++) {
        if (conf->children[i].children == NULL) {
            status = dispatch_value(conf->children + i);
        } else {
            status = dispatch_block(conf->children + i);
        }

        if (status != 0)
            break;
    }

    return status;
}

int cf_config_plugins(config_item_t *conf)
{
    int status = 0;

    for (int i = 0; i < conf->children_num; i++) {
        config_item_t *child = conf->children + i;

        if (strcasecmp("load-plugin", child->key) == 0) {
            status = dispatch_block_loadplugin(child);
        } else if (strcasecmp("plugin", child->key) == 0) {
            status = dispatch_block_plugin(child);
        }

        if (status != 0)
            break;
    }

    return status;
}

void global_options_init (void)
{
    cf_queue_metric.type = CF_QUEUE_MEMORY;
    cf_queue_metric.defined = false;
    cf_queue_metric.memory.limit_high = QUEUE_METRICS_MEMORY_LIMIT_HIGH;
    cf_queue_metric.memory.limit_low = QUEUE_METRICS_MEMORY_LIMIT_LOW;

    cf_queue_notification.type = CF_QUEUE_MEMORY;
    cf_queue_notification.defined = false;
    cf_queue_notification.memory.limit_high = QUEUE_NOTIFICATIONS_MEMORY_LIMIT_HIGH;
    cf_queue_notification.memory.limit_low = QUEUE_NOTIFICATIONS_MEMORY_LIMIT_LOW;
}

void global_options_free (void)
{
    for (int i = 0; i < cf_global_options_num; i++) {
        free(cf_global_options[i].value);
        cf_global_options[i].value = NULL;
    }

    free(hostname_g);
    hostname_g = NULL;

    label_set_reset(&labels_g);

    for(int i = 0; i < cf_cpumap_num; i++) {
        if (cf_cpumap[i].name != NULL) {
            free(cf_cpumap[i].name);
        }
        if (cf_cpumap[i].regex != NULL) {
            regfree(cf_cpumap[i].regex);
            free(cf_cpumap[i].regex);
        }
    }
    free(cf_cpumap);
    cf_cpumap = NULL;
    cf_cpumap_num = 0;

    free(cf_control_socket.path);
    cf_control_socket.path = NULL;
    free(cf_control_socket.group);
    cf_control_socket.group = NULL;

    mdb_config_reset(&cf_database);

    free(cf_queue_metric.journal.path);
    cf_queue_metric.journal.path = NULL;
    free(cf_queue_notification.journal.path);
    cf_queue_notification.journal.path = NULL;

    for (size_t i = 0; i < plugin_ctx_names_num; i++)
        free(plugin_ctx_names[i]);
    free(plugin_ctx_names);
    plugin_ctx_names = NULL;
    plugin_ctx_names_num = 0;
}
