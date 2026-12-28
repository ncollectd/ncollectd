/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libmdb/catalog.h"
#include "libmdb/io.h"
#include "libmdb/manifest.h"

/* The directory of a database in disk:
 *
 *   LOCK       the lock of the process that has the database open
 *   MANIFEST   the list of its files that are valid (see manifest.h)
 *   catalog/   its series and its families, in two copies (see catalog.h)
 *   wal/       what was inserted and is not in the data files yet
 *   data/      a directory per partition with its data files (see datafile.h)
 *   tmp/       the files that are being written
 *   corrupt/   the files with damage, that are not read
 *
 * A file that is not in the MANIFEST does not exist: it is deleted when the
 * database is opened, as all that is in tmp. Without a MANIFEST that is
 * valid the database is not opened, and nothing is deleted. The same if the
 * segment of the WAL that the MANIFEST has is not there: that MANIFEST is
 * not the one of these files, for example an old one that was restored.
 *
 * The functions return 0, or an errno:
 *
 *   EWOULDBLOCK  another process has the database open
 *   ENOTEMPTY    the directory has data and no MANIFEST: it is not a new
 *                database
 *   EBADMSG      the MANIFEST or both copies of the catalog are damaged
 *   ESTALE       the first segment of the WAL of the MANIFEST is not there
 *   ENOTSUP      they are of a version that is not known
 *
 * and the ones of the file system. A database that is open can be used by
 * several threads.
 */

/* The IDs that are reserved every time: no series has an ID that is not
 * less than the reserve of a MANIFEST that is durable, so after a start no
 * ID is used again. */
#define MDB_BASE_ID_RESERVE 65536

typedef struct mdb_base_s mdb_base_t;

/* What was found when the database was opened. */
typedef struct {
    bool created;               /* it is a new database */
    uint64_t removed;           /* files that were deleted: not in the MANIFEST */
    uint64_t wal;               /* the first segment of the WAL: the one to replay
                                   from */
    mdb_catalog_load_t catalog; /* see catalog.h: if rewrite is set the catalog
                                   has to be written again before a record is
                                   added to it */
} mdb_base_open_t;

/* Open the database of the directory path, that is created if it does not
 * exist or it is empty: only its last name is created. The records of its
 * catalog are given to the functions of the loader (see catalog.h). now is
 * the time, in milliseconds, and uuid the one of a new database: at random
 * if it is NULL. open can be NULL. */
int mdb_base_open(mdb_io_t *io, const char *path, uint64_t now, const uint8_t *uuid,
                  const mdb_catalog_loader_t *loader, void *ctx, mdb_base_t **base,
                  mdb_base_open_t *open);

/* Close the database and release its lock. The records of the catalog that
 * are in memory are written, and nothing is synchronized: what is not, is
 * not durable (see mdb_base_sync). */
void mdb_base_close(mdb_base_t *base);

/* The directory of the database, and its uuid, that has
 * MANIFEST_UUID_SIZE bytes. */
const char *mdb_base_path(const mdb_base_t *base);

const uint8_t *mdb_base_uuid(const mdb_base_t *base);

/* The catalog of the database, to add records to it. It changes when the
 * catalog is written again: it is not kept. */
mdb_catalog_t *mdb_base_catalog(mdb_base_t *base);

/* A copy of the MANIFEST that the database has: it is reset by the caller. */
int mdb_base_manifest(mdb_base_t *base, mdb_manifest_t *manifest);

/* The first ID that cannot be given to a series: the reserve of the last
 * MANIFEST that was written, or of the one that was read. After the
 * database is opened no ID can be given until mdb_base_reserve. */
uint64_t mdb_base_id_limit(mdb_base_t *base);

/* Reserve IDs: write a MANIFEST with a reserve of MDB_BASE_ID_RESERVE IDs
 * after next_id, the first one that is not used. The catalog is
 * synchronized before. limit is the new one of mdb_base_id_limit. */
int mdb_base_reserve(mdb_base_t *base, uint64_t next_id, uint64_t *limit);

/* Make durable what was added to the catalog: synchronize it, and write a
 * MANIFEST with its size if it has changed. */
int mdb_base_sync(mdb_base_t *base);

/* The sequence of the next flush. */
uint64_t mdb_base_next_seq(mdb_base_t *base);

/* What a flush publishes: a MANIFEST with add_num data files more, that
 * are in their directories and are durable, with wal as its first segment
 * of the WAL and, if seq is not 0, with seq + 1 as the next sequence. The
 * catalog is synchronized before: all the series of the files are in it.
 * The flush is done when it returns 0.
 * If it fails, unknown says if the MANIFEST had its name when it did: the
 * database goes on with the one before, but if the power is cut the
 * directory can have the new one. The files and the segment of the WAL
 * that it has are not deleted then, and its sequence is not used again:
 * mdb_base_next_seq returns another one. */
int mdb_base_flush(mdb_base_t *base, const mdb_manifest_data_t *add, size_t add_num, uint64_t wal,
                   uint64_t seq, bool *unknown);

/* What a merge and the retention publish: a MANIFEST without remove_num
 * data files of the one that the database has, and with add_num more, that
 * are in their directories and are durable. Returns ENOENT if the database
 * does not have one of the files that are removed: nothing is written.
 * unknown is the one of mdb_base_flush: the files that are removed and the
 * ones that are added are not deleted then. */
int mdb_base_replace(mdb_base_t *base, const mdb_manifest_data_t *remove, size_t remove_num,
                     const mdb_manifest_data_t *add, size_t add_num, bool *unknown);

/* A data file of the MANIFEST is damaged, or it is not there: it is moved
 * to the directory corrupt, if it exists, and a MANIFEST without it is
 * written. */
int mdb_base_set_aside(mdb_base_t *base, const mdb_manifest_data_t *data);

/* Write the catalog again: a new one, with the next number, is created
 * and returned, to add to it all the records that are alive. When they are
 * added mdb_base_rewrite_end makes it the catalog of the database, with a
 * new MANIFEST, and deletes the old one; with commit false, or if it fails,
 * the new one is deleted and the database has the old one. No record is
 * added to the old one between both calls. */
int mdb_base_rewrite_begin(mdb_base_t *base, mdb_catalog_t **catalog);

int mdb_base_rewrite_end(mdb_base_t *base, mdb_catalog_t *catalog, bool commit);
