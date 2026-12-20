// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "libhttp/httpd.h"
#include "libutils/common.h"

/* Maximum number of segments of a path: a longer one has no route. */
#define ROUTE_SEGMENTS_MAX 32

/* Returns the length of the segment that starts at str. */
static inline size_t route_segment_len(const char *str)
{
    return strcspn(str, "/");
}

/* Splits a path in place. Returns the number of segments or -1 if there are
 * too many. */
static int route_path_split(char *path, char **segments, size_t size)
{
    size_t n = 0;
    char *ptr = path;

    while (true) {
        while (*ptr == '/')
            ptr++;
        if (*ptr == '\0')
            break;
        if (n >= size)
            return -1;
        segments[n++] = ptr;
        ptr += route_segment_len(ptr);
        if (*ptr == '\0')
            break;
        *ptr = '\0';
        ptr++;
    }

    return (int)n;
}

/* Returns true if the segments match the pattern. The index of the segments
 * captured by the pattern are stored in captured and their number in
 * num_captured. */
static bool route_match(const char *pattern, char **segments, size_t num,
                        size_t *captured, size_t *num_captured)
{
    size_t n = 0;
    size_t ncaptured = 0;
    const char *ptr = pattern;

    while (true) {
        while (*ptr == '/')
            ptr++;
        if (*ptr == '\0')
            break;
        if (n >= num)
            return false;

        size_t len = route_segment_len(ptr);
        if ((len == 2) && (ptr[0] == '{') && (ptr[1] == '}')) {
            if (ncaptured >= HTTPD_ROUTE_PARAMS_MAX)
                return false;
            captured[ncaptured++] = n;
        } else if ((strlen(segments[n]) != len) || (memcmp(segments[n], ptr, len) != 0)) {
            return false;
        }

        n++;
        ptr += len;
    }

    if (n != num)
        return false;

    *num_captured = ncaptured;
    return true;
}

/* Sends the 405 response, which must tell the methods of the resource (RFC
 * 9110 section 15.5.6). */
static void route_not_allowed(httpd_request_t *request, unsigned int methods)
{
    /* The longest list has all the methods. */
    char allow[128];
    size_t len = 0;

    /* Every bit of the mask: the bits that are not a method have no name. */
    for (unsigned int method = 0; method < sizeof(methods) * CHAR_BIT; method++) {
        if (!(methods & (1U << method)))
            continue;
        const char *name = http_method_str((http_method_t)method);
        if (name == NULL)
            continue;
        size_t name_len = strlen(name);
        if (len + name_len + 3 > sizeof(allow))
            break;
        if (len > 0) {
            allow[len++] = ',';
            allow[len++] = ' ';
        }
        memcpy(allow + len, name, name_len);
        len += name_len;
    }
    allow[len] = '\0';

    http_header_t headers[] = {
        { .name = "Allow", .value = allow }
    };
    http_header_view_t view = HTTP_HEADER_VIEW(headers);

    httpd_response(request, 405, &view, NULL, 0);
}

void httpd_route(const httpd_route_t *routes, size_t num, httpd_request_t *request,
                 void *user_data)
{
    if (request == NULL)
        return;

    if ((routes == NULL) || (request->path == NULL)) {
        httpd_response(request, 404, NULL, NULL, 0);
        return;
    }

    /* The path of the request is not changed: the segments, and later the
     * parameters, are strings of this copy. */
    char *path = strdup(request->path);
    if (path == NULL) {
        httpd_response(request, 500, NULL, NULL, 0);
        return;
    }

    char *segments[ROUTE_SEGMENTS_MAX];
    int nsegments = route_path_split(path, segments, STATIC_ARRAY_SIZE(segments));
    if (nsegments < 0) {
        free(path);
        httpd_response(request, 404, NULL, NULL, 0);
        return;
    }

    unsigned int method = 1U << request->method;
    /* Methods of all the routes of the path. */
    unsigned int methods = 0;

    const httpd_route_t *found = NULL;
    size_t captured[HTTPD_ROUTE_PARAMS_MAX];
    size_t ncaptured = 0;
    /* The first route for GET, which is used for HEAD if it has no route. */
    const httpd_route_t *found_get = NULL;
    size_t captured_get[HTTPD_ROUTE_PARAMS_MAX];
    size_t ncaptured_get = 0;

    for (size_t i = 0; i < num; i++) {
        const httpd_route_t *route = &routes[i];
        if ((route->pattern == NULL) || (route->handler == NULL))
            continue;

        size_t route_captured[HTTPD_ROUTE_PARAMS_MAX];
        size_t route_ncaptured = 0;
        if (!route_match(route->pattern, segments, (size_t)nsegments,
                         route_captured, &route_ncaptured))
            continue;

        methods |= route->methods;

        if ((found == NULL) && (route->methods & method)) {
            found = route;
            ncaptured = route_ncaptured;
            memcpy(captured, route_captured, sizeof(captured));
        }
        if ((found_get == NULL) && (route->methods & HTTPD_METHOD(GET))) {
            found_get = route;
            ncaptured_get = route_ncaptured;
            memcpy(captured_get, route_captured, sizeof(captured_get));
        }
    }

    if (methods & HTTPD_METHOD(GET))
        methods |= HTTPD_METHOD(HEAD);

    if ((found == NULL) && (request->method == HTTP_METHOD_HEAD) && (found_get != NULL)) {
        found = found_get;
        ncaptured = ncaptured_get;
        memcpy(captured, captured_get, sizeof(captured));
    }

    if (found == NULL) {
        if (methods != 0) {
            route_not_allowed(request, methods);
        } else {
            httpd_response(request, 404, NULL, NULL, 0);
        }
        free(path);
        return;
    }

    for (size_t i = 0; i < ncaptured; i++) {
        char *param = segments[captured[i]];
        /* A segment of a path: '+' is not a space. */
        /* Once decoded it is not always a segment: a handler that uses it as
         * the name of a file would leave its directory with "..", or with an
         * encoded '/' ("%2F"). */
        if ((http_url_decode(param, param, false) != 0) || (strcmp(param, ".") == 0) ||
            (strcmp(param, "..") == 0) || (strchr(param, '/') != NULL)) {
            request->num_params = 0;
            httpd_response(request, 400, NULL, NULL, 0);
            free(path);
            return;
        }
        request->params[i] = param;
    }
    request->num_params = ncaptured;

    found->handler(request, user_data);

    /* The parameters are not valid anymore. */
    for (size_t i = 0; i < ncaptured; i++)
        request->params[i] = NULL;
    request->num_params = 0;

    free(path);
}
