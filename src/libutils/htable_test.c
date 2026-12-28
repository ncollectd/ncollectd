// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libtest/testing.h"
#include "libutils/htable.h"

#define ENTRIES 5000

typedef struct {
    char key[24];
    bool in;
} entry_t;

static uint64_t rnd_state = 0x9e3779b97f4a7c15ULL;

static uint64_t rnd(void)
{
    rnd_state ^= rnd_state << 13;
    rnd_state ^= rnd_state >> 7;
    rnd_state ^= rnd_state << 17;
    return rnd_state;
}

static int find_cmp(const void *a, const void *b)
{
    return strcmp((const char *)a, ((const entry_t *)b)->key);
}

static int insert_cmp(const void *a, const void *b)
{
    return strcmp(((const entry_t *)a)->key, ((const entry_t *)b)->key);
}

/* All the entries that are in the table, and only them, are found, and every
 * one is at the distance of its position that it says. Returns the number of
 * things that are not right. */
static int check_table(htable_t *ht, entry_t *entries, size_t num)
{
    int fails = 0;
    size_t in = 0;

    for (size_t i = 0; i < num; i++) {
        htable_hash_t hash = htable_hash(entries[i].key, HTABLE_HASH_INIT);
        entry_t *found = htable_find(ht, hash, entries[i].key, find_cmp);
        if (entries[i].in) {
            in++;
            if (found != &entries[i])
                fails++;
        } else if (found != NULL) {
            fails++;
        }
    }

    if (ht->used != in)
        fails++;

    size_t used = 0;
    for (size_t pos = 0; pos < ht->size; pos++) {
        if (ht->tbl[pos].data == NULL)
            continue;
        used++;
        size_t home = ht->tbl[pos].hash % ht->size;
        if (((home + ht->tbl[pos].dib) % ht->size) != pos)
            fails++;
        /* the positions from its own one to this one are not empty */
        for (size_t d = 0; d < ht->tbl[pos].dib; d++) {
            if (ht->tbl[(home + d) % ht->size].data == NULL)
                fails++;
        }
    }
    if (used != in)
        fails++;

    htable_iter_t iter = {0};
    size_t iterated = 0;
    while (htable_next(ht, &iter) != NULL)
        iterated++;
    if (iterated != in)
        fails++;

    return fails;
}

DEF_TEST(remove)
{
    htable_t ht = {0};
    CHECK_ZERO(htable_init(&ht, 4));

    static entry_t entries[ENTRIES];
    for (size_t i = 0; i < ENTRIES; i++)
        snprintf(entries[i].key, sizeof(entries[i].key), "key%zu", i);

    /* nothing to remove */
    OK(htable_remove(&ht, htable_hash("key0", HTABLE_HASH_INIT), "key0", find_cmp) == NULL);
    OK(htable_remove(NULL, htable_hash("key0", HTABLE_HASH_INIT), "key0", find_cmp) == NULL);

    for (size_t i = 0; i < ENTRIES; i++) {
        htable_hash_t hash = htable_hash(entries[i].key, HTABLE_HASH_INIT);
        OK1(htable_add(&ht, hash, &entries[i], insert_cmp) == 0, "htable_add");
        entries[i].in = true;
    }
    EXPECT_EQ_INT(0, check_table(&ht, entries, ENTRIES));

    /* the same entry is not added twice */
    OK(htable_add(&ht, htable_hash(entries[7].key, HTABLE_HASH_INIT), &entries[7],
                  insert_cmp) == 1);
    EXPECT_EQ_INT(ENTRIES, ht.used);

    /* one entry: it is returned, and it is not there after it */
    htable_hash_t hash = htable_hash(entries[7].key, HTABLE_HASH_INIT);
    OK(htable_remove(&ht, hash, entries[7].key, find_cmp) == &entries[7]);
    entries[7].in = false;
    OK(htable_find(&ht, hash, entries[7].key, find_cmp) == NULL);
    OK(htable_remove(&ht, hash, entries[7].key, find_cmp) == NULL);
    EXPECT_EQ_INT(ENTRIES - 1, ht.used);
    EXPECT_EQ_INT(0, check_table(&ht, entries, ENTRIES));

    /* entries that are removed and added in any order */
    int fails = 0;
    for (size_t n = 0; n < 200000; n++) {
        size_t i = rnd() % ENTRIES;
        hash = htable_hash(entries[i].key, HTABLE_HASH_INIT);
        if (entries[i].in) {
            if (htable_remove(&ht, hash, entries[i].key, find_cmp) != &entries[i])
                fails++;
            entries[i].in = false;
        } else {
            if (htable_add(&ht, hash, &entries[i], insert_cmp) != 0)
                fails++;
            entries[i].in = true;
        }
        if ((n % 20000) == 0)
            fails += check_table(&ht, entries, ENTRIES);
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(0, check_table(&ht, entries, ENTRIES));

    /* all of them */
    for (size_t i = 0; i < ENTRIES; i++) {
        hash = htable_hash(entries[i].key, HTABLE_HASH_INIT);
        entry_t *removed = htable_remove(&ht, hash, entries[i].key, find_cmp);
        if (removed != (entries[i].in ? &entries[i] : NULL))
            fails++;
        entries[i].in = false;
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(0, ht.used);
    EXPECT_EQ_INT(0, check_table(&ht, entries, ENTRIES));

    /* and the table is used again */
    for (size_t i = 0; i < ENTRIES; i += 3) {
        hash = htable_hash(entries[i].key, HTABLE_HASH_INIT);
        OK1(htable_add(&ht, hash, &entries[i], insert_cmp) == 0, "htable_add");
        entries[i].in = true;
    }
    EXPECT_EQ_INT(0, check_table(&ht, entries, ENTRIES));

    htable_destroy(&ht, NULL, NULL);

    return 0;
}

/* Entries with the same hash, and with hashes of the same position */
DEF_TEST(collisions)
{
    htable_t ht = {0};
    CHECK_ZERO(htable_init(&ht, 64));

    static entry_t entries[32];
    for (size_t i = 0; i < 32; i++) {
        snprintf(entries[i].key, sizeof(entries[i].key), "key%zu", i);
        /* 8 of them with the same hash, the other ones in the next positions */
        htable_hash_t hash = i < 8 ? 5 : (htable_hash_t)(5 + 64 * i + (i % 3));
        OK1(htable_add(&ht, hash, &entries[i], insert_cmp) == 0, "htable_add");
    }
    EXPECT_EQ_INT(32, ht.used);

    bool removed[32] = {false};
    for (size_t n = 0; n < 32; n++) {
        /* from the middle to the ends */
        size_t i = (n % 2) == 0 ? (16 + n / 2) : (15 - n / 2);
        htable_hash_t hash = i < 8 ? 5 : (htable_hash_t)(5 + 64 * i + (i % 3));
        OK1(htable_remove(&ht, hash, entries[i].key, find_cmp) == &entries[i], "htable_remove");
        OK1(htable_find(&ht, hash, entries[i].key, find_cmp) == NULL, "removed");
        removed[i] = true;

        for (size_t j = 0; j < 32; j++) {
            htable_hash_t jhash = j < 8 ? 5 : (htable_hash_t)(5 + 64 * j + (j % 3));
            entry_t *found = htable_find(&ht, jhash, entries[j].key, find_cmp);
            OK1(found == (removed[j] ? NULL : &entries[j]), "the other entries");
        }
    }
    EXPECT_EQ_INT(0, ht.used);

    htable_destroy(&ht, NULL, NULL);

    return 0;
}

int main(void)
{
    RUN_TEST(remove);
    RUN_TEST(collisions);

    END_TEST;
}
