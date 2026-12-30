// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/common.h"
#include "libmdb/datafile.h"
#include "libmdb/crc32c.h"
#include "libmdb/le.h"
#include "libmdb/varint.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* The format is in datafile.h. */

static const uint8_t df_header_magic[8] = {'N', 'C', 'M', 'D', 'B', 'D', 'F', '1'};
static const uint8_t df_footer_magic[8] = {'N', 'C', 'M', 'D', 'B', 'F', 'T', '1'};

/* Where the fields are: the header, the footer and a page of the directory */
enum {
    DF_MAGIC = 0,
    DF_VERSION = 8,
    DF_CRC = 12,
    DF_CRC_START = 16,
};

enum {
    DF_HDR_UUID = 16,
    DF_HDR_SEQ_MIN = 32,
    DF_HDR_SEQ_MAX = 40,
    DF_HDR_LEVEL = 48,
    DF_HDR_CHUNK = 50,
    DF_HDR_RESOLUTION = 52,
    DF_HDR_PARTITION_START = 56,
    DF_HDR_PARTITION_DURATION = 64,
    DF_HDR_CREATED = 72,
};

enum {
    DF_FTR_SEQ_MIN = 16,
    DF_FTR_SEQ_MAX = 24,
    DF_FTR_LEVEL = 32,
    DF_FTR_FLAGS = 33,
    DF_FTR_CHUNK = 34,
    DF_FTR_FIRST_METRIC = 36,
    DF_FTR_FIRST_ID = 40,
    DF_FTR_LAST_METRIC = 48,
    DF_FTR_LAST_ID = 56,
    DF_FTR_PARTITION_START = 64,
    DF_FTR_TIME_MIN = 72,
    DF_FTR_TIME_MAX = 80,
    DF_FTR_STRIPS = 88,
    DF_FTR_BLOCKS = 96,
    DF_FTR_POINTS = 104,
    DF_FTR_STRIPS_OFFSET = 112,
    DF_FTR_DIR_OFFSET = 120,
    DF_FTR_DIR_PAGES = 128,
    DF_FTR_KEYS_OFFSET = 136,
    DF_FTR_KEYS_CRC = 144,
    DF_FTR_PRESENT_OFFSET = 152,
    DF_FTR_PRESENT_SIZE = 160,
    DF_FTR_PRESENT_CRC = 168,
    DF_FTR_RESOLUTION = 172,
};

enum {
    DF_DIR_CRC = 0,
    DF_DIR_CRC_START = 4,
    DF_DIR_ENTRIES = 4,
    DF_DIR_OFFSET = 8,
    DF_DIR_FIRST = 16,
};

#define DF_FLAG_LAST_CHUNK 0x01

#define DF_KEY_SIZE 12

/* The first strip is after the header */
#define DF_STRIPS_OFFSET DATAFILE_PAGE

/* The smallest file: the header, a page of strips, one of the directory, one
 * of first keys, one of present series and the footer */
#define DF_SIZE_MIN (6 * DATAFILE_PAGE)

/* No strip is smaller than this: its four integers, the six fields of a
 * block and a byte of its times, and the CRC */
#define DF_STRIP_MIN (4 + 7 + 4)

/* The biggest fields of a block before its data, and of a strip before its
 * blocks */
#define DF_BLOCK_FIELDS_MAX (1 + 5 * MDB_VARINT_MAX_SIZE)
#define DF_STRIP_FIELDS_MAX (4 * MDB_VARINT_MAX_SIZE)

/* An entry has three bytes at least, and a series of the present ones two */
#define DF_PAGE_ENTRIES_MAX ((DATAFILE_PAGE - DF_DIR_FIRST) / 3)
#define DF_PRESENT_MIN 2
#define DF_PRESENT_MAX (2 * MDB_VARINT_MAX_SIZE)

/* What is written at once */
#define DF_OUT_SIZE (256 * 1024)

/* The CRC of the first keys and of the present series, that are in the
 * footer with the fields of mdb_datafile_info_t */
typedef struct {
    uint32_t keys;
    uint32_t present;
} df_crcs_t;

static uint64_t df_round_page(uint64_t size)
{
    return (size + DATAFILE_PAGE - 1) & ~(uint64_t)(DATAFILE_PAGE - 1);
}

/* A fuzzer does not find the CRC of what it changes: with it nothing is
 * read after the first check. This is only set to build the fuzzer. */
static bool df_crc_ok(uint32_t stored, uint32_t computed)
{
#ifdef FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION
    (void)stored;
    (void)computed;
    return true;
#else
    return stored == computed;
#endif
}

static bool df_zeros(const uint8_t *data, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        if (data[i] != 0)
            return false;
    }

    return true;
}

/* Most of the integers of the directory have one or two bytes. */
static inline size_t df_uvarint_decode(const uint8_t *in, size_t in_size, uint64_t *value)
{
    if (in_size >= 2) {
        if (in[0] < 0x80) {
            *value = in[0];
            return 1;
        }

        if (in[1] < 0x80) {
            *value = (uint64_t)(in[0] & 0x7f) | ((uint64_t)in[1] << 7);
            return 2;
        }
    }

    return mdb_uvarint_decode(in, in_size, value);
}

/* The key that is after prev, as the two integers of a strip and of an entry
 * of the directory. Returns the number of bytes. */
static size_t df_key_encode(uint8_t *out, mdb_datafile_key_t prev, mdb_datafile_key_t key)
{
    size_t size = mdb_uvarint_encode(out, key.metric - prev.metric);
    size += mdb_uvarint_encode(out + size, key.metric == prev.metric ? key.id - prev.id : key.id);

    return size;
}

/* Returns the number of bytes read, 0 if the key is not valid: it has to be
 * greater than prev. */
static size_t df_key_decode(const uint8_t *in, size_t in_size, mdb_datafile_key_t prev,
                            mdb_datafile_key_t *key)
{
    uint64_t metric = 0;
    uint64_t id = 0;

    size_t metric_size = df_uvarint_decode(in, in_size, &metric);
    if (metric_size == 0)
        return 0;

    size_t id_size = df_uvarint_decode(in + metric_size, in_size - metric_size, &id);
    if ((id_size == 0) || (id == 0))
        return 0;

    if (metric > (UINT32_MAX - prev.metric))
        return 0;

    key->metric = prev.metric + (uint32_t)metric;
    if (key->metric == 0)
        return 0;

    if (metric == 0) {
        if (id > (UINT64_MAX - prev.id))
            return 0;
        key->id = prev.id + id;
    } else {
        key->id = id;
    }

    return metric_size + id_size;
}

static void df_key_put(uint8_t *out, mdb_datafile_key_t key)
{
    mdb_le32_put(out, key.metric);
    mdb_le64_put(out + 4, key.id);
}

static mdb_datafile_key_t df_key_get(const uint8_t *in)
{
    return (mdb_datafile_key_t){.metric = mdb_le32_get(in), .id = mdb_le64_get(in + 4)};
}

/* The CRC of a strip: its key, its interval and its blocks. */
static uint32_t df_strip_crc(mdb_datafile_key_t key, uint64_t interval, const uint8_t *blocks,
                             size_t blocks_size)
{
    uint8_t fields[20];

    df_key_put(fields, key);
    mdb_le64_put(fields + 12, interval);

    return mdb_crc32c_update(mdb_crc32c(fields, sizeof(fields)), blocks, blocks_size);
}

static bool df_params_valid(const mdb_datafile_params_t *params)
{
    return (params->level < DATAFILE_LEVELS) && (params->seq_min <= params->seq_max) &&
           (params->resolution == 0) && (params->partition_duration > 0) &&
           (params->partition_start <= (UINT64_MAX - params->partition_duration));
}

/* The fields of a block that can be in a file: all its points are in the
 * partition. */
static bool df_block_valid(const mdb_block_view_t *block, uint64_t partition_start,
                           uint64_t partition_end)
{
    if ((block->num == 0) || (block->num > MDB_BLOCK_MAX_POINTS))
        return false;

    if ((block->type > MDB_VALUE_TYPE_STATE_SET) || (block->codec > MDB_CODEC_VALUE_ALP))
        return false;

    if (block->time_size == 0)
        return false;

    if ((block->time < partition_start) || (block->time >= partition_end) ||
        (block->span >= (partition_end - block->time)))
        return false;

    /* The time grows in every point */
    if (block->span < (uint32_t)(block->num - 1))
        return false;

    return (block->num > 1) || (block->span == 0);
}

static void df_header_encode(uint8_t *page, const mdb_datafile_params_t *params)
{
    memset(page, 0, DATAFILE_PAGE);

    memcpy(page + DF_MAGIC, df_header_magic, sizeof(df_header_magic));
    mdb_le32_put(page + DF_VERSION, DATAFILE_VERSION);
    memcpy(page + DF_HDR_UUID, params->uuid, DATAFILE_UUID_SIZE);
    mdb_le64_put(page + DF_HDR_SEQ_MIN, params->seq_min);
    mdb_le64_put(page + DF_HDR_SEQ_MAX, params->seq_max);
    page[DF_HDR_LEVEL] = params->level;
    mdb_le16_put(page + DF_HDR_CHUNK, params->chunk);
    mdb_le32_put(page + DF_HDR_RESOLUTION, params->resolution);
    mdb_le64_put(page + DF_HDR_PARTITION_START, params->partition_start);
    mdb_le64_put(page + DF_HDR_PARTITION_DURATION, params->partition_duration);
    mdb_le64_put(page + DF_HDR_CREATED, params->created);

    mdb_le32_put(page + DF_CRC, mdb_crc32c(page + DF_CRC_START, DATAFILE_PAGE - DF_CRC_START));
}

static void df_header_decode(const uint8_t *page, mdb_datafile_params_t *params)
{
    memcpy(params->uuid, page + DF_HDR_UUID, DATAFILE_UUID_SIZE);
    params->seq_min = mdb_le64_get(page + DF_HDR_SEQ_MIN);
    params->seq_max = mdb_le64_get(page + DF_HDR_SEQ_MAX);
    params->level = page[DF_HDR_LEVEL];
    params->chunk = mdb_le16_get(page + DF_HDR_CHUNK);
    params->resolution = mdb_le32_get(page + DF_HDR_RESOLUTION);
    params->partition_start = mdb_le64_get(page + DF_HDR_PARTITION_START);
    params->partition_duration = mdb_le64_get(page + DF_HDR_PARTITION_DURATION);
    params->created = mdb_le64_get(page + DF_HDR_CREATED);
}

static void df_footer_encode(uint8_t *page, const mdb_datafile_info_t *info, df_crcs_t crcs)
{
    memset(page, 0, DATAFILE_PAGE);

    memcpy(page + DF_MAGIC, df_footer_magic, sizeof(df_footer_magic));
    mdb_le32_put(page + DF_VERSION, DATAFILE_VERSION);
    mdb_le64_put(page + DF_FTR_SEQ_MIN, info->params.seq_min);
    mdb_le64_put(page + DF_FTR_SEQ_MAX, info->params.seq_max);
    page[DF_FTR_LEVEL] = info->params.level;
    page[DF_FTR_FLAGS] = info->last_chunk ? DF_FLAG_LAST_CHUNK : 0;
    mdb_le16_put(page + DF_FTR_CHUNK, info->params.chunk);
    mdb_le32_put(page + DF_FTR_FIRST_METRIC, info->first_key.metric);
    mdb_le64_put(page + DF_FTR_FIRST_ID, info->first_key.id);
    mdb_le32_put(page + DF_FTR_LAST_METRIC, info->last_key.metric);
    mdb_le64_put(page + DF_FTR_LAST_ID, info->last_key.id);
    mdb_le64_put(page + DF_FTR_PARTITION_START, info->params.partition_start);
    mdb_le64_put(page + DF_FTR_TIME_MIN, info->time_min);
    mdb_le64_put(page + DF_FTR_TIME_MAX, info->time_max);
    mdb_le64_put(page + DF_FTR_STRIPS, info->strips);
    mdb_le64_put(page + DF_FTR_BLOCKS, info->blocks);
    mdb_le64_put(page + DF_FTR_POINTS, info->points);
    mdb_le64_put(page + DF_FTR_STRIPS_OFFSET, DF_STRIPS_OFFSET);
    mdb_le64_put(page + DF_FTR_DIR_OFFSET, info->dir_offset);
    mdb_le64_put(page + DF_FTR_DIR_PAGES, info->dir_pages);
    mdb_le64_put(page + DF_FTR_KEYS_OFFSET, info->keys_offset);
    mdb_le32_put(page + DF_FTR_KEYS_CRC, crcs.keys);
    mdb_le64_put(page + DF_FTR_PRESENT_OFFSET, info->present_offset);
    mdb_le64_put(page + DF_FTR_PRESENT_SIZE, info->present_size);
    mdb_le32_put(page + DF_FTR_PRESENT_CRC, crcs.present);
    mdb_le32_put(page + DF_FTR_RESOLUTION, info->params.resolution);

    mdb_le32_put(page + DF_CRC, mdb_crc32c(page + DF_CRC_START, DATAFILE_PAGE - DF_CRC_START));
}

/* Writing */

typedef struct {
    uint64_t id;
    uint64_t last;
} df_present_t;

struct datafile_writer_s {
    mdb_io_t *io;
    mdb_io_file_t *file;
    char *tmp_path;
    mdb_datafile_params_t params;
    uint64_t partition_end;
    int error; /* the first error: nothing is done after it */

    /* what is not written yet, and where it goes in the file */
    uint8_t *out;
    size_t out_size;
    uint64_t offset;

    /* the strip that is open: its blocks are in body */
    bool strip_open;
    mdb_datafile_key_t key;
    mdb_datafile_key_t prev_key; /* of the last strip that was finished */
    uint64_t interval;
    uint8_t *body;
    size_t body_size;
    size_t body_alloc;
    uint64_t strip_blocks;
    uint64_t strip_points;
    uint64_t strip_time; /* time of its first point */
    uint64_t next_base;  /* what the time of its next block is written from:
                            the end of the last one, or the partition start */
    /* the last block of the body */
    mdb_block_view_t last; /* its data is at last_data of the body */
    size_t last_block;
    size_t last_data;
    uint64_t last_base;
    /* to take a point out of the last block */
    uint64_t *times;
    mdb_point_value_t *values;

    /* the directory: the pages that are complete, and the one that is not */
    uint8_t *pages;
    size_t pages_num;
    size_t pages_alloc;
    mdb_datafile_key_t *keys; /* the first key of every page */
    uint8_t page[DATAFILE_PAGE];
    size_t page_pos;
    uint32_t page_entries;
    uint64_t page_offset;
    mdb_datafile_key_t page_key;   /* of its last entry */
    mdb_datafile_key_t page_first; /* of its first entry */

    df_present_t *present;
    size_t present_num;
    size_t present_alloc;

    mdb_datafile_info_t info;
};

static int df_out_flush(mdb_datafile_writer_t *writer)
{
    if (writer->out_size == 0)
        return 0;

    int status = mdb_io_pwrite(writer->file, writer->out, writer->out_size, writer->offset);
    if (status != 0)
        return status;

    writer->offset += writer->out_size;
    writer->out_size = 0;

    return 0;
}

static int df_out(mdb_datafile_writer_t *writer, const uint8_t *data, size_t size)
{
    while (size > 0) {
        /* What does not fit in the buffer is written from where it is */
        if ((writer->out_size == 0) && (size >= DF_OUT_SIZE)) {
            int status = mdb_io_pwrite(writer->file, data, size, writer->offset);
            if (status != 0)
                return status;
            writer->offset += size;
            return 0;
        }

        size_t room = DF_OUT_SIZE - writer->out_size;
        size_t num = size < room ? size : room;
        memcpy(writer->out + writer->out_size, data, num);
        writer->out_size += num;
        data += num;
        size -= num;

        if (writer->out_size == DF_OUT_SIZE) {
            int status = df_out_flush(writer);
            if (status != 0)
                return status;
        }
    }

    return 0;
}

static uint64_t df_out_offset(const mdb_datafile_writer_t *writer)
{
    return writer->offset + writer->out_size;
}

/* Zeros until the next page. */
static int df_out_pad(mdb_datafile_writer_t *writer)
{
    static const uint8_t zeros[DATAFILE_PAGE];

    uint64_t offset = df_out_offset(writer);
    size_t pad = (size_t)(df_round_page(offset) - offset);

    return pad > 0 ? df_out(writer, zeros, pad) : 0;
}

static void df_writer_free(mdb_datafile_writer_t *writer)
{
    free(writer->tmp_path);
    free(writer->out);
    free(writer->body);
    free(writer->times);
    free(writer->values);
    free(writer->pages);
    free(writer->keys);
    free(writer->present);
    free(writer);
}

int mdb_datafile_writer_open(mdb_io_t *io, const char *tmp_path,
                             const mdb_datafile_params_t *params,
                             mdb_datafile_writer_t **ret_writer)
{
    if (ret_writer == NULL)
        return EINVAL;

    *ret_writer = NULL;

    if ((io == NULL) || (tmp_path == NULL) || (params == NULL) || !df_params_valid(params))
        return EINVAL;

    mdb_datafile_writer_t *writer = calloc(1, sizeof(*writer));
    if (writer == NULL)
        return ENOMEM;

    writer->io = io;
    writer->params = *params;
    writer->partition_end = params->partition_start + params->partition_duration;
    writer->page_pos = DF_DIR_FIRST;
    writer->info.time_min = UINT64_MAX;

    writer->tmp_path = strdup(tmp_path);
    writer->out = malloc(DF_OUT_SIZE);
    if ((writer->tmp_path == NULL) || (writer->out == NULL)) {
        df_writer_free(writer);
        return ENOMEM;
    }

    int status = mdb_io_open(io, tmp_path, MDB_IO_WRITE | MDB_IO_CREATE | MDB_IO_TRUNC,
                             &writer->file);
    if (status != 0) {
        df_writer_free(writer);
        return status;
    }

    df_header_encode(writer->page, params);
    status = df_out(writer, writer->page, DATAFILE_PAGE);
    memset(writer->page, 0, DATAFILE_PAGE);
    if (status != 0) {
        mdb_datafile_writer_abort(writer);
        return status;
    }

    *ret_writer = writer;

    return 0;
}

void mdb_datafile_writer_abort(mdb_datafile_writer_t *writer)
{
    if (writer == NULL)
        return;

    mdb_io_close(writer->file);
    mdb_io_unlink(writer->io, writer->tmp_path);

    df_writer_free(writer);
}

/* Store the page of the directory that is being filled. */
static int df_dir_page_end(mdb_datafile_writer_t *writer)
{
    if (writer->page_entries == 0)
        return 0;

    if (writer->pages_num == writer->pages_alloc) {
        size_t alloc = writer->pages_alloc == 0 ? 16 : writer->pages_alloc * 2;

        uint8_t *pages = realloc(writer->pages, alloc * DATAFILE_PAGE);
        if (pages == NULL)
            return ENOMEM;
        writer->pages = pages;

        mdb_datafile_key_t *keys = realloc(writer->keys, alloc * sizeof(*keys));
        if (keys == NULL)
            return ENOMEM;
        writer->keys = keys;

        writer->pages_alloc = alloc;
    }

    mdb_le16_put(writer->page + DF_DIR_ENTRIES, (uint16_t)writer->page_entries);
    mdb_le64_put(writer->page + DF_DIR_OFFSET, writer->page_offset);
    mdb_le32_put(writer->page + DF_DIR_CRC,
                 mdb_crc32c(writer->page + DF_DIR_CRC_START, DATAFILE_PAGE - DF_DIR_CRC_START));

    memcpy(writer->pages + writer->pages_num * DATAFILE_PAGE, writer->page, DATAFILE_PAGE);
    writer->keys[writer->pages_num] = writer->page_first;
    writer->pages_num++;

    memset(writer->page, 0, DATAFILE_PAGE);
    writer->page_pos = DF_DIR_FIRST;
    writer->page_entries = 0;
    writer->page_key = (mdb_datafile_key_t){0};

    return 0;
}

/* Add the entry of a strip to the directory. */
static int df_dir_add(mdb_datafile_writer_t *writer, mdb_datafile_key_t key, uint64_t offset,
                      uint64_t size)
{
    uint8_t entry[3 * MDB_VARINT_MAX_SIZE];

    size_t entry_size = df_key_encode(entry, writer->page_key, key);
    entry_size += mdb_uvarint_encode(entry + entry_size, size);

    /* The first entry of a page has all the key */
    if ((writer->page_entries > 0) && ((writer->page_pos + entry_size) > DATAFILE_PAGE)) {
        int status = df_dir_page_end(writer);
        if (status != 0)
            return status;

        entry_size = df_key_encode(entry, writer->page_key, key);
        entry_size += mdb_uvarint_encode(entry + entry_size, size);
    }

    if (writer->page_entries == 0) {
        writer->page_offset = offset;
        writer->page_first = key;
    }

    memcpy(writer->page + writer->page_pos, entry, entry_size);
    writer->page_pos += entry_size;
    writer->page_entries++;
    writer->page_key = key;

    return 0;
}

static int df_present_add(mdb_datafile_writer_t *writer, uint64_t id, uint64_t last)
{
    if (writer->present_num == writer->present_alloc) {
        size_t alloc = writer->present_alloc == 0 ? 256 : writer->present_alloc * 2;
        df_present_t *present = realloc(writer->present, alloc * sizeof(*present));
        if (present == NULL)
            return ENOMEM;
        writer->present = present;
        writer->present_alloc = alloc;
    }

    writer->present[writer->present_num].id = id;
    writer->present[writer->present_num].last = last;
    writer->present_num++;

    return 0;
}

/* Finish the strip that is open and write it. */
static int df_strip_end(mdb_datafile_writer_t *writer)
{
    if (!writer->strip_open)
        return 0;

    /* A strip has points */
    if (writer->strip_blocks == 0)
        return EINVAL;

    uint8_t fields[DF_STRIP_FIELDS_MAX];
    size_t fields_size = df_key_encode(fields, writer->prev_key, writer->key);
    fields_size += mdb_uvarint_encode(fields + fields_size, writer->interval);
    fields_size += mdb_uvarint_encode(fields + fields_size, writer->body_size);

    uint8_t crc[4];
    mdb_le32_put(crc, df_strip_crc(writer->key, writer->interval, writer->body,
                                   writer->body_size));

    uint64_t offset = df_out_offset(writer);
    uint64_t size = fields_size + writer->body_size + sizeof(crc);

    int status = df_dir_add(writer, writer->key, offset, size);
    if (status == 0)
        status = df_present_add(writer, writer->key.id, writer->next_base);
    if (status == 0)
        status = df_out(writer, fields, fields_size);
    if (status == 0)
        status = df_out(writer, writer->body, writer->body_size);
    if (status == 0)
        status = df_out(writer, crc, sizeof(crc));
    if (status != 0)
        return status;

    mdb_datafile_info_t *info = &writer->info;
    if (info->strips == 0)
        info->first_key = writer->key;
    info->last_key = writer->key;
    info->strips++;
    info->blocks += writer->strip_blocks;
    info->points += writer->strip_points;
    if (writer->strip_time < info->time_min)
        info->time_min = writer->strip_time;
    if (writer->next_base > info->time_max)
        info->time_max = writer->next_base;

    writer->prev_key = writer->key;
    writer->strip_open = false;

    return 0;
}

static int df_writer_strip(mdb_datafile_writer_t *writer, mdb_datafile_key_t key, uint64_t interval)
{
    int status = df_strip_end(writer);
    if (status != 0)
        return status;

    /* A key that does not grow would not be found by the readers, and they
     * would not know */
    if ((key.metric == 0) || (key.id == 0) || (mdb_datafile_key_cmp(key, writer->prev_key) <= 0))
        return EINVAL;

    writer->strip_open = true;
    writer->key = key;
    writer->interval = interval;
    writer->body_size = 0;
    writer->strip_blocks = 0;
    writer->strip_points = 0;
    writer->strip_time = 0;
    writer->next_base = writer->params.partition_start;

    return 0;
}

int mdb_datafile_writer_strip(mdb_datafile_writer_t *writer, uint32_t metric, uint64_t id,
                              uint64_t interval)
{
    if (writer == NULL)
        return EINVAL;

    if (writer->error != 0)
        return writer->error;

    writer->error = df_writer_strip(writer, (mdb_datafile_key_t){.metric = metric, .id = id},
                                    interval);

    return writer->error;
}

/* Add a block to the body of the strip. */
static int df_body_add(mdb_datafile_writer_t *writer, const mdb_block_view_t *block)
{
    size_t data_size = (size_t)block->time_size + (size_t)block->value_size;
    size_t need = writer->body_size + DF_BLOCK_FIELDS_MAX + data_size;

    if (need > writer->body_alloc) {
        size_t alloc = writer->body_alloc == 0 ? 4096 : writer->body_alloc;
        while (alloc < need)
            alloc *= 2;

        uint8_t *body = realloc(writer->body, alloc);
        if (body == NULL)
            return ENOMEM;
        writer->body = body;
        writer->body_alloc = alloc;
    }

    uint8_t *out = writer->body + writer->body_size;
    size_t size = 0;
    out[size++] = (uint8_t)(block->type | (block->codec << 4));
    size += mdb_uvarint_encode(out + size, block->num);
    size += mdb_uvarint_encode(out + size, block->time - writer->next_base);
    size += mdb_uvarint_encode(out + size, block->span);
    size += mdb_uvarint_encode(out + size, block->time_size);
    size += mdb_uvarint_encode(out + size, block->value_size);
    memcpy(out + size, block->data, data_size);

    writer->last = *block;
    writer->last.data = NULL;
    writer->last_block = writer->body_size;
    writer->last_data = writer->body_size + size;
    writer->last_base = writer->next_base;
    writer->body_size += size + data_size;

    if (writer->strip_blocks == 0)
        writer->strip_time = block->time;
    writer->strip_blocks++;
    writer->strip_points += block->num;
    writer->next_base = block->time + block->span;

    return 0;
}

/* Take the last point out of the last block of the body: a point with its
 * time came after it. */
static int df_body_drop_point(mdb_datafile_writer_t *writer)
{
    if (writer->times == NULL) {
        writer->times = malloc(MDB_BLOCK_MAX_POINTS * sizeof(*writer->times));
        writer->values = malloc(MDB_BLOCK_MAX_POINTS * sizeof(*writer->values));
        if ((writer->times == NULL) || (writer->values == NULL)) {
            sfree(&writer->times);
            sfree(&writer->values);
            return ENOMEM;
        }
    }

    mdb_block_view_t last = writer->last;
    last.data = writer->body + writer->last_data;

    int status = mdb_block_view_decode(&last, writer->times, writer->values);
    if (status != 0)
        return EINVAL;

    /* The block is out of the body, and goes again without the point if it
     * has more */
    writer->body_size = writer->last_block;
    writer->next_base = writer->last_base;
    writer->strip_blocks--;
    writer->strip_points -= last.num;
    writer->info.duplicates++;

    if (last.num == 1)
        return 0;

    mdb_block_t *block = mdb_block_encode((mdb_value_type_t)last.type, (size_t)last.num - 1,
                                          writer->times, writer->values);
    if (block == NULL)
        return errno == ENOMEM ? ENOMEM : EINVAL;

    mdb_block_view_t view = mdb_block_view(block);
    status = df_body_add(writer, &view);

    free(block);

    return status;
}

static int df_writer_block(mdb_datafile_writer_t *writer, const mdb_block_view_t *block)
{
    if (!writer->strip_open || (block == NULL) || (block->data == NULL))
        return EINVAL;

    if (!df_block_valid(block, writer->params.partition_start, writer->partition_end))
        return EINVAL;

    if (writer->strip_blocks > 0) {
        /* The time grows from a block to the next one */
        if (block->time < writer->next_base)
            return EINVAL;

        if (block->time == writer->next_base) {
            int status = df_body_drop_point(writer);
            if (status != 0)
                return status;
        }
    }

    return df_body_add(writer, block);
}

int mdb_datafile_writer_block(mdb_datafile_writer_t *writer, const mdb_block_view_t *block)
{
    if (writer == NULL)
        return EINVAL;

    if (writer->error != 0)
        return writer->error;

    writer->error = df_writer_block(writer, block);

    return writer->error;
}

static int df_present_cmp(const void *a, const void *b)
{
    const df_present_t *pa = a;
    const df_present_t *pb = b;

    if (pa->id != pb->id)
        return pa->id < pb->id ? -1 : 1;

    return 0;
}

/* Write the present series: the strips sorted by ID. */
static int df_writer_present(mdb_datafile_writer_t *writer, df_crcs_t *crcs)
{
    mdb_datafile_info_t *info = &writer->info;

    qsort(writer->present, writer->present_num, sizeof(*writer->present), df_present_cmp);

    uint8_t *buf = malloc(writer->present_num * DF_PRESENT_MAX);
    if (buf == NULL)
        return ENOMEM;

    size_t size = 0;
    uint64_t prev = 0;
    for (size_t i = 0; i < writer->present_num; i++) {
        const df_present_t *present = &writer->present[i];

        /* An ID has one key: it is not in two metrics */
        if (present->id == prev) {
            free(buf);
            return EINVAL;
        }

        size += mdb_uvarint_encode(buf + size, present->id - prev);
        size += mdb_uvarint_encode(buf + size, info->time_max - present->last);
        prev = present->id;
    }

    info->present_offset = df_out_offset(writer);
    info->present_size = size;
    crcs->present = mdb_crc32c(buf, size);

    int status = df_out(writer, buf, size);
    if (status == 0)
        status = df_out_pad(writer);

    free(buf);

    return status;
}

/* Write what is after the strips, and make the file durable. */
static int df_writer_end(mdb_datafile_writer_t *writer, bool last_chunk)
{
    mdb_datafile_info_t *info = &writer->info;
    df_crcs_t crcs = {0};

    int status = df_strip_end(writer);
    if (status != 0)
        return status;

    if (info->strips == 0)
        return EINVAL;

    status = df_out_pad(writer);
    if (status != 0)
        return status;

    /* the directory */
    status = df_dir_page_end(writer);
    if (status != 0)
        return status;

    info->dir_offset = df_out_offset(writer);
    info->dir_pages = writer->pages_num;
    status = df_out(writer, writer->pages, writer->pages_num * DATAFILE_PAGE);
    if (status != 0)
        return status;

    /* the first keys */
    size_t keys_size = writer->pages_num * DF_KEY_SIZE;
    uint8_t *keys = malloc(keys_size);
    if (keys == NULL)
        return ENOMEM;
    for (size_t i = 0; i < writer->pages_num; i++)
        df_key_put(keys + i * DF_KEY_SIZE, writer->keys[i]);

    info->keys_offset = df_out_offset(writer);
    crcs.keys = mdb_crc32c(keys, keys_size);
    status = df_out(writer, keys, keys_size);
    free(keys);
    if (status == 0)
        status = df_out_pad(writer);
    if (status != 0)
        return status;

    status = df_writer_present(writer, &crcs);
    if (status != 0)
        return status;

    /* the footer */
    info->params = writer->params;
    info->last_chunk = last_chunk;

    df_footer_encode(writer->page, info, crcs);
    info->footer_crc = mdb_le32_get(writer->page + DF_CRC);

    status = df_out(writer, writer->page, DATAFILE_PAGE);
    if (status == 0)
        status = df_out_flush(writer);
    if (status != 0)
        return status;

    info->size = df_out_offset(writer);

    return mdb_io_sync(writer->file);
}

int mdb_datafile_writer_finish(mdb_datafile_writer_t *writer, bool last_chunk, const char *path,
                               mdb_datafile_info_t *info)
{
    if (writer == NULL)
        return EINVAL;

    int status = writer->error;
    if (status == 0)
        status = df_writer_end(writer, last_chunk);

    int close_status = mdb_io_close(writer->file);
    if (status == 0)
        status = close_status;

    /* It has its name when all of it is durable */
    if ((status == 0) && (path != NULL))
        status = mdb_io_rename(writer->io, writer->tmp_path, path);

    if (status != 0)
        mdb_io_unlink(writer->io, writer->tmp_path);
    else if (info != NULL)
        *info = writer->info;

    df_writer_free(writer);

    return status;
}

/* Reading */

struct datafile_s {
    mdb_io_t *io;
    mdb_io_file_t *file;
    mdb_datafile_info_t info;
    uint64_t partition_end;
    df_crcs_t crcs;
    mdb_datafile_key_t *keys; /* the first key of every page of the directory */
    uint8_t *dir;             /* the directory, if it is in memory */
    uint64_t *damaged;        /* its pages that are damaged */
    size_t damaged_num;
};

/* What a check says: nothing if it is NULL. */
typedef struct {
    mdb_datafile_report_t report;
    void *ctx;
    unsigned int num;
} df_reporter_t;

#define DF_REPORT_MAX 64

static void df_report(df_reporter_t *reporter, const char *format, ...)
    __attribute__((format(printf, 2, 3)));

static void df_report(df_reporter_t *reporter, const char *format, ...)
{
    if ((reporter == NULL) || (reporter->report == NULL))
        return;

    reporter->num++;
    if (reporter->num > DF_REPORT_MAX) {
        if (reporter->num == (DF_REPORT_MAX + 1))
            reporter->report(reporter->ctx, "there are more errors, that are not shown");
        return;
    }

    char message[512];
    va_list ap;
    va_start(ap, format);
    vsnprintf(message, sizeof(message), format, ap);
    va_end(ap);

    reporter->report(reporter->ctx, message);
}

/* Read a page that has a magic number, a version and a CRC. */
static int df_page_read(mdb_io_file_t *file, uint64_t offset, const uint8_t *magic,
                        const char *what, uint8_t *page, df_reporter_t *reporter)
{
    int status = mdb_io_pread_all(file, page, DATAFILE_PAGE, offset);
    if (status != 0) {
        df_report(reporter, "the %s cannot be read: %s", what, strerror(status));
        return status;
    }

    if (memcmp(page + DF_MAGIC, magic, sizeof(df_header_magic)) != 0) {
        df_report(reporter, "the %s does not start with its magic number", what);
        return EBADMSG;
    }

    uint32_t version = mdb_le32_get(page + DF_VERSION);
    if (version == 0) {
        df_report(reporter, "the %s has the version 0", what);
        return EBADMSG;
    }

    if (version > DATAFILE_VERSION) {
        df_report(reporter, "the %s has the version %" PRIu32 ", and the last one that is known "
                  "is the %d", what, version, DATAFILE_VERSION);
        return ENOTSUP;
    }

    uint32_t crc = mdb_crc32c(page + DF_CRC_START, DATAFILE_PAGE - DF_CRC_START);
    if (!df_crc_ok(mdb_le32_get(page + DF_CRC), crc)) {
        df_report(reporter, "the CRC of the %s is %08" PRIx32 " and it has %08" PRIx32, what,
                  crc, mdb_le32_get(page + DF_CRC));
        return EBADMSG;
    }

    return 0;
}

/* Read the footer and check that its fields are the ones of a file of this
 * size. */
static int df_footer_read(mdb_datafile_t *df, uint64_t size, df_reporter_t *reporter)
{
    uint8_t page[DATAFILE_PAGE];
    mdb_datafile_info_t *info = &df->info;

    int status = df_page_read(df->file, size - DATAFILE_PAGE, df_footer_magic, "footer", page,
                              reporter);
    if (status != 0)
        return status;

    info->size = size;
    info->footer_crc = mdb_le32_get(page + DF_CRC);
    info->params.seq_min = mdb_le64_get(page + DF_FTR_SEQ_MIN);
    info->params.seq_max = mdb_le64_get(page + DF_FTR_SEQ_MAX);
    info->params.level = page[DF_FTR_LEVEL];
    info->last_chunk = (page[DF_FTR_FLAGS] & DF_FLAG_LAST_CHUNK) != 0;
    info->params.chunk = mdb_le16_get(page + DF_FTR_CHUNK);
    info->first_key.metric = mdb_le32_get(page + DF_FTR_FIRST_METRIC);
    info->first_key.id = mdb_le64_get(page + DF_FTR_FIRST_ID);
    info->last_key.metric = mdb_le32_get(page + DF_FTR_LAST_METRIC);
    info->last_key.id = mdb_le64_get(page + DF_FTR_LAST_ID);
    info->params.partition_start = mdb_le64_get(page + DF_FTR_PARTITION_START);
    info->time_min = mdb_le64_get(page + DF_FTR_TIME_MIN);
    info->time_max = mdb_le64_get(page + DF_FTR_TIME_MAX);
    info->strips = mdb_le64_get(page + DF_FTR_STRIPS);
    info->blocks = mdb_le64_get(page + DF_FTR_BLOCKS);
    info->points = mdb_le64_get(page + DF_FTR_POINTS);
    info->dir_offset = mdb_le64_get(page + DF_FTR_DIR_OFFSET);
    info->dir_pages = mdb_le64_get(page + DF_FTR_DIR_PAGES);
    info->keys_offset = mdb_le64_get(page + DF_FTR_KEYS_OFFSET);
    df->crcs.keys = mdb_le32_get(page + DF_FTR_KEYS_CRC);
    info->present_offset = mdb_le64_get(page + DF_FTR_PRESENT_OFFSET);
    info->present_size = mdb_le64_get(page + DF_FTR_PRESENT_SIZE);
    df->crcs.present = mdb_le32_get(page + DF_FTR_PRESENT_CRC);
    info->params.resolution = mdb_le32_get(page + DF_FTR_RESOLUTION);

    if (info->params.resolution != 0) {
        df_report(reporter, "the resolution %" PRIu32 " is not known", info->params.resolution);
        return ENOTSUP;
    }

    if ((info->params.level >= DATAFILE_LEVELS) || (info->params.seq_min > info->params.seq_max)) {
        df_report(reporter, "the level %u or the sequences %" PRIu64 " to %" PRIu64
                  " are not valid", (unsigned int)info->params.level, info->params.seq_min,
                  info->params.seq_max);
        return EBADMSG;
    }

    /* Where the sections are: every one after the one before it, and the
     * footer after the last one */
    uint64_t footer_offset = size - DATAFILE_PAGE;
    bool valid = mdb_le64_get(page + DF_FTR_STRIPS_OFFSET) == DF_STRIPS_OFFSET;
    valid = valid && (info->dir_offset > DF_STRIPS_OFFSET) && (info->dir_offset < footer_offset) &&
            ((info->dir_offset % DATAFILE_PAGE) == 0);
    valid = valid && (info->dir_pages > 0) &&
            (info->dir_pages <= ((footer_offset - info->dir_offset) / DATAFILE_PAGE));
    valid = valid && (info->keys_offset == (info->dir_offset + info->dir_pages * DATAFILE_PAGE));
    valid = valid && (info->present_offset ==
                      (info->keys_offset + df_round_page(info->dir_pages * DF_KEY_SIZE)));
    valid = valid && (info->present_offset < footer_offset) && (info->present_size > 0) &&
            (info->present_size <= (footer_offset - info->present_offset)) &&
            (footer_offset == (info->present_offset + df_round_page(info->present_size)));
    if (!valid) {
        df_report(reporter, "the sections of the footer are not the ones of a file of %" PRIu64
                  " bytes: directory at %" PRIu64 " with %" PRIu64 " pages, first keys at %"
                  PRIu64 ", present series at %" PRIu64 " with %" PRIu64 " bytes", size,
                  info->dir_offset, info->dir_pages, info->keys_offset, info->present_offset,
                  info->present_size);
        return EBADMSG;
    }

    /* What the file has */
    valid = (info->strips >= info->dir_pages) &&
            (info->strips <= (info->dir_pages * DF_PAGE_ENTRIES_MAX));
    valid = valid && (info->blocks >= info->strips) && (info->points >= info->blocks) &&
            ((info->points / MDB_BLOCK_MAX_POINTS) <= info->blocks);
    valid = valid && ((info->present_size / DF_PRESENT_MAX) <= info->strips) &&
            ((info->present_size / DF_PRESENT_MIN) >= info->strips);
    if (!valid) {
        df_report(reporter, "the numbers of the footer are not possible: %" PRIu64 " strips, %"
                  PRIu64 " blocks, %" PRIu64 " points, %" PRIu64 " pages of directory and %"
                  PRIu64 " bytes of present series", info->strips, info->blocks, info->points,
                  info->dir_pages, info->present_size);
        return EBADMSG;
    }

    int cmp = mdb_datafile_key_cmp(info->first_key, info->last_key);
    valid = (info->first_key.metric != 0) && (info->first_key.id != 0) &&
            (info->last_key.id != 0) && (cmp <= 0) && ((info->strips > 1) || (cmp == 0)) &&
            ((info->strips == 1) || (cmp < 0));
    if (!valid) {
        df_report(reporter, "the keys of the footer are not valid: from %" PRIu32 ":%" PRIu64
                  " to %" PRIu32 ":%" PRIu64 " with %" PRIu64 " strips", info->first_key.metric,
                  info->first_key.id, info->last_key.metric, info->last_key.id, info->strips);
        return EBADMSG;
    }

    return 0;
}

/* Read the header: it has to be of the same file as the footer. */
static int df_header_read(mdb_datafile_t *df, const uint8_t *uuid, df_reporter_t *reporter)
{
    uint8_t page[DATAFILE_PAGE];
    mdb_datafile_info_t *info = &df->info;
    mdb_datafile_params_t header = {0};

    int status = df_page_read(df->file, 0, df_header_magic, "header", page, reporter);
    if (status != 0)
        return status;

    df_header_decode(page, &header);

    if ((uuid != NULL) && (memcmp(uuid, header.uuid, DATAFILE_UUID_SIZE) != 0)) {
        df_report(reporter, "the file is of another database");
        return EBADMSG;
    }

    if (header.resolution != 0) {
        df_report(reporter, "the resolution %" PRIu32 " is not known", header.resolution);
        return ENOTSUP;
    }

    if ((header.seq_min != info->params.seq_min) || (header.seq_max != info->params.seq_max) ||
        (header.level != info->params.level) || (header.chunk != info->params.chunk) ||
        (header.partition_start != info->params.partition_start)) {
        df_report(reporter, "the header and the footer are not of the same file");
        return EBADMSG;
    }

    if (!df_params_valid(&header)) {
        df_report(reporter, "the partition of the header is not valid: %" PRIu64 " ms from %"
                  PRIu64, header.partition_duration, header.partition_start);
        return EBADMSG;
    }

    info->params = header;
    df->partition_end = header.partition_start + header.partition_duration;

    if ((info->time_min > info->time_max) || (info->time_min < header.partition_start) ||
        (info->time_max >= df->partition_end)) {
        df_report(reporter, "the times of the footer, from %" PRIu64 " to %" PRIu64
                  ", are not in the partition", info->time_min, info->time_max);
        return EBADMSG;
    }

    return 0;
}

/* Read the first keys. */
static int df_keys_read(mdb_datafile_t *df, df_reporter_t *reporter)
{
    const mdb_datafile_info_t *info = &df->info;
    size_t pages = (size_t)info->dir_pages;
    size_t size = pages * DF_KEY_SIZE;

    uint8_t *buf = malloc(size);
    df->keys = malloc(pages * sizeof(*df->keys));
    if ((buf == NULL) || (df->keys == NULL)) {
        free(buf);
        return ENOMEM;
    }

    int status = mdb_io_pread_all(df->file, buf, size, info->keys_offset);
    if (status != 0) {
        df_report(reporter, "the first keys cannot be read: %s", strerror(status));
        free(buf);
        return status;
    }

    uint32_t crc = mdb_crc32c(buf, size);
    if (!df_crc_ok(df->crcs.keys, crc)) {
        df_report(reporter, "the CRC of the first keys is %08" PRIx32 " and the footer has %08"
                  PRIx32, crc, df->crcs.keys);
        free(buf);
        return EBADMSG;
    }

    for (size_t i = 0; i < pages; i++)
        df->keys[i] = df_key_get(buf + i * DF_KEY_SIZE);

    free(buf);

    /* They grow, from the first key of the file */
    bool valid = mdb_datafile_key_cmp(df->keys[0], info->first_key) == 0;
    for (size_t i = 1; valid && (i < pages); i++)
        valid = mdb_datafile_key_cmp(df->keys[i - 1], df->keys[i]) < 0;
    valid = valid && (mdb_datafile_key_cmp(df->keys[pages - 1], info->last_key) <= 0);
    if (!valid) {
        df_report(reporter, "the first keys are not sorted, or are not the ones of the footer");
        return EBADMSG;
    }

    return 0;
}

static int df_open(mdb_io_t *io, const char *path, const uint8_t *uuid, df_reporter_t *reporter,
                   mdb_datafile_t **ret_df)
{
    *ret_df = NULL;

    mdb_datafile_t *df = calloc(1, sizeof(*df));
    if (df == NULL)
        return ENOMEM;

    df->io = io;

    int status = mdb_io_open(io, path, MDB_IO_READ, &df->file);
    if (status != 0) {
        df_report(reporter, "the file cannot be opened: %s", strerror(status));
        free(df);
        return status;
    }

    uint64_t size = 0;
    status = mdb_io_size(df->file, &size);
    if ((status == 0) && ((size < DF_SIZE_MIN) || ((size % DATAFILE_PAGE) != 0))) {
        df_report(reporter, "a file does not have %" PRIu64 " bytes: it is cut", size);
        status = EBADMSG;
    }

    if (status == 0)
        status = df_footer_read(df, size, reporter);
    if (status == 0)
        status = df_header_read(df, uuid, reporter);
    if (status == 0)
        status = df_keys_read(df, reporter);

    if (status != 0) {
        mdb_datafile_close(df);
        return status;
    }

    *ret_df = df;

    return 0;
}

int mdb_datafile_open(mdb_io_t *io, const char *path, const uint8_t *uuid, mdb_datafile_t **file)
{
    if (file == NULL)
        return EINVAL;

    *file = NULL;

    if ((io == NULL) || (path == NULL))
        return EINVAL;

    return df_open(io, path, uuid, NULL, file);
}

void mdb_datafile_close(mdb_datafile_t *df)
{
    if (df == NULL)
        return;

    mdb_io_close(df->file);
    free(df->keys);
    free(df->dir);
    free(df->damaged);
    free(df);
}

const mdb_datafile_info_t *mdb_datafile_info(const mdb_datafile_t *df)
{
    return df == NULL ? NULL : &df->info;
}

static bool df_dir_page_crc_ok(const uint8_t *page)
{
    return df_crc_ok(mdb_le32_get(page + DF_DIR_CRC),
                     mdb_crc32c(page + DF_DIR_CRC_START, DATAFILE_PAGE - DF_DIR_CRC_START));
}

int mdb_datafile_load_directory(mdb_datafile_t *df)
{
    if (df == NULL)
        return EINVAL;

    if (df->dir != NULL)
        return 0;

    size_t pages = (size_t)df->info.dir_pages;

    uint8_t *dir = malloc(pages * DATAFILE_PAGE);
    if (dir == NULL)
        return ENOMEM;

    int status = mdb_io_pread_all(df->file, dir, pages * DATAFILE_PAGE, df->info.dir_offset);
    if (status != 0) {
        free(dir);
        return status;
    }

    /* A page that is damaged is only of its series */
    uint64_t *damaged = NULL;
    size_t damaged_num = 0;
    for (size_t i = 0; i < pages; i++) {
        if (df_dir_page_crc_ok(dir + i * DATAFILE_PAGE))
            continue;

        uint64_t *tmp = realloc(damaged, (damaged_num + 1) * sizeof(*damaged));
        if (tmp == NULL) {
            free(damaged);
            free(dir);
            return ENOMEM;
        }
        damaged = tmp;
        damaged[damaged_num++] = i;
    }

    df->dir = dir;
    df->damaged = damaged;
    df->damaged_num = damaged_num;

    return 0;
}

void mdb_datafile_cursor_init(mdb_datafile_cursor_t *cursor, const mdb_datafile_t *df)
{
    cursor->file = df;
    cursor->valid = false;
    cursor->key = (mdb_datafile_key_t){0};
    cursor->offset = 0;
    cursor->size = 0;
    cursor->page = UINT64_MAX;
    cursor->data = NULL;
    cursor->entries = 0;
    cursor->entry = 0;
    cursor->pos = 0;
    cursor->next_offset = 0;
}

/* Read the next entry of the page of the cursor, that has it: its key grows
 * and its strip is before the directory. */
static inline int df_cursor_decode(mdb_datafile_cursor_t *cursor)
{
    mdb_datafile_key_t prev = cursor->entry == 0 ? (mdb_datafile_key_t){0} : cursor->key;
    mdb_datafile_key_t key = {0};
    uint64_t size = 0;

    size_t key_size = df_key_decode(cursor->data + cursor->pos, DATAFILE_PAGE - cursor->pos,
                                    prev, &key);
    if (key_size == 0)
        return EBADMSG;

    size_t pos = cursor->pos + key_size;
    size_t size_size = df_uvarint_decode(cursor->data + pos, DATAFILE_PAGE - pos, &size);
    if (size_size == 0)
        return EBADMSG;

    uint64_t offset = cursor->next_offset;
    if ((size < DF_STRIP_MIN) || (size > (cursor->file->info.dir_offset - offset)))
        return EBADMSG;

    cursor->key = key;
    cursor->offset = offset;
    cursor->size = size;
    cursor->next_offset = offset + size;
    cursor->pos = (uint32_t)(pos + size_size);
    cursor->entry++;

    return 0;
}

/* The key of the entry of the cursor is one of the keys that are looked for
 * in its page: from its first key, that is the one of the first keys, to the
 * one of the next page or the last one of the file. */
static inline bool df_cursor_in_page(const mdb_datafile_cursor_t *cursor)
{
    const mdb_datafile_t *df = cursor->file;

    if ((cursor->entry == 1) && (mdb_datafile_key_cmp(cursor->key, df->keys[cursor->page]) != 0))
        return false;

    if ((cursor->page + 1) < df->info.dir_pages)
        return mdb_datafile_key_cmp(cursor->key, df->keys[cursor->page + 1]) < 0;

    return mdb_datafile_key_cmp(cursor->key, df->info.last_key) <= 0;
}

/* Go to the next entry of the page of the cursor, that has it. */
static int df_cursor_step(mdb_datafile_cursor_t *cursor)
{
    cursor->valid = false;

    int status = df_cursor_decode(cursor);
    if (status != 0)
        return status;

    if (!df_cursor_in_page(cursor))
        return EBADMSG;

    cursor->valid = true;

    return 0;
}

/* Go to the first entry of a page of the directory. */
static int df_cursor_load(mdb_datafile_cursor_t *cursor, uint64_t page)
{
    const mdb_datafile_t *df = cursor->file;

    cursor->valid = false;
    cursor->page = UINT64_MAX;

    if (df->dir != NULL) {
        for (size_t i = 0; i < df->damaged_num; i++) {
            if (df->damaged[i] == page)
                return EBADMSG;
        }
        cursor->data = df->dir + page * DATAFILE_PAGE;
    } else {
        int status = mdb_io_pread_all(df->file, cursor->buf, DATAFILE_PAGE,
                                      df->info.dir_offset + page * DATAFILE_PAGE);
        if (status != 0)
            return status;

        if (!df_dir_page_crc_ok(cursor->buf))
            return EBADMSG;

        cursor->data = cursor->buf;
    }

    uint32_t entries = mdb_le16_get(cursor->data + DF_DIR_ENTRIES);
    uint64_t offset = mdb_le64_get(cursor->data + DF_DIR_OFFSET);
    if ((entries == 0) || (offset < DF_STRIPS_OFFSET) || (offset >= df->info.dir_offset))
        return EBADMSG;

    cursor->page = page;
    cursor->entries = entries;
    cursor->entry = 0;
    cursor->pos = DF_DIR_FIRST;
    cursor->next_offset = offset;

    int status = df_cursor_step(cursor);
    if (status != 0)
        cursor->page = UINT64_MAX;

    return status;
}

int mdb_datafile_cursor_first(mdb_datafile_cursor_t *cursor)
{
    if ((cursor == NULL) || (cursor->file == NULL))
        return EINVAL;

    return df_cursor_load(cursor, 0);
}

int mdb_datafile_cursor_next(mdb_datafile_cursor_t *cursor)
{
    if ((cursor == NULL) || (cursor->file == NULL))
        return EINVAL;

    if (!cursor->valid)
        return ENOENT;

    if (cursor->entry < cursor->entries) {
        int status = df_cursor_step(cursor);
        if (status != 0)
            cursor->page = UINT64_MAX;
        return status;
    }

    if ((cursor->page + 1) >= cursor->file->info.dir_pages) {
        cursor->valid = false;
        return ENOENT;
    }

    return df_cursor_load(cursor, cursor->page + 1);
}

int mdb_datafile_cursor_seek(mdb_datafile_cursor_t *cursor, uint32_t metric, uint64_t id)
{
    if ((cursor == NULL) || (cursor->file == NULL))
        return EINVAL;

    const mdb_datafile_t *df = cursor->file;
    mdb_datafile_key_t key = {.metric = metric, .id = id};

    if (mdb_datafile_key_cmp(key, df->info.last_key) > 0) {
        cursor->valid = false;
        return ENOENT;
    }

    /* The last page that starts with a key that is not greater: the first
     * one if there is none */
    uint64_t low = 0;
    uint64_t high = df->info.dir_pages;
    while ((high - low) > 1) {
        uint64_t mid = low + (high - low) / 2;
        if (mdb_datafile_key_cmp(df->keys[mid], key) <= 0)
            low = mid;
        else
            high = mid;
    }

    /* The cursor is before the key in that page: it goes on from there */
    if (!cursor->valid || (cursor->page != low) || (mdb_datafile_key_cmp(cursor->key, key) > 0)) {
        int status = df_cursor_load(cursor, low);
        if (status != 0)
            return status;
    }

    /* The entries of the page that are before the key are only read: the
     * one where the cursor stops is the one that is checked */
    bool skipped = false;
    while ((mdb_datafile_key_cmp(cursor->key, key) < 0) && (cursor->entry < cursor->entries)) {
        if (df_cursor_decode(cursor) != 0) {
            cursor->valid = false;
            cursor->page = UINT64_MAX;
            return EBADMSG;
        }
        skipped = true;
    }

    if (skipped && !df_cursor_in_page(cursor)) {
        cursor->valid = false;
        cursor->page = UINT64_MAX;
        return EBADMSG;
    }

    /* It is the first one of the next page, if there is one */
    if (mdb_datafile_key_cmp(cursor->key, key) < 0)
        return mdb_datafile_cursor_next(cursor);

    return 0;
}

int mdb_datafile_cursor_find(mdb_datafile_cursor_t *cursor, uint32_t metric, uint64_t id)
{
    if ((cursor == NULL) || (cursor->file == NULL))
        return EINVAL;

    mdb_datafile_key_t key = {.metric = metric, .id = id};

    /* Without reading: the keys of the file are in its footer */
    if (mdb_datafile_key_cmp(key, cursor->file->info.first_key) < 0)
        return ENOENT;

    int status = mdb_datafile_cursor_seek(cursor, metric, id);
    if (status != 0)
        return status;

    return mdb_datafile_key_cmp(cursor->key, key) == 0 ? 0 : ENOENT;
}

int mdb_datafile_strip_parse(const mdb_datafile_t *df, mdb_datafile_key_t key, const uint8_t *data,
                             size_t size, mdb_datafile_strip_t *strip)
{
    if ((df == NULL) || (data == NULL) || (strip == NULL))
        return EINVAL;

    if (size < DF_STRIP_MIN)
        return EBADMSG;

    /* The key is the one of the directory: the one of the strip is only for
     * the ones that read the strips one after another */
    uint64_t fields[4] = {0};
    size_t pos = 0;
    for (size_t i = 0; i < 4; i++) {
        size_t field_size = mdb_uvarint_decode(data + pos, size - pos, &fields[i]);
        if (field_size == 0)
            return EBADMSG;
        pos += field_size;
    }

    uint64_t interval = fields[2];
    uint64_t blocks_size = fields[3];
    if ((blocks_size > (size - pos)) || ((size - pos - blocks_size) != 4))
        return EBADMSG;

    uint32_t crc = df_strip_crc(key, interval, data + pos, (size_t)blocks_size);
    if (!df_crc_ok(mdb_le32_get(data + pos + blocks_size), crc))
        return EBADMSG;

    strip->key = key;
    strip->interval = interval;
    strip->blocks = data + pos;
    strip->blocks_size = (size_t)blocks_size;
    strip->partition_start = df->info.params.partition_start;
    strip->partition_end = df->partition_end;

    return 0;
}

int mdb_datafile_pread(const mdb_datafile_t *df, void *buf, size_t size, uint64_t offset)
{
    if ((df == NULL) || (buf == NULL))
        return EINVAL;

    return mdb_io_pread_all(df->file, buf, size, offset);
}

int mdb_datafile_advise(const mdb_datafile_t *df, uint64_t offset, uint64_t size,
                        mdb_io_advice_t advice)
{
    if (df == NULL)
        return EINVAL;

    return mdb_io_advise(df->file, offset, size, advice);
}

int mdb_datafile_strip_read(const mdb_datafile_cursor_t *cursor, uint8_t **buf, size_t *buf_size,
                            mdb_datafile_strip_t *strip)
{
    if ((cursor == NULL) || (cursor->file == NULL) || (buf == NULL) || (buf_size == NULL) ||
        (strip == NULL))
        return EINVAL;

    if (!cursor->valid)
        return ENOENT;

    if (cursor->size > SIZE_MAX)
        return ENOMEM;

    size_t size = (size_t)cursor->size;
    if ((*buf == NULL) || (*buf_size < size)) {
        uint8_t *tmp = realloc(*buf, size);
        if (tmp == NULL)
            return ENOMEM;
        *buf = tmp;
        *buf_size = size;
    }

    int status = mdb_io_pread_all(cursor->file->file, *buf, size, cursor->offset);
    if (status != 0)
        return status;

    return mdb_datafile_strip_parse(cursor->file, cursor->key, *buf, size, strip);
}

void mdb_datafile_strip_blocks(const mdb_datafile_strip_t *strip, mdb_datafile_blocks_t *blocks)
{
    blocks->pos = strip->blocks;
    blocks->end = strip->blocks + strip->blocks_size;
    blocks->base = strip->partition_start;
    blocks->partition_end = strip->partition_end;
    blocks->first = true;
}

int mdb_datafile_blocks_next(mdb_datafile_blocks_t *blocks, mdb_block_view_t *block)
{
    if ((blocks == NULL) || (block == NULL))
        return EINVAL;

    if (blocks->pos == blocks->end)
        return ENOENT;

    const uint8_t *in = blocks->pos;
    size_t in_size = (size_t)(blocks->end - blocks->pos);

    /* type, and the five integers: points, time, span and the two sizes */
    uint64_t fields[5] = {0};
    size_t pos = 1;
    for (size_t i = 0; i < 5; i++) {
        size_t field_size = mdb_uvarint_decode(in + pos, in_size - pos, &fields[i]);
        if (field_size == 0)
            return EBADMSG;
        pos += field_size;
    }

    /* The time grows from a block to the next one */
    if ((fields[1] > (UINT64_MAX - blocks->base)) || (!blocks->first && (fields[1] == 0)))
        return EBADMSG;

    if ((fields[0] > MDB_BLOCK_MAX_POINTS) || (fields[2] > UINT32_MAX) ||
        (fields[3] > UINT16_MAX) || (fields[4] > UINT16_MAX))
        return EBADMSG;

    mdb_block_view_t view = {
        .time = blocks->base + fields[1],
        .span = (uint32_t)fields[2],
        .num = (uint16_t)fields[0],
        .time_size = (uint16_t)fields[3],
        .value_size = (uint16_t)fields[4],
        .type = in[0] & 0x0f,
        .codec = in[0] >> 4,
        .data = in + pos,
    };

    if (!df_block_valid(&view, blocks->base, blocks->partition_end))
        return EBADMSG;

    size_t data_size = (size_t)view.time_size + (size_t)view.value_size;
    if (data_size > (in_size - pos))
        return EBADMSG;

    blocks->pos = in + pos + data_size;
    blocks->base = view.time + view.span;
    blocks->first = false;

    *block = view;

    return 0;
}

/* Read the present series: the buffer is freed by the caller. */
static int df_present_read(const mdb_datafile_t *df, uint8_t **ret_buf, df_reporter_t *reporter)
{
    const mdb_datafile_info_t *info = &df->info;

    *ret_buf = NULL;

    if (info->present_size > SIZE_MAX)
        return ENOMEM;

    size_t size = (size_t)info->present_size;
    uint8_t *buf = malloc(size);
    if (buf == NULL)
        return ENOMEM;

    int status = mdb_io_pread_all(df->file, buf, size, info->present_offset);
    if (status != 0) {
        df_report(reporter, "the present series cannot be read: %s", strerror(status));
        free(buf);
        return status;
    }

    uint32_t crc = mdb_crc32c(buf, size);
    if (!df_crc_ok(df->crcs.present, crc)) {
        df_report(reporter, "the CRC of the present series is %08" PRIx32 " and the footer has %08"
                  PRIx32, crc, df->crcs.present);
        free(buf);
        return EBADMSG;
    }

    *ret_buf = buf;

    return 0;
}

/* The next series of the present ones: returns the number of bytes read, 0
 * if it is not valid. */
static size_t df_present_decode(const mdb_datafile_t *df, const uint8_t *in, size_t in_size,
                                uint64_t prev, uint64_t *id, uint64_t *last)
{
    uint64_t id_delta = 0;
    uint64_t time_delta = 0;

    size_t id_size = mdb_uvarint_decode(in, in_size, &id_delta);
    if ((id_size == 0) || (id_delta == 0) || (id_delta > (UINT64_MAX - prev)))
        return 0;

    size_t time_size = mdb_uvarint_decode(in + id_size, in_size - id_size, &time_delta);
    if ((time_size == 0) || (time_delta > (df->info.time_max - df->info.time_min)))
        return 0;

    *id = prev + id_delta;
    *last = df->info.time_max - time_delta;

    return id_size + time_size;
}

int mdb_datafile_present(const mdb_datafile_t *df, mdb_datafile_present_t present, void *ctx)
{
    if ((df == NULL) || (present == NULL))
        return EINVAL;

    uint8_t *buf = NULL;
    int status = df_present_read(df, &buf, NULL);
    if (status != 0)
        return status;

    size_t size = (size_t)df->info.present_size;
    size_t pos = 0;
    uint64_t id = 0;

    for (uint64_t i = 0; (status == 0) && (i < df->info.strips); i++) {
        uint64_t last = 0;
        size_t num = df_present_decode(df, buf + pos, size - pos, id, &id, &last);
        if (num == 0) {
            status = EBADMSG;
            break;
        }
        pos += num;

        status = present(ctx, id, last);
    }

    /* All its bytes are of the series of the file */
    if ((status == 0) && (pos != size))
        status = EBADMSG;

    free(buf);

    return status;
}

/* Checking all the file */

typedef struct {
    mdb_datafile_t *df;
    df_reporter_t *reporter;
    uint8_t *buf; /* the strip that is being read */
    size_t buf_size;
    uint64_t *times;
    mdb_point_value_t *values;
    df_present_t *present; /* the ID and the last time of every strip */
    size_t present_num;
    size_t present_alloc;
    mdb_datafile_key_t prev_key; /* of the strip before */
    uint64_t strips_end;         /* where the next strip has to be */
    bool gap;                    /* the strip before was not read: they are not known */
    uint64_t strips;
    uint64_t blocks;
    uint64_t points;
    uint64_t time_min;
    uint64_t time_max;
    bool damaged;
} df_check_t;

/* The bytes of the file from offset to end are zeros. */
static int df_check_zeros(df_check_t *check, uint64_t offset, uint64_t end, const char *what)
{
    uint8_t pad[DATAFILE_PAGE];

    if ((end < offset) || ((end - offset) >= DATAFILE_PAGE)) {
        df_report(check->reporter, "the %s end at %" PRIu64 ", that is not in the page before "
                  "%" PRIu64, what, offset, end);
        check->damaged = true;
        return 0;
    }

    size_t size = (size_t)(end - offset);
    int status = mdb_io_pread_all(check->df->file, pad, size, offset);
    if (status != 0) {
        df_report(check->reporter, "the bytes after the %s cannot be read: %s", what,
                  strerror(status));
        return status;
    }

    if (!df_zeros(pad, size)) {
        df_report(check->reporter, "the bytes after the %s, from %" PRIu64 " to %" PRIu64
                  ", are not zeros", what, offset, end);
        check->damaged = true;
    }

    return 0;
}

/* Check the strip of the entry of the cursor: its key, its CRC and all its
 * blocks, that are decoded. */
static int df_check_strip(df_check_t *check, const mdb_datafile_cursor_t *cursor)
{
    mdb_datafile_strip_t strip = {0};
    mdb_datafile_key_t key = cursor->key;

    int status = mdb_datafile_strip_read(cursor, &check->buf, &check->buf_size, &strip);
    if ((status != 0) && (status != EBADMSG)) {
        df_report(check->reporter, "the strip of %" PRIu32 ":%" PRIu64 " at %" PRIu64
                  " cannot be read: %s", key.metric, key.id, cursor->offset, strerror(status));
        return status;
    }

    if (status == EBADMSG) {
        df_report(check->reporter, "the strip of %" PRIu32 ":%" PRIu64 " at %" PRIu64 " with %"
                  PRIu64 " bytes is damaged", key.metric, key.id, cursor->offset, cursor->size);
        check->damaged = true;
        return 0;
    }

    /* The key that the strip has: the one after the strip before */
    mdb_datafile_key_t strip_key = {0};
    if (!check->gap &&
        ((df_key_decode(check->buf, (size_t)cursor->size, check->prev_key, &strip_key) == 0) ||
         (mdb_datafile_key_cmp(strip_key, key) != 0))) {
        df_report(check->reporter, "the strip at %" PRIu64 " does not have the key of the "
                  "directory, %" PRIu32 ":%" PRIu64, cursor->offset, key.metric, key.id);
        check->damaged = true;
    }

    mdb_datafile_blocks_t blocks;
    mdb_datafile_strip_blocks(&strip, &blocks);

    uint64_t num = 0;
    uint64_t first = 0;
    uint64_t last = 0;
    while (true) {
        mdb_block_view_t block;
        status = mdb_datafile_blocks_next(&blocks, &block);
        if (status == ENOENT)
            break;

        if (status == 0)
            status = mdb_block_view_decode(&block, check->times, check->values);

        if (status != 0) {
            df_report(check->reporter, "the block %" PRIu64 " of the strip of %" PRIu32 ":%"
                      PRIu64 " is not valid", num, key.metric, key.id);
            check->damaged = true;
            return 0;
        }

        if (num == 0)
            first = block.time;
        last = block.time + block.span;
        num++;
        check->points += block.num;
    }

    if (num == 0) {
        df_report(check->reporter, "the strip of %" PRIu32 ":%" PRIu64 " has no blocks",
                  key.metric, key.id);
        check->damaged = true;
        return 0;
    }

    check->blocks += num;
    if (first < check->time_min)
        check->time_min = first;
    if (last > check->time_max)
        check->time_max = last;

    if (check->present_num == check->present_alloc) {
        size_t alloc = check->present_alloc == 0 ? 256 : check->present_alloc * 2;
        df_present_t *present = realloc(check->present, alloc * sizeof(*present));
        if (present == NULL)
            return ENOMEM;
        check->present = present;
        check->present_alloc = alloc;
    }
    check->present[check->present_num].id = key.id;
    check->present[check->present_num].last = last;
    check->present_num++;

    return 0;
}

/* Check the directory and, with it, all the strips. */
static int df_check_strips(df_check_t *check)
{
    mdb_datafile_t *df = check->df;
    const mdb_datafile_info_t *info = &df->info;
    mdb_datafile_cursor_t *cursor = malloc(sizeof(*cursor));
    if (cursor == NULL)
        return ENOMEM;

    mdb_datafile_cursor_init(cursor, df);

    int status = 0;
    check->strips_end = DF_STRIPS_OFFSET;

    for (uint64_t page = 0; (status == 0) && (page < info->dir_pages); page++) {
        status = df_cursor_load(cursor, page);
        if (status == EBADMSG) {
            df_report(check->reporter, "the page %" PRIu64 " of the directory is damaged", page);
            check->damaged = true;
            check->gap = true;
            status = 0;
            continue;
        }

        if (status != 0) {
            df_report(check->reporter, "the page %" PRIu64 " of the directory cannot be read: %s",
                      page, strerror(status));
            break;
        }

        /* Its strips are after the ones of the page before */
        if (!check->gap && (cursor->offset != check->strips_end)) {
            df_report(check->reporter, "the strips of the page %" PRIu64 " of the directory "
                      "start at %" PRIu64 " and the ones before them end at %" PRIu64, page,
                      cursor->offset, check->strips_end);
            check->damaged = true;
        }

        while (status == 0) {
            if (mdb_datafile_key_cmp(cursor->key, check->prev_key) <= 0) {
                df_report(check->reporter, "the key %" PRIu32 ":%" PRIu64 " of the page %" PRIu64
                          " of the directory is not after the one before it", cursor->key.metric,
                          cursor->key.id, page);
                check->damaged = true;
            }

            status = df_check_strip(check, cursor);
            if (status != 0)
                break;

            check->prev_key = cursor->key;
            check->strips_end = cursor->offset + cursor->size;
            check->strips++;
            check->gap = false;

            if (cursor->entry == cursor->entries)
                break;

            status = df_cursor_step(cursor);
            if (status == EBADMSG) {
                df_report(check->reporter, "the entry %" PRIu32 " of the page %" PRIu64
                          " of the directory is not valid", cursor->entry, page);
                check->damaged = true;
                check->gap = true;
                status = 0;
                break;
            }
        }

        /* After its entries the page has zeros */
        if ((status == 0) && cursor->valid &&
            !df_zeros(cursor->data + cursor->pos, DATAFILE_PAGE - cursor->pos)) {
            df_report(check->reporter, "the page %" PRIu64 " of the directory has bytes after "
                      "its entries", page);
            check->damaged = true;
        }
    }

    free(cursor);

    return status;
}

/* Check the present series: they are the strips that were read. */
static int df_check_present(df_check_t *check)
{
    mdb_datafile_t *df = check->df;
    const mdb_datafile_info_t *info = &df->info;

    uint8_t *buf = NULL;
    int status = df_present_read(df, &buf, check->reporter);
    if (status == EBADMSG) {
        check->damaged = true;
        return 0;
    }
    if (status != 0)
        return status;

    /* there is no list if no strip could be read */
    if (check->present_num > 0)
        qsort(check->present, check->present_num, sizeof(*check->present), df_present_cmp);

    size_t size = (size_t)info->present_size;
    size_t pos = 0;
    uint64_t id = 0;
    uint64_t num = 0;

    while (pos < size) {
        uint64_t last = 0;
        size_t bytes = df_present_decode(df, buf + pos, size - pos, id, &id, &last);
        if (bytes == 0) {
            df_report(check->reporter, "the present series are not valid after the first %"
                      PRIu64, num);
            check->damaged = true;
            break;
        }
        pos += bytes;

        if ((num < check->present_num) &&
            ((check->present[num].id != id) || (check->present[num].last != last))) {
            df_report(check->reporter, "the present series %" PRIu64 " is the %" PRIu64
                      " with its last point at %" PRIu64 ", and the strips have the %" PRIu64
                      " with it at %" PRIu64, num, id, last, check->present[num].id,
                      check->present[num].last);
            check->damaged = true;
            break;
        }
        num++;
    }

    if ((pos == size) && (num != check->present_num)) {
        df_report(check->reporter, "there are %" PRIu64 " present series and %zu strips", num,
                  check->present_num);
        check->damaged = true;
    }

    /* An ID has one strip */
    for (size_t i = 1; i < check->present_num; i++) {
        if (check->present[i].id == check->present[i - 1].id) {
            df_report(check->reporter, "the series %" PRIu64 " has two strips",
                      check->present[i].id);
            check->damaged = true;
            break;
        }
    }

    free(buf);

    return 0;
}

static int df_check_file(df_check_t *check)
{
    mdb_datafile_t *df = check->df;
    const mdb_datafile_info_t *info = &df->info;
    df_reporter_t *reporter = check->reporter;

    int status = df_check_strips(check);
    if (status != 0)
        return status;

    /* What the footer says about the strips */
    if ((check->strips != info->strips) || (check->blocks != info->blocks) ||
        (check->points != info->points)) {
        df_report(reporter, "the file has %" PRIu64 " strips, %" PRIu64 " blocks and %" PRIu64
                  " points, and the footer says %" PRIu64 ", %" PRIu64 " and %" PRIu64,
                  check->strips, check->blocks, check->points, info->strips, info->blocks,
                  info->points);
        check->damaged = true;
    }

    if (!check->damaged) {
        if ((check->time_min != info->time_min) || (check->time_max != info->time_max)) {
            df_report(reporter, "the points are from %" PRIu64 " to %" PRIu64 ", and the footer "
                      "says from %" PRIu64 " to %" PRIu64, check->time_min, check->time_max,
                      info->time_min, info->time_max);
            check->damaged = true;
        }

        if (mdb_datafile_key_cmp(check->prev_key, info->last_key) != 0) {
            df_report(reporter, "the last key is %" PRIu32 ":%" PRIu64 ", and the footer says %"
                      PRIu32 ":%" PRIu64, check->prev_key.metric, check->prev_key.id,
                      info->last_key.metric, info->last_key.id);
            check->damaged = true;
        }
    }

    /* The bytes that have no CRC: the ones between the sections */
    if (!check->damaged) {
        status = df_check_zeros(check, check->strips_end, info->dir_offset, "strips");
        if (status != 0)
            return status;
    }

    status = df_check_zeros(check, info->keys_offset + info->dir_pages * DF_KEY_SIZE,
                            info->present_offset, "first keys");
    if (status == 0)
        status = df_check_zeros(check, info->present_offset + info->present_size,
                                info->size - DATAFILE_PAGE, "present series");
    if (status != 0)
        return status;

    return df_check_present(check);
}

int mdb_datafile_check(mdb_io_t *io, const char *path, const uint8_t *uuid,
                       mdb_datafile_report_t report, void *ctx)
{
    if ((io == NULL) || (path == NULL))
        return EINVAL;

    df_reporter_t reporter = {.report = report, .ctx = ctx};
    df_check_t check = {.reporter = &reporter, .time_min = UINT64_MAX};

    int status = df_open(io, path, uuid, &reporter, &check.df);
    if (status != 0)
        return status;

    check.times = malloc(MDB_BLOCK_MAX_POINTS * sizeof(*check.times));
    check.values = malloc(MDB_BLOCK_MAX_POINTS * sizeof(*check.values));
    if ((check.times == NULL) || (check.values == NULL))
        status = ENOMEM;

    if (status == 0)
        status = df_check_file(&check);

    if ((status == 0) && check.damaged)
        status = EBADMSG;

    free(check.buf);
    free(check.times);
    free(check.values);
    free(check.present);
    mdb_datafile_close(check.df);

    return status;
}
