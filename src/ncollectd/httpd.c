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


static httpd_listen_t *httpd_listen;

/* The servers of the control socket: all of them share the listen socket and
 * each one runs in its own thread, so a slow request (e.g. a query) only
 * blocks the requests accepted by its server. */
static httpd_t **httpds;
static size_t httpd_num;
static pthread_t *httpd_threads;
static size_t httpd_threads_num;

static char const *httpd_sock_file;

extern mdb_t *mdb;

/* Sends the JSON document of buf as a 200 response. The memory of buf is
 * given to the server, not copied: buf is left empty, so destroying it
 * afterwards does nothing. If the response fails buf is not changed, and the
 * server answers 500 because the callback did not respond. */
static void httpd_response_json(httpd_request_t *request, strbuf_t *buf)
{
    http_header_t headers[] = {
        { .name = "Content-Type", .value = "application/json" }
    };
    http_header_view_t view = HTTP_HEADER_VIEW(headers);

    if (httpd_response_take(request, 200, &view, buf->ptr, strbuf_len(buf), free) == 0)
        *buf = STRBUF_CREATE;
}

static int handle_family_metrics(httpd_request_t *request, strbuf_t *buf)
{
    mdb_family_metric_list_t *faml = mdb_get_metric_family(mdb);
    if (faml == NULL) {
        httpd_response(request, 500, NULL, NULL, 0);
        return 0;
    }

    int status = mdb_family_metric_list_to_json(faml, buf, false);
    if (status != 0) {
        mdb_family_metric_list_free(faml);
        httpd_response(request, 500, NULL, NULL, 0);
        return 0;
    }

    mdb_family_metric_list_free(faml);

    httpd_response_json(request, buf);

    return 0;
}

static int handle_series(httpd_request_t *request, strbuf_t *buf)
{
    mdb_series_list_t *list = mdb_get_series(mdb);
    if (list == NULL) {
        httpd_response(request, 500, NULL, NULL, 0);
        return 0;
    }

    int status = mdb_series_list_to_json(list, buf, false);
    if (status != 0) {
        mdb_series_list_free(list);
        httpd_response(request, 500, NULL, NULL, 0);
        return 0;
    }

    mdb_series_list_free(list);

    httpd_response_json(request, buf);

    return 0;
}

static int handle_strlist(httpd_request_t *request,
                          strbuf_t *buf, strlist_t *sl)
{
    int status = mdb_strlist_to_json(sl, buf, false);
    if (status != 0) {
        strlist_free(sl);
        httpd_response(request, 500, NULL, NULL, 0);
        return 0;
    }

    strlist_free(sl);

    httpd_response_json(request, buf);
    return 0;
}

static int handle_query(httpd_request_t *request,
                        char *query_str, strbuf_t *buf)
{
    http_query_param_t query_args[8];
    int n = http_query_split(query_args, STATIC_ARRAY_SIZE(query_args), query_str);
    if (n < 0) {
        httpd_response_text(request, 400, NULL, "invalid encoding of the parameters");
        return 0;
    }

    char *ts = NULL;
    char *query = NULL;
    char *step = NULL;
    char *consolidation = NULL;
    char *lookback = NULL;
    char *sort = NULL;

    for (int i = 0; i < n; i++) {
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
        httpd_response_text(request, 400, NULL, "missing query");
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
        httpd_response_text(request, 400, NULL, "unknown consolidation function");
        return 0;
    }

    /* Lookback of the query, a duration like 5m: without it the default one
       of the database is used */
    cdtime_t cdlookback = 0;
    if (lookback != NULL) {
        int64_t ms = 0;
        if ((mql_parse_duration(lookback, &ms) != 0) || (ms <= 0)) {
            httpd_response_text(request, 400, NULL, "invalid lookback");
            return 0;
        }
        cdlookback = MS_TO_CDTIME_T(ms);
    }

    /* Order of the series of the result: "value" or "on(label,...)", with
       ":desc" for the reverse order */
    mql_sort_t qsort = {0};
    if ((sort != NULL) && (mql_sort_parse(sort, &qsort) != 0)) {
        httpd_response_text(request, 400, NULL, "invalid sort");
        return 0;
    }

    mql_status_t mql_status = {0};
    int status = mql_parser(query, &mql_status);
    if (status != 0) {
        mql_sort_reset(&qsort);
        httpd_response_text(request, 400, NULL, mql_status.errmsg);
        return 0;
    }

    char errbuf[256] = "";
    mql_value_t *value = mql_eval(mdb_source(mdb), mql_status.root, cdts, cdstep, cf,
                                  cdlookback, &qsort, errbuf, sizeof(errbuf));
    mql_sort_reset(&qsort);
    if (value == NULL) {
        mql_node_free(mql_status.root);
        httpd_response_text(request, 500, NULL, errbuf);
        return 0;
    }

    mql_node_free(mql_status.root);

    mql_value_to_json(value, buf, false);

    mql_value_free(value);

    httpd_response_json(request, buf);

    return 0;
}

/* A time of the query, in seconds since the epoch */
static int parse_timestamp(const char *str, cdtime_t *ts)
{
    char *end = NULL;
    double value = strtod(str, &end);
    if ((end == str) || (*end != '\0') || !isfinite(value) || (value <= 0) || (value >= 1e10))
        return -1;

    *ts = DOUBLE_TO_CDTIME_T(value);
    return 0;
}

/* The step of the query: seconds or a duration like 5m */
static int parse_step(const char *str, cdtime_t *step)
{
    int64_t ms = 0;
    if ((mql_parse_duration(str, &ms) == 0) && (ms > 0)) {
        *step = MS_TO_CDTIME_T(ms);
        return 0;
    }

    if (parse_timestamp(str, step) != 0)
        return -1;
    return *step > 0 ? 0 : -1;
}

static int handle_query_range(httpd_request_t *request,
                              char *query_str, strbuf_t *buf)
{
    http_query_param_t query_args[8];
    int n = http_query_split(query_args, STATIC_ARRAY_SIZE(query_args), query_str);
    if (n < 0) {
        httpd_response_text(request, 400, NULL, "invalid encoding of the parameters");
        return 0;
    }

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

    for (int i = 0; i < n; i++) {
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
        httpd_response_text(request, 400, NULL, "missing query");
        return 0;
    }

    if (step == NULL) {
        step_ts = TIME_T_TO_CDTIME_T(10);
    } else if (parse_step(step, &step_ts) != 0) {
        httpd_response_text(request, 400, NULL, "invalid step");
        return 0;
    }

    if ((start != NULL) && (end != NULL)) {
        if ((parse_timestamp(start, &start_ts) != 0) || (parse_timestamp(end, &end_ts) != 0) ||
            (start_ts > end_ts)) {
            httpd_response_text(request, 400, NULL, "invalid start or end");
            return 0;
        }
    } else if ((start == NULL) && (end == NULL)) {
        end_ts = cdtime();
        start_ts = end_ts - TIME_T_TO_CDTIME_T(60*60);
    } else {
        httpd_response_text(request, 400, NULL, "start and end must be given together");
        return 0;
    }

    /* Consolidation function of the selectors without function */
    mql_cf_e cf = MQL_CF_LAST;
    if ((consolidation != NULL) && !mql_cfunc_get(consolidation, &cf)) {
        httpd_response_text(request, 400, NULL, "unknown consolidation function");
        return 0;
    }

    /* Lookback of the query, a duration like 5m: without it the default one
       of the database is used */
    cdtime_t cdlookback = 0;
    if (lookback != NULL) {
        int64_t ms = 0;
        if ((mql_parse_duration(lookback, &ms) != 0) || (ms <= 0)) {
            httpd_response_text(request, 400, NULL, "invalid lookback");
            return 0;
        }
        cdlookback = MS_TO_CDTIME_T(ms);
    }

    /* Order of the series of the result: "value" or "on(label,...)", with
       ":desc" for the reverse order */
    mql_sort_t qsort = {0};
    if ((sort != NULL) && (mql_sort_parse(sort, &qsort) != 0)) {
        httpd_response_text(request, 400, NULL, "invalid sort");
        return 0;
    }

    mql_status_t mql_status = {0};
    int status = mql_parser(query, &mql_status);
    if (status != 0) {
        mql_sort_reset(&qsort);
        httpd_response_text(request, 400, NULL, mql_status.errmsg);
        return 0;
    }

    char errbuf[256] = "";
    mql_value_t *value = mql_eval_range(mdb_source(mdb), mql_status.root, start_ts, end_ts, step_ts,
                                        cf, cdlookback, &qsort, errbuf, sizeof(errbuf));
    mql_sort_reset(&qsort);
    if (value == NULL) {
        mql_node_free(mql_status.root);
        httpd_response_text(request, 500, NULL, errbuf);
        return 0;
    }

    mql_node_free(mql_status.root);

    mql_value_to_json(value, buf, false);

    mql_value_free(value);

    httpd_response_json(request, buf);

    return 0;
}

/* Sends a list as JSON. The list is freed. */
static void route_strlist(httpd_request_t *request, strlist_t *sl)
{
    if (sl == NULL) {
        httpd_response(request, 500, NULL, NULL, 0);
        return;
    }

    strbuf_t buf = STRBUF_CREATE;
    handle_strlist(request, &buf, sl);
    strbuf_destroy(&buf);
}

static void route_write(httpd_request_t *request, __attribute__((unused)) void *user_data)
{
    metric_parser_t *mp = metric_parser_alloc(NULL, NULL);
    if (mp == NULL) {
        httpd_response(request, 500, NULL, NULL, 0);
        return;
    }

    plugin_ctx_t ctx = { .interval = { .interval = interval_g } };
    plugin_ctx_t old_ctx = plugin_set_ctx(ctx);

    size_t buffer_len = request->content_length;
    char *buffer = request->content;
    cdtime_t time = cdtime();
    int status = 0;

    DEBUG("httpd_request: write: %zu", request->content_length);

    while (buffer_len > 0) {
        char *end = memchr(buffer, '\n', buffer_len);
        if (end == NULL) {
            /* Last line without a trailing newline: parse a copy that ends
             * where the body does, it can have a '\0' before. */
            char *line = sstrndup(buffer, buffer_len);
            if (line == NULL) {
                status = -1;
                break;
            }
            status = metric_parse_line(mp, line);
            free(line);
            break;
        }

        size_t line_size = end - buffer;
        char *line = buffer;
        buffer[line_size] = '\0';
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
        httpd_response(request, 400, NULL, NULL, 0);
        return;
    }

    metric_parser_dispatch(mp, plugin_dispatch_metric_family_filtered, NULL, time);

    metric_parser_free(mp);

    plugin_set_ctx(old_ctx);

    httpd_response(request, 200, NULL, NULL, 0);
}

/* The parameters of a query are in the query string of a GET or in the body
 * of a POST: both are strings that can be split in place. */
static void route_query_args(httpd_request_t *request,
                             int (*handle)(httpd_request_t *, char *, strbuf_t *))
{
    char *args = request->method == HTTP_METHOD_POST ? request->content : request->query;
    if (args == NULL) {
        httpd_response_text(request, 400, NULL, "missing query");
        return;
    }

    strbuf_t buf = STRBUF_CREATE;
    handle(request, args, &buf);
    strbuf_destroy(&buf);
}

static void route_query(httpd_request_t *request, __attribute__((unused)) void *user_data)
{
    route_query_args(request, handle_query);
}

static void route_query_range(httpd_request_t *request, __attribute__((unused)) void *user_data)
{
    route_query_args(request, handle_query_range);
}

static void route_series(httpd_request_t *request, __attribute__((unused)) void *user_data)
{
    strbuf_t buf = STRBUF_CREATE;
    handle_series(request, &buf);
    strbuf_destroy(&buf);
}

static void route_family_metrics(httpd_request_t *request, __attribute__((unused)) void *user_data)
{
    strbuf_t buf = STRBUF_CREATE;
    handle_family_metrics(request, &buf);
    strbuf_destroy(&buf);
}

static void route_metrics(httpd_request_t *request, __attribute__((unused)) void *user_data)
{
    route_strlist(request, mdb_get_metrics(mdb));
}

static void route_metric_labels(httpd_request_t *request, __attribute__((unused)) void *user_data)
{
    route_strlist(request, mdb_get_metric_label(mdb, request->params[0]));
}

static void route_metric_label_values(httpd_request_t *request,
                                      __attribute__((unused)) void *user_data)
{
    route_strlist(request, mdb_get_metric_label_value(mdb, request->params[0],
                                                          request->params[1]));
}

static void route_readers(httpd_request_t *request, __attribute__((unused)) void *user_data)
{
    route_strlist(request, plugin_get_readers());
}

static void route_writers(httpd_request_t *request, __attribute__((unused)) void *user_data)
{
    route_strlist(request, plugin_get_writers());
}

static void route_loggers(httpd_request_t *request, __attribute__((unused)) void *user_data)
{
    route_strlist(request, plugin_get_loggers());
}

static void route_notificators(httpd_request_t *request, __attribute__((unused)) void *user_data)
{
    route_strlist(request, plugin_get_notificators());
}

static void route_notification(httpd_request_t *request, __attribute__((unused)) void *user_data)
{
    notification_t *notif = notification_json_parse(request->content, request->content_length);
    /* The content is not a valid notification. */
    if (notif == NULL) {
        httpd_response(request, 400, NULL, NULL, 0);
        return;
    }

    plugin_ctx_t ctx = { .interval = { .interval = interval_g } };
    plugin_ctx_t old_ctx = plugin_set_ctx(ctx);

    int status = plugin_dispatch_notification(notif);
    notification_free(notif);
    plugin_set_ctx(old_ctx);

    httpd_response(request, status != 0 ? 500 : 200, NULL, NULL, 0);
}

static void route_notification_rules(httpd_request_t *request,
                                     __attribute__((unused)) void *user_data)
{
    strbuf_t buf = STRBUF_CREATE;

    if (notify_rules_to_json(&buf, false) != 0) {
        httpd_response(request, 500, NULL, NULL, 0);
    } else {
        httpd_response_json(request, &buf);
    }

    strbuf_destroy(&buf);
}

#define ROUTE_GET      HTTPD_METHOD(GET)
#define ROUTE_POST     HTTPD_METHOD(POST)
#define ROUTE_GET_POST (HTTPD_METHOD(GET) | HTTPD_METHOD(POST))

/* The resources of the control socket. The requests that match none get a
 * 404 response, or 405 if it is the method that does not match. */
static const httpd_route_t httpd_routes[] = {
    { ROUTE_POST,     "/api/v1/write",               route_write },
    { ROUTE_GET_POST, "/api/v1/query",               route_query },
    { ROUTE_GET_POST, "/api/v1/query_range",         route_query_range },
    { ROUTE_GET,      "/api/v1/series",              route_series },
    { ROUTE_GET,      "/api/v1/family_metrics",      route_family_metrics },
    { ROUTE_GET,      "/api/v1/metrics",             route_metrics },
    { ROUTE_GET,      "/api/v1/metric/{}/labels",    route_metric_labels },
    { ROUTE_GET,      "/api/v1/metric/{}/label/{}",  route_metric_label_values },
    { ROUTE_GET,      "/api/v1/readers",             route_readers },
    { ROUTE_GET,      "/api/v1/writers",             route_writers },
    { ROUTE_GET,      "/api/v1/loggers",             route_loggers },
    { ROUTE_GET,      "/api/v1/notificators",        route_notificators },
    { ROUTE_POST,     "/api/v1/notification",        route_notification },
    { ROUTE_GET,      "/api/v1/notification_rules",  route_notification_rules },
};

static void httpd_request(httpd_request_t *request, void *user_data)
{
    DEBUG("httpd_request: %s", request->path);

    httpd_route(httpd_routes, STATIC_ARRAY_SIZE(httpd_routes), request, user_data);
}

static void *httpd_server(void *arg)
{
    /* It returns when httpd_stop() is called, also if it was called before
     * this thread started. */
    if (httpd_loop(arg) != 0)
        ERROR("The control socket server failed: %s", STRERRNO);

    return (void *)0;
}

/* Removes the file of the control socket. */
static void http_server_unlink(void)
{
    if (httpd_sock_file == NULL)
        return;

    if ((unlink(httpd_sock_file) != 0) && (errno != ENOENT))
        NOTICE("unlink (%s) failed: %s", httpd_sock_file, STRERRNO);

    httpd_sock_file = NULL;
}

/* Stops the threads of the servers and frees them. */
static void http_server_stop(void)
{
    /* httpd_stop() wakes up the thread of the server. */
    for (size_t i = 0; i < httpd_num; i++)
        httpd_stop(httpds[i]);

    for (size_t i = 0; i < httpd_threads_num; i++) {
        void *ret;
        pthread_join(httpd_threads[i], &ret);
    }
    httpd_threads_num = 0;

    for (size_t i = 0; i < httpd_num; i++)
        httpd_free(httpds[i]);
    httpd_num = 0;

    free(httpds);
    httpds = NULL;
    free(httpd_threads);
    httpd_threads = NULL;

    http_server_unlink();

    /* The listen socket is closed after the servers that use it. */
    httpd_listen_free(httpd_listen);
    httpd_listen = NULL;
}

int http_server_init(void)
{
    const cf_control_socket_t *http_server = global_option_get_control_socket();

    if (http_server->path == NULL)
        return 0;

    size_t threads = http_server->threads;
    if (threads < 1)
        threads = 1;
    if (threads > CONTROL_SOCKET_THREADS_MAX)
        threads = CONTROL_SOCKET_THREADS_MAX;

    httpd_listen = httpd_listen_init();
    if (httpd_listen == NULL) {
        ERROR("Failed to allocate the control socket listener.");
        return -1;
    }

    httpd_listen_unix_t options = {
        .path = http_server->path,
        .group = http_server->group,
        .perms = (mode_t)http_server->perms,
        .remove_stale = http_server->delete,
    };
    int status = httpd_listen_unix(httpd_listen, &options);
    if ((status != 0) && (options.group != NULL) && ((errno == EINVAL) || (errno == EPERM))) {
        /* Not being able to set the group is not fatal: the socket is left
         * with the group of the process. */
        if (errno == EINVAL) {
            WARNING("No such group '%s': the group of the control socket '%s' is not changed.",
                    options.group, http_server->path);
        } else {
            WARNING("Failed to set the group '%s' of the control socket '%s': %s",
                    options.group, http_server->path, STRERRNO);
        }
        options.group = NULL;
        status = httpd_listen_unix(httpd_listen, &options);
    }
    if (status != 0) {
        /* The library does not log: its errors are reported here. */
        if (errno == EEXIST) {
            ERROR("Failed to open the control socket '%s': the file exists and it is not "
                  "a socket.", http_server->path);
        } else if (errno == EADDRINUSE) {
            ERROR("Failed to open the control socket '%s': it is in use%s.", http_server->path,
                  http_server->delete ? " by another process" : ", see the 'delete' option");
        } else {
            ERROR("Failed to open the control socket '%s': %s", http_server->path, STRERRNO);
        }
        httpd_listen_free(httpd_listen);
        httpd_listen = NULL;
        return -1;
    }

    /* The socket file is removed when the server stops. */
    httpd_sock_file = http_server->path;

    httpds = calloc(threads, sizeof(*httpds));
    httpd_threads = calloc(threads, sizeof(*httpd_threads));
    if ((httpds == NULL) || (httpd_threads == NULL)) {
        ERROR("Failed to allocate the control socket servers.");
        http_server_stop();
        return -1;
    }

    /* With several servers each one accepts a single connection every time,
     * to spread the connections among the threads. */
    httpd_config_t config = {
        .max_clients = HTTP_MAX_CONNECTIONS,
        .max_accept = threads > 1 ? 1 : 0,
        .request_cb = httpd_request,
    };

    const char *name = "httpd listen";

    for (size_t i = 0; i < threads; i++) {
        httpds[i] = httpd_init(httpd_listen, &config);
        if (httpds[i] == NULL) {
            ERROR("Failed to initialize the control socket server: %s", STRERRNO);
            http_server_stop();
            return -1;
        }
        httpd_num++;

        pthread_attr_t attr;
        pthread_attr_init(&attr);
        set_thread_setaffinity(&attr, name);

        status = pthread_create(&httpd_threads[i], &attr, httpd_server, httpds[i]);
        pthread_attr_destroy(&attr);
        if (status != 0) {
            ERROR("pthread_create failed: %s", STRERROR(status));
            http_server_stop();
            return -1;
        }

        set_thread_name(httpd_threads[i], name);

        httpd_threads_num++;
    }

    return 0;
}

int http_server_shutdown(void)
{
    http_server_stop();

    return 0;
}
