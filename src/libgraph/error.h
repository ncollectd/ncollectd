/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include <stdio.h>

/* The functions with an errbuf leave there, on error, a message. It is always
 * of this size. */
#define GRAPH_ERROR_SIZE 1024

#include <stdarg.h>

/* Write the message of an error in errbuf, of GRAPH_ERROR_SIZE bytes. It returns what
 * snprintf returns: the length of the message, also if it is cut. */
__attribute__((format(printf, 2, 3)))
static inline int graph_error(char *errbuf, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    int len = vsnprintf(errbuf, GRAPH_ERROR_SIZE, format, ap);
    va_end(ap);
    return len;
}
