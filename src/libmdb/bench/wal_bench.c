// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Benchmark of the WAL with the metrics of a host, in the text format that
 * the plugin write_file writes:
 *
 *   zstd -dc host.om.zst | head -n 3000000 | bench_libmdb_wal [-f] [-x PREFIX] [directory]
 *
 * The points that are together with the same time are a read of a plugin:
 * what an agent sends, or inserts, at once. They are written in a segment
 * of the WAL, in a new directory of the given one that is deleted at the
 * end, in every way that the database has:
 *
 * - as samples of a list: the series of a read are always the same ones;
 * - as points, with a record per read;
 * - as points, with a record per family: what mdb_insert_metric_family
 *   does;
 * - as points, with a record per point: what mdb_insert_metric does.
 *
 * The segment is synchronized when the time of the points has grown a
 * second, and it is read after it is written.
 *
 * The type of the values of a series is the one of its family: integers if
 * no value of the family has decimals. With -f the gauges are always
 * float64, that is what most of the plugins give. With -x the series whose
 * name starts with the prefix are not used.
 */

#include "ncollectd.h"
#include "libmdb/io.h"
#include "libmdb/mdb.h"
#include "libmdb/wal.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define INTERVAL 5000

typedef struct {
    char *name;
    bool counter;
    bool has_float;
    uint64_t hash;
} bench_family_t;

typedef struct {
    char *key;
    uint32_t family;
    uint64_t hash;
} bench_series_t;

typedef struct {
    uint32_t series;
    bool is_int;
    uint64_t time;
    uint64_t ibits;
    double value;
} bench_sample_t;

/* A list: the series of a read, in their order. */
typedef struct {
    uint64_t hash;
    size_t num;
    mdb_wal_list_t wal;
} bench_list_t;

static bench_family_t *families;
static size_t families_num;
static size_t families_alloc;
static uint32_t *families_table;
static size_t families_table_size = 1 << 16;

static bench_series_t *series;
static size_t series_num;
static size_t series_alloc;
static uint32_t *series_table;
static size_t series_table_size = 1 << 21;

static bench_sample_t *samples;
static size_t samples_num;
static size_t samples_alloc;

static bench_list_t *lists;
static size_t lists_num;
static size_t lists_alloc;

static bool gauges_float;
static const char *skip_prefix;
static size_t lines_skipped;

static uint64_t hash_str(const char *str, size_t len)
{
    uint64_t hash = 0xcbf29ce484222325ULL;

    for (size_t i = 0; i < len; i++) {
        hash ^= (uint8_t)str[i];
        hash *= 0x100000001b3ULL;
    }

    return hash;
}

static void *xrealloc(void *ptr, size_t size)
{
    void *tmp = realloc(ptr, size);
    if (tmp == NULL) {
        fprintf(stderr, "out of memory\n");
        exit(EXIT_FAILURE);
    }
    return tmp;
}

static char *xstrndup(const char *str, size_t len)
{
    char *copy = xrealloc(NULL, len + 1);
    memcpy(copy, str, len);
    copy[len] = '\0';
    return copy;
}

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static uint32_t family_get(const char *name, size_t len, bool counter)
{
    uint64_t hash = hash_str(name, len);
    size_t slot = (size_t)(hash & (families_table_size - 1));

    while (families_table[slot] != 0) {
        bench_family_t *family = &families[families_table[slot] - 1];
        if ((family->hash == hash) && (strlen(family->name) == len) &&
            (memcmp(family->name, name, len) == 0))
            return families_table[slot] - 1;
        slot = (slot + 1) & (families_table_size - 1);
    }

    if (families_num == families_alloc) {
        families_alloc = families_alloc == 0 ? 1024 : families_alloc * 2;
        families = xrealloc(families, families_alloc * sizeof(*families));
    }
    if (families_num >= (families_table_size / 2)) {
        fprintf(stderr, "too many families\n");
        exit(EXIT_FAILURE);
    }

    families[families_num] = (bench_family_t){.name = xstrndup(name, len), .counter = counter,
                                              .hash = hash};
    families_table[slot] = (uint32_t)(++families_num);

    return (uint32_t)(families_num - 1);
}

static uint32_t series_get(const char *key, size_t len, uint32_t family)
{
    uint64_t hash = hash_str(key, len);
    size_t slot = (size_t)(hash & (series_table_size - 1));

    while (series_table[slot] != 0) {
        bench_series_t *s = &series[series_table[slot] - 1];
        if ((s->hash == hash) && (strlen(s->key) == len) && (memcmp(s->key, key, len) == 0))
            return series_table[slot] - 1;
        slot = (slot + 1) & (series_table_size - 1);
    }

    if (series_num == series_alloc) {
        series_alloc = series_alloc == 0 ? 4096 : series_alloc * 2;
        series = xrealloc(series, series_alloc * sizeof(*series));
    }
    if (series_num >= (series_table_size / 2)) {
        fprintf(stderr, "too many series\n");
        exit(EXIT_FAILURE);
    }

    series[series_num] = (bench_series_t){.key = xstrndup(key, len), .family = family,
                                          .hash = hash};
    series_table[slot] = (uint32_t)(++series_num);

    return (uint32_t)(series_num - 1);
}

static bool is_integer(const char *str, size_t len)
{
    size_t i = (len > 0) && (str[0] == '-') ? 1 : 0;

    if ((i == len) || (len > 19))
        return false;

    for (; i < len; i++) {
        if ((str[i] < '0') || (str[i] > '9'))
            return false;
    }

    return true;
}

/* The lines of the standard input: the types of the families, and the
 * samples, that are of the last family if their name starts with its
 * name. */
static void load(void)
{
    char *line = NULL;
    size_t line_alloc = 0;
    ssize_t len = 0;
    uint32_t family = UINT32_MAX;

    while ((len = getline(&line, &line_alloc, stdin)) > 0) {
        while ((len > 0) && ((line[len - 1] == '\n') || (line[len - 1] == '\r')))
            line[--len] = '\0';

        if (strncmp(line, "# TYPE ", 7) == 0) {
            char *name = line + 7;
            char *type = strchr(name, ' ');
            if (type != NULL)
                family = family_get(name, (size_t)(type - name),
                                    strcmp(type + 1, "counter") == 0);
            continue;
        }

        if ((len == 0) || (line[0] == '#'))
            continue;

        /* name{label="value",...} value timestamp: the value and the time
         * are the last words */
        char *space = strrchr(line, ' ');
        char *value = space;
        while ((value != NULL) && (value > line) && (value[-1] != ' '))
            value--;
        if ((space == NULL) || (value == NULL) || (value == line) || (value == space)) {
            lines_skipped++;
            continue;
        }
        size_t key_len = (size_t)(value - 1 - line);
        size_t value_len = (size_t)(space - value);
        *space = '\0';

        if ((skip_prefix != NULL) && (strncmp(line, skip_prefix, strlen(skip_prefix)) == 0))
            continue;

        size_t name_len = 0;
        while ((name_len < key_len) && (line[name_len] != '{'))
            name_len++;

        uint32_t sample_family = family;
        if ((family == UINT32_MAX) ||
            (strncmp(line, families[family].name, strlen(families[family].name)) != 0))
            sample_family = family_get(line, name_len, false);

        if (samples_num == samples_alloc) {
            samples_alloc = samples_alloc == 0 ? (1 << 20) : samples_alloc * 2;
            samples = xrealloc(samples, samples_alloc * sizeof(*samples));
        }

        bench_sample_t *sample = &samples[samples_num++];
        sample->series = series_get(line, key_len, sample_family);
        sample->time = strtoull(space + 1, NULL, 10);
        sample->is_int = is_integer(value, value_len);
        sample->value = strtod(value, NULL);
        sample->ibits = !sample->is_int ? 0
                      : value[0] == '-' ? (uint64_t)strtoll(value, NULL, 10)
                                        : strtoull(value, NULL, 10);
        if (!sample->is_int)
            families[series[sample->series].family].has_float = true;
    }

    free(line);
}

static uint8_t series_type(uint32_t s)
{
    const bench_family_t *family = &families[series[s].family];

    if (family->counter)
        return family->has_float ? MDB_VALUE_TYPE_COUNTER_FLOAT64 : MDB_VALUE_TYPE_COUNTER_UINT64;

    return family->has_float || gauges_float ? MDB_VALUE_TYPE_GAUGE_FLOAT64
                                             : MDB_VALUE_TYPE_GAUGE_INT64;
}

static uint64_t sample_bits(const bench_sample_t *sample, uint8_t type)
{
    if ((type == MDB_VALUE_TYPE_COUNTER_UINT64) || (type == MDB_VALUE_TYPE_GAUGE_INT64))
        return sample->ibits;

    uint64_t bits = 0;
    memcpy(&bits, &sample->value, sizeof(bits));

    return bits;
}

typedef enum {
    MODE_LIST,
    MODE_READ,
    MODE_FAMILY,
    MODE_POINT,
} bench_mode_t;

typedef struct {
    uint64_t records;
    uint64_t points;
    uint64_t bytes;
    uint64_t syncs;
    double append;
    double sync;
    double read;
    uint64_t read_points;
} bench_result_t;

static bench_list_t *list_get(const uint64_t *ids, size_t n)
{
    uint64_t hash = hash_str((const char *)ids, n * sizeof(*ids));

    for (size_t i = 0; i < lists_num; i++) {
        if ((lists[i].hash == hash) && (lists[i].num == n))
            return &lists[i];
    }

    if (lists_num == lists_alloc) {
        lists_alloc = lists_alloc == 0 ? 256 : lists_alloc * 2;
        lists = xrealloc(lists, lists_alloc * sizeof(*lists));
    }

    bench_list_t *list = &lists[lists_num++];
    *list = (bench_list_t){.hash = hash, .num = n};
    list->wal.prev = xrealloc(NULL, n * sizeof(*list->wal.prev));
    memset(list->wal.prev, 0, n * sizeof(*list->wal.prev));

    return list;
}

static int count_points(void *ctx, size_t n, __attribute__((unused)) const uint64_t *ids,
                        __attribute__((unused)) const uint64_t *times,
                        __attribute__((unused)) const uint64_t *types,
                        __attribute__((unused)) const uint64_t *intervals,
                        __attribute__((unused)) const uint64_t *values)
{
    *(uint64_t *)ctx += n;
    return 0;
}

/* Delete a directory with all that it has. */
static void remove_tree(const char *path)
{
    DIR *dir = opendir(path);

    if (dir != NULL) {
        struct dirent *entry = NULL;
        while ((entry = readdir(dir)) != NULL) {
            char name[4600];
            struct stat st;

            if ((strcmp(entry->d_name, ".") == 0) || (strcmp(entry->d_name, "..") == 0))
                continue;
            snprintf(name, sizeof(name), "%s/%s", path, entry->d_name);
            if ((lstat(name, &st) == 0) && S_ISDIR(st.st_mode))
                remove_tree(name);
            else
                unlink(name);
        }
        closedir(dir);
    }

    rmdir(path);
}

/* Write all the samples in a segment, and read it. */
static int run(const char *dir, bench_mode_t mode, bench_result_t *result)
{
    static const uint8_t uuid[WAL_UUID_SIZE] = {1, 2, 3, 4, 5, 6, 7, 8,
                                                9, 10, 11, 12, 13, 14, 15, 16};
    mdb_io_t *io = mdb_io_posix();
    char path[4200];
    mdb_wal_t *wal = NULL;

    memset(result, 0, sizeof(*result));

    snprintf(path, sizeof(path), "%s/wal", dir);
    int status = mdb_io_mkdir(io, dir);
    if (status == 0)
        status = mdb_io_mkdir(io, path);
    if (status == 0)
        status = mdb_wal_segment_create(io, dir, uuid, 1);
    if (status == 0)
        status = mdb_wal_open(io, dir, uuid, 1, 0, &wal);

    size_t max = 1 << 16;
    uint64_t *ids = xrealloc(NULL, max * sizeof(*ids));
    uint64_t *times = xrealloc(NULL, max * sizeof(*times));
    uint64_t *intervals = xrealloc(NULL, max * sizeof(*intervals));
    uint64_t *values = xrealloc(NULL, max * sizeof(*values));
    uint8_t *types = xrealloc(NULL, max);

    uint64_t synced_time = samples_num > 0 ? samples[0].time : 0;
    size_t first = 0;
    while ((status == 0) && (first < samples_num)) {
        /* the points of the record: the ones of a read, of a family of a
         * read, or one */
        size_t last = first + 1;
        while ((mode != MODE_POINT) && (last < samples_num) && ((last - first) < max) &&
               (samples[last].time == samples[first].time) &&
               ((mode != MODE_FAMILY) ||
                (series[samples[last].series].family == series[samples[first].series].family)))
            last++;

        size_t n = last - first;
        for (size_t i = 0; i < n; i++) {
            const bench_sample_t *sample = &samples[first + i];
            ids[i] = (uint64_t)sample->series + 1;
            times[i] = sample->time;
            intervals[i] = INTERVAL;
            types[i] = series_type(sample->series);
            values[i] = sample_bits(sample, types[i]);
        }

        double start = now();
        if (mode == MODE_LIST)
            status = mdb_wal_append_sample(wal, &list_get(ids, n)->wal, n, ids, types, intervals,
                                           times[0], values, NULL);
        else
            status = mdb_wal_append_points(wal, n, ids, times, types, intervals, values, NULL);
        result->append += now() - start;
        result->points += n;

        if ((status == 0) && (samples[first].time >= (synced_time + 1000))) {
            start = now();
            status = mdb_wal_sync(wal, NULL);
            result->sync += now() - start;
            result->syncs++;
            synced_time = samples[first].time;
        }

        first = last;
    }

    if (status == 0)
        status = mdb_wal_sync(wal, NULL);
    result->bytes = mdb_wal_size(wal);
    mdb_wal_close(wal);

    if (status == 0) {
        mdb_wal_reader_t reader = {.points = count_points};
        mdb_wal_read_t info = {0};
        double start = now();
        status = mdb_wal_read(io, dir, uuid, 1, &reader, &result->read_points, &info);
        result->read = now() - start;
        result->records = info.records;
    }

    free(ids);
    free(times);
    free(intervals);
    free(values);
    free(types);
    for (size_t i = 0; i < lists_num; i++)
        free(lists[i].wal.prev);
    lists_num = 0;

    remove_tree(dir);

    return status;
}

int main(int argc, char **argv)
{
    const char *base = ".";

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-f") == 0) {
            gauges_float = true;
        } else if ((strcmp(argv[i], "-x") == 0) && ((i + 1) < argc)) {
            skip_prefix = argv[++i];
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "usage: %s [-f] [-x PREFIX] [directory] < metrics\n", argv[0]);
            return EXIT_FAILURE;
        } else {
            base = argv[i];
        }
    }

    families_table = calloc(families_table_size, sizeof(*families_table));
    series_table = calloc(series_table_size, sizeof(*series_table));
    if ((families_table == NULL) || (series_table == NULL))
        return EXIT_FAILURE;

    load();
    if (samples_num == 0) {
        fprintf(stderr, "no samples in the standard input\n");
        return EXIT_FAILURE;
    }

    /* the reads, and their sizes */
    size_t reads = 0;
    size_t biggest = 0;
    size_t lists_of_reads = 0;
    for (size_t first = 0; first < samples_num;) {
        size_t last = first + 1;
        while ((last < samples_num) && (samples[last].time == samples[first].time))
            last++;
        if ((last - first) > biggest)
            biggest = last - first;
        reads++;
        first = last;
    }
    size_t types[6] = {0};
    for (size_t s = 0; s < series_num; s++)
        types[series_type((uint32_t)s)]++;

    printf("%zu points of %zu series of %zu families, in %zu reads: %.0f points per read, "
           "%zu the biggest one\n", samples_num, series_num, families_num, reads,
           (double)samples_num / (double)reads, biggest);
    printf("series: %zu gauge float64, %zu gauge int64, %zu counter uint64, %zu counter "
           "float64%s%s\n", types[MDB_VALUE_TYPE_GAUGE_FLOAT64], types[MDB_VALUE_TYPE_GAUGE_INT64],
           types[MDB_VALUE_TYPE_COUNTER_UINT64], types[MDB_VALUE_TYPE_COUNTER_FLOAT64],
           skip_prefix != NULL ? ", without " : "", skip_prefix != NULL ? skip_prefix : "");
    if (lines_skipped > 0)
        printf("%zu lines are not samples\n", lines_skipped);
    (void)lists_of_reads;

    static const struct {
        bench_mode_t mode;
        const char *name;
    } modes[] = {
        {MODE_LIST,   "samples of lists      "},
        {MODE_READ,   "points, a read        "},
        {MODE_FAMILY, "points, a family      "},
        {MODE_POINT,  "points, one by one    "},
    };

    char dir[4096];
    snprintf(dir, sizeof(dir), "%s/bench_libmdb_wal.%d", base, (int)getpid());

    printf("\nrecords of               records       bytes  per point   write ns/point  "
           "read ns/point   sync ms\n");
    for (size_t m = 0; m < (sizeof(modes) / sizeof(modes[0])); m++) {
        bench_result_t result;
        int status = run(dir, modes[m].mode, &result);
        if ((status != 0) || (result.read_points != result.points)) {
            fprintf(stderr, "%s: %s\n", modes[m].name,
                    status != 0 ? strerror(status) : "not all the points are read");
            return EXIT_FAILURE;
        }
        printf("%s %10" PRIu64 " %11" PRIu64 " %10.2f %16.1f %14.1f %9.2f\n", modes[m].name,
               result.records, result.bytes, (double)result.bytes / (double)result.points,
               result.append * 1e9 / (double)result.points,
               result.read * 1e9 / (double)result.points,
               result.syncs > 0 ? result.sync * 1e3 / (double)result.syncs : 0);
    }

    return EXIT_SUCCESS;
}
