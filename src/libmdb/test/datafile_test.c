// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/common.h"
#include "libmdb/datafile.h"
#include "libmdb/test/io_mem.h"
#include "libmdb/crc32c.h"
#include "libmdb/le.h"
#include "libmdb/test/sweep.h"
#include "libtest/testing.h"

#include <errno.h>
#include <float.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The partition of the tests: the day 2026-12-31 UTC */
#define P_START 1798675200000ULL
#define DAY 86400000ULL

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

static mdb_datafile_params_t test_params(void)
{
    mdb_datafile_params_t params = {.seq_min = 5, .seq_max = 5, .level = 0, .chunk = 0,
                                    .resolution = 0, .partition_start = P_START,
                                    .partition_duration = DAY, .created = P_START + 100000};
    memcpy(params.uuid, test_uuid, sizeof(params.uuid));

    return params;
}

/* The points that a file has to have: what is written, to compare it with
 * what is read */
typedef struct {
    mdb_value_type_t type;
    size_t num;
    uint64_t *times;
    mdb_point_value_t *values;
    mdb_block_t *block;
} model_block_t;

typedef struct {
    mdb_datafile_key_t key;
    uint64_t interval;
    size_t num;
    model_block_t *blocks;
    uint64_t offset; /* of its strip in the file, when it is read */
    uint64_t size;
} model_strip_t;

typedef struct {
    size_t num;
    model_strip_t *strips;
} model_t;

static void model_block_reset(model_block_t *block)
{
    free(block->times);
    free(block->values);
    free(block->block);
    memset(block, 0, sizeof(*block));
}

/* A block with these points: values is NULL for MDB_VALUE_TYPE_INFO */
static int model_block_set(model_block_t *block, mdb_value_type_t type, size_t num,
                           const uint64_t *times, const mdb_point_value_t *values)
{
    block->type = type;
    block->num = num;
    block->times = malloc(num * sizeof(*block->times));
    block->values = malloc(num * sizeof(*block->values));
    if ((block->times == NULL) || (block->values == NULL))
        return -1;

    memcpy(block->times, times, num * sizeof(*times));
    for (size_t i = 0; i < num; i++) {
        /* what a block of this type gives when it is decoded */
        if (type == MDB_VALUE_TYPE_INFO)
            block->values[i].uint64 = 1;
        else
            block->values[i] = values[i];
    }

    block->block = mdb_block_encode(type, num, times, values);

    return block->block == NULL ? -1 : 0;
}

/* A block with num points that starts at start: every point is step
 * milliseconds after the one before, and up to jitter more. */
static int model_block_random(model_block_t *block, mdb_value_type_t type, size_t num,
                              uint64_t start, uint64_t step, uint64_t jitter)
{
    uint64_t *times = malloc(num * sizeof(*times));
    mdb_point_value_t *values = malloc(num * sizeof(*values));
    if ((times == NULL) || (values == NULL)) {
        free(times);
        free(values);
        return -1;
    }

    unsigned int kind = (unsigned int)(rnd() % 4);
    double fvalue = (double)(rnd() % 100000) / 100.0;
    uint64_t ivalue = rnd() % 1000000;
    uint64_t time = start;

    for (size_t i = 0; i < num; i++) {
        times[i] = time;
        time += step + (jitter > 0 ? rnd() % jitter : 0);

        switch (type) {
        case MDB_VALUE_TYPE_GAUGE_FLOAT64:
        case MDB_VALUE_TYPE_COUNTER_FLOAT64:
            if (kind == 1) {
                /* numbers with two decimals */
                fvalue += (double)(rnd() % 1000);
                values[i].float64 = fvalue / 100.0;
            } else if (kind == 2) {
                /* any 64 bits: also the ones of a NaN */
                values[i].uint64 = rnd();
            } else if (kind == 3) {
                fvalue *= 1.0001;
                values[i].float64 = fvalue;
            } else {
                values[i].float64 = fvalue;
            }
            break;
        case MDB_VALUE_TYPE_GAUGE_INT64:
            if (kind != 0)
                ivalue += (rnd() % 2001) - 1000;
            values[i].uint64 = ivalue;
            break;
        case MDB_VALUE_TYPE_COUNTER_UINT64:
            ivalue += kind == 0 ? 0 : rnd() % 5000;
            values[i].uint64 = ivalue;
            break;
        case MDB_VALUE_TYPE_INFO:
            values[i].uint64 = 1;
            break;
        case MDB_VALUE_TYPE_STATE_SET:
            /* a mask of states, that changes few times */
            if ((i == 0) || ((kind != 0) && ((rnd() % 20) == 0)))
                ivalue = rnd();
            values[i].uint64 = ivalue;
            break;
        }
    }

    int status = model_block_set(block, type, num, times,
                                 type == MDB_VALUE_TYPE_INFO ? NULL : values);

    free(times);
    free(values);

    return status;
}

static uint64_t model_block_last(const model_block_t *block)
{
    return block->times[block->num - 1];
}

static uint64_t model_strip_last(const model_strip_t *strip)
{
    return model_block_last(&strip->blocks[strip->num - 1]);
}

static void model_free(model_t *model)
{
    if (model == NULL)
        return;

    for (size_t i = 0; i < model->num; i++) {
        for (size_t j = 0; j < model->strips[i].num; j++)
            model_block_reset(&model->strips[i].blocks[j]);
        free(model->strips[i].blocks);
    }
    free(model->strips);
    free(model);
}

static int id_cmp(const void *a, const void *b)
{
    uint64_t ia = *(const uint64_t *)a;
    uint64_t ib = *(const uint64_t *)b;

    return ia < ib ? -1 : ia > ib ? 1 : 0;
}

/* A model with num strips and blocks at random: one of every big blocks of
 * them has 4096 points, none if it is 0. The IDs are not in the order of
 * the keys: a metric has IDs that are less than the ones of the metric
 * before. id_step is the mean distance between two IDs, and the other
 * blocks have up to max_points points. */
static model_t *model_random(size_t num, uint64_t seed, unsigned int big, uint64_t id_step,
                             size_t max_points)
{
    rnd_state = seed;

    model_t *model = calloc(1, sizeof(*model));
    uint64_t *ids = malloc(num * sizeof(*ids));
    if ((model == NULL) || (ids == NULL)) {
        free(model);
        free(ids);
        return NULL;
    }

    model->strips = calloc(num, sizeof(*model->strips));
    if (model->strips == NULL) {
        free(model);
        free(ids);
        return NULL;
    }
    model->num = num;

    for (size_t i = 0; i < num; i++)
        ids[i] = 1 + i * id_step + rnd() % id_step;
    for (size_t i = num; i > 1; i--) {
        size_t j = (size_t)(rnd() % i);
        uint64_t tmp = ids[i - 1];
        ids[i - 1] = ids[j];
        ids[j] = tmp;
    }

    uint32_t metric = 1 + (uint32_t)(rnd() % 3);
    size_t pos = 0;
    while (pos < num) {
        size_t series = 1 + (size_t)(rnd() % 300);
        if (series > (num - pos))
            series = num - pos;

        qsort(ids + pos, series, sizeof(*ids), id_cmp);
        for (size_t i = 0; i < series; i++) {
            model_strip_t *strip = &model->strips[pos + i];
            strip->key = (mdb_datafile_key_t){.metric = metric, .id = ids[pos + i]};
            strip->interval = (rnd() % 4) == 0 ? 0 : 1000 * (1 + rnd() % 60);
        }

        pos += series;
        metric += 1 + (uint32_t)((rnd() % 3) == 0 ? rnd() % 1000 : 0);
    }

    free(ids);

    for (size_t i = 0; i < num; i++) {
        model_strip_t *strip = &model->strips[i];
        strip->num = 1 + (size_t)(rnd() % 3);
        strip->blocks = calloc(strip->num, sizeof(*strip->blocks));
        if (strip->blocks == NULL) {
            strip->num = 0;
            model_free(model);
            return NULL;
        }

        uint64_t start = P_START + rnd() % 3600000;
        for (size_t j = 0; j < strip->num; j++) {
            mdb_value_type_t type = (mdb_value_type_t)(rnd() % (MDB_VALUE_TYPE_STATE_SET + 1));
            size_t points = 1 + (size_t)(rnd() % max_points);
            if ((big > 0) && ((rnd() % big) == 0))
                points = MDB_BLOCK_MAX_POINTS;
            uint64_t step = 1 + rnd() % 5000;
            uint64_t jitter = (rnd() % 3) == 0 ? 1 + rnd() % 50 : 0;

            if (model_block_random(&strip->blocks[j], type, points, start, step, jitter) != 0) {
                model_free(model);
                return NULL;
            }

            start = model_block_last(&strip->blocks[j]) + 1 + rnd() % 10000;
        }
    }

    return model;
}

/* Write the file of a model. Its last error is the one of the writer. */
static int model_write(mdb_io_t *io, const model_t *model, const mdb_datafile_params_t *params,
                       const char *tmp_path, const char *path, mdb_datafile_info_t *info)
{
    mdb_datafile_writer_t *writer = NULL;

    int status = mdb_datafile_writer_open(io, tmp_path, params, &writer);
    if (status != 0)
        return status;

    for (size_t i = 0; i < model->num; i++) {
        const model_strip_t *strip = &model->strips[i];
        mdb_datafile_writer_strip(writer, strip->key.metric, strip->key.id, strip->interval);
        for (size_t j = 0; j < strip->num; j++) {
            mdb_block_view_t view = mdb_block_view(strip->blocks[j].block);
            mdb_datafile_writer_block(writer, &view);
        }
    }

    return mdb_datafile_writer_finish(writer, true, path, info);
}

/* What is used to read a file: all of it is freed with reader_free */
typedef struct {
    mdb_datafile_cursor_t cursor;
    uint8_t *buf;
    size_t buf_size;
    uint64_t times[MDB_BLOCK_MAX_POINTS];
    mdb_point_value_t values[MDB_BLOCK_MAX_POINTS];
} reader_t;

static reader_t *reader_new(void)
{
    return calloc(1, sizeof(reader_t));
}

static void reader_free(reader_t *reader)
{
    if (reader == NULL)
        return;

    free(reader->buf);
    free(reader);
}

/* Compare a strip that was read with the one of the model: 0 if they are
 * the same one, 1 if the strip has something that is not the same and 2 if
 * it cannot be read, that is an error that is seen. */
static int strip_cmp(const mdb_datafile_strip_t *strip, const model_strip_t *mstrip,
                     reader_t *reader)
{
    if ((mdb_datafile_key_cmp(strip->key, mstrip->key) != 0) ||
        (strip->interval != mstrip->interval))
        return 1;

    mdb_datafile_blocks_t blocks;
    mdb_datafile_strip_blocks(strip, &blocks);

    mdb_block_view_t view;
    for (size_t i = 0; i < mstrip->num; i++) {
        const model_block_t *mblock = &mstrip->blocks[i];
        const mdb_block_t *block = mblock->block;

        int status = mdb_datafile_blocks_next(&blocks, &view);
        if (status != 0)
            return status == ENOENT ? 1 : 2;

        if ((view.time != block->time) || (view.span != block->span) ||
            (view.num != block->num) || (view.time_size != block->time_size) ||
            (view.value_size != block->value_size) || (view.type != block->type) ||
            (view.codec != block->codec))
            return 1;

        if (memcmp(view.data, block->data, (size_t)block->time_size + block->value_size) != 0)
            return 1;

        if (mdb_block_view_decode(&view, reader->times, reader->values) != 0)
            return 2;

        if ((memcmp(reader->times, mblock->times, mblock->num * sizeof(*mblock->times)) != 0) ||
            (memcmp(reader->values, mblock->values, mblock->num * sizeof(*mblock->values)) != 0))
            return 1;
    }

    int status = mdb_datafile_blocks_next(&blocks, &view);
    if (status != ENOENT)
        return status == 0 ? 1 : 2;

    return 0;
}

/* Read all the strips of a file, one after another: 0 if they are the ones
 * of the model, and -1 if not. The model has then where every one is. */
static int file_cmp(mdb_datafile_t *df, model_t *model, reader_t *reader)
{
    mdb_datafile_cursor_init(&reader->cursor, df);

    int status = mdb_datafile_cursor_first(&reader->cursor);
    for (size_t i = 0; i < model->num; i++) {
        if (status != 0) {
            printf("strip %zu: the cursor returns %d\n", i, status);
            return -1;
        }

        mdb_datafile_strip_t strip;
        status = mdb_datafile_strip_read(&reader->cursor, &reader->buf, &reader->buf_size, &strip);
        if (status != 0) {
            printf("strip %zu: mdb_datafile_strip_read returns %d\n", i, status);
            return -1;
        }

        status = strip_cmp(&strip, &model->strips[i], reader);
        if (status != 0) {
            printf("strip %zu: it is not the one of the model (%d)\n", i, status);
            return -1;
        }

        model->strips[i].offset = reader->cursor.offset;
        model->strips[i].size = reader->cursor.size;

        status = mdb_datafile_cursor_next(&reader->cursor);
    }

    if (status != ENOENT) {
        printf("after the last strip the cursor returns %d\n", status);
        return -1;
    }

    return 0;
}

/* The first strip of the model with a key that is not less than this one:
 * model->num if there is none. */
static size_t model_lower_bound(const model_t *model, mdb_datafile_key_t key)
{
    size_t low = 0;
    size_t high = model->num;

    while (low < high) {
        size_t mid = low + (high - low) / 2;
        if (mdb_datafile_key_cmp(model->strips[mid].key, key) < 0)
            low = mid + 1;
        else
            high = mid;
    }

    return low;
}

typedef struct {
    size_t num;
    size_t alloc;
    uint64_t *ids;
    uint64_t *lasts;
} present_t;

static int present_add(void *ctx, uint64_t id, uint64_t last)
{
    present_t *present = ctx;

    if (present->num == present->alloc)
        return ENOSPC;

    present->ids[present->num] = id;
    present->lasts[present->num] = last;
    present->num++;

    return 0;
}

typedef struct {
    uint64_t id;
    uint64_t last;
} id_last_t;

static int id_last_cmp(const void *a, const void *b)
{
    const id_last_t *ia = a;
    const id_last_t *ib = b;

    return ia->id < ib->id ? -1 : ia->id > ib->id ? 1 : 0;
}

/* The present series of the file are the strips of the model, sorted by
 * ID: 0 if they are, -1 if not. */
static int present_cmp(mdb_datafile_t *df, const model_t *model)
{
    present_t present = {.alloc = model->num};
    present.ids = malloc(model->num * sizeof(*present.ids));
    present.lasts = malloc(model->num * sizeof(*present.lasts));
    id_last_t *want = malloc(model->num * sizeof(*want));
    int result = -1;

    if ((present.ids != NULL) && (present.lasts != NULL) && (want != NULL)) {
        for (size_t i = 0; i < model->num; i++) {
            want[i].id = model->strips[i].key.id;
            want[i].last = model_strip_last(&model->strips[i]);
        }
        qsort(want, model->num, sizeof(*want), id_last_cmp);

        int status = mdb_datafile_present(df, present_add, &present);
        if ((status == 0) && (present.num == model->num)) {
            result = 0;
            for (size_t i = 0; i < model->num; i++) {
                if ((present.ids[i] != want[i].id) || (present.lasts[i] != want[i].last)) {
                    printf("present series %zu: %" PRIu64 " at %" PRIu64 ", want %" PRIu64
                           " at %" PRIu64 "\n", i, present.ids[i], present.lasts[i], want[i].id,
                           want[i].last);
                    result = -1;
                    break;
                }
            }
        } else {
            printf("mdb_datafile_present returns %d with %zu series, want %zu\n", status,
                   present.num, model->num);
            /* the error of the file system, for who makes it fail */
            if (status != 0)
                result = status;
        }
    }

    free(present.ids);
    free(present.lasts);
    free(want);

    return result;
}

/* All the bytes of a file: they are freed by the caller. */
static uint8_t *file_bytes(mdb_io_t *io, const char *path, size_t *ret_size)
{
    mdb_io_file_t *file = NULL;
    uint64_t size = 0;

    *ret_size = 0;

    if (mdb_io_open(io, path, MDB_IO_READ, &file) != 0)
        return NULL;

    uint8_t *data = NULL;
    if (mdb_io_size(file, &size) == 0) {
        data = malloc(size > 0 ? (size_t)size : 1);
        if ((data != NULL) && (mdb_io_pread_all(file, data, (size_t)size, 0) != 0)) {
            sfree(&data);
        }
    }

    mdb_io_close(file);

    if (data != NULL)
        *ret_size = (size_t)size;

    return data;
}

static int file_put(mdb_io_t *io, const char *path, const uint8_t *data, size_t size)
{
    mdb_io_file_t *file = NULL;

    int status = mdb_io_open(io, path, MDB_IO_WRITE | MDB_IO_CREATE | MDB_IO_TRUNC, &file);
    if (status != 0)
        return status;

    status = mdb_io_pwrite(file, data, size, 0);

    mdb_io_close(file);

    return status;
}

static bool file_exists(mdb_io_t *io, const char *path)
{
    mdb_io_file_t *file = NULL;

    if (mdb_io_open(io, path, MDB_IO_READ, &file) != 0)
        return false;

    mdb_io_close(file);

    return true;
}

static size_t dir_entries(mdb_io_t *io, const char *path)
{
    mdb_io_list_t list = {0};
    size_t num = SIZE_MAX;

    if (mdb_io_list(io, path, &list) == 0)
        num = list.num;
    mdb_io_list_free(&list);

    return num;
}

static uint64_t fnv1a(const uint8_t *data, size_t size)
{
    uint64_t hash = 0xcbf29ce484222325ULL;

    for (size_t i = 0; i < size; i++) {
        hash ^= data[i];
        hash *= 0x100000001b3ULL;
    }

    return hash;
}

static void report_print(__attribute__((unused)) void *ctx, const char *message)
{
    printf("  check: %s\n", message);
}

static void report_count(void *ctx, __attribute__((unused)) const char *message)
{
    (*(unsigned int *)ctx)++;
}

/* The file of reference: the one that fase-3/reference.py builds from the
 * specification of the format, without this code. These are its parts that
 * are not zeros, as that program prints them. */
typedef struct {
    size_t offset;
    size_t size;
    const uint8_t *data;
} reference_part_t;

/* 24576 bytes, 3 strips, 5 blocks, 9 points; CRC of the footer c2654e04 */
static const reference_part_t reference_parts[] = {
    {0, 41, (const uint8_t[]){
        0x4e, 0x43, 0x4d, 0x44, 0x42, 0x44, 0x46, 0x31, 0x01, 0x00, 0x00, 0x00, 0xf6, 0x59, 0xb4, 0x69,
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
        0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05,
    }},
    {57, 21, (const uint8_t[]){
        0x78, 0x65, 0xc9, 0xa2, 0x01, 0x00, 0x00, 0x00, 0x5c, 0x26, 0x05, 0x00, 0x00, 0x00, 0x00, 0xa0,
        0xfe, 0x66, 0xc9, 0xa2, 0x01,
    }},
    {4096, 100, (const uint8_t[]){
        0x01, 0x07, 0x90, 0x4e, 0x23, 0x11, 0x03, 0xe8, 0x07, 0xa0, 0x9c, 0x01, 0x05, 0x02, 0x02, 0x00,
        0xa0, 0x9c, 0x01, 0x01, 0x0a, 0x30, 0x02, 0x90, 0x4e, 0x90, 0x4e, 0x05, 0x06, 0x02, 0x00, 0xa0,
        0x9c, 0x01, 0x01, 0x00, 0x00, 0x02, 0x1e, 0x14, 0xce, 0x5f, 0x7a, 0xac, 0x00, 0xa5, 0x02, 0xe0,
        0xd4, 0x03, 0x0b, 0x12, 0x01, 0x00, 0x00, 0x02, 0x03, 0x01, 0x00, 0x01, 0xd0, 0x0f, 0xcc, 0xd2,
        0x1e, 0xdf, 0x01, 0x05, 0x00, 0x1a, 0x15, 0x02, 0xf0, 0xe9, 0x98, 0x29, 0xe7, 0x07, 0x04, 0x03,
        0x02, 0x00, 0xce, 0x0f, 0x02, 0x0a, 0x07, 0x04, 0x01, 0xa8, 0x46, 0x00, 0x02, 0x00, 0x01, 0x00,
        0x31, 0xef, 0xad, 0xf7,
    }},
    {8192, 26, (const uint8_t[]){
        0xfa, 0xff, 0x19, 0x7e, 0x03, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x01, 0x07, 0x2c, 0x00, 0xa5, 0x02, 0x16, 0x01, 0x05, 0x22,
    }},
    {12288, 5, (const uint8_t[]){
        0x01, 0x00, 0x00, 0x00, 0x07,
    }},
    {16384, 13, (const uint8_t[]){
        0x05, 0x00, 0x02, 0xd7, 0xf7, 0x96, 0x29, 0xa5, 0x02, 0xff, 0xb7, 0x99, 0x29,
    }},
    {20480, 172, (const uint8_t[]){
        0x4e, 0x43, 0x4d, 0x44, 0x42, 0x46, 0x54, 0x31, 0x01, 0x00, 0x00, 0x00, 0x04, 0x4e, 0x65, 0xc2,
        0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x78, 0x65, 0xc9, 0xa2, 0x01, 0x00, 0x00, 0x00, 0x78, 0x65, 0xc9, 0xa2, 0x01, 0x00, 0x00,
        0xff, 0xd3, 0x8b, 0xce, 0xa2, 0x01, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x69, 0x64, 0x48, 0xe0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x0d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xa3, 0xcb, 0x37, 0x02,
    }},
};

#define REFERENCE_SIZE (6 * DATAFILE_PAGE)
#define REFERENCE_FOOTER_CRC 0xc2654e04

static void reference_bytes(uint8_t *data)
{
    memset(data, 0, REFERENCE_SIZE);

    for (size_t i = 0; i < (sizeof(reference_parts) / sizeof(reference_parts[0])); i++)
        memcpy(data + reference_parts[i].offset, reference_parts[i].data, reference_parts[i].size);
}

/* The points of the file of reference: the same ones of reference.py */
static model_t *reference_model(void)
{
    model_t *model = calloc(1, sizeof(*model));
    if (model == NULL)
        return NULL;

    model->num = 3;
    model->strips = calloc(model->num, sizeof(*model->strips));
    if (model->strips == NULL) {
        free(model);
        return NULL;
    }

    model_strip_t *strips = model->strips;
    strips[0].key = (mdb_datafile_key_t){.metric = 1, .id = 7};
    strips[0].interval = 10000;
    strips[0].num = 2;
    strips[1].key = (mdb_datafile_key_t){.metric = 1, .id = 300};
    strips[1].interval = 60000;
    strips[1].num = 1;
    strips[2].key = (mdb_datafile_key_t){.metric = 2, .id = 5};
    strips[2].interval = 0;
    strips[2].num = 2;

    int status = 0;
    for (size_t i = 0; i < model->num; i++) {
        strips[i].blocks = calloc(strips[i].num, sizeof(*strips[i].blocks));
        if (strips[i].blocks == NULL) {
            strips[i].num = 0;
            status = -1;
        }
    }

    if (status == 0) {
        uint64_t times[] = {P_START + 1000, P_START + 11000, P_START + 21000};
        mdb_point_value_t values[] = {{.int64 = 5}, {.int64 = 5}, {.int64 = 5}};
        status |= model_block_set(&strips[0].blocks[0], MDB_VALUE_TYPE_GAUGE_INT64, 3, times,
                                  values);
    }

    if (status == 0) {
        uint64_t times[] = {P_START + 31000, P_START + 41000};
        mdb_point_value_t values[] = {{.float64 = 1.5}, {.float64 = 2.5}};
        status |= model_block_set(&strips[0].blocks[1], MDB_VALUE_TYPE_GAUGE_FLOAT64, 2, times,
                                  values);
    }

    if (status == 0) {
        uint64_t times[] = {P_START};
        mdb_point_value_t values[] = {{.uint64 = 1000}};
        status |= model_block_set(&strips[1].blocks[0], MDB_VALUE_TYPE_COUNTER_UINT64, 1, times,
                                  values);
    }

    if (status == 0) {
        uint64_t times[] = {P_START + 86390000, P_START + 86390999};
        /* a state set: the states 0 and 2, and then only the state 0 */
        mdb_point_value_t values[] = {{.uint64 = 5}, {.uint64 = 1}};
        status |= model_block_set(&strips[2].blocks[0], MDB_VALUE_TYPE_STATE_SET, 2, times,
                                  values);
    }

    if (status == 0) {
        uint64_t times[] = {P_START + 86399999};
        status |= model_block_set(&strips[2].blocks[1], MDB_VALUE_TYPE_INFO, 1, times, NULL);
    }

    if (status != 0) {
        model_free(model);
        return NULL;
    }

    return model;
}

/* The file that is written is, byte by byte, the one of the specification */
DEF_TEST(reference)
{
    static uint8_t want[REFERENCE_SIZE];
    reference_bytes(want);

    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    model_t *model = reference_model();
    OK(model != NULL);

    mdb_datafile_params_t params = test_params();
    mdb_datafile_info_t info;
    memset(&info, 0xff, sizeof(info));
    EXPECT_EQ_INT(0, model_write(io, model, &params, "f.tmp", "f", &info));
    OK(!file_exists(io, "f.tmp"));

    size_t size = 0;
    uint8_t *got = file_bytes(io, "f", &size);
    OK(got != NULL);
    EXPECT_EQ_INT(REFERENCE_SIZE, size);

    size_t diff = SIZE_MAX;
    for (size_t i = 0; i < size; i++) {
        if (got[i] != want[i]) {
            diff = i;
            printf("byte %zu: 0x%02x, want 0x%02x\n", i, (unsigned int)got[i],
                   (unsigned int)want[i]);
            break;
        }
    }
    OK(diff == SIZE_MAX);
    free(got);

    /* what the writer says of the file */
    EXPECT_EQ_UINT64(REFERENCE_SIZE, info.size);
    EXPECT_EQ_UINT64(REFERENCE_FOOTER_CRC, info.footer_crc);
    EXPECT_EQ_UINT64(3, info.strips);
    EXPECT_EQ_UINT64(5, info.blocks);
    EXPECT_EQ_UINT64(9, info.points);
    EXPECT_EQ_UINT64(0, info.duplicates);
    EXPECT_EQ_UINT64(P_START, info.time_min);
    EXPECT_EQ_UINT64(P_START + 86399999, info.time_max);
    EXPECT_EQ_UINT64(1, info.first_key.metric);
    EXPECT_EQ_UINT64(7, info.first_key.id);
    EXPECT_EQ_UINT64(2, info.last_key.metric);
    EXPECT_EQ_UINT64(5, info.last_key.id);
    EXPECT_EQ_UINT64(2 * DATAFILE_PAGE, info.dir_offset);
    EXPECT_EQ_UINT64(1, info.dir_pages);
    EXPECT_EQ_UINT64(3 * DATAFILE_PAGE, info.keys_offset);
    EXPECT_EQ_UINT64(4 * DATAFILE_PAGE, info.present_offset);
    EXPECT_EQ_UINT64(13, info.present_size);
    OK(info.last_chunk);
    OK(memcmp(&info.params, &params, sizeof(params)) == 0);

    /* The bytes of the specification are read: this file was not written
     * by this code */
    EXPECT_EQ_INT(0, file_put(io, "ref", want, REFERENCE_SIZE));
    EXPECT_EQ_INT(0, mdb_datafile_check(io, "ref", test_uuid, report_print, NULL));

    mdb_datafile_t *df = NULL;
    EXPECT_EQ_INT(0, mdb_datafile_open(io, "ref", test_uuid, &df));
    OK(df != NULL);
    const mdb_datafile_info_t *read_info = mdb_datafile_info(df);
    OK(read_info != NULL);
    info.duplicates = 0;
    EXPECT_EQ_UINT64(info.size, read_info->size);
    EXPECT_EQ_UINT64(info.footer_crc, read_info->footer_crc);
    EXPECT_EQ_UINT64(info.strips, read_info->strips);
    EXPECT_EQ_UINT64(info.blocks, read_info->blocks);
    EXPECT_EQ_UINT64(info.points, read_info->points);
    EXPECT_EQ_UINT64(info.time_min, read_info->time_min);
    EXPECT_EQ_UINT64(info.time_max, read_info->time_max);
    EXPECT_EQ_UINT64(info.dir_offset, read_info->dir_offset);
    EXPECT_EQ_UINT64(info.dir_pages, read_info->dir_pages);
    EXPECT_EQ_UINT64(info.keys_offset, read_info->keys_offset);
    EXPECT_EQ_UINT64(info.present_offset, read_info->present_offset);
    EXPECT_EQ_UINT64(info.present_size, read_info->present_size);
    OK(read_info->last_chunk);
    OK(mdb_datafile_key_cmp(info.first_key, read_info->first_key) == 0);
    OK(mdb_datafile_key_cmp(info.last_key, read_info->last_key) == 0);
    OK(memcmp(read_info->params.uuid, test_uuid, sizeof(test_uuid)) == 0);
    EXPECT_EQ_UINT64(5, read_info->params.seq_min);
    EXPECT_EQ_UINT64(5, read_info->params.seq_max);
    EXPECT_EQ_INT(0, read_info->params.level);
    EXPECT_EQ_INT(0, read_info->params.chunk);
    EXPECT_EQ_UINT64(0, read_info->params.resolution);
    EXPECT_EQ_UINT64(P_START, read_info->params.partition_start);
    EXPECT_EQ_UINT64(DAY, read_info->params.partition_duration);
    EXPECT_EQ_UINT64(P_START + 100000, read_info->params.created);

    reader_t *reader = reader_new();
    OK(reader != NULL);
    EXPECT_EQ_INT(0, file_cmp(df, model, reader));
    EXPECT_EQ_UINT64(DATAFILE_PAGE, model->strips[0].offset);
    EXPECT_EQ_UINT64(44, model->strips[0].size);
    EXPECT_EQ_UINT64(DATAFILE_PAGE + 44, model->strips[1].offset);
    EXPECT_EQ_UINT64(22, model->strips[1].size);
    EXPECT_EQ_UINT64(DATAFILE_PAGE + 66, model->strips[2].offset);
    EXPECT_EQ_UINT64(34, model->strips[2].size);
    EXPECT_EQ_INT(0, present_cmp(df, model));

    /* the series by its key */
    mdb_datafile_strip_t strip;
    EXPECT_EQ_INT(0, mdb_datafile_cursor_find(&reader->cursor, 1, 300));
    EXPECT_EQ_UINT64(DATAFILE_PAGE + 44, reader->cursor.offset);
    EXPECT_EQ_INT(0, mdb_datafile_strip_read(&reader->cursor, &reader->buf, &reader->buf_size,
                                             &strip));
    EXPECT_EQ_UINT64(60000, strip.interval);
    EXPECT_EQ_INT(0, strip_cmp(&strip, &model->strips[1], reader));
    EXPECT_EQ_INT(ENOENT, mdb_datafile_cursor_find(&reader->cursor, 1, 299));
    EXPECT_EQ_INT(ENOENT, mdb_datafile_cursor_find(&reader->cursor, 2, 7));
    EXPECT_EQ_INT(ENOENT, mdb_datafile_cursor_find(&reader->cursor, 3, 1));
    EXPECT_EQ_INT(0, mdb_datafile_cursor_find(&reader->cursor, 2, 5));
    EXPECT_EQ_INT(0, mdb_datafile_cursor_find(&reader->cursor, 1, 7));

    reader_free(reader);
    mdb_datafile_close(df);
    model_free(model);
    mdb_io_mem_free(io);

    return 0;
}

/* Files with many strips at random: what is read is what was written */
static int check_roundtrip(size_t strips, uint64_t seed, unsigned int big, uint64_t id_step,
                           uint64_t want_pages)
{
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    model_t *model = model_random(strips, seed, big, id_step, 150);
    OK(model != NULL);

    mdb_datafile_params_t params = test_params();
    params.level = 2;
    params.seq_min = 57;
    params.seq_max = 129;
    params.chunk = 3;
    mdb_datafile_info_t info;
    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "tmp"));
    EXPECT_EQ_INT(0, model_write(io, model, &params, "tmp/f", "f", &info));
    EXPECT_EQ_UINT64(strips, info.strips);
    EXPECT_EQ_UINT64(0, info.duplicates);
    OK(mdb_datafile_key_cmp(info.first_key, model->strips[0].key) == 0);
    OK(mdb_datafile_key_cmp(info.last_key, model->strips[strips - 1].key) == 0);
    EXPECT_EQ_INT(0, dir_entries(io, "tmp"));
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    printf("%zu strips, %" PRIu64 " blocks, %" PRIu64 " points: %" PRIu64 " bytes, %" PRIu64
           " pages of directory, %" PRIu64 " bytes of present series\n", strips, info.blocks,
           info.points, info.size, info.dir_pages, info.present_size);
    if (want_pages > 0)
        OK(info.dir_pages >= want_pages);

    EXPECT_EQ_INT(0, mdb_datafile_check(io, "f", test_uuid, report_print, NULL));
    EXPECT_EQ_INT(0, mdb_datafile_check(io, "f", NULL, report_print, NULL));

    mdb_datafile_t *df = NULL;
    EXPECT_EQ_INT(0, mdb_datafile_open(io, "f", test_uuid, &df));
    const mdb_datafile_info_t *read_info = mdb_datafile_info(df);
    EXPECT_EQ_UINT64(info.size, read_info->size);
    EXPECT_EQ_UINT64(info.footer_crc, read_info->footer_crc);
    EXPECT_EQ_UINT64(info.blocks, read_info->blocks);
    EXPECT_EQ_UINT64(info.points, read_info->points);
    EXPECT_EQ_UINT64(info.time_min, read_info->time_min);
    EXPECT_EQ_UINT64(info.time_max, read_info->time_max);
    EXPECT_EQ_INT(2, read_info->params.level);
    EXPECT_EQ_UINT64(57, read_info->params.seq_min);
    EXPECT_EQ_UINT64(129, read_info->params.seq_max);
    EXPECT_EQ_INT(3, read_info->params.chunk);

    reader_t *reader = reader_new();
    OK(reader != NULL);

    /* with the directory in the file, and then in memory */
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1) {
            EXPECT_EQ_INT(0, mdb_datafile_load_directory(df));
            EXPECT_EQ_INT(0, mdb_datafile_load_directory(df));
        }

        EXPECT_EQ_INT(0, file_cmp(df, model, reader));
        EXPECT_EQ_INT(0, present_cmp(df, model));

        /* every key, in order and with the same cursor */
        int fails = 0;
        mdb_datafile_cursor_init(&reader->cursor, df);
        for (size_t i = 0; i < model->num; i++) {
            const model_strip_t *strip = &model->strips[i];
            if ((mdb_datafile_cursor_find(&reader->cursor, strip->key.metric,
                                          strip->key.id) != 0) ||
                (reader->cursor.offset != strip->offset) || (reader->cursor.size != strip->size))
                fails++;
        }
        EXPECT_EQ_INT(0, fails);

        /* at random, and reading the strip */
        for (size_t n = 0; n < 2000; n++) {
            const model_strip_t *mstrip = &model->strips[rnd() % model->num];
            mdb_datafile_strip_t strip;
            if ((mdb_datafile_cursor_find(&reader->cursor, mstrip->key.metric,
                                          mstrip->key.id) != 0) ||
                (reader->cursor.offset != mstrip->offset) ||
                (mdb_datafile_strip_read(&reader->cursor, &reader->buf, &reader->buf_size,
                                         &strip) != 0) ||
                (strip_cmp(&strip, mstrip, reader) != 0))
                fails++;
        }
        EXPECT_EQ_INT(0, fails);

        /* keys that the file has or not: the first one that is not less */
        for (size_t n = 0; n < 5000; n++) {
            const model_strip_t *near = &model->strips[rnd() % model->num];
            mdb_datafile_key_t key = near->key;
            switch (rnd() % 6) {
            case 0:
                key.id--;
                break;
            case 1:
                key.id++;
                break;
            case 2:
                key.metric--;
                break;
            case 3:
                key.metric++;
                key.id = 1 + rnd() % 3;
                break;
            case 4:
                key.id = rnd();
                break;
            default:
                break;
            }

            size_t want = model_lower_bound(model, key);
            int status = mdb_datafile_cursor_seek(&reader->cursor, key.metric, key.id);
            if (want == model->num) {
                if ((status != ENOENT) || reader->cursor.valid)
                    fails++;
            } else if ((status != 0) || !reader->cursor.valid ||
                       (mdb_datafile_key_cmp(reader->cursor.key, model->strips[want].key) != 0) ||
                       (reader->cursor.offset != model->strips[want].offset)) {
                fails++;
            }

            bool has = (want < model->num) &&
                       (mdb_datafile_key_cmp(model->strips[want].key, key) == 0);
            status = mdb_datafile_cursor_find(&reader->cursor, key.metric, key.id);
            if (status != (has ? 0 : ENOENT))
                fails++;
        }
        EXPECT_EQ_INT(0, fails);

        /* before the first key and after the last one */
        mdb_datafile_key_t first = model->strips[0].key;
        mdb_datafile_key_t last = model->strips[model->num - 1].key;
        EXPECT_EQ_INT(0, mdb_datafile_cursor_seek(&reader->cursor, 0, 0));
        OK(mdb_datafile_key_cmp(reader->cursor.key, first) == 0);
        EXPECT_EQ_INT(ENOENT, mdb_datafile_cursor_find(&reader->cursor, 0, 0));
        EXPECT_EQ_INT(ENOENT,
                      mdb_datafile_cursor_find(&reader->cursor, first.metric, first.id - 1));
        EXPECT_EQ_INT(0, mdb_datafile_cursor_seek(&reader->cursor, last.metric, last.id));
        OK(mdb_datafile_key_cmp(reader->cursor.key, last) == 0);
        EXPECT_EQ_INT(ENOENT, mdb_datafile_cursor_next(&reader->cursor));
        EXPECT_EQ_INT(ENOENT, mdb_datafile_cursor_next(&reader->cursor));
        EXPECT_EQ_INT(ENOENT, mdb_datafile_cursor_seek(&reader->cursor, last.metric, last.id + 1));
        EXPECT_EQ_INT(ENOENT, mdb_datafile_cursor_seek(&reader->cursor, UINT32_MAX, UINT64_MAX));
        EXPECT_EQ_INT(ENOENT, mdb_datafile_cursor_find(&reader->cursor, last.metric + 1, 1));
    }

    reader_free(reader);
    mdb_datafile_close(df);
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    model_free(model);
    mdb_io_mem_free(io);

    return 0;
}

DEF_TEST(roundtrip)
{
    /* one strip, and few of them */
    EXPECT_EQ_INT(0, check_roundtrip(1, 1, 0, 37, 0));
    EXPECT_EQ_INT(0, check_roundtrip(2, 2, 0, 37, 0));
    EXPECT_EQ_INT(0, check_roundtrip(40, 3, 3, 37, 0));
    /* several pages of directory */
    EXPECT_EQ_INT(0, check_roundtrip(SWEEP_NUM(6000, 1500), 4, 0, 37, SWEEP_NUM(4, 2)));
    /* big blocks: strips of more than what is written at once */
    EXPECT_EQ_INT(0, check_roundtrip(SWEEP_NUM(700, 150), 5, 4, 1000, 0));
    /* IDs of many bits: pages of the directory with less entries */
    EXPECT_EQ_INT(0, check_roundtrip(SWEEP_NUM(3000, 800), 6, 0, 0x100000000000ULL,
                                     SWEEP_NUM(7, 2)));

    return 0;
}

/* A writer for the checks of what is not valid */
static mdb_datafile_writer_t *writer_new(mdb_io_t *io, const mdb_datafile_params_t *params)
{
    mdb_datafile_writer_t *writer = NULL;

    if (mdb_datafile_writer_open(io, "f.tmp", params, &writer) != 0)
        return NULL;

    return writer;
}

/* Add a block of num points, every one step milliseconds after the one
 * before, to the strip of the writer. */
static int writer_block(mdb_datafile_writer_t *writer, mdb_value_type_t type, size_t num,
                        uint64_t start, uint64_t step)
{
    model_block_t block = {0};

    if (model_block_random(&block, type, num, start, step, 0) != 0) {
        model_block_reset(&block);
        return -1;
    }

    mdb_block_view_t view = mdb_block_view(block.block);
    int status = mdb_datafile_writer_block(writer, &view);

    model_block_reset(&block);

    return status;
}

/* What is not written: keys that do not grow, and blocks that are not valid */
DEF_TEST(invalid)
{
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    mdb_datafile_params_t params = test_params();
    mdb_datafile_writer_t *writer = NULL;
    mdb_datafile_info_t info;

    /* the parameters */
    EXPECT_EQ_INT(EINVAL, mdb_datafile_writer_open(NULL, "f.tmp", &params, &writer));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_writer_open(io, NULL, &params, &writer));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_writer_open(io, "f.tmp", NULL, &writer));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_writer_open(io, "f.tmp", &params, NULL));
    mdb_datafile_params_t bad = params;
    bad.level = DATAFILE_LEVELS;
    EXPECT_EQ_INT(EINVAL, mdb_datafile_writer_open(io, "f.tmp", &bad, &writer));
    bad = params;
    bad.seq_min = bad.seq_max + 1;
    EXPECT_EQ_INT(EINVAL, mdb_datafile_writer_open(io, "f.tmp", &bad, &writer));
    bad = params;
    bad.resolution = 60000;
    EXPECT_EQ_INT(EINVAL, mdb_datafile_writer_open(io, "f.tmp", &bad, &writer));
    bad = params;
    bad.partition_duration = 0;
    EXPECT_EQ_INT(EINVAL, mdb_datafile_writer_open(io, "f.tmp", &bad, &writer));
    bad = params;
    bad.partition_start = UINT64_MAX - DAY + 1;
    EXPECT_EQ_INT(EINVAL, mdb_datafile_writer_open(io, "f.tmp", &bad, &writer));
    OK(writer == NULL);
    EXPECT_EQ_INT(ENOENT, mdb_datafile_writer_open(io, "none/f.tmp", &params, &writer));
    OK(writer == NULL);
    EXPECT_EQ_INT(0, dir_entries(io, "/"));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_writer_strip(NULL, 1, 1, 0));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_writer_block(NULL, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_writer_finish(NULL, true, "f", &info));
    mdb_datafile_writer_abort(NULL);

    /* A key that is not greater than the one before: the same one, a lower
     * ID in the metric, and a lower metric */
    static const struct {
        uint32_t metric;
        uint64_t id;
    } keys[] = {{5, 100}, {5, 99}, {5, 1}, {4, 200}, {4, UINT64_MAX}, {1, 1}, {0, 200}, {6, 0},
                {0, 0}};
    for (size_t i = 0; i < (sizeof(keys) / sizeof(keys[0])); i++) {
        writer = writer_new(io, &params);
        OK1(writer != NULL, "writer_new");
        OK1(mdb_datafile_writer_strip(writer, 5, 100, 1000) == 0, "mdb_datafile_writer_strip");
        OK1(writer_block(writer, MDB_VALUE_TYPE_GAUGE_INT64, 10, P_START, 1000) == 0,
            "mdb_datafile_writer_block");
        OK1(mdb_datafile_writer_strip(writer, keys[i].metric, keys[i].id, 1000) == EINVAL,
            "a key that does not grow");
        /* nothing is written after it */
        OK1(mdb_datafile_writer_strip(writer, 9, 900, 1000) == EINVAL, "after the error");
        OK1(writer_block(writer, MDB_VALUE_TYPE_GAUGE_INT64, 10, P_START, 1000) == EINVAL,
            "after the error");
        OK1(mdb_datafile_writer_finish(writer, true, "f", &info) == EINVAL,
            "mdb_datafile_writer_finish");
        OK1(dir_entries(io, "/") == 0, "the file is removed");
    }

    /* the keys that grow are written: the next ID, the next metric with a
     * lower ID, and the last ones */
    writer = writer_new(io, &params);
    OK(writer != NULL);
    EXPECT_EQ_INT(0, mdb_datafile_writer_strip(writer, 5, 100, 1000));
    EXPECT_EQ_INT(0, writer_block(writer, MDB_VALUE_TYPE_GAUGE_INT64, 10, P_START, 1000));
    EXPECT_EQ_INT(0, mdb_datafile_writer_strip(writer, 5, 101, 1000));
    EXPECT_EQ_INT(0, writer_block(writer, MDB_VALUE_TYPE_GAUGE_INT64, 10, P_START, 1000));
    EXPECT_EQ_INT(0, mdb_datafile_writer_strip(writer, 6, 1, 1000));
    EXPECT_EQ_INT(0, writer_block(writer, MDB_VALUE_TYPE_GAUGE_INT64, 10, P_START, 1000));
    EXPECT_EQ_INT(0, mdb_datafile_writer_strip(writer, UINT32_MAX, UINT64_MAX - 1, UINT64_MAX));
    EXPECT_EQ_INT(0, writer_block(writer, MDB_VALUE_TYPE_GAUGE_INT64, 10, P_START, 1000));
    EXPECT_EQ_INT(0, mdb_datafile_writer_strip(writer, UINT32_MAX, UINT64_MAX, 0));
    EXPECT_EQ_INT(0, writer_block(writer, MDB_VALUE_TYPE_GAUGE_INT64, 10, P_START, 1000));
    EXPECT_EQ_INT(0, mdb_datafile_writer_finish(writer, false, "f", &info));
    EXPECT_EQ_UINT64(5, info.strips);
    OK(!info.last_chunk);
    EXPECT_EQ_INT(0, mdb_datafile_check(io, "f", test_uuid, report_print, NULL));
    mdb_datafile_t *df = NULL;
    EXPECT_EQ_INT(0, mdb_datafile_open(io, "f", test_uuid, &df));
    OK(!mdb_datafile_info(df)->last_chunk);
    reader_t *reader = reader_new();
    OK(reader != NULL);
    mdb_datafile_cursor_init(&reader->cursor, df);
    mdb_datafile_strip_t strip;
    EXPECT_EQ_INT(0, mdb_datafile_cursor_find(&reader->cursor, UINT32_MAX, UINT64_MAX - 1));
    EXPECT_EQ_INT(0, mdb_datafile_strip_read(&reader->cursor, &reader->buf, &reader->buf_size,
                                             &strip));
    EXPECT_EQ_UINT64(UINT64_MAX, strip.interval);
    EXPECT_EQ_INT(0, mdb_datafile_cursor_find(&reader->cursor, UINT32_MAX, UINT64_MAX));
    EXPECT_EQ_INT(ENOENT, mdb_datafile_cursor_next(&reader->cursor));
    reader_free(reader);
    mdb_datafile_close(df);
    EXPECT_EQ_INT(0, mdb_io_unlink(io, "f"));

    /* An ID in two metrics: it is seen when the file is finished */
    writer = writer_new(io, &params);
    OK(writer != NULL);
    EXPECT_EQ_INT(0, mdb_datafile_writer_strip(writer, 5, 100, 1000));
    EXPECT_EQ_INT(0, writer_block(writer, MDB_VALUE_TYPE_GAUGE_INT64, 10, P_START, 1000));
    EXPECT_EQ_INT(0, mdb_datafile_writer_strip(writer, 6, 100, 1000));
    EXPECT_EQ_INT(0, writer_block(writer, MDB_VALUE_TYPE_GAUGE_INT64, 10, P_START, 1000));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_writer_finish(writer, true, "f", &info));
    EXPECT_EQ_INT(0, dir_entries(io, "/"));

    /* A file without strips, a strip without blocks and a block without
     * strip */
    writer = writer_new(io, &params);
    OK(writer != NULL);
    EXPECT_EQ_INT(EINVAL, mdb_datafile_writer_finish(writer, true, "f", &info));
    EXPECT_EQ_INT(0, dir_entries(io, "/"));

    writer = writer_new(io, &params);
    OK(writer != NULL);
    EXPECT_EQ_INT(EINVAL, writer_block(writer, MDB_VALUE_TYPE_GAUGE_INT64, 10, P_START, 1000));
    mdb_datafile_writer_abort(writer);
    EXPECT_EQ_INT(0, dir_entries(io, "/"));

    writer = writer_new(io, &params);
    OK(writer != NULL);
    EXPECT_EQ_INT(0, mdb_datafile_writer_strip(writer, 5, 100, 1000));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_writer_strip(writer, 5, 101, 1000));
    mdb_datafile_writer_abort(writer);

    writer = writer_new(io, &params);
    OK(writer != NULL);
    EXPECT_EQ_INT(0, mdb_datafile_writer_strip(writer, 5, 100, 1000));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_writer_finish(writer, true, "f", &info));
    EXPECT_EQ_INT(0, dir_entries(io, "/"));

    /* Blocks that are not all in the partition, or not after the block
     * before */
    static const struct {
        uint64_t start; /* after the start of the partition */
        size_t num;
        uint64_t step;
        int status;
    } blocks[] = {
        {0, 1, 1, 0},                 /* the first millisecond */
        {DAY - 1, 1, 1, 0},           /* the last one */
        {DAY - 10, 10, 1, 0},         /* its last point in the last one */
        {DAY - 10, 11, 1, EINVAL},    /* its last point in the next partition */
        {DAY, 1, 1, EINVAL},          /* all of it in the next partition */
        {DAY + 1000, 5, 1000, EINVAL},
        {UINT64_MAX - P_START - 5, 2, 1, EINVAL},
    };
    for (size_t i = 0; i < (sizeof(blocks) / sizeof(blocks[0])); i++) {
        writer = writer_new(io, &params);
        OK1(writer != NULL, "writer_new");
        OK1(mdb_datafile_writer_strip(writer, 5, 100, 1000) == 0, "mdb_datafile_writer_strip");
        EXPECT_EQ_INT(blocks[i].status,
                      writer_block(writer, MDB_VALUE_TYPE_GAUGE_INT64, blocks[i].num,
                                   P_START + blocks[i].start, blocks[i].step));
        EXPECT_EQ_INT(blocks[i].status, mdb_datafile_writer_finish(writer, true, "f", &info));
        if (blocks[i].status == 0) {
            OK1(mdb_datafile_check(io, "f", test_uuid, report_print, NULL) == 0,
                "mdb_datafile_check");
            OK1(mdb_io_unlink(io, "f") == 0, "mdb_io_unlink");
        }
        OK1(dir_entries(io, "/") == 0, "no files");
    }

    /* before the partition */
    writer = writer_new(io, &params);
    OK(writer != NULL);
    EXPECT_EQ_INT(0, mdb_datafile_writer_strip(writer, 5, 100, 1000));
    EXPECT_EQ_INT(EINVAL, writer_block(writer, MDB_VALUE_TYPE_GAUGE_INT64, 3, P_START - 1, 1000));
    mdb_datafile_writer_abort(writer);

    /* a block that starts before the end of the block before */
    writer = writer_new(io, &params);
    OK(writer != NULL);
    EXPECT_EQ_INT(0, mdb_datafile_writer_strip(writer, 5, 100, 1000));
    EXPECT_EQ_INT(0, writer_block(writer, MDB_VALUE_TYPE_GAUGE_INT64, 10, P_START + 5000, 1000));
    EXPECT_EQ_INT(EINVAL, writer_block(writer, MDB_VALUE_TYPE_GAUGE_INT64, 10, P_START + 13999,
                                       1000));
    mdb_datafile_writer_abort(writer);

    writer = writer_new(io, &params);
    OK(writer != NULL);
    EXPECT_EQ_INT(0, mdb_datafile_writer_strip(writer, 5, 100, 1000));
    EXPECT_EQ_INT(0, writer_block(writer, MDB_VALUE_TYPE_GAUGE_INT64, 10, P_START + 5000, 1000));
    EXPECT_EQ_INT(EINVAL, writer_block(writer, MDB_VALUE_TYPE_GAUGE_INT64, 2, P_START, 1000));
    mdb_datafile_writer_abort(writer);

    /* blocks with fields that are not the ones of a block */
    model_block_t mblock = {0};
    EXPECT_EQ_INT(0, model_block_random(&mblock, MDB_VALUE_TYPE_GAUGE_INT64, 10, P_START, 1000,
                                        0));
    static const char *const fields[] = {"data", "num 0", "num", "type", "codec", "time_size",
                                         "span of one point", "span"};
    for (size_t i = 0; i < (sizeof(fields) / sizeof(fields[0])); i++) {
        mdb_block_view_t view = mdb_block_view(mblock.block);
        switch (i) {
        case 0:
            view.data = NULL;
            break;
        case 1:
            view.num = 0;
            break;
        case 2:
            view.num = MDB_BLOCK_MAX_POINTS + 1;
            break;
        case 3:
            view.type = MDB_VALUE_TYPE_STATE_SET + 1;
            break;
        case 4:
            view.codec = MDB_CODEC_VALUE_ALP + 1;
            break;
        case 5:
            view.time_size = 0;
            break;
        case 6:
            view.num = 1;
            break;
        default:
            view.span = 8;
            break;
        }

        writer = writer_new(io, &params);
        OK1(writer != NULL, "writer_new");
        OK1(mdb_datafile_writer_strip(writer, 5, 100, 1000) == 0, "mdb_datafile_writer_strip");
        OK1(mdb_datafile_writer_block(writer, &view) == EINVAL, fields[i]);
        mdb_datafile_writer_abort(writer);
    }
    writer = writer_new(io, &params);
    OK(writer != NULL);
    EXPECT_EQ_INT(0, mdb_datafile_writer_strip(writer, 5, 100, 1000));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_writer_block(writer, NULL));
    mdb_datafile_writer_abort(writer);
    model_block_reset(&mblock);

    EXPECT_EQ_INT(0, dir_entries(io, "/"));
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    return 0;
}

/* The sizes that the format has: the longest block, the biggest one and a
 * strip that is bigger than what is written at once */
DEF_TEST(limits)
{
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);

    /* A partition of 60 days, for a block of 2^32 - 1 milliseconds */
    mdb_datafile_params_t params = test_params();
    params.partition_duration = 60 * DAY;

    model_t *model = calloc(1, sizeof(*model));
    OK(model != NULL);
    model->num = 3;
    model->strips = calloc(model->num, sizeof(*model->strips));
    OK(model->strips != NULL);

    /* the first millisecond of the partition and the longest block */
    model_strip_t *strip = &model->strips[0];
    strip->key = (mdb_datafile_key_t){.metric = 1, .id = 1};
    strip->num = 2;
    strip->blocks = calloc(strip->num, sizeof(*strip->blocks));
    OK(strip->blocks != NULL);
    uint64_t long_times[] = {P_START, P_START + UINT32_MAX};
    mdb_point_value_t long_values[] = {{.float64 = 0.5}, {.float64 = -0.0}};
    EXPECT_EQ_INT(0, model_block_set(&strip->blocks[0], MDB_VALUE_TYPE_COUNTER_FLOAT64, 2,
                                     long_times, long_values));
    EXPECT_EQ_UINT64(UINT32_MAX, strip->blocks[0].block->span);
    /* and one more, that ends in the last millisecond */
    uint64_t last_times[] = {P_START + (uint64_t)UINT32_MAX + 1, P_START + 60 * DAY - 1};
    EXPECT_EQ_INT(0, model_block_set(&strip->blocks[1], MDB_VALUE_TYPE_COUNTER_FLOAT64, 2,
                                     last_times, long_values));

    /* blocks of 4096 points with values of 8 bytes: 32 KiB of values */
    strip = &model->strips[1];
    strip->key = (mdb_datafile_key_t){.metric = 1, .id = 2};
    strip->interval = 1;
    strip->num = 12;
    strip->blocks = calloc(strip->num, sizeof(*strip->blocks));
    OK(strip->blocks != NULL);
    uint64_t start = P_START + 7;
    size_t body = 0;
    for (size_t i = 0; i < strip->num; i++) {
        static uint64_t times[MDB_BLOCK_MAX_POINTS];
        static mdb_point_value_t values[MDB_BLOCK_MAX_POINTS];
        for (size_t j = 0; j < MDB_BLOCK_MAX_POINTS; j++) {
            times[j] = start + j * 3 + (rnd() % 3);
            values[j].uint64 = rnd();
        }
        OK1(model_block_set(&strip->blocks[i], MDB_VALUE_TYPE_GAUGE_FLOAT64,
                            MDB_BLOCK_MAX_POINTS, times, values) == 0, "model_block_set");
        OK1(strip->blocks[i].block->value_size == (MDB_BLOCK_MAX_POINTS * 8), "values of 8 bytes");
        body += mdb_block_size(strip->blocks[i].block);
        start = times[MDB_BLOCK_MAX_POINTS - 1] + 1;
    }
    OK(body > (256 * 1024));

    /* the smallest strip */
    strip = &model->strips[2];
    strip->key = (mdb_datafile_key_t){.metric = 2, .id = 3};
    strip->num = 1;
    strip->blocks = calloc(strip->num, sizeof(*strip->blocks));
    OK(strip->blocks != NULL);
    uint64_t info_time = P_START + 100;
    EXPECT_EQ_INT(0, model_block_set(&strip->blocks[0], MDB_VALUE_TYPE_INFO, 1, &info_time,
                                     NULL));

    mdb_datafile_info_t info;
    EXPECT_EQ_INT(0, model_write(io, model, &params, "f.tmp", "f", &info));
    EXPECT_EQ_UINT64(3, info.strips);
    EXPECT_EQ_UINT64(15, info.blocks);
    EXPECT_EQ_UINT64(2 + 2 + 12 * MDB_BLOCK_MAX_POINTS + 1, info.points);
    EXPECT_EQ_UINT64(P_START, info.time_min);
    EXPECT_EQ_UINT64(P_START + 60 * DAY - 1, info.time_max);
    EXPECT_EQ_INT(0, mdb_datafile_check(io, "f", test_uuid, report_print, NULL));

    mdb_datafile_t *df = NULL;
    EXPECT_EQ_INT(0, mdb_datafile_open(io, "f", test_uuid, &df));
    EXPECT_EQ_UINT64(60 * DAY, mdb_datafile_info(df)->params.partition_duration);
    reader_t *reader = reader_new();
    OK(reader != NULL);
    EXPECT_EQ_INT(0, file_cmp(df, model, reader));
    EXPECT_EQ_INT(0, present_cmp(df, model));
    /* its four integers, the six fields of a block, two bytes of times
     * and the CRC */
    EXPECT_EQ_UINT64(16, model->strips[2].size);
    OK(model->strips[1].size > (256 * 1024));
    reader_free(reader);
    mdb_datafile_close(df);

    model_free(model);
    mdb_io_mem_free(io);

    return 0;
}

/* Two blocks with a point of the same time: the last one that came is the
 * one that is written */
DEF_TEST(duplicates)
{
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    mdb_datafile_params_t params = test_params();

    /* What is given to the writer, and what the file has to have */
    static const struct {
        size_t num;    /* points of the block */
        uint64_t time; /* of its first point, after the start of the partition */
        int64_t value; /* of its first point: every point has one more */
        size_t want;   /* points that are written of it */
    } blocks[] = {
        {5, 1000, 100, 4},  /* 1000..5000: its last point is the first of the next */
        {1, 5000, 200, 0},  /* a block of a point that is not written */
        {1, 5000, 300, 1},  /* the same time again: the one that is kept */
        {3, 6000, 400, 2},  /* 6000..8000 */
        {2, 8000, 500, 1},  /* 8000 and 9000 */
        {4, 9000, 600, 4},  /* 9000..12000 */
        {2, 13000, 700, 2}, /* a block that is after the one before */
    };
    enum { BLOCKS = sizeof(blocks) / sizeof(blocks[0]) };

    mdb_datafile_writer_t *writer = writer_new(io, &params);
    OK(writer != NULL);

    /* a strip before, where the first block is the one that is not written */
    EXPECT_EQ_INT(0, mdb_datafile_writer_strip(writer, 1, 5, 1000));
    uint64_t one_time = P_START + 77;
    mdb_point_value_t one_value = {.int64 = 1};
    model_block_t first = {0};
    EXPECT_EQ_INT(0, model_block_set(&first, MDB_VALUE_TYPE_GAUGE_INT64, 1, &one_time,
                                     &one_value));
    mdb_block_view_t view = mdb_block_view(first.block);
    EXPECT_EQ_INT(0, mdb_datafile_writer_block(writer, &view));
    model_block_reset(&first);
    one_value.int64 = 2;
    EXPECT_EQ_INT(0, model_block_set(&first, MDB_VALUE_TYPE_GAUGE_INT64, 1, &one_time,
                                     &one_value));
    view = mdb_block_view(first.block);
    EXPECT_EQ_INT(0, mdb_datafile_writer_block(writer, &view));
    model_block_reset(&first);

    EXPECT_EQ_INT(0, mdb_datafile_writer_strip(writer, 1, 9, 1000));
    for (size_t i = 0; i < BLOCKS; i++) {
        uint64_t times[8];
        mdb_point_value_t values[8];
        for (size_t j = 0; j < blocks[i].num; j++) {
            times[j] = P_START + blocks[i].time + j * 1000;
            values[j].int64 = blocks[i].value + (int64_t)j;
        }
        model_block_t block = {0};
        OK1(model_block_set(&block, MDB_VALUE_TYPE_GAUGE_INT64, blocks[i].num, times,
                            values) == 0, "model_block_set");
        view = mdb_block_view(block.block);
        OK1(mdb_datafile_writer_block(writer, &view) == 0, "mdb_datafile_writer_block");
        model_block_reset(&block);
    }

    mdb_datafile_info_t info;
    EXPECT_EQ_INT(0, mdb_datafile_writer_finish(writer, true, "f", &info));
    EXPECT_EQ_UINT64(2, info.strips);
    EXPECT_EQ_UINT64(1 + 6, info.blocks);
    EXPECT_EQ_UINT64(1 + 14, info.points);
    EXPECT_EQ_UINT64(1 + 4, info.duplicates);
    EXPECT_EQ_UINT64(P_START + 77, info.time_min);
    EXPECT_EQ_UINT64(P_START + 14000, info.time_max);
    EXPECT_EQ_INT(0, mdb_datafile_check(io, "f", test_uuid, report_print, NULL));

    mdb_datafile_t *df = NULL;
    EXPECT_EQ_INT(0, mdb_datafile_open(io, "f", test_uuid, &df));
    reader_t *reader = reader_new();
    OK(reader != NULL);
    mdb_datafile_cursor_init(&reader->cursor, df);
    mdb_datafile_strip_t strip;
    mdb_datafile_blocks_t iter;

    /* the first strip has the second point */
    EXPECT_EQ_INT(0, mdb_datafile_cursor_find(&reader->cursor, 1, 5));
    EXPECT_EQ_INT(0, mdb_datafile_strip_read(&reader->cursor, &reader->buf, &reader->buf_size,
                                             &strip));
    mdb_datafile_strip_blocks(&strip, &iter);
    EXPECT_EQ_INT(0, mdb_datafile_blocks_next(&iter, &view));
    EXPECT_EQ_INT(1, view.num);
    EXPECT_EQ_UINT64(P_START + 77, view.time);
    EXPECT_EQ_INT(0, mdb_block_view_decode(&view, reader->times, reader->values));
    EXPECT_EQ_INT64(2, reader->values[0].int64);
    EXPECT_EQ_INT(ENOENT, mdb_datafile_blocks_next(&iter, &view));

    /* and the other one every time one time, with the last value */
    EXPECT_EQ_INT(0, mdb_datafile_cursor_find(&reader->cursor, 1, 9));
    EXPECT_EQ_INT(0, mdb_datafile_strip_read(&reader->cursor, &reader->buf, &reader->buf_size,
                                             &strip));
    mdb_datafile_strip_blocks(&strip, &iter);
    uint64_t prev_time = 0;
    for (size_t i = 0; i < BLOCKS; i++) {
        if (blocks[i].want == 0)
            continue;

        OK1(mdb_datafile_blocks_next(&iter, &view) == 0, "mdb_datafile_blocks_next");
        EXPECT_EQ_INT(blocks[i].want, view.num);
        OK1(mdb_block_view_decode(&view, reader->times, reader->values) == 0,
            "mdb_block_view_decode");
        for (size_t j = 0; j < view.num; j++) {
            EXPECT_EQ_UINT64(P_START + blocks[i].time + j * 1000, reader->times[j]);
            EXPECT_EQ_INT64(blocks[i].value + (int64_t)j, reader->values[j].int64);
            OK1(reader->times[j] > prev_time, "the time grows");
            prev_time = reader->times[j];
        }
    }
    EXPECT_EQ_INT(ENOENT, mdb_datafile_blocks_next(&iter, &view));

    reader_free(reader);
    mdb_datafile_close(df);
    mdb_io_mem_free(io);

    return 0;
}

/* Read all the strips of a file that can be damaged: 0 if every strip that
 * is read without error is the one of the model, and all of them if there
 * is no error; 1 if something that is not what was written is read. */
static int file_read_damaged(mdb_io_t *io, const char *path, const model_t *model,
                             reader_t *reader, bool *ret_error)
{
    mdb_datafile_t *df = NULL;

    *ret_error = true;

    if (mdb_datafile_open(io, path, test_uuid, &df) != 0)
        return 0;

    mdb_datafile_cursor_init(&reader->cursor, df);

    int result = 0;
    size_t num = 0;
    int status = mdb_datafile_cursor_first(&reader->cursor);
    while (status == 0) {
        if ((num >= model->num) ||
            (mdb_datafile_key_cmp(reader->cursor.key, model->strips[num].key) != 0)) {
            result = 1;
            break;
        }

        mdb_datafile_strip_t strip;
        status = mdb_datafile_strip_read(&reader->cursor, &reader->buf, &reader->buf_size, &strip);
        if (status != 0)
            break;

        int cmp = strip_cmp(&strip, &model->strips[num], reader);
        if (cmp == 1) {
            result = 1;
            break;
        }
        if (cmp == 2) {
            status = EBADMSG;
            break;
        }

        num++;
        status = mdb_datafile_cursor_next(&reader->cursor);
    }

    if (status == ENOENT) {
        *ret_error = false;
        if (num != model->num)
            result = 1;
    }

    mdb_datafile_close(df);

    return result;
}

typedef struct {
    size_t changes;
    size_t undetected;  /* the check says that the file is right */
    size_t wrong;       /* something that was not written is read */
    size_t read_errors; /* reading all the strips returns an error */
    size_t no_report;   /* the check does not say what is wrong */
} damage_t;

/* Change the bit of a file, look at what is read, and set it again. */
static int damage_bit(mdb_io_t *io, const char *path, const model_t *model, reader_t *reader,
                      uint64_t offset, unsigned int bit, damage_t *damage)
{
    mdb_io_file_t *file = NULL;
    uint8_t byte = 0;

    if ((mdb_io_open(io, path, MDB_IO_WRITE, &file) != 0) ||
        (mdb_io_pread_all(file, &byte, 1, offset) != 0)) {
        mdb_io_close(file);
        return -1;
    }

    uint8_t changed = byte ^ (uint8_t)(1U << bit);
    int status = mdb_io_pwrite(file, &changed, 1, offset);

    if (status == 0) {
        unsigned int reports = 0;
        bool error = false;

        damage->changes++;
        if (mdb_datafile_check(io, path, test_uuid, report_count, &reports) == 0) {
            damage->undetected++;
            printf("the bit %u of the byte %" PRIu64 " is not seen\n", bit, offset);
        } else if (reports == 0) {
            damage->no_report++;
        }

        if (file_read_damaged(io, path, model, reader, &error) != 0) {
            damage->wrong++;
            printf("with the bit %u of the byte %" PRIu64 " other points are read\n", bit,
                   offset);
        }
        if (error)
            damage->read_errors++;

        status = mdb_io_pwrite(file, &byte, 1, offset);
    }

    mdb_io_close(file);

    return status;
}

/* Every bit of the file of reference: all of them are seen */
DEF_TEST(damage_bits)
{
    static uint8_t data[REFERENCE_SIZE];
    reference_bytes(data);

    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    model_t *model = reference_model();
    OK(model != NULL);
    reader_t *reader = reader_new();
    OK(reader != NULL);
    EXPECT_EQ_INT(0, file_put(io, "f", data, REFERENCE_SIZE));
    EXPECT_EQ_INT(0, mdb_datafile_check(io, "f", test_uuid, report_print, NULL));

    damage_t damage = {0};
    int fails = 0;
    size_t bits = 0;
    for (uint64_t offset = 0; offset < REFERENCE_SIZE; offset++) {
        for (unsigned int bit = 0; bit < 8; bit++) {
            /* some of them in the test, of all the pages */
            if (!SWEEP_PICK(offset * 8 + bit, 211))
                continue;
            bits++;
            if (damage_bit(io, "f", model, reader, offset, bit, &damage) != 0)
                fails++;
        }
    }
    EXPECT_EQ_INT(0, fails);
    printf("%zu bits changed: %zu not seen, %zu with other points, %zu with an error when the "
           "strips are read\n", damage.changes, damage.undetected, damage.wrong,
           damage.read_errors);
    EXPECT_EQ_INT(bits, damage.changes);
    EXPECT_EQ_INT(SWEEP_NUM(REFERENCE_SIZE * 8, (REFERENCE_SIZE * 8 + 210) / 211), bits);
    EXPECT_EQ_INT(0, damage.undetected);
    EXPECT_EQ_INT(0, damage.wrong);
    EXPECT_EQ_INT(0, damage.no_report);

    /* the file is the one that it was */
    EXPECT_EQ_INT(0, mdb_datafile_check(io, "f", test_uuid, report_print, NULL));

    reader_free(reader);
    model_free(model);
    mdb_io_mem_free(io);

    return 0;
}

/* A file of the size of the one of the plan, 262 KB: a bit changed in 4000
 * places and the file cut in 1000 places, at random. All is seen. */
DEF_TEST(damage_random)
{
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    model_t *model = model_random(1500, 77, 0, 37, 60);
    OK(model != NULL);
    reader_t *reader = reader_new();
    OK(reader != NULL);

    mdb_datafile_params_t params = test_params();
    mdb_datafile_info_t info;
    EXPECT_EQ_INT(0, model_write(io, model, &params, "f.tmp", "f", &info));
    printf("%" PRIu64 " bytes, %" PRIu64 " strips, %" PRIu64 " pages of directory\n", info.size,
           info.strips, info.dir_pages);
    OK(info.size > (200 * 1024));
    OK(info.size < (300 * 1024));
    OK(info.dir_pages >= 2);
    EXPECT_EQ_INT(0, mdb_datafile_check(io, "f", test_uuid, report_print, NULL));

    size_t size = 0;
    uint8_t *data = file_bytes(io, "f", &size);
    OK(data != NULL);

    rnd_state = 0x243f6a8885a308d3ULL;
    damage_t damage = {0};
    int fails = 0;
    for (size_t n = 0; n < SWEEP_NUM(4000, 60); n++) {
        if (damage_bit(io, "f", model, reader, rnd() % size, (unsigned int)(rnd() % 8),
                       &damage) != 0)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    printf("%zu bits changed: %zu not seen, %zu with other points, %zu with an error when the "
           "strips are read\n", damage.changes, damage.undetected, damage.wrong,
           damage.read_errors);
    EXPECT_EQ_INT(SWEEP_NUM(4000, 60), damage.changes);
    EXPECT_EQ_INT(0, damage.undetected);
    EXPECT_EQ_INT(0, damage.wrong);
    EXPECT_EQ_INT(0, damage.no_report);
    EXPECT_EQ_INT(0, mdb_datafile_check(io, "f", test_uuid, report_print, NULL));

    /* The file that is cut: also at the end of a page, and with nothing */
    size_t undetected = 0;
    size_t opened = 0;
    for (size_t n = 0; n < SWEEP_NUM(1000, 70); n++) {
        size_t cut = (size_t)(rnd() % size);
        if (n < 60)
            cut = n * DATAFILE_PAGE < size ? n * DATAFILE_PAGE : 0;

        OK1(file_put(io, "cut", data, cut) == 0, "file_put");

        mdb_datafile_t *df = NULL;
        if (mdb_datafile_open(io, "cut", test_uuid, &df) == 0)
            opened++;
        mdb_datafile_close(df);

        if (mdb_datafile_check(io, "cut", test_uuid, NULL, NULL) == 0) {
            undetected++;
            printf("the file cut at %zu is not seen\n", cut);
        }
    }
    EXPECT_EQ_INT(0, undetected);
    EXPECT_EQ_INT(0, opened);

    /* More than a bit: bytes that are other ones, pages of zeros, pages
     * that are another one of the file, and a file with more bytes */
    static uint8_t page[DATAFILE_PAGE];
    uint8_t *changed = malloc(size + DATAFILE_PAGE);
    OK(changed != NULL);
    size_t same = 0;
    undetected = 0;
    size_t wrong = 0;
    for (size_t n = 0; n < SWEEP_NUM(1500, 40); n++) {
        size_t changed_size = size;
        memcpy(changed, data, size);
        memset(changed + size, 0, DATAFILE_PAGE);

        size_t first = (size_t)(rnd() % (size / DATAFILE_PAGE));
        size_t second = (size_t)(rnd() % (size / DATAFILE_PAGE));
        switch (n % 5) {
        case 0: {
            size_t len = 1 + (size_t)(rnd() % 64);
            size_t at = (size_t)(rnd() % (size - len));
            for (size_t i = 0; i < len; i++)
                changed[at + i] = (uint8_t)rnd();
            break;
        }
        case 1:
            memset(changed + first * DATAFILE_PAGE, 0, DATAFILE_PAGE);
            break;
        case 2:
            memcpy(changed + first * DATAFILE_PAGE, data + second * DATAFILE_PAGE, DATAFILE_PAGE);
            break;
        case 3:
            memcpy(page, changed + first * DATAFILE_PAGE, DATAFILE_PAGE);
            memcpy(changed + first * DATAFILE_PAGE, changed + second * DATAFILE_PAGE,
                   DATAFILE_PAGE);
            memcpy(changed + second * DATAFILE_PAGE, page, DATAFILE_PAGE);
            break;
        default:
            changed_size = size + 1 + (size_t)(rnd() % DATAFILE_PAGE);
            break;
        }

        /* a page of zeros in the place of another one */
        if ((changed_size == size) && (memcmp(changed, data, size) == 0)) {
            same++;
            continue;
        }

        OK1(file_put(io, "bad", changed, changed_size) == 0, "file_put");
        if (mdb_datafile_check(io, "bad", test_uuid, NULL, NULL) == 0)
            undetected++;
        bool error = false;
        if (file_read_damaged(io, "bad", model, reader, &error) != 0)
            wrong++;
    }
    printf("1500 changes of more than a bit: %zu that change nothing, %zu not seen, %zu with "
           "other points\n", same, undetected, wrong);
    EXPECT_EQ_INT(0, undetected);
    EXPECT_EQ_INT(0, wrong);
    OK(same < 100);

    free(changed);
    free(data);
    reader_free(reader);
    model_free(model);
    mdb_io_mem_free(io);

    return 0;
}

/* Set a field of a page that has a CRC, the header or the footer, and its
 * CRC again. */
static int page_set(mdb_io_t *io, const char *path, uint64_t page_offset, size_t field,
                    const uint8_t *value, size_t size)
{
    uint8_t page[DATAFILE_PAGE];
    mdb_io_file_t *file = NULL;

    int status = mdb_io_open(io, path, MDB_IO_WRITE, &file);
    if (status != 0)
        return status;

    status = mdb_io_pread_all(file, page, sizeof(page), page_offset);
    if (status == 0) {
        memcpy(page + field, value, size);
        mdb_le32_put(page + 12, mdb_crc32c(page + 16, sizeof(page) - 16));
        status = mdb_io_pwrite(file, page, sizeof(page), page_offset);
    }

    mdb_io_close(file);

    return status;
}

/* Files that are not opened, and that are not damaged */
DEF_TEST(open)
{
    static uint8_t data[REFERENCE_SIZE];
    reference_bytes(data);

    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    mdb_datafile_t *df = NULL;
    unsigned int reports = 0;

    EXPECT_EQ_INT(EINVAL, mdb_datafile_open(NULL, "f", test_uuid, &df));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_open(io, NULL, test_uuid, &df));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_open(io, "f", test_uuid, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_check(NULL, "f", test_uuid, NULL, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_check(io, NULL, test_uuid, NULL, NULL));
    EXPECT_EQ_INT(ENOENT, mdb_datafile_open(io, "f", test_uuid, &df));
    OK(df == NULL);
    EXPECT_EQ_INT(ENOENT, mdb_datafile_check(io, "f", test_uuid, report_count, &reports));
    EXPECT_EQ_INT(1, reports);
    mdb_datafile_close(NULL);
    OK(mdb_datafile_info(NULL) == NULL);
    EXPECT_EQ_INT(EINVAL, mdb_datafile_load_directory(NULL));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_cursor_first(NULL));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_cursor_next(NULL));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_cursor_seek(NULL, 1, 1));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_cursor_find(NULL, 1, 1));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_present(NULL, present_add, NULL));

    /* files that are not data files */
    EXPECT_EQ_INT(0, file_put(io, "empty", data, 0));
    EXPECT_EQ_INT(EBADMSG, mdb_datafile_open(io, "empty", test_uuid, &df));
    EXPECT_EQ_INT(0, file_put(io, "small", data, REFERENCE_SIZE - DATAFILE_PAGE));
    EXPECT_EQ_INT(EBADMSG, mdb_datafile_open(io, "small", test_uuid, &df));
    static uint8_t zeros[REFERENCE_SIZE];
    EXPECT_EQ_INT(0, file_put(io, "zeros", zeros, sizeof(zeros)));
    EXPECT_EQ_INT(EBADMSG, mdb_datafile_open(io, "zeros", test_uuid, &df));
    reports = 0;
    EXPECT_EQ_INT(EBADMSG, mdb_datafile_check(io, "zeros", test_uuid, report_count, &reports));
    EXPECT_EQ_INT(1, reports);
    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "dir"));
    OK(mdb_datafile_open(io, "dir", test_uuid, &df) != 0);
    OK(df == NULL);

    /* a file of another database */
    EXPECT_EQ_INT(0, file_put(io, "f", data, REFERENCE_SIZE));
    uint8_t other_uuid[DATAFILE_UUID_SIZE];
    memcpy(other_uuid, test_uuid, sizeof(other_uuid));
    other_uuid[15] ^= 1;
    EXPECT_EQ_INT(EBADMSG, mdb_datafile_open(io, "f", other_uuid, &df));
    OK(df == NULL);
    reports = 0;
    EXPECT_EQ_INT(EBADMSG, mdb_datafile_check(io, "f", other_uuid, report_count, &reports));
    EXPECT_EQ_INT(1, reports);
    EXPECT_EQ_INT(0, mdb_datafile_open(io, "f", NULL, &df));
    mdb_datafile_close(df);
    EXPECT_EQ_INT(0, mdb_datafile_open(io, "f", test_uuid, &df));

    /* a cursor that is not in an entry */
    reader_t *reader = reader_new();
    OK(reader != NULL);
    mdb_datafile_strip_t strip;
    mdb_datafile_cursor_init(&reader->cursor, df);
    OK(!reader->cursor.valid);
    EXPECT_EQ_INT(ENOENT, mdb_datafile_cursor_next(&reader->cursor));
    EXPECT_EQ_INT(ENOENT, mdb_datafile_strip_read(&reader->cursor, &reader->buf, &reader->buf_size,
                                                  &strip));
    EXPECT_EQ_INT(0, mdb_datafile_cursor_first(&reader->cursor));
    OK(reader->cursor.valid);
    EXPECT_EQ_INT(EINVAL,
                  mdb_datafile_strip_read(&reader->cursor, NULL, &reader->buf_size, &strip));
    EXPECT_EQ_INT(0, mdb_datafile_strip_read(&reader->cursor, &reader->buf, &reader->buf_size,
                                             &strip));

    /* a strip that is read with the key of another one is not valid */
    mdb_datafile_key_t key = reader->cursor.key;
    EXPECT_EQ_INT(0, mdb_datafile_strip_parse(df, key, reader->buf, (size_t)reader->cursor.size,
                                              &strip));
    key.id++;
    EXPECT_EQ_INT(EBADMSG, mdb_datafile_strip_parse(df, key, reader->buf,
                                                    (size_t)reader->cursor.size, &strip));
    key = reader->cursor.key;
    EXPECT_EQ_INT(EBADMSG, mdb_datafile_strip_parse(df, key, reader->buf,
                                                    (size_t)reader->cursor.size - 1, &strip));
    EXPECT_EQ_INT(EBADMSG, mdb_datafile_strip_parse(df, key, reader->buf, 3, &strip));
    EXPECT_EQ_INT(EINVAL, mdb_datafile_strip_parse(df, key, NULL, 0, &strip));

    /* the function of the present series stops them */
    present_t present = {.alloc = 2};
    uint64_t ids[2];
    uint64_t lasts[2];
    present.ids = ids;
    present.lasts = lasts;
    EXPECT_EQ_INT(ENOSPC, mdb_datafile_present(df, present_add, &present));
    EXPECT_EQ_INT(2, present.num);
    EXPECT_EQ_UINT64(5, ids[0]);
    EXPECT_EQ_UINT64(7, ids[1]);
    EXPECT_EQ_UINT64(P_START + 86399999, lasts[0]);
    EXPECT_EQ_UINT64(P_START + 41000, lasts[1]);
    reader_free(reader);
    mdb_datafile_close(df);

    /* A version and a resolution that are not known, with their CRC: they
     * are not damaged files */
    static const struct {
        uint64_t page;  /* 0 the header, 5 the footer */
        size_t field;
        uint8_t value[4];
        int status;
    } fields[] = {
        {0, 8, {2, 0, 0, 0}, ENOTSUP},          /* version of the header */
        {5, 8, {2, 0, 0, 0}, ENOTSUP},          /* version of the footer */
        {0, 8, {0, 0, 0, 1}, ENOTSUP},
        {0, 8, {0, 0, 0, 0}, EBADMSG},          /* there is no version 0 */
        {5, 8, {0, 0, 0, 0}, EBADMSG},
        {0, 52, {0x60, 0xea, 0, 0}, ENOTSUP},   /* resolution of the header */
        {5, 172, {0x60, 0xea, 0, 0}, ENOTSUP},  /* and of the footer */
        {0, 48, {3, 0, 0, 0}, EBADMSG},         /* a level that does not exist */
        {5, 32, {3, 1, 0, 0}, EBADMSG},
        {0, 48, {1, 0, 0, 0}, EBADMSG},         /* not the level of the footer */
        {0, 50, {1, 0, 0, 0}, EBADMSG},         /* nor its chunk */
        {5, 16, {6, 0, 0, 0}, EBADMSG},         /* sequences that are not in order */
        {5, 112, {0, 0x20, 0, 0}, EBADMSG},     /* the strips are not after the header */
        {5, 120, {0, 0x30, 0, 0}, EBADMSG},     /* the directory is in another place */
        {5, 128, {2, 0, 0, 0}, EBADMSG},        /* with more pages */
        {5, 160, {0, 0x20, 0, 0}, EBADMSG},     /* present series that do not fit */
        {5, 88, {0, 0, 0, 0}, EBADMSG},         /* no strips */
        {5, 96, {2, 0, 0, 0}, EBADMSG},         /* less blocks than strips */
        {5, 36, {3, 0, 0, 0}, EBADMSG},         /* the first key after the last one */
        {5, 72, {0, 0, 0, 0}, EBADMSG},         /* points before the partition */
        {0, 64, {1, 0, 0, 0}, EBADMSG},         /* a partition that ends before them */
    };
    for (size_t i = 0; i < (sizeof(fields) / sizeof(fields[0])); i++) {
        OK1(file_put(io, "f", data, REFERENCE_SIZE) == 0, "file_put");
        OK1(page_set(io, "f", fields[i].page * DATAFILE_PAGE, fields[i].field, fields[i].value,
                     sizeof(fields[i].value)) == 0, "page_set");
        EXPECT_EQ_INT(fields[i].status, mdb_datafile_open(io, "f", test_uuid, &df));
        OK1(df == NULL, "the file is not opened");
        reports = 0;
        EXPECT_EQ_INT(fields[i].status,
                      mdb_datafile_check(io, "f", test_uuid, report_count, &reports));
        OK1(reports == 1, "one report");
    }

    /* the fields that are reserved are not read */
    EXPECT_EQ_INT(0, file_put(io, "f", data, REFERENCE_SIZE));
    const uint8_t ones[4] = {0xff, 0xff, 0xff, 0xff};
    EXPECT_EQ_INT(0, page_set(io, "f", 0, 49, ones, 1));
    EXPECT_EQ_INT(0, page_set(io, "f", 0, 80, ones, 4));
    EXPECT_EQ_INT(0, page_set(io, "f", 5 * DATAFILE_PAGE, 52, ones, 4));
    EXPECT_EQ_INT(0, page_set(io, "f", 5 * DATAFILE_PAGE, 148, ones, 4));
    EXPECT_EQ_INT(0, page_set(io, "f", 5 * DATAFILE_PAGE, 176, ones, 4));
    EXPECT_EQ_INT(0, mdb_datafile_check(io, "f", test_uuid, report_print, NULL));

    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    return 0;
}

/* A page of the directory that is damaged is an error of its series, and
 * not of the other ones */
DEF_TEST(damaged_page)
{
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    model_t *model = model_random(4000, 99, 0, 37, 150);
    OK(model != NULL);
    reader_t *reader = reader_new();
    OK(reader != NULL);

    mdb_datafile_params_t params = test_params();
    mdb_datafile_info_t info;
    EXPECT_EQ_INT(0, model_write(io, model, &params, "f.tmp", "f", &info));
    OK(info.dir_pages >= 3);

    mdb_datafile_t *df = NULL;
    EXPECT_EQ_INT(0, mdb_datafile_open(io, "f", test_uuid, &df));
    EXPECT_EQ_INT(0, file_cmp(df, model, reader));
    mdb_datafile_close(df);

    /* a byte of the entries of the second page */
    mdb_io_file_t *file = NULL;
    uint8_t byte = 0;
    uint64_t offset = info.dir_offset + DATAFILE_PAGE + 100;
    EXPECT_EQ_INT(0, mdb_io_open(io, "f", MDB_IO_WRITE, &file));
    EXPECT_EQ_INT(0, mdb_io_pread_all(file, &byte, 1, offset));
    byte ^= 0x10;
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, &byte, 1, offset));
    EXPECT_EQ_INT(0, mdb_io_close(file));

    unsigned int reports = 0;
    EXPECT_EQ_INT(EBADMSG, mdb_datafile_check(io, "f", test_uuid, report_count, &reports));
    OK(reports >= 1);

    /* the series of that page: from its first key to the one of the next */
    EXPECT_EQ_INT(0, mdb_datafile_open(io, "f", test_uuid, &df));
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1)
            EXPECT_EQ_INT(0, mdb_datafile_load_directory(df));

        mdb_datafile_cursor_init(&reader->cursor, df);
        size_t found = 0;
        size_t damaged = 0;
        size_t other = 0;
        size_t first_damaged = SIZE_MAX;
        size_t last_damaged = 0;
        for (size_t i = 0; i < model->num; i++) {
            const model_strip_t *mstrip = &model->strips[i];
            mdb_datafile_strip_t strip;
            int status = mdb_datafile_cursor_find(&reader->cursor, mstrip->key.metric,
                                                  mstrip->key.id);
            if (status == 0) {
                if ((reader->cursor.offset == mstrip->offset) &&
                    (mdb_datafile_strip_read(&reader->cursor, &reader->buf, &reader->buf_size,
                                             &strip) == 0) &&
                    (strip_cmp(&strip, mstrip, reader) == 0))
                    found++;
                else
                    other++;
            } else if (status == EBADMSG) {
                damaged++;
                if (first_damaged == SIZE_MAX)
                    first_damaged = i;
                last_damaged = i;
            } else {
                other++;
            }
        }
        printf("%zu series found and %zu in the page that is damaged, from %zu to %zu\n", found,
               damaged, first_damaged, last_damaged);
        EXPECT_EQ_INT(0, other);
        EXPECT_EQ_INT(model->num, found + damaged);
        OK(damaged > 100);
        OK(damaged < 2000);
        /* they are together: the ones of a page */
        EXPECT_EQ_INT(damaged, last_damaged - first_damaged + 1);
        OK(first_damaged > 0);
        OK(last_damaged < (model->num - 1));

        /* one after another, the cursor stops at that page */
        EXPECT_EQ_INT(0, mdb_datafile_cursor_first(&reader->cursor));
        size_t num = 1;
        int status = 0;
        while ((status = mdb_datafile_cursor_next(&reader->cursor)) == 0)
            num++;
        EXPECT_EQ_INT(EBADMSG, status);
        EXPECT_EQ_INT(first_damaged, num);
        OK(!reader->cursor.valid);
    }
    mdb_datafile_close(df);

    reader_free(reader);
    model_free(model);
    mdb_io_mem_free(io);

    return 0;
}

/* The steps to write a file of the database: its directory is created and
 * synchronized before the file is renamed to it. tmp and data are durable
 * before. */
static int write_steps(mdb_io_t *io, const model_t *model, bool *done)
{
    mdb_datafile_params_t params = test_params();

    *done = false;

    int status = mdb_io_mkdir(io, "data/20261231");
    if (status == 0)
        status = mdb_io_sync_dir(io, "data");
    if (status == 0)
        status = model_write(io, model, &params, "tmp/L0-5-5-000.dat",
                             "data/20261231/L0-5-5-000.dat", NULL);
    if (status == 0)
        status = mdb_io_sync_dir(io, "data/20261231");

    /* now the file can be in the MANIFEST */
    if (status == 0)
        *done = true;

    return status;
}

static mdb_io_t *write_steps_io(void)
{
    mdb_io_t *io = mdb_io_mem_new();
    if (io == NULL)
        return NULL;

    if ((mdb_io_mkdir(io, "tmp") != 0) || (mdb_io_mkdir(io, "data") != 0) ||
        (mdb_io_sync_dir(io, "/") != 0)) {
        mdb_io_mem_free(io);
        return NULL;
    }

    return io;
}

typedef struct {
    model_t *model;
    reader_t *reader;
    bool done;        /* the steps are finished: the file has to be there */
    bool random;      /* choose what is lost at random, and not all the ways */
    size_t cuts;      /* operations after which the power was cut */
    size_t states;    /* what was left after them */
    size_t present;   /* states with the file */
    size_t broken;    /* the file is there and it is not the one that was written */
    size_t lost;      /* the file is not there when it has to be */
    size_t overflow;
    char first[160];  /* the first operation after which something is wrong */
} power_t;

/* What is left after the power is cut: the file is not there, or it is all
 * of it. */
static void power_look(power_t *power, mdb_io_t *after, const mdb_io_mem_op_t *op)
{
    const char *path = "data/20261231/L0-5-5-000.dat";
    bool wrong = false;

    power->states++;

    if (file_exists(after, path)) {
        power->present++;

        mdb_datafile_t *df = NULL;
        if ((mdb_datafile_check(after, path, test_uuid, NULL, NULL) != 0) ||
            (mdb_datafile_open(after, path, test_uuid, &df) != 0) ||
            (file_cmp(df, power->model, power->reader) != 0)) {
            power->broken++;
            wrong = true;
        }
        mdb_datafile_close(df);
    } else if (power->done) {
        power->lost++;
        wrong = true;
    }

    if (wrong && (power->first[0] == '\0')) {
        if (op != NULL)
            snprintf(power->first, sizeof(power->first), "after %s of %s",
                     mdb_io_mem_kind_name(op->kind), op->path);
        else
            snprintf(power->first, sizeof(power->first), "after all the steps");
    }
}

/* Cut the power now, in all the ways or in some of them at random. */
static void power_cut(power_t *power, mdb_io_t *io, const mdb_io_mem_op_t *op)
{
    power->cuts++;

    if (!power->random) {
        mdb_io_mem_enum_t all = {0};
        size_t states = 0;
        do {
            mdb_io_t *after = mdb_io_mem_clone(io);
            if ((after == NULL) || (mdb_io_mem_crash(after, mdb_io_mem_choose_enum, &all) != 0)) {
                power->overflow++;
                mdb_io_mem_free(after);
                return;
            }
            power_look(power, after, op);
            mdb_io_mem_free(after);
        } while (mdb_io_mem_enum_next(&all) && (++states < 5000));
        if (all.overflow || (states >= 5000))
            power->overflow++;
        return;
    }

    for (int n = 0; n < SWEEP_NUM(12, 3); n++) {
        mdb_io_t *after = mdb_io_mem_clone(io);
        /* all is lost, nothing is lost, and what the generator says */
        mdb_io_mem_enum_t none = {0};
        int status = 0;
        if (after == NULL)
            status = ENOMEM;
        else if (n == 0)
            status = mdb_io_mem_crash(after, NULL, NULL);
        else if (n == 1)
            status = mdb_io_mem_crash(after, mdb_io_mem_choose_enum, &none);
        else
            status = mdb_io_mem_crash(after, mdb_io_mem_choose_random, &rnd_state);
        if (status != 0) {
            power->overflow++;
            mdb_io_mem_free(after);
            return;
        }
        power_look(power, after, op);
        mdb_io_mem_free(after);
    }
}

static void power_hook(void *ctx, mdb_io_t *io, const mdb_io_mem_op_t *op)
{
    if (mdb_io_mem_kind_writes(op->kind))
        power_cut(ctx, io, op);
}

/* Find the number of an operation: the synchronization number skip, of a
 * file or of a directory. */
typedef struct {
    int syncs;
    int skip;
    uint64_t number;
} power_find_t;

static void power_find_hook(void *ctx, __attribute__((unused)) mdb_io_t *io,
                            const mdb_io_mem_op_t *op)
{
    power_find_t *find = ctx;

    if ((op->kind != MDB_IO_MEM_SYNC) && (op->kind != MDB_IO_MEM_SYNC_DIR))
        return;

    find->syncs++;
    if (find->syncs == find->skip)
        find->number = op->number;
}

/* Write a file with the power cut after every operation. skip is the number
 * of a synchronization that is not done, counting only them, or 0. Returns
 * the number of operations, or -1. */
static int power_run(power_t *power, int skip)
{
    mdb_io_t *io = write_steps_io();
    if (io == NULL)
        return -1;

    power->done = false;
    power->cuts = 0;
    power->states = 0;
    power->present = 0;
    power->broken = 0;
    power->lost = 0;
    power->overflow = 0;
    power->first[0] = '\0';

    uint64_t before = mdb_io_mem_ops(io);

    if (skip > 0) {
        /* The operations of the steps are always the same ones: the first
         * time they are only counted */
        mdb_io_t *count = write_steps_io();
        if (count == NULL) {
            mdb_io_mem_free(io);
            return -1;
        }

        power_find_t find = {.skip = skip};
        mdb_io_mem_hook(count, power_find_hook, &find);
        bool done = false;
        write_steps(count, power->model, &done);
        mdb_io_mem_free(count);
        if (find.number == 0) {
            mdb_io_mem_free(io);
            return -1;
        }
        mdb_io_mem_fault(io, find.number - before, MDB_IO_MEM_FAULT_SKIP, 0, false);
    }

    mdb_io_mem_hook(io, power_hook, power);
    int status = write_steps(io, power->model, &power->done);
    mdb_io_mem_hook(io, NULL, NULL);

    int ops = (int)(mdb_io_mem_ops(io) - before);

    /* and after the last step, when the file has to be durable */
    if (status == 0)
        power_cut(power, io, NULL);
    else
        ops = -1;

    mdb_io_mem_free(io);

    return ops;
}

/* The power is cut after every operation of the real code that writes a
 * file: the file is not there or it is whole, and after the last step it is
 * there. Without any of its synchronizations it is not so. */
DEF_TEST(power)
{
    power_t power = {0};
    power.reader = reader_new();
    OK(power.reader != NULL);

    /* A small file, that is written at once: all the ways to lose what is
     * not durable */
    power.model = reference_model();
    OK(power.model != NULL);
    power.random = false;
    int ops = power_run(&power, 0);
    printf("small file: %d operations, the power cut after %zu of them: %zu states, %zu with "
           "the file\n", ops, power.cuts, power.states, power.present);
    EXPECT_EQ_INT(7, ops);
    EXPECT_EQ_INT(8, power.cuts);
    OK(power.states > 10);
    OK(power.present > 2);
    EXPECT_EQ_INT(0, power.overflow);
    EXPECT_EQ_INT(0, power.broken);
    EXPECT_EQ_INT(0, power.lost);

    /* The three synchronizations: the directory of the partition in data,
     * the file, and the file in its directory. Without the first one and
     * without the last one the file can be lost; without the one of the
     * file, its name can be there with a part of it. */
    static const struct {
        const char *name;
        bool broken;
        bool lost;
    } syncs[] = {
        {"the directory of the partition", false, true},
        {"the file", true, false},
        {"the directory of the file", false, true},
    };
    for (int skip = 1; skip <= 3; skip++) {
        ops = power_run(&power, skip);
        printf("without the synchronization of %s: %zu states, %zu with a file that is not "
               "whole, %zu without the file after the last step; the first one %s\n",
               syncs[skip - 1].name, power.states, power.broken, power.lost, power.first);
        OK1(ops > 0, "power_run");
        OK1((power.broken > 0) == syncs[skip - 1].broken, "a file that is not whole");
        OK1((power.lost > 0) == syncs[skip - 1].lost, "a file that is lost");
    }
    /* there are no more */
    EXPECT_EQ_INT(-1, power_run(&power, 4));
    model_free(power.model);

    /* A file that is written in several times: what is lost, at random */
    power.model = model_random(SWEEP_NUM(2500, 600), 31, 6, 37, 150);
    OK(power.model != NULL);
    power.random = true;
    rnd_state = 0x13198a2e03707344ULL;
    ops = power_run(&power, 0);
    printf("big file: %d operations, the power cut after %zu of them: %zu states, %zu with "
           "the file\n", ops, power.cuts, power.states, power.present);
    OK(ops > 8);
    OK(power.present > 5);
    EXPECT_EQ_INT(0, power.overflow);
    EXPECT_EQ_INT(0, power.broken);
    EXPECT_EQ_INT(0, power.lost);

    ops = power_run(&power, 2);
    printf("big file without the synchronization of the file: %zu states, %zu with a file that "
           "is not whole; the first one %s\n", power.states, power.broken, power.first);
    OK(ops > 0);
    OK(power.broken > 0);
    EXPECT_EQ_INT(0, power.lost);
    model_free(power.model);

    reader_free(power.reader);

    return 0;
}

/* Every operation of the file system fails, one by one, when a file is
 * written: the error is returned, the temporary file is removed and nothing
 * is left open */
DEF_TEST(write_faults)
{
    model_t *model = model_random(SWEEP_NUM(2500, 600), 41, 6, 37, 150);
    OK(model != NULL);

    /* the operations of the steps */
    mdb_io_t *io = write_steps_io();
    OK(io != NULL);
    uint64_t before = mdb_io_mem_ops(io);
    bool done = false;
    EXPECT_EQ_INT(0, write_steps(io, model, &done));
    OK(done);
    uint64_t ops = mdb_io_mem_ops(io) - before;
    printf("%" PRIu64 " operations\n", ops);
    OK(ops > 8);
    EXPECT_EQ_INT(0, dir_entries(io, "tmp"));
    mdb_io_mem_free(io);

    static const struct {
        mdb_io_mem_fault_t fault;
        int error;
        bool sticky;
    } faults[] = {
        {MDB_IO_MEM_FAULT_ERROR, EIO, false},
        {MDB_IO_MEM_FAULT_ERROR, ENOSPC, false},
        {MDB_IO_MEM_FAULT_SHORT, ENOSPC, false},
        {MDB_IO_MEM_FAULT_ERROR, EIO, true},
    };

    int fails = 0;
    size_t complete = 0;
    for (size_t f = 0; f < (sizeof(faults) / sizeof(faults[0])); f++) {
        for (uint64_t n = 1; n <= ops; n++) {
            io = write_steps_io();
            OK1(io != NULL, "write_steps_io");
            mdb_io_mem_fault(io, n, faults[f].fault, faults[f].error, faults[f].sticky);

            int status = write_steps(io, model, &done);
            bool fired = mdb_io_mem_fault_fired(io);
            mdb_io_mem_fault(io, 0, MDB_IO_MEM_FAULT_ERROR, 0, false);

            /* the error of the operation that failed, and nothing else */
            if ((status != faults[f].error) || done || !fired) {
                printf("fault %zu at the operation %" PRIu64 ": the steps return %d\n", f, n,
                       status);
                fails++;
            }

            if (mdb_io_mem_open_files(io) != 0)
                fails++;

            /* The temporary file is removed, if the disk works */
            if (!faults[f].sticky && (dir_entries(io, "tmp") != 0)) {
                printf("fault %zu at the operation %" PRIu64 ": the temporary file is left\n", f,
                       n);
                fails++;
            }

            /* If the file has its name it is whole: only its directory
             * could not be synchronized */
            if (file_exists(io, "data/20261231/L0-5-5-000.dat")) {
                complete++;
                if ((n != ops) ||
                    (mdb_datafile_check(io, "data/20261231/L0-5-5-000.dat", test_uuid, report_print,
                                        NULL) != 0))
                    fails++;
            }

            mdb_io_mem_free(io);
        }
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(sizeof(faults) / sizeof(faults[0]), complete);

    model_free(model);

    return 0;
}

/* All that is done to read a file: 0, or the first error. */
static int read_steps(mdb_io_t *io, model_t *model, reader_t *reader, bool load)
{
    mdb_datafile_t *df = NULL;

    int status = mdb_datafile_open(io, "f", test_uuid, &df);
    if (status != 0)
        return status;

    if (load)
        status = mdb_datafile_load_directory(df);

    if (status == 0) {
        mdb_datafile_cursor_init(&reader->cursor, df);
        status = mdb_datafile_cursor_first(&reader->cursor);
    }

    size_t num = 0;
    while (status == 0) {
        mdb_datafile_strip_t strip;
        status = mdb_datafile_strip_read(&reader->cursor, &reader->buf, &reader->buf_size, &strip);
        if (status != 0)
            break;

        /* what is read without error is what was written */
        if ((num >= model->num) || (strip_cmp(&strip, &model->strips[num], reader) != 0)) {
            status = -1;
            break;
        }
        num++;

        status = mdb_datafile_cursor_next(&reader->cursor);
    }

    if (status == ENOENT)
        status = num == model->num ? 0 : -1;

    /* some keys, from the last one to the first one */
    for (size_t i = model->num; (status == 0) && (i > 0); i -= (i > 97 ? 97 : i)) {
        const model_strip_t *mstrip = &model->strips[i - 1];
        status = mdb_datafile_cursor_find(&reader->cursor, mstrip->key.metric, mstrip->key.id);
    }

    if (status == 0)
        status = present_cmp(df, model);

    mdb_datafile_close(df);

    if (status == 0)
        status = mdb_datafile_check(io, "f", test_uuid, NULL, NULL);

    return status;
}

static int present_fail(__attribute__((unused)) void *ctx, __attribute__((unused)) uint64_t id,
                        __attribute__((unused)) uint64_t last)
{
    return 0;
}

/* Every operation of the file system fails, one by one, when a file is
 * read: the error of the file system is the one that is returned, and it is
 * not taken as a file that is damaged */
DEF_TEST(read_faults)
{
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    /* IDs of many bits, to have several pages of directory with few strips */
    model_t *model = model_random(700, 43, 20, 0x100000000000ULL, 60);
    OK(model != NULL);
    reader_t *reader = reader_new();
    OK(reader != NULL);

    mdb_datafile_params_t params = test_params();
    mdb_datafile_info_t info;
    EXPECT_EQ_INT(0, model_write(io, model, &params, "f.tmp", "f", &info));
    OK(info.dir_pages >= 2);

    for (int load = 0; load < 2; load++) {
        uint64_t before = mdb_io_mem_ops(io);
        EXPECT_EQ_INT(0, read_steps(io, model, reader, load != 0));
        uint64_t ops = mdb_io_mem_ops(io) - before;
        printf("%" PRIu64 " operations\n", ops);
        OK(ops > 1000);

        int fails = 0;
        for (uint64_t n = 1; n <= ops; n++) {
            /* in the test the first ones, the last ones, and some of the
             * other ones */
            if ((n > SWEEP_NUM(200, 30)) && ((n + SWEEP_NUM(20, 10)) < ops) &&
                !SWEEP_PICK(n, 71))
                continue;

            mdb_io_mem_fault(io, n, MDB_IO_MEM_FAULT_ERROR, EIO, false);
            int status = read_steps(io, model, reader, load != 0);
            bool fired = mdb_io_mem_fault_fired(io);
            mdb_io_mem_fault(io, 0, MDB_IO_MEM_FAULT_ERROR, 0, false);

            if ((status != EIO) || !fired) {
                printf("fault at the operation %" PRIu64 ": the steps return %d\n", n, status);
                fails++;
            }

            if (mdb_io_mem_open_files(io) != 0)
                fails++;
        }
        EXPECT_EQ_INT(0, fails);
    }

    /* the present series alone */
    mdb_datafile_t *df = NULL;
    EXPECT_EQ_INT(0, mdb_datafile_open(io, "f", test_uuid, &df));
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, EIO, false);
    EXPECT_EQ_INT(EIO, mdb_datafile_present(df, present_fail, NULL));
    EXPECT_EQ_INT(0, mdb_datafile_present(df, present_fail, NULL));
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, EIO, false);
    EXPECT_EQ_INT(EIO, mdb_datafile_load_directory(df));
    EXPECT_EQ_INT(0, mdb_datafile_load_directory(df));
    mdb_datafile_close(df);

    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    reader_free(reader);
    model_free(model);
    mdb_io_mem_free(io);

    return 0;
}

typedef struct {
    mdb_datafile_t *df;
    const model_t *model;
    uint64_t seed;
    int fails;
} thread_ctx_t;

static void *thread_read(void *arg)
{
    thread_ctx_t *ctx = arg;
    const model_t *model = ctx->model;
    uint64_t state = ctx->seed;

    reader_t *reader = reader_new();
    if (reader == NULL) {
        ctx->fails++;
        return NULL;
    }

    mdb_datafile_cursor_init(&reader->cursor, ctx->df);

    for (size_t n = 0; n < SWEEP_NUM(4000, 600); n++) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;

        const model_strip_t *mstrip = &model->strips[state % model->num];
        mdb_datafile_strip_t strip;
        if ((mdb_datafile_cursor_find(&reader->cursor, mstrip->key.metric, mstrip->key.id) != 0) ||
            (reader->cursor.offset != mstrip->offset) ||
            (mdb_datafile_strip_read(&reader->cursor, &reader->buf, &reader->buf_size,
                                     &strip) != 0) ||
            (strip_cmp(&strip, mstrip, reader) != 0))
            ctx->fails++;
    }

    /* and all of them, one after another */
    size_t num = 0;
    int status = mdb_datafile_cursor_first(&reader->cursor);
    while (status == 0) {
        num++;
        status = mdb_datafile_cursor_next(&reader->cursor);
    }
    if ((status != ENOENT) || (num != model->num))
        ctx->fails++;

    if (present_cmp(ctx->df, model) != 0)
        ctx->fails++;

    reader_free(reader);

    return NULL;
}

/* A file is read by several threads, every one with its cursor */
DEF_TEST(threads)
{
    enum { THREADS = 4 };

    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    model_t *model = model_random(SWEEP_NUM(4000, 600), 61, 30, 37, 150);
    OK(model != NULL);
    reader_t *reader = reader_new();
    OK(reader != NULL);

    mdb_datafile_params_t params = test_params();
    EXPECT_EQ_INT(0, model_write(io, model, &params, "f.tmp", "f", NULL));

    mdb_datafile_t *df = NULL;
    EXPECT_EQ_INT(0, mdb_datafile_open(io, "f", test_uuid, &df));
    EXPECT_EQ_INT(0, file_cmp(df, model, reader));

    /* with the directory in the file, and in memory */
    for (int pass = 0; pass < 2; pass++) {
        pthread_t threads[THREADS];
        thread_ctx_t ctx[THREADS];

        if (pass == 1)
            EXPECT_EQ_INT(0, mdb_datafile_load_directory(df));

        for (int i = 0; i < THREADS; i++) {
            ctx[i] = (thread_ctx_t){.df = df, .model = model,
                                    .seed = 0x9e3779b97f4a7c15ULL * (uint64_t)(i + 1)};
            OK(pthread_create(&threads[i], NULL, thread_read, &ctx[i]) == 0);
        }

        for (int i = 0; i < THREADS; i++) {
            OK(pthread_join(threads[i], NULL) == 0);
            EXPECT_EQ_INT(0, ctx[i].fails);
        }
    }

    mdb_datafile_close(df);
    reader_free(reader);
    model_free(model);
    mdb_io_mem_free(io);

    return 0;
}

/* The bytes of a file with many strips: they are the ones of this version
 * of the format, and they do not change with the code. */
#define BYTES_SIZE 10780672
#define BYTES_HASH 0xdad15ed1c397bfe2ULL
/* and the ones of the smaller file of the test */
#define BYTES_SMALL_SIZE 753664
#define BYTES_SMALL_HASH 0xa12cbf7b44b22098ULL

DEF_TEST(bytes)
{
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    model_t *model = model_random(SWEEP_NUM(5000, 300), 2026, 9, 1000, 150);
    OK(model != NULL);

    mdb_datafile_params_t params = test_params();
    mdb_datafile_info_t info;
    EXPECT_EQ_INT(0, model_write(io, model, &params, "f.tmp", "f", &info));

    size_t size = 0;
    uint8_t *data = file_bytes(io, "f", &size);
    OK(data != NULL);
    uint64_t hash = fnv1a(data, size);
    printf("%zu bytes, hash 0x%016" PRIx64 ", CRC of the footer 0x%08" PRIx32 "\n", size, hash,
           info.footer_crc);
    free(data);

#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__) && \
    defined(FLT_EVAL_METHOD) && (FLT_EVAL_METHOD == 0)
    EXPECT_EQ_UINT64(SWEEP_NUM(BYTES_SIZE, BYTES_SMALL_SIZE), size);
    EXPECT_EQ_UINT64(SWEEP_NUM(BYTES_HASH, BYTES_SMALL_HASH), hash);
#endif

    model_free(model);
    mdb_io_mem_free(io);

    return 0;
}

/* The files of the system: a file that is written, read and removed */
DEF_TEST(posix)
{
    char dir[] = "datafile_test.XXXXXX";
    OK(mkdtemp(dir) != NULL);

    char tmp_path[128];
    char path[128];
    snprintf(tmp_path, sizeof(tmp_path), "%s/f.tmp", dir);
    snprintf(path, sizeof(path), "%s/L0-5-5-000.dat", dir);

    mdb_io_t *io = mdb_io_posix();
    model_t *model = model_random(3000, 51, 9, 37, 150);
    OK(model != NULL);
    reader_t *reader = reader_new();
    OK(reader != NULL);

    mdb_datafile_params_t params = test_params();
    mdb_datafile_info_t info;
    int status = model_write(io, model, &params, tmp_path, path, &info);
    if (status == 0)
        status = mdb_io_sync_dir(io, dir);

    mdb_datafile_t *df = NULL;
    if (status == 0)
        status = mdb_datafile_check(io, path, test_uuid, report_print, NULL);
    if (status == 0)
        status = mdb_datafile_open(io, path, test_uuid, &df);
    if (status == 0)
        status = file_cmp(df, model, reader);
    if (status == 0)
        status = mdb_datafile_load_directory(df);
    if (status == 0)
        status = file_cmp(df, model, reader);
    if (status == 0)
        status = present_cmp(df, model);
    mdb_datafile_close(df);

    /* the same bytes as in memory */
    size_t size = 0;
    uint8_t *data = file_bytes(io, path, &size);
    mdb_io_t *mem = mdb_io_mem_new();
    size_t mem_size = 0;
    uint8_t *mem_data = NULL;
    if ((mem != NULL) && (model_write(mem, model, &params, "f.tmp", "f", NULL) == 0))
        mem_data = file_bytes(mem, "f", &mem_size);
    bool same = (data != NULL) && (mem_data != NULL) && (size == mem_size) &&
                (memcmp(data, mem_data, size) == 0);
    free(data);
    free(mem_data);
    mdb_io_mem_free(mem);

    /* a writer that is not finished removes its file */
    mdb_datafile_writer_t *writer = NULL;
    int abort_status = mdb_datafile_writer_open(io, tmp_path, &params, &writer);
    bool tmp_exists = file_exists(io, tmp_path);
    mdb_datafile_writer_abort(writer);
    bool tmp_removed = !file_exists(io, tmp_path);

    mdb_io_unlink(io, path);
    mdb_io_unlink(io, tmp_path);
    EXPECT_EQ_INT(0, mdb_io_rmdir(io, dir));

    EXPECT_EQ_INT(0, status);
    EXPECT_EQ_UINT64(info.size, size);
    OK(same);
    EXPECT_EQ_INT(0, abort_status);
    OK(tmp_exists);
    OK(tmp_removed);

    reader_free(reader);
    model_free(model);

    return 0;
}

/* Write the file of reference with the files of the system, also with a
 * bit of its first strip changed: it is what the test of the tool reads. */
static int write_reference(const char *path, bool damaged)
{
    static uint8_t data[REFERENCE_SIZE];
    reference_bytes(data);

    if (damaged)
        data[DATAFILE_PAGE + 20] ^= 0x01;

    return file_put(mdb_io_posix(), path, data, REFERENCE_SIZE);
}

/* Without arguments all the tests are run, and with the name of one only
 * that one. */
#define RUN_TEST_NAMED(func)                                                             \
    do {                                                                                 \
        if ((argc < 2) || (strcmp(argv[1], #func) == 0))                                 \
            RUN_TEST(func);                                                              \
    } while (0)

int main(int argc, char **argv)
{
    if ((argc == 3) && (strcmp(argv[1], "--reference") == 0))
        return write_reference(argv[2], false) == 0 ? 0 : 1;

    if ((argc == 3) && (strcmp(argv[1], "--damaged") == 0))
        return write_reference(argv[2], true) == 0 ? 0 : 1;

    RUN_TEST_NAMED(reference);
    RUN_TEST_NAMED(roundtrip);
    RUN_TEST_NAMED(invalid);
    RUN_TEST_NAMED(limits);
    RUN_TEST_NAMED(duplicates);
    RUN_TEST_NAMED(damage_bits);
    RUN_TEST_NAMED(damage_random);
    RUN_TEST_NAMED(open);
    RUN_TEST_NAMED(damaged_page);
    RUN_TEST_NAMED(power);
    RUN_TEST_NAMED(write_faults);
    RUN_TEST_NAMED(read_faults);
    RUN_TEST_NAMED(threads);
    RUN_TEST_NAMED(bytes);
    RUN_TEST_NAMED(posix);

    END_TEST;
}
