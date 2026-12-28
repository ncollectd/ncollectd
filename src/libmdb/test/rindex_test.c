// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/index.h"
#include "libmdb/rindex.h"
#include "libmdb/storage.h"
#include "libmdb/test/sweep.h"
#include "libmql/mql.h"
#include "libmql/node.h"
#include "libmql/util.h"
#include "libtest/testing.h"

#define MAX_SERIES 4096

static uint64_t rnd_state = 0x9e3779b97f4a7c15ULL;

static uint64_t rnd(void)
{
    rnd_state ^= rnd_state << 13;
    rnd_state ^= rnd_state >> 7;
    rnd_state ^= rnd_state << 17;
    return rnd_state;
}

/* Some series in the index of the series and in the reverse index. The ID
 * of a series is its place in the fixture plus one: the ones that were
 * removed keep their place. */
typedef struct {
    mdb_strpool_t *strpool;
    mdb_strpool_t *rpool; /* the pool of the reverse index: the same one, or its own */
    mdb_storage_ctx_t storage;
    mdb_index_t index;
    mdb_rindex_t rindex;
    size_t num;
    mdb_index_metric_t *series[MAX_SERIES];
} fixture_t;

/* With own_pool the reverse index has a pool of strings that is not the one
 * of the index of the series: their strings are not the same pointers. */
static int fixture_init_pools(fixture_t *fx, bool own_pool)
{
    memset(fx, 0, sizeof(*fx));

    fx->strpool = mdb_strpool_alloc(64);
    if (fx->strpool == NULL)
        return -1;

    fx->rpool = own_pool ? mdb_strpool_alloc(64) : fx->strpool;
    if (fx->rpool == NULL)
        return -1;

    fx->storage = (mdb_storage_ctx_t){.type = STORAGE_TYPE_MEMORY, .mem.length = 64};
    if ((mdb_storage_init(&fx->storage, fx->strpool) != 0) ||
        (mdb_index_init(&fx->index, fx->strpool) != 0) ||
        (mdb_rindex_init(&fx->rindex, fx->rpool) != 0))
        return -1;

    return 0;
}

static int fixture_init(fixture_t *fx)
{
    return fixture_init_pools(fx, false);
}

static void fixture_destroy(fixture_t *fx)
{
    mdb_rindex_destroy(&fx->rindex);
    mdb_index_destroy(&fx->index, &fx->storage);
    mdb_storage_destroy(&fx->storage);
    if (fx->rpool != fx->strpool)
        mdb_strpool_free(fx->rpool);
    mdb_strpool_free(fx->strpool);
}

static int fixture_add(fixture_t *fx, const char *metric, const label_set_t *labels)
{
    if (fx->num >= MAX_SERIES)
        return -1;

    mdb_index_metric_t *m = mdb_index_insert(&fx->index, metric, labels);
    if (m == NULL)
        return -1;

    if ((m->id != (fx->num + 1)) || (mdb_rindex_insert(&fx->rindex, m->id, metric, labels) != 0))
        return -1;

    fx->series[fx->num++] = m;

    return 0;
}

/* Some metrics with their hosts: all the series have the label host, the
 * ones of some hosts a zone, the ones of some metrics a device, and only one
 * metric has modes. */
static int fixture_fill(fixture_t *fx)
{
    static const char *metrics[] = {"cpu", "mem", "load", "disk_read", "disk_write", "net_rx",
                                    "net_tx", "uptime", "cpu_temp", "memory_free"};
    int status = 0;

    for (size_t m = 0; m < (sizeof(metrics) / sizeof(metrics[0])); m++) {
        for (size_t h = 0; h < 30; h++) {
            size_t devices = (strncmp(metrics[m], "disk", 4) == 0) ? 4
                             : ((strncmp(metrics[m], "net", 3) == 0) ? 2 : 1);
            size_t modes = strcmp(metrics[m], "cpu") == 0 ? 3 : 1;

            for (size_t d = 0; d < devices; d++) {
                for (size_t n = 0; n < modes; n++) {
                    char host[16];
                    char device[16];
                    snprintf(host, sizeof(host), "h%zu", h);
                    snprintf(device, sizeof(device), "d%zu", d);

                    label_set_t labels = {0};
                    status |= label_set_add(&labels, true, "host", host);
                    if (devices > 1)
                        status |= label_set_add(&labels, true, "dev", device);
                    if (modes > 1)
                        status |= label_set_add(&labels, true, "mode",
                                                n == 0 ? "user" : (n == 1 ? "system" : "idle"));
                    if ((h % 3) != 0)
                        status |= label_set_add(&labels, true, "zone", (h % 3) == 1 ? "a" : "b");

                    status |= fixture_add(fx, metrics[m], &labels);
                    label_set_reset(&labels);
                }
            }
        }
    }

    /* a metric without labels */
    status |= fixture_add(fx, "version", NULL);

    return status;
}

/* Series of any shape: few metrics and few values, so the sets have several
 * series, with labels that only some series have. */
static int fixture_fill_random(fixture_t *fx, size_t num)
{
    static const char *metrics[] = {"cpu", "mem", "load", "disk_read", "net_rx", "nope_not"};
    static const char *labels[] = {"host", "dev", "mode", "zone"};
    static const char *values[] = {"h1", "h2", "h29", "d0", "d3", "user", "a", "b", "h10", "h11"};
    int status = 0;

    for (size_t n = 0; (n < (num * 4)) && (fx->num < num); n++) {
        label_set_t set = {0};

        for (size_t l = 0; l < (sizeof(labels) / sizeof(labels[0])); l++) {
            if ((rnd() % 3) == 0)
                continue;
            status |= label_set_add(&set, true, labels[l],
                                    values[rnd() % (sizeof(values) / sizeof(values[0]))]);
        }

        const char *metric = metrics[rnd() % (sizeof(metrics) / sizeof(metrics[0]))];
        /* the same series twice is only one */
        if (mdb_index_find(&fx->index, metric, &set) == NULL)
            status |= fixture_add(fx, metric, &set);
        label_set_reset(&set);
    }

    return status;
}

static const char *series_label(const mdb_index_metric_t *m, const char *name)
{
    for (size_t i = 0; i < m->labels.num; i++) {
        if (strcmp(m->labels.ptr[i].name->str, name) == 0)
            return m->labels.ptr[i].value->str;
    }
    return NULL;
}

/* All the matchers of the selector, with the name and the labels of the
 * series: what the index must find */
static bool series_match(const metric_match_t *match, const mdb_index_metric_t *m)
{
    for (size_t i = 0; (match->name != NULL) && (i < match->name->num); i++) {
        if ((match->name->ptr[i] != NULL) && !mql_match_value(match->name->ptr[i], m->name->str))
            return false;
    }

    for (size_t i = 0; (match->labels != NULL) && (i < match->labels->num); i++) {
        metric_match_pair_t *pair = match->labels->ptr[i];
        if ((pair != NULL) && !mql_match_value(pair, series_label(m, pair->name)))
            return false;
    }

    return true;
}

/* The series that the index finds are candidates: sorted, once every one,
 * series of the fixture, and with all the ones that match when every series
 * is looked at. Returns the number of things that are not right, and the
 * number of series that match. */
static size_t exact_results;

static int check_match(fixture_t *fx, const metric_match_t *match, size_t *matched)
{
    static bool expect[MAX_SERIES];
    int fails = 0;

    *matched = 0;
    for (size_t i = 0; i < fx->num; i++) {
        expect[i] = (fx->series[i] != NULL) && series_match(match, fx->series[i]);
        if (expect[i])
            (*matched)++;
    }

    /* the found replaces what the set had */
    mdb_metric_id_set_t found = {0};
    bool exact = false;
    if ((mdb_metric_id_set_insert(&found, 77777) != 0) ||
        (mdb_rindex_search(&fx->rindex, &found, match, &exact) != 0))
        fails++;
    if (exact)
        exact_results++;

    size_t matching = 0;
    for (uint32_t i = 0; i < found.num; i++) {
        if ((i > 0) && (found.ptr[i] <= found.ptr[i - 1]))
            fails++;
        if ((found.ptr[i] == 0) || (found.ptr[i] > fx->num) ||
            (fx->series[found.ptr[i] - 1] == NULL))
            fails++;
        else if (expect[found.ptr[i] - 1])
            matching++;
    }

    if (matching != *matched)
        fails++;

    /* when the index says that it resolved all the matchers, the result has
     * only the series that match */
    if (exact && (found.num != *matched))
        fails++;

    if ((fails != 0) || (getenv("TEST_DEBUG") != NULL))
        printf("%zu series match, %" PRIu32 " found, %d fails\n", *matched, found.num, fails);

    mdb_metric_id_set_destroy(&found);

    return fails;
}

/* Returns the number of things that are not right with the selector, and
 * the number of series that match. -1 if it is not a selector of the
 * language: one that only has matchers that the series without any label
 * match, for example. */
static int check_selector(fixture_t *fx, const char *selector, size_t *matched)
{
    mql_status_t status = {0};

    if (mql_parser(selector, &status) != 0) {
        if (getenv("TEST_DEBUG") != NULL)
            printf("selector '%s': %s\n", selector, status.errmsg);
        return -1;
    }

    if (status.root->kind != MQL_NODE_VECTOR) {
        mql_node_free(status.root);
        return -1;
    }

    int fails = check_match(fx, &status.root->vector.match, matched);

    mql_node_free(status.root);

    if ((fails != 0) || (getenv("TEST_DEBUG") != NULL))
        printf("selector '%s': %zu series, %d fails\n", selector, *matched, fails);

    return fails;
}

/* Any selector: a name of metric, or the matchers of it, and some matchers
 * of labels with values that the series have, that they do not have, and
 * regular expressions. */
static void random_selector(char *selector, size_t size)
{
    static const char *names[] = {"", "", "cpu", "mem", "disk_read", "nope", "{__name__=~\"net.*\"",
                                  "{__name__=(\"cpu\",\"load\")", "{__name__!=\"cpu\"",
                                  "{__name__!~\".*e.*\"", "{__name__=~\".+\"",
                                  "{__name__=~\"cpu.*\",__name__!=\"cpu\""};
    static const char *labels[] = {"host", "dev", "mode", "zone", "nolabel"};
    static const char *ops[] = {"=", "!=", "=~", "!~"};
    static const char *values[] = {"h1", "h2", "h29", "d0", "d3", "user", "a", "b", "", "nope",
                                   "h1.", "d.", ".*", "a|b", "h(1|2)", ".+", "h.*|", "[ab]?"};

    size_t name = rnd() % (sizeof(names) / sizeof(names[0]));
    size_t num = rnd() % 4;
    size_t len = 0;
    bool open = names[name][0] == '{';

    selector[0] = '\0';
    len += (size_t)snprintf(selector + len, size - len, "%s", names[name]);
    for (size_t i = 0; i < num; i++) {
        const char *label = labels[rnd() % (sizeof(labels) / sizeof(labels[0]))];
        const char *op = ops[rnd() % (sizeof(ops) / sizeof(ops[0]))];
        const char *value = values[rnd() % (sizeof(values) / sizeof(values[0]))];

        len += (size_t)snprintf(selector + len, size - len, "%s", open ? "," : "{");
        open = true;
        if ((op[1] != '~') && ((rnd() % 5) == 0)) {
            /* a list of values: any of the first ones, that are not
             * regular expressions */
            const char *other = values[rnd() % 10];
            const char *first = values[rnd() % 10];
            len += (size_t)snprintf(selector + len, size - len, "%s%s(\"%s\",\"%s\")", label, op,
                                    first, other);
        } else {
            len += (size_t)snprintf(selector + len, size - len, "%s%s\"%s\"", label, op, value);
        }
    }
    if (open)
        snprintf(selector + len, size - len, "}");
}

/* Some selectors of any shape. Returns the number of things that are not
 * right; valid and total, the selectors of the language and their series. */
static int check_random(fixture_t *fx, size_t num, size_t *valid, size_t *total)
{
    int fails = 0;

    for (size_t n = 0; n < num; n++) {
        char selector[512];
        random_selector(selector, sizeof(selector));
        if (selector[0] == '\0')
            continue;

        size_t matched = 0;
        int status = check_selector(fx, selector, &matched);
        if (status < 0)
            continue;
        fails += status;
        (*valid)++;
        *total += matched;
    }

    return fails;
}

DEF_TEST(search)
{
    static fixture_t fx;
    OK(fixture_init(&fx) == 0);
    OK(fixture_fill(&fx) == 0);
    EXPECT_EQ_INT(30 * (3 + 1 + 1 + 4 + 4 + 2 + 2 + 1 + 1 + 1) + 1, fx.num);

    static const struct {
        const char *selector;
        size_t series;
    } selectors[] = {
        /* the name of the metric */
        {"cpu", 90},
        {"version", 1},
        {"nope", 0},
        {"{__name__=\"mem\"}", 30},
        {"{__name__=(\"mem\",\"load\",\"nope\",\"mem\")}", 60},
        {"{__name__=~\"cpu.*\"}", 120},
        {"{__name__=~\"disk_.*|net_.*\"}", 360},
        {"{__name__!=\"cpu\",host=~\".+\"}", 510},
        {"{__name__!~\"cpu.*\",host!=\"\"}", 480},
        {"{__name__=~\"cpu.*\",__name__!=\"cpu\"}", 30},
        /* a value of a label, in one metric and in all of them */
        {"cpu{host=\"h7\"}", 3},
        {"cpu{host=\"h7\",mode=\"idle\"}", 1},
        {"cpu{host=\"nope\"}", 0},
        {"cpu{nolabel=\"x\"}", 0},
        {"{host=\"h7\"}", 20},
        {"{host=\"h7\",dev=\"d1\"}", 4},
        {"{mode=\"user\"}", 30},
        {"{dev=\"d3\"}", 60},
        {"{nolabel=\"x\"}", 0},
        {"{host=\"h1\",host=\"h2\"}", 0},
        /* a list of values */
        {"cpu{host=(\"h1\",\"h2\",\"h2\",\"nope\")}", 6},
        {"{host=(\"h1\",\"h2\"),dev=(\"d0\",\"d3\")}", 2 * (2 + 2 + 1 + 1)},
        {"{host=(\"nope\",\"nada\")}", 0},
        {"{host!=(\"h1\",\"h2\"),__name__=~\".+\"}", 601 - 40},
        /* the series that have a label, and the ones that do not have it */
        {"{zone=\"a\"}", 200},
        {"{zone!=\"\"}", 400},
        {"{zone=\"\",__name__=~\".+\"}", 201},
        {"cpu{zone=\"\"}", 30},
        {"mem{zone!=\"\"}", 20},
        {"{nolabel=\"\",__name__=~\".+\"}", 601},
        {"{nolabel!=\"\"}", 0},
        {"{dev!=\"\",zone!=\"\",host=\"h4\"}", 12},
        {"{mode!=\"\"}", 90},
        /* the matchers that the indexes do not resolve */
        {"{host=~\"h1.\"}", 200},
        {"{host!~\"h1.\",__name__=~\".+\"}", 401},
        {"{host!=\"h3\",__name__=~\".+\"}", 581},
        {"cpu{mode=~\"user|idle\",zone=\"b\"}", 20},
        {"{dev=\"d1\",zone=\"a\",host=~\"h.*\"}", 40},
        {"{zone!=\"a\",dev=\"d2\"}", 40},
        /* all the series */
        {"{host=~\".*\",__name__=~\".+\"}", 601},
        {"{__name__=~\".+\"}", 601},
    };


    int fails = 0;
    for (size_t i = 0; i < (sizeof(selectors) / sizeof(selectors[0])); i++) {
        size_t matched = 0;
        int status = check_selector(&fx, selectors[i].selector, &matched);
        if (status != 0) {
            printf("selector '%s': %d\n", selectors[i].selector, status);
            fails++;
        }
        if (matched != selectors[i].series) {
            printf("selector '%s': %zu series, want %zu\n", selectors[i].selector, matched,
                   selectors[i].series);
            fails++;
        }
    }
    EXPECT_EQ_INT(0, fails);

    /* any selector: the same series than looking at every one of them */
    size_t total = 0;
    size_t valid = 0;
    size_t num = SWEEP_NUM(200000, 4000);
    EXPECT_EQ_INT(0, check_random(&fx, num, &valid, &total));
    /* most of them are selectors, and they are not all empty */
    OK(valid > (num / 2));
    OK(total > (10 * num));
    /* some of them are resolved by the index, and some are not */
    OK(exact_results > (valid / 10));
    OK(exact_results < valid);
    printf("%zu selectors, %zu series, %zu exact results\n", valid, total, exact_results);

    /* nothing to search with */
    mdb_metric_id_set_t found = {0};
    metric_match_t none = {0};
    EXPECT_EQ_INT(0, mdb_rindex_search(&fx.rindex, NULL, &none, NULL));
    EXPECT_EQ_INT(0, mdb_rindex_search(&fx.rindex, &found, NULL, NULL));
    EXPECT_EQ_INT(0, found.num);
    EXPECT_EQ_INT(0, mdb_rindex_search(NULL, &found, &none, NULL));
    EXPECT_EQ_INT(0, found.num);
    /* a selector without matchers: all the series */
    EXPECT_EQ_INT(0, mdb_rindex_search(&fx.rindex, &found, &none, NULL));
    EXPECT_EQ_INT(fx.num, found.num);
    for (uint32_t i = 0; i < found.num; i++)
        OK1(found.ptr[i] == (i + 1), "all the series, sorted");
    mdb_metric_id_set_destroy(&found);

    fixture_destroy(&fx);

    return 0;
}

/* The matchers that the language does not write: a label that the series
 * must have or must not have, and a label with the name of the one of the
 * names of the metrics. And the series with an empty value of a label, that
 * are the same as the ones without the label. */
DEF_TEST(matchers)
{
    static fixture_t fx;
    OK(fixture_init(&fx) == 0);
    OK(fixture_fill(&fx) == 0);

    /* The sets of labels are made here, sorted by name: label_set_add does
     * not add a label with an empty value */
    static const struct {
        const char *metric;
        size_t num;
        const char *names[3];
        const char *values[3];
    } more[] = {
        {"cpu", 2, {"host", "zone", NULL}, {"h40", "", NULL}},
        {"cpu", 3, {"dev", "host", "zone"}, {"", "h41", ""}},
        {"mem", 2, {"__name__", "host", NULL}, {"cpu", "h40", NULL}},
        {"mem", 2, {"__name__", "zone", NULL}, {"other", "a", NULL}},
        {"empty", 1, {"host", NULL, NULL}, {"", NULL, NULL}},
        {"load", 2, {"host", "mode", NULL}, {"h42", "", NULL}},
    };
    for (size_t i = 0; i < (sizeof(more) / sizeof(more[0])); i++) {
        char names[3][16];
        char values[3][16];
        label_pair_t pairs[3];
        for (size_t j = 0; j < more[i].num; j++) {
            snprintf(names[j], sizeof(names[j]), "%s", more[i].names[j]);
            snprintf(values[j], sizeof(values[j]), "%s", more[i].values[j]);
            pairs[j] = (label_pair_t){.name = names[j], .value = values[j]};
        }
        label_set_t set = {.num = more[i].num, .ptr = pairs};
        OK(fixture_add(&fx, more[i].metric, &set) == 0);
    }

    /* the series have those labels, with their empty values */
    EXPECT_EQ_INT(3, fx.series[fx.num - 5]->labels.num);
    EXPECT_EQ_STR("", fx.series[fx.num - 5]->labels.ptr[0].value->str);
    EXPECT_EQ_STR("", series_label(fx.series[fx.num - 1], "mode"));

    /* a label with the name __name__ is one label more of its metric, and
     * its value is not a name of metric */
    strlist_t *metrics = mdb_rindex_get_metrics(&fx.rindex);
    OK(metrics != NULL);
    EXPECT_EQ_INT(12, metrics->size);
    for (size_t i = 0; i < metrics->size; i++)
        OK1(strcmp(metrics->ptr[i], "other") != 0, "names of the metrics");
    strlist_free(metrics);
    EXPECT_EQ_INT(5, mdb_rindex_label_names(&fx.rindex));

    static const char *selectors[] = {
        "cpu", "mem", "empty", "other",
        "{zone=\"\",__name__=~\".+\"}", "{zone!=\"\"}", "cpu{zone=\"\"}", "cpu{zone!=\"\"}",
        "{dev=\"\",host=~\"h4.\"}", "{dev!=\"\",host=~\"h.*\"}", "{host=\"\",__name__=~\".+\"}",
        "{host!=\"\"}", "{host=~\".*\",__name__=~\".+\"}", "{host=~\".+\"}",
        "{zone=(\"\",\"a\"),__name__=~\".+\"}", "{zone!=(\"\",\"a\")}", "cpu{zone!~\"a|\"}",
        "{zone=~\"a|\",__name__=~\"cpu|mem\"}", "{zone!~\"b\",host=\"h40\"}",
        "{zone!=\"a\",host=\"h40\"}", "{zone!=\"\",dev!=\"\"}", "{zone=\"\",dev=\"\",host!=\"\"}",
        "{mode!=\"\"}", "{mode=\"\",host=~\"h4.\"}", "load{mode=\"\"}", "load{mode!=\"\"}",
        "{mode=~\"user|\",host=~\"h4.|h1\"}", "{mode!~\"user|\"}", "{mode!=\"user\",host=\"h42\"}",
    };

    static const metric_match_op_t ops[] = {METRIC_MATCH_OP_EXISTS, METRIC_MATCH_OP_NEXISTS,
                                            METRIC_MATCH_OP_EQL, METRIC_MATCH_OP_NEQ};
    static const char *labels[] = {"host", "dev", "mode", "zone", "nolabel", "__name__"};
    int fails = 0;
    size_t total = 0;

    for (size_t i = 0; i < (sizeof(selectors) / sizeof(selectors[0])); i++) {
        size_t matched = 0;
        if (check_selector(&fx, selectors[i], &matched) != 0)
            fails++;
        total += matched;
    }
    EXPECT_EQ_INT(0, fails);
    OK(total > 1000);

    /* The first matcher of a label of a selector, that has a value and not
     * a regular expression, is changed: its operator, and the name of its
     * label */
    static const char *bases[] = {"{zone=\"a\"}", "cpu{zone=\"a\"}", "{zone=\"cpu\",host=\"h40\"}",
                                  "{zone=\"other\",__name__=~\"mem|cpu\"}",
                                  "mem{zone=\"\",host=~\"h4.\"}", "{zone=\"a\",dev!=\"d1\"}"};
    size_t exists = 0;

    for (size_t b = 0; b < (sizeof(bases) / sizeof(bases[0])); b++) {
        mql_status_t status = {0};
        OK1(mql_parser(bases[b], &status) == 0, bases[b]);
        metric_match_t *match = &status.root->vector.match;
        OK(match->labels != NULL);
        OK(match->labels->num > 0);

        metric_match_pair_t *pair = NULL;
        for (size_t i = 0; (pair == NULL) && (i < match->labels->num); i++) {
            metric_match_pair_t *p = match->labels->ptr[i];
            if ((p->op != METRIC_MATCH_OP_EQL_REGEX) && (p->op != METRIC_MATCH_OP_NEQ_REGEX))
                pair = p;
        }
        OK(pair != NULL);
        metric_match_op_t op = pair->op;
        char *name = pair->name;

        for (size_t o = 0; o < (sizeof(ops) / sizeof(ops[0])); o++) {
            for (size_t l = 0; l < (sizeof(labels) / sizeof(labels[0])); l++) {
                char label[16];
                snprintf(label, sizeof(label), "%s", labels[l]);
                pair->op = ops[o];
                pair->name = label;

                size_t matched = 0;
                if (check_match(&fx, match, &matched) != 0) {
                    printf("'%s' with the operator %d and the label %s\n", bases[b],
                           (int)ops[o], labels[l]);
                    fails++;
                }
                if (ops[o] == METRIC_MATCH_OP_EXISTS)
                    exists += matched;
            }
        }

        pair->op = op;
        pair->name = name;
        mql_node_free(status.root);
    }
    EXPECT_EQ_INT(0, fails);
    OK(exists > 100);

    fixture_destroy(&fx);

    return 0;
}

/* Series of any shape, and any selector */
DEF_TEST(random)
{
    size_t rounds = SWEEP_NUM(40, 3);
    size_t total = 0;
    size_t valid = 0;
    int fails = 0;

    for (size_t round = 0; round < rounds; round++) {
        static fixture_t fx;
        OK(fixture_init(&fx) == 0);
        /* with few series the candidates are less than the values of a
         * label, and with many they are more: both ways to resolve */
        OK(fixture_fill_random(&fx, round == 0 ? 12 : 20 + (rnd() % 600)) == 0);
        fails += check_random(&fx, SWEEP_NUM(5000, 1000), &valid, &total);
        fixture_destroy(&fx);
    }

    EXPECT_EQ_INT(0, fails);
    OK(valid > (rounds * 500));
    OK(total > valid);
    printf("%zu selectors, %zu series\n", valid, total);

    return 0;
}

static int str_cmp(const void *a, const void *b)
{
    return strcmp(*(char * const *)a, *(char * const *)b);
}

/* The list has these strings, every one once: the index gives them in any
 * order, and the list is sorted here. They are the ones that are not NULL
 * of the num given, that are not sorted and can be repeated: with none of
 * them the list is NULL if empty_null. */
static bool strlist_has(strlist_t *sl, const char **strs, size_t num, bool empty_null)
{
    if ((sl != NULL) && (sl->size > 1))
        qsort(sl->ptr, sl->size, sizeof(*sl->ptr), str_cmp);

    static const char *want[MAX_SERIES];
    size_t n = 0;

    for (size_t i = 0; i < num; i++) {
        if (strs[i] != NULL)
            want[n++] = strs[i];
    }
    if (n > 1)
        qsort(want, n, sizeof(*want), str_cmp);

    size_t unique = 0;
    for (size_t i = 0; i < n; i++) {
        if ((unique == 0) || (strcmp(want[i], want[unique - 1]) != 0))
            want[unique++] = want[i];
    }

    if (sl == NULL)
        return empty_null && (unique == 0);
    if ((unique == 0) && empty_null)
        return false;

    if (sl->size != unique)
        return false;
    for (size_t i = 0; i < unique; i++) {
        if (strcmp(sl->ptr[i], want[i]) != 0)
            return false;
    }

    return true;
}

/* The names of the metrics, of their labels and of their values, with the
 * ones of the series of the fixture. Returns the number of the lists that
 * are not right. */
static int check_discovery(fixture_t *fx)
{
    static const char *strs[MAX_SERIES];
    static const char *labels[] = {"host", "dev", "mode", "zone", "nolabel", "__name__"};
    int fails = 0;
    size_t num = 0;

    for (size_t i = 0; i < fx->num; i++)
        strs[num++] = fx->series[i] != NULL ? fx->series[i]->name->str : NULL;

    strlist_t *metrics = mdb_rindex_get_metrics(&fx->rindex);
    if (metrics == NULL)
        return 1;
    /* the names of the metrics are in any order */
    if (metrics->size > 1)
        qsort(metrics->ptr, metrics->size, sizeof(*metrics->ptr), str_cmp);
    if (!strlist_has(metrics, strs, num, false))
        fails++;

    for (size_t i = 0; i < metrics->size; i++) {
        const char *metric = metrics->ptr[i];

        /* the labels of its series */
        num = 0;
        for (size_t s = 0; s < fx->num; s++) {
            mdb_index_metric_t *m = fx->series[s];
            if ((m == NULL) || (strcmp(m->name->str, metric) != 0))
                continue;
            for (size_t l = 0; (l < m->labels.num) && (num < MAX_SERIES); l++)
                strs[num++] = m->labels.ptr[l].name->str;
        }

        strlist_t *names = mdb_rindex_get_metric_labels(&fx->rindex, metric);
        if (!strlist_has(names, strs, num, false)) {
            printf("the labels of %s\n", metric);
            fails++;
        }
        strlist_free(names);

        /* the values of every label in its series */
        for (size_t j = 0; j < (sizeof(labels) / sizeof(labels[0])); j++) {
            num = 0;
            for (size_t s = 0; s < fx->num; s++) {
                mdb_index_metric_t *m = fx->series[s];
                if ((m == NULL) || (strcmp(m->name->str, metric) != 0))
                    continue;
                strs[num++] = series_label(m, labels[j]);
            }

            strlist_t *values = mdb_rindex_get_metric_label_value(&fx->rindex, metric,
                                                                  labels[j]);
            if (!strlist_has(values, strs, num, true)) {
                printf("the values of %s in %s\n", labels[j], metric);
                fails++;
            }
            strlist_free(values);
        }
    }

    strlist_free(metrics);

    return fails;
}

/* The names of the metrics, of their labels and of their values */
DEF_TEST(discovery)
{
    static fixture_t fx;
    OK(fixture_init(&fx) == 0);

    strlist_t *metrics = mdb_rindex_get_metrics(&fx.rindex);
    OK(metrics != NULL);
    EXPECT_EQ_INT(0, metrics->size);
    strlist_free(metrics);

    OK(fixture_fill(&fx) == 0);

    metrics = mdb_rindex_get_metrics(&fx.rindex);
    OK(metrics != NULL);
    EXPECT_EQ_INT(11, metrics->size);
    strlist_free(metrics);

    EXPECT_EQ_INT(0, check_discovery(&fx));

    /* every one once, in any order */
    strlist_t *names = mdb_rindex_get_metric_labels(&fx.rindex, "cpu");
    OK(names != NULL);
    EXPECT_EQ_INT(3, names->size);
    qsort(names->ptr, names->size, sizeof(*names->ptr), str_cmp);
    EXPECT_EQ_STR("host", names->ptr[0]);
    EXPECT_EQ_STR("mode", names->ptr[1]);
    EXPECT_EQ_STR("zone", names->ptr[2]);
    strlist_free(names);

    strlist_t *lvalues = mdb_rindex_get_metric_label_value(&fx.rindex, "cpu", "zone");
    OK(lvalues != NULL);
    EXPECT_EQ_INT(2, lvalues->size);
    qsort(lvalues->ptr, lvalues->size, sizeof(*lvalues->ptr), str_cmp);
    EXPECT_EQ_STR("a", lvalues->ptr[0]);
    EXPECT_EQ_STR("b", lvalues->ptr[1]);
    strlist_free(lvalues);

    lvalues = mdb_rindex_get_metric_label_value(&fx.rindex, "disk_read", "host");
    OK(lvalues != NULL);
    EXPECT_EQ_INT(30, lvalues->size);
    qsort(lvalues->ptr, lvalues->size, sizeof(*lvalues->ptr), str_cmp);
    EXPECT_EQ_STR("h0", lvalues->ptr[0]);
    EXPECT_EQ_STR("h9", lvalues->ptr[29]);
    strlist_free(lvalues);

    /* a metric without labels has none */
    names = mdb_rindex_get_metric_labels(&fx.rindex, "version");
    OK(names != NULL);
    EXPECT_EQ_INT(0, names->size);
    strlist_free(names);

    /* a metric that does not exist, and a label that the metric does not have */
    OK(mdb_rindex_get_metric_labels(&fx.rindex, "nope") == NULL);
    OK(mdb_rindex_get_metric_label_value(&fx.rindex, "nope", "host") == NULL);
    OK(mdb_rindex_get_metric_label_value(&fx.rindex, "mem", "mode") == NULL);
    OK(mdb_rindex_get_metric_label_value(&fx.rindex, "mem", "nolabel") == NULL);
    OK(mdb_rindex_get_metric_label_value(&fx.rindex, "version", "host") == NULL);

    /* the series of a metric: its IDs, sorted */
    mdb_metric_id_set_t ids = {0};
    EXPECT_EQ_INT(0, mdb_rindex_metric_ids(&fx.rindex, "mem", &ids));
    EXPECT_EQ_INT(30, ids.num);
    for (uint32_t i = 0; i < ids.num; i++) {
        OK1((i == 0) || (ids.ptr[i] > ids.ptr[i - 1]), "sorted");
        OK1(strcmp(fx.series[ids.ptr[i] - 1]->name->str, "mem") == 0, "of the metric");
    }
    /* what the set had is replaced */
    EXPECT_EQ_INT(0, mdb_rindex_metric_ids(&fx.rindex, "nope", &ids));
    EXPECT_EQ_INT(0, ids.num);
    EXPECT_EQ_INT(0, mdb_rindex_metric_ids(&fx.rindex, "version", &ids));
    EXPECT_EQ_INT(1, ids.num);
    EXPECT_EQ_INT(0, mdb_rindex_metric_ids(&fx.rindex, "host", &ids));
    EXPECT_EQ_INT(0, ids.num);
    EXPECT_EQ_INT(0, mdb_rindex_metric_ids(&fx.rindex, NULL, &ids));
    EXPECT_EQ_INT(0, mdb_rindex_metric_ids(NULL, "mem", &ids));
    EXPECT_EQ_INT(EINVAL, mdb_rindex_metric_ids(&fx.rindex, "mem", NULL));
    mdb_metric_id_set_destroy(&ids);

    fixture_destroy(&fx);

    return 0;
}

/* What the index has */
DEF_TEST(stats)
{
    static fixture_t fx;
    OK(fixture_init(&fx) == 0);

    EXPECT_EQ_UINT64(0, fx.rindex.stats.metrics);
    EXPECT_EQ_UINT64(0, fx.rindex.stats.labels);
    EXPECT_EQ_UINT64(0, fx.rindex.stats.values);
    EXPECT_EQ_UINT64(0, fx.rindex.stats.sets);
    EXPECT_EQ_UINT64(0, fx.rindex.stats.ids);

    OK(fixture_fill(&fx) == 0);

    size_t labels = 0;
    for (size_t i = 0; i < fx.num; i++)
        labels += fx.series[i]->labels.num;

    /* A label and a value have a node in every metric that has them: the
     * 10 metrics of the hosts have a host and a zone, 4 of them a device and
     * one a mode. A series has its ID in the set of its name, and in the
     * ones of every label and of its value. */
    EXPECT_EQ_UINT64(11, fx.rindex.stats.metrics);
    EXPECT_EQ_UINT64(10 * 2 + 4 + 1, fx.rindex.stats.labels);
    EXPECT_EQ_UINT64(10 * (30 + 2) + 2 * 4 + 2 * 2 + 3, fx.rindex.stats.values);
    EXPECT_EQ_UINT64(11 + 25 + 335, fx.rindex.stats.sets);
    EXPECT_EQ_UINT64(fx.num + 2 * labels, fx.rindex.stats.ids);
    EXPECT_EQ_INT(4, mdb_rindex_label_names(&fx.rindex));
    EXPECT_EQ_INT(0, mdb_rindex_label_names(NULL));

    /* the same series again changes nothing: the first one of mem, after
     * the 90 ones of cpu */
    label_set_t set = {0};
    OK(label_set_add(&set, true, "host", "h0") == 0);
    EXPECT_EQ_STR("mem", fx.series[90]->name->str);
    EXPECT_EQ_INT(1, fx.series[90]->labels.num);
    uint64_t ids = fx.rindex.stats.ids;
    OK(mdb_rindex_insert(&fx.rindex, fx.series[90]->id, "mem", &set) == 0);
    EXPECT_EQ_UINT64(ids, fx.rindex.stats.ids);
    EXPECT_EQ_UINT64(11, fx.rindex.stats.metrics);
    label_set_reset(&set);

    fixture_destroy(&fx);

    /* arguments that are not valid */
    OK(mdb_rindex_init(NULL, NULL) != 0);
    OK(mdb_rindex_destroy(NULL) != 0);
    OK(mdb_rindex_insert(NULL, 1, "m", NULL) != 0);
    OK(mdb_rindex_get_metrics(NULL) == NULL);

    return 0;
}

/* Both sets have the same IDs */
static bool set_equal(const mdb_metric_id_cset_t *a, const mdb_metric_id_cset_t *b)
{
    if (a->num != b->num)
        return false;

    mdb_metric_id_set_t ia = {0};
    mdb_metric_id_set_t ib = {0};
    bool equal = (mdb_metric_id_cset_decode(&ia,
                                            a) == 0) && (mdb_metric_id_cset_decode(&ib, b) == 0) &&
                 ((ia.num == 0) || (memcmp(ia.ptr, ib.ptr, ia.num * sizeof(*ia.ptr)) == 0));
    mdb_metric_id_set_destroy(&ia);
    mdb_metric_id_set_destroy(&ib);

    return equal;
}

static mdb_rindex_label_value_t *value_find(mdb_htable_t *values, const char *str)
{
    uint32_t iter = 0;
    mdb_rindex_label_value_t *mclv = NULL;
    while ((mclv = mdb_htable_next(values, &iter)) != NULL) {
        if (strcmp(mclv->lvalue->str, str) == 0)
            return mclv;
    }
    return NULL;
}

static mdb_rindex_label_t *label_find(mdb_htable_t *labels, const char *str)
{
    uint32_t iter = 0;
    mdb_rindex_label_t *mcl = NULL;
    while ((mcl = mdb_htable_next(labels, &iter)) != NULL) {
        if (strcmp(mcl->lname->str, str) == 0)
            return mcl;
    }
    return NULL;
}

static mdb_rindex_name_t *name_find(mdb_htable_t *names, const char *str)
{
    uint32_t iter = 0;
    mdb_rindex_name_t *mcn = NULL;
    while ((mcn = mdb_htable_next(names, &iter)) != NULL) {
        if (strcmp(mcn->name->str, str) == 0)
            return mcn;
    }
    return NULL;
}

/* Both indexes have the same metrics, with the same labels and the same
 * values, with the same series, and the same numbers. Returns what is
 * different. */
static int rindex_differences(mdb_rindex_t *a, mdb_rindex_t *b)
{
    int fails = 0;

    if ((a->stats.metrics != b->stats.metrics) || (a->stats.labels != b->stats.labels) ||
        (a->stats.values != b->stats.values) || (a->stats.sets != b->stats.sets) ||
        (a->stats.ids != b->stats.ids))
        fails++;

    if (a->name_table.used != b->name_table.used)
        fails++;

    uint64_t metrics = 0;
    uint64_t labels = 0;
    uint64_t values = 0;
    uint64_t ids = 0;

    uint32_t names = 0;
    mdb_rindex_name_t *na = NULL;
    while ((na = mdb_htable_next(&a->name_table, &names)) != NULL) {
        mdb_rindex_name_t *nb = name_find(&b->name_table, na->name->str);
        /* a node is found with its key, where the walk has it */
        if (mdb_htable_find(&a->name_table, na->name) != na)
            fails++;
        /* a metric has series */
        if ((nb == NULL) || !set_equal(&na->ids, &nb->ids) || (na->ids.num == 0) ||
            (na->labels.used != nb->labels.used)) {
            fails++;
            continue;
        }
        metrics++;
        ids += na->ids.num;

        uint32_t iter = 0;
        mdb_rindex_label_t *la = NULL;
        while ((la = mdb_htable_next(&na->labels, &iter)) != NULL) {
            mdb_rindex_label_t *lb = label_find(&nb->labels, la->lname->str);
            if (mdb_htable_find(&na->labels, la->lname) != la)
                fails++;
            /* a label has series, and values */
            if ((lb == NULL) || !set_equal(&la->ids, &lb->ids) || (la->ids.num == 0) ||
                (la->values.used != lb->values.used) || (la->values.used == 0)) {
                fails++;
                continue;
            }
            labels++;
            ids += la->ids.num;

            uint32_t viter = 0;
            mdb_rindex_label_value_t *va = NULL;
            while ((va = mdb_htable_next(&la->values, &viter)) != NULL) {
                mdb_rindex_label_value_t *vb = value_find(&lb->values, va->lvalue->str);
                if (mdb_htable_find(&la->values, va->lvalue) != va)
                    fails++;
                if ((vb == NULL) || !set_equal(&va->ids, &vb->ids) || (va->ids.num == 0))
                    fails++;
                values++;
                ids += va->ids.num;
            }
        }
    }

    /* the numbers are the ones of what it has */
    if ((metrics != a->stats.metrics) || (labels != a->stats.labels) ||
        (values != a->stats.values) || ((metrics + labels + values) != a->stats.sets) ||
        (ids != a->stats.ids))
        fails++;

    return fails;
}

/* The index of the fixture is the one of the series that it has now, added
 * to a new index. Returns what is different. */
static int check_rebuilt(fixture_t *fx)
{
    mdb_rindex_t rebuilt;
    if (mdb_rindex_init(&rebuilt, fx->rpool) != 0)
        return 1;

    int fails = 0;
    for (size_t i = 0; i < fx->num; i++) {
        mdb_index_metric_t *m = fx->series[i];
        if (m == NULL)
            continue;

        if (fx->rpool == fx->strpool) {
            /* with the strings of the series, that are of the same pool */
            if (mdb_rindex_insert_refs(&rebuilt, m->id, m->name, m->labels.ptr, m->labels.num) != 0)
                fails++;
            continue;
        }

        label_pair_t pairs[16];
        if (m->labels.num > STATIC_ARRAY_SIZE(pairs)) {
            fails++;
            continue;
        }
        for (size_t l = 0; l < m->labels.num; l++) {
            pairs[l].name = m->labels.ptr[l].name->str;
            pairs[l].value = m->labels.ptr[l].value->str;
        }
        label_set_t set = {.ptr = pairs, .num = m->labels.num};
        if (mdb_rindex_insert(&rebuilt, m->id, m->name->str, &set) != 0)
            fails++;
    }

    fails += rindex_differences(&fx->rindex, &rebuilt);
    fails += rindex_differences(&rebuilt, &fx->rindex);

    mdb_rindex_destroy(&rebuilt);

    return fails;
}

/* Take a series out of the index of the series, and free it. */
static int fixture_forget(fixture_t *fx, size_t n)
{
    mdb_index_metric_t *m = fx->series[n];

    if (mdb_index_remove(&fx->index, m) != 0)
        return -1;
    if (mdb_index_metric_purge(&fx->index, &fx->storage, m))
        mdb_index_metric_free(m);
    fx->series[n] = NULL;

    return 0;
}

typedef enum {
    REMOVE_INDEXED, /* the series are in the index of the series */
    REMOVE_MISSING, /* one of them is not */
    REMOVE_NO_INDEX, /* without the index of the series */
    REMOVE_OTHER_POOL /* the index of the series has another pool of strings */
} remove_e;

/* Remove some series of the fixture, the ones whose places are given. */
static int fixture_remove(fixture_t *fx, const size_t *places, size_t num, remove_e how)
{
    mdb_metric_id_set_t ids = {0};
    int status = 0;

    for (size_t i = 0; i < num; i++)
        status |= mdb_metric_id_set_insert(&ids, fx->series[places[i]]->id);

    if (how == REMOVE_MISSING)
        status |= fixture_forget(fx, places[num / 2]);

    status |= mdb_rindex_remove(&fx->rindex, how == REMOVE_NO_INDEX ? NULL : &fx->index, &ids);

    for (size_t i = 0; i < num; i++) {
        if (fx->series[places[i]] != NULL)
            status |= fixture_forget(fx, places[i]);
    }

    mdb_metric_id_set_destroy(&ids);

    return status;
}

/* Remove series: the index is the one of the series that are left */
DEF_TEST(remove)
{
    static size_t places[MAX_SERIES];
    static const char *selectors[] = {"cpu", "{host=\"h7\"}", "{zone!=\"a\",dev=\"d2\"}",
                                      "{host=~\"h1.\"}", "{dev=\"\",host=~\"h.*\"}", "version",
                                      "{mode!=\"\"}", "cpu{host=~\"h2.\"}", "{__name__=~\".+\"}"};
    int fails = 0;

    for (int how = REMOVE_INDEXED; how <= REMOVE_OTHER_POOL; how++) {
        static fixture_t fx;
        OK(fixture_init_pools(&fx, how == REMOVE_OTHER_POOL) == 0);
        OK(fixture_fill(&fx) == 0);
        EXPECT_EQ_INT(0, check_rebuilt(&fx));

        size_t strings = mdb_strpool_size(fx.strpool);
        size_t left = fx.num;
        size_t rounds = 0;

        /* nothing to remove */
        mdb_metric_id_set_t none = {0};
        EXPECT_EQ_INT(0, mdb_rindex_remove(&fx.rindex, &fx.index, &none));
        EXPECT_EQ_INT(EINVAL, mdb_rindex_remove(&fx.rindex, &fx.index, NULL));
        EXPECT_EQ_INT(EINVAL, mdb_rindex_remove(NULL, &fx.index, &none));
        /* series that the index does not have */
        OK(mdb_metric_id_set_insert(&none, 100000) == 0);
        OK(mdb_metric_id_set_insert(&none, 100007) == 0);
        EXPECT_EQ_INT(0, mdb_rindex_remove(&fx.rindex, &fx.index, &none));
        mdb_metric_id_set_destroy(&none);
        EXPECT_EQ_INT(0, check_rebuilt(&fx));

        while (left > 0) {
            /* One series, some of them, all the ones of a metric or of a
             * host, that leave a name or a value without series, and at
             * the end all the ones that are left */
            size_t num = 0;
            size_t kind = rounds < 4 ? rounds : rnd() % 5;
            size_t pick = rnd() % fx.num;
            while (fx.series[pick] == NULL)
                pick = (pick + 1) % fx.num;
            mdb_index_metric_t *seed = fx.series[pick];

            for (size_t i = 0; i < fx.num; i++) {
                mdb_index_metric_t *m = fx.series[i];
                if (m == NULL)
                    continue;

                bool take = false;
                switch (kind) {
                case 0:
                    take = m == seed;
                    break;
                case 1:
                    take = (rnd() % 7) == 0;
                    break;
                case 2:
                    take = m->name == seed->name;
                    break;
                case 3: {
                    const char *host = series_label(seed, "host");
                    const char *other = series_label(m, "host");
                    take = (host == NULL) ? (m == seed)
                                          : ((other != NULL) && (strcmp(host, other) == 0));
                }   break;
                default:
                    take = (rounds > 12) || ((rnd() % 2) == 0);
                    break;
                }
                if (take)
                    places[num++] = i;
            }
            if (num == 0)
                continue;

            OK1(fixture_remove(&fx, places, num, (remove_e)how) == 0, "fixture_remove");
            left -= num;
            rounds++;

            int differences = check_rebuilt(&fx);
            if (differences != 0) {
                printf("round %zu: %zu series removed, %zu left: %d differences\n", rounds, num,
                       left, differences);
                fails += differences;
            }

            /* The series that were removed are not found, and they are not
             * in the lists of names */
            if (SWEEP_PICK(rounds, 3)) {
                for (size_t i = 0; i < (sizeof(selectors) / sizeof(selectors[0])); i++) {
                    size_t matched = 0;
                    if (check_selector(&fx, selectors[i], &matched) != 0)
                        fails++;
                }
                fails += check_discovery(&fx);
            }
        }
        EXPECT_EQ_INT(0, fails);
        OK(rounds > 5);

        /* Nothing is left: no name, no label and no value, and their
         * strings are not kept. Only the 11 names of metric, that the index
         * of the series keeps with their numbers. */
        EXPECT_EQ_UINT64(0, fx.rindex.stats.metrics);
        EXPECT_EQ_UINT64(0, fx.rindex.stats.labels);
        EXPECT_EQ_UINT64(0, fx.rindex.stats.values);
        EXPECT_EQ_UINT64(0, fx.rindex.stats.sets);
        EXPECT_EQ_UINT64(0, fx.rindex.stats.ids);
        EXPECT_EQ_INT(0, fx.rindex.name_table.used);
        OK(strings > 40);
        EXPECT_EQ_INT(11, mdb_strpool_size(fx.strpool));
        if (fx.rpool != fx.strpool)
            EXPECT_EQ_INT(0, mdb_strpool_size(fx.rpool));

        /* and new series are added: the same ones have other IDs */
        size_t before = fx.num;
        label_set_t set = {0};
        OK(label_set_add(&set, true, "host", "h7") == 0);
        mdb_index_metric_t *m = mdb_index_insert(&fx.index, "cpu", &set);
        OK(m != NULL);
        OK(m->id > before);
        OK(mdb_rindex_insert(&fx.rindex, m->id, "cpu", &set) == 0);
        label_set_reset(&set);

        mdb_metric_id_set_t found = {0};
        metric_match_t all = {0};
        EXPECT_EQ_INT(0, mdb_rindex_search(&fx.rindex, &found, &all, NULL));
        EXPECT_EQ_INT(1, found.num);
        EXPECT_EQ_UINT64(m->id, found.ptr[0]);
        mdb_metric_id_set_destroy(&found);
        EXPECT_EQ_UINT64(3, fx.rindex.stats.ids);

        fixture_destroy(&fx);
    }

    return 0;
}

/* Series of any shape, removed in any order, with any selector */
DEF_TEST(remove_random)
{
    static size_t places[MAX_SERIES];
    size_t rounds = SWEEP_NUM(60, 4);
    size_t total = 0;
    size_t valid = 0;
    int fails = 0;

    for (size_t round = 0; round < rounds; round++) {
        static fixture_t fx;
        OK(fixture_init(&fx) == 0);
        OK(fixture_fill_random(&fx, 30 + (rnd() % 400)) == 0);

        size_t left = fx.num;
        while (left > 0) {
            size_t num = 0;
            uint64_t odds = 2 + (rnd() % 6);
            for (size_t i = 0; i < fx.num; i++) {
                if ((fx.series[i] != NULL) && ((rnd() % odds) == 0))
                    places[num++] = i;
            }
            if (num == 0)
                continue;

            OK1(fixture_remove(&fx, places, num, (remove_e)(rnd() % 3)) == 0, "fixture_remove");
            left -= num;

            fails += check_rebuilt(&fx);
            fails += check_random(&fx, SWEEP_NUM(200, 40), &valid, &total);

            /* some of the series again, and new ones: they have new IDs */
            if ((left > 0) && (fx.num < (MAX_SERIES / 2)) && ((rnd() % 3) == 0)) {
                size_t before = fx.num;
                OK(fixture_fill_random(&fx, fx.num + 10) == 0);
                left += fx.num - before;
                fails += check_rebuilt(&fx);
            }
        }

        EXPECT_EQ_UINT64(0, fx.rindex.stats.ids);
        EXPECT_EQ_UINT64(0, fx.rindex.stats.sets);
        fixture_destroy(&fx);
    }

    EXPECT_EQ_INT(0, fails);
    OK(valid > (rounds * 50));
    printf("%zu selectors, %zu series\n", valid, total);

    return 0;
}

int main(void)
{
    RUN_TEST(search);
    RUN_TEST(matchers);
    RUN_TEST(random);
    RUN_TEST(discovery);
    RUN_TEST(stats);
    RUN_TEST(remove);
    RUN_TEST(remove_random);

    END_TEST;
}
