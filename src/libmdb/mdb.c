// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"

#include <pthread.h>
#include <regex.h>
#include <math.h>
#include <errno.h>

#include "libutils/time.h"
#include "libutils/strbuf.h"
#include "libutils/dtoa.h"
#include "libmdb/strpool.h"
#include "libmdb/index.h"
#include "libmdb/rindex.h"
#include "libmdb/family.h"
#include "libmdb/storage.h"
#include "libmdb/mdb.h"
#include "libmql/util.h"

struct mdb_s {
    strpool_t *strpool;
    pthread_mutex_t lock_family;
    mdb_family_t family;
    pthread_mutex_t lock_rindex;
    rindex_t rindex;
    pthread_mutex_t lock_index;
    mdb_index_t index;
    pthread_mutex_t lock_storage;
    storage_t storage;
    uint64_t lookback;
    uint64_t query_timeout;
    mql_source_t source;
};

int mdb_config(mdb_t *mdb, mdb_config_t *config)
{
    if (mdb == NULL)
        return -1;

    if (config == NULL)
        return -1;

    /* Must be called before mdb_init */
    if (config->memory_points > 0)
        mdb->storage.mem.length = config->memory_points;

    mdb_set_lookback(mdb, config->lookback);
    mdb_set_query_timeout(mdb, config->query_timeout);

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
    pthread_mutex_init(&mdb->lock_rindex, NULL);
    pthread_mutex_init(&mdb->lock_index, NULL);
    pthread_mutex_init(&mdb->lock_storage, NULL);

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

    mdb->strpool = strpool_alloc(1024);
    if (mdb->strpool == NULL)
        return -1;

    family_init(&mdb->family, mdb->strpool);
    rindex_init(&mdb->rindex, mdb->strpool);
    index_init(&mdb->index, mdb->strpool);
    storage_init(&mdb->storage, mdb->strpool);

    return 0;
}

int mdb_load_index(mdb_t *mdb)
{
    if (mdb == NULL)
        return -1;
    return 0;
}

int mdb_load_data(mdb_t *mdb)
{
    if (mdb == NULL)
        return -1;
    return 0;
}

int mdb_replay_journal(mdb_t *mdb)
{
    if (mdb == NULL)
        return -1;
    return 0;
}

int mdb_shutdown(mdb_t *mdb)
{
    if (mdb == NULL)
        return -1;

//    pthread_mutex_lock(&mdb->lock_family);
//    pthread_mutex_lock(&mdb->lock_rindex);
//    pthread_mutex_lock(&mdb->lock_index);

    return 0;
}

void mdb_free(mdb_t *mdb)
{
    pthread_mutex_lock(&mdb->lock_family);
    family_destroy(&mdb->family);
    pthread_mutex_unlock(&mdb->lock_family);
    pthread_mutex_destroy(&mdb->lock_family);

    pthread_mutex_lock(&mdb->lock_rindex);
    rindex_destroy(&mdb->rindex);
    pthread_mutex_unlock(&mdb->lock_rindex);
    pthread_mutex_destroy(&mdb->lock_rindex);

    pthread_mutex_lock(&mdb->lock_index);
    index_destroy(&mdb->index, &mdb->storage);
    pthread_mutex_unlock(&mdb->lock_index);
    pthread_mutex_destroy(&mdb->lock_index);

    pthread_mutex_lock(&mdb->lock_storage);
    storage_destroy(&mdb->storage);
    pthread_mutex_unlock(&mdb->lock_storage);
    pthread_mutex_destroy(&mdb->lock_storage);

    strpool_free(mdb->strpool);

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

int mdb_insert_metric_id(mdb_t *mdb, __attribute__((unused)) metric_id_t id,
                                     __attribute__((unused)) uint64_t time,
                                     __attribute__((unused)) uint64_t interval,
                                     __attribute__((unused)) mdb_value_t value)
{
    if (mdb == NULL)
        return -1;
    return 0;
}

int mdb_insert_metric(mdb_t *mdb, char *metric, label_set_t *labels,
                                  uint64_t time, uint64_t interval, mdb_value_t value)
{
    if (mdb == NULL)
        return -1;

    storage_id_t *sid = NULL;

    pthread_mutex_lock(&mdb->lock_index);
    index_metric_t *idx = index_find(&mdb->index, metric, labels);
    if (idx == NULL) {
        idx = index_insert(&mdb->index, metric, labels);
        if (idx == NULL) {
            pthread_mutex_unlock(&mdb->lock_index);
            return -1;
        }

        // FIXME
        storage_id_init(&mdb->storage, &idx->sid, interval);

        sid = &idx->sid;

        pthread_mutex_lock(&mdb->lock_rindex);
        int status = rindex_insert(&mdb->rindex, idx->id, metric, labels);
        if (status != 0) {
            pthread_mutex_unlock(&mdb->lock_index);
            pthread_mutex_unlock(&mdb->lock_rindex);
            return -1;
        }
        pthread_mutex_unlock(&mdb->lock_rindex);
    } else {
        sid = &idx->sid;
    }
    pthread_mutex_unlock(&mdb->lock_index);

    if (sid == NULL)
        return 0;

    pthread_mutex_lock(&mdb->lock_storage);
    storage_insert(&mdb->storage, sid, time, interval, value);
    pthread_mutex_unlock(&mdb->lock_storage);

    return 0;
}

static int mdb_insert_metric_internal(mdb_t *mdb, char *metric, char *metric_suffix,
                                      label_set_t *labels1, label_set_t *labels2,
                                      uint64_t time, uint64_t interval, mdb_value_t value)
{
    size_t lsize = 0;
    lsize = (labels1 != NULL ? labels1->num : 0) + (labels2 != NULL ? labels2->num : 0);

    if (metric_suffix == NULL) {
        if (labels2 == NULL)
            return mdb_insert_metric(mdb, metric, labels1, time, interval, value);

        if (lsize == 0)
            return mdb_insert_metric(mdb, metric, NULL, time, interval, value);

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

        return mdb_insert_metric(mdb, metric, &labels, time, interval, value);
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
        return mdb_insert_metric(mdb, buf.ptr, labels1, time, interval, value);

    if (lsize == 0)
        return mdb_insert_metric(mdb, buf.ptr, NULL, time, interval, value);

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

    return mdb_insert_metric(mdb, buf.ptr, &labels, time, interval, value);
}

int mdb_insert_metric_family(mdb_t *mdb, metric_family_t *fam)
{
    if (fam == NULL)
        return EINVAL;

    pthread_mutex_lock(&mdb->lock_family);
    int status = family_getsert(&mdb->family, fam);
    pthread_mutex_unlock(&mdb->lock_family);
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
            status |= mdb_insert_metric_internal(mdb, fam->name, NULL, &m->label, NULL,
                                                      mtime, minterval, value);
        }   break;
        case METRIC_TYPE_GAUGE: {
            mdb_value_t value;
            if (m->value.gauge.type == GAUGE_FLOAT64) {
                value = MDB_VALUE_GAUGE_FLOAT64(m->value.gauge.float64);
            } else {
                value = MDB_VALUE_GAUGE_INT64(m->value.gauge.int64);
            }
            status |= mdb_insert_metric_internal(mdb, fam->name, NULL, &m->label, NULL,
                                                      mtime, minterval, value);
        }   break;
        case METRIC_TYPE_COUNTER: {
            mdb_value_t value = {0};
            if (m->value.counter.type == COUNTER_UINT64) {
                value = MDB_VALUE_COUNTER_UINT64(m->value.counter.uint64);
            } else {
                value = MDB_VALUE_COUNTER_FLOAT64(m->value.counter.float64);
            }
            status |= mdb_insert_metric_internal(mdb, fam->name, "_total", &m->label, NULL,
                                                      mtime, minterval, value);
        }   break;
        case METRIC_TYPE_STATE_SET:
            for (size_t j = 0; j < m->value.state_set.num; j++) {
                label_pair_t label_pair = {.name = fam->name,
                                           .value = m->value.state_set.ptr[j].name};
                label_set_t label_set = {.num = 1, .ptr = &label_pair};
                mdb_value_t value = MDB_VALUE_BOOL(m->value.state_set.ptr[j].enabled ? 1 : 0);

                status |= mdb_insert_metric_internal(mdb, fam->name, NULL,
                                                          &m->label, &label_set,
                                                          mtime, minterval, value);
            }
            break;
        case METRIC_TYPE_INFO:
            status |= mdb_insert_metric_internal(mdb, fam->name, "_info",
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
                status |= mdb_insert_metric_internal(mdb, fam->name, NULL,
                                                     &m->label, &label_set, mtime, minterval,
                                                     MDB_VALUE_GAUGE_FLOAT64(s->quantiles[j].value));
            }

            status |= mdb_insert_metric_internal(mdb, fam->name, "_count", &m->label, NULL,
                                                 mtime, minterval,
                                                 MDB_VALUE_GAUGE_INT64(s->count));
            status |= mdb_insert_metric_internal(mdb, fam->name, "_sum", &m->label, NULL,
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
                status |= mdb_insert_metric_internal(mdb, fam->name, "_bucket",
                                             &m->label, &label_set, mtime, minterval,
                                             MDB_VALUE_GAUGE_INT64(h->buckets[j].counter));
            }

            status |= mdb_insert_metric_internal(mdb, fam->name,
                                         fam->type == METRIC_TYPE_HISTOGRAM ? "_count" : "_gcount",
                                         &m->label, NULL, mtime, minterval,
                                         MDB_VALUE_GAUGE_INT64(histogram_counter(h)));
            status |= mdb_insert_metric_internal(mdb, fam->name,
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

int mdb_delete_metric(mdb_t *mdb, __attribute__((unused)) const char *metric,
                                  __attribute__((unused)) label_set_t *labels)
{
    if (mdb == NULL)
        return -1;

    return 0;
}

int mdb_delete_metric_match(mdb_t *mdb, __attribute__((unused)) const metric_match_t *match)
{
    if (mdb == NULL)
        return -1;

    return 0;
}

mdb_family_metric_list_t *mdb_get_metric_family(mdb_t *mdb)
{
    if (mdb == NULL)
        return NULL;

    pthread_mutex_lock(&mdb->lock_family);
    mdb_family_metric_list_t *faml = family_get_list(&mdb->family);
    pthread_mutex_unlock(&mdb->lock_family);
    return faml;
}

strlist_t *mdb_get_metrics(mdb_t *mdb) /* match ¿? */
{
    if (mdb == NULL)
        return NULL;

    pthread_mutex_lock(&mdb->lock_rindex);
    strlist_t *sl = rindex_get_metrics(&mdb->rindex);
    pthread_mutex_unlock(&mdb->lock_rindex);
    return sl;
}

mdb_series_list_t *mdb_get_series(mdb_t *mdb)
{
    if (mdb == NULL)
        return NULL;

    pthread_mutex_lock(&mdb->lock_index);
    mdb_series_list_t *sl = index_get_series(&mdb->index);
    pthread_mutex_unlock(&mdb->lock_index);
    return sl;
}

strlist_t *mdb_get_metric_label(mdb_t *mdb, char *metric)
{
    if ((mdb == NULL) || (metric == NULL))
        return NULL;

    pthread_mutex_lock(&mdb->lock_rindex);
    strlist_t *sl = rindex_get_metric_labels(&mdb->rindex, metric);
    pthread_mutex_unlock(&mdb->lock_rindex);
    return sl;
}

strlist_t *mdb_get_metric_label_value(mdb_t *mdb, char *metric, char *label)
{
    if ((mdb == NULL) || (metric == NULL) || (label == NULL))
        return NULL;

    pthread_mutex_lock(&mdb->lock_rindex);
    strlist_t *sl = rindex_get_metric_label_value(&mdb->rindex, metric, label);
    pthread_mutex_unlock(&mdb->lock_rindex);
    return sl;
}

static bool mdb_match_series(const metric_match_t *match, const mql_timeseries_t *ts)
{
    if (match->name != NULL) {
        for (size_t i = 0; i < match->name->num; i++) {
            metric_match_pair_t *pair = match->name->ptr[i];
            if (pair == NULL)
                continue;
            if (!mql_match_value(pair, ts->name))
                return false;
        }
    }

    if (match->labels != NULL) {
        for (size_t i = 0; i < match->labels->num; i++) {
            metric_match_pair_t *pair = match->labels->ptr[i];
            if (pair == NULL)
                continue;
            label_pair_t *label = label_set_read(ts->labels, pair->name);
            if (!mql_match_value(pair, label != NULL ? label->value : NULL))
                return false;
        }
    }

    return true;
}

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

/* Returns the series that match, without values, sorted by name and labels.
 * If there is no match returns an empty set. */
static mql_timeseries_set_t *mdb_search(mdb_t *mdb, const metric_match_t *match)
{
    metric_id_set_t result = {0};
    mql_timeseries_set_t *set = NULL;

    /* The locks are taken in the same order of mdb_insert_metric, the index
       before the reverse index: in the other order a query and the insert of
       a new series can wait for each other forever. */
    pthread_mutex_lock(&mdb->lock_index);
    pthread_mutex_lock(&mdb->lock_rindex);

    /* The reverse index returns candidates: at least all the series that match */
    int status = rindex_search(&mdb->rindex, &result, match);
    if (status != 0) {
        metric_id_set_destroy(&result);
        pthread_mutex_unlock(&mdb->lock_rindex);
        pthread_mutex_unlock(&mdb->lock_index);
        return NULL;
    }

    set = index_get_series_ids(&mdb->index, &result);

    pthread_mutex_unlock(&mdb->lock_rindex);
    pthread_mutex_unlock(&mdb->lock_index);

    metric_id_set_destroy(&result);

    if (set == NULL)
        return NULL;

    size_t n = 0;
    for (size_t i = 0; i < set->num; i++) {
        mql_timeseries_t *ts = set->ptr[i];
        if ((ts->sid == NULL) || !mdb_match_series(match, ts)) {
            mql_timeseries_free(ts);
            continue;
        }
        set->ptr[n++] = ts;
    }
    set->num = n;

    if (set->num > 1)
        qsort(set->ptr, set->num, sizeof(*set->ptr), mdb_timeseries_cmp);

    return set;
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

    /* the search of the series in the indexes failed */
    *error = EIO;

    mql_timeseries_set_t *set = mdb_search(mdb, match);
    if (set == NULL)
        return NULL;

    *error = ENOMEM;

    pthread_mutex_lock(&mdb->lock_storage);
    for (size_t i = 0; i < set->num; i++) {
        mql_timeseries_t *ts = set->ptr[i];
        if (mql_budget_expired(budget)) {
            pthread_mutex_unlock(&mdb->lock_storage);
            mql_timeseries_set_free(set);
            *error = ETIMEDOUT;
            return NULL;
        }
        if (!mql_budget_charge(budget, rows)) {
            pthread_mutex_unlock(&mdb->lock_storage);
            mql_timeseries_set_free(set);
            return NULL;
        }
        ts->budget = budget;
        ts->charged = rows;
        ts->value = malloc(rows * sizeof(ts->value[0]));
        ts->valid = mql_bitmap_alloc(rows);
        if ((ts->value == NULL) || (ts->valid == NULL)) {
            pthread_mutex_unlock(&mdb->lock_storage);
            mql_timeseries_set_free(set);
            return NULL;
        }
        ts->num = rows;

        for (size_t n = 0; n < rows; n++)
            ts->value[n] = NAN;

        /* A series that cannot be read is not a series without samples: the
           result would be the one of a query with less data. */
        int status = storage_fetch_range(&mdb->storage, cf, cfarg, ts->sid, ts->value,
                                         ts->valid, rows, step, start, range, lookback,
                                         mql_budget_deadline(budget));
        if (status != 0) {
            pthread_mutex_unlock(&mdb->lock_storage);
            mql_timeseries_set_free(set);
            *error = status;
            return NULL;
        }
    }
    pthread_mutex_unlock(&mdb->lock_storage);

    *error = 0;

    return set;
}

mql_timeseries_set_t *mdb_fetch(mdb_t *mdb, mql_cf_e cf, double cfarg, const metric_match_t *match,
                                uint64_t range, uint64_t lookback, uint64_t time, uint64_t step)
{
    return mdb_fetch_range(mdb, NULL, cf, cfarg, match, range, lookback, time, time, step,
                           NULL);
}
