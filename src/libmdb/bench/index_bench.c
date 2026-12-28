// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Benchmark of the reverse indexes in a database, to compare them:
 *
 *   bench_libmdb_index [hosts [metrics]]
 *
 * With every index (see mdb_index_type_t) it registers the same series, the
 * ones of some hosts with the same metrics, with a point every one, and it
 * shows the time to register them, what the index has, and the time of some
 * selectors, with their points, and of the lists of names, labels and
 * values. The indexes alone, with many more series, are measured by
 * bench_libmdb_rindex.
 *
 * Every host has all the metrics. One of every five metrics has four
 * devices, and all the series have the labels hostname and job. */

#include "ncollectd.h"
#include "libmdb/mdb.h"
#include "libmql/mql.h"
#include "libmql/node.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define TIME_START 1798000000000ULL
#define INTERVAL 10000

static size_t num_hosts = 2000;
static size_t num_metrics = 50;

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

/* The series are registered by host, like the clients do: all the series of
 * a host, and after them the ones of the next one. */
static size_t fill(mdb_t *mdb)
{
    size_t series = 0;

    for (size_t h = 0; h < num_hosts; h++) {
        char host[32];
        snprintf(host, sizeof(host), "host%zu", h);

        for (size_t m = 0; m < num_metrics; m++) {
            char metric[32];
            snprintf(metric, sizeof(metric), "metric%zu", m);
            size_t devices = (m % 5) == 0 ? 4 : 1;

            for (size_t d = 0; d < devices; d++) {
                char device[16];
                snprintf(device, sizeof(device), "dev%zu", d);

                label_set_t labels = {0};
                if (devices > 1)
                    label_set_add(&labels, true, "device", device);
                label_set_add(&labels, true, "hostname", host);
                label_set_add(&labels, true, "job", "node");

                if (mdb_insert_metric(mdb, metric, &labels, TIME_START, INTERVAL,
                                      MDB_VALUE_GAUGE_INT64((int64_t)series)) != 0) {
                    fprintf(stderr, "mdb_insert_metric failed\n");
                    exit(EXIT_FAILURE);
                }
                label_set_reset(&labels);
                series++;
            }
        }
    }

    return series;
}

/* Milliseconds of the selector, the best of some times, and its series. */
static double selector(mdb_t *mdb, const char *query, size_t *series)
{
    mql_status_t status = {0};
    if ((mql_parser(query, &status) != 0) || (status.root->kind != MQL_NODE_VECTOR)) {
        fprintf(stderr, "'%s' is not a selector: %s\n", query, status.errmsg);
        exit(EXIT_FAILURE);
    }

    double best = 0;
    for (int rep = 0; rep < 5; rep++) {
        double start = now();
        mql_timeseries_set_t *set = mdb_fetch(mdb, MQL_CF_LAST, 0, &status.root->vector.match,
                                              0, 0, TIME_START, 0);
        double elapsed = now() - start;
        if (set == NULL) {
            fprintf(stderr, "'%s' failed\n", query);
            exit(EXIT_FAILURE);
        }
        *series = set->num;
        mql_timeseries_set_free(set);
        if ((rep == 0) || (elapsed < best))
            best = elapsed;
    }

    mql_node_free(status.root);

    return best * 1e3;
}

static void bench(mdb_index_type_t type)
{
    mdb_t *mdb = mdb_alloc();
    mdb_config_t config = {.index = type};
    if ((mdb == NULL) || (mdb_config(mdb, &config) != 0) || (mdb_init(mdb) != 0)) {
        fprintf(stderr, "mdb_init failed\n");
        exit(EXIT_FAILURE);
    }

    size_t before = memory_kb();
    double start = now();
    size_t series = fill(mdb);
    double elapsed = now() - start;
    size_t after = memory_kb();

    mdb_stats_t stats = {0};
    mdb_stats(mdb, &stats);

    printf("\nindex %s\n", mdb_index_type_name(type));
    printf("  %zu series registered in %.2f s: %.2f us every one, %.0f bytes of memory "
           "every one with its first point\n", series, elapsed, elapsed / (double)series * 1e6,
           (double)(after - before) * 1024.0 / (double)series);
    printf("  %" PRIu64 " metrics, %" PRIu64 " labels, %" PRIu64 " values of the labels\n",
           stats.metrics, stats.labels, stats.label_values);
    printf("  %" PRIu64 " sets with %" PRIu64 " IDs, compressed: %.1f IDs per series\n",
           stats.index_sets, stats.index_ids, (double)stats.index_ids / (double)series);

    fflush(stdout);

    static const char *queries[] = {
        "metric7",
        "metric7{hostname=\"host77\"}",
        "metric5{hostname=\"host77\"}",
        "{hostname=\"host77\"}",
        "{hostname=\"host77\",device=\"dev2\"}",
        "{hostname=\"host77\",job=\"node\"}",
        "metric5{device=\"dev2\"}",
        "metric7{job=\"node\"}",
        "{device=\"dev2\"}",
        "{device!=\"\",hostname=\"host77\"}",
        "metric7{hostname=~\"host7.*\"}",
        "{__name__=~\"metric1.*\",hostname=\"host77\"}",
        "{__name__=~\"metric1.*\"}",
        "{hostname=~\"host77.*\"}",
    };

    for (size_t i = 0; i < (sizeof(queries) / sizeof(queries[0])); i++) {
        size_t num = 0;
        double ms = selector(mdb, queries[i], &num);
        printf("  %-46s %8zu series %10.3f ms\n", queries[i], num, ms);
    }

    char metric[] = "metric5";
    char label[] = "hostname";

    start = now();
    strlist_t *sl = mdb_get_metrics(mdb);
    elapsed = now() - start;
    printf("  %-46s %8zu names  %10.3f ms\n", "the names of the metrics",
           sl != NULL ? sl->size : 0, elapsed * 1e3);
    strlist_free(sl);

    start = now();
    sl = mdb_get_metric_label(mdb, metric);
    elapsed = now() - start;
    printf("  %-46s %8zu labels %10.3f ms\n", "the labels of metric5",
           sl != NULL ? sl->size : 0, elapsed * 1e3);
    strlist_free(sl);

    start = now();
    sl = mdb_get_metric_label_value(mdb, metric, label);
    elapsed = now() - start;
    printf("  %-46s %8zu values %10.3f ms\n", "the values of hostname in metric5",
           sl != NULL ? sl->size : 0, elapsed * 1e3);
    strlist_free(sl);

    start = now();
    mdb_stats(mdb, &stats);
    elapsed = now() - start;
    printf("  %-46s %8s        %10.3f ms\n", "the statistics", "", elapsed * 1e3);

    mdb_free(mdb);
}

int main(int argc, char **argv)
{
    if (argc > 1)
        num_hosts = (size_t)strtoull(argv[1], NULL, 10);
    if (argc > 2)
        num_metrics = (size_t)strtoull(argv[2], NULL, 10);

    if ((num_hosts < 100) || (num_metrics < 20)) {
        fprintf(stderr, "usage: %s [hosts [metrics]], with 100 hosts and 20 metrics or more\n",
                argv[0]);
        return EXIT_FAILURE;
    }

    printf("%zu hosts with %zu metrics every one\n", num_hosts, num_metrics);
    fflush(stdout);

    /* every index in its own process: its memory is not the one that the
     * index before it left */
    static const mdb_index_type_t types[] = {MDB_INDEX_METRIC, MDB_INDEX_GLOBAL};
    for (size_t i = 0; i < (sizeof(types) / sizeof(types[0])); i++) {
        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            return EXIT_FAILURE;
        }
        if (pid == 0) {
            bench(types[i]);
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
