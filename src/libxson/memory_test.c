// SPDX-License-Identifier: GPL-2.0-only

/* Without memory the parsers give an error with its reason, and what they had is released
 * (the leaks and the wrong accesses are found with the address sanitizer). Every allocation
 * fails once, alone and with all the ones after it. */

#include "ncollectd.h"
#include "libutils/common.h"
#include "libutils/strbuf.h"
#include "libxson/bson_parse.h"
#include "libxson/json_parse.h"
#include "libxson/render.h"
#include "libxson/struct.h"
#include "libxson/syaml_parse.h"
#include "libxson/tree.h"
#include "libxson/value.h"
#include "libtest/alloc.h"
#include "libtest/testing.h"

/* What is tried. It returns 0 if it worked, or -1 with the reason in errbuf. */
typedef int (*try_t)(const void *arg, char *errbuf, size_t errbuf_size);

/* Returns the number of allocations that failed, one in every try, or -1 if a try was wrong */
static long try_all(try_t func, const void *arg, bool more)
{
    for (long n = 1;; n++) {
        char errbuf[256] = "";
        test_alloc_fail(n, more);
        int status = func(arg, errbuf, sizeof(errbuf));
        if (!test_alloc_restore()) {
            if (status != 0)
                printf("with memory: %s\n", errbuf);
            return status == 0 ? n - 1 : -1;
        }
        if ((status == 0) || (strstr(errbuf, "out of memory") == NULL)) {
            printf("allocation %ld: status %d, error '%s'\n", n, status, errbuf);
            return -1;
        }
    }
}

#define TRY_ALL(func, arg)                    \
    do {                                      \
        OK(try_all(func, arg, false) > 0);    \
        OK(try_all(func, arg, true) > 0);     \
    } while (0)

/* A text that is longer than two buffers of the parsers */
#define LONG_TEXT 5000

/* The states of the JSON and BSON parsers have memory for 128 levels, and more after them */
#define LEVELS 200

typedef struct {
    xson_render_type_t type;
    strbuf_t buf;
    size_t chunk;       /* the parser gets the text in parts of this size */
    uint64_t events;    /* the hash of the events */
} document_t;

/* The events are not stored: that would need memory */
static void add_event(void *ctx, char type, const void *data, size_t size)
{
    uint64_t *hash = ctx;
    *hash = (*hash ^ (unsigned char)type) * 1099511628211u;
    for (size_t i = 0; i < size; i++)
        *hash = (*hash ^ ((const unsigned char *)data)[i]) * 1099511628211u;
}

static bool on_null(void *ctx)
{
    add_event(ctx, 'n', NULL, 0);
    return true;
}

static bool on_boolean(void *ctx, int value)
{
    add_event(ctx, value ? 't' : 'f', NULL, 0);
    return true;
}

static bool on_integer(void *ctx, long long value)
{
    add_event(ctx, 'i', &value, sizeof(value));
    return true;
}

static bool on_double(void *ctx, double value)
{
    add_event(ctx, 'd', &value, sizeof(value));
    return true;
}

static bool on_string(void *ctx, const char *str, size_t len)
{
    add_event(ctx, 's', str, len);
    return true;
}

static bool on_start_map(void *ctx)
{
    add_event(ctx, '{', NULL, 0);
    return true;
}

static bool on_map_key(void *ctx, const char *str, size_t len)
{
    add_event(ctx, 'k', str, len);
    return true;
}

static bool on_end_map(void *ctx)
{
    add_event(ctx, '}', NULL, 0);
    return true;
}

static bool on_start_array(void *ctx)
{
    add_event(ctx, '[', NULL, 0);
    return true;
}

static bool on_end_array(void *ctx)
{
    add_event(ctx, ']', NULL, 0);
    return true;
}

static const xson_callbacks_t events = {
    .xson_null        = on_null,
    .xson_boolean     = on_boolean,
    .xson_integer     = on_integer,
    .xson_double      = on_double,
    .xson_string      = on_string,
    .xson_start_map   = on_start_map,
    .xson_map_key     = on_map_key,
    .xson_end_map     = on_end_map,
    .xson_start_array = on_start_array,
    .xson_end_array   = on_end_array,
};

/* Parse the document in chunks. The message of a parser needs memory too: without it the
 * status is what says that there was an error. */
#define PARSE(name, flags)                                                               \
    do {                                                                                 \
        name##_parser_t parser;                                                          \
        name##_parser_init(&parser, flags, &events, &hash);                              \
        for (size_t i = 0; (i < len) && (status == JSON_STATUS_OK); i += doc->chunk) {   \
            size_t size = len - i < doc->chunk ? len - i : doc->chunk;                   \
            status = name##_parser_parse(&parser, data + i, size);                       \
        }                                                                                \
        if (status == JSON_STATUS_OK)                                                    \
            status = name##_parser_complete(&parser);                                    \
        if (status != JSON_STATUS_OK) {                                                  \
            /* it is still in error */                                                   \
            if ((name##_parser_parse(&parser, data, len) == JSON_STATUS_OK) ||           \
                (name##_parser_complete(&parser) == JSON_STATUS_OK))                     \
                status = JSON_STATUS_OK;                                                 \
            unsigned char *errmsg = name##_parser_get_error(&parser, 1, data, len);      \
            ssnprintf(errbuf, errbuf_size, "%s",                                         \
                      errmsg != NULL ? (char *)errmsg : "out of memory");                \
            name##_parser_free_error(errmsg);                                            \
        }                                                                                \
        name##_parser_free(&parser);                                                     \
    } while (0)

static int try_events(const void *arg, char *errbuf, size_t errbuf_size)
{
    const document_t *doc = arg;
    const unsigned char *data = (const unsigned char *)doc->buf.ptr;
    size_t len = strbuf_len(&doc->buf);
    uint64_t hash = 14695981039346656037u;
    json_status_t status = JSON_STATUS_OK;

    switch (doc->type) {
    case XSON_RENDER_TYPE_JSON:
        PARSE(json, 0);
        break;
    case XSON_RENDER_TYPE_SYAML:
        PARSE(syaml, SYAML_TYPED_PLAIN_SCALARS);
        break;
    case XSON_RENDER_TYPE_BSON:
        PARSE(bson, 0);
        break;
    }

    if (status != JSON_STATUS_OK)
        return -1;
    if ((doc->events != 0) && (hash != doc->events)) {
        ssnprintf(errbuf, errbuf_size, "it has other events");
        return -1;
    }
    return 0;
}

static uint64_t hash_events(const document_t *doc)
{
    const unsigned char *data = (const unsigned char *)doc->buf.ptr;
    size_t len = strbuf_len(&doc->buf);
    uint64_t hash = 14695981039346656037u;
    json_parser_t parser;
    json_parser_init(&parser, 0, &events, &hash);
    json_status_t status = json_parser_parse(&parser, data, len);
    if (status == JSON_STATUS_OK)
        status = json_parser_complete(&parser);
    json_parser_free(&parser);
    return status == JSON_STATUS_OK ? hash : 0;
}

static void put_long(strbuf_t *buf, const char *text)
{
    for (size_t len = 0; len < LONG_TEXT; len += strlen(text))
        strbuf_putstr(buf, text);
}

/* A document that uses all the memory of the parser: strings and keys with escapes, that
 * are decoded, and many levels */
static void put_json(strbuf_t *buf, int levels)
{
    strbuf_putstr(buf, "{\"text\":\"");
    put_long(buf, "a\\tb\\u00e9 ");
    strbuf_putstr(buf, "\",\"ke\\ny\":[1,2.5,-3e2,true,false,null,\"\",\"x\"],\"long\":\"");
    put_long(buf, "without escapes ");
    strbuf_putstr(buf, "\",\"map\":{\"a\":{},\"b\":[]},\"levels\":");
    for (int i = 0; i < levels; i++)
        strbuf_putstr(buf, i % 2 == 0 ? "[" : "{\"l\":");
    strbuf_putstr(buf, "0");
    for (int i = levels - 1; i >= 0; i--)
        strbuf_putstr(buf, i % 2 == 0 ? "]" : "}");
    strbuf_putstr(buf, "}");
}

DEF_TEST(json)
{
    document_t doc = {.type = XSON_RENDER_TYPE_JSON, .buf = STRBUF_CREATE};
    put_json(&doc.buf, LEVELS);
    doc.events = hash_events(&doc);
    OK(doc.events != 0);

    /* whole, and with the tokens split between the chunks */
    const size_t chunks[] = {strbuf_len(&doc.buf), 1000, 7};
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(chunks); i++) {
        doc.chunk = chunks[i];
        TRY_ALL(try_events, &doc);
    }

    strbuf_destroy(&doc.buf);
    return 0;
}

DEF_TEST(syaml)
{
    document_t doc = {.type = XSON_RENDER_TYPE_SYAML, .buf = STRBUF_CREATE};
    strbuf_t *buf = &doc.buf;
    strbuf_putstr(buf, "plain: ");
    put_long(buf, "some words ");
    strbuf_putstr(buf, "\n  and\n\n  more\n'single ''key''': 'it''s\n\n  ");
    put_long(buf, "quoted ''text'' ");
    strbuf_putstr(buf, "end'\n\"double \\tkey\": \"");
    put_long(buf, "a\\tb\\u00e9 ");
    strbuf_putstr(buf, "\\\n  next\n  line\"\nempty: ''\nliteral: |+\n  ");
    put_long(buf, "literal ");
    strbuf_putstr(buf, "\n\n   more\n\nfolded: >\n  ");
    put_long(buf, "folded ");
    strbuf_putstr(buf, "\n  words\n\n    more\nnumbers:\n- 1\n- 2.5\n- true\n- ~\nlevels:\n");
    for (int i = 1; i < 100; i++)
        strbuf_printf(buf, "%*sl:\n", i, "");
    /* the last line has no line break */
    strbuf_printf(buf, "%*slast: 'x'", 100, "");

    const size_t chunks[] = {strbuf_len(buf), 1000, 7};
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(chunks); i++) {
        doc.chunk = chunks[i];
        TRY_ALL(try_events, &doc);
    }

    /* the block scalar that is pending at the end needs memory for its line break */
    strbuf_reset(buf);
    strbuf_putstr(buf, "|\n ");
    for (size_t len = 1; len < 2048; len++)
        strbuf_putchar(buf, 'x');
    strbuf_putchar(buf, '\n');
    doc.chunk = strbuf_len(buf);
    TRY_ALL(try_events, &doc);

    strbuf_destroy(buf);
    return 0;
}

DEF_TEST(bson)
{
    /* the levels of the render are less than the ones of the parser: they are made here */
    document_t doc = {.type = XSON_RENDER_TYPE_BSON, .buf = STRBUF_CREATE};
    strbuf_t *buf = &doc.buf;
    strbuf_t json = STRBUF_CREATE;
    char errbuf[256];

    put_json(&json, 20);
    xson_value_t *tree = xson_tree_parser(json.ptr, errbuf, sizeof(errbuf));
    OK(tree != NULL);
    strbuf_putstrn(buf, (const char[]){(char)BSON_TYPE_ARRAY}, 1);
    EXPECT_EQ_INT(0, xson_tree_render(tree, buf, XSON_RENDER_TYPE_BSON, 0));
    for (int i = 0; i < LEVELS; i++)
        strbuf_putstrn(buf, (const char[]){(char)BSON_TYPE_ARRAY}, 1);
    for (int i = 0; i < LEVELS + 1; i++)
        strbuf_putstrn(buf, (const char[]){(char)BSON_TYPE_ARRAY_END}, 1);
    xson_value_free(tree);
    strbuf_destroy(&json);

    const size_t chunks[] = {strbuf_len(buf), 1000, 7};
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(chunks); i++) {
        doc.chunk = chunks[i];
        TRY_ALL(try_events, &doc);
    }

    strbuf_destroy(buf);
    return 0;
}

typedef struct {
    const char *text;
    xson_value_t *tree;     /* the one that it has with memory */
} tree_arg_t;

/* A tree without a part is worse than none */
static int check_tree(xson_value_t *tree, const tree_arg_t *arg, char *errbuf, size_t errbuf_size)
{
    if (tree == NULL)
        return -1;
    int cmp = arg->tree != NULL ? xson_value_cmp(tree, arg->tree) : 0;
    if (cmp != 0)
        ssnprintf(errbuf, errbuf_size, "it is another tree");
    xson_value_free(tree);
    return cmp != 0 ? -1 : 0;
}

static int try_tree(const void *arg, char *errbuf, size_t errbuf_size)
{
    const tree_arg_t *targ = arg;
    return check_tree(xson_tree_parser(targ->text, errbuf, errbuf_size), targ,
                      errbuf, errbuf_size);
}

static int try_tree_syaml(const void *arg, char *errbuf, size_t errbuf_size)
{
    const tree_arg_t *targ = arg;
    return check_tree(xson_tree_parser_syaml(targ->text, errbuf, errbuf_size), targ,
                      errbuf, errbuf_size);
}

static int try_tree_chunks(const void *arg, char *errbuf, size_t errbuf_size)
{
    const tree_arg_t *targ = arg;
    size_t len = strlen(targ->text);
    xson_value_t *tree = NULL;

    xson_tree_parser_t *parser = xson_tree_parser_init(errbuf, errbuf_size);
    if (parser == NULL)
        return -1;
    int status = 0;
    for (size_t i = 0; (i < len) && (status == 0); i += 100)
        status = xson_tree_parser_chunk(parser, (const unsigned char *)targ->text + i,
                                        len - i < 100 ? len - i : 100);
    /* also after an error: it is the same one, and there is no tree */
    tree = xson_tree_parser_complete(parser);
    xson_tree_parser_free(parser);

    if ((status != 0) && (tree != NULL)) {
        xson_value_free(tree);
        return 0;
    }
    return check_tree(tree, targ, errbuf, errbuf_size);
}

static int try_clone(const void *arg, char *errbuf, size_t errbuf_size)
{
    const tree_arg_t *targ = arg;
    xson_value_t *tree = xson_value_clone(targ->tree);
    if (tree == NULL)
        ssnprintf(errbuf, errbuf_size, "out of memory");
    return check_tree(tree, targ, errbuf, errbuf_size);
}

DEF_TEST(tree)
{
    char errbuf[256];
    strbuf_t buf = STRBUF_CREATE;

    put_json(&buf, 20);
    tree_arg_t arg = {.text = buf.ptr};
    arg.tree = xson_tree_parser(arg.text, errbuf, sizeof(errbuf));
    OK(arg.tree != NULL);
    TRY_ALL(try_tree, &arg);
    TRY_ALL(try_tree_chunks, &arg);
    TRY_ALL(try_clone, &arg);
    xson_value_free(arg.tree);

    arg.text = "a: b\nc:\n- d\n- 'e''s'\n- f:\n    g: |\n      h\ni: ''\n";
    arg.tree = xson_tree_parser_syaml(arg.text, errbuf, sizeof(errbuf));
    OK(arg.tree != NULL);
    TRY_ALL(try_tree_syaml, &arg);
    TRY_ALL(try_clone, &arg);
    xson_value_free(arg.tree);
    strbuf_destroy(&buf);

    /* the reason of a callback is the one of the message, with the place */
    for (int i = 0; i < JSON_MAX_DEPTH; i++)
        strbuf_putchar(&buf, '[');
    OK(xson_tree_parser(buf.ptr, errbuf, sizeof(errbuf)) == NULL);
    OK(strncmp(errbuf, "parse error: maximum nesting depth exceeded\n", 44) == 0);
    OK(strstr(errbuf, "(right here)") != NULL);
    strbuf_destroy(&buf);
    return 0;
}

DEF_TEST(set_string)
{
    xson_value_t *value = xson_value_alloc_number(2);
    OK(value != NULL);

    test_alloc_fail(1, false);
    int status = xson_value_set_string(value, "text");
    OK(test_alloc_restore());
    EXPECT_EQ_INT(-1, status);
    /* it is as it was */
    EXPECT_EQ_INT(XSON_TYPE_NUMBER, value->type);
    EXPECT_EQ_DOUBLE(2, value->number);

    EXPECT_EQ_INT(0, xson_value_set_string(value, "text"));
    EXPECT_EQ_STR("text", value->string);
    xson_value_free(value);
    return 0;
}

typedef struct {
    char *name;
    int64_t port;
} endpoint_t;

typedef struct {
    char *id;
    char *value;
} label_t;

typedef struct {
    char *name;
    endpoint_t *primary;
    endpoint_t *endpoints;
    size_t endpoints_num;
    char **tags;
    size_t tags_num;
    label_t *labels;
    size_t labels_num;
} service_t;

static const xson_struct_attr_t endpoint_attrs[] = {
    XSON_STRUCT_STRING("name", endpoint_t, name, "unnamed"),
    XSON_STRUCT_INT64("port", endpoint_t, port, 80),
    XSON_STRUCT_END
};

static const xson_struct_attr_t service_attrs[] = {
    XSON_STRUCT_STRING("name", service_t, name, "default"),
    XSON_STRUCT_OBJECT("primary", service_t, primary, endpoint_t, endpoint_attrs),
    XSON_STRUCT_ARRAY_OBJECT("endpoints", service_t, endpoints, endpoints_num,
                             endpoint_t, endpoint_attrs),
    XSON_STRUCT_ARRAY_STRING("tags", service_t, tags, tags_num),
    XSON_STRUCT_MAP_STRING("labels", service_t, labels, labels_num, label_t, id, value),
    XSON_STRUCT_END
};

typedef struct {
    xson_render_type_t type;
    strbuf_t buf;
} struct_arg_t;

static int try_struct(const void *arg, char *errbuf, size_t errbuf_size)
{
    const struct_arg_t *sarg = arg;
    service_t *service = xson_struct_parse(sarg->type, sizeof(*service), service_attrs,
                                           sarg->buf.ptr, strbuf_len(&sarg->buf),
                                           errbuf, errbuf_size);
    if (service == NULL)
        return -1;
    bool good = (service->endpoints_num == 3) && (service->tags_num == 3) &&
                (service->labels_num == 2) && (strcmp(service->name, "w\teb") == 0) &&
                (strcmp(service->endpoints[1].name, "unnamed") == 0);
    if (!good)
        ssnprintf(errbuf, errbuf_size, "it is another struct");
    xson_struct_free(service, service_attrs);
    return good ? 0 : -1;
}

DEF_TEST(struct)
{
    static const char text[] =
        "{\"name\":\"w\\teb\",\"primary\":{\"port\":8080},"
        "\"endpoints\":[{\"name\":\"a\"},{\"port\":1},{\"name\":\"b\",\"port\":2}],"
        "\"tags\":[\"x\",\"y\",\"z\"],\"labels\":{\"env\":\"prod\",\"dc\":\"eu\"},"
        "\"unknown\":[1,{\"a\":\"b\"}]}";
    char errbuf[256];

    xson_value_t *tree = xson_tree_parser(text, errbuf, sizeof(errbuf));
    OK(tree != NULL);
    const xson_render_type_t types[] = {
        XSON_RENDER_TYPE_JSON, XSON_RENDER_TYPE_SYAML, XSON_RENDER_TYPE_BSON
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(types); i++) {
        struct_arg_t arg = {.type = types[i], .buf = STRBUF_CREATE};
        EXPECT_EQ_INT(0, xson_tree_render(tree, &arg.buf, types[i], 0));
        TRY_ALL(try_struct, &arg);
        strbuf_destroy(&arg.buf);
    }
    xson_value_free(tree);
    return 0;
}

int main(void)
{
    RUN_TEST(json);
    RUN_TEST(syaml);
    RUN_TEST(bson);
    RUN_TEST(tree);
    RUN_TEST(set_string);
    RUN_TEST(struct);

    END_TEST;
}
