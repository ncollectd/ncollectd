// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/socket.h"
#include "libutils/random.h"
#include "libcompress/slz.h"
#include "libxson/render.h"

#include <stdatomic.h>

/* AIX doesn't have MSG_DONTWAIT */
#ifndef MSG_DONTWAIT
#define MSG_DONTWAIT MSG_NONBLOCK
#endif

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

static _Thread_local bool gelf_in_log;

typedef struct {
    char *instance;
    char *host;
    int port;
    int fd;
    bool compress;
    int log_level;
    unsigned int pckt_size;
    atomic_int rc;
} log_gelf_t;

static int log_gelf_send_chunked(log_gelf_t *ctx, uint8_t *msg, size_t msg_size)
{
    size_t chunk_payload = ctx->pckt_size - 12;
    size_t chunks = msg_size / chunk_payload;
    if ((msg_size % chunk_payload) != 0)
        chunks++;

    if (chunks > 128) {
        PLUGIN_WARNING("message too big: %zu bytes, too many chunks", msg_size);
        return -1;
    }

    uint64_t messageid = ((uint64_t)(CDTIME_T_TO_NS(cdtime())) << 32) |
                          (uint64_t)cdrand_u();

    uint8_t header[12];
    header[0] = 0x1e;
    header[1] = 0x0f;
    memcpy(header + 2, &messageid, 8);
    /* Sequence number (byte 10) and sequence count (byte 11) */
    header[11] = chunks;

    struct iovec iov[2];
    iov[0].iov_base = header;
    iov[0].iov_len = 12;

    struct msghdr msghdr;
    memset(&msghdr, 0, sizeof(struct msghdr));
    msghdr.msg_iov = iov;
    msghdr.msg_iovlen = 2;

    int status = 0;
    size_t offset = 0;
    for (uint8_t n = 0; n < chunks; n++) {
        header[10] = n;

        iov[1].iov_base = msg + offset;
        if ((msg_size - offset) < chunk_payload) {
            iov[1].iov_len = msg_size - offset;
        } else {
            iov[1].iov_len = chunk_payload;
        }

        ssize_t sent = sendmsg(ctx->fd, &msghdr, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (sent < 0) {
            PLUGIN_WARNING("Failed to send data: %s", STRERRNO);
            status = -1;
        }
        offset += chunk_payload;
    }

    return status;
}

static int log_gelf_send(log_gelf_t *ctx, char *msg, size_t msg_size)
{
    if (ctx->compress) {
        /* slz does not bound its writes, the caller must provide the worst
         * case documented in slz.h: the input length plus SLZ_MAX_OVERHEAD()
         * for the slz_encode() call, the gzip header (10), the trailer written
         * by slz_finish() (7 + 4 + 4) and the bytes that may be written past
         * the end by the direct enqueue optimization (7). */
        size_t zdata_size = msg_size + SLZ_MAX_OVERHEAD(msg_size) + 10 + 15 + 7;
        uint8_t *zdata = malloc(zdata_size);
        if (zdata == NULL) {
            PLUGIN_ERROR("malloc failed.");
            return -1;
        }

        struct slz_stream stream;
        memset(&stream, 0, sizeof(stream));
        slz_init(&stream, 1, SLZ_FMT_GZIP);

        long zsize = slz_encode(&stream, zdata, msg, (long)msg_size, 0);
        if (zsize < 0) {
            free(zdata);
            return -1;
        }

        zsize += slz_finish(&stream, zdata + zsize);

        int status = 0;
        if ((size_t)zsize > ctx->pckt_size) {
            status = log_gelf_send_chunked(ctx, zdata, (size_t)zsize);
        } else {
            ssize_t sent = send(ctx->fd, zdata, (size_t)zsize, MSG_DONTWAIT | MSG_NOSIGNAL);
            if (sent < 0) {
                PLUGIN_WARNING("Failed to send data: %s", STRERRNO);
                status = -1;
            }
        }

        free(zdata);

        return status;
    }

    if (msg_size > ctx->pckt_size)
        return log_gelf_send_chunked(ctx, (uint8_t *)msg, msg_size);

    ssize_t sent = send(ctx->fd, msg, msg_size, MSG_DONTWAIT | MSG_NOSIGNAL);
    if (sent < 0) {
        PLUGIN_WARNING("Failed to send data: %s", STRERRNO);
        return -1;
    }

    return 0;
}

static int log_gelf_fmt_msg(strbuf_t *buf, const log_msg_t *msg)
{
    xson_render_t r = {0};
    xson_render_init(&r, buf, XSON_RENDER_TYPE_JSON, 0);

    int status = xson_render_map_open(&r);

    status |= xson_render_key_string(&r, "version");
    status |= xson_render_string(&r, "1.1");

    const char *hostname = plugin_get_hostname();
    if (hostname != NULL) {
        status |= xson_render_key_string(&r, "host");
        status |= xson_render_string(&r, hostname);
    }

    status |= xson_render_key_string(&r, "timestamp");
    status |= xson_render_double(&r, CDTIME_T_TO_DOUBLE(msg->time));

    if (msg->plugin != NULL) {
        status |= xson_render_key_string(&r, "_plugin");
        status |= xson_render_string(&r, msg->plugin);
    }

    if (msg->file != NULL) {
        status |= xson_render_key_string(&r, "_file");
        status |= xson_render_string(&r, msg->file);
    }

    if (msg->line > 0) {
        status |= xson_render_key_string(&r, "_line");
        status |= xson_render_integer(&r, msg->line);
    }

    if (msg->func != NULL) {
        status |= xson_render_key_string(&r, "_function");
        status |= xson_render_string(&r, msg->func);
    }

    status |= xson_render_key_string(&r, "level");
    status |= xson_render_integer(&r, msg->severity);

    if (msg->msg != NULL) {
        status |= xson_render_key_string(&r, "short_message");
        status |= xson_render_string(&r, msg->msg);
    }

    status |= xson_render_map_close(&r);

    return status;
}

static void log_gelf_log(const log_msg_t *msg, user_data_t *ud)
{
    if ((ud == NULL) || (ud->data == NULL))
        return;

    if (msg == NULL)
        return;

    log_gelf_t *ctx = ud->data;

    if (msg->severity > ctx->log_level)
        return;

    if (gelf_in_log)
        return;
    gelf_in_log = true;

    strbuf_t buf = STRBUF_CREATE;

    int status = log_gelf_fmt_msg(&buf, msg);
    if ((status != 0) || (buf.ptr == NULL)) {
        PLUGIN_ERROR("Failed to render message.");
        strbuf_destroy(&buf);
        gelf_in_log = false;
        return;
    }

    log_gelf_send(ctx, buf.ptr, strbuf_len(&buf));

    strbuf_destroy(&buf);
    gelf_in_log = false;
}

static int log_gelf_fmt_notification(strbuf_t *buf, const notification_t *n)
{
    xson_render_t r = {0};
    xson_render_init(&r, buf, XSON_RENDER_TYPE_JSON, 0);

    int status = xson_render_map_open(&r);

    status |= xson_render_key_string(&r, "version");
    status |= xson_render_string(&r, "1.1");

    const char *hostname = plugin_get_hostname();
    if (hostname != NULL) {
        status |= xson_render_key_string(&r, "host");
        status |= xson_render_string(&r, hostname);
    }

    status |= xson_render_key_string(&r, "timestamp");
    status |= xson_render_double(&r, CDTIME_T_TO_DOUBLE(n->time));

    status |= xson_render_key_string(&r, "level");
    status |= xson_render_integer(&r, 6);

    status |= xson_render_key_string(&r, "_severity");
    switch (n->severity) {
    case NOTIF_FAILURE:
        status |= xson_render_string(&r, "failure");
        break;
    case NOTIF_WARNING:
        status |= xson_render_string(&r, "warning");
        break;
    case NOTIF_OKAY:
        status |= xson_render_string(&r, "okay");
        break;
    default:
        status |= xson_render_null(&r);
        break;
    }

    if (n->name != NULL) {
        status |= xson_render_key_string(&r, "_name");
        status |= xson_render_string(&r, n->name);
    }

    for (size_t i = 0; i < n->label.num ; i++) {
        label_pair_t *pair = &n->label.ptr[i];
        struct iovec iov[2] = {
            {.iov_base = "_label_",  .iov_len = strlen("_label_")  },
            {.iov_base = pair->name, .iov_len = strlen(pair->name) },
        };
        status |= xson_render_key_iov(&r, iov, 2);
        status |= xson_render_string(&r, pair->value);
    }

    bool short_message = false;
    for (size_t i = 0; i < n->annotation.num ; i++) {
        label_pair_t *pair = &n->annotation.ptr[i];
        struct iovec iov[2] = {
            {.iov_base = "_annotation_",  .iov_len = strlen("_annotation_") },
            {.iov_base = pair->name,      .iov_len = strlen(pair->name)     },
        };

        if (strcmp(pair->name, "summary") == 0) {
            status |= xson_render_key_string(&r, "short_message");
            status |= xson_render_string(&r, pair->value);
            short_message = true;
        }

        status |= xson_render_key_iov(&r, iov, 2);
        status |= xson_render_string(&r, pair->value);
    }

    /* The field short_message is mandatory in GELF. */
    if (!short_message) {
        status |= xson_render_key_string(&r, "short_message");
        status |= xson_render_string(&r, n->name != NULL ? n->name : "notification");
    }

    status |= xson_render_map_close(&r);

    return status;
}

static int log_gelf_notification(const notification_t *n, user_data_t *ud)
{
    if ((ud == NULL) || (ud->data == NULL) || (n == NULL))
        return -1;

    if (gelf_in_log)
        return 0;
    gelf_in_log = true;

    log_gelf_t *ctx = ud->data;

    strbuf_t buf = STRBUF_CREATE;

    int status = log_gelf_fmt_notification(&buf, n);
    if ((status != 0) || (buf.ptr == NULL)) {
        PLUGIN_ERROR("Failed to render notification.");
        strbuf_destroy(&buf);
        gelf_in_log = false;
        return -1;
    }

    status = log_gelf_send(ctx, buf.ptr, strbuf_len(&buf));

    strbuf_destroy(&buf);
    gelf_in_log = false;

    return status;
}

static void log_gelf_free(void *arg)
{
    log_gelf_t *ctx = arg;

    if (ctx == NULL)
        return;

    if (atomic_fetch_sub(&ctx->rc, 1) > 1)
        return;

    if (ctx->fd >= 0)
        close(ctx->fd);

    free(ctx->instance);
    free(ctx->host);
    free(ctx);
}

static int log_gelf_config_instance(config_item_t *ci)
{
    log_gelf_t *ctx = calloc(1, sizeof(*ctx));
    if (ctx == NULL) {
        PLUGIN_ERROR("calloc failed.");
        return -1;
    }
    ctx->fd = -1;
    atomic_init(&ctx->rc, 1);

    int status = cf_util_get_string(ci, &ctx->instance);
    if (status != 0) {
        PLUGIN_ERROR("Missing instance name.");
        free(ctx);
        return status;
    }

    ctx->pckt_size = 1420;
    ctx->compress = true;
#ifdef NCOLLECTD_DEBUG
    ctx->log_level = LOG_DEBUG;
#else
    ctx->log_level = LOG_INFO;
#endif

    int ttl = 255;
    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;
        if (strcasecmp(child->key, "log-level") == 0) {
            status = cf_util_get_log_level(child, &ctx->log_level);
        } else if (strcasecmp(child->key, "host") == 0) {
            status = cf_util_get_string(child, &ctx->host);
        } else if (strcasecmp(child->key, "port") == 0) {
            status = cf_util_get_port_number(child, &ctx->port);
        } else if (strcasecmp(child->key, "packet-size") == 0) {
            status = cf_util_get_unsigned_int(child, &ctx->pckt_size);
        } else if (strcasecmp(child->key, "ttl") == 0) {
            status = cf_util_get_int(child, &ttl);
        } else if (strcasecmp(child->key, "compress") == 0) {
            status = cf_util_get_boolean(child, &ctx->compress);
        } else {
            PLUGIN_ERROR("Option '%s' in %s:%d is not allowed.",
                          child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0) {
        log_gelf_free(ctx);
        return -1;
    }

    if ((ctx->pckt_size < 64) || (ctx->pckt_size > 65507)) {
        PLUGIN_ERROR("invalid packet-size must be between 64 and 65507.");
        log_gelf_free(ctx);
        return -1;
    }

    if ((ttl < 1) || (ttl > 255)) {
        PLUGIN_ERROR("invalid ttl must be between 1 and 255.");
        log_gelf_free(ctx);
        return -1;
    }

    if (ctx->host == NULL) {
        ctx->host = strdup("localhost");
        if (ctx->host == NULL) {
            PLUGIN_ERROR("strdup failed");
            log_gelf_free(ctx);
            return -1;
        }
    }

    if (ctx->port == 0)
        ctx->port = 12201;

    ctx->fd = socket_connect_udp(ctx->host, ctx->port, ttl);
    if (ctx->fd < 0) {
        PLUGIN_ERROR("cannot open socket to %s:%d", ctx->host, ctx->port);
        log_gelf_free(ctx);
        return -1;
    }

    user_data_t user_data = { .data = ctx, .free_func = log_gelf_free };

    atomic_fetch_add(&ctx->rc, 1);
    status = plugin_register_log("log_gelf", ctx->instance, log_gelf_log, &user_data);
    if (status != 0) {
        PLUGIN_ERROR("Failed to register log callback.");
        atomic_store(&ctx->rc, 1);
        log_gelf_free(ctx);
        return -1;
    }

    status = plugin_register_notification("log_gelf", ctx->instance, log_gelf_notification,
                                          &user_data);
    if (status != 0) {
        char *full_name = ssnprintf_alloc("log_gelf/%s", ctx->instance);
        if (full_name != NULL) {
            plugin_unregister_log(full_name);
            free(full_name);
        }
        PLUGIN_ERROR("Failed to register notification callback.");
        return -1;
    }

    return 0;
}

static int log_gelf_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("instance", child->key) == 0) {
            status = log_gelf_config_instance(child);
        } else {
            PLUGIN_ERROR("The configuration option '%s' in %s:%d is not allowed here.",
                         child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            return -1;
    }

    return 0;
}

void module_register(void)
{
    plugin_register_config("log_gelf", log_gelf_config);
}
