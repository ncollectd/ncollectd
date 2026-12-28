// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (C) 2009 Sebastian Harl
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Sebastian Harl <sh at tokkee.org>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libmetric/metric_chars.h"

#include <limits.h>
#include <math.h>

typedef struct {
    char *key;
    int value_from;
} tbl_label_t;

struct match_table_metric_s {
    char *metric_prefix;
    char *metric;
    int metric_from;
    match_metric_type_t type;
    char *help;
    label_set_t labels;
    tbl_label_t *labels_from;
    int labels_from_num;
    int value_from;
    struct match_table_metric_s *next;
};
typedef struct match_table_metric_s match_table_metric_t;

typedef struct {
    char *sep;
    int skip_lines;
    char *metric_prefix;
    label_set_t labels;
    int results_num;
    int max_colnum;
    match_table_metric_t *metrics;
} match_table_t;

static void match_table_destroy(void *arg)
{
    match_table_t *tbl = arg;
    if (tbl == NULL)
        return;

    match_table_metric_t *tbl_metric = tbl->metrics;
    while (tbl_metric != NULL) {
        match_table_metric_t *next = tbl_metric->next;

        free(tbl_metric->metric_prefix);
        free(tbl_metric->metric);
        free(tbl_metric->help);
        label_set_reset(&tbl_metric->labels);
        for (int i = 0; i < tbl_metric->labels_from_num; i++)
            free(tbl_metric->labels_from[i].key);
        free(tbl_metric->labels_from);
        free(tbl_metric);
        tbl_metric = next;
    }

    free(tbl->sep);
    free(tbl->metric_prefix);
    label_set_reset(&tbl->labels);

    free(tbl);
}

static int match_table_read_metric(match_table_t *tbl, match_table_metric_t *tbl_metric,
                                   match_metric_family_set_t *set,
                                   char **fields, __attribute__((unused)) int fields_num)
{
    assert(tbl_metric->value_from < fields_num);

    strbuf_t buf = STRBUF_CREATE;
    int status = 0;

    if (tbl->metric_prefix != NULL)
        status |= strbuf_print(&buf, tbl->metric_prefix);
    if (tbl_metric->metric_prefix != NULL)
        status |= strbuf_print(&buf, tbl_metric->metric_prefix);

    if (tbl_metric->metric_from >= 0) {
        assert(tbl_metric->metric_from < (int)fields_num);
        /* The name comes from the input data: replace invalid characters. */
        for (const char *c = fields[tbl_metric->metric_from]; *c != '\0'; c++) {
            char valid = valid_metric_chars[(unsigned char)*c];
            if ((valid == 0) || ((strbuf_len(&buf) == 0) && (valid != 1)))
                status |= strbuf_putchar(&buf, '_');
            else
                status |= strbuf_putchar(&buf, *c);
        }
    } else {
        status |= strbuf_print(&buf, tbl_metric->metric);
    }

    if ((status != 0) || (strbuf_len(&buf) == 0)) {
        PLUGIN_ERROR("Failed to build metric name.");
        strbuf_destroy(&buf);
        return -1;
    }

    label_set_t mlabel = {0};

    for (size_t i = 0; i < tbl->labels.num; i++) {
        label_set_add(&mlabel, true, tbl->labels.ptr[i].name, tbl->labels.ptr[i].value);
    }

    for (size_t i = 0; i < tbl_metric->labels.num; i++) {
        label_set_add(&mlabel, true, tbl_metric->labels.ptr[i].name,
                                     tbl_metric->labels.ptr[i].value);
    }

    if (tbl_metric->labels_from_num >= 0) {
        for (int i = 0; i < tbl_metric->labels_from_num; ++i) {
            assert(tbl_metric->labels_from[i].value_from < fields_num);
            label_set_add(&mlabel, true, tbl_metric->labels_from[i].key,
                                         fields[tbl_metric->labels_from[i].value_from]);
        }
    }

    plugin_match_metric_family_set_add(set, buf.ptr, tbl_metric->help, NULL, tbl_metric->type,
                                       &mlabel, fields[tbl_metric->value_from], 0);

    label_set_reset(&mlabel);
    strbuf_destroy(&buf);
    return 0;
}

static int match_table_match(match_metric_family_set_t *set, char *str, void *user_data)
{
    match_table_t *tbl = user_data;
    if ((tbl == NULL) || (set == NULL) || (str == NULL))
        return -1;

    /* The same string is handed to all the matches of the list:
     * it cannot be modified, tokenize a private copy. */
    char *buffer = strdup(str);
    if (buffer == NULL) {
        PLUGIN_ERROR("strdup failed.");
        return -1;
    }

    /* Skip the first lines of the data. */
    char *data = buffer;
    for (int n = 0; n < tbl->skip_lines; n++) {
        char *eol = strchr(data, '\n');
        if (eol == NULL) {
            free(buffer);
            return 0;
        }
        data = eol + 1;
    }

    if (*data == '\0') {
        free(buffer);
        return 0;
    }

    /* max_colnum comes from the configuration: do not use the stack. */
    size_t fields_size = (size_t)tbl->max_colnum + 1;
    char **fields = malloc(fields_size * sizeof(*fields));
    if (fields == NULL) {
        PLUGIN_ERROR("malloc failed.");
        free(buffer);
        return -1;
    }

    /* If the separator contains a newline the whole data is a single row,
     * otherwise every line is parsed as a row. */
    bool split_lines = (strchr(tbl->sep, '\n') == NULL);

    int status = 0;
    char *line = data;
    while (*line != '\0') {
        char *next = NULL;
        if (split_lines) {
            char *eol = strchr(line, '\n');
            if (eol != NULL) {
                *eol = '\0';
                next = eol + 1;
            }
        }

        /* Remove newlines at the end of line. */
        size_t line_len = strlen(line);
        while (line_len > 0) {
            if ((line[line_len - 1] == '\n') || (line[line_len - 1] == '\r')) {
                line[line_len - 1] = '\0';
                line_len--;
            } else {
                break;
            }
        }

        if (line_len > 0) {
            int i = 0;
            char *ptr = line;
            char *saveptr = NULL;
            while ((fields[i] = strtok_r(ptr, tbl->sep, &saveptr)) != NULL) {
                ptr = NULL;
                i++;

                if ((size_t)i >= fields_size)
                    break;
            }

            if ((size_t)i < fields_size) {
                if (split_lines) {
                    PLUGIN_DEBUG("Skipping line with not enough columns "
                                 "(expected at least %zu, got %d).", fields_size, i);
                } else {
                    PLUGIN_WARNING("Not enough columns in line (expected at least %zu, got %d).",
                                   fields_size, i);
                    status = -1;
                }
            } else {
                match_table_metric_t *tbl_metric = tbl->metrics;
                while (tbl_metric != NULL) {
                    match_table_read_metric(tbl, tbl_metric, set, fields, i);
                    tbl_metric = tbl_metric->next;
                }
            }
        }

        if (next == NULL)
            break;
        line = next;
    }

    free(fields);
    free(buffer);
    return status;
}

static int match_table_config_append_label(tbl_label_t **var, int *len, config_item_t *ci)
{
    if (ci->values_num != 2) {
        PLUGIN_ERROR("'%s' expects two arguments.", ci->key);
        return -1;
    }
    if ((CONFIG_TYPE_STRING != ci->values[0].type) ||
        (CONFIG_TYPE_NUMBER != ci->values[1].type)) {
        PLUGIN_ERROR("'%s' expects a string and a numerical argument.", ci->key);
        return -1;
    }

    double column = ci->values[1].value.number;
    if (!isfinite(column) || (column < 0) || (column > INT_MAX) ||
        (column != (double)(int)column)) {
        PLUGIN_ERROR("'%s' expects a non-negative integer as column number.", ci->key);
        return -1;
    }

    if (!label_check_name(ci->values[0].value.string, strlen(ci->values[0].value.string))) {
        PLUGIN_ERROR("Invalid label name '%s' in '%s'.", ci->values[0].value.string, ci->key);
        return -1;
    }

    tbl_label_t *tmp = realloc(*var, ((*len) + 1) * sizeof(**var));
    if (tmp == NULL) {
        PLUGIN_ERROR("realloc failed: %s.", STRERRNO);
        return -1;
    }
    *var = tmp;

    tmp[*len].key = strdup(ci->values[0].value.string);
    if (tmp[*len].key == NULL) {
        PLUGIN_ERROR("strdup failed.");
        return -1;
    }

    tmp[*len].value_from = (int)column;

    *len = (*len) + 1;
    return 0;
}

static int match_table_config_metric(match_table_t *tbl, config_item_t *ci)
{
    if (ci->values_num != 0) {
        PLUGIN_ERROR("'metric' does not expect any arguments.");
        return -1;
    }

    match_table_metric_t *tbl_metric = calloc(1, sizeof(*tbl_metric));
    if (tbl_metric == NULL) {
        PLUGIN_ERROR("calloc failed: %s.", STRERRNO);
        return -1;
    }

    tbl_metric->metric_from = -1;
    tbl_metric->value_from = -1;

    if (tbl->metrics == NULL) {
        tbl->metrics = tbl_metric;
    } else {
        match_table_metric_t *ptr = tbl->metrics;
        while (ptr->next != NULL)
            ptr = ptr->next;
        ptr->next = tbl_metric;
    }


    int status = 0;
    for (int i = 0; i < ci->children_num; ++i) {
        config_item_t *child = ci->children + i;

        if (strcasecmp(child->key, "type") == 0) {
            status = cf_util_get_match_metric_type(child, &tbl_metric->type);
        } else if (strcasecmp(child->key, "help") == 0) {
            status = cf_util_get_string(child, &tbl_metric->help);
        } else if (strcasecmp(child->key, "metric") == 0) {
            status = cf_util_get_string(child, &tbl_metric->metric);
        } else if (strcasecmp(child->key, "metric-from") == 0) {
            status = cf_util_get_int(child, &tbl_metric->metric_from);
            if ((status == 0) && (tbl_metric->metric_from < 0)) {
                PLUGIN_ERROR("'metric-from' expects a non-negative column number.");
                status = -1;
            }
        } else if (strcasecmp(child->key, "metric-prefix") == 0) {
            status = cf_util_get_string(child, &tbl_metric->metric_prefix);
        } else if (strcasecmp(child->key, "label") == 0) {
            status = cf_util_get_label(child, &tbl_metric->labels);
        } else if (strcasecmp(child->key, "label-from") == 0) {
            status = match_table_config_append_label(&tbl_metric->labels_from,
                                                     &tbl_metric->labels_from_num, child);
        } else if (strcasecmp(child->key, "value-from") == 0) {
            status = cf_util_get_int(child, &tbl_metric->value_from);
            if ((status == 0) && (tbl_metric->value_from < 0)) {
                PLUGIN_ERROR("'value-from' expects a non-negative column number.");
                status = -1;
            }
        } else {
            PLUGIN_WARNING("Ignoring unknown config key '%s' in 'metric'.", child->key);
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0)
        return -1;

    if (tbl_metric->metric == NULL && tbl_metric->metric_from < 0) {
        PLUGIN_ERROR("No 'metric' or 'metric-from' option specified in match_table.");
        status = -1;
    }

    if ((tbl_metric->metric != NULL) && (tbl_metric->metric[0] == '\0')) {
        PLUGIN_ERROR("Option 'metric' cannot be empty in match_table.");
        status = -1;
    }

    if (tbl_metric->metric != NULL && tbl_metric->metric_from >= 0) {
        PLUGIN_ERROR("Only one of 'metric' or 'metric-from' can be set in match_table.");
        status = -1;
    }

    if (tbl_metric->value_from < 0) {
        PLUGIN_ERROR("No 'value-from' option specified for 'metric' in match_table");
        status = -1;
    }

    if (tbl_metric->type == 0) {
        PLUGIN_ERROR("No 'type' option specified for 'metric' in match_table");
        status = -1;
    }

    if (status != 0)
        return -1;

    tbl->results_num++;
    return 0;
}

static int match_table_config(const config_item_t *ci, void **user_data)
{
    *user_data = NULL;

    match_table_t *tbl = calloc(1, sizeof(match_table_t));
    if (tbl == NULL) {
        PLUGIN_ERROR("calloc failed: %s.", STRERRNO);
        return -1;
    }

    int status = 0;
    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *option = ci->children + i;

        if (strcasecmp(option->key, "separator") == 0) {
            status = cf_util_get_string(option, &tbl->sep);
        } else if (strcasecmp(option->key, "skip-lines") == 0) {
            status = cf_util_get_int(option, &tbl->skip_lines);
            if ((status == 0) && (tbl->skip_lines < 0)) {
                PLUGIN_ERROR("'skip-lines' expects a non-negative number.");
                status = -1;
            }
        } else if (strcasecmp(option->key, "metric-prefix") == 0) {
            status = cf_util_get_string(option, &tbl->metric_prefix);
        } else if (strcasecmp(option->key, "label") == 0) {
            status = cf_util_get_label(option, &tbl->labels);
        } else if (strcasecmp(option->key, "metric") == 0) {
            status = match_table_config_metric(tbl, option);
        } else {
            PLUGIN_WARNING(" Option '%s' not allowed in match_table.", option->key);
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0) {
        match_table_destroy(tbl);
        return status;
    }

    if (tbl->sep == NULL) {
        tbl->sep = strdup(" \t");
        if (tbl->sep == NULL) {
            PLUGIN_ERROR("strdup failed.");
            status = -1;
        }
    } else {
        strunescape(tbl->sep, strlen(tbl->sep) + 1);
        if (tbl->sep[0] == '\0') {
            PLUGIN_ERROR("Option 'separator' cannot be empty in match_table.");
            status = -1;
        }
    }

    if (tbl->metrics == NULL) {
        PLUGIN_ERROR("match_table does not specify any (valid) metrics.");
        status = -1;
    }

    if (status != 0) {
        match_table_destroy(tbl);
        return status;
    }

    match_table_metric_t *tbl_metric = tbl->metrics;
    while (tbl_metric != NULL) {
        for (int j = 0; j < tbl_metric->labels_from_num; ++j) {
            if (tbl_metric->labels_from[j].value_from > tbl->max_colnum)
                tbl->max_colnum = tbl_metric->labels_from[j].value_from;
        }

        if (tbl_metric->metric_from > tbl->max_colnum)
            tbl->max_colnum = tbl_metric->metric_from;

        if (tbl_metric->value_from > tbl->max_colnum)
            tbl->max_colnum = tbl_metric->value_from;

        tbl_metric = tbl_metric->next;
    }

    *user_data = tbl;

    return 0;
}

void module_register(void)
{
    plugin_match_proc_t proc = {0};

    proc.config = match_table_config;
    proc.destroy = match_table_destroy;
    proc.match = match_table_match;

    plugin_register_match("table", proc);
}
