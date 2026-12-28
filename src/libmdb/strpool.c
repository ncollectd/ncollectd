// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2025 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "log.h"
#include "libutils/common.h"
#include "libmdb/strpool.h"

#include <pthread.h>

/* The strings are in a hash table with open addressing and linear probing:
 * the reference of a string is in the first free slot from the one of its
 * hash. The table grows to the double when more than STRPOOL_LOAD_MAX of
 * its slots are used. */
#define STRPOOL_SIZE_MIN 16
#define STRPOOL_LOAD_MAX_NUM 7
#define STRPOOL_LOAD_MAX_DEN 10

struct strpool_s {
    pthread_mutex_t lock;
    uint32_t size; /* number of slots */
    uint32_t used; /* number of strings */
    mdb_strpool_ref_t **tbl;
};

/* The hash is MurmurHash64A, of Austin Appleby, that is in the public
 * domain, folded to 32 bits. It reads the string in words of 8 bytes and
 * all the bits of the result depend on all the string: the tables that use
 * the hash of the references select the slot with its high bits. */
static uint32_t strpool_hash(const char *str, size_t len)
{
    const uint64_t m = UINT64_C(0xc6a4a7935bd1e995);
    const int r = 47;
    const unsigned char *data = (const unsigned char *)str;
    const unsigned char *end = data + (len & ~(size_t)7);

    uint64_t h = UINT64_C(0x9e3779b97f4a7c15) ^ ((uint64_t)len * m);

    for (; data != end; data += 8) {
        uint64_t k;
        memcpy(&k, data, sizeof(k));
        k *= m;
        k ^= k >> r;
        k *= m;
        h ^= k;
        h *= m;
    }

    size_t tail = len & 7;
    if (tail > 0) {
        uint64_t k = 0;
        for (size_t i = 0; i < tail; i++)
            k |= (uint64_t)data[i] << (8 * i);
        h ^= k;
        h *= m;
    }

    h ^= h >> r;
    h *= m;
    h ^= h >> r;

    return (uint32_t)(h ^ (h >> 32));
}

static inline uint32_t strpool_home(const mdb_strpool_t *strpool, uint32_t hash)
{
    return (uint32_t)(((uint64_t)hash * strpool->size) >> 32);
}

static inline uint32_t strpool_after(const mdb_strpool_t *strpool, uint32_t pos)
{
    pos++;
    return (pos == strpool->size) ? 0 : pos;
}

/* The slot of the string, or the free slot where it would be: there is
 * always a free one. */
static uint32_t strpool_probe(const mdb_strpool_t *strpool, const char *str, size_t len,
                              uint32_t hash)
{
    uint32_t pos = strpool_home(strpool, hash);
    while (true) {
        const mdb_strpool_ref_t *ref = strpool->tbl[pos];
        if (ref == NULL)
            return pos;
        if ((ref->hash == hash) && (ref->len == len) && (memcmp(ref->str, str, len) == 0))
            return pos;
        pos = strpool_after(strpool, pos);
    }
}

static int strpool_resize(mdb_strpool_t *strpool, uint64_t size)
{
    if (size > UINT32_MAX)
        return ENOMEM;

    mdb_strpool_t nstrpool = {.size = (uint32_t)size};
    nstrpool.tbl = calloc(size, sizeof(*nstrpool.tbl));
    if (nstrpool.tbl == NULL)
        return ENOMEM;

    for (uint32_t i = 0; i < strpool->size; i++) {
        mdb_strpool_ref_t *ref = strpool->tbl[i];
        if (ref == NULL)
            continue;
        uint32_t pos = strpool_home(&nstrpool, ref->hash);
        while (nstrpool.tbl[pos] != NULL)
            pos = strpool_after(&nstrpool, pos);
        nstrpool.tbl[pos] = ref;
    }

    free(strpool->tbl);
    strpool->tbl = nstrpool.tbl;
    strpool->size = nstrpool.size;

    return 0;
}

/* Remove a reference of the table. The references after it, until the first
 * free slot, are moved back if they are not between their slot and the hole:
 * the search of a string stops in the first free slot. */
static void strpool_remove(mdb_strpool_t *strpool, const mdb_strpool_ref_t *ref)
{
    uint32_t hole = strpool_home(strpool, ref->hash);
    while (strpool->tbl[hole] != ref) {
        /* a reference that is not of this pool */
        if (strpool->tbl[hole] == NULL)
            return;
        hole = strpool_after(strpool, hole);
    }

    uint32_t pos = hole;
    while (true) {
        pos = strpool_after(strpool, pos);
        mdb_strpool_ref_t *next = strpool->tbl[pos];
        if (next == NULL)
            break;

        uint32_t home = strpool_home(strpool, next->hash);
        bool between = (hole <= pos) ? ((hole < home) && (home <= pos))
                                     : ((hole < home) || (home <= pos));
        if (between)
            continue;

        strpool->tbl[hole] = next;
        hole = pos;
    }

    strpool->tbl[hole] = NULL;
    strpool->used--;
}

mdb_strpool_t *mdb_strpool_alloc(size_t size)
{
    mdb_strpool_t *strpool = calloc(1, sizeof(*strpool));
    if (strpool == NULL) {
        ERROR("calloc failed.");
        return NULL;
    }

    /* the slots for the strings that are expected, without growing */
    uint64_t slots = (uint64_t)size * STRPOOL_LOAD_MAX_DEN / STRPOOL_LOAD_MAX_NUM + 1;
    if (slots < STRPOOL_SIZE_MIN)
        slots = STRPOOL_SIZE_MIN;

    if (strpool_resize(strpool, slots) != 0) {
        ERROR("calloc failed.");
        free(strpool);
        return NULL;
    }

    pthread_mutex_init(&strpool->lock, NULL);

    return strpool;
}

void mdb_strpool_free(mdb_strpool_t *strpool)
{
    if (strpool == NULL)
        return;

    for (uint32_t i = 0; i < strpool->size; i++)
        free(strpool->tbl[i]);

    free(strpool->tbl);
    pthread_mutex_destroy(&strpool->lock);
    free(strpool);
}

mdb_strpool_ref_t *mdb_strpool_ref(mdb_strpool_t *strpool, const char *str)
{
    if ((strpool == NULL) || (str == NULL))
        return NULL;

    size_t len = strlen(str);
    if (len >= UINT32_MAX)
        return NULL;
    uint32_t hash = strpool_hash(str, len);

    pthread_mutex_lock(&strpool->lock);

    uint32_t pos = strpool_probe(strpool, str, len, hash);
    mdb_strpool_ref_t *ref = strpool->tbl[pos];
    if (ref != NULL) {
        if (ref->count == UINT32_MAX)
            ref = NULL;
        else
            ref->count++;
        pthread_mutex_unlock(&strpool->lock);
        return ref;
    }

    /* The table grows before the string is added: if there is no memory
     * the table does not have it. */
    uint64_t used = (uint64_t)strpool->used + 1;
    if (used * STRPOOL_LOAD_MAX_DEN > (uint64_t)strpool->size * STRPOOL_LOAD_MAX_NUM) {
        if (strpool_resize(strpool, (uint64_t)strpool->size * 2) != 0) {
            pthread_mutex_unlock(&strpool->lock);
            ERROR("calloc failed.");
            return NULL;
        }
        pos = strpool_probe(strpool, str, len, hash);
    }

    ref = malloc(sizeof(*ref) + len + 1);
    if (ref == NULL) {
        pthread_mutex_unlock(&strpool->lock);
        ERROR("malloc failed.");
        return NULL;
    }

    ref->count = 1;
    ref->hash = hash;
    ref->len = (uint32_t)len;
    memcpy(ref->str, str, len + 1);

    strpool->tbl[pos] = ref;
    strpool->used++;

    pthread_mutex_unlock(&strpool->lock);

    return ref;
}

mdb_strpool_ref_t *mdb_strpool_find(mdb_strpool_t *strpool, const char *str)
{
    if ((strpool == NULL) || (str == NULL))
        return NULL;

    size_t len = strlen(str);
    uint32_t hash = strpool_hash(str, len);

    pthread_mutex_lock(&strpool->lock);

    mdb_strpool_ref_t *ref = strpool->tbl[strpool_probe(strpool, str, len, hash)];
    if (ref != NULL) {
        if (ref->count == UINT32_MAX)
            ref = NULL;
        else
            ref->count++;
    }

    pthread_mutex_unlock(&strpool->lock);

    return ref;
}

mdb_strpool_ref_t *mdb_strpool_dup(mdb_strpool_t *strpool, mdb_strpool_ref_t *ref)
{
    if ((strpool == NULL) || (ref == NULL))
        return NULL;

    pthread_mutex_lock(&strpool->lock);
    if (ref->count == UINT32_MAX)
        ref = NULL;
    else
        ref->count++;
    pthread_mutex_unlock(&strpool->lock);

    return ref;
}

void mdb_strpool_unref(mdb_strpool_t *strpool, mdb_strpool_ref_t *ref)
{
    if ((strpool == NULL) || (ref == NULL))
        return;

    pthread_mutex_lock(&strpool->lock);

    bool last = (ref->count <= 1);
    if (last)
        strpool_remove(strpool, ref);
    else
        ref->count--;

    pthread_mutex_unlock(&strpool->lock);

    if (last)
        free(ref);
}

size_t mdb_strpool_size(mdb_strpool_t *strpool)
{
    if (strpool == NULL)
        return 0;

    pthread_mutex_lock(&strpool->lock);
    size_t used = strpool->used;
    pthread_mutex_unlock(&strpool->lock);

    return used;
}
