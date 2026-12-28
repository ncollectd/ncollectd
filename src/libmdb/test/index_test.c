// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/index.h"
#include "libmdb/storage.h"
#include "libtest/testing.h"

#define SERIES 3000

static int labels_of(label_set_t *labels, size_t i)
{
    char host[32];
    char cpu[16];

    snprintf(host, sizeof(host), "host%zu", i / 4);
    snprintf(cpu, sizeof(cpu), "%zu", i % 4);

    *labels = (label_set_t){0};
    int status = label_set_add(labels, true, "hostname", host);
    status |= label_set_add(labels, true, "cpu", cpu);
    return status;
}

/* The series are found by their name and their labels, and by their ID */
DEF_TEST(ids)
{
    mdb_strpool_t *strpool = mdb_strpool_alloc(16);
    OK(strpool != NULL);
    mdb_storage_ctx_t storage = {.type = STORAGE_TYPE_MEMORY, .mem.length = 64};
    OK(mdb_storage_init(&storage, strpool) == 0);
    mdb_index_t index = {0};
    OK(mdb_index_init(&index, strpool) == 0);

    EXPECT_EQ_INT(0, mdb_index_size(&index));
    OK(mdb_index_find_id(&index, 0) == NULL);
    OK(mdb_index_find_id(&index, 1) == NULL);
    OK(mdb_index_find(&index, "cpu_usage", NULL) == NULL);

    static mdb_index_metric_t *series[SERIES];
    int fails = 0;

    for (size_t i = 0; i < SERIES; i++) {
        label_set_t labels;
        if (labels_of(&labels, i) != 0)
            fails++;

        if (mdb_index_find(&index, "cpu_usage", &labels) != NULL)
            fails++;
        series[i] = mdb_index_insert(&index, "cpu_usage", &labels);
        if (series[i] == NULL) {
            fails++;
            label_set_reset(&labels);
            continue;
        }
        /* the IDs start in 1 and they grow: 0 is not an ID */
        if (series[i]->id != (i + 1))
            fails++;
        if ((series[i]->refs != 0) || series[i]->purged || (series[i]->sid.entry != NULL))
            fails++;
        /* the same series is not added twice */
        if (mdb_index_insert(&index, "cpu_usage", &labels) != series[i])
            fails++;
        if (mdb_index_find(&index, "cpu_usage", &labels) != series[i])
            fails++;
        if (mdb_index_find(&index, "cpu_usage_other", &labels) != NULL)
            fails++;
        label_set_reset(&labels);
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(SERIES, mdb_index_size(&index));
    EXPECT_EQ_UINT64(SERIES + 1, index.next_id);

    for (size_t i = 0; i < SERIES; i++) {
        if (mdb_index_find_id(&index, i + 1) != series[i])
            fails++;
    }
    OK(mdb_index_find_id(&index, 0) == NULL);
    OK(mdb_index_find_id(&index, SERIES + 1) == NULL);
    OK(mdb_index_find_id(&index, ((mdb_metric_id_t)1 << 32) + 1) == NULL);
    OK(mdb_index_find_id(&index, UINT64_MAX) == NULL);
    EXPECT_EQ_INT(0, fails);

    /* the name without labels, and less labels, are other series */
    mdb_index_metric_t *plain = mdb_index_insert(&index, "cpu_usage", NULL);
    OK(plain != NULL);
    EXPECT_EQ_UINT64(SERIES + 1, plain->id);
    EXPECT_EQ_INT(0, plain->labels.num);
    label_set_t empty = {0};
    OK(mdb_index_find(&index, "cpu_usage", &empty) == plain);
    OK(mdb_index_find(&index, "cpu_usage", NULL) == plain);
    label_set_t one = {0};
    OK(label_set_add(&one, true, "hostname", "host0") == 0);
    OK(mdb_index_find(&index, "cpu_usage", &one) == NULL);
    mdb_index_metric_t *single = mdb_index_insert(&index, "cpu_usage", &one);
    OK(single != NULL);
    EXPECT_EQ_UINT64(SERIES + 2, single->id);
    label_set_reset(&one);

    /* all of them, in the order of their IDs */
    mdb_series_list_t *list = mdb_index_get_series(&index);
    OK(list != NULL);
    EXPECT_EQ_INT(SERIES + 2, list->num);
    for (size_t i = 0; i < SERIES; i++) {
        char host[32];
        snprintf(host, sizeof(host), "host%zu", i / 4);
        label_pair_t *pair = label_set_read(list->ptr[i].labels, "hostname");
        if ((pair == NULL) || (strcmp(pair->value, host) != 0) ||
            (strcmp(list->ptr[i].name, "cpu_usage") != 0) || (list->ptr[i].labels.num != 2))
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(0, list->ptr[SERIES].labels.num);
    EXPECT_EQ_INT(1, list->ptr[SERIES + 1].labels.num);
    mdb_series_list_free(list);

    /* the IDs do not depend on their 32 low bits */
    index.next_id = ((mdb_metric_id_t)7 << 32) + 1;
    mdb_index_metric_t *big = mdb_index_insert(&index, "big", NULL);
    OK(big != NULL);
    EXPECT_EQ_UINT64(((mdb_metric_id_t)7 << 32) + 1, big->id);
    OK(mdb_index_find_id(&index, ((mdb_metric_id_t)7 << 32) + 1) == big);
    OK(mdb_index_find_id(&index, 1) == series[0]);
    OK(mdb_index_find_id(&index, ((mdb_metric_id_t)1 << 32) + 1) == NULL);
    OK(mdb_index_find_id(&index, (mdb_metric_id_t)7 << 32) == NULL);

    mdb_index_destroy(&index, &storage);
    mdb_storage_destroy(&storage);
    /* all the strings of the series were released */
    EXPECT_EQ_INT(0, mdb_strpool_size(strpool));
    mdb_strpool_free(strpool);

    return 0;
}

/* A series that is removed is not found, its ID is not used again, and its
 * memory is kept while it has references */
DEF_TEST(remove)
{
    mdb_strpool_t *strpool = mdb_strpool_alloc(16);
    OK(strpool != NULL);
    mdb_storage_ctx_t storage = {.type = STORAGE_TYPE_MEMORY, .mem.length = 64};
    OK(mdb_storage_init(&storage, strpool) == 0);
    mdb_index_t index = {0};
    OK(mdb_index_init(&index, strpool) == 0);

    static mdb_index_metric_t *series[SERIES];
    int fails = 0;

    for (size_t i = 0; i < SERIES; i++) {
        label_set_t labels;
        if (labels_of(&labels, i) != 0)
            fails++;
        series[i] = mdb_index_insert(&index, "cpu_usage", &labels);
        label_set_reset(&labels);
        if ((series[i] == NULL) || (mdb_storage_id_init(&storage, &series[i]->sid, 10000) != 0)) {
            fails++;
            continue;
        }
        if (mdb_storage_insert(&storage, &series[i]->sid, 1000, 10000,
                               MDB_VALUE_GAUGE_FLOAT64((double)i)) != 0)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    size_t strings = mdb_strpool_size(strpool);
    /* the name of the metric, the two names of the labels and their values */
    EXPECT_EQ_INT(1 + 2 + SERIES / 4 + 4, strings);

    /* one of every three series is removed: the ones with a reference are
     * not freed */
    size_t removed = 0;
    for (size_t i = 0; i < SERIES; i += 3) {
        mdb_index_metric_t *m = series[i];
        bool held = (i % 2) == 0;
        if (held)
            mdb_index_metric_ref(m);

        if (mdb_index_remove(&index, m) != 0)
            fails++;
        removed++;
        if (mdb_index_find_id(&index, i + 1) != NULL)
            fails++;
        /* it is not removed twice */
        if (mdb_index_remove(&index, m) != ENOENT)
            fails++;

        bool free_now = mdb_index_metric_purge(&index, &storage, m);
        if (free_now != !held)
            fails++;
        if (!m->purged || (m->name != NULL) || (m->labels.num != 0) || (m->sid.entry != NULL))
            fails++;
        if (m->id != (i + 1))
            fails++;

        if (free_now) {
            mdb_index_metric_free(m);
            series[i] = NULL;
        }
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(SERIES - removed, mdb_index_size(&index));

    /* the other ones are where they were */
    for (size_t i = 0; i < SERIES; i++) {
        label_set_t labels;
        if (labels_of(&labels, i) != 0)
            fails++;
        mdb_index_metric_t *by_id = mdb_index_find_id(&index, i + 1);
        mdb_index_metric_t *by_name = mdb_index_find(&index, "cpu_usage", &labels);
        label_set_reset(&labels);

        if ((i % 3) == 0) {
            if ((by_id != NULL) || (by_name != NULL))
                fails++;
        } else if ((by_id != series[i]) || (by_name != series[i])) {
            fails++;
        }
    }
    EXPECT_EQ_INT(0, fails);

    /* a series with the name and the labels of one that was removed is a
     * new one, with a new ID */
    label_set_t labels;
    OK(labels_of(&labels, 0) == 0);
    mdb_index_metric_t *again = mdb_index_insert(&index, "cpu_usage", &labels);
    label_set_reset(&labels);
    OK(again != NULL);
    OK(again != series[0]);
    EXPECT_EQ_UINT64(SERIES + 1, again->id);
    OK(!again->purged);
    OK(mdb_index_find_id(&index, 1) == NULL);
    OK(mdb_index_find_id(&index, SERIES + 1) == again);

    /* the last reference of a series that is purged frees it */
    for (size_t i = 0; i < SERIES; i += 6) {
        mdb_index_metric_t *m = series[i];
        if ((m == NULL) || (m->refs != 1) || !m->purged) {
            fails++;
            continue;
        }
        mdb_index_metric_ref(m);
        if (mdb_index_metric_unref(m))
            fails++;
        if (!mdb_index_metric_unref(m))
            fails++;
        mdb_index_metric_free(m);
        series[i] = NULL;
    }
    EXPECT_EQ_INT(0, fails);

    /* a reference of a series that is not purged does not free it */
    mdb_index_metric_ref(series[1]);
    OK(!mdb_index_metric_unref(series[1]));
    EXPECT_EQ_INT(0, series[1]->refs);
    OK(!mdb_index_metric_unref(series[1]));

    OK(mdb_index_remove(&index, NULL) == ENOENT);
    OK(mdb_index_remove(NULL, series[1]) == ENOENT);

    /* all the series that are left */
    for (size_t i = 0; i < SERIES; i++) {
        mdb_index_metric_t *m = series[i];
        if (m == NULL)
            continue;
        if (mdb_index_remove(&index, m) != 0)
            fails++;
        if (!mdb_index_metric_purge(&index, &storage, m))
            fails++;
        mdb_index_metric_free(m);
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(1, mdb_index_size(&index));
    OK(mdb_index_find_id(&index, SERIES + 1) == again);
    /* only the strings of the one that is left */
    EXPECT_EQ_INT(5, mdb_strpool_size(strpool));

    mdb_index_destroy(&index, &storage);
    mdb_storage_destroy(&storage);
    EXPECT_EQ_INT(0, mdb_strpool_size(strpool));
    mdb_strpool_free(strpool);

    return 0;
}

int main(void)
{
    RUN_TEST(ids);
    RUN_TEST(remove);

    END_TEST;
}
