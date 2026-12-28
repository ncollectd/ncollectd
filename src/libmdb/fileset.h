/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libmdb/datafile.h"
#include "libmdb/manifest.h"

/* The data files of a database that the queries read.
 *
 * A set of files does not change: the flush that adds a file makes a new
 * set with it, and a query reads with the set that the database had when
 * it took it, also if the database has another one before it ends. A set
 * and a file are freed when nobody has them: who has a reference to a set
 * has its files.
 *
 * The files of a set are sorted by their partition and, in it, by their
 * sequences and by their chunk: the order in which their points were
 * written. Two files can have points of the same series with the same
 * time, when the database was restarted or when a point was replaced: the
 * one of the file that is after in the set is the one that is read. */
typedef struct {
    mdb_datafile_t *file;
    mdb_manifest_data_t data; /* what the MANIFEST has of it */
    uint64_t start;           /* of its partition, in milliseconds */
    uint64_t end;             /* the first time that is not of it */
    uint32_t refs;            /* sets that have it, and who opened it */
    mdb_io_t *io;
    bool doomed;          /* it is not of the database: it is deleted when
                             nobody has it (atomic) */
    char path[];
} mdb_fileset_file_t;

typedef struct {
    uint32_t refs;
    size_t num;
    uint64_t bytes; /* of all its files */
    mdb_fileset_file_t *files[];
} mdb_fileset_t;

/* Open the file of the directory of a database that its MANIFEST has, with
 * a reference: with directory all its directory is read in memory. Returns
 * 0, ENOENT if there is no file, EBADMSG if it is damaged or it is not the
 * one of the MANIFEST, ENOTSUP if it is of a version that is not known, or
 * another error of the file system. */
int mdb_fileset_file_open(mdb_io_t *io, const char *dir, const uint8_t *uuid,
                          const mdb_manifest_data_t *data, bool directory,
                          mdb_fileset_file_t **file);

void mdb_fileset_file_unref(mdb_fileset_file_t *file);

/* The file is not of the database anymore, the MANIFEST does not have it:
 * it is deleted when the last one that has it releases it, a set or a query
 * that reads with a set that has it. If the program ends before, the next
 * start deletes it. */
void mdb_fileset_file_doom(mdb_fileset_file_t *file);

/* A new set, with a reference, that has the files of another one (can be
 * NULL) and num more: a reference to every one of them is taken. NULL if
 * there is no memory. */
mdb_fileset_t *mdb_fileset_create(const mdb_fileset_t *set, mdb_fileset_file_t *const *files,
                                  size_t num);

/* A new set, with a reference, that has the files of another one without
 * the remove_num ones of remove, the ones of the MANIFEST with their
 * partition, level, sequences and chunk, and with add_num more. The files
 * that are left out are doomed if doom is set. NULL if there is no
 * memory: nothing is doomed then. */
mdb_fileset_t *mdb_fileset_replace(const mdb_fileset_t *set, const mdb_manifest_data_t *remove,
                                   size_t remove_num, mdb_fileset_file_t *const *add,
                                   size_t add_num, bool doom);

void mdb_fileset_ref(mdb_fileset_t *set);

void mdb_fileset_unref(mdb_fileset_t *set);

/* The points of a series that were read from the files, sorted by time and
 * with only one point for every time, and what reading them cost. It is
 * used for several series, one after another: its memory is used again. It
 * starts with all its fields set to 0, and it is freed with
 * mdb_fileset_read_destroy. */
typedef struct {
    size_t num;
    uint64_t *times;
    double *values;
    uint64_t interval; /* of the series in the newest strip that was read */
    uint64_t bytes;    /* of the strips that were read */
    uint64_t strips;
    uint64_t damaged;  /* strips that were not read because they are damaged */
    /* the memory that it works with */
    size_t alloc;
    size_t strip_num;
    size_t strip_alloc;
    uint64_t *strip_times;
    double *strip_values;
    size_t buf_size;
    uint8_t *buf;
    mdb_datafile_cursor_t cursor;
} mdb_fileset_read_t;

/* Read the points of a series that a query needs to calculate its windows
 * (see mdb_memory_windows): the ones with a time after from and not after to,
 * and the last point that is not after from, if there is one that is less
 * than lookback old at from (0 for no limit). Only points with a time that
 * is before limit are read: the other ones are in memory.
 * The points can have others before them, that the query does not need:
 * the blocks are not cut.
 * A strip that is damaged is not read, and it is counted: the points of
 * the other ones are returned.
 * Returns 0, EFBIG if the strips to read have more than max_bytes,
 * ETIMEDOUT if the deadline (see mql_clock_ms, 0 for none) passes, ENOMEM,
 * or an error of the file system. */
int mdb_fileset_read(const mdb_fileset_t *set, uint32_t metric, uint64_t id, uint64_t from,
                     uint64_t to, uint64_t limit, uint64_t lookback, uint64_t max_bytes,
                     uint64_t deadline, mdb_fileset_read_t *read);

/* The interval of a series in the newest strip of it that the files have,
 * 0 if they have none. */
int mdb_fileset_interval(const mdb_fileset_t *set, uint32_t metric, uint64_t id,
                         mdb_fileset_read_t *read, uint64_t *interval);

void mdb_fileset_read_destroy(mdb_fileset_read_t *read);
