// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/socket.h"
#include "libxson/json_parse.h"

enum {
    FAM_SYSTEMD_RESOLVED_UP,
    FAM_SYSTEMD_RESOLVED_CURRENT_TRANSACTIONS,
    FAM_SYSTEMD_RESOLVED_TRANSACTIONS,
    FAM_SYSTEMD_RESOLVED_TIMEOUTS,
    FAM_SYSTEMD_RESOLVED_TIMEOUTS_SERVED_STALE,
    FAM_SYSTEMD_RESOLVED_FAILURE_RESPONSES,
    FAM_SYSTEMD_RESOLVED_FAILURE_RESPONSES_SERVED_STALE,
    FAM_SYSTEMD_RESOLVED_CACHE_SIZE,
    FAM_SYSTEMD_RESOLVED_CACHE_HITS,
    FAM_SYSTEMD_RESOLVED_CACHE_MISSES,
    FAM_SYSTEMD_RESOLVED_DNSSEC_VERDICTS,
    FAM_SYSTEMD_RESOLVED_MAX
};

static metric_family_t fams[FAM_SYSTEMD_RESOLVED_MAX] = {
    [FAM_SYSTEMD_RESOLVED_UP] = {
        .name = "systemd_resolved_up",
        .type = METRIC_TYPE_GAUGE,
        .help = "Could the systemd_resolved server be reached.",
    },
    [FAM_SYSTEMD_RESOLVED_CURRENT_TRANSACTIONS] = {
        .name = "systemd_resolved_current_transactions",
        .type = METRIC_TYPE_GAUGE,
        .help = "Current transactions.",
    },
    [FAM_SYSTEMD_RESOLVED_TRANSACTIONS] = {
        .name = "systemd_resolved_transactions",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of transactions.",
    },
    [FAM_SYSTEMD_RESOLVED_TIMEOUTS] = {
        .name = "systemd_resolved_timeouts",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total Timeouts",
    },
    [FAM_SYSTEMD_RESOLVED_TIMEOUTS_SERVED_STALE] = {
        .name = "systemd_resolved_timeouts_served_stale",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total Timeouts (Stale Data Served)",
    },
    [FAM_SYSTEMD_RESOLVED_FAILURE_RESPONSES] = {
        .name = "systemd_resolved_failure_responses",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total Failure Responses",
    },
    [FAM_SYSTEMD_RESOLVED_FAILURE_RESPONSES_SERVED_STALE] = {
        .name = "systemd_resolved_failure_responses_served_stale",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total Failure Responses (Stale Data Served)",
    },
    [FAM_SYSTEMD_RESOLVED_CACHE_SIZE] = {
        .name = "systemd_resolved_cache_size",
        .type = METRIC_TYPE_GAUGE,
        .help = "Current Cache Size."
    },
    [FAM_SYSTEMD_RESOLVED_CACHE_HITS] = {
        .name = "systemd_resolved_cache_hits",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of cache hits.",
    },
    [FAM_SYSTEMD_RESOLVED_CACHE_MISSES] = {
        .name = "systemd_resolved_cache_misses",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of cache misses.",
    },
    [FAM_SYSTEMD_RESOLVED_DNSSEC_VERDICTS] = {
        .name = "systemd_resolved_dnssec_verdicts",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total DNSSEC verdicts by type.",
    },
};

#include "plugins/systemd_resolved/sd_resolved.h"

#define SD_RESOLVED_MONITOR_PATH "/run/systemd/resolve/io.systemd.Resolve.Monitor"

static char *sd_resolved_path;
static complain_t sd_resolved_complaint;

typedef enum {
    SD_RESOLVED_JSON_NONE,
    SD_RESOLVED_JSON_ERROR,
    SD_RESOLVED_JSON_PARAMETERS
} sd_resolved_json_key_t;

typedef struct {
    sd_resolved_json_key_t stack[JSON_MAX_DEPTH];
    size_t depth;
    char error[256];
    char kbuf[256];
    strbuf_t key;
    size_t key1_len;
} sd_resolved_json_ctx_t;

static bool sd_resolved_json_string(void *ctx, const char *str, size_t str_len)
{
    sd_resolved_json_ctx_t *sctx = ctx;

    if ((sctx->depth == 1) && (sctx->stack[0] == SD_RESOLVED_JSON_ERROR))
        sstrnncpy(sctx->error, sizeof(sctx->error), (const char *)str, str_len);

    return true;
}

static bool sd_resolved_json_number(void *ctx, const char *str, size_t str_len)
{
    sd_resolved_json_ctx_t *sctx = ctx;

    if ((sctx->depth == 3) && (sctx->stack[0] == SD_RESOLVED_JSON_PARAMETERS)) {
        char number[256];
        sstrnncpy(number, sizeof(number), (const char *)str, str_len);

        const struct sd_resolved_metric *rm = sd_resolved_get_key(sctx->key.ptr,
                                                                  strbuf_len(&sctx->key));
        if (rm == NULL)
            return true;

        metric_family_t *fam = &fams[rm->fam];

        value_t value = {0};
        if (fam->type == METRIC_TYPE_COUNTER) {
            uint64_t counter = 0;
            if (parse_uinteger(number, &counter) != 0) {
                PLUGIN_WARNING("Cannot parse '%s' as an unsigned integer.", number);
                return true;
            }
            value = VALUE_COUNTER(counter);
        } else if (fam->type == METRIC_TYPE_GAUGE) {
            value = VALUE_GAUGE(atof(number));
        } else {
            return true;
        }

        if ((rm->lkey != NULL) && (rm->lvalue != NULL))
            metric_family_append(fam, value, NULL,
                                 &(label_pair_t){.name=rm->lkey, .value=rm->lvalue}, NULL);
        else
            metric_family_append(fam, value, NULL, NULL);
    }

    return true;
}

static bool sd_resolved_json_start_map(void *ctx)
{
    sd_resolved_json_ctx_t *sctx = ctx;
    if (sctx->depth >= JSON_MAX_DEPTH)
        return false;
    sctx->stack[sctx->depth++] = SD_RESOLVED_JSON_NONE;
    return true;
}

static bool sd_resolved_json_key_eq(const char *key, size_t key_len, const char *str)
{
    return (key_len == strlen(str)) && (memcmp(key, str, key_len) == 0);
}

static bool sd_resolved_json_map_key(void * ctx, const char *ukey, size_t key_len)
{
    const char *key = (const char *)ukey;
    sd_resolved_json_ctx_t *sctx = ctx;

    /* Unknown keys are ignored. */
    switch (sctx->depth) {
    case 1:
        if (sd_resolved_json_key_eq(key, key_len, "error")) {
            sctx->stack[0] = SD_RESOLVED_JSON_ERROR;
        } else if (sd_resolved_json_key_eq(key, key_len, "parameters")) {
            sctx->stack[0] = SD_RESOLVED_JSON_PARAMETERS;
        } else {
            sctx->stack[0] = SD_RESOLVED_JSON_NONE;
        }
        break;
    case 2:
        if (sctx->stack[0] == SD_RESOLVED_JSON_PARAMETERS) {
            strbuf_reset(&sctx->key);
            strbuf_putstrn(&sctx->key, ukey, key_len);
            sctx->key1_len = strbuf_offset(&sctx->key);
        }
        break;
    case 3:
        if (sctx->stack[0] == SD_RESOLVED_JSON_PARAMETERS) {
            strbuf_resetto(&sctx->key, sctx->key1_len);
            strbuf_putchar(&sctx->key, '.');
            strbuf_putstrn(&sctx->key, ukey, key_len);
        }
        break;
    default:
        break;
    }

    return true;
}

static bool sd_resolved_json_end_map(void *ctx)
{
    sd_resolved_json_ctx_t *sctx = ctx;

    if (sctx->depth == 0)
        return false;

    sctx->depth--;
    sctx->stack[sctx->depth] = SD_RESOLVED_JSON_NONE;

    return true;
}

static xson_callbacks_t sd_resolved_json_callbacks = {
    .xson_null        = NULL,
    .xson_boolean     = NULL,
    .xson_integer     = NULL,
    .xson_double      = NULL,
    .xson_number      = sd_resolved_json_number,
    .xson_string      = sd_resolved_json_string,
    .xson_start_map   = sd_resolved_json_start_map,
    .xson_map_key     = sd_resolved_json_map_key,
    .xson_end_map     = sd_resolved_json_end_map,
    .xson_start_array = NULL,
    .xson_end_array   = NULL,
};

static int sd_resolved_read_varlink(void)
{
    const char *method = "{\"method\":\"io.systemd.Resolve.Monitor.DumpStatistics\","
                         "\"parameters\":{\"allowInteractiveAuthentication\":false}}";

    const char *path = sd_resolved_path != NULL ? sd_resolved_path : SD_RESOLVED_MONITOR_PATH;

    /* The monitor socket is only accessible by root, avoid logging an error
       in every read if it is not accessible. */
    if (access(path, R_OK | W_OK) != 0) {
        PLUGIN_COMPLAIN_ERROR(&sd_resolved_complaint, "Cannot access '%s': %s", path, STRERRNO);
        return -1;
    }

    PLUGIN_RELEASE_INFO(&sd_resolved_complaint, "Socket '%s' is accessible again.", path);

    int fd = socket_connect_unix_stream(path, plugin_get_interval());
    if (fd < 0)
        return -1;

    size_t method_size = strlen(method);

    ssize_t wstatus = swrite(fd, method, method_size + 1);
    if (wstatus != 0) {
        close(fd);
        return -1;
    }

    sd_resolved_json_ctx_t ctx = {0};
    ctx.key = STRBUF_CREATE_STATIC(ctx.kbuf);

    json_parser_t handle;
    json_parser_init(&handle, 0, &sd_resolved_json_callbacks, &ctx);

    char buffer[4096];
    bool done = false;
    bool read_error = false;
    while (!done) {
        ssize_t len = read(fd, buffer, sizeof(buffer));
        if (len < 0) {
            if (errno == EINTR)
                continue;
            PLUGIN_ERROR("Failed to read from '%s': %s", path, STRERRNO);
            read_error = true;
            break;
        }
        if (len == 0)
            break;

        if (buffer[len - 1] == '\0') {
            len--;
            done = true;
        }
        if (len > 0) {
            json_status_t status = json_parser_parse(&handle, (unsigned char *)buffer, (size_t)len);
            if (status != JSON_STATUS_OK)
                break;
        }
    }

    close(fd);

    if (read_error) {
        json_parser_free(&handle);
        return -1;
    }

    json_status_t status = json_parser_complete(&handle);
    if (status != JSON_STATUS_OK) {
        unsigned char *errmsg = json_parser_get_error(&handle, 0, NULL, 0);
        PLUGIN_ERROR("json_parse_complete failed: %s", (const char *)errmsg);
        json_parser_free_error(errmsg);
        json_parser_free(&handle);
        return -1;
    }

    json_parser_free(&handle);

    if (ctx.error[0] != '\0') {
        PLUGIN_ERROR("Error calling io.systemd.Resolve.Monitor.DumpStatistics: %s.", ctx.error);
        return -1;
    }

    return 0;
}

static int sd_resolved_read(void)
{
    int status = sd_resolved_read_varlink();
    if (status != 0) {
        /* Drop the partial metrics, only report the up metric. */
        for (size_t i = 0; i < FAM_SYSTEMD_RESOLVED_MAX; i++) {
            metric_family_metric_reset(&fams[i]);
        }
        metric_family_append(&fams[FAM_SYSTEMD_RESOLVED_UP], VALUE_GAUGE(0), NULL, NULL);
        plugin_dispatch_metric_family(&fams[FAM_SYSTEMD_RESOLVED_UP], 0);
        return 0;
    }

    metric_family_append(&fams[FAM_SYSTEMD_RESOLVED_UP], VALUE_GAUGE(1), NULL, NULL);

    plugin_dispatch_metric_family_array(fams, FAM_SYSTEMD_RESOLVED_MAX, 0);

    return 0;
}

static int sd_resolved_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("socket-path", child->key) == 0) {
            status = cf_util_get_string(child, &sd_resolved_path);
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

static int sd_resolved_shutdown(void)
{
    free(sd_resolved_path);
    sd_resolved_path = NULL;
    return 0;
}

void module_register(void)
{
    plugin_register_config("systemd_resolved", sd_resolved_config);
    plugin_register_read("systemd_resolved", sd_resolved_read);
    plugin_register_shutdown("systemd_resolved", sd_resolved_shutdown);
}
