// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Benchmark of the two reverse indexes with many series, without their
 * points:
 *
 *   bench_libmdb_rindex [hosts [metrics [metric|global]]]
 *
 * It measures the index by metric and the one of all the metrics, every one
 * in its own process, or only the one that is given.
 *
 * Every host has all the metrics, one series of every one, and the series
 * are registered host by host, like the clients do. All the series have the
 * labels hostname and job, and seven of every ten metrics a device: 2.7
 * labels per series.
 *
 * It shows the memory of the index, the time to add the series to it, the
 * time of some selectors, of the lists of labels and values of a metric,
 * and the time to remove series. The index by metric returns candidates
 * when it does not resolve all the matchers: the time of those selectors
 * has the check of every one of them, that the database does. With 15000
 * hosts and 1000 metrics they are 15 millions of series, that need 6 GiB of
 * memory. */

#include "ncollectd.h"
#include "libmdb/index.h"
#include "libmdb/rindex.h"
#include "libmdb/rindex_global.h"
#include "libmdb/storage.h"
#include "libmql/mql.h"
#include "libmql/node.h"
#include "libmql/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static size_t num_hosts = 15000;
static size_t num_metrics = 100;

static mdb_strpool_t *strpool;
static mdb_storage_ctx_t storage;
static mdb_index_t idx;
static bool global;        /* the index that is measured */
static mdb_rindex_t nidx;  /* the one by metric */
static mdb_rindex_global_t ridx; /* the one of all the metrics */

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static size_t memory_kb(void)
{
    size_t pages = 0;
    FILE *fh = fopen("/proc/self/statm", "r");
    if (fh != NULL) {
        size_t size = 0;
        if (fscanf(fh, "%zu %zu", &size, &pages) != 2)
            pages = 0;
        fclose(fh);
    }
    return pages * 4;
}

static void fail(const char *what)
{
    fprintf(stderr, "%s failed\n", what);
    exit(EXIT_FAILURE);
}

static void series_labels(label_set_t *labels, size_t host, size_t metric)
{
    char value[32];

    if ((metric % 10) < 7) {
        snprintf(value, sizeof(value), "dev%zu", metric % 4);
        label_set_add(labels, true, "device", value);
    }
    snprintf(value, sizeof(value), "host%05zu", host);
    label_set_add(labels, true, "hostname", value);
    label_set_add(labels, true, "job", "node");
}

static const mdb_rindex_stats_t *index_stats(void)
{
    return global ? &ridx.stats : &nidx.stats;
}

/* The bytes that the index has allocated: its nodes, their tables and its
 * sets, without the strings, that are of the pool. */
static void index_bytes(uint64_t *nodes, uint64_t *sets)
{
    *nodes = 0;
    *sets = 0;

    if (global) {
        *nodes = (uint64_t)ridx.label_table.size * sizeof(htable_entry_t);

        htable_iter_t liter = {0};
        mdb_rindex_global_label_t *label = NULL;
        while ((label = htable_next(&ridx.label_table, &liter)) != NULL) {
            *nodes += sizeof(*label) + (uint64_t)label->values.size * sizeof(htable_entry_t);
            *sets += mdb_metric_id_cset_memory(&label->ids);

            htable_iter_t viter = {0};
            mdb_rindex_global_value_t *value = NULL;
            while ((value = htable_next(&label->values, &viter)) != NULL) {
                *nodes += sizeof(*value);
                *sets += mdb_metric_id_cset_memory(&value->ids);
            }
        }
        return;
    }

    /* the nodes are the entries of the tables */
    *nodes = mdb_htable_memory(&nidx.name_table);

    uint32_t niter = 0;
    mdb_rindex_name_t *mcn = NULL;
    while ((mcn = mdb_htable_next(&nidx.name_table, &niter)) != NULL) {
        *nodes += mdb_htable_memory(&mcn->labels);
        *sets += mdb_metric_id_cset_memory(&mcn->ids);

        uint32_t liter = 0;
        mdb_rindex_label_t *mcl = NULL;
        while ((mcl = mdb_htable_next(&mcn->labels, &liter)) != NULL) {
            *nodes += mdb_htable_memory(&mcl->values);
            *sets += mdb_metric_id_cset_memory(&mcl->ids);

            uint32_t viter = 0;
            mdb_rindex_label_value_t *mclv = NULL;
            while ((mclv = mdb_htable_next(&mcl->values, &viter)) != NULL)
                *sets += mdb_metric_id_cset_memory(&mclv->ids);
        }
    }
}

static const char *series_label(const mdb_index_metric_t *m, const char *name)
{
    for (size_t i = 0; i < m->labels.num; i++) {
        if (strcmp(m->labels.ptr[i].name->str, name) == 0)
            return m->labels.ptr[i].value->str;
    }
    return NULL;
}

/* The series of a selector. When the index by metric gives candidates, all
 * the matchers are checked in every one, like the database does. */
static int index_search(mdb_metric_id_set_t *ids, const metric_match_t *match)
{
    if (global)
        return mdb_rindex_global_search(&ridx, &idx, ids, match);

    bool exact = false;
    int status = mdb_rindex_search(&nidx, ids, match, &exact);
    if ((status != 0) || exact)
        return status;

    uint32_t kept = 0;
    for (uint32_t i = 0; i < ids->num; i++) {
        const mdb_index_metric_t *m = mdb_index_find_id(&idx, ids->ptr[i]);
        bool matches = m != NULL;

        for (size_t j = 0; matches && (match->name != NULL) && (j < match->name->num); j++)
            matches = mql_match_value(match->name->ptr[j], m->name->str);
        for (size_t j = 0; matches && (match->labels != NULL) && (j < match->labels->num); j++) {
            const metric_match_pair_t *pair = match->labels->ptr[j];
            matches = mql_match_value(pair, series_label(m, pair->name));
        }

        if (matches)
            ids->ptr[kept++] = ids->ptr[i];
    }
    ids->num = kept;

    return 0;
}

/* Milliseconds of the search of a selector, the best of some times, and
 * the series that it finds. */
static void selector(const char *what, const char *query)
{
    mql_status_t status = {0};
    if ((mql_parser(query, &status) != 0) || (status.root->kind != MQL_NODE_VECTOR)) {
        fprintf(stderr, "'%s' is not a selector: %s\n", query, status.errmsg);
        exit(EXIT_FAILURE);
    }

    mdb_metric_id_set_t ids = {0};
    double best = 0;
    for (int rep = 0; rep < 7; rep++) {
        double start = now();
        if (index_search(&ids, &status.root->vector.match) != 0)
            fail("mdb_rindex_search");
        double elapsed = now() - start;
        if ((rep == 0) || (elapsed < best))
            best = elapsed;
    }

    printf("  %-44s %9" PRIu32 " series %10.3f ms  %s\n", query, ids.num, best * 1e3, what);
    fflush(stdout);

    mdb_metric_id_set_destroy(&ids);
    mql_node_free(status.root);
}

/* Remove the series of some hosts, that are one after another in the IDs,
 * or one series of every step ones. */
static void removal(const char *what, size_t first, size_t num, size_t step)
{
    mdb_metric_id_set_t ids = {0};

    for (size_t i = 0; i < num; i++) {
        if (mdb_metric_id_set_append(&ids, (mdb_metric_id_t)(first + i * step)) != 0)
            fail("mdb_metric_id_set_append");
    }

    uint64_t before = index_stats()->ids;
    double start = now();
    if ((global ? mdb_rindex_global_remove(&ridx, &idx,
                                           &ids) : mdb_rindex_remove(&nidx, &idx, &ids)) != 0)
        fail("mdb_rindex_remove");
    double elapsed = now() - start;

    printf("  %-44s %9" PRIu32 " series %10.3f ms  %" PRIu64 " IDs removed\n", what, ids.num,
           elapsed * 1e3, before - index_stats()->ids);
    fflush(stdout);

    mdb_metric_id_set_destroy(&ids);
}

static void bench(void)
{
    size_t series = num_hosts * num_metrics;

    printf("\nindex %s\n", global ? "global" : "metric");
    fflush(stdout);

    strpool = mdb_strpool_alloc(1024);
    storage = (mdb_storage_ctx_t){.type = STORAGE_TYPE_MEMORY, .mem.length = 64};
    if ((strpool == NULL) || (mdb_storage_init(&storage, strpool) != 0) ||
        (mdb_index_init(&idx, strpool) != 0) ||
        ((global ? mdb_rindex_global_init(&ridx, strpool) : mdb_rindex_init(&nidx, strpool)) != 0))
        fail("init");

    /* the series, to add them to the reverse index as the database does:
     * with the series that the index of the series has */
    mdb_index_metric_t **all = malloc(series * sizeof(*all));
    if (all == NULL)
        fail("malloc");
    memset(all, 0, series * sizeof(*all));

    /* The series, in the index of the series: the reverse index is filled
     * after it, to know what is of every one */
    size_t labels = 0;
    size_t before = memory_kb();
    double start = now();
    for (size_t h = 0; h < num_hosts; h++) {
        for (size_t m = 0; m < num_metrics; m++) {
            char metric[32];
            snprintf(metric, sizeof(metric), "metric%zu", m);

            label_set_t set = {0};
            series_labels(&set, h, m);
            labels += set.num;
            mdb_index_metric_t *im = mdb_index_insert(&idx, metric, &set);
            if ((im == NULL) || (im->id != (mdb_metric_id_t)(h * num_metrics + m + 1)))
                fail("mdb_index_insert");
            all[h * num_metrics + m] = im;
            label_set_reset(&set);
        }
    }
    double elapsed = now() - start;
    size_t after = memory_kb();

    printf("the index of the series: %.2f s, %.2f us and %.0f bytes every one, with %.2f "
           "labels\n", elapsed, elapsed / (double)series * 1e6,
           (double)(after - before) * 1024.0 / (double)series, (double)labels / (double)series);
    fflush(stdout);

    /* The reverse index, with the series in the order of their IDs: the
     * one in which they are registered, and the one of the catalog */
    before = memory_kb();
    start = now();
    for (size_t i = 0; i < series; i++) {
        const mdb_index_metric_t *im = all[i];
        int status = 0;

        if (global) {
            /* with its strings: this index searches them */
            label_pair_t pairs[8];
            if (im->labels.num > STATIC_ARRAY_SIZE(pairs))
                fail("labels");
            for (size_t l = 0; l < im->labels.num; l++) {
                pairs[l].name = im->labels.ptr[l].name->str;
                pairs[l].value = im->labels.ptr[l].value->str;
            }
            label_set_t set = {.ptr = pairs, .num = im->labels.num};
            status = mdb_rindex_global_insert(&ridx, im->id, im->name->str, &set);
        } else {
            /* with its references: they are the keys of the tables */
            status = mdb_rindex_insert_refs(&nidx, im->id, im->name, im->labels.ptr,
                                            im->labels.num);
        }
        if (status != 0)
            fail("mdb_rindex_insert");
    }
    elapsed = now() - start;
    after = memory_kb();
    free(all);

    uint64_t nodes = 0;
    uint64_t sets = 0;
    index_bytes(&nodes, &sets);
    const mdb_rindex_stats_t *stats = index_stats();

    printf("the reverse index: %.2f s, %.2f us every series\n", elapsed,
           elapsed / (double)series * 1e6);
    printf("  %" PRIu64 " metrics, %" PRIu64 " nodes of labels, %" PRIu64 " of values, %" PRIu64
           " sets with %" PRIu64 " IDs: %.2f IDs per series\n", stats->metrics, stats->labels,
           stats->values, stats->sets, stats->ids, (double)stats->ids / (double)series);
    printf("  bytes per series: %.2f of the sets, %.2f of the nodes, %.1f of memory of the "
           "process (the IDs in arrays would be %.1f)\n", (double)sets / (double)series,
           (double)nodes / (double)series, (double)(after - before) * 1024.0 / (double)series,
           (double)stats->ids * 8.0 / (double)series);
    fflush(stdout);

    /* The selectors. The regular expressions of the hosts match 100, 1000,
     * a third and all the hosts, when they are 15000. */
    printf("selectors\n");
    selector("a metric", "metric7");
    selector("a series", "metric7{hostname=\"host00077\"}");
    selector("a host", "{hostname=\"host00077\"}");
    selector("a host and all the series", "{hostname=\"host00077\",job=\"node\"}");
    /* its IDs are the last ones of the sets of all the series */
    char query[128];
    snprintf(query, sizeof(query), "{hostname=\"host%05zu\",job=\"node\"}", num_hosts - 1);
    selector("the last host and all the series", query);
    selector("a host and a device", "{hostname=\"host00077\",device=\"dev2\"}");
    selector("a metric and a device", "metric5{device=\"dev1\"}");
    selector("a device", "{device=\"dev2\"}");
    /* two sets with most of the series: none of them is skipped */
    selector("the series with a device", "{job=\"node\",device!=\"\"}");
    selector("regex, 100 hosts", "metric7{hostname=~\"host000..\"}");
    selector("regex, 1000 hosts", "metric7{hostname=~\"host00...\"}");
    selector("regex, a third of the hosts", "metric7{hostname=~\"host0[0-4]...\"}");
    selector("regex, all the hosts", "metric7{hostname=~\"host.*\"}");
    selector("not a host", "metric7{hostname!=\"host00077\"}");
    selector("not two hosts", "metric7{hostname!=(\"host00077\",\"host00078\")}");
    selector("not regex, 100 hosts", "metric7{hostname!~\"host000..\"}");
    selector("not regex, a third of the hosts", "metric7{hostname!~\"host0[0-4]...\"}");
    selector("a metric without device", "metric7{device=\"\"}");
    selector("a metric with device", "metric5{device!=\"\"}");
    selector("a host, the series without device", "{hostname=\"host00077\",device=\"\"}");
    selector("regex of 11 names, a host", "{__name__=~\"metric1.?\",hostname=\"host00077\"}");
    selector("regex of 11 names", "{__name__=~\"metric1.?\"}");
    selector("regex, 10 hosts, all the metrics", "{hostname=~\"host0007.\"}");
    selector("a list of 3 hosts", "metric7{hostname=(\"host00077\",\"host00078\",\"nope\")}");

    /* What the checks of the candidates cost at least: to reach the series
     * of a metric by their IDs, and to read their labels */
    mdb_metric_id_set_t metric_ids = {0};
    start = now();
    if ((global ? mdb_rindex_global_metric_ids(&ridx, "metric7", &metric_ids)
                : mdb_rindex_metric_ids(&nidx, "metric7", &metric_ids)) != 0)
        fail("mdb_rindex_metric_ids");
    elapsed = now() - start;
    printf("  %-44s %9" PRIu32 " series %10.3f ms  %s\n", "the IDs of metric7", metric_ids.num,
           elapsed * 1e3, "decoded, like the flush does");
    const mdb_metric_id_set_t *mids = &metric_ids;
    for (int labels_too = 0; labels_too < 2; labels_too++) {
        double best = 0;
        size_t sum = 0;
        for (int rep = 0; rep < 7; rep++) {
            start = now();
            for (uint32_t i = 0; i < mids->num; i++) {
                mdb_index_metric_t *m = mdb_index_find_id(&idx, mids->ptr[i]);
                if (m == NULL)
                    fail("mdb_index_find_id");
                sum += m->labels.num;
                if (labels_too)
                    sum += (uintptr_t)m->labels.ptr[m->labels.num - 1].value & 1;
            }
            elapsed = now() - start;
            if ((rep == 0) || (elapsed < best))
                best = elapsed;
        }
        printf("  %-44s %9" PRIu32 " series %10.3f ms  %s\n",
               labels_too ? "the series of metric7, and their labels" : "the series of metric7",
               mids->num, best * 1e3, sum > 0 ? "by their IDs" : "");
    }

    mdb_metric_id_set_destroy(&metric_ids);

    printf("lists\n");
    start = now();
    strlist_t *sl = global ? mdb_rindex_global_get_metrics(&ridx) : mdb_rindex_get_metrics(&nidx);
    elapsed = now() - start;
    printf("  %-44s %9zu names  %10.3f ms\n", "the names of the metrics",
           sl != NULL ? sl->size : 0, elapsed * 1e3);
    strlist_free(sl);

    start = now();
    sl = global ? mdb_rindex_global_get_metric_labels(&ridx, &idx, "metric5")
                : mdb_rindex_get_metric_labels(&nidx, "metric5");
    elapsed = now() - start;
    printf("  %-44s %9zu labels %10.3f ms\n", "the labels of metric5",
           sl != NULL ? sl->size : 0, elapsed * 1e3);
    strlist_free(sl);

    start = now();
    sl = global ? mdb_rindex_global_get_metric_label_value(&ridx, &idx, "metric5", "hostname")
                : mdb_rindex_get_metric_label_value(&nidx, "metric5", "hostname");
    elapsed = now() - start;
    printf("  %-44s %9zu values %10.3f ms\n", "the values of hostname in metric5",
           sl != NULL ? sl->size : 0, elapsed * 1e3);
    strlist_free(sl);
    fflush(stdout);

    /* The series of a host, of 100 hosts, and one of every 100 series:
     * every set that has them is walked once */
    printf("removals\n");
    removal("the series of a host", 1, num_metrics, 1);
    removal("the series of 100 hosts", 100 * num_metrics + 1, 100 * num_metrics, 1);
    removal("one of every 100 series", 300 * num_metrics + 1,
            (series - 300 * num_metrics) / 100, 100);

    selector("a metric, after the removals", "metric7");

    if (global)
        mdb_rindex_global_destroy(&ridx);
    else
        mdb_rindex_destroy(&nidx);
    mdb_index_destroy(&idx, &storage);
    mdb_storage_destroy(&storage);
    mdb_strpool_free(strpool);
}

int main(int argc, char **argv)
{
    bool both = true;

    if (argc > 1)
        num_hosts = (size_t)strtoull(argv[1], NULL, 10);
    if (argc > 2)
        num_metrics = (size_t)strtoull(argv[2], NULL, 10);
    if (argc > 3) {
        both = false;
        global = strcmp(argv[3], "global") == 0;
        if (!global && (strcmp(argv[3], "metric") != 0))
            num_hosts = 0;
    }

    if ((num_hosts < 1000) || (num_hosts > 99999) || (num_metrics < 20)) {
        fprintf(stderr, "usage: %s [hosts [metrics [metric|global]]], with 1000 to 99999 hosts "
                        "and 20 metrics or more\n", argv[0]);
        return EXIT_FAILURE;
    }

    printf("%zu hosts with %zu metrics every one: %zu series\n", num_hosts, num_metrics,
           num_hosts * num_metrics);
    fflush(stdout);

    if (!both) {
        bench();
        return EXIT_SUCCESS;
    }

    /* every index in its own process: its memory is not the one that the
     * index before it left */
    for (int i = 0; i < 2; i++) {
        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            return EXIT_FAILURE;
        }
        if (pid == 0) {
            global = i == 1;
            bench();
            fflush(stdout);
            _exit(EXIT_SUCCESS);
        }

        int status = 0;
        if ((waitpid(pid, &status, 0) != pid) || !WIFEXITED(status) ||
            (WEXITSTATUS(status) != EXIT_SUCCESS))
            return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
}
