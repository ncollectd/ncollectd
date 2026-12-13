// SPDX-License-Identifier: GPL-2.0-only

#include "ncollectd.h"
#include "libutils/strbuf.h"
#include "libutils/common.h"
#include "libxson/syaml_parse.h"
#include "libxson/render.h"
#include "libtest/testing.h"

/* the callbacks write the document as compact JSON */
typedef struct {
    strbuf_t buf;
    bool comma;
} test_ctx_t;

static void test_sep(test_ctx_t *ctx)
{
    if (ctx->comma)
        strbuf_putchar(&ctx->buf, ',');
    ctx->comma = true;
}

static void test_putstr(test_ctx_t *ctx, const char *str, size_t len)
{
    strbuf_putchar(&ctx->buf, '"');
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)str[i];
        if (c == '\n')
            strbuf_putstr(&ctx->buf, "\\n");
        else if (c == '\t')
            strbuf_putstr(&ctx->buf, "\\t");
        else if ((c == '"') || (c == '\\'))
            strbuf_putstrn(&ctx->buf, (char[]){'\\', (char)c}, 2);
        else if (c < 0x20)
            strbuf_printf(&ctx->buf, "\\u%04x", (unsigned int)c);
        else
            strbuf_putchar(&ctx->buf, (char)c);
    }
    strbuf_putchar(&ctx->buf, '"');
}

static bool test_null(void *ctx)
{
    test_sep(ctx);
    strbuf_putstr(&((test_ctx_t *)ctx)->buf, "null");
    return true;
}

static bool test_boolean(void *ctx, int value)
{
    test_sep(ctx);
    strbuf_putstr(&((test_ctx_t *)ctx)->buf, value ? "true" : "false");
    return true;
}

static bool test_number(void *ctx, const char *str, size_t len)
{
    test_sep(ctx);
    strbuf_putstrn(&((test_ctx_t *)ctx)->buf, str, len);
    return true;
}

static bool test_string(void *ctx, const char *str, size_t len)
{
    test_sep(ctx);
    test_putstr(ctx, str, len);
    return true;
}

static bool test_start_map(void *ctx)
{
    test_sep(ctx);
    strbuf_putchar(&((test_ctx_t *)ctx)->buf, '{');
    ((test_ctx_t *)ctx)->comma = false;
    return true;
}

static bool test_map_key(void *ctx, const char *str, size_t len)
{
    test_sep(ctx);
    test_putstr(ctx, str, len);
    strbuf_putchar(&((test_ctx_t *)ctx)->buf, ':');
    ((test_ctx_t *)ctx)->comma = false;
    return true;
}

static bool test_end_map(void *ctx)
{
    strbuf_putchar(&((test_ctx_t *)ctx)->buf, '}');
    ((test_ctx_t *)ctx)->comma = true;
    return true;
}

static bool test_start_array(void *ctx)
{
    test_sep(ctx);
    strbuf_putchar(&((test_ctx_t *)ctx)->buf, '[');
    ((test_ctx_t *)ctx)->comma = false;
    return true;
}

static bool test_end_array(void *ctx)
{
    strbuf_putchar(&((test_ctx_t *)ctx)->buf, ']');
    ((test_ctx_t *)ctx)->comma = true;
    return true;
}

static const xson_callbacks_t test_callbacks = {
    .xson_null        = test_null,
    .xson_boolean     = test_boolean,
    .xson_integer     = NULL,
    .xson_double      = NULL,
    .xson_number      = test_number,
    .xson_string      = test_string,
    .xson_start_map   = test_start_map,
    .xson_map_key     = test_map_key,
    .xson_end_map     = test_end_map,
    .xson_start_array = test_start_array,
    .xson_end_array   = test_end_array
};

/* parse the input in chunks of chunk_size bytes, returns the document
 * as JSON or the error message, the result must be freed */
static char *test_parse_chunks(const char *input, size_t len, unsigned int flags,
                               size_t chunk_size, json_status_t *rstatus)
{
    test_ctx_t ctx = {.buf = STRBUF_CREATE, .comma = false};
    char *result = NULL;

    syaml_parser_t handle;
    syaml_parser_init(&handle, flags, &test_callbacks, &ctx);

    json_status_t status = JSON_STATUS_OK;
    for (size_t off = 0; (off < len) && (status == JSON_STATUS_OK); off += chunk_size) {
        size_t size = (len - off) < chunk_size ? (len - off) : chunk_size;
        status = syaml_parser_parse(&handle, (const unsigned char *)input + off, size);
    }
    if (status == JSON_STATUS_OK)
        status = syaml_parser_complete(&handle);

    if (status == JSON_STATUS_OK) {
        result = strdup(ctx.buf.ptr != NULL ? ctx.buf.ptr : "");
    } else {
        unsigned char *errmsg = syaml_parser_get_error(&handle, 0, NULL, 0);
        result = strdup((char *)errmsg);
        syaml_parser_free_error(errmsg);
    }

    syaml_parser_free(&handle);
    strbuf_destroy(&ctx.buf);

    *rstatus = status;
    return result;
}

/* the result must be the same when the input is parsed
 * in one chunk and when it is parsed byte by byte */
static char *test_parse_len(const char *input, size_t len, unsigned int flags,
                            json_status_t *rstatus)
{
    static char result[4096];

    json_status_t status = JSON_STATUS_OK;
    char *whole = test_parse_chunks(input, len, flags, len > 0 ? len : 1, rstatus);

    for (size_t chunk_size = 1; chunk_size <= 3; chunk_size++) {
        char *chunked = test_parse_chunks(input, len, flags, chunk_size, &status);
        if ((status != *rstatus) || (strcmp(whole, chunked) != 0)) {
            ssnprintf(result, sizeof(result), "chunked(%zu) result differs: %s",
                      chunk_size, chunked);
            free(chunked);
            free(whole);
            *rstatus = -1;
            return result;
        }
        free(chunked);
    }

    sstrncpy(result, whole, sizeof(result));
    free(whole);
    return result;
}

static char *test_parse_flags(const char *input, unsigned int flags)
{
    json_status_t status = JSON_STATUS_OK;
    char *result = test_parse_len(input, strlen(input), flags, &status);
    if (status == JSON_STATUS_ERROR)
        return "error";
    return result;
}

static char *test_parse(const char *input)
{
    return test_parse_flags(input, 0);
}

static char *test_error(const char *input)
{
    json_status_t status = JSON_STATUS_OK;
    char *result = test_parse_len(input, strlen(input), 0, &status);
    if (status == JSON_STATUS_OK)
        return "no error";
    /* remove the line break */
    result[strcspn(result, "\n")] = '\0';
    return result;
}

DEF_TEST(scalar)
{
    EXPECT_EQ_STR("\"hello\"", test_parse("hello"));
    EXPECT_EQ_STR("\"hello\"", test_parse("hello\n"));
    EXPECT_EQ_STR("\"hello\"", test_parse("hello\r\n"));
    EXPECT_EQ_STR("\"hello\"", test_parse("\xEF\xBB\xBFhello\n"));
    EXPECT_EQ_STR("\"hello world\"", test_parse("# comment\n\n  hello world   # comment\n"));
    EXPECT_EQ_STR("\"a#b c:d -e\"", test_parse("a#b c:d -e"));
    EXPECT_EQ_STR("\"-1\"", test_parse("-1"));
    EXPECT_EQ_STR("\"?x :y\"", test_parse("?x :y"));
    EXPECT_EQ_STR("\"http://example.com:80/\"", test_parse("http://example.com:80/"));
    /* all the scalars are strings */
    EXPECT_EQ_STR("{\"a\":\"1\",\"b\":\"true\",\"c\":\"null\",\"d\":\"1.5\",\"e\":\"~\"}",
                  test_parse("a: 1\nb: true\nc: null\nd: 1.5\ne: ~\n"));
    /* multiline plain scalars are folded */
    EXPECT_EQ_STR("\"a b\\nc\"", test_parse("a\n  b\n\n c\n"));
    EXPECT_EQ_STR("{\"k\":\"a b - c\",\"l\":\"d\"}", test_parse("k: a\n  b\n  - c\nl: d\n"));
    EXPECT_EQ_STR("[\"a b\",\"c\\n\\nd\"]", test_parse("- a\n  b\n- c\n\n\n  d\n"));
    return 0;
}

DEF_TEST(quoted)
{
    EXPECT_EQ_STR("\"a 'b' # c: \"", test_parse("'a ''b'' # c: ' # comment"));
    EXPECT_EQ_STR("\"\"", test_parse("''"));
    EXPECT_EQ_STR("\"\"", test_parse("\"\""));
    EXPECT_EQ_STR("\"a\\tb\\n\\\"\\\\/\"", test_parse("\"a\\tb\\n\\\"\\\\\\/\""));
    EXPECT_EQ_STR("\"A\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80\"",
                  test_parse("\"\\x41\\u00e9\\u20AC\\U0001F600\""));
    EXPECT_EQ_STR("\"\xF0\x9F\x98\x80\"", test_parse("\"\\uD83D\\uDE00\""));
    EXPECT_EQ_STR("\"\\u0000\\u001b \xC2\x85\xC2\xA0\"", test_parse("\"\\0\\e\\ \\N\\_\""));
    /* line folding */
    EXPECT_EQ_STR("\"a b\\nc\"", test_parse("'a  \n   b\n\n  c'"));
    EXPECT_EQ_STR("\"a b\\nc d\"", test_parse("\"a\n  b\n\n  c \\\n  d\""));
    EXPECT_EQ_STR("\" a \"", test_parse("\"\n a\n\""));
    EXPECT_EQ_STR("{\"a b\":\"c\",\"d: e\":\"f\",\"\":\"g\"}",
                  test_parse("\"a b\": c\n'd: e' : f\n'': g"));
    EXPECT_EQ_STR("{\"a\":\"{b}\",\"c\":\"[d]\",\"e\":\"&f\",\"g\":\"*h\",\"i\":\"!j\"}",
                  test_parse("a: '{b}'\nc: '[d]'\ne: '&f'\ng: \"*h\"\ni: '!j'\n"));
    return 0;
}

DEF_TEST(block_scalar)
{
    EXPECT_EQ_STR("{\"a\":\"line1\\n  line2\\n\\nline3\\n\",\"b\":\"c\"}",
                  test_parse("a: |\n  line1\n    line2\n\n  line3\n\n\nb: c\n"));
    EXPECT_EQ_STR("{\"a\":\"line1\\nline2\"}", test_parse("a: |-\n  line1\n  line2\n\n"));
    EXPECT_EQ_STR("{\"a\":\"line1\\n\\n\\n\",\"b\":\"\"}", test_parse("a: |+\n  line1\n\n\nb:\n"));
    EXPECT_EQ_STR("{\"a\":\" line1\\nline2\\n\"}", test_parse("a: |1\n  line1\n line2\n"));
    EXPECT_EQ_STR("{\"a\":\" line1\"}", test_parse("a: |-1 # comment\n  line1\n"));
    EXPECT_EQ_STR("{\"a\":\"\\nline1\\n\"}", test_parse("a: |\n\n  line1\n"));
    EXPECT_EQ_STR("{\"a\":\"\"}", test_parse("a: |\n"));
    EXPECT_EQ_STR("{\"a\":\"\",\"b\":\"c\"}", test_parse("a: >\nb: c\n"));
    EXPECT_EQ_STR("{\"a\":\"# no comment\\n\"}", test_parse("a: |\n  # no comment\n# comment\n"));
    EXPECT_EQ_STR("{\"a\":\"line1 line2\\nline3\\n\"}",
                  test_parse("a: >\n  line1\n  line2\n\n  line3\n"));
    EXPECT_EQ_STR("{\"a\":\"line1\\n  more\\nline2\"}",
                  test_parse("a: >-\n  line1\n    more\n  line2\n"));
    EXPECT_EQ_STR("[\"a\\n\",\"b\\n\",{\"c\":\"d\\n\"}]",
                  test_parse("- |\n a\n- >\n b\n- c: |\n    d\n"));
    EXPECT_EQ_STR("\"a\\nb\\n\"", test_parse("--- |\na\nb\n"));
    EXPECT_EQ_STR("{\"a\":\"b\\n\"}", test_parse("a:\n  |\n  b\n"));
    return 0;
}

DEF_TEST(mapping)
{
    EXPECT_EQ_STR("{\"a\":\"b\"}", test_parse("a: b"));
    EXPECT_EQ_STR("{\"a\":\"b\",\"c d\":\"e f\"}", test_parse("a: b\nc d  :   e f\n"));
    EXPECT_EQ_STR("{\"a\":\"\",\"b\":\"\"}", test_parse("a:\nb:\n"));
    EXPECT_EQ_STR("{\"a\":{\"b\":{\"c\":\"d\"},\"e\":\"f\"},\"g\":\"h\"}",
                  test_parse("a:\n  b:\n    c: d\n  e: f\ng: h\n"));
    EXPECT_EQ_STR("{\"a\":{\"b\":\"\"}}", test_parse("a:\n    b:\n"));
    EXPECT_EQ_STR("{\"a\":\"b\"}", test_parse("  a:\n    b\n"));
    EXPECT_EQ_STR("{\"a\":{\"a\":\"1\"},\"b\":{\"a\":\"2\"}}", test_parse("a:\n  a: 1\nb:\n  a: 2\n"));
    /* duplicate keys are not checked, like in the JSON parser */
    EXPECT_EQ_STR("{\"a\":\"1\",\"a\":\"2\"}", test_parse("a: 1\na: 2\n"));
    return 0;
}

DEF_TEST(sequence)
{
    EXPECT_EQ_STR("[\"a\",\"b\"]", test_parse("- a\n- b\n"));
    EXPECT_EQ_STR("[\"\",\"a\",\"\"]", test_parse("-\n- a\n-\n"));
    EXPECT_EQ_STR("[[\"a\",\"b\"],[[\"c\"]]]", test_parse("- - a\n  - b\n- - - c\n"));
    EXPECT_EQ_STR("[[\"a\"],\"b\"]", test_parse("-\n  - a\n- b\n"));
    EXPECT_EQ_STR("[{\"a\":\"b\",\"c\":\"d\"},{\"e\":\"f\"}]", test_parse("- a: b\n  c: d\n- e: f\n"));
    EXPECT_EQ_STR("[{\"a\":\"b\"},{\"c\":{\"d\":\"e\"}}]", test_parse("-\n  a: b\n- c:\n    d: e\n"));
    EXPECT_EQ_STR("{\"a\":[\"b\",\"c\"],\"d\":[\"e\"]}", test_parse("a:\n  - b\n  - c\nd:\n  - e\n"));
    /* a sequence can have the same indentation as its key */
    EXPECT_EQ_STR("{\"a\":[\"b\",\"c\"],\"d\":\"e\"}", test_parse("a:\n- b\n- c\nd: e\n"));
    EXPECT_EQ_STR("{\"a\":[{\"b\":[\"c\"],\"d\":\"1\"}],\"e\":\"2\"}",
                  test_parse("a:\n- b:\n  - c\n  d: 1\ne: 2\n"));
    return 0;
}

DEF_TEST(document)
{
    EXPECT_EQ_STR("{\"a\":\"b\"}", test_parse("---\na: b\n...\n"));
    EXPECT_EQ_STR("\"text\"", test_parse("--- text\n... # end\n"));
    EXPECT_EQ_STR("\"\"", test_parse("---\n"));
    EXPECT_EQ_STR("\"--- a\"", test_parse(" --- a"));
    EXPECT_EQ_STR("\"a\",{\"b\":\"c\"},\"\",[\"d\"]",
                  test_parse_flags("a\n---\nb: c\n---\n---\n- d\n", SYAML_ALLOW_MULTIPLE_VALUES));
    EXPECT_EQ_STR("\"a\",\"b\"",
                  test_parse_flags("a\n...\n--- b\n...\n", SYAML_ALLOW_MULTIPLE_VALUES));
    EXPECT_EQ_STR("", test_parse_flags("# empty\n", SYAML_ALLOW_PARTIAL_VALUES));
    return 0;
}

DEF_TEST(typed)
{
    EXPECT_EQ_STR("{\"a\":1,\"b\":-1.5e3,\"c\":true,\"d\":false,\"e\":null,\"f\":null,\"g\":null}",
                  test_parse_flags("a: 1\nb: -1.5e3\nc: true\nd: false\ne: null\nf: ~\ng:\n",
                                   SYAML_TYPED_PLAIN_SCALARS));
    /* only the JSON literals have type */
    EXPECT_EQ_STR("[\"yes\",\"NO\",\"True\",\"01\",\"0x10\",\".5\",\"1.\",\"+1\",\"1 2\"]",
                  test_parse_flags("- yes\n- NO\n- True\n- 01\n- 0x10\n- .5\n- 1.\n- +1\n- 1\n  2\n",
                                   SYAML_TYPED_PLAIN_SCALARS));
    EXPECT_EQ_STR("[\"1\",\"true\",\"null\",\"\",\"2\\n\"]",
                  test_parse_flags("- '1'\n- \"true\"\n- 'null'\n- ''\n- |\n  2\n",
                                   SYAML_TYPED_PLAIN_SCALARS));
    return 0;
}

DEF_TEST(errors)
{
    EXPECT_EQ_STR("parse error: premature EOF at line 1, column 1", test_error(""));
    EXPECT_EQ_STR("parse error: premature EOF at line 3, column 1", test_error("# empty\n\n"));
    EXPECT_EQ_STR("lexical error: flow style is not allowed (surround with ' and ' to make "
                  "text appear literally) at line 2, column 4", test_error("a: b\nc: {d: e}\n"));
    EXPECT_EQ_STR("error", test_parse("- [a, b]\n"));
    EXPECT_EQ_STR("lexical error: anchors are not allowed (surround with ' and ' to make "
                  "text appear literally) at line 1, column 4", test_error("a: &x b\n"));
    EXPECT_EQ_STR("lexical error: aliases are not allowed (surround with ' and ' to make "
                  "text appear literally) at line 1, column 4", test_error("a: *x\n"));
    EXPECT_EQ_STR("lexical error: tags are not allowed (do not specify types in markup) "
                  "at line 1, column 4", test_error("a: !!int 1\n"));
    EXPECT_EQ_STR("lexical error: complex keys are not allowed at line 1, column 1",
                  test_error("? a\n: b\n"));
    EXPECT_EQ_STR("lexical error: directives are not allowed at line 1, column 1",
                  test_error("%YAML 1.2\n---\na: b\n"));
    EXPECT_EQ_STR("lexical error: tab characters are not allowed in indentation "
                  "at line 2, column 1", test_error("a:\n\tb: c\n"));
    EXPECT_EQ_STR("lexical error: mapping values are not allowed here at line 1, column 5",
                  test_error("a: b: c\n"));
    EXPECT_EQ_STR("lexical error: mapping values are not allowed here at line 2, column 4",
                  test_error("a: b\n  c: d\n"));
    EXPECT_EQ_STR("lexical error: sequence entries are not allowed here at line 1, column 4",
                  test_error("a: - b\n"));
    EXPECT_EQ_STR("lexical error: missing mapping key before ':' at line 1, column 1",
                  test_error(": a\n"));
    EXPECT_EQ_STR("lexical error: a mapping key must be in a single line at line 2, column 4",
                  test_error("'a\n b': c\n"));
    EXPECT_EQ_STR("lexical error: unexpected end of stream inside a quoted scalar "
                  "at line 2, column 1", test_error("a: 'b\nc: d\n"));
    EXPECT_EQ_STR("lexical error: unexpected characters after a quoted scalar "
                  "at line 1, column 8", test_error("a: 'b' c\n"));
    EXPECT_EQ_STR("error", test_parse("a: \"\\q\"\n"));
    EXPECT_EQ_STR("error", test_parse("a: \"\\xZZ\"\n"));
    EXPECT_EQ_STR("error", test_parse("a: \"\\uD800\"\n"));
    EXPECT_EQ_STR("error", test_parse("a: |x\n  b\n"));
    EXPECT_EQ_STR("error", test_parse("a: \xff\n"));
    EXPECT_EQ_STR("\"\xff\"", test_parse_flags("\xff\n", SYAML_DONT_VALIDATE_STRINGS));
    EXPECT_EQ_STR("parse error: found mapping with indentation inconsistent with previous mapping "
                  "at line 4, column 4", test_error("a:\n  b: 1\nc:\n   d: 2\n"));
    EXPECT_EQ_STR("parse error: bad indentation of a mapping entry at line 3, column 2",
                  test_error("a:\n  b: 1\n c: 2\n"));
    EXPECT_EQ_STR("parse error: bad indentation of a mapping entry at line 2, column 3",
                  test_error("a: 'b'\n  c: d\n"));
    EXPECT_EQ_STR("parse error: bad indentation of a mapping entry at line 2, column 1",
                  test_error("- a\nb: c\n"));
    EXPECT_EQ_STR("parse error: bad indentation of a sequence entry at line 2, column 1",
                  test_error("a: b\n- c\n"));
    EXPECT_EQ_STR("parse error: bad indentation of a sequence entry at line 2, column 1",
                  test_error("  - a\n- b\n"));
    EXPECT_EQ_STR("parse error: bad indentation of a scalar at line 2, column 1",
                  test_error("a:\n'b'\n"));
    EXPECT_EQ_STR("parse error: expected a mapping key, could not find ':' at line 2, column 1",
                  test_error("a: b\nc\n"));
    EXPECT_EQ_STR("parse error: expected a sequence entry, could not find '-' at line 2, column 3",
                  test_error("- 'a'\n  'b'\n"));
    EXPECT_EQ_STR("parse error: unexpected scalar after the end of the document "
                  "at line 2, column 1", test_error("'a'\n'b'\n"));
    EXPECT_EQ_STR("parse error: multiple documents are not allowed at line 3, column 1",
                  test_error("a: b\n---\nc: d\n"));
    EXPECT_EQ_STR("parse error: expected '---' after the document end marker at line 3, column 1",
                  test_error("a: b\n...\nc: d\n"));
    EXPECT_EQ_STR("lexical error: unexpected characters after the document end marker "
                  "at line 2, column 5", test_error("a: b\n... c\n"));
    return 0;
}

DEF_TEST(line_breaks)
{
    /* a line break is LF, CR LF or CR */
    EXPECT_EQ_STR("{\"a\":\"1\",\"b\":\"2\"}", test_parse("a: 1\rb: 2\r"));
    EXPECT_EQ_STR("{\"a\":\"1\",\"b\":\"2\"}", test_parse("a: 1\rb: 2"));
    EXPECT_EQ_STR("{\"a\":[\"x\",\"y\"],\"b\":\"z\"}", test_parse("a:\r\n  - x\r  - y\nb: z\r\n"));
    EXPECT_EQ_STR("{\"a\":\"one\\ntwo\\n\",\"b\":\"x\"}",
                  test_parse("a: |\r  one\r  two\r\rb: x\r"));
    EXPECT_EQ_STR("{\"a\":\"one two\\nthree\"}", test_parse("a: \"one\r  two\r\r  three\"\r"));
    EXPECT_EQ_STR("{\"a\":\"one two\"}", test_parse("a: one\r\n  two\r\n"));
    /* CR LF is only one line */
    EXPECT_EQ_STR("{\"a\":\"one\\n\\ntwo\\n\"}", test_parse("a: |\r\n  one\r\n\r\n  two\r\n"));
    EXPECT_EQ_STR("lexical error: flow style is not allowed (surround with ' and ' to make "
                  "text appear literally) at line 3, column 4",
                  test_error("a: b\r\rc: [d]\r"));
    EXPECT_EQ_STR("lexical error: flow style is not allowed (surround with ' and ' to make "
                  "text appear literally) at line 3, column 4",
                  test_error("a: b\r\n\r\nc: [d]\r\n"));
    return 0;
}

DEF_TEST(tabs)
{
    EXPECT_EQ_STR("lexical error: tab characters are not allowed to separate tokens "
                  "at line 1, column 3", test_error("a:\tb\n"));
    EXPECT_EQ_STR("lexical error: tab characters are not allowed to separate tokens "
                  "at line 1, column 3", test_error("a: \tb\n"));
    EXPECT_EQ_STR("lexical error: tab characters are not allowed to separate tokens "
                  "at line 1, column 2", test_error("-\ta\n"));
    EXPECT_EQ_STR("lexical error: tab characters are not allowed to separate tokens "
                  "at line 1, column 4", test_error("---\ta\n"));
    EXPECT_EQ_STR("lexical error: tab characters are not allowed to separate tokens "
                  "at line 1, column 7", test_error("a: 'b'\t# comment\n"));
    EXPECT_EQ_STR("lexical error: tab characters are not allowed to separate tokens "
                  "at line 1, column 4", test_error("'a'\t: b\n"));
    EXPECT_EQ_STR("lexical error: tab characters are not allowed to separate tokens "
                  "at line 1, column 5", test_error("a: |\t# comment\n  b\n"));
    EXPECT_EQ_STR("lexical error: tab characters are not allowed in plain scalars or keys "
                  "(surround with ' and ' to make text appear literally) at line 1, column 5",
                  test_error("a: b\tc\n"));
    EXPECT_EQ_STR("lexical error: tab characters are not allowed in plain scalars or keys "
                  "(surround with ' and ' to make text appear literally) at line 1, column 5",
                  test_error("a: b\t# comment\n"));
    EXPECT_EQ_STR("lexical error: tab characters are not allowed in plain scalars or keys "
                  "(surround with ' and ' to make text appear literally) at line 2, column 4",
                  test_error("a: b\n  c\td\n"));
    EXPECT_EQ_STR("lexical error: tab characters are not allowed in plain scalars or keys "
                  "(surround with ' and ' to make text appear literally) at line 1, column 2",
                  test_error("a\tb: c\n"));
    EXPECT_EQ_STR("lexical error: tab characters are not allowed in indentation "
                  "at line 2, column 3", test_error("a: b\n  \tc\n"));
    /* tabs are text inside quoted and block scalars */
    EXPECT_EQ_STR("{\"a\":\"b\\tc\",\"d\":\"e\\tf\"}", test_parse("a: 'b\tc'\nd: \"e\tf\"\n"));
    EXPECT_EQ_STR("{\"a\":\"b\\tc\\n\"}", test_parse("a: |\n  b\tc\n"));
    EXPECT_EQ_STR("{\"a\":\"b c\"}", test_parse("a: 'b\n\t c'\n"));
    return 0;
}

DEF_TEST(control_chars)
{
    const char *error = "lexical error: control characters are not allowed (use an escape "
                        "sequence inside a double quoted scalar) at line 1, column 4";
    EXPECT_EQ_STR(error, test_error("a: \x01\n"));
    EXPECT_EQ_STR(error, test_error("a: \x7f\n"));
    EXPECT_EQ_STR(error, test_error("a: \xc2\x80\n"));
    EXPECT_EQ_STR(error, test_error("a: \xef\xbf\xbe\n"));
    EXPECT_EQ_STR(error, test_error("a: \x1b\"x\"\n"));
    EXPECT_EQ_STR("lexical error: control characters are not allowed (use an escape "
                  "sequence inside a double quoted scalar) at line 2, column 3",
                  test_error("a: |\n  \x08\n"));
    json_status_t status = JSON_STATUS_OK;
    test_parse_len("a: \0b\n", 6, 0, &status);
    EXPECT_EQ_INT(JSON_STATUS_ERROR, status);
    /* NEL and the rest of the printable characters are allowed */
    EXPECT_EQ_STR("{\"a\":\"x\xc2\x85y \xc2\xa0 \xef\xbf\xbd\"}",
                  test_parse("a: x\xc2\x85y \xc2\xa0 \xef\xbf\xbd\n"));
    EXPECT_EQ_STR("{\"a\":\"\\u0001\\u001b\"}", test_parse("a: \"\\x01\\e\"\n"));
    return 0;
}

static json_status_t test_parse_depth(size_t depth, bool map, const char *leaf, char **rerror)
{
    strbuf_t input = STRBUF_CREATE;
    for (size_t i = 0; i < depth; i++) {
        if (i > 0)
            strbuf_putxchar(&input, ' ', i);
        strbuf_putstr(&input, map ? "k:\n" : "-\n");
    }
    strbuf_putxchar(&input, ' ', depth);
    strbuf_putstr(&input, leaf);

    syaml_parser_t handle;
    syaml_parser_init(&handle, 0, NULL, NULL);
    json_status_t status = syaml_parser_parse(&handle, (const unsigned char *)input.ptr,
                                              strbuf_len(&input));
    if (status == JSON_STATUS_OK)
        status = syaml_parser_complete(&handle);
    if (rerror != NULL) {
        unsigned char *errmsg = syaml_parser_get_error(&handle, 0, NULL, 0);
        *rerror = strdup((char *)errmsg);
        syaml_parser_free_error(errmsg);
    }
    syaml_parser_free(&handle);
    strbuf_destroy(&input);
    return status;
}

DEF_TEST(depth)
{
    EXPECT_EQ_INT(JSON_STATUS_OK, test_parse_depth(JSON_MAX_DEPTH, true, "leaf\n", NULL));
    EXPECT_EQ_INT(JSON_STATUS_OK, test_parse_depth(JSON_MAX_DEPTH, false, "leaf\n", NULL));
    EXPECT_EQ_INT(JSON_STATUS_ERROR, test_parse_depth(JSON_MAX_DEPTH + 1, false, "leaf\n", NULL));
    char *error = NULL;
    EXPECT_EQ_INT(JSON_STATUS_ERROR, test_parse_depth(JSON_MAX_DEPTH + 1, true, "leaf\n", &error));
    EXPECT_EQ_STR("parse error: maximum nesting depth exceeded at line 129, column 129\n", error);
    free(error);
    /* an empty collection is one more level */
    EXPECT_EQ_INT(JSON_STATUS_OK, test_parse_depth(JSON_MAX_DEPTH - 1, true, "{}\n", NULL));
    EXPECT_EQ_INT(JSON_STATUS_OK, test_parse_depth(JSON_MAX_DEPTH - 1, false, "[]\n", NULL));
    EXPECT_EQ_INT(JSON_STATUS_ERROR, test_parse_depth(JSON_MAX_DEPTH, false, "{}\n", NULL));
    EXPECT_EQ_INT(JSON_STATUS_ERROR, test_parse_depth(JSON_MAX_DEPTH, true, "[]\n", &error));
    EXPECT_EQ_STR("parse error: maximum nesting depth exceeded at line 129, column 129\n", error);
    free(error);
    /* the entries of a line count too */
    EXPECT_EQ_STR("[[[\"a\"]]]", test_parse("- - - a\n"));
    return 0;
}

DEF_TEST(empty_collections)
{
    /* the only flow style allowed, an empty collection has no block style */
    EXPECT_EQ_STR("{}", test_parse("{}"));
    EXPECT_EQ_STR("[]", test_parse("[]\n"));
    EXPECT_EQ_STR("{}", test_parse("--- {} # comment\n...\n"));
    EXPECT_EQ_STR("{\"a\":{},\"b\":[],\"c\":\"d\"}", test_parse("a: {}\nb: []   \nc: d\n"));
    EXPECT_EQ_STR("{\"a\":{},\"b\":[]}", test_parse("a:\n  {}\nb:\n  []\n"));
    EXPECT_EQ_STR("{\"a\":[],\"b\":{}}", test_parse("a: [] # comment\r\nb: {}\r\n"));
    EXPECT_EQ_STR("[{},[],[[],{}],{\"a\":[]}]",
                  test_parse("- {}\n- []\n- - []\n  - {}\n- a: []\n"));
    EXPECT_EQ_STR("[],{}", test_parse_flags("[]\n---\n{}\n", SYAML_ALLOW_MULTIPLE_VALUES));
    EXPECT_EQ_STR("{\"a\":{},\"b\":[]}",
                  test_parse_flags("a: {}\nb: []\n", SYAML_TYPED_PLAIN_SCALARS));
    /* they are text when quoted or inside a scalar */
    EXPECT_EQ_STR("{\"a\":\"{}\",\"b\":\"[]\",\"c\":\"x {} []\",\"d\":\"x {}\"}",
                  test_parse("a: '{}'\nb: \"[]\"\nc: x {} []\nd: x\n  {}\n"));

    const char *flow = "lexical error: flow style is not allowed (surround with ' and ' to "
                       "make text appear literally) at line 1, column 4";
    EXPECT_EQ_STR(flow, test_error("a: { }\n"));
    EXPECT_EQ_STR(flow, test_error("a: [ ]\n"));
    EXPECT_EQ_STR(flow, test_error("a: {b: c}\n"));
    EXPECT_EQ_STR(flow, test_error("a: [b]\n"));
    EXPECT_EQ_STR(flow, test_error("a: {}x\n"));
    EXPECT_EQ_STR(flow, test_error("a: {} x\n"));
    EXPECT_EQ_STR(flow, test_error("a: []#x\n"));
    EXPECT_EQ_STR(flow, test_error("a: [][]\n"));
    EXPECT_EQ_STR(flow, test_error("a: {]\n"));
    EXPECT_EQ_STR(flow, test_error("a: }\n"));
    EXPECT_EQ_STR(flow, test_error("a: {\n}\n"));
    EXPECT_EQ_STR("lexical error: flow style is not allowed (surround with ' and ' to "
                  "make text appear literally) at line 1, column 1", test_error("{}: a\n"));
    EXPECT_EQ_STR("lexical error: tab characters are not allowed to separate tokens "
                  "at line 1, column 6", test_error("a: {}\t# x\n"));
    /* an empty collection is a complete value */
    EXPECT_EQ_STR("parse error: bad indentation of a mapping entry at line 2, column 3",
                  test_error("a: {}\n  b: c\n"));
    EXPECT_EQ_STR("parse error: bad indentation of a sequence entry at line 2, column 3",
                  test_error("a: []\n  - b\n"));
    EXPECT_EQ_STR("parse error: expected a mapping key, could not find ':' at line 2, column 3",
                  test_error("a: {}\n  b\n"));
    EXPECT_EQ_STR("parse error: bad indentation of a mapping entry at line 2, column 1",
                  test_error("{}\na: b\n"));
    EXPECT_EQ_STR("parse error: bad indentation of a scalar at line 2, column 1",
                  test_error("a:\n{}\n"));
    return 0;
}

DEF_TEST(render_empty)
{
    strbuf_t output = STRBUF_CREATE;
    xson_render_t r;
    xson_render_init(&r, &output, XSON_RENDER_TYPE_SYAML, XSON_RENDER_OPTION_NONE);
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_map_open(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_map_close(&r));
    EXPECT_EQ_STR("{}\n", output.ptr);
    xson_render_clear(&r);
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_array_open(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_array_close(&r));
    EXPECT_EQ_STR("[]\n", output.ptr);
    xson_render_reset(&r, "---\n");
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_map_open(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_map_close(&r));
    EXPECT_EQ_STR("[]\n---\n{}\n", output.ptr);
    EXPECT_EQ_STR("[],{}", test_parse_flags(output.ptr, SYAML_ALLOW_MULTIPLE_VALUES));
    xson_render_clear(&r);

    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_map_open(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_key_string(&r, "map"));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_map_open(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_map_close(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_key_string(&r, "list"));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_array_open(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_array_open(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_array_close(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_map_open(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_map_close(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_string(&r, "{}"));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_array_close(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_key_string(&r, "last"));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_array_open(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_array_close(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_map_close(&r));
    EXPECT_EQ_STR("\"map\": {}\n\"list\":\n  - []\n  - {}\n  - \"{}\"\n\"last\": []\n",
                  output.ptr);
    EXPECT_EQ_STR("{\"map\":{},\"list\":[[],{},\"{}\"],\"last\":[]}", test_parse(output.ptr));
    strbuf_destroy(&output);
    return 0;
}

/* the callbacks render the document as StrictYAML */
static bool render_null(void *ctx)
{
    return xson_render_null(ctx) == XSON_RENDER_STATUS_OK;
}

static bool render_boolean(void *ctx, int value)
{
    return xson_render_bool(ctx, value) == XSON_RENDER_STATUS_OK;
}

static bool render_integer(void *ctx, long long value)
{
    return xson_render_integer(ctx, value) == XSON_RENDER_STATUS_OK;
}

static bool render_double(void *ctx, double value)
{
    return xson_render_double(ctx, value) == XSON_RENDER_STATUS_OK;
}

static bool render_string(void *ctx, const char *str, size_t len)
{
    struct iovec iov = {.iov_base = (void *)(uintptr_t)str, .iov_len = len};
    return xson_render_iov(ctx, &iov, 1) == XSON_RENDER_STATUS_OK;
}

static bool render_start_map(void *ctx)
{
    return xson_render_map_open(ctx) == XSON_RENDER_STATUS_OK;
}

static bool render_map_key(void *ctx, const char *str, size_t len)
{
    struct iovec iov = {.iov_base = (void *)(uintptr_t)str, .iov_len = len};
    return xson_render_key_iov(ctx, &iov, 1) == XSON_RENDER_STATUS_OK;
}

static bool render_end_map(void *ctx)
{
    return xson_render_map_close(ctx) == XSON_RENDER_STATUS_OK;
}

static bool render_start_array(void *ctx)
{
    return xson_render_array_open(ctx) == XSON_RENDER_STATUS_OK;
}

static bool render_end_array(void *ctx)
{
    return xson_render_array_close(ctx) == XSON_RENDER_STATUS_OK;
}

static const xson_callbacks_t render_callbacks = {
    .xson_null        = render_null,
    .xson_boolean     = render_boolean,
    .xson_integer     = render_integer,
    .xson_double      = render_double,
    .xson_number      = NULL,
    .xson_string      = render_string,
    .xson_start_map   = render_start_map,
    .xson_map_key     = render_map_key,
    .xson_end_map     = render_end_map,
    .xson_start_array = render_start_array,
    .xson_end_array   = render_end_array
};

/* parse the input and render it again as StrictYAML, the result must be freed */
static char *render_syaml(const char *input, unsigned int flags)
{
    strbuf_t buf = STRBUF_CREATE;
    xson_render_t render;
    xson_render_init(&render, &buf, XSON_RENDER_TYPE_SYAML, XSON_RENDER_OPTION_NONE);

    syaml_parser_t handle;
    syaml_parser_init(&handle, flags, &render_callbacks, &render);
    json_status_t status = syaml_parser_parse(&handle, (const unsigned char *)input,
                                              strlen(input));
    if (status == JSON_STATUS_OK)
        status = syaml_parser_complete(&handle);
    syaml_parser_free(&handle);

    char *result = NULL;
    if (status == JSON_STATUS_OK)
        result = strdup(buf.ptr != NULL ? buf.ptr : "");
    strbuf_destroy(&buf);
    return result;
}

/* the document must be the same after: parse -> render -> parse,
 * and the output of the render must be stable */
static bool test_roundtrip(const char *input, unsigned int flags)
{
    bool ok = false;
    char *expect = NULL, *again = NULL;

    char *output = render_syaml(input, flags);
    if (output == NULL) {
        fprintf(stderr, "roundtrip: failed to render: %s\n", input);
        return false;
    }

    expect = strdup(test_parse_flags(input, flags));
    char *got = test_parse_flags(output, flags);
    if (strcmp(expect, got) != 0) {
        fprintf(stderr, "roundtrip: expected %s got %s from:\n%s", expect, got, output);
        goto done;
    }

    again = render_syaml(output, flags);
    if ((again == NULL) || (strcmp(output, again) != 0)) {
        fprintf(stderr, "roundtrip: the render is not stable:\n%s", output);
        goto done;
    }

    ok = true;
done:
    free(again);
    free(expect);
    free(output);
    return ok;
}

DEF_TEST(render_output)
{
    char *output = render_syaml("a:\n  b: text\n  c:\n  - 1\n  - x: 'y'\n    z: |\n      line\n"
                               "d: true\ne:\n", SYAML_TYPED_PLAIN_SCALARS);
    EXPECT_EQ_STR("\"a\":\n"
                  "  \"b\": \"text\"\n"
                  "  \"c\":\n"
                  "    - 1\n"
                  "    -\n"
                  "      \"x\": \"y\"\n"
                  "      \"z\": \"line\\n\"\n"
                  "\"d\": true\n"
                  "\"e\": null\n", output);
    free(output);

    /* without the types all the scalars are quoted strings */
    output = render_syaml("- 1\n- true\n-\n- - x\n", 0);
    EXPECT_EQ_STR("- \"1\"\n- \"true\"\n- \"\"\n-\n  - \"x\"\n", output);
    free(output);

    output = render_syaml("\"\\0\\a\\x7f\\N\\_\\L\\P\\U0001F600 \\\" \\\\ \\t\\r\\n\xc3\xa9\"", 0);
    EXPECT_EQ_STR("\"\\u0000\\u0007\\u007f\\u0085\\u00a0\\u2028\\u2029\\U0001f600 \\\" \\\\ "
                  "\\t\\r\\n\\u00e9\"\n", output);
    free(output);

    return 0;
}

DEF_TEST(render_roundtrip)
{
    const char *documents[] = {
        "a:\n  b: text\n  c:\n    - first\n    - second\nd:\n  - x: one\n    y: two\n",
        "- - one\n  - two\n- - three\n",
        "- - - a: b\n      c:\n      - d\n      - e: f\n  - g\n",
        "'': ''\n'colon: # key': 'true'\n'quote\"key': |+\n  first\n\n",
        "\"line\\ncarriage\\rtab\\tquote\\\"slash\\\\\\u0085\\u2028\\u2029\\U0001f600\\0\"",
        "''", "true", "false", "123", "-12.5", "null", "'123'", "\"1e3\"", "~",
        "'true'", "'false'", "'null'", "plain text", "- ' leading and trailing '\n",
        "- true\n- false\n- null\n- 0\n- -12.5\n- 1000\n- '123'\n- 'true'\n- ''\n-\n",
        "true: false\nnull: null\n123: 12.5\nlist:\n  - true\n  - '123'\n"
        "quoted: '1e3'\nempty:\nblock: |-\n  null\n",
        "k: >\n  folded\n  text\n\n    more\n  end\nl: '- not a list'\nm: 'a: b'\n"
        "n: '#x'\no: \"caf\xc3\xa9 \xe2\x98\x83\"\n",
        "a: one\r  two\rb: \"x\\ty\"\r",
        "{}", "[]", "a: {}\nb: []\nc: '{}'\nd: '[]'\n", "- {}\n- []\n- - []\n  - {}\n- a: {}\n",
        "a:\n  b:\n    c: []\n    d:\n      - {}\n      - e\n  f: {}\ng: h\n",
    };

    bool valid = true;
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(documents); i++) {
        valid = test_roundtrip(documents[i], SYAML_TYPED_PLAIN_SCALARS) && valid;
        valid = test_roundtrip(documents[i], 0) && valid;
    }
    OK1(valid, "the documents survive parse -> render -> parse, with and without types");
    return 0;
}

DEF_TEST(render_iovec)
{
    strbuf_t output = STRBUF_CREATE;
    xson_render_t renderer;
    xson_render_init(&renderer, &output, XSON_RENDER_TYPE_SYAML, XSON_RENDER_OPTION_NONE);
    /* the characters can be split between the elements */
    struct iovec key[] = {{.iov_base = "caf\xc3", .iov_len = 4},
                          {.iov_base = "\xa9", .iov_len = 1}};
    struct iovec value[] = {{.iov_base = "x\xf0", .iov_len = 2},
                            {.iov_base = NULL, .iov_len = 0},
                            {.iov_base = "\x9f\x98", .iov_len = 2},
                            {.iov_base = "\x80\n\"\\", .iov_len = 4}};
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_map_open(&renderer));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_key_iov(&renderer, key, 2));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_iov(&renderer, value, 4));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_key_string(&renderer, "empty"));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_iov(&renderer, NULL, 0));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_key_string(&renderer, "numbers"));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_array_open(&renderer));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_integer(&renderer, -5));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_uinteger(&renderer, UINT64_MAX));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_double(&renderer, 12.5));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_float(&renderer, 0.5f));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_array_close(&renderer));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_map_close(&renderer));
    EXPECT_EQ_STR("{\"caf\xc3\xa9\":\"x\xf0\x9f\x98\x80\\n\\\"\\\\\",\"empty\":\"\","
                  "\"numbers\":[-5,18446744073709551615,12.5,0.5]}",
                  test_parse_flags(output.ptr, SYAML_TYPED_PLAIN_SCALARS));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_GENERATION_COMPLETE,
                  xson_render_string(&renderer, "extra"));
    xson_render_clear(&renderer);
    EXPECT_EQ_INT(0, output.pos);
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_string(&renderer, "first"));
    xson_render_reset(&renderer, "---\n");
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_string(&renderer, "second"));
    EXPECT_EQ_STR("\"first\"\n---\n\"second\"\n", output.ptr);
    EXPECT_EQ_STR("\"first\",\"second\"",
                  test_parse_flags(output.ptr, SYAML_ALLOW_MULTIPLE_VALUES));
    strbuf_destroy(&output);
    return 0;
}

DEF_TEST(render_errors)
{
    strbuf_t output = STRBUF_CREATE;
    xson_render_t r;
    xson_render_init(&r, &output, XSON_RENDER_TYPE_SYAML, XSON_RENDER_OPTION_NONE);
    /* a key without value */
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_map_open(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_key_string(&r, "missing"));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_IN_ERROR_STATE, xson_render_map_close(&r));
    xson_render_clear(&r);
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_array_open(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_string(&r, "value"));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_IN_ERROR_STATE, xson_render_map_close(&r));
    xson_render_clear(&r);
    EXPECT_EQ_INT(XSON_RENDER_STATUS_IN_ERROR_STATE, xson_render_key_string(&r, "root"));
    xson_render_clear(&r);
    /* a value without key */
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_map_open(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_IN_ERROR_STATE, xson_render_string(&r, "no key"));
    xson_render_clear(&r);
    /* the strings must be valid UTF8 */
    EXPECT_EQ_INT(XSON_RENDER_STATUS_IN_ERROR_STATE, xson_render_string(&r, "\xc0\xaf"));
    xson_render_reset(&r, NULL);
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_string(&r, "recovered"));
    xson_render_clear(&r);
    struct iovec bad = {.iov_base = NULL, .iov_len = 1};
    EXPECT_EQ_INT(XSON_RENDER_STATUS_IN_ERROR_STATE, xson_render_iov(&r, &bad, 1));
    xson_render_clear(&r);
    EXPECT_EQ_INT(XSON_RENDER_STATUS_IN_ERROR_STATE, xson_render_iov(&r, NULL, -1));
    xson_render_clear(&r);
    struct iovec truncated = {.iov_base = "\xe2\x82", .iov_len = 2};
    EXPECT_EQ_INT(XSON_RENDER_STATUS_IN_ERROR_STATE, xson_render_iov(&r, &truncated, 1));
    xson_render_clear(&r);
    EXPECT_EQ_INT(XSON_RENDER_STATUS_OK, xson_render_map_open(&r));
    EXPECT_EQ_INT(XSON_RENDER_STATUS_IN_ERROR_STATE, xson_render_key_string(&r, "\xed\xa0\x80"));
    xson_render_clear(&r);

    /* the deepest document of the render can be parsed */
    bool valid = true;
    for (size_t i = 1; i < XSON_MAX_DEPTH; i++)
        valid = (xson_render_array_open(&r) == XSON_RENDER_STATUS_OK) && valid;
    valid = (xson_render_string(&r, "leaf") == XSON_RENDER_STATUS_OK) && valid;
    for (size_t i = 1; i < XSON_MAX_DEPTH; i++)
        valid = (xson_render_array_close(&r) == XSON_RENDER_STATUS_OK) && valid;
    OK1(valid, "the render accepts arrays up to its depth limit");
    OK(strcmp("error", test_parse(output.ptr)) != 0);
    xson_render_clear(&r);
    for (size_t i = 1; i < XSON_MAX_DEPTH; i++)
        valid = (xson_render_array_open(&r) == XSON_RENDER_STATUS_OK) && valid;
    OK(valid);
    EXPECT_EQ_INT(XSON_RENDER_STATUS_MAX_DEPTH_EXCEEDED, xson_render_array_open(&r));
    strbuf_destroy(&output);
    return 0;
}

static bool test_cancel(__attribute__((unused)) void *ctx,
                        __attribute__((unused)) const char *str,
                        __attribute__((unused)) size_t len)
{
    return false;
}

DEF_TEST(api)
{
    /* validation without callbacks */
    const char *input = "a:\n  - b\n  - c: |\n      d\n";
    syaml_parser_t handle;
    syaml_parser_init(&handle, 0, NULL, NULL);
    EXPECT_EQ_INT(JSON_STATUS_OK,
                  syaml_parser_parse(&handle, (const unsigned char *)input, strlen(input)));
    EXPECT_EQ_INT(strlen(input), syaml_parser_get_bytes_consumed(&handle));
    EXPECT_EQ_INT(JSON_STATUS_OK, syaml_parser_complete(&handle));
    EXPECT_EQ_INT(JSON_STATUS_OK, syaml_parser_complete(&handle));
    syaml_parser_free(&handle);

    /* the error message shows where the error is */
    input = "a: b\nc: [d]\ne: f\n";
    syaml_parser_init(&handle, 0, NULL, NULL);
    EXPECT_EQ_INT(JSON_STATUS_ERROR,
                  syaml_parser_parse(&handle, (const unsigned char *)input, strlen(input)));
    EXPECT_EQ_INT(JSON_STATUS_ERROR, syaml_parser_complete(&handle));
    EXPECT_EQ_INT(8, syaml_parser_get_bytes_consumed(&handle));
    unsigned char *errmsg = syaml_parser_get_error(&handle, 1, (const unsigned char *)input,
                                                   strlen(input));
    EXPECT_EQ_STR("lexical error: flow style is not allowed (surround with ' and ' to make "
                  "text appear literally) at line 2, column 4\n"
                  "                                a: b c: [d] e: f \n"
                  "                     (right here) ------^\n", (char *)errmsg);
    syaml_parser_free_error(errmsg);
    syaml_parser_free(&handle);

    /* a callback can cancel the parse */
    xson_callbacks_t callbacks = {.xson_string = test_cancel};
    input = "a: b\nc: d\n";
    syaml_parser_init(&handle, 0, &callbacks, NULL);
    EXPECT_EQ_INT(JSON_STATUS_CLIENT_CANCELED,
                  syaml_parser_parse(&handle, (const unsigned char *)input, strlen(input)));
    errmsg = syaml_parser_get_error(&handle, 0, NULL, 0);
    EXPECT_EQ_STR("parse error: client cancelled parse via callback return value "
                  "at line 1, column 4\n", (char *)errmsg);
    syaml_parser_free_error(errmsg);
    syaml_parser_free(&handle);

    return 0;
}

int main(void)
{
    RUN_TEST(scalar);
    RUN_TEST(quoted);
    RUN_TEST(block_scalar);
    RUN_TEST(mapping);
    RUN_TEST(sequence);
    RUN_TEST(document);
    RUN_TEST(typed);
    RUN_TEST(errors);
    RUN_TEST(line_breaks);
    RUN_TEST(tabs);
    RUN_TEST(control_chars);
    RUN_TEST(depth);
    RUN_TEST(empty_collections);
    RUN_TEST(render_output);
    RUN_TEST(render_roundtrip);
    RUN_TEST(render_empty);
    RUN_TEST(render_iovec);
    RUN_TEST(render_errors);
    RUN_TEST(api);

    END_TEST;
}
