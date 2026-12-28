// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/merge.h"
#include "libmdb/block.h"
#include "libmdb/test/io_mem.h"
#include "libmdb/test/sweep.h"
#include "libtest/testing.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The partition of the tests: the day 2026-12-31 UTC */
#define P_START 1798675200000ULL
#define DAY 86400000ULL
#define P_DAY 20261231

#define MAX_SERIES 48
#define MAX_FILES 16

static const uint8_t test_uuid[DATAFILE_UUID_SIZE] = {0, 1, 2, 3, 4, 5, 6, 7,
                                                      8, 9, 10, 11, 12, 13, 14, 15};

static uint64_t rnd_state = 0x9e3779b97f4a7c15ULL;

static uint64_t rnd(void)
{
    rnd_state ^= rnd_state << 13;
    rnd_state ^= rnd_state >> 7;
    rnd_state ^= rnd_state << 17;
    return rnd_state;
}

/* What the files have to have: the points of every series sorted by time,
 * and with the same time the one that was written last. */
typedef struct {
    uint64_t time;
    mdb_point_value_t value;
    uint8_t type;
} point_t;

typedef struct {
    uint32_t metric;
    uint64_t id;
    uint64_t interval; /* of its last strip */
    size_t num;
    size_t alloc;
    point_t *points;
} model_series_t;

typedef struct {
    mdb_io_t *io;
    size_t num;
    mdb_fileset_file_t *files[MAX_FILES];
    uint64_t seq;
    size_t series_num;
    model_series_t series[MAX_SERIES];
    /* the file that is written */
    mdb_datafile_writer_t *writer;
    model_series_t *strip;
    int fails;
} fx_t;

static int fx_init(fx_t *fx)
{
    memset(fx, 0, sizeof(*fx));
    fx->seq = 1;

    fx->io = mdb_io_mem_new();
    if (fx->io == NULL)
        return -1;

    if ((mdb_io_mkdir(fx->io, "db") != 0) || (mdb_io_mkdir(fx->io, "db/tmp") != 0) ||
        (mdb_io_mkdir(fx->io, "db/data") != 0) || (mdb_io_mkdir(fx->io, "db/data/20261231") != 0))
        return -1;

    return 0;
}

static void fx_destroy(fx_t *fx)
{
    for (size_t i = 0; i < fx->num; i++)
        mdb_fileset_file_unref(fx->files[i]);
    for (size_t i = 0; i < fx->series_num; i++)
        free(fx->series[i].points);
    if (fx->io != NULL)
        mdb_io_mem_free(fx->io);
    memset(fx, 0, sizeof(*fx));
}

static model_series_t *fx_series(fx_t *fx, uint32_t metric, uint64_t id)
{
    for (size_t i = 0; i < fx->series_num; i++) {
        if ((fx->series[i].metric == metric) && (fx->series[i].id == id))
            return &fx->series[i];
    }

    if (fx->series_num == MAX_SERIES)
        return NULL;

    model_series_t *series = &fx->series[fx->series_num++];
    *series = (model_series_t){.metric = metric, .id = id};

    return series;
}

static void model_point(fx_t *fx, model_series_t *series, point_t point)
{
    if (series->num == series->alloc) {
        size_t alloc = series->alloc == 0 ? 256 : series->alloc * 2;
        point_t *points = realloc(series->points, alloc * sizeof(*points));
        if (points == NULL) {
            fx->fails++;
            return;
        }
        series->points = points;
        series->alloc = alloc;
    }

    /* most of the times it is the last one */
    size_t pos = series->num;
    while ((pos > 0) && (series->points[pos - 1].time > point.time))
        pos--;

    if ((pos > 0) && (series->points[pos - 1].time == point.time)) {
        series->points[pos - 1] = point;
        return;
    }

    memmove(series->points + pos + 1, series->points + pos,
            (series->num - pos) * sizeof(*series->points));
    series->points[pos] = point;
    series->num++;
}

/* A file of a flush, with the next sequence: its strips are given sorted by
 * key, and the blocks of every one sorted by time. */
static void fx_file_begin(fx_t *fx)
{
    mdb_datafile_params_t params = {.seq_min = fx->seq, .seq_max = fx->seq, .level = 0,
                                    .partition_start = P_START, .partition_duration = DAY,
                                    .created = P_START + 1000};
    memcpy(params.uuid, test_uuid, sizeof(params.uuid));

    if (mdb_datafile_writer_open(fx->io, "db/tmp/input.dat", &params, &fx->writer) != 0)
        fx->fails++;
}

static void fx_strip(fx_t *fx, uint32_t metric, uint64_t id, uint64_t interval)
{
    fx->strip = fx_series(fx, metric, id);
    if (fx->strip == NULL) {
        fx->fails++;
        return;
    }
    fx->strip->interval = interval;

    if (mdb_datafile_writer_strip(fx->writer, metric, id, interval) != 0)
        fx->fails++;
}

/* A block of num points of a type: the first one at start, and every one
 * step milliseconds after the one before it. */
static void fx_block(fx_t *fx, mdb_value_type_t type, size_t num, uint64_t start, uint64_t step)
{
    static uint64_t times[MDB_BLOCK_MAX_POINTS];
    static mdb_point_value_t values[MDB_BLOCK_MAX_POINTS];

    if ((fx->strip == NULL) || (num == 0) || (num > MDB_BLOCK_MAX_POINTS)) {
        fx->fails++;
        return;
    }

    uint64_t base = rnd() % 100000;
    for (size_t i = 0; i < num; i++) {
        times[i] = start + i * step;

        switch (type) {
        case MDB_VALUE_TYPE_GAUGE_FLOAT64:
        case MDB_VALUE_TYPE_COUNTER_FLOAT64:
            values[i].float64 = (double)(base + rnd() % 1000) / 8.0;
            break;
        case MDB_VALUE_TYPE_GAUGE_INT64:
            values[i].int64 = (int64_t)(base + rnd() % 1000) - 50000;
            break;
        case MDB_VALUE_TYPE_COUNTER_UINT64:
            base += rnd() % 50;
            values[i].uint64 = base;
            break;
        case MDB_VALUE_TYPE_INFO:
            values[i].uint64 = 1;
            break;
        case MDB_VALUE_TYPE_STATE_SET:
            /* a mask, that changes few times */
            if ((i == 0) || ((rnd() % 16) == 0))
                base = rnd();
            values[i].uint64 = base;
            break;
        }

        model_point(fx, fx->strip, (point_t){.time = times[i], .value = values[i],
                                             .type = (uint8_t)type});
    }

    mdb_block_t *block = mdb_block_encode(type, num, times, values);
    if (block == NULL) {
        fx->fails++;
        return;
    }

    mdb_block_view_t view = mdb_block_view(block);
    if (mdb_datafile_writer_block(fx->writer, &view) != 0)
        fx->fails++;
    free(block);
}

static void fx_file_end(fx_t *fx)
{
    mdb_manifest_data_t data = {.partition = P_DAY, .level = 0, .seq_min = fx->seq,
                                .seq_max = fx->seq};
    char path[256];
    mdb_datafile_info_t info;

    if ((fx->num == MAX_FILES) ||
        (mdb_manifest_data_path("db", &data, path, sizeof(path)) != 0) ||
        (mdb_datafile_writer_finish(fx->writer, true, path, &info) != 0)) {
        fx->fails++;
        fx->writer = NULL;
        return;
    }
    fx->writer = NULL;

    data.size = info.size;
    data.footer_crc = info.footer_crc;
    if (mdb_fileset_file_open(fx->io, "db", test_uuid, &data, false, &fx->files[fx->num]) != 0) {
        fx->fails++;
        return;
    }

    fx->num++;
    fx->seq++;
}

static mdb_merge_params_t fx_params(const fx_t *fx, uint8_t level)
{
    return (mdb_merge_params_t){.io = fx->io, .dir = "db", .uuid = test_uuid, .level = level,
                                .now = P_START + 5000};
}

/* Number of entries of a directory. */
static size_t dir_entries(mdb_io_t *io, const char *path)
{
    mdb_io_list_t list = {0};
    size_t num = 0;

    if (mdb_io_list(io, path, &list) == 0)
        num = list.num;
    mdb_io_list_free(&list);

    return num;
}

/* What the series that are removed, or that nobody knows, are: the ones
 * whose ID is a multiple of a number. */
typedef struct {
    uint64_t removed;
    uint64_t unknown;
} which_t;

static mdb_merge_series_t which_series(void *ctx, uint64_t id)
{
    const which_t *which = ctx;

    if ((which->removed != 0) && ((id % which->removed) == 0))
        return MERGE_SERIES_REMOVED;
    if ((which->unknown != 0) && ((id % which->unknown) == 0))
        return MERGE_SERIES_UNKNOWN;

    return MERGE_SERIES_KEEP;
}

/* The files that a merge wrote have the points of the model, every series
 * in one strip of one of them, with blocks whose times grow. Returns the
 * number of things that are wrong. files, if it is not NULL, has them open:
 * the caller releases them. */
static int check_output(fx_t *fx, const mdb_merge_result_t *res, uint8_t level, uint64_t seq_min,
                        uint64_t seq_max, const which_t *which, mdb_fileset_file_t **files)
{
    static uint64_t times[MDB_BLOCK_MAX_POINTS];
    static mdb_point_value_t values[MDB_BLOCK_MAX_POINTS];
    mdb_fileset_file_t *open[MAX_FILES] = {0};
    int fails = 0;

    if (res->files_num > MAX_FILES)
        return 1;

    uint64_t strips = 0;
    uint64_t points = 0;
    uint64_t blocks = 0;

    for (size_t i = 0; i < res->files_num; i++) {
        const mdb_manifest_data_t *data = &res->files[i];
        char path[256];

        if ((data->partition != P_DAY) || (data->level != level) || (data->seq_min != seq_min) ||
            (data->seq_max != seq_max) || (data->chunk != i))
            fails++;

        if ((mdb_manifest_data_path("db", data, path, sizeof(path)) != 0) ||
            (mdb_datafile_check(fx->io, path, test_uuid, NULL, NULL) != 0) ||
            (mdb_fileset_file_open(fx->io, "db", test_uuid, data, false, &open[i]) != 0)) {
            fails++;
            continue;
        }

        const mdb_datafile_info_t *info = mdb_datafile_info(open[i]->file);
        strips += info->strips;
        points += info->points;
        blocks += info->blocks;
        /* only the last one says that it is */
        if (info->last_chunk != ((i + 1) == res->files_num))
            fails++;
        /* the chunks have keys that grow */
        if ((i > 0) && (open[i - 1] != NULL) &&
            (mdb_datafile_key_cmp(mdb_datafile_info(open[i - 1]->file)->last_key,
                                  info->first_key) >= 0))
            fails++;
    }

    uint64_t model_strips = 0;
    uint64_t model_points = 0;
    uint8_t *buf = NULL;
    size_t buf_size = 0;

    for (size_t s = 0; s < fx->series_num; s++) {
        const model_series_t *series = &fx->series[s];
        bool removed = (which != NULL) &&
                       (which_series((void *)(uintptr_t)which, series->id) == MERGE_SERIES_REMOVED);

        size_t found = 0;
        for (size_t i = 0; i < res->files_num; i++) {
            if (open[i] == NULL)
                continue;

            mdb_datafile_cursor_t cursor;
            mdb_datafile_strip_t strip;
            mdb_datafile_cursor_init(&cursor, open[i]->file);
            if (mdb_datafile_cursor_find(&cursor, series->metric, series->id) != 0)
                continue;
            found++;

            if (mdb_datafile_strip_read(&cursor, &buf, &buf_size, &strip) != 0) {
                fails++;
                continue;
            }
            if (strip.interval != series->interval)
                fails++;

            mdb_datafile_blocks_t iter;
            mdb_block_view_t view;
            size_t pos = 0;
            int status = 0;
            mdb_datafile_strip_blocks(&strip, &iter);
            while ((status = mdb_datafile_blocks_next(&iter, &view)) == 0) {
                if (mdb_block_view_decode(&view, times, values) != 0) {
                    fails++;
                    break;
                }
                for (size_t p = 0; p < view.num; p++, pos++) {
                    if (pos >= series->num) {
                        fails++;
                        break;
                    }
                    const point_t *point = &series->points[pos];
                    if ((point->time != times[p]) || (point->type != view.type) ||
                        (point->value.uint64 != values[p].uint64))
                        fails++;
                }
            }
            if ((status != ENOENT) || (pos != series->num))
                fails++;
        }

        if (found != (removed ? 0 : 1))
            fails++;
        if (!removed) {
            model_strips++;
            model_points += series->num;
        }
    }
    free(buf);

    if ((strips != model_strips) || (points != model_points) || (strips != res->strips_out) ||
        (points != res->points_out) || (blocks != res->blocks_out))
        fails++;

    for (size_t i = 0; i < res->files_num; i++) {
        if (files != NULL)
            files[i] = open[i];
        else
            mdb_fileset_file_unref(open[i]);
    }

    return fails;
}

/* What a query reads of every series is the same with the files that were
 * merged and with the ones that the merge wrote. */
static int check_read(fx_t *fx, mdb_fileset_file_t *const *inputs, size_t inputs_num,
                      mdb_fileset_file_t *const *outputs, size_t outputs_num, const which_t *which)
{
    mdb_fileset_t *before = mdb_fileset_create(NULL, inputs, inputs_num);
    mdb_fileset_t *after = mdb_fileset_create(NULL, outputs, outputs_num);
    mdb_fileset_read_t a = {0};
    mdb_fileset_read_t b = {0};
    int fails = 0;

    if ((before == NULL) || (after == NULL))
        fails++;

    for (size_t s = 0; (fails == 0) && (s < fx->series_num); s++) {
        const model_series_t *series = &fx->series[s];
        if ((which != NULL) &&
            (which_series((void *)(uintptr_t)which, series->id) == MERGE_SERIES_REMOVED))
            continue;

        if ((mdb_fileset_read(before, series->metric, series->id, P_START - 1, UINT64_MAX,
                              UINT64_MAX, 0, UINT64_MAX, 0, &a) != 0) ||
            (mdb_fileset_read(after, series->metric, series->id, P_START - 1, UINT64_MAX,
                              UINT64_MAX, 0, UINT64_MAX, 0, &b) != 0)) {
            fails++;
            break;
        }

        if ((a.num != b.num) || (a.num != series->num) ||
            (memcmp(a.times, b.times, a.num * sizeof(*a.times)) != 0) ||
            (memcmp(a.values, b.values, a.num * sizeof(*a.values)) != 0) ||
            (a.interval != b.interval))
            fails++;
        /* and it reads less strips */
        if ((b.strips != 1) || (a.strips < b.strips))
            fails++;
    }

    mdb_fileset_read_destroy(&a);
    mdb_fileset_read_destroy(&b);
    mdb_fileset_unref(before);
    mdb_fileset_unref(after);

    return fails;
}

/* Six flushes of some series: every one has its points after the ones of
 * the flush before. */
static void fx_flushes(fx_t *fx, size_t flushes, size_t series, size_t points)
{
    for (size_t f = 0; f < flushes; f++) {
        fx_file_begin(fx);
        for (size_t s = 0; s < series; s++) {
            uint32_t metric = 1 + (uint32_t)(s / 4);
            fx_strip(fx, metric, 100 + s, 5000);
            /* some series have more points, and blocks that are not small */
            size_t num = (s % 5 == 4) ? 600 : points + s % 7;
            uint64_t step = 100;
            fx_block(fx, s % 2 == 0 ? MDB_VALUE_TYPE_GAUGE_FLOAT64 : MDB_VALUE_TYPE_COUNTER_UINT64,
                     num, P_START + f * 1000 * step + s, step);
        }
        fx_file_end(fx);
    }
}

DEF_TEST(merge)
{
    fx_t fx;
    OK(fx_init(&fx) == 0);

    fx_flushes(&fx, 6, 20, 128);
    EXPECT_EQ_INT(0, fx.fails);
    EXPECT_EQ_INT(6, fx.num);

    mdb_merge_params_t params = fx_params(&fx, 1);
    mdb_merge_result_t res;
    EXPECT_EQ_INT(0, mdb_merge_files(&params, fx.files, fx.num, &res));

    EXPECT_EQ_INT(1, res.files_num);
    EXPECT_EQ_UINT64(120, res.strips_in);
    EXPECT_EQ_UINT64(20, res.strips_out);
    EXPECT_EQ_UINT64(120, res.blocks_in);
    EXPECT_EQ_UINT64(res.points_in, res.points_out);
    EXPECT_EQ_UINT64(0, res.sorted);
    EXPECT_EQ_UINT64(0, res.removed);
    EXPECT_EQ_UINT64(0, res.unknown);
    /* the blocks of 600 points are copied, 4 series with 6 of them, and the
     * other ones are joined: 6 of 128 to 134 points are one block */
    EXPECT_EQ_UINT64(24, res.blocks_copied);
    EXPECT_EQ_UINT64(24 + 16, res.blocks_out);
    OK(res.bytes_in > 0);
    OK(res.bytes_out > 0);
    /* less bytes than the files that were merged: a strip and not six,
     * bigger blocks, and the pages of only one file */
    uint64_t size_in = 0;
    for (size_t i = 0; i < fx.num; i++)
        size_in += fx.files[i]->data.size;
    OK(res.bytes_in < size_in);
    OK(res.bytes_out < size_in);
    EXPECT_EQ_UINT64(res.files[0].size, res.bytes_out);

    mdb_fileset_file_t *out[MAX_FILES] = {0};
    EXPECT_EQ_INT(0, check_output(&fx, &res, 1, 1, 6, NULL, out));
    EXPECT_EQ_INT(0, check_read(&fx, fx.files, fx.num, out, res.files_num, NULL));
    for (size_t i = 0; i < res.files_num; i++)
        mdb_fileset_file_unref(out[i]);

    /* nothing is left in tmp, and the files that were merged are there */
    EXPECT_EQ_INT(0, dir_entries(fx.io, "db/tmp"));
    EXPECT_EQ_INT(7, dir_entries(fx.io, "db/data/20261231"));

    mdb_merge_result_reset(&res);
    mdb_merge_result_reset(NULL);
    fx_destroy(&fx);

    return 0;
}

DEF_TEST(arguments)
{
    fx_t fx;
    OK(fx_init(&fx) == 0);
    fx_flushes(&fx, 2, 3, 10);
    EXPECT_EQ_INT(0, fx.fails);

    mdb_merge_params_t params = fx_params(&fx, 1);
    mdb_merge_result_t res;

    EXPECT_EQ_INT(EINVAL, mdb_merge_files(NULL, fx.files, fx.num, &res));
    EXPECT_EQ_INT(EINVAL, mdb_merge_files(&params, NULL, fx.num, &res));
    EXPECT_EQ_INT(EINVAL, mdb_merge_files(&params, fx.files, 0, &res));
    EXPECT_EQ_INT(EINVAL, mdb_merge_files(&params, fx.files, fx.num, NULL));

    mdb_merge_params_t bad = params;
    bad.io = NULL;
    EXPECT_EQ_INT(EINVAL, mdb_merge_files(&bad, fx.files, fx.num, &res));
    bad = params;
    bad.dir = NULL;
    EXPECT_EQ_INT(EINVAL, mdb_merge_files(&bad, fx.files, fx.num, &res));
    bad = params;
    bad.uuid = NULL;
    EXPECT_EQ_INT(EINVAL, mdb_merge_files(&bad, fx.files, fx.num, &res));
    bad = params;
    bad.level = DATAFILE_LEVELS;
    EXPECT_EQ_INT(EINVAL, mdb_merge_files(&bad, fx.files, fx.num, &res));

    mdb_fileset_file_t *files[2] = {fx.files[0], NULL};
    EXPECT_EQ_INT(EINVAL, mdb_merge_files(&params, files, 2, &res));

    /* one file alone is a merge too: its small blocks are joined */
    EXPECT_EQ_INT(0, mdb_merge_files(&params, fx.files, 1, &res));
    EXPECT_EQ_INT(1, res.files_num);
    EXPECT_EQ_UINT64(3, res.strips_out);
    mdb_merge_result_reset(&res);

    EXPECT_EQ_INT(0, dir_entries(fx.io, "db/tmp"));

    fx_destroy(&fx);

    return 0;
}

/* A series that changes the type of its values: the blocks of different
 * types are not joined. */
DEF_TEST(types)
{
    fx_t fx;
    OK(fx_init(&fx) == 0);

    static const mdb_value_type_t types[] = {
        MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_VALUE_TYPE_GAUGE_FLOAT64, MDB_VALUE_TYPE_GAUGE_INT64,
        MDB_VALUE_TYPE_COUNTER_UINT64, MDB_VALUE_TYPE_COUNTER_UINT64, MDB_VALUE_TYPE_STATE_SET,
        MDB_VALUE_TYPE_INFO, MDB_VALUE_TYPE_INFO, MDB_VALUE_TYPE_COUNTER_FLOAT64};

    for (size_t f = 0; f < STATIC_ARRAY_SIZE(types); f++) {
        fx_file_begin(&fx);
        fx_strip(&fx, 1, 7, 1000 + f);
        fx_block(&fx, types[f], 40, P_START + f * 100000, 1000);
        /* another one, that is always of the same type */
        fx_strip(&fx, 1, 8, 1000);
        fx_block(&fx, MDB_VALUE_TYPE_GAUGE_FLOAT64, 40, P_START + f * 100000, 1000);
        /* and one with two blocks of two types in the same strip */
        fx_strip(&fx, 2, 3, 0);
        fx_block(&fx, MDB_VALUE_TYPE_STATE_SET, 10, P_START + f * 100000, 1000);
        fx_block(&fx, MDB_VALUE_TYPE_GAUGE_INT64, 10, P_START + f * 100000 + 20000, 1000);
        fx_file_end(&fx);
    }
    EXPECT_EQ_INT(0, fx.fails);

    mdb_merge_params_t params = fx_params(&fx, 2);
    mdb_merge_result_t res;
    EXPECT_EQ_INT(0, mdb_merge_files(&params, fx.files, fx.num, &res));

    /* the first series has 6 runs of a type, the second one a block, and
     * the third one changes in every block: 18 */
    EXPECT_EQ_UINT64(6 + 1 + 18, res.blocks_out);
    EXPECT_EQ_UINT64(3, res.strips_out);

    mdb_fileset_file_t *out[MAX_FILES] = {0};
    EXPECT_EQ_INT(0, check_output(&fx, &res, 2, 1, STATIC_ARRAY_SIZE(types), NULL, out));
    EXPECT_EQ_INT(0, check_read(&fx, fx.files, fx.num, out, res.files_num, NULL));
    for (size_t i = 0; i < res.files_num; i++)
        mdb_fileset_file_unref(out[i]);

    mdb_merge_result_reset(&res);
    fx_destroy(&fx);

    return 0;
}

/* Points that were sent again, and a clock that went back: a strip has
 * points before the end of the strip before it. With the same time the
 * point of the last file is the one that is left. */
DEF_TEST(overlap)
{
    fx_t fx;
    OK(fx_init(&fx) == 0);

    /* 1: the same times in two files, with other values */
    /* 2: the second file starts in the middle of the first one */
    /* 3: the second file is all before the first one */
    /* 4: the last point of a file is the first one of the next: no sort */
    /* 5: in order */
    /* 6: three files, the third one between the points of the other two,
     *    and of another type */
    fx_file_begin(&fx);
    fx_strip(&fx, 1, 1, 1000);
    fx_block(&fx, MDB_VALUE_TYPE_GAUGE_FLOAT64, 50, P_START + 1000, 1000);
    fx_strip(&fx, 1, 2, 1000);
    fx_block(&fx, MDB_VALUE_TYPE_GAUGE_FLOAT64, 50, P_START + 1000, 1000);
    fx_strip(&fx, 1, 3, 1000);
    fx_block(&fx, MDB_VALUE_TYPE_COUNTER_UINT64, 50, P_START + 500000, 1000);
    fx_strip(&fx, 1, 4, 1000);
    fx_block(&fx, MDB_VALUE_TYPE_GAUGE_INT64, 50, P_START + 1000, 1000);
    fx_strip(&fx, 1, 5, 1000);
    fx_block(&fx, MDB_VALUE_TYPE_GAUGE_INT64, 50, P_START + 1000, 1000);
    fx_strip(&fx, 1, 6, 1000);
    fx_block(&fx, MDB_VALUE_TYPE_GAUGE_FLOAT64, 50, P_START + 1000, 2000);
    fx_file_end(&fx);

    fx_file_begin(&fx);
    fx_strip(&fx, 1, 1, 1000);
    fx_block(&fx, MDB_VALUE_TYPE_GAUGE_FLOAT64, 50, P_START + 1000, 1000);
    fx_strip(&fx, 1, 2, 1000);
    fx_block(&fx, MDB_VALUE_TYPE_GAUGE_FLOAT64, 600, P_START + 25500, 1000);
    fx_strip(&fx, 1, 3, 1000);
    fx_block(&fx, MDB_VALUE_TYPE_COUNTER_UINT64, 50, P_START + 1000, 1000);
    fx_strip(&fx, 1, 4, 1000);
    fx_block(&fx, MDB_VALUE_TYPE_GAUGE_INT64, 50, P_START + 50000, 1000);
    fx_strip(&fx, 1, 5, 1000);
    fx_block(&fx, MDB_VALUE_TYPE_GAUGE_INT64, 50, P_START + 51000, 1000);
    fx_strip(&fx, 1, 6, 1000);
    fx_block(&fx, MDB_VALUE_TYPE_GAUGE_FLOAT64, 50, P_START + 101000, 2000);
    fx_file_end(&fx);

    fx_file_begin(&fx);
    fx_strip(&fx, 1, 6, 1000);
    fx_block(&fx, MDB_VALUE_TYPE_GAUGE_INT64, 80, P_START + 2000, 2000);
    fx_file_end(&fx);
    EXPECT_EQ_INT(0, fx.fails);

    /* the model has what is left */
    EXPECT_EQ_INT(50, fx_series(&fx, 1, 1)->num);
    EXPECT_EQ_INT(650, fx_series(&fx, 1, 2)->num);
    EXPECT_EQ_INT(100, fx_series(&fx, 1, 3)->num);
    EXPECT_EQ_INT(99, fx_series(&fx, 1, 4)->num);
    EXPECT_EQ_INT(100, fx_series(&fx, 1, 5)->num);
    EXPECT_EQ_INT(180, fx_series(&fx, 1, 6)->num);

    mdb_merge_params_t params = fx_params(&fx, 1);
    mdb_merge_result_t res;
    EXPECT_EQ_INT(0, mdb_merge_files(&params, fx.files, fx.num, &res));

    EXPECT_EQ_UINT64(4, res.sorted);
    EXPECT_EQ_UINT64(6, res.strips_out);
    EXPECT_EQ_UINT64(50 * 12 + 550 + 80, res.points_in);
    EXPECT_EQ_UINT64(50 + 650 + 100 + 99 + 100 + 180, res.points_out);

    mdb_fileset_file_t *out[MAX_FILES] = {0};
    EXPECT_EQ_INT(0, check_output(&fx, &res, 1, 1, 3, NULL, out));
    EXPECT_EQ_INT(0, check_read(&fx, fx.files, fx.num, out, res.files_num, NULL));
    for (size_t i = 0; i < res.files_num; i++)
        mdb_fileset_file_unref(out[i]);

    mdb_merge_result_reset(&res);
    fx_destroy(&fx);

    return 0;
}

/* The series that were removed are not written, and the ones that nobody
 * knows are. */
DEF_TEST(removed)
{
    fx_t fx;
    OK(fx_init(&fx) == 0);
    fx_flushes(&fx, 3, 20, 30);
    EXPECT_EQ_INT(0, fx.fails);

    /* IDs from 100 to 119: 100, 105, 110 and 115 are removed, and 102,
     * 108 and 114 are not known */
    which_t which = {.removed = 5, .unknown = 6};
    mdb_merge_params_t params = fx_params(&fx, 1);
    params.series = which_series;
    params.ctx = &which;

    mdb_merge_result_t res;
    EXPECT_EQ_INT(0, mdb_merge_files(&params, fx.files, fx.num, &res));
    EXPECT_EQ_UINT64(60, res.strips_in);
    EXPECT_EQ_UINT64(16, res.strips_out);
    EXPECT_EQ_UINT64(12, res.removed);
    EXPECT_EQ_UINT64(9, res.unknown);

    mdb_fileset_file_t *out[MAX_FILES] = {0};
    EXPECT_EQ_INT(0, check_output(&fx, &res, 1, 1, 3, &which, out));
    EXPECT_EQ_INT(0, check_read(&fx, fx.files, fx.num, out, res.files_num, &which));
    for (size_t i = 0; i < res.files_num; i++)
        mdb_fileset_file_unref(out[i]);
    mdb_merge_result_reset(&res);

    /* all of them removed: no file is written */
    which = (which_t){.removed = 1};
    EXPECT_EQ_INT(0, mdb_merge_files(&params, fx.files, fx.num, &res));
    EXPECT_EQ_INT(0, res.files_num);
    EXPECT_EQ_UINT64(60, res.removed);
    EXPECT_EQ_UINT64(0, res.strips_out);
    OK(res.files == NULL);
    EXPECT_EQ_INT(0, dir_entries(fx.io, "db/tmp"));
    /* the three files, and the one of the merge before */
    EXPECT_EQ_INT(4, dir_entries(fx.io, "db/data/20261231"));
    mdb_merge_result_reset(&res);

    fx_destroy(&fx);

    return 0;
}

/* The output in several files, with the strips of a chunk every one. */
DEF_TEST(chunks)
{
    fx_t fx;
    OK(fx_init(&fx) == 0);
    fx_flushes(&fx, 4, 23, 20);
    EXPECT_EQ_INT(0, fx.fails);

    for (size_t chunk = 1; chunk <= 24; chunk++) {
        mdb_merge_params_t params = fx_params(&fx, 2);
        params.chunk_strips = chunk;

        mdb_merge_result_t res;
        EXPECT_EQ_INT(0, mdb_merge_files(&params, fx.files, fx.num, &res));
        EXPECT_EQ_INT((23 + chunk - 1) / chunk, res.files_num);

        mdb_fileset_file_t *out[MAX_FILES + 8] = {0};
        if (res.files_num <= MAX_FILES) {
            EXPECT_EQ_INT(0, check_output(&fx, &res, 2, 1, 4, NULL, out));
            EXPECT_EQ_INT(0, check_read(&fx, fx.files, fx.num, out, res.files_num, NULL));
        }

        /* they are deleted: the next round writes files with the same names */
        for (size_t i = 0; i < res.files_num; i++) {
            char path[256];
            mdb_fileset_file_unref(out[i]);
            OK1(mdb_manifest_data_path("db", &res.files[i], path, sizeof(path)) == 0, "path");
            OK1(mdb_io_unlink(fx.io, path) == 0, "unlink");
        }
        mdb_merge_result_reset(&res);
    }

    fx_destroy(&fx);

    return 0;
}

/* The blocks that are joined: the limits of their points. */
DEF_TEST(blocks)
{
    fx_t fx;
    OK(fx_init(&fx) == 0);

    /* 12 flushes with a block of 100 points: with blocks of 250 points
     * three of them are joined, the third one fills it */
    for (size_t f = 0; f < 12; f++) {
        fx_file_begin(&fx);
        fx_strip(&fx, 1, 1, 100);
        fx_block(&fx, MDB_VALUE_TYPE_GAUGE_FLOAT64, 100, P_START + f * 100000, 100);
        /* blocks of 60 points and, every four files, one that is not small:
         * it is copied, and the ones before it are a block */
        fx_strip(&fx, 1, 2, 100);
        fx_block(&fx, MDB_VALUE_TYPE_GAUGE_FLOAT64, f % 4 == 3 ? 120 : 60,
                 P_START + f * 100000, 100);
        fx_file_end(&fx);
    }
    EXPECT_EQ_INT(0, fx.fails);

    mdb_merge_params_t params = fx_params(&fx, 1);
    params.block_small = 120;
    params.block_points = 250;

    mdb_merge_result_t res;
    EXPECT_EQ_INT(0, mdb_merge_files(&params, fx.files, fx.num, &res));
    EXPECT_EQ_UINT64(4 + 6, res.blocks_out);
    EXPECT_EQ_UINT64(3, res.blocks_copied);
    EXPECT_EQ_INT(0, check_output(&fx, &res, 1, 1, 12, NULL, NULL));
    mdb_merge_result_reset(&res);

    /* with the limits of the format all the points of the first series are
     * one block of 1200 points, and the ones of the second one too */
    params = fx_params(&fx, 2);
    params.block_small = MDB_BLOCK_MAX_POINTS * 2;
    params.block_points = MDB_BLOCK_MAX_POINTS * 2;
    EXPECT_EQ_INT(0, mdb_merge_files(&params, fx.files, fx.num, &res));
    EXPECT_EQ_UINT64(2, res.blocks_out);
    EXPECT_EQ_UINT64(0, res.blocks_copied);
    EXPECT_EQ_INT(0, check_output(&fx, &res, 2, 1, 12, NULL, NULL));
    mdb_merge_result_reset(&res);

    fx_destroy(&fx);

    return 0;
}

/* A file that is damaged: the merge says which one, and nothing is left. */
DEF_TEST(damaged)
{
    size_t rounds = 0;

    for (size_t which = 0; which < 4; which++) {
        /* a byte of every 211 of the strips, and of the directory, of a file */
        for (uint64_t offset = DATAFILE_PAGE;; offset += SWEEP_NUM(13, 211)) {
            fx_t fx;
            OK1(fx_init(&fx) == 0, "fx_init");
            fx_flushes(&fx, 4, 12, 40);
            OK1(fx.fails == 0, "files");

            const mdb_datafile_info_t *info = mdb_datafile_info(fx.files[which]->file);
            if (offset >= info->keys_offset) {
                fx_destroy(&fx);
                break;
            }

            mdb_io_file_t *file = NULL;
            uint8_t byte = 0;
            OK1(mdb_io_open(fx.io, fx.files[which]->path, MDB_IO_WRITE, &file) == 0, "open");
            OK1(mdb_io_pread_all(file, &byte, 1, offset) == 0, "pread");
            byte ^= 0x10;
            OK1(mdb_io_pwrite(file, &byte, 1, offset) == 0, "pwrite");
            mdb_io_close(file);

            mdb_merge_params_t params = fx_params(&fx, 1);
            mdb_merge_result_t res;
            int status = mdb_merge_files(&params, fx.files, fx.num, &res);

            if (status == 0) {
                /* a byte that is not of a strip nor of the directory: the
                 * zeros until the next page */
                OK1(check_output(&fx, &res, 1, 1, 4, NULL, NULL) == 0, "output");
            } else {
                OK1(status == EBADMSG, "EBADMSG");
                OK1(res.damaged == which, "the file that is damaged");
                OK1(res.files_num == 0, "no files");
                OK1(dir_entries(fx.io, "db/tmp") == 0, "tmp");
                OK1(dir_entries(fx.io, "db/data/20261231") == 4, "data");
                rounds++;
            }

            mdb_merge_result_reset(&res);
            fx_destroy(&fx);
        }
    }
    OK(rounds > 20);

    return 0;
}

/* Every operation of the files fails: the merge fails with its error, and
 * it leaves nothing. After it, it is done. */
DEF_TEST(faults)
{
    uint64_t ops = 0;
    {
        fx_t fx;
        OK(fx_init(&fx) == 0);
        fx_flushes(&fx, 4, 12, 40);

        mdb_merge_params_t params = fx_params(&fx, 1);
        params.chunk_strips = 5;
        mdb_merge_result_t res;
        uint64_t before = mdb_io_mem_ops(fx.io);
        EXPECT_EQ_INT(0, mdb_merge_files(&params, fx.files, fx.num, &res));
        ops = mdb_io_mem_ops(fx.io) - before;
        EXPECT_EQ_INT(3, res.files_num);
        mdb_merge_result_reset(&res);
        fx_destroy(&fx);
    }
    OK(ops > 20);

    size_t failed = 0;
    for (uint64_t op = 1; op <= ops; op++) {
        if (!SWEEP_PICK(op, 3))
            continue;

        for (int kind = MDB_IO_MEM_FAULT_ERROR; kind <= MDB_IO_MEM_FAULT_SHORT; kind++) {
            fx_t fx;
            OK1(fx_init(&fx) == 0, "fx_init");
            fx_flushes(&fx, 4, 12, 40);
            OK1(fx.fails == 0, "files");

            mdb_merge_params_t params = fx_params(&fx, 1);
            params.chunk_strips = 5;
            mdb_merge_result_t res;

            mdb_io_mem_fault(fx.io, op, (mdb_io_mem_fault_t)kind, EIO, false);
            int status = mdb_merge_files(&params, fx.files, fx.num, &res);
            bool fired = mdb_io_mem_fault_fired(fx.io);
            mdb_io_mem_fault(fx.io, 0, MDB_IO_MEM_FAULT_ERROR, 0, false);

            if (status != 0) {
                failed++;
                OK1(fired, "the fault");
                OK1(status == EIO, "EIO");
                OK1(res.files_num == 0, "no files");
                OK1(dir_entries(fx.io, "db/tmp") == 0, "tmp");
                OK1(dir_entries(fx.io, "db/data/20261231") == 4, "data");
                mdb_merge_result_reset(&res);

                /* the files that were merged are as they were */
                OK1(mdb_merge_files(&params, fx.files, fx.num, &res) == 0, "merge again");
            }

            /* An operation that fails and is not an error of the merge: to
             * say that a part of a file will not be read again */
            OK1(check_output(&fx, &res, 1, 1, 4, NULL, NULL) == 0, "output");
            OK1(dir_entries(fx.io, "db/tmp") == 0, "tmp");

            mdb_merge_result_reset(&res);
            fx_destroy(&fx);
        }
    }
    OK(failed > 10);

    return 0;
}

/* The merge is left when it is asked to, and its limit of bytes. */
DEF_TEST(stop)
{
    fx_t fx;
    OK(fx_init(&fx) == 0);
    /* more series than the ones between two looks at the stop */
    for (size_t f = 0; f < 2; f++) {
        fx_file_begin(&fx);
        fx_strip(&fx, 1, 1, 0);
        fx_block(&fx, MDB_VALUE_TYPE_INFO, 600, P_START + f * 1000000, 1000);
        for (uint64_t id = 10; id < 800; id++) {
            fx.strip = NULL;
            /* they are not in the model: only their strips */
            if (mdb_datafile_writer_strip(fx.writer, 2, id, 0) != 0)
                fx.fails++;
            uint64_t time = P_START + f * 1000 + id;
            mdb_block_t *block = mdb_block_encode(MDB_VALUE_TYPE_INFO, 1, &time, NULL);
            mdb_block_view_t view = mdb_block_view(block);
            if (mdb_datafile_writer_block(fx.writer, &view) != 0)
                fx.fails++;
            free(block);
        }
        fx_file_end(&fx);
    }
    EXPECT_EQ_INT(0, fx.fails);

    bool stop = true;
    mdb_merge_params_t params = fx_params(&fx, 1);
    params.stop = &stop;

    mdb_merge_result_t res;
    EXPECT_EQ_INT(ECANCELED, mdb_merge_files(&params, fx.files, fx.num, &res));
    EXPECT_EQ_INT(0, res.files_num);
    EXPECT_EQ_INT(0, dir_entries(fx.io, "db/tmp"));
    EXPECT_EQ_INT(2, dir_entries(fx.io, "db/data/20261231"));
    mdb_merge_result_reset(&res);

    /* With a limit of bytes it takes the time of the ones that it reads:
     * here a tenth of a second, at least */
    stop = false;
    EXPECT_EQ_INT(0, mdb_merge_files(&params, fx.files, 1, &res));
    uint64_t bytes = res.bytes_in;
    OK(bytes > 1000);
    mdb_merge_result_reset(&res);
    OK(mdb_io_unlink(fx.io, "db/data/20261231/L1-00000001-00000001-0000.dat") == 0);

    params.io_limit = bytes * 10;
    struct timespec start;
    struct timespec end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    EXPECT_EQ_INT(0, mdb_merge_files(&params, fx.files, 1, &res));
    clock_gettime(CLOCK_MONOTONIC, &end);
    double elapsed = (double)(end.tv_sec - start.tv_sec) +
                     (double)(end.tv_nsec - start.tv_nsec) / 1e9;
    OK(elapsed > 0.08);
    OK(elapsed < 5.0);
    mdb_merge_result_reset(&res);

    fx_destroy(&fx);

    return 0;
}

/* Any files: series that are not in all of them, blocks of any size and of
 * any type, and points that are sent again or before the ones that the
 * series has. Merged all at once, and in two merges, the second one with
 * the files that the first one wrote. */
DEF_TEST(random)
{
    size_t rounds = SWEEP_NUM(1500, 40);
    int fails = 0;
    uint64_t sorted = 0;
    uint64_t copied = 0;

    for (size_t round = 0; round < rounds; round++) {
        fx_t fx;
        OK1(fx_init(&fx) == 0, "fx_init");

        size_t series = 1 + rnd() % 24;
        size_t files = 2 + rnd() % 7;
        /* where the next points of every series start */
        uint64_t next[MAX_SERIES];
        mdb_value_type_t types[MAX_SERIES];
        for (size_t s = 0; s < series; s++) {
            next[s] = P_START + rnd() % 100000;
            types[s] = (mdb_value_type_t)(rnd() % (MDB_VALUE_TYPE_STATE_SET + 1));
        }

        for (size_t f = 0; f < files; f++) {
            fx_file_begin(&fx);
            size_t strips = 0;
            for (size_t s = 0; s < series; s++) {
                /* the last one, if the file has none */
                if ((rnd() % 5 == 0) && !((strips == 0) && ((s + 1) == series)))
                    continue;
                strips++;

                fx_strip(&fx, 1 + (uint32_t)(s / 5), 1000 + s * 3, rnd() % 3 * 1000);

                /* sometimes the points are sent again, or the clock went back */
                unsigned int back = (unsigned int)(rnd() % 12);
                uint64_t start = next[s];
                if ((back == 0) && (start > (P_START + 400000)))
                    start -= rnd() % 400000;
                else if (back == 1)
                    start = P_START + rnd() % 1000;
                else if ((back == 2) && (start > P_START))
                    start -= 1;

                size_t blocks = 1 + rnd() % 3;
                for (size_t b = 0; b < blocks; b++) {
                    if (rnd() % 10 == 0)
                        types[s] = (mdb_value_type_t)(rnd() % (MDB_VALUE_TYPE_STATE_SET + 1));
                    size_t num = (rnd() % 6 == 0) ? 512 + rnd() % 300 : 1 + rnd() % 200;
                    uint64_t step = 1 + rnd() % 900;
                    fx_block(&fx, types[s], num, start, step);
                    start += num * step + rnd() % 3;
                }
                if (start > next[s])
                    next[s] = start;
            }
            fx_file_end(&fx);
        }
        if (fx.fails != 0) {
            fails++;
            fx_destroy(&fx);
            continue;
        }

        mdb_merge_params_t params = fx_params(&fx, 2);
        /* from one to eight files */
        params.chunk_strips = (series + 7) / 8 + rnd() % 30;
        mdb_merge_result_t res;
        mdb_fileset_file_t *out[MAX_FILES + 16] = {0};

        int merged = mdb_merge_files(&params, fx.files, fx.num, &res);
        if ((merged != 0) || (res.files_num > MAX_FILES)) {
            printf("round %zu: %zu series in %zu files: the merge returns %d, with %zu files\n",
                   round, series, files, merged, res.files_num);
            fails++;
        } else {
            int wrong = check_output(&fx, &res, 2, 1, files, NULL, out);
            int differ = check_read(&fx, fx.files, fx.num, out, res.files_num, NULL);
            if ((wrong != 0) || (differ != 0))
                printf("round %zu: %zu series in %zu files: %d wrong in the output, %d "
                       "different when it is read\n", round, series, files, wrong, differ);
            fails += wrong + differ;
            sorted += res.sorted;
            copied += res.blocks_copied;
        }
        for (size_t i = 0; i < res.files_num; i++) {
            char path[256];
            mdb_fileset_file_unref(out[i]);
            out[i] = NULL;
            if ((mdb_manifest_data_path("db", &res.files[i], path, sizeof(path)) != 0) ||
                (mdb_io_unlink(fx.io, path) != 0))
                fails++;
        }
        mdb_merge_result_reset(&res);

        /* In two merges: the first files, and what was written with the
         * other ones */
        size_t half = 1 + rnd() % (files - 1);
        params.level = 1;
        mdb_merge_result_t first;
        merged = mdb_merge_files(&params, fx.files, half, &first);
        if ((merged != 0) || ((first.files_num + (files - half)) > MAX_FILES)) {
            printf("round %zu: the first merge returns %d, with %zu files\n", round, merged,
                   first.files_num);
            fails++;
            mdb_merge_result_reset(&first);
            fx_destroy(&fx);
            continue;
        }

        mdb_fileset_file_t *second[MAX_FILES] = {0};
        size_t second_num = 0;
        for (size_t i = 0; i < first.files_num; i++) {
            if (mdb_fileset_file_open(fx.io, "db", test_uuid, &first.files[i], rnd() % 2 == 0,
                                      &second[second_num]) != 0)
                fails++;
            else
                second_num++;
        }
        for (size_t i = half; i < files; i++)
            second[second_num++] = fx.files[i];

        params.level = 2;
        merged = mdb_merge_files(&params, second, second_num, &res);
        if ((merged != 0) || (res.files_num > MAX_FILES)) {
            printf("round %zu: the second merge returns %d, with %zu files\n", round, merged,
                   res.files_num);
            fails++;
        } else {
            int wrong = check_output(&fx, &res, 2, 1, files, NULL, out);
            int differ = check_read(&fx, fx.files, fx.num, out, res.files_num, NULL);
            if ((wrong != 0) || (differ != 0))
                printf("round %zu: in two merges, the first one of %zu files of %zu: %d wrong "
                       "in the output, %d different when it is read\n", round, half, files,
                       wrong, differ);
            fails += wrong + differ;
            for (size_t i = 0; i < res.files_num; i++)
                mdb_fileset_file_unref(out[i]);
        }
        for (size_t i = 0; i < first.files_num; i++)
            mdb_fileset_file_unref(second[i]);
        mdb_merge_result_reset(&res);
        mdb_merge_result_reset(&first);

        if (dir_entries(fx.io, "db/tmp") != 0)
            fails++;

        fx_destroy(&fx);
    }
    EXPECT_EQ_INT(0, fails);
    /* both ways of merging a series were used */
    OK(sorted > 10);
    OK(copied > 10);

    return 0;
}

int main(void)
{
    RUN_TEST(merge);
    RUN_TEST(arguments);
    RUN_TEST(types);
    RUN_TEST(overlap);
    RUN_TEST(removed);
    RUN_TEST(chunks);
    RUN_TEST(blocks);
    RUN_TEST(damaged);
    RUN_TEST(faults);
    RUN_TEST(stop);
    RUN_TEST(random);

    END_TEST;
}
