/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libutils/config.h"
#include "libmdb/mdb.h"

/* The options of the database in a configuration file: the programs that
 * have a database, the agent and the server, read them with the same
 * function, in the block that every one of them has for it:
 *
 *   storage memory|disk         where the points are stored (see mdb_storage_t)
 *   path <directory>            the directory of the storage in disk
 *   memory-points <number>      points per series kept in memory, 1 or more
 *   memory-duration <duration>  time of every series kept in memory
 *   wal-sync <duration>         time between two synchronizations of the WAL
 *   wal-size <size>             bytes of the WAL that start a flush
 *   flush-interval <duration>   time between two flushes to the data files
 *   query-max-read <size>       bytes of the data files that a query can read
 *   retention-time <duration>   time that the points are kept in disk
 *   retention-size <size>       bytes that the directory can have
 *   min-free-space <size>       bytes that its file system has to have free
 *   future-tolerance <duration> how far after the clock a point can be
 *   merge-io-limit <size>       bytes that a merge reads every second
 *   max-series <number>         series that the database can have
 *   max-label-length <number>   bytes of a name and of a value of a label
 *   lookback <duration>         default lookback of the queries
 *   query-timeout <duration>    maximum time of the evaluation of a query
 *   index metric|global         the reverse index (see mdb_index_type_t)
 *
 * A duration is a number of seconds or a duration with its units (5m, 30s).
 *
 * Without storage the points are stored in disk if the block has a path,
 * and only in memory if it does not: "storage disk" needs a path, and with
 * "storage memory" the path is not used.
 *
 * Read the options of the block ci in config, that is given to mdb_config
 * before mdb_init. An option that is not in the block is not changed: with
 * all the fields of config set to 0 it has the defaults. Returns 0, or -1 if
 * an option is unknown or not valid: the error is logged with its file and
 * its line. */
int mdb_config_block(const config_item_t *ci, mdb_config_t *config);

/* Free the memory of the options, and set all of them to their defaults. */
void mdb_config_reset(mdb_config_t *config);
