// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (C) 2006,2007  Florian Forster
// SPDX-FileContributor: Florian Forster <octo at collectd.org>

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libconfig/config.h"
#include "libconfig/aux_types.h"
#define YYSTYPE  CONFIG_YYSTYPE
#define YYLTYPE  CONFIG_YYLTYPE
#include "libconfig/parser.h"
#include "libconfig/scanner.h"
#include "libutils/strbuf.h"

void config_scanner_ml_free(yyscan_t yyscanner);

static config_file_t *config_get_file_ref(config_file_t *file)
{
    if (file == NULL)
        return NULL;
    file->refcnt++;
    return file;
}

static config_item_t *config_parse_fh(FILE *fh, config_file_t *file)
{
    if (fh == NULL)
        return NULL;

    yyscan_t scanner;
    config_yy_extra_t extra = {0};
    config_status_t ostatus = {0};

    extra.file = file;

    config_yylex_init_extra(&extra, &scanner);
//  config_yyset_debug(1, scanner);

    config_yyrestart(fh, scanner);
    config_yyset_in(fh, scanner);

    int status = config_yyparse(scanner, &ostatus);
    if (status != 0) {
        fprintf(stderr, "yyparse failed %i: %s\n", status, ostatus.error);
        config_scanner_ml_free(scanner);
        config_yylex_destroy(scanner);
        return NULL;
    }

    config_item_t *ret = ostatus.root;
    config_yyset_in((FILE *)0, scanner);

    config_yylex_destroy(scanner);

    return ret;
}

config_item_t *config_parse_file(const char *file)
{
    size_t file_len = strlen(file);
    config_file_t *c_file = malloc(sizeof(config_file_t) + file_len + 1);
    if (c_file == NULL) {
        fprintf(stderr, "'%s' malloc failed: %s\n", file, strerror(errno));
        return NULL;
    }
    /* Hold a reference while parsing, so freeing partial items on a parse
     * error does not release the file. */
    c_file->refcnt = 1;
    memcpy(c_file->name, file, file_len + 1);

    FILE *fh = fopen(file, "r");
    if (fh == NULL) {
        fprintf(stderr, "fopen (%s) failed: %s\n", file, strerror(errno));
        free(c_file);
        return NULL;
    }

    config_item_t *ret = config_parse_fh(fh, c_file);
    fclose(fh);

    c_file->refcnt--;
    if (c_file->refcnt <= 0)
        free(c_file);

    return ret;
}

config_item_t *config_parse_buffer(char *buffer, size_t size)
{
    const char *file = "buffer";
    size_t file_len = strlen(file);
    config_file_t *c_file = malloc(sizeof(config_file_t) + file_len + 1);
    if (c_file == NULL) {
        fprintf(stderr, "'%s' malloc failed: %s\n", file, strerror(errno));
        return NULL;
    }
    /* Hold a reference while parsing, so freeing partial items on a parse
     * error does not release the file. */
    c_file->refcnt = 1;
    memcpy(c_file->name, file, file_len + 1);

    FILE *fh = fmemopen(buffer, size, "r");
    if (fh == NULL) {
        fprintf(stderr, "fopen (%s) failed: %s\n", file, strerror(errno));
        free(c_file);
        return NULL;
    }

    config_item_t *ret = config_parse_fh(fh, c_file);
    fclose(fh);

    c_file->refcnt--;
    if (c_file->refcnt <= 0)
        free(c_file);

    return ret;
}

config_item_t *config_clone(const config_item_t *ci_orig) /* FIXME */
{
    config_item_t *ci_copy = calloc(1, sizeof(*ci_copy));
    if (ci_copy == NULL) {
        fprintf(stderr, "calloc failed.\n");
        return NULL;
    }
    ci_copy->values = NULL;
    ci_copy->parent = NULL;
    ci_copy->children = NULL;

    ci_copy->key = strdup(ci_orig->key);
    if (ci_copy->key == NULL) {
        fprintf(stderr, "strdup failed.\n");
        free(ci_copy);
        return NULL;
    }

    ci_copy->file = config_get_file_ref(ci_orig->file); /* FIXME */
    ci_copy->lineno = ci_orig->lineno;

    if (ci_orig->values_num > 0) {
        ci_copy->values = calloc(ci_orig->values_num, sizeof(*ci_copy->values));
        if (ci_copy->values == NULL) {
            fprintf(stderr, "calloc failed.\n");
            free(ci_copy->key);
            free(ci_copy);
            return NULL;
        }
        ci_copy->values_num = ci_orig->values_num;

        for (int i = 0; i < ci_copy->values_num; i++) {
            ci_copy->values[i].type = ci_orig->values[i].type;
            switch (ci_copy->values[i].type) {
            case CONFIG_TYPE_STRING:
            case CONFIG_TYPE_REGEX:
                ci_copy->values[i].value.string = strdup(ci_orig->values[i].value.string);
                if (ci_copy->values[i].value.string == NULL) {
                    fprintf(stderr, "strdup failed.\n");
                    config_free(ci_copy);
                    return NULL;
                }
                break;
            case CONFIG_TYPE_NUMBER:
            case CONFIG_TYPE_DURATION:
            case CONFIG_TYPE_SIZE:
            case CONFIG_TYPE_BOOLEAN:
                ci_copy->values[i].value = ci_orig->values[i].value;
                break;
            }
        }
    }

    if (ci_orig->children_num > 0) {
        ci_copy->children = calloc(ci_orig->children_num, sizeof(*ci_copy->children));
        if (ci_copy->children == NULL) {
            fprintf(stderr, "calloc failed.\n");
            config_free(ci_copy);
            return NULL;
        }
        ci_copy->children_num = ci_orig->children_num;

        for (int i = 0; i < ci_copy->children_num; i++) {
            config_item_t *child;

            child = config_clone(ci_orig->children + i);
            if (child == NULL) {
                config_free(ci_copy);
                return NULL;
            }
            child->parent = ci_copy;
            ci_copy->children[i] = *child;
            free(child);
            /* the grandchildren pointed to the temporary child just freed */
            for (int j = 0; j < ci_copy->children[i].children_num; j++) {
                ci_copy->children[i].children[j].parent = &ci_copy->children[i];
            }
        }
    }

    return ci_copy;
}

static void config_dump_config_item(strbuf_t *buf, int level, config_item_t *ci)
{
    if (ci == NULL)
        return;

    if (ci->key == NULL)
        return;

    if (level > 0)
        strbuf_putxstrn(buf, "    ", strlen("    "), level);

    strbuf_putstr(buf, ci->key);

    for (int i = 0; i < ci->values_num; i++) {
        switch(ci->values[i].type) {
        case CONFIG_TYPE_STRING:
            strbuf_putchar(buf, ' ');
            strbuf_putchar(buf, '"');
            strbuf_putescape_json(buf, ci->values[i].value.string);
            strbuf_putchar(buf, '"');
            break;
        case CONFIG_TYPE_NUMBER:
            strbuf_putchar(buf, ' ');
            strbuf_putdouble(buf, ci->values[i].value.number);
            break;
        /* With the unit, to keep the type if the dump is read again. */
        case CONFIG_TYPE_DURATION:
            strbuf_putchar(buf, ' ');
            strbuf_putdouble(buf, ci->values[i].value.number);
            strbuf_putchar(buf, 's');
            break;
        case CONFIG_TYPE_SIZE:
            strbuf_putchar(buf, ' ');
            strbuf_putdouble(buf, ci->values[i].value.number);
            strbuf_putchar(buf, 'B');
            break;
        case CONFIG_TYPE_BOOLEAN:
            strbuf_putchar(buf, ' ');
            strbuf_putstr(buf, ci->values[i].value.boolean ? "true" : "false");
            break;
        case CONFIG_TYPE_REGEX: {
            strbuf_putchar(buf, ' ');
            strbuf_putchar(buf, '/');
            char *c = ci->values[i].value.string;
            while (*c != '\0') {
                if (*c == '/') {
                    strbuf_putchar(buf, '\\');
                    strbuf_putchar(buf, '/');
                } else {
                    strbuf_putchar(buf, *c);
                }
                c++;
            }
            strbuf_putchar(buf, '/');
        }   break;
        }
    }

    if (ci->children != NULL) {
        strbuf_putstr(buf, " {\n");

        for (int i = 0; i < ci->children_num; i++) {
            config_dump_config_item(buf, level + 1, ci->children + i);
        }

        strbuf_putxstrn(buf, "    ", strlen("    "), level);
        strbuf_putchar(buf, '}');
    }

    strbuf_putchar(buf, '\n');

}

void config_dump(FILE *fh, config_item_t *ci)
{
    if (ci == NULL)
        return;

    strbuf_t buf = STRBUF_CREATE;

    for (int i = 0; i < ci->children_num; i++) {
        config_dump_config_item(&buf, 0, ci->children + i);
    }

    if (buf.ptr != NULL)
        fputs(buf.ptr, fh);

    strbuf_destroy(&buf);
}

void config_free_all(config_item_t *ci)
{
    if (ci == NULL)
        return;

    if (ci->key != NULL)
        free(ci->key);

    if (ci->values != NULL) {
        for (int i = 0; i < ci->values_num; i++) {
            switch (ci->values[i].type) {
            case CONFIG_TYPE_STRING:
            case CONFIG_TYPE_REGEX:
                free(ci->values[i].value.string);
                break;
            case CONFIG_TYPE_NUMBER:
            case CONFIG_TYPE_DURATION:
            case CONFIG_TYPE_SIZE:
            case CONFIG_TYPE_BOOLEAN:
                break;
            }
        }
        free(ci->values);
    }

    if (ci->file != NULL) {
        ci->file->refcnt--;
        if (ci->file->refcnt <= 0)
            free(ci->file);
    }

    if (ci->children != NULL) {
        for (int i = 0; i < ci->children_num; i++) {
            config_free_all(ci->children + i);
        }
        free(ci->children);
    }
}

void config_free(config_item_t *ci)
{
    config_free_all(ci);
    free(ci);
}

void config_free_item(config_item_t *ci)
{
    config_free_all(ci);
}
