// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2025 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/common.h"
#include "libutils/strbuf.h"
#include "libmetric/metric.h"
#include "libmetric/parser.h"
#include "libtest/testing.h"

static metric_family_t *g_fams;
static size_t g_fams_num = 0;

static int dispatch_metric_family(metric_family_t *fam,
                                  __attribute__((unused)) plugin_filter_t *filter,
                                  __attribute__((unused)) cdtime_t time)
{
    char *dup_name = strdup(fam->name);
    if (dup_name == NULL)
        return -1;

    metric_family_t *tmp = realloc(g_fams, sizeof(*tmp)*(g_fams_num +1));
    if (tmp == NULL) {
        free(dup_name);
        return -1;
    }

    g_fams = tmp;
    g_fams[g_fams_num].name = dup_name;
    g_fams[g_fams_num].help = NULL;
    g_fams[g_fams_num].unit = NULL;
    g_fams[g_fams_num].type = fam->type;
    g_fams[g_fams_num].metric = fam->metric;
    fam->metric = (metric_list_t){0};
    g_fams_num++;

    return 0;
}

DEF_TEST(metric_parser)
{
    struct {
        char *input;
        size_t num;
        metric_family_t *fams;
    } cases[] = {
        {
            .input = "a 100",
            .num = 1,
            .fams = (metric_family_t []) {
                {
                    .name = "a",
                    .type = METRIC_TYPE_UNKNOWN,
                    .metric = (metric_list_t) {
                        .num = 1,
                        .ptr = (metric_t []) {
                            {
                                .value = {
                                    .unknown.type = UNKNOWN_FLOAT64,
                                    .unknown.float64 = 100
                                },
                            },
                        },
                    },
                },
            },
        },
        {
            .input = "# TYPE a counter\n"
                     "# HELP a help\n"
                     "a 1",
            .num = 1,
            .fams = (metric_family_t []) {
                {
                    .name = "a",
                    .type = METRIC_TYPE_COUNTER,
                    .metric = (metric_list_t) {
                        .num = 1,
                        .ptr = (metric_t []) {
                            {
                                .value = {
                                    .counter.type = COUNTER_UINT64,
                                    .counter.uint64 = 1
                                },
                            },
                        },
                    },
                },
            },
        },
        {
            .input = "# TYPE a gauge\n"
                     "# HELP a help\n"
                     "a 3.14",
            .num = 1,
            .fams = (metric_family_t []) {
                {
                    .name = "a",
                    .type = METRIC_TYPE_GAUGE,
                    .metric = (metric_list_t) {
                        .num = 1,
                        .ptr = (metric_t []) {
                            {
                                .value = {
                                    .gauge.type = GAUGE_FLOAT64,
                                    .gauge.float64 = 3.14
                                },
                            },
                        },
                    },
                },
            },
        },
        {
            .input = "# TYPE bc counter\n"
                     "# HELP bc help\n"
                     "bc{type=\"a\"} 1\n"
                     "bc{type=\"b\"} 2\n"
                     "bc{type=\"c\"} 3",
            .num = 1,
            .fams = (metric_family_t []) {
                {
                    .name = "bc",
                    .type = METRIC_TYPE_COUNTER,
                    .metric = (metric_list_t) {
                        .num = 3,
                        .ptr = (metric_t []) {
                            {
                                .label = {
                                    .num = 1,
                                    .ptr = (label_pair_t []) {
                                        {
                                            .name = "type",
                                            .value = "a"
                                        },
                                    },
                                },
                                .value = {
                                    .counter.type = COUNTER_UINT64,
                                    .counter.uint64 = 1
                                },
                            },
                            {
                                .label = {
                                    .num = 1,
                                    .ptr = (label_pair_t []) {
                                        {
                                            .name = "type",
                                            .value = "b"
                                        },
                                    },
                                },
                                .value = {
                                    .counter.type = COUNTER_UINT64,
                                    .counter.uint64 = 2
                                },
                            },
                            {
                                .label = {
                                    .num = 1,
                                    .ptr = (label_pair_t []) {
                                        {
                                            .name = "type",
                                            .value = "c"
                                        },
                                    },
                                },
                                .value = {
                                    .counter.type = COUNTER_UINT64,
                                    .counter.uint64 = 3
                                },
                            },
                        },
                    },
                },
            },
        },
        {
            .input = "# TYPE a gauge\n"
                     "# HELP a help\n"
                     "a 3.14\n"
                     "# TYPE b counter\n"
                     "# HELP b help\n"
                     "b 3.14",
            .num = 2,
            .fams = (metric_family_t []) {
                {
                    .name = "a",
                    .type = METRIC_TYPE_GAUGE,
                    .metric = (metric_list_t) {
                        .num = 1,
                        .ptr = (metric_t []) {
                            {
                                .value = {
                                    .gauge.type = GAUGE_FLOAT64,
                                    .gauge.float64 = 3.14
                                },
                            },
                        },
                    },
                },
                {
                    .name = "b",
                    .type = METRIC_TYPE_COUNTER,
                    .metric = (metric_list_t) {
                        .num = 1,
                        .ptr = (metric_t []) {
                            {
                                .value = {
                                    .counter.type = COUNTER_FLOAT64,
                                    .counter.float64 = 3.14
                                },
                            },
                        },
                    },
                },
            },
        },
        {
            .input = "# TYPE a counter\n"
                     "# HELP a help\n"
                     "a{ too = \"low\" } 1\n"
                     "a\t{\t\ttoo\t=\t\t\"high\"\t}\t2\t\n"
                     "a\t {\t too\t =\t \"bad\" \t} \t 3 ",
            .num = 1,
            .fams = (metric_family_t []) {
                {
                    .name = "a",
                    .type = METRIC_TYPE_COUNTER,
                    .metric = (metric_list_t) {
                        .num = 3,
                        .ptr = (metric_t []) {
                            {
                                .label = {
                                    .num = 1,
                                    .ptr = (label_pair_t []) {
                                        {
                                            .name = "too",
                                            .value = "low"
                                        },
                                    },
                                },
                                .value = {
                                    .counter.type = COUNTER_UINT64,
                                    .counter.uint64 = 1
                                },
                            },
                            {
                                .label = {
                                    .num = 1,
                                    .ptr = (label_pair_t []) {
                                        {
                                            .name = "too",
                                            .value = "high"
                                        },
                                    },
                                },
                                .value = {
                                    .counter.type = COUNTER_UINT64,
                                    .counter.uint64 = 2
                                },
                            },
                            {
                                .label = {
                                    .num = 1,
                                    .ptr = (label_pair_t []) {
                                        {
                                            .name = "too",
                                            .value = "bad"
                                        },
                                    },
                                },
                                .value = {
                                    .counter.type = COUNTER_UINT64,
                                    .counter.uint64 = 3
                                },
                            },
                        },
                    },
                },
            },
        },
    };

    for (size_t i = 0; i < (sizeof(cases) / sizeof(cases[0])); i++) {
        metric_parser_t *mp = metric_parser_alloc(NULL, NULL);

        int status =  metric_parse_buffer(mp, cases[i].input, strlen(cases[i].input));
        status |= metric_parse_buffer(mp, NULL, 0);

        EXPECT_EQ_INT(0, status);

        metric_parser_dispatch(mp, dispatch_metric_family, NULL, 0);

        EXPECT_EQ_FAM_LIST(cases[i].fams, cases[i].num, g_fams, g_fams_num);

        metric_parser_free(mp);

        for (size_t j = 0; j < g_fams_num; j++) {
            free(g_fams[j].name);
            metric_family_metric_reset(&g_fams[j]);
        }

        sfree(&g_fams);
        g_fams_num = 0;
    }

    return 0;
}

static void test_reset(void)
{
    for (size_t i = 0; i < g_fams_num; i++) {
        free(g_fams[i].name);
        metric_family_metric_reset(&g_fams[i]);
    }

    sfree(&g_fams);
    g_fams_num = 0;
}

/* Parse a text: its families are left in g_fams. Returns if it is right. */
static int test_parse(const char *input)
{
    test_reset();

    metric_parser_t *mp = metric_parser_alloc(NULL, NULL);
    char *buffer = strdup(input);
    if ((mp == NULL) || (buffer == NULL)) {
        metric_parser_free(mp);
        free(buffer);
        return -1;
    }

    int status = metric_parse_buffer(mp, buffer, strlen(buffer));
    status |= metric_parse_buffer(mp, NULL, 0);
    metric_parser_dispatch(mp, dispatch_metric_family, NULL, 0);

    metric_parser_free(mp);
    free(buffer);

    return status;
}

/* The counts can be written as floats */
DEF_TEST(metric_parser_counts)
{
    struct {
        const char *number;
        int status;
        uint64_t count;
    } cases[] = {
        { "0",                         0, 0                       },
        { "26",                        0, 26                      },
        { "+26",                       0, 26                      },
        { "26.0",                      0, 26                      },
        { "1e+06",                     0, 1000000                 },
        { "1.234567e+06",              0, 1234567                 },
        { "2.5E7",                     0, 25000000                },
        { "9007199254740993",          0, 9007199254740993ULL     },
        { "18446744073709551615",      0, 18446744073709551615ULL },
        { "18446744073709551616",     -1, 0                       },
        { "1e+20",                    -1, 0                       },
        { "-1",                       -1, 0                       },
        { "-1.5",                     -1, 0                       },
        { "NaN",                      -1, 0                       },
        { "+Inf",                     -1, 0                       },
    };

    for (size_t i = 0; i < (sizeof(cases) / sizeof(cases[0])); i++) {
        char input[256];

        snprintf(input, sizeof(input), "# TYPE s summary\ns_count %s\n", cases[i].number);
        EXPECT_EQ_INT(cases[i].status, test_parse(input));
        EXPECT_EQ_UINT64(1, g_fams_num);
        EXPECT_EQ_UINT64(cases[i].status == 0 ? 1 : 0, g_fams[0].metric.num);
        if (cases[i].status == 0)
            EXPECT_EQ_UINT64(cases[i].count, g_fams[0].metric.ptr[0].value.summary->count);

        snprintf(input, sizeof(input), "# TYPE h histogram\nh_bucket{le=\"1\"} %s\n",
                 cases[i].number);
        EXPECT_EQ_INT(cases[i].status, test_parse(input));
        EXPECT_EQ_UINT64(1, g_fams_num);
        EXPECT_EQ_UINT64(cases[i].status == 0 ? 1 : 0, g_fams[0].metric.num);
        if (cases[i].status == 0) {
            histogram_t *histogram = g_fams[0].metric.ptr[0].value.histogram;
            EXPECT_EQ_UINT64(2, histogram->num);
            EXPECT_EQ_DOUBLE(1, histogram->buckets[1].maximum);
            EXPECT_EQ_UINT64(cases[i].count, histogram->buckets[1].counter);
        }
    }

    test_reset();

    return 0;
}

/* A counter that is not an integer without sign is a float */
DEF_TEST(metric_parser_counter)
{
    struct {
        const char *number;
        counter_t counter;
    } cases[] = {
        { "5",                    { .type = COUNTER_UINT64,  .uint64 = 5 } },
        { "+5",                   { .type = COUNTER_UINT64,  .uint64 = 5 } },
        { "18446744073709551615", { .type = COUNTER_UINT64,  .uint64 = 18446744073709551615ULL } },
        { "18446744073709551616", { .type = COUNTER_FLOAT64, .float64 = 18446744073709551616.0 } },
        { "-5",                   { .type = COUNTER_FLOAT64, .float64 = -5 } },
        { "1.234567e+06",         { .type = COUNTER_FLOAT64, .float64 = 1234567 } },
    };

    for (size_t i = 0; i < (sizeof(cases) / sizeof(cases[0])); i++) {
        char input[256];

        snprintf(input, sizeof(input), "# TYPE c counter\nc_total %s\n", cases[i].number);
        EXPECT_EQ_INT(0, test_parse(input));
        EXPECT_EQ_UINT64(1, g_fams_num);
        EXPECT_EQ_UINT64(1, g_fams[0].metric.num);

        counter_t counter = g_fams[0].metric.ptr[0].value.counter;
        EXPECT_EQ_INT(cases[i].counter.type, counter.type);
        if (counter.type == COUNTER_UINT64) {
            EXPECT_EQ_UINT64(cases[i].counter.uint64, counter.uint64);
        } else {
            EXPECT_EQ_DOUBLE(cases[i].counter.float64, counter.float64);
        }
    }

    test_reset();

    return 0;
}

/* The buckets, the quantiles and the states are sorted, in any order that
 * they come */
DEF_TEST(metric_parser_sorted)
{
    enum { NUM = 101 };
    static const size_t steps[] = {1, NUM - 1, 37};

    for (size_t s = 0; s < (sizeof(steps) / sizeof(steps[0])); s++) {
        strbuf_t buf = STRBUF_CREATE;

        strbuf_printf(&buf, "# TYPE h histogram\nh_bucket{le=\"+Inf\"} 1000\n");
        for (size_t i = 0; i < NUM; i++) {
            size_t n = (i * steps[s]) % NUM;
            strbuf_printf(&buf, "h_bucket{le=\"%zu\"} %zu\n", n, n + 1);
        }
        EXPECT_EQ_INT(0, test_parse(buf.ptr));
        EXPECT_EQ_UINT64(1, g_fams_num);
        EXPECT_EQ_UINT64(1, g_fams[0].metric.num);
        histogram_t *histogram = g_fams[0].metric.ptr[0].value.histogram;
        EXPECT_EQ_UINT64(NUM + 1, histogram->num);
        EXPECT_EQ_UINT64(1000, histogram->buckets[0].counter);
        size_t wrong = 0;
        for (size_t i = 0; i < NUM; i++) {
            histogram_bucket_t *bucket = &histogram->buckets[NUM - i];
            if ((bucket->maximum != (double)i) || (bucket->counter != (i + 1)))
                wrong++;
        }
        EXPECT_EQ_UINT64(0, wrong);

        strbuf_reset(&buf);
        strbuf_printf(&buf, "# TYPE s summary\n");
        for (size_t i = 0; i < NUM; i++) {
            size_t n = (i * steps[s]) % NUM;
            strbuf_printf(&buf, "s{quantile=\"%zu\"} %zu\n", n, n + 1);
        }
        EXPECT_EQ_INT(0, test_parse(buf.ptr));
        EXPECT_EQ_UINT64(1, g_fams_num);
        EXPECT_EQ_UINT64(1, g_fams[0].metric.num);
        summary_t *summary = g_fams[0].metric.ptr[0].value.summary;
        EXPECT_EQ_UINT64(NUM, summary->num);
        wrong = 0;
        for (size_t i = 0; i < NUM; i++) {
            if ((summary->quantiles[i].quantile != (double)i) ||
                (summary->quantiles[i].value != (double)(i + 1)))
                wrong++;
        }
        EXPECT_EQ_UINT64(0, wrong);

        /* every state comes twice: the last one is the one that is left */
        strbuf_reset(&buf);
        strbuf_printf(&buf, "# TYPE e stateset\n");
        for (size_t i = 0; i < (2 * NUM); i++) {
            size_t n = (i * steps[s]) % NUM;
            strbuf_printf(&buf, "e{e=\"%03zu\"} %d\n", n, i < NUM ? (n % 2) == 0 : (n % 2) != 0);
        }
        EXPECT_EQ_INT(0, test_parse(buf.ptr));
        EXPECT_EQ_UINT64(1, g_fams_num);
        EXPECT_EQ_UINT64(1, g_fams[0].metric.num);
        state_set_t set = g_fams[0].metric.ptr[0].value.state_set;
        EXPECT_EQ_UINT64(NUM, set.num);
        wrong = 0;
        for (size_t i = 0; i < NUM; i++) {
            char name[32];
            snprintf(name, sizeof(name), "%03zu", i);
            if ((strcmp(set.ptr[i].name, name) != 0) || (set.ptr[i].enabled != ((i % 2) != 0)))
                wrong++;
        }
        EXPECT_EQ_UINT64(0, wrong);

        strbuf_destroy(&buf);
    }

    test_reset();

    return 0;
}

int main(void)
{
    RUN_TEST(metric_parser);
    RUN_TEST(metric_parser_counts);
    RUN_TEST(metric_parser_counter);
    RUN_TEST(metric_parser_sorted);

    END_TEST;
}
