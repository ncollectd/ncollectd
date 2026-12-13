// SPDX-License-Identifier: GPL-2.0-only

#include "ncollectd.h"
#include "libutils/strbuf.h"
#include "libutils/common.h"
#include "libxson/bson_parse.h"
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
    strbuf_putstrn(&ctx->buf, str, len);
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

static bool test_integer(void *ctx, long long value)
{
    test_sep(ctx);
    strbuf_printf(&((test_ctx_t *)ctx)->buf, "i%lld", value);
    return true;
}

static bool test_double(void *ctx, double value)
{
    test_sep(ctx);
    strbuf_printf(&((test_ctx_t *)ctx)->buf, "d%g", value);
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

/* the numbers as strings */
static const xson_callbacks_t test_callbacks = {
    .xson_null        = test_null,
    .xson_boolean     = test_boolean,
    .xson_integer     = test_integer,
    .xson_double      = test_double,
    .xson_number      = test_number,
    .xson_string      = test_string,
    .xson_start_map   = test_start_map,
    .xson_map_key     = test_map_key,
    .xson_end_map     = test_end_map,
    .xson_start_array = test_start_array,
    .xson_end_array   = test_end_array
};

/* the numbers as integers and doubles */
static const xson_callbacks_t test_typed_callbacks = {
    .xson_null        = test_null,
    .xson_boolean     = test_boolean,
    .xson_integer     = test_integer,
    .xson_double      = test_double,
    .xson_number      = NULL,
    .xson_string      = test_string,
    .xson_start_map   = test_start_map,
    .xson_map_key     = test_map_key,
    .xson_end_map     = test_end_map,
    .xson_start_array = test_start_array,
    .xson_end_array   = test_end_array
};

/* parse the input in chunks of chunk_size bytes, returns the document
 * as JSON or the error message, the result must be freed */
static char *test_parse_chunks(const xson_callbacks_t *callbacks, const char *input, size_t len,
                               unsigned int flags, size_t chunk_size, json_status_t *rstatus)
{
    test_ctx_t ctx = {.buf = STRBUF_CREATE, .comma = false};
    char *result = NULL;

    bson_parser_t handle;
    bson_parser_init(&handle, flags, callbacks, &ctx);

    json_status_t status = JSON_STATUS_OK;
    for (size_t off = 0; (off < len) && (status == JSON_STATUS_OK); off += chunk_size) {
        size_t size = (len - off) < chunk_size ? (len - off) : chunk_size;
        status = bson_parser_parse(&handle, (const unsigned char *)input + off, size);
    }
    if (status == JSON_STATUS_OK)
        status = bson_parser_complete(&handle);

    if (status == JSON_STATUS_OK) {
        result = strdup(ctx.buf.ptr != NULL ? ctx.buf.ptr : "");
    } else {
        unsigned char *errmsg = bson_parser_get_error(&handle, 0, NULL, 0);
        result = strdup((char *)errmsg);
        bson_parser_free_error(errmsg);
    }

    bson_parser_free(&handle);
    strbuf_destroy(&ctx.buf);

    *rstatus = status;
    return result;
}

/* the result must be the same when the input is parsed
 * in one chunk and when it is parsed in small chunks */
static char *test_parse_callbacks(const xson_callbacks_t *callbacks, const char *input, size_t len,
                                  unsigned int flags)
{
    static char result[4096];

    json_status_t wstatus = JSON_STATUS_OK;
    char *whole = test_parse_chunks(callbacks, input, len, flags, len > 0 ? len : 1, &wstatus);

    for (size_t chunk_size = 1; chunk_size <= 3; chunk_size++) {
        json_status_t status = JSON_STATUS_OK;
        char *chunked = test_parse_chunks(callbacks, input, len, flags, chunk_size, &status);
        if ((status != wstatus) || (strcmp(whole, chunked) != 0)) {
            ssnprintf(result, sizeof(result), "chunked(%zu) result differs: %s",
                      chunk_size, chunked);
            free(chunked);
            free(whole);
            return result;
        }
        free(chunked);
    }

    sstrncpy(result, whole, sizeof(result));
    free(whole);
    /* remove the line break of the error messages */
    result[strcspn(result, "\n")] = '\0';
    return result;
}

/* sizeof includes the null of the string literal */
#define PARSE(input) test_parse_callbacks(&test_callbacks, input, sizeof(input) - 1, 0)
#define PARSE_TYPED(input) test_parse_callbacks(&test_typed_callbacks, input, sizeof(input) - 1, 0)
#define PARSE_FLAGS(input, flags) \
    test_parse_callbacks(&test_callbacks, input, sizeof(input) - 1, flags)

DEF_TEST(bson_scalar)
{
    EXPECT_EQ_STR("null", PARSE("\x10"));
    EXPECT_EQ_STR("false", PARSE("\x20"));
    EXPECT_EQ_STR("true", PARSE("\x30"));
    EXPECT_EQ_STR("\"\"", PARSE("\x70"));
    EXPECT_EQ_STR("\"\"", PARSE("\x71\x00"));
    EXPECT_EQ_STR("\"abc\"", PARSE("\x71\x03" "abc"));
    EXPECT_EQ_STR("\"abc\"", PARSE("\x72\x00\x03" "abc"));
    EXPECT_EQ_STR("\"abc\"", PARSE("\x74\x00\x00\x00\x03" "abc"));
    EXPECT_EQ_STR("\"abc\"", PARSE("\x78\x00\x00\x00\x00\x00\x00\x00\x03" "abc"));
    EXPECT_EQ_STR("\"\xC3\xA9\"", PARSE("\x71\x02\xC3\xA9"));
    return 0;
}

DEF_TEST(bson_number)
{
    EXPECT_EQ_STR("127", PARSE("\x41\x7f"));
    EXPECT_EQ_STR("-1", PARSE("\x41\xff"));
    EXPECT_EQ_STR("-2", PARSE("\x42\xff\xfe"));
    EXPECT_EQ_STR("258", PARSE("\x42\x01\x02"));
    EXPECT_EQ_STR("-2147483648", PARSE("\x44\x80\x00\x00\x00"));
    EXPECT_EQ_STR("-9223372036854775808", PARSE("\x48\x80\x00\x00\x00\x00\x00\x00\x00"));
    EXPECT_EQ_STR("255", PARSE("\x51\xff"));
    EXPECT_EQ_STR("65534", PARSE("\x52\xff\xfe"));
    EXPECT_EQ_STR("4294967295", PARSE("\x54\xff\xff\xff\xff"));
    EXPECT_EQ_STR("18446744073709551615", PARSE("\x58\xff\xff\xff\xff\xff\xff\xff\xff"));
    EXPECT_EQ_STR("1.5", PARSE("\x64\x3f\xc0\x00\x00"));
    EXPECT_EQ_STR("-2.5", PARSE("\x68\xc0\x04\x00\x00\x00\x00\x00\x00"));
    EXPECT_EQ_STR("0.10000000000000001", PARSE("\x68\x3f\xb9\x99\x99\x99\x99\x99\x9a"));
    EXPECT_EQ_STR("inf", PARSE("\x68\x7f\xf0\x00\x00\x00\x00\x00\x00"));
    EXPECT_EQ_STR("-inf", PARSE("\x64\xff\x80\x00\x00"));
    EXPECT_EQ_STR("nan", PARSE("\x64\x7f\xc0\x00\x00"));

    /* without xson_number the numbers are passed to xson_integer and xson_double */
    EXPECT_EQ_STR("i-1", PARSE_TYPED("\x41\xff"));
    EXPECT_EQ_STR("i-2", PARSE_TYPED("\x48\xff\xff\xff\xff\xff\xff\xff\xfe"));
    EXPECT_EQ_STR("i255", PARSE_TYPED("\x51\xff"));
    EXPECT_EQ_STR("i9223372036854775807", PARSE_TYPED("\x58\x7f\xff\xff\xff\xff\xff\xff\xff"));
    EXPECT_EQ_STR("parse error: integer overflow at byte 9",
                  PARSE_TYPED("\x58\x80\x00\x00\x00\x00\x00\x00\x00"));
    EXPECT_EQ_STR("d1.5", PARSE_TYPED("\x64\x3f\xc0\x00\x00"));
    EXPECT_EQ_STR("d-2.5", PARSE_TYPED("\x68\xc0\x04\x00\x00\x00\x00\x00\x00"));
    return 0;
}

DEF_TEST(bson_array)
{
    EXPECT_EQ_STR("[]", PARSE("\x90\xa0"));
    EXPECT_EQ_STR("[null,true,1,\"a\"]", PARSE("\x90\x10\x30\x41\x01\x71\x01" "a" "\xa0"));
    /* the number of elements is optional */
    EXPECT_EQ_STR("[1,2]", PARSE("\x91\x02\x41\x01\x41\x02\xa0"));
    EXPECT_EQ_STR("[1,2]", PARSE("\x92\x00\x02\x41\x01\x41\x02\xa0"));
    EXPECT_EQ_STR("[1,2]", PARSE("\x94\x00\x00\x00\x02\x41\x01\x41\x02\xa0"));
    EXPECT_EQ_STR("[1,2]", PARSE("\x98\x00\x00\x00\x00\x00\x00\x00\x02\x41\x01\x41\x02\xa0"));
    EXPECT_EQ_STR("[[],[[1]],{}]", PARSE("\x90\x90\xa0\x90\x90\x41\x01\xa0\xa0\xb0\xc0\xa0"));
    return 0;
}

DEF_TEST(bson_map)
{
    EXPECT_EQ_STR("{}", PARSE("\xb0\xc0"));
    EXPECT_EQ_STR("{\"a\":1,\"bc\":\"d\"}",
                  PARSE("\xb0\x81\x01" "a" "\x41\x01\x82\x00\x02" "bc" "\x71\x01" "d" "\xc0"));
    EXPECT_EQ_STR("{\"\":null,\"\":true}", PARSE("\xb1\x02\x80\x10\x81\x00\x30\xc0"));
    EXPECT_EQ_STR("{\"a\":{\"b\":[1,{\"c\":false}]},\"d\":[]}",
                  PARSE("\xb0\x81\x01" "a" "\xb2\x00\x01\x81\x01" "b" "\x90\x41\x01"
                        "\xb0\x81\x01" "c" "\x20\xc0\xa0\xc0"
                        "\x84\x00\x00\x00\x01" "d" "\x98\x00\x00\x00\x00\x00\x00\x00\x00\xa0\xc0"));
    return 0;
}

DEF_TEST(errors)
{
    EXPECT_EQ_STR("parse error: premature EOF at byte 0", PARSE(""));
    EXPECT_EQ_STR("parse error: premature EOF at byte 1", PARSE("\x90"));
    EXPECT_EQ_STR("parse error: premature EOF at byte 2", PARSE("\x44\x00"));
    EXPECT_EQ_STR("parse error: premature EOF at byte 3", PARSE("\x71\x03" "a"));
    EXPECT_EQ_STR("parse error: premature EOF at byte 4", PARSE("\xb0\x81\x01" "a"));
    EXPECT_EQ_STR("", PARSE_FLAGS("\x90", BSON_ALLOW_PARTIAL_VALUES) + 1);
    EXPECT_EQ_STR("parse error: invalid type at byte 0", PARSE("\x00"));
    EXPECT_EQ_STR("parse error: invalid type at byte 0", PARSE("\x11"));
    EXPECT_EQ_STR("parse error: invalid type at byte 0", PARSE("\x40"));
    EXPECT_EQ_STR("parse error: invalid type at byte 0", PARSE("\x43\x00\x00\x00"));
    EXPECT_EQ_STR("parse error: invalid type at byte 0", PARSE("\x62\x00\x00"));
    EXPECT_EQ_STR("parse error: invalid type at byte 1", PARSE("\x90\xd0"));
    EXPECT_EQ_STR("parse error: a key is only allowed inside a map, after a value at byte 0",
                  PARSE("\x81\x01" "a"));
    EXPECT_EQ_STR("parse error: a key is only allowed inside a map, after a value at byte 1",
                  PARSE("\x90\x81\x01" "a" "\xa0"));
    EXPECT_EQ_STR("parse error: a key is only allowed inside a map, after a value at byte 4",
                  PARSE("\xb0\x81\x01" "a" "\x81\x01" "b" "\xc0"));
    EXPECT_EQ_STR("parse error: invalid map key (must be a key or the map end) at byte 1",
                  PARSE("\xb0\x71\x01" "a" "\x10\xc0"));
    EXPECT_EQ_STR("parse error: map end found after a key, a value was expected at byte 4",
                  PARSE("\xb0\x81\x01" "a" "\xc0"));
    EXPECT_EQ_STR("parse error: map end found outside of a map at byte 1", PARSE("\x90\xc0"));
    EXPECT_EQ_STR("parse error: array end found outside of an array at byte 0", PARSE("\xa0"));
    EXPECT_EQ_STR("parse error: array end found outside of an array at byte 1",
                  PARSE("\xb0\xa0"));
    EXPECT_EQ_STR("parse error: trailing garbage at byte 1", PARSE("\x10\x10"));
    EXPECT_EQ_STR("parse error: trailing garbage at byte 2", PARSE("\x90\xa0\xa0"));
    EXPECT_EQ_STR("null,[],1", PARSE_FLAGS("\x10\x90\xa0\x41\x01", BSON_ALLOW_MULTIPLE_VALUES));
    EXPECT_EQ_STR("parse error: invalid bytes in UTF8 string at byte 4", PARSE("\x90\x71\x01\xff"));
    EXPECT_EQ_STR("[\"\xff\"]",
                  PARSE_FLAGS("\x90\x71\x01\xff\xa0", BSON_DONT_VALIDATE_STRINGS));
    return 0;
}

DEF_TEST(render)
{
    strbuf_t buf = STRBUF_CREATE;
    xson_render_t r = {0};
    xson_render_init(&r, &buf, XSON_RENDER_TYPE_BSON, 0);
    int status = xson_render_map_open(&r);
    status |= xson_render_key_string(&r, "a");
    status |= xson_render_array_open_size(&r, 2);
    status |= xson_render_integer(&r, 1);
    status |= xson_render_string(&r, "b");
    status |= xson_render_array_close(&r);
    status |= xson_render_key_iov(&r, (struct iovec[]){{"c", 1}, {"d", 1}}, 2);
    status |= xson_render_null(&r);
    /* the size of a map is the number of key value pairs */
    status |= xson_render_key_string(&r, "e");
    status |= xson_render_map_open_size(&r, 2);
    status |= xson_render_key_string(&r, "f");
    status |= xson_render_uinteger(&r, 200);
    status |= xson_render_key_string(&r, "g");
    status |= xson_render_float(&r, 1.5);
    status |= xson_render_map_close(&r);
    status |= xson_render_map_close(&r);
    EXPECT_EQ_INT(0, status);

    const char expect[] = "\xb0\x81\x01" "a" "\x91\x02\x41\x01\x71\x01" "b" "\xa0"
                          "\x81\x02" "cd" "\x10"
                          "\x81\x01" "e" "\xb1\x02\x81\x01" "f" "\x51\xc8"
                          "\x81\x01" "g" "\x64\x3f\xc0\x00\x00" "\xc0\xc0";
    EXPECT_EQ_INT(sizeof(expect) - 1, strbuf_len(&buf));
    EXPECT_EQ_INT(0, memcmp(expect, buf.ptr, sizeof(expect) - 1));
    EXPECT_EQ_STR("{\"a\":[1,\"b\"],\"cd\":null,\"e\":{\"f\":200,\"g\":1.5}}",
                  test_parse_callbacks(&test_callbacks, buf.ptr, strbuf_len(&buf), 0));

    /* everything that is rendered is parsed back */
    char str[300];
    memset(str, 'x', sizeof(str) - 1);
    str[sizeof(str) - 1] = '\0';

    strbuf_reset(&buf);
    xson_render_init(&r, &buf, XSON_RENDER_TYPE_BSON, 0);
    status = xson_render_array_open(&r);
    status |= xson_render_bool(&r, true);
    status |= xson_render_bool(&r, false);
    status |= xson_render_integer(&r, 0);
    status |= xson_render_integer(&r, 127);
    status |= xson_render_integer(&r, 128);
    status |= xson_render_integer(&r, -128);
    status |= xson_render_integer(&r, -129);
    status |= xson_render_integer(&r, 32767);
    status |= xson_render_integer(&r, 32768);
    status |= xson_render_integer(&r, -32768);
    status |= xson_render_integer(&r, -32769);
    status |= xson_render_integer(&r, INT32_MAX);
    status |= xson_render_integer(&r, (int64_t)INT32_MAX + 1);
    status |= xson_render_integer(&r, INT32_MIN);
    status |= xson_render_integer(&r, (int64_t)INT32_MIN - 1);
    status |= xson_render_integer(&r, INT64_MAX);
    status |= xson_render_integer(&r, INT64_MIN);
    status |= xson_render_uinteger(&r, 0);
    status |= xson_render_uinteger(&r, 255);
    status |= xson_render_uinteger(&r, 256);
    status |= xson_render_uinteger(&r, 65535);
    status |= xson_render_uinteger(&r, 65536);
    status |= xson_render_uinteger(&r, UINT32_MAX);
    status |= xson_render_uinteger(&r, (uint64_t)UINT32_MAX + 1);
    status |= xson_render_uinteger(&r, UINT64_MAX);
    status |= xson_render_float(&r, -2.25);
    status |= xson_render_double(&r, 1.5);
    status |= xson_render_double(&r, -0.1);
    status |= xson_render_string(&r, "");
    status |= xson_render_iov(&r, (struct iovec[]){{"e", 1}, {"fg", 2}}, 2);
    status |= xson_render_map_open_size(&r, 1);
    status |= xson_render_key_string(&r, str);
    status |= xson_render_string(&r, str);
    status |= xson_render_map_close(&r);
    status |= xson_render_array_close(&r);
    EXPECT_EQ_INT(0, status);

    char expect_json[1024];
    ssnprintf(expect_json, sizeof(expect_json),
              "[true,false,0,127,128,-128,-129,32767,32768,-32768,-32769,2147483647,2147483648,"
              "-2147483648,-2147483649,9223372036854775807,-9223372036854775808,"
              "0,255,256,65535,65536,4294967295,4294967296,18446744073709551615,-2.25,1.5,"
              "-0.10000000000000001,\"\",\"efg\",{\"%s\":\"%s\"}]", str, str);
    const char *expect_str = expect_json;
    EXPECT_EQ_STR(expect_str,
                  test_parse_callbacks(&test_callbacks, buf.ptr, strbuf_len(&buf), 0));

    /* the other formats also render the unsigned integers and the floats */
    strbuf_t sbuf = STRBUF_CREATE;
    xson_render_init(&r, &sbuf, XSON_RENDER_TYPE_JSON, 0);
    status = xson_render_array_open(&r);
    status |= xson_render_uinteger(&r, UINT64_MAX);
    status |= xson_render_float(&r, 1.5);
    status |= xson_render_array_close(&r);
    EXPECT_EQ_INT(0, status);
    EXPECT_EQ_STR("[18446744073709551615,1.5]", sbuf.ptr);

    /* the binary data is added after the content of the buffer, that is
     * always null terminated and grows when it is full */
    for (size_t prefix = 0; prefix < 600; prefix += 7) {
        strbuf_reset(&sbuf);
        strbuf_putxchar(&sbuf, 'x', prefix);
        xson_render_init(&r, &sbuf, XSON_RENDER_TYPE_BSON, 0);
        status = xson_render_array_open(&r);
        for (size_t i = 0; i < 100; i++) {
            status |= xson_render_uinteger(&r, i);
            EXPECT_EQ_INT(0, sbuf.ptr[strbuf_len(&sbuf)]);
            OK(strbuf_len(&sbuf) < sbuf.size);
        }
        status |= xson_render_array_close(&r);
        EXPECT_EQ_INT(0, status);
        EXPECT_EQ_INT(prefix + 202, strbuf_len(&sbuf));
        if (prefix > 0)
            EXPECT_EQ_INT('x', sbuf.ptr[prefix - 1]);
        EXPECT_EQ_INT(0x90, (unsigned char)sbuf.ptr[prefix]);
    }

    /* the strbuf_t can be used between the calls to the render */
    strbuf_reset(&sbuf);
    xson_render_init(&r, &sbuf, XSON_RENDER_TYPE_BSON, 0);
    status = xson_render_null(&r);
    xson_render_reset(&r, "--");
    status |= xson_render_bool(&r, true);
    EXPECT_EQ_INT(0, status);
    EXPECT_EQ_INT(4, strbuf_len(&sbuf));
    EXPECT_EQ_INT(0, memcmp("\x10--\x30", sbuf.ptr, 5));

    /* a fixed buffer keeps the elements that fit */
    char fixed[8];
    strbuf_t fbuf = STRBUF_CREATE_STATIC(fixed);
    xson_render_init(&r, &fbuf, XSON_RENDER_TYPE_BSON, 0);
    EXPECT_EQ_INT(0, xson_render_array_open(&r));
    EXPECT_EQ_INT(0, xson_render_string(&r, "abc"));
    OK(xson_render_string(&r, "def") != XSON_RENDER_STATUS_OK);
    EXPECT_EQ_INT(6, strbuf_len(&fbuf));
    EXPECT_EQ_INT(0, memcmp("\x90\x71\x03" "abc", fixed, 7));

    strbuf_destroy(&sbuf);
    strbuf_destroy(&buf);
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
    const unsigned char input[] = "\xb0\x81\x01" "a" "\x90\x41\x01\x71\x01" "b" "\xa0\xc0";
    size_t len = sizeof(input) - 1;
    bson_parser_t handle;
    bson_parser_init(&handle, 0, NULL, NULL);
    EXPECT_EQ_INT(JSON_STATUS_OK, bson_parser_parse(&handle, input, len));
    EXPECT_EQ_INT(len, bson_parser_get_bytes_consumed(&handle));
    EXPECT_EQ_INT(JSON_STATUS_OK, bson_parser_complete(&handle));
    EXPECT_EQ_INT(JSON_STATUS_OK, bson_parser_complete(&handle));
    bson_parser_free(&handle);

    /* the parser can stop after the first value */
    const unsigned char garbage[] = "\x90\x10\xa0\xff\xff";
    bson_parser_init(&handle, BSON_ALLOW_TRAILING_GARBAGE, NULL, NULL);
    EXPECT_EQ_INT(JSON_STATUS_OK, bson_parser_parse(&handle, garbage, sizeof(garbage) - 1));
    EXPECT_EQ_INT(3, bson_parser_get_bytes_consumed(&handle));
    EXPECT_EQ_INT(JSON_STATUS_OK, bson_parser_complete(&handle));
    bson_parser_free(&handle);

    /* the error message shows where the error is */
    const unsigned char invalid[] = "\x90\x41\x01\x99\x10\xa0";
    bson_parser_init(&handle, 0, NULL, NULL);
    EXPECT_EQ_INT(JSON_STATUS_OK, bson_parser_parse(&handle, (const unsigned char *)"\xb0", 1));
    EXPECT_EQ_INT(JSON_STATUS_OK,
                  bson_parser_parse(&handle, (const unsigned char *)"\x81\x01" "a", 3));
    EXPECT_EQ_INT(JSON_STATUS_ERROR, bson_parser_parse(&handle, invalid, sizeof(invalid) - 1));
    EXPECT_EQ_INT(JSON_STATUS_ERROR, bson_parser_complete(&handle));
    EXPECT_EQ_INT(3, bson_parser_get_bytes_consumed(&handle));
    unsigned char *errmsg = bson_parser_get_error(&handle, 1, invalid, sizeof(invalid) - 1);
    EXPECT_EQ_STR("parse error: invalid type at byte 7\n"
                  " 90  41  01 [99] 10  a0 \n", (char *)errmsg);
    bson_parser_free_error(errmsg);
    bson_parser_free(&handle);

    /* a callback can cancel the parse */
    xson_callbacks_t callbacks = {.xson_string = test_cancel};
    bson_parser_init(&handle, 0, &callbacks, NULL);
    EXPECT_EQ_INT(JSON_STATUS_CLIENT_CANCELED, bson_parser_parse(&handle, input, len));
    errmsg = bson_parser_get_error(&handle, 0, NULL, 0);
    EXPECT_EQ_STR("parse error: client cancelled parse via callback return value at byte 10\n",
                  (char *)errmsg);
    bson_parser_free_error(errmsg);
    bson_parser_free(&handle);

    return 0;
}

int main(void)
{
    RUN_TEST(bson_scalar);
    RUN_TEST(bson_number);
    RUN_TEST(bson_array);
    RUN_TEST(bson_map);
    RUN_TEST(errors);
    RUN_TEST(render);
    RUN_TEST(api);

    END_TEST;
}
