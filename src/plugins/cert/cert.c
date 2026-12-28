// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/itoa.h"
#include "libutils/socket.h"

#ifdef HAVE_NETDB_H
#include <netdb.h>
#endif
#ifdef HAVE_NETINET_IN_H
#include <netinet/in.h>
#endif
#ifdef HAVE_ARPA_INET_H
#include <arpa/inet.h>
#endif

#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <openssl/bn.h>
#include <openssl/asn1.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>
#include <openssl/pem.h>
#include <openssl/bio.h>
#include <openssl/err.h>

enum {
    FAM_CERT_EXPIRE_NOT_AFTER_SECONDS,
    FAM_CERT_EXPIRE_NOT_BEFORE_SECONDS,
    FAM_CERT_MAX,
};

static metric_family_t fams[FAM_CERT_MAX] = {
    [FAM_CERT_EXPIRE_NOT_AFTER_SECONDS] = {
        .name = "cert_expire_not_after_seconds",
        .type = METRIC_TYPE_GAUGE,
        .help = "The date after which a peer certificate expires.",
    },
    [FAM_CERT_EXPIRE_NOT_BEFORE_SECONDS] = {
        .name = "cert_expire_not_before_seconds",
        .type = METRIC_TYPE_GAUGE,
        .help = "The date before which a peer certificate is not valid.",
    },
};

typedef struct cert_cb {
    char *instance;
    char *host;
    int port;
    char *server_name;
    cdtime_t timeout;
    label_set_t labels;
    plugin_filter_t *filter;
    metric_family_t fams[FAM_CERT_MAX];
} cert_cb_t;

static double ASN1_timestamp(const ASN1_TIME *s)
{
    time_t t = 0;
    struct tm tm = {0};
    if (ASN1_TIME_to_tm(s, &tm) != 1)
        return NAN;
#ifdef HAVE_TIMEGM
    t = timegm(&tm);
    if (t == ((time_t)-1))
        return NAN;
#else
    t = mktime(&tm);
    if (t == ((time_t)-1))
        return NAN;
    /* mktime assumes that tm is local time. Luckily, it also sets timezone to
     * the offset used for the conversion, and we undo the conversion to convert
     * back to UTC. */
    t = t - timezone;
#endif
    return t;
}

static void cert_free(void *data)
{
    cert_cb_t *cert_cb = data;

    if (cert_cb == NULL)
        return;

    free(cert_cb->instance);
    free(cert_cb->host);
    free(cert_cb->server_name);

    label_set_reset(&cert_cb->labels);
    plugin_filter_free(cert_cb->filter);

    free(cert_cb);
}

/* The OpenSSL error queue can be empty (e.g. on a timeout or a connection
 * reset) and then ERR_reason_error_string() returns NULL. */
static const char *cert_ssl_error(void)
{
    const char *reason = ERR_reason_error_string(ERR_get_error());
    return (reason != NULL) ? reason : "unknown error";
}

static int cert_read(user_data_t *user_data)
{
    SSL_CTX *ctx = NULL;
    int fd = -1;
    SSL *ssl = NULL;
    X509 *cert = NULL;
    char *subj = NULL;
    char *issuer = NULL;
    BIGNUM *bn = NULL;
    char *serial = NULL;
    int ret = -1;

    cert_cb_t *cert_cb = user_data->data;
    if (cert_cb == NULL)
        return  -1;

    const SSL_METHOD *method = SSLv23_client_method();
    ctx = SSL_CTX_new(method);
    if (ctx == NULL) {
        PLUGIN_ERROR("Unable to create a new SSL context structure.");
        return -1;
    }

    SSL_CTX_set_options(ctx, SSL_OP_NO_SSLv2);

    ssl = SSL_new(ctx);
    if (ssl == NULL) {
        PLUGIN_ERROR("Error: Could not create a SSL structure.");
        goto error;
    }

    if (cert_cb->server_name != NULL)
        SSL_set_tlsext_host_name(ssl, cert_cb->server_name);

    cdtime_t deadline = (cert_cb->timeout > 0) ? (cdtime() + cert_cb->timeout) : 0;
    fd = socket_poll_connect_tcp(AF_UNSPEC, cert_cb->host, cert_cb->port, 0, 0, deadline);
    if (fd < 0)
        goto error;

    int flags = fcntl(fd, F_GETFL, 0);
    if ((flags < 0) || (fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) < 0)) {
        PLUGIN_ERROR("Failed to clear O_NONBLOCK on socket: %s", STRERRNO);
        goto error;
    }

    if (cert_cb->timeout > 0) {
        cdtime_t now = cdtime();
        if (now >= deadline) {
            PLUGIN_ERROR("Timeout connecting to '%s':%d.", cert_cb->host, cert_cb->port);
            goto error;
        }
        cdtime_t remaining = deadline - now;
        if (remaining < MS_TO_CDTIME_T(1))
            remaining = MS_TO_CDTIME_T(1);

        struct timeval tv = CDTIME_T_TO_TIMEVAL(remaining);
        int status = setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (char *)&tv, sizeof(tv));
        if (status < 0) {
            PLUGIN_WARNING("Error setting recv timeout to %g: %s",
                           CDTIME_T_TO_DOUBLE(remaining), STRERRNO);
            goto error;
        }

        tv = CDTIME_T_TO_TIMEVAL(remaining);
        status = setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (char *)&tv, sizeof(tv));
        if (status < 0) {
            PLUGIN_WARNING("Error setting send timeout to %g: %s",
                           CDTIME_T_TO_DOUBLE(remaining), STRERRNO);
            goto error;
        }
    }

    SSL_set_fd(ssl, fd);
    ERR_clear_error();
    if (SSL_connect(ssl) != 1) {
        PLUGIN_ERROR("Error: Could not build a SSL session: %s",
                     cert_ssl_error());
        goto error;
    }

    ERR_clear_error();
    cert = SSL_get_peer_certificate(ssl);
    if (cert == NULL) {
        PLUGIN_ERROR("Error: Could not get a certificate: %s",
                     cert_ssl_error());
        goto error;
    }

    subj = X509_NAME_oneline(X509_get_subject_name(cert), NULL, 0);
    issuer = X509_NAME_oneline(X509_get_issuer_name(cert), NULL, 0);

    ASN1_INTEGER *serialnum = X509_get_serialNumber(cert);
    bn = ASN1_INTEGER_to_BN(serialnum, NULL);
    if (bn == NULL) {
        PLUGIN_ERROR("Unable to convert ASN1INTEGER to BN.");
        goto error;
    }

    serial = BN_bn2dec(bn);
    if (serial == NULL) {
        PLUGIN_ERROR("Unable to convert BN to decimal string.");
        goto error;
    }

    char port[ITOA_MAX];
    itoa(cert_cb->port, port);

    ASN1_TIME *not_after = X509_get_notAfter(cert);
    if (not_after != NULL) {
        double ts = ASN1_timestamp(not_after);
        if (!isnan(ts)) {
            metric_family_append(&cert_cb->fams[FAM_CERT_EXPIRE_NOT_AFTER_SECONDS],
                                 VALUE_GAUGE(ts), &cert_cb->labels,
                                 &LABEL_PAIR_CONST("host", cert_cb->host),
                                 &LABEL_PAIR_CONST("port", port),
                                 &LABEL_PAIR_CONST("servername", cert_cb->server_name),
                                 &LABEL_PAIR_CONST("subject", subj),
                                 &LABEL_PAIR_CONST("issuer", issuer),
                                 &LABEL_PAIR_CONST("serial", serial),
                                 NULL);
        }
    }

    ASN1_TIME *not_before = X509_get_notBefore(cert);
    if (not_before != NULL) {
        double ts = ASN1_timestamp(not_before);
        if (!isnan(ts)) {
            metric_family_append(&cert_cb->fams[FAM_CERT_EXPIRE_NOT_BEFORE_SECONDS],
                                 VALUE_GAUGE(ts), &cert_cb->labels,
                                 &LABEL_PAIR_CONST("host", cert_cb->host),
                                 &LABEL_PAIR_CONST("port", port),
                                 &LABEL_PAIR_CONST("servername", cert_cb->server_name),
                                 &LABEL_PAIR_CONST("subject", subj),
                                 &LABEL_PAIR_CONST("issuer", issuer),
                                 &LABEL_PAIR_CONST("serial", serial),
                                 NULL);
        }
    }

    plugin_dispatch_metric_family_array_filtered(cert_cb->fams, FAM_CERT_MAX, cert_cb->filter, 0);
    ret = 0;

error:
    if (ssl != NULL)
        SSL_free(ssl);
    if (fd >= 0)
        close(fd);
    if (cert != NULL)
        X509_free(cert);
    if (ctx != NULL)
        SSL_CTX_free(ctx);
    if (subj != NULL)
        OPENSSL_free(subj);
    if (issuer != NULL)
        OPENSSL_free(issuer);
    if (bn != NULL)
        BN_free(bn);
    if (serial != NULL)
        OPENSSL_free(serial);

    ERR_clear_error();

    return ret;
}

static bool is_numeric_addr(const char *src)
{
    struct in_addr in_addr;
    if (inet_pton(AF_INET, src, &in_addr) == 1)
        return true;

    struct in6_addr in6_addr;
    if (inet_pton(AF_INET6, src, &in6_addr) == 1)
        return true;

    return false;
}

static int cert_config_instance(config_item_t *ci)
{
    cert_cb_t *cert_cb = calloc(1, sizeof(*cert_cb));
    if (cert_cb == NULL) {
        PLUGIN_ERROR("calloc failed.");
        return -1;
    }

    memcpy(cert_cb->fams, fams, FAM_CERT_MAX * sizeof(fams[0]));

    int status = cf_util_get_string(ci, &cert_cb->instance);
    if (status != 0) {
        PLUGIN_ERROR("Missing instance name.");
        cert_free(cert_cb);
        return -1;
    }

    cert_cb->timeout = CDTIME_DOOMSDAY;

    plugin_interval_t interval = {0};
    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;
        if (strcasecmp("host", child->key) == 0) {
            status = cf_util_get_string(child, &cert_cb->host);
        } else if (strcasecmp("port", child->key) == 0) {
            status = cf_util_get_port_number(child, &cert_cb->port);
        } else if (strcasecmp("server-name", child->key) == 0) {
            status = cf_util_get_string(child, &cert_cb->server_name);
        } else if (strcasecmp("interval", child->key) == 0) {
            status = cf_util_get_interval(child, &interval);
        } else if (strcasecmp("timeout", child->key) == 0) {
            status = cf_util_get_cdtime(child, &cert_cb->timeout);
        } else if (strcasecmp("label", child->key) == 0) {
            status = cf_util_get_label(child, &cert_cb->labels);
        } else if (strcasecmp(child->key, "filter") == 0) {
            status = plugin_filter_configure(child, &cert_cb->filter);
        } else {
            PLUGIN_WARNING("Option `%s' not allowed here.", child->key);
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0) {
        cert_free(cert_cb);
        return status;
    }

    if (cert_cb->host == NULL) {
        cert_cb->host = strdup("localhost");
        if (cert_cb->host == NULL) {
            PLUGIN_ERROR("strdup failed.");
            cert_free(cert_cb);
            return -1;
        }
    }

    if (cert_cb->port == 0)
        cert_cb->port = 443;

    if (cert_cb->timeout == CDTIME_DOOMSDAY) {
        if (interval.interval == 0)
            cert_cb->timeout = plugin_get_interval();
        else
            cert_cb->timeout = interval.interval;
    }

    if (cert_cb->server_name == NULL) {
        if (!is_numeric_addr(cert_cb->host)) {
            cert_cb->server_name = strdup(cert_cb->host);
            if (cert_cb->server_name == NULL) {
                PLUGIN_ERROR("strdup failed.");
                cert_free(cert_cb);
                return -1;
            }
        }
    }


    status = label_set_add(&cert_cb->labels, true, "instance", cert_cb->instance);
    if (status != 0) {
        cert_free(cert_cb);
        return -1;
    }

    return plugin_register_complex_read("cert", cert_cb->instance, cert_read, &interval,
                                        &(user_data_t){.data = cert_cb, .free_func = cert_free});
}

static int cert_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("instance", child->key) == 0) {
            status = cert_config_instance(child);
        } else {
            PLUGIN_ERROR("Option `%s' not allowed here.", child->key);
            status = -1;
        }

        if (status != 0)
            return -1;
    }

    return 0;
}

static int cert_init(void)
{
    OpenSSL_add_all_algorithms();
    ERR_load_crypto_strings();
    SSL_load_error_strings();

    if (SSL_library_init() != 1) {
        PLUGIN_ERROR("Could not initialize the OpenSSL library.");
        return -1;
    }

    return 0;
}

void module_register(void)
{
    plugin_register_init("cert", cert_init);
    plugin_register_config("cert", cert_config);
}
