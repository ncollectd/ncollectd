// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/strpool.h"
#include "libmdb/mdb_htable.h"
#include "libtest/testing.h"
#include "libmdb/test/sweep.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define KEYS 5000

typedef struct {
    mdb_strpool_ref_t *key;
    uint64_t value;
} entry_t;

static uint64_t rnd_state = 0x9e3779b97f4a7c15ULL;

static uint64_t rnd(void)
{
    rnd_state ^= rnd_state << 13;
    rnd_state ^= rnd_state >> 7;
    rnd_state ^= rnd_state << 17;
    return rnd_state;
}

/* Number of differences of the table with the keys that it must have. */
static int check(mdb_htable_t *ht, mdb_strpool_ref_t **keys, const bool *present)
{
    int fails = 0;
    uint32_t num = 0;

    for (uint32_t i = 0; i < KEYS; i++) {
        entry_t *entry = mdb_htable_find(ht, keys[i]);
        if (present[i]) {
            num++;
            if ((entry == NULL) || (entry->key != keys[i]) || (entry->value != i))
                fails++;
        } else if (entry != NULL) {
            fails++;
        }
    }

    if (mdb_htable_used(ht) != num)
        fails++;

    /* the walk returns every entry once */
    uint32_t iter = 0;
    uint32_t walked = 0;
    uint64_t sum = 0, expect = 0;
    entry_t *entry = NULL;
    while ((entry = mdb_htable_next(ht, &iter)) != NULL) {
        walked++;
        sum += entry->value;
    }
    for (uint32_t i = 0; i < KEYS; i++) {
        if (present[i])
            expect += i;
    }
    if ((walked != num) || (sum != expect))
        fails++;

    return fails;
}

DEF_TEST(empty)
{
    mdb_strpool_t *strpool = mdb_strpool_alloc(16);
    OK(strpool != NULL);
    mdb_strpool_ref_t *key = mdb_strpool_ref(strpool, "key");
    OK(key != NULL);

    mdb_htable_t ht = {0};
    EXPECT_EQ_INT(EINVAL, mdb_htable_init(&ht, 0));
    EXPECT_EQ_INT(EINVAL, mdb_htable_init(&ht, sizeof(entry_t) + 1));
    EXPECT_EQ_INT(0, mdb_htable_init(&ht, sizeof(entry_t)));

    /* the table has no memory until the first insert */
    EXPECT_EQ_INT(0, (int)mdb_htable_memory(&ht));
    OK(mdb_htable_find(&ht, key) == NULL);
    OK(mdb_htable_find(&ht, NULL) == NULL);
    OK(!mdb_htable_remove(&ht, key));
    uint32_t iter = 0;
    OK(mdb_htable_next(&ht, &iter) == NULL);

    bool created = false;
    entry_t *entry = mdb_htable_insert(&ht, key, &created);
    OK(entry != NULL);
    OK(created);
    OK(entry->key == key);
    EXPECT_EQ_INT(0, (int)entry->value);
    entry->value = 7;

    entry = mdb_htable_insert(&ht, key, &created);
    OK(entry != NULL);
    OK(!created);
    EXPECT_EQ_INT(7, (int)entry->value);
    EXPECT_EQ_INT(1, mdb_htable_used(&ht));

    OK(mdb_htable_remove(&ht, key));
    OK(mdb_htable_find(&ht, key) == NULL);
    EXPECT_EQ_INT(0, mdb_htable_used(&ht));

    mdb_htable_destroy(&ht);
    mdb_strpool_unref(strpool, key);
    mdb_strpool_free(strpool);

    return 0;
}

/* The keys are compared with their pointers: the string of the pool is found
 * and a copy of it is not. */
DEF_TEST(pool)
{
    mdb_strpool_t *strpool = mdb_strpool_alloc(16);
    OK(strpool != NULL);

    mdb_strpool_ref_t *key = mdb_strpool_ref(strpool, "host1");
    OK(key != NULL);

    mdb_htable_t ht = {0};
    EXPECT_EQ_INT(0, mdb_htable_init(&ht, sizeof(entry_t)));
    OK(mdb_htable_insert(&ht, key, NULL) != NULL);

    char name[] = "host1";
    mdb_strpool_ref_t *found = mdb_strpool_find(strpool, name);
    OK(found == key);
    OK(mdb_htable_find(&ht, found) != NULL);
    mdb_strpool_unref(strpool, found);
    OK(mdb_strpool_find(strpool, "host2") == NULL);

    mdb_htable_destroy(&ht);
    mdb_strpool_free(strpool);

    return 0;
}

DEF_TEST(random)
{
    mdb_strpool_t *strpool = mdb_strpool_alloc(1024);
    OK(strpool != NULL);

    mdb_strpool_ref_t **keys = calloc(KEYS, sizeof(*keys));
    bool *present = calloc(KEYS, sizeof(*present));
    OK((keys != NULL) && (present != NULL));

    int fails = 0;
    for (uint32_t i = 0; i < KEYS; i++) {
        char str[32];
        snprintf(str, sizeof(str), "host%u", i);
        keys[i] = mdb_strpool_ref(strpool, str);
        if (keys[i] == NULL)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);

    mdb_htable_t ht = {0};
    EXPECT_EQ_INT(0, mdb_htable_init(&ht, sizeof(entry_t)));

    /* inserts and removes of random keys, with more inserts at the start
     * and more removes at the end: the table grows and it gets empty */
    uint32_t rounds = SWEEP_NUM(6000, 60);
    for (uint32_t round = 0; round < rounds; round++) {
        /* in the sweep the table grows and it gets empty many times */
        uint32_t inserts = ((round % 60) < 30) ? 70 : 30;
        for (uint32_t n = 0; n < 2000; n++) {
            uint32_t i = (uint32_t)(rnd() % KEYS);
            if (rnd() % 100 < inserts) {
                bool created = false;
                entry_t *entry = mdb_htable_insert(&ht, keys[i], &created);
                if ((entry == NULL) || (created == present[i]))
                    fails++;
                else
                    entry->value = i;
                present[i] = true;
            } else {
                if (mdb_htable_remove(&ht, keys[i]) != present[i])
                    fails++;
                present[i] = false;
            }
        }
        fails += check(&ht, keys, present);
    }
    EXPECT_EQ_INT(0, fails);

    /* the table is not more than five thirds of what it needs when it grows */
    for (uint32_t i = 0; i < KEYS; i++) {
        entry_t *entry = mdb_htable_insert(&ht, keys[i], NULL);
        if (entry == NULL)
            fails++;
        else
            entry->value = i;
        present[i] = true;
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(0, check(&ht, keys, present));
    OK(mdb_htable_memory(&ht) <= (size_t)KEYS * 2 * sizeof(entry_t));

    for (uint32_t i = 0; i < KEYS; i++) {
        if (!mdb_htable_remove(&ht, keys[i]))
            fails++;
        present[i] = false;
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(0, check(&ht, keys, present));

    mdb_htable_destroy(&ht);
    free(keys);
    free(present);
    mdb_strpool_free(strpool);

    return 0;
}

/* Entries are removed during a walk of the table: every entry that is left
 * is returned, and the ones that are removed are returned once. */
DEF_TEST(walk_remove)
{
    mdb_strpool_t *strpool = mdb_strpool_alloc(1024);
    OK(strpool != NULL);

    mdb_strpool_ref_t **keys = calloc(KEYS, sizeof(*keys));
    bool *present = calloc(KEYS, sizeof(*present));
    uint8_t *seen = calloc(KEYS, sizeof(*seen));
    bool *doomed = calloc(KEYS, sizeof(*doomed));
    OK((keys != NULL) && (present != NULL) && (seen != NULL) && (doomed != NULL));

    int fails = 0;
    for (uint32_t i = 0; i < KEYS; i++) {
        char str[32];
        snprintf(str, sizeof(str), "value%u", i);
        keys[i] = mdb_strpool_ref(strpool, str);
        if (keys[i] == NULL)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);

    /* tables of several sizes, with runs of entries at their end, and with
     * few and with many entries removed */
    uint32_t again = 0;
    uint32_t rounds = SWEEP_NUM(100000, 400);
    for (uint32_t round = 0; round < rounds; round++) {
        uint32_t num = 1 + (uint32_t)(rnd() % ((round % 4 == 0) ? KEYS : 64));
        uint32_t removes = (uint32_t)(rnd() % 101);

        mdb_htable_t ht = {0};
        mdb_htable_init(&ht, sizeof(entry_t));

        memset(present, 0, KEYS * sizeof(*present));
        memset(seen, 0, KEYS * sizeof(*seen));
        for (uint32_t n = 0; n < num; n++) {
            uint32_t i = (uint32_t)(rnd() % KEYS);
            entry_t *entry = mdb_htable_insert(&ht, keys[i], NULL);
            if (entry == NULL) {
                fails++;
                continue;
            }
            entry->value = i;
            present[i] = true;
            /* what is removed is of the entry, not of when it is returned */
            doomed[i] = (rnd() % 100) < removes;
        }

        uint32_t iter = 0;
        entry_t *entry = NULL;
        while ((entry = mdb_htable_next(&ht, &iter)) != NULL) {
            uint32_t i = (uint32_t)entry->value;
            if ((i >= KEYS) || !present[i] || (entry->key != keys[i])) {
                fails++;
                break;
            }
            if (seen[i] < UINT8_MAX)
                seen[i]++;
            if (seen[i] > 1)
                again++;
            if (doomed[i]) {
                if (!mdb_htable_remove(&ht, keys[i]))
                    fails++;
                present[i] = false;
                /* a removed entry is not returned again */
                if (seen[i] != 1)
                    fails++;
                iter--;
            }
        }

        for (uint32_t i = 0; i < KEYS; i++) {
            if (present[i] && (seen[i] == 0))
                fails++;
        }
        fails += check(&ht, keys, present);

        mdb_htable_destroy(&ht);
    }
    EXPECT_EQ_INT(0, fails);
    /* an entry is returned again only after a remove in a run of entries
     * that goes on from the end of the table to its start */
    OK(again < rounds * 8);

    free(keys);
    free(present);
    free(seen);
    free(doomed);
    mdb_strpool_free(strpool);

    return 0;
}

int main(void)
{
    RUN_TEST(empty);
    RUN_TEST(pool);
    RUN_TEST(random);
    RUN_TEST(walk_remove);

    END_TEST;
}
