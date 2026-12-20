// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <stdint.h>

#include "libhttp/http.h"
#include "libhttp/internal.h"

const char *http_status_reason(int status_code)
{
    switch (status_code) {
    case 100:
        return "Continue";
    case 101:
        return "Switching Protocols";
    case 103:
        return "Early Hints";
    case 200:
        return "OK";
    case 201:
        return "Created";
    case 202:
        return "Accepted";
    case 203:
        return "Non-Authoritative Information";
    case 204:
        return "No Content";
    case 205:
        return "Reset Content";
    case 206:
        return "Partial Content";
    case 300:
        return "Multiple Choices";
    case 301:
        return "Moved Permanently";
    case 302:
        return "Found";
    case 303:
        return "See Other";
    case 304:
        return "Not Modified";
    case 305:
        return "Use Proxy";
    case 307:
        return "Temporary Redirect";
    case 308:
        return "Permanent Redirect";
    case 400:
        return "Bad Request";
    case 401:
        return "Unauthorized";
    case 402:
        return "Payment Required";
    case 403:
        return "Forbidden";
    case 404:
        return "Not Found";
    case 405:
        return "Method Not Allowed";
    case 406:
        return "Not Acceptable";
    case 407:
        return "Proxy Authentication Required";
    case 408:
        return "Request Timeout";
    case 409:
        return "Conflict";
    case 410:
        return "Gone";
    case 411:
        return "Length Required";
    case 412:
        return "Precondition Failed";
    case 413:
        return "Payload Too Large";
    case 414:
        return "URI Too Long";
    case 415:
        return "Unsupported Media Type";
    case 416:
        return "Range Not Satisfiable";
    case 417:
        return "Expectation Failed";
    case 421:
        return "Misdirected Request";
    case 425:
        return "Too Early";
    case 426:
        return "Upgrade Required";
    case 428:
        return "Precondition Required";
    case 429:
        return "Too Many Requests";
    case 431:
        return "Request Header Fields Too Large";
    case 451:
        return "Unavailable For Legal Reasons";
    case 500:
        return "Internal Server Error";
    case 501:
        return "Not Implemented";
    case 502:
        return "Bad Gateway";
    case 503:
        return "Service Unavailable";
    case 504:
        return "Gateway Timeout";
    case 505:
        return "HTTP Version Not Supported";
    case 506:
        return "Variant Also Negotiates";
    case 510:
        return "Not Extended";
    case 511:
        return "Network Authentication Required";
    }

    /* Status codes without a standard reason phrase: use the name of the
     * class (RFC 9110 section 15). */
    switch (status_code / 100) {
    case 1:
        return "Informational";
    case 2:
        return "Successful";
    case 3:
        return "Redirection";
    case 4:
        return "Client Error";
    case 5:
        return "Server Error";
    }

    /* Not a valid status code. */
    return NULL;
}

const char *http_method_str(http_method_t method)
{
    switch(method) {
    case HTTP_METHOD_GET:
        return "GET";
    case HTTP_METHOD_PUT:
        return "PUT";
    case HTTP_METHOD_POST:
        return "POST";
    case HTTP_METHOD_HEAD:
        return "HEAD";
    case HTTP_METHOD_PATCH:
        return "PATCH";
    case HTTP_METHOD_TRACE:
        return "TRACE";
    case HTTP_METHOD_DELETE:
        return "DELETE";
    case HTTP_METHOD_OPTIONS:
        return "OPTIONS";
    case HTTP_METHOD_CONNECT:
        return "CONNECT";
    case HTTP_METHOD_UNKNOWN:
        return NULL;
    }
    return NULL;
}

const char *http_version_str(http_version_t version)
{
    switch(version) {
    case HTTP_VERSION_1_0:
        return "HTTP/1.0";
    case HTTP_VERSION_1_1:
        return "HTTP/1.1";
    case HTTP_VERSION_UNKNOWN:
        return NULL;
    }
    return NULL;
}

const char *http_strerror(http_error_t error)
{
    switch (error) {
    case HTTP_OK:
        return "success";
    case HTTP_ERROR_TIMEOUT:
        return "timed out waiting for the server";
    case HTTP_ERROR_INVALID_REQUEST:
        return "the request is not valid";
    case HTTP_ERROR_INVALID_RESPONSE:
        return "the response of the server is not valid";
    case HTTP_ERROR_TOO_LARGE:
        return "the response of the server is too large";
    case HTTP_ERROR_CLOSED:
        return "the server closed the connection";
    case HTTP_ERROR_NOT_CONNECTED:
        return "the connection cannot be used for another request";
    case HTTP_ERROR_NO_MEMORY:
        return "out of memory";
    case HTTP_ERROR_SOCKET:
        return "socket error";
    case HTTP_ERROR_RESOLVE:
        return "the name of the server cannot be resolved";
    case HTTP_ERROR_ABORTED:
        return "the request was aborted";
    }
    return "unknown error";
}

int http_parse_content_length(const char *number, size_t length, size_t *value)
{
    if (length == 0)
        return -1;

    size_t ret = 0;
    for (size_t i = 0; i < length; i++) {
        if ((number[i] < '0') || (number[i] > '9'))
            return -1;
        size_t digit = (size_t)(number[i] - '0');
        if (ret > (SIZE_MAX - digit) / 10) {
            ret = SIZE_MAX;
        } else {
            ret = ret * 10 + digit;
        }
    }

    *value = ret;
    return 0;
}
