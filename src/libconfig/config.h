/* SPDX-License-Identifier: GPL-2.0-only OR MIT                     */
/* SPDX-FileCopyrightText: Copyright (C) 2006-2009  Florian Forster */
/* SPDX-FileContributor: Florian Forster <octo at collectd.org>     */

#pragma once

#include <stdio.h>

typedef struct {
    int refcnt;
    char name[];
} config_file_t;

/* One bit for each type, they can be combined in a mask of accepted types. */
typedef enum {
    CONFIG_TYPE_STRING   = 1 << 0,
    CONFIG_TYPE_NUMBER   = 1 << 1,
    CONFIG_TYPE_BOOLEAN  = 1 << 2,
    CONFIG_TYPE_REGEX    = 1 << 3,
    CONFIG_TYPE_DURATION = 1 << 4,
    CONFIG_TYPE_SIZE     = 1 << 5
} config_type_t;

typedef struct {
    union {
        char *string;
        double number;
        int boolean;
    } value;
    config_type_t type;
} config_value_t;

struct config_item_s;
typedef struct config_item_s config_item_t;
struct config_item_s {
    char *key;
    config_value_t *values;
    int values_num;

    int lineno;
    config_file_t *file;

    config_item_t *parent;
    config_item_t *children;
    int children_num;
};

config_item_t *config_parse_file(const char *file);

config_item_t *config_parse_buffer(char *buffer, size_t size);

config_item_t *config_clone(const config_item_t *ci);

void config_dump(FILE *fh, config_item_t *ci);

void config_free(config_item_t *ci);

/* Free the contents (key, values, file reference and children) of 'ci'
 * but not 'ci' itself, e.g. for an element of a children array. */
void config_free_item(config_item_t *ci);
