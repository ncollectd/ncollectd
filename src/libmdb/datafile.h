/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libmdb/block.h"
#include "libmdb/io.h"

/* A data file: the points of many series in a partition, the time that a
 * directory of the database has, as a day. It is written once, from its
 * first byte to the last one, and it never changes. The three levels of
 * files, the flush of the memory (0) and the merges (1 and 2), have the
 * same format.
 *
 * A series is its ID, an integer of 64 bits that is not 0, and the number of
 * its metric, an integer of 32 bits that is not 0 and only sorts the series.
 * Both of them are the key of the series: the keys are compared by the
 * number of the metric and then by the ID, so the series of a metric are
 * together in the file.
 *
 * The points of a series are a strip: its blocks, one after another. A key
 * has one strip in a file at most, and an ID one key.
 *
 * All the integers of fixed size are little endian. "uvarint" is an unsigned
 * integer of variable length (LEB128, see varint.h). A CRC is the CRC-32C of
 * crc32c.h. A page has 4096 bytes: all the sections start in a page, and
 * the bytes after a section until the next page are 0. The fields that are
 * reserved are 0 and are not read.
 *
 *   header            1 page
 *   strips            sorted by key
 *   directory         pages with the key and the size of every strip
 *   first keys        the first key of every page of the directory
 *   present series    the ID and the last time of every series of the file
 *   footer            1 page, the last one
 *
 * The header:
 *
 *      0   8  "NCMDBDF1"
 *      8   4  version of the format: 1
 *     12   4  CRC of the bytes 16..4095
 *     16  16  uuid of the database
 *     32   8  first sequence
 *     40   8  last sequence
 *     48   1  level
 *     49   1  reserved
 *     50   2  chunk
 *     52   4  resolution in milliseconds: 0 for the points as they came
 *     56   8  start of the partition, in milliseconds
 *     64   8  duration of the partition, in milliseconds
 *     72   8  time when the file was created, in milliseconds
 *
 * A strip:
 *
 *     uvarint  number of the metric - the one of the strip before (0 for the
 *              first strip)
 *     uvarint  ID - the one of the strip before, if both are of the same
 *              metric; if not, the ID
 *     uvarint  interval of the series when the strip was written, in
 *              milliseconds
 *     uvarint  size of the blocks in bytes
 *     blocks   sorted by time
 *     4        CRC of: the number of the metric in 4 bytes, the ID in 8
 *              bytes, the interval in 8 bytes, and the blocks
 *
 * The directory says where a strip is and its key, so the first two fields
 * are only read when the strips are read one after another. The CRC has the
 * key: a strip that is read in the place of another one is not valid.
 *
 * A block of a strip, with the fields of mdb_block_t in less bytes:
 *
 *     1        type of the values (mdb_value_type_t) in the 4 low bits, and
 *              their encoding (mdb_codec_value_t) in the 4 high ones
 *     uvarint  number of points, from 1 to 4096
 *     uvarint  time of the first point - the start of the partition in the
 *              first block of the strip, and - the time of the last point of
 *              the block before in the other ones
 *     uvarint  time of the last point - time of the first one
 *     uvarint  bytes of the times
 *     uvarint  bytes of the values
 *     bytes    the times and the values, as in mdb_block_t.data
 *
 * All the points of a block are in the partition of the file, and in a
 * strip the time grows from a block to the next one.
 *
 * A page of the directory:
 *
 *      0   4  CRC of the bytes 4..4095
 *      4   2  number of entries
 *      6   2  reserved
 *      8   8  offset in the file of the first strip of the page
 *     16      the entries, one after another, and zeros until the end
 *
 * with an entry for every strip, in the order of the strips:
 *
 *     uvarint  number of the metric - the one of the entry before, that is
 *              0 for the first entry of the page
 *     uvarint  ID - the one of the entry before, if both are of the same
 *              metric; if not, the ID
 *     uvarint  size of the strip in bytes
 *
 * The first entry of a page has all its key, so a page is read without the
 * other ones. The offset of a strip is the one of the first strip of the
 * page and the sizes of the ones before it. A page has all the entries that
 * fit in it.
 *
 * The first keys: for every page of the directory, in order, the number of
 * the metric of its first entry in 4 bytes and the ID in 8 bytes. With them
 * in memory the page of a key is known without reading the file.
 *
 * The present series: for every strip of the file, sorted by ID,
 *
 *     uvarint  ID - the ID before (0 for the first one)
 *     uvarint  last time of the file - time of the last point of the series
 *
 * It says, without reading the directory nor the strips, which series have
 * points in the file and when the last one was.
 *
 * The footer:
 *
 *      0   8  "NCMDBFT1"
 *      8   4  version of the format: 1
 *     12   4  CRC of the bytes 16..4095
 *     16   8  first sequence
 *     24   8  last sequence
 *     32   1  level
 *     33   1  flags: bit 0, it is the last chunk
 *     34   2  chunk
 *     36   4  number of the metric of the first key
 *     40   8  ID of the first key
 *     48   4  number of the metric of the last key
 *     52   4  reserved
 *     56   8  ID of the last key
 *     64   8  start of the partition, in milliseconds
 *     72   8  time of the first point of the file, in milliseconds
 *     80   8  time of the last point of the file, in milliseconds
 *     88   8  number of strips
 *     96   8  number of blocks
 *    104   8  number of points
 *    112   8  offset of the first strip: 4096
 *    120   8  offset of the directory
 *    128   8  number of pages of the directory
 *    136   8  offset of the first keys
 *    144   4  CRC of the first keys, 12 bytes per page
 *    148   4  reserved
 *    152   8  offset of the present series
 *    160   8  size of the present series in bytes
 *    168   4  CRC of the present series
 *    172   4  resolution in milliseconds
 *
 * All the functions return 0, or an errno. For the ones that read:
 *
 *   EBADMSG  the file is damaged, or it is of another database
 *   ENOTSUP  the file has a version or a resolution that is not known
 *
 * and the ones of the file system, as EIO.
 */

#define DATAFILE_PAGE 4096
#define DATAFILE_VERSION 1
#define DATAFILE_UUID_SIZE 16
#define DATAFILE_LEVELS 3

/* The key of a series in a file. */
typedef struct {
    uint32_t metric;
    uint64_t id;
} mdb_datafile_key_t;

static inline int mdb_datafile_key_cmp(mdb_datafile_key_t a, mdb_datafile_key_t b)
{
    if (a.metric != b.metric)
        return a.metric < b.metric ? -1 : 1;

    if (a.id != b.id)
        return a.id < b.id ? -1 : 1;

    return 0;
}

/* What is known when the file is created: its header. */
typedef struct {
    uint8_t uuid[DATAFILE_UUID_SIZE]; /* of the database */
    uint64_t seq_min;                 /* sequences of the flushes that it has */
    uint64_t seq_max;
    uint8_t level;                    /* 0 a flush, 1 and 2 the merges */
    uint16_t chunk;                   /* of the files of its flush or merge */
    uint32_t resolution;              /* 0: the points as they came */
    uint64_t partition_start;         /* milliseconds */
    uint64_t partition_duration;      /* milliseconds */
    uint64_t created;                 /* milliseconds */
} mdb_datafile_params_t;

/* What is known when the file is finished: its footer, and its size. */
typedef struct {
    mdb_datafile_params_t params;
    bool last_chunk;
    mdb_datafile_key_t first_key;
    mdb_datafile_key_t last_key;
    uint64_t time_min; /* time of the first point, milliseconds */
    uint64_t time_max; /* time of the last point */
    uint64_t strips;
    uint64_t blocks;
    uint64_t points;
    uint64_t dir_offset;
    uint64_t dir_pages;
    uint64_t keys_offset;
    uint64_t present_offset;
    uint64_t present_size;
    uint64_t size;       /* of the file in bytes */
    uint32_t footer_crc; /* the CRC of the footer, that is in the MANIFEST */
    uint64_t duplicates; /* points that were not written (see
                            mdb_datafile_writer_block): only when it is written */
} mdb_datafile_info_t;

/* Writing a file
 *
 * The file is written with another name, tmp_path, and it has its name when
 * it is complete and durable (see io.h). The strips are given sorted by key,
 * and every one with its blocks sorted by time.
 *
 * After an error the writer does nothing: all the calls return that error,
 * and mdb_datafile_writer_finish removes the file.
 */
typedef struct datafile_writer_s mdb_datafile_writer_t;

/* Create the file. Returns EINVAL if the parameters are not valid: a level
 * or a resolution that are not known, sequences that are not in order or a
 * partition without time. */
int mdb_datafile_writer_open(mdb_io_t *io, const char *tmp_path,
                             const mdb_datafile_params_t *params, mdb_datafile_writer_t **writer);

/* Start the strip of a series: the strip before it, if there is one, is
 * finished. Returns EINVAL if the key is not greater than the one of the
 * strip before, or if that strip has no blocks. */
int mdb_datafile_writer_strip(mdb_datafile_writer_t *writer, uint32_t metric, uint64_t id,
                              uint64_t interval);

/* Add a block to the strip. All its points have to be in the partition of
 * the file, and after the ones of the block before: EINVAL if not.
 * If its first point has the time of the last one of the block before, that
 * point of the block before is not written: the last point that came is the
 * one that is kept. */
int mdb_datafile_writer_block(mdb_datafile_writer_t *writer, const mdb_block_view_t *block);

/* Write the end of the file and make it durable; then, if path is not NULL,
 * rename it to path: the caller synchronizes the directory of path. The
 * writer is always freed. If it fails the file is removed. info can be NULL.
 * Returns EINVAL if the file has no strips, or if an ID is in two of them. */
int mdb_datafile_writer_finish(mdb_datafile_writer_t *writer, bool last_chunk, const char *path,
                               mdb_datafile_info_t *info);

/* Free the writer and remove its file. */
void mdb_datafile_writer_abort(mdb_datafile_writer_t *writer);

/* Reading a file
 *
 * A file that is open does not change and has no state: it can be read by
 * several threads, every one with its cursor.
 */
typedef struct datafile_s mdb_datafile_t;

/* Open the file: its footer, its header and its first keys are read and
 * checked. uuid is the one of the database, or NULL to open a file of any
 * of them. */
int mdb_datafile_open(mdb_io_t *io, const char *path, const uint8_t *uuid, mdb_datafile_t **file);

void mdb_datafile_close(mdb_datafile_t *file);

const mdb_datafile_info_t *mdb_datafile_info(const mdb_datafile_t *file);

/* Read all the directory in memory: the cursors do not read it from the
 * file after this. It is not called with other threads using the file. A
 * page that is damaged does not make it fail: it is an error for the cursors
 * that need it. */
int mdb_datafile_load_directory(mdb_datafile_t *file);

/* A place in the directory of a file: the entry of a strip. */
typedef struct {
    const mdb_datafile_t *file;
    bool valid;      /* it is in an entry: the fields after this one */
    mdb_datafile_key_t key;
    uint64_t offset; /* of the strip in the file */
    uint64_t size;   /* of the strip in bytes */
    /* the page of the entry */
    uint64_t page;
    const uint8_t *data;
    uint32_t entries;
    uint32_t entry;
    uint32_t pos;
    uint64_t next_offset;
    uint8_t buf[DATAFILE_PAGE];
} mdb_datafile_cursor_t;

void mdb_datafile_cursor_init(mdb_datafile_cursor_t *cursor, const mdb_datafile_t *file);

/* Go to the first entry of the file. */
int mdb_datafile_cursor_first(mdb_datafile_cursor_t *cursor);

/* Go to the next entry: ENOENT if there are no more. */
int mdb_datafile_cursor_next(mdb_datafile_cursor_t *cursor);

/* Go to the first entry with a key that is not less than this one: ENOENT if
 * there is none. Keys that grow are found without reading again the page of
 * the cursor. */
int mdb_datafile_cursor_seek(mdb_datafile_cursor_t *cursor, uint32_t metric, uint64_t id);

/* Go to the entry of the key: ENOENT if the file does not have it. */
int mdb_datafile_cursor_find(mdb_datafile_cursor_t *cursor, uint32_t metric, uint64_t id);

/* A strip that was read. */
typedef struct {
    mdb_datafile_key_t key;
    uint64_t interval; /* of the series when it was written, milliseconds */
    const uint8_t *blocks;
    size_t blocks_size;
    uint64_t partition_start;
    uint64_t partition_end;
} mdb_datafile_strip_t;

/* Check the size bytes of the strip of a key, that were read from the file,
 * and find its blocks, that are in those bytes. */
int mdb_datafile_strip_parse(const mdb_datafile_t *file, mdb_datafile_key_t key,
                             const uint8_t *data, size_t size, mdb_datafile_strip_t *strip);

/* Read the strip of the entry of the cursor in buf, that has buf_size bytes
 * and grows if they are not enough: it is freed by the caller. */
int mdb_datafile_strip_read(const mdb_datafile_cursor_t *cursor, uint8_t **buf, size_t *buf_size,
                            mdb_datafile_strip_t *strip);

/* The blocks of a strip, one after another. */
typedef struct {
    const uint8_t *pos;
    const uint8_t *end;
    uint64_t base;
    uint64_t partition_end;
    bool first;
} mdb_datafile_blocks_t;

void mdb_datafile_strip_blocks(const mdb_datafile_strip_t *strip, mdb_datafile_blocks_t *blocks);

/* The next block of the strip: ENOENT if there are no more. Its data is in
 * the bytes of the strip. Only its fields are read: a block that is not of
 * the times of a query is not decoded (see mdb_block_view_decode). */
int mdb_datafile_blocks_next(mdb_datafile_blocks_t *blocks, mdb_block_view_t *block);

/* Read size bytes of the file from an offset, and say what will be done
 * with a part of it (see mdb_io_advise): for who reads the strips one after
 * another with a buffer, as the merge does, and checks every one with
 * mdb_datafile_strip_parse. */
int mdb_datafile_pread(const mdb_datafile_t *file, void *buf, size_t size, uint64_t offset);

int mdb_datafile_advise(const mdb_datafile_t *file, uint64_t offset, uint64_t size,
                        mdb_io_advice_t advice);

/* Call the function with the ID and the time of the last point of every
 * series of the file, sorted by ID. If the function does not return 0 it is
 * not called again, and that is what is returned. */
typedef int (*mdb_datafile_present_t)(void *ctx, uint64_t id, uint64_t last_time);

int mdb_datafile_present(const mdb_datafile_t *file, mdb_datafile_present_t present, void *ctx);

/* Check all the file: every byte of it is read and has to be the one that
 * was written. report is called with every thing that is wrong, with a
 * limit; it can be NULL. Returns 0 if the file is right. */
typedef void (*mdb_datafile_report_t)(void *ctx, const char *message);

int mdb_datafile_check(mdb_io_t *io, const char *path, const uint8_t *uuid,
                       mdb_datafile_report_t report, void *ctx);
