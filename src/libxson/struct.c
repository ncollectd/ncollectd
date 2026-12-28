// SPDX-License-Identifier: GPL-2.0-only

#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include <math.h>

#include "libutils/common.h"
#include "libxson/json_parse.h"
#include "libxson/syaml_parse.h"
#include "libxson/bson_parse.h"
#include "libxson/render.h"
#include "libxson/struct.h"

/* The parser keeps a stack with a frame for each open object, array or map
 * of the document.  The value that arrives is stored in a slot, that depends
 * on the frame at the top of the stack: the field of the last key of an
 * object, a new element of an array or the value of the last entry of a map.
 * The keys that are not in the attributes have no slot, their values
 * are skipped. */

/* the integers are converted with strtoll and strtoull */
_Static_assert(sizeof(long long int) == sizeof(int64_t), "long long int is not int64_t");

typedef enum {
    FRAME_OBJECT,
    FRAME_ARRAY,
    FRAME_MAP
} frame_type_t;

typedef struct {
    frame_type_t type;
    /* object: the struct, array and map: the struct that has the field */
    void *st;
    /* object: the attributes of the struct */
    const xson_struct_attr_t *attrs;
    /* object: the attribute of the last key, NULL if it is unknown,
     * array and map: the attribute of the field */
    const xson_struct_attr_t *attr;
    /* map: the entry of the last key */
    void *entry;
} frame_t;

typedef struct {
    xson_render_type_t format;
    size_t struct_size;
    const xson_struct_attr_t *attrs;
    void *root;
    frame_t stack[JSON_MAX_DEPTH];
    size_t depth;
    /* depth inside of a value that is skipped */
    size_t skip;
    bool error;
    char *errbuf;
    size_t errbuf_size;
} context_t;

typedef enum {
    SLOT_OK,
    SLOT_SKIP,
    SLOT_ROOT,
    SLOT_ERROR
} slot_status_t;

typedef struct {
    xson_struct_type_t type;
    /* where the value is stored */
    void *ptr;
    /* the struct that has the field */
    void *st;
    const xson_struct_attr_t *attr;
    /* the object is stored in ptr, otherwise ptr is a pointer to the object */
    bool inplace;
} slot_t;

/* the fields are accessed with memcpy to not depend on the alignment of the casts */
static inline void *field_get_ptr(const void *field)
{
    void *ptr = NULL;
    memcpy(&ptr, field, sizeof(ptr));
    return ptr;
}

static inline void field_set_ptr(void *field, void *ptr)
{
    memcpy(field, &ptr, sizeof(ptr));
}

static inline size_t field_get_size(const void *field)
{
    size_t size = 0;
    memcpy(&size, field, sizeof(size));
    return size;
}

static inline void field_set_size(void *field, size_t size)
{
    memcpy(field, &size, sizeof(size));
}

static inline void *field_at(void *st, size_t offset)
{
    return (char *)st + offset;
}

static inline const void *field_at_const(const void *st, size_t offset)
{
    return (const char *)st + offset;
}

/* size of the elements of an array or of the entries of a map */
static size_t attr_item_size(const xson_struct_attr_t *attr)
{
    if (attr->type == XSON_STRUCT_TYPE_MAP)
        return attr->struct_size;

    switch (attr->item_type) {
    case XSON_STRUCT_TYPE_BOOLEAN:
        return sizeof(bool);
    case XSON_STRUCT_TYPE_INT64:
        return sizeof(int64_t);
    case XSON_STRUCT_TYPE_UINT64:
        return sizeof(uint64_t);
    case XSON_STRUCT_TYPE_DOUBLE:
        return sizeof(double);
    case XSON_STRUCT_TYPE_STRING:
        return sizeof(char *);
    case XSON_STRUCT_TYPE_OBJECT:
        return attr->struct_size;
    default:
        return 0;
    }
}

static void attr_reset(void *st, const xson_struct_attr_t *attr);

void xson_struct_reset(void *st, const xson_struct_attr_t *attrs)
{
    if ((st == NULL) || (attrs == NULL))
        return;

    for (size_t i = 0; attrs[i].type != XSON_STRUCT_TYPE_NONE; i++)
        attr_reset(st, &attrs[i]);
}

/* free the memory of a field and set it to zero */
static void attr_reset(void *st, const xson_struct_attr_t *attr)
{
    void *field = field_at(st, attr->offset);

    switch (attr->type) {
    case XSON_STRUCT_TYPE_NONE:
        break;
    case XSON_STRUCT_TYPE_BOOLEAN:
        memset(field, 0, sizeof(bool));
        break;
    case XSON_STRUCT_TYPE_INT64:
    case XSON_STRUCT_TYPE_UINT64:
    case XSON_STRUCT_TYPE_DOUBLE:
        memset(field, 0, sizeof(uint64_t));
        break;
    case XSON_STRUCT_TYPE_STRING:
        free(field_get_ptr(field));
        field_set_ptr(field, NULL);
        break;
    case XSON_STRUCT_TYPE_OBJECT: {
        void *object = field_get_ptr(field);
        if (object != NULL) {
            xson_struct_reset(object, attr->attrs);
            free(object);
        }
        field_set_ptr(field, NULL);
    }   break;
    case XSON_STRUCT_TYPE_ARRAY:
    case XSON_STRUCT_TYPE_MAP: {
        char *items = field_get_ptr(field);
        size_t num = field_get_size(field_at(st, attr->offset_size));
        size_t size = attr_item_size(attr);

        for (size_t i = 0; (items != NULL) && (i < num); i++) {
            char *item = items + i * size;
            char *value = item;
            if (attr->type == XSON_STRUCT_TYPE_MAP) {
                free(field_get_ptr(item + attr->offset_key));
                value = item + attr->offset_value;
            }
            if (attr->item_type == XSON_STRUCT_TYPE_STRING)
                free(field_get_ptr(value));
            else if (attr->item_type == XSON_STRUCT_TYPE_OBJECT)
                xson_struct_reset(item, attr->attrs);
        }

        free(items);
        field_set_ptr(field, NULL);
        field_set_size(field_at(st, attr->offset_size), 0);
    }   break;
    }
}

void xson_struct_free(void *st, const xson_struct_attr_t *attrs)
{
    if (st == NULL)
        return;

    xson_struct_reset(st, attrs);
    free(st);
}

int xson_struct_init(void *st, const xson_struct_attr_t *attrs)
{
    if ((st == NULL) || (attrs == NULL))
        return EINVAL;

    for (size_t i = 0; attrs[i].type != XSON_STRUCT_TYPE_NONE; i++) {
        const xson_struct_attr_t *attr = &attrs[i];
        void *field = field_at(st, attr->offset);

        switch (attr->type) {
        case XSON_STRUCT_TYPE_NONE:
            break;
        case XSON_STRUCT_TYPE_BOOLEAN:
            memcpy(field, &attr->boolean, sizeof(attr->boolean));
            break;
        case XSON_STRUCT_TYPE_INT64:
            memcpy(field, &attr->int64, sizeof(attr->int64));
            break;
        case XSON_STRUCT_TYPE_UINT64:
            memcpy(field, &attr->uint64, sizeof(attr->uint64));
            break;
        case XSON_STRUCT_TYPE_DOUBLE:
            memcpy(field, &attr->float64, sizeof(attr->float64));
            break;
        case XSON_STRUCT_TYPE_STRING: {
            char *str = NULL;
            if (attr->string != NULL) {
                str = strdup(attr->string);
                if (str == NULL)
                    return ENOMEM;
            }
            field_set_ptr(field, str);
        }   break;
        case XSON_STRUCT_TYPE_OBJECT:
            field_set_ptr(field, NULL);
            break;
        case XSON_STRUCT_TYPE_ARRAY:
        case XSON_STRUCT_TYPE_MAP:
            field_set_ptr(field, NULL);
            field_set_size(field_at(st, attr->offset_size), 0);
            break;
        }
    }

    return 0;
}

/* add a zeroed element to an array or an entry to a map */
static void *attr_append(void *st, const xson_struct_attr_t *attr)
{
    char *items = field_get_ptr(field_at(st, attr->offset));
    size_t num = field_get_size(field_at(st, attr->offset_size));
    size_t size = attr_item_size(attr);

    if (size == 0)
        return NULL;

    /* the capacity is the smallest power of two that is not less than num */
    if ((num & (num - 1)) == 0) {
        size_t alloc = num == 0 ? 1 : num * 2;
        if (alloc > (SIZE_MAX / size))
            return NULL;
        char *tmp = realloc(items, alloc * size);
        if (tmp == NULL)
            return NULL;
        items = tmp;
        field_set_ptr(field_at(st, attr->offset), items);
    }

    char *item = items + num * size;
    memset(item, 0, size);
    field_set_size(field_at(st, attr->offset_size), num + 1);
    return item;
}

__attribute__((format(printf, 2, 3)))
static bool context_error(context_t *ctx, const char *format, ...)
{
    if (!ctx->error && (ctx->errbuf != NULL) && (ctx->errbuf_size > 0)) {
        va_list ap;
        va_start(ap, format);
        vsnprintf(ctx->errbuf, ctx->errbuf_size, format, ap);
        va_end(ap);
    }
    ctx->error = true;
    return false;
}

static const char *type_name(xson_struct_type_t type)
{
    switch (type) {
    case XSON_STRUCT_TYPE_NONE:
        break;
    case XSON_STRUCT_TYPE_ARRAY:
        return "an array";
    case XSON_STRUCT_TYPE_MAP:
    case XSON_STRUCT_TYPE_OBJECT:
        return "an object";
    case XSON_STRUCT_TYPE_BOOLEAN:
        return "a boolean";
    case XSON_STRUCT_TYPE_INT64:
        return "an integer";
    case XSON_STRUCT_TYPE_UINT64:
        return "an unsigned integer";
    case XSON_STRUCT_TYPE_DOUBLE:
        return "a number";
    case XSON_STRUCT_TYPE_STRING:
        return "a string";
    }
    return "nothing";
}

static bool context_type_error(context_t *ctx, const slot_t *slot, const char *found)
{
    return context_error(ctx, "expected %s for '%s', found %s",
                              type_name(slot->type), slot->attr->attr, found);
}

static bool context_push(context_t *ctx, frame_type_t type, void *st,
                         const xson_struct_attr_t *attrs, const xson_struct_attr_t *attr)
{
    if (ctx->depth >= JSON_MAX_DEPTH)
        return context_error(ctx, "the document is nested too deeply");

    frame_t *frame = &ctx->stack[ctx->depth++];
    frame->type = type;
    frame->st = st;
    frame->attrs = attrs;
    frame->attr = attr;
    frame->entry = NULL;
    return true;
}

/* where the value that arrives is stored */
static slot_status_t context_slot(context_t *ctx, slot_t *slot)
{
    if (ctx->depth == 0)
        return SLOT_ROOT;

    frame_t *frame = &ctx->stack[ctx->depth - 1];

    slot->attr = frame->attr;
    slot->st = frame->st;

    switch (frame->type) {
    case FRAME_OBJECT:
        if (frame->attr == NULL)
            return SLOT_SKIP;
        slot->type = frame->attr->type;
        slot->ptr = field_at(frame->st, frame->attr->offset);
        slot->inplace = false;
        break;
    case FRAME_ARRAY:
        slot->type = frame->attr->item_type;
        slot->ptr = attr_append(frame->st, frame->attr);
        slot->inplace = true;
        if (slot->ptr == NULL) {
            context_error(ctx, "out of memory");
            return SLOT_ERROR;
        }
        break;
    case FRAME_MAP:
        slot->type = frame->attr->item_type;
        slot->ptr = frame->entry;
        slot->inplace = true;
        if (slot->type != XSON_STRUCT_TYPE_OBJECT)
            slot->ptr = field_at(frame->entry, frame->attr->offset_value);
        break;
    }

    return SLOT_OK;
}

static bool slot_set_null(context_t *ctx, slot_t *slot)
{
    switch (slot->type) {
    case XSON_STRUCT_TYPE_STRING:
        free(field_get_ptr(slot->ptr));
        field_set_ptr(slot->ptr, NULL);
        break;
    case XSON_STRUCT_TYPE_OBJECT:
        if (!slot->inplace) {
            attr_reset(slot->st, slot->attr);
        } else if (ctx->stack[ctx->depth - 1].type == FRAME_ARRAY) {
            /* the object is an element of an array */
            if (xson_struct_init(slot->ptr, slot->attr->attrs) != 0)
                return context_error(ctx, "out of memory");
        }
        break;
    case XSON_STRUCT_TYPE_ARRAY:
    case XSON_STRUCT_TYPE_MAP:
        attr_reset(slot->st, slot->attr);
        break;
    default:
        /* the booleans and the numbers keep its default */
        break;
    }

    return true;
}

static bool slot_set_boolean(context_t *ctx, slot_t *slot, bool value)
{
    if (slot->type != XSON_STRUCT_TYPE_BOOLEAN)
        return context_type_error(ctx, slot, "a boolean");

    memcpy(slot->ptr, &value, sizeof(value));
    return true;
}

static bool slot_set_number(context_t *ctx, slot_t *slot, const char *str, size_t len)
{
    char num[64];
    char *end = NULL;

    if ((slot->type != XSON_STRUCT_TYPE_INT64) && (slot->type != XSON_STRUCT_TYPE_UINT64) &&
        (slot->type != XSON_STRUCT_TYPE_DOUBLE))
        return context_type_error(ctx, slot, "a number");

    if ((len == 0) || (len >= sizeof(num)))
        return context_error(ctx, "invalid number for '%s'", slot->attr->attr);
    memcpy(num, str, len);
    num[len] = '\0';

    /* strtoll and friends skip spaces and accept a sign */
    bool digit = (num[0] >= '0') && (num[0] <= '9');
    bool negative = (num[0] == '-') && (len > 1);

    errno = 0;

    switch (slot->type) {
    case XSON_STRUCT_TYPE_INT64: {
        long long int value = strtoll(num, &end, 10);
        if ((!digit && !negative) || (end != (num + len)))
            return context_type_error(ctx, slot, "a number that is not an integer");
        if (errno == ERANGE)
            return context_error(ctx, "the number for '%s' is out of range", slot->attr->attr);
        int64_t int64 = value;
        memcpy(slot->ptr, &int64, sizeof(int64));
    }   break;
    case XSON_STRUCT_TYPE_UINT64: {
        unsigned long long int value = strtoull(num, &end, 10);
        if (negative && (strspn(num + 1, "0123456789") == (len - 1)))
            return context_error(ctx, "the number for '%s' is out of range", slot->attr->attr);
        if (!digit || (end != (num + len)))
            return context_type_error(ctx, slot, "a number that is not an unsigned integer");
        if (errno == ERANGE)
            return context_error(ctx, "the number for '%s' is out of range", slot->attr->attr);
        uint64_t uint64 = value;
        memcpy(slot->ptr, &uint64, sizeof(uint64));
    }   break;
    default: {
        /* the not finite numbers have this representation in the bson parser */
        bool finite = (strcmp(num, "nan") != 0) && (strcmp(num, "inf") != 0) &&
                      (strcmp(num, "-inf") != 0);
        double value = strtod(num, &end);
        if ((end != (num + len)) ||
            (finite && ((num[0] == '+') || (strspn(num, "0123456789+-.eE") != len))))
            return context_error(ctx, "invalid number for '%s'", slot->attr->attr);
        if ((errno == ERANGE) && ((value == HUGE_VAL) || (value == -HUGE_VAL)))
            return context_error(ctx, "the number for '%s' is out of range", slot->attr->attr);
        memcpy(slot->ptr, &value, sizeof(value));
    }   break;
    }

    return true;
}

static bool slot_set_string(context_t *ctx, slot_t *slot, const char *str, size_t len)
{
    if (slot->type != XSON_STRUCT_TYPE_STRING) {
        if (ctx->format != XSON_RENDER_TYPE_SYAML)
            return context_type_error(ctx, slot, "a string");

        /* in StrictYAML the type of a scalar is the type of the field */
        if (len == 0)
            return slot_set_null(ctx, slot);

        switch (slot->type) {
        case XSON_STRUCT_TYPE_BOOLEAN:
            if ((len == 4) && (memcmp(str, "true", 4) == 0))
                return slot_set_boolean(ctx, slot, true);
            if ((len == 5) && (memcmp(str, "false", 5) == 0))
                return slot_set_boolean(ctx, slot, false);
            return context_type_error(ctx, slot, "a string");
        case XSON_STRUCT_TYPE_INT64:
        case XSON_STRUCT_TYPE_UINT64:
        case XSON_STRUCT_TYPE_DOUBLE:
            /* is it a number? */
            if ((str[0] != '-') && (str[0] != '.') && ((str[0] < '0') || (str[0] > '9')))
                return context_type_error(ctx, slot, "a string");
            return slot_set_number(ctx, slot, str, len);
        default:
            return context_type_error(ctx, slot, "a string");
        }
    }

    char *nstr = malloc(len + 1);
    if (nstr == NULL)
        return context_error(ctx, "out of memory");
    if (len > 0)
        memcpy(nstr, str, len);
    nstr[len] = '\0';

    free(field_get_ptr(slot->ptr));
    field_set_ptr(slot->ptr, nstr);
    return true;
}

static bool handle_null(void *ctx)
{
    context_t *sctx = ctx;
    slot_t slot = {0};

    if (sctx->skip > 0)
        return true;

    switch (context_slot(sctx, &slot)) {
    case SLOT_OK:
        return slot_set_null(sctx, &slot);
    case SLOT_SKIP:
        return true;
    case SLOT_ROOT:
        return context_error(sctx, "expected an object, found a null");
    case SLOT_ERROR:
        break;
    }
    return false;
}

static bool handle_boolean(void *ctx, int value)
{
    context_t *sctx = ctx;
    slot_t slot = {0};

    if (sctx->skip > 0)
        return true;

    switch (context_slot(sctx, &slot)) {
    case SLOT_OK:
        return slot_set_boolean(sctx, &slot, value ? true : false);
    case SLOT_SKIP:
        return true;
    case SLOT_ROOT:
        return context_error(sctx, "expected an object, found a boolean");
    case SLOT_ERROR:
        break;
    }
    return false;
}

static bool handle_number(void *ctx, const char *number_val, size_t number_len)
{
    context_t *sctx = ctx;
    slot_t slot = {0};

    if (sctx->skip > 0)
        return true;

    switch (context_slot(sctx, &slot)) {
    case SLOT_OK:
        return slot_set_number(sctx, &slot, number_val, number_len);
    case SLOT_SKIP:
        return true;
    case SLOT_ROOT:
        return context_error(sctx, "expected an object, found a number");
    case SLOT_ERROR:
        break;
    }
    return false;
}

static bool handle_string(void *ctx, const char *str, size_t str_len)
{
    context_t *sctx = ctx;
    slot_t slot = {0};

    if (sctx->skip > 0)
        return true;

    switch (context_slot(sctx, &slot)) {
    case SLOT_OK:
        return slot_set_string(sctx, &slot, str, str_len);
    case SLOT_SKIP:
        return true;
    case SLOT_ROOT:
        return context_error(sctx, "expected an object, found a string");
    case SLOT_ERROR:
        break;
    }
    return false;
}

static bool handle_start_map(void *ctx)
{
    context_t *sctx = ctx;
    slot_t slot = {0};

    if (sctx->skip > 0) {
        sctx->skip++;
        return true;
    }

    switch (context_slot(sctx, &slot)) {
    case SLOT_OK:
        break;
    case SLOT_SKIP:
        sctx->skip = 1;
        return true;
    case SLOT_ROOT:
        sctx->root = calloc(1, sctx->struct_size);
        if (sctx->root == NULL)
            return context_error(sctx, "out of memory");
        if (xson_struct_init(sctx->root, sctx->attrs) != 0)
            return context_error(sctx, "out of memory");
        return context_push(sctx, FRAME_OBJECT, sctx->root, sctx->attrs, NULL);
    case SLOT_ERROR:
        return false;
    }

    if (slot.type == XSON_STRUCT_TYPE_MAP) {
        /* the key can be repeated */
        attr_reset(slot.st, slot.attr);
        return context_push(sctx, FRAME_MAP, slot.st, NULL, slot.attr);
    }

    if (slot.type != XSON_STRUCT_TYPE_OBJECT)
        return context_type_error(sctx, &slot, "an object");

    void *object = slot.ptr;
    if (!slot.inplace) {
        attr_reset(slot.st, slot.attr);
        object = calloc(1, slot.attr->struct_size);
        if (object == NULL)
            return context_error(sctx, "out of memory");
        field_set_ptr(slot.ptr, object);
    }

    /* the entry of a map has its defaults since its key was found */
    if (!slot.inplace || (sctx->stack[sctx->depth - 1].type == FRAME_ARRAY)) {
        if (xson_struct_init(object, slot.attr->attrs) != 0)
            return context_error(sctx, "out of memory");
    }

    return context_push(sctx, FRAME_OBJECT, object, slot.attr->attrs, NULL);
}

static bool handle_map_key(void *ctx, const char *key, size_t size)
{
    context_t *sctx = ctx;

    if (sctx->skip > 0)
        return true;

    if (sctx->depth == 0)
        return context_error(sctx, "unexpected key");

    frame_t *frame = &sctx->stack[sctx->depth - 1];

    if (frame->type == FRAME_OBJECT) {
        frame->attr = NULL;
        for (size_t i = 0; frame->attrs[i].type != XSON_STRUCT_TYPE_NONE; i++) {
            if ((frame->attrs[i].attr_size == size) &&
                (memcmp(key, frame->attrs[i].attr, size) == 0)) {
                frame->attr = &frame->attrs[i];
                break;
            }
        }
        return true;
    }

    if (frame->type != FRAME_MAP)
        return context_error(sctx, "unexpected key");

    char *nkey = malloc(size + 1);
    if (nkey == NULL)
        return context_error(sctx, "out of memory");
    if (size > 0)
        memcpy(nkey, key, size);
    nkey[size] = '\0';

    frame->entry = attr_append(frame->st, frame->attr);
    if (frame->entry == NULL) {
        free(nkey);
        return context_error(sctx, "out of memory");
    }
    field_set_ptr(field_at(frame->entry, frame->attr->offset_key), nkey);

    if (frame->attr->item_type == XSON_STRUCT_TYPE_OBJECT) {
        if (xson_struct_init(frame->entry, frame->attr->attrs) != 0)
            return context_error(sctx, "out of memory");
    }

    return true;
}

static bool handle_start_array(void *ctx)
{
    context_t *sctx = ctx;
    slot_t slot = {0};

    if (sctx->skip > 0) {
        sctx->skip++;
        return true;
    }

    switch (context_slot(sctx, &slot)) {
    case SLOT_OK:
        break;
    case SLOT_SKIP:
        sctx->skip = 1;
        return true;
    case SLOT_ROOT:
        return context_error(sctx, "expected an object, found an array");
    case SLOT_ERROR:
        return false;
    }

    if (slot.type != XSON_STRUCT_TYPE_ARRAY)
        return context_type_error(sctx, &slot, "an array");

    /* the key can be repeated */
    attr_reset(slot.st, slot.attr);
    return context_push(sctx, FRAME_ARRAY, slot.st, NULL, slot.attr);
}

static bool handle_end(void *ctx)
{
    context_t *sctx = ctx;

    if (sctx->skip > 0) {
        sctx->skip--;
        return true;
    }

    if (sctx->depth == 0)
        return context_error(sctx, "unexpected end of an object or an array");

    sctx->depth--;
    return true;
}

static const xson_callbacks_t callbacks = {
    .xson_null        = handle_null,        /* null        = */
    .xson_boolean     = handle_boolean,     /* boolean     = */
    .xson_integer     = NULL,               /* integer     = */
    .xson_double      = NULL,               /* double      = */
    .xson_number      = handle_number,      /* number      = */
    .xson_string      = handle_string,      /* string      = */
    .xson_start_map   = handle_start_map,   /* start map   = */
    .xson_map_key     = handle_map_key,     /* map key     = */
    .xson_end_map     = handle_end,         /* end map     = */
    .xson_start_array = handle_start_array, /* start array = */
    .xson_end_array   = handle_end          /* end array   = */
};

/* the error of the parser, or where the error of a callback was found */
static void context_parser_error(context_t *ctx, unsigned char *errmsg,
                                 const char *where, size_t position)
{
    if ((ctx->errbuf != NULL) && (ctx->errbuf_size > 0)) {
        if (!ctx->error) {
            ssnprintf(ctx->errbuf, ctx->errbuf_size, "%s",
                      errmsg != NULL ? (char *)errmsg : "out of memory");
        } else {
            size_t len = strlen(ctx->errbuf);
            ssnprintf(ctx->errbuf + len, ctx->errbuf_size - len, " at %s %zu", where, position);
        }
    }
    ctx->error = true;
}

void *xson_struct_parse(xson_render_type_t type, size_t struct_size,
                        const xson_struct_attr_t *attrs, const void *input, size_t input_len,
                        char *error_buffer, size_t error_buffer_size)
{
    const unsigned char *data = input;

    if ((error_buffer != NULL) && (error_buffer_size > 0))
        memset(error_buffer, 0, error_buffer_size);

    context_t *ctx = calloc(1, sizeof(*ctx));
    if (ctx == NULL) {
        if (error_buffer != NULL)
            snprintf(error_buffer, error_buffer_size, "out of memory");
        return NULL;
    }

    ctx->format = type;
    ctx->struct_size = struct_size;
    ctx->attrs = attrs;
    ctx->errbuf = error_buffer;
    ctx->errbuf_size = error_buffer_size;

    json_status_t status = JSON_STATUS_ERROR;

    if ((attrs == NULL) || ((input == NULL) && (input_len > 0))) {
        context_error(ctx, "invalid arguments");
    } else if (type == XSON_RENDER_TYPE_JSON) {
        json_parser_t handle;
        json_parser_init(&handle, 0, &callbacks, ctx);

        status = json_parser_parse(&handle, data, input_len);
        if (status == JSON_STATUS_OK)
            status = json_parser_complete(&handle);

        if (status != JSON_STATUS_OK) {
            size_t line = 1;
            size_t consumed = json_parser_get_bytes_consumed(&handle);
            for (size_t i = 0; (i < consumed) && (i < input_len); i++) {
                if (data[i] == '\n')
                    line++;
            }
            unsigned char *errmsg = json_parser_get_error(&handle, 1, data, input_len);
            context_parser_error(ctx, errmsg, "line", line);
            json_parser_free_error(errmsg);
        }
        json_parser_free(&handle);
    } else if (type == XSON_RENDER_TYPE_SYAML) {
        syaml_parser_t handle;
        syaml_parser_init(&handle, 0, &callbacks, ctx);

        status = syaml_parser_parse(&handle, data, input_len);
        if (status == JSON_STATUS_OK)
            status = syaml_parser_complete(&handle);

        if (status != JSON_STATUS_OK) {
            unsigned char *errmsg = syaml_parser_get_error(&handle, 1, data, input_len);
            context_parser_error(ctx, errmsg, "line", handle.error_line);
            syaml_parser_free_error(errmsg);
        }
        syaml_parser_free(&handle);
    } else {
        bson_parser_t handle;
        bson_parser_init(&handle, 0, &callbacks, ctx);

        status = bson_parser_parse(&handle, data, input_len);
        if (status == JSON_STATUS_OK)
            status = bson_parser_complete(&handle);

        if (status != JSON_STATUS_OK) {
            unsigned char *errmsg = bson_parser_get_error(&handle, 1, data, input_len);
            context_parser_error(ctx, errmsg, "byte",
                                 (size_t)handle.total_consumed + handle.bytes_consumed);
            bson_parser_free_error(errmsg);
        }
        bson_parser_free(&handle);
    }

    void *root = ctx->root;
    if ((status != JSON_STATUS_OK) || ctx->error) {
        xson_struct_free(root, attrs);
        root = NULL;
    }

    free(ctx);
    return root;
}

void *xson_struct_parse_object(size_t struct_size, const xson_struct_attr_t *attrs,
                               const char *input, char *error_buffer, size_t error_buffer_size)
{
    return xson_struct_parse(XSON_RENDER_TYPE_JSON, struct_size, attrs,
                             input, input != NULL ? strlen(input) : 0,
                             error_buffer, error_buffer_size);
}

static xson_render_status_t render_struct(xson_render_t *r, const void *st,
                                          const xson_struct_attr_t *attrs);

static xson_render_status_t render_value(xson_render_t *r, xson_struct_type_t type,
                                         const void *ptr, const xson_struct_attr_t *attr)
{
    switch (type) {
    case XSON_STRUCT_TYPE_BOOLEAN: {
        bool value = false;
        memcpy(&value, ptr, sizeof(value));
        return xson_render_bool(r, value);
    }
    case XSON_STRUCT_TYPE_INT64: {
        int64_t value = 0;
        memcpy(&value, ptr, sizeof(value));
        return xson_render_integer(r, value);
    }
    case XSON_STRUCT_TYPE_UINT64: {
        uint64_t value = 0;
        memcpy(&value, ptr, sizeof(value));
        return xson_render_uinteger(r, value);
    }
    case XSON_STRUCT_TYPE_DOUBLE: {
        double value = 0;
        memcpy(&value, ptr, sizeof(value));
        return xson_render_double(r, value);
    }
    case XSON_STRUCT_TYPE_STRING: {
        const char *str = field_get_ptr(ptr);
        if (str == NULL)
            return xson_render_null(r);
        return xson_render_string(r, str);
    }
    case XSON_STRUCT_TYPE_OBJECT:
        /* an object that is an element of an array or the value of a map */
        return render_struct(r, ptr, attr->attrs);
    default:
        break;
    }

    return XSON_RENDER_STATUS_IN_ERROR_STATE;
}

static xson_render_status_t render_struct(xson_render_t *r, const void *st,
                                          const xson_struct_attr_t *attrs)
{
    xson_render_status_t status = xson_render_map_open(r);

    for (size_t i = 0; attrs[i].type != XSON_STRUCT_TYPE_NONE; i++) {
        const xson_struct_attr_t *attr = &attrs[i];
        const void *field = field_at_const(st, attr->offset);

        status |= xson_render_key_string(r, attr->attr);

        switch (attr->type) {
        case XSON_STRUCT_TYPE_OBJECT: {
            const void *object = field_get_ptr(field);
            if (object == NULL)
                status |= xson_render_null(r);
            else
                status |= render_struct(r, object, attr->attrs);
        }   break;
        case XSON_STRUCT_TYPE_ARRAY:
        case XSON_STRUCT_TYPE_MAP: {
            const char *items = field_get_ptr(field);
            size_t num = items != NULL ? field_get_size(field_at_const(st, attr->offset_size)) : 0;
            size_t size = attr_item_size(attr);

            if (attr->type == XSON_STRUCT_TYPE_ARRAY)
                status |= xson_render_array_open_size(r, (ssize_t)num);
            else
                status |= xson_render_map_open_size(r, (ssize_t)num);

            for (size_t n = 0; n < num; n++) {
                const char *item = items + n * size;
                const char *value = item;
                if (attr->type == XSON_STRUCT_TYPE_MAP) {
                    const char *key = field_get_ptr(item + attr->offset_key);
                    status |= xson_render_key_string(r, key != NULL ? key : "");
                    if (attr->item_type != XSON_STRUCT_TYPE_OBJECT)
                        value = item + attr->offset_value;
                }
                status |= render_value(r, attr->item_type, value, attr);
            }

            if (attr->type == XSON_STRUCT_TYPE_ARRAY)
                status |= xson_render_array_close(r);
            else
                status |= xson_render_map_close(r);
        }   break;
        default:
            status |= render_value(r, attr->type, field, attr);
            break;
        }
    }

    status |= xson_render_map_close(r);
    return status;
}

int xson_struct_render(const void *st, const xson_struct_attr_t *attrs, strbuf_t *buf,
                       xson_render_type_t type, xson_render_option_t options)
{
    if ((st == NULL) || (attrs == NULL) || (buf == NULL))
        return -1;

    xson_render_t r = {0};
    xson_render_init(&r, buf, type, options);

    return render_struct(&r, st, attrs) == XSON_RENDER_STATUS_OK ? 0 : -1;
}
