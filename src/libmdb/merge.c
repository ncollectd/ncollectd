// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/common.h"

#include <errno.h>
#include <time.h>

#include "libmdb/block.h"
#include "libmdb/datafile.h"
#include "libmdb/merge.h"

/* Bytes of the strips of a file that are read at once */
#define MERGE_BUFFER (128 * 1024)

/* Series between two looks at the clock and at the stop */
#define MERGE_CHECK_KEYS 256

/* A block has less than this time, in milliseconds */
#define MERGE_BLOCK_SPAN (UINT64_C(1) << 32)

/* A file that is read: its strips one after another. */
typedef struct {
    const mdb_fileset_file_t *file;
    mdb_datafile_cursor_t cursor;
    bool end;             /* it has no more strips */
    bool has;             /* it has a strip of the series that is merged */
    mdb_datafile_strip_t strip;
    uint64_t strips_end;  /* where its strips end */
    uint8_t *buf;
    size_t buf_alloc;
    uint64_t buf_offset;  /* of the first byte of the buffer in the file */
    size_t buf_len;
} merge_input_t;

/* Points that were decoded, with the type of every one. */
typedef struct {
    size_t num;
    size_t alloc;
    uint64_t *times;
    mdb_point_value_t *values;
    uint8_t *types;
} merge_points_t;

typedef struct {
    const mdb_merge_params_t *params;
    mdb_merge_result_t *result;
    merge_input_t *inputs;
    size_t num;
    size_t chunk_strips;
    size_t small;
    size_t target;
    /* the file that is written */
    mdb_datafile_params_t fparams;
    uint32_t day;
    mdb_datafile_writer_t *writer;
    uint16_t chunk;
    size_t strips;
    size_t files_alloc;
    /* The small blocks that are joined: their points, that are of one type.
     * If they are the ones of only one block, as it was, the block is. */
    merge_points_t pend;
    size_t pend_blocks;
    bool pend_changed;
    mdb_block_view_t pend_view;
    /* the points of a series that has to be sorted, and the ones of a strip */
    merge_points_t all;
    merge_points_t part;
    struct timespec started;
} merge_t;

void mdb_merge_result_reset(mdb_merge_result_t *result)
{
    if (result == NULL)
        return;

    free(result->files);
    *result = (mdb_merge_result_t){0};
}

static void merge_points_free(merge_points_t *points)
{
    free(points->times);
    free(points->values);
    free(points->types);
    *points = (merge_points_t){0};
}

static int merge_points_grow(merge_points_t *points, size_t num)
{
    if (num <= points->alloc)
        return 0;

    size_t alloc = points->alloc == 0 ? 2048 : points->alloc;
    while (alloc < num)
        alloc *= 2;

    uint64_t *times = realloc(points->times, alloc * sizeof(*times));
    if (times == NULL)
        return ENOMEM;
    points->times = times;

    mdb_point_value_t *values = realloc(points->values, alloc * sizeof(*values));
    if (values == NULL)
        return ENOMEM;
    points->values = values;

    uint8_t *types = realloc(points->types, alloc * sizeof(*types));
    if (types == NULL)
        return ENOMEM;
    points->types = types;

    points->alloc = alloc;

    return 0;
}

/* Read the strip of the cursor of a file, and check it. The strips are read
 * in the order of the file: many of them with every read. */
static int merge_input_read(merge_input_t *in)
{
    uint64_t offset = in->cursor.offset;
    uint64_t size = in->cursor.size;

    if ((offset > in->strips_end) || (size > (in->strips_end - offset)) || (size > (SIZE_MAX / 2)))
        return EBADMSG;

    if ((offset < in->buf_offset) || ((offset + size) > (in->buf_offset + in->buf_len))) {
        uint64_t want = MAX(size, (uint64_t)MERGE_BUFFER);
        if (want > (in->strips_end - offset))
            want = in->strips_end - offset;

        if (want > in->buf_alloc) {
            uint8_t *buf = realloc(in->buf, (size_t)want);
            if (buf == NULL)
                return ENOMEM;
            in->buf = buf;
            in->buf_alloc = (size_t)want;
        }

        /* what was read is not read again: the cache does not keep it */
        if (in->buf_len > 0)
            mdb_datafile_advise(in->file->file, in->buf_offset, in->buf_len,
                                MDB_IO_ADVISE_DONTNEED);

        int status = mdb_datafile_pread(in->file->file, in->buf, (size_t)want, offset);
        if (status != 0) {
            in->buf_len = 0;
            return status;
        }

        in->buf_offset = offset;
        in->buf_len = (size_t)want;
    }

    return mdb_datafile_strip_parse(in->file->file, in->cursor.key,
                                    in->buf + (size_t)(offset - in->buf_offset), (size_t)size,
                                    &in->strip);
}

static int merge_tmp_path(const merge_t *merge, char *buf, size_t buf_size)
{
    int len = snprintf(buf, buf_size,
                       "%s/tmp/merge-L%u-" MDB_NAME_SEQ "-" MDB_NAME_SEQ "-%08" PRIu32 "-"
                       MDB_NAME_CHUNK ".dat",
                       merge->params->dir, (unsigned int)merge->fparams.level,
                       merge->fparams.seq_min, merge->fparams.seq_max, merge->day,
                       (unsigned int)merge->chunk);

    return (len < 0) || ((size_t)len >= buf_size) ? ENAMETOOLONG : 0;
}

/* End the file that is written: it is durable, and it has its name in the
 * directory of its partition. */
static int merge_out_finish(merge_t *merge, bool last)
{
    mdb_merge_result_t *result = merge->result;
    mdb_datafile_writer_t *writer = merge->writer;
    merge->writer = NULL;

    mdb_manifest_data_t data = {.partition = merge->day, .level = merge->fparams.level,
                                .seq_min = merge->fparams.seq_min,
                                .seq_max = merge->fparams.seq_max, .chunk = merge->chunk};
    char path[4096];

    int status = mdb_manifest_data_path(merge->params->dir, &data, path, sizeof(path));
    if ((status == 0) && (result->files_num == merge->files_alloc)) {
        size_t alloc = merge->files_alloc == 0 ? 4 : merge->files_alloc * 2;
        mdb_manifest_data_t *files = realloc(result->files, alloc * sizeof(*files));
        if (files == NULL) {
            status = ENOMEM;
        } else {
            result->files = files;
            merge->files_alloc = alloc;
        }
    }

    if (status != 0) {
        mdb_datafile_writer_abort(writer);
        return status;
    }

    mdb_datafile_info_t info;
    status = mdb_datafile_writer_finish(writer, last, path, &info);
    if (status != 0)
        return status;

    data.size = info.size;
    data.footer_crc = info.footer_crc;
    result->files[result->files_num++] = data;

    result->bytes_out += info.size;
    result->strips_out += info.strips;
    result->blocks_out += info.blocks;
    result->points_out += info.points;

    merge->chunk++;
    merge->strips = 0;

    return 0;
}

/* Start the strip of a series in the file that is written, or in a new one
 * if that one has all the strips of a chunk. */
static int merge_out_strip(merge_t *merge, mdb_datafile_key_t key, uint64_t interval)
{
    if ((merge->writer != NULL) && (merge->strips >= merge->chunk_strips)) {
        int status = merge_out_finish(merge, false);
        if (status != 0)
            return status;
    }

    if (merge->writer == NULL) {
        char tmp[4096];
        merge->fparams.chunk = merge->chunk;

        int status = merge_tmp_path(merge, tmp, sizeof(tmp));
        if (status == 0)
            status = mdb_datafile_writer_open(merge->params->io, tmp, &merge->fparams,
                                              &merge->writer);
        if (status != 0)
            return status;
    }

    merge->strips++;

    return mdb_datafile_writer_strip(merge->writer, key.metric, key.id, interval);
}

/* Write points of one type as a block. */
static int merge_out_points(merge_t *merge, uint8_t type, size_t num, const uint64_t *times,
                            const mdb_point_value_t *values)
{
    mdb_block_t *block = mdb_block_encode((mdb_value_type_t)type, num, times, values);
    if (block == NULL)
        return errno == ENOMEM ? ENOMEM : EBADMSG;

    mdb_block_view_t view = mdb_block_view(block);
    int status = mdb_datafile_writer_block(merge->writer, &view);

    free(block);

    return status;
}

/* Write the small blocks that were joined. */
static int merge_pend_flush(merge_t *merge)
{
    merge_points_t *pend = &merge->pend;
    int status = 0;

    if (pend->num == 0)
        return 0;

    if ((merge->pend_blocks == 1) && !merge->pend_changed) {
        /* there was no other one to join it with */
        status = mdb_datafile_writer_block(merge->writer, &merge->pend_view);
        merge->result->blocks_copied++;
    } else {
        status = merge_out_points(merge, pend->types[0], pend->num, pend->times, pend->values);
    }

    pend->num = 0;
    merge->pend_blocks = 0;
    merge->pend_changed = false;

    return status;
}

/* A block of a series whose blocks are sorted by time: it is written as it
 * is, or it is joined with the small ones before it. */
static int merge_block(merge_t *merge, const mdb_block_view_t *view)
{
    merge_points_t *pend = &merge->pend;

    if (pend->num > 0) {
        bool join = (view->num < merge->small) && (view->type == pend->types[0]) &&
                    ((pend->num + view->num) <= MDB_BLOCK_MAX_POINTS) &&
                    ((view->time + view->span - pend->times[0]) < MERGE_BLOCK_SPAN);
        if (!join) {
            int status = merge_pend_flush(merge);
            if (status != 0)
                return status;
        }
    }

    if (view->num >= merge->small) {
        merge->result->blocks_copied++;
        return mdb_datafile_writer_block(merge->writer, view);
    }

    int status = merge_points_grow(pend, pend->num + view->num);
    if (status != 0)
        return status;

    /* a point with the time of the last one replaces it */
    size_t at = pend->num;
    if ((at > 0) && (pend->times[at - 1] == view->time)) {
        at--;
        merge->pend_changed = true;
    }

    if (mdb_block_view_decode(view, pend->times + at, pend->values + at) != 0)
        return EBADMSG;

    if (pend->num == 0) {
        merge->pend_view = *view;
        pend->types[0] = view->type;
    }
    pend->num = at + view->num;
    merge->pend_blocks++;

    if (pend->num >= merge->target)
        return merge_pend_flush(merge);

    return 0;
}

/* Decode all the points of a strip, with their types. */
static int merge_strip_points(merge_points_t *points, const mdb_datafile_strip_t *strip)
{
    mdb_datafile_blocks_t blocks;
    mdb_block_view_t view;
    int status = 0;

    points->num = 0;
    mdb_datafile_strip_blocks(strip, &blocks);

    while ((status = mdb_datafile_blocks_next(&blocks, &view)) == 0) {
        status = merge_points_grow(points, points->num + view.num);
        if (status != 0)
            return status;

        /* in a strip the time grows */
        if ((points->num > 0) && (view.time <= points->times[points->num - 1]))
            return EBADMSG;

        if (mdb_block_view_decode(&view, points->times + points->num,
                                  points->values + points->num) != 0)
            return EBADMSG;

        memset(points->types + points->num, view.type, view.num);
        points->num += view.num;
    }

    return status == ENOENT ? 0 : status;
}

/* Add the points of a strip, that are sorted, to the ones of the strips
 * before it: if both have a point with the same time the one of the strip
 * is kept. */
static int merge_points_add(merge_points_t *all, const merge_points_t *part)
{
    size_t n = part->num;
    if (n == 0)
        return 0;

    int status = merge_points_grow(all, all->num + n);
    if (status != 0)
        return status;

    if ((all->num == 0) || (part->times[0] > all->times[all->num - 1])) {
        memcpy(all->times + all->num, part->times, n * sizeof(*all->times));
        memcpy(all->values + all->num, part->values, n * sizeof(*all->values));
        memcpy(all->types + all->num, part->types, n * sizeof(*all->types));
        all->num += n;
        return 0;
    }

    /* From the end, in the same arrays: there is room for all of them */
    size_t a = all->num;
    size_t b = n;
    size_t out = all->num + n;
    while (b > 0) {
        if ((a > 0) && (all->times[a - 1] > part->times[b - 1])) {
            out--;
            a--;
            all->times[out] = all->times[a];
            all->values[out] = all->values[a];
            all->types[out] = all->types[a];
            continue;
        }

        if ((a > 0) && (all->times[a - 1] == part->times[b - 1]))
            a--;

        out--;
        b--;
        all->times[out] = part->times[b];
        all->values[out] = part->values[b];
        all->types[out] = part->types[b];
    }

    /* the points that were replaced left a hole after the first a points */
    if (out > a) {
        size_t moved = all->num + n - out;
        memmove(all->times + a, all->times + out, moved * sizeof(*all->times));
        memmove(all->values + a, all->values + out, moved * sizeof(*all->values));
        memmove(all->types + a, all->types + out, moved * sizeof(*all->types));
        all->num = a + moved;
    } else {
        all->num += n;
    }

    return 0;
}

/* The series has a block that starts before the end of the one before it:
 * all its points are decoded and sorted, and written in new blocks. */
static int merge_series_sorted(merge_t *merge)
{
    merge_points_t *all = &merge->all;

    all->num = 0;

    for (size_t i = 0; i < merge->num; i++) {
        merge_input_t *in = &merge->inputs[i];
        if (!in->has)
            continue;

        int status = merge_strip_points(&merge->part, &in->strip);
        if (status == 0)
            status = merge_points_add(all, &merge->part);
        if (status != 0) {
            if (status == EBADMSG)
                merge->result->damaged = i;
            return status;
        }
    }

    size_t first = 0;
    while (first < all->num) {
        size_t end = first + 1;
        while ((end < all->num) && ((end - first) < merge->target) &&
               (all->types[end] == all->types[first]) &&
               ((all->times[end] - all->times[first]) < MERGE_BLOCK_SPAN))
            end++;

        int status = merge_out_points(merge, all->types[first], end - first, all->times + first,
                                      all->values + first);
        if (status != 0)
            return status;

        first = end;
    }

    return 0;
}

/* The series of a key: the files that have it have their cursors in it. */
static int merge_series(merge_t *merge, mdb_datafile_key_t key)
{
    mdb_merge_result_t *result = merge->result;
    const mdb_merge_params_t *params = merge->params;

    uint64_t strips = 0;
    for (size_t i = 0; i < merge->num; i++)
        strips += merge->inputs[i].has ? 1 : 0;
    result->strips_in += strips;

    mdb_merge_series_t what = MERGE_SERIES_KEEP;
    if (params->series != NULL)
        what = params->series(params->ctx, key.id);

    if (what == MERGE_SERIES_REMOVED) {
        result->removed += strips;
        return 0;
    }
    if (what == MERGE_SERIES_UNKNOWN)
        result->unknown += strips;

    /* Its strips, and if their blocks are sorted by time: they are when
     * every strip has the points that came after the ones of the strip
     * before it */
    bool sorted = true;
    bool any = false;
    uint64_t last = 0;
    uint64_t interval = 0;

    for (size_t i = 0; i < merge->num; i++) {
        merge_input_t *in = &merge->inputs[i];
        if (!in->has)
            continue;

        int status = merge_input_read(in);
        if (status == 0) {
            mdb_datafile_blocks_t blocks;
            mdb_block_view_t view;

            mdb_datafile_strip_blocks(&in->strip, &blocks);
            while ((status = mdb_datafile_blocks_next(&blocks, &view)) == 0) {
                if (any && (view.time < last))
                    sorted = false;
                last = view.time + view.span;
                any = true;
                result->blocks_in++;
                result->points_in += view.num;
            }
            if (status == ENOENT)
                status = 0;
        }

        if (status != 0) {
            if (status == EBADMSG)
                result->damaged = i;
            return status;
        }

        result->bytes_in += in->cursor.size;
        /* the one of the newest strip */
        interval = in->strip.interval;
    }

    if (!any)
        return 0;

    int status = merge_out_strip(merge, key, interval);
    if (status != 0)
        return status;

    if (!sorted) {
        result->sorted++;
        return merge_series_sorted(merge);
    }

    for (size_t i = 0; i < merge->num; i++) {
        merge_input_t *in = &merge->inputs[i];
        if (!in->has)
            continue;

        mdb_datafile_blocks_t blocks;
        mdb_block_view_t view;

        mdb_datafile_strip_blocks(&in->strip, &blocks);
        while ((status = mdb_datafile_blocks_next(&blocks, &view)) == 0) {
            status = merge_block(merge, &view);
            if (status != 0)
                break;
        }

        if (status != ENOENT) {
            if (status == EBADMSG)
                result->damaged = i;
            return status;
        }
    }

    return merge_pend_flush(merge);
}

/* Wait if more bytes were read than the ones of the limit, and say if the
 * merge has to be left. */
static int merge_pace(merge_t *merge)
{
    const mdb_merge_params_t *params = merge->params;

    while (true) {
        if ((params->stop != NULL) && __atomic_load_n(params->stop, __ATOMIC_RELAXED))
            return ECANCELED;

        if (params->io_limit == 0)
            return 0;

        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        double elapsed = (double)(now.tv_sec - merge->started.tv_sec) +
                         (double)(now.tv_nsec - merge->started.tv_nsec) / 1e9;
        double ahead = (double)merge->result->bytes_in / (double)params->io_limit - elapsed;
        if (ahead <= 0.0)
            return 0;

        /* not all at once: the stop is looked at */
        if (ahead > 0.2)
            ahead = 0.2;
        struct timespec wait = {.tv_sec = 0, .tv_nsec = (long)(ahead * 1e9)};
        nanosleep(&wait, NULL);
    }
}

static int merge_run(merge_t *merge)
{
    for (size_t i = 0; i < merge->num; i++) {
        merge_input_t *in = &merge->inputs[i];

        int status = mdb_datafile_cursor_first(&in->cursor);
        if (status == ENOENT) {
            in->end = true;
        } else if (status != 0) {
            if (status == EBADMSG)
                merge->result->damaged = i;
            return status;
        }

        mdb_datafile_advise(in->file->file, 0, in->strips_end, MDB_IO_ADVISE_SEQUENTIAL);
    }

    uint64_t keys = 0;

    while (true) {
        /* The smallest key of the ones that the files have next: most of
         * the times all the files have it */
        mdb_datafile_key_t key = {0};
        bool any = false;

        for (size_t i = 0; i < merge->num; i++) {
            const merge_input_t *in = &merge->inputs[i];
            if (in->end)
                continue;
            if (!any || (mdb_datafile_key_cmp(in->cursor.key, key) < 0))
                key = in->cursor.key;
            any = true;
        }

        if (!any)
            break;

        for (size_t i = 0; i < merge->num; i++) {
            merge_input_t *in = &merge->inputs[i];
            in->has = !in->end && (mdb_datafile_key_cmp(in->cursor.key, key) == 0);
        }

        int status = merge_series(merge, key);
        if (status != 0)
            return status;

        for (size_t i = 0; i < merge->num; i++) {
            merge_input_t *in = &merge->inputs[i];
            if (!in->has)
                continue;

            status = mdb_datafile_cursor_next(&in->cursor);
            if (status == ENOENT) {
                in->end = true;
            } else if (status != 0) {
                if (status == EBADMSG)
                    merge->result->damaged = i;
                return status;
            }
        }

        if ((++keys % MERGE_CHECK_KEYS) == 0) {
            status = merge_pace(merge);
            if (status != 0)
                return status;
        }
    }

    if (merge->writer != NULL) {
        int status = merge_out_finish(merge, true);
        if (status != 0)
            return status;
    }

    if (merge->result->files_num == 0)
        return 0;

    /* the names of the files are durable */
    char dir[4096];
    int len = snprintf(dir, sizeof(dir), "%s/data/%08" PRIu32, merge->params->dir, merge->day);
    if ((len < 0) || ((size_t)len >= sizeof(dir)))
        return ENAMETOOLONG;

    return mdb_io_sync_dir(merge->params->io, dir);
}

int mdb_merge_files(const mdb_merge_params_t *params, mdb_fileset_file_t *const *files, size_t num,
                    mdb_merge_result_t *result)
{
    if (result != NULL)
        *result = (mdb_merge_result_t){0};

    if ((params == NULL) || (params->io == NULL) || (params->dir == NULL) ||
        (params->uuid == NULL) || (files == NULL) || (num == 0) || (result == NULL) ||
        (params->level >= DATAFILE_LEVELS))
        return EINVAL;

    for (size_t i = 0; i < num; i++) {
        if ((files[i] == NULL) || (files[i]->file == NULL) ||
            (files[i]->start != files[0]->start) || (files[i]->end != files[0]->end))
            return EINVAL;
    }

    if (files[0]->end <= files[0]->start)
        return EINVAL;

    merge_t merge = {.params = params, .result = result, .num = num,
                     .chunk_strips = params->chunk_strips > 0 ? params->chunk_strips
                                                              : MERGE_CHUNK_STRIPS,
                     .small = params->block_small > 0 ? params->block_small : MERGE_BLOCK_SMALL,
                     .target = params->block_points > 0 ? params->block_points
                                                        : MERGE_BLOCK_POINTS,
                     .day = files[0]->data.partition};

    if (merge.target > MDB_BLOCK_MAX_POINTS)
        merge.target = MDB_BLOCK_MAX_POINTS;
    if (merge.small > merge.target)
        merge.small = merge.target;

    merge.fparams = (mdb_datafile_params_t){.seq_min = files[0]->data.seq_min,
                                            .seq_max = files[0]->data.seq_max,
                                            .level = params->level,
                                            .partition_start = files[0]->start,
                                            .partition_duration = files[0]->end - files[0]->start,
                                            .created = params->now};
    memcpy(merge.fparams.uuid, params->uuid, sizeof(merge.fparams.uuid));
    for (size_t i = 1; i < num; i++) {
        if (files[i]->data.seq_min < merge.fparams.seq_min)
            merge.fparams.seq_min = files[i]->data.seq_min;
        if (files[i]->data.seq_max > merge.fparams.seq_max)
            merge.fparams.seq_max = files[i]->data.seq_max;
    }

    merge.inputs = calloc(num, sizeof(*merge.inputs));
    if (merge.inputs == NULL)
        return ENOMEM;

    for (size_t i = 0; i < num; i++) {
        merge_input_t *in = &merge.inputs[i];
        in->file = files[i];
        in->strips_end = mdb_datafile_info(files[i]->file)->dir_offset;
        mdb_datafile_cursor_init(&in->cursor, files[i]->file);
    }

    clock_gettime(CLOCK_MONOTONIC, &merge.started);

    int status = merge_run(&merge);

    if (status != 0) {
        /* nothing is left: the file that was not finished and the ones
         * that were */
        if (merge.writer != NULL)
            mdb_datafile_writer_abort(merge.writer);

        for (size_t i = 0; i < result->files_num; i++) {
            char path[4096];
            if (mdb_manifest_data_path(params->dir, &result->files[i], path, sizeof(path)) == 0)
                mdb_io_unlink(params->io, path);
        }
        sfree(&result->files);
        result->files_num = 0;
    }

    for (size_t i = 0; i < num; i++)
        free(merge.inputs[i].buf);
    free(merge.inputs);

    merge_points_free(&merge.pend);
    merge_points_free(&merge.all);
    merge_points_free(&merge.part);

    return status;
}
