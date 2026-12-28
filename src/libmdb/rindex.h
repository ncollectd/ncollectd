/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2026 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libutils/strlist.h"
#include "libmetric/label_set.h"
#include "libmetric/metric_match.h"
#include "libmdb/metric_id.h"
#include "libmdb/metric_id_cset.h"
#include "libmdb/strpool.h"
#include "libmdb/mdb_htable.h"
#include "libmdb/index.h"

/* The nodes of the index are the entries of its tables: the first member is
 * the key of the table, and the table can move them, see mdb_htable.h. A
 * node is not allocated on its own: the one of a value of a label, that is
 * the most common one, has 24 bytes in the table of its label. */

typedef struct {
    mdb_strpool_ref_t *lvalue;
    mdb_metric_id_cset_t ids;
} mdb_rindex_label_value_t;

typedef struct {
    mdb_strpool_ref_t *lname;
    mdb_htable_t values;  /* mdb_rindex_label_value_t */
    mdb_metric_id_cset_t ids;
} mdb_rindex_label_t;

typedef struct {
    mdb_strpool_ref_t *name;
    mdb_htable_t labels; /* mdb_rindex_label_t */
    mdb_metric_id_cset_t ids;
} mdb_rindex_name_t;

/* What a reverse index has: the nodes of its levels, its sets of IDs and
 * the IDs that are in all of them. */
typedef struct {
    uint64_t metrics; /* names of metric */
    uint64_t labels;  /* nodes of a label */
    uint64_t values;  /* nodes of a value of a label */
    uint64_t sets;    /* sets of IDs: one in every node */
    uint64_t ids;     /* IDs in all the sets */
} mdb_rindex_stats_t;

/* The reverse index by metric: the name of the metric, its labels and the
 * values of every label, with the IDs of the series of every one of them.
 * A label, and a value, has a node in every metric that has it: with the
 * name of the metric the sets of its labels are small, and the lists of the
 * labels and of the values of a metric are the nodes of the index. The other
 * reverse index, the one of all the metrics, is in rindex_global.h: the
 * database uses one of them.
 *
 * The sets are compressed (see metric_id_cset.h): a new series has the
 * biggest ID and it is added at the end of its sets.
 *
 * The keys of the tables are the strings of the pool, that are compared
 * with their pointers: the index of the series must have the same pool, to
 * add and to remove the series with the strings that it already has.
 *
 * The index is not thread safe: its user has the lock. It is not saved: it
 * is filled again with the series of the catalog. */
typedef struct {
    mdb_htable_t name_table;   /* mdb_rindex_name_t */
    mdb_strpool_t *strpool;
    mdb_rindex_stats_t stats;
} mdb_rindex_t;

/* Number of different names of label: the same one can be in many metrics. */
size_t mdb_rindex_label_names(mdb_rindex_t *rindex);

int mdb_rindex_init(mdb_rindex_t *rindex, mdb_strpool_t *strpool);

int mdb_rindex_destroy(mdb_rindex_t *rindex);

/* Add a series: its ID is added to the sets of its name, of its labels and
 * of their values. Returns 0, or -1 if there is no memory: the ID can be in
 * some sets then. */
int mdb_rindex_insert(mdb_rindex_t *rindex, mdb_metric_id_t id, const char *metric,
                      const label_set_t *label);

/* The insert with the strings of the pool of the index, as the ones that
 * the index of the series has: they are not searched again. The index takes
 * its own references of them. */
int mdb_rindex_insert_refs(mdb_rindex_t *rindex, mdb_metric_id_t id, mdb_strpool_ref_t *metric,
                           const mdb_strpool_pair_t *labels, size_t labels_num);

/* A state of a series that is a state set, that is in the index: its ID is
 * added to the sets of the label that has the name of the metric, and of
 * the value of that label that is the name of the state. A series is found
 * by any of its states. Returns 0, or -1. */
int mdb_rindex_insert_state(mdb_rindex_t *rindex, mdb_metric_id_t id, mdb_strpool_ref_t *metric,
                            mdb_strpool_ref_t *state);

/* Search the IDs of the series that can match.
 * The result is sorted. The name of the metric, the exact values of the
 * labels and the existence of a label are resolved with the sets of the
 * index, the smallest ones first. The other matchers are not: a regular
 * expression or a negation of a label, and the ones that the series without
 * the label match. exact, if it is not NULL, says if all the matchers were
 * resolved: the result has only the series that match then. If not it is a
 * superset, and the caller must check all the matchers in its series.
 * Returns 0, or ENOMEM. */
int mdb_rindex_search(mdb_rindex_t *rindex, mdb_metric_id_set_t *result,
                      const metric_match_t *match, bool *exact);

/* Remove series: their IDs, that are sorted, are taken out of all the sets
 * that have them, every set once. The values, the labels and the metrics
 * that are left without series are removed.
 * The series have to be in index still: their names, their labels and their
 * states say which sets have them. If one of them is not, or index is NULL or it has
 * another pool of strings, all the sets of the index are looked at. Returns 0, EINVAL or ENOMEM: without
 * memory some of the sets can still have the series, and the removal can be
 * done again. */
int mdb_rindex_remove(mdb_rindex_t *rindex, mdb_index_t *index, const mdb_metric_id_set_t *ids);

/* The IDs of the series of a metric, sorted, in ids: none if there is no
 * such metric. Returns 0, EINVAL or ENOMEM. */
int mdb_rindex_metric_ids(mdb_rindex_t *rindex, const char *metric, mdb_metric_id_set_t *ids);

strlist_t *mdb_rindex_get_metrics(mdb_rindex_t *rindex);

/* The names of the labels of a metric, and the values of one of them, in
 * any order: NULL if there is no such metric, or no such label in it. */
strlist_t *mdb_rindex_get_metric_labels(mdb_rindex_t *rindex, const char *metric);

strlist_t *mdb_rindex_get_metric_label_value(mdb_rindex_t *rindex, const char *metric,
                                             const char *label);
