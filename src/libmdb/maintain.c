// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* The maintenance of a database with the storage in disk: the retention,
 * that deletes the partitions that are not kept and removes the series that
 * only had points in them, and the merges of the data files. */

#include "ncollectd.h"
#include "log.h"

#include <errno.h>
#include <pthread.h>

#include "libutils/time.h"
#include "libmdb/mdb_priv.h"
#include "libmdb/merge.h"
#include "libmdb/retention.h"

/* Series that are looked at with the lock of the indexes taken once */
#define MAINTAIN_GROUP 256

/* Partitions that are left for another run: they have no room for a merge */
#define MAINTAIN_SKIP 16

/* What the retention warns of: it is said when it changes */
#define MAINTAIN_WARN_OVER 1
#define MAINTAIN_WARN_LOW 2
#define MAINTAIN_WARN_FUTURE 4

typedef struct {
    mdb_t *mdb;
    mdb_io_t *io;
    const char *path;
    const uint8_t *uuid;
    uint64_t now;
    uint64_t partition; /* milliseconds */
    uint32_t skip[MAINTAIN_SKIP];
    size_t skip_num;
} maintain_t;

/* The bytes of the files of a directory of the database. */
static uint64_t maintain_dir_bytes(const maintain_t *mt, const char *name)
{
    mdb_io_list_t list = {0};
    char dir[4096];
    uint64_t bytes = 0;

    snprintf(dir, sizeof(dir), "%s/%s", mt->path, name);
    if (mdb_io_list(mt->io, dir, &list) == 0) {
        for (size_t i = 0; i < list.num; i++) {
            char path[4096];
            mdb_io_file_t *file = NULL;
            uint64_t size = 0;

            if (list.entries[i].dir)
                continue;

            int len = snprintf(path, sizeof(path), "%s/%s", dir, list.entries[i].name);
            if ((len < 0) || ((size_t)len >= sizeof(path)))
                continue;

            if (mdb_io_open(mt->io, path, 0, &file) != 0)
                continue;
            if (mdb_io_size(file, &size) == 0)
                bytes += size;
            mdb_io_close(file);
        }
    }
    mdb_io_list_free(&list);

    return bytes;
}

/* The files that the queries read are the ones of the set without some of
 * them, that are deleted when nobody reads them, and with others. */
static int maintain_files_replace(mdb_t *mdb, const mdb_manifest_data_t *remove, size_t remove_num,
                                  mdb_fileset_file_t *const *add, size_t add_num, bool doom)
{
    pthread_mutex_lock(&mdb->files_lock);
    mdb_fileset_t *set = mdb_fileset_replace(mdb->files, remove, remove_num, add, add_num, doom);
    mdb_fileset_t *old = mdb->files;
    if (set != NULL) {
        mdb->files = set;
        __atomic_store_n(&mdb->data_oldest, set->num > 0 ? set->files[0]->start : 0,
                         __ATOMIC_RELAXED);
    }
    pthread_mutex_unlock(&mdb->files_lock);

    if (set == NULL)
        return ENOMEM;

    mdb_fileset_unref(old);

    return 0;
}

/* Delete the partitions that start before a time: the MANIFEST does not
 * have their files, the queries do not read them, and they are deleted
 * when the last query that reads them ends. With the lock of the flush: no
 * flush is writing a file in their directories. */
static int maintain_expire(maintain_t *mt, const mdb_manifest_t *manifest, uint64_t before,
                           size_t parts)
{
    mdb_t *mdb = mt->mdb;
    size_t num = 0;

    while ((num < manifest->data_num) &&
           (mdb_manifest_partition_start(manifest->data[num].partition) < before))
        num++;

    if (num == 0)
        return 0;

    bool unknown = false;
    int status = mdb_base_replace(mdb->base, manifest->data, num, NULL, 0, &unknown);
    if (status != 0) {
        ERROR("The partitions of the database in '%s' that are not kept cannot be deleted: "
              "%s.", mdb->path, strerror(status));
        return status;
    }

    status = maintain_files_replace(mdb, manifest->data, num, NULL, 0, true);
    if (status != 0)
        return status;

    /* their directories have nothing, if no query is reading a file */
    mdb->maintain_stale = true;

    mdb_counter_add(&mdb->counters.partitions_deleted, parts);

    return 0;
}

/* Delete the directories of the partitions that the MANIFEST does not have,
 * when they have nothing: the ones that the retention deleted. A file that
 * a query is reading is deleted when it ends, and its directory after it.
 * With the lock of the flush: a flush creates the directory of a partition
 * before the MANIFEST has its file. */
static void maintain_directories(maintain_t *mt)
{
    mdb_t *mdb = mt->mdb;
    mdb_manifest_t manifest = {0};
    mdb_io_list_t list = {0};
    char data[4096];
    bool removed = false;
    bool left = false;

    snprintf(data, sizeof(data), "%s/data", mt->path);

    if ((mdb_base_manifest(mdb->base, &manifest) == 0) &&
        (mdb_io_list(mt->io, data, &list) == 0)) {
        for (size_t i = 0; i < list.num; i++) {
            if (!list.entries[i].dir)
                continue;

            uint32_t day = (uint32_t)strtoul(list.entries[i].name, NULL, 10);
            bool used = false;
            for (size_t f = 0; !used && (f < manifest.data_num); f++)
                used = manifest.data[f].partition == day;
            if (used)
                continue;

            char dir[4096];
            int len = snprintf(dir, sizeof(dir), "%s/%s", data, list.entries[i].name);
            if ((len > 0) && ((size_t)len < sizeof(dir)) && (mdb_io_rmdir(mt->io, dir) == 0))
                removed = true;
            else
                left = true;
        }
    }

    if (removed)
        mdb_io_sync_dir(mt->io, data);

    mdb->maintain_stale = left;

    mdb_io_list_free(&list);
    mdb_manifest_reset(&manifest);
}

/* Remove the series that only had points before a time, the ones of the
 * partitions that were deleted: the last point of the series is before it,
 * or it never had one and it was added before it. The other ones free the
 * blocks that they have in memory with points of those partitions. With the
 * lock of the flush. The series are walked metric by metric, as the flush does. */
static int maintain_purge(maintain_t *mt, uint64_t floor, uint64_t *removed)
{
    mdb_t *mdb = mt->mdb;
    mdb_metric_id_set_t ids = {0};
    mdb_metric_id_set_t gone = {0};
    bool more = true;
    int status = 0;

    for (uint32_t metric = 1; (status == 0) && more; metric++) {
        pthread_rwlock_rdlock(&mdb->lock_index);
        more = metric < mdb->index.names_num;
        mdb_metric_id_set_reset(&ids);
        mdb_index_name_t *name = mdb_index_name_number(&mdb->index, metric);
        if (name != NULL)
            status = mdb_reverse_metric_ids(mdb, name->name->str, &ids);
        pthread_rwlock_unlock(&mdb->lock_index);

        for (size_t pos = 0; (status == 0) && (pos < ids.num); pos += MAINTAIN_GROUP) {
            size_t group = MIN((size_t)MAINTAIN_GROUP, (size_t)ids.num - pos);

            pthread_rwlock_rdlock(&mdb->lock_index);

            for (size_t i = 0; (status == 0) && (i < group); i++) {
                mdb_index_metric_t *m = mdb_index_find_id(&mdb->index, ids.ptr[pos + i]);
                if ((m == NULL) || (m->sid.entry == NULL))
                    continue;

                mdb_memory_entry_t *entry = m->sid.entry;
                bool expired = false;

                mdb_series_lock(mdb, m);
                if ((entry->flags & MEMORY_HAS_LAST) != 0)
                    expired = entry->last_time < floor;
                else if ((entry->flags & MEMORY_FORGOT) == 0)
                    expired = (((uint64_t)m->created * 1000) < floor) &&
                              (mdb_memory_entry_points(entry) == 0);
                /* The points of the partitions that were deleted are not in
                 * the files: the ones that the memory has of them are not
                 * read either */
                if (!expired)
                    mdb_memory_entry_expire(&mdb->storage.mem, entry, floor);
                mdb_series_unlock(mdb, m);

                if (expired)
                    status = mdb_metric_id_set_append(&gone, m->id);
            }

            pthread_rwlock_unlock(&mdb->lock_index);
        }
    }

    /* all of them at once: every set of the reverse index is changed once */
    if ((status == 0) && (gone.num > 0)) {
        mdb_metric_id_set_sort(&gone);
        status = mdb_series_remove(mdb, &gone, false, removed);
    }

    mdb_metric_id_set_destroy(&ids);
    mdb_metric_id_set_destroy(&gone);

    return status;
}

/* The retention: the partitions that are not kept are deleted, with the
 * series that only had points in them. */
static int maintain_retention(maintain_t *mt)
{
    mdb_t *mdb = mt->mdb;
    mdb_manifest_t manifest = {0};

    int status = mdb_base_manifest(mdb->base, &manifest);
    if (status != 0)
        return status;

    /* the partitions that have files, with the bytes of all of them */
    mdb_retention_part_t *parts = calloc(manifest.data_num > 0 ? manifest.data_num : 1,
                                         sizeof(*parts));
    if (parts == NULL) {
        mdb_manifest_reset(&manifest);
        return ENOMEM;
    }

    size_t num = 0;
    for (size_t i = 0; i < manifest.data_num; i++) {
        uint64_t start = mdb_manifest_partition_start(manifest.data[i].partition);
        if ((num == 0) || (parts[num - 1].start != start))
            parts[num++] = (mdb_retention_part_t){.start = start};
        parts[num - 1].bytes += manifest.data[i].size;
    }

    bool enabled = (mdb->retention_time > 0) || (mdb->retention_size > 0) ||
                   (mdb->min_free_space > 0);

    mdb_retention_params_t params = {.partition = manifest.partition, .now = mt->now,
                                     .tolerance = mdb->future_tolerance,
                                     .keep = mdb_retention_keep(mdb->retention_time,
                                                                manifest.partition),
                                     .max_bytes = mdb->retention_size,
                                     .min_free = mdb->min_free_space};
    mdb_retention_plan_t plan = {0};

    if (enabled) {
        if (params.max_bytes > 0)
            params.other_bytes = maintain_dir_bytes(mt, "wal") + maintain_dir_bytes(mt, "catalog");
        /* if it is not known, the file system is not looked at */
        if ((params.min_free > 0) &&
            (mdb_io_free_space(mt->io, mt->path, &params.free_bytes) != 0))
            params.min_free = 0;

        status = mdb_retention_plan(&params, parts, num, &plan);
    }

    uint64_t floor = __atomic_load_n(&mdb->retention_floor, __ATOMIC_RELAXED);
    if (plan.floor > floor)
        floor = plan.floor;

    if ((status == 0) && ((plan.expired > 0) || (floor > mdb->purged_floor) ||
                          mdb->maintain_stale)) {
        uint64_t removed = 0;

        /* No flush runs: it would write blocks of the series that are
         * removed, and files in the directories that are deleted. The
         * points of the partitions that are deleted are refused before
         * their series are removed. */
        pthread_mutex_lock(&mdb->flush_lock);

        __atomic_store_n(&mdb->retention_floor, floor, __ATOMIC_RELAXED);

        if (plan.expired > 0)
            status = maintain_expire(mt, &manifest, parts[plan.expired - 1].start + 1,
                                     plan.expired);

        if ((status == 0) && (floor > mdb->purged_floor)) {
            status = maintain_purge(mt, floor, &removed);
            if (status == 0)
                mdb->purged_floor = floor;
        }

        if (mdb->maintain_stale)
            maintain_directories(mt);

        pthread_mutex_unlock(&mdb->flush_lock);

        if ((status == 0) && ((plan.expired > 0) || (removed > 0)))
            INFO("The retention of the database in '%s' deleted %zu partitions, with %" PRIu64
                 " bytes, and removed %" PRIu64 " series.", mdb->path, plan.expired, plan.bytes,
                 removed);
    }

    /* what it cannot do is said once, until it changes */
    unsigned int warned = (plan.over ? MAINTAIN_WARN_OVER : 0) |
                          (plan.low ? MAINTAIN_WARN_LOW : 0) |
                          (plan.future > 0 ? MAINTAIN_WARN_FUTURE : 0);
    unsigned int news = warned & ~mdb->maintain_warned;
    mdb->maintain_warned = warned;

    if ((news & MAINTAIN_WARN_OVER) != 0)
        WARNING("The database in '%s' has more bytes than its limit, %" PRIu64 ", and no "
                "partition that can be deleted: the one of today is kept.", mdb->path,
                mdb->retention_size);
    if ((news & MAINTAIN_WARN_LOW) != 0)
        WARNING("The file system of the database in '%s' has less than %" PRIu64 " bytes free, "
                "and the database has no partition that can be deleted.", mdb->path,
                mdb->min_free_space);
    if ((news & MAINTAIN_WARN_FUTURE) != 0)
        WARNING("The database in '%s' has %zu partitions that start after now: they are not "
                "deleted. The clock was ahead when their points came, or it is behind now.",
                mdb->path, plan.future);

    free(parts);
    mdb_manifest_reset(&manifest);

    return status;
}

/* A merge that is due: files of a partition that are together in the set,
 * and the level of the file that they are merged in. */
typedef struct {
    size_t first;
    size_t num;
    uint8_t level;
} maintain_job_t;

/* Number of flushes of some files: the ones of a flush have its sequence. */
static size_t maintain_flushes(mdb_fileset_file_t *const *files, size_t num)
{
    size_t flushes = 0;

    for (size_t i = 0; i < num; i++) {
        if ((i == 0) || (files[i]->data.seq_max != files[i - 1]->data.seq_max) ||
            (files[i]->data.seq_min != files[i - 1]->data.seq_min))
            flushes++;
    }

    return flushes;
}

/* The next merge that is due, the one of the oldest partition:
 *
 * - In a partition that ended, all its files in one of level 2: when it has
 *   none of that level, and after it when the files that were added to it,
 *   with points that came late, are enough.
 * - In the other ones, the last files of the flushes in one of level 1,
 *   when they are enough.
 */
static bool maintain_next(const maintain_t *mt, const mdb_fileset_t *set, maintain_job_t *job)
{
    size_t first = 0;

    while (first < set->num) {
        size_t end = first + 1;
        while ((end < set->num) && (set->files[end]->start == set->files[first]->start))
            end++;

        mdb_fileset_file_t *const *files = &set->files[first];
        size_t num = end - first;
        uint32_t day = files[0]->data.partition;

        bool skip = false;
        for (size_t i = 0; i < mt->skip_num; i++)
            skip |= mt->skip[i] == day;

        bool closed = (mt->now >= files[0]->end) &&
                      ((mt->now - files[0]->end) >= MDB_MERGE_CLOSE);

        if (!skip && closed) {
            /* the files of level 2 are the first ones: the other ones were
             * written after them */
            size_t merged = 0;
            uint64_t merged_bytes = 0;
            uint64_t other_bytes = 0;
            for (size_t i = 0; i < num; i++) {
                if (files[i]->data.level == 2) {
                    merged++;
                    merged_bytes += files[i]->data.size;
                } else {
                    other_bytes += files[i]->data.size;
                }
            }

            size_t others = num - merged;
            bool due = (merged == 0) ||
                       ((others > 0) &&
                        ((maintain_flushes(files + merged, others) >= MDB_MERGE_FLUSHES) ||
                         ((merged_bytes / MDB_MERGE_LATE_RATIO) <= other_bytes)));

            if ((others > 0) && due) {
                *job = (maintain_job_t){.first = first, .num = num, .level = 2};
                return true;
            }
        } else if (!skip) {
            size_t run = num;
            while ((run > 0) && (files[run - 1]->data.level == 0))
                run--;

            if (maintain_flushes(files + run, num - run) >= MDB_MERGE_FLUSHES) {
                *job = (maintain_job_t){.first = first + run, .num = num - run, .level = 1};
                return true;
            }
        }

        first = end;
    }

    return false;
}

/* What a merge does with the strips of a series: the ones of a series that
 * was deleted are not written. */
static mdb_merge_series_t maintain_series(void *ctx, uint64_t id)
{
    mdb_t *mdb = ctx;
    mdb_merge_series_t what = MERGE_SERIES_KEEP;

    pthread_rwlock_rdlock(&mdb->lock_index);
    if (mdb_index_find_id(&mdb->index, id) == NULL)
        what = mdb_metric_id_set_search(&mdb->removed, id) ? MERGE_SERIES_REMOVED
                                                       : MERGE_SERIES_UNKNOWN;
    pthread_rwlock_unlock(&mdb->lock_index);

    return what;
}

/* Do a merge: the files of the set that the job says are written as one,
 * the MANIFEST has it and not them, and the queries read it. Returns 0,
 * EAGAIN if a file was damaged and it was set aside, ENOSPC if there is no
 * room for the merge, or another errno. */
static int maintain_merge(maintain_t *mt, const mdb_fileset_t *set, const maintain_job_t *job)
{
    mdb_t *mdb = mt->mdb;
    mdb_fileset_file_t *const *inputs = &set->files[job->first];
    uint32_t day = inputs[0]->data.partition;

    uint64_t bytes = 0;
    for (size_t i = 0; i < job->num; i++)
        bytes += inputs[i]->data.size;

    /* The files that are merged are there until it ends, and what is
     * written has not more bytes than them */
    uint64_t free_bytes = 0;
    if ((mdb_io_free_space(mt->io, mt->path, &free_bytes) == 0) &&
        ((free_bytes < bytes) || ((free_bytes - bytes) < mdb->min_free_space))) {
        WARNING("The data files of the partition %08" PRIu32 " of the database in '%s' are "
                "not merged: there is no room for %" PRIu64 " bytes more. They are read as "
                "they are.", day, mdb->path, bytes);
        return ENOSPC;
    }

    mdb_merge_params_t params = {.io = mt->io, .dir = mt->path, .uuid = mt->uuid,
                                 .level = job->level, .now = mt->now,
                                 .chunk_strips = mdb->flush_strips, .series = maintain_series,
                                 .ctx = mdb, .io_limit = mdb->merge_io_limit,
                                 .stop = &mdb->maintain_stop};
    mdb_merge_result_t merged;
    cdtime_t started = cdtime();

    int status = mdb_merge_files(&params, inputs, job->num, &merged);

    if (status == EBADMSG) {
        /* It is not deleted: it is set aside, and the other ones are merged
         * without it the next time */
        mdb_manifest_data_t data = inputs[merged.damaged]->data;

        ERROR("The data file '%s' is damaged: it is set aside in the directory corrupt, and "
              "its points are not read.", inputs[merged.damaged]->path);

        status = mdb_base_set_aside(mdb->base, &data);
        if (status == 0)
            status = maintain_files_replace(mdb, &data, 1, NULL, 0, false);
        if (status == 0)
            mdb_counter_add(&mdb->counters.files_set_aside, 1);

        mdb_merge_result_reset(&merged);
        mdb_counter_add(&mdb->counters.merge_failures, 1);

        return status == 0 ? EAGAIN : status;
    }

    if (status != 0) {
        mdb_merge_result_reset(&merged);
        if (status != ECANCELED) {
            mdb_counter_add(&mdb->counters.merge_failures, 1);
            ERROR("The merge of the data files of the partition %08" PRIu32 " of the database "
                  "in '%s' failed: %s.", day, mdb->path, strerror(status));
        }
        return status;
    }

    /* The files that were written are read before the MANIFEST has them:
     * the directory of the ones of today is kept in memory */
    bool today = mdb_manifest_partition_day((mt->now / mt->partition) * mt->partition) == day;
    mdb_fileset_file_t **outputs = calloc(merged.files_num > 0 ? merged.files_num : 1,
                                          sizeof(*outputs));
    mdb_manifest_data_t *remove = calloc(job->num, sizeof(*remove));
    if ((outputs == NULL) || (remove == NULL))
        status = ENOMEM;

    for (size_t i = 0; (status == 0) && (i < merged.files_num); i++)
        status = mdb_fileset_file_open(mt->io, mt->path, mt->uuid, &merged.files[i], today,
                                       &outputs[i]);
    for (size_t i = 0; (status == 0) && (i < job->num); i++)
        remove[i] = inputs[i]->data;

    bool unknown = false;
    if (status == 0)
        status = mdb_base_replace(mdb->base, remove, job->num, merged.files, merged.files_num,
                                  &unknown);

    if (status == 0) {
        /* the merge is done: the queries read its files, and the ones that
         * were merged are deleted when nobody reads them */
        status = maintain_files_replace(mdb, remove, job->num, outputs, merged.files_num, true);
    } else if (!unknown) {
        for (size_t i = 0; i < merged.files_num; i++) {
            char path[4096];
            if (mdb_manifest_data_path(mt->path, &merged.files[i], path, sizeof(path)) == 0)
                mdb_io_unlink(mt->io, path);
        }
    }

    for (size_t i = 0; (outputs != NULL) && (i < merged.files_num); i++)
        mdb_fileset_file_unref(outputs[i]);
    free(outputs);
    free(remove);

    uint64_t elapsed = CDTIME_T_TO_MS(cdtime() - started);
    mdb_counter_add(&mdb->counters.merge_time, elapsed);

    if (status == 0) {
        mdb_counter_add(&mdb->counters.merges, 1);
        mdb_counter_add(&mdb->counters.merge_bytes_read, merged.bytes_in);
        mdb_counter_add(&mdb->counters.merge_bytes_written, merged.bytes_out);
        mdb_counter_add(&mdb->counters.merge_unknown, merged.unknown);

        INFO("The database in '%s' merged %zu data files of the partition %08" PRIu32
             " in %zu of level %u: %" PRIu64 " strips and %" PRIu64 " bytes in, %" PRIu64
             " strips and %" PRIu64 " bytes out, in %" PRIu64 " ms.", mdb->path, job->num, day,
             merged.files_num, (unsigned int)job->level, merged.strips_in, bytes,
             merged.strips_out, merged.bytes_out, elapsed);

        if (merged.unknown > 0)
            WARNING("The data files of the partition %08" PRIu32 " of the database in '%s' "
                    "have %" PRIu64 " strips of series that its catalog does not have: they "
                    "are kept.", day, mdb->path, merged.unknown);
    } else {
        mdb_counter_add(&mdb->counters.merge_failures, 1);
        ERROR("The merge of the data files of the partition %08" PRIu32 " of the database in "
              "'%s' cannot be published: %s.", day, mdb->path, strerror(status));
    }

    mdb_merge_result_reset(&merged);

    return status;
}

int mdb_maintain_run(mdb_t *mdb)
{
    if (!mdb_is_disk(mdb) || (mdb->base == NULL) || !mdb->data_loaded)
        return 0;

    pthread_mutex_lock(&mdb->maintain_lock);

    maintain_t mt = {.mdb = mdb, .io = mdb_io(mdb), .path = mdb_base_path(mdb->base),
                     .uuid = mdb_base_uuid(mdb->base), .now = mdb_now(mdb),
                     .partition = mdb->storage.mem.partition};

    /* the retention first: a merge needs room */
    int status = mt.partition == 0 ? 0 : maintain_retention(&mt);

    while ((status == 0) && (mt.partition != 0) &&
           !__atomic_load_n(&mdb->maintain_stop, __ATOMIC_RELAXED)) {
        mdb_fileset_t *set = mdb_files_get(mdb);
        if (set == NULL)
            break;

        maintain_job_t job;
        bool due = maintain_next(&mt, set, &job);
        int merged = 0;
        uint32_t day = 0;
        if (due) {
            day = set->files[job.first]->data.partition;
            merged = maintain_merge(&mt, set, &job);
        }

        mdb_fileset_unref(set);

        if (!due)
            break;

        if (merged == ENOSPC) {
            /* the other partitions can have room */
            if (mt.skip_num == MAINTAIN_SKIP)
                break;
            mt.skip[mt.skip_num++] = day;
        } else if (merged != EAGAIN) {
            status = merged;
        }
    }

    pthread_mutex_unlock(&mdb->maintain_lock);

    return status == ECANCELED ? 0 : status;
}

int mdb_maintain(mdb_t *mdb)
{
    if ((mdb == NULL) || !mdb->initialized)
        return -1;

    return mdb_maintain_run(mdb) == 0 ? 0 : -1;
}

void mdb_maintain_request(mdb_t *mdb)
{
    pthread_mutex_lock(&mdb->maintain_wait);
    mdb->maintain_wanted = true;
    pthread_cond_signal(&mdb->maintain_cond);
    pthread_mutex_unlock(&mdb->maintain_wait);
}

/* The thread of the maintenance: a run after every flush, and one every
 * interval of the flushes if there is none, for the retention. */
static void *maintain_main(void *arg)
{
    mdb_t *mdb = arg;
    cdtime_t interval = MS_TO_CDTIME_T(mdb->flush_interval);
    cdtime_t next = cdtime() + interval;

    pthread_mutex_lock(&mdb->maintain_wait);

    while (!mdb->maintain_stop) {
        cdtime_t now = cdtime();
        if (!mdb->maintain_wanted && (now < next)) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            uint64_t ns = (uint64_t)ts.tv_nsec + CDTIME_T_TO_NS(next - now);
            ts.tv_sec += (time_t)(ns / 1000000000);
            ts.tv_nsec = (long)(ns % 1000000000);
            pthread_cond_timedwait(&mdb->maintain_cond, &mdb->maintain_wait, &ts);
            continue;
        }

        mdb->maintain_wanted = false;
        pthread_mutex_unlock(&mdb->maintain_wait);

        mdb_maintain_run(mdb);
        next = cdtime() + interval;

        pthread_mutex_lock(&mdb->maintain_wait);
    }

    pthread_mutex_unlock(&mdb->maintain_wait);

    return NULL;
}

int mdb_maintain_thread_start(mdb_t *mdb)
{
    if (!mdb->maintain_thread || mdb->maintain_running)
        return 0;

    __atomic_store_n(&mdb->maintain_stop, false, __ATOMIC_RELAXED);
    /* A run now: the retention says which points are not accepted, and
     * what was left to do when the database was closed is done */
    mdb->maintain_wanted = true;
    if (pthread_create(&mdb->maintain_tid, NULL, maintain_main, mdb) != 0)
        return EAGAIN;
    mdb->maintain_running = true;

    return 0;
}

void mdb_maintain_thread_stop(mdb_t *mdb)
{
    if (!mdb->maintain_running)
        return;

    /* a merge that is running is left: it is done again */
    pthread_mutex_lock(&mdb->maintain_wait);
    __atomic_store_n(&mdb->maintain_stop, true, __ATOMIC_RELAXED);
    pthread_cond_signal(&mdb->maintain_cond);
    pthread_mutex_unlock(&mdb->maintain_wait);

    pthread_join(mdb->maintain_tid, NULL);
    mdb->maintain_running = false;
    __atomic_store_n(&mdb->maintain_stop, false, __ATOMIC_RELAXED);
}

void mdb_set_maintain_thread(mdb_t *mdb, bool enable)
{
    if ((mdb != NULL) && !mdb->maintain_running)
        mdb->maintain_thread = enable;
}
