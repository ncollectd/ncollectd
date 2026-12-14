// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2025 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "log.h"
#include "libutils/common.h"
#include "libutils/htable.h"
#include "libmdb/strpool.h"

struct strpool_s {
    htable_t table;
};

static int strpool_find_cmp(const void *a, const void *b)
{
    return strcmp((const char *)a, ((const strpool_ref_t *)b)->str);
}

static int strpool_cmp(const void *a, const void *b)
{
    return strcmp(((const strpool_ref_t *)a)->str, ((const strpool_ref_t *)b)->str);
}

static void htable_strpool_free(void *strpool_ref, __attribute__((unused)) void *data)
{
    strpool_ref_t *ref = strpool_ref;

    if (ref == NULL)
        return;

    if (ref->count > 0)
        return;

    free(ref);   
}

strpool_t *strpool_alloc(size_t size)
{
    strpool_t *strpool = calloc(1, sizeof(*strpool));
    if (strpool == NULL) {
        ERROR("malloc failed.");
        return NULL;
    }

    htable_init(&strpool->table, size);

    return strpool;
}

void strpool_free(strpool_t *strpool)
{
    htable_destroy(&strpool->table, htablehtable__strpool_free, NULL);
    free(strpool);
}

strpool_ref_t *strpool_ref(strpool_t *strpool, const char *str)
{
    htable_hash_t hash = htable_hash(str, HTABLE_HASH_INIT);

    strpool_ref_t *ref = htable_find(&strpool->table, hash, str, strpool_find_cmp);
    if (ref != NULL) {
        ref->count++;
        return ref;
    }

    size_t len = strlen(str);

    ref = malloc(sizeof(strpool_ref_t) + len + 1);
    if (ref == NULL) {
        ERROR("malloc failed.");
        return NULL;
    }

    ref->count = 1;
    memcpy(ref->str, str, len + 1);

    int status = htable_add(&strpool->table, hash, ref, strpool_cmp);
    if (status != 0) {
        free(ref);
        return NULL;
    }

    return ref;
}

void strpool_unref(__attribute__((unused)) strpool_t *strpool, strpool_ref_t *ref)
{
    if (ref == NULL)
        return;

    ref->count--;
#if 0
    if (ref->count > 0)
        return;

    strpool_ref_t *str_ref = htable_remove(&strpool->table, hash, str, strpool_cmp);
    if (str_ref == NULL)
        return;

    free(ref);
#endif
}
