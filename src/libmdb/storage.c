// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/storage.h"
#include "libmdb/inmemory.h"
#include <math.h>
#include <errno.h>

#include "inmemory.h"

int storage_init(storage_t *storage, strpool_t *strpool)
{
    if (storage == NULL)
        return -1;

    storage->strpool = strpool;

    if (storage->mem.length == 0)
        storage->mem.length = STORAGE_MEMORY_DEFAULT_LENGTH;
    storage->type = STORAGE_TYPE_MEMORY;

    return inmemory_init(&storage->mem);
}

void storage_destroy(storage_t *storage)
{
    if (storage == NULL)
        return;

    return;
}

void storage_id_destroy(storage_t *storage, storage_id_t *sid)
{
    if ((storage == NULL) || (sid == NULL))
        return;

    if (storage->type == STORAGE_TYPE_MEMORY) {
        inmemory_entry_free(&storage->mem, sid->entry);
        sid->entry = NULL;
    }
}

int storage_id_init(storage_t *storage, storage_id_t *sid, uint64_t interval)
{
    if ((storage == NULL) || (sid == NULL))
        return 0;

    if (storage->type == STORAGE_TYPE_MEMORY) {
        sid->entry = inmemory_entry_alloc(&storage->mem, interval);
        return 0;
    }

    return 0;
}

int storage_insert(storage_t *storage, storage_id_t *sid,
                   uint64_t time, uint64_t interval, mdb_value_t value)
{
    if ((storage == NULL) || (sid == NULL))
        return -1;

    if (storage->type == STORAGE_TYPE_MEMORY)
        return inmemory_insert(&storage->mem, sid->entry, time, interval, value);

    return 0;
}

int storage_fetch(storage_t *storage, mql_cf_e cf, double cfarg, storage_id_t *sid, double *v,
                  uint64_t step, uint64_t time, uint64_t range, uint64_t lookback)
{
    if ((storage == NULL) || (sid == NULL))
        return EINVAL;

    if (storage->type == STORAGE_TYPE_MEMORY)
        return inmemory_fetch(&storage->mem, cf, cfarg, sid->entry, v, step, time, range,
                              lookback);

    /* a storage that cannot be read does not have series without samples */
    return ENOTSUP;
}

int storage_fetch_range(storage_t *storage, mql_cf_e cf, double cfarg, storage_id_t *sid,
                        double *v, uint8_t *valid, size_t num,
                        uint64_t step, uint64_t start, uint64_t range, uint64_t lookback,
                        uint64_t deadline)
{
    if ((storage == NULL) || (sid == NULL))
        return EINVAL;

    if (storage->type == STORAGE_TYPE_MEMORY)
        return inmemory_fetch_range(&storage->mem, cf, cfarg, sid->entry, num, v, valid,
                                    step, start, range, lookback, deadline);

    /* a storage that cannot be read does not have series without samples */
    return ENOTSUP;
}
