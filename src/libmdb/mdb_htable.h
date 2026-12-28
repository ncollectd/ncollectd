/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libmdb/strpool.h"

/* Hash table of the indexes of the database. It comes from libutils/htable,
 * changed for tables with many entries that are small:
 *
 * - The key is a string of the pool of strings. There is only one reference
 *   per string, so the keys are compared with their pointers and the hash
 *   is the one that the pool keeps: the strings are not read.
 * - The entries are stored in the table, not allocated one by one. An entry
 *   is a struct, with the size that is given to the table, whose first
 *   member is the key:
 *
 *       typedef struct {
 *           mdb_strpool_ref_t *key;
 *           ...
 *       } entry_t;
 *
 *   The table moves the entries when it grows and when an entry is removed:
 *   a pointer to an entry is valid until the next insert or remove in the
 *   table, and an entry cannot have pointers to itself.
 * - An entry can be removed.
 * - The table is not allocated until the first insert, and it is fuller.
 *
 * The table does not take references of the keys and it does not know what
 * the entries have: the caller releases them before a remove or a destroy. */

typedef struct {
    uint32_t size;       /* number of slots */
    uint32_t used;       /* number of entries */
    uint32_t entry_size;
    uint8_t *tbl;
} mdb_htable_t;

/* The size of the entry must be a multiple of the size of a pointer. */
int mdb_htable_init(mdb_htable_t *ht, size_t entry_size);

/* Free the table. The entries must be released before. */
void mdb_htable_destroy(mdb_htable_t *ht);

void *mdb_htable_find(const mdb_htable_t *ht, const mdb_strpool_ref_t *key);

/* Returns the entry of the key. If there is no entry a new one is added,
 * filled with zeros but the key, and created is set.
 * Returns NULL if there is no memory. */
void *mdb_htable_insert(mdb_htable_t *ht, mdb_strpool_ref_t *key, bool *created);

/* Returns false if there is no entry with the key. */
bool mdb_htable_remove(mdb_htable_t *ht, const mdb_strpool_ref_t *key);

/* Walk the entries: iter must start with zero. Returns NULL at the end.
 * There cannot be inserts during the walk. The entry that the walk returned
 * last can be removed if iter is decremented after it: another entry can be
 * in its slot. All the entries that are left are returned then, and some of
 * them, that were returned before, can be returned again. */
void *mdb_htable_next(const mdb_htable_t *ht, uint32_t *iter);

static inline uint32_t mdb_htable_used(const mdb_htable_t *ht)
{
    return ht->used;
}

/* Memory allocated by the table. */
static inline size_t mdb_htable_memory(const mdb_htable_t *ht)
{
    return (size_t)ht->size * ht->entry_size;
}
