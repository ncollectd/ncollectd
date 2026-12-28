/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

/* What the files of the database share: mdb.c, with the series and their
 * points in memory, and flush.c, with the files. It is not for the users of
 * the library. */

#include <pthread.h>

#include "libmdb/strpool.h"
#include "libmdb/index.h"
#include "libmdb/rindex.h"
#include "libmdb/rindex_global.h"
#include "libmdb/family.h"
#include "libmdb/storage.h"
#include "libmdb/base.h"
#include "libmdb/wal.h"
#include "libmdb/fileset.h"
#include "libmdb/mdb.h"

/* What the database has done: see mdb_stats_t. All the threads change them
 * with atomic operations, once per call and not once per point. */
typedef struct {
    uint64_t series_created;
    uint64_t points[MDB_INSERT_RESULTS]; /* by their result: the first one,
                                            MDB_INSERT_OK, has the stored ones */
    uint64_t queries;
    uint64_t queries_failed;
    uint64_t query_series;
    uint64_t query_points;
    uint64_t query_strips;       /* strips of the files that the queries read */
    uint64_t query_bytes;        /* and their bytes */
    uint64_t query_damaged;      /* strips that were not read: damaged */
    uint64_t flushes;
    uint64_t flush_failures;
    uint64_t flush_time;         /* milliseconds of all of them */
    uint64_t flush_strips;
    uint64_t flush_points;
    uint64_t flush_bytes;        /* of the files that they wrote */
    uint64_t wal_syncs;
    uint64_t wal_failures;       /* writes and synchronizations that failed */
    uint64_t series_removed;
    uint64_t series_rejected;
    uint64_t series_released;
    uint64_t clock_resets;
    uint64_t merges;
    uint64_t merge_failures;
    uint64_t merge_time;
    uint64_t merge_bytes_read;
    uint64_t merge_bytes_written;
    uint64_t merge_unknown;
    uint64_t files_set_aside;
    uint64_t partitions_deleted;
    mdb_memory_stats_t blocks;
} mdb_counters_t;

static inline void mdb_counter_add(uint64_t *counter, uint64_t num)
{
    if (num > 0)
        __atomic_add_fetch(counter, num, __ATOMIC_RELAXED);
}

static inline uint64_t mdb_counter_get(uint64_t *counter)
{
    return __atomic_load_n(counter, __ATOMIC_RELAXED);
}

/* Who needs more than one lock takes them in this order: the one of the
 * indexes before the ones of the series, and the ones of the series from the
 * smallest ID to the biggest one. The one of the families is not taken with
 * other ones, and the pool of strings has its own one, that is the last one.
 *
 * lock_index is for the index, the reverse index and the series that they
 * have: to add or remove a series it is taken for writing. With it, for
 * reading or for writing, a series that is found in the index is not freed.
 *
 * Every series has its own lock (see mdb_index_metric_t), for its points (the
 * head and the blocks), its references and its mark of purged: the threads
 * that insert in different series never wait for each other, with any IDs.
 * A pointer to a series that is kept without lock_index, like the ones of a
 * list, has a reference, and the mark is checked every time with the lock
 * of the series.
 *
 * With the storage in disk there are more locks, and who needs several of
 * them takes them in this order: the one of the segment, the one of the
 * indexes, the one of the MANIFEST (it is of the base), the ones of the
 * series, the one of the WAL and the one of the catalog (they are theirs).
 *
 * The lock of the segment (segment_gate and segment_lock) is for wal, the
 * segment of the WAL that is written: who writes a record in it takes it
 * for reading, from before it writes the record until what the record says
 * is in memory, and the flush takes it for writing to change the segment.
 * So a segment that is left has nothing that is half done. A lock for
 * reading and writing of the system can let the ones that read go first
 * forever: who wants it, for reading too, takes the gate before, and the
 * flush keeps the gate until it has the lock.
 *
 * wal_lock is taken alone, or before the lock of the segment: it is of the
 * synchronizations of the WAL, that do not run while the segment changes.
 * The tickets of the new segment are not durable before the ones of the
 * segment that is left.
 *
 * flush_lock is of the flush: only one runs, and it is who changes wal. It
 * is taken before all the other ones. Who removes series has it too: the
 * flush writes the blocks of the series without their locks, and they are
 * not freed meanwhile. files_lock is only to take the set of files, or to
 * change it.
 *
 * maintain_lock is of the maintenance, the retention and the merges: only
 * one runs. It is taken before flush_lock, that it only has to delete
 * partitions and to remove their series: a merge runs while the flushes
 * do. */
struct mdb_s {
    mdb_strpool_t *strpool;
    pthread_mutex_t lock_family;
    mdb_family_t family;
    pthread_rwlock_t lock_index;
    mdb_storage_t storage_type;  /* MDB_STORAGE_MEMORY or MDB_STORAGE_DISK */
    char *path;                  /* the directory of the storage in disk */
    mdb_io_t *io;                /* its files: the ones of the system if NULL */
    mdb_base_t *base;            /* the database in disk, when it is open */
    uint64_t id_limit;           /* the first ID that is not reserved in disk */
    mdb_wal_t *wal;              /* the segment of the WAL that is written, when
                                    the WAL is read: all that is inserted and
                                    registered is in it before it is in memory */
    uint64_t wal_sync;           /* milliseconds between its synchronizations */
    bool sync_thread;            /* a thread does them */
    bool sync_running;
    bool sync_stop;
    pthread_t sync_tid;
    pthread_mutex_t sync_lock;   /* of sync_stop */
    pthread_cond_t sync_cond;
    pthread_mutex_t durable_lock; /* of the function of durable, that is called
                                     with it: its tickets grow */
    mdb_durable_cb_t durable_cb;
    void *durable_data;
    uint64_t durable_told;
    mdb_index_type_t index_type; /* the reverse index that is used */
    mdb_rindex_t rindex;
    mdb_rindex_global_t rindex_global;
    mdb_index_t index;
    bool initialized;
    bool series_locks;
    mdb_storage_ctx_t storage;
    /* The storage in disk */
    pthread_mutex_t segment_gate;
    pthread_rwlock_t segment_lock;
    pthread_mutex_t wal_lock;
    uint64_t wal_next;           /* the number of the next segment of the WAL */
    uint64_t wal_size;           /* bytes of a segment that start a flush */
    bool broken;                 /* the WAL could not be written: nothing is
                                    accepted until a flush ends (atomic) */
    uint64_t durable;            /* the last ticket that is durable (atomic) */
    bool data_loaded;
    uint64_t catalog_removals;   /* removals that the catalog has: with more
                                    of them than series it is written again,
                                    without the series that were removed
                                    (atomic) */
    bool catalog_stale;          /* the catalog does not have a series, or a
                                    family, that the WAL has: it is written
                                    again before the WAL is deleted (atomic) */
    pthread_mutex_t files_lock;
    mdb_fileset_t *files;        /* the data files that the queries read */
    uint64_t query_read;         /* bytes of them that a query can read */
    pthread_mutex_t flush_lock;
    uint64_t flush_interval;     /* milliseconds between two flushes */
    size_t flush_strips;         /* strips of every file of a flush */
    bool flushing;               /* a flush is running (atomic) */
    bool flush_thread;           /* a thread does the flushes */
    bool flush_running;
    bool flush_stop;
    bool flush_wanted;           /* a flush was asked for */
    pthread_t flush_tid;
    pthread_mutex_t flush_wait;  /* of flush_stop and flush_wanted */
    pthread_cond_t flush_cond;
    /* The clock: the one of the system if it is NULL */
    mdb_clock_t clock;
    void *clock_data;
    uint64_t future_tolerance;   /* milliseconds */
    /* The retention and the merges */
    uint64_t retention_time;
    uint64_t retention_size;
    uint64_t min_free_space;
    uint64_t merge_io_limit;
    uint64_t retention_floor;    /* a point before it is refused (atomic) */
    uint64_t purged_floor;       /* the floor of the last time that the series
                                    without points after it were removed */
    uint64_t data_oldest;        /* start of the oldest partition (atomic) */
    mdb_metric_id_set_t removed; /* series that were deleted and can have
                                    strips in the data files, with the lock
                                    of the indexes: a merge does not write
                                    them */
    uint64_t max_series;
    size_t max_label_length;
    pthread_mutex_t maintain_lock;
    bool maintain_thread;        /* a thread does the maintenance */
    bool maintain_running;
    bool maintain_stop;          /* it is also read by a merge (atomic) */
    bool maintain_wanted;
    unsigned int maintain_warned; /* what the retention said the last time */
    bool maintain_stale;         /* a directory of a partition that was
                                    deleted is still there */
    pthread_t maintain_tid;
    pthread_mutex_t maintain_wait; /* of maintain_stop and maintain_wanted */
    pthread_cond_t maintain_cond;
    /* The counters are written by all the threads that insert: they are
     * not in the cache line of the fields before them, that those threads
     * only read. */
    char pad[64];
    mdb_counters_t counters;
    uint64_t lookback;
    uint64_t query_timeout;
    mql_source_t source;
};

static inline bool mdb_value_type_valid(int type)
{
    return (type >= MDB_VALUE_TYPE_GAUGE_FLOAT64) && (type <= MDB_VALUE_TYPE_STATE_SET);
}

static inline void mdb_series_lock(mdb_t *mdb, mdb_index_metric_t *m)
{
    if (mdb->series_locks)
        pthread_mutex_lock(&m->lock);
}

static inline void mdb_series_unlock(mdb_t *mdb, mdb_index_metric_t *m)
{
    if (mdb->series_locks)
        pthread_mutex_unlock(&m->lock);
}


static inline bool mdb_is_disk(const mdb_t *mdb)
{
    return mdb->storage_type == MDB_STORAGE_DISK;
}

/* The lock of the segment, for who writes in the WAL: it is not taken
 * twice by a thread, that would wait for a flush that waits for it. */
static inline void mdb_segment_rdlock(mdb_t *mdb)
{
    if (!mdb_is_disk(mdb))
        return;

    pthread_mutex_lock(&mdb->segment_gate);
    pthread_rwlock_rdlock(&mdb->segment_lock);
    pthread_mutex_unlock(&mdb->segment_gate);
}

static inline void mdb_segment_wrlock(mdb_t *mdb)
{
    pthread_mutex_lock(&mdb->segment_gate);
    pthread_rwlock_wrlock(&mdb->segment_lock);
    pthread_mutex_unlock(&mdb->segment_gate);
}

static inline void mdb_segment_unlock(mdb_t *mdb)
{
    if (mdb_is_disk(mdb))
        pthread_rwlock_unlock(&mdb->segment_lock);
}

/* A write or a synchronization of the WAL failed: nothing more is accepted
 * until a flush writes what the memory has in a file and starts another
 * segment. The flush is asked for. */
void mdb_wal_write_failed(mdb_t *mdb);

/* What the storage in disk says of an insertion, with the lock of the
 * segment: MDB_INSERT_OK if its points can be written in the WAL. If not,
 * MDB_INSERT_ERROR, when the WAL was not read yet or it has failed, or
 * MDB_INSERT_RETRY: a flush is running and the new segment has all the
 * bytes that a segment can have, so the memory would grow without limit. */
static inline mdb_insert_result_t mdb_wal_state(mdb_t *mdb)
{
    if ((mdb->wal == NULL) || __atomic_load_n(&mdb->broken, __ATOMIC_RELAXED))
        return MDB_INSERT_ERROR;

    if (__atomic_load_n(&mdb->flushing, __ATOMIC_RELAXED) &&
        (mdb_wal_size(mdb->wal) >= mdb->wal_size))
        return MDB_INSERT_RETRY;

    return MDB_INSERT_OK;
}

/* Write the catalog again with what the database has in memory, with the
 * lock of the indexes (mdb.c). */
int mdb_catalog_rewrite(mdb_t *mdb);

/* The flush (flush.c). */

/* Write in data files the points that are only in memory and in the WAL,
 * and leave the segments of the WAL that had them. Returns 0, or an errno:
 * nothing is lost then, the points are in memory and in the WAL. */
int mdb_flush_run(mdb_t *mdb);

/* Ask the thread of the flushes for one, without waiting for it. */
void mdb_flush_request(mdb_t *mdb);

int mdb_flush_thread_start(mdb_t *mdb);

void mdb_flush_thread_stop(mdb_t *mdb);

/* The set of data files of the database, with a reference: it is released
 * with mdb_fileset_unref. NULL if it has none. */
mdb_fileset_t *mdb_files_get(mdb_t *mdb);

/* The files of the database: the ones of the system, or the ones of
 * mdb_set_io. */
static inline mdb_io_t *mdb_io(mdb_t *mdb)
{
    return mdb->io != NULL ? mdb->io : mdb_io_posix();
}

/* The time of the clock of the database, in milliseconds. */
uint64_t mdb_now(mdb_t *mdb);

/* Remove series, with flush_lock: they are written as removed in the WAL
 * and in the catalog, taken out of the indexes, and their names, their
 * labels and their points are freed. ids is sorted; the IDs without series
 * are not an error. With track they are remembered until the data files do
 * not have their strips: the merges do not write them. removed, if it is
 * not NULL, is the number of series that were removed. Returns 0, or an
 * errno if the storage in disk cannot be written: the series that are
 * after the one that failed are not removed. (mdb.c) */
int mdb_series_remove(mdb_t *mdb, const mdb_metric_id_set_t *ids, bool track, uint64_t *removed);

/* The maintenance (maintain.c). */

/* The retention and the merges that are due. Returns 0, or an errno. */
int mdb_maintain_run(mdb_t *mdb);

/* Ask the thread of the maintenance for a run, without waiting for it. */
void mdb_maintain_request(mdb_t *mdb);

int mdb_maintain_thread_start(mdb_t *mdb);

void mdb_maintain_thread_stop(mdb_t *mdb);

/* The IDs of the series of a metric, sorted, with the reverse index that
 * the database uses: with the lock of the indexes. Returns 0, or ENOMEM. */
int mdb_reverse_metric_ids(mdb_t *mdb, const char *metric, mdb_metric_id_set_t *ids);
