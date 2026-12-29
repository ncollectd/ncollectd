// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Benchmark of the state sets with the metrics of a host:
 *
 *   zstd -dc host.om.zst | head -n 3000000 | bench_libmdb_state_set [directory]
 *
 * It reads from the standard input metrics in the text format of
 * OpenMetrics, with their times, as the plugin write_file writes them, and
 * it inserts them twice in a database in disk:
 *
 * - "series": every state of a state set is a series of 0 and 1, with the
 *   label of the state, as the database stored them before;
 * - "sets": every state set is a series, and its points have the mask of
 *   the states that are enabled.
 *
 * The points of a read of a plugin, the ones with the same time, are
 * inserted together. It measures, in both of them: the series and the
 * memory of the database, the insertion, the bytes of the WAL, of the
 * catalog and of the data file of a flush, the time to open the database
 * again, and two queries: all the states of a metric, and one of them.
 *
 * The database is in a new directory of the given one, that is deleted at
 * the end.
 */

#include "ncollectd.h"
#include "libutils/common.h"
#include "libmdb/io.h"
#include "libmdb/mdb.h"

#include <dirent.h>
#include <errno.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define INTERVAL 5000

typedef struct {
    char *name;
    bool counter;
    bool state_set;
    bool has_float;
} bench_family_t;

/* A series of the metrics that were read: a state of a state set has the
 * number of its set and its place in it. */
typedef struct {
    char *key;
    uint32_t family;
    char *name;
    label_set_t labels;
    uint32_t set;   /* UINT32_MAX if it is not a state */
    uint32_t state;
    mdb_metric_id_t id;
} bench_series_t;

typedef struct {
    char *key;
    char *name;
    label_set_t labels;
    size_t states_num;
    char **states;
    uint8_t *bits;
    mdb_metric_id_t id;
    /* the point of the read that is being inserted */
    size_t read;
    size_t place;
} bench_set_t;

typedef struct {
    uint32_t series;
    bool is_int;
    uint64_t time;
    double value;
    uint64_t ibits;
} bench_sample_t;

typedef struct {
    const char *name;
    uint64_t series;
    uint64_t strings;
    uint64_t index_ids;
    size_t memory;
    double insert;
    uint64_t points;
    uint64_t wal_bytes;
    uint64_t catalog_bytes;
    double flush;
    uint64_t data_bytes;
    uint64_t strips;
    double open;
    double query_all;
    size_t query_all_series;
    size_t query_all_points;
    double query_one;
    size_t query_one_series;
    size_t query_one_points;
} bench_result_t;

static bench_family_t *families;
static size_t families_num;
static size_t families_alloc;

static bench_series_t *series;
static size_t series_num;
static size_t series_alloc;
static uint32_t *series_table;
static size_t series_table_size = 1 << 21;

static bench_set_t *sets;
static size_t sets_num;
static size_t sets_alloc;
static uint32_t *sets_table;
static size_t sets_table_size = 1 << 18;

static bench_sample_t *samples;
static size_t samples_num;
static size_t samples_alloc;

static size_t lines_skipped;
static uint64_t time_first;
static uint64_t time_last;

static uint64_t bench_now;

static uint64_t bench_clock(__attribute__((unused)) void *data)
{
    return bench_now;
}

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void fail(const char *what)
{
    fprintf(stderr, "%s failed\n", what);
    exit(EXIT_FAILURE);
}

static void *xrealloc(void *ptr, size_t size)
{
    void *tmp = realloc(ptr, size);
    if (tmp == NULL)
        fail("realloc");
    return tmp;
}

static char *xstrndup(const char *str, size_t len)
{
    char *copy = strndup(str, len);
    if (copy == NULL)
        fail("strndup");
    return copy;
}

static uint64_t hash_str(const char *str, size_t len)
{
    uint64_t hash = 0xcbf29ce484222325ULL;

    for (size_t i = 0; i < len; i++) {
        hash ^= (uint8_t)str[i];
        hash *= 0x100000001b3ULL;
    }

    return hash;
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

/* The bytes of the files of a directory. */
static uint64_t dir_bytes(const char *path)
{
    uint64_t bytes = 0;
    DIR *dir = opendir(path);

    if (dir == NULL)
        return 0;

    struct dirent *entry = NULL;
    while ((entry = readdir(dir)) != NULL) {
        char name[4600];
        struct stat st;

        if ((strcmp(entry->d_name, ".") == 0) || (strcmp(entry->d_name, "..") == 0))
            continue;
        snprintf(name, sizeof(name), "%s/%s", path, entry->d_name);
        if (lstat(name, &st) != 0)
            continue;
        bytes += S_ISDIR(st.st_mode) ? dir_bytes(name) : (uint64_t)st.st_size;
    }
    closedir(dir);

    return bytes;
}

static uint32_t family_add(const char *name, size_t len, const char *type)
{
    if (families_num == families_alloc) {
        families_alloc = families_alloc == 0 ? 1024 : families_alloc * 2;
        families = xrealloc(families, families_alloc * sizeof(*families));
    }

    bench_family_t *family = &families[families_num];
    memset(family, 0, sizeof(*family));
    family->name = xstrndup(name, len);
    family->counter = (type != NULL) && (strcmp(type, "counter") == 0);
    family->state_set = (type != NULL) && (strcmp(type, "stateset") == 0);

    return (uint32_t)families_num++;
}

/* The labels of a key, name{label="value",...}, without the one that is
 * left out: its value is returned, in memory that the caller frees. */
static char *key_labels(const char *key, size_t len, const char *leave, label_set_t *labels)
{
    char *left = NULL;
    size_t pos = 0;

    while ((pos < len) && (key[pos] != '{'))
        pos++;
    pos++;

    while (pos < len) {
        size_t start = pos;
        while ((pos < len) && (key[pos] != '='))
            pos++;
        if ((pos + 1) >= len)
            break;
        char *name = xstrndup(key + start, pos - start);
        pos += 2;

        char *value = xrealloc(NULL, len - pos + 1);
        size_t n = 0;
        while ((pos < len) && (key[pos] != '"')) {
            if ((key[pos] == '\\') && ((pos + 1) < len)) {
                pos++;
                value[n++] = key[pos] == 'n' ? '\n' : key[pos];
            } else {
                value[n++] = key[pos];
            }
            pos++;
        }
        value[n] = '\0';
        pos++;
        if ((pos < len) && (key[pos] == ','))
            pos++;

        if ((leave != NULL) && (strcmp(name, leave) == 0)) {
            free(left);
            left = value;
        } else {
            label_set_add(labels, true, name, value);
            free(value);
        }
        free(name);
    }

    return left;
}

/* The set of a state: the one of its series without the label of the
 * state. The states of a set are in the order that they were read. */
static void set_state(bench_series_t *s, const bench_family_t *family, size_t name_len)
{
    label_set_t labels = {0};
    char *state = key_labels(s->key, strlen(s->key), family->name, &labels);

    if (state == NULL) {
        label_set_reset(&labels);
        return;
    }

    /* the key of the set: its name and its labels */
    size_t alloc = name_len + 2;
    for (size_t i = 0; i < labels.num; i++)
        alloc += strlen(labels.ptr[i].name) + strlen(labels.ptr[i].value) + 2;
    char *key = xrealloc(NULL, alloc);
    size_t len = (size_t)snprintf(key, alloc, "%.*s", (int)name_len, s->key);
    for (size_t i = 0; i < labels.num; i++)
        len += (size_t)snprintf(key + len, alloc - len, "\x01%s\x02%s", labels.ptr[i].name,
                                labels.ptr[i].value);

    if (sets_table == NULL) {
        sets_table = xrealloc(NULL, sets_table_size * sizeof(*sets_table));
        memset(sets_table, 0xff, sets_table_size * sizeof(*sets_table));
    }

    size_t slot = hash_str(key, len) & (sets_table_size - 1);
    while ((sets_table[slot] != UINT32_MAX) && (strcmp(sets[sets_table[slot]].key, key) != 0))
        slot = (slot + 1) & (sets_table_size - 1);

    if (sets_table[slot] == UINT32_MAX) {
        if (sets_num == sets_alloc) {
            sets_alloc = sets_alloc == 0 ? 4096 : sets_alloc * 2;
            sets = xrealloc(sets, sets_alloc * sizeof(*sets));
        }
        if ((sets_num * 2) >= sets_table_size)
            fail("too many state sets");

        bench_set_t *set = &sets[sets_num];
        memset(set, 0, sizeof(*set));
        set->key = key;
        set->name = xstrndup(s->key, name_len);
        set->labels = labels;
        set->read = SIZE_MAX;
        sets_table[slot] = (uint32_t)sets_num++;
    } else {
        free(key);
        label_set_reset(&labels);
    }

    bench_set_t *set = &sets[sets_table[slot]];
    set->states = xrealloc(set->states, (set->states_num + 1) * sizeof(*set->states));
    set->states[set->states_num] = state;
    s->set = sets_table[slot];
    s->state = (uint32_t)set->states_num++;
}

static uint32_t series_get(const char *key, size_t len, size_t name_len, uint32_t family)
{
    if (series_table == NULL) {
        series_table = xrealloc(NULL, series_table_size * sizeof(*series_table));
        memset(series_table, 0xff, series_table_size * sizeof(*series_table));
    }

    size_t slot = hash_str(key, len) & (series_table_size - 1);
    while (series_table[slot] != UINT32_MAX) {
        const bench_series_t *s = &series[series_table[slot]];
        if ((strncmp(s->key, key, len) == 0) && (s->key[len] == '\0'))
            return series_table[slot];
        slot = (slot + 1) & (series_table_size - 1);
    }

    if (series_num == series_alloc) {
        series_alloc = series_alloc == 0 ? (1 << 16) : series_alloc * 2;
        series = xrealloc(series, series_alloc * sizeof(*series));
    }
    if ((series_num * 2) >= series_table_size)
        fail("too many series");

    bench_series_t *s = &series[series_num];
    memset(s, 0, sizeof(*s));
    s->key = xstrndup(key, len);
    s->family = family;
    s->name = xstrndup(key, name_len);
    s->set = UINT32_MAX;
    free(key_labels(s->key, len, NULL, &s->labels));
    if (families[family].state_set)
        set_state(s, &families[family], name_len);

    series_table[slot] = (uint32_t)series_num;

    return (uint32_t)series_num++;
}

static bool is_integer(const char *str, size_t len)
{
    if (len == 0)
        return false;

    size_t i = str[0] == '-' ? 1 : 0;
    if (i == len)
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
                family = family_add(name, (size_t)(type - name), type + 1);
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

        size_t name_len = 0;
        while ((name_len < key_len) && (line[name_len] != '{'))
            name_len++;

        uint32_t sample_family = family;
        if ((family == UINT32_MAX) ||
            (strncmp(line, families[family].name, strlen(families[family].name)) != 0))
            sample_family = family_add(line, name_len, NULL);

        if (samples_num == samples_alloc) {
            samples_alloc = samples_alloc == 0 ? (1 << 20) : samples_alloc * 2;
            samples = xrealloc(samples, samples_alloc * sizeof(*samples));
        }

        bench_sample_t *sample = &samples[samples_num++];
        sample->series = series_get(line, key_len, name_len, sample_family);
        sample->time = strtoull(space + 1, NULL, 10);
        sample->is_int = is_integer(value, value_len);
        sample->value = strtod(value, NULL);
        sample->ibits = !sample->is_int ? 0
                      : value[0] == '-' ? (uint64_t)strtoll(value, NULL, 10)
                                        : strtoull(value, NULL, 10);
        if (!sample->is_int)
            families[series[sample->series].family].has_float = true;

        if ((time_first == 0) || (sample->time < time_first))
            time_first = sample->time;
        if (sample->time > time_last)
            time_last = sample->time;
    }

    free(line);
}

static mdb_value_t sample_value(const bench_sample_t *sample)
{
    const bench_series_t *s = &series[sample->series];
    const bench_family_t *family = &families[s->family];

    if (family->state_set)
        return MDB_VALUE_GAUGE_INT64(sample->value != 0 ? 1 : 0);
    if (family->counter && !family->has_float)
        return MDB_VALUE_COUNTER_UINT64(sample->ibits);
    if (family->counter)
        return MDB_VALUE_COUNTER_FLOAT64(sample->value);

    return MDB_VALUE_GAUGE_FLOAT64(sample->value);
}

static mdb_t *database(const char *path, bool load_files)
{
    mdb_t *mdb = mdb_alloc();
    char *copy = strdup(path);
    mdb_config_t config = {.storage = MDB_STORAGE_DISK, .path = copy};

    if ((mdb == NULL) || (copy == NULL) || (mdb_config(mdb, &config) != 0) ||
        (mdb_init(mdb) != 0))
        fail("mdb_init");
    free(copy);
    /* the flush is the one of the benchmark */
    mdb_set_flush_thread(mdb, false);
    mdb_set_maintain_thread(mdb, false);
    mdb_set_clock(mdb, bench_clock, NULL);

    if (load_files && ((mdb_load_index(mdb) != 0) || (mdb_load_data(mdb) != 0) ||
                       (mdb_replay_journal(mdb) != 0)))
        fail("the load of the database");

    return mdb;
}

static double query(mdb_t *mdb, const char *selector, size_t *ret_series, size_t *ret_points)
{
    metric_match_t match = {0};
    if (metric_match_unmarshal(&match, selector) != 0)
        fail("metric_match_unmarshal");

    /* the average of every three points, in all the time of the metrics */
    uint64_t step = 3 * INTERVAL;
    if ((time_first + step) > time_last)
        step = INTERVAL;
    int error = 0;
    double start = now();
    mql_timeseries_set_t *set = mdb_fetch_range(mdb, NULL, MQL_CF_AVG, 0, &match, step, 0,
                                                time_first + step, time_last, step, &error);
    double seconds = now() - start;
    metric_match_reset(&match);
    if ((set == NULL) && (error != 0)) {
        fprintf(stderr, "the query of %s failed: %s\n", selector, strerror(error));
        exit(EXIT_FAILURE);
    }

    *ret_series = 0;
    *ret_points = 0;
    for (size_t i = 0; (set != NULL) && (i < set->num); i++) {
        bool any = false;
        for (size_t r = 0; r < set->ptr[i]->num; r++) {
            if (mql_bitmap_get(set->ptr[i]->valid, r)) {
                (*ret_points)++;
                any = true;
            }
        }
        *ret_series += any ? 1 : 0;
    }
    mql_timeseries_set_free(set);

    return seconds;
}

/* The state set with more series in the metrics that were read, and one of
 * its states. */
static void query_selectors(char *all, size_t all_size, char *one, size_t one_size)
{
    size_t *count = calloc(families_num > 0 ? families_num : 1, sizeof(*count));
    if (count == NULL)
        fail("calloc");

    size_t best = SIZE_MAX;
    for (size_t i = 0; i < series_num; i++) {
        if (series[i].set == UINT32_MAX)
            continue;
        count[series[i].family]++;
        if ((best == SIZE_MAX) || (count[series[i].family] > count[best]))
            best = series[i].family;
    }
    free(count);

    all[0] = '\0';
    one[0] = '\0';
    if (best == SIZE_MAX)
        return;

    for (size_t i = 0; i < series_num; i++) {
        if ((series[i].family != best) || (series[i].set == UINT32_MAX))
            continue;
        snprintf(all, all_size, "%s", series[i].name);
        snprintf(one, one_size, "%s{%s=\"%s\"}", series[i].name, series[i].name,
                 sets[series[i].set].states[series[i].state]);
        break;
    }
}

static void run(const char *dir, bool native, bench_result_t *result)
{
    memset(result, 0, sizeof(*result));
    result->name = native ? "sets" : "series";

    remove_tree(dir);
    bench_now = time_last + 60000;

    struct mallinfo2 before = mallinfo2();
    mdb_t *mdb = database(dir, true);

    size_t max = 1 << 16;
    mdb_metric_id_t *ids = xrealloc(NULL, max * sizeof(*ids));
    uint64_t *times = xrealloc(NULL, max * sizeof(*times));
    mdb_value_t *values = xrealloc(NULL, max * sizeof(*values));

    for (size_t i = 0; i < series_num; i++)
        series[i].id = 0;
    for (size_t i = 0; i < sets_num; i++) {
        sets[i].id = 0;
        sets[i].read = SIZE_MAX;
        sfree(&sets[i].bits);
    }

    size_t read = 0;
    size_t first = 0;
    while (first < samples_num) {
        /* the points of a read of a plugin: the ones with the same time */
        size_t last = first + 1;
        while ((last < samples_num) && ((last - first) < max) &&
               (samples[last].time == samples[first].time))
            last++;

        double start = now();
        size_t n = 0;
        for (size_t i = first; i < last; i++) {
            const bench_sample_t *sample = &samples[i];
            bench_series_t *s = &series[sample->series];

            if (!native || (s->set == UINT32_MAX)) {
                if ((s->id == 0) &&
                    (mdb_register_metric(mdb, s->name, &s->labels, INTERVAL, &s->id) != 0))
                    fail("mdb_register_metric");
                ids[n] = s->id;
                times[n] = sample->time;
                values[n] = sample_value(sample);
                n++;
                continue;
            }

            /* a state: its bit in the point of its set */
            bench_set_t *set = &sets[s->set];
            if (set->id == 0) {
                if (set->states_num > MDB_STATE_SET_MAX)
                    continue;
                set->bits = xrealloc(NULL, set->states_num);
                if (mdb_register_state_set(mdb, set->name, &set->labels,
                                           (const char *const *)set->states, set->states_num,
                                           INTERVAL, sample->time, set->bits, &set->id) != 0)
                    fail("mdb_register_state_set");
            }
            if (set->read != read) {
                set->read = read;
                set->place = n;
                ids[n] = set->id;
                times[n] = sample->time;
                values[n] = MDB_VALUE_STATE_SET(0);
                n++;
            }
            if (sample->value != 0)
                values[set->place].uint64 |= UINT64_C(1) << set->bits[s->state];
        }

        if ((n > 0) && (mdb_insert_batch(mdb, n, ids, times, values, INTERVAL, NULL, NULL) != 0))
            fail("mdb_insert_batch");
        result->insert += now() - start;
        result->points += last - first;

        first = last;
        read++;
    }

    free(ids);
    free(times);
    free(values);

    if (mdb_sync(mdb) != 0)
        fail("mdb_sync");

    mdb_stats_t stats;
    mdb_stats(mdb, &stats);
    struct mallinfo2 after = mallinfo2();
    result->series = stats.series;
    result->strings = stats.strings;
    result->index_ids = stats.index_ids;
    result->memory = after.uordblks > before.uordblks ? after.uordblks - before.uordblks : 0;
    result->wal_bytes = stats.wal_bytes;

    double start = now();
    if (mdb_flush(mdb) != 0)
        fail("mdb_flush");
    result->flush = now() - start;
    mdb_stats(mdb, &stats);
    result->data_bytes = stats.data_bytes;
    result->strips = stats.flush_strips;

    char path[4200];
    snprintf(path, sizeof(path), "%s/catalog", dir);
    result->catalog_bytes = dir_bytes(path) / 2;

    if (mdb_shutdown(mdb) != 0)
        fail("mdb_shutdown");
    mdb_free(mdb);

    start = now();
    mdb = database(dir, true);
    result->open = now() - start;

    char all[512];
    char one[1024];
    query_selectors(all, sizeof(all), one, sizeof(one));
    if (all[0] != '\0') {
        result->query_all = query(mdb, all, &result->query_all_series, &result->query_all_points);
        result->query_one = query(mdb, one, &result->query_one_series, &result->query_one_points);
    }

    mdb_shutdown(mdb);
    mdb_free(mdb);
    remove_tree(dir);
}

static void print_u64(const char *what, uint64_t a, uint64_t b)
{
    printf("%-34s %14" PRIu64 " %14" PRIu64 " %7.2f\n", what, a, b,
           b > 0 ? (double)a / (double)b : 0.0);
}

static void print_double(const char *what, double a, double b)
{
    printf("%-34s %14.2f %14.2f %7.2f\n", what, a, b, b > 0 ? a / b : 0.0);
}

int main(int argc, char **argv)
{
    const char *base = argc > 1 ? argv[1] : ".";
    char dir[4096];

    snprintf(dir, sizeof(dir), "%s/bench_libmdb_state_set.%d", base, (int)getpid());

    load();
    if (samples_num == 0) {
        fprintf(stderr, "there are no metrics in the standard input\n");
        return EXIT_FAILURE;
    }

    size_t states = 0;
    size_t states_max = 0;
    size_t big = 0;
    for (size_t i = 0; i < sets_num; i++) {
        states += sets[i].states_num;
        if (sets[i].states_num > states_max)
            states_max = sets[i].states_num;
        if (sets[i].states_num > MDB_STATE_SET_MAX)
            big++;
    }

    printf("%zu samples of %zu series in %.0f seconds", samples_num, series_num,
           (double)(time_last - time_first) / 1000.0);
    if (lines_skipped > 0)
        printf(", %zu lines skipped", lines_skipped);
    printf("\n%zu state sets with %zu states: %.1f per set, %zu the biggest, %zu sets with more "
           "than %d\n\n", sets_num, states, sets_num > 0 ? (double)states / (double)sets_num : 0.0,
           states_max, big, MDB_STATE_SET_MAX);

    bench_result_t a;
    bench_result_t b;
    run(dir, false, &a);
    run(dir, true, &b);

    char all[512];
    char one[1024];
    query_selectors(all, sizeof(all), one, sizeof(one));

    printf("%-34s %14s %14s %7s\n", "", a.name, b.name, "ratio");
    print_u64("series", a.series, b.series);
    print_u64("strings", a.strings, b.strings);
    print_u64("IDs in the reverse index", a.index_ids, b.index_ids);
    print_u64("memory of the database, bytes", a.memory, b.memory);
    print_double("insertion, ns per sample", a.insert * 1e9 / (double)a.points,
                 b.insert * 1e9 / (double)b.points);
    print_double("WAL, bytes per sample", (double)a.wal_bytes / (double)a.points,
                 (double)b.wal_bytes / (double)b.points);
    print_u64("catalog, bytes", a.catalog_bytes, b.catalog_bytes);
    print_double("flush, ms", a.flush * 1e3, b.flush * 1e3);
    print_u64("strips of the data file", a.strips, b.strips);
    print_double("data file, bytes per sample", (double)a.data_bytes / (double)a.points,
                 (double)b.data_bytes / (double)b.points);
    print_double("open the database, ms", a.open * 1e3, b.open * 1e3);
    if (all[0] != '\0') {
        printf("\n%s\n", all);
        print_double("  ms", a.query_all * 1e3, b.query_all * 1e3);
        print_u64("  series", a.query_all_series, b.query_all_series);
        print_u64("  values", a.query_all_points, b.query_all_points);
        printf("%s\n", one);
        print_double("  ms", a.query_one * 1e3, b.query_one * 1e3);
        print_u64("  series", a.query_one_series, b.query_one_series);
        print_u64("  values", a.query_one_points, b.query_one_points);
    }

    return EXIT_SUCCESS;
}
