// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "ncollectdctl.h"
#include "client.h"

#include "libutils/common.h"
#include "libutils/strbuf.h"
#include "libutils/table.h"
#include "libxson/tree.h"

extern char *program_name;

int cmd_notification_rules(int argc, char **argv);

enum {
    COL_GROUP,
    COL_RULE,
    COL_SEVERITY,
    COL_STATE,
    COL_VALUE,
    COL_MATCH,
    COL_LABELS,
    COL_MAX
};

static char *col_names[COL_MAX] = {
    [COL_GROUP]    = "GROUP",
    [COL_RULE]     = "RULE",
    [COL_SEVERITY] = "SEVERITY",
    [COL_STATE]    = "STATE",
    [COL_VALUE]    = "VALUE",
    [COL_MATCH]    = "MATCH",
    [COL_LABELS]   = "LABELS",
};

typedef struct {
    char *col[COL_MAX];
} row_t;

typedef struct {
    row_t *ptr;
    size_t num;
} rows_t;

static void rows_free(rows_t *rows)
{
    for (size_t i = 0; i < rows->num; i++) {
        for (size_t j = 0; j < COL_MAX; j++) {
            free(rows->ptr[i].col[j]);
        }
    }

    free(rows->ptr);
    rows->ptr = NULL;
    rows->num = 0;
}

static int rows_append(rows_t *rows, const char *col[COL_MAX])
{
    row_t *tmp = realloc(rows->ptr, sizeof(*rows->ptr) * (rows->num + 1));
    if (tmp == NULL)
        return -1;

    rows->ptr = tmp;

    row_t *row = &rows->ptr[rows->num];
    memset(row, 0, sizeof(*row));
    rows->num++;

    for (size_t i = 0; i < COL_MAX; i++) {
        row->col[i] = strdup(col[i] != NULL ? col[i] : "");
        if (row->col[i] == NULL)
            return -1;
    }

    return 0;
}

static xson_value_t *object_get(xson_value_t *obj, const char *key)
{
    if ((obj == NULL) || (obj->type != XSON_TYPE_OBJECT))
        return NULL;

    for (size_t i = 0; i < obj->object.len; i++) {
        if (strcmp(obj->object.keyval[i].key, key) == 0)
            return &obj->object.keyval[i].value;
    }

    return NULL;
}

static const char *object_get_string(xson_value_t *obj, const char *key)
{
    xson_value_t *value = object_get(obj, key);
    if ((value == NULL) || (value->type != XSON_TYPE_STRING))
        return NULL;
    return value->string;
}

static bool object_get_bool(xson_value_t *obj, const char *key)
{
    xson_value_t *value = object_get(obj, key);
    return (value != NULL) && (value->type == XSON_TYPE_TRUE);
}

/* The state of the instance: the highest one of its levels */
static const char *instance_state(xson_value_t *inst)
{
    if (object_get_bool(inst, "disabled"))
        return "disabled";

    if (object_get_bool(inst, "missing"))
        return "missing";

    const char *warning = object_get_string(object_get(inst, "warning"), "state");
    const char *failure = object_get_string(object_get(inst, "failure"), "state");

    const char *states[] = { "firing", "pending" };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(states); i++) {
        if (((warning != NULL) && (strcmp(warning, states[i]) == 0)) ||
            ((failure != NULL) && (strcmp(failure, states[i]) == 0)))
            return states[i];
    }

    return "inactive";
}

static int instance_labels(xson_value_t *inst, strbuf_t *buf)
{
    int status = strbuf_putchar(buf, '{');

    xson_value_t *labels = object_get(inst, "labels");
    if ((labels != NULL) && (labels->type == XSON_TYPE_OBJECT)) {
        for (size_t i = 0; i < labels->object.len; i++) {
            xson_keyval_t *kv = &labels->object.keyval[i];
            if (kv->value.type != XSON_TYPE_STRING)
                continue;
            if (i > 0)
                status |= strbuf_putchar(buf, ',');
            status |= strbuf_putstr(buf, kv->key);
            status |= strbuf_putstr(buf, "=\"");
            status |= strbuf_putescape_label(buf, kv->value.string);
            status |= strbuf_putchar(buf, '"');
        }
    }

    status |= strbuf_putchar(buf, '}');

    return status;
}

/* A row per instance. A rule without instances has a row without them, and
 * a rule whose last evaluation failed has a row with the error. */
static int rules_to_rows(xson_value_t *rules, rows_t *rows)
{
    if ((rules == NULL) || (rules->type != XSON_TYPE_ARRAY))
        return -1;

    strbuf_t buf = STRBUF_CREATE;
    int status = 0;

    for (size_t i = 0; i < rules->array.len; i++) {
        xson_value_t *rule = &rules->array.values[i];
        if (rule->type != XSON_TYPE_OBJECT)
            continue;

        const char *col[COL_MAX] = {
            [COL_GROUP] = object_get_string(rule, "group"),
            [COL_RULE]  = object_get_string(rule, "rule"),
        };

        size_t num = 0;

        const char *error = object_get_string(rule, "error");
        if (error != NULL) {
            col[COL_SEVERITY] = "-";
            col[COL_STATE] = "error";
            col[COL_VALUE] = "-";
            col[COL_MATCH] = "-";
            col[COL_LABELS] = error;
            status |= rows_append(rows, col);
            num++;
        }

        xson_value_t *instances = object_get(rule, "instances");
        if ((instances != NULL) && (instances->type == XSON_TYPE_ARRAY)) {
            for (size_t j = 0; j < instances->array.len; j++) {
                xson_value_t *inst = &instances->array.values[j];
                if (inst->type != XSON_TYPE_OBJECT)
                    continue;

                char number[64] = "-";
                xson_value_t *value = object_get(inst, "value");
                if ((value != NULL) && (value->type == XSON_TYPE_NUMBER))
                    ssnprintf(number, sizeof(number), "%.6g", value->number);

                strbuf_reset(&buf);
                status |= instance_labels(inst, &buf);

                /* the selector of the case of the series, if it is not the
                   defaults of the rule */
                const char *match = object_get_string(object_get(inst, "match"), "selector");
                const char *severity = object_get_string(inst, "severity");

                col[COL_SEVERITY] = severity != NULL ? severity : "-";
                col[COL_STATE] = instance_state(inst);
                col[COL_VALUE] = number;
                col[COL_MATCH] = match != NULL ? match : "-";
                col[COL_LABELS] = buf.ptr;
                status |= rows_append(rows, col);
                num++;
            }
        }

        if (num == 0) {
            col[COL_SEVERITY] = "-";
            col[COL_STATE] = "-";
            col[COL_VALUE] = "-";
            col[COL_MATCH] = "-";
            col[COL_LABELS] = "-";
            status |= rows_append(rows, col);
        }
    }

    strbuf_destroy(&buf);

    return status;
}

static int rows_to_text(rows_t *rows, strbuf_t *buf)
{
    int status = 0;

    for (size_t i = 0; i < rows->num; i++) {
        for (size_t j = 0; j < COL_MAX; j++) {
            if (j > 0)
                status |= strbuf_putchar(buf, ' ');
            status |= strbuf_putstr(buf, rows->ptr[i].col[j]);
        }
        status |= strbuf_putchar(buf, '\n');
    }

    return status;
}

static int rows_to_table(rows_t *rows, table_style_type_t style, strbuf_t *buf)
{
    size_t max_len[COL_MAX];

    for (size_t j = 0; j < COL_MAX; j++)
        max_len[j] = strlen(col_names[j]);

    for (size_t i = 0; i < rows->num; i++) {
        for (size_t j = 0; j < COL_MAX; j++) {
            size_t len = strlen(rows->ptr[i].col[j]);
            if (len > max_len[j])
                max_len[j] = len;
        }
    }

    table_t tbl = {0};
    table_init(&tbl, buf, style, max_len, COL_MAX, 1);

    int status = table_begin(&tbl);
    status |= table_header_begin(&tbl);
    for (size_t j = 0; j < COL_MAX; j++) {
        status |= table_header_cell(&tbl, col_names[j]);
    }
    status |= table_header_end(&tbl);

    for (size_t i = 0; i < rows->num; i++) {
        status |= table_row_begin(&tbl);
        for (size_t j = 0; j < COL_MAX; j++) {
            status |= table_row_cell(&tbl, rows->ptr[i].col[j]);
        }
        status |= table_row_end(&tbl);
    }

    status |= table_table_end(&tbl);

    return status;
}

int cmd_notification_rules(int argc, char **argv)
{
    output_format_t output_format = {0};
    get_default_output_format(&output_format);
    char unix_socket[UNIX_PATH_MAX];
    get_default_unix_socket(unix_socket);

    while (true) {
        int option_index = 0;
        static struct option long_options[] = {
            {"unix-socket", required_argument, 0, 'u'},
            {"output",      required_argument, 0, 'o'},
            {"help",        no_argument,       0, 'h'},
            {0,             0,                 0,  0 }
        };

        int status = 0;

        int c = getopt_long(argc, argv, "u:o:h", long_options, &option_index);
        if (c == -1)
            break;
        switch (c) {
        case 'u':
            status = set_unix_socket(unix_socket, optarg);
            break;
        case 'o':
            status = set_output_format(&output_format, optarg);
            break;
        case 'h':
            fprintf(stderr, "Usage: %s notification-rules [OPTION]\n\n"
                            "List the notification rules and the state of their instances.\n\n"
                            "Available options:\n\n"
                            "  -u, --unix-socket=PATH \n"
                            "  -o, --output=FORMAT \n"
                            "  -h, --help\n", program_name);
            return 0;
        default:
            status = -1;
            break;
        }

        if (status != 0)
            return -1;
    }

    client_t *client = client_create(unix_socket);
    if (client == NULL)
        return -1;

    xson_value_t *rules = client_get_notification_rules(client);
    client_destroy(client);
    if (rules == NULL) {
        fprintf(stderr, "Failed to get the notification rules from the daemon.\n");
        return -1;
    }

    strbuf_t buf = STRBUF_CREATE;
    rows_t rows = {0};

    int status = 0;

    switch (output_format.output_format) {
    case OUTPUT_FORMAT_JSON:
        status = xson_tree_render(rules, &buf, XSON_RENDER_TYPE_JSON, 0);
        break;
    case OUTPUT_FORMAT_JSON_PRETTY:
        status = xson_tree_render(rules, &buf, XSON_RENDER_TYPE_JSON,
                                  XSON_RENDER_OPTION_JSON_BEAUTIFY);
        break;
    case OUTPUT_FORMAT_YAML:
        status = xson_tree_render(rules, &buf, XSON_RENDER_TYPE_SYAML, 0);
        break;
    case OUTPUT_FORMAT_TXT:
        status = rules_to_rows(rules, &rows);
        if (status == 0)
            status = rows_to_text(&rows, &buf);
        break;
    case OUTPUT_FORMAT_TABLE:
        status = rules_to_rows(rules, &rows);
        if (status == 0)
            status = rows_to_table(&rows, output_format.table_style, &buf);
        break;
    }

    if (status == 0) {
        size_t len = strbuf_len(&buf);
        if (fwrite(buf.ptr, 1, len, stdout) != len)
            status = -1;
        if ((len > 0) && (buf.ptr[len - 1] != '\n'))
            fputc('\n', stdout);
    } else {
        fprintf(stderr, "Failed to format the notification rules.\n");
    }

    rows_free(&rows);
    strbuf_destroy(&buf);
    xson_value_free(rules);

    return status != 0 ? -1 : 0;
}
