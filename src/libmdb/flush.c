// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* The flush of a database with the storage in disk: the points that are
 * only in memory and in the WAL are written in data files, and the segments
 * of the WAL that had them are deleted. And the data files when the
 * database starts. */

#include "ncollectd.h"
#include "log.h"

#include <errno.h>
#include <pthread.h>

#include "libutils/time.h"
#include "libmdb/mdb_priv.h"

/* Series whose heads are sealed with the lock of the indexes taken once */
#define FLUSH_GROUP 256

/* Seconds until a flush that failed is tried again */
#define FLUSH_RETRY 10

/* Removals of the catalog with which it is looked at: it is written again
 * when they are more than the series that it has */
#define FLUSH_CATALOG_REMOVALS 1024

/* The file of a partition that is written. */
typedef struct {
    uint32_t day;
    uint64_t start;
    mdb_datafile_writer_t *writer;
    uint16_t chunk;
    size_t strips; /* of the file */
    bool created;  /* its directory is there, and it is durable */
} flush_part_t;

typedef struct {
    mdb_t *mdb;
    mdb_io_t *io;
    const char *path;
    const uint8_t *uuid;
    uint64_t seq;
    uint64_t now;
    uint64_t partition; /* milliseconds */
    flush_part_t *parts;
    size_t parts_num;
    mdb_manifest_data_t *files; /* the ones that are complete, with their names */
    size_t files_num;
    size_t files_alloc;
    uint64_t strips;
    uint64_t points;
    uint64_t bytes;
    mdb_metric_id_set_t ids; /* the series of the metric that is walked */
} flush_t;

static mdb_io_t *flush_io(mdb_t *mdb)
{
    return mdb->io != NULL ? mdb->io : mdb_io_posix();
}

void mdb_wal_write_failed(mdb_t *mdb)
{
    mdb_counter_add(&mdb->counters.wal_failures, 1);

    if (!__atomic_exchange_n(&mdb->broken, true, __ATOMIC_RELAXED))
        ERROR("The WAL of the database in '%s' cannot be written: the points are refused "
              "until what the memory has is written in a data file.", mdb->path);

    mdb_flush_request(mdb);
}

mdb_fileset_t *mdb_files_get(mdb_t *mdb)
{
    pthread_mutex_lock(&mdb->files_lock);
    mdb_fileset_t *files = mdb->files;
    mdb_fileset_ref(files);
    pthread_mutex_unlock(&mdb->files_lock);

    return files;
}

/* The directory of the files of a partition, with the name of its day. */
static int flush_part_dir(const flush_t *flush, uint32_t day, char *buf, size_t buf_size)
{
    int len = snprintf(buf, buf_size, "%s/data/%08" PRIu32, flush->path, day);

    return (len < 0) || ((size_t)len >= buf_size) ? ENAMETOOLONG : 0;
}

static int flush_tmp_path(const flush_t *flush, const flush_part_t *part, char *buf,
                          size_t buf_size)
{
    int len = snprintf(buf, buf_size,
                       "%s/tmp/flush-" MDB_NAME_SEQ "-%08" PRIu32 "-" MDB_NAME_CHUNK ".dat",
                       flush->path, flush->seq, part->day, (unsigned int)part->chunk);

    return (len < 0) || ((size_t)len >= buf_size) ? ENAMETOOLONG : 0;
}

static flush_part_t *flush_part(flush_t *flush, uint64_t time)
{
    uint64_t start = (time / flush->partition) * flush->partition;

    for (size_t i = 0; i < flush->parts_num; i++) {
        if (flush->parts[i].start == start)
            return &flush->parts[i];
    }

    flush_part_t *parts = realloc(flush->parts, (flush->parts_num + 1) * sizeof(*parts));
    if (parts == NULL)
        return NULL;
    flush->parts = parts;

    flush_part_t *part = &parts[flush->parts_num++];
    *part = (flush_part_t){.day = mdb_manifest_partition_day(start), .start = start};

    return part;
}

/* End the file of a partition: it is durable, and it has its name in the
 * directory of its partition, that is created if it is new. */
static int flush_part_finish(flush_t *flush, flush_part_t *part, bool last)
{
    char dir[4096];
    char path[4096];
    mdb_manifest_data_t data = {.partition = part->day, .level = 0, .seq_min = flush->seq,
                                .seq_max = flush->seq, .chunk = part->chunk};
    mdb_datafile_writer_t *writer = part->writer;
    part->writer = NULL;

    int status = flush_part_dir(flush, part->day, dir, sizeof(dir));
    if (status == 0)
        status = mdb_manifest_data_path(flush->path, &data, path, sizeof(path));
    if ((status == 0) && !part->created) {
        /* The directory of the partition is durable before it has a file.
         * It is made so also if it was there: a flush that failed could
         * have created it without being able to do it. */
        char parent[4096];
        snprintf(parent, sizeof(parent), "%s/data", flush->path);
        status = mdb_io_mkdir(flush->io, dir);
        if ((status == 0) || (status == EEXIST))
            status = mdb_io_sync_dir(flush->io, parent);
        if (status == 0)
            part->created = true;
    }

    if (status != 0) {
        mdb_datafile_writer_abort(writer);
        return status;
    }

    if (flush->files_num == flush->files_alloc) {
        size_t alloc = flush->files_alloc == 0 ? 8 : flush->files_alloc * 2;
        mdb_manifest_data_t *files = realloc(flush->files, alloc * sizeof(*files));
        if (files == NULL) {
            mdb_datafile_writer_abort(writer);
            return ENOMEM;
        }
        flush->files = files;
        flush->files_alloc = alloc;
    }

    mdb_datafile_info_t info;
    status = mdb_datafile_writer_finish(writer, last, path, &info);
    if (status != 0)
        return status;

    data.size = info.size;
    data.footer_crc = info.footer_crc;
    flush->files[flush->files_num++] = data;

    flush->strips += info.strips;
    flush->points += info.points;
    flush->bytes += info.size;

    part->chunk++;
    part->strips = 0;

    return 0;
}

/* Write the blocks of a series, that are sorted by time: a strip in the
 * file of every partition that they are of. */
static int flush_series(flush_t *flush, uint32_t metric, uint64_t id, uint64_t interval,
                        const mdb_block_t *const *blocks, size_t num)
{
    size_t i = 0;

    while (i < num) {
        flush_part_t *part = flush_part(flush, blocks[i]->time);
        if (part == NULL)
            return ENOMEM;

        /* a file has the strips of a chunk, and the next ones are in another */
        if ((part->writer != NULL) && (part->strips >= flush->mdb->flush_strips)) {
            int status = flush_part_finish(flush, part, false);
            if (status != 0)
                return status;
        }

        if (part->writer == NULL) {
            char tmp[4096];
            mdb_datafile_params_t params = {.seq_min = flush->seq, .seq_max = flush->seq,
                                            .level = 0, .chunk = part->chunk,
                                            .partition_start = part->start,
                                            .partition_duration = flush->partition,
                                            .created = flush->now};
            memcpy(params.uuid, flush->uuid, sizeof(params.uuid));

            int status = flush_tmp_path(flush, part, tmp, sizeof(tmp));
            if (status == 0)
                status = mdb_datafile_writer_open(flush->io, tmp, &params, &part->writer);
            if (status != 0)
                return status;
        }

        int status = mdb_datafile_writer_strip(part->writer, metric, id, interval);
        part->strips++;

        uint64_t end = part->start + flush->partition;
        while ((status == 0) && (i < num) && (blocks[i]->time >= part->start) &&
               (blocks[i]->time < end)) {
            mdb_block_view_t view = mdb_block_view(blocks[i]);
            status = mdb_datafile_writer_block(part->writer, &view);
            i++;
        }

        if (status != 0)
            return status;
    }

    return 0;
}

/* The IDs of the series of the metric with this number, that are sorted:
 * the strips of a file are sorted by the number of the metric and by the
 * ID, so the series are walked metric by metric with the sets of the
 * reverse index, and only the set of one metric is decoded at a time. A
 * series that is added after its metric was walked is not in this flush.
 * more is false when there are no metrics with this number or after it. */
static int flush_metric_ids(mdb_t *mdb, uint32_t number, mdb_metric_id_set_t *ids, bool *more)
{
    int status = 0;

    mdb_metric_id_set_reset(ids);

    pthread_rwlock_rdlock(&mdb->lock_index);

    *more = number < mdb->index.names_num;

    mdb_index_name_t *name = mdb_index_name_number(&mdb->index, number);
    if (name != NULL)
        status = mdb_reverse_metric_ids(mdb, name->name->str, ids);

    pthread_rwlock_unlock(&mdb->lock_index);

    return status;
}

/* Seal the heads of all the series and write the blocks that are not in a
 * file. The series are locked in small groups, and only to seal their heads
 * and to take their blocks: a block that is not flushed is not freed nor
 * changed, and no series is removed while it has one, so they are written
 * without any lock. */
static int flush_write(flush_t *flush)
{
    mdb_t *mdb = flush->mdb;
    const mdb_block_t **blocks = NULL;
    size_t blocks_alloc = 0;
    bool more = true;
    int status = 0;

    struct {
        size_t first;
        size_t num;
        uint64_t interval;
    } group[FLUSH_GROUP];

    for (uint32_t metric = 1; (status == 0) && more; metric++) {
        status = flush_metric_ids(mdb, metric, &flush->ids, &more);
        const mdb_metric_id_set_t ids = flush->ids;

        for (size_t pos = 0; (status == 0) && (pos < ids.num); pos += FLUSH_GROUP) {
            size_t group_num = MIN((size_t)FLUSH_GROUP, (size_t)ids.num - pos);
            size_t blocks_num = 0;

            pthread_rwlock_rdlock(&mdb->lock_index);

            for (size_t i = 0; (status == 0) && (i < group_num); i++) {
                group[i].num = 0;

                mdb_index_metric_t *m = mdb_index_find_id(&mdb->index, ids.ptr[pos + i]);
                if ((m == NULL) || (m->sid.entry == NULL))
                    continue;

                mdb_series_lock(mdb, m);

                int sealed = 0;
                size_t n = mdb_memory_entry_flush_begin(&mdb->storage.mem, m->sid.entry, &sealed);
                if (sealed != 0)
                    status = ENOMEM;

                if ((n > 0) && ((blocks_num + n) > blocks_alloc)) {
                    size_t alloc = blocks_alloc == 0 ? 1024 : blocks_alloc * 2;
                    while (alloc < (blocks_num + n))
                        alloc *= 2;
                    const mdb_block_t **tmp = realloc(blocks, alloc * sizeof(*blocks));
                    if (tmp == NULL) {
                        status = ENOMEM;
                        n = 0;
                    } else {
                        blocks = tmp;
                        blocks_alloc = alloc;
                    }
                }

                group[i].first = blocks_num;
                group[i].num = n;
                group[i].interval = m->sid.entry->interval;
                for (size_t b = 0; b < n; b++)
                    blocks[blocks_num++] = mdb_memory_entry_unflushed(m->sid.entry, b);

                mdb_series_unlock(mdb, m);
            }

            pthread_rwlock_unlock(&mdb->lock_index);

            for (size_t i = 0; (status == 0) && (i < group_num); i++) {
                if (group[i].num > 0)
                    status = flush_series(flush, metric, ids.ptr[pos + i], group[i].interval,
                                          blocks + group[i].first, group[i].num);
            }
        }
    }

    free(blocks);

    /* The last file of every partition, and their directories */
    for (size_t i = 0; i < flush->parts_num; i++) {
        flush_part_t *part = &flush->parts[i];

        if (part->writer == NULL)
            continue;

        if (status != 0) {
            mdb_datafile_writer_abort(part->writer);
            part->writer = NULL;
        } else {
            status = flush_part_finish(flush, part, true);
        }
    }

    for (size_t i = 0; (status == 0) && (i < flush->parts_num); i++) {
        char dir[4096];
        status = flush_part_dir(flush, flush->parts[i].day, dir, sizeof(dir));
        if (status == 0)
            status = mdb_io_sync_dir(flush->io, dir);
    }

    return status;
}

/* The blocks that the flush wrote are in a file: the memory frees the ones
 * that it does not have to keep. A series that got no points for more time
 * than the one that is kept in memory, and than two flushes, frees all of
 * them and the bytes of its head: it is read from the files. */
static void flush_done(flush_t *flush)
{
    mdb_t *mdb = flush->mdb;
    bool more = true;
    uint64_t idle = MAX(mdb->storage.mem.duration, 2 * mdb->flush_interval);
    uint64_t released = 0;

    for (uint32_t metric = 1; more; metric++) {
        /* The set has room for the series that the metric had when it was
         * written. If it has more now and there is no memory, the blocks of
         * the metric are kept: the next flush writes them again. */
        if (flush_metric_ids(mdb, metric, &flush->ids, &more) != 0)
            continue;
        const mdb_metric_id_set_t ids = flush->ids;

        for (size_t pos = 0; pos < ids.num; pos += FLUSH_GROUP) {
            size_t group_num = MIN((size_t)FLUSH_GROUP, (size_t)ids.num - pos);

            pthread_rwlock_rdlock(&mdb->lock_index);

            for (size_t i = 0; i < group_num; i++) {
                mdb_index_metric_t *m = mdb_index_find_id(&mdb->index, ids.ptr[pos + i]);
                if ((m == NULL) || (m->sid.entry == NULL))
                    continue;

                mdb_memory_entry_t *entry = m->sid.entry;

                mdb_series_lock(mdb, m);
                mdb_memory_entry_flush_end(&mdb->storage.mem, entry);
                if (((entry->flags & MEMORY_HAS_LAST) != 0) &&
                    (flush->now > entry->last_time) &&
                    ((flush->now - entry->last_time) > idle) &&
                    ((entry->blocks_num > 0) || (entry->head != NULL)) &&
                    mdb_memory_entry_release(&mdb->storage.mem, entry))
                    released++;
                mdb_series_unlock(mdb, m);
            }

            pthread_rwlock_unlock(&mdb->lock_index);
        }
    }

    mdb_counter_add(&mdb->counters.series_released, released);
}

/* Delete the files of the flush that have their names: it failed, and they
 * are not in a MANIFEST. */
static void flush_remove(flush_t *flush)
{
    for (size_t i = 0; i < flush->files_num; i++) {
        char path[4096];
        if (mdb_manifest_data_path(flush->path, &flush->files[i], path, sizeof(path)) == 0)
            mdb_io_unlink(flush->io, path);
    }
    flush->files_num = 0;
}

/* The directory of the files of today is kept in memory: they are the ones
 * that are read more. */
static bool flush_is_today(uint64_t now, uint64_t partition, uint32_t day)
{
    return mdb_manifest_partition_day((now / partition) * partition) == day;
}

/* The queries read the new files: a set with them. */
static int flush_publish(flush_t *flush)
{
    mdb_t *mdb = flush->mdb;

    if (flush->files_num == 0)
        return 0;

    mdb_fileset_file_t **files = calloc(flush->files_num, sizeof(*files));
    if (files == NULL)
        return ENOMEM;

    int status = 0;
    for (size_t i = 0; (status == 0) && (i < flush->files_num); i++)
        status = mdb_fileset_file_open(flush->io, flush->path, flush->uuid, &flush->files[i],
                                       flush_is_today(flush->now, flush->partition,
                                                      flush->files[i].partition), &files[i]);

    if (status == 0) {
        pthread_mutex_lock(&mdb->files_lock);
        mdb_fileset_t *set = mdb_fileset_create(mdb->files, files, flush->files_num);
        mdb_fileset_t *old = mdb->files;
        if (set != NULL) {
            mdb->files = set;
            /* The points of a flush can be of a day before all the other
             * ones. With the lock: after it the set can be another one, and
             * this one can be freed. */
            __atomic_store_n(&mdb->data_oldest, set->files[0]->start, __ATOMIC_RELAXED);
        }
        pthread_mutex_unlock(&mdb->files_lock);

        if (set == NULL)
            status = ENOMEM;
        else
            mdb_fileset_unref(old);
    }

    for (size_t i = 0; i < flush->files_num; i++)
        mdb_fileset_file_unref(files[i]);
    free(files);

    return status;
}

/* Delete the segments of the WAL before this one: the MANIFEST does not
 * have them. */
static void flush_wal_remove(mdb_io_t *io, const char *path, uint64_t first)
{
    mdb_io_list_t list = {0};
    char dir[4096];

    snprintf(dir, sizeof(dir), "%s/wal", path);
    if (mdb_io_list(io, dir, &list) != 0)
        return;

    bool removed = false;
    for (size_t i = 0; i < list.num; i++) {
        uint64_t seq = 0;
        char segment[4096];
        if (mdb_wal_parse_name(list.entries[i].name, &seq) && (seq < first) &&
            (mdb_wal_path(path, seq, segment, sizeof(segment)) == 0) &&
            (mdb_io_unlink(io, segment) == 0))
            removed = true;
    }

    mdb_io_list_free(&list);

    /* if it is not done the next start deletes them again */
    if (removed)
        mdb_io_sync_dir(io, dir);
}

static void flush_durable(mdb_t *mdb, uint64_t ticket)
{
    uint64_t durable = __atomic_load_n(&mdb->durable, __ATOMIC_RELAXED);

    while ((ticket > durable) &&
           !__atomic_compare_exchange_n(&mdb->durable, &durable, ticket, false,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        ;
}

int mdb_flush_run(mdb_t *mdb)
{
    if (!mdb_is_disk(mdb) || (mdb->base == NULL))
        return 0;

    pthread_mutex_lock(&mdb->flush_lock);

    /* only the flush changes it */
    mdb_wal_t *old = mdb->wal;
    if ((old == NULL) || (mdb->storage.mem.partition == 0)) {
        pthread_mutex_unlock(&mdb->flush_lock);
        return 0;
    }

    cdtime_t started = cdtime();
    __atomic_store_n(&mdb->flushing, true, __ATOMIC_RELAXED);

    flush_t flush = {.mdb = mdb, .io = flush_io(mdb), .path = mdb_base_path(mdb->base),
                     .uuid = mdb_base_uuid(mdb->base), .now = mdb_now(mdb),
                     .partition = mdb->storage.mem.partition,
                     .seq = mdb_base_next_seq(mdb->base)};

    /* With a WAL that failed nothing is accepted until the flush ends: the
     * memory does not change, and the new segment is not written until
     * then. Its last segment can have no close, and it is not needed when
     * the MANIFEST of the flush is written. */
    bool recover = __atomic_load_n(&mdb->broken, __ATOMIC_RELAXED) || mdb_wal_failed(old);

    /* The next segment, that is durable with its name before it is used */
    uint64_t wal_seq = mdb->wal_next++;
    mdb_wal_t *wal = NULL;
    int status = mdb_wal_segment_create(flush.io, flush.path, flush.uuid, wal_seq);
    if (status == 0)
        status = mdb_wal_open(flush.io, flush.path, flush.uuid, wal_seq, mdb_wal_ticket(old), &wal);

    /* The segment is left with its close, and what is written after it is
     * in the new one. Nobody is writing a record now, nor has one that is
     * not in memory. The tickets of the new segment are not durable until
     * the close of the one that is left is: no synchronization is done
     * between them. */
    bool switched = false;
    if ((status == 0) && !recover) {
        pthread_mutex_lock(&mdb->wal_lock);

        mdb_segment_wrlock(mdb);
        if (mdb_wal_end(old) == 0) {
            mdb_wal_set_ticket(wal, mdb_wal_ticket(old));
            mdb->wal = wal;
            switched = true;
        }
        pthread_rwlock_unlock(&mdb->segment_lock);

        if (!switched || (mdb_wal_sync(old, NULL) != 0)) {
            mdb_wal_write_failed(mdb);
            recover = true;
        } else {
            mdb_counter_add(&mdb->counters.wal_syncs, 1);
            flush_durable(mdb, mdb_wal_durable(old));
        }

        pthread_mutex_unlock(&mdb->wal_lock);
    }

    /* A catalog that could not be written is written again, with another
     * number: it has all the series and the families of the WAL that the
     * flush deletes. No series is registered meanwhile. And one that has
     * more series that were removed than series, to not read them in every
     * start: it only grows. */
    bool stale = __atomic_load_n(&mdb->catalog_stale, __ATOMIC_RELAXED) ||
                 mdb_catalog_failed(mdb_base_catalog(mdb->base));
    uint64_t removals = __atomic_load_n(&mdb->catalog_removals, __ATOMIC_RELAXED);
    bool compact = false;
    if ((status == 0) && !stale && (removals >= FLUSH_CATALOG_REMOVALS)) {
        pthread_rwlock_rdlock(&mdb->lock_index);
        compact = removals > (mdb_index_size(&mdb->index) + mdb->removed.num);
        pthread_rwlock_unlock(&mdb->lock_index);
    }

    if ((status == 0) && (stale || compact)) {
        pthread_rwlock_rdlock(&mdb->lock_index);
        __atomic_store_n(&mdb->catalog_stale, false, __ATOMIC_RELAXED);
        status = mdb_catalog_rewrite(mdb);
        if (status != 0)
            __atomic_store_n(&mdb->catalog_stale, true, __ATOMIC_RELAXED);
        pthread_rwlock_unlock(&mdb->lock_index);

        if ((status == 0) && stale)
            WARNING("The catalog of the database in '%s' could not be written: it is "
                    "written again.", mdb->path);
        else if (status == 0)
            INFO("The catalog of the database in '%s' is written again without the %" PRIu64
                 " series that were removed.", mdb->path, removals);
    }

    /* The points, the catalog and the MANIFEST */
    if (status == 0)
        status = flush_write(&flush);
    else
        flush.parts_num = 0;
    /* The files can have points that were inserted while they were written:
     * of a batch, the ones of the series that were written after it, and not
     * the ones of the series that were written before it. The records of
     * those batches are in the new segment, and they are durable before the
     * files are the ones of the database: after a power cut a batch is
     * whole, with its points of the files and the ones of its record. */
    if ((status == 0) && switched) {
        pthread_mutex_lock(&mdb->wal_lock);
        uint64_t durable = 0;
        if (mdb_wal_sync(wal, &durable) != 0) {
            mdb_wal_write_failed(mdb);
            status = EIO;
        } else {
            mdb_counter_add(&mdb->counters.wal_syncs, 1);
            flush_durable(mdb, durable);
        }
        pthread_mutex_unlock(&mdb->wal_lock);
    }

    /* If the MANIFEST fails when it has its name, the directory can have
     * it after a power cut, or the one before: what both of them have is
     * kept */
    bool unknown = false;
    if (status == 0)
        status = mdb_base_flush(mdb->base, flush.files, flush.files_num, wal_seq, flush.seq,
                                &unknown);

    if (status == 0) {
        /* The flush is done. All that the memory had is in the files: the
         * queries read them before the memory frees its blocks. */
        int published = flush_publish(&flush);
        if (published == 0) {
            flush_done(&flush);
        } else {
            ERROR("The data files of the flush " MDB_NAME_SEQ " of the database in '%s' cannot be "
                  "read: %s. Their points are kept in memory.", flush.seq, mdb->path,
                  strerror(published));
            status = published;
        }

        if (recover) {
            /* nothing was accepted meanwhile: all that had a ticket is in
             * the files */
            pthread_mutex_lock(&mdb->wal_lock);
            mdb_segment_wrlock(mdb);
            uint64_t ticket = mdb_wal_ticket(mdb->wal);
            mdb_wal_set_ticket(wal, ticket);
            mdb->wal = wal;
            __atomic_store_n(&mdb->broken, false, __ATOMIC_RELAXED);
            pthread_rwlock_unlock(&mdb->segment_lock);
            flush_durable(mdb, ticket);
            pthread_mutex_unlock(&mdb->wal_lock);

            INFO("The database in '%s' accepts points again.", mdb->path);
        }

        mdb_wal_close(old);
        flush_wal_remove(flush.io, flush.path, wal_seq);

        mdb_counter_add(&mdb->counters.flushes, 1);
        mdb_counter_add(&mdb->counters.flush_strips, flush.strips);
        mdb_counter_add(&mdb->counters.flush_points, flush.points);
        mdb_counter_add(&mdb->counters.flush_bytes, flush.bytes);
    } else {
        /* Nothing is lost: the points are in memory and in the segments of
         * the WAL, that are not deleted */
        if (!unknown)
            flush_remove(&flush);

        if (switched) {
            mdb_wal_close(old);
        } else if (wal != NULL) {
            /* the new segment is not used */
            char segment[4096];
            mdb_wal_close(wal);
            if (!unknown && (mdb_wal_path(flush.path, wal_seq, segment, sizeof(segment)) == 0))
                mdb_io_unlink(flush.io, segment);
        }

        mdb_counter_add(&mdb->counters.flush_failures, 1);
        ERROR("The flush " MDB_NAME_SEQ " of the database in '%s' failed: %s.", flush.seq,
              mdb->path, strerror(status));
    }

    mdb_metric_id_set_destroy(&flush.ids);
    free(flush.parts);
    free(flush.files);

    mdb_counter_add(&mdb->counters.flush_time, CDTIME_T_TO_MS(cdtime() - started));
    __atomic_store_n(&mdb->flushing, false, __ATOMIC_RELAXED);

    pthread_mutex_unlock(&mdb->flush_lock);

    /* the files of the flush can be the ones that a merge was waiting for */
    if (status == 0)
        mdb_maintain_request(mdb);

    return status;
}

int mdb_flush(mdb_t *mdb)
{
    if ((mdb == NULL) || !mdb->initialized)
        return -1;

    return mdb_flush_run(mdb) == 0 ? 0 : -1;
}

void mdb_flush_request(mdb_t *mdb)
{
    pthread_mutex_lock(&mdb->flush_wait);
    mdb->flush_wanted = true;
    pthread_cond_signal(&mdb->flush_cond);
    pthread_mutex_unlock(&mdb->flush_wait);
}

/* The thread of the flushes: one every flush_interval, and before if one is
 * asked for: when the WAL fails, and when the thread that synchronizes it
 * finds that its segment has too many bytes. */
static void *flush_main(void *arg)
{
    mdb_t *mdb = arg;
    cdtime_t interval = MS_TO_CDTIME_T(mdb->flush_interval);
    cdtime_t next = cdtime() + interval;
    cdtime_t retry = 0; /* after a flush that failed, none before this time */

    pthread_mutex_lock(&mdb->flush_wait);

    while (!mdb->flush_stop) {
        cdtime_t now = cdtime();
        cdtime_t when = mdb->flush_wanted ? retry : next;
        if (now < when) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            uint64_t ns = (uint64_t)ts.tv_nsec + CDTIME_T_TO_NS(when - now);
            ts.tv_sec += (time_t)(ns / 1000000000);
            ts.tv_nsec = (long)(ns % 1000000000);
            pthread_cond_timedwait(&mdb->flush_cond, &mdb->flush_wait, &ts);
            continue;
        }

        mdb->flush_wanted = false;
        pthread_mutex_unlock(&mdb->flush_wait);

        int status = mdb_flush_run(mdb);
        now = cdtime();
        next = now + interval;
        retry = 0;
        if (status != 0) {
            retry = now + MIN(interval, TIME_T_TO_CDTIME_T(FLUSH_RETRY));
            next = retry;
        }

        pthread_mutex_lock(&mdb->flush_wait);
    }

    pthread_mutex_unlock(&mdb->flush_wait);

    return NULL;
}

int mdb_flush_thread_start(mdb_t *mdb)
{
    if (!mdb->flush_thread || mdb->flush_running)
        return 0;

    mdb->flush_stop = false;
    if (pthread_create(&mdb->flush_tid, NULL, flush_main, mdb) != 0)
        return EAGAIN;
    mdb->flush_running = true;

    return 0;
}

void mdb_flush_thread_stop(mdb_t *mdb)
{
    if (!mdb->flush_running)
        return;

    pthread_mutex_lock(&mdb->flush_wait);
    mdb->flush_stop = true;
    pthread_cond_signal(&mdb->flush_cond);
    pthread_mutex_unlock(&mdb->flush_wait);

    pthread_join(mdb->flush_tid, NULL);
    mdb->flush_running = false;
}

void mdb_set_flush_thread(mdb_t *mdb, bool enable)
{
    if ((mdb != NULL) && !mdb->flush_running)
        mdb->flush_thread = enable;
}

void mdb_set_flush_strips(mdb_t *mdb, size_t strips)
{
    if ((mdb != NULL) && (strips > 0))
        mdb->flush_strips = strips;
}

/* The data files when the database starts */

typedef struct {
    mdb_t *mdb;
    uint64_t series;
    uint64_t unknown; /* series of the files that the catalog does not have */
    uint8_t *seen;    /* the removed series that have a strip in a file */
} load_present_t;

static int load_present(void *ctx, uint64_t id, uint64_t last_time)
{
    load_present_t *load = ctx;

    mdb_index_metric_t *m = mdb_index_find_id(&load->mdb->index, id);
    if ((m == NULL) || (m->sid.entry == NULL)) {
        /* a series that was removed: the place of its ID in their set */
        const mdb_metric_id_set_t *removed = &load->mdb->removed;
        uint32_t low = 0;
        uint32_t high = removed->num;
        while (low < high) {
            uint32_t mid = low + (high - low) / 2;
            if (removed->ptr[mid] < id)
                low = mid + 1;
            else
                high = mid;
        }

        if ((low < removed->num) && (removed->ptr[low] == id))
            load->seen[low] = 1;
        else
            load->unknown++;
        return 0;
    }

    mdb_memory_entry_set_last(m->sid.entry, last_time);
    load->series++;

    return 0;
}

int mdb_load_data(mdb_t *mdb)
{
    if ((mdb == NULL) || !mdb->initialized)
        return -1;

    if (!mdb_is_disk(mdb))
        return 0;

    if ((mdb->base == NULL) || mdb->data_loaded)
        return -1;

    mdb_io_t *io = flush_io(mdb);
    const char *path = mdb_base_path(mdb->base);
    const uint8_t *uuid = mdb_base_uuid(mdb->base);
    uint64_t now = mdb_now(mdb);
    mdb_manifest_t manifest = {0};

    int status = mdb_base_manifest(mdb->base, &manifest);
    if (status != 0) {
        ERROR("The MANIFEST of the database in '%s' cannot be read: %s.", mdb->path,
              strerror(status));
        return -1;
    }

    mdb_fileset_file_t **files = calloc(manifest.data_num > 0 ? manifest.data_num : 1,
                                        sizeof(*files));
    if (files == NULL)
        status = ENOMEM;

    /* A file that is damaged, or that is not there, is not a reason to not
     * start: it is set aside, and the database has the other ones */
    size_t num = 0;
    uint64_t aside = 0;
    for (size_t i = 0; (status == 0) && (i < manifest.data_num); i++) {
        const mdb_manifest_data_t *data = &manifest.data[i];

        status = mdb_fileset_file_open(io, path, uuid, data,
                                       flush_is_today(now, manifest.partition, data->partition),
                                       &files[num]);
        if (status == 0) {
            num++;
            continue;
        }

        if ((status != EBADMSG) && (status != ENOENT))
            break;

        char name[4096];
        mdb_manifest_data_path(path, data, name, sizeof(name));
        ERROR("The data file '%s' %s: it is set aside in the directory corrupt, and its "
              "points are not read.", name,
              status == ENOENT ? "is not there" : "is damaged, or is not the one of the "
                                                  "MANIFEST");
        status = mdb_base_set_aside(mdb->base, data);
        aside++;
    }

    mdb_fileset_t *set = NULL;
    if (status == 0) {
        set = mdb_fileset_create(NULL, files, num);
        if (set == NULL)
            status = ENOMEM;
    }
    for (size_t i = 0; i < num; i++)
        mdb_fileset_file_unref(files[i]);
    free(files);

    /* The time of the last point of every series: the points that come
     * are after it. Without it a point that is in a file could be accepted
     * again: it would be twice, and it is read once. */
    load_present_t load = {.mdb = mdb};
    if (status == 0) {
        load.seen = calloc(mdb->removed.num > 0 ? mdb->removed.num : 1, sizeof(*load.seen));
        if (load.seen == NULL)
            status = ENOMEM;
    }
    for (size_t i = 0; (status == 0) && (i < set->num); i++) {
        status = mdb_datafile_present(set->files[i]->file, load_present, &load);
        if (status == EBADMSG) {
            WARNING("The data file '%s' does not say which series it has: it is damaged.",
                    set->files[i]->path);
            status = 0;
        }
    }

    size_t data_num = manifest.data_num;
    mdb_manifest_reset(&manifest);

    /* The removed series that no file has are forgotten: only the ones
     * whose strips a merge has to leave out are kept */
    if (status == 0) {
        uint32_t kept = 0;
        for (uint32_t i = 0; i < mdb->removed.num; i++) {
            if (load.seen[i] != 0)
                mdb->removed.ptr[kept++] = mdb->removed.ptr[i];
        }
        mdb->removed.num = kept;
    }
    free(load.seen);

    if (status != 0) {
        mdb_fileset_unref(set);
        ERROR("The data files of the database in '%s' cannot be opened: %s.", mdb->path,
              status == ENOTSUP ? "they are of a version that is not known" : strerror(status));
        return -1;
    }

    pthread_mutex_lock(&mdb->files_lock);
    mdb->files = set;
    pthread_mutex_unlock(&mdb->files_lock);
    mdb->data_loaded = true;
    __atomic_store_n(&mdb->data_oldest, set->num > 0 ? set->files[0]->start : 0,
                     __ATOMIC_RELAXED);

    if (load.unknown > 0)
        WARNING("The data files of the database in '%s' have %" PRIu64 " series that its "
                "catalog does not have.", mdb->path, load.unknown);

    INFO("The database in '%s' has %zu data files with %" PRIu64 " bytes%s.", mdb->path,
         set->num, set->bytes, aside > 0 ? ", and some that were set aside" : "");
    (void)data_num;

    return 0;
}
