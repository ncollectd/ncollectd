// SPDX-License-Identifier: GPL-2.0-only

#include "ncollectd.h"


#include "libutils/common.h"
#include "libhttp/http.h"
#include "libmdb/strlist.h"
#include "libmdb/series_list.h"
#include "libmdb/fam_list.h"
#include "libformat/notification_json.h"

#include "ncollectdctl/client.h"
#include "libxson/tree.h"

/* The server is the local daemon chosen by the user and the size of its
 * responses depends on the number of metrics: do not limit them. */
#define CLIENT_RESPONSE_MAX_SIZE SIZE_MAX

struct client_s {
    /* It connects to the socket in the first request and it keeps the
     * connection for the next ones. */
    http_client_t *http_client;
};

client_t *client_create(char *path)
{
    if (path == NULL)
        return NULL;

    client_t *client = calloc(1, sizeof(*client));
    if (client == NULL)
        return NULL;

    http_client_config_t config = {
        .timeout = TIME_T_TO_CDTIME_T(30),
        .max_content_length = CLIENT_RESPONSE_MAX_SIZE,
    };
    client->http_client = http_client_init_unix(path, &config);
    if (client->http_client == NULL) {
        free(client);
        return NULL;
    }

    return client;
}

void client_destroy(client_t *client)
{
    if (client == NULL)
        return;

    http_client_free(client->http_client);
    free(client);
}

/* Sends a request. On success the content of the response, which the caller
 * frees, is stored in response_content. */
static int client_http_request(client_t *client, http_method_t method, char *path,
                               char *content_type, char *content, size_t content_length,
                               char **response_content, size_t *response_content_length)
{
    if (client == NULL)
        return -1;

    http_header_t headers[] = {
        { .name = "Accept", .value = "application/json" },
        { .name = "Content-Type", .value = content_type },
    };
    http_request_t request = {
        .method = method,
        .target = path,
        .version = HTTP_VERSION_1_1,
        /* the Content-Type is the last one */
        .headers.num = content_type != NULL ? 2 : 1,
        .headers.ptr = headers,
        .content_length = content_length,
        .content = content
    };

    http_response_t response = {0};
    http_error_t error = http_client_fetch(client->http_client, &request, &response);
    if (error != HTTP_OK) {
        int err = http_client_errno(client->http_client);
        fprintf(stderr, "Request \"%s\" failed: %s.\n", path,
                        error == HTTP_ERROR_SOCKET ? STRERROR(err) : http_strerror(error));
        return -1;
    }

    if (response.status_code != 200) {
        /* The content is the error message of the server. */
        const char *reason = http_status_reason(response.status_code);
        if (response.content_length > 0) {
            fprintf(stderr, "Server error: %d %s: %.*s\n", response.status_code,
                            reason != NULL ? reason : "", (int)response.content_length,
                            (const char *)response.content);
        } else {
            fprintf(stderr, "Server error: %d %s\n", response.status_code,
                            reason != NULL ? reason : "");
        }
        http_response_reset(&response);
        return -1;
    }

    *response_content = http_response_take_content(&response, response_content_length);
    http_response_reset(&response);

    return 0;
}

int client_http_get(client_t *client, char *path, char **content, size_t *content_length)
{
    return client_http_request(client, HTTP_METHOD_GET, path, NULL, NULL, 0,
                               content, content_length);
}

int client_http_post(client_t *client, char *path, char *content_type,
                                       char *request_content, size_t request_content_length,
                                       char **response_content, size_t *response_content_length)
{
    return client_http_request(client, HTTP_METHOD_POST, path, content_type,
                               request_content, request_content_length,
                               response_content, response_content_length);
}

static strlist_t *client_get_plugins(client_t *client, char *path)
{
    if (client == NULL)
        return NULL;

    char *content = NULL;
    size_t content_length = 0;

    int status = client_http_get(client, path, &content, &content_length);
    if (status != 0)
        return NULL;

    if ((content_length > 0) && (content != NULL)) {
        strlist_t *list = mdb_strlist_parse(content, content_length);
        free(content);
        if (list != NULL)
            return list;
    }

    return NULL;
}

strlist_t *client_get_plugins_readers(client_t *client)
{
    return client_get_plugins(client, "/api/v1/readers");
}

strlist_t *client_get_plugins_writers(client_t *client)
{
    return client_get_plugins(client, "/api/v1/writers");
}

strlist_t *client_get_plugins_loggers(client_t *client)
{
    return client_get_plugins(client, "/api/v1/loggers");
}

strlist_t *client_get_plugins_notificators(client_t *client)
{
    return client_get_plugins(client, "/api/v1/notificators");
}

#if 0
response_values_list_t *client_get_values(client_t *client,

        start
        end
        matches_list_t
{
    "/api/v1/read"
  int64 start_timestamp_ms = 1;
  int64 end_timestamp_ms = 2;
  repeated prometheus.LabelMatcher matchers = 3;
  prometheus.ReadHints hints = 4;

    return NULL;
}

client_post_values
client_write
    "/api/v1/write"
client_post_notification
client_notification
    "/api/v1/notification"

client_query
    "/api/v1/query"

client_query_range
    "/api/v1/query_range"
#endif

mdb_series_list_t *client_get_series(client_t *client)
{
    if (client == NULL)
        return NULL;

    char *content = NULL;
    size_t content_length = 0;

    int status = client_http_get(client, "/api/v1/series", &content, &content_length);
    if (status != 0)
        return NULL;

    if ((content_length > 0) && (content != NULL)) {
        mdb_series_list_t *list = mdb_series_list_parse(content, content_length);
        free(content);
        if (list != NULL) {
            return list;
        }
    }

    return NULL;
}
#if 0
response_metric_families_list_t *client_get_metric_families(client_t *client)
{
    if (client == NULL)
        return NULL;

    char *content = NULL;
    size_t content_length = 0;

    int status = client_http_get(client, "/api/v1/metric-families", &content, &content_length);
    if (status != 0)
        return NULL;

    if ((content_length > 0) && (content != NULL)) {
        response_metric_families_list_t *list = response_metric_families_list_parse(content,
                                                                                    content_length);
        free(content);
        if (list != NULL)
            return list;
    }

    return NULL;

}
#endif

mdb_family_metric_list_t *client_get_family_metrics(client_t *client)
{
    if (client == NULL)
        return NULL;

    char *content = NULL;
    size_t content_length = 0;

    int status = client_http_get(client, "/api/v1/family_metrics", &content, &content_length);
    if (status != 0)
        return NULL;

    if ((content_length > 0) && (content != NULL)) {
        mdb_family_metric_list_t *list = mdb_family_metric_list_parse(content, content_length);
        free(content);
        if (list != NULL)
            return list;
    }

    return NULL;
}

strlist_t *client_get_metrics(client_t *client)
{
    if (client == NULL)
        return NULL;

    char *content = NULL;
    size_t content_length = 0;

    int status = client_http_get(client, "/api/v1/metrics", &content, &content_length);
    if (status != 0)
        return NULL;

    if ((content_length > 0) && (content != NULL)) {
        strlist_t *list = mdb_strlist_parse(content, content_length);
        free(content);
        if (list != NULL)
            return list;
    }

    return NULL;
}

strlist_t *client_get_metric_labels(client_t *client, char *metric)
{
    if (client == NULL)
        return NULL;
    if (metric == NULL)
        return NULL;

    char path[1024];
    ssnprintf(path, sizeof(path), "/api/v1/metric/%s/labels", metric);

    char *content = NULL;
    size_t content_length = 0;

    int status = client_http_get(client, path, &content, &content_length);
    if (status != 0)
        return NULL;

    if ((content_length > 0) && (content != NULL)) {
        strlist_t *list = mdb_strlist_parse(content, content_length);
        free(content);
        if (list != NULL)
            return list;
    }

    return NULL;
}

strlist_t *client_get_metric_label_values(client_t *client, char *metric, char *label)
{
    if (client == NULL)
        return NULL;
    if (metric == NULL)
        return NULL;
    if (label == NULL)
        return NULL;

    char path[1024];
    ssnprintf(path, sizeof(path), "/api/v1/metric/%s/label/%s", metric, label);

    char *content = NULL;
    size_t content_length = 0;

    int status = client_http_get(client, path, &content, &content_length);
    if (status != 0)
        return NULL;

    if ((content_length > 0) && (content != NULL)) {
        strlist_t *list = mdb_strlist_parse(content, content_length);
        free(content);
        if (list != NULL)
            return list;
    }

    return NULL;
}

static int client_query_range(client_t *client, const char *query, const char *start,
                              const char *end, const char *step, const char *consolidation,
                              char **response, size_t *response_length)
{
    if ((client == NULL) || (query == NULL))
        return -1;

    strbuf_t buf = STRBUF_CREATE;

    strbuf_putstr(&buf, "query=");
    strbuf_puturlencode(&buf, query);
    if (start != NULL) {
        strbuf_putstr(&buf, "&start=");
        strbuf_puturlencode(&buf, start);
    }
    if (end != NULL) {
        strbuf_putstr(&buf, "&end=");
        strbuf_puturlencode(&buf, end);
    }
    if (step != NULL) {
        strbuf_putstr(&buf, "&step=");
        strbuf_puturlencode(&buf, step);
    }

    if (consolidation != NULL) {
        strbuf_putstr(&buf, "&consolidation=");
        strbuf_puturlencode(&buf, consolidation);
    }

    int status = client_http_post(client, "/api/v1/query_range",
                                          "application/x-www-form-urlencoded",
                                          buf.ptr, strbuf_len(&buf), response, response_length);
    strbuf_destroy(&buf);

    if (status != 0)
        return -1;

    if ((*response == NULL) || (*response_length == 0))
        return -1;

    return 0;
}

mdb_values_list_t *client_post_query_range(client_t *client, char *query, char *start,
                                                             char *end, char *step)
{
    char *response = NULL;
    size_t response_length = 0;

    if (client_query_range(client, query, start, end, step, NULL, &response, &response_length) != 0)
        return NULL;

    mdb_values_list_t *vl = mdb_values_list_parse(response, response_length);
    free(response);
    return vl;
}

mql_value_t *client_post_query_range_value(client_t *client, const char *query,
                                           const char *start, const char *end, const char *step,
                                           const char *consolidation)
{
    char *response = NULL;
    size_t response_length = 0;

    if (client_query_range(client, query, start, end, step, consolidation, &response,
                           &response_length) != 0)
        return NULL;

    mql_value_t *value = mql_value_parse(response, response_length);
    free(response);
    return value;
}

mdb_values_list_t *client_post_query(client_t *client, char *query, char *time)
{
    if (client == NULL)
        return NULL;
    if (query == NULL)
        return NULL;

    strbuf_t buf = STRBUF_CREATE;

    strbuf_putstr(&buf, "query=");
    strbuf_puturlencode(&buf, query);
    if (time != NULL) {
        strbuf_putstr(&buf, "&time=");
        strbuf_puturlencode(&buf, time);
    }

    char *response= NULL;
    size_t response_length = 0;

    int status = client_http_post(client, "/api/v1/query", "application/x-www-form-urlencoded",
                                          buf.ptr, strbuf_len(&buf), &response, &response_length);
    if (status != 0) {
        strbuf_destroy(&buf);
        return NULL;
    }

    strbuf_destroy(&buf);

    if ((response_length > 0) && (response != NULL)) {
        mdb_values_list_t *vl = mdb_values_list_parse(response, response_length);
        free(response);
        if (vl != NULL)
            return vl;
    }


    return NULL;
}

int client_post_write(client_t *client, char *data, size_t data_len)
{
    if (data == NULL)
        return -1;
    if (data_len == 0)
        return -1;

    char *response= NULL;
    size_t response_length = 0;

    int status = client_http_post(client, "/api/v1/write", "text/plain",
                                          data, data_len, &response, &response_length);
    if (status != 0)
        return -1;

    if ((response_length > 0) && (response != NULL)) {

    }

    return 0;
}

int client_post_notification(client_t *client, notification_t *n)
{
    if (n == NULL)
        return -1;

    strbuf_t buf = STRBUF_CREATE;

    int status = notification_json(&buf, n);
    if (status != 0)
        return -1;

    char *response= NULL;
    size_t response_length = 0;
    status = client_http_post(client, "/api/v1/notification", "application/json",
                                      buf.ptr, strbuf_len(&buf), &response, &response_length);
    if (status != 0) {
        strbuf_destroy(&buf);
        return -1;
    }

    if ((response_length > 0) && (response != NULL)) {

    }

    strbuf_destroy(&buf);

    return 0;
}

xson_value_t *client_get_notification_rules(client_t *client)
{
    if (client == NULL)
        return NULL;

    char *content = NULL;
    size_t content_length = 0;

    int status = client_http_get(client, "/api/v1/notification_rules", &content, &content_length);
    if (status != 0)
        return NULL;

    if ((content_length == 0) || (content == NULL)) {
        free(content);
        return NULL;
    }

    /* the parser needs a string */
    char *str = strndup(content, content_length);
    free(content);
    if (str == NULL)
        return NULL;

    char errbuf[256] = "";
    xson_value_t *rules = xson_tree_parser(str, errbuf, sizeof(errbuf));
    free(str);

    return rules;
}
