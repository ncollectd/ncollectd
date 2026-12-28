/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The retention of a database in disk: which of its partitions are deleted.
 * It only decides: it does not read nor write anything.
 *
 * Whole partitions are deleted, the oldest one first, never some points of
 * one. There are three reasons, and any of them is enough:
 *
 *   time   only the keep most recent partitions that have data are kept.
 *          Dates are not subtracted: the clock is the one that stamps the
 *          points, and with a clock that is years ahead a few hours would
 *          delete all the history. A database that was stopped keeps what
 *          it has until the new days push it out.
 *   size   the bytes of the directory of the database, with its WAL and its
 *          catalog, are not more than max_bytes.
 *   free   the file system has min_free bytes that can be written.
 *
 * The partition of now is never deleted, and the ones that start after now
 * plus the tolerance are not counted nor deleted: with a clock that is
 * behind the good ones would look like that.
 *
 * All the times are in milliseconds.
 */

/* A partition that has data files. */
typedef struct {
    uint64_t start;
    uint64_t bytes; /* of its data files */
} mdb_retention_part_t;

typedef struct {
    uint64_t partition;   /* duration of a partition */
    uint64_t now;
    uint64_t tolerance;   /* of the future: see mdb_config_t */
    uint64_t keep;        /* partitions that are kept by time, 0 for all */
    uint64_t max_bytes;   /* of the directory of the database, 0 for no limit */
    uint64_t other_bytes; /* the ones that are not of the data files */
    uint64_t min_free;    /* bytes that the file system has to have free, 0
                             for none */
    uint64_t free_bytes;  /* the ones that it has */
} mdb_retention_params_t;

typedef struct {
    size_t expired;   /* the first partitions, the oldest ones, are deleted */
    size_t by_time;   /* how many of them because of every reason: one that */
    size_t by_size;   /* has several is counted in the first one */
    size_t by_free;
    size_t future;    /* partitions that start after now plus the tolerance */
    uint64_t bytes;   /* of the partitions that are deleted */
    uint64_t floor;   /* a point before this time is of a partition that the
                         retention deleted, or that it would delete: it is
                         not accepted. 0 if there is none. */
    uint64_t oldest;  /* start of the oldest partition that is left, 0 if
                         there is none */
    bool over;        /* what is left has more than max_bytes */
    bool low;         /* and the file system will have less than min_free */
} mdb_retention_plan_t;

/* Number of partitions that a retention of this time keeps: its days and
 * one more, because the day of now is not whole. 0, all of them, if the
 * time is 0. */
uint64_t mdb_retention_keep(uint64_t time, uint64_t partition);

/* Decide what is deleted of the num partitions, that are sorted by their
 * start and are all different. Returns 0, or EINVAL if an argument is not
 * valid. */
int mdb_retention_plan(const mdb_retention_params_t *params, const mdb_retention_part_t *parts,
                       size_t num, mdb_retention_plan_t *plan);
