// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: Copyright (c) 2010-2022 Mustache Contributors

/* The tests of the mustache specification (https://github.com/mustache/spec,
 * MIT license) for libmustache.
 *
 * The cases are the mandatory modules of the specification (the JSON files
 * of its "specs" directory), converted to C structs without other changes,
 * from the commit
 * e8ec001db7f594521e773c34866aca2b5d6b0037.
 * The optional modules (lambdas, inheritance and dynamic names) are not
 * here: the library does not implement them.
 *
 * This file only needs the library and the C library. */

#include "libmustache/mustache.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The data of a test: a tree of values like the one of a JSON document. */

typedef enum {
    SPEC_VALUE_END = 0,   /* the mark of the end of a list */
    SPEC_VALUE_NULL,
    SPEC_VALUE_FALSE,
    SPEC_VALUE_TRUE,
    SPEC_VALUE_NUMBER,
    SPEC_VALUE_STRING,
    SPEC_VALUE_LIST,
    SPEC_VALUE_OBJECT,
} spec_value_type_t;

struct spec_member_s;

typedef struct spec_value_s {
    spec_value_type_t type;
    double number;
    const char *string;
    const struct spec_value_s *items;      /* list: ends in a SPEC_VALUE_END, or NULL */
    const struct spec_member_s *members;   /* object: ends in a NULL key, or NULL */
} spec_value_t;

typedef struct spec_member_s {
    const char *key;
    spec_value_t value;
} spec_member_t;

typedef struct {
    const char *name;
    const char *text;
} spec_partial_t;

typedef struct {
    const char *name;
    const char *desc;
    spec_value_t data;
    const char *text;                 /* the template */
    const char *expected;
    const spec_partial_t *partials;   /* ends in a NULL name, or NULL */
} spec_test_t;

/* The macros to write the data:
 *
 *   TV_OBJ({ "name", TV_STR("x") }, { "list", TV_LIST(TV_NUM(1), TV_TRUE) })
 */
#define TV_NULL       { .type = SPEC_VALUE_NULL }
#define TV_FALSE      { .type = SPEC_VALUE_FALSE }
#define TV_TRUE       { .type = SPEC_VALUE_TRUE }
#define TV_NUM(n)     { .type = SPEC_VALUE_NUMBER, .number = (n) }
#define TV_STR(s)     { .type = SPEC_VALUE_STRING, .string = (s) }
#define TV_LIST0      { .type = SPEC_VALUE_LIST }
#define TV_LIST(...)  { .type = SPEC_VALUE_LIST,                                         \
                        .items = (const spec_value_t[]){ __VA_ARGS__,                    \
                                                         { .type = SPEC_VALUE_END } } }
#define TV_OBJ0       { .type = SPEC_VALUE_OBJECT }
#define TV_OBJ(...)   { .type = SPEC_VALUE_OBJECT,                                       \
                        .members = (const spec_member_t[]){ __VA_ARGS__, { .key = NULL } } }

#define SPEC_PARTIALS(...)  (const spec_partial_t[]){ __VA_ARGS__, { .name = NULL } }

#define SPEC_SIZE(a)  (sizeof(a) / sizeof(*(a)))

/* The state of a test. */
typedef struct {
    const spec_value_t *data;
    const spec_partial_t *partials;
    mustache_template_t **cache;      /* the compiled partials, same order */
} spec_ctx_t;

/* The output of a template. */
typedef struct {
    char *ptr;
    size_t len;
    size_t alloc;
} spec_buf_t;

/* Parser. */

static void spec_parse_error(int err_code, const char *msg, unsigned line, unsigned column,
                             void *parser_data)
{
    (void)parser_data;
    printf("#   error %d at %u:%u: %s\n", err_code, line, column, msg);
}

static const mustache_parser_t spec_parser = {
    .parse_error = spec_parse_error,
};

/* Renderer: the renderer_data is a spec_buf_t. */

static int spec_out_verbatim(const char *output, size_t size, void *renderer_data)
{
    spec_buf_t *buf = renderer_data;

    if ((buf->len + size + 1) > buf->alloc) {
        size_t alloc = (buf->len + size + 1) * 2;
        char *tmp = realloc(buf->ptr, alloc);
        if (tmp == NULL)
            return -1;
        buf->ptr = tmp;
        buf->alloc = alloc;
    }

    if (size > 0)
        memcpy(buf->ptr + buf->len, output, size);
    buf->len += size;
    buf->ptr[buf->len] = '\0';

    return 0;
}

/* The escape of HTML that the specification expects. */
static int spec_out_escaped(const char *output, size_t size, void *renderer_data)
{
    for (size_t i = 0; i < size; i++) {
        int status = 0;

        switch (output[i]) {
        case '&':
            status = spec_out_verbatim("&amp;", strlen("&amp;"), renderer_data);
            break;
        case '"':
            status = spec_out_verbatim("&quot;", strlen("&quot;"), renderer_data);
            break;
        case '<':
            status = spec_out_verbatim("&lt;", strlen("&lt;"), renderer_data);
            break;
        case '>':
            status = spec_out_verbatim("&gt;", strlen("&gt;"), renderer_data);
            break;
        default:
            status = spec_out_verbatim(output + i, 1, renderer_data);
            break;
        }

        if (status != 0)
            return status;
    }

    return 0;
}

static const mustache_renderer_t spec_renderer = {
    .out_verbatim = spec_out_verbatim,
    .out_escaped = spec_out_escaped,
};

/* Data provider: the nodes are the values of the tree. The library only
 * keeps the pointers, it never writes in a node. */

static void *spec_node(const spec_value_t *val)
{
    union {
        const spec_value_t *cval;
        void *node;
    } ptr = { .cval = val };

    return ptr.node;
}

static int spec_dump(void *node, int (*out_fn)(const char *, size_t, void *),
                     void *renderer_data, void *provider_data)
{
    const spec_value_t *val = node;

    (void)provider_data;

    switch (val->type) {
    case SPEC_VALUE_STRING:
        return out_fn(val->string, strlen(val->string), renderer_data);
    case SPEC_VALUE_NUMBER: {
        char number[64];
        int len = snprintf(number, sizeof(number), "%.15g", val->number);
        return out_fn(number, (size_t)len, renderer_data);
    }
    case SPEC_VALUE_TRUE:
        return out_fn("true", strlen("true"), renderer_data);
    case SPEC_VALUE_FALSE:
        return out_fn("false", strlen("false"), renderer_data);
    default:
        break;
    }

    return 0;
}

static void *spec_get_root(void *provider_data)
{
    spec_ctx_t *ctx = provider_data;
    return spec_node(ctx->data);
}

static void *spec_get_child_by_name(void *node, const char *name, size_t size,
                                    void *provider_data)
{
    const spec_value_t *val = node;

    (void)provider_data;

    if ((val->type != SPEC_VALUE_OBJECT) || (val->members == NULL))
        return NULL;

    for (const spec_member_t *member = val->members; member->key != NULL; member++) {
        if ((strlen(member->key) == size) && (memcmp(member->key, name, size) == 0))
            return spec_node(&member->value);
    }

    return NULL;
}

/* A list has its items, null and false have nothing, and any other value
 * has itself: it is true in a section. */
static void *spec_get_child_by_index(void *node, unsigned index, void *provider_data)
{
    const spec_value_t *val = node;

    (void)provider_data;

    switch (val->type) {
    case SPEC_VALUE_LIST:
        if (val->items == NULL)
            return NULL;
        for (unsigned i = 0; val->items[i].type != SPEC_VALUE_END; i++) {
            if (i == index)
                return spec_node(&val->items[i]);
        }
        return NULL;
    case SPEC_VALUE_NULL:
    case SPEC_VALUE_FALSE:
        return NULL;
    default:
        break;
    }

    return index == 0 ? node : NULL;
}

static mustache_template_t *spec_get_partial(const char *name, size_t size, void *provider_data)
{
    spec_ctx_t *ctx = provider_data;

    if (ctx->partials == NULL)
        return NULL;

    for (size_t i = 0; ctx->partials[i].name != NULL; i++) {
        const spec_partial_t *partial = &ctx->partials[i];

        if ((strlen(partial->name) != size) || (memcmp(partial->name, name, size) != 0))
            continue;

        if (ctx->cache[i] == NULL)
            ctx->cache[i] = mustache_compile(partial->text, strlen(partial->text),
                                             &spec_parser, NULL, 0);
        return ctx->cache[i];
    }

    return NULL;
}

static const mustache_dataprovider_t spec_provider = {
    .dump = spec_dump,
    .get_root = spec_get_root,
    .get_child_by_name = spec_get_child_by_name,
    .get_child_by_index = spec_get_child_by_index,
    .get_partial = spec_get_partial,
};

/* Writes a string in a single line. */
static void spec_print_quoted(const char *label, const char *str)
{
    printf("#   %s \"", label);
    for (const char *c = str; *c != '\0'; c++) {
        switch (*c) {
        case '\n':
            fputs("\\n", stdout);
            break;
        case '\r':
            fputs("\\r", stdout);
            break;
        case '\t':
            fputs("\\t", stdout);
            break;
        case '"':
            fputs("\\\"", stdout);
            break;
        case '\\':
            fputs("\\\\", stdout);
            break;
        default:
            fputc(*c, stdout);
            break;
        }
    }
    fputs("\"\n", stdout);
}

/* Renders the template of a test.
 * Returns 0, -1 if the template does not compile, -2 if the rendering fails. */
static int spec_render(const spec_test_t *test, spec_buf_t *buf)
{
    spec_ctx_t ctx = {
        .data = &test->data,
        .partials = test->partials,
    };
    int ret = 0;

    size_t partials_num = 0;
    if (ctx.partials != NULL) {
        while (ctx.partials[partials_num].name != NULL)
            partials_num++;
    }

    ctx.cache = calloc(partials_num + 1, sizeof(*ctx.cache));
    if (ctx.cache == NULL)
        return -1;

    buf->len = 0;
    if (buf->ptr != NULL)
        buf->ptr[0] = '\0';

    mustache_template_t *tmpl = mustache_compile(test->text, strlen(test->text),
                                                 &spec_parser, NULL, 0);
    if (tmpl == NULL) {
        ret = -1;
    } else {
        if (mustache_process(tmpl, &spec_renderer, buf, &spec_provider, &ctx) != 0)
            ret = -2;
        mustache_release(tmpl);
    }

    for (size_t i = 0; i < partials_num; i++)
        mustache_release(ctx.cache[i]);
    free(ctx.cache);

    return ret;
}

static int spec_checks;

/* Runs the tests of a module, it does not stop in the first failure.
 * Returns the number of tests that failed. */
static int spec_run(const char *module, const spec_test_t *tests, size_t tests_num)
{
    int failed = 0;
    spec_buf_t buf = { 0 };

    for (size_t i = 0; i < tests_num; i++) {
        const spec_test_t *test = &tests[i];

        int status = spec_render(test, &buf);
        const char *got = buf.ptr != NULL ? buf.ptr : "";

        if ((status == 0) && (strcmp(got, test->expected) == 0)) {
            printf("ok %d - %s: %s\n", ++spec_checks, module, test->name);
            continue;
        }

        failed++;
        printf("not ok %d - %s: %s\n", ++spec_checks, module, test->name);
        printf("#   %s\n", test->desc);
        spec_print_quoted("template:", test->text);
        spec_print_quoted("expected:", test->expected);
        if (status == 0)
            spec_print_quoted("got:     ", got);
        else
            printf("#   %s\n", status == -1 ? "compile failed" : "render failed");
    }

    free(buf.ptr);

    return failed;
}

static const spec_test_t spec_comments[] = {
    {
        .name = "Inline",
        .desc = "Comment blocks should be removed from the template.",
        .data = TV_OBJ0,
        .text = "12345{{! Comment Block! }}67890",
        .expected = "1234567890",
    },
    {
        .name = "Multiline",
        .desc = "Multiline comments should be permitted.",
        .data = TV_OBJ0,
        .text = "12345{{!\n  This is a\n  multi-line comment...\n}}67890\n",
        .expected = "1234567890\n",
    },
    {
        .name = "Standalone",
        .desc = "All standalone comment lines should be removed.",
        .data = TV_OBJ0,
        .text = "Begin.\n{{! Comment Block! }}\nEnd.\n",
        .expected = "Begin.\nEnd.\n",
    },
    {
        .name = "Indented Standalone",
        .desc = "All standalone comment lines should be removed.",
        .data = TV_OBJ0,
        .text = "Begin.\n  {{! Indented Comment Block! }}\nEnd.\n",
        .expected = "Begin.\nEnd.\n",
    },
    {
        .name = "Standalone Line Endings",
        .desc = "\"\\r\\n\" should be considered a newline for standalone tags.",
        .data = TV_OBJ0,
        .text = "|\r\n{{! Standalone Comment }}\r\n|",
        .expected = "|\r\n|",
    },
    {
        .name = "Standalone Without Previous Line",
        .desc = "Standalone tags should not require a newline to precede them.",
        .data = TV_OBJ0,
        .text = "  {{! I'm Still Standalone }}\n!",
        .expected = "!",
    },
    {
        .name = "Standalone Without Newline",
        .desc = "Standalone tags should not require a newline to follow them.",
        .data = TV_OBJ0,
        .text = "!\n  {{! I'm Still Standalone }}",
        .expected = "!\n",
    },
    {
        .name = "Multiline Standalone",
        .desc = "All standalone comment lines should be removed.",
        .data = TV_OBJ0,
        .text = "Begin.\n{{!\nSomething's going on here...\n}}\nEnd.\n",
        .expected = "Begin.\nEnd.\n",
    },
    {
        .name = "Indented Multiline Standalone",
        .desc = "All standalone comment lines should be removed.",
        .data = TV_OBJ0,
        .text = "Begin.\n  {{!\n    Something's going on here...\n  }}\nEnd.\n",
        .expected = "Begin.\nEnd.\n",
    },
    {
        .name = "Indented Inline",
        .desc = "Inline comments should not strip whitespace",
        .data = TV_OBJ0,
        .text = "  12 {{! 34 }}\n",
        .expected = "  12 \n",
    },
    {
        .name = "Surrounding Whitespace",
        .desc = "Comment removal should preserve surrounding whitespace.",
        .data = TV_OBJ0,
        .text = "12345 {{! Comment Block! }} 67890",
        .expected = "12345  67890",
    },
    {
        .name = "Variable Name Collision",
        .desc = "Comments must never render, even if variable with same name exists.",
        .data = TV_OBJ(
            { "! comment", TV_NUM(1) },
            { "! comment ", TV_NUM(2) },
            { "!comment", TV_NUM(3) },
            { "comment", TV_NUM(4) }),
        .text = "comments never show: >{{! comment }}<",
        .expected = "comments never show: ><",
    },
};

static const spec_test_t spec_delimiters[] = {
    {
        .name = "Pair Behavior",
        .desc = "The equals sign (used on both sides) should permit delimiter changes.",
        .data = TV_OBJ({ "text", TV_STR("Hey!") }),
        .text = "{{=<% %>=}}(<%text%>)",
        .expected = "(Hey!)",
    },
    {
        .name = "Special Characters",
        .desc = "Characters with special meaning regexen should be valid delimiters.",
        .data = TV_OBJ({ "text", TV_STR("It worked!") }),
        .text = "({{=[ ]=}}[text])",
        .expected = "(It worked!)",
    },
    {
        .name = "Sections",
        .desc = "Delimiters set outside sections should persist.",
        .data = TV_OBJ({ "section", TV_TRUE }, { "data", TV_STR("I got interpolated.") }),
        .text = "[\n"
                "{{#section}}\n"
                "  {{data}}\n"
                "  |data|\n"
                "{{/section}}\n"
                "\n"
                "{{= | | =}}\n"
                "|#section|\n"
                "  {{data}}\n"
                "  |data|\n"
                "|/section|\n"
                "]\n",
        .expected = "[\n  I got interpolated.\n  |data|\n\n  {{data}}\n  I got interpolated.\n]\n",
    },
    {
        .name = "Inverted Sections",
        .desc = "Delimiters set outside inverted sections should persist.",
        .data = TV_OBJ({ "section", TV_FALSE }, { "data", TV_STR("I got interpolated.") }),
        .text = "[\n"
                "{{^section}}\n"
                "  {{data}}\n"
                "  |data|\n"
                "{{/section}}\n"
                "\n"
                "{{= | | =}}\n"
                "|^section|\n"
                "  {{data}}\n"
                "  |data|\n"
                "|/section|\n"
                "]\n",
        .expected = "[\n  I got interpolated.\n  |data|\n\n  {{data}}\n  I got interpolated.\n]\n",
    },
    {
        .name = "Partial Inheritence",
        .desc = "Delimiters set in a parent template should not affect a partial.",
        .data = TV_OBJ({ "value", TV_STR("yes") }),
        .text = "[ {{>include}} ]\n{{= | | =}}\n[ |>include| ]\n",
        .expected = "[ .yes. ]\n[ .yes. ]\n",
        .partials = SPEC_PARTIALS(
            { "include", ".{{value}}." }),
    },
    {
        .name = "Post-Partial Behavior",
        .desc = "Delimiters set in a partial should not affect the parent template.",
        .data = TV_OBJ({ "value", TV_STR("yes") }),
        .text = "[ {{>include}} ]\n[ .{{value}}.  .|value|. ]\n",
        .expected = "[ .yes.  .yes. ]\n[ .yes.  .|value|. ]\n",
        .partials = SPEC_PARTIALS(
            { "include", ".{{value}}. {{= | | =}} .|value|." }),
    },
    {
        .name = "Surrounding Whitespace",
        .desc = "Surrounding whitespace should be left untouched.",
        .data = TV_OBJ0,
        .text = "| {{=@ @=}} |",
        .expected = "|  |",
    },
    {
        .name = "Outlying Whitespace (Inline)",
        .desc = "Whitespace should be left untouched.",
        .data = TV_OBJ0,
        .text = " | {{=@ @=}}\n",
        .expected = " | \n",
    },
    {
        .name = "Standalone Tag",
        .desc = "Standalone lines should be removed from the template.",
        .data = TV_OBJ0,
        .text = "Begin.\n{{=@ @=}}\nEnd.\n",
        .expected = "Begin.\nEnd.\n",
    },
    {
        .name = "Indented Standalone Tag",
        .desc = "Indented standalone lines should be removed from the template.",
        .data = TV_OBJ0,
        .text = "Begin.\n  {{=@ @=}}\nEnd.\n",
        .expected = "Begin.\nEnd.\n",
    },
    {
        .name = "Standalone Line Endings",
        .desc = "\"\\r\\n\" should be considered a newline for standalone tags.",
        .data = TV_OBJ0,
        .text = "|\r\n{{= @ @ =}}\r\n|",
        .expected = "|\r\n|",
    },
    {
        .name = "Standalone Without Previous Line",
        .desc = "Standalone tags should not require a newline to precede them.",
        .data = TV_OBJ0,
        .text = "  {{=@ @=}}\n=",
        .expected = "=",
    },
    {
        .name = "Standalone Without Newline",
        .desc = "Standalone tags should not require a newline to follow them.",
        .data = TV_OBJ0,
        .text = "=\n  {{=@ @=}}",
        .expected = "=\n",
    },
    {
        .name = "Pair with Padding",
        .desc = "Superfluous in-tag whitespace should be ignored.",
        .data = TV_OBJ0,
        .text = "|{{= @   @ =}}|",
        .expected = "||",
    },
};

static const spec_test_t spec_interpolation[] = {
    {
        .name = "No Interpolation",
        .desc = "Mustache-free templates should render as-is.",
        .data = TV_OBJ0,
        .text = "Hello from {Mustache}!\n",
        .expected = "Hello from {Mustache}!\n",
    },
    {
        .name = "Basic Interpolation",
        .desc = "Unadorned tags should interpolate content into the template.",
        .data = TV_OBJ({ "subject", TV_STR("world") }),
        .text = "Hello, {{subject}}!\n",
        .expected = "Hello, world!\n",
    },
    {
        .name = "No Re-interpolation",
        .desc = "Interpolated tag output should not be re-interpolated.",
        .data = TV_OBJ({ "template", TV_STR("{{planet}}") }, { "planet", TV_STR("Earth") }),
        .text = "{{template}}: {{planet}}",
        .expected = "{{planet}}: Earth",
    },
    {
        .name = "HTML Escaping",
        .desc = "Basic interpolation should be HTML escaped.",
        .data = TV_OBJ({ "forbidden", TV_STR("& \" < >") }),
        .text = "These characters should be HTML escaped: {{forbidden}}\n",
        .expected = "These characters should be HTML escaped: &amp; &quot; &lt; &gt;\n",
    },
    {
        .name = "Triple Mustache",
        .desc = "Triple mustaches should interpolate without HTML escaping.",
        .data = TV_OBJ({ "forbidden", TV_STR("& \" < >") }),
        .text = "These characters should not be HTML escaped: {{{forbidden}}}\n",
        .expected = "These characters should not be HTML escaped: & \" < >\n",
    },
    {
        .name = "Ampersand",
        .desc = "Ampersand should interpolate without HTML escaping.",
        .data = TV_OBJ({ "forbidden", TV_STR("& \" < >") }),
        .text = "These characters should not be HTML escaped: {{&forbidden}}\n",
        .expected = "These characters should not be HTML escaped: & \" < >\n",
    },
    {
        .name = "Basic Integer Interpolation",
        .desc = "Integers should interpolate seamlessly.",
        .data = TV_OBJ({ "mph", TV_NUM(85) }),
        .text = "\"{{mph}} miles an hour!\"",
        .expected = "\"85 miles an hour!\"",
    },
    {
        .name = "Triple Mustache Integer Interpolation",
        .desc = "Integers should interpolate seamlessly.",
        .data = TV_OBJ({ "mph", TV_NUM(85) }),
        .text = "\"{{{mph}}} miles an hour!\"",
        .expected = "\"85 miles an hour!\"",
    },
    {
        .name = "Ampersand Integer Interpolation",
        .desc = "Integers should interpolate seamlessly.",
        .data = TV_OBJ({ "mph", TV_NUM(85) }),
        .text = "\"{{&mph}} miles an hour!\"",
        .expected = "\"85 miles an hour!\"",
    },
    {
        .name = "Basic Decimal Interpolation",
        .desc = "Decimals should interpolate seamlessly with proper significance.",
        .data = TV_OBJ({ "power", TV_NUM(1.21) }),
        .text = "\"{{power}} jiggawatts!\"",
        .expected = "\"1.21 jiggawatts!\"",
    },
    {
        .name = "Triple Mustache Decimal Interpolation",
        .desc = "Decimals should interpolate seamlessly with proper significance.",
        .data = TV_OBJ({ "power", TV_NUM(1.21) }),
        .text = "\"{{{power}}} jiggawatts!\"",
        .expected = "\"1.21 jiggawatts!\"",
    },
    {
        .name = "Ampersand Decimal Interpolation",
        .desc = "Decimals should interpolate seamlessly with proper significance.",
        .data = TV_OBJ({ "power", TV_NUM(1.21) }),
        .text = "\"{{&power}} jiggawatts!\"",
        .expected = "\"1.21 jiggawatts!\"",
    },
    {
        .name = "Basic Null Interpolation",
        .desc = "Nulls should interpolate as the empty string.",
        .data = TV_OBJ({ "cannot", TV_NULL }),
        .text = "I ({{cannot}}) be seen!",
        .expected = "I () be seen!",
    },
    {
        .name = "Triple Mustache Null Interpolation",
        .desc = "Nulls should interpolate as the empty string.",
        .data = TV_OBJ({ "cannot", TV_NULL }),
        .text = "I ({{{cannot}}}) be seen!",
        .expected = "I () be seen!",
    },
    {
        .name = "Ampersand Null Interpolation",
        .desc = "Nulls should interpolate as the empty string.",
        .data = TV_OBJ({ "cannot", TV_NULL }),
        .text = "I ({{&cannot}}) be seen!",
        .expected = "I () be seen!",
    },
    {
        .name = "Basic Context Miss Interpolation",
        .desc = "Failed context lookups should default to empty strings.",
        .data = TV_OBJ0,
        .text = "I ({{cannot}}) be seen!",
        .expected = "I () be seen!",
    },
    {
        .name = "Triple Mustache Context Miss Interpolation",
        .desc = "Failed context lookups should default to empty strings.",
        .data = TV_OBJ0,
        .text = "I ({{{cannot}}}) be seen!",
        .expected = "I () be seen!",
    },
    {
        .name = "Ampersand Context Miss Interpolation",
        .desc = "Failed context lookups should default to empty strings.",
        .data = TV_OBJ0,
        .text = "I ({{&cannot}}) be seen!",
        .expected = "I () be seen!",
    },
    {
        .name = "Dotted Names - Basic Interpolation",
        .desc = "Dotted names should be considered a form of shorthand for sections.",
        .data = TV_OBJ({ "person", TV_OBJ({ "name", TV_STR("Joe") }) }),
        .text = "\"{{person.name}}\" == \"{{#person}}{{name}}{{/person}}\"",
        .expected = "\"Joe\" == \"Joe\"",
    },
    {
        .name = "Dotted Names - Triple Mustache Interpolation",
        .desc = "Dotted names should be considered a form of shorthand for sections.",
        .data = TV_OBJ({ "person", TV_OBJ({ "name", TV_STR("Joe") }) }),
        .text = "\"{{{person.name}}}\" == \"{{#person}}{{{name}}}{{/person}}\"",
        .expected = "\"Joe\" == \"Joe\"",
    },
    {
        .name = "Dotted Names - Ampersand Interpolation",
        .desc = "Dotted names should be considered a form of shorthand for sections.",
        .data = TV_OBJ({ "person", TV_OBJ({ "name", TV_STR("Joe") }) }),
        .text = "\"{{&person.name}}\" == \"{{#person}}{{&name}}{{/person}}\"",
        .expected = "\"Joe\" == \"Joe\"",
    },
    {
        .name = "Dotted Names - Arbitrary Depth",
        .desc = "Dotted names should be functional to any level of nesting.",
        .data = TV_OBJ(
            { "a", TV_OBJ(
                { "b", TV_OBJ(
                    { "c", TV_OBJ(
                        { "d", TV_OBJ({ "e", TV_OBJ({ "name", TV_STR("Phil") }) }) }) }) }) }),
        .text = "\"{{a.b.c.d.e.name}}\" == \"Phil\"",
        .expected = "\"Phil\" == \"Phil\"",
    },
    {
        .name = "Dotted Names - Broken Chains",
        .desc = "Any falsey value prior to the last part of the name should yield ''.",
        .data = TV_OBJ({ "a", TV_OBJ0 }),
        .text = "\"{{a.b.c}}\" == \"\"",
        .expected = "\"\" == \"\"",
    },
    {
        .name = "Dotted Names - Broken Chain Resolution",
        .desc = "Each part of a dotted name should resolve only against its parent.",
        .data = TV_OBJ(
            { "a", TV_OBJ({ "b", TV_OBJ0 }) },
            { "c", TV_OBJ({ "name", TV_STR("Jim") }) }),
        .text = "\"{{a.b.c.name}}\" == \"\"",
        .expected = "\"\" == \"\"",
    },
    {
        .name = "Dotted Names - Initial Resolution",
        .desc = "The first part of a dotted name should resolve as any other name.",
        .data = TV_OBJ(
            { "a", TV_OBJ(
                { "b", TV_OBJ(
                    { "c", TV_OBJ(
                        { "d", TV_OBJ({ "e", TV_OBJ({ "name", TV_STR("Phil") }) }) }) }) }) },
            { "b", TV_OBJ(
                { "c", TV_OBJ({ "d", TV_OBJ({ "e", TV_OBJ({ "name", TV_STR("Wrong") }) }) }) }) }),
        .text = "\"{{#a}}{{b.c.d.e.name}}{{/a}}\" == \"Phil\"",
        .expected = "\"Phil\" == \"Phil\"",
    },
    {
        .name = "Dotted Names - Context Precedence",
        .desc = "Dotted names should be resolved against former resolutions.",
        .data = TV_OBJ(
            { "a", TV_OBJ({ "b", TV_OBJ0 }) },
            { "b", TV_OBJ({ "c", TV_STR("ERROR") }) }),
        .text = "{{#a}}{{b.c}}{{/a}}",
        .expected = "",
    },
    {
        .name = "Dotted Names are never single keys",
        .desc = "Dotted names shall not be parsed as single, atomic keys",
        .data = TV_OBJ({ "a.b", TV_STR("c") }),
        .text = "{{a.b}}",
        .expected = "",
    },
    {
        .name = "Dotted Names - No Masking",
        .desc = "Dotted Names in a given context are unvavailable due to dot splitting",
        .data = TV_OBJ({ "a.b", TV_STR("c") }, { "a", TV_OBJ({ "b", TV_STR("d") }) }),
        .text = "{{a.b}}",
        .expected = "d",
    },
    {
        .name = "Implicit Iterators - Basic Interpolation",
        .desc = "Unadorned tags should interpolate content into the template.",
        .data = TV_STR("world"),
        .text = "Hello, {{.}}!\n",
        .expected = "Hello, world!\n",
    },
    {
        .name = "Implicit Iterators - HTML Escaping",
        .desc = "Basic interpolation should be HTML escaped.",
        .data = TV_STR("& \" < >"),
        .text = "These characters should be HTML escaped: {{.}}\n",
        .expected = "These characters should be HTML escaped: &amp; &quot; &lt; &gt;\n",
    },
    {
        .name = "Implicit Iterators - Triple Mustache",
        .desc = "Triple mustaches should interpolate without HTML escaping.",
        .data = TV_STR("& \" < >"),
        .text = "These characters should not be HTML escaped: {{{.}}}\n",
        .expected = "These characters should not be HTML escaped: & \" < >\n",
    },
    {
        .name = "Implicit Iterators - Ampersand",
        .desc = "Ampersand should interpolate without HTML escaping.",
        .data = TV_STR("& \" < >"),
        .text = "These characters should not be HTML escaped: {{&.}}\n",
        .expected = "These characters should not be HTML escaped: & \" < >\n",
    },
    {
        .name = "Implicit Iterators - Basic Integer Interpolation",
        .desc = "Integers should interpolate seamlessly.",
        .data = TV_NUM(85),
        .text = "\"{{.}} miles an hour!\"",
        .expected = "\"85 miles an hour!\"",
    },
    {
        .name = "Interpolation - Surrounding Whitespace",
        .desc = "Interpolation should not alter surrounding whitespace.",
        .data = TV_OBJ({ "string", TV_STR("---") }),
        .text = "| {{string}} |",
        .expected = "| --- |",
    },
    {
        .name = "Triple Mustache - Surrounding Whitespace",
        .desc = "Interpolation should not alter surrounding whitespace.",
        .data = TV_OBJ({ "string", TV_STR("---") }),
        .text = "| {{{string}}} |",
        .expected = "| --- |",
    },
    {
        .name = "Ampersand - Surrounding Whitespace",
        .desc = "Interpolation should not alter surrounding whitespace.",
        .data = TV_OBJ({ "string", TV_STR("---") }),
        .text = "| {{&string}} |",
        .expected = "| --- |",
    },
    {
        .name = "Interpolation - Standalone",
        .desc = "Standalone interpolation should not alter surrounding whitespace.",
        .data = TV_OBJ({ "string", TV_STR("---") }),
        .text = "  {{string}}\n",
        .expected = "  ---\n",
    },
    {
        .name = "Triple Mustache - Standalone",
        .desc = "Standalone interpolation should not alter surrounding whitespace.",
        .data = TV_OBJ({ "string", TV_STR("---") }),
        .text = "  {{{string}}}\n",
        .expected = "  ---\n",
    },
    {
        .name = "Ampersand - Standalone",
        .desc = "Standalone interpolation should not alter surrounding whitespace.",
        .data = TV_OBJ({ "string", TV_STR("---") }),
        .text = "  {{&string}}\n",
        .expected = "  ---\n",
    },
    {
        .name = "Interpolation With Padding",
        .desc = "Superfluous in-tag whitespace should be ignored.",
        .data = TV_OBJ({ "string", TV_STR("---") }),
        .text = "|{{ string }}|",
        .expected = "|---|",
    },
    {
        .name = "Triple Mustache With Padding",
        .desc = "Superfluous in-tag whitespace should be ignored.",
        .data = TV_OBJ({ "string", TV_STR("---") }),
        .text = "|{{{ string }}}|",
        .expected = "|---|",
    },
    {
        .name = "Ampersand With Padding",
        .desc = "Superfluous in-tag whitespace should be ignored.",
        .data = TV_OBJ({ "string", TV_STR("---") }),
        .text = "|{{& string }}|",
        .expected = "|---|",
    },
};

static const spec_test_t spec_inverted[] = {
    {
        .name = "Falsey",
        .desc = "Falsey sections should have their contents rendered.",
        .data = TV_OBJ({ "boolean", TV_FALSE }),
        .text = "\"{{^boolean}}This should be rendered.{{/boolean}}\"",
        .expected = "\"This should be rendered.\"",
    },
    {
        .name = "Truthy",
        .desc = "Truthy sections should have their contents omitted.",
        .data = TV_OBJ({ "boolean", TV_TRUE }),
        .text = "\"{{^boolean}}This should not be rendered.{{/boolean}}\"",
        .expected = "\"\"",
    },
    {
        .name = "Null is falsey",
        .desc = "Null is falsey.",
        .data = TV_OBJ({ "null", TV_NULL }),
        .text = "\"{{^null}}This should be rendered.{{/null}}\"",
        .expected = "\"This should be rendered.\"",
    },
    {
        .name = "Context",
        .desc = "Objects and hashes should behave like truthy values.",
        .data = TV_OBJ({ "context", TV_OBJ({ "name", TV_STR("Joe") }) }),
        .text = "\"{{^context}}Hi {{name}}.{{/context}}\"",
        .expected = "\"\"",
    },
    {
        .name = "List",
        .desc = "Lists should behave like truthy values.",
        .data = TV_OBJ(
            { "list", TV_LIST(
                TV_OBJ({ "n", TV_NUM(1) }),
                TV_OBJ({ "n", TV_NUM(2) }),
                TV_OBJ({ "n", TV_NUM(3) })) }),
        .text = "\"{{^list}}{{n}}{{/list}}\"",
        .expected = "\"\"",
    },
    {
        .name = "Empty List",
        .desc = "Empty lists should behave like falsey values.",
        .data = TV_OBJ({ "list", TV_LIST0 }),
        .text = "\"{{^list}}Yay lists!{{/list}}\"",
        .expected = "\"Yay lists!\"",
    },
    {
        .name = "Doubled",
        .desc = "Multiple inverted sections per template should be permitted.",
        .data = TV_OBJ({ "bool", TV_FALSE }, { "two", TV_STR("second") }),
        .text = "{{^bool}}\n* first\n{{/bool}}\n* {{two}}\n{{^bool}}\n* third\n{{/bool}}\n",
        .expected = "* first\n* second\n* third\n",
    },
    {
        .name = "Nested (Falsey)",
        .desc = "Nested falsey sections should have their contents rendered.",
        .data = TV_OBJ({ "bool", TV_FALSE }),
        .text = "| A {{^bool}}B {{^bool}}C{{/bool}} D{{/bool}} E |",
        .expected = "| A B C D E |",
    },
    {
        .name = "Nested (Truthy)",
        .desc = "Nested truthy sections should be omitted.",
        .data = TV_OBJ({ "bool", TV_TRUE }),
        .text = "| A {{^bool}}B {{^bool}}C{{/bool}} D{{/bool}} E |",
        .expected = "| A  E |",
    },
    {
        .name = "Context Misses",
        .desc = "Failed context lookups should be considered falsey.",
        .data = TV_OBJ0,
        .text = "[{{^missing}}Cannot find key 'missing'!{{/missing}}]",
        .expected = "[Cannot find key 'missing'!]",
    },
    {
        .name = "Dotted Names - Truthy",
        .desc = "Dotted names should be valid for Inverted Section tags.",
        .data = TV_OBJ({ "a", TV_OBJ({ "b", TV_OBJ({ "c", TV_TRUE }) }) }),
        .text = "\"{{^a.b.c}}Not Here{{/a.b.c}}\" == \"\"",
        .expected = "\"\" == \"\"",
    },
    {
        .name = "Dotted Names - Falsey",
        .desc = "Dotted names should be valid for Inverted Section tags.",
        .data = TV_OBJ({ "a", TV_OBJ({ "b", TV_OBJ({ "c", TV_FALSE }) }) }),
        .text = "\"{{^a.b.c}}Not Here{{/a.b.c}}\" == \"Not Here\"",
        .expected = "\"Not Here\" == \"Not Here\"",
    },
    {
        .name = "Dotted Names - Broken Chains",
        .desc = "Dotted names that cannot be resolved should be considered falsey.",
        .data = TV_OBJ({ "a", TV_OBJ0 }),
        .text = "\"{{^a.b.c}}Not Here{{/a.b.c}}\" == \"Not Here\"",
        .expected = "\"Not Here\" == \"Not Here\"",
    },
    {
        .name = "Surrounding Whitespace",
        .desc = "Inverted sections should not alter surrounding whitespace.",
        .data = TV_OBJ({ "boolean", TV_FALSE }),
        .text = " | {{^boolean}}\t|\t{{/boolean}} | \n",
        .expected = " | \t|\t | \n",
    },
    {
        .name = "Internal Whitespace",
        .desc = "Inverted should not alter internal whitespace.",
        .data = TV_OBJ({ "boolean", TV_FALSE }),
        .text = " | {{^boolean}} {{! Important Whitespace }}\n {{/boolean}} | \n",
        .expected = " |  \n  | \n",
    },
    {
        .name = "Indented Inline Sections",
        .desc = "Single-line sections should not alter surrounding whitespace.",
        .data = TV_OBJ({ "boolean", TV_FALSE }),
        .text = " {{^boolean}}NO{{/boolean}}\n {{^boolean}}WAY{{/boolean}}\n",
        .expected = " NO\n WAY\n",
    },
    {
        .name = "Standalone Lines",
        .desc = "Standalone lines should be removed from the template.",
        .data = TV_OBJ({ "boolean", TV_FALSE }),
        .text = "| This Is\n{{^boolean}}\n|\n{{/boolean}}\n| A Line\n",
        .expected = "| This Is\n|\n| A Line\n",
    },
    {
        .name = "Standalone Indented Lines",
        .desc = "Standalone indented lines should be removed from the template.",
        .data = TV_OBJ({ "boolean", TV_FALSE }),
        .text = "| This Is\n  {{^boolean}}\n|\n  {{/boolean}}\n| A Line\n",
        .expected = "| This Is\n|\n| A Line\n",
    },
    {
        .name = "Standalone Line Endings",
        .desc = "\"\\r\\n\" should be considered a newline for standalone tags.",
        .data = TV_OBJ({ "boolean", TV_FALSE }),
        .text = "|\r\n{{^boolean}}\r\n{{/boolean}}\r\n|",
        .expected = "|\r\n|",
    },
    {
        .name = "Standalone Without Previous Line",
        .desc = "Standalone tags should not require a newline to precede them.",
        .data = TV_OBJ({ "boolean", TV_FALSE }),
        .text = "  {{^boolean}}\n^{{/boolean}}\n/",
        .expected = "^\n/",
    },
    {
        .name = "Standalone Without Newline",
        .desc = "Standalone tags should not require a newline to follow them.",
        .data = TV_OBJ({ "boolean", TV_FALSE }),
        .text = "^{{^boolean}}\n/\n  {{/boolean}}",
        .expected = "^\n/\n",
    },
    {
        .name = "Padding",
        .desc = "Superfluous in-tag whitespace should be ignored.",
        .data = TV_OBJ({ "boolean", TV_FALSE }),
        .text = "|{{^ boolean }}={{/ boolean }}|",
        .expected = "|=|",
    },
};

static const spec_test_t spec_partials[] = {
    {
        .name = "Basic Behavior",
        .desc = "The greater-than operator should expand to the named partial.",
        .data = TV_OBJ0,
        .text = "\"{{>text}}\"",
        .expected = "\"from partial\"",
        .partials = SPEC_PARTIALS(
            { "text", "from partial" }),
    },
    {
        .name = "Failed Lookup",
        .desc = "The empty string should be used when the named partial is not found.",
        .data = TV_OBJ0,
        .text = "\"{{>text}}\"",
        .expected = "\"\"",
    },
    {
        .name = "Context",
        .desc = "The greater-than operator should operate within the current context.",
        .data = TV_OBJ({ "text", TV_STR("content") }),
        .text = "\"{{>partial}}\"",
        .expected = "\"*content*\"",
        .partials = SPEC_PARTIALS(
            { "partial", "*{{text}}*" }),
    },
    {
        .name = "Recursion",
        .desc = "The greater-than operator should properly recurse.",
        .data = TV_OBJ(
            { "content", TV_STR("X") },
            { "nodes", TV_LIST(TV_OBJ({ "content", TV_STR("Y") }, { "nodes", TV_LIST0 })) }),
        .text = "{{>node}}",
        .expected = "X<Y<>>",
        .partials = SPEC_PARTIALS(
            { "node", "{{content}}<{{#nodes}}{{>node}}{{/nodes}}>" }),
    },
    {
        .name = "Nested",
        .desc = "The greater-than operator should work from within partials.",
        .data = TV_OBJ({ "a", TV_STR("hello") }, { "b", TV_STR("world") }),
        .text = "{{>outer}}",
        .expected = "*hello world!*",
        .partials = SPEC_PARTIALS(
            { "outer", "*{{a}} {{>inner}}*" },
            { "inner", "{{b}}!" }),
    },
    {
        .name = "Surrounding Whitespace",
        .desc = "The greater-than operator should not alter surrounding whitespace.",
        .data = TV_OBJ0,
        .text = "| {{>partial}} |",
        .expected = "| \t|\t |",
        .partials = SPEC_PARTIALS(
            { "partial", "\t|\t" }),
    },
    {
        .name = "Inline Indentation",
        .desc = "Whitespace should be left untouched.",
        .data = TV_OBJ({ "data", TV_STR("|") }),
        .text = "  {{data}}  {{> partial}}\n",
        .expected = "  |  >\n>\n",
        .partials = SPEC_PARTIALS(
            { "partial", ">\n>" }),
    },
    {
        .name = "Standalone Line Endings",
        .desc = "\"\\r\\n\" should be considered a newline for standalone tags.",
        .data = TV_OBJ0,
        .text = "|\r\n{{>partial}}\r\n|",
        .expected = "|\r\n>|",
        .partials = SPEC_PARTIALS(
            { "partial", ">" }),
    },
    {
        .name = "Standalone Without Previous Line",
        .desc = "Standalone tags should not require a newline to precede them.",
        .data = TV_OBJ0,
        .text = "  {{>partial}}\n>",
        .expected = "  >\n  >>",
        .partials = SPEC_PARTIALS(
            { "partial", ">\n>" }),
    },
    {
        .name = "Standalone Without Newline",
        .desc = "Standalone tags should not require a newline to follow them.",
        .data = TV_OBJ0,
        .text = ">\n  {{>partial}}",
        .expected = ">\n  >\n  >",
        .partials = SPEC_PARTIALS(
            { "partial", ">\n>" }),
    },
    {
        .name = "Standalone Indentation",
        .desc = "Each line of the partial should be indented before rendering.",
        .data = TV_OBJ({ "content", TV_STR("<\n->") }),
        .text = "\\\n {{>partial}}\n/\n",
        .expected = "\\\n |\n <\n->\n |\n/\n",
        .partials = SPEC_PARTIALS(
            { "partial", "|\n{{{content}}}\n|\n" }),
    },
    {
        .name = "Padding Whitespace",
        .desc = "Superfluous in-tag whitespace should be ignored.",
        .data = TV_OBJ({ "boolean", TV_TRUE }),
        .text = "|{{> partial }}|",
        .expected = "|[]|",
        .partials = SPEC_PARTIALS(
            { "partial", "[]" }),
    },
};

static const spec_test_t spec_sections[] = {
    {
        .name = "Truthy",
        .desc = "Truthy sections should have their contents rendered.",
        .data = TV_OBJ({ "boolean", TV_TRUE }),
        .text = "\"{{#boolean}}This should be rendered.{{/boolean}}\"",
        .expected = "\"This should be rendered.\"",
    },
    {
        .name = "Falsey",
        .desc = "Falsey sections should have their contents omitted.",
        .data = TV_OBJ({ "boolean", TV_FALSE }),
        .text = "\"{{#boolean}}This should not be rendered.{{/boolean}}\"",
        .expected = "\"\"",
    },
    {
        .name = "Null is falsey",
        .desc = "Null is falsey.",
        .data = TV_OBJ({ "null", TV_NULL }),
        .text = "\"{{#null}}This should not be rendered.{{/null}}\"",
        .expected = "\"\"",
    },
    {
        .name = "Context",
        .desc = "Objects and hashes should be pushed onto the context stack.",
        .data = TV_OBJ({ "context", TV_OBJ({ "name", TV_STR("Joe") }) }),
        .text = "\"{{#context}}Hi {{name}}.{{/context}}\"",
        .expected = "\"Hi Joe.\"",
    },
    {
        .name = "Parent contexts",
        .desc = "Names missing in the current context are looked up in the stack.",
        .data = TV_OBJ(
            { "a", TV_STR("foo") },
            { "b", TV_STR("wrong") },
            { "sec", TV_OBJ({ "b", TV_STR("bar") }) },
            { "c", TV_OBJ({ "d", TV_STR("baz") }) }),
        .text = "\"{{#sec}}{{a}}, {{b}}, {{c.d}}{{/sec}}\"",
        .expected = "\"foo, bar, baz\"",
    },
    {
        .name = "Variable test",
        .desc = "Non-false sections have their value at the top of context,\n"
                "accessible as {{.}} or through the parent context. This gives\n"
                "a simple way to display content conditionally if a variable exists.\n",
        .data = TV_OBJ({ "foo", TV_STR("bar") }),
        .text = "\"{{#foo}}{{.}} is {{foo}}{{/foo}}\"",
        .expected = "\"bar is bar\"",
    },
    {
        .name = "List Contexts",
        .desc = "All elements on the context stack should be accessible within lists.",
        .data = TV_OBJ(
            { "tops", TV_LIST(
                TV_OBJ(
                    { "tname", TV_OBJ({ "upper", TV_STR("A") }, { "lower", TV_STR("a") }) },
                    { "middles", TV_LIST(
                        TV_OBJ(
                            { "mname", TV_STR("1") },
                            { "bottoms", TV_LIST(
                                TV_OBJ({ "bname", TV_STR("x") }),
                                TV_OBJ({ "bname", TV_STR("y") })) })) })) }),
        .text = "{{#tops}}{{#middles}}{{tname.lower}}{{mname}}.{{#bottoms}}{{tname.upper}}{{mname}"
                "}{{bname}}.{{/bottoms}}{{/middles}}{{/tops}}",
        .expected = "a1.A1x.A1y.",
    },
    {
        .name = "Deeply Nested Contexts",
        .desc = "All elements on the context stack should be accessible.",
        .data = TV_OBJ(
            { "a", TV_OBJ({ "one", TV_NUM(1) }) },
            { "b", TV_OBJ({ "two", TV_NUM(2) }) },
            { "c", TV_OBJ(
                { "three", TV_NUM(3) },
                { "d", TV_OBJ({ "four", TV_NUM(4) }, { "five", TV_NUM(5) }) }) }),
        .text = "{{#a}}\n"
                "{{one}}\n"
                "{{#b}}\n"
                "{{one}}{{two}}{{one}}\n"
                "{{#c}}\n"
                "{{one}}{{two}}{{three}}{{two}}{{one}}\n"
                "{{#d}}\n"
                "{{one}}{{two}}{{three}}{{four}}{{three}}{{two}}{{one}}\n"
                "{{#five}}\n"
                "{{one}}{{two}}{{three}}{{four}}{{five}}{{four}}{{three}}{{two}}{{one}}\n"
                "{{one}}{{two}}{{three}}{{four}}{{.}}6{{.}}{{four}}{{three}}{{two}}{{one}}\n"
                "{{one}}{{two}}{{three}}{{four}}{{five}}{{four}}{{three}}{{two}}{{one}}\n"
                "{{/five}}\n"
                "{{one}}{{two}}{{three}}{{four}}{{three}}{{two}}{{one}}\n"
                "{{/d}}\n"
                "{{one}}{{two}}{{three}}{{two}}{{one}}\n"
                "{{/c}}\n"
                "{{one}}{{two}}{{one}}\n"
                "{{/b}}\n"
                "{{one}}\n"
                "{{/a}}\n",
        .expected = "1\n121\n12321\n1234321\n123454321\n12345654321\n123454321\n1234321\n12321\n12"
                    "1\n1\n",
    },
    {
        .name = "List",
        .desc = "Lists should be iterated; list items should visit the context stack.",
        .data = TV_OBJ(
            { "list", TV_LIST(
                TV_OBJ({ "item", TV_NUM(1) }),
                TV_OBJ({ "item", TV_NUM(2) }),
                TV_OBJ({ "item", TV_NUM(3) })) }),
        .text = "\"{{#list}}{{item}}{{/list}}\"",
        .expected = "\"123\"",
    },
    {
        .name = "Empty List",
        .desc = "Empty lists should behave like falsey values.",
        .data = TV_OBJ({ "list", TV_LIST0 }),
        .text = "\"{{#list}}Yay lists!{{/list}}\"",
        .expected = "\"\"",
    },
    {
        .name = "Doubled",
        .desc = "Multiple sections per template should be permitted.",
        .data = TV_OBJ({ "bool", TV_TRUE }, { "two", TV_STR("second") }),
        .text = "{{#bool}}\n* first\n{{/bool}}\n* {{two}}\n{{#bool}}\n* third\n{{/bool}}\n",
        .expected = "* first\n* second\n* third\n",
    },
    {
        .name = "Nested (Truthy)",
        .desc = "Nested truthy sections should have their contents rendered.",
        .data = TV_OBJ({ "bool", TV_TRUE }),
        .text = "| A {{#bool}}B {{#bool}}C{{/bool}} D{{/bool}} E |",
        .expected = "| A B C D E |",
    },
    {
        .name = "Nested (Falsey)",
        .desc = "Nested falsey sections should be omitted.",
        .data = TV_OBJ({ "bool", TV_FALSE }),
        .text = "| A {{#bool}}B {{#bool}}C{{/bool}} D{{/bool}} E |",
        .expected = "| A  E |",
    },
    {
        .name = "Context Misses",
        .desc = "Failed context lookups should be considered falsey.",
        .data = TV_OBJ0,
        .text = "[{{#missing}}Found key 'missing'!{{/missing}}]",
        .expected = "[]",
    },
    {
        .name = "Implicit Iterator - String",
        .desc = "Implicit iterators should directly interpolate strings.",
        .data = TV_OBJ(
            { "list", TV_LIST(TV_STR("a"), TV_STR("b"), TV_STR("c"), TV_STR("d"), TV_STR("e")) }),
        .text = "\"{{#list}}({{.}}){{/list}}\"",
        .expected = "\"(a)(b)(c)(d)(e)\"",
    },
    {
        .name = "Implicit Iterator - Integer",
        .desc = "Implicit iterators should cast integers to strings and interpolate.",
        .data = TV_OBJ({ "list", TV_LIST(TV_NUM(1), TV_NUM(2), TV_NUM(3), TV_NUM(4), TV_NUM(5)) }),
        .text = "\"{{#list}}({{.}}){{/list}}\"",
        .expected = "\"(1)(2)(3)(4)(5)\"",
    },
    {
        .name = "Implicit Iterator - Decimal",
        .desc = "Implicit iterators should cast decimals to strings and interpolate.",
        .data = TV_OBJ(
            { "list", TV_LIST(TV_NUM(1.1), TV_NUM(2.2), TV_NUM(3.3), TV_NUM(4.4), TV_NUM(5.5)) }),
        .text = "\"{{#list}}({{.}}){{/list}}\"",
        .expected = "\"(1.1)(2.2)(3.3)(4.4)(5.5)\"",
    },
    {
        .name = "Implicit Iterator - Array",
        .desc = "Implicit iterators should allow iterating over nested arrays.",
        .data = TV_OBJ(
            { "list", TV_LIST(
                TV_LIST(TV_NUM(1), TV_NUM(2), TV_NUM(3)),
                TV_LIST(TV_STR("a"), TV_STR("b"), TV_STR("c"))) }),
        .text = "\"{{#list}}({{#.}}{{.}}{{/.}}){{/list}}\"",
        .expected = "\"(123)(abc)\"",
    },
    {
        .name = "Implicit Iterator - HTML Escaping",
        .desc = "Implicit iterators with basic interpolation should be HTML escaped.",
        .data = TV_OBJ({ "list", TV_LIST(TV_STR("&"), TV_STR("\""), TV_STR("<"), TV_STR(">")) }),
        .text = "\"{{#list}}({{.}}){{/list}}\"",
        .expected = "\"(&amp;)(&quot;)(&lt;)(&gt;)\"",
    },
    {
        .name = "Implicit Iterator - Triple mustache",
        .desc = "Implicit iterators in triple mustache should interpolate without HTML escaping.",
        .data = TV_OBJ({ "list", TV_LIST(TV_STR("&"), TV_STR("\""), TV_STR("<"), TV_STR(">")) }),
        .text = "\"{{#list}}({{{.}}}){{/list}}\"",
        .expected = "\"(&)(\")(<)(>)\"",
    },
    {
        .name = "Implicit Iterator - Ampersand",
        .desc = "Implicit iterators in an Ampersand tag should interpolate without HTML escaping.",
        .data = TV_OBJ({ "list", TV_LIST(TV_STR("&"), TV_STR("\""), TV_STR("<"), TV_STR(">")) }),
        .text = "\"{{#list}}({{&.}}){{/list}}\"",
        .expected = "\"(&)(\")(<)(>)\"",
    },
    {
        .name = "Implicit Iterator - Root-level",
        .desc = "Implicit iterators should work on root-level lists.",
        .data = TV_LIST(TV_OBJ({ "value", TV_STR("a") }), TV_OBJ({ "value", TV_STR("b") })),
        .text = "\"{{#.}}({{value}}){{/.}}\"",
        .expected = "\"(a)(b)\"",
    },
    {
        .name = "Dotted Names - Truthy",
        .desc = "Dotted names should be valid for Section tags.",
        .data = TV_OBJ({ "a", TV_OBJ({ "b", TV_OBJ({ "c", TV_TRUE }) }) }),
        .text = "\"{{#a.b.c}}Here{{/a.b.c}}\" == \"Here\"",
        .expected = "\"Here\" == \"Here\"",
    },
    {
        .name = "Dotted Names - Falsey",
        .desc = "Dotted names should be valid for Section tags.",
        .data = TV_OBJ({ "a", TV_OBJ({ "b", TV_OBJ({ "c", TV_FALSE }) }) }),
        .text = "\"{{#a.b.c}}Here{{/a.b.c}}\" == \"\"",
        .expected = "\"\" == \"\"",
    },
    {
        .name = "Dotted Names - Broken Chains",
        .desc = "Dotted names that cannot be resolved should be considered falsey.",
        .data = TV_OBJ({ "a", TV_OBJ0 }),
        .text = "\"{{#a.b.c}}Here{{/a.b.c}}\" == \"\"",
        .expected = "\"\" == \"\"",
    },
    {
        .name = "Surrounding Whitespace",
        .desc = "Sections should not alter surrounding whitespace.",
        .data = TV_OBJ({ "boolean", TV_TRUE }),
        .text = " | {{#boolean}}\t|\t{{/boolean}} | \n",
        .expected = " | \t|\t | \n",
    },
    {
        .name = "Internal Whitespace",
        .desc = "Sections should not alter internal whitespace.",
        .data = TV_OBJ({ "boolean", TV_TRUE }),
        .text = " | {{#boolean}} {{! Important Whitespace }}\n {{/boolean}} | \n",
        .expected = " |  \n  | \n",
    },
    {
        .name = "Indented Inline Sections",
        .desc = "Single-line sections should not alter surrounding whitespace.",
        .data = TV_OBJ({ "boolean", TV_TRUE }),
        .text = " {{#boolean}}YES{{/boolean}}\n {{#boolean}}GOOD{{/boolean}}\n",
        .expected = " YES\n GOOD\n",
    },
    {
        .name = "Standalone Lines",
        .desc = "Standalone lines should be removed from the template.",
        .data = TV_OBJ({ "boolean", TV_TRUE }),
        .text = "| This Is\n{{#boolean}}\n|\n{{/boolean}}\n| A Line\n",
        .expected = "| This Is\n|\n| A Line\n",
    },
    {
        .name = "Indented Standalone Lines",
        .desc = "Indented standalone lines should be removed from the template.",
        .data = TV_OBJ({ "boolean", TV_TRUE }),
        .text = "| This Is\n  {{#boolean}}\n|\n  {{/boolean}}\n| A Line\n",
        .expected = "| This Is\n|\n| A Line\n",
    },
    {
        .name = "Standalone Line Endings",
        .desc = "\"\\r\\n\" should be considered a newline for standalone tags.",
        .data = TV_OBJ({ "boolean", TV_TRUE }),
        .text = "|\r\n{{#boolean}}\r\n{{/boolean}}\r\n|",
        .expected = "|\r\n|",
    },
    {
        .name = "Standalone Without Previous Line",
        .desc = "Standalone tags should not require a newline to precede them.",
        .data = TV_OBJ({ "boolean", TV_TRUE }),
        .text = "  {{#boolean}}\n#{{/boolean}}\n/",
        .expected = "#\n/",
    },
    {
        .name = "Standalone Without Newline",
        .desc = "Standalone tags should not require a newline to follow them.",
        .data = TV_OBJ({ "boolean", TV_TRUE }),
        .text = "#{{#boolean}}\n/\n  {{/boolean}}",
        .expected = "#\n/\n",
    },
    {
        .name = "Padding",
        .desc = "Superfluous in-tag whitespace should be ignored.",
        .data = TV_OBJ({ "boolean", TV_TRUE }),
        .text = "|{{# boolean }}={{/ boolean }}|",
        .expected = "|=|",
    },
};

int main(void)
{
    int failed = 0;

    failed += spec_run("comments", spec_comments, SPEC_SIZE(spec_comments));
    failed += spec_run("delimiters", spec_delimiters, SPEC_SIZE(spec_delimiters));
    failed += spec_run("interpolation", spec_interpolation, SPEC_SIZE(spec_interpolation));
    failed += spec_run("inverted", spec_inverted, SPEC_SIZE(spec_inverted));
    failed += spec_run("partials", spec_partials, SPEC_SIZE(spec_partials));
    failed += spec_run("sections", spec_sections, SPEC_SIZE(spec_sections));

    /* A module that lost tests is also a failure. */
    if (spec_checks != 136) {
        printf("not ok - %d tests, they must be 136\n", spec_checks);
        failed++;
    }

    printf("%s: %d tests, %d failed.\n", failed == 0 ? "Success" : "FAILURE",
           spec_checks, failed);

    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
