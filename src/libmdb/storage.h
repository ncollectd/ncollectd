/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libmdb/strpool.h"
#include "libmdb/mdb.h"

#include "inmemory.h"

/* Number of points per metric kept in memory by default: some 5 minutes
 * with a point every 5 seconds. */
#define STORAGE_MEMORY_DEFAULT_LENGTH 64

typedef struct {
    inmemory_entry_t *entry;
} storage_id_t;

typedef enum {
    STORAGE_TYPE_MEMORY,
    STORAGE_TYPE_DISK
} storage_type_t;

typedef struct {
    strpool_t *strpool;
    storage_type_t type;
    inmemory_t mem;
} storage_t;

int storage_init(storage_t *storage, strpool_t *strpool);

void storage_destroy(storage_t *storage);

void storage_id_destroy(storage_t *storage, storage_id_t *sid);

int storage_id_init(storage_t *storage, storage_id_t *sid, uint64_t interval);

int storage_insert(storage_t *storage, storage_id_t *sid,
                   uint64_t time, uint64_t interval, mdb_value_t value);

/* The last point before the range is the base of some consolidation functions
 * when it is less old than lookback at the start of the range, 0 for no limit.
 * Returns 0, or the reason why the series could not be read: ERANGE if there
 * is no range (the range, the step and the interval of the series are 0),
 * ENOMEM if there is no memory, ENOTSUP if the type of the storage cannot be
 * read and EINVAL if the arguments are not valid. */
int storage_fetch(storage_t *storage, mql_cf_e cf, double cfarg, storage_id_t *sid, double *v,
                  uint64_t step, uint64_t time, uint64_t range, uint64_t lookback);

/* valid is a bitmap of num bits (can be NULL) with the values that have a result.
 * deadline is a time of mql_clock_ms, or 0 to not have one: if it passes
 * ETIMEDOUT is returned. */
int storage_fetch_range(storage_t *storage, mql_cf_e cf, double cfarg, storage_id_t *sid,
                        double *v, uint8_t *valid, size_t num,
                        uint64_t step, uint64_t start, uint64_t range, uint64_t lookback,
                        uint64_t deadline);

