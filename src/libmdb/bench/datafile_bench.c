// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Benchmark of the data files with many series: what the directory and the
 * present series need per series, and the time to write a file, to open it
 * and to find a series in it.
 *
 *   bench_libmdb_datafile [series [points [hosts [path]]]]
 *
 * It writes a file with a strip per series, every one with this number of
 * points every 10 seconds, or less if they do not fit in a day, in the
 * directory of path ("." by default). The
 * series are the ones of these hosts, that have the same metrics and were
 * registered at the same time: in a metric the IDs of two hosts are not
 * one after another.
 *
 * The times that are "cold" are after asking the system to forget the pages
 * of the file (posix_fadvise): where it cannot do it they are as the other
 * ones.
 */

#include "ncollectd.h"
#include "libmdb/datafile.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PARTITION_START 1798675200000ULL
#define PARTITION_DAY 86400000ULL
#define BLOCK_POINTS 1024

static uint64_t rnd_state = 0x9e3779b97f4a7c15ULL;

static uint64_t rnd(void)
{
    rnd_state ^= rnd_state << 13;
    rnd_state ^= rnd_state >> 7;
    rnd_state ^= rnd_state << 17;
    return rnd_state;
}

static double now(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);

    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void fail(const char *what, int status)
{
    fprintf(stderr, "%s: %s\n", what, strerror(status));
    exit(1);
}

/* Ask the system to forget the pages of the file. */
static void forget(const char *path)
{
    mdb_io_file_t *file = NULL;

    if (mdb_io_open(mdb_io_posix(), path, MDB_IO_READ, &file) != 0)
        return;

    mdb_io_advise(file, 0, 0, MDB_IO_ADVISE_DONTNEED);
    mdb_io_close(file);
}

static int present_count(void *ctx, __attribute__((unused)) uint64_t id,
                         __attribute__((unused)) uint64_t last)
{
    (*(uint64_t *)ctx)++;

    return 0;
}

/* The key of a series: the metric number metric of the host number host. */
static mdb_datafile_key_t series_key(uint64_t host, uint64_t metric, uint64_t metrics)
{
    /* every host registered its metrics in its own order */
    return (mdb_datafile_key_t){.metric = (uint32_t)(metric + 1),
                                .id = 1 + host * metrics + (metric * 7919 + host * 31) % metrics};
}

/* Find num series at random, and read their strips if read is set. Returns
 * the seconds. */
static double find_series(mdb_datafile_t *df, uint64_t hosts, uint64_t metrics, size_t num,
                          bool read)
{
    mdb_datafile_cursor_t *cursor = malloc(sizeof(*cursor));
    uint8_t *buf = NULL;
    size_t buf_size = 0;

    if (cursor == NULL)
        fail("malloc", ENOMEM);

    mdb_datafile_cursor_init(cursor, df);

    double start = now();
    for (size_t i = 0; i < num; i++) {
        mdb_datafile_key_t key = series_key(rnd() % hosts, rnd() % metrics, metrics);

        int status = mdb_datafile_cursor_find(cursor, key.metric, key.id);
        if (status != 0)
            fail("mdb_datafile_cursor_find", status);

        if (read) {
            mdb_datafile_strip_t strip;
            status = mdb_datafile_strip_read(cursor, &buf, &buf_size, &strip);
            if (status != 0)
                fail("mdb_datafile_strip_read", status);
        }
    }
    double seconds = now() - start;

    free(buf);
    free(cursor);

    return seconds;
}

int main(int argc, char **argv)
{
    uint64_t series = argc > 1 ? strtoull(argv[1], NULL, 10) : 1000000;
    uint64_t points = argc > 2 ? strtoull(argv[2], NULL, 10) : 120;
    uint64_t hosts = argc > 3 ? strtoull(argv[3], NULL, 10) : 1000;
    const char *dir = argc > 4 ? argv[4] : ".";

    if ((series == 0) || (points == 0) || (hosts == 0) || (hosts > series) ||
        (points > (PARTITION_DAY / 1000))) {
        fprintf(stderr, "Usage: %s [series [points [hosts [path]]]]\n", argv[0]);
        return 2;
    }

    uint64_t metrics = series / hosts;
    series = metrics * hosts;

    /* all the points of a series are in the day of the file */
    uint64_t step = (PARTITION_DAY - 20000) / points - 5;
    if (step > 10000)
        step = 10000;

    char tmp_path[512];
    char path[512];
    snprintf(tmp_path, sizeof(tmp_path), "%s/bench_datafile.tmp", dir);
    snprintf(path, sizeof(path), "%s/bench_datafile.dat", dir);

    mdb_io_t *io = mdb_io_posix();
    mdb_datafile_params_t params = {.seq_min = 1, .seq_max = 1,
                                    .partition_start = PARTITION_START,
                                    .partition_duration = PARTITION_DAY,
                                    .created = PARTITION_START};

    printf("%" PRIu64 " series: %" PRIu64 " metrics of %" PRIu64 " hosts, %" PRIu64
           " points per series\n\n", series, metrics, hosts, points);

    /* Write the file: the series of every metric, sorted by ID */
    uint64_t *times = malloc(BLOCK_POINTS * sizeof(*times));
    mdb_point_value_t *values = malloc(BLOCK_POINTS * sizeof(*values));
    uint64_t *ids = malloc(hosts * sizeof(*ids));
    if ((times == NULL) || (values == NULL) || (ids == NULL))
        fail("malloc", ENOMEM);

    mdb_datafile_writer_t *writer = NULL;
    int status = mdb_datafile_writer_open(io, tmp_path, &params, &writer);
    if (status != 0)
        fail(tmp_path, status);

    double start = now();
    double encode = 0;
    for (uint64_t metric = 0; metric < metrics; metric++) {
        /* its IDs grow with the host */
        for (uint64_t host = 0; host < hosts; host++)
            ids[host] = series_key(host, metric, metrics).id;

        for (uint64_t host = 0; host < hosts; host++) {
            mdb_datafile_writer_strip(writer, (uint32_t)(metric + 1), ids[host], 10000);

            uint64_t time = PARTITION_START + rnd() % 10000;
            uint64_t value = rnd() % 1000000;
            for (uint64_t done = 0; done < points;) {
                size_t num = (points - done) < BLOCK_POINTS ? (size_t)(points - done)
                                                            : BLOCK_POINTS;
                for (size_t i = 0; i < num; i++) {
                    times[i] = time;
                    values[i].uint64 = value;
                    time += step + rnd() % 5;
                    value += rnd() % 5000;
                }

                double encode_start = now();
                mdb_block_t *block = mdb_block_encode(MDB_VALUE_TYPE_COUNTER_UINT64, num, times,
                                                      values);
                encode += now() - encode_start;
                if (block == NULL)
                    fail("mdb_block_encode", errno);

                mdb_block_view_t view = mdb_block_view(block);
                mdb_datafile_writer_block(writer, &view);
                free(block);
                done += num;
            }
        }
    }

    mdb_datafile_info_t info;
    status = mdb_datafile_writer_finish(writer, true, path, &info);
    if (status != 0)
        fail("mdb_datafile_writer_finish", status);
    double write_time = now() - start;

    free(times);
    free(values);
    free(ids);

    uint64_t strips_bytes = info.dir_offset - DATAFILE_PAGE;
    printf("file                 %12" PRIu64 " bytes, %.2f bytes per point\n", info.size,
           (double)info.size / (double)info.points);
    printf("strips               %12" PRIu64 " bytes, %.1f per series\n", strips_bytes,
           (double)strips_bytes / (double)series);
    printf("directory            %12" PRIu64 " bytes, %.2f per series, %" PRIu64 " pages with %.0f "
           "series\n", info.dir_pages * DATAFILE_PAGE,
           (double)(info.dir_pages * DATAFILE_PAGE) / (double)series, info.dir_pages,
           (double)series / (double)info.dir_pages);
    printf("first keys           %12" PRIu64 " bytes: what is in memory of a file\n",
           info.dir_pages * 12);
    printf("present series       %12" PRIu64 " bytes, %.2f per series\n", info.present_size,
           (double)info.present_size / (double)series);
    printf("\nwrite                %8.2f s, %.2f M series per second, %.0f MB/s; %.2f s of them "
           "to encode the blocks\n", write_time, (double)series / write_time / 1e6,
           (double)info.size / write_time / 1e6, encode);

    /* Open it */
    mdb_datafile_t *df = NULL;
    forget(path);
    start = now();
    status = mdb_datafile_open(io, path, NULL, &df);
    if (status != 0)
        fail("mdb_datafile_open", status);
    printf("open, cold           %8.2f ms\n", (now() - start) * 1e3);
    mdb_datafile_close(df);

    start = now();
    status = mdb_datafile_open(io, path, NULL, &df);
    if (status != 0)
        fail("mdb_datafile_open", status);
    printf("open                 %8.2f ms\n", (now() - start) * 1e3);

    /* The present series: what is read of every file when the database
     * starts */
    uint64_t count = 0;
    forget(path);
    start = now();
    status = mdb_datafile_present(df, present_count, &count);
    if ((status != 0) || (count != series))
        fail("mdb_datafile_present", status);
    double seconds = now() - start;
    printf("present series, cold %8.2f ms, %.0f MB/s\n", seconds * 1e3,
           (double)info.present_size / seconds / 1e6);

    count = 0;
    start = now();
    mdb_datafile_present(df, present_count, &count);
    seconds = now() - start;
    printf("present series       %8.2f ms, %.1f M series per second\n", seconds * 1e3,
           (double)series / seconds / 1e6);

    /* A series by its key: with the directory in the file, and in memory */
    /* the same series the first time, cold, and the second one */
    enum { FINDS = 20000 };
    uint64_t seed = rnd_state;
    forget(path);
    seconds = find_series(df, hosts, metrics, FINDS, false);
    printf("\nfind, cold           %8.2f us per series: a page of the directory is read\n",
           seconds / FINDS * 1e6);
    rnd_state = seed;
    seconds = find_series(df, hosts, metrics, FINDS, false);
    printf("find                 %8.2f us per series\n", seconds / FINDS * 1e6);

    forget(path);
    rnd_state = seed;
    seconds = find_series(df, hosts, metrics, FINDS, true);
    printf("find and read, cold  %8.2f us per series: and its strip\n", seconds / FINDS * 1e6);
    rnd_state = seed;
    seconds = find_series(df, hosts, metrics, FINDS, true);
    printf("find and read        %8.2f us per series\n", seconds / FINDS * 1e6);

    forget(path);
    start = now();
    status = mdb_datafile_load_directory(df);
    if (status != 0)
        fail("mdb_datafile_load_directory", status);
    seconds = now() - start;
    printf("\ndirectory in memory  %8.2f ms to read it, cold, %.0f MB/s\n", seconds * 1e3,
           (double)(info.dir_pages * DATAFILE_PAGE) / seconds / 1e6);
    rnd_state = seed;
    seconds = find_series(df, hosts, metrics, FINDS, false);
    printf("find                 %8.2f us per series\n", seconds / FINDS * 1e6);
    forget(path);
    rnd_state = seed;
    seconds = find_series(df, hosts, metrics, FINDS, true);
    printf("find and read, cold  %8.2f us per series\n", seconds / FINDS * 1e6);
    rnd_state = seed;
    seconds = find_series(df, hosts, metrics, FINDS, true);
    printf("find and read        %8.2f us per series\n", seconds / FINDS * 1e6);

    /* The series of a metric, that are together: all the hosts */
    mdb_datafile_cursor_t *cursor = malloc(sizeof(*cursor));
    uint8_t *buf = NULL;
    size_t buf_size = 0;
    if (cursor == NULL)
        fail("malloc", ENOMEM);
    mdb_datafile_cursor_init(cursor, df);
    forget(path);
    for (int pass = 0; pass < 2; pass++) {
        uint32_t metric = (uint32_t)(1 + rnd() % metrics);
        uint64_t found = 0;
        uint64_t bytes = 0;

        start = now();
        status = mdb_datafile_cursor_seek(cursor, metric, 0);
        while ((status == 0) && (cursor->key.metric == metric)) {
            mdb_datafile_strip_t strip;
            status = mdb_datafile_strip_read(cursor, &buf, &buf_size, &strip);
            if (status != 0)
                break;
            found++;
            bytes += cursor->size;
            status = mdb_datafile_cursor_next(cursor);
        }
        if (((status != 0) && (status != ENOENT)) || (found != hosts))
            fail("the series of a metric", status);
        seconds = now() - start;
        printf("a metric%s      %8.2f ms: %" PRIu64 " series, %" PRIu64 " bytes\n",
               pass == 0 ? ", cold" : "      ", seconds * 1e3, found, bytes);
    }
    free(buf);
    free(cursor);
    mdb_datafile_close(df);

    /* Read and check all of it */
    forget(path);
    start = now();
    status = mdb_datafile_check(io, path, NULL, NULL, NULL);
    if (status != 0)
        fail("mdb_datafile_check", status);
    seconds = now() - start;
    printf("\ncheck, cold          %8.2f s, %.0f MB/s, %.1f M points per second\n", seconds,
           (double)info.size / seconds / 1e6, (double)info.points / seconds / 1e6);

    mdb_io_unlink(io, path);

    return 0;
}
