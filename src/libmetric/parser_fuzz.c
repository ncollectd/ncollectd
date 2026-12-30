// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Fuzzer of the parser of the metrics in the OpenMetrics and Prometheus text
 * formats: it reads bytes that come from other programs, and it must not
 * crash, hang, nor read or write out of its memory (see libtest/fuzz.h).
 *
 * An input is the text. The metrics that are read of it are the same ones
 * when it comes at once, in pieces that are cut anywhere, as the scraper
 * receives them, and line by line, as the server and the plugin exec do.
 */

#include "ncollectd.h"
#include "libutils/common.h"
#include "libmetric/metric.h"
#include "libmetric/label_set.h"
#include "libmetric/parser.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define FUZZ_CHECK(cond)                                                                \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            fprintf(stderr, "parser_fuzz: %s is not true (line %d)\n", #cond, __LINE__); \
            abort();                                                                    \
        }                                                                               \
    } while (0)

#define FUZZ_PREFIX "prefix_"

/* What is read of an input */
typedef struct {
    size_t families;
    size_t metrics;
    uint64_t hash;
    bool failed;
} fuzz_result_t;

/* The function that receives the families has no context */
static fuzz_result_t *fuzz_result;
static const char *fuzz_prefix;

static void fuzz_hash(uint64_t *hash, const void *data, size_t size)
{
    const uint8_t *bytes = data;

    for (size_t i = 0; i < size; i++) {
        *hash ^= bytes[i];
        *hash *= 0x100000001b3ULL;
    }
}

static void fuzz_hash_string(uint64_t *hash, const char *str)
{
    uint8_t exists = str != NULL ? 1 : 0;

    fuzz_hash(hash, &exists, sizeof(exists));
    if (str != NULL)
        fuzz_hash(hash, str, strlen(str) + 1);
}

/* The labels are searched with a binary search: they are sorted, and there
 * is only one with every name. */
static void fuzz_labels(uint64_t *hash, const label_set_t *labels)
{
    fuzz_hash(hash, &labels->num, sizeof(labels->num));
    for (size_t i = 0; i < labels->num; i++) {
        const label_pair_t *pair = &labels->ptr[i];

        FUZZ_CHECK((pair->name != NULL) && (pair->name[0] != '\0'));
        FUZZ_CHECK((pair->value != NULL) && (pair->value[0] != '\0'));
        FUZZ_CHECK((i == 0) || (strcmp(labels->ptr[i - 1].name, pair->name) < 0));
        fuzz_hash_string(hash, pair->name);
        fuzz_hash_string(hash, pair->value);
    }
}

static void fuzz_state_set(uint64_t *hash, const state_set_t *set)
{
    fuzz_hash(hash, &set->num, sizeof(set->num));
    for (size_t i = 0; i < set->num; i++) {
        uint8_t enabled = set->ptr[i].enabled ? 1 : 0;

        FUZZ_CHECK(set->ptr[i].name != NULL);
        FUZZ_CHECK((i == 0) || (strcmp(set->ptr[i - 1].name, set->ptr[i].name) < 0));
        fuzz_hash_string(hash, set->ptr[i].name);
        fuzz_hash(hash, &enabled, sizeof(enabled));
    }
}

static void fuzz_summary(uint64_t *hash, const summary_t *summary)
{
    bool sorted = true;

    FUZZ_CHECK(summary != NULL);
    fuzz_hash(hash, &summary->sum, sizeof(summary->sum));
    fuzz_hash(hash, &summary->count, sizeof(summary->count));
    fuzz_hash(hash, &summary->num, sizeof(summary->num));
    for (size_t i = 0; i < summary->num; i++) {
        const summary_quantile_t *quantile = &summary->quantiles[i];

        /* a NaN has no order */
        if (isnan(quantile->quantile))
            sorted = false;
        fuzz_hash(hash, &quantile->quantile, sizeof(quantile->quantile));
        fuzz_hash(hash, &quantile->value, sizeof(quantile->value));
    }

    for (size_t i = 1; sorted && (i < summary->num); i++)
        FUZZ_CHECK(summary->quantiles[i - 1].quantile <= summary->quantiles[i].quantile);
}

static void fuzz_histogram(uint64_t *hash, const histogram_t *histogram)
{
    bool sorted = true;

    /* the first bucket is always the one that has all, and the other ones
     * go down from it */
    FUZZ_CHECK(histogram != NULL);
    FUZZ_CHECK((histogram->num > 0) && (histogram->buckets[0].maximum == INFINITY));
    fuzz_hash(hash, &histogram->sum, sizeof(histogram->sum));
    fuzz_hash(hash, &histogram->num, sizeof(histogram->num));
    for (size_t i = 0; i < histogram->num; i++) {
        const histogram_bucket_t *bucket = &histogram->buckets[i];

        if (isnan(bucket->maximum))
            sorted = false;
        fuzz_hash(hash, &bucket->maximum, sizeof(bucket->maximum));
        fuzz_hash(hash, &bucket->counter, sizeof(bucket->counter));
    }

    for (size_t i = 1; sorted && (i < histogram->num); i++)
        FUZZ_CHECK(histogram->buckets[i - 1].maximum >= histogram->buckets[i].maximum);
}

static int fuzz_dispatch(metric_family_t *fam, __attribute__((unused)) plugin_filter_t *filter,
                         __attribute__((unused)) cdtime_t time)
{
    uint64_t hash = 0xcbf29ce484222325ULL;

    FUZZ_CHECK((fam != NULL) && (fam->name != NULL));
    /* without its last '_': a counter that is named "total" loses it with the
     * suffix "_total" */
    if (fuzz_prefix != NULL)
        FUZZ_CHECK(strncmp(fam->name, fuzz_prefix, strlen(fuzz_prefix) - 1) == 0);

    fuzz_hash_string(&hash, fam->name);
    fuzz_hash_string(&hash, fam->help);
    fuzz_hash_string(&hash, fam->unit);
    fuzz_hash(&hash, &fam->type, sizeof(fam->type));

    for (size_t i = 0; i < fam->metric.num; i++) {
        const metric_t *m = &fam->metric.ptr[i];

        fuzz_labels(&hash, &m->label);
        fuzz_hash(&hash, &m->time, sizeof(m->time));

        switch (fam->type) {
        case METRIC_TYPE_UNKNOWN:
            FUZZ_CHECK(m->value.unknown.type == UNKNOWN_FLOAT64);
            fuzz_hash(&hash, &m->value.unknown.float64, sizeof(m->value.unknown.float64));
            break;
        case METRIC_TYPE_GAUGE:
            FUZZ_CHECK(m->value.gauge.type == GAUGE_FLOAT64);
            fuzz_hash(&hash, &m->value.gauge.float64, sizeof(m->value.gauge.float64));
            break;
        case METRIC_TYPE_COUNTER:
            FUZZ_CHECK((m->value.counter.type == COUNTER_UINT64) ||
                       (m->value.counter.type == COUNTER_FLOAT64));
            fuzz_hash(&hash, &m->value.counter.type, sizeof(m->value.counter.type));
            fuzz_hash(&hash, &m->value.counter.uint64, sizeof(m->value.counter.uint64));
            break;
        case METRIC_TYPE_STATE_SET:
            fuzz_state_set(&hash, &m->value.state_set);
            break;
        case METRIC_TYPE_INFO:
            break;
        case METRIC_TYPE_SUMMARY:
            fuzz_summary(&hash, m->value.summary);
            break;
        case METRIC_TYPE_HISTOGRAM:
        case METRIC_TYPE_GAUGE_HISTOGRAM:
            fuzz_histogram(&hash, m->value.histogram);
            break;
        }
    }

    fuzz_result->families++;
    fuzz_result->metrics += fam->metric.num;
    /* the order of the families does not matter */
    fuzz_result->hash += hash;

    return 0;
}

/* Take what the parser has, and leave it ready for another input. */
static void fuzz_end(metric_parser_t *mp, fuzz_result_t *result)
{
    int families = metric_parser_size(mp);

    fuzz_result = result;
    FUZZ_CHECK(metric_parser_dispatch(mp, fuzz_dispatch, NULL, 1) == 0);
    fuzz_result = NULL;

    FUZZ_CHECK((families >= 0) && (result->families == (size_t)families));
    FUZZ_CHECK(metric_parser_size(mp) == 0);
    metric_parser_reset(mp);
}

static fuzz_result_t fuzz_whole(metric_parser_t *mp, char *text, size_t size)
{
    fuzz_result_t result = {0};

    if (metric_parse_buffer(mp, text, size) < 0)
        result.failed = true;
    if (metric_parse_buffer(mp, NULL, 0) < 0)
        result.failed = true;
    fuzz_end(mp, &result);

    return result;
}

static fuzz_result_t fuzz_pieces(metric_parser_t *mp, char *text, size_t size)
{
    fuzz_result_t result = {0};
    uint32_t state = 1 + (uint32_t)size;

    for (size_t pos = 0; pos < size;) {
        state = state * 1103515245U + 12345U;
        size_t piece = 1 + (state >> 16) % 64;
        if (piece > (size - pos))
            piece = size - pos;
        if (metric_parse_buffer(mp, text + pos, piece) < 0)
            result.failed = true;
        pos += piece;
    }
    if (metric_parse_buffer(mp, NULL, 0) < 0)
        result.failed = true;
    fuzz_end(mp, &result);

    return result;
}

/* The text has a byte more than its size, and it is changed. */
static fuzz_result_t fuzz_lines(metric_parser_t *mp, char *text, size_t size)
{
    fuzz_result_t result = {0};

    text[size] = '\0';
    for (size_t pos = 0; pos < size;) {
        char *end = memchr(text + pos, '\n', size - pos);
        size_t line_size = end != NULL ? (size_t)(end - (text + pos)) : size - pos;
        text[pos + line_size] = '\0';
        if ((line_size > 0) && (metric_parse_line(mp, text + pos) < 0))
            result.failed = true;
        pos += line_size + 1;
    }
    fuzz_end(mp, &result);

    return result;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char *text = malloc(size > 0 ? size : 1);
    char *lines = malloc(size + 1);
    metric_parser_t *mp = metric_parser_alloc(NULL, NULL);

    if ((text != NULL) && (lines != NULL) && (mp != NULL)) {
        if (size > 0) {
            memcpy(text, data, size);
            memcpy(lines, data, size);
        }

        fuzz_result_t whole = fuzz_whole(mp, text, size);
        fuzz_result_t pieces = fuzz_pieces(mp, text, size);
        FUZZ_CHECK(pieces.failed == whole.failed);
        FUZZ_CHECK((pieces.families == whole.families) && (pieces.metrics == whole.metrics));
        FUZZ_CHECK(pieces.hash == whole.hash);

        fuzz_result_t by_line = fuzz_lines(mp, lines, size);
        FUZZ_CHECK(by_line.failed == whole.failed);
        FUZZ_CHECK((by_line.families == whole.families) && (by_line.metrics == whole.metrics));
        FUZZ_CHECK(by_line.hash == whole.hash);

        /* and with the prefix and the labels of the configuration */
        char prefix[] = FUZZ_PREFIX;
        label_set_t labels = {0};
        label_set_add(&labels, true, "hostname", "localhost");
        label_set_add(&labels, true, "zone", "fuzz");
        metric_parser_t *mp_prefix = metric_parser_alloc(prefix, &labels);
        label_set_reset(&labels);
        if (mp_prefix != NULL) {
            fuzz_prefix = FUZZ_PREFIX;
            fuzz_result_t prefixed = fuzz_whole(mp_prefix, text, size);
            fuzz_prefix = NULL;
            FUZZ_CHECK((prefixed.families == whole.families) &&
                       (prefixed.metrics == whole.metrics));
            metric_parser_free(mp_prefix);
        }
    }

    metric_parser_free(mp);
    free(lines);
    free(text);

    return 0;
}

#ifdef PARSER_FUZZ_MAIN

/* The fuzzer of the program (see libtest/fuzz.h) */

static size_t fuzz_place(const uint8_t *data, size_t size);

#include "libtest/fuzz.h"

/* The text has no place that is more important than the other ones. */
static size_t fuzz_place(__attribute__((unused)) const uint8_t *data, size_t size)
{
    return fuzz_place_any(size);
}

/* Texts that are right, with all the types and all that a line can have */
static const char *fuzz_seeds[] = {
    "a 100",

    "# TYPE a counter\n# HELP a help\na 1\na_total 2 1700000000\na_created 1.5\n",

    "# TYPE temp gauge\n# UNIT temp celsius\n# HELP temp The \\\"help\\\" of \\\\ a gauge.\n"
    "temp{room=\"a\",floor=\"1\"} 21.5 1700000000.123\ntemp{room=\"b\"} -3e2 1700000000123\n"
    "temp{room=\"c\"} NaN\ntemp{room=\"d\"} +Inf\ntemp{} -Inf\n# EOF\n",

    "# TYPE req counter\n"
    "req_total{path=\"C:\\\\dir\\n\\\"x\\\"\",code=\"200\"} 1027 # {trace_id=\"abc\"} 0.67 1.5\n"
    "req_total{path=\"/\",code=\"500\",} 3.0\n",

    "# TYPE lat histogram\n# UNIT lat seconds\n"
    "lat_bucket{le=\"0.1\"} 8\nlat_bucket{le=\"1.0\"} 10\nlat_bucket{le=\"+Inf\"} 11\n"
    "lat_count 11\nlat_sum 3.25\nlat_created 1700000000.5\n"
    "lat_bucket{op=\"w\",le=\"0.1\"} 1\nlat_bucket{op=\"w\",le=\"+Inf\"} 1.5e+06\nlat_sum{op=\"w\"} 2\n",

    "# TYPE size gaugehistogram\nsize_bucket{le=\"64\"} 2\nsize_bucket{le=\"+Inf\"} 5\n"
    "size_gcount 5\nsize_gsum 400\nsize_created 1\n",

    "# TYPE rpc summary\nrpc{quantile=\"0.5\"} 4.5\nrpc{quantile=\"0.99\"} 7\nrpc_sum 170\n"
    "rpc_count 26\nrpc_created 1\nrpc{svc=\"x\",quantile=\"0.5\"} 1 1700000000\n",

    "# TYPE st stateset\nst{st=\"on\"} 1\nst{st=\"off\"} 0\nst{host=\"h\",st=\"on\"} 0\n",

    "# TYPE build info\nbuild_info{version=\"1.2\",branch=\"main\"} 1\n",

    "# TYPE u unknown\nu 1\n# TYPE v untyped\nv{a_b=\"c\"}\t2\t\n# a comment\n#\n\n"
    "job:u:rate5m{x = \"y\" , z=\"\"} 0x1p3\n#EOF\n",

    /* the suffix is in the name of the family, and a type that comes late */
    "# TYPE hits_total counter\nhits_total 1\nhits_total{a=\"b\"} 2.5\n"
    "# TYPE os_info info\nos_info{name=\"linux\"} 1\nlate 1\n# TYPE late gauge\nlate 2\n# END\n",
};

/* A text of many families, with their series mixed */
static bool fuzz_seed_families(size_t families, size_t series)
{
    size_t alloc = (families + series) * 96;
    size_t size = 0;

    char *text = malloc(alloc);
    if (text == NULL)
        return false;

    for (size_t i = 0; i < families; i++)
        size += (size_t)snprintf(text + size, alloc - size, "# TYPE m%zu %s\n", i,
                                 (i % 2) == 0 ? "gauge" : "counter");
    for (size_t i = 0; i < series; i++)
        size += (size_t)snprintf(text + size, alloc - size,
                                 "m%" PRIu64 "{host=\"h%" PRIu64 "\",cpu=\"%zu\"} %" PRIu64 "\n",
                                 fuzz_rnd() % families, fuzz_rnd() % 10, i, fuzz_rnd() % 100000);

    bool added = fuzz_corpus_add((const uint8_t *)text, size);
    free(text);

    return added;
}

int main(int argc, char **argv)
{
    int status = fuzz_options(argc, argv, "crash-parser.bin");
    if (status != 0)
        return status;

    bool added = fuzz_seed_families(12, 40);
    for (size_t i = 0; i < (sizeof(fuzz_seeds) / sizeof(fuzz_seeds[0])); i++)
        added = fuzz_corpus_add((const uint8_t *)fuzz_seeds[i], strlen(fuzz_seeds[i])) && added;
    if (!added) {
        fprintf(stderr, "a text to start with cannot be added\n");
        return 1;
    }

    return fuzz_loop();
}

#endif
