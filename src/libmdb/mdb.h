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
    MDB_VALUE_TYPE_INFO,
    MDB_VALUE_TYPE_STATE_SET,
} mdb_value_type_t;

/* A state set is one series: the value of a point is a mask of 64 bits,
 * with a bit for every state of the series that is set if the state is
 * enabled, and the series has the names of its states, in the order of
 * their bits (see mdb_register_state_set). A state set does not have more
 * states than these. */
#define MDB_STATE_SET_MAX 64

typedef struct {
    mdb_value_type_t type;
    union {
        double   float64;
        uint64_t uint64;
        int64_t  int64;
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
#define MDB_VALUE_INFO \
    (mdb_value_t){.type = MDB_VALUE_TYPE_INFO}
#define MDB_VALUE_STATE_SET(d) \
    (mdb_value_t){.type = MDB_VALUE_TYPE_STATE_SET, .uint64 = (d)}

/* Native value of a point: its type is the one of its block, of its series
 * or of its place in a list.
 * MDB_VALUE_TYPE_INFO has no value: it is 1 in uint64 when a block is
 * decoded.
 * MDB_VALUE_TYPE_STATE_SET is the mask of the states in uint64. */
typedef union {
    double   float64;
    uint64_t uint64;
    int64_t  int64;
} mdb_point_value_t;

/* What happened with a point of an insertion. Only the points with
 * MDB_INSERT_OK are stored. */
typedef enum {
    MDB_INSERT_OK = 0,
    MDB_INSERT_FUTURE,     /* its time is after the clock plus the tolerance */
    MDB_INSERT_EXPIRED,    /* its time is of a partition that the retention deleted */
    MDB_INSERT_LATE,       /* its time is before the last point of its series */
    MDB_INSERT_UNKNOWN_ID, /* there is no series with its ID: it was never
                              registered, or it was deleted or purged */
    MDB_INSERT_ERROR,      /* its value is not valid, there is no memory, or
                              the storage in disk cannot be written */
    MDB_INSERT_RETRY,      /* the storage in disk cannot have it now: a flush
                              is running and the WAL is full. Who sends it
                              keeps it and sends it again later. */
} mdb_insert_result_t;

#define MDB_INSERT_RESULTS (MDB_INSERT_RETRY + 1)

/* Default time that a selector without range looks back for the last sample.
 * The last sample before a range is the base of rate, increase, delta, irate,
 * idelta, changes and resets when it is less old than this at the start of
 * their range: one that is exactly the lookback old is not used. */
#define MDB_DEFAULT_LOOKBACK MQL_DEFAULT_LOOKBACK

/* Default maximum time of the evaluation of a query, in milliseconds. */
#define MDB_DEFAULT_QUERY_TIMEOUT MQL_DEFAULT_QUERY_TIMEOUT

/* Milliseconds between two synchronizations of the WAL. */
#define MDB_DEFAULT_WAL_SYNC 1000

/* Milliseconds between two flushes of the memory to the data files, and
 * bytes of the segment of the WAL that start one before. */
#define MDB_DEFAULT_FLUSH_INTERVAL (20 * 60 * 1000)
#define MDB_DEFAULT_WAL_SIZE (UINT64_C(2) << 30)

/* Bytes of the data files that a query can read. */
#define MDB_DEFAULT_QUERY_READ (UINT64_C(1) << 30)

/* Strips of every file of a flush: with more series it writes several
 * files, the chunks, for every partition. */
#define MDB_FLUSH_STRIPS (1 << 20)

/* Milliseconds that the time of a point can be after the clock: with more
 * it is refused, with MDB_INSERT_FUTURE. */
#define MDB_DEFAULT_FUTURE_TOLERANCE (10 * 60 * 1000)

/* The merges of the data files. The files of the flushes of a partition are
 * merged in one when there are MDB_MERGE_FLUSHES of them, and all the files
 * of a partition are merged in one MDB_MERGE_CLOSE milliseconds after its
 * end. The files that are added later to a partition that was merged, with
 * points that came late, are merged with it when they are that many too, or
 * when they have a tenth of its bytes. */
#define MDB_MERGE_FLUSHES 6
#define MDB_MERGE_CLOSE (60 * 60 * 1000)
#define MDB_MERGE_LATE_RATIO 10

/* The reverse index, that finds the series of a selector by the name of the
 * metric and the values of the labels. There are two of them, with the same
 * results:
 *
 *   MDB_INDEX_METRIC  by metric: every metric has its labels, and every
 *                     label of a metric its values (see rindex.h). It is
 *                     the fastest one for the selectors that have the name
 *                     of the metric.
 *   MDB_INDEX_GLOBAL  of all the metrics, with only one level: the labels
 *                     and their values, where the name of the metric is the
 *                     value of the label __name__, like in Prometheus (see
 *                     rindex_global.h). It needs less memory, and it is the
 *                     fastest one for the selectors without name. */
typedef enum {
    MDB_INDEX_METRIC = 0,
    MDB_INDEX_GLOBAL,
} mdb_index_type_t;

/* The name of an index in the configuration, "metric" or "global", and the
 * index of a name: mdb_index_type_parse returns 0, or EINVAL if there is no
 * index with that name. */
const char *mdb_index_type_name(mdb_index_type_t type);

int mdb_index_type_parse(const char *name, mdb_index_type_t *type);

/* Where the points of the series are stored:
 *
 *   MDB_STORAGE_MEMORY  only in memory: nothing is written, and the points
 *                       are lost when the program ends
 *   MDB_STORAGE_DISK    in the files of a directory, path, with the last
 *                       points of every series also in memory
 *
 * MDB_STORAGE_DEFAULT is MDB_STORAGE_DISK if there is a path, and
 * MDB_STORAGE_MEMORY if not.
 *
 * With the storage in disk the series, the families and the points that are
 * inserted are written in the files of the directory: first in its WAL
 * and, every flush_interval, in data files, that the queries read with what
 * is in memory. After mdb_load_index, mdb_load_data and mdb_replay_journal
 * the database has all that it had.
 *
 * The data files of a partition, a day, are merged in bigger ones in the
 * background. The directory grows until the retention deletes its oldest
 * partitions: by time (retention_time), by the bytes of the directory
 * (retention_size) or by the free space of its file system
 * (min_free_space). Without any of them nothing is deleted. A series whose
 * last point is in a partition that was deleted is removed. */
typedef enum {
    MDB_STORAGE_DEFAULT = 0,
    MDB_STORAGE_MEMORY,
    MDB_STORAGE_DISK,
} mdb_storage_t;

/* The name of a storage in the configuration, "memory" or "disk", and the
 * storage of a name: mdb_storage_parse returns 0, or EINVAL if there is no
 * storage with that name. */
const char *mdb_storage_name(mdb_storage_t storage);

int mdb_storage_parse(const char *name, mdb_storage_t *storage);

/* The options of the database. A structure with all its fields set to 0 has
 * the default of every one of them. They can be read from a block of a
 * configuration file with mdb_config_block (see mdb_config.h).
 *
 * What is kept in memory of every series is its last memory_points points
 * and, with memory_duration, its points of that time before its last point:
 * both of them, the points of the one that has more. Only in memory that is
 * all what the database has; in disk it is what is read without the files.
 * The points are freed in blocks of 128: a series has some more of them. */
typedef struct {
    char *path;           /* directory of the database in disk, or NULL */
    mdb_storage_t storage;
    size_t memory_points; /* points per metric kept in memory, 0 for the default */
    uint64_t memory_duration; /* time of every metric kept in memory, in
                                 milliseconds, 0 to only keep memory_points */
    uint64_t wal_sync;    /* with the storage in disk, milliseconds between
                             two synchronizations of the WAL: what is lost
                             of what was inserted if the power is cut. 0 for
                             the default, a second */
    uint64_t wal_size;    /* bytes of the WAL that start a flush before its
                             time. While a flush runs the new points are in
                             another segment, and if it has these bytes too
                             they are refused with MDB_INSERT_RETRY. 0 for
                             the default, 2 GiB */
    uint64_t flush_interval; /* milliseconds between two flushes of the
                             points that are in memory to the data files, 0
                             for the default, 20 minutes */
    uint64_t query_read;  /* bytes of the data files that a query can read,
                             0 for the default, 1 GiB */
    uint64_t lookback;    /* lookback in milliseconds, 0 for the default */
    uint64_t query_timeout; /* maximum time of the evaluation of a query in
                               milliseconds, 0 for the default */
    mdb_index_type_t index; /* the reverse index: MDB_INDEX_METRIC by default */
    /* The storage in disk: what is kept. Whole partitions are deleted, the
     * oldest one first, and never the one of now. */
    uint64_t retention_time; /* milliseconds: the partitions of the days of
                             this time, and one more, are kept, counting
                             only the ones that have data. 0 to keep all */
    uint64_t retention_size; /* bytes that the directory of the database can
                             have, with its WAL and its catalog. 0 for no
                             limit */
    uint64_t min_free_space; /* bytes that its file system has to have free:
                             with less the oldest partition is deleted. 0 to
                             not look at it */
    uint64_t future_tolerance; /* milliseconds that the time of a point can
                             be after the clock, 0 for the default, 10
                             minutes. Only with the storage in disk */
    uint64_t merge_io_limit; /* bytes that a merge reads every second, and it
                             writes about the same ones. 0 for no limit */
    /* The limits of the series: a series that is over them is not added */
    uint64_t max_series;  /* series that the database can have, 0 for no
                             limit */
    size_t max_label_length; /* bytes of a name of metric, of a name of
                             label and of a value of label. 0 for no limit */
} mdb_config_t;

/* The storage that the options ask for, MDB_STORAGE_MEMORY or
 * MDB_STORAGE_DISK: the default one is the one of having a path or not. */
mdb_storage_t mdb_config_storage(const mdb_config_t *config);

struct mdb_s;
typedef struct mdb_s mdb_t;

/* The storage, its path, what is kept in memory and the reverse index must
 * be set before mdb_init: after it they are not changed. The lookback and
 * the timeout of the queries can be changed at any time. The path is
 * copied.
 * Returns 0, or -1 if an argument is NULL, the storage or the index are not
 * valid ones, the storage in disk has no path or there is no memory. */
int mdb_config(mdb_t *mdb, mdb_config_t *config);

/* What the database has, and what it has done: to publish it as metrics.
 * The first fields are what it has now, and they can also decrease. The
 * other ones are counters since mdb_init, that only grow. */
typedef struct {
    uint64_t series;       /* series */
    uint64_t metrics;      /* names of metric */
    uint64_t labels;       /* names of label */
    uint64_t label_values; /* values of the labels: every value of every
                              label. With MDB_INDEX_METRIC a value is counted
                              once in every metric that has it. */
    uint64_t families;     /* families of metrics, with their type and help */
    uint64_t strings;      /* different strings of all the names and values */
    uint64_t index_sets;   /* sets of series of the reverse index */
    uint64_t index_ids;    /* IDs in all of them: the sets are compressed */
    uint64_t blocks;       /* sealed blocks in memory */

    uint64_t series_created;  /* series that were added */
    uint64_t points_inserted; /* points that were stored */
    uint64_t points_rejected[MDB_INSERT_RESULTS]; /* points that were not
                              stored, by their mdb_insert_result_t */
    uint64_t blocks_sealed;   /* heads that were sealed in a block */
    uint64_t blocks_freed;    /* blocks that were freed */
    uint64_t queries;         /* selectors that were read: mdb_fetch_range */
    uint64_t queries_failed;  /* the ones of them that failed */
    uint64_t query_series;    /* series that the queries returned */
    uint64_t query_points;    /* points of those series that were read */

    /* The storage in disk: what it has now */
    uint64_t data_files;      /* data files */
    uint64_t data_bytes;      /* and their bytes */
    uint64_t wal_bytes;       /* bytes of the segment of the WAL that is written */
    /* and what it has done */
    uint64_t wal_syncs;       /* synchronizations of the WAL */
    uint64_t wal_failures;    /* writes and synchronizations of it that failed */
    uint64_t flushes;         /* flushes of the memory to data files */
    uint64_t flush_failures;  /* the ones that failed */
    uint64_t flush_time;      /* milliseconds that all of them took */
    uint64_t flush_strips;    /* strips, one per series and partition, */
    uint64_t flush_points;    /* points */
    uint64_t flush_bytes;     /* and bytes of the files that they wrote */
    uint64_t query_strips;    /* strips of the data files that the queries read */
    uint64_t query_bytes;     /* and their bytes */
    uint64_t query_damaged;   /* strips that were not read: they are damaged */
    /* The life of the series and of the data */
    uint64_t series_removed;  /* series that were removed: the ones that
                                 were deleted and the ones whose points the
                                 retention deleted */
    uint64_t series_rejected; /* series that were not added: they were over
                                 max_series or max_label_length, or they
                                 were state sets with too many states */
    uint64_t series_released; /* times that a series without new points left
                                 the memory of its points */
    uint64_t clock_resets;    /* series that forgot a last point in the
                                 future, after the clock went back */
    uint64_t merges;          /* merges of data files */
    uint64_t merge_failures;  /* the ones that failed */
    uint64_t merge_time;      /* milliseconds that all of them took */
    uint64_t merge_bytes_read;    /* bytes of the strips that they read */
    uint64_t merge_bytes_written; /* and of the files that they wrote */
    uint64_t merge_unknown;   /* strips of series that the catalog does not
                                 have, that the merges kept */
    uint64_t files_set_aside; /* data files that were damaged */
    uint64_t partitions_deleted; /* partitions that the retention deleted */
    uint64_t data_oldest;     /* start of the oldest partition that has data
                                 files, in milliseconds: the time that the
                                 database covers is from it to now. 0 if
                                 there are none. It is not a counter */
    uint64_t retention_floor; /* a point before this time is refused with
                                 MDB_INSERT_EXPIRED, 0 if there is none. It
                                 is not a counter */
} mdb_stats_t;

/* Read the statistics. The counters are atomic: they can be read at any
 * time, also while other threads insert and query, and they are not all of
 * the same instant. Returns 0, or EINVAL if an argument is NULL. */
int mdb_stats(mdb_t *mdb, mdb_stats_t *stats);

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

/* Create the database with the options of mdb_config. Returns 0, or -1 if
 * it fails. With the storage in disk mdb_load_index, mdb_load_data and
 * mdb_replay_journal are called after it, in this order, before a series is
 * registered or a point is inserted: until then they are refused. */
int mdb_init(mdb_t *mdb);

/* With the storage in disk, open the database of the directory, that is
 * created if it does not exist, and read its series and its families: the
 * series have the IDs that they had. Only one process has the database
 * open. Returns 0, or -1 if the database cannot be opened: the reason is
 * logged, nothing of the directory is deleted and the caller can use
 * another database only in memory. With the storage in memory it does
 * nothing. */
int mdb_load_index(mdb_t *mdb);

/* The files of the database are read and written with this implementation
 * of io.h, and not with the files of the system: it is for the tests, and
 * it is set before mdb_load_index. */
struct mdb_io_s;
int mdb_set_io(mdb_t *mdb, struct mdb_io_s *io);

int mdb_load_data(mdb_t *mdb);

/* With the storage in disk, read the WAL: the series and the families that
 * the catalog does not have, and all the points, that are inserted without
 * looking at the rules of the times, because they were accepted. After it a
 * new segment of the WAL is open, the database accepts insertions and a
 * thread synchronizes the WAL every wal_sync. Returns 0, or -1 if the WAL
 * cannot be read or written: the reason is logged. With the storage in
 * memory it does nothing. */
int mdb_replay_journal(mdb_t *mdb);

/* The tickets. With the storage in disk every insertion that writes in the
 * WAL returns a ticket, a number that grows. What was inserted with a
 * ticket is durable, it is there after the power is cut, when mdb_durable
 * returns that ticket or one after it: after the next synchronization of
 * the WAL. With the storage in memory all the tickets are 0. */
uint64_t mdb_durable(mdb_t *mdb);

/* The last ticket that was given: all that was inserted and registered
 * before the call is durable when mdb_durable returns it. */
uint64_t mdb_ticket(mdb_t *mdb);

/* A function that is called after every synchronization of the WAL that
 * makes more tickets durable, with the last one that is: in the thread that
 * synchronizes, or in the one that calls mdb_sync. Its tickets grow. It
 * cannot call mdb_sync nor mdb_on_durable. NULL to not have one. */
typedef void (*mdb_durable_cb_t)(void *data, uint64_t ticket);

int mdb_on_durable(mdb_t *mdb, mdb_durable_cb_t callback, void *data);

/* Synchronize the WAL now, without waiting for the thread. Returns 0, or -1
 * if it fails: after it the insertions are refused. */
int mdb_sync(mdb_t *mdb);

/* The thread that synchronizes the WAL is not started: only mdb_sync and
 * mdb_shutdown do it. It is for the tests, and it is set before
 * mdb_replay_journal. */
void mdb_set_sync_thread(mdb_t *mdb, bool enable);

/* With the storage in disk, write now in data files the points that are
 * only in memory and in the WAL, without waiting for the thread that does
 * it every flush_interval, and delete the WAL that had them. Returns 0, or
 * -1 if it fails: nothing is lost, the points are in memory and in the WAL,
 * and the flush is tried again later. With the storage in memory it does
 * nothing. */
int mdb_flush(mdb_t *mdb);

/* The thread that flushes is not started: only mdb_flush and mdb_shutdown
 * do it. And the number of strips of every file of a flush. They are for
 * the tests, and they are set before mdb_replay_journal. */
void mdb_set_flush_thread(mdb_t *mdb, bool enable);

void mdb_set_flush_strips(mdb_t *mdb, size_t strips);

/* With the storage in disk, do now what the thread of the maintenance does
 * after every flush: the retention, that deletes the partitions that are
 * not kept and removes the series that only had points in them, and the
 * merges of the data files that are due. Returns 0, or -1 if something
 * failed: nothing is lost, and it is tried again later. With the storage in
 * memory it does nothing. */
int mdb_maintain(mdb_t *mdb);

/* The thread of the maintenance is not started: only mdb_maintain does it.
 * And the clock of the database, in milliseconds, that is the one of the
 * system if it is NULL. They are for the tests, and they are set before
 * mdb_replay_journal. */
void mdb_set_maintain_thread(mdb_t *mdb, bool enable);

typedef uint64_t (*mdb_clock_t)(void *data);
void mdb_set_clock(mdb_t *mdb, mdb_clock_t clock, void *data);

/* With the storage in disk, stop its threads and write in the data files
 * all that was inserted: the next start does not have to read the WAL.
 * Returns 0, or -1 if it cannot be written: what was inserted is then in
 * the WAL, if it can be made durable. */
int mdb_shutdown(mdb_t *mdb);

/* The insertion of points.
 *
 * A series is its metric name and its labels. Every series has an ID, an
 * integer of 64 bits that is not 0 and that is never the one of another
 * series, also after the series is deleted.
 *
 * A point is stored if its time is not before the one of the last point of
 * its series: with the same time it replaces it. With the storage in disk
 * it also has to be not after the clock plus future_tolerance, and not
 * before the partitions that the retention keeps. The points that are not
 * stored are counted (see mdb_rejected).
 *
 * If the clock goes back, the last point of a series can be in the future:
 * the series forgets it, when it is in a data file, and it gets the points
 * of the new times. Until a flush writes it, they have MDB_INSERT_RETRY.
 *
 * All these functions can be called from several threads at the same time,
 * also for the same series: every series has its lock, and its points are
 * stored in the order in which the calls take it. The threads that insert
 * in different series do not wait for each other.
 *
 * The times and the intervals are in milliseconds. An interval of 0 does not
 * change the one that the series has. */

/* Find the series with this name and these labels, that are sorted by name
 * like label_set_add leaves them (NULL if it has none), and return its ID.
 * If there is no such series it is added, without points.
 * Returns 0, EINVAL if an argument is not valid, ENOSPC if the series is
 * new and it is over the limits of the database (max_series and
 * max_label_length), or ENOMEM. */
int mdb_register_metric(mdb_t *mdb, const char *metric, const label_set_t *labels,
                                    uint64_t interval, mdb_metric_id_t *id);

/* Find the series of a state set with this name and these labels, without
 * the label of the states, and return its ID. If there is none it is added,
 * and the states that it does not have are added after the ones that it
 * has. bits has room for num numbers: the bit of every state in the mask
 * that is the value of a point of the series, MDB_VALUE_STATE_SET.
 * time is the one of the point that the states are registered for: a state
 * that is added to a series that has other ones has no points before it.
 *
 * In the queries a state set is a series for every one of its states, with
 * the label of the state, that has the name of the metric, and with the
 * values 1, when the state is enabled, or 0. A state has no value before
 * it was added to the series.
 *
 * Returns 0, EINVAL if an argument is not valid, ENOSPC if the series would
 * have more than MDB_STATE_SET_MAX states or it is new and it is over the
 * limits of the database, EEXIST if there is a series with this name and
 * these labels that is not a state set, EIO if the storage in disk cannot
 * be written or ENOMEM. */
int mdb_register_state_set(mdb_t *mdb, const char *metric, const label_set_t *labels,
                           const char *const *states, size_t num, uint64_t interval,
                           uint64_t time, uint8_t *bits, mdb_metric_id_t *id);

/* Insert a point in the series with this ID.
 * Returns 0 if it is stored, ENOENT if there is no series with the ID,
 * ERANGE if the point is not stored because of its time (see
 * mdb_insert_batch to know why), EINVAL if an argument or the type of the
 * value is not valid or ENOMEM.
 * The value of a state set, and only it, is a MDB_VALUE_STATE_SET with the
 * bits of the states that the series has: another one is not stored, it is
 * EINVAL and it is counted as a MDB_INSERT_ERROR. */
int mdb_insert_metric_id(mdb_t *mdb, mdb_metric_id_t id, uint64_t time, uint64_t interval,
                                     mdb_value_t value);

/* Insert n points: the point i is of the series ids[i]. The same series can
 * have several points, that are stored in their order.
 * results has room for n mdb_insert_result_t, one per point, or it is NULL
 * if they are not needed.
 * ticket (can be NULL) is to know when the points are durable: with the
 * storage in disk it is the ticket of the record of the WAL that has the
 * points that are stored, and they are durable when mdb_durable returns it
 * or one after it. It is 0 if no point is stored, and without disk, where
 * nothing is durable.
 * Returns 0 also if some point is not stored: only its result says it.
 * EINVAL if an argument is not valid or ENOMEM if there is no memory for the
 * call: no point is stored then. */
int mdb_insert_batch(mdb_t *mdb, size_t n, const mdb_metric_id_t *ids, const uint64_t *times,
                                 const mdb_value_t *values, uint64_t interval,
                                 uint8_t *results, uint64_t *ticket);

/* A list: series that are always inserted together, with points of the same
 * time, like the ones of a read of a plugin or the ones that a client sends
 * in every message. To insert with a list is the fastest way: the series are
 * not searched in every insertion. */
struct mdb_list_s;
typedef struct mdb_list_s mdb_list_t;

/* Create the list of the n series ids, in this order, with the type of the
 * values of every one of them and the interval of all of them.
 * An ID without series is not an error here: its points have the result
 * MDB_INSERT_UNKNOWN_ID when they are inserted.
 * The list is freed with mdb_list_free before mdb_free.
 * Returns 0, EINVAL if an argument or a type is not valid or ENOMEM. */
int mdb_list_create(mdb_t *mdb, size_t n, const mdb_metric_id_t *ids,
                                const mdb_value_type_t *types, uint64_t interval,
                                mdb_list_t **list);

/* Number of series of the list. */
size_t mdb_list_size(const mdb_list_t *list);

/* Insert a point of this time in every series of the list: values has one
 * value per series, in the order of the list and with the type that the
 * list has for it. results and ticket are the ones of mdb_insert_batch.
 * The same list can be used by several threads at the same time.
 * Returns 0 also if some point is not stored, or EINVAL. */
int mdb_insert_list(mdb_t *mdb, mdb_list_t *list, uint64_t time,
                                const mdb_point_value_t *values, uint8_t *results,
                                uint64_t *ticket);

void mdb_list_free(mdb_t *mdb, mdb_list_t *list);

/* Number of points that were not stored with this result since mdb_init,
 * in all the functions that insert. */
uint64_t mdb_rejected(mdb_t *mdb, mdb_insert_result_t result);

/* Use the locks of the series, or not: it is to measure what they cost (see
 * bench/insert_bench.c), like mdb_codec_int_set_modes. Without them a series can
 * only be used by one thread: it is not for any other use. */
void mdb_set_series_locks(mdb_t *mdb, bool enable);

/* Insert a point in the series with this name and these labels, sorted by
 * name like label_set_add leaves them: the series is added if it is new.
 * Returns 0 if it is stored, ERANGE if it is not because of its time,
 * EINVAL if an argument or the type of the value is not valid or ENOMEM. */
int mdb_insert_metric(mdb_t *mdb, const char *metric, const label_set_t *labels,
                                  uint64_t time, uint64_t interval, mdb_value_t value);

/* Insert the metrics of a family: every one in its series, that are added
 * if they are new. A point that is not stored because of its time is not an
 * error: it is counted (see mdb_rejected) and the other ones are inserted. */
int mdb_insert_metric_family(mdb_t *mdb, metric_family_t *fam);

/* Insert the points of several families together: the ones of a read of a
 * plugin. With the storage in disk they are one record of its WAL, and not
 * one for every family.
 * list (can be NULL) is where the caller keeps the list of the series of
 * the read, that starts as NULL: the points are then a sample of the list,
 * that is what needs less bytes, and the next read with the same series
 * uses it again. If the series are not the same ones the list is freed and
 * another one is created. The caller frees it with mdb_list_free before
 * mdb_free. It is not used with the storage in memory.
 * ticket is the one of mdb_insert_batch.
 * Returns 0, or the first error of a family. */
int mdb_insert_metric_family_array(mdb_t *mdb, metric_family_t **fams, size_t n,
                                   mdb_list_t **list, uint64_t *ticket);

/* The same for who has the families one after another, and does not keep
 * them: the points of the families that are added are inserted together by
 * mdb_family_batch_insert, that is always called, also after an error. The
 * families and their new series are registered when they are added, and
 * with the storage in memory their points are inserted then. */
typedef struct {
    struct mdb_s *mdb;
    size_t num;
    size_t alloc;
    mdb_metric_id_t *ids;
    uint64_t *times;
    uint64_t *intervals;
    mdb_value_t *values;
} mdb_family_batch_t;

void mdb_family_batch_init(mdb_t *mdb, mdb_family_batch_t *batch);

int mdb_family_batch_add(mdb_family_batch_t *batch, metric_family_t *fam);

int mdb_family_batch_insert(mdb_family_batch_t *batch, mdb_list_t **list, uint64_t *ticket);

/* Remove the series with this name and these labels, sorted by name like
 * label_set_add leaves them: no query finds it after this, and its ID is
 * not known anymore (MDB_INSERT_UNKNOWN_ID). If it is registered again it
 * is a new series, with another ID and without the points of this one,
 * that are deleted from the data files by the next merge of every
 * partition, or with the partition by the retention.
 * A state set is removed whole, with the labels of its series: it has no
 * series for a state that can be removed alone.
 * With the storage in disk it waits for a flush that is running.
 * Returns 0, also if there is no such series, or -1 if it cannot be
 * removed: the storage in disk cannot be written. */
int mdb_delete_metric(mdb_t *mdb, const char *metric, label_set_t *labels);

/* The same for all the series that match: a state set that has a state that
 * matches is removed whole. */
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
