// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/strpool.h"
#include "libtest/testing.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define THREADS 4
#define STRINGS 20000

DEF_TEST(refs)
{
    /* a small table, to resize it many times */
    mdb_strpool_t *strpool = mdb_strpool_alloc(4);
    OK(strpool != NULL);

    EXPECT_EQ_INT(0, mdb_strpool_size(strpool));

    mdb_strpool_ref_t *a = mdb_strpool_ref(strpool, "hostname");
    OK(a != NULL);
    EXPECT_EQ_STR("hostname", a->str);
    EXPECT_EQ_INT(1, a->count);
    EXPECT_EQ_INT(1, mdb_strpool_size(strpool));

    /* the same string is stored once */
    char copy[] = "hostname";
    mdb_strpool_ref_t *b = mdb_strpool_ref(strpool, copy);
    OK(b == a);
    EXPECT_EQ_INT(2, a->count);
    EXPECT_EQ_INT(1, mdb_strpool_size(strpool));

    mdb_strpool_ref_t *empty = mdb_strpool_ref(strpool, "");
    OK(empty != NULL);
    OK(empty != a);
    EXPECT_EQ_STR("", empty->str);

    OK(mdb_strpool_cast(mdb_strpool_uncast(a)) == a);

    static mdb_strpool_ref_t *refs[1000];
    for (size_t i = 0; i < 1000; i++) {
        char str[32];
        snprintf(str, sizeof(str), "value%zu", i);
        refs[i] = mdb_strpool_ref(strpool, str);
        OK1(refs[i] != NULL, "mdb_strpool_ref");
    }
    /* the strings do not move when the table grows */
    for (size_t i = 0; i < 1000; i++) {
        char str[32];
        snprintf(str, sizeof(str), "value%zu", i);
        OK1(strcmp(refs[i]->str, str) == 0, "string of the reference");
        OK1(mdb_strpool_ref(strpool, str) == refs[i], "same reference");
        OK1(refs[i]->count == 2, "references");
    }
    EXPECT_EQ_STR("hostname", a->str);
    EXPECT_EQ_INT(1002, mdb_strpool_size(strpool));

    mdb_strpool_unref(strpool, b);
    EXPECT_EQ_INT(1, a->count);
    EXPECT_EQ_INT(1002, mdb_strpool_size(strpool));

    /* nothing is done with them */
    mdb_strpool_unref(strpool, NULL);
    mdb_strpool_unref(NULL, NULL);
    OK(mdb_strpool_ref(strpool, NULL) == NULL);
    OK(mdb_strpool_ref(NULL, "hostname") == NULL);
    EXPECT_EQ_INT(0, mdb_strpool_size(NULL));

    /* the string is freed with its last reference */
    mdb_strpool_unref(strpool, a);
    EXPECT_EQ_INT(1001, mdb_strpool_size(strpool));
    mdb_strpool_unref(strpool, empty);
    EXPECT_EQ_INT(1000, mdb_strpool_size(strpool));

    /* and it is a new one after it */
    a = mdb_strpool_ref(strpool, "hostname");
    OK(a != NULL);
    EXPECT_EQ_STR("hostname", a->str);
    EXPECT_EQ_INT(1, a->count);
    EXPECT_EQ_INT(1001, mdb_strpool_size(strpool));
    mdb_strpool_unref(strpool, a);

    for (size_t i = 0; i < 1000; i++) {
        mdb_strpool_unref(strpool, refs[i]);
        if ((i % 2) == 0)
            mdb_strpool_unref(strpool, refs[i]);
    }
    EXPECT_EQ_INT(500, mdb_strpool_size(strpool));
    /* the ones that are left are still found */
    for (size_t i = 1; i < 1000; i += 2) {
        char str[32];
        snprintf(str, sizeof(str), "value%zu", i);
        OK1(mdb_strpool_ref(strpool, str) == refs[i], "same reference");
        OK1(refs[i]->count == 2, "references");
        mdb_strpool_unref(strpool, refs[i]);
        mdb_strpool_unref(strpool, refs[i]);
    }
    EXPECT_EQ_INT(0, mdb_strpool_size(strpool));

    /* the strings that have references are freed with the pool */
    OK(mdb_strpool_ref(strpool, "not released") != NULL);

    mdb_strpool_free(strpool);
    mdb_strpool_free(NULL);

    return 0;
}

typedef struct {
    mdb_strpool_t *strpool;
    size_t id;
    size_t fails;
} thread_arg_t;

/* The strings of the labels are the same ones in all the threads, and every
 * thread has also its own ones: the table grows while the other threads
 * search in it. */
static void *thread_refs(void *arg)
{
    thread_arg_t *ta = arg;

    for (size_t i = 0; i < STRINGS; i++) {
        char shared[32];
        char own[48];
        snprintf(shared, sizeof(shared), "shared%zu", i);
        snprintf(own, sizeof(own), "thread%zu_string%zu", ta->id, i);

        mdb_strpool_ref_t *sref = mdb_strpool_ref(ta->strpool, shared);
        mdb_strpool_ref_t *oref = mdb_strpool_ref(ta->strpool, own);
        if ((sref == NULL) || (strcmp(sref->str, shared) != 0))
            ta->fails++;
        if ((oref == NULL) || (strcmp(oref->str, own) != 0))
            ta->fails++;

        /* a reference more, that is released */
        mdb_strpool_ref_t *again = mdb_strpool_ref(ta->strpool, shared);
        if (again != sref)
            ta->fails++;
        mdb_strpool_unref(ta->strpool, again);
    }

    return NULL;
}

DEF_TEST(threads)
{
    mdb_strpool_t *strpool = mdb_strpool_alloc(16);
    OK(strpool != NULL);

    pthread_t threads[THREADS];
    thread_arg_t args[THREADS];

    for (size_t i = 0; i < THREADS; i++) {
        args[i] = (thread_arg_t){.strpool = strpool, .id = i};
        OK1(pthread_create(&threads[i], NULL, thread_refs, &args[i]) == 0, "pthread_create");
    }

    size_t fails = 0;
    for (size_t i = 0; i < THREADS; i++) {
        OK1(pthread_join(threads[i], NULL) == 0, "pthread_join");
        fails += args[i].fails;
    }
    EXPECT_EQ_INT(0, fails);

    /* every thread has one reference of the shared strings, and of its own ones */
    for (size_t i = 0; i < STRINGS; i++) {
        char str[48];
        snprintf(str, sizeof(str), "shared%zu", i);
        mdb_strpool_ref_t *ref = mdb_strpool_ref(strpool, str);
        if ((ref == NULL) || (ref->count != (THREADS + 1)))
            fails++;
        for (size_t j = 0; (ref != NULL) && (j < (THREADS + 1)); j++)
            mdb_strpool_unref(strpool, ref);

        for (size_t t = 0; t < THREADS; t++) {
            snprintf(str, sizeof(str), "thread%zu_string%zu", t, i);
            ref = mdb_strpool_ref(strpool, str);
            if ((ref == NULL) || (ref->count != 2))
                fails++;
            for (size_t j = 0; (ref != NULL) && (j < 2); j++)
                mdb_strpool_unref(strpool, ref);
        }
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(0, mdb_strpool_size(strpool));

    mdb_strpool_free(strpool);

    return 0;
}

/* Few strings, that all the threads take and release: every string is freed
 * and added again many times while the other threads search for it. */
static void *thread_free(void *arg)
{
    thread_arg_t *ta = arg;

    for (size_t i = 0; i < (10 * STRINGS); i++) {
        char str[32];
        snprintf(str, sizeof(str), "label%zu", (i * (ta->id + 1)) % 13);

        mdb_strpool_ref_t *ref = mdb_strpool_ref(ta->strpool, str);
        if ((ref == NULL) || (strcmp(ref->str, str) != 0)) {
            ta->fails++;
            continue;
        }
        mdb_strpool_ref_t *again = mdb_strpool_ref(ta->strpool, str);
        if (again != ref)
            ta->fails++;
        mdb_strpool_unref(ta->strpool, again);
        if (strcmp(ref->str, str) != 0)
            ta->fails++;
        mdb_strpool_unref(ta->strpool, ref);
    }

    return NULL;
}

DEF_TEST(threads_free)
{
    mdb_strpool_t *strpool = mdb_strpool_alloc(4);
    OK(strpool != NULL);

    pthread_t threads[THREADS];
    thread_arg_t args[THREADS];

    for (size_t i = 0; i < THREADS; i++) {
        args[i] = (thread_arg_t){.strpool = strpool, .id = i};
        OK1(pthread_create(&threads[i], NULL, thread_free, &args[i]) == 0, "pthread_create");
    }

    size_t fails = 0;
    for (size_t i = 0; i < THREADS; i++) {
        OK1(pthread_join(threads[i], NULL) == 0, "pthread_join");
        fails += args[i].fails;
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(0, mdb_strpool_size(strpool));

    mdb_strpool_free(strpool);

    return 0;
}

/* The tests of the search of a string without adding it, of the hash of the
 * references and of the pool with many strings. */
#define MANY_STRINGS 4000

static void string_fmt(char *buf, size_t size, uint32_t i)
{
    /* strings of several lengths, shorter and longer than a word */
    switch (i % 4) {
    case 0:
        snprintf(buf, size, "h%u", i);
        break;
    case 1:
        snprintf(buf, size, "host%u", i);
        break;
    case 2:
        snprintf(buf, size, "host%u.example.com", i);
        break;
    default:
        snprintf(buf, size, "/var/lib/containers/storage/overlay/%u/merged", i);
        break;
    }
}

DEF_TEST(find)
{
    mdb_strpool_t *strpool = mdb_strpool_alloc(4);
    OK(strpool != NULL);
    EXPECT_EQ_INT(0, (int)mdb_strpool_size(strpool));

    OK(mdb_strpool_ref(strpool, NULL) == NULL);
    OK(mdb_strpool_find(strpool, NULL) == NULL);
    OK(mdb_strpool_find(strpool, "host1") == NULL);

    mdb_strpool_ref_t *ref = mdb_strpool_ref(strpool, "host1");
    OK(ref != NULL);
    EXPECT_EQ_STR("host1", ref->str);
    EXPECT_EQ_INT(5, ref->len);
    EXPECT_EQ_INT(1, ref->count);
    OK(mdb_strpool_cast(mdb_strpool_uncast(ref)) == ref);

    /* the same string has the same reference, also from a copy of it */
    char copy[] = "host1";
    OK(mdb_strpool_ref(strpool, copy) == ref);
    OK(mdb_strpool_find(strpool, copy) == ref);
    OK(mdb_strpool_dup(strpool, ref) == ref);
    EXPECT_EQ_INT(4, ref->count);
    EXPECT_EQ_INT(1, (int)mdb_strpool_size(strpool));

    mdb_strpool_ref_t *empty = mdb_strpool_ref(strpool, "");
    OK(empty != NULL);
    OK(empty != ref);
    EXPECT_EQ_INT(0, empty->len);
    EXPECT_EQ_INT(2, (int)mdb_strpool_size(strpool));

    /* the string is freed with its last reference */
    for (int i = 0; i < 3; i++)
        mdb_strpool_unref(strpool, ref);
    EXPECT_EQ_INT(1, ref->count);
    EXPECT_EQ_INT(2, (int)mdb_strpool_size(strpool));
    mdb_strpool_unref(strpool, ref);
    EXPECT_EQ_INT(1, (int)mdb_strpool_size(strpool));
    OK(mdb_strpool_find(strpool, "host1") == NULL);

    mdb_strpool_unref(strpool, NULL);

    /* the pool frees the strings that have references */
    mdb_strpool_free(strpool);
    mdb_strpool_free(NULL);

    return 0;
}

/* Many strings: the pool grows, and it is the same after the strings are
 * removed in other order. */
DEF_TEST(many)
{
    mdb_strpool_t *strpool = mdb_strpool_alloc(8);
    OK(strpool != NULL);

    mdb_strpool_ref_t **refs = calloc(MANY_STRINGS, sizeof(*refs));
    OK(refs != NULL);

    int fails = 0;
    for (uint32_t round = 0; round < 3; round++) {
        for (uint32_t i = 0; i < MANY_STRINGS; i++) {
            char buf[128];
            string_fmt(buf, sizeof(buf), i);
            refs[i] = mdb_strpool_ref(strpool, buf);
            if ((refs[i] == NULL) || (strcmp(refs[i]->str, buf) != 0))
                fails++;
        }
        if (mdb_strpool_size(strpool) != MANY_STRINGS)
            fails++;

        for (uint32_t i = 0; i < MANY_STRINGS; i++) {
            char buf[128];
            string_fmt(buf, sizeof(buf), i);
            mdb_strpool_ref_t *ref = mdb_strpool_find(strpool, buf);
            if (ref != refs[i])
                fails++;
            mdb_strpool_unref(strpool, ref);
        }

        /* remove some of them: the rest are found */
        for (uint32_t i = round; i < MANY_STRINGS; i += 3) {
            mdb_strpool_unref(strpool, refs[i]);
            refs[i] = NULL;
        }
        for (uint32_t i = 0; i < MANY_STRINGS; i++) {
            char buf[128];
            string_fmt(buf, sizeof(buf), i);
            mdb_strpool_ref_t *ref = mdb_strpool_find(strpool, buf);
            if (ref != refs[i])
                fails++;
            mdb_strpool_unref(strpool, ref);
        }

        for (uint32_t i = 0; i < MANY_STRINGS; i++)
            mdb_strpool_unref(strpool, refs[i]);
        if (mdb_strpool_size(strpool) != 0)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);

    free(refs);
    mdb_strpool_free(strpool);

    return 0;
}

/* The hash of strings that are similar is spread over all its range: a
 * table selects the slot of a string with the high bits of its hash. */
DEF_TEST(hash)
{
    mdb_strpool_t *strpool = mdb_strpool_alloc(MANY_STRINGS);
    OK(strpool != NULL);

    enum { BUCKETS = 64 };
    uint32_t buckets[BUCKETS] = {0};

    int fails = 0;
    for (uint32_t i = 0; i < MANY_STRINGS; i++) {
        char buf[32];
        snprintf(buf, sizeof(buf), "cpu%u", i);
        mdb_strpool_ref_t *ref = mdb_strpool_ref(strpool, buf);
        if (ref == NULL)
            fails++;
        else
            buckets[ref->hash >> 26]++;
    }
    EXPECT_EQ_INT(0, fails);

    /* the buckets have 62 strings on average */
    uint32_t min = UINT32_MAX, max = 0;
    for (uint32_t i = 0; i < BUCKETS; i++) {
        if (buckets[i] < min)
            min = buckets[i];
        if (buckets[i] > max)
            max = buckets[i];
    }
    OK(min > 30);
    OK(max < 110);

    mdb_strpool_free(strpool);

    return 0;
}

typedef struct {
    mdb_strpool_t *strpool;
    uint64_t seed;
    int fails;
} find_arg_t;

static void *thread_find(void *data)
{
    find_arg_t *arg = data;
    uint64_t state = arg->seed;

    for (uint32_t n = 0; n < 20000; n++) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;

        /* few strings, that all the threads add and remove */
        char buf[128];
        string_fmt(buf, sizeof(buf), (uint32_t)(state % 50));

        mdb_strpool_ref_t *ref = mdb_strpool_ref(arg->strpool, buf);
        if ((ref == NULL) || (strcmp(ref->str, buf) != 0)) {
            arg->fails++;
            continue;
        }
        mdb_strpool_ref_t *found = mdb_strpool_find(arg->strpool, buf);
        if (found != ref)
            arg->fails++;
        mdb_strpool_unref(arg->strpool, found);
        mdb_strpool_unref(arg->strpool, ref);
    }

    return NULL;
}

DEF_TEST(threads_find)
{
    mdb_strpool_t *strpool = mdb_strpool_alloc(16);
    OK(strpool != NULL);

    pthread_t threads[THREADS];
    find_arg_t args[THREADS];
    for (int i = 0; i < THREADS; i++) {
        args[i] = (find_arg_t){.strpool = strpool, .seed = 0x9e3779b97f4a7c15ULL + i};
        EXPECT_EQ_INT(0, pthread_create(&threads[i], NULL, thread_find, &args[i]));
    }

    int fails = 0;
    for (int i = 0; i < THREADS; i++) {
        pthread_join(threads[i], NULL);
        fails += args[i].fails;
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(0, (int)mdb_strpool_size(strpool));

    mdb_strpool_free(strpool);

    return 0;
}

int main(void)
{
    RUN_TEST(refs);
    RUN_TEST(threads);
    RUN_TEST(threads_free);
    RUN_TEST(find);
    RUN_TEST(many);
    RUN_TEST(hash);
    RUN_TEST(threads_find);

    END_TEST;
}
