// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (C) 2016 Florian octo Forster
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Florian octo Forster <octo at collectd.org>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/avltree.h"
#include "libutils/common.h"
#include "libutils/complain.h"
#include "libformat/format.h"

#include <microhttpd.h>

#include <netdb.h>
#include <sys/socket.h>
#include <sys/types.h>

#ifndef EXPORTER_DEFAULT_STALENESS_DELTA
#define EXPORTER_DEFAULT_STALENESS_DELTA TIME_T_TO_CDTIME_T_STATIC(300)
#endif

#define EXPORTER_EXPIRE_INTERVAL TIME_T_TO_CDTIME_T_STATIC(1)

#define ACCESS_DENIED "<html><head><title>Access denied</title></head>"\
                      "<body>Access denied</body></html>"

#define DIGEST_OPAQUE "af845c05130244b1b0204c8fe3f194d7"

#if defined(MHD_VERSION) && MHD_VERSION >= 0x00097002
#define MHD_RESULT enum MHD_Result
#else
#define MHD_RESULT int
#endif

enum {
    AUTH_BASIC,
    AUTH_DIGEST
};

typedef struct exporter_s {
    char *name;
    char *host;
    int port;
    char *private_key;
    char *private_key_pass;
    char *certificate;
    char *tls_priority;
    char *realm;
    char *user;
    char *password;
    int  authmethod;
    cdtime_t staleness_delta;
    cdtime_t last_expire;
    struct MHD_Daemon *httpd;
    format_stream_metric_t format;
    c_avl_tree_t *metrics;
    pthread_mutex_t metrics_lock;
    struct exporter_s *next;
} exporter_t;

static exporter_t *exporter_list;

static int exporter_metric_cmp(void const *a, void const *b)
{
    metric_t const *m_a = (metric_t const *)a;
    metric_t const *m_b = (metric_t const *)b;

    if (m_a->label.num < m_b->label.num)
        return -1;
    else if (m_a->label.num > m_b->label.num)
        return 1;

    for (size_t i = 0; i < m_a->label.num; i++) {
        /* Metrics of the same family can have different label names. */
        int status = strcmp(m_a->label.ptr[i].name, m_b->label.ptr[i].name);
        if (status != 0)
            return status;

        status = strcmp(m_a->label.ptr[i].value, m_b->label.ptr[i].value);
        if (status != 0)
            return status;
    }
    return 0;
}

static MHD_RESULT exporter_auth_fail(exporter_t *exporter, struct MHD_Connection *connection)
{
    struct MHD_Response *res = NULL;

#if defined(MHD_VERSION) && MHD_VERSION >= 0x00090500
    res = MHD_create_response_from_buffer(strlen(ACCESS_DENIED),
                                          (void *)ACCESS_DENIED, MHD_RESPMEM_PERSISTENT);
#else
    res = MHD_create_response_from_data(strlen(ACCESS_DENIED), (void *)ACCESS_DENIED, 0, 1);
#endif
    if (res == NULL) {
        return MHD_NO;
    }

    MHD_RESULT result = 0;
    if (exporter->authmethod == AUTH_BASIC) {
        result = MHD_queue_basic_auth_fail_response(connection, exporter->realm, res);
    } else {
#if defined(MHD_VERSION) && MHD_VERSION >= 0x00096200
        result = MHD_queue_auth_fail_response2(connection, exporter->realm,
                                               DIGEST_OPAQUE, res, MHD_NO, MHD_DIGEST_ALG_AUTO);
#else
        result = MHD_queue_auth_fail_response(connection, exporter->realm,
                                              DIGEST_OPAQUE, res, MHD_NO);
#endif
    }

    MHD_destroy_response(res);
    return result;
}

static bool exporter_auth(exporter_t *exporter, struct MHD_Connection *connection)
{
    if (exporter->authmethod == AUTH_BASIC) {
        char *username = NULL;
        char *password = NULL;

        username = MHD_basic_auth_get_username_password (connection, &password);
        if ((username == NULL) || (password == NULL)) {
            free(username);
            free(password);
            return false;
        }
        if ((strcmp(username, exporter->user) != 0) ||
            (strcmp(password, exporter->password) != 0)) {
            free(username);
            free(password);
            return false;
        }
        free(username);
        free(password);
        return true;
    } else {
        char *username = MHD_digest_auth_get_username(connection);
        if (username == NULL) {
            free(username);
            return false;
        }
        if (strcmp(username, exporter->user) != 0) {
            free(username);
            return false;
        }
        free(username);
        int status = 0;
#if defined(MHD_VERSION) && MHD_VERSION >= 0x00096200
        status = MHD_digest_auth_check2(connection, exporter->realm,
                                        exporter->user, exporter->password,
                                        300, MHD_DIGEST_ALG_AUTO);
#else
        status = MHD_digest_auth_check(connection, exporter->realm,
                                       exporter->user, exporter->password, 300);
#endif
        if ( (status == MHD_INVALID_NONCE) || (status == MHD_NO) )
            return false;
        return true;
    }

    return true;
}

/* Remove the metrics that have not been updated for 'staleness-delta' or for
 * twice their interval, whichever is longer, and the families left empty.
 * Must be called with metrics_lock held. */
static void exporter_expire(exporter_t *exporter, cdtime_t now)
{
    char **to_be_deleted = NULL;
    size_t to_be_deleted_num = 0;

    exporter->last_expire = now;

    char *name;
    metric_family_t *fam;
    c_avl_iterator_t *iter = c_avl_get_iterator(exporter->metrics);
    if (iter == NULL)
        return;
    while (c_avl_iterator_next(iter, (void *)&name, (void *)&fam) == 0) {
        size_t num = 0;
        for (size_t i = 0; i < fam->metric.num; i++) {
            metric_t *m = &fam->metric.ptr[i];

            cdtime_t timeout = exporter->staleness_delta;
            if (timeout < (2 * m->interval))
                timeout = 2 * m->interval;

            if ((m->time < now) && ((now - m->time) > timeout)) {
                metric_reset(m, fam->type);
                continue;
            }

            if (num != i)
                fam->metric.ptr[num] = *m;
            num++;
        }
        fam->metric.num = num;

        if (num == 0)
            strarray_add(&to_be_deleted, &to_be_deleted_num, name);
    }
    c_avl_iterator_destroy(iter);

    for (size_t i = 0; i < to_be_deleted_num; i++) {
        if (c_avl_remove(exporter->metrics, to_be_deleted[i], (void *)&name, (void *)&fam) == 0)
            metric_family_free(fam);
    }

    strarray_free(to_be_deleted, to_be_deleted_num);
}

static int exporter_format_family(format_stream_metric_ctx_t *ctx, metric_family_t const *fam,
                                  cdtime_t staleness_delta)
{
    size_t first = 0;
    while ((first < fam->metric.num) && (fam->metric.ptr[first].interval <= staleness_delta))
        first++;

    if (first == fam->metric.num)
        return format_stream_metric_family(ctx, fam);

    /* Prometheus has a globally configured timeout after which metrics are
     * considered stale. This causes problems when metrics have an interval
     * exceeding that limit. We emulate the behavior of "pushgateway" and *not*
     * send a timestamp value – Prometheus will fill in the current time.
     * The stored time is kept to expire the metric. */
    metric_family_t copy = *fam;
    copy.metric.ptr = calloc(fam->metric.num, sizeof(*copy.metric.ptr));
    if (copy.metric.ptr == NULL)
        return ENOMEM;
    memcpy(copy.metric.ptr, fam->metric.ptr, fam->metric.num * sizeof(*copy.metric.ptr));

    for (size_t i = first; i < copy.metric.num; i++) {
        if (copy.metric.ptr[i].interval > staleness_delta)
            copy.metric.ptr[i].time = 0;
    }

    int status = format_stream_metric_family(ctx, &copy);
    free(copy.metric.ptr);
    return status;
}

static MHD_RESULT http_handler(void *cls, struct MHD_Connection *connection,
                               __attribute__((unused)) const char *url, const char *method,
                               __attribute__((unused)) const char *version,
                               __attribute__((unused)) const char *upload_data,
                               __attribute__((unused)) size_t *upload_data_size,
                               void **connection_state)
{
    exporter_t *exporter = cls;

    if (strcmp(method, MHD_HTTP_METHOD_GET) != 0)
        return MHD_NO;

    /* On the first call for each connection, return without anything further.
     * Apparently not everything has been initialized yet or so; the docs are not
     * very specific on the issue. */
    if (*connection_state == NULL) {
        /* set to a random non-NULL pointer. */
        *connection_state = (void *)42;
        return MHD_YES;
    }

    if (exporter->user != NULL) {
        if (!exporter_auth(exporter, connection))
            return exporter_auth_fail(exporter, connection);
    }

    format_stream_metric_ctx_t ctx = {0};
    strbuf_t buf = STRBUF_CREATE;

    format_stream_metric_begin(&ctx, exporter->format, &buf);

    pthread_mutex_lock(&exporter->metrics_lock);

    exporter_expire(exporter, cdtime());

    char *unused_name;
    metric_family_t *fam;
    c_avl_iterator_t *iter = c_avl_get_iterator(exporter->metrics);
    if (iter != NULL) {
        while (c_avl_iterator_next(iter, (void *)&unused_name, (void *)&fam) == 0) {
            if (fam->metric.num == 0)
                continue;

            exporter_format_family(&ctx, fam, exporter->staleness_delta);
        }
        c_avl_iterator_destroy(iter);
    }
    pthread_mutex_unlock(&exporter->metrics_lock);

    format_stream_metric_end(&ctx);

    if (exporter->format == FORMAT_STREAM_METRIC_OPENMETRICS_TEXT) {
        int status = strbuf_printf(&buf, "# ncollectd/write_exporter %s at %s\n# EOF\n",
                                   PACKAGE_VERSION, plugin_get_hostname());
        if (status != 0)
            PLUGIN_WARNING("Cannot append comment to response.");
    }

    struct MHD_Response *res = NULL;
    void *data = (buf.ptr != NULL) ? (void *)buf.ptr : (void *)"";
#if defined(MHD_VERSION) && MHD_VERSION >= 0x00090500
    res = MHD_create_response_from_buffer(buf.pos, data, MHD_RESPMEM_MUST_COPY);
#else
    res = MHD_create_response_from_data(buf.pos, data, 0, 1);
#endif
    strbuf_destroy(&buf);
    if (res == NULL)
        return MHD_NO;

    const char *content_type = format_stream_metric_content_type(exporter->format);
    if (content_type != NULL) {
        MHD_RESULT status = MHD_add_response_header(res, MHD_HTTP_HEADER_CONTENT_TYPE,
                                                         content_type);
        if (status == MHD_NO)
            PLUGIN_WARNING("Failed to add header content-type to response.");
    }

    MHD_RESULT status = MHD_queue_response(connection, MHD_HTTP_OK, res);

    MHD_destroy_response(res);

    return status;
}

static void exporter_logger(__attribute__((unused)) void *arg, char const *fmt, va_list ap)
{
    char errbuf[1024];
    vsnprintf(errbuf, sizeof(errbuf), fmt, ap);

    PLUGIN_ERROR("%s", errbuf);
}

#if defined(MHD_VERSION) && MHD_VERSION >= 0x00090000
static int exporter_open_socket(exporter_t *exporter, int addrfamily)
{
    char service[NI_MAXSERV];
    ssnprintf(service, sizeof(service), "%hu", exporter->port);

    struct addrinfo *res;
    int status = getaddrinfo(exporter->host, service,
                             &(struct addrinfo){ .ai_flags = AI_PASSIVE | AI_ADDRCONFIG,
                                                 .ai_family = addrfamily,
                                                 .ai_socktype = SOCK_STREAM, }, &res);
    if (status != 0) {
        return -1;
    }

    int fd = -1;
    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        int flags = ai->ai_socktype;
#ifdef SOCK_CLOEXEC
        flags |= SOCK_CLOEXEC;
#endif

        fd = socket(ai->ai_family, flags, 0);
        if (fd == -1)
            continue;

        if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &(int){1}, sizeof(int)) != 0) {
            PLUGIN_WARNING("setsockopt(SO_REUSEADDR) failed: %s", STRERRNO);
            close(fd);
            fd = -1;
            continue;
        }

        if (bind(fd, ai->ai_addr, ai->ai_addrlen) != 0) {
            close(fd);
            fd = -1;
            continue;
        }

        if (listen(fd, /* backlog = */ 16) != 0) {
            close(fd);
            fd = -1;
            continue;
        }

        char str_node[NI_MAXHOST];
        char str_service[NI_MAXSERV];

        getnameinfo(ai->ai_addr, ai->ai_addrlen, str_node, sizeof(str_node),
                    str_service, sizeof(str_service), NI_NUMERICHOST | NI_NUMERICSERV);

        PLUGIN_INFO("Listening on [%s]:%s.", str_node, str_service);
        break;
    }

    freeaddrinfo(res);

    return fd;
}
#endif

static struct MHD_Daemon *exporter_start_daemon(exporter_t *exporter)
{
    unsigned int flags = MHD_USE_DEBUG;
#if defined(MHD_VERSION) && MHD_VERSION >= 0x00095300
    flags |= MHD_USE_INTERNAL_POLLING_THREAD;
#endif

    size_t nops = 0;
    struct MHD_OptionItem ops[8];
    ops[nops++] = (struct MHD_OptionItem){ MHD_OPTION_EXTERNAL_LOGGER,
                                           (intptr_t)exporter_logger, NULL };

#if defined(MHD_VERSION) && MHD_VERSION >= 0x00090000
    int fd = exporter_open_socket(exporter, PF_INET6);
    if (fd == -1)
        fd = exporter_open_socket(exporter, PF_INET);

    if (fd == -1) {
        PLUGIN_ERROR("Opening a listening socket for [%s]:%hu failed.",
                     (exporter->host != NULL) ? exporter->host : "::", exporter->port);
        return NULL;
    }
    ops[nops++] = (struct MHD_OptionItem){ MHD_OPTION_LISTEN_SOCKET, fd, NULL };
#endif

    if (exporter->private_key != NULL) {
        flags |= MHD_USE_SSL;
        ops[nops++] = (struct MHD_OptionItem){ MHD_OPTION_HTTPS_MEM_KEY, 0,
                                               exporter->private_key };
        if (exporter->private_key_pass != NULL) {
#if defined(MHD_VERSION) && MHD_VERSION >= 0x00094000
            ops[nops++] = (struct MHD_OptionItem){ MHD_OPTION_HTTPS_KEY_PASSWORD, 0,
                                                   exporter->private_key_pass };
#else
            PLUGIN_WARNING("This version of libmicrohttpd "
                           "doesn't support MHD_OPTION_HTTPS_KEY_PASSWORD");
#endif
        }
        if (exporter->certificate != NULL)
            ops[nops++] = (struct MHD_OptionItem){ MHD_OPTION_HTTPS_MEM_CERT, 0,
                                                   exporter->certificate };
        if (exporter->tls_priority != NULL)
            ops[nops++] = (struct MHD_OptionItem){ MHD_OPTION_HTTPS_PRIORITIES, 0,
                                                   exporter->tls_priority };
    }

    ops[nops++] = (struct MHD_OptionItem){ MHD_OPTION_END, 0, NULL };

    struct MHD_Daemon *d = MHD_start_daemon(flags, exporter->port, NULL, NULL,
                                            http_handler, exporter,
                                            MHD_OPTION_ARRAY, ops,
                                            MHD_OPTION_END);
    if (d == NULL) {
        PLUGIN_ERROR("MHD_start_daemon() failed.");
        close(fd);
        return NULL;
    }

    return d;
}

static int exporter_write(metric_family_t const *fam, user_data_t *ud)
{
    if ((fam == NULL) || (ud == NULL) || (ud->data == NULL))
        return -1;

    if (fam->metric.num == 0)
        return 0;

    exporter_t *exporter = ud->data;

    pthread_mutex_lock(&exporter->metrics_lock);

    cdtime_t now = cdtime();
    if (now >= (exporter->last_expire + EXPORTER_EXPIRE_INTERVAL))
        exporter_expire(exporter, now);

    metric_family_t *exporter_fam = NULL;
    if (c_avl_get(exporter->metrics, fam->name, (void *)&exporter_fam) != 0) {
        exporter_fam = metric_family_clone(fam);
        if (exporter_fam == NULL) {
            PLUGIN_ERROR("Clone metric '%s' failed.", fam->name);
            pthread_mutex_unlock(&exporter->metrics_lock);
            return -1;
        }
        /* Sort the metrics so that lookup is fast. */
        if (exporter_fam->metric.num > 1)
            qsort(exporter_fam->metric.ptr, exporter_fam->metric.num,
                  sizeof(*exporter_fam->metric.ptr), exporter_metric_cmp);

        int status = c_avl_insert(exporter->metrics, exporter_fam->name, exporter_fam);
        if (status != 0) {
            PLUGIN_ERROR("Adding '%s' failed.", exporter_fam->name);
            metric_family_free(exporter_fam);
            pthread_mutex_unlock(&exporter->metrics_lock);
            return -1;
        }

        pthread_mutex_unlock(&exporter->metrics_lock);
        return 0;
    }

    for (size_t i = 0; i < fam->metric.num; i++) {
        metric_t const *m = &fam->metric.ptr[i];

        metric_t *mmatch = NULL;
        if (exporter_fam->metric.num > 0)
            mmatch = bsearch(m, exporter_fam->metric.ptr, exporter_fam->metric.num,
                             sizeof(*exporter_fam->metric.ptr), exporter_metric_cmp);
        if (mmatch == NULL) {
            int status = metric_family_metric_append(exporter_fam, *m);
            if (status != 0) {
                PLUGIN_ERROR("Failed to append metric to '%s'.", fam->name);
                continue;
            }
            /* Sort the metrics so that lookup is fast. */
            if (exporter_fam->metric.num > 1)
                qsort(exporter_fam->metric.ptr, exporter_fam->metric.num,
                      sizeof(*exporter_fam->metric.ptr), exporter_metric_cmp);
            continue;
        }

        value_t value = {0};
        int status = metric_value_clone(&value, m->value, exporter_fam->type);
        if (status != 0) {
            PLUGIN_ERROR("Failed to copy a value of metric '%s'.", fam->name);
            continue;
        }
        /* Free the previous value before replacing it. */
        metric_reset(&(metric_t){ .value = mmatch->value }, exporter_fam->type);
        mmatch->value = value;

        if (m->interval > exporter->staleness_delta) {
            static c_complain_t long_metric = C_COMPLAIN_INIT_STATIC;
            c_complain(LOG_NOTICE, &long_metric,
                                 "You have metrics with an interval exceeding "
                                 "'staleness-delta' setting (%.3fs). This is "
                                 "suboptimal, please check the ncollectd.conf(5) manual page to "
                                 "understand what's going on.",
                                 CDTIME_T_TO_DOUBLE(exporter->staleness_delta));
        }

        mmatch->time = m->time;
        mmatch->interval = m->interval;
    }

    pthread_mutex_unlock(&exporter->metrics_lock);
    return 0;
}

static void exporter_free(void *arg)
{
    if (arg == NULL)
        return;
    exporter_t *exporter = arg;

    if (exporter->httpd != NULL) {
        MHD_stop_daemon(exporter->httpd);
        exporter->httpd = NULL;
    }

    pthread_mutex_lock(&exporter->metrics_lock);
    if (exporter->metrics != NULL) {
        char *name;
        metric_family_t *exporter_fam;
        while (c_avl_pick(exporter->metrics, (void *)&name, (void *)&exporter_fam) == 0) {
            assert(name == exporter_fam->name);
            name = NULL;
            metric_family_free(exporter_fam);
        }
        c_avl_destroy(exporter->metrics);
        exporter->metrics = NULL;
    }
    pthread_mutex_unlock(&exporter->metrics_lock);
    pthread_mutex_destroy(&exporter->metrics_lock);

    free(exporter->name);
    free(exporter->host);
    free(exporter->private_key);
    free(exporter->private_key_pass);
    free(exporter->certificate);
    free(exporter->tls_priority);
    free(exporter->realm);
    free(exporter->user);
    free(exporter->password);
    free(exporter);
}

static int exporter_config_instance(config_item_t *ci)
{
    char *name = NULL;
    int status = cf_util_get_string(ci, &name);
    if (status != 0) {
        return status;
    }
    assert(name != NULL);

    exporter_t *exporter = calloc(1, sizeof(*exporter));
    if (exporter == NULL) {
        free(name);
        PLUGIN_ERROR("calloc failed");
        return -1;
    }

    /* exporter_free() locks and destroys the mutex. */
    pthread_mutex_init(&exporter->metrics_lock, NULL);

    exporter->name = name;
    exporter->port = 9103;
    exporter->format = FORMAT_STREAM_METRIC_OPENMETRICS_TEXT;
    exporter->authmethod = AUTH_BASIC;
    exporter->staleness_delta = EXPORTER_DEFAULT_STALENESS_DELTA;

    exporter->realm = strdup(PACKAGE_NAME);
    if (exporter->realm == NULL) {
        exporter_free(exporter);
        PLUGIN_ERROR("strdup failed");
        return -1;
    }

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("host", child->key) == 0) {
#if defined(MHD_VERSION) && MHD_VERSION >= 0x00090000
            status = cf_util_get_string(child, &exporter->host);
#else
            PLUGIN_ERROR("Option 'host' not supported. "
                         "Please upgrade libmicrohttpd to at least 0.9.0");
            exporter_free(exporter);
            return -1;
#endif
        } else if (strcasecmp("port", child->key) == 0) {
            status = cf_util_get_port_number(child, &exporter->port);
        } else if (strcasecmp("staleness-delta", child->key) == 0) {
            status = cf_util_get_cdtime(child, &exporter->staleness_delta);
        } else if (strcasecmp("private-key", child->key) == 0) {
            status = cf_util_get_string_file(child, &exporter->private_key);
        } else if (strcasecmp("private-key-password", child->key) == 0) {
            status = cf_util_get_string(child, &exporter->private_key_pass);
        } else if (strcasecmp("certificate", child->key) == 0) {
            status = cf_util_get_string_file(child, &exporter->certificate);
        } else if (strcasecmp("tls-priority", child->key) == 0) {
            status = cf_util_get_string(child, &exporter->tls_priority);
        } else if (strcasecmp("auth-method", child->key) == 0) {
            char *auth_method = NULL;
            status = cf_util_get_string(child, &auth_method);
            if (status == 0) {
                if (strcasecmp("basic", auth_method) == 0) {
                    free(auth_method);
                    exporter->authmethod = AUTH_BASIC;
                } else if (strcasecmp("digest", auth_method) == 0) {
                    free(auth_method);
                    exporter->authmethod = AUTH_DIGEST;
                } else {
                    free(auth_method);
                    exporter_free(exporter);
                    PLUGIN_ERROR("Invalid AuthMethod, must be 'basic' or 'digest'.");
                    return -1;
                }
            }
        } else if (strcasecmp("user", child->key) == 0) {
            status = cf_util_get_string(child, &exporter->user);
        } else if (strcasecmp("user-env", child->key) == 0) {
            status = cf_util_get_string_env(child, &exporter->user);
        } else if (strcasecmp("password", child->key) == 0) {
            status = cf_util_get_string(child, &exporter->password);
        } else if (strcasecmp("password-env", child->key) == 0) {
            status = cf_util_get_string_env(child, &exporter->password);
        } else if (strcasecmp("realm", child->key) == 0) {
            status = cf_util_get_string(child, &exporter->realm);
        } else if ((strcasecmp("format-metric", child->key) == 0) ||
                   (strcasecmp("format", child->key) == 0)) {
            status = config_format_stream_metric(child, &exporter->format);
        } else {
            PLUGIN_WARNING("Ignoring unknown configuration option '%s'.", child->key);
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0) {
        exporter_free(exporter);
        return -1;
    }

    if ((exporter->private_key == NULL) && (exporter->certificate !=NULL)) {
        exporter_free(exporter);
        PLUGIN_ERROR("Missing 'private-key' option");
        return -1;
    }

    if ((exporter->private_key != NULL) && (exporter->certificate ==NULL)) {
        exporter_free(exporter);
        PLUGIN_ERROR("Missing 'certificate' option");
        return -1;
    }

    if ((exporter->user != NULL) && (exporter->password == NULL)) {
        exporter_free(exporter);
        PLUGIN_ERROR("Missing 'password' option");
        return -1;
    }

    if ((exporter->user == NULL) && (exporter->password != NULL)) {
        exporter_free(exporter);
        PLUGIN_ERROR("Missing 'user' option");
        return -1;
    }


    exporter->metrics = c_avl_create((int (*)(const void *, const void *))strcmp);
    if (exporter->metrics == NULL) {
        exporter_free(exporter);
        PLUGIN_ERROR("c_avl_create() failed.");
        return -1;
    }

    /* The HTTP daemon is started from the init callback: its thread would not
     * survive the fork() done when daemonizing after the configuration. */
    status = plugin_register_write("write_exporter",  exporter->name, exporter_write, NULL, 0, 0,
                                   &(user_data_t){ .data = exporter, .free_func = exporter_free });
    if (status != 0) {
        PLUGIN_ERROR("Failed to register the write callback.");
        return -1;
    }

    exporter->next = exporter_list;
    exporter_list = exporter;

    return 0;
}

static int exporter_init(void)
{
    int ret = 0;

    while (exporter_list != NULL) {
        exporter_t *exporter = exporter_list;
        exporter_list = exporter->next;
        exporter->next = NULL;

        exporter->httpd = exporter_start_daemon(exporter);
        if (exporter->httpd == NULL) {
            PLUGIN_ERROR("Failed to start the HTTP server of instance '%s'.", exporter->name);
            ret = -1;

            strbuf_t buf = STRBUF_CREATE;
            /* This frees the exporter. */
            if (strbuf_printf(&buf, "write_exporter/%s", exporter->name) == 0)
                plugin_unregister_write(buf.ptr);
            strbuf_destroy(&buf);
            continue;
        }

        PLUGIN_DEBUG("Successfully started microhttpd %s", MHD_get_version());
    }

    return ret;
}

static int exporter_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("instance", child->key) == 0) {
            status = exporter_config_instance(child);
        } else {
            PLUGIN_WARNING("The configuration option '%s' is not allowed here.", child->key);
            status = -1;
        }

        if (status != 0)
            return -1;
    }

    return 0;
}

void module_register(void)
{
    plugin_register_config("write_exporter", exporter_config);
    plugin_register_init("write_exporter", exporter_init);
}
