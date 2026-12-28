// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (C) 2014 Marc Falzon
// SPDX-FileCopyrightText: Copyright (C) 2014,2015 Florian octo Forster
// SPDX-FileContributor: Marc Falzon <marc at baha dot mu>
// SPDX-FileContributor: Florian octo Forster <octo at collectd.org>
// SPDX-FileContributor: Jan-Piet Mens <jpmens at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/complain.h"
#include "libformat/format.h"

#include <limits.h>
#include <mosquitto.h>

#define MQTT_DEFAULT_HOST "localhost"
#define MQTT_DEFAULT_PORT 1883
#ifndef MQTT_KEEPALIVE
#define MQTT_KEEPALIVE 60
#endif
#ifndef SSL_VERIFY_PEER
#define SSL_VERIFY_PEER 1
#endif

typedef struct {
    char *name;

    struct mosquitto *mosq;
    bool connected;

    char *host;
    int port;
    char *topic;

    char *client_id;
    char *username;
    char *password;
    int qos;
    char *cacertificatefile;
    char *certificatefile;
    char *certificatekeyfile;
    char *tlsprotocol;
    char *ciphersuite;

    /* For publishing */
    bool store_rates;
    bool retain;

    format_stream_metric_t format_metric;
    format_notification_t format_notification;

    c_complain_t complaint_cantpublish;
} mqtt_client_conf_t;

#if LIBMOSQUITTO_MAJOR == 0
static char const *mosquitto_strerror(int code) {
    switch (code) {
    case MOSQ_ERR_SUCCESS:
        return "MOSQ_ERR_SUCCESS";
    case MOSQ_ERR_NOMEM:
        return "MOSQ_ERR_NOMEM";
    case MOSQ_ERR_PROTOCOL:
        return "MOSQ_ERR_PROTOCOL";
    case MOSQ_ERR_INVAL:
        return "MOSQ_ERR_INVAL";
    case MOSQ_ERR_NO_CONN:
        return "MOSQ_ERR_NO_CONN";
    case MOSQ_ERR_CONN_REFUSED:
        return "MOSQ_ERR_CONN_REFUSED";
    case MOSQ_ERR_NOT_FOUND:
        return "MOSQ_ERR_NOT_FOUND";
    case MOSQ_ERR_CONN_LOST:
        return "MOSQ_ERR_CONN_LOST";
    case MOSQ_ERR_SSL:
        return "MOSQ_ERR_SSL";
    case MOSQ_ERR_PAYLOAD_SIZE:
        return "MOSQ_ERR_PAYLOAD_SIZE";
    case MOSQ_ERR_NOT_SUPPORTED:
        return "MOSQ_ERR_NOT_SUPPORTED";
    case MOSQ_ERR_AUTH:
        return "MOSQ_ERR_AUTH";
    case MOSQ_ERR_ACL_DENIED:
        return "MOSQ_ERR_ACL_DENIED";
    case MOSQ_ERR_UNKNOWN:
        return "MOSQ_ERR_UNKNOWN";
    case MOSQ_ERR_ERRNO:
        return "MOSQ_ERR_ERRNO";
    }

    return "UNKNOWN ERROR CODE";
}
#else
/* provided by libmosquitto */
#endif

static void mqtt_free(void *arg)
{
    mqtt_client_conf_t *conf = arg;

    if (conf == NULL)
        return;

    if (conf->mosq != NULL) {
        if (conf->connected) {
#if LIBMOSQUITTO_MAJOR == 0
            (void)mosquitto_loop(conf->mosq, /* timeout = */ 100 /* ms */);
#else
            (void)mosquitto_loop(conf->mosq, /* timeout[ms] = */ 100, /* max_packets = */ 100);
#endif
            (void)mosquitto_disconnect(conf->mosq);
#if LIBMOSQUITTO_MAJOR == 0
            (void)mosquitto_loop(conf->mosq, /* timeout = */ 100 /* ms */);
#else
            (void)mosquitto_loop(conf->mosq, /* timeout[ms] = */ 100, /* max_packets = */ 100);
#endif
        }
        conf->connected = false;
        mosquitto_destroy(conf->mosq);
    }

    free(conf->host);
    free(conf->username);
    free(conf->topic);
    free(conf->password);
    free(conf->client_id);
    free(conf->name);
    free(conf->cacertificatefile);
    free(conf->certificatefile);
    free(conf->certificatekeyfile);
    free(conf->tlsprotocol);
    free(conf->ciphersuite);
    free(conf);
}

static int mqtt_reconnect(mqtt_client_conf_t *conf)
{
    int status;

    if (conf->connected)
        return 0;

    status = mosquitto_reconnect(conf->mosq);
    if (status != MOSQ_ERR_SUCCESS) {
        PLUGIN_ERROR("mosquitto_reconnect failed: %s",
                    (status == MOSQ_ERR_ERRNO) ? STRERRNO : mosquitto_strerror(status));
        return -1;
    }

    conf->connected = true;

    c_release(LOG_INFO, &conf->complaint_cantpublish,
                        "mqtt plugin: successfully reconnected to broker \"%s:%d\"",
                        conf->host, conf->port);

    return 0;
}

static int mqtt_connect(mqtt_client_conf_t *conf)
{
    char const *client_id;
    char client_id_buf[256];
    int status;

    if (conf->mosq != NULL)
        return mqtt_reconnect(conf);

    if (conf->client_id) {
        client_id = conf->client_id;
    } else {
        /* The client id must be unique in the broker: use the hostname and
         * the instance name. */
        ssnprintf(client_id_buf, sizeof(client_id_buf), "%s-%s",
                  plugin_get_hostname(), conf->name);
        client_id = client_id_buf;
    }

#if LIBMOSQUITTO_MAJOR == 0
    conf->mosq = mosquitto_new(client_id, /* user data = */ conf);
#else
    conf->mosq = mosquitto_new(client_id, true, /* user data = */ conf);
#endif
    if (conf->mosq == NULL) {
        PLUGIN_ERROR("mosquitto_new failed");
        return -1;
    }

#if LIBMOSQUITTO_MAJOR != 0
    if (conf->cacertificatefile) {
        status = mosquitto_tls_set(conf->mosq, conf->cacertificatefile, NULL,
                                               conf->certificatefile, conf->certificatekeyfile,
                                               /* pw_callback */ NULL);
        if (status != MOSQ_ERR_SUCCESS) {
            PLUGIN_ERROR("cannot mosquitto_tls_set: %s",
                        mosquitto_strerror(status));
            mosquitto_destroy(conf->mosq);
            conf->mosq = NULL;
            return -1;
        }

        status = mosquitto_tls_opts_set(conf->mosq, SSL_VERIFY_PEER,
                                        conf->tlsprotocol, conf->ciphersuite);
        if (status != MOSQ_ERR_SUCCESS) {
            PLUGIN_ERROR("cannot mosquitto_tls_opts_set: %s", mosquitto_strerror(status));
            mosquitto_destroy(conf->mosq);
            conf->mosq = NULL;
            return -1;
        }

        status = mosquitto_tls_insecure_set(conf->mosq, false);
        if (status != MOSQ_ERR_SUCCESS) {
            PLUGIN_ERROR("cannot mosquitto_tls_insecure_set: %s", mosquitto_strerror(status));
            mosquitto_destroy(conf->mosq);
            conf->mosq = NULL;
            return -1;
        }
    }
#endif

    if (conf->username != NULL) {
        status = mosquitto_username_pw_set(conf->mosq, conf->username, conf->password);
        if (status != MOSQ_ERR_SUCCESS) {
            PLUGIN_ERROR("mosquitto_username_pw_set failed: %s",
                        (status == MOSQ_ERR_ERRNO) ? STRERRNO : mosquitto_strerror(status));
            mosquitto_destroy(conf->mosq);
            conf->mosq = NULL;
            return -1;
        }
    }

#if LIBMOSQUITTO_MAJOR == 0
    status = mosquitto_connect(conf->mosq, conf->host, conf->port,
                               MQTT_KEEPALIVE, /* clean session */ true);
#else
    status = mosquitto_connect(conf->mosq, conf->host, conf->port, MQTT_KEEPALIVE);
#endif
    if (status != MOSQ_ERR_SUCCESS) {
        PLUGIN_ERROR("mosquitto_connect failed: %s",
                    (status == MOSQ_ERR_ERRNO) ? STRERRNO : mosquitto_strerror(status));
        mosquitto_destroy(conf->mosq);
        conf->mosq = NULL;
        return -1;
    }

    conf->connected = true;
    return 0;
}

static int publish(mqtt_client_conf_t *conf, void const *payload, size_t payload_len)
{
    if ((payload == NULL) || (payload_len == 0))
        return 0;

#if LIBMOSQUITTO_MAJOR == 0
    if (payload_len > UINT32_MAX) {
        PLUGIN_ERROR("payload length %zu exceeds maximum supported size.", payload_len);
        return -1;
    }
#else
    if (payload_len > INT_MAX) {
        PLUGIN_ERROR("payload length %zu exceeds maximum supported size.", payload_len);
        return -1;
    }
#endif

    int status = mqtt_connect(conf);
    if (status != 0) {
        PLUGIN_ERROR("unable to reconnect to broker");
        return status;
    }

    status = mosquitto_publish(conf->mosq, /* message_id */ NULL, conf->topic,
#if LIBMOSQUITTO_MAJOR == 0
                               (uint32_t)payload_len, payload,
#else
                               (int)payload_len, payload,
#endif
                               conf->qos, conf->retain);
    if (status != MOSQ_ERR_SUCCESS) {
        c_complain(LOG_ERR, &conf->complaint_cantpublish,
                             "write_mqtt plugin: mosquitto_publish failed: %s",
                             (status == MOSQ_ERR_ERRNO) ? STRERRNO
                             : mosquitto_strerror(status));
        /* These errors are not related to the connection. */
        if ((status == MOSQ_ERR_INVAL) || (status == MOSQ_ERR_PAYLOAD_SIZE))
            return -1;
        /* Mark our connection "down" regardless of the error as a safety
         * measure; we will try to reconnect the next time we have to publish a
         * message */
        conf->connected = false;
        mosquitto_disconnect(conf->mosq);
        return -1;
    }

    /* Do not wait for network activity: with QoS 0 the broker does not answer
     * and a non zero timeout would block the write thread on every publish. */
#if LIBMOSQUITTO_MAJOR == 0
    status = mosquitto_loop(conf->mosq, /* timeout = */ 0 /* ms */);
#else
    status = mosquitto_loop(conf->mosq, /* timeout[ms] = */ 0,
                                        /* max_packets = */ 1);
#endif

    if (status != MOSQ_ERR_SUCCESS) {
        c_complain(LOG_ERR, &conf->complaint_cantpublish,
                            "mqtt plugin: mosquitto_loop failed: %s",
                             (status == MOSQ_ERR_ERRNO) ? STRERRNO
                                                        : mosquitto_strerror(status));
        /* Mark our connection "down" regardless of the error as a safety
         * measure; we will try to reconnect the next time we have to publish a
         * message */
        conf->connected = 0;
        mosquitto_disconnect(conf->mosq);
        return -1;
    }

    return 0;
}

static int mqtt_flush(__attribute__((unused)) cdtime_t timeout, user_data_t *user_data)
{
    if ((user_data == NULL) || (user_data->data == NULL))
        return EINVAL;

    mqtt_client_conf_t *conf = user_data->data;
    if ((conf->mosq == NULL) || !conf->connected)
        return 0;

#if LIBMOSQUITTO_MAJOR == 0
    int status = mosquitto_loop(conf->mosq, /* timeout = */ 0 /* ms */);
#else
    int status = mosquitto_loop(conf->mosq, /* timeout[ms] = */ 0,
                                            /* max_packets = */ 100);
#endif
    if (status != MOSQ_ERR_SUCCESS) {
        c_complain(LOG_ERR, &conf->complaint_cantpublish,
                   "write_mqtt plugin: mosquitto_loop failed: %s",
                   (status == MOSQ_ERR_ERRNO) ? STRERRNO : mosquitto_strerror(status));
        conf->connected = false;
        mosquitto_disconnect(conf->mosq);
        return -1;
    }

    return 0;
}

static int mqtt_notify(notification_t const *n, user_data_t *user_data)
{
    if ((n == NULL) || (user_data == NULL) || (user_data->data == NULL))
        return EINVAL;

    mqtt_client_conf_t *conf = user_data->data;

    strbuf_t buf = STRBUF_CREATE;
    int status = format_notification(conf->format_notification, &buf, n);
    if (status != 0) {
        PLUGIN_ERROR("format notification failed.");
        strbuf_destroy(&buf);
        return status;
    }
    size_t size = strbuf_len(&buf);
    if (size == 0) {
        strbuf_destroy(&buf);
        return 0;
    }

    status = publish(conf, buf.ptr, size);

    strbuf_destroy(&buf);
    return status;
}

static int mqtt_write(metric_family_t const *fam, user_data_t *user_data)
{
    if ((fam == NULL) || (user_data == NULL) || (user_data->data == NULL))
        return EINVAL;

    if (fam->metric.num == 0)
        return 0;

    mqtt_client_conf_t *conf = user_data->data;

    strbuf_t buf = STRBUF_CREATE;
    format_stream_metric_ctx_t ctx = {0};

    int status = format_stream_metric_begin(&ctx, conf->format_metric, &buf);
    status |= format_stream_metric_family(&ctx, fam);
    status |= format_stream_metric_end(&ctx);
    if (status != 0) {
        PLUGIN_ERROR("format metric failed.");
        strbuf_destroy(&buf);
        return status;
    }
    size_t size = strbuf_len(&buf);
    if (size == 0) {
        strbuf_destroy(&buf);
        return 0;
    }

    status = publish(conf, buf.ptr, size);

    strbuf_destroy(&buf);
    return status;
}

static int mqtt_config_instance(config_item_t *ci)
{
    mqtt_client_conf_t *conf = calloc(1, sizeof(*conf));
    if (conf == NULL) {
        PLUGIN_ERROR("calloc failed.");
        return -1;
    }

    int status = cf_util_get_string(ci, &conf->name);
    if (status != 0) {
        mqtt_free(conf);
        return status;
    }

    conf->host = strdup(MQTT_DEFAULT_HOST);
    if (conf->host == NULL) {
        PLUGIN_ERROR("strdup failed.");
        mqtt_free(conf);
        return -1;
    }
    conf->port = MQTT_DEFAULT_PORT;
    conf->client_id = NULL;
    conf->qos = 0;
    conf->store_rates = true;
    conf->format_metric = FORMAT_STREAM_METRIC_OPENMETRICS_TEXT;
    conf->format_notification = FORMAT_NOTIFICATION_JSON;
    C_COMPLAIN_INIT(&conf->complaint_cantpublish);

    cf_send_t send = SEND_METRICS;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("host", child->key) == 0) {
            status = cf_util_get_string(child, &conf->host);
        } else if (strcasecmp("port", child->key) == 0) {
            status = cf_util_get_port_number(child, &conf->port);
        } else if (strcasecmp("topic", child->key) == 0) {
            status = cf_util_get_string(child, &conf->topic);
        } else if (strcasecmp("client-id", child->key) == 0) {
            status = cf_util_get_string(child, &conf->client_id);
        } else if (strcasecmp("user", child->key) == 0) {
            status = cf_util_get_string(child, &conf->username);
        } else if (strcasecmp("user-env", child->key) == 0) {
            status = cf_util_get_string_env(child, &conf->username);
        } else if (strcasecmp("password", child->key) == 0) {
            status = cf_util_get_string(child, &conf->password);
        } else if (strcasecmp("password-env", child->key) == 0) {
            status = cf_util_get_string_env(child, &conf->password);
        } else if (strcasecmp("qos", child->key) == 0) {
            int tmp = -1;
            status = cf_util_get_int(child, &tmp);
            if ((status != 0) || (tmp < 0) || (tmp > 2)) {
                PLUGIN_ERROR("Not a valid QoS setting.");
                status = -1;
            } else {
                conf->qos = tmp;
            }
        } else if (strcasecmp("store-rates", child->key) == 0) {
            /* Ignored, kept for backward compatibility. */
            status = cf_util_get_boolean(child, &conf->store_rates);
        } else if (strcasecmp("retain", child->key) == 0) {
            status = cf_util_get_boolean(child, &conf->retain);
        } else if (strcasecmp("ca-cert", child->key) == 0) {
            status = cf_util_get_string(child, &conf->cacertificatefile);
        } else if (strcasecmp("certificate-file", child->key) == 0) {
            status = cf_util_get_string(child, &conf->certificatefile);
        } else if (strcasecmp("certificate-key-file", child->key) == 0) {
            status = cf_util_get_string(child, &conf->certificatekeyfile);
        } else if (strcasecmp("tls-protocol", child->key) == 0) {
            status = cf_util_get_string(child, &conf->tlsprotocol);
        } else if (strcasecmp("cipher-suite", child->key) == 0) {
            status = cf_util_get_string(child, &conf->ciphersuite);
        } else if (strcasecmp("format-metric", child->key) == 0) {
            status = config_format_stream_metric(child, &conf->format_metric);
        } else if (strcasecmp("format-notification", child->key) == 0) {
            status = config_format_notification(child, &conf->format_notification);
        } else if (strcasecmp("write", child->key) == 0) {
            status = cf_uti_get_send(child, &send);
        } else {
            PLUGIN_ERROR("Option '%s' in %s:%d is not allowed.",
                         child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0) {
        mqtt_free(conf);
        return -1;
    }

    if ((conf->password != NULL) && (conf->username == NULL))
        PLUGIN_WARNING("The 'password' option is ignored without the 'user' option.");

    if ((conf->cacertificatefile == NULL) &&
        ((conf->certificatefile != NULL) || (conf->certificatekeyfile != NULL) ||
         (conf->tlsprotocol != NULL) || (conf->ciphersuite != NULL))) {
        PLUGIN_ERROR("TLS options ('certificate-file', 'certificate-key-file', 'tls-protocol', "
                     "'cipher-suite') require 'ca-cert' to be set.");
        mqtt_free(conf);
        return -1;
    }

    if (conf->topic == NULL) {
        PLUGIN_ERROR("Missing topic key.");
        mqtt_free(conf);
        return -1;
    }

#if (LIBMOSQUITTO_MAJOR > 1) || ((LIBMOSQUITTO_MAJOR == 1) && (LIBMOSQUITTO_MINOR >= 4))
    if (mosquitto_pub_topic_check(conf->topic) != MOSQ_ERR_SUCCESS) {
        PLUGIN_ERROR("Invalid topic '%s': it must not be empty or contain wildcards.",
                     conf->topic);
        mqtt_free(conf);
        return -1;
    }
#endif

    user_data_t user_data = (user_data_t){ .data = conf, .free_func = mqtt_free };

    if (send == SEND_NOTIFICATIONS)
        return plugin_register_notification("write_mqtt", conf->name, mqtt_notify, &user_data);

    return plugin_register_write("write_mqtt", conf->name, mqtt_write, mqtt_flush, 0, 0,
                                 &user_data);
}

static int mqtt_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("instance", child->key) == 0) {
            status = mqtt_config_instance(child);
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

static int mqtt_init(void)
{
    mosquitto_lib_init();
    return 0;
}

/* The instances are freed when the writers and notifiers are unregistered,
 * before the shutdown callbacks are called. */
static int mqtt_shutdown(void)
{
    mosquitto_lib_cleanup();
    return 0;
}

void module_register(void)
{
    plugin_register_config("write_mqtt", mqtt_config);
    plugin_register_init("write_mqtt", mqtt_init);
    plugin_register_shutdown("write_mqtt", mqtt_shutdown);
}
