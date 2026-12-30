// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Fuzzer of the reader of the data files: it reads bytes that are not a
 * file that was written, and it must not crash, hang, nor read or write out
 * of its memory.
 *
 * LLVMFuzzerTestOneInput is the function that libFuzzer and AFL++ call. For
 * the compilers that do not have them, as gcc, the program has its own
 * fuzzer, that is built by default:
 *
 *   fuzz_libmdb_datafile [-t seconds] [-s seed] [-o file] [-c directory] [input...]
 *
 * It starts with files that are written here, changes them at random and
 * keeps the ones that run code that was not run before, if the compiler
 * says what is run (-fsanitize-coverage=trace-pc). The reader is built with
 * FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION, so the files are read without
 * looking at their CRC: nearly no change would pass it. It is run with the
 * sanitizers, that are the ones that see what is wrong:
 *
 *   cmake -DCMAKE_C_FLAGS="-fsanitize=address,undefined ..." ...
 *   make fuzz_libmdb_datafile
 *
 * The input that fails is written in the file of -o, crash-datafile.bin by
 * default, and it is read again with fuzz_libmdb_datafile crash-datafile.bin
 */

#include "ncollectd.h"
#include "libmdb/datafile.h"
#include "libmdb/test/io_mem.h"
#include "libmdb/le.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define FUZZ_CHECK(cond)                                                                 \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            fprintf(stderr, "datafile_fuzz: %s is not true (line %d)\n", #cond, __LINE__); \
            abort();                                                                     \
        }                                                                                \
    } while (0)

static int fuzz_present(void *ctx, uint64_t id, __attribute__((unused)) uint64_t last)
{
    uint64_t *prev = ctx;

    /* the IDs grow */
    FUZZ_CHECK(id > *prev);
    *prev = id;

    return 0;
}

/* Read all that a file has, with the functions that the database uses. */
static void fuzz_read(mdb_io_t *io, bool load)
{
    static uint64_t times[MDB_BLOCK_MAX_POINTS];
    static mdb_point_value_t values[MDB_BLOCK_MAX_POINTS];
    static double doubles[MDB_BLOCK_MAX_POINTS];
    static mdb_datafile_cursor_t cursor;
    mdb_datafile_t *df = NULL;

    if (mdb_datafile_open(io, "f", NULL, &df) != 0)
        return;

    const mdb_datafile_info_t *info = mdb_datafile_info(df);
    uint64_t partition_end = info->params.partition_start + info->params.partition_duration;

    if (load && (mdb_datafile_load_directory(df) != 0)) {
        mdb_datafile_close(df);
        return;
    }

    uint8_t *buf = NULL;
    size_t buf_size = 0;
    mdb_datafile_key_t prev = {0};
    mdb_datafile_key_t middle = {0};
    uint64_t strips = 0;

    mdb_datafile_cursor_init(&cursor, df);

    int status = mdb_datafile_cursor_first(&cursor);
    while (status == 0) {
        /* the keys grow, and the strips are where the strips are */
        FUZZ_CHECK(cursor.valid);
        FUZZ_CHECK(mdb_datafile_key_cmp(cursor.key, prev) > 0);
        FUZZ_CHECK(cursor.offset >= DATAFILE_PAGE);
        FUZZ_CHECK(cursor.size <= (info->dir_offset - cursor.offset));
        prev = cursor.key;
        strips++;
        if ((strips % 2) == 1)
            middle = cursor.key;

        mdb_datafile_strip_t strip;
        if (mdb_datafile_strip_read(&cursor, &buf, &buf_size, &strip) == 0) {
            FUZZ_CHECK(strip.blocks >= buf);
            FUZZ_CHECK(strip.blocks_size <= cursor.size);

            mdb_datafile_blocks_t blocks;
            mdb_block_view_t block;
            uint64_t last = 0;
            bool first = true;

            mdb_datafile_strip_blocks(&strip, &blocks);
            while (mdb_datafile_blocks_next(&blocks, &block) == 0) {
                /* the blocks are in the strip and in the partition, and
                 * their time grows */
                size_t data_size = (size_t)block.time_size + (size_t)block.value_size;
                FUZZ_CHECK(block.data >= strip.blocks);
                FUZZ_CHECK((size_t)(block.data - strip.blocks) <= (strip.blocks_size - data_size));
                FUZZ_CHECK((block.num > 0) && (block.num <= MDB_BLOCK_MAX_POINTS));
                FUZZ_CHECK(block.time >= info->params.partition_start);
                FUZZ_CHECK((block.time + block.span) < partition_end);
                FUZZ_CHECK(first || (block.time > last));
                last = block.time + block.span;
                first = false;

                if (mdb_block_view_decode(&block, times, values) == 0) {
                    FUZZ_CHECK(times[0] == block.time);
                    FUZZ_CHECK(times[block.num - 1] == last);
                }
                (void)mdb_block_view_decode_double(&block, times, doubles);
                (void)mdb_block_view_decode(&block, NULL, values);
                (void)mdb_block_view_decode(&block, times, NULL);
            }
        }

        status = mdb_datafile_cursor_next(&cursor);
    }

    if (status == ENOENT)
        FUZZ_CHECK(strips > 0);

    /* by key: one that the file has, the ones of its footer and others */
    if (strips > 0) {
        FUZZ_CHECK(mdb_datafile_cursor_find(&cursor, middle.metric, middle.id) != ENOENT);
        (void)mdb_datafile_cursor_seek(&cursor, middle.metric, middle.id + 1);
        (void)mdb_datafile_cursor_seek(&cursor, middle.metric, middle.id - 1);
        (void)mdb_datafile_cursor_seek(&cursor, middle.metric + 1, 0);
    }
    (void)mdb_datafile_cursor_find(&cursor, info->first_key.metric, info->first_key.id);
    (void)mdb_datafile_cursor_find(&cursor, info->last_key.metric, info->last_key.id);
    (void)mdb_datafile_cursor_seek(&cursor, 0, 0);
    (void)mdb_datafile_cursor_seek(&cursor, UINT32_MAX, UINT64_MAX);
    (void)mdb_datafile_cursor_seek(&cursor, info->last_key.metric, info->last_key.id);
    while (mdb_datafile_cursor_next(&cursor) == 0)
        ;

    uint64_t prev_id = 0;
    (void)mdb_datafile_present(df, fuzz_present, &prev_id);

    free(buf);
    mdb_datafile_close(df);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    mdb_io_t *io = mdb_io_mem_new();
    mdb_io_file_t *file = NULL;

    if (io == NULL)
        return 0;

    if (mdb_io_open(io, "f", MDB_IO_WRITE | MDB_IO_CREATE, &file) == 0) {
        int status = mdb_io_pwrite(file, data, size, 0);
        mdb_io_close(file);

        if (status == 0) {
            fuzz_read(io, false);
            fuzz_read(io, true);
            (void)mdb_datafile_check(io, "f", NULL, NULL, NULL);
        }
    }

    FUZZ_CHECK(mdb_io_mem_open_files(io) == 0);
    mdb_io_mem_free(io);

    return 0;
}

#ifdef DATAFILE_FUZZ_MAIN

/* The fuzzer of the program (see fuzz.h) */

static size_t fuzz_place(const uint8_t *data, size_t size);

#define FUZZ_PAGE 4096
#include "libtest/fuzz.h"

/* A block of num points of a type, that starts at start. */
static mdb_block_t *fuzz_block(mdb_value_type_t type, size_t num, uint64_t start, uint64_t step)
{
    static uint64_t times[MDB_BLOCK_MAX_POINTS];
    static mdb_point_value_t values[MDB_BLOCK_MAX_POINTS];

    unsigned int kind = (unsigned int)(fuzz_rnd() % 4);
    uint64_t value = fuzz_rnd() % 100000;

    for (size_t i = 0; i < num; i++) {
        times[i] = start + i * step + (kind == 3 ? fuzz_rnd() % step : 0);
        switch (type) {
        case MDB_VALUE_TYPE_GAUGE_FLOAT64:
        case MDB_VALUE_TYPE_COUNTER_FLOAT64:
            if (kind == 0)
                values[i].float64 = (double)value / 100.0;
            else if (kind == 1)
                values[i].float64 = (double)(value + i * 7) / 10.0;
            else
                values[i].uint64 = fuzz_rnd();
            break;
        default:
            value += kind == 0 ? 0 : kind == 1 ? 10 : fuzz_rnd() % 1000;
            values[i].uint64 = value;
            break;
        }
    }

    return mdb_block_encode(type, num, times, type == MDB_VALUE_TYPE_INFO ? NULL : values);
}

/* A file that is right, with strips at random: the fuzzer starts with them. */
static bool fuzz_seed(size_t strips, size_t max_points, uint64_t id_step)
{
    uint64_t start = 1798675200000ULL;
    mdb_datafile_params_t params = {.seq_min = 1, .seq_max = 6, .level = 1, .chunk = 2,
                                    .partition_start = start, .partition_duration = 86400000,
                                    .created = start};
    mdb_io_t *io = mdb_io_mem_new();
    mdb_datafile_writer_t *writer = NULL;
    bool added = false;

    if (io == NULL)
        return false;

    if (mdb_datafile_writer_open(io, "f.tmp", &params, &writer) == 0) {
        uint32_t metric = 1;
        uint64_t id = 0;

        for (size_t i = 0; i < strips; i++) {
            /* an ID is of one metric: they grow in all the file */
            if ((fuzz_rnd() % 20) == 0)
                metric += 1 + (uint32_t)(fuzz_rnd() % 100);
            id += 1 + fuzz_rnd() % id_step;
            mdb_datafile_writer_strip(writer, metric, id, 1000 * (fuzz_rnd() % 60));

            uint64_t time = start + fuzz_rnd() % 1000000;
            size_t blocks = 1 + (size_t)(fuzz_rnd() % 3);
            for (size_t j = 0; j < blocks; j++) {
                size_t num = 1 + (size_t)(fuzz_rnd() % max_points);
                uint64_t step = 1 + fuzz_rnd() % 2000;
                mdb_block_t *block = fuzz_block((mdb_value_type_t)(fuzz_rnd() % (MDB_VALUE_TYPE_STATE_SET + 1)), num, time,
                                               step);
                if (block != NULL) {
                    mdb_block_view_t view = mdb_block_view(block);
                    mdb_datafile_writer_block(writer, &view);
                    time = block->time + block->span + 1 + fuzz_rnd() % 5000;
                    free(block);
                }
            }
        }

        if (mdb_datafile_writer_finish(writer, true, "f", NULL) == 0) {
            mdb_io_file_t *file = NULL;
            uint64_t size = 0;
            if ((mdb_io_open(io, "f", MDB_IO_READ, &file) == 0) &&
                (mdb_io_size(file, &size) == 0) && (size <= FUZZ_INPUT_MAX)) {
                uint8_t *data = malloc((size_t)size);
                if ((data != NULL) && (mdb_io_pread_all(file, data, (size_t)size, 0) == 0))
                    added = fuzz_corpus_add(data, (size_t)size);
                free(data);
            }
            mdb_io_close(file);
        }
    }

    mdb_io_mem_free(io);

    return added;
}

/* A place of the input to change. Half of the times it is in one of the
 * parts that say where the other ones are, or how long they are: the
 * footer, the header, a page of the directory, the first keys, the present
 * series and the start of the strips. */
static size_t fuzz_place(const uint8_t *data, size_t size)
{
    if ((size < (6 * DATAFILE_PAGE)) || ((fuzz_rnd() % 2) == 0))
        return (size_t)(fuzz_rnd() % size);

    size_t footer = (size - 1) / DATAFILE_PAGE * DATAFILE_PAGE;
    uint64_t dir_offset = mdb_le64_get(data + footer + 120);
    uint64_t dir_pages = mdb_le64_get(data + footer + 128);
    uint64_t keys_offset = mdb_le64_get(data + footer + 136);
    uint64_t present_offset = mdb_le64_get(data + footer + 152);
    uint64_t place = 0;

    switch (fuzz_rnd() % 8) {
    case 0:
    case 1:
        place = footer + 16 + fuzz_rnd() % 160;
        break;
    case 2:
        place = 16 + fuzz_rnd() % 64;
        break;
    case 3:
        /* the fields of a page of the directory */
        place = dir_offset + (fuzz_rnd() % (dir_pages > 0 ? dir_pages : 1)) * DATAFILE_PAGE +
                fuzz_rnd() % 16;
        break;
    case 4:
        /* and its entries */
        place = dir_offset + (fuzz_rnd() % (dir_pages > 0 ? dir_pages : 1)) * DATAFILE_PAGE + 16 +
                fuzz_rnd() % 256;
        break;
    case 5:
        place = keys_offset + fuzz_rnd() % 48;
        break;
    case 6:
        place = present_offset + fuzz_rnd() % 64;
        break;
    default:
        place = DATAFILE_PAGE + fuzz_rnd() % 512;
        break;
    }

    return place < size ? (size_t)place : (size_t)(fuzz_rnd() % size);
}

int main(int argc, char **argv)
{
    int status = fuzz_options(argc, argv, "crash-datafile.bin");
    if (status != 0)
        return status;

    /* Files of several sizes: one strip, some of them, several pages of
     * directory, and big blocks */
    static const struct {
        size_t strips;
        size_t max_points;
        uint64_t id_step;
    } seeds[] = {{1, 4, 5},      {3, 20, 5},        {40, 60, 100},     {300, 30, 1000},
                 {1500, 4, 3},   {20, 600, 50},     {700, 8, 1ULL << 40}};
    for (size_t i = 0; i < (sizeof(seeds) / sizeof(seeds[0])); i++) {
        if (!fuzz_seed(seeds[i].strips, seeds[i].max_points, seeds[i].id_step)) {
            fprintf(stderr, "a file to start with cannot be written\n");
            return 1;
        }
    }

    return fuzz_loop();
}

#endif
