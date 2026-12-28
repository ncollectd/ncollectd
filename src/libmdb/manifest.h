/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libmdb/io.h"

/* The MANIFEST of a database: the list of its files that are valid. A file
 * that is not in it does not exist. It is a text, to read it with cat, that
 * is written whole every time that it changes, with another name, and
 * renamed (see io.h): the rename is the moment of the change.
 *
 *     ncmdb 1
 *     uuid 6f1c2a90-5b7e-4d11-9a3c-0e8d4f2b7a15
 *     created 1798000000000
 *     partition 86400000
 *     next_seq 00000089
 *     id_reserve 15073280
 *     wal 00000088
 *     catalog 00000007 13689912
 *     data 20261222 2 00000039 00000081 0000 4698120331 9a41c07e
 *     data 20261223 0 00000087 00000087 0000 80063571 6b20d9f4
 *     crc32c 5d1c9a02
 *
 * The lines are in this order, every one ends with a new line and their
 * fields have one space between them:
 *
 *   ncmdb       version of the format: 1
 *   uuid        of the database
 *   created     when the database was created, in milliseconds
 *   partition   duration of a partition in milliseconds: days
 *   next_seq    sequence of the next flush
 *   id_reserve  the first ID that a series can have after a start
 *   wal         the first segment of the WAL that has to be replayed
 *   catalog     number of the catalog, and the bytes that were synchronized
 *               in its two copies
 *   data        a data file: the day of its partition (YYYYMMDD in UTC), its
 *               level, its first and its last sequence, its chunk, its size
 *               in bytes and the CRC of its footer. They are sorted by
 *               partition, sequences and chunk.
 *   crc32c      of all the lines before this one
 *
 * The sequences, the first segment of the WAL, the number of the catalog and
 * the chunk are the numbers of the names of the files, and they are written
 * as they are in them: hexadecimal, with their zeros (see io.h). The CRCs
 * are hexadecimal too, and the other numbers decimal.
 *
 * The functions return 0, or an errno:
 *
 *   EBADMSG  it is not a MANIFEST, or it is damaged
 *   ENOTSUP  it is of a version that is not known
 */

#define MANIFEST_VERSION 1
#define MANIFEST_UUID_SIZE 16
#define MANIFEST_NAME "MANIFEST"
#define MANIFEST_DAY 86400000ULL

/* A data file. */
typedef struct {
    uint32_t partition; /* the day of its partition, as the number YYYYMMDD */
    uint8_t level;
    uint64_t seq_min;
    uint64_t seq_max;
    uint16_t chunk;
    uint64_t size;
    uint32_t footer_crc;
} mdb_manifest_data_t;

typedef struct {
    uint8_t uuid[MANIFEST_UUID_SIZE];
    uint64_t created;
    uint64_t partition;
    uint64_t next_seq;
    uint64_t id_reserve;
    uint64_t wal;
    uint64_t catalog;
    uint64_t catalog_size;
    size_t data_num;
    size_t data_alloc;
    mdb_manifest_data_t *data;
} mdb_manifest_t;

/* Free the list of files, and set all to 0. */
void mdb_manifest_reset(mdb_manifest_t *manifest);

/* A copy of a MANIFEST: dst is one that was reset, or that was never used
 * and has all its bytes 0. */
int mdb_manifest_copy(mdb_manifest_t *dst, const mdb_manifest_t *src);

/* Add a file to the list, in its place. Returns EEXIST if a file with its
 * partition, its level, its sequences and its chunk is in it. */
int mdb_manifest_data_add(mdb_manifest_t *manifest, const mdb_manifest_data_t *data);

/* Take a file out of the list: the one with this partition, level, sequences
 * and chunk. Returns ENOENT if it is not in it. */
int mdb_manifest_data_remove(mdb_manifest_t *manifest, const mdb_manifest_data_t *data);

/* The text of a MANIFEST, that is freed by the caller. Returns EINVAL if it
 * has something that cannot be written: a partition that is not days, or a
 * day that does not exist. */
int mdb_manifest_encode(const mdb_manifest_t *manifest, char **text, size_t *size);

/* Read the text of a MANIFEST: manifest is one that was reset or never
 * used. */
int mdb_manifest_decode(const char *text, size_t size, mdb_manifest_t *manifest);

/* Read the MANIFEST of the database of the directory dir. Returns ENOENT if
 * it has none. */
int mdb_manifest_read(mdb_io_t *io, const char *dir, mdb_manifest_t *manifest);

/* Write the MANIFEST of the database, with the steps that make it durable:
 * it is written in the directory tmp of the database, synchronized and
 * renamed, and the directory of the database is synchronized. When it
 * returns 0 the new one is durable; if not the database has the old one or
 * the new one, both whole. */
int mdb_manifest_write(mdb_io_t *io, const char *dir, const mdb_manifest_t *manifest);

/* The same, and named says if the file had its name when it failed: it is
 * the MANIFEST of the directory, but it is not known if it is durable. If
 * the power is cut the directory can have it, or the one before. */
int mdb_manifest_write_named(mdb_io_t *io, const char *dir, const mdb_manifest_t *manifest,
                             bool *named);

/* The day of the partition where a time is, as the number YYYYMMDD in UTC,
 * and the time when the partition of a day starts, in milliseconds: 0 if
 * the number is not a day. */
uint32_t mdb_manifest_partition_day(uint64_t time);

uint64_t mdb_manifest_partition_start(uint32_t day);

/* The path of a data file of the database of dir, in buf:
 * dir/data/20261222/L2-00000039-00000081-0000.dat. Returns ENAMETOOLONG
 * if it does not fit. */
int mdb_manifest_data_path(const char *dir, const mdb_manifest_data_t *data, char *buf,
                           size_t buf_size);

/* The uuid as it is written, in buf, that has 37 bytes. */
void mdb_manifest_uuid_str(const uint8_t *uuid, char *buf);
