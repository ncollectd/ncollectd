/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2025 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

/* Pool of strings: every string is stored once, with the number of
 * references that it has, and it is freed with its last reference.
 *
 * The pool has its own lock: it can be used from several threads, that can
 * have different locks of the database. A reference is valid until it is
 * released with mdb_strpool_unref, and its string and its hash do not change. */

typedef struct strpool_s mdb_strpool_t;

typedef struct {
    uint32_t count;
    uint32_t hash; /* the hash of the string, with its bits well mixed */
    uint32_t len;
    char str[];
} mdb_strpool_ref_t;

/* size is the number of strings that are expected, the pool grows. */
mdb_strpool_t *mdb_strpool_alloc(size_t size);

/* Free the pool with all its strings, also the ones that have references. */
void mdb_strpool_free(mdb_strpool_t *strpool);

/* A reference of the string, that is added to the pool if it is not there. */
mdb_strpool_ref_t *mdb_strpool_ref(mdb_strpool_t *strpool, const char *str);

/* A reference of the string only if it is in the pool: NULL if not. */
mdb_strpool_ref_t *mdb_strpool_find(mdb_strpool_t *strpool, const char *str);

/* One reference more of a string of the pool. */
mdb_strpool_ref_t *mdb_strpool_dup(mdb_strpool_t *strpool, mdb_strpool_ref_t *ref);

/* Release a reference: the string is freed with the last one. */
void mdb_strpool_unref(mdb_strpool_t *strpool, mdb_strpool_ref_t *ref);

/* Number of strings of the pool. */
size_t mdb_strpool_size(mdb_strpool_t *strpool);

static inline char *mdb_strpool_uncast(mdb_strpool_ref_t *ref)
{
    return ref->str;
}

static inline mdb_strpool_ref_t *mdb_strpool_cast(char *str)
{
    return (mdb_strpool_ref_t *)(void *)(str - offsetof(mdb_strpool_ref_t, str));
}

/* The name and the value of a label in the pool. */
typedef struct {
    mdb_strpool_ref_t *name;
    mdb_strpool_ref_t *value;
} mdb_strpool_pair_t;
