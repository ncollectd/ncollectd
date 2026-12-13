// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Benchmark of the compression of the blocks with real series.
 *
 * It reads a dump of metrics in the OpenMetrics text format, the one of
 * the plugin write_file with "format-metric openmetrics text", from a file
 * or from the standard input:
 *
 *   zstd -dc host.om.zst | bench_libmdb_codec
 *
 * and for every type of value it shows the size of the blocks with several
 * numbers of points per block, the encodings that are used, what every
 * encoding saves, the time to encode and to decode, and the memory of the
 * series in memory.
 *
 * The dump does not have the type of the values, only if a metric is a
 * counter or a gauge: a metric is of doubles if some value of some of its
 * series is not written as an integer. */

#include "libmdb/block.h"
#include "libmdb/codec.h"
#include "libmdb/inmemory.h"
#include "libmql/cfunction.h"

#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define NUM_TYPES (MDB_VALUE_TYPE_INFO + 1)
#define NUM_INT_MODES (MDB_CODEC_INT_DELTA_PFOR + 1)
#define NUM_VALUE_CODECS (MDB_CODEC_VALUE_ALP + 1)

/* Points per metric kept in memory in the last tables: one hour every 5 seconds */
#define MEMORY_POINTS 720

static const char *type_names[NUM_TYPES + 1] = {
    "gauge float64", "gauge int64", "counter uint64", "counter float64", "bool", "info", "all",
};

static const char *int_mode_names[NUM_INT_MODES] = {
    "RAW", "CONST", "CONST_DELTA", "FOR", "DELTA_FOR", "DELTA2_FOR", "RLE", "DELTA_RLE",
    "DELTA_PFOR",
};

static const char *value_codec_names[NUM_VALUE_CODECS] = {
    "NONE", "INT", "BITMAP", "FLOAT_RAW", "ALP",
};

typedef enum {
    FAMILY_GAUGE,
    FAMILY_COUNTER,
    FAMILY_STATESET,
    FAMILY_INFO,
} family_type_t;

typedef struct {
    char *name;
    family_type_t type;
    bool has_float;
    /* of its blocks, with the points per block of the families table */
    uint64_t points;
    uint64_t bytes;
    size_t series;
} bench_family_t;

typedef struct {
    char *key;
    bench_family_t *family;
    uint64_t *times;
    uint64_t *values; /* integers, or the bits of doubles */
    size_t num;
    size_t size;
    bool is_float;
    bool is_negative; /* the integers have sign */
    mdb_value_type_t type;
} bench_series_t;

/* Hash table of pointers with the name as key */
typedef struct {
    void **slots;
    size_t size;
    size_t num;
} bench_table_t;

static bench_table_t families;
static bench_table_t series;

static uint64_t hash_str(const char *str, size_t len)
{
    uint64_t hash = 0xcbf29ce484222325ULL;
    for (size_t i = 0; i < len; i++) {
        hash ^= (uint8_t)str[i];
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

static void *xcalloc(size_t num, size_t size)
{
    void *ptr = calloc(num, size);
    if (ptr == NULL) {
        fprintf(stderr, "out of memory\n");
        exit(1);
    }
    return ptr;
}

static char *xstrndup(const char *str, size_t len)
{
    char *dup = xcalloc(len + 1, 1);
    memcpy(dup, str, len);
    return dup;
}

static const char *table_key(const bench_table_t *table, const void *item)
{
    if (table == &families)
        return ((const bench_family_t *)item)->name;
    return ((const bench_series_t *)item)->key;
}

static void **table_slot(bench_table_t *table, const char *key, size_t len)
{
    size_t pos = hash_str(key, len) & (table->size - 1);
    while (table->slots[pos] != NULL) {
        const char *other = table_key(table, table->slots[pos]);
        if ((strncmp(other, key, len) == 0) && (other[len] == '\0'))
            break;
        pos = (pos + 1) & (table->size - 1);
    }
    return &table->slots[pos];
}

/* The slot of the key: with NULL if it is not in the table. */
static void **table_find(bench_table_t *table, const char *key, size_t len)
{
    if ((table->num + 1) * 2 > table->size) {
        bench_table_t bigger = {.size = table->size == 0 ? 1024 : table->size * 2, .num = table->num};
        bigger.slots = xcalloc(bigger.size, sizeof(*bigger.slots));
        for (size_t i = 0; i < table->size; i++) {
            if (table->slots[i] == NULL)
                continue;
            const char *other = table_key(table, table->slots[i]);
            /* the function to get the key depends on the address of the table */
            size_t pos = hash_str(other, strlen(other)) & (bigger.size - 1);
            while (bigger.slots[pos] != NULL)
                pos = (pos + 1) & (bigger.size - 1);
            bigger.slots[pos] = table->slots[i];
        }
        free(table->slots);
        table->slots = bigger.slots;
        table->size = bigger.size;
    }

    return table_slot(table, key, len);
}

static bench_family_t *family_get(const char *name, size_t len, bool create)
{
    void **slot = table_find(&families, name, len);
    if ((*slot == NULL) && create) {
        bench_family_t *family = xcalloc(1, sizeof(*family));
        family->name = xstrndup(name, len);
        *slot = family;
        families.num++;
    }
    return *slot;
}

/* The family of a sample: its name can have a suffix. */
static bench_family_t *family_of_sample(const char *name, size_t len)
{
    static const char *suffixes[] = {"_total", "_info", "_count", "_sum", "_bucket", "_created"};

    bench_family_t *family = family_get(name, len, false);
    if (family != NULL)
        return family;

    for (size_t i = 0; i < (sizeof(suffixes) / sizeof(suffixes[0])); i++) {
        size_t slen = strlen(suffixes[i]);
        if ((len > slen) && (memcmp(name + len - slen, suffixes[i], slen) == 0)) {
            family = family_get(name, len - slen, false);
            if (family != NULL)
                return family;
        }
    }

    /* without type: a gauge */
    return family_get(name, len, true);
}

static bool is_integer(const char *str, size_t len)
{
    size_t i = 0;
    if ((len > 0) && (str[0] == '-'))
        i++;
    if (i == len)
        return false;
    for (; i < len; i++) {
        if ((str[i] < '0') || (str[i] > '9'))
            return false;
    }
    return true;
}

static uint64_t double_bits(double value)
{
    uint64_t bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static void series_to_float(bench_series_t *s)
{
    if (s->is_float)
        return;
    for (size_t i = 0; i < s->num; i++) {
        double value = s->is_negative ? (double)(int64_t)s->values[i] : (double)s->values[i];
        s->values[i] = double_bits(value);
    }
    s->is_float = true;
}

static void parse_type(char *line)
{
    /* # TYPE name type: the type is the last word */
    char *name = line + strlen("# TYPE ");
    char *space = strrchr(name, ' ');
    if (space == NULL)
        return;

    bench_family_t *family = family_get(name, (size_t)(space - name), true);
    char *type = space + 1;
    if (strncmp(type, "counter", 7) == 0)
        family->type = FAMILY_COUNTER;
    else if (strncmp(type, "stateset", 8) == 0)
        family->type = FAMILY_STATESET;
    else if (strncmp(type, "info", 4) == 0)
        family->type = FAMILY_INFO;
    else
        family->type = FAMILY_GAUGE;
}

static size_t lines_skipped;
static size_t points_skipped;

static void parse_sample(char *line)
{
    /* name{label="value",...} value timestamp
     * The value and the time are the last words: the names of the labels,
     * and some names of metrics, can have spaces. */
    char *space = strrchr(line, ' ');
    if ((space == NULL) || (space == line)) {
        lines_skipped++;
        return;
    }

    char *end = NULL;
    errno = 0;
    uint64_t time = strtoull(space + 1, &end, 10);
    if ((end == (space + 1)) || (errno != 0)) {
        lines_skipped++;
        return;
    }
    if (*end == '.') /* seconds */
        time = (uint64_t)llround(strtod(space + 1, NULL) * 1000.0);

    char *value = space;
    while ((value > line) && (value[-1] != ' '))
        value--;
    size_t value_len = (size_t)(space - value);
    if ((value == line) || (value_len == 0)) {
        lines_skipped++;
        return;
    }
    size_t key_len = (size_t)(value - 1 - line);

    size_t name_len = 0;
    while ((name_len < key_len) && (line[name_len] != '{'))
        name_len++;
    if (name_len == 0) {
        lines_skipped++;
        return;
    }

    void **slot = table_find(&series, line, key_len);
    bench_series_t *s = *slot;
    if (s == NULL) {
        s = xcalloc(1, sizeof(*s));
        s->key = xstrndup(line, key_len);
        s->family = family_of_sample(line, name_len);
        s->family->series++;
        *slot = s;
        series.num++;
    }

    /* like the database: the points must be sorted by time */
    if ((s->num > 0) && (time <= s->times[s->num - 1])) {
        if (points_skipped < 5)
            fprintf(stderr, "point not sorted by time (%" PRIu64 " after %" PRIu64 "): %s\n",
                    time, s->times[s->num - 1], s->key);
        points_skipped++;
        return;
    }

    if (s->num == s->size) {
        s->size = s->size == 0 ? 64 : s->size * 2;
        s->times = realloc(s->times, s->size * sizeof(*s->times));
        s->values = realloc(s->values, s->size * sizeof(*s->values));
        if ((s->times == NULL) || (s->values == NULL)) {
            fprintf(stderr, "out of memory\n");
            exit(1);
        }
    }

    value[value_len] = '\0';
    uint64_t bits = 0;
    if (!s->is_float && is_integer(value, value_len)) {
        if (value[0] == '-') {
            if (!s->is_negative) {
                /* the integers until now are positive: the same bits */
                s->is_negative = true;
            }
            bits = (uint64_t)strtoll(value, NULL, 10);
        } else {
            bits = strtoull(value, NULL, 10);
        }
    } else {
        series_to_float(s);
        bits = double_bits(strtod(value, NULL));
        s->family->has_float = true;
    }

    s->times[s->num] = time;
    s->values[s->num] = bits;
    s->num++;
}

static void load(FILE *fp)
{
    char *line = NULL;
    size_t size = 0;
    ssize_t len = 0;

    while ((len = getline(&line, &size, fp)) > 0) {
        /* a dump that was cut: its last line is not complete */
        if (line[len - 1] != '\n') {
            lines_skipped++;
            break;
        }
        while ((len > 0) && ((line[len - 1] == '\n') || (line[len - 1] == '\r')))
            line[--len] = '\0';
        if (len == 0)
            continue;
        if (line[0] == '#') {
            if (strncmp(line, "# TYPE ", 7) == 0)
                parse_type(line);
            continue;
        }
        parse_sample(line);
    }
    free(line);

    /* The type of the values of every series */
    for (size_t i = 0; i < series.size; i++) {
        bench_series_t *s = series.slots[i];
        if (s == NULL)
            continue;

        bench_family_t *family = s->family;
        if (family->has_float)
            series_to_float(s);

        switch (family->type) {
        case FAMILY_COUNTER:
            s->type = s->is_float ? MDB_VALUE_TYPE_COUNTER_FLOAT64 : MDB_VALUE_TYPE_COUNTER_UINT64;
            break;
        case FAMILY_STATESET:
            s->type = MDB_VALUE_TYPE_BOOL;
            break;
        case FAMILY_INFO:
            s->type = MDB_VALUE_TYPE_INFO;
            break;
        default:
            s->type = s->is_float ? MDB_VALUE_TYPE_GAUGE_FLOAT64 : MDB_VALUE_TYPE_GAUGE_INT64;
            break;
        }
        if ((s->type == MDB_VALUE_TYPE_BOOL) && s->is_float)
            s->type = MDB_VALUE_TYPE_GAUGE_FLOAT64;
    }
}

static double now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

typedef struct {
    uint64_t blocks;
    uint64_t points;
    uint64_t header_bytes;
    uint64_t time_bytes;
    uint64_t value_bytes;
    uint64_t time_modes[NUM_INT_MODES];
    uint64_t value_codecs[NUM_VALUE_CODECS];
    uint64_t value_modes[NUM_INT_MODES]; /* of the integers of INT and of ALP */
    uint64_t alp_exceptions;
    uint64_t alp_points;
    uint64_t no_alp_bytes; /* bytes of the values without ALP */
    double encode_ns;
    double decode_ns;
    uint64_t errors;
    /* only in the total: the blocks with times that no block before had */
    uint64_t unique_times;
    uint64_t unique_time_bytes;
} stats_t;

/* Set of the hashes of the times of the blocks */
static uint64_t *time_hashes;
static size_t time_hashes_size;
static size_t time_hashes_num;

static bool time_hashes_add(uint64_t hash)
{
    if ((time_hashes_num + 1) * 2 > time_hashes_size) {
        size_t size = time_hashes_size == 0 ? 4096 : time_hashes_size * 2;
        uint64_t *hashes = xcalloc(size, sizeof(*hashes));
        for (size_t i = 0; i < time_hashes_size; i++) {
            if (time_hashes[i] == 0)
                continue;
            size_t pos = time_hashes[i] & (size - 1);
            while (hashes[pos] != 0)
                pos = (pos + 1) & (size - 1);
            hashes[pos] = time_hashes[i];
        }
        free(time_hashes);
        time_hashes = hashes;
        time_hashes_size = size;
    }

    if (hash == 0)
        hash = 1;
    size_t pos = hash & (time_hashes_size - 1);
    while (time_hashes[pos] != 0) {
        if (time_hashes[pos] == hash)
            return false;
        pos = (pos + 1) & (time_hashes_size - 1);
    }
    time_hashes[pos] = hash;
    time_hashes_num++;
    return true;
}

static void stats_add(stats_t *total, const stats_t *stats)
{
    total->blocks += stats->blocks;
    total->points += stats->points;
    total->header_bytes += stats->header_bytes;
    total->time_bytes += stats->time_bytes;
    total->value_bytes += stats->value_bytes;
    for (size_t i = 0; i < NUM_INT_MODES; i++) {
        total->time_modes[i] += stats->time_modes[i];
        total->value_modes[i] += stats->value_modes[i];
    }
    for (size_t i = 0; i < NUM_VALUE_CODECS; i++)
        total->value_codecs[i] += stats->value_codecs[i];
    total->alp_exceptions += stats->alp_exceptions;
    total->alp_points += stats->alp_points;
    total->no_alp_bytes += stats->no_alp_bytes;
    total->encode_ns += stats->encode_ns;
    total->decode_ns += stats->decode_ns;
    total->errors += stats->errors;
}

static uint64_t stats_bytes(const stats_t *stats)
{
    return stats->header_bytes + stats->time_bytes + stats->value_bytes;
}

/* Encode all the full blocks of block_points points of all the series.
 * With detail the blocks are decoded, to check them and to measure it. */
static void run(size_t block_points, stats_t stats[NUM_TYPES + 1], bool detail, bool by_family)
{
    mdb_point_value_t *values = xcalloc(block_points, sizeof(*values));
    mdb_point_value_t *dvalues = xcalloc(block_points, sizeof(*dvalues));
    uint64_t *dtimes = xcalloc(block_points, sizeof(*dtimes));
    double *doubles = xcalloc(block_points, sizeof(*doubles));
    uint8_t *buf = xcalloc(mdb_codec_int_bound(block_points), 1);

    memset(stats, 0, (NUM_TYPES + 1) * sizeof(*stats));

    free(time_hashes);
    time_hashes = NULL;
    time_hashes_size = 0;
    time_hashes_num = 0;
    uint64_t unique_times = 0;
    uint64_t unique_time_bytes = 0;

    for (size_t i = 0; i < series.size; i++) {
        bench_series_t *s = series.slots[i];
        if (s == NULL)
            continue;

        stats_t *st = &stats[s->type];
        bool is_float = (s->type == MDB_VALUE_TYPE_GAUGE_FLOAT64) ||
                        (s->type == MDB_VALUE_TYPE_COUNTER_FLOAT64);

        for (size_t pos = 0; (pos + block_points) <= s->num; pos += block_points) {
            const uint64_t *times = s->times + pos;
            for (size_t j = 0; j < block_points; j++)
                values[j].uint64 = s->values[pos + j];

            double start = now_ns();
            mdb_block_t *block = mdb_block_encode(s->type, block_points, times, values);
            st->encode_ns += now_ns() - start;
            if (block == NULL) {
                st->errors++;
                continue;
            }

            st->blocks++;
            st->points += block_points;
            st->header_bytes += offsetof(mdb_block_t, data);
            st->time_bytes += block->time_size;
            st->value_bytes += block->value_size;
            st->time_modes[block->data[0] % NUM_INT_MODES]++;
            st->value_codecs[block->codec % NUM_VALUE_CODECS]++;

            /* the series that are read at the same time have the same times */
            uint64_t hash = hash_str((const char *)block->data, block->time_size) ^
                            (block->time * 0x9e3779b97f4a7c15ULL);
            if (time_hashes_add(hash)) {
                unique_times++;
                unique_time_bytes += block->time_size;
            }

            const uint8_t *vdata = block->data + block->time_size;
            if (block->codec == MDB_CODEC_VALUE_INT) {
                st->value_modes[vdata[0] % NUM_INT_MODES]++;
            } else if (block->codec == MDB_CODEC_VALUE_ALP) {
                st->value_modes[vdata[3] % NUM_INT_MODES]++;
                st->alp_exceptions += (uint64_t)vdata[1] | ((uint64_t)vdata[2] << 8);
                st->alp_points += block_points;
            }

            if (by_family) {
                s->family->points += block_points;
                s->family->bytes += mdb_block_size(block);
            }

            if (detail) {
                start = now_ns();
                int status = mdb_block_decode_double(block, dtimes, doubles);
                st->decode_ns += now_ns() - start;

                /* the same points, with all their bits */
                if (status == 0)
                    status = mdb_block_decode(block, dtimes, dvalues);
                if (status != 0) {
                    st->errors++;
                } else if (memcmp(times, dtimes, block_points * sizeof(*times)) != 0) {
                    st->errors++;
                } else {
                    for (size_t j = 0; j < block_points; j++) {
                        uint64_t expect = values[j].uint64;
                        if (s->type == MDB_VALUE_TYPE_BOOL)
                            expect = expect != 0 ? 1 : 0;
                        if (s->type == MDB_VALUE_TYPE_INFO)
                            expect = 1;
                        if (dvalues[j].uint64 != expect) {
                            st->errors++;
                            break;
                        }
                    }
                }

                /* the size of the doubles without ALP */
                if (is_float) {
                    for (size_t j = 0; j < block_points; j++)
                        dtimes[j] = values[j].uint64;
                    size_t size = mdb_codec_int_encode(dtimes, block_points, buf,
                                                       mdb_codec_int_bound(block_points));
                    size_t raw_size = block_points * sizeof(uint64_t);
                    st->no_alp_bytes += size < raw_size ? size : raw_size;
                } else {
                    st->no_alp_bytes += block->value_size;
                }
            }

            free(block);
        }
    }

    for (size_t i = 0; i < NUM_TYPES; i++)
        stats_add(&stats[NUM_TYPES], &stats[i]);
    stats[NUM_TYPES].unique_times = unique_times;
    stats[NUM_TYPES].unique_time_bytes = unique_time_bytes;

    free(values);
    free(dvalues);
    free(dtimes);
    free(doubles);
    free(buf);
}

static double ratio(uint64_t num, uint64_t den)
{
    return den == 0 ? 0.0 : (double)num / (double)den;
}

static void print_sizes(size_t block_points, const stats_t stats[NUM_TYPES + 1])
{
    printf("\n== %zu points per block ==\n", block_points);
    printf("%-16s %9s %10s | %7s %7s %7s %7s | %7s | %8s %8s\n", "type", "blocks", "points",
           "header", "time", "value", "total", "ratio", "enc ns", "dec ns");
    printf("%-16s %9s %10s | %31s | %7s | %17s\n", "", "", "", "bytes per point", "", "per point");

    for (size_t i = 0; i <= NUM_TYPES; i++) {
        const stats_t *st = &stats[i];
        if (st->blocks == 0)
            continue;
        uint64_t bytes = stats_bytes(st);
        printf("%-16s %9" PRIu64 " %10" PRIu64 " | %7.3f %7.3f %7.3f %7.3f | %6.1fx | %8.1f %8.1f\n",
               type_names[i], st->blocks, st->points, ratio(st->header_bytes, st->points),
               ratio(st->time_bytes, st->points), ratio(st->value_bytes, st->points),
               ratio(bytes, st->points), ratio(st->points * 16, bytes),
               st->encode_ns / (double)st->points, st->decode_ns / (double)st->points);
        if (st->errors > 0)
            printf("  ERRORS: %" PRIu64 " blocks were not the same ones when decoded\n",
                   st->errors);
    }

    const stats_t *all = &stats[NUM_TYPES];
    uint64_t shared = all->header_bytes + all->value_bytes + all->unique_time_bytes +
                      all->blocks * 8;
    printf("blocks with times that no other block has: %" PRIu64 " of %" PRIu64 " (%.2f%%). "
           "If the blocks shared them,\nwith a pointer of 8 bytes in every block: "
           "%.3f bytes per point, %.1fx\n", all->unique_times, all->blocks,
           100.0 * ratio(all->unique_times, all->blocks), ratio(shared, all->points),
           ratio(all->points * 16, shared));
}

static void print_modes(const stats_t stats[NUM_TYPES + 1])
{
    printf("\nEncoding of the times, %% of the blocks:\n%-16s", "type");
    for (size_t m = 0; m < NUM_INT_MODES; m++)
        printf(" %11s", int_mode_names[m]);
    printf("\n");
    for (size_t i = 0; i <= NUM_TYPES; i++) {
        const stats_t *st = &stats[i];
        if (st->blocks == 0)
            continue;
        printf("%-16s", type_names[i]);
        for (size_t m = 0; m < NUM_INT_MODES; m++)
            printf(" %10.2f%%", 100.0 * ratio(st->time_modes[m], st->blocks));
        printf("\n");
    }

    printf("\nEncoding of the values, %% of the blocks:\n%-16s", "type");
    for (size_t m = 0; m < NUM_VALUE_CODECS; m++)
        printf(" %11s", value_codec_names[m]);
    printf(" %14s\n", "ALP exceptions");
    for (size_t i = 0; i <= NUM_TYPES; i++) {
        const stats_t *st = &stats[i];
        if (st->blocks == 0)
            continue;
        printf("%-16s", type_names[i]);
        for (size_t m = 0; m < NUM_VALUE_CODECS; m++)
            printf(" %10.2f%%", 100.0 * ratio(st->value_codecs[m], st->blocks));
        if (st->alp_points > 0)
            printf(" %13.3f%%", 100.0 * ratio(st->alp_exceptions, st->alp_points));
        printf("\n");
    }

    printf("\nEncoding of the integers of the values (INT and ALP), %% of their blocks:\n%-16s",
           "type");
    for (size_t m = 0; m < NUM_INT_MODES; m++)
        printf(" %11s", int_mode_names[m]);
    printf("\n");
    for (size_t i = 0; i <= NUM_TYPES; i++) {
        const stats_t *st = &stats[i];
        uint64_t blocks = st->value_codecs[MDB_CODEC_VALUE_INT] +
                          st->value_codecs[MDB_CODEC_VALUE_ALP];
        if (blocks == 0)
            continue;
        printf("%-16s", type_names[i]);
        for (size_t m = 0; m < NUM_INT_MODES; m++)
            printf(" %10.2f%%", 100.0 * ratio(st->value_modes[m], blocks));
        printf("\n");
    }
}

/* What every encoding saves: the size of all the blocks without it. */
static void print_ablation(size_t block_points, const stats_t all[NUM_TYPES + 1])
{
    static stats_t stats[NUM_TYPES + 1];

    printf("\nSize of the blocks of %zu points without one encoding, "
           "%% over the size with all of them:\n%-16s", block_points, "without");
    for (size_t i = 0; i <= NUM_TYPES; i++) {
        if (all[i].blocks > 0)
            printf(" %15s", type_names[i]);
    }
    printf("\n");

    for (size_t m = 1; m < NUM_INT_MODES; m++) {
        uint32_t prev = mdb_codec_int_set_modes(~((uint32_t)1 << m));
        run(block_points, stats, false, false);
        mdb_codec_int_set_modes(prev);

        printf("%-16s", int_mode_names[m]);
        for (size_t i = 0; i <= NUM_TYPES; i++) {
            if (all[i].blocks == 0)
                continue;
            double before = (double)stats_bytes(&all[i]);
            double after = (double)stats_bytes(&stats[i]);
            printf(" %+14.2f%%", 100.0 * (after - before) / before);
        }
        printf("\n");
    }

    printf("%-16s", "ALP");
    for (size_t i = 0; i <= NUM_TYPES; i++) {
        if (all[i].blocks == 0)
            continue;
        double before = (double)stats_bytes(&all[i]);
        double after = before - (double)all[i].value_bytes + (double)all[i].no_alp_bytes;
        printf(" %+14.2f%%", 100.0 * (after - before) / before);
    }
    printf("\n");

    /* only the frames of reference: the first version of the encoder */
    uint32_t prev = mdb_codec_int_set_modes(~(((uint32_t)1 << MDB_CODEC_INT_RLE) |
                                              ((uint32_t)1 << MDB_CODEC_INT_DELTA_RLE) |
                                              ((uint32_t)1 << MDB_CODEC_INT_DELTA_PFOR)));
    run(block_points, stats, false, false);
    mdb_codec_int_set_modes(prev);
    printf("%-16s", "RLE and PFOR");
    for (size_t i = 0; i <= NUM_TYPES; i++) {
        if (all[i].blocks == 0)
            continue;
        double before = (double)stats_bytes(&all[i]);
        double after = (double)stats_bytes(&stats[i]);
        printf(" %+14.2f%%", 100.0 * (after - before) / before);
    }
    printf("\n");
}

static int family_cmp(const void *a, const void *b)
{
    const bench_family_t *fa = *(bench_family_t *const *)a;
    const bench_family_t *fb = *(bench_family_t *const *)b;
    if (fa->bytes != fb->bytes)
        return fa->bytes < fb->bytes ? 1 : -1;
    return strcmp(fa->name, fb->name);
}

static void print_families(size_t block_points, uint64_t total_bytes)
{
    bench_family_t **list = xcalloc(families.num + 1, sizeof(*list));
    size_t num = 0;
    for (size_t i = 0; i < families.size; i++) {
        bench_family_t *family = families.slots[i];
        if ((family != NULL) && (family->points > 0))
            list[num++] = family;
    }
    qsort(list, num, sizeof(*list), family_cmp);

    printf("\nMetrics with more bytes, blocks of %zu points:\n", block_points);
    printf("%8s %9s %7s %7s  %s\n", "series", "points", "b/point", "% bytes", "metric");
    for (size_t i = 0; (i < num) && (i < 25); i++) {
        bench_family_t *family = list[i];
        printf("%8zu %9" PRIu64 " %7.3f %6.2f%%  %s%s\n", family->series, family->points,
               ratio(family->bytes, family->points),
               100.0 * ratio(family->bytes, total_bytes), family->name,
               family->has_float ? " (float)" : "");
    }

    free(list);
}

/* The memory of the series in the database, with MEMORY_POINTS points per
 * metric: the head and the sealed blocks. */
static void print_memory(size_t length)
{
    struct {
        uint64_t series;
        uint64_t points;
        uint64_t bytes;
        uint64_t blocks_bytes;
    } mem_stats[NUM_TYPES + 1];
    memset(mem_stats, 0, sizeof(mem_stats));

    inmemory_t mem = {.length = length};
    if (inmemory_init(&mem) != 0)
        return;

    double insert_ns = 0;
    uint64_t inserts = 0;
    double fetch_ns = 0;
    uint64_t fetches = 0;

    for (size_t i = 0; i < series.size; i++) {
        bench_series_t *s = series.slots[i];
        if (s == NULL)
            continue;

        inmemory_entry_t *entry = inmemory_entry_alloc(&mem, 0);
        if (entry == NULL)
            continue;

        double start = now_ns();
        for (size_t j = 0; j < s->num; j++) {
            mdb_value_t value = {.type = s->type};
            if (s->type == MDB_VALUE_TYPE_BOOL)
                value.boolean = s->values[j] != 0;
            else
                value.uint64 = s->values[j];
            inmemory_insert(&mem, entry, s->times[j], 0, value);
        }
        insert_ns += now_ns() - start;
        inserts += s->num;

        /* a query of the last minute: it reads the head */
        if (s->num > 0) {
            double value = 0;
            start = now_ns();
            inmemory_fetch(&mem, MQL_CF_AVG, 0, entry, &value, 0, s->times[s->num - 1],
                           60000, 0);
            fetch_ns += now_ns() - start;
            fetches++;
        }

        size_t size = inmemory_entry_size(&mem, entry);
        size_t blocks_bytes = 0;
        mdb_block_t **blocks = inmemory_entry_blocks(&mem, entry);
        for (size_t j = 0; j < entry->blocks_num; j++)
            blocks_bytes += mdb_block_size(blocks[(entry->blocks_start + j) % mem.max_blocks]);

        for (size_t t = s->type;; t = NUM_TYPES) {
            mem_stats[t].series++;
            mem_stats[t].points += inmemory_entry_points(entry);
            mem_stats[t].bytes += size;
            mem_stats[t].blocks_bytes += blocks_bytes;
            if (t == NUM_TYPES)
                break;
        }

        inmemory_entry_free(&mem, entry);
    }

    printf("\n== Memory of the series: %zu points per metric, blocks of %zu points ==\n",
           mem.length, mem.head_length);
    printf("The head is the entry of the series, with the newest points that are not in a "
           "block.\n");
    printf("%-16s %8s %10s | %10s %10s %10s | %9s | %7s %7s\n", "type", "series", "points",
           "head", "blocks", "total", "head/ser", "b/point", "ratio");
    for (size_t i = 0; i <= NUM_TYPES; i++) {
        if (mem_stats[i].series == 0)
            continue;
        uint64_t head = mem_stats[i].bytes - mem_stats[i].blocks_bytes;
        printf("%-16s %8" PRIu64 " %10" PRIu64 " | %10" PRIu64 " %10" PRIu64 " %10" PRIu64
               " | %9.1f | %7.3f %6.1fx\n", type_names[i], mem_stats[i].series,
               mem_stats[i].points, head, mem_stats[i].blocks_bytes, mem_stats[i].bytes,
               ratio(head, mem_stats[i].series),
               ratio(mem_stats[i].bytes, mem_stats[i].points),
               ratio(mem_stats[i].points * 16, mem_stats[i].bytes));
    }
    printf("Insert: %.1f ns per point, with the blocks that are sealed. "
           "Query of the last minute: %.1f ns per series.\n",
           insert_ns / (double)(inserts == 0 ? 1 : inserts),
           fetch_ns / (double)(fetches == 0 ? 1 : fetches));
}

int main(int argc, char **argv)
{
    static const size_t block_sizes[] = {32, 64, 128, 256, 512};
    static stats_t stats[NUM_TYPES + 1];
    static stats_t detail[NUM_TYPES + 1];

    FILE *fp = stdin;
    if (argc > 1) {
        fp = fopen(argv[1], "r");
        if (fp == NULL) {
            fprintf(stderr, "cannot open %s: %s\n", argv[1], strerror(errno));
            return 1;
        }
    }

    load(fp);
    if (fp != stdin)
        fclose(fp);

    uint64_t points = 0;
    size_t max_points = 0;
    size_t num_series[NUM_TYPES] = {0};
    uint64_t min_time = UINT64_MAX;
    uint64_t max_time = 0;
    for (size_t i = 0; i < series.size; i++) {
        bench_series_t *s = series.slots[i];
        if ((s == NULL) || (s->num == 0))
            continue;
        points += s->num;
        num_series[s->type]++;
        if (s->num > max_points)
            max_points = s->num;
        if (s->times[0] < min_time)
            min_time = s->times[0];
        if (s->times[s->num - 1] > max_time)
            max_time = s->times[s->num - 1];
    }

    if (points == 0) {
        fprintf(stderr, "no points\n");
        return 1;
    }

    printf("%zu metrics, %zu series, %" PRIu64 " points in %.1f minutes, up to %zu points "
           "per series\n", families.num, series.num, points,
           (double)(max_time - min_time) / 60000.0, max_points);
    printf("lines not parsed: %zu, points not sorted by time: %zu\n",
           lines_skipped, points_skipped);
    printf("series:");
    for (size_t i = 0; i < NUM_TYPES; i++)
        printf(" %s %zu%s", type_names[i], num_series[i], i + 1 < NUM_TYPES ? "," : "\n");
    printf("Without compression a point has 16 bytes: its time and its value. "
           "Only full blocks are encoded.\n");

    for (size_t i = 0; i < (sizeof(block_sizes) / sizeof(block_sizes[0])); i++) {
        bool is_default = block_sizes[i] == MDB_BLOCK_POINTS;

        /* the first time warms the caches: the times are the ones of the second */
        run(block_sizes[i], stats, true, false);
        run(block_sizes[i], stats, true, is_default);
        if (stats[NUM_TYPES].blocks == 0)
            continue;

        print_sizes(block_sizes[i], stats);
        if (is_default)
            memcpy(detail, stats, sizeof(detail));
    }

    if (detail[NUM_TYPES].blocks > 0) {
        printf("\n== Detail of the blocks of %d points ==\n", MDB_BLOCK_POINTS);
        print_modes(detail);
        print_ablation(MDB_BLOCK_POINTS, detail);
        print_families(MDB_BLOCK_POINTS, stats_bytes(&detail[NUM_TYPES]));
    }

    /* the default of the database, some 5 minutes, and an hour */
    static const size_t memory_points[] = {64, MEMORY_POINTS};
    for (size_t i = 0; i < (sizeof(memory_points) / sizeof(memory_points[0])); i++) {
        print_memory(memory_points[i]);
    }

    return 0;
}
