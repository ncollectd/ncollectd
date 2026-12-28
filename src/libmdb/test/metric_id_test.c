// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/metric_id.h"
#include "libtest/testing.h"

static uint64_t rnd_state = 0x9e3779b97f4a7c15ULL;

static uint64_t rnd(void)
{
    rnd_state ^= rnd_state << 13;
    rnd_state ^= rnd_state >> 7;
    rnd_state ^= rnd_state << 17;
    return rnd_state;
}

/* The IDs of the tests: of more than 32 bits */
#define ID_BASE ((mdb_metric_id_t)5 << 32)
#define ID_RANGE 3000

/* Times that the operations are tried with every pair of sizes of the
 * sets: the first one with IDs of all the range, the other ones with IDs
 * of a part of it. */
#define SETS_ROUNDS 40

/* The set has the IDs of the model, sorted and once every one */
static bool set_equal(const mdb_metric_id_set_t *set, const bool *model)
{
    uint32_t n = 0;

    for (size_t i = 0; i < ID_RANGE; i++) {
        if (!model[i])
            continue;
        if ((n >= set->num) || (set->ptr[n] != (ID_BASE + i)))
            return false;
        n++;
    }

    if (n != set->num)
        return false;
    if (set->num > set->alloc)
        return false;

    for (size_t i = 0; i < ID_RANGE; i++) {
        if (mdb_metric_id_set_search(set, ID_BASE + i) != model[i])
            return false;
    }

    return !mdb_metric_id_set_search(set, 0) && !mdb_metric_id_set_search(set, ID_BASE - 1) &&
           !mdb_metric_id_set_search(set, ID_BASE + ID_RANGE) &&
           !mdb_metric_id_set_search(set, UINT64_MAX);
}

/* Says if the sets of set_random are of a part of the IDs: the ones of a
 * host are one after another, and the ones of a metric are in all the
 * range. */
static bool set_ranges;

/* A set with some of the IDs: one of every density on average */
static int set_random(mdb_metric_id_set_t *set, bool *model, uint64_t density)
{
    int status = 0;
    size_t first = 0;
    size_t last = ID_RANGE;

    if (set_ranges && ((rnd() % 4) != 0)) {
        first = rnd() % ID_RANGE;
        last = first + 1 + (rnd() % (ID_RANGE - first));
        /* a range that has many of its IDs */
        if ((rnd() % 2) == 0)
            density = 1 + (rnd() % 3);
    }

    mdb_metric_id_set_reset(set);
    for (size_t i = 0; i < ID_RANGE; i++) {
        model[i] = (i >= first) && (i < last) && ((rnd() % density) == 0);
        if (model[i])
            status |= mdb_metric_id_set_append(set, ID_BASE + i);
    }

    return status;
}

DEF_TEST(insert)
{
    mdb_metric_id_set_t set = {0};
    static bool model[ID_RANGE];

    OK(set_equal(&set, model));
    OK(!mdb_metric_id_set_search(&set, ID_BASE));
    EXPECT_EQ_INT(EINVAL, mdb_metric_id_set_insert(NULL, 1));

    /* the IDs of the new series grow: they are added at the end */
    for (size_t i = 0; i < ID_RANGE; i += 3) {
        OK1(mdb_metric_id_set_insert(&set, ID_BASE + i) == 0, "mdb_metric_id_set_insert");
        model[i] = true;
    }
    OK(set_equal(&set, model));
    EXPECT_EQ_INT(ID_RANGE / 3, mdb_metric_id_size(&set));

    /* the ones that are in the set are not added again */
    for (size_t i = 0; i < ID_RANGE; i += 3)
        OK1(mdb_metric_id_set_insert(&set, ID_BASE + i) == 0, "mdb_metric_id_set_insert");
    OK(set_equal(&set, model));

    /* in any order */
    int fails = 0;
    for (size_t n = 0; n < (4 * ID_RANGE); n++) {
        size_t i = rnd() % ID_RANGE;
        if (mdb_metric_id_set_insert(&set, ID_BASE + i) != 0)
            fails++;
        model[i] = true;
        if (((n % 500) == 0) && !set_equal(&set, model))
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    OK(set_equal(&set, model));

    /* all the 64 bits of an ID are kept */
    mdb_metric_id_set_t big = {0};
    OK(mdb_metric_id_set_insert(&big, UINT64_MAX) == 0);
    OK(mdb_metric_id_set_insert(&big, 1) == 0);
    OK(mdb_metric_id_set_insert(&big, ((mdb_metric_id_t)1 << 32) + 1) == 0);
    OK(mdb_metric_id_set_insert(&big, (mdb_metric_id_t)1 << 32) == 0);
    EXPECT_EQ_INT(4, mdb_metric_id_size(&big));
    EXPECT_EQ_UINT64(1, big.ptr[0]);
    EXPECT_EQ_UINT64((mdb_metric_id_t)1 << 32, big.ptr[1]);
    EXPECT_EQ_UINT64(((mdb_metric_id_t)1 << 32) + 1, big.ptr[2]);
    EXPECT_EQ_UINT64(UINT64_MAX, big.ptr[3]);
    OK(mdb_metric_id_set_search(&big, (mdb_metric_id_t)1 << 32));
    OK(!mdb_metric_id_set_search(&big, 0));
    mdb_metric_id_set_destroy(&big);

    /* without order, and sorted after it */
    mdb_metric_id_set_t unsorted = {0};
    memset(model, 0, sizeof(model));
    for (size_t i = ID_RANGE; i > 0; i -= 2) {
        OK1(mdb_metric_id_set_append(&unsorted, ID_BASE + i - 1) == 0, "mdb_metric_id_set_append");
        model[i - 1] = true;
    }
    mdb_metric_id_set_sort(&unsorted);
    OK(set_equal(&unsorted, model));
    mdb_metric_id_set_destroy(&unsorted);

    mdb_metric_id_set_destroy(&set);
    OK(set.ptr == NULL);
    EXPECT_EQ_INT(0, set.alloc);
    mdb_metric_id_set_destroy(NULL);
    mdb_metric_id_set_reset(NULL);

    return 0;
}

/* A set that grows one ID at a time is not copied every time, and it does
 * not have much more memory than the one of its IDs */
DEF_TEST(grow)
{
    mdb_metric_id_set_t set = {0};
    size_t resizes = 0;
    int fails = 0;

    for (mdb_metric_id_t id = 1; id <= 1000000; id++) {
        uint32_t alloc = set.alloc;
        if (mdb_metric_id_set_insert(&set, id) != 0)
            fails++;
        if (set.alloc != alloc)
            resizes++;
        if (set.alloc > (set.num + set.num / 4 + 4))
            fails++;
    }

    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(1000000, mdb_metric_id_size(&set));
    OK(resizes < 100);
    for (mdb_metric_id_t id = 1; id <= 1000000; id += 997)
        OK1(set.ptr[id - 1] == id, "IDs of the set");

    /* a set of one ID is small */
    mdb_metric_id_set_t one = {0};
    OK(mdb_metric_id_set_insert(&one, 7) == 0);
    OK(one.alloc <= 4);
    mdb_metric_id_set_destroy(&one);

    mdb_metric_id_set_destroy(&set);

    return 0;
}

DEF_TEST(operations)
{
    static bool ma[ID_RANGE];
    static bool mb[ID_RANGE];
    static bool expect[ID_RANGE];
    static const uint64_t densities[] = {1, 2, 5, 50, 1000, 1000000};
    size_t num = sizeof(densities) / sizeof(densities[0]);

    mdb_metric_id_set_t a = {0};
    mdb_metric_id_set_t b = {0};
    mdb_metric_id_set_t dst = {0};
    int fails = 0;

    for (size_t da = 0; da < (num * SETS_ROUNDS); da++) {
        set_ranges = da >= num;
        for (size_t db = 0; db < num; db++) {
            if ((set_random(&a, ma, densities[da % num]) != 0) ||
                (set_random(&b, mb, densities[db]) != 0))
                fails++;

            /* the result replaces the IDs that the set had */
            if (mdb_metric_id_set_insert(&dst, 1) != 0)
                fails++;

            for (size_t i = 0; i < ID_RANGE; i++)
                expect[i] = ma[i] || mb[i];
            if ((mdb_metric_id_set_union(&dst, &a, &b) != 0) || !set_equal(&dst, expect))
                fails++;

            for (size_t i = 0; i < ID_RANGE; i++)
                expect[i] = ma[i] && mb[i];
            if ((mdb_metric_id_set_intersect(&dst, &a, &b) != 0) || !set_equal(&dst, expect))
                fails++;

            for (size_t i = 0; i < ID_RANGE; i++)
                expect[i] = ma[i] && !mb[i];
            if ((mdb_metric_id_set_difference(&dst, &a, &b) != 0) || !set_equal(&dst, expect))
                fails++;

            if ((mdb_metric_id_set_clone(&dst, &a) != 0) || !set_equal(&dst, ma))
                fails++;

            /* the sets of the operation are not changed */
            if (!set_equal(&a, ma) || !set_equal(&b, mb))
                fails++;
        }
    }
    EXPECT_EQ_INT(0, fails);
    set_ranges = false;

    /* a set that is destroyed is an empty set */
    mdb_metric_id_set_destroy(&dst);
    OK(mdb_metric_id_set_clone(&dst, &dst) == 0);
    EXPECT_EQ_INT(0, mdb_metric_id_size(&dst));
    EXPECT_EQ_INT(EINVAL, mdb_metric_id_set_clone(NULL, &a));
    EXPECT_EQ_INT(EINVAL, mdb_metric_id_set_clone(&dst, NULL));

    mdb_metric_id_set_t other = {0};
    OK(mdb_metric_id_set_insert(&other, 3) == 0);
    mdb_metric_id_set_swap(&dst, &other);
    EXPECT_EQ_INT(1, mdb_metric_id_size(&dst));
    EXPECT_EQ_INT(0, mdb_metric_id_size(&other));
    OK(other.ptr == NULL);

    mdb_metric_id_set_destroy(&a);
    mdb_metric_id_set_destroy(&b);
    mdb_metric_id_set_destroy(&dst);

    return 0;
}

/* Many IDs are removed in one pass */
DEF_TEST(remove)
{
    static bool mset[ID_RANGE];
    static bool mids[ID_RANGE];
    static bool expect[ID_RANGE];
    static const uint64_t densities[] = {1, 2, 5, 50, 1000, 1000000};
    size_t num = sizeof(densities) / sizeof(densities[0]);

    mdb_metric_id_set_t set = {0};
    mdb_metric_id_set_t ids = {0};
    int fails = 0;

    for (size_t ds = 0; ds < (num * SETS_ROUNDS); ds++) {
        set_ranges = ds >= num;
        for (size_t di = 0; di < num; di++) {
            if ((set_random(&set, mset, densities[ds % num]) != 0) ||
                (set_random(&ids, mids, densities[di]) != 0))
                fails++;

            uint32_t before = mdb_metric_id_size(&set);
            uint32_t common = 0;
            for (size_t i = 0; i < ID_RANGE; i++) {
                expect[i] = mset[i] && !mids[i];
                if (mset[i] && mids[i])
                    common++;
            }

            if (mdb_metric_id_set_remove(&set, &ids) != common)
                fails++;
            if (!set_equal(&set, expect) || (mdb_metric_id_size(&set) != (before - common)))
                fails++;
            if (!set_equal(&ids, mids))
                fails++;
            /* the memory of the IDs that were removed is not kept */
            if ((common > 0) && (set.alloc > (2 * set.num + 4)))
                fails++;
            if ((set.num == 0) && (common > 0) && (set.ptr != NULL))
                fails++;

            /* and the set is used again */
            for (size_t n = 0; n < 50; n++) {
                size_t i = rnd() % ID_RANGE;
                if (mdb_metric_id_set_insert(&set, ID_BASE + i) != 0)
                    fails++;
                expect[i] = true;
            }
            if (!set_equal(&set, expect))
                fails++;

            /* twice is nothing more */
            if (mdb_metric_id_set_remove(&set, &ids) > 50)
                fails++;
            if (mdb_metric_id_set_remove(&set, &ids) != 0)
                fails++;
        }
    }
    EXPECT_EQ_INT(0, fails);
    set_ranges = false;

    /* all the IDs of the set, one ID, the first one and the last one */
    for (size_t i = 0; i < ID_RANGE; i++)
        mset[i] = true;
    mdb_metric_id_set_reset(&set);
    for (size_t i = 0; i < ID_RANGE; i++)
        OK1(mdb_metric_id_set_append(&set, ID_BASE + i) == 0, "mdb_metric_id_set_append");

    mdb_metric_id_set_t one = {0};
    OK(mdb_metric_id_set_insert(&one, ID_BASE) == 0);
    EXPECT_EQ_INT(1, mdb_metric_id_set_remove(&set, &one));
    mset[0] = false;
    OK(set_equal(&set, mset));

    one.ptr[0] = ID_BASE + ID_RANGE - 1;
    EXPECT_EQ_INT(1, mdb_metric_id_set_remove(&set, &one));
    mset[ID_RANGE - 1] = false;
    OK(set_equal(&set, mset));

    one.ptr[0] = ID_BASE + 1234;
    EXPECT_EQ_INT(1, mdb_metric_id_set_remove(&set, &one));
    mset[1234] = false;
    OK(set_equal(&set, mset));
    EXPECT_EQ_INT(0, mdb_metric_id_set_remove(&set, &one));

    /* IDs that are not in the set */
    one.ptr[0] = ID_BASE + ID_RANGE + 5;
    EXPECT_EQ_INT(0, mdb_metric_id_set_remove(&set, &one));
    one.ptr[0] = 1;
    EXPECT_EQ_INT(0, mdb_metric_id_set_remove(&set, &one));
    OK(set_equal(&set, mset));

    mdb_metric_id_set_t all = {0};
    OK(mdb_metric_id_set_clone(&all, &set) == 0);
    EXPECT_EQ_INT(ID_RANGE - 3, mdb_metric_id_set_remove(&set, &all));
    EXPECT_EQ_INT(0, mdb_metric_id_size(&set));
    OK(set.ptr == NULL);

    /* nothing to remove, and nothing to remove from */
    EXPECT_EQ_INT(0, mdb_metric_id_set_remove(&set, &all));
    mdb_metric_id_set_t empty = {0};
    EXPECT_EQ_INT(0, mdb_metric_id_set_remove(&all, &empty));
    EXPECT_EQ_INT(ID_RANGE - 3, mdb_metric_id_size(&all));
    EXPECT_EQ_INT(0, mdb_metric_id_set_remove(NULL, &all));
    EXPECT_EQ_INT(0, mdb_metric_id_set_remove(&all, NULL));

    mdb_metric_id_set_destroy(&one);
    mdb_metric_id_set_destroy(&all);
    mdb_metric_id_set_destroy(&set);
    mdb_metric_id_set_destroy(&ids);

    return 0;
}

int main(void)
{
    RUN_TEST(insert);
    RUN_TEST(grow);
    RUN_TEST(operations);
    RUN_TEST(remove);

    END_TEST;
}
