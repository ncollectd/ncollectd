/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libmdb/io.h"

/* The catalog of a database: its series, with their names and their labels,
 * and its families. It is what is read to build the indexes in memory when
 * the database starts.
 *
 * It is a file where blocks of records are added at its end, and it has a
 * second copy with the same bytes: catalog/00000007-0.cat and
 * catalog/00000007-1.cat for the catalog number 7. Every block is added to
 * both of them.
 *
 * All the integers of fixed size are little endian. "uvarint" is an unsigned
 * integer of variable length (LEB128), and a string is a uvarint with its
 * size in bytes and its bytes, without an end. A CRC is the CRC-32C of
 * crc32c.h.
 *
 * The header:
 *
 *      0   8  "NCMDBCT1"
 *      8   4  version of the format: 1
 *     12   4  CRC of the bytes 16..39
 *     16  16  uuid of the database
 *     32   8  number of the catalog, that is in its name
 *
 * A block:
 *
 *      0   4  "NCBK"
 *      4   1  flags: bit 0, the records are compressed with lz4
 *      5   3  reserved
 *      8   4  size of the records
 *     12   4  size of the records in the file
 *     16   4  CRC of the bytes 0..15 and of the records in the file
 *     20      the records, one after another
 *
 * A record starts with a byte with its type:
 *
 *     1  metric   uvarint number, string name
 *     2  series   uvarint ID, uvarint number of its metric, uvarint time when
 *                 it was created in milliseconds, uvarint number of labels
 *                 and, for every one, string name and string value
 *     3  removal  uvarint ID
 *     4  family   string name, byte type (metric_type_t), string unit,
 *                 string help
 *     5  states   uvarint ID of a series that is a state set, uvarint
 *                 number of the bit of the first state, from 0 to 63,
 *                 uvarint time when they were added in milliseconds,
 *                 uvarint number of states, from 1 to 64, and for every one
 *                 string name
 *
 * The record of a metric is before the ones of its series, and the one of a
 * series before its removal and before its states. The last record of a
 * family is the one that is valid.
 *
 * The states of a series have the bits of the mask that is the value of its
 * points (see MDB_VALUE_TYPE_STATE_SET), in their order: the first record of
 * the states of a series has the bit 0, and every one after it starts in
 * the bit after the last one of the record before.
 *
 * The MANIFEST has the number of the catalog and how many of its bytes were
 * synchronized in both copies. After those bytes a block can be cut or
 * missing, if the power was cut: the catalog ends in the last block that is
 * valid in both copies, and what was after it is added again from the WAL.
 * Before them a block that is not valid is damage: it is read from the other
 * copy, that has the same bytes in the same place. If it is not valid in any
 * of them the next block is looked for, and its records are lost. After any
 * damage the catalog has to be written again, with another number. The
 * second copy is only read where the first one is not valid: damage that
 * only it has is not seen until then.
 *
 * The functions return 0, or an errno:
 *
 *   EBADMSG  both copies of the catalog are damaged, or are of another
 *            database
 *   ENOTSUP  the catalog is of a version that is not known
 *
 * A catalog can be used by several threads.
 */

#define CATALOG_VERSION 1
#define CATALOG_UUID_SIZE 16
#define CATALOG_HEADER_SIZE 40
#define CATALOG_COPIES 2

/* The biggest record: a series with more bytes of labels is not added. */
#define CATALOG_RECORD_MAX (1024 * 1024)

/* The states of a state set: the bits of a mask of 64. */
#define CATALOG_STATES_MAX 64

typedef struct {
    const char *name;
    const char *value;
} mdb_catalog_label_t;

/* The functions that are called with every record of a catalog that is
 * read, in their order. The strings are only valid in the call. If one of
 * them does not return 0 the catalog is not read anymore, and that is what
 * mdb_catalog_open returns. The ones that are NULL are not called. */
typedef struct {
    int (*metric)(void *ctx, uint32_t number, const char *name);
    int (*series)(void *ctx, uint64_t id, uint32_t metric, uint64_t created,
                  const mdb_catalog_label_t *labels, size_t labels_num);
    int (*removal)(void *ctx, uint64_t id);
    int (*family)(void *ctx, const char *name, uint8_t type, const char *unit, const char *help);
    /* the name of every state is the name of a label, that has no value */
    int (*states)(void *ctx, uint64_t id, uint32_t first, uint64_t time,
                  const mdb_catalog_label_t *states, size_t states_num);
} mdb_catalog_loader_t;

/* What was found when a catalog was read. */
typedef struct {
    uint64_t size;     /* bytes of the catalog: the same ones in both copies */
    uint64_t blocks;
    uint64_t records;
    uint64_t repaired; /* blocks that were not valid in one copy */
    uint64_t lost;     /* bytes that were not valid in any copy */
    uint64_t cut;      /* bytes after the last valid block, that were removed */
    bool rewrite;      /* it had damage: it has to be written again */
} mdb_catalog_load_t;

typedef struct catalog_s mdb_catalog_t;

/* Create the catalog of a number in the directory dir of the database, with
 * its two copies, that are durable when it returns 0: the catalog is not
 * of the database until the MANIFEST has it. If it exists it is emptied. */
int mdb_catalog_create(mdb_io_t *io, const char *dir, const uint8_t *uuid, uint64_t number,
                       mdb_catalog_t **catalog);

/* Open a catalog and read all its records. synced is the number of bytes
 * that the MANIFEST has for it. load can be NULL. */
int mdb_catalog_open(mdb_io_t *io, const char *dir, const uint8_t *uuid, uint64_t number,
                     uint64_t synced, const mdb_catalog_loader_t *loader, void *ctx,
                     mdb_catalog_t **catalog, mdb_catalog_load_t *load);

void mdb_catalog_close(mdb_catalog_t *catalog);

uint64_t mdb_catalog_number(const mdb_catalog_t *catalog);

/* Add a record. It is in memory until there are enough of them for a block,
 * or until mdb_catalog_write: they return what writing them returns. EINVAL if
 * the record is not valid or it is too big. */
int mdb_catalog_add_metric(mdb_catalog_t *catalog, uint32_t number, const char *name);

int mdb_catalog_add_series(mdb_catalog_t *catalog, uint64_t id, uint32_t metric, uint64_t created,
                           const mdb_catalog_label_t *labels, size_t labels_num);

int mdb_catalog_add_removal(mdb_catalog_t *catalog, uint64_t id);

/* The states of a state set: num of them from the bit first, that were
 * added at time. */
int mdb_catalog_add_states(mdb_catalog_t *catalog, uint64_t id, uint32_t first, uint64_t time,
                           const char *const *names, size_t num);

/* unit and help can be NULL. */
int mdb_catalog_add_family(mdb_catalog_t *catalog, const char *name, uint8_t type, const char *unit,
                           const char *help);

/* Write the records that are in memory in a block of both copies. After an
 * error of a file the catalog is not written anymore: all returns EIO until
 * it is written again with another number. */
int mdb_catalog_write(mdb_catalog_t *catalog);

/* Write the records and make durable both copies. size is the number of
 * bytes that are durable: the one for the MANIFEST. */
int mdb_catalog_sync(mdb_catalog_t *catalog, uint64_t *size);

/* The catalog is not written anymore, after an error of a file: it has to
 * be written again with another number. */
bool mdb_catalog_failed(mdb_catalog_t *catalog);

/* Read all the records of the file of one copy of a catalog, without the
 * other one and without changing it: to check it and to dump it. uuid, that
 * has CATALOG_UUID_SIZE bytes, and number are the ones of its header; they
 * can be NULL. load has what was found: lost is the number of bytes that are
 * not of a valid block, also at its end, and rewrite is set if there are
 * some. Returns EBADMSG if the file has not the header of a catalog. */
int mdb_catalog_read_file(mdb_io_t *io, const char *path, const mdb_catalog_loader_t *loader,
                          void *ctx, uint8_t *uuid, uint64_t *number, mdb_catalog_load_t *load);

/* Delete the two copies of a catalog and make it durable: the ones that do
 * not exist are not an error. */
int mdb_catalog_remove(mdb_io_t *io, const char *dir, uint64_t number);

/* The path of a copy of a catalog, in buf. Returns ENAMETOOLONG if it does
 * not fit. */
int mdb_catalog_path(const char *dir, uint64_t number, unsigned int copy, char *buf,
                     size_t buf_size);

/* The number and the copy of a catalog from the name of its file: false if
 * it is not the name of one. */
bool mdb_catalog_parse_name(const char *name, uint64_t *number, unsigned int *copy);
