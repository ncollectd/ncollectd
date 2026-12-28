/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libmdb/fileset.h"
#include "libmdb/io.h"
#include "libmdb/manifest.h"

/* The merge of data files: several files of a partition are written as one,
 * with the same points. A series has then one strip, and not one in every
 * file, and its small blocks are joined in bigger ones, that need less
 * bytes.
 *
 * It is done in one pass, without sorting points and without other files:
 * every file is sorted by key, so all of them are read one strip after
 * another, and the strips of the smallest key are the ones that are
 * written. In memory there is a buffer for every file and the series that
 * is written.
 *
 * The strips of a series are taken in the order of the files, that is the
 * one of their sequences, the order in which they were written:
 *
 * - A block that has enough points is copied as it is.
 * - The small ones that are of the same type of value are decoded and
 *   encoded together.
 * - If a block starts before the end of the one before it, when points
 *   were sent again or after a jump of the clock, all the points of the
 *   series are decoded and sorted by time. With the same time the point of
 *   the last file is the one that is kept, as when they are read.
 *
 * The CRC of every strip is checked. The strips of a series that was
 * removed are not written. The ones of a series that nobody knows are
 * written, and counted: that it is not in the catalog can be damage, and
 * not a removal.
 *
 * The output is written in the directory tmp of the database and it has its
 * names in the directory of the partition when it is durable; it is not of
 * the database until the MANIFEST has it. It has the level that is asked
 * for, the first and the last sequence of all the files, and one file, a
 * chunk, for every chunk_strips strips.
 */

/* Points of a block that is not joined with others, and points of the
 * blocks that the small ones are joined in. */
#define MERGE_BLOCK_SMALL 512
#define MERGE_BLOCK_POINTS 1024

/* Strips of every file that is written. */
#define MERGE_CHUNK_STRIPS (1 << 20)

/* What is done with the strips of a series. */
typedef enum {
    MERGE_SERIES_KEEP,    /* it is a series of the database */
    MERGE_SERIES_REMOVED, /* it was removed: its strips are not written */
    MERGE_SERIES_UNKNOWN, /* nobody knows it: they are written, and counted */
} mdb_merge_series_t;

typedef mdb_merge_series_t (*mdb_merge_series_cb_t)(void *ctx, uint64_t id);

typedef struct {
    mdb_io_t *io;
    const char *dir;      /* the directory of the database */
    const uint8_t *uuid;  /* its uuid */
    uint8_t level;        /* of the files that are written */
    uint64_t now;         /* milliseconds: when they are created */
    size_t chunk_strips;  /* 0 for MERGE_CHUNK_STRIPS */
    size_t block_small;   /* 0 for MERGE_BLOCK_SMALL */
    size_t block_points;  /* 0 for MERGE_BLOCK_POINTS */
    mdb_merge_series_cb_t series; /* NULL: all the series are kept */
    void *ctx;
    uint64_t io_limit;    /* bytes that are read and written every second, 0
                             for no limit */
    const bool *stop;     /* if it is not NULL, and it is set (it is read
                             with an atomic operation), the merge is left */
} mdb_merge_params_t;

/* What a merge did. */
typedef struct {
    mdb_manifest_data_t *files; /* the ones that it wrote, for the MANIFEST */
    size_t files_num;
    uint64_t bytes_in;
    uint64_t bytes_out;
    uint64_t strips_in;
    uint64_t strips_out;
    uint64_t blocks_in;
    uint64_t blocks_out;
    uint64_t blocks_copied; /* the ones that were not decoded */
    uint64_t points_in;
    uint64_t points_out;    /* less, if there were points with the same time */
    uint64_t sorted;        /* series whose points had to be sorted by time */
    uint64_t removed;       /* strips of removed series, that were not written */
    uint64_t unknown;       /* strips of series that nobody knows */
    size_t damaged;         /* with EBADMSG, the file that is damaged */
} mdb_merge_result_t;

/* Merge the num files, that are of the same partition and sorted like in a
 * set of files (see fileset.h). result has what was done; its files are
 * freed with mdb_merge_result_reset. If all the series were removed no file is
 * written.
 * Returns 0, or an errno: nothing is left then in the directories. EBADMSG
 * if a file is damaged (result->damaged says which one), ECANCELED if it
 * was stopped, EINVAL if the arguments are not valid, ENOMEM, or an error
 * of the file system. */
int mdb_merge_files(const mdb_merge_params_t *params, mdb_fileset_file_t *const *files, size_t num,
                    mdb_merge_result_t *result);

void mdb_merge_result_reset(mdb_merge_result_t *result);
