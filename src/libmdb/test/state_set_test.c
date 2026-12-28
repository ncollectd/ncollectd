// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* The state sets: a state set is one series, whose points have the mask of
 * the states that are enabled, and a query sees it as a series for every
 * state, with the label of the state. A database that stores them like that
 * answers the same that the model: another one where every state is a
 * series of 0 and 1 that has that label. */

#include "ncollectd.h"
#include "libutils/time.h"
#include "libutils/strlist.h"
#include "libmetric/metric.h"
#include "libmdb/mdb.h"
#include "libmdb/test/io_mem.h"
#include "libmdb/mdb_priv.h"
#include "libmdb/series_list.h"
#include "libmdb/test/sweep.h"
#include "libmql/mql.h"
#include "libmql/node.h"
#include "libtest/testing.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>

/* The first time of the tests, 2020-01-01 UTC */
#define T0 1577836800000ULL
#define MINUTE 60000ULL
#define STEP MINUTE

#define SETS 30
#define METRICS 3
#define STATES 64

static mdb_index_type_t run_index = MDB_INDEX_METRIC;

/* The clock of the databases in disk */
static uint64_t test_now;

static uint64_t fake_clock(__attribute__((unused)) void *data)
{
    return __atomic_load_n(&test_now, __ATOMIC_RELAXED);
}

/* The database of the test, in memory or in the files of io, and the model.
 * known has the states that every set was sent with: the ones that the
 * model has a series of. */
typedef struct {
    mdb_io_t *io;
    mdb_t *mdb;
    mdb_t *model;
    uint64_t known[SETS];
    /* the lists of the sets that are sent as the read of a plugin */
    mdb_list_t *lists[SETS];
} db_t;

static mdb_t *db_open(mdb_io_t *io)
{
    mdb_t *mdb = mdb_alloc();
    if (mdb == NULL)
        return NULL;

    char path[] = "db";
    mdb_config_t config = {.storage = MDB_STORAGE_DISK, .path = path, .index = run_index};

    if ((mdb_config(mdb, &config) != 0) || (mdb_set_io(mdb, io) != 0) || (mdb_init(mdb) != 0)) {
        mdb_free(mdb);
        return NULL;
    }

    /* what the threads do is done by the tests */
    mdb_set_sync_thread(mdb, false);
    mdb_set_flush_thread(mdb, false);
    mdb_set_maintain_thread(mdb, false);
    mdb_set_clock(mdb, fake_clock, NULL);

    if ((mdb_load_index(mdb) != 0) || (mdb_load_data(mdb) != 0) ||
        (mdb_replay_journal(mdb) != 0)) {
        mdb_free(mdb);
        return NULL;
    }

    return mdb;
}

static mdb_t *db_memory(void)
{
    mdb_t *mdb = mdb_alloc();
    mdb_config_t config = {.storage = MDB_STORAGE_MEMORY, .memory_points = 40000,
                           .index = run_index};

    if ((mdb == NULL) || (mdb_config(mdb, &config) != 0) || (mdb_init(mdb) != 0)) {
        mdb_free(mdb);
        return NULL;
    }

    return mdb;
}

static int db_start(db_t *db, bool disk)
{
    memset(db, 0, sizeof(*db));

    if (disk) {
        db->io = mdb_io_mem_new();
        if (db->io == NULL)
            return -1;
        db->mdb = db_open(db->io);
    } else {
        db->mdb = db_memory();
    }

    db->model = db_memory();

    return (db->mdb != NULL) && (db->model != NULL) ? 0 : -1;
}

/* The lists are of the database that is opened: they are freed before it. */
static void db_lists_free(db_t *db)
{
    for (size_t n = 0; n < SETS; n++) {
        if (db->lists[n] != NULL)
            mdb_list_free(db->mdb, db->lists[n]);
        db->lists[n] = NULL;
    }
}

static void db_stop(db_t *db)
{
    db_lists_free(db);
    mdb_free(db->mdb);
    mdb_free(db->model);
    if (db->io != NULL)
        mdb_io_mem_free(db->io);
    memset(db, 0, sizeof(*db));
}

/* Close the database and open it again. */
static int db_reopen(db_t *db)
{
    if (db->io == NULL)
        return 0;

    db_lists_free(db);
    int status = mdb_shutdown(db->mdb);
    mdb_free(db->mdb);
    db->mdb = db_open(db->io);

    return (status == 0) && (db->mdb != NULL) ? 0 : -1;
}

static mdb_stats_t db_stats(mdb_t *mdb)
{
    mdb_stats_t stats = {0};
    mdb_stats(mdb, &stats);
    return stats;
}

/* The name of a set and its labels: the label of the states, that has the
 * name of the metric, is between them. */
static void set_name(size_t n, char *metric, size_t metric_size, label_set_t *labels)
{
    char host[32];

    snprintf(metric, metric_size, "st%zu", n % METRICS);
    snprintf(host, sizeof(host), "h%zu", n);
    label_set_add(labels, true, "host", host);
    if ((n % 2) == 1)
        label_set_add(labels, true, "zone", "z");
}

static void state_name(size_t k, char *name, size_t size)
{
    snprintf(name, size, "s%02zu", k);
}

static bool state_enabled(size_t n, size_t k, uint64_t time)
{
    uint64_t x = ((uint64_t)n + 1) * 0x9e3779b97f4a7c15ULL;
    x ^= ((uint64_t)k + 1) * 0xbf58476d1ce4e5b9ULL;
    x ^= (time / STEP) * 0x94d049bb133111ebULL;
    x ^= x >> 31;
    x *= 0xd6e8feb86659fd93ULL;
    x ^= x >> 32;

    return (x & 1) != 0;
}

/* The first num states. */
static uint64_t first_states(size_t num)
{
    return num >= STATES ? UINT64_MAX : ((UINT64_C(1) << num) - 1);
}

/* The states of a set of the tests: from 1 to 13, and two sets with all the
 * ones that a set can have. */
static uint64_t set_states(size_t n)
{
    if ((n == 7) || (n == 10))
        return first_states(STATES);

    return first_states(1 + (n * 5) % 13);
}

/* The labels of the series of a state in the model. */
static void model_labels(const char *metric, const label_set_t *labels, size_t k,
                         label_set_t *all)
{
    char name[16];

    for (size_t i = 0; i < labels->num; i++)
        label_set_add(all, true, labels->ptr[i].name, labels->ptr[i].value);
    state_name(k, name, sizeof(name));
    label_set_add(all, true, metric, name);
}

/* Send a state set with these states, at this time. The sets with an even
 * number are sent as the metric of a family, half of them as the read of a
 * plugin with its list, and the other ones with the series of the set and
 * the mask of its states. In the model a state that
 * the set has, and that is not sent, is not enabled. Returns what the
 * database says. */
static int db_send(db_t *db, size_t n, uint64_t states, uint64_t time)
{
    char metric[32];
    label_set_t labels = {0};
    char names[STATES][8];
    const char *ptrs[STATES];
    bool on[STATES];
    size_t num = 0;
    int status = 0;

    set_name(n, metric, sizeof(metric), &labels);

    /* from a state that depends on the set: the bit of a state is not its
     * number */
    for (size_t j = 0; j < STATES; j++) {
        size_t k = (j + n) % STATES;
        if (((states >> k) & 1) == 0)
            continue;
        state_name(k, names[num], sizeof(names[num]));
        ptrs[num] = names[num];
        on[num] = state_enabled(n, k, time);
        num++;
    }

    if ((n % 2) == 0) {
        metric_family_t fam = {.name = metric, .type = METRIC_TYPE_STATE_SET};
        metric_t m = {.time = MS_TO_CDTIME_T(time), .interval = MS_TO_CDTIME_T(STEP)};

        for (size_t i = 0; i < num; i++)
            status |= state_set_add(&m.value.state_set, ptrs[i], on[i]);
        for (size_t i = 0; i < labels.num; i++)
            status |= metric_label_set(&m, labels.ptr[i].name, labels.ptr[i].value);
        status |= metric_family_metric_append(&fam, m);
        metric_reset(&m, METRIC_TYPE_STATE_SET);

        metric_family_t *fams = &fam;
        if ((status == 0) && ((n % 4) == 0))
            status = mdb_insert_metric_family_array(db->mdb, &fams, 1, &db->lists[n], NULL);
        else if (status == 0)
            status = mdb_insert_metric_family(db->mdb, &fam);
        metric_family_metric_reset(&fam);
    } else {
        uint8_t bits[STATES];
        mdb_metric_id_t id = 0;

        status = mdb_register_state_set(db->mdb, metric, &labels, ptrs, num, STEP, time, bits,
                                        &id);
        if (status == 0) {
            uint64_t mask = 0;
            for (size_t i = 0; i < num; i++) {
                if (on[i])
                    mask |= UINT64_C(1) << bits[i];
            }
            status = mdb_insert_metric_id(db->mdb, id, time, STEP, MDB_VALUE_STATE_SET(mask));
        }
    }

    db->known[n] |= states;
    for (size_t k = 0; k < STATES; k++) {
        if (((db->known[n] >> k) & 1) == 0)
            continue;

        label_set_t all = {0};
        model_labels(metric, &labels, k, &all);
        bool enabled = (((states >> k) & 1) != 0) && state_enabled(n, k, time);
        mdb_insert_metric(db->model, metric, &all, time, STEP,
                          MDB_VALUE_GAUGE_INT64(enabled ? 1 : 0));
        label_set_reset(&all);
    }

    label_set_reset(&labels);

    return status;
}

/* The series of the states of a set leave the model. */
static void model_delete(db_t *db, size_t n)
{
    char metric[32];
    label_set_t labels = {0};

    set_name(n, metric, sizeof(metric), &labels);

    for (size_t k = 0; k < STATES; k++) {
        if (((db->known[n] >> k) & 1) == 0)
            continue;

        label_set_t all = {0};
        model_labels(metric, &labels, k, &all);
        mdb_delete_metric(db->model, metric, &all);
        label_set_reset(&all);
    }

    label_set_reset(&labels);
    db->known[n] = 0;
}

/* Delete a set, with its name and its labels. */
static int db_delete(db_t *db, size_t n)
{
    char metric[32];
    label_set_t labels = {0};

    set_name(n, metric, sizeof(metric), &labels);
    int status = mdb_delete_metric(db->mdb, metric, &labels);
    label_set_reset(&labels);

    model_delete(db, n);

    return status;
}

static int db_delete_match(mdb_t *mdb, const char *selector)
{
    mql_status_t parsed = {0};

    if (mql_parser(selector, &parsed) != 0)
        return -1;

    int status = -1;
    if (parsed.root->kind == MQL_NODE_VECTOR)
        status = mdb_delete_metric_match(mdb, &parsed.root->vector.match);

    mql_node_free(parsed.root);

    return status;
}

/* Delete the sets of a metric that have a state: all of every one. */
static int db_delete_state(db_t *db, size_t metric, size_t k)
{
    char selector[64];

    snprintf(selector, sizeof(selector), "st%zu{st%zu=\"s%02zu\"}", metric, metric, k);
    int status = db_delete_match(db->mdb, selector);

    for (size_t n = 0; n < SETS; n++) {
        if (((n % METRICS) == metric) && (((db->known[n] >> k) & 1) != 0))
            model_delete(db, n);
    }

    return status;
}

/* Number of sets that the model has, and of their states. */
static size_t db_sets(const db_t *db, size_t *states)
{
    size_t sets = 0;

    *states = 0;
    for (size_t n = 0; n < SETS; n++) {
        if (db->known[n] == 0)
            continue;
        sets++;
        *states += (size_t)__builtin_popcountll(db->known[n]);
    }

    return sets;
}

static uint64_t hash_bytes(uint64_t hash, const void *data, size_t size)
{
    const uint8_t *bytes = data;

    for (size_t i = 0; i < size; i++) {
        hash ^= bytes[i];
        hash *= 0x100000001b3ULL;
    }

    return hash;
}

/* What a database answers to a selector: a number that is of the series
 * that have a value, with their names, their labels and their values.
 * UINT64_MAX if the query fails. */
static uint64_t db_query(mdb_t *mdb, const char *selector, mql_cf_e cf, uint64_t range,
                         uint64_t from, uint64_t to, size_t *ret_series, size_t *ret_values,
                         double *ret_last)
{
    uint64_t state = 1;
    size_t series = 0;
    size_t values = 0;
    mql_status_t parsed = {0};

    if (ret_last != NULL)
        *ret_last = NAN;

    if (mql_parser(selector, &parsed) != 0)
        return UINT64_MAX;
    if (parsed.root->kind != MQL_NODE_VECTOR) {
        mql_node_free(parsed.root);
        return UINT64_MAX;
    }

    int error = 0;
    mql_timeseries_set_t *set = mdb_fetch_range(mdb, NULL, cf, 0, &parsed.root->vector.match,
                                                range, 10 * STEP, from, to, STEP, &error);
    mql_node_free(parsed.root);

    if ((set == NULL) && (error != 0))
        return UINT64_MAX;

    for (size_t i = 0; (set != NULL) && (i < set->num); i++) {
        const mql_timeseries_t *ts = set->ptr[i];
        uint64_t hash = 0xcbf29ce484222325ULL;
        bool any = false;

        hash = hash_bytes(hash, ts->name, strlen(ts->name) + 1);
        for (size_t l = 0; l < ts->labels.num; l++) {
            hash = hash_bytes(hash, ts->labels.ptr[l].name, strlen(ts->labels.ptr[l].name) + 1);
            hash = hash_bytes(hash, ts->labels.ptr[l].value, strlen(ts->labels.ptr[l].value) + 1);
        }
        for (size_t r = 0; r < ts->num; r++) {
            if (!mql_bitmap_get(ts->valid, r))
                continue;
            any = true;
            values++;
            hash = hash_bytes(hash, &r, sizeof(r));
            hash = hash_bytes(hash, &ts->value[r], sizeof(ts->value[r]));
            if (ret_last != NULL)
                *ret_last = ts->value[r];
        }

        if (any) {
            series++;
            state += hash | 1;
        }
    }

    mql_timeseries_set_free(set);

    if (ret_series != NULL)
        *ret_series = series;
    if (ret_values != NULL)
        *ret_values = values;

    return state;
}

/* The value of the only series of a selector at a time: NAN if it has none,
 * and 2 if there is not only one series. */
static double db_value(mdb_t *mdb, const char *selector, uint64_t time)
{
    size_t series = 0;
    double value = NAN;

    if (db_query(mdb, selector, MQL_CF_LAST, STEP, time, time, &series, NULL, &value) ==
        UINT64_MAX)
        return 3;

    return series > 1 ? 2 : value;
}

/* The selectors of the tests: of the names, of the labels of the series
 * and of the label of the states, that has several values in a series. */
static const char *const selectors[] = {
    "st0",
    "st1",
    "st2",
    "st0{host=\"h3\"}",
    "st0{host!=\"h3\"}",
    "st1{zone=\"z\"}",
    "st1{zone=\"\"}",
    "st0{st0=\"s00\"}",
    "st0{st0=\"s05\"}",
    "st1{st1=\"s63\"}",
    "st0{st0!=\"s00\"}",
    "st0{st0=~\"s0[1-3]\"}",
    "st0{st0=~\"s1.|s02\"}",
    "st0{st0!~\"s0.*\"}",
    "st0{st0=~\".*\"}",
    "st0{st0=~\".+\"}",
    "st0{st0=\"\"}",
    "st0{st0!=\"\"}",
    "st0{st0=\"none\"}",
    "st0{st0!=\"none\"}",
    /* a state passes all the matchers of the label, and not one every one */
    "st0{st0=\"s00\",st0!=\"s00\"}",
    "st0{st0=~\"s0.\",st0!=\"s03\"}",
    "st0{st0=~\"s0.\",st0=~\"s.1\"}",
    "st0{st0!=\"s01\",st0!=\"s02\"}",
    /* with the labels of the series */
    "st0{host=\"h3\",st0=\"s01\"}",
    "st0{host!=\"h3\",st0=~\"s1.|s02\"}",
    "st1{zone=\"z\",st1!~\"s[0-4].\"}",
    /* the label of the states of another metric: the set does not have it */
    "st0{st1=\"s00\"}",
    "st0{st1=\"\"}",
    "st0{st1!=\"s00\"}",
    /* without the name of the metric, and with several */
    "{st0=\"s01\"}",
    "{st0!=\"s01\",host=~\"h.*\"}",
    "{st0=~\"s0[0-2]\",host=~\"h[0-9]\"}",
    "{host=\"h4\"}",
    "{zone=\"z\",st1=~\"s.0\"}",
    "{__name__=~\"st[01]\"}",
    "{__name__=~\"st[01]\",st1!=\"s00\"}",
};

static const struct {
    mql_cf_e cf;
    uint64_t range;
} functions[] = {
    {MQL_CF_LAST, STEP},
    {MQL_CF_AVG, 5 * STEP},
    {MQL_CF_MAX, 3 * STEP},
    {MQL_CF_COUNT, 4 * STEP},
};

/* The database and the model answer the same in a time range, to all the
 * selectors: the points and some functions over ranges. Returns the number
 * of queries that are not the same. */
static int db_differ(db_t *db, uint64_t from, uint64_t to)
{
    int fails = 0;

    for (size_t s = 0; s < STATIC_ARRAY_SIZE(selectors); s++) {
        /* the test, that has to end soon, with two of the functions */
        for (size_t f = 0; f < (size_t)SWEEP_NUM(STATIC_ARRAY_SIZE(functions), 2); f++) {
            size_t series = 0;
            size_t values = 0;
            size_t model_series = 0;
            size_t model_values = 0;

            uint64_t got = db_query(db->mdb, selectors[s], functions[f].cf, functions[f].range,
                                    from, to, &series, &values, NULL);
            uint64_t want = db_query(db->model, selectors[s], functions[f].cf,
                                     functions[f].range, from, to, &model_series, &model_values,
                                     NULL);

            if ((got == UINT64_MAX) || (want == UINT64_MAX) || (got != want)) {
                if (fails < 5)
                    printf("'%s' function %zu: %zu series and %zu values, the model %zu and "
                           "%zu\n", selectors[s], f, series, values, model_series,
                           model_values);
                fails++;
            }
        }
    }

    return fails;
}

static int text_cmp(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* The strings of a list, sorted, in one: NULL if there is no list. */
static char *list_text(char **ptr, size_t num)
{
    size_t size = 1;

    if (num > 1)
        qsort(ptr, num, sizeof(*ptr), text_cmp);
    for (size_t i = 0; i < num; i++)
        size += strlen(ptr[i]) + 1;

    char *text = malloc(size);
    if (text == NULL)
        return NULL;

    size_t len = 0;
    for (size_t i = 0; i < num; i++)
        len += (size_t)snprintf(text + len, size - len, "%s\n", ptr[i]);
    text[len] = '\0';

    return text;
}

static char *strlist_text(strlist_t *list)
{
    if (list == NULL)
        return NULL;

    char *text = list_text(list->ptr, list->size);
    strlist_free(list);

    return text;
}

/* All the series of a database, with their labels. */
static char *series_text(mdb_t *mdb)
{
    mdb_series_list_t *list = mdb_get_series(mdb);
    if (list == NULL)
        return NULL;

    char **lines = calloc(list->num + 1, sizeof(*lines));
    size_t num = 0;

    for (size_t i = 0; (lines != NULL) && (i < list->num); i++) {
        const mdb_series_t *s = &list->ptr[i];
        size_t size = strlen(s->name) + 3;
        for (size_t l = 0; l < s->labels.num; l++)
            size += strlen(s->labels.ptr[l].name) + strlen(s->labels.ptr[l].value) + 2;

        char *line = malloc(size);
        if (line == NULL)
            break;
        size_t len = (size_t)snprintf(line, size, "%s{", s->name);
        for (size_t l = 0; l < s->labels.num; l++)
            len += (size_t)snprintf(line + len, size - len, "%s=%s,", s->labels.ptr[l].name,
                                    s->labels.ptr[l].value);
        snprintf(line + len, size - len, "}");
        lines[num++] = line;
    }

    char *text = lines != NULL ? list_text(lines, num) : NULL;

    for (size_t i = 0; i < num; i++)
        free(lines[i]);
    free(lines);
    mdb_series_list_free(list);

    return text;
}

static int text_differ(char *got, char *want, const char *what)
{
    /* no list is a list with nothing */
    int differ = strcmp(got != NULL ? got : "", want != NULL ? want : "") != 0 ? 1 : 0;

    if (differ) {
        printf("%s are not the ones of the model\n", what);
        if (getenv("TEST_DEBUG") != NULL)
            printf("-- the database:\n%s-- the model:\n%s", got != NULL ? got : "",
                   want != NULL ? want : "");
    }

    free(got);
    free(want);

    return differ;
}

/* What the database says that it has is what the model does: the metrics,
 * the series, the labels of every metric and the values of the label of the
 * states and of another one. Returns what is different. */
static int db_discovery_differ(db_t *db)
{
    int fails = 0;

    fails += text_differ(strlist_text(mdb_get_metrics(db->mdb)),
                         strlist_text(mdb_get_metrics(db->model)), "the metrics");
    fails += text_differ(series_text(db->mdb), series_text(db->model), "the series");

    for (size_t i = 0; i < METRICS; i++) {
        char metric[16];
        char host[] = "host";

        snprintf(metric, sizeof(metric), "st%zu", i);
        fails += text_differ(strlist_text(mdb_get_metric_label(db->mdb, metric)),
                             strlist_text(mdb_get_metric_label(db->model, metric)),
                             "the labels of a metric");
        fails += text_differ(strlist_text(mdb_get_metric_label_value(db->mdb, metric, metric)),
                             strlist_text(mdb_get_metric_label_value(db->model, metric, metric)),
                             "the states of a metric");
        fails += text_differ(strlist_text(mdb_get_metric_label_value(db->mdb, metric, host)),
                             strlist_text(mdb_get_metric_label_value(db->model, metric, host)),
                             "the values of a label");
    }

    return fails;
}

/* The reverse index of the database is the one of a new database that only
 * has the sets of the model, with their states: what the sets that were
 * removed had in it is not there. Returns what is different. */
static int db_index_differ(db_t *db)
{
    mdb_t *fresh = db_memory();
    int fails = 0;

    if (fresh == NULL)
        return 1;

    for (size_t n = 0; n < SETS; n++) {
        char metric[32];
        label_set_t labels = {0};
        char names[STATES][8];
        const char *ptrs[STATES];
        uint8_t bits[STATES];
        mdb_metric_id_t id = 0;
        size_t num = 0;

        if (db->known[n] == 0)
            continue;

        set_name(n, metric, sizeof(metric), &labels);
        for (size_t k = 0; k < STATES; k++) {
            if (((db->known[n] >> k) & 1) == 0)
                continue;
            state_name(k, names[num], sizeof(names[num]));
            ptrs[num] = names[num];
            num++;
        }
        if (mdb_register_state_set(fresh, metric, &labels, ptrs, num, STEP, T0, bits, &id) != 0)
            fails++;
        label_set_reset(&labels);
    }

    mdb_stats_t want = db_stats(fresh);
    mdb_stats_t have = db_stats(db->mdb);
    mdb_free(fresh);

    if ((want.series != have.series) || (want.metrics != have.metrics) ||
        (want.labels != have.labels) || (want.label_values != have.label_values) ||
        (want.index_sets != have.index_sets) || (want.index_ids != have.index_ids)) {
        printf("the index has %" PRIu64 " series, %" PRIu64 " metrics, %" PRIu64 " labels, %"
               PRIu64 " values, %" PRIu64 " sets and %" PRIu64 " IDs, and the one of its "
               "series %" PRIu64 ", %" PRIu64 ", %" PRIu64 ", %" PRIu64 ", %" PRIu64 " and %"
               PRIu64 "\n", have.series, have.metrics, have.labels, have.label_values,
               have.index_sets, have.index_ids, want.series, want.metrics, want.labels,
               want.label_values, want.index_sets, want.index_ids);
        fails++;
    }

    return fails;
}

/* All the sets, with their states, at every step of a range. */
static int db_fill(db_t *db, size_t first, size_t last)
{
    int fails = 0;

    for (size_t step = first; step <= last; step++) {
        test_now = T0 + step * STEP;
        for (size_t n = 0; n < SETS; n++)
            fails += db_send(db, n, db->known[n] != 0 ? db->known[n] : set_states(n),
                             T0 + step * STEP) != 0 ? 1 : 0;
    }

    return fails;
}

DEF_TEST(memory)
{
    db_t db;
    OK(db_start(&db, false) == 0);

    EXPECT_EQ_INT(0, db_fill(&db, 1, 40));
    EXPECT_EQ_INT(0, db_differ(&db, T0, T0 + 45 * STEP));
    EXPECT_EQ_INT(0, db_discovery_differ(&db));
    EXPECT_EQ_INT(0, db_index_differ(&db));

    /* a series for every set, and not for every state */
    size_t states = 0;
    EXPECT_EQ_INT(SETS, db_sets(&db, &states));
    EXPECT_EQ_UINT64(SETS, db_stats(db.mdb).series);
    EXPECT_EQ_UINT64(states, db_stats(db.model).series);
    EXPECT_EQ_UINT64(SETS * 40, db_stats(db.mdb).points_inserted);

    /* and a query returns one for every state */
    size_t series = 0;
    size_t values = 0;
    OK(db_query(db.mdb, "{__name__=~\"st.\"}", MQL_CF_LAST, STEP, T0 + STEP, T0 + 40 * STEP,
                &series, &values, NULL) != UINT64_MAX);
    EXPECT_EQ_INT(states, series);
    EXPECT_EQ_INT(states * 40, values);

    /* the value of a state is the one that was sent: the sets that have all
     * the states, one sent as a family and the other one with its mask */
    int fails = 0;
    for (size_t step = 1; step <= 40; step++) {
        uint64_t time = T0 + step * STEP;
        if (!SWEEP_PICK(step, 8))
            continue;
        for (size_t k = 0; k < STATES; k++) {
            char selector[64];
            snprintf(selector, sizeof(selector), "st1{host=\"h7\",st1=\"s%02zu\"}", k);
            fails += db_value(db.mdb, selector, time) != (state_enabled(7, k, time) ? 1 : 0);
            snprintf(selector, sizeof(selector), "st1{host=\"h10\",st1=\"s%02zu\"}", k);
            fails += db_value(db.mdb, selector, time) != (state_enabled(10, k, time) ? 1 : 0);
        }
    }
    EXPECT_EQ_INT(0, fails);

    db_stop(&db);

    return 0;
}

/* The states of a set change: some are added later, and some are not sent. */
DEF_TEST(change)
{
    db_t db;
    OK(db_start(&db, false) == 0);

    int fails = db_fill(&db, 1, 10);

    /* more states in some sets: they have no points before */
    for (size_t step = 11; step <= 20; step++) {
        for (size_t n = 0; n < SETS; n++) {
            uint64_t states = set_states(n);
            if ((n % 3) == 0)
                states |= states << 3;
            fails += db_send(&db, n, states, T0 + step * STEP) != 0 ? 1 : 0;
        }
    }

    /* less states: the ones that are not sent are not enabled */
    for (size_t step = 21; step <= 30; step++) {
        for (size_t n = 0; n < SETS; n++) {
            uint64_t states = db.known[n];
            if ((n % 4) == 0)
                states &= 0x5555555555555555ULL;
            fails += db_send(&db, n, states, T0 + step * STEP) != 0 ? 1 : 0;
        }
    }

    /* and both */
    uint64_t both[SETS];
    for (size_t n = 0; n < SETS; n++)
        both[n] = (db.known[n] | (db.known[n] << 2)) & ~UINT64_C(2);
    for (size_t step = 31; step <= 40; step++) {
        for (size_t n = 0; n < SETS; n++)
            fails += db_send(&db, n, both[n], T0 + step * STEP) != 0 ? 1 : 0;
    }
    EXPECT_EQ_INT(0, fails);

    /* the functions over ranges do not see points of a state before it was
     * added */
    EXPECT_EQ_INT(0, db_differ(&db, T0, T0 + 45 * STEP));
    EXPECT_EQ_INT(0, db_discovery_differ(&db));
    EXPECT_EQ_UINT64(SETS, db_stats(db.mdb).series);

    /* The set 0 had the state 0, then the 0 and the 3, then the 0, and
     * then the 0, the 2, the 3 and the 5 */
    EXPECT_EQ_UINT64(0x2d, db.known[0]);
    OK(isnan(db_value(db.mdb, "st0{host=\"h0\",st0=\"s03\"}", T0 + 10 * STEP)));
    EXPECT_EQ_DOUBLE(state_enabled(0, 3, T0 + 11 * STEP) ? 1 : 0,
                     db_value(db.mdb, "st0{host=\"h0\",st0=\"s03\"}", T0 + 11 * STEP));
    EXPECT_EQ_DOUBLE(0, db_value(db.mdb, "st0{host=\"h0\",st0=\"s03\"}", T0 + 25 * STEP));
    OK(isnan(db_value(db.mdb, "st0{host=\"h0\",st0=\"s05\"}", T0 + 30 * STEP)));
    EXPECT_EQ_DOUBLE(state_enabled(0, 5, T0 + 31 * STEP) ? 1 : 0,
                     db_value(db.mdb, "st0{host=\"h0\",st0=\"s05\"}", T0 + 31 * STEP));
    OK(isnan(db_value(db.mdb, "st0{host=\"h0\",st0=\"s01\"}", T0 + 35 * STEP)));
    /* and the set 3 the ones from 0 to 2, then from 0 to 5, and then from 0
     * to 7 without the 1 */
    EXPECT_EQ_UINT64(0xff, db.known[3]);
    EXPECT_EQ_DOUBLE(state_enabled(3, 1, T0 + 30 * STEP) ? 1 : 0,
                     db_value(db.mdb, "st0{host=\"h3\",st0=\"s01\"}", T0 + 30 * STEP));
    EXPECT_EQ_DOUBLE(0, db_value(db.mdb, "st0{host=\"h3\",st0=\"s01\"}", T0 + 35 * STEP));
    OK(isnan(db_value(db.mdb, "st0{host=\"h3\",st0=\"s07\"}", T0 + 30 * STEP)));
    EXPECT_EQ_DOUBLE(state_enabled(3, 7, T0 + 31 * STEP) ? 1 : 0,
                     db_value(db.mdb, "st0{host=\"h3\",st0=\"s07\"}", T0 + 31 * STEP));

    db_stop(&db);

    return 0;
}

/* The bits of the states of a set: the order that they were added in. */
DEF_TEST(bits)
{
    db_t db;
    OK(db_start(&db, false) == 0);

    label_set_t labels = {0};
    label_set_add(&labels, true, "host", "a");

    const char *first[] = {"ready", "failed", "stopped"};
    uint8_t bits[8] = {0};
    mdb_metric_id_t id = 0;
    EXPECT_EQ_INT(0, mdb_register_state_set(db.mdb, "unit", &labels, first, 3, STEP, T0, bits,
                                            &id));
    EXPECT_EQ_INT(0, bits[0]);
    EXPECT_EQ_INT(1, bits[1]);
    EXPECT_EQ_INT(2, bits[2]);
    EXPECT_EQ_UINT64(1, db_stats(db.mdb).series);

    /* the same ones in another order, and less of them */
    const char *second[] = {"stopped", "ready"};
    mdb_metric_id_t same = 0;
    EXPECT_EQ_INT(0, mdb_register_state_set(db.mdb, "unit", &labels, second, 2, STEP, T0, bits,
                                            &same));
    EXPECT_EQ_UINT64(id, same);
    EXPECT_EQ_INT(2, bits[0]);
    EXPECT_EQ_INT(0, bits[1]);

    /* a new one, twice, is after them */
    const char *third[] = {"masked", "failed", "masked", "failed"};
    EXPECT_EQ_INT(0, mdb_register_state_set(db.mdb, "unit", &labels, third, 4, STEP,
                                            T0 + 5 * STEP, bits, &same));
    EXPECT_EQ_UINT64(id, same);
    EXPECT_EQ_INT(3, bits[0]);
    EXPECT_EQ_INT(1, bits[1]);
    EXPECT_EQ_INT(3, bits[2]);
    EXPECT_EQ_INT(1, bits[3]);
    EXPECT_EQ_UINT64(1, db_stats(db.mdb).series);

    /* other labels are another set, with its states */
    label_set_t other = {0};
    label_set_add(&other, true, "host", "b");
    mdb_metric_id_t other_id = 0;
    EXPECT_EQ_INT(0, mdb_register_state_set(db.mdb, "unit", &other, second, 2, STEP, T0, bits,
                                            &other_id));
    OK(other_id != id);
    EXPECT_EQ_INT(0, bits[0]);
    EXPECT_EQ_INT(1, bits[1]);
    EXPECT_EQ_UINT64(2, db_stats(db.mdb).series);

    /* the points: failed and masked */
    EXPECT_EQ_INT(0, mdb_insert_metric_id(db.mdb, id, T0 + 6 * STEP, STEP,
                                          MDB_VALUE_STATE_SET(0xa)));
    EXPECT_EQ_DOUBLE(0, db_value(db.mdb, "unit{host=\"a\",unit=\"ready\"}", T0 + 6 * STEP));
    EXPECT_EQ_DOUBLE(1, db_value(db.mdb, "unit{host=\"a\",unit=\"failed\"}", T0 + 6 * STEP));
    EXPECT_EQ_DOUBLE(0, db_value(db.mdb, "unit{host=\"a\",unit=\"stopped\"}", T0 + 6 * STEP));
    EXPECT_EQ_DOUBLE(1, db_value(db.mdb, "unit{host=\"a\",unit=\"masked\"}", T0 + 6 * STEP));
    /* the set, and the states that are enabled */
    EXPECT_EQ_DOUBLE(2, db_value(db.mdb, "unit{host=\"a\"}", T0 + 6 * STEP));
    size_t series = 0;
    OK(db_query(db.mdb, "unit{host=\"a\"}", MQL_CF_LAST, STEP, T0 + 6 * STEP, T0 + 6 * STEP,
                &series, NULL, NULL) != UINT64_MAX);
    EXPECT_EQ_INT(4, series);
    /* the other set has no points */
    OK(isnan(db_value(db.mdb, "unit{host=\"b\",unit=\"ready\"}", T0 + 6 * STEP)));

    label_set_reset(&labels);
    label_set_reset(&other);
    db_stop(&db);

    return 0;
}

/* A family with a state set of a number of states. */
static int send_states(mdb_t *mdb, const char *name, const char *host, size_t num,
                       const char *prefix, uint64_t time)
{
    char metric[32];
    snprintf(metric, sizeof(metric), "%s", name);

    metric_family_t fam = {.name = metric, .type = METRIC_TYPE_STATE_SET};
    metric_t m = {.time = MS_TO_CDTIME_T(time), .interval = MS_TO_CDTIME_T(STEP)};
    int status = 0;

    for (size_t i = 0; i < num; i++) {
        char state[32];
        snprintf(state, sizeof(state), "%s%02zu", prefix, i);
        status |= state_set_add(&m.value.state_set, state, true);
    }
    status |= metric_label_set(&m, "host", host);
    status |= metric_family_metric_append(&fam, m);
    metric_reset(&m, METRIC_TYPE_STATE_SET);

    if (status == 0)
        status = mdb_insert_metric_family(mdb, &fam);
    metric_family_metric_reset(&fam);

    return status;
}

static size_t query_series(mdb_t *mdb, const char *selector, uint64_t time)
{
    size_t series = 0;

    if (db_query(mdb, selector, MQL_CF_LAST, STEP, time, time, &series, NULL, NULL) == UINT64_MAX)
        return SIZE_MAX;

    return series;
}

/* What is not stored: a set with too many states, and a value that is not
 * one of its series. */
DEF_TEST(limits)
{
    db_t db;
    OK(db_start(&db, false) == 0);
    mdb_t *mdb = db.mdb;

    /* 64 states are stored, and all of them are read */
    EXPECT_EQ_INT(0, send_states(mdb, "big", "a", MDB_STATE_SET_MAX, "s", T0 + STEP));
    EXPECT_EQ_UINT64(1, db_stats(mdb).series);
    EXPECT_EQ_UINT64(0, db_stats(mdb).series_rejected);
    EXPECT_EQ_INT(MDB_STATE_SET_MAX, query_series(mdb, "big", T0 + STEP));
    EXPECT_EQ_DOUBLE(1, db_value(mdb, "big{big=\"s63\"}", T0 + STEP));

    /* A set with more is discarded, and it is counted: it is not an error
     * of its family */
    EXPECT_EQ_INT(0, send_states(mdb, "huge", "a", MDB_STATE_SET_MAX + 1, "s", T0 + STEP));
    EXPECT_EQ_UINT64(1, db_stats(mdb).series);
    EXPECT_EQ_UINT64(1, db_stats(mdb).series_rejected);
    EXPECT_EQ_UINT64(1, db_stats(mdb).points_inserted);
    EXPECT_EQ_INT(0, query_series(mdb, "huge", T0 + STEP));

    /* and one that has other states, with them: it stays as it was */
    EXPECT_EQ_INT(0, send_states(mdb, "big", "a", 3, "t", T0 + 2 * STEP));
    EXPECT_EQ_UINT64(2, db_stats(mdb).series_rejected);
    EXPECT_EQ_UINT64(1, db_stats(mdb).points_inserted);
    EXPECT_EQ_INT(0, send_states(mdb, "big", "a", MDB_STATE_SET_MAX, "s", T0 + 2 * STEP));
    EXPECT_EQ_UINT64(2, db_stats(mdb).points_inserted);
    EXPECT_EQ_INT(MDB_STATE_SET_MAX, query_series(mdb, "big", T0 + 2 * STEP));
    EXPECT_EQ_INT(0, query_series(mdb, "big{big=~\"t.*\"}", T0 + 2 * STEP));

    /* the same with the function that registers a set */
    label_set_t labels = {0};
    label_set_add(&labels, true, "host", "a");

    char names[MDB_STATE_SET_MAX + 1][8];
    const char *states[MDB_STATE_SET_MAX + 1];
    for (size_t i = 0; i <= MDB_STATE_SET_MAX; i++) {
        snprintf(names[i], sizeof(names[i]), "u%02zu", i);
        states[i] = names[i];
    }
    uint8_t bits[MDB_STATE_SET_MAX + 1];
    mdb_metric_id_t id = 0;
    EXPECT_EQ_INT(ENOSPC, mdb_register_state_set(mdb, "wide", &labels, states,
                                                 MDB_STATE_SET_MAX + 1, STEP, T0, bits, &id));
    EXPECT_EQ_UINT64(3, db_stats(mdb).series_rejected);
    EXPECT_EQ_UINT64(1, db_stats(mdb).series);
    EXPECT_EQ_INT(0, mdb_register_state_set(mdb, "wide", &labels, states, 60, STEP, T0, bits,
                                            &id));
    EXPECT_EQ_INT(ENOSPC, mdb_register_state_set(mdb, "wide", &labels, states + 58, 7, STEP, T0,
                                                 bits, &id));
    EXPECT_EQ_UINT64(4, db_stats(mdb).series_rejected);
    EXPECT_EQ_INT(0, mdb_register_state_set(mdb, "wide", &labels, states + 58, 6, STEP, T0, bits,
                                            &id));
    EXPECT_EQ_INT(58, bits[0]);
    EXPECT_EQ_INT(63, bits[5]);
    EXPECT_EQ_UINT64(2, db_stats(mdb).series);

    /* the last bit of the mask */
    EXPECT_EQ_INT(0, mdb_insert_metric_id(mdb, id, T0 + STEP, STEP,
                                          MDB_VALUE_STATE_SET(UINT64_C(1) << 63)));
    EXPECT_EQ_DOUBLE(1, db_value(mdb, "wide{wide=\"u63\"}", T0 + STEP));
    EXPECT_EQ_DOUBLE(0, db_value(mdb, "wide{wide=\"u62\"}", T0 + STEP));
    EXPECT_EQ_INT(0, mdb_insert_metric_id(mdb, id, T0 + 2 * STEP, STEP,
                                          MDB_VALUE_STATE_SET(UINT64_MAX)));
    EXPECT_EQ_INT(64, query_series(mdb, "wide", T0 + 2 * STEP));

    /* arguments that are not valid */
    const char *bad[] = {"ok", ""};
    EXPECT_EQ_INT(EINVAL, mdb_register_state_set(mdb, "bad", &labels, bad, 2, STEP, T0, bits,
                                                 &id));
    EXPECT_EQ_INT(EINVAL, mdb_register_state_set(mdb, "bad", &labels, bad, 0, STEP, T0, bits,
                                                 &id));
    EXPECT_EQ_INT(EINVAL, mdb_register_state_set(mdb, "bad", &labels, NULL, 1, STEP, T0, bits,
                                                 &id));
    EXPECT_EQ_INT(EINVAL, mdb_register_state_set(mdb, NULL, &labels, bad, 1, STEP, T0, bits,
                                                 &id));
    EXPECT_EQ_INT(EINVAL, mdb_register_state_set(mdb, "bad", &labels, bad, 1, STEP, T0, NULL,
                                                 &id));
    EXPECT_EQ_INT(EINVAL, mdb_register_state_set(mdb, "bad", &labels, bad, 1, STEP, T0, bits,
                                                 NULL));
    EXPECT_EQ_UINT64(2, db_stats(mdb).series);

    /* A set of three states: a mask with another bit is not a value of it,
     * and a number is not either */
    const char *three[] = {"a", "b", "c"};
    mdb_metric_id_t set_id = 0;
    EXPECT_EQ_INT(0, mdb_register_state_set(mdb, "three", &labels, three, 3, STEP, T0, bits,
                                            &set_id));
    uint64_t errors = db_stats(mdb).points_rejected[MDB_INSERT_ERROR];
    uint64_t inserted = db_stats(mdb).points_inserted;
    EXPECT_EQ_INT(0, mdb_insert_metric_id(mdb, set_id, T0 + STEP, STEP, MDB_VALUE_STATE_SET(7)));
    EXPECT_EQ_INT(EINVAL, mdb_insert_metric_id(mdb, set_id, T0 + 2 * STEP, STEP,
                                               MDB_VALUE_STATE_SET(8)));
    EXPECT_EQ_INT(EINVAL, mdb_insert_metric_id(mdb, set_id, T0 + 2 * STEP, STEP,
                                               MDB_VALUE_GAUGE_FLOAT64(1)));
    EXPECT_EQ_INT(EINVAL, mdb_insert_metric_id(mdb, set_id, T0 + 2 * STEP, STEP,
                                               MDB_VALUE_GAUGE_INT64(1)));
    OK(mdb_insert_metric(mdb, "three", &labels, T0 + 2 * STEP, STEP,
                         MDB_VALUE_GAUGE_FLOAT64(1)) != 0);
    EXPECT_EQ_UINT64(errors + 4, db_stats(mdb).points_rejected[MDB_INSERT_ERROR]);
    EXPECT_EQ_UINT64(inserted + 1, db_stats(mdb).points_inserted);

    /* a series that is not a set has no masks, and it does not become one */
    mdb_metric_id_t plain = 0;
    EXPECT_EQ_INT(0, mdb_register_metric(mdb, "plain", &labels, STEP, &plain));
    EXPECT_EQ_INT(0, mdb_insert_metric_id(mdb, plain, T0 + STEP, STEP,
                                          MDB_VALUE_GAUGE_FLOAT64(5)));
    EXPECT_EQ_INT(EINVAL, mdb_insert_metric_id(mdb, plain, T0 + 2 * STEP, STEP,
                                               MDB_VALUE_STATE_SET(1)));
    /* also a mask without bits */
    EXPECT_EQ_INT(EINVAL, mdb_insert_metric_id(mdb, plain, T0 + 2 * STEP, STEP,
                                               MDB_VALUE_STATE_SET(0)));
    EXPECT_EQ_INT(EEXIST, mdb_register_state_set(mdb, "plain", &labels, three, 3, STEP, T0, bits,
                                                 &id));
    EXPECT_EQ_INT(0, send_states(mdb, "plain", "a", 2, "s", T0 + 2 * STEP));
    EXPECT_EQ_UINT64(errors + 7, db_stats(mdb).points_rejected[MDB_INSERT_ERROR]);
    EXPECT_EQ_UINT64(inserted + 2, db_stats(mdb).points_inserted);
    EXPECT_EQ_DOUBLE(5, db_value(mdb, "plain", T0 + STEP));
    EXPECT_EQ_INT(0, query_series(mdb, "plain", T0 + 2 * STEP));

    /* the points of a batch: every one has its result */
    mdb_metric_id_t ids[4] = {set_id, plain, set_id, plain};
    uint64_t times[4] = {T0 + 3 * STEP, T0 + 3 * STEP, T0 + 4 * STEP, T0 + 4 * STEP};
    mdb_value_t values[4] = {MDB_VALUE_STATE_SET(5), MDB_VALUE_GAUGE_FLOAT64(6),
                             MDB_VALUE_GAUGE_FLOAT64(7), MDB_VALUE_STATE_SET(1)};
    uint8_t results[4] = {0};
    EXPECT_EQ_INT(0, mdb_insert_batch(mdb, 4, ids, times, values, STEP, results, NULL));
    EXPECT_EQ_INT(MDB_INSERT_OK, results[0]);
    EXPECT_EQ_INT(MDB_INSERT_OK, results[1]);
    EXPECT_EQ_INT(MDB_INSERT_ERROR, results[2]);
    EXPECT_EQ_INT(MDB_INSERT_ERROR, results[3]);
    EXPECT_EQ_DOUBLE(1, db_value(mdb, "three{three=\"a\"}", T0 + 3 * STEP));
    EXPECT_EQ_DOUBLE(0, db_value(mdb, "three{three=\"b\"}", T0 + 3 * STEP));
    EXPECT_EQ_DOUBLE(1, db_value(mdb, "three{three=\"c\"}", T0 + 3 * STEP));
    EXPECT_EQ_DOUBLE(6, db_value(mdb, "plain", T0 + 3 * STEP));

    label_set_reset(&labels);
    db_stop(&db);

    return 0;
}

/* The sets that are deleted: all the states of every one. */
DEF_TEST(delete)
{
    db_t db;
    OK(db_start(&db, false) == 0);

    EXPECT_EQ_INT(0, db_fill(&db, 1, 10));

    /* with its name and its labels */
    EXPECT_EQ_INT(0, db_delete(&db, 3));
    EXPECT_EQ_INT(0, db_delete(&db, 7));
    EXPECT_EQ_UINT64(SETS - 2, db_stats(db.mdb).series);
    EXPECT_EQ_INT(0, db_differ(&db, T0, T0 + 12 * STEP));
    EXPECT_EQ_INT(0, db_discovery_differ(&db));

    /* a state is not a series that can be deleted alone: there is no
     * series with its label */
    label_set_t labels = {0};
    label_set_add(&labels, true, "host", "h0");
    label_set_add(&labels, true, "st0", "s00");
    mdb_delete_metric(db.mdb, "st0", &labels);
    label_set_reset(&labels);
    EXPECT_EQ_UINT64(SETS - 2, db_stats(db.mdb).series);
    EXPECT_EQ_INT(0, db_differ(&db, T0, T0 + 12 * STEP));

    /* The sets that have a state that matches: the ones of st1 that have
     * the state 5 */
    size_t states = 0;
    size_t before = db_sets(&db, &states);
    EXPECT_EQ_INT(0, db_delete_state(&db, 1, 5));
    size_t after = db_sets(&db, &states);
    OK(after < before);
    OK(after > 0);
    EXPECT_EQ_UINT64(after, db_stats(db.mdb).series);
    EXPECT_EQ_UINT64(states, db_stats(db.model).series);
    EXPECT_EQ_INT(0, db_differ(&db, T0, T0 + 12 * STEP));
    EXPECT_EQ_INT(0, db_discovery_differ(&db));
    /* and the reverse index does not have them, nor their states */
    EXPECT_EQ_INT(0, db_index_differ(&db));

    /* a matcher that no state passes deletes nothing */
    EXPECT_EQ_INT(0, db_delete_match(db.mdb, "st0{st0=\"s00\",st0!=\"s00\"}"));
    EXPECT_EQ_INT(0, db_delete_match(db.mdb, "st0{st0=\"none\"}"));
    EXPECT_EQ_UINT64(after, db_stats(db.mdb).series);

    /* the sets come back, with other states: they are new series */
    int fails = 0;
    for (size_t step = 11; step <= 20; step++) {
        for (size_t n = 0; n < SETS; n++)
            fails += db_send(&db, n, db.known[n] != 0 ? db.known[n] : (set_states(n) << 1) | 4,
                             T0 + step * STEP) != 0 ? 1 : 0;
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_UINT64(SETS, db_stats(db.mdb).series);
    EXPECT_EQ_INT(0, db_differ(&db, T0, T0 + 22 * STEP));
    EXPECT_EQ_INT(0, db_discovery_differ(&db));
    EXPECT_EQ_INT(0, db_index_differ(&db));
    /* the set 3 had the state 0 */
    OK(isnan(db_value(db.mdb, "st0{host=\"h3\",st0=\"s00\"}", T0 + 15 * STEP)));

    /* without sets the index has nothing */
    for (size_t n = 0; n < SETS; n++)
        EXPECT_EQ_INT(0, db_delete(&db, n));
    mdb_stats_t stats = db_stats(db.mdb);
    EXPECT_EQ_UINT64(0, stats.series);
    EXPECT_EQ_UINT64(0, stats.labels);
    EXPECT_EQ_UINT64(0, stats.label_values);
    EXPECT_EQ_UINT64(0, stats.index_ids);

    db_stop(&db);

    return 0;
}

/* The power is cut: with every thing that can be left of the files, the
 * database that is opened answers as the model. The WAL is durable.
 * Returns the number of them that do not. */
static int db_cut(db_t *db, uint64_t from, uint64_t to, size_t *looked)
{
    int fails = 0;
    mdb_io_mem_enum_t all = {0};

    *looked = 0;

    if (mdb_sync(db->mdb) != 0)
        return 1;

    do {
        mdb_io_t *after = mdb_io_mem_clone(db->io);
        if ((after == NULL) || (mdb_io_mem_crash(after, mdb_io_mem_choose_enum, &all) != 0)) {
            fails++;
        } else {
            uint64_t now = test_now;
            mdb_t *mdb = db_open(after);
            if (mdb == NULL) {
                printf("the database is not opened after the cut %zu\n", *looked);
                fails++;
            } else {
                mdb_t *keep = db->mdb;
                db->mdb = mdb;
                int differ = db_differ(db, from, to) + db_discovery_differ(db) +
                             db_index_differ(db);
                if (differ != 0)
                    printf("the database after the cut %zu is not the model\n", *looked);
                fails += differ;
                db->mdb = keep;
                mdb_free(mdb);
            }
            test_now = now;
        }
        if (after != NULL)
            mdb_io_mem_free(after);
        (*looked)++;
    } while (mdb_io_mem_enum_next(&all) && (*looked < (size_t)SWEEP_NUM(200, 3)));

    return fails;
}

/* The state sets in disk: in the WAL, in the catalog and in the data files. */
DEF_TEST(disk)
{
    db_t db;
    test_now = T0;
    OK(db_start(&db, true) == 0);
    uint64_t end = T0 + 50 * STEP;
    size_t looked = 0;

    /* in the WAL and in the memory */
    EXPECT_EQ_INT(0, db_fill(&db, 1, 8));
    EXPECT_EQ_INT(0, db_differ(&db, T0, end));
    EXPECT_EQ_INT(0, db_cut(&db, T0, end, &looked));
    OK(looked > 0);

    /* in a data file */
    EXPECT_EQ_INT(0, mdb_flush(db.mdb));
    EXPECT_EQ_UINT64(1, db_stats(db.mdb).data_files);
    EXPECT_EQ_UINT64(SETS, db_stats(db.mdb).flush_strips);
    EXPECT_EQ_INT(0, db_differ(&db, T0, end));
    EXPECT_EQ_INT(0, db_cut(&db, T0, end, &looked));

    /* and with the database opened again: the states are in the catalog */
    EXPECT_EQ_INT(0, db_reopen(&db));
    EXPECT_EQ_UINT64(SETS, db_stats(db.mdb).series);
    EXPECT_EQ_INT(0, db_differ(&db, T0, end));
    EXPECT_EQ_INT(0, db_discovery_differ(&db));

    /* States that are added after it: they are in the WAL, and the points
     * of the file do not have them */
    int fails = 0;
    for (size_t step = 9; step <= 14; step++) {
        test_now = T0 + step * STEP;
        for (size_t n = 0; n < SETS; n++) {
            uint64_t states = db.known[n];
            if ((n % 3) == 0)
                states |= states << 3;
            if ((n % 5) == 0)
                states &= ~UINT64_C(1);
            fails += db_send(&db, n, states, test_now) != 0 ? 1 : 0;
        }
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(0, db_differ(&db, T0, end));
    EXPECT_EQ_INT(0, db_cut(&db, T0, end, &looked));
    EXPECT_EQ_INT(0, db_reopen(&db));
    EXPECT_EQ_INT(0, db_differ(&db, T0, end));
    EXPECT_EQ_INT(0, db_discovery_differ(&db));

    /* several files, that are merged */
    for (size_t step = 15; step <= 28; step += 2) {
        EXPECT_EQ_INT(0, db_fill(&db, step, step + 1));
        EXPECT_EQ_INT(0, mdb_flush(db.mdb));
    }
    OK(db_stats(db.mdb).data_files > 2);
    EXPECT_EQ_INT(0, db_differ(&db, T0, end));
    EXPECT_EQ_INT(0, mdb_maintain(db.mdb));
    OK(db_stats(db.mdb).merges > 0);
    EXPECT_EQ_INT(0, db_differ(&db, T0, end));
    EXPECT_EQ_INT(0, db_reopen(&db));
    EXPECT_EQ_INT(0, db_differ(&db, T0, end));

    /* the catalog is written again, with the states of every set */
    EXPECT_EQ_INT(0, db_fill(&db, 30, 31));
    __atomic_store_n(&db.mdb->catalog_stale, true, __ATOMIC_RELAXED);
    EXPECT_EQ_INT(0, mdb_flush(db.mdb));
    OK(!__atomic_load_n(&db.mdb->catalog_stale, __ATOMIC_RELAXED));
    EXPECT_EQ_INT(0, db_cut(&db, T0, end, &looked));
    EXPECT_EQ_INT(0, db_reopen(&db));
    EXPECT_EQ_INT(0, db_differ(&db, T0, end));
    EXPECT_EQ_INT(0, db_discovery_differ(&db));

    /* sets that are deleted, and that come back with other states */
    EXPECT_EQ_INT(0, db_delete(&db, 3));
    EXPECT_EQ_INT(0, db_delete(&db, 10));
    EXPECT_EQ_INT(0, db_delete_state(&db, 1, 5));
    size_t states = 0;
    size_t sets = db_sets(&db, &states);
    OK(sets < (SETS - 2));
    EXPECT_EQ_UINT64(sets, db_stats(db.mdb).series);
    EXPECT_EQ_INT(0, db_differ(&db, T0, end));
    EXPECT_EQ_INT(0, db_discovery_differ(&db));
    EXPECT_EQ_INT(0, db_index_differ(&db));
    EXPECT_EQ_INT(0, db_cut(&db, T0, end, &looked));
    EXPECT_EQ_INT(0, db_reopen(&db));
    EXPECT_EQ_UINT64(sets, db_stats(db.mdb).series);
    EXPECT_EQ_INT(0, db_differ(&db, T0, end));
    EXPECT_EQ_INT(0, db_index_differ(&db));

    fails = 0;
    for (size_t step = 33; step <= 38; step++) {
        test_now = T0 + step * STEP;
        for (size_t n = 0; n < SETS; n++)
            fails += db_send(&db, n, db.known[n] != 0 ? db.known[n] : (set_states(n) << 1) | 4,
                             test_now) != 0 ? 1 : 0;
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_UINT64(SETS, db_stats(db.mdb).series);
    EXPECT_EQ_INT(0, db_differ(&db, T0, end));
    EXPECT_EQ_INT(0, db_cut(&db, T0, end, &looked));
    EXPECT_EQ_INT(0, mdb_flush(db.mdb));
    EXPECT_EQ_INT(0, mdb_maintain(db.mdb));
    EXPECT_EQ_INT(0, db_reopen(&db));
    EXPECT_EQ_UINT64(SETS, db_stats(db.mdb).series);
    EXPECT_EQ_INT(0, db_differ(&db, T0, end));
    EXPECT_EQ_INT(0, db_discovery_differ(&db));

    db_stop(&db);

    return 0;
}

static uint64_t rnd_next(uint64_t *state)
{
    uint64_t x = *state;

    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *state = x;

    return x;
}

#define RANDOM_SETS 12

/* Sets that are sent with states that change, that are deleted and that
 * come back, and a database that is flushed, merged, closed and cut, at
 * random: it answers as the model all the time. */
static int random_run(uint64_t seed, bool disk, size_t ops)
{
    db_t db;
    uint64_t rnd = seed * 0x9e3779b97f4a7c15ULL + 1;
    size_t step = 0;
    int fails = 0;

    test_now = T0;
    if (db_start(&db, disk) != 0)
        return 1;

    for (size_t op = 0; (fails == 0) && (op < ops); op++) {
        uint64_t what = rnd_next(&rnd) % 100;
        uint64_t end = T0 + (step + 12) * STEP;

        if (what < 60) {
            step++;
            test_now = T0 + step * STEP;
            for (size_t n = 0; n < RANDOM_SETS; n++) {
                uint64_t r = rnd_next(&rnd);
                if ((r % 8) == 0)
                    continue;

                uint64_t states = db.known[n];
                if (states == 0)
                    states = first_states(((r >> 8) % 16) == 0 ? 60 + (r >> 16) % 5
                                                              : 1 + (r >> 16) % 8);
                /* some more, and some less */
                if (((r >> 24) % 6) == 0)
                    states |= UINT64_C(1) << ((r >> 32) % STATES);
                if (((r >> 40) % 6) == 0)
                    states &= rnd_next(&rnd) | rnd_next(&rnd);
                if (states == 0)
                    states = 1;

                if (db_send(&db, n, states, test_now) != 0) {
                    printf("the set %zu is not stored\n", n);
                    fails++;
                }
            }
        } else if (what < 68) {
            if (disk && (mdb_flush(db.mdb) != 0))
                fails++;
        } else if (what < 73) {
            if (db_reopen(&db) != 0)
                fails++;
        } else if (what < 77) {
            if (disk && (mdb_maintain(db.mdb) != 0))
                fails++;
        } else if (what < 81) {
            /* the power is cut, and what is left of the files is what the
             * database has now */
            if (disk) {
                mdb_io_t *after = NULL;
                if (mdb_sync(db.mdb) == 0)
                    after = mdb_io_mem_clone(db.io);
                if ((after == NULL) ||
                    (mdb_io_mem_crash(after, mdb_io_mem_choose_random, &rnd) != 0)) {
                    fails++;
                } else {
                    db_lists_free(&db);
                    mdb_free(db.mdb);
                    mdb_io_mem_free(db.io);
                    db.io = after;
                    after = NULL;
                    db.mdb = db_open(db.io);
                    if (db.mdb == NULL) {
                        printf("the database is not opened after the cut\n");
                        fails++;
                        break;
                    }
                }
                if (after != NULL)
                    mdb_io_mem_free(after);
            }
        } else if (what < 86) {
            size_t n = rnd_next(&rnd) % RANDOM_SETS;
            if (db.known[n] != 0)
                fails += db_delete(&db, n) != 0 ? 1 : 0;
        } else if (what < 89) {
            fails += db_delete_state(&db, rnd_next(&rnd) % METRICS, rnd_next(&rnd) % 8) != 0
                         ? 1 : 0;
        } else {
            fails += db_differ(&db, T0, end) + db_discovery_differ(&db) + db_index_differ(&db);
        }

        if (fails != 0)
            printf("seed %" PRIu64 ": the operation %zu, %" PRIu64 ", fails\n", seed, op, what);
    }

    if (fails == 0) {
        fails += db_differ(&db, T0, T0 + (step + 12) * STEP) + db_discovery_differ(&db);
        size_t states = 0;
        if (db_stats(db.mdb).series != db_sets(&db, &states))
            fails++;
        if (fails != 0)
            printf("seed %" PRIu64 ": the database is not the model at the end\n", seed);
    }

    if (db.mdb != NULL)
        db_stop(&db);

    return fails;
}

DEF_TEST(random)
{
    int fails = 0;

    for (uint64_t seed = 1; (fails == 0) && (seed <= (uint64_t)SWEEP_NUM(25, 3)); seed++) {
        fails += random_run(seed, false, SWEEP_NUM(300, 60));
        fails += random_run(seed, true, SWEEP_NUM(300, 100));
    }
    EXPECT_EQ_INT(0, fails);

    return 0;
}

/* The threads of a database: two that send the sets, with more states
 * every time, and the ones that read, flush and delete meanwhile. */
#define THREAD_SETS 8
#define THREAD_WRITERS 2

typedef struct {
    mdb_t *mdb;
    size_t steps;
    bool stop;
    uint64_t queries;
    uint64_t errors;
} tw_t;

typedef struct {
    tw_t *tw;
    size_t number;
} tw_writer_t;

static bool tw_stopped(const tw_t *tw)
{
    return __atomic_load_n(&tw->stop, __ATOMIC_RELAXED);
}

static void tw_error(tw_t *tw, const char *what, int status)
{
    if (__atomic_add_fetch(&tw->errors, 1, __ATOMIC_RELAXED) <= 5)
        printf("%s: %d\n", what, status);
}

/* The states that a set has at a step: one more every four steps. */
static size_t tw_states(size_t n, size_t step)
{
    return MIN((size_t)STATES, 1 + n + step / 4);
}

/* Send a set at a step: the ones with an even number as the metric of a
 * family, and the other ones with the mask of their states. */
static int tw_send(mdb_t *mdb, size_t n, size_t step)
{
    char metric[32];
    char host[32];
    char names[STATES][8];
    const char *ptrs[STATES];
    uint64_t time = T0 + step * STEP;
    size_t num = tw_states(n, step);
    int status = 0;

    snprintf(metric, sizeof(metric), "tw%zu", n % 2);
    snprintf(host, sizeof(host), "h%zu", n);
    for (size_t k = 0; k < num; k++) {
        state_name(k, names[k], sizeof(names[k]));
        ptrs[k] = names[k];
    }

    /* A set that is deleted between its register and its point is not
     * there, and the point is not stored: it is sent again */
    if ((n % 4) < 2) {
        metric_family_t fam = {.name = metric, .type = METRIC_TYPE_STATE_SET};
        metric_t m = {.time = MS_TO_CDTIME_T(time), .interval = MS_TO_CDTIME_T(STEP)};

        for (size_t k = 0; k < num; k++)
            status |= state_set_add(&m.value.state_set, ptrs[k], state_enabled(n, k, time));
        status |= metric_label_set(&m, "host", host);
        status |= metric_family_metric_append(&fam, m);
        metric_reset(&m, METRIC_TYPE_STATE_SET);
        if (status == 0) {
            for (int tries = 0; tries < 100; tries++) {
                status = mdb_insert_metric_family(mdb, &fam);
                if (status == 0)
                    break;
            }
        }
        metric_family_metric_reset(&fam);

        return status;
    }

    label_set_t labels = {0};
    label_set_add(&labels, true, "host", host);

    for (int tries = 0; tries < 100; tries++) {
        uint8_t bits[STATES];
        mdb_metric_id_t id = 0;

        status = mdb_register_state_set(mdb, metric, &labels, ptrs, num, STEP, time, bits, &id);
        if (status != 0)
            break;

        uint64_t mask = 0;
        for (size_t k = 0; k < num; k++) {
            if (state_enabled(n, k, time))
                mask |= UINT64_C(1) << bits[k];
        }
        status = mdb_insert_metric_id(mdb, id, time, STEP, MDB_VALUE_STATE_SET(mask));
        /* the set that was registered again has less states than the mask */
        if ((status != ENOENT) && (status != EINVAL))
            break;
    }
    label_set_reset(&labels);

    return status;
}

static void *tw_writer(void *arg)
{
    tw_writer_t *writer = arg;
    tw_t *tw = writer->tw;

    for (size_t step = 1; step <= tw->steps; step++) {
        for (size_t n = writer->number; n < THREAD_SETS; n += THREAD_WRITERS) {
            int status = tw_send(tw->mdb, n, step);
            if (status != 0)
                tw_error(tw, "a set is not stored", status);
        }
    }

    return NULL;
}

static void *tw_reader(void *arg)
{
    tw_t *tw = arg;
    static const char *const queries[] = {"tw0", "tw1{tw1=~\"s0.\"}", "tw0{tw0!=\"s01\"}",
                                          "{host=\"h3\"}", "tw1{tw1=\"s05\",host!=\"h1\"}"};
    size_t n = 0;

    while (!tw_stopped(tw)) {
        if (db_query(tw->mdb, queries[n % STATIC_ARRAY_SIZE(queries)], MQL_CF_AVG, 4 * STEP,
                     T0, T0 + 40 * STEP, NULL, NULL, NULL) == UINT64_MAX)
            tw_error(tw, "a query fails", (int)(n % STATIC_ARRAY_SIZE(queries)));
        n++;

        char metric[] = "tw0";
        mdb_series_list_t *series = mdb_get_series(tw->mdb);
        if (series != NULL)
            mdb_series_list_free(series);
        strlist_t *values = mdb_get_metric_label_value(tw->mdb, metric, metric);
        if (values != NULL)
            strlist_free(values);

        __atomic_add_fetch(&tw->queries, 1, __ATOMIC_RELAXED);
    }

    return NULL;
}

static void *tw_flusher(void *arg)
{
    tw_t *tw = arg;

    while (!tw_stopped(tw)) {
        int status = mdb_flush(tw->mdb);
        if (status != 0)
            tw_error(tw, "the flush fails", status);
        status = mdb_maintain(tw->mdb);
        if (status != 0)
            tw_error(tw, "the maintenance fails", status);
        sched_yield();
    }

    return NULL;
}

static void *tw_deleter(void *arg)
{
    tw_t *tw = arg;
    uint64_t rnd = 0x2545f4914f6cdd1dULL;

    while (!tw_stopped(tw)) {
        size_t n = rnd_next(&rnd) % THREAD_SETS;
        char metric[32];
        char host[32];
        label_set_t labels = {0};

        snprintf(metric, sizeof(metric), "tw%zu", n % 2);
        snprintf(host, sizeof(host), "h%zu", n);
        label_set_add(&labels, true, "host", host);
        mdb_delete_metric(tw->mdb, metric, &labels);
        label_set_reset(&labels);

        if ((rnd_next(&rnd) % 4) == 0)
            db_delete_match(tw->mdb, "tw1{tw1=\"s09\"}");

        for (int i = 0; i < 50; i++)
            sched_yield();
    }

    return NULL;
}

/* The sets have the states and the values that were sent at a step. */
static int tw_check(mdb_t *mdb, size_t step)
{
    int fails = 0;
    uint64_t time = T0 + step * STEP;

    for (size_t n = 0; n < THREAD_SETS; n++) {
        char selector[64];
        size_t series = 0;

        snprintf(selector, sizeof(selector), "tw%zu{host=\"h%zu\"}", n % 2, n);
        if ((db_query(mdb, selector, MQL_CF_LAST, STEP, time, time, &series, NULL, NULL) ==
             UINT64_MAX) || (series != tw_states(n, step))) {
            printf("the set %zu has %zu states, and not %zu\n", n, series, tw_states(n, step));
            fails++;
        }

        for (size_t k = 0; k < tw_states(n, step); k++) {
            snprintf(selector, sizeof(selector), "tw%zu{host=\"h%zu\",tw%zu=\"s%02zu\"}", n % 2,
                     n, n % 2, k);
            if (db_value(mdb, selector, time) != (state_enabled(n, k, time) ? 1 : 0))
                fails++;
        }
    }

    return fails;
}

DEF_TEST(threads)
{
    db_t db;
    test_now = T0 + 100000 * STEP;
    OK(db_start(&db, true) == 0);

    tw_t tw = {.mdb = db.mdb, .steps = SWEEP_NUM(3000, 200)};
    tw_writer_t writers[THREAD_WRITERS];
    pthread_t writer_tids[THREAD_WRITERS];
    pthread_t tids[4];

    for (size_t i = 0; i < THREAD_WRITERS; i++) {
        writers[i] = (tw_writer_t){.tw = &tw, .number = i};
        OK(pthread_create(&writer_tids[i], NULL, tw_writer, &writers[i]) == 0);
    }
    OK(pthread_create(&tids[0], NULL, tw_reader, &tw) == 0);
    OK(pthread_create(&tids[1], NULL, tw_reader, &tw) == 0);
    OK(pthread_create(&tids[2], NULL, tw_flusher, &tw) == 0);
    OK(pthread_create(&tids[3], NULL, tw_deleter, &tw) == 0);

    for (size_t i = 0; i < THREAD_WRITERS; i++)
        pthread_join(writer_tids[i], NULL);
    __atomic_store_n(&tw.stop, true, __ATOMIC_RELAXED);
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(tids); i++)
        pthread_join(tids[i], NULL);

    EXPECT_EQ_UINT64(0, tw.errors);
    OK(tw.queries > 0);

    /* The sets that were deleted come back, and all of them have the
     * states and the values of a step more */
    size_t last = tw.steps + 1;
    int fails = 0;
    for (size_t n = 0; n < THREAD_SETS; n++)
        fails += tw_send(db.mdb, n, last) != 0 ? 1 : 0;
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_UINT64(THREAD_SETS, db_stats(db.mdb).series);
    EXPECT_EQ_INT(0, tw_check(db.mdb, last));

    /* also in the database that is opened with what the threads wrote */
    EXPECT_EQ_INT(0, db_reopen(&db));
    EXPECT_EQ_UINT64(THREAD_SETS, db_stats(db.mdb).series);
    EXPECT_EQ_INT(0, tw_check(db.mdb, last));

    db_stop(&db);

    return 0;
}

int main(void)
{
    static const mdb_index_type_t indexes[] = {MDB_INDEX_METRIC, MDB_INDEX_GLOBAL};

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(indexes); i++) {
        run_index = indexes[i];
        printf("# index %s\n", mdb_index_type_name(run_index));

        RUN_TEST(memory);
        RUN_TEST(change);
        RUN_TEST(bits);
        RUN_TEST(limits);
        RUN_TEST(delete);
        RUN_TEST(disk);
        RUN_TEST(random);
        RUN_TEST(threads);
    }

    END_TEST;
}
