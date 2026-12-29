// SPDX-License-Identifier: GPL-2.0-only

/* Tests of libmustache for what the mustache specification leaves out (the
 * tests of the specification are in mustache_spec_test.c): the details of
 * the syntax, the errors of the parser, the errors of the callbacks and the
 * indentation of partials. */

#include "ncollectd.h"
#include "libutils/common.h"
#include "libutils/strbuf.h"
#include "libxson/tree.h"
#include "libmustache/mustache.h"
#include "libtest/testing.h"

/* A partial is included at most this many times in a test, unless the test
 * asks for no limit. It stops a recursion without end: get_partial() fails
 * after the limit. */
#define TEST_MAX_PARTIALS 64

#define TEST_MAX_ERRORS 8

typedef struct {
    xson_value_t *data;
    xson_value_t *partials;        /* object: the name and the text of a partial */
    mustache_template_t **cache;   /* the compiled partials, same order */
    size_t partials_used;
    bool partials_no_limit;
    int errors[TEST_MAX_ERRORS];   /* the codes that the parser reported */
    unsigned error_line[TEST_MAX_ERRORS];
    unsigned error_column[TEST_MAX_ERRORS];
    size_t errors_num;
    ssize_t out_limit;             /* fail the output after this many bytes, -1: never */
} test_ctx_t;

/* Parser. */

static void test_parse_error(int err_code, __attribute__((unused)) const char *msg,
                             unsigned line, unsigned column, void *parser_data)
{
    test_ctx_t *ctx = parser_data;

    if (ctx->errors_num < TEST_MAX_ERRORS) {
        ctx->errors[ctx->errors_num] = err_code;
        ctx->error_line[ctx->errors_num] = line;
        ctx->error_column[ctx->errors_num] = column;
        ctx->errors_num++;
    }
}

static const mustache_parser_t test_parser = {
    .parse_error = test_parse_error,
};

/* Renderer: the renderer_data is a strbuf_t. The limit of the output is in
 * a global because the renderer does not receive the context. */

static ssize_t test_out_limit = -1;

static int test_out_verbatim(const char *output, size_t size, void *renderer_data)
{
    strbuf_t *buf = renderer_data;

    if ((test_out_limit >= 0) && ((strbuf_len(buf) + size) > (size_t)test_out_limit))
        return -1;

    if (size == 0)
        return 0;

    return strbuf_putstrn(buf, output, size);
}

static int test_out_escaped(const char *output, size_t size, void *renderer_data)
{
    for (size_t i = 0; i < size; i++) {
        int status = 0;

        switch (output[i]) {
        case '&':
            status = test_out_verbatim("&amp;", strlen("&amp;"), renderer_data);
            break;
        case '"':
            status = test_out_verbatim("&quot;", strlen("&quot;"), renderer_data);
            break;
        case '<':
            status = test_out_verbatim("&lt;", strlen("&lt;"), renderer_data);
            break;
        case '>':
            status = test_out_verbatim("&gt;", strlen("&gt;"), renderer_data);
            break;
        default:
            status = test_out_verbatim(output + i, 1, renderer_data);
            break;
        }

        if (status != 0)
            return status;
    }

    return 0;
}

static const mustache_renderer_t test_renderer = {
    .out_verbatim = test_out_verbatim,
    .out_escaped = test_out_escaped,
};

/* Data provider: the nodes are the values of a JSON tree. */

static int test_dump(void *node, int (*out_fn)(const char *, size_t, void *),
                     void *renderer_data, __attribute__((unused)) void *provider_data)
{
    xson_value_t *val = node;

    switch (val->type) {
    case XSON_TYPE_STRING:
        return out_fn(val->string, strlen(val->string), renderer_data);
    case XSON_TYPE_NUMBER: {
        char number[64];
        int len = snprintf(number, sizeof(number), "%.15g", val->number);
        return out_fn(number, (size_t)len, renderer_data);
    }
    case XSON_TYPE_TRUE:
        return out_fn("true", strlen("true"), renderer_data);
    case XSON_TYPE_FALSE:
        return out_fn("false", strlen("false"), renderer_data);
    default:
        break;
    }

    return 0;
}

static void *test_get_root(void *provider_data)
{
    test_ctx_t *ctx = provider_data;
    return ctx->data;
}

static void *test_get_child_by_name(void *node, const char *name, size_t size,
                                    __attribute__((unused)) void *provider_data)
{
    xson_value_t *val = node;

    if (val->type != XSON_TYPE_OBJECT)
        return NULL;

    for (size_t i = 0; i < val->object.len; i++) {
        xson_keyval_t *kv = &val->object.keyval[i];
        if ((strlen(kv->key) == size) && (memcmp(kv->key, name, size) == 0))
            return &kv->value;
    }

    return NULL;
}

static void *test_get_child_by_index(void *node, unsigned index,
                                     __attribute__((unused)) void *provider_data)
{
    xson_value_t *val = node;

    switch (val->type) {
    case XSON_TYPE_ARRAY:
        if (index < val->array.len)
            return &val->array.values[index];
        return NULL;
    case XSON_TYPE_NULL:
    case XSON_TYPE_FALSE:
        return NULL;
    default:
        break;
    }

    return index == 0 ? node : NULL;
}

static mustache_template_t *test_get_partial(const char *name, size_t size, void *provider_data)
{
    test_ctx_t *ctx = provider_data;

    if ((ctx->partials == NULL) || (ctx->partials->type != XSON_TYPE_OBJECT))
        return NULL;

    if (!ctx->partials_no_limit && (ctx->partials_used >= TEST_MAX_PARTIALS))
        return NULL;

    for (size_t i = 0; i < ctx->partials->object.len; i++) {
        xson_keyval_t *kv = &ctx->partials->object.keyval[i];

        if ((strlen(kv->key) != size) || (memcmp(kv->key, name, size) != 0))
            continue;
        if (kv->value.type != XSON_TYPE_STRING)
            return NULL;

        if (ctx->cache[i] == NULL)
            ctx->cache[i] = mustache_compile(kv->value.string, strlen(kv->value.string),
                                             &test_parser, ctx, 0);
        if (ctx->cache[i] != NULL)
            ctx->partials_used++;

        return ctx->cache[i];
    }

    return NULL;
}

static const mustache_dataprovider_t test_provider = {
    .dump = test_dump,
    .get_root = test_get_root,
    .get_child_by_name = test_get_child_by_name,
    .get_child_by_index = test_get_child_by_index,
    .get_partial = test_get_partial,
};

/* Renders a template with the data and the partials of the context.
 * Returns 0, -1 if the template does not compile, -2 if the rendering fails. */
static int tmpl_render(test_ctx_t *ctx, const char *text, size_t size, strbuf_t *buf)
{
    int ret = 0;

    ctx->errors_num = 0;
    ctx->partials_used = 0;
    ctx->cache = NULL;

    if ((ctx->partials != NULL) && (ctx->partials->type == XSON_TYPE_OBJECT) &&
        (ctx->partials->object.len > 0)) {
        ctx->cache = calloc(ctx->partials->object.len, sizeof(*ctx->cache));
        if (ctx->cache == NULL)
            return -1;
    }

    strbuf_reset(buf);

    mustache_template_t *tmpl = mustache_compile(text, size, &test_parser, ctx, 0);
    if (tmpl == NULL) {
        ret = -1;
    } else {
        test_out_limit = ctx->out_limit;
        if (mustache_process(tmpl, &test_renderer, buf, &test_provider, ctx) != 0)
            ret = -2;
        test_out_limit = -1;
        mustache_release(tmpl);
    }

    if (ctx->cache != NULL) {
        for (size_t i = 0; i < ctx->partials->object.len; i++)
            mustache_release(ctx->cache[i]);
        sfree(&ctx->cache);
    }

    return ret;
}

/* Renders a template with the data and the partials written as JSON, any of
 * them may be NULL. Returns the status of tmpl_render(), or -3 if the JSON is
 * not valid. The errors of the parser stay in the context. */
static int tmpl_render_json(test_ctx_t *ctx, const char *text, const char *data,
                            const char *partials, strbuf_t *buf)
{
    char error[256];
    int ret = -3;

    xson_value_t *vdata = xson_tree_parser(data != NULL ? data : "{}", error, sizeof(error));
    xson_value_t *vpartials = NULL;
    if (partials != NULL)
        vpartials = xson_tree_parser(partials, error, sizeof(error));

    if ((vdata != NULL) && ((partials == NULL) || (vpartials != NULL))) {
        ctx->data = vdata;
        ctx->partials = vpartials;
        ret = tmpl_render(ctx, text, strlen(text), buf);
        ctx->data = NULL;
        ctx->partials = NULL;
    } else {
        printf("# invalid JSON in the test: %s\n", error);
    }

    xson_value_free(vdata);
    xson_value_free(vpartials);

    return ret;
}

/* Writes a string in a single line. */
static void test_print_quoted(const char *label, const char *str)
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

/* The checks of a list of cases do not stop at the first failure. */

typedef struct {
    const char *text;
    const char *data;
    const char *partials;
    const char *expected;
} test_case_t;

static int test_cases(const test_case_t *cases, size_t cases_num)
{
    int failed = 0;
    strbuf_t buf = STRBUF_CREATE;

    for (size_t i = 0; i < cases_num; i++) {
        test_ctx_t ctx = { .out_limit = -1 };

        int status = tmpl_render_json(&ctx, cases[i].text, cases[i].data,
                                            cases[i].partials, &buf);
        const char *got = buf.ptr != NULL ? buf.ptr : "";

        if ((status == 0) && (strcmp(got, cases[i].expected) == 0)) {
            printf("ok %i - case %zu\n", ++check_count__, i);
            continue;
        }

        failed++;
        printf("not ok %i - case %zu\n", ++check_count__, i);
        test_print_quoted("template:", cases[i].text);
        test_print_quoted("expected:", cases[i].expected);
        if (status == 0) {
            test_print_quoted("got:     ", got);
        } else {
            printf("#   status %d", status);
            for (size_t n = 0; n < ctx.errors_num; n++)
                printf(" [error %d at %u:%u]", ctx.errors[n], ctx.error_line[n],
                                               ctx.error_column[n]);
            printf("\n");
        }
    }

    strbuf_destroy(&buf);
    return failed;
}

DEF_TEST(render)
{
    static const test_case_t cases[] = {
        /* The empty template and the template without tags. */
        { "", NULL, NULL, "" },
        { "text\nwithout\r\ntags\n", NULL, NULL, "text\nwithout\r\ntags\n" },
        /* A single brace is not a tag. */
        { "{a} { {{a}} } }", "{\"a\":1}", NULL, "{a} { 1 } }" },
        /* Sections: lists, values and nesting. */
        { "{{#a}}[{{.}}]{{/a}}", "{\"a\":[1,2,3]}", NULL, "[1][2][3]" },
        { "{{#a}}{{#b}}{{c}}{{d}}{{/b}}{{/a}}",
          "{\"a\":[{\"b\":[{\"c\":1},{\"c\":2}],\"d\":\"x\"},{\"b\":[],\"d\":\"y\"},"
          "{\"b\":{\"c\":3},\"d\":\"z\"}]}", NULL, "1x2x3z" },
        { "{{^a}}no{{/a}}{{#a}}yes{{/a}}", "{\"a\":[]}", NULL, "no" },
        { "{{^a}}no{{/a}}{{#a}}yes{{/a}}", "{\"a\":0}", NULL, "yes" },
        { "{{#a}}{{^b}}{{#c}}{{.}}{{/c}}{{/b}}{{/a}}", "{\"a\":{\"c\":[1,2]}}", NULL, "12" },
        /* A section with many items: the jumps need more than one byte. */
        { "{{#a}}0123456789012345678901234567890123456789012345678901234567890123456789"
          "0123456789012345678901234567890123456789012345678901234567890123456789"
          "{{#b}}{{.}}{{/b}}{{/a}}|", "{\"a\":[1,2],\"b\":[\"x\",\"y\"]}", NULL,
          "0123456789012345678901234567890123456789012345678901234567890123456789"
          "0123456789012345678901234567890123456789012345678901234567890123456789xy"
          "0123456789012345678901234567890123456789012345678901234567890123456789"
          "0123456789012345678901234567890123456789012345678901234567890123456789xy|" },
        /* Delimiters: the same opener and closer, and back to the default. */
        { "{{=@ @=}}@a@ {{a}} @={{ }}=@{{a}} @a@", "{\"a\":1}", NULL, "1 {{a}} 1 @a@" },
        { "{{=<% %>=}}<%{a}%> <%&a%> <%a%> }} {{", "{\"a\":\"<\"}", NULL, "< < &lt; }} {{" },
        /* A comment ends in the first closer, whatever it has inside. */
        { "a{{! {{ }}b", NULL, NULL, "ab" },
        { "a{{! {{x}}b", "{\"x\":1}", NULL, "ab" },
        { "a{{! one\n {{# two\n three }}b", NULL, NULL, "ab" },
        /* The delimiters can be set to the ones in use. */
        { "{{={{ }}=}}{{a}}", "{\"a\":1}", NULL, "1" },
        { "{{= {{ }} =}}{{a}}", "{\"a\":1}", NULL, "1" },
        { "{{=| |=}}|=| |=||a|", "{\"a\":1}", NULL, "1" },
        /* The new closer can have the current one inside. */
        { "{{= <% }} =}}<%a}}", "{\"a\":1}", NULL, "1" },
        { "{{={{{ }}}=}}{{{a}}}", "{\"a\":1}", NULL, "1" },
        { "{{=[ }}] =}}[a}}]", "{\"a\":1}", NULL, "1" },
        { "{{=[ ]}}=}}[a]}}", "{\"a\":1}", NULL, "1" },
        { "{{=[ ]}} =}}[a]}}", "{\"a\":1}", NULL, "1" },
        { "{{=% %=}}%={% %}=%{%a%}", "{\"a\":1}", NULL, "1" },
        { "{{=| |=}}|=<| |>=|<|a|>", "{\"a\":1}", NULL, "1" },
        /* White space before the character with the type of the tag. */
        { "{{ #a }}Y{{ /a }}", "{\"a\":false}", NULL, "" },
        { "{{ #a }}{{ . }}{{\t/a }}", "{\"a\":[1,2]}", NULL, "12" },
        { "{{ ^a }}no{{ /a }}", "{\"a\":true}", NULL, "" },
        { "{{ &a }} {{ & a }} {{ {a}}} {{ a }}", "{\"a\":\"<\"}", NULL, "< < < &lt;" },
        { "a{{ ! comment }}b", NULL, NULL, "ab" },
        { "{{ =<% %>=}}<% a %>", "{\"a\":1}", NULL, "1" },
        { "a\n  {{ #b }}\nc\n  {{ /b }}\nd\n", "{\"b\":true}", NULL, "a\nc\nd\n" },
        { "  {{ >p }}\n", NULL, "{\"p\":\"1\\n2\\n\"}", "  1\n  2\n" },
        /* A closer without opener is only text. */
        { "a }} b", NULL, NULL, "a }} b" },
        { "}}{{a}}}} }}}\n}}", "{\"a\":1}", NULL, "}}1}} }}}\n}}" },
        { "{\"x\":{\"y\":\"{{a}}\"}}", "{\"a\":1}", NULL, "{\"x\":{\"y\":\"1\"}}" },
        { "{{=<% %>=}}%> <%a%> %> }}", "{\"a\":1}", NULL, "%> 1 %> }}" },
        /* Standalone tags with white space after them. */
        { "a\n{{#b}}  \nc\n  {{/b}}\t\nd\n", "{\"b\":true}", NULL, "a\nc\nd\n" },
        { "a\n  {{! comment }} \t\r\nb", NULL, NULL, "a\nb" },
        { "a\n{{^b}} \nc\n{{/b}}  ", NULL, NULL, "a\nc\n" },
        { "{{=<% %>=}} \n<%a%>\n", "{\"a\":1}", NULL, "1\n" },
        { " {{>p}} \t\nb\n", NULL, "{\"p\":\"1\\n2\\n\"}", " 1\n 2\nb\n" },
        /* But not with something else after them. */
        { "a\n{{#b}}  c\n{{/b}} d\n", "{\"b\":true}", NULL, "a\n  c\n d\n" },
        /* A variable is never standalone. */
        { "a\n{{b}}  \nc", "{\"b\":1}", NULL, "a\n1  \nc" },
        { "a\n  {{b}}\nc", "{\"b\":1}", NULL, "a\n  1\nc" },
        /* A partial that is not found is empty. */
        { "[{{>missing}}]", NULL, "{\"other\":\"x\"}", "[]" },
        /* The context is the same inside of a partial. */
        { "{{#a}}{{>p}}{{/a}}", "{\"a\":[{\"b\":1},{\"b\":2}]}", "{\"p\":\"<{{b}}>\"}",
          "<1><2>" },
        /* The partial is not indented when its tag is not standalone. */
        { "x {{>p}}\n", NULL, "{\"p\":\"1\\n2\\n\"}", "x 1\n2\n\n" },
        /* A standalone tag in an indented partial does not leave indentation. */
        { "  {{>p}}\n", "{\"a\":[1,2]}", "{\"p\":\"{{#a}}\\n{{.}}\\n{{/a}}\\n\"}",
          "  1\n  2\n" },
        { "  {{>p}}\n", NULL, "{\"p\":\"a\\n{{! comment }}\\nb\\n\"}", "  a\n  b\n" },
        { "  {{>p}}\n", NULL, "{\"p\":\"{{^a}}\\nb\\n{{/a}}\"}", "  b\n" },
        /* The indentation of nested partials is added. */
        { " {{>p}}\n", NULL, "{\"p\":\"a\\n {{>q}}\\nb\\n\", \"q\":\"1\\n2\\n\"}",
          " a\n  1\n  2\n b\n" },
        { "\t{{>p}}\n", NULL, "{\"p\":\"  {{>q}}\\n\", \"q\":\" {{>r}}\", \"r\":\"1\\n2\"}",
          "\t   1\n\t   2" },
        { "  {{>p}}\n", NULL, "{\"p\":\"{{>q}}\\nz\\n\", \"q\":\"1\\n2\\n\"}",
          "  1\n  2\n  z\n" },
        /* A partial in the middle of a line of an indented partial is not indented. */
        { "  {{>p}}\n", NULL, "{\"p\":\"x {{>q}} y\\nz\\n\", \"q\":\"1\\n2\"}",
          "  x 1\n2 y\n  z\n" },
        { "  {{>p}}\n", NULL,
          "{\"p\":\"x {{>q}} y\\nz\\n\", \"q\":\"1\\n {{>r}}\\n2\", \"r\":\"a\\nb\\n\"}",
          "  x 1\n a\n b\n2 y\n  z\n" },
        /* The indentation ends with the partial. */
        { "  {{>p}}\n{{>p}}\n {{>p}}\n", NULL, "{\"p\":\"1\\n2\\n\"}",
          "  1\n  2\n1\n2\n 1\n 2\n" },
    };

    EXPECT_EQ_INT(0, test_cases(cases, STATIC_ARRAY_SIZE(cases)));

    return 0;
}

typedef struct {
    const char *text;
    int error;
    unsigned line;
    unsigned column;
} test_error_t;

DEF_TEST(parse_errors)
{
    static const test_error_t cases[] = {
        { "a {{b",              MUSTACHE_ERR_DANGLINGTAGOPENER,     1, 3 },
        { "a {{",               MUSTACHE_ERR_DANGLINGTAGOPENER,     1, 3 },
        { "a {{{",              MUSTACHE_ERR_DANGLINGTAGOPENER,     1, 3 },
        { "a\n\n {{! b\nc",     MUSTACHE_ERR_DANGLINGTAGOPENER,     3, 2 },
        { "a {{b\n}}",          MUSTACHE_ERR_DANGLINGTAGOPENER,     1, 3 },
        { "a {{b {{c}}",        MUSTACHE_ERR_DANGLINGTAGOPENER,     1, 3 },
        { "{{#a}}\n{{/a}}\n{{b", MUSTACHE_ERR_DANGLINGTAGOPENER,    3, 1 },
        /* The position is the one of the closer. */
        { "{{{a}}",             MUSTACHE_ERR_INCOMPATIBLETAGCLOSER, 1, 5 },
        { "ab\n {{{a}} c",      MUSTACHE_ERR_INCOMPATIBLETAGCLOSER, 2, 6 },
        { "{{=<% %>}}",         MUSTACHE_ERR_INCOMPATIBLETAGCLOSER, 1, 9 },
        { "{{=<% %>}}\n=}}",    MUSTACHE_ERR_INCOMPATIBLETAGCLOSER, 1, 9 },
        /* The "=}}" is not of the tag without '='. */
        { "{{=<% %>}}<%a%>=}}", MUSTACHE_ERR_INCOMPATIBLETAGCLOSER, 1, 9 },
        { "{{=<% %>}} a =}}",   MUSTACHE_ERR_INCOMPATIBLETAGCLOSER, 1, 9 },
        { "{{=<% %>}}<%a%> x {{a}} {{={{ }}=}}",
                                MUSTACHE_ERR_INCOMPATIBLETAGCLOSER, 1, 9 },
        { "{{=<% %> }}<%a%>=}}", MUSTACHE_ERR_INCOMPATIBLETAGCLOSER, 1, 10 },
        { "{{=<%\n%>=}}",       MUSTACHE_ERR_DANGLINGTAGOPENER,     1, 1 },
        { "{{}}",               MUSTACHE_ERR_NOTAGNAME,             1, 1 },
        { "a\n  {{  }}",        MUSTACHE_ERR_NOTAGNAME,             2, 3 },
        { "{{{}}}",             MUSTACHE_ERR_NOTAGNAME,             1, 1 },
        { "{{#}}{{/}}",         MUSTACHE_ERR_NOTAGNAME,             1, 1 },
        { "{{>}}",              MUSTACHE_ERR_NOTAGNAME,             1, 1 },
        { "{{ # }}",            MUSTACHE_ERR_NOTAGNAME,             1, 1 },
        { "{{=}}",              MUSTACHE_ERR_NOTAGNAME,             1, 1 },
        { "{{a b}}",            MUSTACHE_ERR_INVALIDTAGNAME,        1, 1 },
        { "{{.a}}",             MUSTACHE_ERR_INVALIDTAGNAME,        1, 1 },
        { "{{a.}}",             MUSTACHE_ERR_INVALIDTAGNAME,        1, 1 },
        { "{{a..b}}",           MUSTACHE_ERR_INVALIDTAGNAME,        1, 1 },
        { "{{..}}",             MUSTACHE_ERR_INVALIDTAGNAME,        1, 1 },
        { "{{a}b}}",            MUSTACHE_ERR_INVALIDTAGNAME,        1, 1 },
        { "{{{{a}}}}",          MUSTACHE_ERR_INVALIDTAGNAME,        1, 1 },
        { "{{ {{a}}}}",         MUSTACHE_ERR_INVALIDTAGNAME,        1, 1 },
        { "{{#a}b}}{{/a}b}}",   MUSTACHE_ERR_INVALIDTAGNAME,        1, 1 },
        { "{\"x\":{\"y\":\"{{a}\"}}", MUSTACHE_ERR_INVALIDTAGNAME, 1, 12 },
        { "{{#a}}",             MUSTACHE_ERR_DANGLINGSECTIONOPENER, 1, 1 },
        { "{{^a}}",             MUSTACHE_ERR_DANGLINGSECTIONOPENER, 1, 1 },
        { "{{ #a }}",           MUSTACHE_ERR_DANGLINGSECTIONOPENER, 1, 1 },
        { "{{#a}}{{#b}}{{/b}}", MUSTACHE_ERR_DANGLINGSECTIONOPENER, 1, 1 },
        { "{{/a}}",             MUSTACHE_ERR_DANGLINGSECTIONCLOSER, 1, 1 },
        { "{{ /a }}",           MUSTACHE_ERR_DANGLINGSECTIONCLOSER, 1, 1 },
        { "{{#a}}{{/a}}{{/a}}", MUSTACHE_ERR_DANGLINGSECTIONCLOSER, 1, 13 },
        { "{{#a}}{{/b}}",       MUSTACHE_ERR_SECTIONNAMEMISMATCH,   1, 7 },
        { "{{#a}}{{/ab}}",      MUSTACHE_ERR_SECTIONNAMEMISMATCH,   1, 7 },
        { "{{#a}}{{#b}}{{/a}}{{/b}}", MUSTACHE_ERR_SECTIONNAMEMISMATCH, 1, 13 },
        { "{{=<%=}}",           MUSTACHE_ERR_INVALIDDELIMITERS,     1, 1 },
        { "{{=<% %> x=}}",      MUSTACHE_ERR_INVALIDDELIMITERS,     1, 1 },
        { "{{=a=b c=}}",        MUSTACHE_ERR_INVALIDDELIMITERS,     1, 1 },
        { "{{=a b=c=}}",        MUSTACHE_ERR_INVALIDDELIMITERS,     1, 1 },
        { "{{=<% %>==}}<%a%>",  MUSTACHE_ERR_INVALIDDELIMITERS,     1, 1 },
        { "{{= =}}",            MUSTACHE_ERR_NOTAGNAME,             1, 1 },
        { "{{=012345678901234567890123456789012 }}=}}",
                                MUSTACHE_ERR_INVALIDDELIMITERS,     1, 1 },
        { "{{={{ 012345678901234567890123456789012=}}",
                                MUSTACHE_ERR_INVALIDDELIMITERS,     1, 1 },
    };

    int failed = 0;

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        test_ctx_t ctx = { .out_limit = -1 };

        mustache_template_t *tmpl = mustache_compile(cases[i].text, strlen(cases[i].text),
                                                     &test_parser, &ctx, 0);

        if ((tmpl == NULL) && (ctx.errors_num > 0) && (ctx.errors[0] == cases[i].error) &&
            (ctx.error_line[0] == cases[i].line) && (ctx.error_column[0] == cases[i].column)) {
            printf("ok %i - error %zu\n", ++check_count__, i);
            continue;
        }

        failed++;
        printf("not ok %i - error %zu\n", ++check_count__, i);
        test_print_quoted("template:", cases[i].text);
        printf("#   expected: error %d at %u:%u\n", cases[i].error, cases[i].line,
                                                    cases[i].column);
        if (tmpl != NULL)
            printf("#   got:      the template compiles\n");
        else if (ctx.errors_num == 0)
            printf("#   got:      no error reported\n");
        else
            printf("#   got:      error %d at %u:%u\n", ctx.errors[0], ctx.error_line[0],
                                                        ctx.error_column[0]);

        mustache_release(tmpl);
    }

    EXPECT_EQ_INT(0, failed);

    /* The parser is optional. */
    OK(mustache_compile("{{#a}}", strlen("{{#a}}"), NULL, NULL, 0) == NULL);

    mustache_template_t *tmpl = mustache_compile("{{a}}", strlen("{{a}}"), NULL, NULL, 0);
    OK(tmpl != NULL);
    mustache_release(tmpl);

    /* The template does not need to end in a null byte. */
    tmpl = mustache_compile("{{a}}{{", strlen("{{a}}"), NULL, NULL, 0);
    OK(tmpl != NULL);
    mustache_release(tmpl);

    mustache_release(NULL);

    return 0;
}

DEF_TEST(no_partials)
{
    static const char text[] = "a{{#b}}\n {{> p }}{{/b}}";
    test_ctx_t ctx = { .out_limit = -1 };

    mustache_template_t *tmpl = mustache_compile(text, strlen(text), &test_parser, &ctx, 0);
    OK(tmpl != NULL);
    EXPECT_EQ_INT(0, ctx.errors_num);
    mustache_release(tmpl);

    /* With the flag a partial is an error, also inside of a section. */
    tmpl = mustache_compile(text, strlen(text), &test_parser, &ctx, MUSTACHE_FLAG_NOPARTIALS);
    OK(tmpl == NULL);
    EXPECT_EQ_INT(1, ctx.errors_num);
    EXPECT_EQ_INT(MUSTACHE_ERR_PARTIALNOTALLOWED, ctx.errors[0]);
    EXPECT_EQ_INT(2, ctx.error_line[0]);
    EXPECT_EQ_INT(2, ctx.error_column[0]);

    /* The other tags are not affected. */
    static const char other[] = "{{a}}{{{a}}}{{&a}}{{#a}}{{/a}}{{^a}}{{/a}}{{!>p}}{{=<% %>=}}>";
    ctx.errors_num = 0;
    tmpl = mustache_compile(other, strlen(other), &test_parser, &ctx, MUSTACHE_FLAG_NOPARTIALS);
    OK(tmpl != NULL);
    EXPECT_EQ_INT(0, ctx.errors_num);
    mustache_release(tmpl);

    return 0;
}

DEF_TEST(render_errors)
{
    static const char text[] = "ab{{#list}}<{{.}}>{{/list}}{{>part}}{{{raw}}}{{^none}}z{{/none}}";
    static const char data[] = "{\"list\":[\"x\",\"&\"],\"raw\":\"R\"}";
    static const char partials[] = "{\"part\":\"-{{raw}}-\"}";
    static const char expected[] = "ab<x><&amp;>-R-Rz";

    strbuf_t buf = STRBUF_CREATE;
    test_ctx_t ctx = { .out_limit = -1 };

    EXPECT_EQ_INT(0, tmpl_render_json(&ctx, text, data, partials, &buf));
    EXPECT_EQ_STR(expected, buf.ptr);

    /* An error of the renderer in any point of the output stops the process. */
    int failed = 0;
    for (size_t limit = 0; limit < strlen(expected); limit++) {
        ctx.out_limit = (ssize_t)limit;
        int status = tmpl_render_json(&ctx, text, data, partials, &buf);
        const char *got = buf.ptr != NULL ? buf.ptr : "";
        if ((status != -2) || (strlen(got) > limit) || (strncmp(got, expected, strlen(got)) != 0)) {
            printf("# limit %zu: status %d, output \"%s\"\n", limit, status, got);
            failed++;
        }
    }
    EXPECT_EQ_INT(0, failed);

    ctx.out_limit = (ssize_t)strlen(expected);
    EXPECT_EQ_INT(0, tmpl_render_json(&ctx, text, data, partials, &buf));
    EXPECT_EQ_STR(expected, buf.ptr);

    /* A partial with an error is like a partial that does not exist. */
    ctx.out_limit = -1;
    EXPECT_EQ_INT(0, tmpl_render_json(&ctx, "[{{>bad}}]", NULL, "{\"bad\":\"{{#a}}\"}", &buf));
    EXPECT_EQ_STR("[]", buf.ptr);
    EXPECT_EQ_INT(1, ctx.errors_num);
    EXPECT_EQ_INT(MUSTACHE_ERR_DANGLINGSECTIONOPENER, ctx.errors[0]);

    /* A partial that includes itself ends when the provider stops returning it. */
    EXPECT_EQ_INT(0, tmpl_render_json(&ctx, "{{>loop}}", NULL, "{\"loop\":\"x{{>loop}}\"}", &buf));
    EXPECT_EQ_INT(TEST_MAX_PARTIALS, strlen(buf.ptr));

    /* If the provider never stops, the library does: 256 levels of partials. */
    ctx.partials_no_limit = true;
    EXPECT_EQ_INT(-2, tmpl_render_json(&ctx, "{{>loop}}", NULL, "{\"loop\":\"x{{>loop}}\"}", &buf));
    EXPECT_EQ_INT(256, strlen(buf.ptr));
    EXPECT_EQ_INT(-2, tmpl_render_json(&ctx, "{{>a}}", NULL,
                                       "{\"a\":\"x\\n  {{>b}}\\n\", \"b\":\"{{>a}}\"}", &buf));

    /* The limit is the depth, not the number of partials. */
    EXPECT_EQ_INT(0, tmpl_render_json(&ctx, "{{#a}}{{>p}}{{/a}}",
                                      "{\"a\":[1,2,3,4,5,6,7,8,9,0]}",
                                      "{\"p\":\"{{#a}}{{>q}}{{/a}}{{#a}}{{>q}}{{/a}}\","
                                      " \"q\":\"{{#a}}{{>r}}{{/a}}\", \"r\":\"{{.}}\"}", &buf));
    EXPECT_EQ_INT(2000, strlen(buf.ptr));
    ctx.partials_no_limit = false;

    strbuf_destroy(&buf);

    return 0;
}

int main(void)
{
    RUN_TEST(render);
    RUN_TEST(parse_errors);
    RUN_TEST(no_partials);
    RUN_TEST(render_errors);

    END_TEST;
}
