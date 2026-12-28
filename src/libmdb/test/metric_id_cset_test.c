// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/metric_id.h"
#include "libmdb/metric_id_cset.h"
#include "libmdb/test/sweep.h"
#include "libtest/testing.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static uint64_t rnd_state = 0x9e3779b97f4a7c15ULL;

static uint64_t rnd(void)
{
    rnd_state ^= rnd_state << 13;
    rnd_state ^= rnd_state >> 7;
    rnd_state ^= rnd_state << 17;
    return rnd_state;
}

/* Builds the same set of num ids, plain and compressed: sorted ids that
 * start at first with a random gap between 1 and max_gap. */
static int build(mdb_metric_id_set_t *set, mdb_metric_id_cset_t *cset, uint32_t num,
                 mdb_metric_id_t first, uint32_t max_gap)
{
    mdb_metric_id_t id = first;

    for (uint32_t i = 0; i < num; i++) {
        if (i > 0)
            id += 1 + (uint32_t)(rnd() % max_gap);
        if (mdb_metric_id_set_append(set, id) != 0)
            return -1;
        if (mdb_metric_id_cset_insert(cset, id) != 0)
            return -1;
    }

    return 0;
}

static bool set_equal(const mdb_metric_id_set_t *a, const mdb_metric_id_set_t *b)
{
    if (a->num != b->num)
        return false;
    if (a->num == 0)
        return true;
    return memcmp(a->ptr, b->ptr, sizeof(*a->ptr) * a->num) == 0;
}

/* Number of differences of the compressed set with the plain one. */
static int check_content(mdb_metric_id_set_t *set, mdb_metric_id_cset_t *cset)
{
    int fails = 0;

    if (mdb_metric_id_cset_size(cset) != set->num)
        fails++;

    mdb_metric_id_set_t dec = {0};
    if ((mdb_metric_id_cset_decode(&dec, cset) != 0) || !set_equal(set, &dec))
        fails++;
    mdb_metric_id_set_destroy(&dec);

    for (uint32_t i = 0; i < set->num; i++) {
        mdb_metric_id_t id = set->ptr[i];
        if (!mdb_metric_id_cset_search(cset, id))
            fails++;
        /* the ids of the gaps are not in the set */
        if ((id > 0) && ((i == 0) || (set->ptr[i - 1] != id - 1)) &&
            mdb_metric_id_cset_search(cset, id - 1))
            fails++;
    }

    if ((set->num > 0) && (set->ptr[set->num - 1] != UINT64_MAX) &&
        mdb_metric_id_cset_search(cset, set->ptr[set->num - 1] + 1))
        fails++;

    if ((set->num > 0) && ((mdb_metric_id_cset_first(cset) != set->ptr[0]) ||
                           (mdb_metric_id_cset_last(cset) != set->ptr[set->num - 1])))
        fails++;

    return fails;
}

/* Number of operations whose result is not the one of the plain sets. */
static int check_ops(mdb_metric_id_set_t *a, mdb_metric_id_cset_t *ca,
                     mdb_metric_id_set_t *b, mdb_metric_id_cset_t *cb)
{
    int fails = 0;
    mdb_metric_id_set_t expect = {0};
    mdb_metric_id_set_t got = {0};

    if (mdb_metric_id_set_union(&expect, a, b) != 0)
        fails++;
    if ((mdb_metric_id_cset_union(&got, ca, cb) != 0) || !set_equal(&expect, &got))
        fails++;
    if ((mdb_metric_id_cset_union(&got, cb, ca) != 0) || !set_equal(&expect, &got))
        fails++;
    if ((mdb_metric_id_cset_union_set(&got, a, cb) != 0) || !set_equal(&expect, &got))
        fails++;
    if ((mdb_metric_id_cset_union_set(&got, b, ca) != 0) || !set_equal(&expect, &got))
        fails++;

    expect.num = 0;
    if (mdb_metric_id_set_intersect(&expect, a, b) != 0)
        fails++;
    if ((mdb_metric_id_cset_intersect(&got, ca, cb) != 0) || !set_equal(&expect, &got))
        fails++;
    if ((mdb_metric_id_cset_intersect(&got, cb, ca) != 0) || !set_equal(&expect, &got))
        fails++;
    if ((mdb_metric_id_cset_intersect_set(&got, a, cb) != 0) || !set_equal(&expect, &got))
        fails++;
    if ((mdb_metric_id_cset_intersect_set(&got, b, ca) != 0) || !set_equal(&expect, &got))
        fails++;

    expect.num = 0;
    if (mdb_metric_id_set_difference(&expect, a, b) != 0)
        fails++;
    if ((mdb_metric_id_cset_difference_set(&got, a, cb) != 0) || !set_equal(&expect, &got))
        fails++;

    expect.num = 0;
    if (mdb_metric_id_set_difference(&expect, b, a) != 0)
        fails++;
    if ((mdb_metric_id_cset_difference_set(&got, b, ca) != 0) || !set_equal(&expect, &got))
        fails++;

    mdb_metric_id_set_destroy(&expect);
    mdb_metric_id_set_destroy(&got);

    return fails;
}

DEF_TEST(empty)
{
    mdb_metric_id_set_t set = {0};
    mdb_metric_id_cset_t cset = {0};
    mdb_metric_id_set_t other = {0};
    mdb_metric_id_cset_t cother = {0};

    EXPECT_EQ_INT(0, mdb_metric_id_cset_size(&cset));
    EXPECT_EQ_INT(0, (int)mdb_metric_id_cset_memory(&cset));
    OK(!mdb_metric_id_cset_search(&cset, 0));
    EXPECT_EQ_INT(0, check_content(&set, &cset));
    EXPECT_EQ_INT(0, check_ops(&set, &cset, &set, &cset));

    EXPECT_EQ_INT(0, build(&other, &cother, 300, 7, 9));
    EXPECT_EQ_INT(0, check_ops(&set, &cset, &other, &cother));

    mdb_metric_id_cset_destroy(&cset);
    mdb_metric_id_cset_destroy(&cother);
    mdb_metric_id_set_destroy(&set);
    mdb_metric_id_set_destroy(&other);

    return 0;
}

/* The sets with few ids do not allocate memory. */
DEF_TEST(small)
{
    mdb_metric_id_cset_t cset = {0};

    OK(sizeof(cset) == 16);

    for (uint32_t i = 0; i < METRIC_ID_CSET_INLINE; i++) {
        EXPECT_EQ_INT(0, mdb_metric_id_cset_insert(&cset, 1000 * (i + 1)));
        EXPECT_EQ_INT(0, (int)mdb_metric_id_cset_memory(&cset));
    }
    EXPECT_EQ_INT(0, mdb_metric_id_cset_insert(&cset, 9000));
    OK(mdb_metric_id_cset_memory(&cset) > 0);
    EXPECT_EQ_INT(METRIC_ID_CSET_INLINE + 1, mdb_metric_id_cset_size(&cset));
    OK(mdb_metric_id_cset_search(&cset, 1000));
    OK(mdb_metric_id_cset_search(&cset, 9000));
    OK(!mdb_metric_id_cset_search(&cset, 4000));
    EXPECT_EQ_UINT64(1000, mdb_metric_id_cset_first(&cset));
    EXPECT_EQ_UINT64(9000, mdb_metric_id_cset_last(&cset));

    mdb_metric_id_cset_destroy(&cset);
    EXPECT_EQ_INT(0, mdb_metric_id_cset_size(&cset));

    return 0;
}

DEF_TEST(sizes)
{
    /* around the changes of representation and of size of the array */
    static const uint32_t nums[] = {1, 2, 3, 4, 5, 6, 7, 14, 15, 30, 31, 62, 63, 126, 127,
                                    128, 129, 255, 256, 257, 1000, 4096};
    static const uint32_t gaps[] = {1, 2, 3, 16, 1000, 70000, 1000000};

    int fails = 0;
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(nums); i++) {
        for (size_t j = 0; j < STATIC_ARRAY_SIZE(gaps); j++) {
            mdb_metric_id_set_t set = {0};
            mdb_metric_id_cset_t cset = {0};

            if (build(&set, &cset, nums[i], (mdb_metric_id_t)(rnd() % 1000), gaps[j]) != 0)
                fails++;
            fails += check_content(&set, &cset);

            mdb_metric_id_cset_destroy(&cset);
            mdb_metric_id_set_destroy(&set);
        }
    }
    EXPECT_EQ_INT(0, fails);

    return 0;
}

/* Consecutive ids do not need data: one byte per block and the index. */
DEF_TEST(consecutive)
{
    mdb_metric_id_set_t set = {0};
    mdb_metric_id_cset_t cset = {0};
    uint32_t num = 1000 * METRIC_ID_CSET_BLOCK + 1;

    EXPECT_EQ_INT(0, build(&set, &cset, num, 12345, 1));
    EXPECT_EQ_INT(0, check_content(&set, &cset));
    /* a byte of data and the 16 of the index per block, with what their
     * arrays have of more, and the tail */
    OK(mdb_metric_id_cset_memory(&cset) < 24 * 1024);

    mdb_metric_id_cset_destroy(&cset);
    mdb_metric_id_set_destroy(&set);

    return 0;
}

/* Runs of consecutive ids with big gaps between them, as the ids of the
 * metrics that a host registers together: the gaps are exceptions and do
 * not set the bits of the rest of ids of the block. */
DEF_TEST(runs)
{
    static const uint32_t runs[] = {1, 2, 7, 50, 127, 128, 129, 1000};

    int fails = 0;
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(runs); i++) {
        mdb_metric_id_set_t set = {0};
        mdb_metric_id_cset_t cset = {0};
        mdb_metric_id_t id = 0;

        for (uint32_t n = 0; n < 40000; n++) {
            if (n % runs[i] == 0)
                id += 1 + (uint32_t)(rnd() % 100000);
            else
                id++;
            if (mdb_metric_id_set_append(&set, id) != 0)
                fails++;
            if (mdb_metric_id_cset_insert(&cset, id) != 0)
                fails++;
        }
        fails += check_content(&set, &cset);
        fails += check_ops(&set, &cset, &set, &cset);

        /* less than 4 bits per id with runs of 50 ids */
        if ((runs[i] >= 50) && (mdb_metric_id_cset_memory(&cset) > set.num / 2))
            fails++;

        mdb_metric_id_cset_destroy(&cset);
        mdb_metric_id_set_destroy(&set);
    }
    EXPECT_EQ_INT(0, fails);

    return 0;
}

/* The biggest ids and differences that fit in 32 bits. */
DEF_TEST(limits)
{
    mdb_metric_id_set_t set = {0};
    mdb_metric_id_cset_t cset = {0};

    /* a block with ids at both ends of the range */
    for (uint32_t i = 0; i < 64; i++) {
        EXPECT_EQ_INT(0, mdb_metric_id_set_append(&set, i * 3));
        EXPECT_EQ_INT(0, mdb_metric_id_cset_insert(&cset, i * 3));
    }
    for (uint32_t i = 0; i < 200; i++) {
        mdb_metric_id_t id = UINT32_MAX - 199 + i;
        EXPECT_EQ_INT(0, mdb_metric_id_set_append(&set, id));
        EXPECT_EQ_INT(0, mdb_metric_id_cset_insert(&cset, id));
    }

    EXPECT_EQ_INT(0, check_content(&set, &cset));
    OK(mdb_metric_id_cset_search(&cset, UINT32_MAX));
    OK(mdb_metric_id_cset_search(&cset, 0));

    mdb_metric_id_cset_destroy(&cset);
    mdb_metric_id_set_destroy(&set);

    return 0;
}

/* Ids that are already in the set, and ids that are not the biggest one. */
DEF_TEST(insert_unsorted)
{
    mdb_metric_id_set_t set = {0};
    mdb_metric_id_cset_t cset = {0};

    EXPECT_EQ_INT(0, build(&set, &cset, 700, 100, 50));

    int fails = 0;
    for (uint32_t i = 0; i < set.num; i += 13) {
        if (mdb_metric_id_cset_insert(&cset, set.ptr[i]) != 0)
            fails++;
    }
    if (mdb_metric_id_cset_insert(&cset, set.ptr[set.num - 1]) != 0)
        fails++;
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(0, check_content(&set, &cset));

    for (uint32_t i = 0; i < 300; i++) {
        mdb_metric_id_t id = (mdb_metric_id_t)(rnd() % (set.ptr[set.num - 1] + 100));
        if (mdb_metric_id_set_insert(&set, id) != 0)
            fails++;
        if (mdb_metric_id_cset_insert(&cset, id) != 0)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(0, check_content(&set, &cset));

    mdb_metric_id_cset_destroy(&cset);
    mdb_metric_id_set_destroy(&set);

    return 0;
}

DEF_TEST(operations)
{
    static const struct {
        uint32_t num;
        mdb_metric_id_t first;
        uint32_t max_gap;
    } sets[] = {
        {     1,       500,      1},
        {     3,         0,  90000},
        {   128,       100,      4},
        {   129,   2000000,      1},
        {  1000,         0,      3},
        {  1000,    100000,   5000},
        {  5000,        50,      2},
        { 20000,         0,     40},
        { 50000,     10000,      1},
        { 50000,         0,     16},
        {   300, 900000000,      7},
    };

    int fails = 0;
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(sets); i++) {
        for (size_t j = i; j < STATIC_ARRAY_SIZE(sets); j++) {
            mdb_metric_id_set_t a = {0}, b = {0};
            mdb_metric_id_cset_t ca = {0}, cb = {0};

            if (build(&a, &ca, sets[i].num, sets[i].first, sets[i].max_gap) != 0)
                fails++;
            if (build(&b, &cb, sets[j].num, sets[j].first, sets[j].max_gap) != 0)
                fails++;
            fails += check_ops(&a, &ca, &b, &cb);
            /* a set with itself */
            fails += check_ops(&a, &ca, &a, &ca);

            mdb_metric_id_cset_destroy(&ca);
            mdb_metric_id_cset_destroy(&cb);
            mdb_metric_id_set_destroy(&a);
            mdb_metric_id_set_destroy(&b);
        }
    }
    EXPECT_EQ_INT(0, fails);

    return 0;
}

/* A set and a subset of it, as the ids of a label value in the ids of the
 * metric: the intersection is the subset. */
DEF_TEST(subset)
{
    mdb_metric_id_set_t set = {0}, sub = {0}, got = {0};
    mdb_metric_id_cset_t cset = {0}, csub = {0};

    EXPECT_EQ_INT(0, build(&set, &cset, 100000, 0, 20));

    int fails = 0;
    for (uint32_t i = 0; i < set.num; i++) {
        /* runs of ids and long gaps */
        if ((i / 500) % 7 != 0)
            continue;
        if (mdb_metric_id_set_append(&sub, set.ptr[i]) != 0)
            fails++;
        if (mdb_metric_id_cset_insert(&csub, set.ptr[i]) != 0)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);

    EXPECT_EQ_INT(0, mdb_metric_id_cset_intersect(&got, &cset, &csub));
    OK(set_equal(&sub, &got));
    EXPECT_EQ_INT(0, mdb_metric_id_cset_intersect_set(&got, &sub, &cset));
    OK(set_equal(&sub, &got));
    EXPECT_EQ_INT(0, mdb_metric_id_cset_intersect_set(&got, &set, &csub));
    OK(set_equal(&sub, &got));
    EXPECT_EQ_INT(0, mdb_metric_id_cset_union(&got, &cset, &csub));
    OK(set_equal(&set, &got));

    mdb_metric_id_cset_destroy(&cset);
    mdb_metric_id_cset_destroy(&csub);
    mdb_metric_id_set_destroy(&set);
    mdb_metric_id_set_destroy(&sub);
    mdb_metric_id_set_destroy(&got);

    return 0;
}

/* Ids of 64 bits: sets of ids over 2^32, and ids that are further than 2^32
 * from the one before, that are not used again and can be that far. */
DEF_TEST(wide)
{
    static const mdb_metric_id_t firsts[] = {1, UINT32_MAX - 300, (mdb_metric_id_t)7 << 32,
                                             UINT64_MAX - ((mdb_metric_id_t)1 << 44)};
    int fails = 0;

    for (size_t f = 0; f < STATIC_ARRAY_SIZE(firsts); f++) {
        for (uint32_t num = 1; num < 700; num += 37) {
            /* every wide-th id is far from the one before: none, one of a
             * block, some of them and all */
            for (uint32_t wide = 0; wide < 5; wide++) {
                static const uint32_t every[] = {0, 200, 31, 2, 1};
                mdb_metric_id_set_t set = {0};
                mdb_metric_id_cset_t cset = {0};
                mdb_metric_id_t id = firsts[f];

                for (uint32_t i = 0; i < num; i++) {
                    if (i > 0) {
                        id += 1 + (rnd() % 5000);
                        if ((every[wide] > 0) && ((i % every[wide]) == 0))
                            id += ((mdb_metric_id_t)1 << 32) + (rnd() % ((mdb_metric_id_t)1 << 34));
                    }
                    if ((mdb_metric_id_set_append(&set, id) != 0) ||
                        (mdb_metric_id_cset_insert(&cset, id) != 0))
                        fails++;
                }

                fails += check_content(&set, &cset);
                mdb_metric_id_set_destroy(&set);
                mdb_metric_id_cset_destroy(&cset);
            }
        }
    }
    EXPECT_EQ_INT(0, fails);

    return 0;
}

/* The removal of ids, and the ids of several sets one after another */
DEF_TEST(remove)
{
    static const uint32_t sizes[] = {0, 1, 2, 3, 7, 100, 128, 129, 300, 1000, 5000};
    static const uint32_t gaps[] = {1, 3, 70000};
    static const uint32_t odds[] = {1, 2, 10, 1000};
    size_t rounds = SWEEP_NUM(40, 2);
    int fails = 0;

    for (size_t r = 0; r < rounds; r++) {
        for (size_t s = 0; s < STATIC_ARRAY_SIZE(sizes); s++) {
            for (size_t g = 0; g < STATIC_ARRAY_SIZE(gaps); g++) {
                for (size_t o = 0; o < STATIC_ARRAY_SIZE(odds); o++) {
                    mdb_metric_id_set_t set = {0}, ids = {0};
                    mdb_metric_id_cset_t cset = {0};
                    if (build(&set, &cset, sizes[s], 5000 + rnd() % 100, gaps[g]) != 0)
                        fails++;

                    /* some of its ids, and ids that it does not have */
                    for (uint32_t i = 0; i < set.num; i++) {
                        if (((rnd() % odds[o]) == 0) &&
                            (mdb_metric_id_set_append(&ids, set.ptr[i]) != 0))
                            fails++;
                    }
                    for (uint32_t i = 0; i < 20; i++) {
                        if (mdb_metric_id_set_insert(&ids, rnd() % 400000) != 0)
                            fails++;
                    }

                    mdb_metric_id_set_t before = {0};
                    if (mdb_metric_id_set_clone(&before, &ids) != 0)
                        fails++;

                    uint32_t removed = 77;
                    uint32_t want = mdb_metric_id_set_remove(&set, &ids);
                    if ((mdb_metric_id_cset_remove(&cset, &ids, &removed) != 0) ||
                        (removed != want))
                        fails++;
                    fails += check_content(&set, &cset);
                    if (!set_equal(&ids, &before))
                        fails++;
                    if ((set.num <= METRIC_ID_CSET_INLINE) &&
                        (mdb_metric_id_cset_memory(&cset) != 0))
                        fails++;

                    /* twice removes nothing, and the set is used again */
                    if ((mdb_metric_id_cset_remove(&cset, &ids, &removed) != 0) || (removed != 0))
                        fails++;
                    mdb_metric_id_t next = (set.num > 0 ? set.ptr[set.num - 1] : 0) + 10;
                    for (uint32_t i = 0; i < 150; i++) {
                        mdb_metric_id_t id = next + i * 3;
                        if ((mdb_metric_id_set_append(&set, id) != 0) ||
                            (mdb_metric_id_cset_insert(&cset, id) != 0))
                            fails++;
                    }
                    fails += check_content(&set, &cset);

                    /* the ids of two sets, one after another */
                    mdb_metric_id_set_t both = {0};
                    mdb_metric_id_cset_t other = {0};
                    next += 1000;
                    if ((mdb_metric_id_cset_insert(&other, next) != 0) ||
                        (mdb_metric_id_cset_insert(&other, next + 7) != 0) ||
                        (mdb_metric_id_cset_decode_append(&both, &cset) != 0) ||
                        (mdb_metric_id_cset_decode_append(&both, &other) != 0) ||
                        (mdb_metric_id_set_append(&set, next) != 0) ||
                        (mdb_metric_id_set_append(&set, next + 7) != 0) || !set_equal(&both, &set))
                        fails++;

                    mdb_metric_id_set_destroy(&both);
                    mdb_metric_id_cset_destroy(&other);
                    mdb_metric_id_set_destroy(&before);
                    mdb_metric_id_set_destroy(&set);
                    mdb_metric_id_set_destroy(&ids);
                    mdb_metric_id_cset_destroy(&cset);
                }
            }
        }
    }
    EXPECT_EQ_INT(0, fails);

    /* nothing to remove, and nothing to remove from */
    mdb_metric_id_cset_t cset = {0};
    mdb_metric_id_set_t ids = {0};
    uint32_t removed = 5;
    EXPECT_EQ_INT(0, mdb_metric_id_cset_remove(&cset, &ids, &removed));
    EXPECT_EQ_INT(0, removed);
    OK(mdb_metric_id_cset_insert(&cset, 10) == 0);
    EXPECT_EQ_INT(0, mdb_metric_id_cset_remove(&cset, &ids, NULL));
    EXPECT_EQ_INT(0, mdb_metric_id_cset_remove(&cset, NULL, NULL));
    EXPECT_EQ_INT(0, mdb_metric_id_cset_remove(NULL, &ids, NULL));
    OK(mdb_metric_id_set_insert(&ids, 10) == 0);
    EXPECT_EQ_INT(0, mdb_metric_id_cset_remove(&cset, &ids, &removed));
    EXPECT_EQ_INT(1, removed);
    EXPECT_EQ_INT(0, mdb_metric_id_cset_size(&cset));
    EXPECT_EQ_UINT64(0, mdb_metric_id_cset_first(&cset));
    EXPECT_EQ_UINT64(0, mdb_metric_id_cset_last(&cset));
    EXPECT_EQ_INT(0, mdb_metric_id_cset_decode_append(&ids, &cset));
    EXPECT_EQ_INT(1, ids.num);
    mdb_metric_id_set_destroy(&ids);
    mdb_metric_id_cset_destroy(&cset);

    return 0;
}

int main(void)
{
    RUN_TEST(empty);
    RUN_TEST(small);
    RUN_TEST(sizes);
    RUN_TEST(consecutive);
    RUN_TEST(runs);
    RUN_TEST(limits);
    RUN_TEST(insert_unsorted);
    RUN_TEST(operations);
    RUN_TEST(subset);
    RUN_TEST(wide);
    RUN_TEST(remove);

    END_TEST;
}
