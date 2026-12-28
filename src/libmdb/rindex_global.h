/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2026 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libutils/htable.h"
#include "libutils/strlist.h"
#include "libmetric/label_set.h"
#include "libmetric/metric_match.h"
#include "libmdb/metric_id.h"
#include "libmdb/metric_id_cset.h"
#include "libmdb/strpool.h"
#include "libmdb/index.h"
#include "libmdb/rindex.h"

/* The label that has the name of the metric, like in Prometheus. */
#define RINDEX_GLOBAL_NAME "__name__"

typedef struct {
    mdb_strpool_ref_t *lvalue;
    mdb_metric_id_cset_t ids;
} mdb_rindex_global_value_t;

typedef struct {
    mdb_strpool_ref_t *lname;
    htable_t values;  /* mdb_rindex_global_value_t */
    mdb_metric_id_cset_t ids;
    bool states;      /* it is the label of the states of a state set: a
                         series has several values of it */
} mdb_rindex_global_label_t;

/* The reverse index of all the metrics, with only one level: the labels and
 * the values of every label, with the IDs of the series of every one of
 * them. The name of the metric is the value of the label __name__, like in
 * Prometheus: there is no level of the metrics, and a label, and a value,
 * has one node for all the metrics that have it. The other reverse index,
 * the one by metric, is in rindex.h: the database uses one of them.
 *
 * There are three kinds of sets of IDs:
 *
 *   the name of a metric    "system_load_1m"       the series of the metric
 *   the name of a label     "hostname"             the series that have it
 *   a label and a value     hostname="srv00001"    the series with that value
 *
 * The label __name__ does not have the set of the series that have it: they
 * are all the series. The sets are compressed (see metric_id_cset.h): a new
 * series has the biggest ID and it is added at the end of its sets.
 *
 * The index is not thread safe: its user has the lock. It is not saved: it
 * is filled again with the series of the catalog. */
typedef struct {
    htable_t label_table; /* mdb_rindex_global_label_t */
    mdb_rindex_global_label_t *name; /* the label __name__ */
    mdb_strpool_t *strpool;
    mdb_rindex_stats_t stats;
} mdb_rindex_global_t;

int mdb_rindex_global_init(mdb_rindex_global_t *rindex, mdb_strpool_t *strpool);

int mdb_rindex_global_destroy(mdb_rindex_global_t *rindex);

/* Add a series: its ID is added to the sets of its name and of its labels.
 * A label of the series with the name __name__ is not added: the name of
 * the metric is the only value of that label. Returns 0, or -1 if there is
 * no memory: the ID can be in some sets then. */
int mdb_rindex_global_insert(mdb_rindex_global_t *rindex, mdb_metric_id_t id, const char *metric,
                  const label_set_t *label);

/* The IDs of the series that match, sorted: all of them, and only them. The
 * caller does not check the matchers again. The series are in index.
 *
 * A label that a series does not have is the same as a label with an empty
 * value. Every matcher is resolved by what costs less:
 *
 * - The matchers that the series without the label do not match are sets of
 *   series. An exact name of metric, an exact value of a label and a label
 *   that the series must have are one set. A list of names or of values,
 *   and a regular expression, are the sets of all the names or values that
 *   match: the regular expression is evaluated once for every value of the
 *   label. The sets are intersected, the smallest ones first. A matcher of
 *   several sets is only resolved like this when their union has less IDs
 *   than the candidates that there are without it.
 * - The matchers that the series without the label match (!=, !~, the empty
 *   value) remove from the result the series of the values that do not
 *   match, when their sets have less IDs than the result.
 * - The rest are checked in the series of the result, with the value that
 *   every one has: the matcher is evaluated once for every different value
 *   of them, and not once for every series.
 *
 * A matcher of a label with the name __name__ is checked in the labels of
 * the series: the names of the metrics are the other matchers, the ones of
 * match->name. Returns 0, or ENOMEM. */
/* A state of a series that is a state set, that is in the index: its ID is
 * added to the sets of the label that has the name of the metric, and of
 * the value of that label that is the name of the state. A series is found
 * by any of its states: a matcher of that label that is not resolved with
 * the sets is checked in all the states of the series, and the series
 * matches if one of them does. Returns 0, or -1. */
int mdb_rindex_global_insert_state(mdb_rindex_global_t *rindex, mdb_metric_id_t id,
                                   const char *metric, const char *state);

int mdb_rindex_global_search(mdb_rindex_global_t *rindex, mdb_index_t *index,
                             mdb_metric_id_set_t *result, const metric_match_t *match);

/* Remove series: their IDs, that are sorted, are taken out of all the sets
 * that have them, every set in one pass, so the cost of many series is not
 * the one of every one of them. The values and the labels that are left
 * without series are removed.
 * The series have to be in index still: their names and their labels say
 * which sets have them. If one of them is not, or index is NULL, all the
 * sets of the index are looked at. Returns 0, EINVAL or ENOMEM: without
 * memory some of the sets can still have the series, and the removal can be
 * done again. */
int mdb_rindex_global_remove(mdb_rindex_global_t *rindex, mdb_index_t *index,
                             const mdb_metric_id_set_t *ids);

/* The IDs of the series of a metric, sorted, in ids: none if there is no
 * such metric. Returns 0, EINVAL or ENOMEM. */
int mdb_rindex_global_metric_ids(mdb_rindex_global_t *rindex, const char *metric,
                                 mdb_metric_id_set_t *ids);

/* The names of the metrics: the values of the label __name__. */
strlist_t *mdb_rindex_global_get_metrics(mdb_rindex_global_t *rindex);

/* The names of the labels that the series of a metric have, sorted. The
 * labels are of all the metrics: the ones of a metric are searched in its
 * series, that are in index. NULL if there is no such metric. */
strlist_t *mdb_rindex_global_get_metric_labels(mdb_rindex_global_t *rindex, mdb_index_t *index,
                                               const char *metric);

/* The values that a label has in the series of a metric, sorted. NULL if
 * there is no such metric, or if no series of the metric has the label. */
strlist_t *mdb_rindex_global_get_metric_label_value(mdb_rindex_global_t *rindex, mdb_index_t *index,
                                         const char *metric, const char *label);
