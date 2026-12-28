// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/fileset.h"
#include "libmql/util.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

int mdb_fileset_file_open(mdb_io_t *io, const char *dir, const uint8_t *uuid,
                          const mdb_manifest_data_t *data, bool directory,
                          mdb_fileset_file_t **ret_file)
{
    if (ret_file == NULL)
        return EINVAL;

    *ret_file = NULL;

    if ((io == NULL) || (dir == NULL) || (data == NULL))
        return EINVAL;

    char path[4096];
    int status = mdb_manifest_data_path(dir, data, path, sizeof(path));
    if (status != 0)
        return status;

    size_t len = strlen(path);
    mdb_fileset_file_t *file = calloc(1, sizeof(*file) + len + 1);
    if (file == NULL)
        return ENOMEM;
    memcpy(file->path, path, len + 1);
    file->data = *data;
    file->refs = 1;
    file->io = io;

    status = mdb_datafile_open(io, path, uuid, &file->file);
    if (status == 0) {
        /* the file that the MANIFEST says, and not another one with its name */
        const mdb_datafile_info_t *info = mdb_datafile_info(file->file);
        if ((info->size != data->size) || (info->footer_crc != data->footer_crc) ||
            (info->params.level != data->level) || (info->params.seq_min != data->seq_min) ||
            (info->params.seq_max != data->seq_max) || (info->params.chunk != data->chunk) ||
            (mdb_manifest_partition_day(info->params.partition_start) != data->partition))
            status = EBADMSG;

        file->start = info->params.partition_start;
        file->end = info->params.partition_start + info->params.partition_duration;
    }

    if ((status == 0) && directory)
        status = mdb_datafile_load_directory(file->file);

    if (status != 0) {
        mdb_fileset_file_unref(file);
        return status;
    }

    *ret_file = file;

    return 0;
}

void mdb_fileset_file_unref(mdb_fileset_file_t *file)
{
    if (file == NULL)
        return;

    if (__atomic_sub_fetch(&file->refs, 1, __ATOMIC_ACQ_REL) > 0)
        return;

    mdb_datafile_close(file->file);
    /* its directory is not synchronized: if the name comes back after a
     * power cut the start deletes it, it is not in the MANIFEST */
    if (__atomic_load_n(&file->doomed, __ATOMIC_RELAXED))
        mdb_io_unlink(file->io, file->path);
    free(file);
}

void mdb_fileset_file_doom(mdb_fileset_file_t *file)
{
    if (file != NULL)
        __atomic_store_n(&file->doomed, true, __ATOMIC_RELAXED);
}

static inline bool fileset_data_same(const mdb_manifest_data_t *a, const mdb_manifest_data_t *b)
{
    return (a->partition == b->partition) && (a->level == b->level) &&
           (a->seq_min == b->seq_min) && (a->seq_max == b->seq_max) && (a->chunk == b->chunk);
}

static int fileset_file_cmp(const void *a, const void *b)
{
    const mdb_manifest_data_t *da = &(*(mdb_fileset_file_t *const *)a)->data;
    const mdb_manifest_data_t *db = &(*(mdb_fileset_file_t *const *)b)->data;

    if (da->partition != db->partition)
        return da->partition < db->partition ? -1 : 1;
    if (da->seq_max != db->seq_max)
        return da->seq_max < db->seq_max ? -1 : 1;
    if (da->seq_min != db->seq_min)
        return da->seq_min < db->seq_min ? -1 : 1;
    if (da->chunk != db->chunk)
        return da->chunk < db->chunk ? -1 : 1;

    return 0;
}

mdb_fileset_t *mdb_fileset_create(const mdb_fileset_t *set, mdb_fileset_file_t *const *files,
                                  size_t num)
{
    size_t total = (set != NULL ? set->num : 0) + num;

    mdb_fileset_t *new_set = calloc(1, sizeof(*new_set) + total * sizeof(new_set->files[0]));
    if (new_set == NULL)
        return NULL;

    new_set->refs = 1;

    for (size_t i = 0; (set != NULL) && (i < set->num); i++)
        new_set->files[new_set->num++] = set->files[i];
    for (size_t i = 0; i < num; i++)
        new_set->files[new_set->num++] = files[i];

    for (size_t i = 0; i < new_set->num; i++) {
        __atomic_add_fetch(&new_set->files[i]->refs, 1, __ATOMIC_RELAXED);
        new_set->bytes += new_set->files[i]->data.size;
    }

    if (new_set->num > 1)
        qsort(new_set->files, new_set->num, sizeof(new_set->files[0]), fileset_file_cmp);

    return new_set;
}

mdb_fileset_t *mdb_fileset_replace(const mdb_fileset_t *set, const mdb_manifest_data_t *remove,
                                   size_t remove_num, mdb_fileset_file_t *const *add,
                                   size_t add_num, bool doom)
{
    size_t total = (set != NULL ? set->num : 0) + add_num;

    mdb_fileset_t *new_set = calloc(1, sizeof(*new_set) + total * sizeof(new_set->files[0]));
    if (new_set == NULL)
        return NULL;

    new_set->refs = 1;

    for (size_t i = 0; (set != NULL) && (i < set->num); i++) {
        bool removed = false;
        for (size_t r = 0; !removed && (r < remove_num); r++)
            removed = fileset_data_same(&set->files[i]->data, &remove[r]);

        if (!removed)
            new_set->files[new_set->num++] = set->files[i];
        else if (doom)
            mdb_fileset_file_doom(set->files[i]);
    }
    for (size_t i = 0; i < add_num; i++)
        new_set->files[new_set->num++] = add[i];

    for (size_t i = 0; i < new_set->num; i++) {
        __atomic_add_fetch(&new_set->files[i]->refs, 1, __ATOMIC_RELAXED);
        new_set->bytes += new_set->files[i]->data.size;
    }

    if (new_set->num > 1)
        qsort(new_set->files, new_set->num, sizeof(new_set->files[0]), fileset_file_cmp);

    return new_set;
}

void mdb_fileset_ref(mdb_fileset_t *set)
{
    if (set != NULL)
        __atomic_add_fetch(&set->refs, 1, __ATOMIC_RELAXED);
}

void mdb_fileset_unref(mdb_fileset_t *set)
{
    if (set == NULL)
        return;

    if (__atomic_sub_fetch(&set->refs, 1, __ATOMIC_ACQ_REL) > 0)
        return;

    for (size_t i = 0; i < set->num; i++)
        mdb_fileset_file_unref(set->files[i]);
    free(set);
}

void mdb_fileset_read_destroy(mdb_fileset_read_t *read)
{
    if (read == NULL)
        return;

    free(read->times);
    free(read->values);
    free(read->strip_times);
    free(read->strip_values);
    free(read->buf);
    memset(read, 0, sizeof(*read));
}

static int fileset_grow(uint64_t **times, double **values, size_t *alloc, size_t num)
{
    if (num <= *alloc)
        return 0;

    size_t size = *alloc == 0 ? 512 : *alloc * 2;
    while (size < num)
        size *= 2;

    uint64_t *new_times = realloc(*times, size * sizeof(**times));
    if (new_times != NULL)
        *times = new_times;
    double *new_values = realloc(*values, size * sizeof(**values));
    if (new_values != NULL)
        *values = new_values;
    if ((new_times == NULL) || (new_values == NULL))
        return ENOMEM;

    *alloc = size;

    return 0;
}

/* Add the points of the strip, that are sorted, to the ones that were read:
 * if both have a point with the same time the one of the strip is kept. */
static int fileset_merge(mdb_fileset_read_t *read)
{
    size_t n = read->strip_num;
    read->strip_num = 0;

    if (n == 0)
        return 0;

    int status = fileset_grow(&read->times, &read->values, &read->alloc, read->num + n);
    if (status != 0)
        return status;

    /* most of the times they are after all the other ones */
    if ((read->num == 0) || (read->strip_times[0] > read->times[read->num - 1])) {
        memcpy(read->times + read->num, read->strip_times, n * sizeof(*read->times));
        memcpy(read->values + read->num, read->strip_values, n * sizeof(*read->values));
        read->num += n;
        return 0;
    }

    /* From the end, in the same arrays: there is room for all of them */
    size_t a = read->num;
    size_t b = n;
    size_t out = read->num + n;
    while (b > 0) {
        if ((a > 0) && (read->times[a - 1] > read->strip_times[b - 1])) {
            out--;
            a--;
            read->times[out] = read->times[a];
            read->values[out] = read->values[a];
            continue;
        }

        if ((a > 0) && (read->times[a - 1] == read->strip_times[b - 1]))
            a--;

        out--;
        b--;
        read->times[out] = read->strip_times[b];
        read->values[out] = read->strip_values[b];
    }

    /* the points that were replaced left a hole after the first a points */
    if (out > a) {
        size_t moved = read->num + n - out;
        memmove(read->times + a, read->times + out, moved * sizeof(*read->times));
        memmove(read->values + a, read->values + out, moved * sizeof(*read->values));
        read->num = a + moved;
    } else {
        read->num += n;
    }

    return 0;
}

static inline bool fileset_has_key(const mdb_fileset_file_t *file, uint32_t metric, uint64_t id)
{
    const mdb_datafile_info_t *info = mdb_datafile_info(file->file);
    mdb_datafile_key_t key = {.metric = metric, .id = id};

    return (mdb_datafile_key_cmp(key, info->first_key) >= 0) &&
           (mdb_datafile_key_cmp(key, info->last_key) <= 0);
}

/* Read the strip of the series in a file. Returns ENOENT if the file does
 * not have it, and EBADMSG if it is damaged: it is counted. */
static int fileset_strip(mdb_fileset_read_t *read, const mdb_fileset_file_t *file, uint32_t metric,
                         uint64_t id, uint64_t max_bytes, mdb_datafile_strip_t *strip)
{
    mdb_datafile_cursor_init(&read->cursor, file->file);

    int status = mdb_datafile_cursor_find(&read->cursor, metric, id);
    if (status == 0) {
        if ((read->cursor.size > max_bytes) || (read->bytes > (max_bytes - read->cursor.size)))
            return EFBIG;
        read->bytes += read->cursor.size;
        read->strips++;
        status = mdb_datafile_strip_read(&read->cursor, &read->buf, &read->buf_size, strip);
    }

    if (status == EBADMSG)
        read->damaged++;

    return status;
}

/* Decode a block after the points of the strip. */
static int fileset_block(mdb_fileset_read_t *read, const mdb_block_view_t *block)
{
    int status = fileset_grow(&read->strip_times, &read->strip_values, &read->strip_alloc,
                              read->strip_num + block->num);
    if (status != 0)
        return status;

    if (mdb_block_view_decode_double(block, read->strip_times + read->strip_num,
                                     read->strip_values + read->strip_num) != 0)
        return EBADMSG;

    read->strip_num += block->num;

    return 0;
}

int mdb_fileset_read(const mdb_fileset_t *set, uint32_t metric, uint64_t id, uint64_t from,
                     uint64_t to, uint64_t limit, uint64_t lookback, uint64_t max_bytes,
                     uint64_t deadline, mdb_fileset_read_t *read)
{
    if ((set == NULL) || (read == NULL))
        return EINVAL;

    read->num = 0;
    read->strip_num = 0;
    read->interval = 0;
    read->bytes = 0;
    read->strips = 0;
    read->damaged = 0;

    /* The files with points of the windows: their blocks with points after
     * from, and in every strip the block before them, that has the last
     * point before the windows. */
    for (size_t i = 0; i < set->num; i++) {
        const mdb_fileset_file_t *file = set->files[i];
        const mdb_datafile_info_t *info = mdb_datafile_info(file->file);

        if ((info->time_max <= from) || (info->time_min > to) || (info->time_min >= limit) ||
            !fileset_has_key(file, metric, id))
            continue;

        if (mql_deadline_passed(deadline))
            return ETIMEDOUT;

        mdb_datafile_strip_t strip;
        int status = fileset_strip(read, file, metric, id, max_bytes, &strip);
        if ((status == ENOENT) || (status == EBADMSG))
            continue;
        if (status != 0)
            return status;

        mdb_datafile_blocks_t blocks;
        mdb_block_view_t block;
        mdb_block_view_t before = {0};
        bool has_before = false;

        mdb_datafile_strip_blocks(&strip, &blocks);
        while ((status = mdb_datafile_blocks_next(&blocks, &block)) == 0) {
            if ((block.time + block.span) <= from) {
                before = block;
                has_before = true;
                continue;
            }
            if ((block.time > to) || (block.time >= limit))
                break;

            if (has_before) {
                has_before = false;
                status = fileset_block(read, &before);
                if (status != 0)
                    break;
            }
            status = fileset_block(read, &block);
            if (status != 0)
                break;
        }
        if (((status == 0) || (status == ENOENT)) && has_before)
            status = fileset_block(read, &before);

        if (status == EBADMSG) {
            /* what was read of it is not used */
            read->damaged++;
            read->strip_num = 0;
            continue;
        }
        if ((status != 0) && (status != ENOENT))
            return status;

        /* the points that the memory has */
        while ((read->strip_num > 0) && (read->strip_times[read->strip_num - 1] >= limit))
            read->strip_num--;

        read->interval = strip.interval;

        status = fileset_merge(read);
        if (status != 0)
            return status;
    }

    if ((read->num > 0) && (read->times[0] <= from))
        return 0;

    /* The last point before the windows is in a file without points of
     * them, or there is none: the newest files first. A point that is
     * lookback old is not used. */
    uint64_t oldest = (lookback > 0) && (from >= lookback) ? from - lookback : 0;
    bool check_oldest = (lookback > 0) && (from >= lookback);
    bool found = false;
    uint64_t found_time = 0;
    double found_value = 0;

    for (size_t i = set->num; i-- > 0;) {
        const mdb_fileset_file_t *file = set->files[i];
        const mdb_datafile_info_t *info = mdb_datafile_info(file->file);

        /* the ones with points after from were read before */
        if ((info->time_min > from) || (info->time_max > from) ||
            (check_oldest && (info->time_max <= oldest)) ||
            (found && (info->time_max <= found_time)) || !fileset_has_key(file, metric, id))
            continue;

        if (mql_deadline_passed(deadline))
            return ETIMEDOUT;

        mdb_datafile_strip_t strip;
        int status = fileset_strip(read, file, metric, id, max_bytes, &strip);
        if ((status == ENOENT) || (status == EBADMSG))
            continue;
        if (status != 0)
            return status;

        /* its last block has its last point */
        mdb_datafile_blocks_t blocks;
        mdb_block_view_t block;
        mdb_block_view_t last = {0};
        bool has_last = false;

        mdb_datafile_strip_blocks(&strip, &blocks);
        while ((status = mdb_datafile_blocks_next(&blocks, &block)) == 0) {
            last = block;
            has_last = true;
        }

        read->strip_num = 0;
        if (((status == 0) || (status == ENOENT)) && has_last)
            status = fileset_block(read, &last);
        if (status == EBADMSG) {
            read->damaged++;
            read->strip_num = 0;
            continue;
        }
        if ((status != 0) && (status != ENOENT))
            return status;

        if (read->strip_num == 0)
            continue;

        uint64_t time = read->strip_times[read->strip_num - 1];
        if (!found || (time > found_time)) {
            found = true;
            found_time = time;
            found_value = read->strip_values[read->strip_num - 1];
            if (read->interval == 0)
                read->interval = strip.interval;
        }
        read->strip_num = 0;
    }

    if (found && (!check_oldest || (found_time > oldest))) {
        read->strip_times[0] = found_time;
        read->strip_values[0] = found_value;
        read->strip_num = 1;
        return fileset_merge(read);
    }

    return 0;
}

int mdb_fileset_interval(const mdb_fileset_t *set, uint32_t metric, uint64_t id,
                         mdb_fileset_read_t *read, uint64_t *interval)
{
    if ((set == NULL) || (read == NULL) || (interval == NULL))
        return EINVAL;

    *interval = 0;

    for (size_t i = set->num; i-- > 0;) {
        const mdb_fileset_file_t *file = set->files[i];
        if (!fileset_has_key(file, metric, id))
            continue;

        mdb_datafile_strip_t strip;
        int status = fileset_strip(read, file, metric, id, UINT64_MAX, &strip);
        if ((status == ENOENT) || (status == EBADMSG))
            continue;
        if (status != 0)
            return status;

        *interval = strip.interval;
        return 0;
    }

    return 0;
}
