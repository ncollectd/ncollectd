// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "log.h"
#include "libutils/common.h"
#include "libutils/dtoa.h"
#include "libxson/json_parse.h"
#include "libxson/render.h"
#include "libxson/tree.h"
#include "libmdb/values_list.h"

#if 0
typedef enum {
    JSON_VALUES_NONE,
    JSON_VALUES_IN_ARRAY,
    JSON_VALUES_IN_MAP,
    JSON_VALUES_MAP_KEY_NAME,
    JSON_VALUES_MAP_KEY_LABELS,
    JSON_VALUES_MAP_KEY_LABELS_KEY,
    JSON_VALUES_MAP_KEY_VALUES,
    JSON_VALUES_MAP_KEY_VALUES_IN_ARRAY,
    JSON_VALUES_MAP_KEY_VALUES_TUPLE,
    JSON_VALUES_MAP_KEY_VALUES_TUPLE_TIMESTAMP,
    JSON_VALUES_MAP_KEY_VALUES_TUPLE_VALUE,
} json_values_state_t;

typedef struct {
    json_values_state_t stack[JSON_MAX_DEPTH];
    size_t depth;
    struct {
        size_t alloc;
        size_t size;
        mdb_values_t *ptr;
    } list;
    char key[1024];
    char value[1024];
} json_ctx_t;

static bool handle_string (void *ctx, const char *str, size_t str_len)
{
    json_ctx_t *jctx = ctx;
fprintf(stderr, "** handle_string [%d] (%.*s)\n", (int)jctx->depth, (int)str_len, str);

    switch (jctx->depth) {
    case 2:
        if (jctx->stack[1] == JSON_VALUES_MAP_KEY_NAME) {
            char *nstr = sstrndup(str, str_len);
            if (nstr == NULL) {
                ERROR("Out of memory");
                return false;
            }
            jctx->list.ptr[jctx->list.size-1].name = nstr;
            return true;
        }
        break;
    case 3:
        if (jctx->stack[2] == JSON_VALUES_MAP_KEY_LABELS_KEY) {
            size_t len = sizeof(jctx->value)-1;
            if (str_len < len)
                len = str_len;
            memcpy(jctx->value, str, len);
            jctx->value[len] = '\0';

            label_set_add(&jctx->list.ptr[jctx->list.size-1].labels, true, jctx->key, jctx->value);

            jctx->key[0] = '\0';
            jctx->value[0] = '\0';
            return true;
        }
        break;
    }

    return false;
}

static bool handle_number(void * ctx, const char * number_str, size_t number_len)
{
    json_ctx_t *jctx = ctx;
fprintf(stderr, "** handle_number [%d] (%.*s)\n", (int)jctx->depth, (int)number_len, number_str);

    switch (jctx->depth) {
    case 4:
        if (jctx->stack[3] == JSON_VALUES_MAP_KEY_VALUES_TUPLE_TIMESTAMP) {

        } else if (jctx->stack[3] == JSON_VALUES_MAP_KEY_VALUES_TUPLE_VALUE) {

        }
        return true;
        break;
    }

    return false;
}

static bool handle_start_map (void *ctx)
{
    json_ctx_t *jctx = ctx;
fprintf(stderr, "** handle_start_map [%d]\n", (int)jctx->depth);

    jctx->depth++;
    jctx->stack[jctx->depth] = JSON_VALUES_NONE;

    if ((jctx->list.size+1) >= jctx->list.alloc) {
        size_t alloc = jctx->list.alloc == 0 ? 4 : jctx->list.alloc*2;
        mdb_values_t *tmp = realloc(jctx->list.ptr, sizeof(jctx->list.ptr[0])*alloc);
        if (tmp == NULL) {
            ERROR("Out of memory");
            return false;
        }
        jctx->list.ptr = tmp;
        jctx->list.alloc = alloc;
    }

    memset(jctx->list.ptr+jctx->list.size, 0, sizeof(jctx->list.ptr[0]));
    jctx->list.size++;

    return true;
}

static bool handle_map_key(void * ctx, const char *key, size_t size)
{
    json_ctx_t *jctx = ctx;
fprintf(stderr, "*** handle_map_key [%d] [%.*s]\n", (int)jctx->depth, (int)size, key);
    switch (jctx->depth) {
    case 2:
        if (size == 4) {
            if (strncmp("name", key, size) == 0) {
                jctx->stack[1] = JSON_VALUES_MAP_KEY_NAME;
                return true;
            }
        } else if (size == 6) {
            if (strncmp("labels", key, size) == 0) {
                jctx->stack[1] = JSON_VALUES_MAP_KEY_LABELS;
                return true;
            } else if (strncmp("values", key, size) == 0) {
                jctx->stack[1] = JSON_VALUES_MAP_KEY_VALUES;
                return true;
            }
        }
        break;
    case 3:
        if (jctx->stack[1] == JSON_VALUES_MAP_KEY_LABELS) {
            jctx->stack[2] = JSON_VALUES_MAP_KEY_LABELS_KEY;
            size_t len = sizeof(jctx->key)-1;
            if (size < len)
                len = size;
            memcpy(jctx->key, key, len);
            jctx->key[len] = '\0';
            return true;
        }
        break;
    }

    return false;
}

static bool handle_end_map (void *ctx)
{
    json_ctx_t *jctx = ctx;
fprintf(stderr, "** handle_end_map [%d]\n", (int)jctx->depth);

    jctx->depth--;
    if (jctx->depth > 0) {
        jctx->stack[jctx->depth-1] = JSON_VALUES_NONE;
    } else {
        jctx->depth = 0;
    }

    return true;
}

static bool handle_start_array (void *ctx)
{
    json_ctx_t *jctx = ctx;
fprintf(stderr, "** handle_start_array [%d]\n", (int)jctx->depth);

    jctx->depth++;
    jctx->stack[jctx->depth] = JSON_VALUES_NONE;

    return true;
}

static bool handle_end_array (void *ctx)
{
    json_ctx_t *jctx = ctx;
fprintf(stderr, "** handle_end_array [%d]\n", (int)jctx->depth);

    jctx->depth--;
    if (jctx->depth > 0) {
        jctx->stack[jctx->depth-1] = JSON_VALUES_NONE;
    } else {
        jctx->depth = 0;
    }
    return true;
}

static bool handle_null (__attribute__((unused)) void *ctx)
{
    return false;
}

static const xson_callbacks_t callbacks = {
    .xson_null        = handle_null,
    .xson_boolean     = NULL,
    .xson_integer     = NULL,
    .xson_double      = NULL,
    .xson_number      = handle_number,
    .xson_string      = handle_string,
    .xson_start_map   = handle_start_map,
    .xson_map_key     = handle_map_key,
    .xson_end_map     = handle_end_map, 
    .xson_start_array = handle_start_array,
    .xson_end_array   = handle_end_array
};
#endif
void mdb_values_list_free(mdb_values_list_t *list)
{
    if (list == NULL)
        return;

    for (size_t i = 0; i < list->num; i++) {
        free(list->ptr[i].name);
        label_set_reset(&list->ptr[i].labels);
        free(list->ptr[i].points);
    }
    free(list->ptr);
    free(list);
}

mdb_values_list_t *mdb_values_list_alloc(size_t num)
{
    mdb_values_list_t *vl = calloc(1, sizeof(*vl));
    if (vl == NULL)
        return NULL;

    vl->num = num;
    vl->ptr = calloc(num, sizeof(mdb_values_t));
    if (vl->ptr == NULL) {
        free(vl);
        return NULL;
    }

    return vl;
}

#if 0
mdb_values_list_t *mdb_values_list_parse(const char *data, size_t len)
{
    json_ctx_t jctx = {0};

    mdb_values_list_t *list = calloc(1, sizeof(*list));
    if (list == NULL) {
        ERROR("Out of memory");
        return NULL;
    }

    json_parser_t handle;
    json_parser_init(&handle, 0, &callbacks, &jctx);

    json_status_t status = json_parser_parse(&handle, (const unsigned char *) data, len);
    if (status == JSON_STATUS_OK)
        status = json_parser_complete(&handle);

    if (status != JSON_STATUS_OK) {
        unsigned char *errmsg = json_parser_get_error(&handle, 1,
                                                      (const unsigned char *)data , len);
        ERROR("%s", (char *)errmsg);
        json_parser_free_error(errmsg);
        json_parser_free (&handle);
        mdb_values_list_free(list);
        return NULL;
    }

    json_parser_free(&handle);

    list->num = jctx.list.size;
    list->ptr = jctx.list.ptr;

    return list;
}
#endif

static int mdb_values_list_parse_labels(xson_value_t *xlabels, label_set_t *labels)
{
    for (size_t i = 0; i < xson_value_object_size(xlabels); i++) {
        xson_keyval_t *kv = xson_value_object_at(xlabels, i);
        if (kv == NULL)
            break;
        char *key = xson_keyval_key(kv);

        xson_value_t *value = xson_keyval_value(kv);
        if (!xson_value_is_string(value))
            break;
        
        char *str = xson_value_get_string(value);

        label_set_add(labels, true, key, str);
    }

    return 0;
}

static int mdb_values_list_parse_value(mdb_values_t *mv, xson_value_t *serie)
{
    char *name = NULL;
    xson_value_t *labels = NULL;
    xson_value_t *values = NULL;

    for (size_t i = 0; i < xson_value_object_size(serie); i++) {
        xson_keyval_t *kv = xson_value_object_at(serie, i);
        if (kv == NULL)
            break;
        char *key = xson_keyval_key(kv);

        if (strcmp(key, "name") == 0) {
            name = xson_value_get_string(xson_keyval_value(kv));       
        } else if (strcmp(key, "labels") == 0) {
            labels = xson_keyval_value(kv);
        } else if (strcmp(key, "values") == 0) {
            values = xson_keyval_value(kv);
        }
    }


    if (values == NULL)
        return -1;

    if (!xson_value_is_array(values))
        return -1;

    if (xson_value_array_size(values) == 0)
        return -1;

    if (labels != NULL) {
        if (!xson_value_is_object(labels))
            return -1;
    }
    
    if (name != NULL) {
        mv->name = strdup(name);
        if (mv->name == NULL) {
            ERROR("strdup failed.");
            return -1;
        }
    }

    if (labels != NULL)
        mdb_values_list_parse_labels(labels, &mv->labels);
    
    size_t size = xson_value_array_size(values);

    mv->points = malloc(size * sizeof(mdb_point_t));
    if (mv->points == NULL)
        return -1;

    mv->num = size;

    for (size_t i = 0; i < size; i++)
        mv->points[i] = (mdb_point_t){.timestamp = 0, .value = NAN};

    for (size_t i = 0; i < size; i++) {
        xson_value_t *value = xson_value_array_at(values, i);
        if (value == NULL)
            break;

        if (!xson_value_is_array(value))
            break;
 
        size_t vsize = xson_value_array_size(value);
        if (vsize == 1) {
            xson_value_t *number = xson_value_array_at(value, 0);
            if (number == NULL)
                break;

            /* a step without sample */
            if (xson_value_is_null(number))
                continue;

            if (!xson_value_is_number(number))
                break;
        
            mv->points[i].value = xson_value_get_number(number);
            mv->points[i].timestamp = 0;
        } else if (vsize == 2) {       
            xson_value_t *number = xson_value_array_at(value, 0);
            if (number == NULL)
                break;
        
            xson_value_t *timestamp = xson_value_array_at(value, 1);
            if (timestamp == NULL)
                break;
        
            if (!xson_value_is_number(number))
                break;
        
            if (!xson_value_is_number(timestamp))
                break;
        
            mv->points[i].value = xson_value_get_number(number);
            mv->points[i].timestamp = xson_value_get_number(timestamp);
        }
    }

    return 0;
}

mdb_values_list_t *mdb_values_list_parse(const char *data, size_t len)
{
    char error_buffer[256];
    error_buffer[0] = '\0';
    xson_tree_parser_t *parser = xson_tree_parser_init(error_buffer, sizeof(error_buffer));
    if (parser == NULL) 
        return NULL;

    int status = xson_tree_parser_chunk(parser, (const unsigned char *)data, len);
    if (status != 0) {
        ERROR("Failed to parse value.");
        return 0;
    }

    xson_value_t *tree = xson_tree_parser_complete(parser);
    if (tree == NULL) {
        xson_tree_parser_free(parser);
        return NULL;
    }

    xson_tree_parser_free(parser);

    if (!xson_value_is_array(tree)) {
        xson_value_free(tree);
        return NULL;
    }
    
    size_t size = xson_value_array_size(tree);

    mdb_values_list_t *vl = mdb_values_list_alloc(size);
    if (vl == NULL) {
        xson_value_free(tree);
        return NULL;
    }

    for (size_t i = 0; i < size; i++) {
        xson_value_t *serie = xson_value_array_at(tree, i);
        if (xson_value_is_object(serie))
            mdb_values_list_parse_value(&vl->ptr[i], serie);
    }
    
    xson_value_free(tree);

    return vl;
}

int mdb_values_list_render(mdb_values_list_t *list, strbuf_t *buf,
                           xson_render_type_t type, xson_render_option_t options)
{
    xson_render_t r = {0};

    xson_render_init(&r, buf, type, options);

    xson_render_status_t rstatus = xson_render_array_open(&r);
    for (size_t i = 0; i < list->num; i++) {
        rstatus |= xson_render_map_open(&r);
        if (list->ptr[i].name != NULL) {
            rstatus |= xson_render_key_string(&r, "__name__");
            rstatus |= xson_render_string(&r, list->ptr[i].name);
        }
        for (size_t j = 0; j < list->ptr[i].labels.num ; j++) {
            rstatus |= xson_render_key_string(&r, list->ptr[i].labels.ptr[j].name);
            rstatus |= xson_render_string(&r, list->ptr[i].labels.ptr[j].value);
        }
        rstatus |= xson_render_map_close(&r);
    }
    rstatus = xson_render_array_close(&r);

    return rstatus;
}

int mdb_values_list_to_json(mdb_values_list_t *list, strbuf_t *buf, bool pretty)
{
    return mdb_values_list_render(list, buf, XSON_RENDER_TYPE_JSON,
                                        pretty ? XSON_RENDER_OPTION_JSON_BEAUTIFY : 0);
}

int mdb_values_list_to_yaml(mdb_values_list_t *list, strbuf_t *buf)
{
    return mdb_values_list_render(list, buf, XSON_RENDER_TYPE_SYAML, 0);
}

int mdb_values_list_to_text(mdb_values_list_t *list, strbuf_t *buf)
{
    int status = 0;

    for (size_t i = 0; i < list->num; i++) {
        mdb_values_t *mv = &list->ptr[i];
        for (size_t j =0 ; j < mv->num; j++) {
            if (mv->name != NULL)
                status |= strbuf_print(buf, mv->name);
            if (mv->labels.num > 0) {
               status |= strbuf_putchar(buf, '{');
               for (size_t k = 0; k < mv->labels.num ; k++) {
                   if (k != 0)
                       status |= strbuf_putchar(buf, ',');
                   status |= strbuf_putstr(buf, mv->labels.ptr[k].name);
                   status |= strbuf_putstr(buf, "=\"");
                   status |= strbuf_putescape_label(buf, mv->labels.ptr[k].value);
                   status |= strbuf_putchar(buf, '"');
               }
               status |= strbuf_putchar(buf, '}');
            }
            status |= strbuf_putchar(buf, ' ');
            status |= strbuf_putdouble(buf, mv->points[j].value);
            status |= strbuf_putchar(buf, ' ');
            status |= strbuf_putdouble(buf, mv->points[j].timestamp);
            
            status |= strbuf_putchar(buf, '\n');
        }
    }

    return status;
}

int mdb_values_list_to_table(mdb_values_list_t *list, table_style_type_t style, strbuf_t *buf)
{
    size_t max_len[4];
    max_len[0] = strlen("NAME");
    max_len[1] = strlen("LABELS");
    max_len[2] = strlen("VALUE");
    max_len[3] = strlen("TIMESTAMP");

    for (size_t i = 0; i < list->num; i++) {
        size_t len = 0;
        if (list->ptr[i].name != NULL) {
            len = strlen(list->ptr[i].name);
            if (len > max_len[0])
                max_len[0] = len;
        }

        len = label_set_strlen(&list->ptr[i].labels);
        if (len > max_len[1])
            max_len[1] = len;
    }

    if (DTOA_MAX > max_len[2])
        max_len[2] = DTOA_MAX;

    if (DTOA_MAX > max_len[3])
        max_len[3] = DTOA_MAX;

    int status = 0;

    table_t tbl = {0};
    table_init(&tbl, buf, style, max_len, 4, 1);

    status |= table_begin(&tbl);
    status |= table_header_begin(&tbl);
    status |= table_header_cell(&tbl, "NAME");
    status |= table_header_cell(&tbl, "LABELS");
    status |= table_header_cell(&tbl, "VALUE");
    status |= table_header_cell(&tbl, "TIMESTAMP");
    status |= table_header_end(&tbl);

    char buffer[4096];
    strbuf_t lbuf = STRBUF_CREATE_STATIC(buffer);

    for (size_t i = 0; i < list->num; i++) {
        mdb_values_t *mv = &list->ptr[i];
        for (size_t j = 0; j < mv->num; j++) {
            status |= table_row_begin(&tbl);
            status |= table_row_cell(&tbl, mv->name);
        
            strbuf_reset(&lbuf);
            for (size_t k = 0; k < mv->labels.num ; k++) {
                if (k != 0)
                    strbuf_putchar(&lbuf, ',');
                strbuf_putstr(&lbuf, mv->labels.ptr[k].name);
                strbuf_putstr(&lbuf, "=\"");
                strbuf_putescape_label(&lbuf, mv->labels.ptr[k].value);
                strbuf_putchar(&lbuf, '"');
            }
            status |= table_row_cell(&tbl, lbuf.ptr);
        
            status |= table_row_cell_double(&tbl, mv->points[j].value);

            status |= table_row_cell_double(&tbl, mv->points[j].timestamp);
        
            status |= table_row_end(&tbl);
        }
    }

    status |= table_table_end(&tbl);

    return status;
}

