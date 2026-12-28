// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "log.h"

#include <pthread.h>
#include <regex.h>
#include <math.h>
#include <errno.h>

#include "libutils/time.h"
#include "libutils/strbuf.h"
#include "libutils/dtoa.h"
#include "libmdb/mdb_priv.h"
#include "libmql/util.h"

/* Series that are read with the lock of the indexes taken once: a query does
 * not hold it for all its series. */
#define MDB_FETCH_GROUP 64

static int mdb_series_id_cmp(const void *a, const void *b)
{
    const mdb_index_metric_t *ma = *(mdb_index_metric_t * const *)a;
    const mdb_index_metric_t *mb = *(mdb_index_metric_t * const *)b;

    if (ma->id < mb->id)
        return -1;
    return ma->id > mb->id ? 1 : 0;
}

/* Sort the series by ID and leave every one of them once: the order in which
 * the locks of several series are taken. Returns how many there are. */
static size_t mdb_series_sort(mdb_index_metric_t **series, size_t num)
{
    if (num < 2)
        return num;

    qsort(series, num, sizeof(*series), mdb_series_id_cmp);

    size_t n = 1;
    for (size_t i = 1; i < num; i++) {
        if (series[i] != series[n - 1])
            series[n++] = series[i];
    }

    return n;
}

/* The locks of all the series, that are sorted by ID and are not repeated
 * (see mdb_series_sort): two batches with the same series, in any order,
 * never wait for each other forever. */
static void mdb_series_lock_all(mdb_t *mdb, mdb_index_metric_t *const *series, size_t num)
{
    if (!mdb->series_locks)
        return;

    for (size_t i = 0; i < num; i++)
        pthread_mutex_lock(&series[i]->lock);
}

static void mdb_series_unlock_all(mdb_t *mdb, mdb_index_metric_t *const *series, size_t num)
{
    if (!mdb->series_locks)
        return;

    for (size_t i = 0; i < num; i++)
        pthread_mutex_unlock(&series[i]->lock);
}

void mdb_set_series_locks(mdb_t *mdb, bool enable)
{
    if (mdb != NULL)
        mdb->series_locks = enable;
}

int mdb_config(mdb_t *mdb, mdb_config_t *config)
{
    if (mdb == NULL)
        return -1;

    if (config == NULL)
        return -1;

    if ((config->index != MDB_INDEX_METRIC) && (config->index != MDB_INDEX_GLOBAL))
        return -1;

    if ((config->storage != MDB_STORAGE_DEFAULT) && (config->storage != MDB_STORAGE_MEMORY) &&
        (config->storage != MDB_STORAGE_DISK))
        return -1;

    mdb_storage_t storage = mdb_config_storage(config);
    bool has_path = (config->path != NULL) && (config->path[0] != '\0');
    if ((storage == MDB_STORAGE_DISK) && !has_path)
        return -1;

    /* They are of the structures that mdb_init creates */
    if (!mdb->initialized) {
        char *path = NULL;
        if (has_path) {
            path = strdup(config->path);
            if (path == NULL)
                return -1;
        }
        free(mdb->path);
        mdb->path = path;
        mdb->storage_type = storage;

        if (config->memory_points > 0)
            mdb->storage.mem.length = config->memory_points;
        if (config->memory_duration > 0)
            mdb->storage.mem.duration = config->memory_duration;
        mdb->index_type = config->index;
    }

    if (config->wal_sync > 0)
        mdb->wal_sync = config->wal_sync;
    if (config->wal_size > 0)
        mdb->wal_size = config->wal_size;
    if (config->flush_interval > 0)
        mdb->flush_interval = config->flush_interval;
    if (config->query_read > 0)
        mdb->query_read = config->query_read;

    /* 0 is to not have them */
    mdb->retention_time = config->retention_time;
    mdb->retention_size = config->retention_size;
    mdb->min_free_space = config->min_free_space;
    mdb->merge_io_limit = config->merge_io_limit;
    mdb->max_series = config->max_series;
    mdb->max_label_length = config->max_label_length;
    mdb->future_tolerance = config->future_tolerance > 0 ? config->future_tolerance
                                                         : MDB_DEFAULT_FUTURE_TOLERANCE;

    mdb_set_lookback(mdb, config->lookback);
    mdb_set_query_timeout(mdb, config->query_timeout);

    return 0;
}

const char *mdb_storage_name(mdb_storage_t storage)
{
    switch (storage) {
    case MDB_STORAGE_MEMORY:
        return "memory";
    case MDB_STORAGE_DISK:
        return "disk";
    case MDB_STORAGE_DEFAULT:
        break;
    }

    return NULL;
}

int mdb_storage_parse(const char *name, mdb_storage_t *storage)
{
    if ((name == NULL) || (storage == NULL))
        return EINVAL;

    if (strcasecmp(name, "memory") == 0) {
        *storage = MDB_STORAGE_MEMORY;
        return 0;
    }

    if (strcasecmp(name, "disk") == 0) {
        *storage = MDB_STORAGE_DISK;
        return 0;
    }

    return EINVAL;
}

mdb_storage_t mdb_config_storage(const mdb_config_t *config)
{
    if (config == NULL)
        return MDB_STORAGE_MEMORY;

    if (config->storage != MDB_STORAGE_DEFAULT)
        return config->storage;

    bool has_path = (config->path != NULL) && (config->path[0] != '\0');

    return has_path ? MDB_STORAGE_DISK : MDB_STORAGE_MEMORY;
}

const char *mdb_index_type_name(mdb_index_type_t type)
{
    switch (type) {
    case MDB_INDEX_METRIC:
        return "metric";
    case MDB_INDEX_GLOBAL:
        return "global";
    }

    return NULL;
}

int mdb_index_type_parse(const char *name, mdb_index_type_t *type)
{
    if ((name == NULL) || (type == NULL))
        return EINVAL;

    if (strcasecmp(name, "metric") == 0) {
        *type = MDB_INDEX_METRIC;
        return 0;
    }

    if (strcasecmp(name, "global") == 0) {
        *type = MDB_INDEX_GLOBAL;
        return 0;
    }

    return EINVAL;
}

int mdb_stats(mdb_t *mdb, mdb_stats_t *stats)
{
    if ((mdb == NULL) || (stats == NULL))
        return EINVAL;

    *stats = (mdb_stats_t){0};

    /* what the indexes have, with their lock */
    pthread_rwlock_rdlock(&mdb->lock_index);

    stats->series = mdb_index_size(&mdb->index);

    if (mdb->index_type == MDB_INDEX_GLOBAL) {
        const mdb_rindex_stats_t *rstats = &mdb->rindex_global.stats;
        stats->metrics = rstats->metrics;
        stats->labels = rstats->labels;
        stats->label_values = rstats->values;
        stats->index_sets = rstats->sets;
        stats->index_ids = rstats->ids;
    } else {
        const mdb_rindex_stats_t *rstats = &mdb->rindex.stats;
        stats->metrics = rstats->metrics;
        /* a label has a node in every metric that has it */
        stats->labels = mdb_rindex_label_names(&mdb->rindex);
        stats->label_values = rstats->values;
        stats->index_sets = rstats->sets;
        stats->index_ids = rstats->ids;
    }

    pthread_rwlock_unlock(&mdb->lock_index);

    pthread_mutex_lock(&mdb->lock_family);
    stats->families = mdb->family.family_table.used;
    pthread_mutex_unlock(&mdb->lock_family);

    stats->strings = mdb_strpool_size(mdb->strpool);

    mdb_counters_t *counters = &mdb->counters;

    stats->series_created = mdb_counter_get(&counters->series_created);
    stats->points_inserted = mdb_counter_get(&counters->points[MDB_INSERT_OK]);
    for (size_t i = MDB_INSERT_OK + 1; i < MDB_INSERT_RESULTS; i++)
        stats->points_rejected[i] = mdb_counter_get(&counters->points[i]);
    stats->queries = mdb_counter_get(&counters->queries);
    stats->queries_failed = mdb_counter_get(&counters->queries_failed);
    stats->query_series = mdb_counter_get(&counters->query_series);
    stats->query_points = mdb_counter_get(&counters->query_points);

    stats->wal_syncs = mdb_counter_get(&counters->wal_syncs);
    stats->wal_failures = mdb_counter_get(&counters->wal_failures);
    stats->flushes = mdb_counter_get(&counters->flushes);
    stats->flush_failures = mdb_counter_get(&counters->flush_failures);
    stats->flush_time = mdb_counter_get(&counters->flush_time);
    stats->flush_strips = mdb_counter_get(&counters->flush_strips);
    stats->flush_points = mdb_counter_get(&counters->flush_points);
    stats->flush_bytes = mdb_counter_get(&counters->flush_bytes);
    stats->query_strips = mdb_counter_get(&counters->query_strips);
    stats->query_bytes = mdb_counter_get(&counters->query_bytes);
    stats->query_damaged = mdb_counter_get(&counters->query_damaged);

    stats->series_removed = mdb_counter_get(&counters->series_removed);
    stats->series_rejected = mdb_counter_get(&counters->series_rejected);
    stats->series_released = mdb_counter_get(&counters->series_released);
    stats->clock_resets = mdb_counter_get(&counters->clock_resets);
    stats->merges = mdb_counter_get(&counters->merges);
    stats->merge_failures = mdb_counter_get(&counters->merge_failures);
    stats->merge_time = mdb_counter_get(&counters->merge_time);
    stats->merge_bytes_read = mdb_counter_get(&counters->merge_bytes_read);
    stats->merge_bytes_written = mdb_counter_get(&counters->merge_bytes_written);
    stats->merge_unknown = mdb_counter_get(&counters->merge_unknown);
    stats->files_set_aside = mdb_counter_get(&counters->files_set_aside);
    stats->partitions_deleted = mdb_counter_get(&counters->partitions_deleted);
    stats->data_oldest = __atomic_load_n(&mdb->data_oldest, __ATOMIC_RELAXED);
    stats->retention_floor = __atomic_load_n(&mdb->retention_floor, __ATOMIC_RELAXED);

    if (mdb_is_disk(mdb)) {
        mdb_fileset_t *files = mdb_files_get(mdb);
        if (files != NULL) {
            stats->data_files = files->num;
            stats->data_bytes = files->bytes;
            mdb_fileset_unref(files);
        }

        pthread_mutex_lock(&mdb->wal_lock);
        if (mdb->wal != NULL)
            stats->wal_bytes = mdb_wal_size(mdb->wal);
        pthread_mutex_unlock(&mdb->wal_lock);
    }

    /* A block is counted as sealed before it can be freed, and the freed
     * ones are read first: there are never more of them than sealed ones. */
    stats->blocks_freed = mdb_counter_get(&counters->blocks.freed);
    stats->blocks_sealed = mdb_counter_get(&counters->blocks.sealed);
    stats->blocks = stats->blocks_sealed - stats->blocks_freed;

    return 0;
}

uint64_t mdb_get_lookback(mdb_t *mdb)
{
    if (mdb == NULL)
        return MDB_DEFAULT_LOOKBACK;

    return __atomic_load_n(&mdb->lookback, __ATOMIC_RELAXED);
}

void mdb_set_lookback(mdb_t *mdb, uint64_t lookback)
{
    if (mdb == NULL)
        return;

    if (lookback == 0)
        lookback = MDB_DEFAULT_LOOKBACK;

    __atomic_store_n(&mdb->lookback, lookback, __ATOMIC_RELAXED);
}

uint64_t mdb_get_query_timeout(mdb_t *mdb)
{
    if (mdb == NULL)
        return MDB_DEFAULT_QUERY_TIMEOUT;

    return __atomic_load_n(&mdb->query_timeout, __ATOMIC_RELAXED);
}

void mdb_set_query_timeout(mdb_t *mdb, uint64_t timeout)
{
    if (mdb == NULL)
        return;

    if (timeout == 0)
        timeout = MDB_DEFAULT_QUERY_TIMEOUT;

    __atomic_store_n(&mdb->query_timeout, timeout, __ATOMIC_RELAXED);
}

/* The database as the source of the series of the queries, see mdb_source. */
static mql_timeseries_set_t *mdb_source_fetch(void *data, mql_budget_t *budget,
                                              const mql_fetch_t *fetch, int *error)
{
    if (fetch == NULL) {
        if (error != NULL)
            *error = EINVAL;
        return NULL;
    }

    return mdb_fetch_range(data, budget, fetch->cf, fetch->cfarg, fetch->match, fetch->range,
                           fetch->lookback, fetch->start, fetch->end, fetch->step, error);
}

static uint64_t mdb_source_lookback(void *data)
{
    return mdb_get_lookback(data);
}

static uint64_t mdb_source_query_timeout(void *data)
{
    return mdb_get_query_timeout(data);
}

mdb_t *mdb_alloc(void)
{
    mdb_t *mdb = calloc(1, sizeof(*mdb));
    if (mdb == NULL)
        return NULL;

    pthread_mutex_init(&mdb->lock_family, NULL);
    pthread_rwlock_init(&mdb->lock_index, NULL);
    pthread_mutex_init(&mdb->sync_lock, NULL);
    pthread_mutex_init(&mdb->durable_lock, NULL);
    pthread_cond_init(&mdb->sync_cond, NULL);
    pthread_mutex_init(&mdb->segment_gate, NULL);
    pthread_rwlock_init(&mdb->segment_lock, NULL);
    pthread_mutex_init(&mdb->wal_lock, NULL);
    pthread_mutex_init(&mdb->files_lock, NULL);
    pthread_mutex_init(&mdb->flush_lock, NULL);
    pthread_mutex_init(&mdb->flush_wait, NULL);
    pthread_cond_init(&mdb->flush_cond, NULL);
    pthread_mutex_init(&mdb->maintain_lock, NULL);
    pthread_mutex_init(&mdb->maintain_wait, NULL);
    pthread_cond_init(&mdb->maintain_cond, NULL);
    mdb->series_locks = true;
    mdb->sync_thread = true;
    mdb->flush_thread = true;
    mdb->maintain_thread = true;
    mdb->future_tolerance = MDB_DEFAULT_FUTURE_TOLERANCE;
    mdb->wal_sync = MDB_DEFAULT_WAL_SYNC;
    mdb->wal_size = MDB_DEFAULT_WAL_SIZE;
    mdb->flush_interval = MDB_DEFAULT_FLUSH_INTERVAL;
    mdb->flush_strips = MDB_FLUSH_STRIPS;
    mdb->query_read = MDB_DEFAULT_QUERY_READ;

    mdb->lookback = MDB_DEFAULT_LOOKBACK;
    mdb->query_timeout = MDB_DEFAULT_QUERY_TIMEOUT;

    mdb->source = (mql_source_t){
        .data = mdb,
        .fetch = mdb_source_fetch,
        .lookback = mdb_source_lookback,
        .query_timeout = mdb_source_query_timeout,
    };

    return mdb;
}

uint64_t mdb_now(mdb_t *mdb)
{
    if (mdb->clock != NULL)
        return mdb->clock(mdb->clock_data);

    return CDTIME_T_TO_MS(cdtime());
}

void mdb_set_clock(mdb_t *mdb, mdb_clock_t clock, void *data)
{
    if (mdb == NULL)
        return;

    mdb->clock = clock;
    mdb->clock_data = data;
}

const mql_source_t *mdb_source(mdb_t *mdb)
{
    if (mdb == NULL)
        return NULL;

    return &mdb->source;
}

int mdb_init(mdb_t *mdb)
{
    if (mdb == NULL)
        return -1;

    if (mdb->initialized)
        return -1;

    mdb->strpool = mdb_strpool_alloc(1024);
    if (mdb->strpool == NULL)
        return -1;

    mdb_family_init(&mdb->family, mdb->strpool);
    if (mdb->index_type == MDB_INDEX_GLOBAL) {
        if (mdb_rindex_global_init(&mdb->rindex_global, mdb->strpool) != 0)
            return -1;
    } else {
        if (mdb_rindex_init(&mdb->rindex, mdb->strpool) != 0)
            return -1;
    }
    if (mdb_index_init(&mdb->index, mdb->strpool) != 0)
        return -1;
    mdb->storage.mem.stats = &mdb->counters.blocks;
    /* with the storage in disk a block is in memory until it is in a file */
    mdb->storage.mem.flush = mdb_is_disk(mdb);
    if (mdb_storage_init(&mdb->storage, mdb->strpool) != 0)
        return -1;

    mdb->initialized = true;

    return 0;
}

static int mdb_reverse_insert(mdb_t *mdb, const mdb_index_metric_t *m);

static int mdb_reverse_insert_states(mdb_t *mdb, const mdb_index_metric_t *m, size_t first);

int mdb_set_io(mdb_t *mdb, mdb_io_t *io)
{
    if ((mdb == NULL) || (mdb->base != NULL))
        return -1;

    mdb->io = io;

    return 0;
}

/* What is read of the catalog: the series, in its order. */
typedef struct {
    mdb_t *mdb;
    mdb_index_metric_t **series;
    size_t num;
    size_t alloc;
    uint64_t skipped; /* records that are not of a catalog that is right */
} mdb_load_t;

static int mdb_load_metric(void *ctx, uint32_t number, const char *name)
{
    mdb_load_t *load = ctx;
    mdb_index_t *index = &load->mdb->index;

    int status = mdb_index_name_set(index, name, number);
    if (status == EEXIST) {
        /* the same name again is the same name */
        mdb_index_name_t *iname = mdb_index_name_number(index, number);
        if ((iname == NULL) || (strcmp(iname->name->str, name) != 0))
            load->skipped++;
        return 0;
    }

    if (status == ERANGE) {
        load->skipped++;
        return 0;
    }

    if (status != 0)
        return status;

    mdb_index_name_number(index, number)->saved = true;

    return 0;
}

static int mdb_load_series(void *ctx, uint64_t id, uint32_t metric, uint64_t created,
                           const mdb_catalog_label_t *labels, size_t labels_num)
{
    mdb_load_t *load = ctx;
    mdb_t *mdb = load->mdb;

    mdb_index_name_t *iname = mdb_index_name_number(&mdb->index, metric);
    if (iname == NULL) {
        load->skipped++;
        return 0;
    }

    if (load->num == load->alloc) {
        size_t alloc = load->alloc == 0 ? 1024 : load->alloc * 2;
        mdb_index_metric_t **series = realloc(load->series, alloc * sizeof(*series));
        if (series == NULL)
            return ENOMEM;
        load->series = series;
        load->alloc = alloc;
    }

    /* The labels as they were registered: the index copies them */
    label_pair_t *pairs = NULL;
    if (labels_num > 0) {
        pairs = malloc(labels_num * sizeof(*pairs));
        if (pairs == NULL)
            return ENOMEM;
        for (size_t i = 0; i < labels_num; i++) {
            pairs[i].name = (char *)(uintptr_t)labels[i].name;
            pairs[i].value = (char *)(uintptr_t)labels[i].value;
        }
    }
    label_set_t set = {.ptr = pairs, .num = labels_num};

    errno = 0;
    mdb_index_metric_t *m = mdb_index_insert_id(&mdb->index, id, iname->name->str, &set,
                                                (uint32_t)(created / 1000));
    int error = errno;
    free(pairs);

    if (m == NULL) {
        if (error != EEXIST)
            return error != 0 ? error : ENOMEM;
        /* two series with the same ID, or with the same labels */
        load->skipped++;
        return 0;
    }

    int status = mdb_storage_id_init(&mdb->storage, &m->sid, 0);
    if (status != 0)
        return status;

    load->series[load->num++] = m;

    return 0;
}

static int mdb_load_removal(void *ctx, uint64_t id)
{
    mdb_load_t *load = ctx;
    mdb_t *mdb = load->mdb;

    /* The data files can have its strips: the merges do not write them.
     * The ones that no file has are forgotten when the files are read. A
     * catalog that was written again only has the removal. */
    if (mdb_metric_id_set_append(&mdb->removed, id) != 0)
        return ENOMEM;
    mdb->catalog_removals++;

    mdb_index_metric_t *m = mdb_index_find_id(&mdb->index, id);
    if (m == NULL)
        return 0;

    /* It is freed when all the catalog is read: it is in the series that
     * were read */
    mdb_index_remove(&mdb->index, m);
    mdb_index_metric_purge(&mdb->index, &mdb->storage, m);

    return 0;
}

static int mdb_load_family(void *ctx, const char *name, uint8_t type, const char *unit,
                           const char *help)
{
    mdb_load_t *load = ctx;
    mdb_t *mdb = load->mdb;

    pthread_mutex_lock(&mdb->lock_family);
    int status = mdb_family_set(&mdb->family, name, (metric_type_t)type, unit, help);
    pthread_mutex_unlock(&mdb->lock_family);

    return status == 0 ? 0 : ENOMEM;
}

/* The states of a state set: after the ones that the series has. The
 * reverse index has them when it has the series, after all the catalog. */
static int mdb_load_states(void *ctx, uint64_t id, uint32_t first, uint64_t time,
                           const mdb_catalog_label_t *states, size_t states_num)
{
    mdb_load_t *load = ctx;
    mdb_t *mdb = load->mdb;

    /* the ones of a series that was removed, and the ones that it has */
    mdb_index_metric_t *m = mdb_index_find_id(&mdb->index, id);
    if ((m == NULL) || (first < m->states))
        return 0;

    const char *names[INDEX_STATES_MAX];
    if ((first > m->states) || (states_num > INDEX_STATES_MAX)) {
        load->skipped++;
        return 0;
    }
    for (size_t i = 0; i < states_num; i++)
        names[i] = states[i].name;

    int status = mdb_index_metric_states_add(&mdb->index, m, names, states_num, time);
    if (status == ENOSPC) {
        load->skipped++;
        return 0;
    }

    return status;
}

static const mdb_catalog_loader_t mdb_loader = {
    .metric = mdb_load_metric,
    .series = mdb_load_series,
    .removal = mdb_load_removal,
    .family = mdb_load_family,
    .states = mdb_load_states,
};

/* Write in the catalog the states of a state set, from one of them: a
 * record for the ones that were added at the same time. */
static int mdb_series_states_save(mdb_catalog_t *catalog, const mdb_index_metric_t *m, size_t first)
{
    const mdb_index_state_t *states = mdb_index_metric_states(m);
    int status = 0;

    while ((status == 0) && (first < m->states)) {
        const char *names[INDEX_STATES_MAX];
        size_t num = 0;

        while (((first + num) < m->states) && (states[first + num].time == states[first].time)) {
            names[num] = states[first + num].name->str;
            num++;
        }

        status = mdb_catalog_add_states(catalog, m->id, (uint32_t)first, states[first].time, names,
                                        num);
        first += num;
    }

    return status;
}

/* Write a series, with the lock of the indexes for writing: in the WAL, if
 * it is not NULL, and then in the catalog, with the name of its metric
 * before it if the catalog does not have it. */
static int mdb_series_save(mdb_t *mdb, mdb_wal_t *wal, mdb_catalog_t *catalog,
                           const mdb_index_metric_t *m)
{
    mdb_index_name_t *iname = mdb_index_name_number(&mdb->index, m->metric);
    if (iname == NULL)
        return EINVAL;

    mdb_catalog_label_t stack[16];
    mdb_catalog_label_t *labels = stack;
    if (m->labels.num > (sizeof(stack) / sizeof(stack[0]))) {
        labels = malloc(m->labels.num * sizeof(*labels));
        if (labels == NULL)
            return ENOMEM;
    }

    for (size_t i = 0; i < m->labels.num; i++) {
        labels[i].name = m->labels.ptr[i].name->str;
        labels[i].value = m->labels.ptr[i].value->str;
    }

    uint64_t created = (uint64_t)m->created * 1000;
    int status = 0;

    /* All that is in the catalog was in the WAL before */
    if (wal != NULL)
        status = mdb_wal_append_series(wal, m->id, m->metric, iname->name->str, created, labels,
                                       m->labels.num, NULL);

    int saved = 0;
    if ((status == 0) && !iname->saved) {
        saved = mdb_catalog_add_metric(catalog, iname->number, iname->name->str);
        if (saved == 0)
            iname->saved = true;
    }

    if ((status == 0) && (saved == 0))
        saved = mdb_catalog_add_series(catalog, m->id, m->metric, created, labels, m->labels.num);

    if ((status == 0) && (saved != 0)) {
        /* A series that is in the WAL is registered, also if the catalog
         * cannot have it now: the catalog is written again before a flush
         * deletes that segment of the WAL. */
        if (wal != NULL)
            __atomic_store_n(&mdb->catalog_stale, true, __ATOMIC_RELAXED);
        else
            status = saved;
    }

    if (labels != stack)
        free(labels);

    return status;
}

/* Write the catalog again with what the database has in memory: the names
 * of the metrics, the series by ID and the families. With the lock of the
 * indexes, for reading or for writing: no series is registered meanwhile. */
int mdb_catalog_rewrite(mdb_t *mdb)
{
    mdb_index_t *index = &mdb->index;
    mdb_catalog_t *catalog = NULL;

    int status = mdb_base_rewrite_begin(mdb->base, &catalog);
    if (status != 0)
        return status;

    size_t num = mdb_index_size(index);
    mdb_index_metric_t **series = malloc((num > 0 ? num : 1) * sizeof(*series));
    if (series == NULL)
        status = ENOMEM;

    for (uint32_t number = 1; (status == 0) && (number < index->names_num); number++) {
        mdb_index_name_t *iname = index->names[number];
        if (iname == NULL)
            continue;

        status = mdb_catalog_add_metric(catalog, iname->number, iname->name->str);
        if (status == 0)
            iname->saved = true;
    }

    if (status == 0) {
        size_t n = 0;
        htable_iter_t iter = {0};
        mdb_index_metric_t *m = NULL;
        while (((m = htable_next(&index->id_table, &iter)) != NULL) && (n < num))
            series[n++] = m;

        qsort(series, n, sizeof(*series), mdb_series_id_cmp);

        for (size_t i = 0; (status == 0) && (i < n); i++) {
            status = mdb_series_save(mdb, NULL, catalog, series[i]);
            if (status == 0)
                status = mdb_series_states_save(catalog, series[i], 0);
        }
    }

    free(series);

    /* the series that were deleted and can have strips in the data files */
    for (uint32_t i = 0; (status == 0) && (i < mdb->removed.num); i++)
        status = mdb_catalog_add_removal(catalog, mdb->removed.ptr[i]);
    if (status == 0)
        __atomic_store_n(&mdb->catalog_removals, mdb->removed.num, __ATOMIC_RELAXED);

    if (status == 0) {
        pthread_mutex_lock(&mdb->lock_family);

        htable_iter_t iter = {0};
        mdb_family_entry_t *fam = NULL;
        while ((status == 0) &&
               ((fam = htable_next(&mdb->family.family_table, &iter)) != NULL))
            status = mdb_catalog_add_family(catalog, fam->name->str, (uint8_t)fam->type,
                                            fam->unit != NULL ? fam->unit->str : NULL,
                                            fam->help != NULL ? fam->help->str : NULL);

        pthread_mutex_unlock(&mdb->lock_family);
    }

    int end_status = mdb_base_rewrite_end(mdb->base, catalog, status == 0);

    return status != 0 ? status : end_status;
}

int mdb_load_index(mdb_t *mdb)
{
    if ((mdb == NULL) || !mdb->initialized)
        return -1;

    if (mdb->storage_type != MDB_STORAGE_DISK)
        return 0;

    if ((mdb->base != NULL) || (mdb->path == NULL))
        return -1;

    mdb_io_t *io = mdb->io != NULL ? mdb->io : mdb_io_posix();
    mdb_load_t load = {.mdb = mdb};
    mdb_base_open_t open = {0};
    mdb_base_t *base = NULL;

    pthread_rwlock_wrlock(&mdb->lock_index);

    int status = mdb_base_open(io, mdb->path, CDTIME_T_TO_MS(cdtime()), NULL, &mdb_loader, &load,
                               &base, &open);

    /* The series that were read and not removed, in the order of the
     * catalog, that is the one of their IDs: every one is the last of the
     * sets of the reverse index */
    size_t series = 0;
    for (size_t i = 0; i < load.num; i++) {
        mdb_index_metric_t *m = load.series[i];
        if (m->purged) {
            mdb_index_metric_free(m);
            continue;
        }

        if (status == 0) {
            if (mdb_reverse_insert(mdb, m) != 0)
                status = ENOMEM;
            series++;
        }
    }
    free(load.series);

    if (status == 0) {
        /* a block of the memory has points of only one partition */
        mdb_manifest_t manifest = {0};
        status = mdb_base_manifest(base, &manifest);
        if (status == 0)
            mdb->storage.mem.partition = manifest.partition;
        mdb_manifest_reset(&manifest);
    }

    if (status == 0) {
        mdb->base = base;
        mdb->id_limit = mdb_base_id_limit(base);
        /* no ID that could be given before is given again */
        if (mdb->index.next_id < mdb->id_limit)
            mdb->index.next_id = mdb->id_limit;

        if (open.catalog.rewrite) {
            WARNING("The catalog of the database in '%s' is damaged: %" PRIu64 " blocks were "
                    "read from its second copy and %" PRIu64 " bytes are lost. It is written "
                    "again.", mdb->path, open.catalog.repaired, open.catalog.lost);
            status = mdb_catalog_rewrite(mdb);
        }
    }

    pthread_rwlock_unlock(&mdb->lock_index);

    if (status != 0) {
        mdb->base = NULL;
        mdb_base_close(base);

        const char *reason = strerror(status);
        if (status == EWOULDBLOCK)
            reason = "another process has it open";
        else if (status == ENOTEMPTY)
            reason = "it has data and no MANIFEST";
        else if (status == EBADMSG)
            reason = "its MANIFEST or its catalog are damaged";
        else if (status == ENOTSUP)
            reason = "it is of a version that is not known";
        ERROR("The database in '%s' cannot be opened: %s.", mdb->path, reason);

        return -1;
    }

    if (load.skipped > 0)
        WARNING("The catalog of the database in '%s' has %" PRIu64 " records that are not "
                "valid.", mdb->path, load.skipped);

    /* the removals of the catalog, sorted and once every one */
    mdb_metric_id_set_sort(&mdb->removed);
    uint32_t unique = 0;
    for (uint32_t i = 0; i < mdb->removed.num; i++) {
        if ((unique == 0) || (mdb->removed.ptr[i] != mdb->removed.ptr[unique - 1]))
            mdb->removed.ptr[unique++] = mdb->removed.ptr[i];
    }
    mdb->removed.num = unique;

    INFO("The database in '%s' is %s: %zu series.", mdb->path,
         open.created ? "created" : "opened", series);

    return 0;
}

/* Tell the last ticket that is durable to the function that wants it, if
 * it is after the last one that it was told. */
static void mdb_durable_tell(mdb_t *mdb)
{
    uint64_t durable = __atomic_load_n(&mdb->durable, __ATOMIC_RELAXED);

    pthread_mutex_lock(&mdb->durable_lock);
    if (durable > mdb->durable_told) {
        mdb->durable_told = durable;
        if (mdb->durable_cb != NULL)
            mdb->durable_cb(mdb->durable_data, durable);
    }
    pthread_mutex_unlock(&mdb->durable_lock);
}

int mdb_sync(mdb_t *mdb)
{
    if (mdb == NULL)
        return -1;

    if (!mdb_is_disk(mdb))
        return 0;

    /* The segment does not change with this lock: a flush waits */
    pthread_mutex_lock(&mdb->wal_lock);

    int status = 0;
    if (mdb->wal != NULL) {
        if (__atomic_load_n(&mdb->broken, __ATOMIC_RELAXED)) {
            status = EIO;
        } else {
            uint64_t durable = 0;
            status = mdb_wal_sync(mdb->wal, &durable);
            if (status != 0) {
                mdb_wal_write_failed(mdb);
            } else {
                mdb_counter_add(&mdb->counters.wal_syncs, 1);
                uint64_t before = __atomic_load_n(&mdb->durable, __ATOMIC_RELAXED);
                if (durable > before)
                    __atomic_store_n(&mdb->durable, durable, __ATOMIC_RELAXED);

                /* a segment with too many bytes: a flush before its time */
                if ((mdb_wal_size(mdb->wal) >= mdb->wal_size) &&
                    !__atomic_load_n(&mdb->flushing, __ATOMIC_RELAXED))
                    mdb_flush_request(mdb);
            }
        }
    }

    pthread_mutex_unlock(&mdb->wal_lock);

    /* also what a flush made durable */
    mdb_durable_tell(mdb);

    return status == 0 ? 0 : -1;
}

uint64_t mdb_ticket(mdb_t *mdb)
{
    if ((mdb == NULL) || !mdb_is_disk(mdb))
        return 0;

    pthread_mutex_lock(&mdb->wal_lock);
    uint64_t ticket = mdb->wal != NULL ? mdb_wal_ticket(mdb->wal) : 0;
    pthread_mutex_unlock(&mdb->wal_lock);

    return ticket;
}

uint64_t mdb_durable(mdb_t *mdb)
{
    if (mdb == NULL)
        return 0;

    return __atomic_load_n(&mdb->durable, __ATOMIC_RELAXED);
}

int mdb_on_durable(mdb_t *mdb, mdb_durable_cb_t callback, void *data)
{
    if (mdb == NULL)
        return -1;

    pthread_mutex_lock(&mdb->durable_lock);
    mdb->durable_cb = callback;
    mdb->durable_data = data;
    pthread_mutex_unlock(&mdb->durable_lock);

    return 0;
}

void mdb_set_sync_thread(mdb_t *mdb, bool enable)
{
    if ((mdb != NULL) && !mdb->sync_running)
        mdb->sync_thread = enable;
}

/* The thread that synchronizes the WAL every wal_sync milliseconds. */
static void *mdb_sync_main(void *arg)
{
    mdb_t *mdb = arg;

    pthread_mutex_lock(&mdb->sync_lock);

    while (!mdb->sync_stop) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        uint64_t nsec = (uint64_t)ts.tv_nsec + (mdb->wal_sync % 1000) * 1000000;
        ts.tv_sec += (time_t)(mdb->wal_sync / 1000 + nsec / 1000000000);
        ts.tv_nsec = (long)(nsec % 1000000000);

        pthread_cond_timedwait(&mdb->sync_cond, &mdb->sync_lock, &ts);
        if (mdb->sync_stop)
            break;

        pthread_mutex_unlock(&mdb->sync_lock);
        mdb_sync(mdb);
        pthread_mutex_lock(&mdb->sync_lock);
    }

    pthread_mutex_unlock(&mdb->sync_lock);

    return NULL;
}

static void mdb_sync_stop(mdb_t *mdb)
{
    if (!mdb->sync_running)
        return;

    pthread_mutex_lock(&mdb->sync_lock);
    mdb->sync_stop = true;
    pthread_cond_signal(&mdb->sync_cond);
    pthread_mutex_unlock(&mdb->sync_lock);

    pthread_join(mdb->sync_tid, NULL);
    mdb->sync_running = false;
}

/* The 64 bits of a value in the WAL: 1 for an info. */
static inline uint64_t mdb_value_bits(mdb_value_t value)
{
    if (value.type == MDB_VALUE_TYPE_INFO)
        return 1;

    return value.uint64;
}

static inline mdb_value_t mdb_value_from_bits(uint64_t type, uint64_t bits)
{
    mdb_value_t value = {.type = (mdb_value_type_t)type, .uint64 = bits};

    return value;
}

/* What is read of the WAL. */
typedef struct {
    mdb_t *mdb;
    uint64_t series;  /* that the catalog did not have */
    uint64_t points;
    uint64_t ignored; /* points of series that the database does not have */
    uint64_t skipped; /* records that are not of a WAL that is right */
} mdb_replay_t;

/* A series that was registered: the catalog has it if it was written after
 * the WAL, and if not it is added now. */
static int mdb_replay_series(void *ctx, uint64_t id, uint32_t metric, const char *name,
                             uint64_t created, const mdb_catalog_label_t *labels, size_t labels_num)
{
    mdb_replay_t *replay = ctx;
    mdb_t *mdb = replay->mdb;

    if (mdb_index_find_id(&mdb->index, id) != NULL)
        return 0;

    /* the number of its metric: the one that the name has, if it has one */
    mdb_index_name_t *iname = mdb_index_name_number(&mdb->index, metric);
    if (iname == NULL) {
        int status = mdb_index_name_set(&mdb->index, name, metric);
        if ((status == EEXIST) || (status == ERANGE)) {
            replay->skipped++;
            return 0;
        }
        if (status != 0)
            return status;
    } else if (strcmp(iname->name->str, name) != 0) {
        replay->skipped++;
        return 0;
    }

    label_pair_t *pairs = NULL;
    if (labels_num > 0) {
        pairs = malloc(labels_num * sizeof(*pairs));
        if (pairs == NULL)
            return ENOMEM;
        for (size_t i = 0; i < labels_num; i++) {
            pairs[i].name = (char *)(uintptr_t)labels[i].name;
            pairs[i].value = (char *)(uintptr_t)labels[i].value;
        }
    }
    label_set_t set = {.ptr = pairs, .num = labels_num};

    errno = 0;
    mdb_index_metric_t *m = mdb_index_insert_id(&mdb->index, id, name, &set,
                                                (uint32_t)(created / 1000));
    int error = errno;

    int status = 0;
    if (m == NULL) {
        /* another series has its labels: the one of the catalog is kept */
        if (error == EEXIST)
            replay->skipped++;
        else
            status = error != 0 ? error : ENOMEM;
    } else {
        status = mdb_storage_id_init(&mdb->storage, &m->sid, 0);
        if (status == 0)
            status = mdb_reverse_insert(mdb, m) == 0 ? 0 : ENOMEM;
        /* In the catalog, not in the WAL again. If the catalog cannot have
         * it, it is written again before the WAL is deleted. */
        if ((status == 0) &&
            (mdb_series_save(mdb, NULL, mdb_base_catalog(mdb->base), m) != 0))
            __atomic_store_n(&mdb->catalog_stale, true, __ATOMIC_RELAXED);
        if (status == 0)
            replay->series++;
    }

    free(pairs);

    return status;
}

static int mdb_replay_removal(void *ctx, uint64_t id, __attribute__((unused)) uint64_t time)
{
    mdb_replay_t *replay = ctx;
    mdb_t *mdb = replay->mdb;

    mdb_index_metric_t *m = mdb_index_find_id(&mdb->index, id);
    if (m == NULL)
        return 0;

    if (mdb_catalog_add_removal(mdb_base_catalog(mdb->base), id) != 0)
        __atomic_store_n(&mdb->catalog_stale, true, __ATOMIC_RELAXED);
    mdb->catalog_removals++;

    /* the data files can have its strips */
    if (mdb_metric_id_set_insert(&mdb->removed, id) != 0)
        return ENOMEM;

    /* The reverse index has it, of the catalog or of the WAL: the series is
     * still in the index, that says which sets have it */
    mdb_metric_id_t one = m->id;
    mdb_metric_id_set_t ids = {.alloc = 1, .num = 1, .ptr = &one};
    int cleaned = mdb->index_type == MDB_INDEX_GLOBAL
                      ? mdb_rindex_global_remove(&mdb->rindex_global, &mdb->index, &ids)
                      : mdb_rindex_remove(&mdb->rindex, &mdb->index, &ids);
    if (cleaned != 0)
        return cleaned;

    /* nobody else has it yet: it is freed */
    mdb_index_remove(&mdb->index, m);
    if (mdb_index_metric_purge(&mdb->index, &mdb->storage, m))
        mdb_index_metric_free(m);

    return 0;
}

static int mdb_replay_family(void *ctx, const char *name, uint8_t type, const char *unit,
                             const char *help)
{
    mdb_replay_t *replay = ctx;
    mdb_t *mdb = replay->mdb;

    pthread_mutex_lock(&mdb->lock_family);
    bool known = mdb_family_find(&mdb->family, name) != NULL;
    int status = known ? 0 : mdb_family_set(&mdb->family, name, (metric_type_t)type, unit, help);
    pthread_mutex_unlock(&mdb->lock_family);

    if (status != 0)
        return ENOMEM;

    if (!known &&
        (mdb_catalog_add_family(mdb_base_catalog(mdb->base), name, type, unit, help) != 0))
        __atomic_store_n(&mdb->catalog_stale, true, __ATOMIC_RELAXED);

    return 0;
}

/* The points go to the heads of their series as they are: they were
 * accepted when they were written, and the clock is not looked at again. */
static int mdb_replay_points(void *ctx, size_t n, const uint64_t *ids, const uint64_t *times,
                             const uint64_t *types, const uint64_t *intervals,
                             const uint64_t *values)
{
    mdb_replay_t *replay = ctx;
    mdb_t *mdb = replay->mdb;

    for (size_t i = 0; i < n; i++) {
        mdb_index_metric_t *m = mdb_index_find_id(&mdb->index, ids[i]);
        if ((m == NULL) || !mdb_value_type_valid((int)types[i])) {
            replay->ignored++;
            continue;
        }

        /* A point before the last one of its series was accepted because
         * that one was in the future, when the clock went back: the series
         * forgot it then, and it does now. It has no points in memory: the
         * last one is the one of the data files. */
        mdb_memory_entry_t *entry = m->sid.entry;
        if ((entry != NULL) && ((entry->flags & MEMORY_HAS_LAST) != 0) &&
            (times[i] < entry->last_time) && (mdb_memory_entry_points(entry) == 0))
            mdb_memory_entry_reset(&mdb->storage.mem, entry, false);

        mdb_value_t value = mdb_value_from_bits(types[i], values[i]);
        if (mdb_storage_insert(&mdb->storage, &m->sid, times[i], intervals[i], value) == 0)
            replay->points++;
        else
            replay->ignored++;
    }

    return 0;
}

/* The states of a state set that the catalog does not have: the ones that
 * are after the ones of the series. */
static int mdb_replay_states(void *ctx, uint64_t id, uint32_t first, uint64_t time,
                             const mdb_catalog_label_t *states, size_t states_num)
{
    mdb_replay_t *replay = ctx;
    mdb_t *mdb = replay->mdb;

    mdb_index_metric_t *m = mdb_index_find_id(&mdb->index, id);
    if ((m == NULL) || (first != m->states) || (states_num > INDEX_STATES_MAX))
        return 0;

    const char *names[INDEX_STATES_MAX];
    for (size_t i = 0; i < states_num; i++)
        names[i] = states[i].name;

    if (mdb_catalog_add_states(mdb_base_catalog(mdb->base), id, first, time, names,
                               states_num) != 0)
        __atomic_store_n(&mdb->catalog_stale, true, __ATOMIC_RELAXED);

    int status = mdb_index_metric_states_add(&mdb->index, m, names, states_num, time);
    if (status == ENOSPC)
        return 0;
    if (status != 0)
        return status;

    return mdb_reverse_insert_states(mdb, m, first) == 0 ? 0 : ENOMEM;
}

static const mdb_wal_reader_t mdb_wal_reader = {
    .points = mdb_replay_points,
    .series = mdb_replay_series,
    .removal = mdb_replay_removal,
    .family = mdb_replay_family,
    .states = mdb_replay_states,
};

static int mdb_seq_cmp(const void *a, const void *b)
{
    uint64_t sa = *(const uint64_t *)a;
    uint64_t sb = *(const uint64_t *)b;

    return sa < sb ? -1 : sa > sb ? 1 : 0;
}

/* Read the segments of the WAL from the one of the MANIFEST, end the last
 * one that is read and open a new one. */
static int mdb_wal_replay(mdb_t *mdb, mdb_io_t *io, mdb_replay_t *replay, uint64_t *segments)
{
    const char *path = mdb_base_path(mdb->base);
    const uint8_t *uuid = mdb_base_uuid(mdb->base);
    mdb_manifest_t manifest = {0};
    mdb_io_list_t list = {0};

    int status = mdb_base_manifest(mdb->base, &manifest);
    if (status != 0)
        return status;
    uint64_t first = manifest.wal;
    mdb_manifest_reset(&manifest);

    size_t dir_size = strlen(path) + 8;
    char *dir = malloc(dir_size);
    if (dir == NULL)
        return ENOMEM;
    snprintf(dir, dir_size, "%s/wal", path);

    status = mdb_io_list(io, dir, &list);

    uint64_t *seqs = malloc((list.num > 0 ? list.num : 1) * sizeof(*seqs));
    if ((status == 0) && (seqs == NULL))
        status = ENOMEM;

    size_t num = 0;
    for (size_t i = 0; (status == 0) && (i < list.num); i++) {
        uint64_t seq = 0;
        if (mdb_wal_parse_name(list.entries[i].name, &seq) && (seq >= first))
            seqs[num++] = seq;
    }
    mdb_io_list_free(&list);

    if ((status == 0) && (num > 0))
        qsort(seqs, num, sizeof(*seqs), mdb_seq_cmp);

    /* Every segment until its close. One that ends before it is the last
     * one that is read: nothing of the ones after it was durable, or they
     * are after damage, and what is read is the first part of what was
     * written. They are deleted. A segment after the first one that has
     * not its header is one of them: the power was cut when it was created,
     * or it has damage. */
    size_t drop = num; /* the first segment that is not read */
    bool end = false;
    uint64_t end_seq = 0;
    uint64_t end_valid = 0;
    for (size_t i = 0; (status == 0) && (i < num); i++) {
        mdb_wal_read_t info = {0};

        status = mdb_wal_read(io, path, uuid, seqs[i], &mdb_wal_reader, replay, &info);
        if ((status == EBADMSG) && (i > 0)) {
            status = 0;
            drop = i;
            break;
        }
        if (status != 0)
            break;

        (*segments)++;

        if (!info.closed) {
            drop = i + 1;
            end = true;
            end_seq = seqs[i];
            end_valid = info.valid;
            break;
        }
    }

    uint64_t next = first;
    if ((status == 0) && (num > 0))
        next = seqs[num - 1] + 1;

    if ((status == 0) && (drop < num)) {
        WARNING("The WAL of the database in '%s' ends in its segment " MDB_NAME_SEQ ": the %zu "
                "segments after it are deleted.", path, seqs[drop - 1], num - drop);
        for (size_t j = drop; (status == 0) && (j < num); j++) {
            char segment[4096];
            status = mdb_wal_path(path, seqs[j], segment, sizeof(segment));
            if (status == 0)
                status = mdb_io_unlink(io, segment);
        }
        if (status == 0)
            status = mdb_io_sync_dir(io, dir);
    }

    /* after they are deleted: if not, they would be read after its close */
    if ((status == 0) && end)
        status = mdb_wal_segment_end(io, path, end_seq, end_valid);

    free(seqs);
    free(dir);

    /* The new segment, after all the ones that there were */
    if (status == 0)
        status = mdb_wal_segment_create(io, path, uuid, next);
    if (status == 0)
        status = mdb_wal_open(io, path, uuid, next, 0, &mdb->wal);
    mdb->wal_next = next + 1;

    return status;
}

int mdb_replay_journal(mdb_t *mdb)
{
    if ((mdb == NULL) || !mdb->initialized)
        return -1;

    if (mdb->storage_type != MDB_STORAGE_DISK)
        return 0;

    /* the points of the WAL are after the ones of the data files */
    if ((mdb->base == NULL) || !mdb->data_loaded || (mdb->wal != NULL))
        return -1;

    mdb_io_t *io = mdb->io != NULL ? mdb->io : mdb_io_posix();
    mdb_replay_t replay = {.mdb = mdb};
    uint64_t segments = 0;

    pthread_rwlock_wrlock(&mdb->lock_index);
    int status = mdb_wal_replay(mdb, io, &replay, &segments);
    pthread_rwlock_unlock(&mdb->lock_index);

    if (status != 0) {
        ERROR("The WAL of the database in '%s' cannot be read: %s.", mdb->path,
              status == EBADMSG ? "a segment is of another database"
              : status == ENOTSUP ? "it is of a version that is not known" : strerror(status));
        return -1;
    }

    if ((replay.skipped > 0) || (replay.ignored > 0))
        WARNING("The WAL of the database in '%s' has %" PRIu64 " records that are not valid "
                "and %" PRIu64 " points of series that the database does not have.", mdb->path,
                replay.skipped, replay.ignored);

    INFO("The WAL of the database in '%s' is read: %" PRIu64 " segments, %" PRIu64
         " points and %" PRIu64 " series that the catalog did not have.", mdb->path, segments,
         replay.points, replay.series);

    if (mdb->sync_thread) {
        mdb->sync_stop = false;
        if (pthread_create(&mdb->sync_tid, NULL, mdb_sync_main, mdb) != 0) {
            ERROR("The thread that synchronizes the WAL cannot be started.");
            return -1;
        }
        mdb->sync_running = true;
    }

    if (mdb_flush_thread_start(mdb) != 0) {
        ERROR("The thread that flushes the database cannot be started.");
        return -1;
    }

    if (mdb_maintain_thread_start(mdb) != 0) {
        ERROR("The thread that merges the data files of the database cannot be started.");
        return -1;
    }

    return 0;
}

int mdb_shutdown(mdb_t *mdb)
{
    if (mdb == NULL)
        return -1;

    if (mdb->base == NULL)
        return 0;

    mdb_maintain_thread_stop(mdb);
    mdb_sync_stop(mdb);
    mdb_flush_thread_stop(mdb);

    /* All that was inserted is written in the data files: the next start
     * has no WAL to read. If it cannot be, it is made durable in the WAL. */
    int status = mdb_flush_run(mdb);
    if (status != 0) {
        mdb_sync(mdb);
        mdb_base_sync(mdb->base);
        return -1;
    }
    mdb_durable_tell(mdb);

    status = mdb_base_sync(mdb->base);
    if (status != 0) {
        ERROR("The series of the database in '%s' cannot be written: %s.", mdb->path,
              strerror(status));
        return -1;
    }

    return 0;
}

void mdb_free(mdb_t *mdb)
{
    if (mdb == NULL)
        return;

    mdb_maintain_thread_stop(mdb);
    mdb_sync_stop(mdb);
    mdb_flush_thread_stop(mdb);

    pthread_mutex_lock(&mdb->lock_family);
    mdb_family_destroy(&mdb->family);
    pthread_mutex_unlock(&mdb->lock_family);
    pthread_mutex_destroy(&mdb->lock_family);

    pthread_rwlock_wrlock(&mdb->lock_index);
    if (mdb->index_type == MDB_INDEX_GLOBAL)
        mdb_rindex_global_destroy(&mdb->rindex_global);
    else
        mdb_rindex_destroy(&mdb->rindex);
    mdb_index_destroy(&mdb->index, &mdb->storage);
    pthread_rwlock_unlock(&mdb->lock_index);
    pthread_rwlock_destroy(&mdb->lock_index);

    mdb_storage_destroy(&mdb->storage);

    mdb_wal_close(mdb->wal);
    mdb_fileset_unref(mdb->files);
    mdb_base_close(mdb->base);
    pthread_cond_destroy(&mdb->sync_cond);
    pthread_mutex_destroy(&mdb->sync_lock);
    pthread_mutex_destroy(&mdb->durable_lock);
    pthread_mutex_destroy(&mdb->segment_gate);
    pthread_rwlock_destroy(&mdb->segment_lock);
    pthread_mutex_destroy(&mdb->wal_lock);
    pthread_mutex_destroy(&mdb->files_lock);
    pthread_mutex_destroy(&mdb->flush_lock);
    pthread_mutex_destroy(&mdb->flush_wait);
    pthread_cond_destroy(&mdb->flush_cond);
    pthread_mutex_destroy(&mdb->maintain_lock);
    pthread_mutex_destroy(&mdb->maintain_wait);
    pthread_cond_destroy(&mdb->maintain_cond);
    mdb_metric_id_set_destroy(&mdb->removed);

    mdb_strpool_free(mdb->strpool);
    free(mdb->path);

    free(mdb);
}

#if 0
#define CHAR_GS 0x1D
#define CHAR_RS 0x1E

static int mdb_metric_serialize(strbuf_t *buf, const char *metric, const char *metric_suffix,
                                const label_set_t *labels1, const label_set_t *labels2)
{
    int status = strbuf_putstr(buf, metric);
    if (metric_suffix != NULL)
        status |= strbuf_putstr(buf, metric_suffix);

    if (labels1 != NULL) {
        for (size_t n = 0 ; n  < labels1->num; n++) {
            label_pair_t *pair = &labels1->ptr[n];
            status |= strbuf_putchar(buf, CHAR_GS);
            status |= strbuf_putstr(buf, pair->name);
            status |= strbuf_putchar(buf, CHAR_RS);
            status |= strbuf_putstr(buf, pair->value);
        }
    }

    if (labels2 != NULL) {
        for (size_t n = 0 ; n  < labels2->num; n++) {
            label_pair_t *pair = &labels2->ptr[n];
            status |= strbuf_putchar(buf, CHAR_GS);
            status |= strbuf_putstr(buf, pair->name);
            status |= strbuf_putchar(buf, CHAR_RS);
            status |= strbuf_putstr(buf, pair->value);
        }
    }

    return status;
}
#endif

/* The error of the functions that insert only one point. */
static int mdb_insert_error(mdb_insert_result_t result)
{
    switch (result) {
    case MDB_INSERT_OK:
        return 0;
    case MDB_INSERT_FUTURE:
    case MDB_INSERT_EXPIRED:
    case MDB_INSERT_LATE:
        return ERANGE;
    case MDB_INSERT_UNKNOWN_ID:
        return ENOENT;
    case MDB_INSERT_RETRY:
        return EAGAIN;
    default:
        break;
    }

    return ENOMEM;
}

/* Count the points of a call by their result: the ones that are stored and
 * the ones that are not. */
static void mdb_insert_count(mdb_t *mdb, const size_t *points)
{
    for (size_t i = 0; i < MDB_INSERT_RESULTS; i++)
        mdb_counter_add(&mdb->counters.points[i], points[i]);
}

/* Count a point, and return the error of the functions that insert only
 * one point. */
static int mdb_insert_status(mdb_t *mdb, mdb_insert_result_t result)
{
    mdb_counter_add(&mdb->counters.points[result], 1);

    return mdb_insert_error(result);
}

uint64_t mdb_rejected(mdb_t *mdb, mdb_insert_result_t result)
{
    if ((mdb == NULL) || ((int)result <= MDB_INSERT_OK) || ((int)result >= MDB_INSERT_RESULTS))
        return 0;

    return mdb_counter_get(&mdb->counters.points[result]);
}

/* A record could not be added to the WAL: if it is because the WAL cannot
 * be written, nothing more is accepted until a flush ends. */
static inline void mdb_wal_check(mdb_t *mdb)
{
    if (mdb_wal_failed(mdb->wal))
        mdb_wal_write_failed(mdb);
}

/* What the rules of the points look at, for all the points of a call: the
 * clock is read once. */
typedef struct {
    uint64_t limit; /* a point after this time is of the future */
    uint64_t floor; /* one before this one is of a partition that is not kept */
} mdb_rules_t;

static inline mdb_rules_t mdb_rules(mdb_t *mdb)
{
    /* Without disk there are no partitions: only the last point of the
     * series is looked at */
    if (!mdb_is_disk(mdb))
        return (mdb_rules_t){.limit = UINT64_MAX};

    uint64_t now = mdb_now(mdb);
    uint64_t limit = now + mdb->future_tolerance;

    return (mdb_rules_t){.limit = limit < now ? UINT64_MAX : limit,
                         .floor = __atomic_load_n(&mdb->retention_floor, __ATOMIC_RELAXED)};
}

/* What happens with a point of a series, with the lock of the series: the
 * rules of the points. */
/* The value of a state set is a mask of the states that the series has,
 * and only a state set has one. */
static inline bool mdb_series_value_valid(const mdb_index_metric_t *m, mdb_value_t value)
{
    if (value.type != MDB_VALUE_TYPE_STATE_SET)
        return m->states == 0;

    return (m->states > 0) &&
           ((m->states >= MDB_STATE_SET_MAX) || ((value.uint64 >> m->states) == 0));
}

static inline mdb_insert_result_t mdb_series_accepts(mdb_t *mdb, mdb_index_metric_t *m,
                                                     uint64_t time, mdb_value_t value,
                                                     const mdb_rules_t *rules)
{
    if (m->purged)
        return MDB_INSERT_UNKNOWN_ID;

    if (!mdb_series_value_valid(m, value))
        return MDB_INSERT_ERROR;

    if (time > rules->limit)
        return MDB_INSERT_FUTURE;

    if (time < rules->floor)
        return MDB_INSERT_EXPIRED;

    mdb_insert_result_t result = mdb_storage_accepts(&mdb->storage, &m->sid, time);
    if ((result != MDB_INSERT_LATE) || (m->sid.entry->last_time <= rules->limit))
        return result;

    /* The last point of the series is in the future: the clock went back,
     * and the point is not late. The series forgets what it had, when all
     * of it is in a data file: until a flush writes it the point is sent
     * again. */
    if (mdb_memory_entry_reset(&mdb->storage.mem, m->sid.entry, false)) {
        mdb_counter_add(&mdb->counters.clock_resets, 1);
        return MDB_INSERT_OK;
    }

    mdb_flush_request(mdb);

    return MDB_INSERT_RETRY;
}

/* Insert a point in a series, with the lock of the series: the rules of the
 * points are checked, the point is written in the WAL, if there is one, and
 * after it it is stored in the head. */
static inline mdb_insert_result_t mdb_series_insert(mdb_t *mdb, const mdb_rules_t *rules,
                                                    mdb_index_metric_t *m, uint64_t time,
                                                    uint64_t interval, mdb_value_t value)
{
    mdb_insert_result_t result = mdb_series_accepts(mdb, m, time, value, rules);
    if (result != MDB_INSERT_OK)
        return result;

    /* with the storage in disk the caller has the lock of the segment */
    if (mdb_is_disk(mdb)) {
        result = mdb_wal_state(mdb);
        if (result != MDB_INSERT_OK)
            return result;

        uint64_t id = m->id;
        uint64_t bits = mdb_value_bits(value);
        uint8_t type = (uint8_t)value.type;
        if (mdb_wal_append_points(mdb->wal, 1, &id, &time, &type, &interval, &bits, NULL) != 0) {
            mdb_wal_check(mdb);
            return MDB_INSERT_ERROR;
        }
    }

    if (mdb_storage_insert(&mdb->storage, &m->sid, time, interval, value) != 0)
        return MDB_INSERT_ERROR;

    return MDB_INSERT_OK;
}

/* The points of a batch, with the WAL: series has the one of every point,
 * NULL if there is none, and sorted all of them by ID, every one once, with
 * their locks taken. If unique is not set a series can have several points
 * in the batch. The rules of all the points are checked; the ones that are
 * accepted are written in one record, and then stored in their heads. */
static void mdb_batch_wal(mdb_t *mdb, size_t n, mdb_index_metric_t *const *series,
                          mdb_index_metric_t *const *sorted, size_t sorted_num, bool unique,
                          const uint64_t *times, uint64_t interval, const uint64_t *intervals,
                          const mdb_value_t *values, uint8_t *results, uint64_t *ticket)
{
    /* nothing is written now: the points are not looked at */
    mdb_insert_result_t state = mdb_wal_state(mdb);
    if (state != MDB_INSERT_OK) {
        for (size_t i = 0; i < n; i++)
            results[i] = (uint8_t)(series[i] == NULL ? MDB_INSERT_UNKNOWN_ID : state);
        return;
    }

    mdb_rules_t rules = mdb_rules(mdb);

    /* The time of the last point of the batch that was accepted of every
     * series, more one: 0 if none. The head does not have it yet. */
    uint64_t *last = NULL;
    if (!unique && (sorted_num > 0)) {
        last = calloc(sorted_num, sizeof(*last));
        if (last == NULL) {
            for (size_t i = 0; i < n; i++)
                results[i] = (uint8_t)MDB_INSERT_ERROR;
            return;
        }
    }

    size_t accepted = 0;
    for (size_t i = 0; i < n; i++) {
        mdb_index_metric_t *m = series[i];
        mdb_insert_result_t result = MDB_INSERT_UNKNOWN_ID;

        if (m != NULL) {
            result = mdb_series_accepts(mdb, m, times[i], values[i], &rules);

            if (last != NULL) {
                size_t low = 0;
                size_t high = sorted_num;
                while ((high - low) > 1) {
                    size_t mid = low + (high - low) / 2;
                    if (sorted[mid]->id <= m->id)
                        low = mid;
                    else
                        high = mid;
                }

                /* one that is equal replaces it, as in the head */
                if ((result == MDB_INSERT_OK) && (last[low] != 0) && ((times[i] + 1) < last[low]))
                    result = MDB_INSERT_LATE;
                if (result == MDB_INSERT_OK)
                    last[low] = times[i] + 1;
            }
        }

        results[i] = (uint8_t)result;
        if (result == MDB_INSERT_OK)
            accepted++;
    }

    free(last);

    if (accepted > 0) {
        /* the columns of the record: four of integers, and the types */
        uint64_t stack[4 * 64];
        uint8_t stack_types[64];
        uint64_t *ints = stack;
        uint8_t *types = stack_types;
        if (accepted > 64) {
            ints = malloc(accepted * (4 * sizeof(*ints) + 1));
            types = ints != NULL ? (uint8_t *)(ints + 4 * accepted) : NULL;
        }

        int status = ints == NULL ? ENOMEM : 0;
        if (status == 0) {
            uint64_t *ids = ints;
            uint64_t *wtimes = ints + accepted;
            uint64_t *wintervals = ints + 2 * accepted;
            uint64_t *bits = ints + 3 * accepted;

            size_t num = 0;
            for (size_t i = 0; i < n; i++) {
                if (results[i] != MDB_INSERT_OK)
                    continue;
                ids[num] = series[i]->id;
                wtimes[num] = times[i];
                wintervals[num] = intervals != NULL ? intervals[i] : interval;
                bits[num] = mdb_value_bits(values[i]);
                types[num] = (uint8_t)values[i].type;
                num++;
            }

            status = mdb_wal_append_points(mdb->wal, accepted, ids, wtimes, types, wintervals, bits,
                                           ticket);
        }

        if (ints != stack)
            free(ints);

        /* what is not in the WAL is not in memory */
        if (status != 0) {
            mdb_wal_check(mdb);
            for (size_t i = 0; i < n; i++) {
                if (results[i] == MDB_INSERT_OK)
                    results[i] = (uint8_t)MDB_INSERT_ERROR;
            }
            return;
        }
    }

    for (size_t i = 0; i < n; i++) {
        if ((results[i] == MDB_INSERT_OK) &&
            (mdb_storage_insert(&mdb->storage, &series[i]->sid, times[i],
                                intervals != NULL ? intervals[i] : interval, values[i]) != 0))
            results[i] = (uint8_t)MDB_INSERT_ERROR;
    }
}

/* The labels of a series that are in the stack to add it to the reverse
 * index of all the metrics: with more of them the array is allocated. */
#define MDB_RINDEX_INSERT_LABELS 16

/* The reverse index that the database uses: with the lock of the indexes.
 * The series is in the index of the series, that has its strings: the
 * reverse index by metric takes them, they are of the same pool. */
static int mdb_reverse_insert_labels(mdb_t *mdb, const mdb_index_metric_t *m)
{
    if (mdb->index_type != MDB_INDEX_GLOBAL)
        return mdb_rindex_insert_refs(&mdb->rindex, m->id, m->name, m->labels.ptr, m->labels.num);

    label_pair_t stack[MDB_RINDEX_INSERT_LABELS];
    label_pair_t *pairs = stack;
    if (m->labels.num > MDB_RINDEX_INSERT_LABELS) {
        pairs = malloc(m->labels.num * sizeof(*pairs));
        if (pairs == NULL)
            return -1;
    }

    for (size_t i = 0; i < m->labels.num; i++) {
        pairs[i].name = m->labels.ptr[i].name->str;
        pairs[i].value = m->labels.ptr[i].value->str;
    }
    label_set_t set = {.ptr = pairs, .num = m->labels.num};

    int status = mdb_rindex_global_insert(&mdb->rindex_global, m->id, m->name->str, &set);

    if (pairs != stack)
        free(pairs);

    return status;
}

/* The states of a state set from one of them, in the reverse index: the
 * series is in it. */
static int mdb_reverse_insert_states(mdb_t *mdb, const mdb_index_metric_t *m, size_t first)
{
    const mdb_index_state_t *states = mdb_index_metric_states(m);
    int status = 0;

    for (size_t i = first; (status == 0) && (i < m->states); i++) {
        if (mdb->index_type == MDB_INDEX_GLOBAL)
            status = mdb_rindex_global_insert_state(&mdb->rindex_global, m->id, m->name->str,
                                                    states[i].name->str);
        else
            status = mdb_rindex_insert_state(&mdb->rindex, m->id, m->name, states[i].name);
    }

    return status;
}

static int mdb_reverse_insert(mdb_t *mdb, const mdb_index_metric_t *m)
{
    int status = mdb_reverse_insert_labels(mdb, m);
    if (status == 0)
        status = mdb_reverse_insert_states(mdb, m, 0);

    return status;
}

/* exact says if the result has only the series that match, or candidates
 * that have to be checked: the index by metric does not resolve all the
 * matchers. */
static int mdb_reverse_search(mdb_t *mdb, mdb_metric_id_set_t *result, const metric_match_t *match,
                              bool *exact)
{
    if (mdb->index_type == MDB_INDEX_GLOBAL) {
        *exact = true;
        return mdb_rindex_global_search(&mdb->rindex_global, &mdb->index, result, match);
    }

    return mdb_rindex_search(&mdb->rindex, result, match, exact);
}

int mdb_reverse_metric_ids(mdb_t *mdb, const char *metric, mdb_metric_id_set_t *ids)
{
    if (mdb->index_type == MDB_INDEX_GLOBAL)
        return mdb_rindex_global_metric_ids(&mdb->rindex_global, metric, ids);

    return mdb_rindex_metric_ids(&mdb->rindex, metric, ids);
}

/* Find the series, or add it if it is new, with the lock of the indexes
 * taken for writing. Returns NULL, with errno set: ENOSPC if the series is
 * over the limits of the database, and if not it is not ENOSPC: there is no
 * memory, or the storage in disk cannot be written. */
static mdb_index_metric_t *mdb_series_register(mdb_t *mdb, const char *metric,
                                               const label_set_t *labels, uint64_t interval)
{
    mdb_index_metric_t *m = mdb_index_find(&mdb->index, metric, labels);
    if (m != NULL)
        return m;

    /* The limits of the series: one that is over them is not added, and
     * it is counted */
    bool over = (mdb->max_series > 0) && (mdb_index_size(&mdb->index) >= mdb->max_series);
    if (!over && (mdb->max_label_length > 0)) {
        over = strlen(metric) > mdb->max_label_length;
        for (size_t i = 0; !over && (labels != NULL) && (i < labels->num); i++)
            over = (strlen(labels->ptr[i].name) > mdb->max_label_length) ||
                   (strlen(labels->ptr[i].value) > mdb->max_label_length);
    }
    if (over) {
        mdb_counter_add(&mdb->counters.series_rejected, 1);
        errno = ENOSPC;
        return NULL;
    }

    errno = ENOMEM;

    if (mdb->storage_type == MDB_STORAGE_DISK) {
        /* the database of the directory is the one that has the series,
         * and its WAL has to be read before, and be written */
        if ((mdb->base == NULL) || (mdb_wal_state(mdb) == MDB_INSERT_ERROR))
            return NULL;

        /* a record of the catalog has a limit, and the series has to fit */
        size_t size = strlen(metric);
        for (size_t i = 0; (labels != NULL) && (i < labels->num); i++)
            size += strlen(labels->ptr[i].name) + strlen(labels->ptr[i].value);
        if (size > (CATALOG_RECORD_MAX / 2))
            return NULL;

        /* Its ID is one that a MANIFEST that is durable has reserved: no
         * series has it after a start */
        if ((mdb->index.next_id >= mdb->id_limit) &&
            (mdb_base_reserve(mdb->base, mdb->index.next_id, &mdb->id_limit) != 0))
            return NULL;
    }

    /* when it was added, with the clock of the database: a series that
     * never has a point is removed when the retention passes that time */
    m = mdb_index_insert_id(&mdb->index, 0, metric, labels, (uint32_t)(mdb_now(mdb) / 1000));
    if (m == NULL)
        return NULL;

    int status = mdb_storage_id_init(&mdb->storage, &m->sid, interval);
    if (status == 0)
        status = mdb_reverse_insert(mdb, m);
    if ((status == 0) && (mdb->base != NULL)) {
        status = mdb_series_save(mdb, mdb->wal, mdb_base_catalog(mdb->base), m);
        if (status != 0)
            mdb_wal_check(mdb);
    }
    if (status != 0) {
        /* The reverse index can have its ID in some set: there is no series
         * with it, and the queries do not find it. */
        mdb_index_remove(&mdb->index, m);
        mdb_index_metric_purge(&mdb->index, &mdb->storage, m);
        mdb_index_metric_free(m);
        return NULL;
    }

    mdb_counter_add(&mdb->counters.series_created, 1);

    return m;
}

int mdb_register_metric(mdb_t *mdb, const char *metric, const label_set_t *labels,
                                    uint64_t interval, mdb_metric_id_t *id)
{
    if ((mdb == NULL) || (metric == NULL) || (id == NULL))
        return EINVAL;

    *id = 0;

    /* most of the times the series is not new */
    pthread_rwlock_rdlock(&mdb->lock_index);
    mdb_index_metric_t *m = mdb_index_find(&mdb->index, metric, labels);
    if (m != NULL)
        *id = m->id;
    pthread_rwlock_unlock(&mdb->lock_index);
    if (m != NULL)
        return 0;

    mdb_segment_rdlock(mdb);
    pthread_rwlock_wrlock(&mdb->lock_index);
    errno = 0;
    m = mdb_series_register(mdb, metric, labels, interval);
    bool over = (m == NULL) && (errno == ENOSPC);
    if (m != NULL)
        *id = m->id;
    pthread_rwlock_unlock(&mdb->lock_index);
    mdb_segment_unlock(mdb);

    if (m != NULL)
        return 0;

    return over ? ENOSPC : ENOMEM;
}

/* The states of a state set that the series does not have, with the lock
 * of the indexes for writing and, with the storage in disk, the one of the
 * segment: they are written in the WAL and in the catalog, and then the
 * series and the reverse index have them. */
static int mdb_series_states_add(mdb_t *mdb, mdb_index_metric_t *m, const char *const *names,
                                 size_t num, uint64_t time)
{
    size_t first = m->states;

    if ((first + num) > INDEX_STATES_MAX)
        return ENOSPC;

    if (mdb_is_disk(mdb)) {
        if ((mdb->base == NULL) || (mdb_wal_state(mdb) == MDB_INSERT_ERROR))
            return EIO;

        if (mdb_wal_append_states(mdb->wal, m->id, (uint32_t)first, time, names, num, NULL) != 0) {
            mdb_wal_check(mdb);
            return EIO;
        }

        /* as a series: if the catalog cannot have them it is written again
         * before the WAL is deleted */
        if (mdb_catalog_add_states(mdb_base_catalog(mdb->base), m->id, (uint32_t)first, time, names,
                                   num) != 0)
            __atomic_store_n(&mdb->catalog_stale, true, __ATOMIC_RELAXED);
    }

    int status = mdb_index_metric_states_add(&mdb->index, m, names, num, time);
    if (status != 0)
        return status;

    return mdb_reverse_insert_states(mdb, m, first) == 0 ? 0 : ENOMEM;
}

/* Find the series of a state set, or add it, with the states that it does
 * not have: time is when they are added. bits has the bit of every state. */
static int mdb_state_set_register(mdb_t *mdb, const char *metric, const label_set_t *labels,
                                  const char *const *states, size_t num, uint64_t interval,
                                  uint64_t time, uint8_t *bits, mdb_metric_id_t *id)
{
    *id = 0;

    if (num == 0)
        return EINVAL;

    /* a state set with more states than the bits of its mask is not stored */
    if (num > MDB_STATE_SET_MAX) {
        mdb_counter_add(&mdb->counters.series_rejected, 1);
        return ENOSPC;
    }

    for (size_t i = 0; i < num; i++) {
        if ((states[i] == NULL) || (states[i][0] == '\0'))
            return EINVAL;
    }

    /* most of the times the series has all of them */
    pthread_rwlock_rdlock(&mdb->lock_index);
    mdb_index_metric_t *m = mdb_index_find(&mdb->index, metric, labels);
    bool all = m != NULL;
    for (size_t i = 0; all && (i < num); i++) {
        int bit = mdb_index_metric_state_find(m, states[i], i);
        if (bit < 0)
            all = false;
        else
            bits[i] = (uint8_t)bit;
    }
    if (all)
        *id = m->id;
    pthread_rwlock_unlock(&mdb->lock_index);

    if (all)
        return 0;

    mdb_segment_rdlock(mdb);
    pthread_rwlock_wrlock(&mdb->lock_index);

    /* A series that is not a state set does not become one: its points
     * are not masks */
    m = mdb_index_find(&mdb->index, metric, labels);
    if ((m != NULL) && (m->states == 0)) {
        pthread_rwlock_unlock(&mdb->lock_index);
        mdb_segment_unlock(mdb);
        return EEXIST;
    }

    errno = 0;
    m = mdb_series_register(mdb, metric, labels, interval);
    int status = m != NULL ? 0 : (errno == ENOSPC ? ENOSPC : ENOMEM);

    if (status == 0) {
        /* the ones that it does not have, once every one */
        const char *missing[MDB_STATE_SET_MAX];
        size_t missing_num = 0;

        for (size_t i = 0; i < num; i++) {
            if (mdb_index_metric_state_find(m, states[i], i) >= 0)
                continue;

            bool twice = false;
            for (size_t j = 0; !twice && (j < missing_num); j++)
                twice = strcmp(missing[j], states[i]) == 0;
            if (!twice)
                missing[missing_num++] = states[i];
        }

        if (((size_t)m->states + missing_num) > MDB_STATE_SET_MAX) {
            mdb_counter_add(&mdb->counters.series_rejected, 1);
            status = ENOSPC;
        } else if (missing_num > 0) {
            /* the first states of a series are its states since always:
             * only the ones that are added later have a time */
            status = mdb_series_states_add(mdb, m, missing, missing_num,
                                           m->states == 0 ? 0 : time);
        }
    }

    if (status == 0) {
        for (size_t i = 0; i < num; i++)
            bits[i] = (uint8_t)mdb_index_metric_state_find(m, states[i], i);
        *id = m->id;
    }

    pthread_rwlock_unlock(&mdb->lock_index);
    mdb_segment_unlock(mdb);

    return status;
}

int mdb_register_state_set(mdb_t *mdb, const char *metric, const label_set_t *labels,
                           const char *const *states, size_t num, uint64_t interval,
                           uint64_t time, uint8_t *bits, mdb_metric_id_t *id)
{
    if ((mdb == NULL) || (metric == NULL) || (states == NULL) || (bits == NULL) || (id == NULL))
        return EINVAL;

    return mdb_state_set_register(mdb, metric, labels, states, num, interval, time, bits, id);
}

/* Insert a point in the series of an ID: what happens with it. */
static mdb_insert_result_t mdb_insert_id(mdb_t *mdb, mdb_metric_id_t id, uint64_t time,
                                         uint64_t interval, mdb_value_t value, bool *invalid)
{
    if (invalid != NULL)
        *invalid = false;

    mdb_insert_result_t result = MDB_INSERT_UNKNOWN_ID;
    mdb_rules_t rules = mdb_rules(mdb);

    mdb_segment_rdlock(mdb);
    pthread_rwlock_rdlock(&mdb->lock_index);
    mdb_index_metric_t *m = mdb_index_find_id(&mdb->index, id);
    if (m != NULL) {
        if ((invalid != NULL) && !m->purged)
            *invalid = !mdb_series_value_valid(m, value);
        mdb_series_lock(mdb, m);
        result = mdb_series_insert(mdb, &rules, m, time, interval, value);
        mdb_series_unlock(mdb, m);
    }
    pthread_rwlock_unlock(&mdb->lock_index);
    mdb_segment_unlock(mdb);

    return result;
}

int mdb_insert_metric_id(mdb_t *mdb, mdb_metric_id_t id, uint64_t time, uint64_t interval,
                                     mdb_value_t value)
{
    if ((mdb == NULL) || !mdb_value_type_valid((int)value.type))
        return EINVAL;

    /* a value that is not one of the series is counted as an error */
    bool invalid = false;
    int status = mdb_insert_status(mdb, mdb_insert_id(mdb, id, time, interval, value, &invalid));

    return invalid ? EINVAL : status;
}

/* Insert the points of a batch: the interval of every one is in intervals,
 * and if it is NULL all have the same one. Their results are counted in
 * points. */
static int mdb_batch_insert(mdb_t *mdb, size_t n, const mdb_metric_id_t *ids, const uint64_t *times,
                            const mdb_value_t *values, uint64_t interval,
                            const uint64_t *intervals, uint8_t *results, uint64_t *ticket,
                            size_t *points)
{
    /* the series of every point, and the series of the batch sorted by ID */
    mdb_index_metric_t *stack[2 * 128];
    mdb_index_metric_t **series = stack;
    if (n > (STATIC_ARRAY_SIZE(stack) / 2)) {
        if (n > (SIZE_MAX / (2 * sizeof(*series))))
            return ENOMEM;
        series = malloc(2 * n * sizeof(*series));
        if (series == NULL)
            return ENOMEM;
    }
    mdb_index_metric_t **sorted = series + n;
    size_t num = 0;
    bool ascending = true;

    /* The series are not removed while the lock of the indexes is held: the
     * batch does not need references to them. With the storage in disk the
     * segment of the WAL does not change until the points are in memory. */
    mdb_segment_rdlock(mdb);
    pthread_rwlock_rdlock(&mdb->lock_index);

    for (size_t i = 0; i < n; i++) {
        series[i] = mdb_index_find_id(&mdb->index, ids[i]);
        if (series[i] == NULL)
            continue;
        if ((num > 0) && (sorted[num - 1]->id >= series[i]->id))
            ascending = false;
        sorted[num++] = series[i];
    }

    /* most of the times the IDs of a batch grow */
    if (!ascending)
        num = mdb_series_sort(sorted, num);

    /* The batch has the locks of all its series from before the rules of
     * its points are checked until all of them are in their heads. */
    mdb_series_lock_all(mdb, sorted, num);

    if (!mdb_is_disk(mdb)) {
        mdb_rules_t rules = mdb_rules(mdb);

        for (size_t i = 0; i < n; i++) {
            mdb_insert_result_t result = MDB_INSERT_UNKNOWN_ID;
            if (series[i] != NULL)
                result = mdb_series_insert(mdb, &rules, series[i], times[i],
                                           intervals != NULL ? intervals[i] : interval,
                                           values[i]);
            if (results != NULL)
                results[i] = (uint8_t)result;
            points[result]++;
        }
    } else {
        /* With the WAL the result of every point is known before any of
         * them is stored: all of them are in one record */
        uint8_t stack_results[128];
        uint8_t *batch_results = results;
        if (batch_results == NULL)
            batch_results = n <= sizeof(stack_results) ? stack_results : malloc(n);

        if (batch_results == NULL) {
            points[MDB_INSERT_ERROR] += n;
        } else {
            mdb_batch_wal(mdb, n, series, sorted, num, ascending, times, interval, intervals,
                          values, batch_results, ticket);
            for (size_t i = 0; i < n; i++)
                points[batch_results[i]]++;
        }

        if ((batch_results != results) && (batch_results != stack_results))
            free(batch_results);
    }

    mdb_series_unlock_all(mdb, sorted, num);

    pthread_rwlock_unlock(&mdb->lock_index);
    mdb_segment_unlock(mdb);

    if (series != stack)
        free(series);

    return 0;
}

int mdb_insert_batch(mdb_t *mdb, size_t n, const mdb_metric_id_t *ids, const uint64_t *times,
                                 const mdb_value_t *values, uint64_t interval,
                                 uint8_t *results, uint64_t *ticket)
{
    if (ticket != NULL)
        *ticket = 0;

    if (mdb == NULL)
        return EINVAL;

    if (n == 0)
        return 0;

    if ((ids == NULL) || (times == NULL) || (values == NULL))
        return EINVAL;

    size_t points[MDB_INSERT_RESULTS] = {0};

    int status = mdb_batch_insert(mdb, n, ids, times, values, interval, NULL, results, ticket,
                                  points);

    mdb_insert_count(mdb, points);

    return status;
}

/* The series of a list are kept between the insertions, without the lock of
 * the indexes: the list has a reference to every one of them.
 * After the series, in the order of the values, the memory of the list has
 * them sorted by ID, every one once, to take their locks (locks), and the
 * types of their values (types).
 * With the storage in disk the list has where it is defined in the WAL, and
 * the values of its last sample there (wal): they are read and written with
 * the locks of its series. */
struct mdb_list_s {
    size_t num;
    uint64_t interval;
    size_t locks_num;
    mdb_index_metric_t **locks;
    uint8_t *types; /* mdb_value_type_t of every series */
    mdb_wal_list_t wal;
    mdb_index_metric_t *series[];
};

int mdb_list_create(mdb_t *mdb, size_t n, const mdb_metric_id_t *ids,
                                const mdb_value_type_t *types, uint64_t interval,
                                mdb_list_t **list)
{
    if (list == NULL)
        return EINVAL;

    *list = NULL;

    if ((mdb == NULL) || ((n > 0) && ((ids == NULL) || (types == NULL))))
        return EINVAL;

    for (size_t i = 0; i < n; i++) {
        if (!mdb_value_type_valid((int)types[i]))
            return EINVAL;
    }

    if (n > ((SIZE_MAX - sizeof(mdb_list_t)) / (2 * sizeof(mdb_index_metric_t *) + 1)))
        return ENOMEM;

    mdb_list_t *l = calloc(1, sizeof(*l) + n * (2 * sizeof(l->series[0]) + 1));
    if (l == NULL)
        return ENOMEM;

    l->num = n;
    l->interval = interval;
    l->locks = &l->series[n];
    l->types = (uint8_t *)&l->locks[n];

    if ((mdb->storage_type == MDB_STORAGE_DISK) && (n > 0)) {
        l->wal.prev = calloc(n, sizeof(*l->wal.prev));
        if (l->wal.prev == NULL) {
            free(l);
            return ENOMEM;
        }
    }

    pthread_rwlock_rdlock(&mdb->lock_index);

    for (size_t i = 0; i < n; i++) {
        l->types[i] = (uint8_t)types[i];

        mdb_index_metric_t *m = mdb_index_find_id(&mdb->index, ids[i]);
        if (m == NULL)
            continue;

        mdb_series_lock(mdb, m);
        mdb_index_metric_ref(m);
        mdb_series_unlock(mdb, m);

        l->series[i] = m;
        l->locks[l->locks_num++] = m;
    }

    pthread_rwlock_unlock(&mdb->lock_index);

    l->locks_num = mdb_series_sort(l->locks, l->locks_num);

    *list = l;

    return 0;
}

size_t mdb_list_size(const mdb_list_t *list)
{
    return list != NULL ? list->num : 0;
}

/* The value number i of a sample of a list, with its type. */
static inline mdb_value_t mdb_list_value(const mdb_list_t *list, size_t i,
                                         const mdb_point_value_t *values)
{
    mdb_value_t value = {.type = (mdb_value_type_t)list->types[i], .uint64 = values[i].uint64};

    return value;
}

/* A sample of a list, with the WAL and the locks of its series. If all its
 * points are accepted it is written as a sample of the list, that is what
 * needs less bytes; if not, the ones that are accepted are written as
 * points. After it they are stored in their heads. */
static void mdb_list_wal(mdb_t *mdb, mdb_list_t *list, uint64_t time,
                         const mdb_point_value_t *values, uint8_t *results, uint64_t *ticket)
{
    size_t n = list->num;
    size_t accepted = 0;

    /* nothing is written now: the points are not looked at */
    mdb_insert_result_t state = mdb_wal_state(mdb);
    if (state != MDB_INSERT_OK) {
        for (size_t i = 0; i < n; i++)
            results[i] = (uint8_t)(list->series[i] == NULL ? MDB_INSERT_UNKNOWN_ID : state);
        return;
    }

    mdb_rules_t rules = mdb_rules(mdb);

    for (size_t i = 0; i < n; i++) {
        mdb_index_metric_t *m = list->series[i];
        mdb_insert_result_t result = m == NULL ? MDB_INSERT_UNKNOWN_ID
                                               : mdb_series_accepts(mdb, m, time,
                                                                    mdb_list_value(list, i,
                                                                                   values),
                                                                    &rules);
        results[i] = (uint8_t)result;
        if (result == MDB_INSERT_OK)
            accepted++;
    }

    if (accepted == 0)
        return;

    bool sample = (accepted == n) && (n <= WAL_POINTS_MAX);
    bool defined = list->wal.seq == mdb_wal_seq(mdb->wal);

    /* The columns: the values and, if they are needed, the IDs, the times
     * and the intervals */
    size_t columns = sample ? (defined ? 1 : 3) : 4;
    uint64_t stack[3 * 256];
    uint8_t stack_types[256];
    uint64_t *ints = stack;
    uint8_t *types = stack_types;
    if (n > 256) {
        ints = malloc(n * (columns * sizeof(*ints) + 1));
        types = ints != NULL ? (uint8_t *)(ints + columns * n) : NULL;
    } else if (columns > 3) {
        ints = malloc(n * columns * sizeof(*ints));
    }

    int status = ints == NULL ? ENOMEM : 0;
    if ((status == 0) && sample) {
        uint64_t *bits = ints;
        uint64_t *ids = defined ? NULL : ints + n;
        uint64_t *intervals = defined ? NULL : ints + 2 * n;

        for (size_t i = 0; i < n; i++) {
            bits[i] = mdb_value_bits(mdb_list_value(list, i, values));
            if (!defined) {
                ids[i] = list->series[i]->id;
                intervals[i] = list->interval;
            }
        }

        status = mdb_wal_append_sample(mdb->wal, &list->wal, n, ids, list->types, intervals, time,
                                       bits, ticket);
    } else if (status == 0) {
        uint64_t *ids = ints;
        uint64_t *times = ints + n;
        uint64_t *intervals = ints + 2 * n;
        uint64_t *bits = ints + 3 * n;

        size_t num = 0;
        for (size_t i = 0; i < n; i++) {
            if (results[i] != MDB_INSERT_OK)
                continue;
            ids[num] = list->series[i]->id;
            times[num] = time;
            intervals[num] = list->interval;
            bits[num] = mdb_value_bits(mdb_list_value(list, i, values));
            types[num] = list->types[i];
            num++;
        }

        status = mdb_wal_append_points(mdb->wal, accepted, ids, times, types, intervals, bits,
                                       ticket);
    }

    if (ints != stack)
        free(ints);

    /* what is not in the WAL is not in memory */
    if (status != 0) {
        mdb_wal_check(mdb);
        for (size_t i = 0; i < n; i++) {
            if (results[i] == MDB_INSERT_OK)
                results[i] = (uint8_t)MDB_INSERT_ERROR;
        }
        return;
    }

    for (size_t i = 0; i < n; i++) {
        if ((results[i] == MDB_INSERT_OK) &&
            (mdb_storage_insert(&mdb->storage, &list->series[i]->sid, time, list->interval,
                                mdb_list_value(list, i, values)) != 0))
            results[i] = (uint8_t)MDB_INSERT_ERROR;
    }
}

int mdb_insert_list(mdb_t *mdb, mdb_list_t *list, uint64_t time,
                                const mdb_point_value_t *values, uint8_t *results,
                                uint64_t *ticket)
{
    if (ticket != NULL)
        *ticket = 0;

    if ((mdb == NULL) || (list == NULL) || ((list->num > 0) && (values == NULL)))
        return EINVAL;

    size_t points[MDB_INSERT_RESULTS] = {0};

    /* The same order of mdb_insert_batch: the lock of the segment, the
     * locks of all the series, the rules of the points and their heads. */
    mdb_segment_rdlock(mdb);
    mdb_series_lock_all(mdb, list->locks, list->locks_num);

    if (!mdb_is_disk(mdb)) {
        mdb_rules_t rules = mdb_rules(mdb);

        for (size_t i = 0; i < list->num; i++) {
            mdb_index_metric_t *m = list->series[i];
            mdb_insert_result_t result = MDB_INSERT_UNKNOWN_ID;

            if (m != NULL)
                result = mdb_series_insert(mdb, &rules, m, time, list->interval,
                                           mdb_list_value(list, i, values));

            if (results != NULL)
                results[i] = (uint8_t)result;
            points[result]++;
        }
    } else {
        uint8_t stack_results[256];
        uint8_t *list_results = results;
        if (list_results == NULL)
            list_results = list->num <= sizeof(stack_results) ? stack_results
                                                              : malloc(list->num);

        if (list_results == NULL) {
            points[MDB_INSERT_ERROR] += list->num;
        } else {
            mdb_list_wal(mdb, list, time, values, list_results, ticket);
            for (size_t i = 0; i < list->num; i++)
                points[list_results[i]]++;
        }

        if ((list_results != results) && (list_results != stack_results))
            free(list_results);
    }

    mdb_series_unlock_all(mdb, list->locks, list->locks_num);
    mdb_segment_unlock(mdb);

    mdb_insert_count(mdb, points);

    return 0;
}

void mdb_list_free(mdb_t *mdb, mdb_list_t *list)
{
    if ((mdb == NULL) || (list == NULL))
        return;

    for (size_t i = 0; i < list->num; i++) {
        mdb_index_metric_t *m = list->series[i];
        if (m == NULL)
            continue;

        /* a series that is purged still has its lock: it is freed, with
         * its lock, when nobody points to it */
        mdb_series_lock(mdb, m);
        bool last = mdb_index_metric_unref(m);
        mdb_series_unlock(mdb, m);

        if (last)
            mdb_index_metric_free(m);
    }

    free(list->wal.prev);
    free(list);
}

/* Insert a point in the series with this name and these labels, that is
 * added if it is new. The point is not counted: the caller does it.
 * Returns 0 with the result of the point, also if it is not stored, or
 * EINVAL or ENOMEM. */
static int mdb_insert_point(mdb_t *mdb, const char *metric, const label_set_t *labels,
                            uint64_t time, uint64_t interval, mdb_value_t value,
                            mdb_insert_result_t *result)
{
    if ((mdb == NULL) || (metric == NULL) || !mdb_value_type_valid((int)value.type))
        return EINVAL;

    /* The series is searched by its name and its labels: only a new one
     * needs the lock of the indexes for writing. */
    mdb_segment_rdlock(mdb);
    pthread_rwlock_rdlock(&mdb->lock_index);

    mdb_index_metric_t *m = mdb_index_find(&mdb->index, metric, labels);
    if (m == NULL) {
        pthread_rwlock_unlock(&mdb->lock_index);
        pthread_rwlock_wrlock(&mdb->lock_index);

        m = mdb_series_register(mdb, metric, labels, interval);
        if (m == NULL) {
            pthread_rwlock_unlock(&mdb->lock_index);
            mdb_segment_unlock(mdb);
            return ENOMEM;
        }
    }

    mdb_rules_t rules = mdb_rules(mdb);

    mdb_series_lock(mdb, m);
    *result = mdb_series_insert(mdb, &rules, m, time, interval, value);
    mdb_series_unlock(mdb, m);

    pthread_rwlock_unlock(&mdb->lock_index);
    mdb_segment_unlock(mdb);

    return 0;
}

int mdb_insert_metric(mdb_t *mdb, const char *metric, const label_set_t *labels,
                                  uint64_t time, uint64_t interval, mdb_value_t value)
{
    mdb_insert_result_t result = MDB_INSERT_ERROR;

    int status = mdb_insert_point(mdb, metric, labels, time, interval, value, &result);
    if (status != 0)
        return status;

    return mdb_insert_status(mdb, result);
}

/* The points of a family: how many had every result and, with the storage
 * in disk, the ones that are to be inserted. */
typedef struct {
    size_t points[MDB_INSERT_RESULTS];
    bool collect;
    size_t num;
    size_t alloc;
    mdb_metric_id_t *ids;
    uint64_t *times;
    uint64_t *intervals;
    mdb_value_t *values;
} mdb_family_insert_t;

/* A point of a family that is not stored because of its time is counted, and
 * the other points of the family are inserted. The points of the family
 * are counted all at once, in points, when the family ends. */
/* Room for a point more in the ones that are to be inserted. */
static int mdb_family_insert_room(mdb_family_insert_t *ins)
{
    if (ins->num < ins->alloc)
        return 0;

    size_t alloc = ins->alloc == 0 ? 256 : ins->alloc * 2;
    void *ids = realloc(ins->ids, alloc * sizeof(*ins->ids));
    if (ids != NULL)
        ins->ids = ids;
    void *times = realloc(ins->times, alloc * sizeof(*ins->times));
    if (times != NULL)
        ins->times = times;
    void *intervals = realloc(ins->intervals, alloc * sizeof(*ins->intervals));
    if (intervals != NULL)
        ins->intervals = intervals;
    void *values = realloc(ins->values, alloc * sizeof(*ins->values));
    if (values != NULL)
        ins->values = values;
    if ((ids == NULL) || (times == NULL) || (intervals == NULL) || (values == NULL))
        return ENOMEM;
    ins->alloc = alloc;

    return 0;
}

static void mdb_family_insert_add(mdb_family_insert_t *ins, mdb_metric_id_t id, uint64_t time,
                                  uint64_t interval, mdb_value_t value)
{
    ins->ids[ins->num] = id;
    ins->times[ins->num] = time;
    ins->intervals[ins->num] = interval;
    ins->values[ins->num] = value;
    ins->num++;
}

/* A state set of a family: one point of its series, with the mask of the
 * states that are enabled. A set with more states than the bits of the mask
 * is not stored: it is counted, and it is not an error of the family. */
static int mdb_insert_state_set(mdb_t *mdb, mdb_family_insert_t *ins, const char *metric,
                                const label_set_t *labels, const state_set_t *set, uint64_t time,
                                uint64_t interval)
{
    if ((metric == NULL) || (set->num == 0))
        return 0;

    if (set->num > MDB_STATE_SET_MAX) {
        mdb_counter_add(&mdb->counters.series_rejected, 1);
        return 0;
    }

    const char *names[MDB_STATE_SET_MAX];
    uint8_t bits[MDB_STATE_SET_MAX];
    for (size_t i = 0; i < set->num; i++)
        names[i] = set->ptr[i].name;

    if (ins->collect) {
        int status = mdb_family_insert_room(ins);
        if (status != 0)
            return status;
    }

    mdb_metric_id_t id = 0;
    int status = mdb_state_set_register(mdb, metric, labels, names, set->num, interval, time, bits,
                                        &id);
    /* the series has other states, and all of them are too many */
    if (status == ENOSPC)
        return 0;
    /* the series is not a state set: the point is not one of it */
    if (status == EEXIST) {
        ins->points[MDB_INSERT_ERROR]++;
        return 0;
    }
    if (status != 0)
        return status;

    uint64_t mask = 0;
    for (size_t i = 0; i < set->num; i++) {
        if (set->ptr[i].enabled)
            mask |= UINT64_C(1) << bits[i];
    }
    mdb_value_t value = MDB_VALUE_STATE_SET(mask);

    if (ins->collect) {
        mdb_family_insert_add(ins, id, time, interval, value);
        return 0;
    }

    mdb_insert_result_t result = mdb_insert_id(mdb, id, time, interval, value, NULL);
    ins->points[result]++;

    status = mdb_insert_error(result);
    return status == ERANGE ? 0 : status;
}

static int mdb_insert_metric_family_point(mdb_t *mdb, mdb_family_insert_t *ins,
                                          const char *metric, const label_set_t *labels,
                                          uint64_t time, uint64_t interval, mdb_value_t value)
{
    size_t *points = ins->points;
    mdb_insert_result_t result = MDB_INSERT_ERROR;

    /* With the WAL the series is registered now, and its point is inserted
     * with all the ones of the family */
    if (ins->collect) {
        if ((metric == NULL) || !mdb_value_type_valid((int)value.type))
            return EINVAL;

        int status = mdb_family_insert_room(ins);
        if (status != 0)
            return status;

        mdb_metric_id_t id = 0;
        status = mdb_register_metric(mdb, metric, labels, interval, &id);
        if (status != 0)
            return status;

        mdb_family_insert_add(ins, id, time, interval, value);

        return 0;
    }

    int status = mdb_insert_point(mdb, metric, labels, time, interval, value, &result);
    if (status != 0)
        return status;

    points[result]++;

    status = mdb_insert_error(result);
    return status == ERANGE ? 0 : status;
}

static int mdb_insert_metric_internal(mdb_t *mdb, mdb_family_insert_t *points, char *metric,
                                      char *metric_suffix,
                                      label_set_t *labels1, label_set_t *labels2,
                                      uint64_t time, uint64_t interval, mdb_value_t value)
{
    size_t lsize = 0;
    lsize = (labels1 != NULL ? labels1->num : 0) + (labels2 != NULL ? labels2->num : 0);

    if (metric_suffix == NULL) {
        if (labels2 == NULL)
            return mdb_insert_metric_family_point(mdb, points, metric, labels1, time, interval, value);

        if (lsize == 0)
            return mdb_insert_metric_family_point(mdb, points, metric, NULL, time, interval, value);

        label_pair_t pairs[lsize];
        label_set_t labels = {.num = lsize, .ptr = pairs};

        size_t n = 0;
        if (labels1 != NULL) {
            for (size_t i = 0 ; i  < labels1->num; i++) {
                label_pair_t *pair = &labels1->ptr[i];
                labels.ptr[n].name = pair->name;
                labels.ptr[n].value = pair->value;
                n++;
            }
        }

        if (labels2 != NULL) {
            for (size_t i = 0 ; i  < labels2->num; i++) {
                label_pair_t *pair = &labels2->ptr[i];
                labels.ptr[n].name = pair->name;
                labels.ptr[n].value = pair->value;
                n++;
            }
            label_set_qsort(&labels);
        }

        return mdb_insert_metric_family_point(mdb, points, metric, &labels, time, interval, value);
    }

    char buffer[4096] = "";
    strbuf_t buf = STRBUF_CREATE_STATIC(buffer);

    int status = strbuf_putstr(&buf, metric);
    if (metric_suffix != NULL)
        status |= strbuf_putstr(&buf, metric_suffix);

    if (status != 0) {
        // FIXME
    }

    if (labels2 == NULL)
        return mdb_insert_metric_family_point(mdb, points, buf.ptr, labels1, time, interval, value);

    if (lsize == 0)
        return mdb_insert_metric_family_point(mdb, points, buf.ptr, NULL, time, interval, value);

    label_pair_t pairs[lsize];
    label_set_t labels = {.num = lsize, .ptr = pairs};

    size_t n = 0;
    if (labels1 != NULL) {
        for (size_t i = 0 ; i  < labels1->num; i++) {
            label_pair_t *pair = &labels1->ptr[i];
            labels.ptr[n].name = pair->name;
            labels.ptr[n].value = pair->value;
            n++;
        }
    }

    if (labels2 != NULL) {
        for (size_t i = 0 ; i  < labels2->num; i++) {
            label_pair_t *pair = &labels2->ptr[i];
            labels.ptr[n].name = pair->name;
            labels.ptr[n].value = pair->value;
            n++;
        }
        label_set_qsort(&labels);
    }

    return mdb_insert_metric_family_point(mdb, points, buf.ptr, &labels, time, interval, value);
}

/* Add a family, if the database does not have it: with the storage in disk
 * a new one is written in the WAL and in the catalog. */
static int mdb_family_register(mdb_t *mdb, metric_family_t *fam)
{
    mdb_segment_rdlock(mdb);
    pthread_mutex_lock(&mdb->lock_family);

    bool new_family = (fam->name != NULL) && (mdb_family_find(&mdb->family, fam->name) == NULL);
    int status = 0;

    if (new_family && mdb_is_disk(mdb)) {
        if ((mdb->base == NULL) || (mdb_wal_state(mdb) == MDB_INSERT_ERROR)) {
            status = EIO;
        } else {
            status = mdb_wal_append_family(mdb->wal, fam->name, (uint8_t)fam->type, fam->unit,
                                           fam->help, NULL);
            if (status != 0)
                mdb_wal_check(mdb);
        }
    }
    if (status == 0)
        status = mdb_family_getsert(&mdb->family, fam);
    /* it is in the WAL: if the catalog cannot have it now, it is written
     * again before that segment of the WAL is deleted */
    if ((status == 0) && new_family && (mdb->base != NULL) &&
        (mdb_catalog_add_family(mdb_base_catalog(mdb->base), fam->name, (uint8_t)fam->type,
                                fam->unit, fam->help) != 0))
        __atomic_store_n(&mdb->catalog_stale, true, __ATOMIC_RELAXED);

    pthread_mutex_unlock(&mdb->lock_family);
    mdb_segment_unlock(mdb);

    return status;
}

static int mdb_insert_metric_family_points(mdb_t *mdb, mdb_family_insert_t *points,
                                           metric_family_t *fam)
{
    int status = mdb_family_register(mdb, fam);
    if (status != 0) {
        // FIXME
    }

    for (size_t i = 0; i < fam->metric.num; i++) {
        metric_t *m = &fam->metric.ptr[i];

        uint64_t mtime = CDTIME_T_TO_MS(m->time);
        uint64_t minterval = CDTIME_T_TO_MS(m->interval);

        switch(fam->type) {
        case METRIC_TYPE_UNKNOWN: {
            mdb_value_t value = {0};
            if (m->value.unknown.type == UNKNOWN_FLOAT64) {
                value = MDB_VALUE_GAUGE_FLOAT64(m->value.unknown.float64);
            } else {
                value = MDB_VALUE_GAUGE_INT64(m->value.unknown.int64);
            }
            status |= mdb_insert_metric_internal(mdb, points, fam->name, NULL, &m->label, NULL,
                                                      mtime, minterval, value);
        }   break;
        case METRIC_TYPE_GAUGE: {
            mdb_value_t value;
            if (m->value.gauge.type == GAUGE_FLOAT64) {
                value = MDB_VALUE_GAUGE_FLOAT64(m->value.gauge.float64);
            } else {
                value = MDB_VALUE_GAUGE_INT64(m->value.gauge.int64);
            }
            status |= mdb_insert_metric_internal(mdb, points, fam->name, NULL, &m->label, NULL,
                                                      mtime, minterval, value);
        }   break;
        case METRIC_TYPE_COUNTER: {
            mdb_value_t value = {0};
            if (m->value.counter.type == COUNTER_UINT64) {
                value = MDB_VALUE_COUNTER_UINT64(m->value.counter.uint64);
            } else {
                value = MDB_VALUE_COUNTER_FLOAT64(m->value.counter.float64);
            }
            status |= mdb_insert_metric_internal(mdb, points, fam->name, "_total", &m->label, NULL,
                                                      mtime, minterval, value);
        }   break;
        case METRIC_TYPE_STATE_SET:
            /* one series, and not one for every state */
            status |= mdb_insert_state_set(mdb, points, fam->name, &m->label,
                                           &m->value.state_set, mtime, minterval);
            break;
        case METRIC_TYPE_INFO:
            status |= mdb_insert_metric_internal(mdb, points, fam->name, "_info",
                                                      &m->label, &m->value.info,
                                                      mtime, minterval, MDB_VALUE_INFO);
            break;
        case METRIC_TYPE_SUMMARY: {
            summary_t *s = m->value.summary;

            for (int j = s->num - 1; j >= 0; j--) {
                char quantile[DTOA_MAX];

                dtoa(s->quantiles[j].quantile, quantile, sizeof(quantile));

                label_pair_t label_pair = {.name = "quantile", .value = quantile};
                label_set_t label_set = {.num = 1, .ptr = &label_pair};
                status |= mdb_insert_metric_internal(mdb, points, fam->name, NULL,
                                                     &m->label, &label_set, mtime, minterval,
                                                     MDB_VALUE_GAUGE_FLOAT64(s->quantiles[j].value));
            }

            status |= mdb_insert_metric_internal(mdb, points, fam->name, "_count", &m->label, NULL,
                                                 mtime, minterval,
                                                 MDB_VALUE_GAUGE_INT64(s->count));
            status |= mdb_insert_metric_internal(mdb, points, fam->name, "_sum", &m->label, NULL,
                                                 mtime, minterval,
                                                 MDB_VALUE_GAUGE_FLOAT64(s->sum));
        }   break;
        case METRIC_TYPE_HISTOGRAM:
        case METRIC_TYPE_GAUGE_HISTOGRAM: {
            histogram_t *h = m->value.histogram;

            for (int j = h->num - 1; j >= 0; j--) {
                char le[DTOA_MAX];
                dtoa(h->buckets[j].maximum, le, sizeof(le));

                label_pair_t label_pair = {.name = "le", .value = le};
                label_set_t label_set = {.num = 1, .ptr = &label_pair};
                status |= mdb_insert_metric_internal(mdb, points, fam->name, "_bucket",
                                             &m->label, &label_set, mtime, minterval,
                                             MDB_VALUE_GAUGE_INT64(h->buckets[j].counter));
            }

            status |= mdb_insert_metric_internal(mdb, points, fam->name,
                                         fam->type == METRIC_TYPE_HISTOGRAM ? "_count" : "_gcount",
                                         &m->label, NULL, mtime, minterval,
                                         MDB_VALUE_GAUGE_INT64(histogram_counter(h)));
            status |= mdb_insert_metric_internal(mdb, points, fam->name,
                                         fam->type == METRIC_TYPE_HISTOGRAM ?  "_sum" : "_gsum",
                                         &m->label, NULL, mtime, minterval,
                                         MDB_VALUE_GAUGE_FLOAT64(histogram_sum(h)));
        }   break;
        }

        if (status != 0)
            return status;
    }

    return 0;
}

/* The points of a batch of families are inserted: with a list, as a sample
 * of it if they can be one. */
static int mdb_family_batch_points(mdb_t *mdb, mdb_family_insert_t *ins, mdb_list_t **list,
                                   uint64_t *ticket)
{
    size_t n = ins->num;

    /* A sample of a list has a point of every series, all with the same
     * time and with the same interval */
    bool sample = (list != NULL) && (n <= WAL_POINTS_MAX);
    for (size_t i = 1; sample && (i < n); i++)
        sample = (ins->times[i] == ins->times[0]) && (ins->intervals[i] == ins->intervals[0]);

    if (!sample) {
        size_t before = ins->points[MDB_INSERT_ERROR] + ins->points[MDB_INSERT_UNKNOWN_ID];
        int status = mdb_batch_insert(mdb, n, ins->ids, ins->times, ins->values, 0,
                                      ins->intervals, NULL, ticket, ins->points);
        if ((status == 0) &&
            ((ins->points[MDB_INSERT_ERROR] + ins->points[MDB_INSERT_UNKNOWN_ID]) > before))
            status = ENOMEM;
        return status;
    }

    /* The list that the caller keeps, if it is the one of these series
     * with these types: if not, another one */
    mdb_list_t *l = *list;
    bool same = (l != NULL) && (l->num == n) && (l->interval == ins->intervals[0]);
    for (size_t i = 0; same && (i < n); i++)
        same = (l->series[i] != NULL) && (l->series[i]->id == ins->ids[i]) &&
               (l->types[i] == (uint8_t)ins->values[i].type);

    mdb_point_value_t *values = malloc(n * sizeof(*values));
    uint8_t *results = malloc(n);
    int status = (values == NULL) || (results == NULL) ? ENOMEM : 0;

    if ((status == 0) && !same) {
        mdb_value_type_t *types = malloc(n * sizeof(*types));
        if (types == NULL) {
            status = ENOMEM;
        } else {
            for (size_t i = 0; i < n; i++)
                types[i] = ins->values[i].type;
            mdb_list_free(mdb, *list);
            *list = NULL;
            status = mdb_list_create(mdb, n, ins->ids, types, ins->intervals[0], list);
            free(types);
        }
    }

    if (status == 0) {
        for (size_t i = 0; i < n; i++)
            values[i].uint64 = mdb_value_bits(ins->values[i]);

        /* it counts its points */
        status = mdb_insert_list(mdb, *list, ins->times[0], values, results, ticket);
        for (size_t i = 0; (status == 0) && (i < n); i++) {
            if ((results[i] == MDB_INSERT_ERROR) || (results[i] == MDB_INSERT_UNKNOWN_ID))
                status = ENOMEM;
        }
    }

    free(values);
    free(results);

    return status;
}

void mdb_family_batch_init(mdb_t *mdb, mdb_family_batch_t *batch)
{
    if (batch == NULL)
        return;

    *batch = (mdb_family_batch_t){.mdb = mdb};
}

int mdb_family_batch_add(mdb_family_batch_t *batch, metric_family_t *fam)
{
    if ((batch == NULL) || (batch->mdb == NULL) || (fam == NULL))
        return EINVAL;

    mdb_t *mdb = batch->mdb;

    /* With the storage in disk the points are one record of the WAL: they
     * are inserted when all of them are known. In memory, now. */
    mdb_family_insert_t ins = {.collect = mdb_is_disk(mdb), .num = batch->num,
                               .alloc = batch->alloc, .ids = batch->ids, .times = batch->times,
                               .intervals = batch->intervals, .values = batch->values};

    int status = mdb_insert_metric_family_points(mdb, &ins, fam);

    batch->num = ins.num;
    batch->alloc = ins.alloc;
    batch->ids = ins.ids;
    batch->times = ins.times;
    batch->intervals = ins.intervals;
    batch->values = ins.values;

    mdb_insert_count(mdb, ins.points);

    return status;
}

int mdb_family_batch_insert(mdb_family_batch_t *batch, mdb_list_t **list, uint64_t *ticket)
{
    if (ticket != NULL)
        *ticket = 0;

    if ((batch == NULL) || (batch->mdb == NULL))
        return EINVAL;

    mdb_t *mdb = batch->mdb;
    int status = 0;

    if (batch->num > 0) {
        mdb_family_insert_t ins = {.collect = true, .num = batch->num, .ids = batch->ids,
                                   .times = batch->times, .intervals = batch->intervals,
                                   .values = batch->values};
        status = mdb_family_batch_points(mdb, &ins, list, ticket);
        mdb_insert_count(mdb, ins.points);
    }

    free(batch->ids);
    free(batch->times);
    free(batch->intervals);
    free(batch->values);
    *batch = (mdb_family_batch_t){.mdb = mdb};

    return status;
}

int mdb_insert_metric_family_array(mdb_t *mdb, metric_family_t **fams, size_t n,
                                   mdb_list_t **list, uint64_t *ticket)
{
    if (ticket != NULL)
        *ticket = 0;

    if ((mdb == NULL) || ((fams == NULL) && (n > 0)))
        return EINVAL;

    mdb_family_batch_t batch;
    mdb_family_batch_init(mdb, &batch);

    int status = 0;
    for (size_t i = 0; i < n; i++) {
        int added = fams[i] != NULL ? mdb_family_batch_add(&batch, fams[i]) : 0;
        if (status == 0)
            status = added;
    }

    int inserted = mdb_family_batch_insert(&batch, list, ticket);

    return status != 0 ? status : inserted;
}

int mdb_insert_metric_family(mdb_t *mdb, metric_family_t *fam)
{
    if ((mdb == NULL) || (fam == NULL))
        return EINVAL;

    return mdb_insert_metric_family_array(mdb, &fam, 1, NULL, NULL);
}

mdb_family_metric_list_t *mdb_get_metric_family(mdb_t *mdb)
{
    if (mdb == NULL)
        return NULL;

    pthread_mutex_lock(&mdb->lock_family);
    mdb_family_metric_list_t *faml = mdb_family_get_list(&mdb->family);
    pthread_mutex_unlock(&mdb->lock_family);
    return faml;
}

strlist_t *mdb_get_metrics(mdb_t *mdb) /* match ¿? */
{
    if (mdb == NULL)
        return NULL;

    pthread_rwlock_rdlock(&mdb->lock_index);
    strlist_t *sl = mdb->index_type == MDB_INDEX_GLOBAL
                        ? mdb_rindex_global_get_metrics(&mdb->rindex_global)
                        : mdb_rindex_get_metrics(&mdb->rindex);
    pthread_rwlock_unlock(&mdb->lock_index);
    return sl;
}

mdb_series_list_t *mdb_get_series(mdb_t *mdb)
{
    if (mdb == NULL)
        return NULL;

    pthread_rwlock_rdlock(&mdb->lock_index);
    mdb_series_list_t *sl = mdb_index_get_series(&mdb->index);
    pthread_rwlock_unlock(&mdb->lock_index);
    return sl;
}

strlist_t *mdb_get_metric_label(mdb_t *mdb, char *metric)
{
    if ((mdb == NULL) || (metric == NULL))
        return NULL;

    pthread_rwlock_rdlock(&mdb->lock_index);
    strlist_t *sl = mdb->index_type == MDB_INDEX_GLOBAL
                        ? mdb_rindex_global_get_metric_labels(&mdb->rindex_global, &mdb->index,
                                                              metric)
                        : mdb_rindex_get_metric_labels(&mdb->rindex, metric);
    pthread_rwlock_unlock(&mdb->lock_index);
    return sl;
}

strlist_t *mdb_get_metric_label_value(mdb_t *mdb, char *metric, char *label)
{
    if ((mdb == NULL) || (metric == NULL) || (label == NULL))
        return NULL;

    pthread_rwlock_rdlock(&mdb->lock_index);
    strlist_t *sl = mdb->index_type == MDB_INDEX_GLOBAL
                        ? mdb_rindex_global_get_metric_label_value(&mdb->rindex_global, &mdb->index,
                                                                   metric, label)
                        : mdb_rindex_get_metric_label_value(&mdb->rindex, metric, label);
    pthread_rwlock_unlock(&mdb->lock_index);
    return sl;
}

/* The value of a label of a series, NULL if it does not have the label. */
static const char *mdb_series_label(const mdb_index_metric_t *m, const char *name)
{
    for (size_t i = 0; i < m->labels.num; i++) {
        if (strcmp(m->labels.ptr[i].name->str, name) == 0)
            return m->labels.ptr[i].value->str;
    }

    return NULL;
}

/* The matchers, with the name and the labels of the series in the index:
 * with the lock of the indexes. With check all of them are looked at;
 * without it the reverse index has said that the series matches.
 *
 * A state set has a label more, the one of its states, that has the name
 * of the metric and a value for every state: its matchers are checked in
 * every state, also without check, and the series matches if a state passes
 * all of them. states, if it is not NULL, has the bits of the ones that do:
 * they are the series that a query returns. It is 0 for another series. */
static bool mdb_match_series(const metric_match_t *match, const mdb_index_metric_t *m, bool check,
                             uint64_t *states)
{
    uint64_t mask = 0;
    if (m->states > 0)
        mask = m->states >= 64 ? UINT64_MAX : ((UINT64_C(1) << m->states) - 1);

    if (states != NULL)
        *states = 0;

    if (check && (match->name != NULL)) {
        for (size_t i = 0; i < match->name->num; i++) {
            metric_match_pair_t *pair = match->name->ptr[i];
            if (pair == NULL)
                continue;
            if (!mql_match_value(pair, m->name->str))
                return false;
        }
    }

    if (match->labels != NULL) {
        for (size_t i = 0; i < match->labels->num; i++) {
            metric_match_pair_t *pair = match->labels->ptr[i];
            if (pair == NULL)
                continue;

            if ((m->states > 0) && (pair->name != NULL) &&
                (strcmp(pair->name, m->name->str) == 0)) {
                const mdb_index_state_t *names = mdb_index_metric_states(m);
                for (size_t s = 0; s < m->states; s++) {
                    if (((mask >> s) & 1) && !mql_match_value(pair, names[s].name->str))
                        mask &= ~(UINT64_C(1) << s);
                }
                if (mask == 0)
                    return false;
                continue;
            }

            if (check && !mql_match_value(pair, pair->name != NULL
                                                    ? mdb_series_label(m, pair->name) : NULL))
                return false;
        }
    }

    if (states != NULL)
        *states = mask;

    return true;
}

/* A series of the result of a query: the one of a series of the index, or
 * the one of a state of it if it is a state set. */
typedef struct {
    mql_timeseries_t *ts;
    int bit;        /* of the state, -1 if the series is not a state set */
    uint64_t since; /* when the state was added to the series: it has no
                       points before */
} mdb_fetch_out_t;

static int mdb_timeseries_cmp(const void *a, const void *b)
{
    const mql_timeseries_t *tsa = *(mql_timeseries_t * const *)a;
    const mql_timeseries_t *tsb = *(mql_timeseries_t * const *)b;

    int cmp = strcmp(tsa->name != NULL ? tsa->name : "", tsb->name != NULL ? tsb->name : "");
    if (cmp != 0)
        return cmp;

    size_t num = MIN(tsa->labels.num, tsb->labels.num);
    for (size_t i = 0; i < num; i++) {
        cmp = strcmp(tsa->labels.ptr[i].name, tsb->labels.ptr[i].name);
        if (cmp != 0)
            return cmp;
        cmp = strcmp(tsa->labels.ptr[i].value, tsb->labels.ptr[i].value);
        if (cmp != 0)
            return cmp;
    }

    if (tsa->labels.num < tsb->labels.num)
        return -1;
    if (tsa->labels.num > tsb->labels.num)
        return 1;
    return 0;
}

/* A series of a result, with the name and the labels of the series of the
 * index, the label of its state if it is one of a state set, and room for
 * its values. NULL if there is no memory or the budget
 * does not have enough samples. */
static mql_timeseries_t *mdb_timeseries_new(mql_budget_t *budget, const mdb_index_metric_t *m,
                                            const char *state, size_t rows)
{
    if (!mql_budget_charge(budget, rows))
        return NULL;

    mql_timeseries_t *ts = calloc(1, sizeof(*ts));
    if (ts == NULL) {
        mql_budget_release(budget, rows);
        return NULL;
    }

    ts->budget = budget;
    ts->charged = rows;

    bool fail = false;

    ts->name = strdup(m->name->str);
    if (ts->name == NULL)
        fail = true;

    for (size_t i = 0; !fail && (i < m->labels.num); i++) {
        if (label_set_add(&ts->labels, true, m->labels.ptr[i].name->str,
                                             m->labels.ptr[i].value->str) != 0)
            fail = true;
    }

    /* a state of a state set: the label that has the name of the metric */
    if (!fail && (state != NULL) &&
        (label_set_add(&ts->labels, true, m->name->str, state) != 0))
        fail = true;

    if (!fail) {
        ts->value = malloc(rows * sizeof(ts->value[0]));
        ts->valid = mql_bitmap_alloc(rows);
        if ((ts->value == NULL) || (ts->valid == NULL))
            fail = true;
    }

    if (fail) {
        mql_timeseries_free(ts);
        return NULL;
    }

    ts->num = rows;
    for (size_t n = 0; n < rows; n++)
        ts->value[n] = NAN;

    return ts;
}

mql_timeseries_set_t *mdb_fetch_range(mdb_t *mdb, mql_budget_t *budget,
                                      mql_cf_e cf, double cfarg,
                                      const metric_match_t *match, uint64_t range,
                                      uint64_t lookback, uint64_t start, uint64_t end,
                                      uint64_t step, int *error)
{
    int unused = 0;
    if (error == NULL)
        error = &unused;
    *error = EINVAL;

    if ((mdb == NULL) || (match == NULL))
        return NULL;

    if (end < start)
        return NULL;

    size_t rows = 1;
    if (end > start) {
        if (step == 0)
            return NULL;
        rows = (end - start) / step + 1;
    }

    /* The reverse index returns the IDs of the series that match: the query
     * keeps the IDs and not the series, that can be removed after the lock
     * of the indexes is released. The index of all the metrics returns only
     * the series that match. The one by metric does it when it resolves all
     * the matchers; if not it returns candidates, at least all the ones that
     * match, and all the matchers are checked in every one. */
    mdb_metric_id_set_t ids = {0};
    bool exact = false;

    mdb_counter_add(&mdb->counters.queries, 1);

    pthread_rwlock_rdlock(&mdb->lock_index);
    int status = mdb_reverse_search(mdb, &ids, match, &exact);
    pthread_rwlock_unlock(&mdb->lock_index);

    if (status != 0) {
        /* the search of the series in the indexes failed */
        mdb_metric_id_set_destroy(&ids);
        mdb_counter_add(&mdb->counters.queries_failed, 1);
        *error = EIO;
        return NULL;
    }

    mql_timeseries_set_t *set = mql_timeseries_set_alloc(0);
    if (set == NULL) {
        mdb_metric_id_set_destroy(&ids);
        mdb_counter_add(&mdb->counters.queries_failed, 1);
        *error = ENOMEM;
        return NULL;
    }

    /* Every series is visited only once, in groups: with the lock of the
     * indexes its ID is searched, its name and its labels are copied, and
     * its points are copied with the lock of the series. An ID is not used
     * again and the labels of a series do not change, so the series of an
     * ID that matched is one that matches: only candidates are checked. The
     * pointer to the series is not used after the lock of the indexes is
     * released: a series that is removed while the query runs is skipped,
     * or it is in the result with the points that it had. */
    size_t group_first[MDB_FETCH_GROUP];
    size_t group_outs[MDB_FETCH_GROUP];
    uint32_t group_metric[MDB_FETCH_GROUP];
    uint64_t group_id[MDB_FETCH_GROUP];
    mdb_storage_copy_t *copies = calloc(MDB_FETCH_GROUP, sizeof(*copies));
    /* The series of the result of every series of a group: one, or one for
     * every state of a state set that matches */
    mdb_fetch_out_t *outs = calloc((size_t)MDB_FETCH_GROUP * MDB_STATE_SET_MAX, sizeof(*outs));
    /* with the storage in disk, what is read of the data files */
    mdb_fileset_read_t *read = mdb_is_disk(mdb) ? calloc(1, sizeof(*read)) : NULL;
    if ((copies == NULL) || (outs == NULL) || (mdb_is_disk(mdb) && (read == NULL))) {
        free(copies);
        free(outs);
        free(read);
        mql_timeseries_set_free(set);
        mdb_metric_id_set_destroy(&ids);
        mdb_counter_add(&mdb->counters.queries_failed, 1);
        *error = ENOMEM;
        return NULL;
    }

    int ret = 0;
    uint64_t points = 0;
    uint64_t read_strips = 0;
    uint64_t read_bytes = 0;
    uint64_t read_damaged = 0;

    for (size_t pos = 0; (ret == 0) && (pos < ids.num); pos += MDB_FETCH_GROUP) {
        size_t num = MIN((size_t)MDB_FETCH_GROUP, (size_t)ids.num - pos);
        size_t found = 0;
        size_t outs_num = 0;

        pthread_rwlock_rdlock(&mdb->lock_index);

        for (size_t i = 0; (ret == 0) && (i < num); i++) {
            mdb_index_metric_t *m = mdb_index_find_id(&mdb->index, ids.ptr[pos + i]);
            uint64_t states = 0;
            if ((m == NULL) || !mdb_match_series(match, m, !exact, &states))
                continue;

            /* its series of the result: the one of the series, or the ones
             * of the states that match, with their names */
            size_t first = outs_num;
            if (m->states == 0) {
                outs[outs_num] = (mdb_fetch_out_t){.bit = -1};
                outs[outs_num].ts = mdb_timeseries_new(budget, m, NULL, rows);
                if (outs[outs_num].ts == NULL)
                    ret = ENOMEM;
                else
                    outs_num++;
            } else {
                const mdb_index_state_t *names = mdb_index_metric_states(m);
                for (size_t s = 0; (ret == 0) && (s < m->states); s++) {
                    if (((states >> s) & 1) == 0)
                        continue;
                    outs[outs_num] = (mdb_fetch_out_t){.bit = (int)s, .since = names[s].time};
                    outs[outs_num].ts = mdb_timeseries_new(budget, m, names[s].name->str, rows);
                    if (outs[outs_num].ts == NULL)
                        ret = ENOMEM;
                    else
                        outs_num++;
                }
            }

            /* A series that cannot be read is not a series without samples: the
               result would be the one of a query with less data. */
            if (ret == 0) {
                mdb_series_lock(mdb, m);
                ret = mdb_storage_copy(&mdb->storage, &m->sid, rows, step, start, range,
                                       &copies[found]);
                mdb_series_unlock(mdb, m);
            }

            if (ret != 0) {
                while (outs_num > first)
                    mql_timeseries_free(outs[--outs_num].ts);
                break;
            }

            group_metric[found] = m->metric;
            group_id[found] = m->id;
            group_first[found] = first;
            group_outs[found++] = outs_num - first;
        }

        pthread_rwlock_unlock(&mdb->lock_index);

        /* The files that the database has after its memory was copied: a
         * flush that ends between both does not hide its points, that are
         * in the copy or in its file. */
        mdb_fileset_t *files = (read != NULL) && (found > 0) ? mdb_files_get(mdb) : NULL;

        /* The points are decoded, and the values are calculated, without
         * any lock. */
        for (size_t i = 0; i < found; i++) {
            /* The points of a state set are read once, and every state
             * that matches has its values with its bit of them */
            const mdb_fetch_out_t *series = &outs[group_first[i]];
            mdb_storage_out_t souts[MDB_STATE_SET_MAX];
            size_t series_points = 0;

            for (size_t o = 0; o < group_outs[i]; o++)
                souts[o] = (mdb_storage_out_t){.v = series[o].ts->value,
                                               .valid = series[o].ts->valid, .bit = series[o].bit,
                                               .since = series[o].since};

            if ((ret == 0) && mql_budget_expired(budget))
                ret = ETIMEDOUT;

            if ((ret == 0) && (read != NULL)) {
                /* what the query can still read of the files */
                uint64_t used = read_bytes;
                if (budget != NULL)
                    used = __atomic_load_n(&budget->read, __ATOMIC_RELAXED);
                uint64_t left = used < mdb->query_read ? mdb->query_read - used : 0;

                ret = mdb_storage_copy_fetch_range_files_outs(&mdb->storage, files, read,
                                                              group_metric[i], group_id[i], cf,
                                                              cfarg, &copies[i], souts,
                                                              group_outs[i], rows, step, start,
                                                              lookback, left,
                                                              mql_budget_deadline(budget),
                                                              &series_points);
                read_strips += read->strips;
                read_bytes += read->bytes;
                read_damaged += read->damaged;
                if (budget != NULL)
                    __atomic_add_fetch(&budget->read, read->bytes, __ATOMIC_RELAXED);
            } else if (ret == 0) {
                ret = mdb_storage_copy_fetch_range_outs(&mdb->storage, cf, cfarg, &copies[i], souts,
                                                        group_outs[i], rows, step, start, lookback,
                                                        mql_budget_deadline(budget));
                series_points = mdb_storage_copy_points(&copies[i]);
            }

            for (size_t o = 0; o < group_outs[i]; o++) {
                mql_timeseries_t *ts = series[o].ts;

                if ((ret == 0) && (mql_timeseries_set_append(set, ts) != 0))
                    ret = ENOMEM;

                /* the ones that are not in the result */
                if (ret != 0)
                    mql_timeseries_free(ts);
            }

            if (ret == 0)
                points += series_points;
        }

        mdb_fileset_unref(files);
    }

    for (size_t i = 0; i < MDB_FETCH_GROUP; i++)
        mdb_storage_copy_destroy(&copies[i]);
    free(copies);
    free(outs);
    mdb_metric_id_set_destroy(&ids);

    if (read != NULL) {
        mdb_fileset_read_destroy(read);
        free(read);

        mdb_counter_add(&mdb->counters.query_strips, read_strips);
        mdb_counter_add(&mdb->counters.query_bytes, read_bytes);
        mdb_counter_add(&mdb->counters.query_damaged, read_damaged);
        /* the series have the points of the other strips */
        if (read_damaged > 0)
            ERROR("A query found %" PRIu64 " strips that are damaged in the data files of the "
                  "database in '%s': their points are not in its result.", read_damaged,
                  mdb->path);
    }

    if (ret != 0) {
        mql_timeseries_set_free(set);
        mdb_counter_add(&mdb->counters.queries_failed, 1);
        *error = ret;
        return NULL;
    }

    mdb_counter_add(&mdb->counters.query_series, set->num);
    mdb_counter_add(&mdb->counters.query_points, points);

    if (set->num > 1)
        qsort(set->ptr, set->num, sizeof(*set->ptr), mdb_timeseries_cmp);

    *error = 0;

    return set;
}

mql_timeseries_set_t *mdb_fetch(mdb_t *mdb, mql_cf_e cf, double cfarg, const metric_match_t *match,
                                uint64_t range, uint64_t lookback, uint64_t time, uint64_t step)
{
    return mdb_fetch_range(mdb, NULL, cf, cfarg, match, range, lookback, time, time, step,
                           NULL);
}

/* The removal of series */

int mdb_series_remove(mdb_t *mdb, const mdb_metric_id_set_t *ids, bool track, uint64_t *removed)
{
    if (removed != NULL)
        *removed = 0;

    if ((mdb == NULL) || (ids == NULL))
        return EINVAL;

    if (ids->num == 0)
        return 0;

    /* the ones that are series, with room for all of them */
    mdb_metric_id_set_t found = {0};
    if (mdb_metric_id_set_resize(&found, ids->num) != 0)
        return ENOMEM;

    uint64_t now = mdb_now(mdb);
    int status = 0;

    /* As a batch of points: the segment of the WAL does not change until
     * what its records say is in memory */
    mdb_segment_rdlock(mdb);
    pthread_rwlock_wrlock(&mdb->lock_index);

    if (mdb_is_disk(mdb) && ((mdb->base == NULL) || (mdb_wal_state(mdb) != MDB_INSERT_OK)))
        status = EIO;

    for (uint32_t i = 0; (status == 0) && (i < ids->num); i++) {
        mdb_index_metric_t *m = mdb_index_find_id(&mdb->index, ids->ptr[i]);
        if (m == NULL)
            continue;

        if (mdb_is_disk(mdb)) {
            /* a series that is removed in the WAL is removed in memory:
             * the ones after one that cannot be written are not */
            if (mdb_wal_append_removal(mdb->wal, m->id, now, NULL) != 0) {
                mdb_wal_check(mdb);
                status = EIO;
                break;
            }

            if (mdb_catalog_add_removal(mdb_base_catalog(mdb->base), m->id) != 0)
                __atomic_store_n(&mdb->catalog_stale, true, __ATOMIC_RELAXED);
            __atomic_add_fetch(&mdb->catalog_removals, 1, __ATOMIC_RELAXED);
        }

        mdb_metric_id_set_append(&found, m->id);
    }

    if (found.num > 0) {
        /* The sets of the reverse index, every one once: the series are
         * still in the index of the series, that says which ones have
         * them. Without memory some set can keep an ID, that is of no
         * series: the queries do not find it. */
        int cleaned = mdb->index_type == MDB_INDEX_GLOBAL
                          ? mdb_rindex_global_remove(&mdb->rindex_global, &mdb->index, &found)
                          : mdb_rindex_remove(&mdb->rindex, &mdb->index, &found);
        if (cleaned != 0)
            WARNING("The reverse index of the database could not forget all the series that "
                    "were removed: %s.", strerror(cleaned));

        for (uint32_t i = 0; i < found.num; i++) {
            mdb_index_metric_t *m = mdb_index_find_id(&mdb->index, found.ptr[i]);
            if (m == NULL)
                continue;

            /* who has a reference to it sees that it is purged, with its
             * lock, and frees it with the last one */
            mdb_series_lock(mdb, m);
            mdb_index_remove(&mdb->index, m);
            bool last = mdb_index_metric_purge(&mdb->index, &mdb->storage, m);
            mdb_series_unlock(mdb, m);

            if (last)
                mdb_index_metric_free(m);
        }

        if (track) {
            /* Without memory they are not remembered: a merge keeps their
             * strips, as the ones of a series that nobody knows */
            mdb_metric_id_set_t all = {0};
            if (mdb_metric_id_set_union(&all, &mdb->removed, &found) == 0)
                mdb_metric_id_set_swap(&all, &mdb->removed);
            mdb_metric_id_set_destroy(&all);
        }
    }

    pthread_rwlock_unlock(&mdb->lock_index);
    mdb_segment_unlock(mdb);

    mdb_counter_add(&mdb->counters.series_removed, found.num);
    if (removed != NULL)
        *removed = found.num;

    mdb_metric_id_set_destroy(&found);

    return status;
}

int mdb_delete_metric(mdb_t *mdb, const char *metric, label_set_t *labels)
{
    if ((mdb == NULL) || !mdb->initialized || (metric == NULL))
        return -1;

    mdb_metric_id_set_t ids = {0};

    /* no flush is writing the blocks of the series */
    pthread_mutex_lock(&mdb->flush_lock);

    pthread_rwlock_rdlock(&mdb->lock_index);
    mdb_index_metric_t *m = mdb_index_find(&mdb->index, metric, labels);
    int status = m != NULL ? mdb_metric_id_set_append(&ids, m->id) : 0;
    pthread_rwlock_unlock(&mdb->lock_index);

    if (status == 0)
        status = mdb_series_remove(mdb, &ids, true, NULL);

    pthread_mutex_unlock(&mdb->flush_lock);

    mdb_metric_id_set_destroy(&ids);

    return status == 0 ? 0 : -1;
}

int mdb_delete_metric_match(mdb_t *mdb, const metric_match_t *match)
{
    if ((mdb == NULL) || !mdb->initialized || (match == NULL))
        return -1;

    mdb_metric_id_set_t ids = {0};
    bool exact = true;

    pthread_mutex_lock(&mdb->flush_lock);

    /* The series that match now: one that is added after this is not
     * removed */
    pthread_rwlock_rdlock(&mdb->lock_index);

    int status = mdb_reverse_search(mdb, &ids, match, &exact);
    if (status == 0) {
        /* also when the index says that they match: a state set does only
         * if one of its states passes all the matchers of its label */
        uint32_t num = 0;
        for (uint32_t i = 0; i < ids.num; i++) {
            const mdb_index_metric_t *m = mdb_index_find_id(&mdb->index, ids.ptr[i]);
            if ((m != NULL) && mdb_match_series(match, m, !exact, NULL))
                ids.ptr[num++] = ids.ptr[i];
        }
        ids.num = num;
    }

    pthread_rwlock_unlock(&mdb->lock_index);

    if (status == 0)
        status = mdb_series_remove(mdb, &ids, true, NULL);

    pthread_mutex_unlock(&mdb->flush_lock);

    mdb_metric_id_set_destroy(&ids);

    return status == 0 ? 0 : -1;
}
