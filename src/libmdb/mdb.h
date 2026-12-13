/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libmetric/metric.h"
#include "libmetric/metric_match.h"
#include "libutils/time.h"
#include "libmdb/metric_id.h"
#include "libmdb/strlist.h"
#include "libmdb/fam_list.h"
#include "libmdb/family.h"
#include "libmdb/series_list.h"
#include "libmdb/values_list.h"
#include "libmql/cfunction.h"
#include "libmql/value.h"
#include "libmql/source.h"

typedef enum {
    MDB_VALUE_TYPE_GAUGE_FLOAT64 = 0,
    MDB_VALUE_TYPE_GAUGE_INT64,
    MDB_VALUE_TYPE_COUNTER_UINT64,
    MDB_VALUE_TYPE_COUNTER_FLOAT64,
    MDB_VALUE_TYPE_BOOL,
    MDB_VALUE_TYPE_INFO,
} mdb_value_type_t;

typedef struct {
    mdb_value_type_t type;
    union {
        double   float64;
        uint64_t uint64;
        int64_t  int64;
        bool     boolean;
    };
} mdb_value_t;

#define MDB_VALUE_GAUGE_FLOAT64(d) \
    (mdb_value_t){.type = MDB_VALUE_TYPE_GAUGE_FLOAT64, .float64 = (d)}
#define MDB_VALUE_GAUGE_INT64(d) \
    (mdb_value_t){.type = MDB_VALUE_TYPE_GAUGE_INT64, .int64 = (d)}
#define MDB_VALUE_COUNTER_UINT64(d) \
    (mdb_value_t){.type = MDB_VALUE_TYPE_COUNTER_UINT64, .uint64 = (d)}
#define MDB_VALUE_COUNTER_FLOAT64(d) \
    (mdb_value_t){.type = MDB_VALUE_TYPE_COUNTER_FLOAT64, .float64 = (d)}
#define MDB_VALUE_BOOL(d) \
    (mdb_value_t){.type = MDB_VALUE_TYPE_BOOL, .boolean = (d)}
#define MDB_VALUE_INFO \
    (mdb_value_t){.type = MDB_VALUE_TYPE_INFO}

/* Default time that a selector without range looks back for the last sample.
 * The last sample before a range is the base of rate, increase, delta, irate,
 * idelta, changes and resets when it is less old than this at the start of
 * their range: one that is exactly the lookback old is not used. */
#define MDB_DEFAULT_LOOKBACK MQL_DEFAULT_LOOKBACK

/* Default maximum time of the evaluation of a query, in milliseconds. */
#define MDB_DEFAULT_QUERY_TIMEOUT MQL_DEFAULT_QUERY_TIMEOUT

typedef struct {
    char *path;
    size_t memory_points; /* points per metric kept in memory, 0 for the default */
    uint64_t lookback;    /* lookback in milliseconds, 0 for the default */
    uint64_t query_timeout; /* maximum time of the evaluation of a query in
                               milliseconds, 0 for the default */
} mdb_config_t;

struct mdb_s;
typedef struct mdb_s mdb_t;

/* The number of points in memory must be set before mdb_init, the lookback
 * and the timeout of the queries can be changed at any time. */
int mdb_config(mdb_t *mdb, mdb_config_t *config);

/* Default lookback of the queries in milliseconds, used by the queries that
 * do not say their own one (see mql_eval). */
uint64_t mdb_get_lookback(mdb_t *mdb);

void mdb_set_lookback(mdb_t *mdb, uint64_t lookback);

/* Maximum time of the evaluation of a query in milliseconds: a query that
 * needs more fails. The memory of a query is limited by its budget of samples
 * (see mql_max_samples), this limits its work. 0 sets the default,
 * MDB_DEFAULT_QUERY_TIMEOUT. A change applies to the queries that start
 * after it. */
uint64_t mdb_get_query_timeout(mdb_t *mdb);

void mdb_set_query_timeout(mdb_t *mdb, uint64_t timeout);

mdb_t *mdb_alloc(void);

void mdb_free(mdb_t *mdb);

int mdb_init(mdb_t *mdb);

int mdb_load_index(mdb_t *mdb);

int mdb_load_data(mdb_t *mdb);

int mdb_replay_journal(mdb_t *mdb);

int mdb_shutdown(mdb_t *mdb);

int mdb_insert_metric_id(mdb_t *mdb, metric_id_t id, uint64_t time, uint64_t interval,
                                     mdb_value_t value);

int mdb_insert_metric(mdb_t *mdb, char *metric, label_set_t *labels,
                                  uint64_t time, uint64_t interval, mdb_value_t value);

int mdb_insert_metric_family(mdb_t *mdb, metric_family_t *fam);

int mdb_delete_metric(mdb_t *mdb, const char *metric, label_set_t *labels);

int mdb_delete_metric_match(mdb_t *mdb, const metric_match_t *match);

mdb_family_metric_list_t *mdb_get_metric_family(mdb_t *mdb); /* match */

strlist_t *mdb_get_metrics(mdb_t *mdb); /* match */

mdb_series_list_t *mdb_get_series(mdb_t *mdb);

strlist_t *mdb_get_metric_label(mdb_t *mdb, char *metric);

strlist_t *mdb_get_metric_label_value(mdb_t *mdb, char *metric, char *label);


/* The database as the source of the series of the queries of the language,
 * see libmql/source.h: mql_eval(mdb_source(mdb), ...). Its lookback and its
 * timeout are the ones of the database when every query starts. It is valid
 * until mdb_free. */
const mql_source_t *mdb_source(mdb_t *mdb);

/* Fetch the series that match, with one value: the result of the consolidation
 * function cf over the points in (time - range, time].
 * cfarg is the parameter of the consolidation functions that need one.
 * With range 0 the range is the step, or the interval of the metric if it
 * is bigger.
 * The last point before the range is the base of some consolidation functions
 * (rate, delta ...) when it is less old than lookback at the start of the
 * range, 0 for no limit.
 * The bitmap "valid" of every series has the values that have a result.
 * A regular expression of the matchers must match all the value: it is
 * compiled with mql_regex_compile, like mql_label_matcher does, and not with
 * REG_NOSUB, that never matches here (see mql_regex_match). */
mql_timeseries_set_t *mdb_fetch(mdb_t *mdb, mql_cf_e cf, double cfarg, const metric_match_t *match,
                                uint64_t range, uint64_t lookback, uint64_t time, uint64_t step);

/* Same as mdb_fetch with one value per step from start to end (both included).
 * If it returns NULL the reason is left in error (if it is not NULL): ERANGE
 * if a series has no range (the range, the step and the interval of the
 * series are 0), ENOMEM if there is no memory or the budget does not have
 * enough samples, ENOTSUP if the storage cannot be read, EIO if the search
 * in the indexes fails, ETIMEDOUT if the deadline passes and EINVAL if the
 * arguments are not valid. A series that cannot be read is an error, it is
 * never returned without samples.
 * The budget has the limits of the query: its samples and its deadline. */
mql_timeseries_set_t *mdb_fetch_range(mdb_t *mdb, struct mql_budget *budget,
                                      mql_cf_e cf, double cfarg,
                                      const metric_match_t *match, uint64_t range,
                                      uint64_t lookback, uint64_t start, uint64_t end,
                                      uint64_t step, int *error);
