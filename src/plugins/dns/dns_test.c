// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* The responses are passed directly to the callback of the queries. */
#include "dns.c"

#include "libtest/testing.h"

/* web.test: CNAME a.test, and two addresses of a.test. */
static unsigned char response_web[] = {
    0x12, 0x34, 0x85, 0x80, 0x00, 0x01, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00,
    3, 'w', 'e', 'b', 4, 't', 'e', 's', 't', 0, 0x00, 0x01, 0x00, 0x01,
    0xc0, 12, 0x00, 0x05, 0x00, 0x01, 0x00, 0x00, 0x02, 0x58, 0x00, 0x08,
    1, 'a', 4, 't', 'e', 's', 't', 0,
    1, 'a', 4, 't', 'e', 's', 't', 0, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x3c, 0x00, 0x04,
    192, 0, 2, 7,
    1, 'a', 4, 't', 'e', 's', 't', 0, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x03, 0x84, 0x00, 0x04,
    192, 0, 2, 1,
};

/* mail.test: two mail servers. */
static unsigned char response_mail[] = {
    0x12, 0x34, 0x85, 0x80, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00,
    4, 'm', 'a', 'i', 'l', 4, 't', 'e', 's', 't', 0, 0x00, 0x0f, 0x00, 0x01,
    0xc0, 12, 0x00, 0x0f, 0x00, 0x01, 0x00, 0x00, 0x01, 0x90, 0x00, 0x07,
    0x00, 10, 2, 'm', '1', 0xc0, 17,
    0xc0, 12, 0x00, 0x0f, 0x00, 0x01, 0x00, 0x00, 0x01, 0x90, 0x00, 0x07,
    0x00, 20, 2, 'm', '2', 0xc0, 17,
};

/* No such name. */
static unsigned char response_empty[] = {
    0x12, 0x34, 0x85, 0x83, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    2, 'n', 'o', 4, 't', 'e', 's', 't', 0, 0x00, 0x01, 0x00, 0x01,
};

/* Response with EDNS: the upper bits of the code are in the OPT record. */
static unsigned char response_edns[] = {
    0x12, 0x34, 0x81, 0xb0, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
    1, 'n', 0, 0x00, 0x01, 0x00, 0x01,
    0, 0x00, 0x29, 0x04, 0xd0, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
};

/* Returns the value of the metric, -1 if it is not submitted or the
 * configuration is not valid. */
static int query_metric(int fam_id, const char *expr, int ares_status,
                        unsigned char *response, int response_len)
{
    char config[1024];
    ssnprintf(config, sizeof(config), "query \"name\" {\n    validate \"%s\"\n}\n", expr);
    config_item_t *ci = config_parse_buffer(config, strlen(config));
    if (ci == NULL)
        return -1;

    dns_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (ctx == NULL) {
        config_free(ci);
        return -1;
    }
    memcpy(ctx->fams, fams, sizeof(fams));

    int result = -1;
    int status = dns_config_query(&ci->children[0], ctx);
    if (status == 0) {
        dns_callback(ctx->queries[0], ares_status, 0, response, response_len);
        metric_family_t *fam = &ctx->fams[fam_id];
        if (fam->metric.num == 1)
            result = (int)fam->metric.ptr[0].value.gauge.float64;
    }

    for (size_t i = 0; i < FAM_DNS_MAX; i++)
        metric_family_metric_reset(&ctx->fams[i]);
    dns_free(ctx);
    config_free(ci);

    return result;
}

static int validate(const char *expr, unsigned char *response, int response_len)
{
    return query_metric(FAM_DNS_QUERY_VALIDATION, expr, ARES_SUCCESS, response, response_len);
}

typedef struct {
    char *expr;
    int want;
} test_t;

static int check(const test_t *tests, size_t tests_num, unsigned char *response, int response_len)
{
    for (size_t i = 0; i < tests_num; i++)
        EXPECT_EQ_INT_STR(tests[i].want, validate(tests[i].expr, response, response_len),
                          tests[i].expr);
    return 0;
}

DEF_TEST(web)
{
    static const test_t tests[] = {
        {"any(response.answer, r => r.a.address == '192.0.2.1')", 1},
        {"any(response.answer, r => r.a.address == '192.0.2.9')", 0},
        {"!any(response.answer, r => r.a.address == '192.0.2.9')", 1},
        {"all(response.answer, r => startswith(r.a.address, '192.0.2.'))", 1},
        {"all(response.answer, r => r.a.address in ['192.0.2.1', '192.0.2.7'])", 1},
        {"all(response.answer, r => r.a.address in ['192.0.2.1'])", 0},
        {"all(response.answer, r => r.type in [CNAME, A])", 1},
        {"all(response.answer, r => r.ttl >= 300)", 0},
        {"all(response.answer, r => incidr(r.a.address, '192.0.2.0/29'))", 1},
        {"all(response.answer, r => incidr(r.a.address, '192.0.2.0/30'))", 0},
        {"response.answer[0].cname.name.length == 6", 1},
        {"max(response.answer, r => r.ttl) == 900", 1},
        {"min(response.answer, r => r.ttl) == 60", 1},
        {"avg(filter(response.answer, r => r.type == A), r => r.ttl) == 480", 1},
        {"filter(response.answer, r => r.type == A)[0].a.address == '192.0.2.7'", 1},
        {"filter(response.answer, r => r.type == MX)[0].ttl > 0", 0},
        {"response.answer[0].cname.name == 'a.test'", 1},
        {"defined(response.answer[0].cname) && !defined(response.answer[0].a)", 1},
        {"response.answer[0].name", 1},
        {"response.answer[9].ttl", 0},
        {"response.answer[9].ttl != 1", 0},
        {"!(response.answer[9].ttl == 1)", 0},
        {"response.answer[9].ttl ?? 5 == 5", 1},
        {"response.id == 0x1234 && response.rcode == NOERROR && response.opcode == QUERY", 1},
        {"response.flags.qr && response.flags.aa && response.flags.rd && response.flags.ra", 1},
        {"response.flags.tc", 0},
        {"response.question.length == 1 && response.question[0].name == 'web.test'", 1},
        {"response.question[0].type == A && response.question[0].class == IN", 1},
        {"response.authority.length + response.additional.length == 0", 1},
        {"response.rtime >= 0", 1},
    };
    return check(tests, STATIC_ARRAY_SIZE(tests), response_web, sizeof(response_web));
}

DEF_TEST(mail)
{
    static const test_t tests[] = {
        {"count(response.answer, r => r.type == MX) >= 2", 1},
        {"any(response.answer, r => iequals(r.mx.mailserver, 'M2.TEST') && r.mx.priority == 20)",
         1},
        {"avg(response.answer, r => r.ttl) > 5m", 1},
        {"sum(response.answer, r => r.mx.priority) == 30", 1},
        {"any(response.answer, r => defined(r.a))", 0},
    };
    return check(tests, STATIC_ARRAY_SIZE(tests), response_mail, sizeof(response_mail));
}

DEF_TEST(empty)
{
    static const test_t tests[] = {
        {"response.rcode == NXDOMAIN", 1},
        {"response.answer.length == 0", 1},
        {"all(response.answer, r => r.ttl > 60)", 0},
        {"!all(response.answer, r => r.ttl > 60)", 0},
        {"response.answer.length == 0 || all(response.answer, r => r.ttl > 60)", 1},
    };
    return check(tests, STATIC_ARRAY_SIZE(tests), response_empty, sizeof(response_empty));
}

DEF_TEST(edns)
{
    static const test_t badvers[] = {
        {"response.rcode == BADVERS && response.rcode == 16", 1},
        {"response.rcode == NOERROR", 0},
        {"response.additional[0].type == OPT", 1},
        {"filter(response.additional, r => r.type != OPT).length == 0", 1},
        {"response.flags.ad && response.flags.cd", 1},
    };
    int status = check(badvers, STATIC_ARRAY_SIZE(badvers), response_edns, sizeof(response_edns));
    if (status != 0)
        return status;
    EXPECT_EQ_INT(0, query_metric(FAM_DNS_QUERY_SUCCESS, "true", ARES_SUCCESS,
                                  response_edns, sizeof(response_edns)));

    unsigned char response[sizeof(response_edns)];
    memcpy(response, response_edns, sizeof(response));
    response[3] = 0x87;
    EXPECT_EQ_INT(1, validate("response.rcode == BADCOOKIE", response, sizeof(response)));

    /* Without extended code. */
    response[3] = 0x80;
    response[24] = 0;
    EXPECT_EQ_INT(1, validate("response.rcode == NOERROR && !response.flags.ad",
                              response, sizeof(response)));
    EXPECT_EQ_INT(1, query_metric(FAM_DNS_QUERY_SUCCESS, "true", ARES_SUCCESS,
                                  response, sizeof(response)));
    return 0;
}

/* Only the status is known. */
DEF_TEST(status)
{
    static const struct {
        int status;
        char *expr;
        int success;
        int validation;
    } tests[] = {
        {ARES_ENODATA, "response.rcode == NOERROR", 1, 1},
        {ARES_ENODATA, "response.answer.length == 0", 1, 1},
        {ARES_ENOTFOUND, "response.rcode == NXDOMAIN", 0, 1},
        {ARES_ENOTFOUND, "any(response.answer, r => r.type == A)", 0, 0},
        {ARES_ESERVFAIL, "response.rcode == SERVFAIL", 0, 1},
        {ARES_ENOTFOUND, "defined(response.flags.aa) || defined(response.id)", 0, 0},
        {ARES_ENOTFOUND, "!response.flags.aa", 0, 0},
        {ARES_ENOTFOUND, "defined(response.authority.length)", 0, 0},
        {ARES_ETIMEOUT, "true", 0, 0},
        {ARES_ECONNREFUSED, "true", 0, 0},
    };

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(tests); i++) {
        EXPECT_EQ_INT_STR(tests[i].success,
                          query_metric(FAM_DNS_QUERY_SUCCESS, tests[i].expr, tests[i].status,
                                       NULL, 0), tests[i].expr);
        EXPECT_EQ_INT_STR(tests[i].validation,
                          query_metric(FAM_DNS_QUERY_VALIDATION, tests[i].expr, tests[i].status,
                                       NULL, 0), tests[i].expr);
    }
    return 0;
}

DEF_TEST(invalid)
{
    static const test_t tests[] = {
        {"respnse.rcode == 0", -1},
        {"response.anwser.length > 0", -1},
        {"any(response.answer, r => r.a.adress == '192.0.2.1')", -1},
        {"any(response.answer, r => r.address == '192.0.2.1')", -1},
        {"response.answer.ttl > 1", -1},
        {"response.rcode ==", -1},
        {"any(response.answer, r => r.type == 'A')", -1},
        {"any(response.answer, r => r.type in ['A', 'AAAA'])", -1},
        {"response.rcode == 'NOERROR'", -1},
        {"filter(response.answer, r => r.ttl < 60)", -1},
        {"response.answer", -1},
    };
    return check(tests, STATIC_ARRAY_SIZE(tests), response_web, sizeof(response_web));
}

/* The getters of all the types of records. */
DEF_TEST(properties)
{
    static const struct {
        int type;
        char *name;
    } types[] = {
        {T_CNAME, "cname.name"}, {T_MB, "mb.name"}, {T_MD, "md.name"}, {T_MF, "mf.name"},
        {T_MG, "mg.name"}, {T_MR, "mr.name"}, {T_NS, "ns.name"}, {T_PTR, "ptr.name"},
        {T_HINFO, "hinfo.hardware"}, {T_HINFO, "hinfo.os"}, {T_MINFO, "minfo.mailbox"},
        {T_MINFO, "minfo.error_mailbox"}, {T_MX, "mx.priority"}, {T_MX, "mx.mailserver"},
        {T_SOA, "soa.master"}, {T_SOA, "soa.responsible"}, {T_SOA, "soa.serial"},
        {T_SOA, "soa.refresh_interval"}, {T_SOA, "soa.retry_interval"}, {T_SOA, "soa.expire"},
        {T_SOA, "soa.negative_caching_ttl"}, {T_TXT, "txt.data"}, {T_CAA, "caa.flags"},
        {T_CAA, "caa.tag"}, {T_CAA, "caa.value"}, {T_A, "a.address"}, {T_AAAA, "aaaa.address"},
        {T_SRV, "srv.priority"}, {T_SRV, "srv.weight"}, {T_SRV, "srv.port"},
        {T_SRV, "srv.target"}, {T_URI, "uri.priority"}, {T_URI, "uri.weight"},
        {T_URI, "uri.target"}, {T_NAPTR, "naptr.order"}, {T_NAPTR, "naptr.preference"},
        {T_NAPTR, "naptr.flags"}, {T_NAPTR, "naptr.service"}, {T_NAPTR, "naptr.regex"},
        {T_NAPTR, "naptr.replacement"},
    };

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(types); i++) {
        dns_rr_t rr = {0};
        expr_ctx_t *ctx = expr_ctx_alloc();
        CHECK_NOT_NULL(ctx);
        CHECK_ZERO(expr_set_object(ctx, "rr", &dns_expr_rr_class, &rr));

        /* The strings are NULL: check only the object of the data. */
        char str[256];
        ssnprintf(str, sizeof(str), "defined(rr.%.*s) && !(defined(rr.%s) && false)",
                  (int)strcspn(types[i].name, "."), types[i].name, types[i].name);
        char errbuf[256] = "";
        expr_t *expr = expr_compile(ctx, str, errbuf, sizeof(errbuf));
        EXPECT_EQ_STR("", errbuf);

        EXPECT_EQ_INT_STR(false, expr_value_to_bool(expr_eval(expr)), str);
        rr.type = types[i].type;
        EXPECT_EQ_INT_STR(true, expr_value_to_bool(expr_eval(expr)), str);

        expr_free(expr);
        expr_ctx_free(ctx);
    }
    return 0;
}

int main(void)
{
    RUN_TEST(web);
    RUN_TEST(mail);
    RUN_TEST(empty);
    RUN_TEST(edns);
    RUN_TEST(status);
    RUN_TEST(invalid);
    RUN_TEST(properties);

    END_TEST;
}
