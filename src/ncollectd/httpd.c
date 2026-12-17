// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "plugin_internal.h"
#include "globals.h"
#include "libutils/common.h"
#include "libutils/strbuf.h"
#include "libutils/strlist.h"
#include "libhttp/httpd.h"
#include "notify_rules.h"
#include "libxson/render.h"
#include "libmdb/mdb.h"
#include "libmql/mql.h"
#include "libmql/util.h"
#include "libformat/notification_json.h"
#include "libmetric/parser.h"


#ifndef UNIX_PATH_MAX
#define UNIX_PATH_MAX sizeof(((struct sockaddr_un *)0)->sun_path)
#endif

#define HTTP_MAX_CONNECTIONS 256

#define HTTP_POLL_TIMEOUT_MS 1000


static httpd_listen_t *httpd_listen;
static httpd_t *httpd;

static int httpd_in_loop;
static char const *httpd_sock_file;
static pthread_t httpd_listen_thread = (pthread_t)0;

extern mdb_t *mdb;

typedef enum {
    CONTENT_TYPE_JSON,
    CONTENT_TYPE_TEXT,
    CONTENT_TYPE_PROTOB
} content_type_t;

typedef enum {
    ACCEPT_JSON,
    ACCEPT_TEXT,
    ACCEPT_PROTOB
} http_accept_t;

typedef struct {
    char *key;
    char *value;
} http_query_t;

static inline int hex2int(int c)
{
    if ((c >= '0') && (c <= '9')) {
        return c - '0';
    } else if ((c >= 'a') && (c <= 'f')) {
        return c - 'a' + 10;
    } else if ((c >= 'A') && (c <= 'F')) {
        return c - 'A' + 10;
    }
    return -1;
}


int http_url_decode(char *dst, char *src)
{
    unsigned char *s = (unsigned char *)src;
    unsigned char *d = (unsigned char *)dst;

    while (*s != '\0') {
        switch(*s) {
        case '%':
            s++;
            int high = hex2int(s[0]);
            if (high < 0)
                return -1;
            int low = hex2int(s[1]);
            if (low < 0)
                return -1;
            *d++ = (high << 4) | (low & 0xF);
            s += 2;
            break;
        case '+':
            s++;
            *d++ = ' ';
            break;
        default:
            *d++ = *s++;
            break;
        }
    }

    *d = '\0';
    return 0;
}


size_t http_query_split(http_query_t *query, size_t num,  char *str)
{
    size_t qnum = 0;

    char *ptr = str;
    char *saveptr = NULL;
    char *key;
    while ((key= strtok_r(ptr, "&", &saveptr)) != NULL) {
        ptr = NULL;

        if (qnum >= num)
            break;

        char *value = strchr(key, '=');
        if (value == NULL)
            break;
        *value = '\0';
        value++;

        http_url_decode(key, key);
        query[qnum].key = key;
        http_url_decode(value, value);
        query[qnum].value = value;
        qnum++;
    }

    return qnum;
}

static int handle_family_metrics(httpd_client_t *client, http_version_t http_version, strbuf_t *buf)
{
    mdb_family_metric_list_t *faml = mdb_get_metric_family(mdb);
    if (faml == NULL) {
        httpd_response(client, http_version, HTTP_STATUS_500, NULL, NULL, 0);
        return 0;
    }

    int status = mdb_family_metric_list_to_json(faml, buf, false);
    if (status != 0) {
        mdb_family_metric_list_free(faml);
        httpd_response(client, http_version, HTTP_STATUS_500, NULL, NULL, 0);
        return 0;
    }

    mdb_family_metric_list_free(faml);

    http_header_t headers[] = {
        { .header_name = HTTP_HEADER_CONTENT_TYPE, .value = "application/json" }
    };
    http_header_set_t header_set = {.num = STATIC_ARRAY_SIZE(headers), .ptr = headers };
    httpd_response(client, http_version, HTTP_STATUS_200, &header_set, buf->ptr, strbuf_len(buf));

    return 0;
}

static int handle_series(httpd_client_t *client, http_version_t http_version, strbuf_t *buf)
{
    mdb_series_list_t *list = mdb_get_series(mdb);
    if (list == NULL) {
        httpd_response(client, http_version, HTTP_STATUS_500, NULL, NULL, 0);
        return 0;
    }

    int status = mdb_series_list_to_json(list, buf, false);
    if (status != 0) {
        mdb_series_list_free(list);
        httpd_response(client, http_version, HTTP_STATUS_500, NULL, NULL, 0);
        return 0;
    }

    mdb_series_list_free(list);

    http_header_t headers[] = {
        { .header_name = HTTP_HEADER_CONTENT_TYPE, .value = "application/json" }
    };
    http_header_set_t header_set = {.num = STATIC_ARRAY_SIZE(headers), .ptr = headers };
    httpd_response(client, http_version, HTTP_STATUS_200, &header_set, buf->ptr, strbuf_len(buf));

    return 0;
}

static int handle_strlist(httpd_client_t *client, http_version_t http_version,
                          strbuf_t *buf, strlist_t *sl)
{
    int status = mdb_strlist_to_json(sl, buf, false);
    if (status != 0) {
        strlist_free(sl);
        httpd_response(client, http_version, HTTP_STATUS_500, NULL, NULL, 0);
        return 0;
    }

    strlist_free(sl);

    http_header_t rheaders[] = {
        { .header_name = HTTP_HEADER_CONTENT_TYPE, .value = "application/json" }
    };
    http_header_set_t rheader_set = {.num = STATIC_ARRAY_SIZE(rheaders), .ptr = rheaders };
    httpd_response(client, http_version, HTTP_STATUS_200, &rheader_set, buf->ptr, strbuf_len(buf));
    return 0;
}

static int handle_query(httpd_client_t *client, http_version_t http_version,
                        char *query_str, strbuf_t *buf)
{
    http_query_t query_args[8];
    size_t n = http_query_split(query_args, STATIC_ARRAY_SIZE(query_args), query_str);

    char *ts = NULL;
    char *query = NULL;
    char *step = NULL;
    char *consolidation = NULL;
    char *lookback = NULL;
    char *sort = NULL;

    for (size_t i = 0; i < n; i++) {
        if (strcmp("time", query_args[i].key) == 0) {
            ts = query_args[i].value;
        } else if (strcmp("query", query_args[i].key) == 0) {
            query = query_args[i].value;
        } else if (strcmp("step", query_args[i].key) == 0) {
            step = query_args[i].value;
        } else if (strcmp("consolidation", query_args[i].key) == 0) {
            consolidation = query_args[i].value;
        } else if (strcmp("lookback", query_args[i].key) == 0) {
            lookback = query_args[i].value;
        } else if (strcmp("sort", query_args[i].key) == 0) {
            sort = query_args[i].value;
        }
    }

    if (query == NULL) {
        httpd_response(client, http_version, HTTP_STATUS_500, NULL, NULL, 0);
        return 0;
    }

    cdtime_t cdts = cdtime();
    if (ts != NULL) {
        // FIXME
    }

    cdtime_t cdstep = TIME_T_TO_CDTIME_T(10);
    if (step != NULL) {
        // FIXME
    }

    /* Consolidation function of the selectors without function */
    mql_cf_e cf = MQL_CF_LAST;
    if ((consolidation != NULL) && !mql_cfunc_get(consolidation, &cf)) {
        char msg[] = "unknown consolidation function";
        httpd_response(client, http_version, HTTP_STATUS_500, NULL, msg, strlen(msg));
        return 0;
    }

    /* Lookback of the query, a duration like 5m: without it the default one
       of the database is used */
    cdtime_t cdlookback = 0;
    if (lookback != NULL) {
        int64_t ms = 0;
        if ((mql_parse_duration(lookback, &ms) != 0) || (ms <= 0)) {
            char msg[] = "invalid lookback";
            httpd_response(client, http_version, HTTP_STATUS_500, NULL, msg, strlen(msg));
            return 0;
        }
        cdlookback = MS_TO_CDTIME_T(ms);
    }

    /* Order of the series of the result: "value" or "on(label,...)", with
       ":desc" for the reverse order */
    mql_sort_t qsort = {0};
    if ((sort != NULL) && (mql_sort_parse(sort, &qsort) != 0)) {
        char msg[] = "invalid sort";
        httpd_response(client, http_version, HTTP_STATUS_500, NULL, msg, strlen(msg));
        return 0;
    }

    mql_status_t mql_status = {0};
    int status = mql_parser(query, &mql_status);
    if (status != 0) {
        mql_sort_reset(&qsort);
        httpd_response(client, http_version, HTTP_STATUS_500, NULL,
                       mql_status.errmsg, strlen(mql_status.errmsg));
        return 0;
    }

    char errbuf[256] = "";
    mql_value_t *value = mql_eval(mdb_source(mdb), mql_status.root, cdts, cdstep, cf,
                                  cdlookback, &qsort, errbuf, sizeof(errbuf));
    mql_sort_reset(&qsort);
    if (value == NULL) {
        mql_node_free(mql_status.root);
        httpd_response(client, http_version, HTTP_STATUS_500, NULL, errbuf, strlen(errbuf));
        return 0;
    }

    mql_node_free(mql_status.root);

    mql_value_to_json(value, buf, false);

    mql_value_free(value);

    http_header_t rheaders[] = {
        { .header_name = HTTP_HEADER_CONTENT_TYPE, .value = "application/json" }
    };
    http_header_set_t rheader_set = {.num = STATIC_ARRAY_SIZE(rheaders), .ptr = rheaders };
    httpd_response(client, http_version, HTTP_STATUS_200, &rheader_set, buf->ptr, strbuf_len(buf));

    return 0;
}


static int handle_query_range(httpd_client_t *client, http_version_t http_version,
                              char *query_str, strbuf_t *buf)
{
    http_query_t query_args[8];
    size_t n = http_query_split(query_args, STATIC_ARRAY_SIZE(query_args), query_str);

    char *start = NULL;
    char *end = NULL;
    char *step = NULL;
    char *query = NULL;
    char *consolidation = NULL;
    char *lookback = NULL;
    char *sort = NULL;
    uint64_t start_ts = 0;
    uint64_t end_ts = 0;
    uint64_t step_ts = 0;

    for (size_t i = 0; i < n; i++) {
        if (strcmp("start", query_args[i].key) == 0) {
            start = query_args[i].value;
        } else if (strcmp("end", query_args[i].key) == 0) {
            end = query_args[i].value;
        } else if (strcmp("step", query_args[i].key) == 0) {
            step = query_args[i].value;
        } else if (strcmp("query", query_args[i].key) == 0) {
            query = query_args[i].value;
        } else if (strcmp("consolidation", query_args[i].key) == 0) {
            consolidation = query_args[i].value;
        } else if (strcmp("lookback", query_args[i].key) == 0) {
            lookback = query_args[i].value;
        } else if (strcmp("sort", query_args[i].key) == 0) {
            sort = query_args[i].value;
        }
    }

    if (query == NULL) {
        httpd_response(client, http_version, HTTP_STATUS_500, NULL, NULL, 0);
        return 0;
    }
    if (step == NULL) {
        step_ts = TIME_T_TO_CDTIME_T(10);
        // FIXME
    } else {

    }
    
    if ((start != NULL) && (end != NULL)) {
        
    } else if ((start == NULL) && (end == NULL)) {
        end_ts = cdtime();
        start_ts = end_ts - TIME_T_TO_CDTIME_T(60*60);
    } else {
        httpd_response(client, http_version, HTTP_STATUS_500, NULL, NULL, 0);
        return 0;
    }

    /* Consolidation function of the selectors without function */
    mql_cf_e cf = MQL_CF_LAST;
    if ((consolidation != NULL) && !mql_cfunc_get(consolidation, &cf)) {
        char msg[] = "unknown consolidation function";
        httpd_response(client, http_version, HTTP_STATUS_500, NULL, msg, strlen(msg));
        return 0;
    }

    /* Lookback of the query, a duration like 5m: without it the default one
       of the database is used */
    cdtime_t cdlookback = 0;
    if (lookback != NULL) {
        int64_t ms = 0;
        if ((mql_parse_duration(lookback, &ms) != 0) || (ms <= 0)) {
            char msg[] = "invalid lookback";
            httpd_response(client, http_version, HTTP_STATUS_500, NULL, msg, strlen(msg));
            return 0;
        }
        cdlookback = MS_TO_CDTIME_T(ms);
    }

    /* Order of the series of the result: "value" or "on(label,...)", with
       ":desc" for the reverse order */
    mql_sort_t qsort = {0};
    if ((sort != NULL) && (mql_sort_parse(sort, &qsort) != 0)) {
        char msg[] = "invalid sort";
        httpd_response(client, http_version, HTTP_STATUS_500, NULL, msg, strlen(msg));
        return 0;
    }

    mql_status_t mql_status = {0};
    int status = mql_parser(query, &mql_status);
    if (status != 0) {
        mql_sort_reset(&qsort);
        httpd_response(client, http_version, HTTP_STATUS_500, NULL,
                       mql_status.errmsg, strlen(mql_status.errmsg));
        return 0;
    }

    char errbuf[256] = "";
    mql_value_t *value = mql_eval_range(mdb_source(mdb), mql_status.root, start_ts, end_ts, step_ts,
                                        cf, cdlookback, &qsort, errbuf, sizeof(errbuf));
    mql_sort_reset(&qsort);
    if (value == NULL) {
        mql_node_free(mql_status.root);
        httpd_response(client, http_version, HTTP_STATUS_500, NULL, errbuf, strlen(errbuf));
        return 0;
    }

    mql_node_free(mql_status.root);

    mql_value_to_json(value, buf, false);

    mql_value_free(value);

    http_header_t rheaders[] = {
        { .header_name = HTTP_HEADER_CONTENT_TYPE, .value = "application/json" }
    };
    http_header_set_t rheader_set = {.num = STATIC_ARRAY_SIZE(rheaders), .ptr = rheaders };
    httpd_response(client, http_version, HTTP_STATUS_200, &rheader_set, buf->ptr, strbuf_len(buf));

    return 0;
}

int http_path_split(char *string, char **fields, size_t size)
{
    size_t i = 0;
    char *ptr = string;
    char *saveptr = NULL;
    while ((fields[i] = strtok_r(ptr, "/", &saveptr)) != NULL) {
        ptr = NULL;
        i++;

        if (i >= size)
            break;
    }

    return (int)i;
}


static int httpd_request(httpd_client_t *client,
                         http_version_t http_version, http_method_t http_method,
                         const char *path, size_t path_len, http_header_set_t *headers,
                         void *content, size_t content_length)
{
#if 0
    http_accept_t accept = ACCEPT_JSON;
#endif
    if (headers != NULL) {
        for(size_t i = 0; i < headers->num; i++) {
            if (headers->ptr[i].header_name == HTTP_HEADER_ACCEPT) {
                if (strstr(headers->ptr[i].value, "application/x-www-form-urlencoded") != NULL) {

                } else if (strstr(headers->ptr[i].value, "application/json") != NULL) {

                }
                break;
            }
        }
    }

#if 0
    char *query = strchr(path, '?');
    if (query != NULL) {
        *query = '\0';
        query++;
    }
#endif
    char *xpath = sstrndup(path, path_len);
    if (xpath == NULL) {
        httpd_response(client, http_version, HTTP_STATUS_500, NULL, NULL, 0);
        return 0;
    }
    DEBUG("httpd_request: %s", xpath);

    char *query = strchr(xpath, '?');
    if (query != NULL) {
        *query = '\0';
        query++;
    }

    char *pfields[8];
    int npfields = http_path_split(xpath, pfields, STATIC_ARRAY_SIZE(pfields));

    strbuf_t buf = STRBUF_CREATE;

    if (npfields < 3)
        goto error_404;
    if (strcmp(pfields[0], "api") != 0)
        goto error_404;
    if (strcmp(pfields[1], "v1") != 0)
        goto error_404;

    size_t plen = strlen(pfields[2]);
    int status = 0;

    switch(plen) {
    case 4:
        if (strcmp(pfields[2], "read") == 0) {

        }
        break;
    case 5:
        if (strcmp(pfields[2], "write") == 0) {
            if (http_method != HTTP_METHOD_POST)
                goto error_501;

            metric_parser_t *mp = metric_parser_alloc(NULL, NULL);
            if (mp == NULL)
                goto error_501;

            plugin_ctx_t ctx = { .interval = { .interval = interval_g } };
            plugin_ctx_t old_ctx = plugin_set_ctx(ctx);

            size_t buffer_len = content_length;
            char *buffer = content;
            cdtime_t time = cdtime();

            DEBUG("httpd_request: write: %zu", content_length);

            while (buffer_len > 0) {
                char *end = memchr(buffer, '\n', buffer_len);
                if (end == NULL) {
                    /* Last line without a trailing newline: the body is not
                     * NUL terminated, so parse a copy of it. */
                    char *line = sstrndup(buffer, buffer_len);
                    if (line == NULL) {
                        status = -1;
                        break;
                    }
                    status = metric_parse_line(mp, line);
                    free(line);
                    break;
                }

                if (end == NULL)
                    break;

                size_t line_size = end - buffer;
                char *line = buffer;
                buffer[line_size] = '\0';
//                lineno += 1;
                if (line_size > 0) {
                    status = metric_parse_line(mp, line);
                    if (status < 0)
                        break;
                }

                buffer_len -= line_size + 1;
                buffer = end + 1;
            }

            if (status < 0) {
                metric_parser_free(mp);
                plugin_set_ctx(old_ctx);
                status = httpd_response(client, http_version, HTTP_STATUS_400, NULL, NULL, 0);
                strbuf_destroy(&buf);
                free(xpath);
                return status;
            }

            metric_parser_dispatch(mp, plugin_dispatch_metric_family_filtered, NULL, time);

            metric_parser_free(mp);

            plugin_set_ctx(old_ctx);

            status = httpd_response(client, http_version, HTTP_STATUS_200, NULL, NULL, 0);
            strbuf_destroy(&buf);
            free(xpath);
            return status;
        } else if (strcmp(pfields[2], "query") == 0) {
            char *query_args = NULL;

            if (http_method == HTTP_METHOD_POST) {
                query_args = strndup(content, content_length);
            } else if (http_method == HTTP_METHOD_GET) {
                query_args = query;
            } else {
                goto error_501;
            }

            if (query_args == NULL)
                goto error_501;

            status = handle_query(client, http_version, query_args, &buf);
            free(xpath);
            strbuf_destroy(&buf);
            if (http_method == HTTP_METHOD_POST)
                free(query_args);

            return status;
        }
        break;
    case 6:
        if (strcmp(pfields[2], "series") == 0) {
            if (http_method != HTTP_METHOD_GET)
                goto error_501;
            status = handle_series(client, http_version, &buf);
            strbuf_destroy(&buf);
            free(xpath);
            return status;
        } else if (strcmp(pfields[2], "metric") == 0) {
            if (npfields == 5) {
                if (strcmp(pfields[4], "labels") == 0) {
                    if (http_method != HTTP_METHOD_GET)
                        goto error_501;
#if 0
                    if (accept != ACCEPT_JSON)
                        goto error_415;
#endif
                    strlist_t *list = mdb_get_metric_label(mdb, pfields[3]);
                    if (list == NULL)
                        goto error_500;

                    status = handle_strlist(client, http_version, &buf, list);
                    strbuf_destroy(&buf);
                    free(xpath);
                    return status;
                }
            } else if (npfields == 6) {
                if (strcmp(pfields[4], "label") == 0) {
                    if (http_method != HTTP_METHOD_GET)
                        goto error_501;
#if 0
                    if (accept != ACCEPT_JSON)
                        goto error_415;
#endif
                    strlist_t *list = mdb_get_metric_label_value(mdb, pfields[3], pfields[5]);
                    if (list == NULL)
                        goto error_500;

                    status = handle_strlist(client, http_version, &buf, list);
                    strbuf_destroy(&buf);
                    free(xpath);
                    return status;
                }
            }
        }
        break;
    case 7:
        if (strcmp(pfields[2], "readers") == 0) {
            if (http_method != HTTP_METHOD_GET)
                goto error_501;

            strlist_t *sl = plugin_get_readers();
            if (sl == NULL)
                goto error_500;

            status = handle_strlist(client, http_version, &buf, sl);
            free(xpath);
            strbuf_destroy(&buf);
            return status;
        } else if (strcmp(pfields[2], "writers") == 0) {
            if (http_method != HTTP_METHOD_GET)
                goto error_501;

            strlist_t *sl = plugin_get_writers();
            if (sl == NULL)
                goto error_500;

            status = handle_strlist(client, http_version, &buf, sl);
            free(xpath);
            strbuf_destroy(&buf);
            return status;
        } else if (strcmp(pfields[2], "loggers") == 0) {
            if (http_method != HTTP_METHOD_GET)
                goto error_501;

            strlist_t *sl = plugin_get_loggers();
            if (sl == NULL)
                goto error_500;

            status = handle_strlist(client, http_version, &buf, sl);
            free(xpath);
            strbuf_destroy(&buf);
            return status;
        } else if (strcmp(pfields[2], "metrics") == 0) {
            if (http_method != HTTP_METHOD_GET)
                goto error_501;
#if 0
            if (accept != ACCEPT_JSON)
                goto error_415;
#endif
            strlist_t *list = mdb_get_metrics(mdb);
            if (list == NULL)
                goto error_500;

            status = handle_strlist(client, http_version, &buf, list);
            free(xpath);
            strbuf_destroy(&buf);
            return status;
        }
        break;
    case 11:
        if (strcmp(pfields[2], "query_range") == 0) {
            char *query_args = NULL;

            if (http_method == HTTP_METHOD_POST) {
                query_args = strndup(content, content_length);
            } else if (http_method == HTTP_METHOD_GET) {
                query_args = query;
            } else {
                goto error_501;
            }

            if (query_args == NULL)
                goto error_501;

            status = handle_query_range(client, http_version, query_args, &buf);
            free(xpath);
            strbuf_destroy(&buf);

            if (http_method == HTTP_METHOD_POST)
                free(query_args);

            return status;
        }
        break;
    case 12:
        if (strcmp(pfields[2], "notification") == 0) {
            if (http_method != HTTP_METHOD_POST)
                goto error_501;

            notification_t *notif = notification_json_parse(content, content_length);
            if (notif == NULL)
                goto error_500;

            plugin_ctx_t ctx = { .interval = { .interval = interval_g } };
            plugin_ctx_t old_ctx = plugin_set_ctx(ctx);

            status = plugin_dispatch_notification(notif);
            notification_free(notif);
            plugin_set_ctx(old_ctx);

            if (status != 0)
                goto error_500;

            status = httpd_response(client, http_version, HTTP_STATUS_200, NULL, NULL, 0);
            free(xpath);
            strbuf_destroy(&buf);
            return status;
        } else if (strcmp(pfields[2], "notificators") == 0) {
            if (http_method != HTTP_METHOD_GET)
                goto error_501;

            strlist_t *sl = plugin_get_notificators();
            if (sl == NULL)
                goto error_500;

            status = handle_strlist(client, http_version, &buf, sl);
            free(xpath);
            strbuf_destroy(&buf);
            return status;
        }
        break;
    case 18:
        if (strcmp(pfields[2], "notification_rules") == 0) {
            if (http_method != HTTP_METHOD_GET)
                goto error_501;

            if (notify_rules_to_json(&buf, false) != 0)
                goto error_500;

            http_header_t rheaders[] = {
                { .header_name = HTTP_HEADER_CONTENT_TYPE, .value = "application/json" }
            };
            http_header_set_t rheader_set = {
                .num = STATIC_ARRAY_SIZE(rheaders), .ptr = rheaders
            };
            status = httpd_response(client, http_version, HTTP_STATUS_200, &rheader_set,
                                    buf.ptr, strbuf_len(&buf));
            free(xpath);
            strbuf_destroy(&buf);
            return status;
        }
        break;
    case 14:
        if (strcmp(pfields[2], "family_metrics") == 0) {
            if (http_method != HTTP_METHOD_GET)
                goto error_501;

            status = handle_family_metrics(client, http_version, &buf);
            free(xpath);
            strbuf_destroy(&buf);
            return status;
        }
        break;
    }

error_404:
    free(xpath);
    strbuf_destroy(&buf);
    httpd_response(client, http_version, HTTP_STATUS_404, NULL, NULL, 0);
    return 0;
#if 0
error_415:
    free(xpath);
    strbuf_destroy(&buf);
    httpd_response(client, http_version, HTTP_STATUS_415, NULL, NULL, 0);
    return 0;
#endif
error_500:
    free(xpath);
    strbuf_destroy(&buf);
    httpd_response(client, http_version, HTTP_STATUS_500, NULL, NULL, 0);
    return 0;
error_501:
    free(xpath);
    strbuf_destroy(&buf);
    httpd_response(client, http_version, HTTP_STATUS_501, NULL, NULL, 0);
    return 0;
}

static void *httpd_server(__attribute__((unused)) void *arg)
{
    int status = 0;

    while (httpd_in_loop != 0) {
        httpd_loop(httpd, httpd_request);
    }

    if (httpd_sock_file != NULL) {
        status = unlink(httpd_sock_file);
        if (status != 0)
            NOTICE("unlink (%s) failed: %s", httpd_sock_file, STRERRNO);
    }

    return (void *)0;
}

int http_server_init(void)
{
    const cf_control_socket_t *http_server = global_option_get_control_socket();

    if (http_server->path == NULL)
        return 0;

    httpd_listen = httpd_listen_init();
    if (httpd_listen == NULL) {
        ERROR("Failed to allocate the control socket listener.");
        return -1;
    }

    int status = httpd_open_unix_socket(httpd_listen, http_server->path, 128, http_server->group,
                                        http_server->perms, http_server->delete);
    if (status != 0) {
        ERROR("Failed to open the control socket '%s'.", http_server->path);
        httpd_listen_free(httpd_listen);
        httpd_listen = NULL;
        return -1;
    }

    httpd = httpd_init(httpd_listen, HTTP_MAX_CONNECTIONS, HTTP_POLL_TIMEOUT_MS);
    if (httpd == NULL) {
        ERROR("Failed to initialize the control socket server.");
        httpd_listen_free(httpd_listen);
        httpd_listen = NULL;
        return -1;
    }

    httpd_in_loop = 1;

    const char *name = "httpd listen";

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    set_thread_setaffinity(&attr, name);

    status = pthread_create(&httpd_listen_thread, &attr, httpd_server, NULL);
    pthread_attr_destroy(&attr);
    if (status != 0) {
        ERROR("pthread_create failed: %s", STRERRNO);
        httpd_in_loop = 0;
        httpd_free(httpd);
        httpd = NULL;
        httpd_listen_free(httpd_listen);
        httpd_listen = NULL;
        return -1;
    }

    set_thread_name(httpd_listen_thread, name);

    return 0;
}

int http_server_shutdown(void)
{
    httpd_in_loop = 0;

    if (httpd_listen_thread != (pthread_t)0) {
        httpd_stop(httpd);
        pthread_kill(httpd_listen_thread, SIGTERM);
        void *ret;
        pthread_join(httpd_listen_thread, &ret);
        httpd_listen_thread = (pthread_t)0;
    }

    httpd_listen_free(httpd_listen);
    httpd_listen = NULL;
    httpd_free(httpd);
    httpd = NULL;

    return 0;
}
