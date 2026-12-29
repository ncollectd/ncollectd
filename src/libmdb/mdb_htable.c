// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/common.h"
#include "libmdb/strpool.h"
#include "libmdb/mdb_htable.h"

/* The table has open addressing with linear probing: the entry of a key is
 * in the first free slot from the one of its hash. A slot is free if its
 * key is NULL. To find a key the pointers of the slots are compared, the
 * strings and their hashes are not read.
 *
 * The table grows when more than MDB_HTABLE_LOAD_MAX of the slots are used,
 * to have MDB_HTABLE_LOAD_MIN of them used. */
#define MDB_HTABLE_SIZE_MIN 4
#define MDB_HTABLE_LOAD_MAX_NUM 4
#define MDB_HTABLE_LOAD_MAX_DEN 5
#define MDB_HTABLE_LOAD_MIN_NUM 3
#define MDB_HTABLE_LOAD_MIN_DEN 5

static inline uint8_t *mdb_htable_slot(const mdb_htable_t *ht, uint32_t pos)
{
    return ht->tbl + (size_t)pos * ht->entry_size;
}

static inline mdb_strpool_ref_t *mdb_htable_slot_key(const mdb_htable_t *ht, uint32_t pos)
{
    return *(mdb_strpool_ref_t **)(void *)mdb_htable_slot(ht, pos);
}

/* The slot of a hash: its high bits select it, without a division. The hash
 * of the pool of strings has its bits well mixed, with a hash that has not
 * the entries of strings that are similar, as "cpu1" and "cpu2", would be
 * together in long runs of slots. */
static inline uint32_t mdb_htable_home(const mdb_htable_t *ht, uint32_t hash)
{
    return (uint32_t)(((uint64_t)hash * ht->size) >> 32);
}

static inline uint32_t mdb_htable_after(const mdb_htable_t *ht, uint32_t pos)
{
    pos++;
    return (pos == ht->size) ? 0 : pos;
}

int mdb_htable_init(mdb_htable_t *ht, size_t entry_size)
{
    if ((ht == NULL) || (entry_size < sizeof(mdb_strpool_ref_t *)) ||
        (entry_size % sizeof(mdb_strpool_ref_t *) != 0) || (entry_size > UINT16_MAX))
        return EINVAL;

    ht->size = 0;
    ht->used = 0;
    ht->entry_size = entry_size;
    ht->tbl = NULL;

    return 0;
}

void mdb_htable_destroy(mdb_htable_t *ht)
{
    if (ht == NULL)
        return;

    sfree(&ht->tbl);
    ht->size = 0;
    ht->used = 0;
}

/* The slot of a key, or the free slot where it would be: the table must
 * have slots, and there is always a free one. */
static inline uint8_t *mdb_htable_probe(const mdb_htable_t *ht, const mdb_strpool_ref_t *key)
{
    uint32_t pos = mdb_htable_home(ht, key->hash);
    while (true) {
        mdb_strpool_ref_t *slot_key = mdb_htable_slot_key(ht, pos);
        if ((slot_key == key) || (slot_key == NULL))
            return mdb_htable_slot(ht, pos);
        pos = mdb_htable_after(ht, pos);
    }
}

void *mdb_htable_find(const mdb_htable_t *ht, const mdb_strpool_ref_t *key)
{
    if ((ht->size == 0) || (key == NULL))
        return NULL;

    uint8_t *slot = mdb_htable_probe(ht, key);
    return (*(mdb_strpool_ref_t **)(void *)slot == key) ? slot : NULL;
}

/* The free slot for a key that is not in the table. */
static uint8_t *mdb_htable_free_slot(const mdb_htable_t *ht, uint32_t hash)
{
    uint32_t pos = mdb_htable_home(ht, hash);
    while (mdb_htable_slot_key(ht, pos) != NULL)
        pos = mdb_htable_after(ht, pos);
    return mdb_htable_slot(ht, pos);
}

static int mdb_htable_resize(mdb_htable_t *ht, uint64_t size)
{
    if (size > UINT32_MAX)
        return ENOMEM;

    mdb_htable_t nht = *ht;
    nht.size = (uint32_t)size;
    nht.tbl = calloc(size, ht->entry_size);
    if (nht.tbl == NULL)
        return ENOMEM;

    for (uint32_t pos = 0; pos < ht->size; pos++) {
        mdb_strpool_ref_t *key = mdb_htable_slot_key(ht, pos);
        if (key != NULL)
            memcpy(mdb_htable_free_slot(&nht, key->hash), mdb_htable_slot(ht, pos),
                   ht->entry_size);
    }

    free(ht->tbl);
    *ht = nht;

    return 0;
}

void *mdb_htable_insert(mdb_htable_t *ht, mdb_strpool_ref_t *key, bool *created)
{
    if (created != NULL)
        *created = false;

    if ((key == NULL) || (ht->entry_size == 0))
        return NULL;

    /* the slot of the key, or the free slot for it if the table does not grow */
    uint8_t *entry = NULL;
    if (ht->size > 0) {
        entry = mdb_htable_probe(ht, key);
        if (*(mdb_strpool_ref_t **)(void *)entry == key)
            return entry;
    }

    uint64_t used = (uint64_t)ht->used + 1;
    if (used * MDB_HTABLE_LOAD_MAX_DEN > (uint64_t)ht->size * MDB_HTABLE_LOAD_MAX_NUM) {
        uint64_t size = used * MDB_HTABLE_LOAD_MIN_DEN / MDB_HTABLE_LOAD_MIN_NUM + 1;
        if (size < MDB_HTABLE_SIZE_MIN)
            size = MDB_HTABLE_SIZE_MIN;
        if (mdb_htable_resize(ht, size) != 0)
            return NULL;
        entry = mdb_htable_free_slot(ht, key->hash);
    }

    /* the free slots are filled with zeros */
    *(mdb_strpool_ref_t **)(void *)entry = key;
    ht->used++;

    if (created != NULL)
        *created = true;

    return entry;
}

bool mdb_htable_remove(mdb_htable_t *ht, const mdb_strpool_ref_t *key)
{
    uint8_t *entry = mdb_htable_find(ht, key);
    if (entry == NULL)
        return false;

    /* The entries after the one that is removed, until the first free slot,
     * are moved back if they are not between their slot and the hole: the
     * search of a key stops in the first free slot. */
    uint32_t hole = (uint32_t)((size_t)(entry - ht->tbl) / ht->entry_size);
    uint32_t pos = hole;
    while (true) {
        pos = mdb_htable_after(ht, pos);
        mdb_strpool_ref_t *slot_key = mdb_htable_slot_key(ht, pos);
        if (slot_key == NULL)
            break;

        uint32_t home = mdb_htable_home(ht, slot_key->hash);
        bool between = (hole <= pos) ? ((hole < home) && (home <= pos))
                                     : ((hole < home) || (home <= pos));
        if (between)
            continue;

        memcpy(mdb_htable_slot(ht, hole), mdb_htable_slot(ht, pos), ht->entry_size);
        hole = pos;
    }

    memset(mdb_htable_slot(ht, hole), 0, ht->entry_size);
    ht->used--;

    return true;
}

void *mdb_htable_next(const mdb_htable_t *ht, uint32_t *iter)
{
    while (*iter < ht->size) {
        uint32_t pos = (*iter)++;
        if (mdb_htable_slot_key(ht, pos) != NULL)
            return mdb_htable_slot(ht, pos);
    }

    return NULL;
}
