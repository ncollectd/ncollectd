/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "libutils/strbuf.h"
#include "libxson/render.h"

/* Declarative mapping between C structs and documents.
 *
 * A struct is described with an array of attributes, one for each field
 * that is mapped to a key of the document, finished with XSON_STRUCT_END:
 *
 *     typedef struct {
 *         char *name;
 *         int64_t port;
 *     } endpoint_t;
 *
 *     typedef struct {
 *         char *key;
 *         char *value;
 *     } label_t;
 *
 *     typedef struct {
 *         char *name;
 *         bool enabled;
 *         endpoint_t *primary;
 *         endpoint_t *endpoints;
 *         size_t endpoints_num;
 *         label_t *labels;
 *         size_t labels_num;
 *     } service_t;
 *
 *     static const xson_struct_attr_t endpoint_attrs[] = {
 *         XSON_STRUCT_STRING("name", endpoint_t, name, NULL),
 *         XSON_STRUCT_INT64("port", endpoint_t, port, 80),
 *         XSON_STRUCT_END
 *     };
 *
 *     static const xson_struct_attr_t service_attrs[] = {
 *         XSON_STRUCT_STRING("name", service_t, name, NULL),
 *         XSON_STRUCT_BOOLEAN("enabled", service_t, enabled, true),
 *         XSON_STRUCT_OBJECT("primary", service_t, primary, endpoint_t, endpoint_attrs),
 *         XSON_STRUCT_ARRAY_OBJECT("endpoints", service_t, endpoints, endpoints_num,
 *                                  endpoint_t, endpoint_attrs),
 *         XSON_STRUCT_MAP_STRING("labels", service_t, labels, labels_num,
 *                                label_t, key, value),
 *         XSON_STRUCT_END
 *     };
 *
 *     service_t *service = xson_struct_parse(XSON_RENDER_TYPE_JSON, sizeof(*service),
 *                                            service_attrs, input, strlen(input),
 *                                            errbuf, sizeof(errbuf));
 *     ...
 *     xson_struct_free(service, service_attrs);
 *
 * The type of the fields must be:
 *   - XSON_STRUCT_BOOLEAN: bool
 *   - XSON_STRUCT_INT64:   int64_t
 *   - XSON_STRUCT_UINT64:  uint64_t
 *   - XSON_STRUCT_DOUBLE:  double
 *   - XSON_STRUCT_STRING:  char *, an allocated string or NULL.
 *   - XSON_STRUCT_OBJECT:  a pointer to an allocated struct or NULL.
 *   - XSON_STRUCT_ARRAY_*: a pointer to an allocated array of elements (bool,
 *                          int64_t, uint64_t, double, char * or structs) and
 *                          a size_t field with the number of elements.
 *   - XSON_STRUCT_MAP_*:   for the objects whose keys are not known.  A pointer
 *                          to an allocated array of entries and a size_t field
 *                          with the number of entries.  An entry is a struct with
 *                          a char * field for the key and a field for the value
 *                          (XSON_STRUCT_MAP_BOOLEAN, ...) or with the fields of
 *                          the object that is the value (XSON_STRUCT_MAP_OBJECT).
 * The macros check the type of the fields at compile time.
 */

typedef enum {
    XSON_STRUCT_TYPE_NONE,
    XSON_STRUCT_TYPE_ARRAY,
    XSON_STRUCT_TYPE_MAP,
    XSON_STRUCT_TYPE_OBJECT,
    XSON_STRUCT_TYPE_BOOLEAN,
    XSON_STRUCT_TYPE_INT64,
    XSON_STRUCT_TYPE_UINT64,
    XSON_STRUCT_TYPE_DOUBLE,
    XSON_STRUCT_TYPE_STRING
} xson_struct_type_t;

struct xson_struct_attr;
typedef struct xson_struct_attr xson_struct_attr_t;

struct xson_struct_attr {
    /* key in the document */
    const char *attr;
    size_t attr_size;
    xson_struct_type_t type;
    /* type of the elements of an array or of the values of a map */
    xson_struct_type_t item_type;
    /* offset of the field */
    size_t offset;
    /* offset of the field with the number of elements of an array or a map */
    size_t offset_size;
    /* size of the struct of an object, of the struct that is
     * the element of an array or of the entry of a map */
    size_t struct_size;
    /* offset of the key and of the value in the entry of a map */
    size_t offset_key;
    size_t offset_value;
    /* attributes of the struct of an object */
    const xson_struct_attr_t *attrs;
    /* default value */
    union {
        bool boolean;
        int64_t int64;
        uint64_t uint64;
        double float64;
        const char *string;
    };
};

/* offsetof that fails to compile if the type of the field is not t */
#define XSON_STRUCT_OFFSET(s, f, t) \
    (offsetof(s, f) + 0 * sizeof(_Generic(((s *)0)->f, t: 0)))

#define XSON_STRUCT_BOOLEAN(a, s, f, d) \
    { .attr = a, .attr_size = sizeof(a)-1, .type = XSON_STRUCT_TYPE_BOOLEAN, \
      .offset = XSON_STRUCT_OFFSET(s, f, bool), .boolean = d }
#define XSON_STRUCT_INT64(a, s, f, d) \
    { .attr = a, .attr_size = sizeof(a)-1, .type = XSON_STRUCT_TYPE_INT64, \
      .offset = XSON_STRUCT_OFFSET(s, f, int64_t), .int64 = d }
#define XSON_STRUCT_UINT64(a, s, f, d) \
    { .attr = a, .attr_size = sizeof(a)-1, .type = XSON_STRUCT_TYPE_UINT64, \
      .offset = XSON_STRUCT_OFFSET(s, f, uint64_t), .uint64 = d }
#define XSON_STRUCT_DOUBLE(a, s, f, d) \
    { .attr = a, .attr_size = sizeof(a)-1, .type = XSON_STRUCT_TYPE_DOUBLE, \
      .offset = XSON_STRUCT_OFFSET(s, f, double), .float64 = d }
#define XSON_STRUCT_STRING(a, s, f, d) \
    { .attr = a, .attr_size = sizeof(a)-1, .type = XSON_STRUCT_TYPE_STRING, \
      .offset = XSON_STRUCT_OFFSET(s, f, char *), .string = d }

/* f is a pointer to the struct ss, that is described by the attributes ja */
#define XSON_STRUCT_OBJECT(a, s, f, ss, ja) \
    { .attr = a, .attr_size = sizeof(a)-1, .type = XSON_STRUCT_TYPE_OBJECT, \
      .offset = XSON_STRUCT_OFFSET(s, f, ss *), .struct_size = sizeof(ss), .attrs = ja }

/* f is a pointer to the elements and nf is the number of elements */
#define XSON_STRUCT_ARRAY(a, s, f, nf, t, it) \
    .attr = a, .attr_size = sizeof(a)-1, .type = XSON_STRUCT_TYPE_ARRAY, .item_type = it, \
    .offset = XSON_STRUCT_OFFSET(s, f, t *), .offset_size = XSON_STRUCT_OFFSET(s, nf, size_t)

#define XSON_STRUCT_ARRAY_BOOLEAN(a, s, f, nf) \
    { XSON_STRUCT_ARRAY(a, s, f, nf, bool, XSON_STRUCT_TYPE_BOOLEAN) }
#define XSON_STRUCT_ARRAY_INT64(a, s, f, nf) \
    { XSON_STRUCT_ARRAY(a, s, f, nf, int64_t, XSON_STRUCT_TYPE_INT64) }
#define XSON_STRUCT_ARRAY_UINT64(a, s, f, nf) \
    { XSON_STRUCT_ARRAY(a, s, f, nf, uint64_t, XSON_STRUCT_TYPE_UINT64) }
#define XSON_STRUCT_ARRAY_DOUBLE(a, s, f, nf) \
    { XSON_STRUCT_ARRAY(a, s, f, nf, double, XSON_STRUCT_TYPE_DOUBLE) }
#define XSON_STRUCT_ARRAY_STRING(a, s, f, nf) \
    { XSON_STRUCT_ARRAY(a, s, f, nf, char *, XSON_STRUCT_TYPE_STRING) }
/* the elements are structs ss, that are described by the attributes ja */
#define XSON_STRUCT_ARRAY_OBJECT(a, s, f, nf, ss, ja) \
    { XSON_STRUCT_ARRAY(a, s, f, nf, ss, XSON_STRUCT_TYPE_OBJECT), \
      .struct_size = sizeof(ss), .attrs = ja }

/* f is a pointer to the entries and nf is the number of entries,
 * an entry is a struct es with the key in the field kf */
#define XSON_STRUCT_MAP(a, s, f, nf, es, kf, it) \
    .attr = a, .attr_size = sizeof(a)-1, .type = XSON_STRUCT_TYPE_MAP, .item_type = it, \
    .offset = XSON_STRUCT_OFFSET(s, f, es *), .offset_size = XSON_STRUCT_OFFSET(s, nf, size_t), \
    .struct_size = sizeof(es), .offset_key = XSON_STRUCT_OFFSET(es, kf, char *)

/* the value is in the field vf of the entry */
#define XSON_STRUCT_MAP_BOOLEAN(a, s, f, nf, es, kf, vf) \
    { XSON_STRUCT_MAP(a, s, f, nf, es, kf, XSON_STRUCT_TYPE_BOOLEAN), \
      .offset_value = XSON_STRUCT_OFFSET(es, vf, bool) }
#define XSON_STRUCT_MAP_INT64(a, s, f, nf, es, kf, vf) \
    { XSON_STRUCT_MAP(a, s, f, nf, es, kf, XSON_STRUCT_TYPE_INT64), \
      .offset_value = XSON_STRUCT_OFFSET(es, vf, int64_t) }
#define XSON_STRUCT_MAP_UINT64(a, s, f, nf, es, kf, vf) \
    { XSON_STRUCT_MAP(a, s, f, nf, es, kf, XSON_STRUCT_TYPE_UINT64), \
      .offset_value = XSON_STRUCT_OFFSET(es, vf, uint64_t) }
#define XSON_STRUCT_MAP_DOUBLE(a, s, f, nf, es, kf, vf) \
    { XSON_STRUCT_MAP(a, s, f, nf, es, kf, XSON_STRUCT_TYPE_DOUBLE), \
      .offset_value = XSON_STRUCT_OFFSET(es, vf, double) }
#define XSON_STRUCT_MAP_STRING(a, s, f, nf, es, kf, vf) \
    { XSON_STRUCT_MAP(a, s, f, nf, es, kf, XSON_STRUCT_TYPE_STRING), \
      .offset_value = XSON_STRUCT_OFFSET(es, vf, char *) }
/* the value is an object whose attributes ja are fields of the entry */
#define XSON_STRUCT_MAP_OBJECT(a, s, f, nf, es, kf, ja) \
    { XSON_STRUCT_MAP(a, s, f, nf, es, kf, XSON_STRUCT_TYPE_OBJECT), .attrs = ja }

#define XSON_STRUCT_END \
    { .type = XSON_STRUCT_TYPE_NONE }

/**
 * Parse a document, that must be an object, into a new allocated struct.
 *
 * The fields have its default value if the key is not in the document,
 * the pointers that have no default are NULL.  The keys of the document
 * that are not in the attributes are ignored.  A null value sets the strings
 * and the objects to NULL and makes the arrays and the maps empty, the
 * booleans and the numbers keep its default.  If a key is repeated the
 * last value is used.  It is an error if the type of a value is not the
 * type of the field, or if a number is out of the range of the field.
 *
 * As in StrictYAML, with XSON_RENDER_TYPE_SYAML the type of the scalars
 * is the type of the field: "1" is a number for a number and a string for
 * a string.  An empty value is a null, except for the strings.
 *
 * \param type        format of the input.
 * \param struct_size size of the struct.
 * \param attrs       attributes of the struct.
 * \param input       document, it does not need to be null terminated.
 * \param input_len   length, in bytes, of the document.
 * \param error_buffer if not NULL the message of the error is written here.
 *
 * \returns the struct, it must be freed with xson_struct_free, or NULL if
 * there is an error.
 */
void *xson_struct_parse(xson_render_type_t type, size_t struct_size,
                        const xson_struct_attr_t *attrs, const void *input, size_t input_len,
                        char *error_buffer, size_t error_buffer_size);

/** Parse a null terminated JSON document into a new allocated struct */
void *xson_struct_parse_object(size_t struct_size, const xson_struct_attr_t *attrs,
                               const char *input, char *error_buffer, size_t error_buffer_size);

/** Render the struct as an object with a key for each attribute.
 *  The strings and the objects that are NULL are rendered as null.
 *  With XSON_RENDER_TYPE_BSON the content of buf is binary,
 *  its length is strbuf_len().
 *  \returns 0 on success. */
int xson_struct_render(const void *st, const xson_struct_attr_t *attrs, strbuf_t *buf,
                       xson_render_type_t type, xson_render_option_t options);

/** Set the fields of the struct to its default values, the struct must be
 *  uninitialized or empty.
 *  \returns 0 on success. */
int xson_struct_init(void *st, const xson_struct_attr_t *attrs);

/** Free the memory of the fields of the struct and set them to zero,
 *  the struct itself is not freed */
void xson_struct_reset(void *st, const xson_struct_attr_t *attrs);

/** Free the memory of the fields of the struct and the struct */
void xson_struct_free(void *st, const xson_struct_attr_t *attrs);
