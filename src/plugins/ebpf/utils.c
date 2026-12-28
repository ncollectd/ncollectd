// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) Tobias Waldekranz
// SPDX-FileContributor: Tobias Waldekranz <tobias at waldekranz.com>

// From https://github.com/wkz/ply

#pragma GCC diagnostic ignored "-Wunused-result"

#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ply.h"
#include "internal.h"

int ply_debug;

static void strkill(char *str, char kill)
{
    char *r, *w;

    for (r = w = str; *r; r++) {
        if (*r == kill)
            continue;

        *w++ = *r;
    }

    *w = '\0';
}

int strtonum(const char *_str, int64_t *s64, uint64_t *u64)
{
    char *str = strdup(_str);
    if (!str)
        return 0;

    strkill(str, '_');

    errno = 0;
    if (*str == '-') {
        *s64 = strtoll(str, NULL, 0);
        if (!errno) {
            free(str);
            return -1;  
        }
    } else if (strstr(str, "0b") == str) {
        *u64 = strtoull(&str[2], NULL, 2);
        if (!errno) {
            free(str);
            return 1;
        }
    } else {
        *u64 = strtoull(str, NULL, 0);
        if (!errno) {
            free(str);
            return 1;
        }
    }

    free(str);

    return 0;
}

/* Number of possible CPUs, i.e. the highest CPU id + 1: per-CPU data,
 * like perf event arrays, is indexed by the CPU id and CPUs can be put
 * online after the programs are loaded. */
int cpus_possible(void)
{
    int ncpus = 0;
    char line[256];

    FILE *fp = fopen("/sys/devices/system/cpu/possible", "r");
    if (fp) {
        if (fgets(line, sizeof(line), fp)) {
            size_t len = strlen(line);

            /* the format is a list of ranges, e.g. "0-3,8-11" */
            while ((len > 0) && !isdigit((unsigned char)line[len - 1]))
                len--;
            line[len] = '\0';
            while ((len > 0) && isdigit((unsigned char)line[len - 1]))
                len--;

            if (line[len] != '\0')
                ncpus = atoi(&line[len]) + 1;
        }
        fclose(fp);
    }

    if (ncpus <= 0)
        ncpus = sysconf(_SC_NPROCESSORS_CONF);

    return ncpus;
}

int isstring(const char *data, size_t len)
{
    size_t i;

    if (len == 0)
        return 0;

    /* All characters up to a '\0' must be printable. */
    for (i = 0; (i < (len - 1)) && data[i]; i++)
        if (!isprint((unsigned char)data[i]))
            return 0;

    /* There must be at least one '\0', after which only more
     * '\0's may follow. */
    for (; i < len; i++)
        if (data[i])
            return 0;

    return 1;
}

FILE *fopenf(const char *mode, const char *fmt, ...)
{
    va_list ap;
    FILE *fp;
    char *path = NULL;
    int ret;

    va_start(ap, fmt);
    ret = vasprintf(&path, fmt, ap);
    va_end(ap);
    if (ret < 0)
        return NULL;

    fp = fopen(path, mode);
    free(path);
    return fp;
}

struct ast_fprint_info {
    FILE *fp;
    int indent;
};

static int __ast_fprint_pre(struct node *n, void *_info)
{
    struct ast_fprint_info *info = _info;

    fprintxf(NULL, info->fp, "%*s%N", info->indent, "", n);

    if (n->sym && n->sym->type)
        fprintxf(NULL, info->fp, "%T", n->sym->type);

    fputc('\n', info->fp);

    if (n->ntype == N_EXPR)
        info->indent += 4;

    return 0;
}

static int __ast_fprint_post(struct node *n, void *_info)
{
    struct ast_fprint_info *info = _info;

    if (n->ntype == N_EXPR)
        info->indent -= 4;

    return 0;
}

void ast_fprint(FILE *fp, struct node *root)
{
    struct ast_fprint_info info = {
        .fp = fp,
    };

    node_walk(root, __ast_fprint_pre, __ast_fprint_post, &info);
    fputc('\n', fp);        
}

char *strorder(int n, char *buf, size_t buflen)
{
    switch (n) {
    case 1:
        snprintf(buf, buflen, "1st");
        break;
    case 2:
        snprintf(buf, buflen, "2nd");
        break;
    case 3:
        snprintf(buf, buflen, "3rd");
        break;
    default:
        snprintf(buf, buflen, "%dth", n);
        break;
    }

    return buf;
}
