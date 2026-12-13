// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2010 Håko J Dugstad Johnsen
// SPDX-FileCopyrightText: Copyright (C) 2010 Sebastian Harl
// SPDX-FileContributor: Håko J Dugstad Johnsen <hakon-dugstad.johnsen at telenor.com>
// SPDX-FileContributor: Sebastian "tokkee" Harl <sh at tokkee.org>

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include <assert.h>
#include <errno.h>

#ifdef NAN_STATIC_DEFAULT
#include <math.h>
#elif defined(NAN_STATIC_ISOC)
#ifndef __USE_ISOC99
#define DISABLE_ISOC99 1
#define __USE_ISOC99 1
#endif
#include <math.h>
#ifdef DISABLE_ISOC99
#undef DISABLE_ISOC99
#undef __USE_ISOC99
#endif
/* #endif NAN_STATIC_ISOC */
#elif NAN_ZERO_ZERO
#include <math.h>
#ifdef NAN
#undef NAN
#endif
#define NAN (0.0 / 0.0)
#ifndef isnan
#define isnan(f) ((f) != (f))
#endif /* !defined(isnan) */
#ifndef isfinite
#define isfinite(f) (((f) - (f)) == 0.0)
#endif
#ifndef isinf
#define isinf(f) (!isfinite(f) && !isnan(f))
#endif
#endif /* NAN_ZERO_ZERO */

#include <sys/socket.h>
#include <sys/un.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef HAVE_GETOPT_H
#    include <getopt.h>
#elif !defined(HAVE_GETOPT_LONG)
#    include "libutils/getopt_long.h"
#endif

#include "libutils/table.h"

#ifndef UNIX_PATH_MAX
#define UNIX_PATH_MAX sizeof(((struct sockaddr_un *)0)->sun_path)
#endif

#define STATIC_ARRAY_SIZE(a) (sizeof(a) / sizeof(*(a)))

#ifndef PREFIX
#define PREFIX "/opt/" PACKAGE_NAME
#endif

#ifndef LOCALSTATEDIR
#define LOCALSTATEDIR PREFIX "/var"
#endif

#define DEFAULT_SOCK LOCALSTATEDIR "/run/" PACKAGE_NAME "-unixsock"

typedef enum {
    OUTPUT_FORMAT_TXT,
    OUTPUT_FORMAT_JSON,
    OUTPUT_FORMAT_JSON_PRETTY,
    OUTPUT_FORMAT_YAML,
    OUTPUT_FORMAT_TABLE
} output_format_type_t;

typedef struct {
    output_format_type_t output_format;
    table_style_type_t table_style;
} output_format_t;

int get_default_output_format(output_format_t *fmt);

int set_output_format(output_format_t *fmt, char *format);

int get_default_unix_socket(char *unix_socket);

int set_unix_socket(char *unix_socket, char *path);
