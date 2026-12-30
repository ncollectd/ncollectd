// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Fuzzer of the reader of the segments of the WAL: it reads bytes that are
 * not the ones that were written, and it must not crash, hang, nor read or
 * write out of its memory (see fuzz.h).
 *
 * An input is the file of a segment. What is read of it is the same when
 * it is read again, and when the segment is ended where the reader says
 * that its records end: it is what a database does when it starts.
 */

#include "ncollectd.h"
#include "libmdb/test/io_mem.h"
#include "libmdb/le.h"
#include "libmdb/mdb.h"
#include "libmdb/wal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define FUZZ_CHECK(cond)                                                             \
    do {                                                                             \
        if (!(cond)) {                                                               \
            fprintf(stderr, "wal_fuzz: %s is not true (line %d)\n", #cond, __LINE__); \
            abort();                                                                 \
        }                                                                            \
    } while (0)

/* What is read of a segment */
typedef struct {
    uint64_t records;
    uint64_t points;
    uint64_t hash;
} fuzz_read_t;

static void fuzz_add(fuzz_read_t *read, const void *data, size_t size)
{
    const uint8_t *bytes = data;

    for (size_t i = 0; i < size; i++) {
        read->hash ^= bytes[i];
        read->hash *= 0x100000001b3ULL;
    }
}

static int fuzz_points(void *ctx, size_t n, const uint64_t *ids, const uint64_t *times,
                       const uint64_t *types, const uint64_t *intervals, const uint64_t *values)
{
    fuzz_read_t *read = ctx;

    FUZZ_CHECK((n > 0) && (n <= WAL_POINTS_MAX));
    read->records++;
    read->points += n;
    fuzz_add(read, ids, n * sizeof(*ids));
    fuzz_add(read, times, n * sizeof(*times));
    fuzz_add(read, types, n * sizeof(*types));
    fuzz_add(read, intervals, n * sizeof(*intervals));
    fuzz_add(read, values, n * sizeof(*values));

    return 0;
}

static int fuzz_series(void *ctx, uint64_t id, uint32_t metric, const char *name,
                       uint64_t created, const mdb_catalog_label_t *labels, size_t labels_num)
{
    fuzz_read_t *read = ctx;

    FUZZ_CHECK((id != 0) && (metric != 0));
    read->records++;
    fuzz_add(read, &id, sizeof(id));
    fuzz_add(read, &created, sizeof(created));
    fuzz_add(read, name, strlen(name) + 1);
    for (size_t i = 0; i < labels_num; i++) {
        fuzz_add(read, labels[i].name, strlen(labels[i].name) + 1);
        fuzz_add(read, labels[i].value, strlen(labels[i].value) + 1);
    }

    return 0;
}

static int fuzz_removal(void *ctx, uint64_t id, uint64_t time)
{
    fuzz_read_t *read = ctx;

    FUZZ_CHECK(id != 0);
    read->records++;
    fuzz_add(read, &id, sizeof(id));
    fuzz_add(read, &time, sizeof(time));

    return 0;
}

static int fuzz_family(void *ctx, const char *name, uint8_t type, const char *unit,
                       const char *help)
{
    fuzz_read_t *read = ctx;

    read->records++;
    fuzz_add(read, &type, sizeof(type));
    fuzz_add(read, name, strlen(name) + 1);
    fuzz_add(read, unit, strlen(unit) + 1);
    fuzz_add(read, help, strlen(help) + 1);

    return 0;
}

static int fuzz_states(void *ctx, uint64_t id, uint32_t first, uint64_t time,
                       const mdb_catalog_label_t *states, size_t states_num)
{
    fuzz_read_t *read = ctx;

    /* the bits of a mask of 64 */
    FUZZ_CHECK((id != 0) && (states_num > 0) && (first < WAL_STATES_MAX) &&
               (states_num <= (WAL_STATES_MAX - first)));
    read->records++;
    fuzz_add(read, &id, sizeof(id));
    fuzz_add(read, &first, sizeof(first));
    fuzz_add(read, &time, sizeof(time));
    for (size_t i = 0; i < states_num; i++) {
        FUZZ_CHECK(states[i].value == NULL);
        fuzz_add(read, states[i].name, strlen(states[i].name) + 1);
    }

    return 0;
}

static const mdb_wal_reader_t fuzz_reader = {
    .points = fuzz_points,
    .series = fuzz_series,
    .removal = fuzz_removal,
    .family = fuzz_family,
    .states = fuzz_states,
};

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    /* the segment that its header says: it is in the name of its file */
    uint64_t seq = size >= WAL_HEADER_SIZE ? mdb_le64_get(data + 32) : 1;
    if (seq == 0)
        seq = 1;

    mdb_io_t *io = mdb_io_mem_new();
    if (io == NULL)
        return 0;

    char path[128];
    mdb_io_file_t *file = NULL;
    if ((mdb_io_mkdir(io, "db") != 0) || (mdb_io_mkdir(io, "db/wal") != 0) ||
        (mdb_wal_path("db", seq, path, sizeof(path)) != 0) ||
        (mdb_io_open(io, path, MDB_IO_WRITE | MDB_IO_CREATE, &file) != 0)) {
        mdb_io_mem_free(io);
        return 0;
    }
    int status = mdb_io_pwrite(file, data, size, 0);
    mdb_io_close(file);

    fuzz_read_t first = {0};
    mdb_wal_read_t info = {0};
    if ((status == 0) && (mdb_wal_read(io, "db", NULL, seq, &fuzz_reader, &first, &info) == 0)) {
        FUZZ_CHECK(info.seq == seq);
        FUZZ_CHECK(info.size == size);
        FUZZ_CHECK((info.valid >= WAL_HEADER_SIZE) && (info.valid <= info.size));
        /* the definition of a list is a record that has no function */
        FUZZ_CHECK(info.records >= first.records);
        FUZZ_CHECK(info.points == first.points);
        FUZZ_CHECK(mdb_wal_segment_check(io, "db", info.uuid, seq) == 0);

        /* the same without the functions */
        mdb_wal_read_t again = {0};
        FUZZ_CHECK(mdb_wal_read_file(io, path, info.uuid, 0, NULL, NULL, &again) == 0);
        FUZZ_CHECK((again.records == info.records) && (again.points == info.points) &&
                   (again.valid == info.valid) && (again.closed == info.closed));

        /* One without its close is ended there: the same records, and its
         * close. What is after the close of one that has it is not read. */
        if (!info.closed)
            FUZZ_CHECK(mdb_wal_segment_end(io, "db", seq, info.valid) == 0);
        fuzz_read_t second = {0};
        mdb_wal_read_t ended = {0};
        FUZZ_CHECK(mdb_wal_read(io, "db", info.uuid, seq, &fuzz_reader, &second, &ended) == 0);
        FUZZ_CHECK(ended.closed && (info.closed || (ended.valid == ended.size)));
        FUZZ_CHECK((second.records == first.records) && (second.points == first.points) &&
                   (second.hash == first.hash));
    }

    FUZZ_CHECK(mdb_io_mem_open_files(io) == 0);
    mdb_io_mem_free(io);

    return 0;
}

#ifdef WAL_FUZZ_MAIN

/* The fuzzer of the program (see fuzz.h) */

static size_t fuzz_place(const uint8_t *data, size_t size);

#define FUZZ_PAGE 4096
#include "libtest/fuzz.h"

/* One of every three changes is in the first bytes: the header of the
 * segment and its first records, that have what the other ones need. */
static size_t fuzz_place(__attribute__((unused)) const uint8_t *data, size_t size)
{
    if ((size > 160) && ((fuzz_rnd() % 3) == 0))
        return (size_t)(fuzz_rnd() % 160);

    return fuzz_place_any(size);
}

enum { FUZZ_LISTS = 3, FUZZ_LIST_MAX = 400 };

/* A segment that is right, with this number of records of all the kinds,
 * and with its close or without it. */
static bool fuzz_seed(size_t records, bool closed)
{
    static const uint8_t uuid[WAL_UUID_SIZE] = {1, 2, 3, 4, 5, 6, 7, 8,
                                                9, 10, 11, 12, 13, 14, 15, 16};
    static const size_t list_sizes[FUZZ_LISTS] = {1, 40, FUZZ_LIST_MAX};
    static uint64_t prev[FUZZ_LISTS][FUZZ_LIST_MAX];
    static uint64_t ids[FUZZ_LIST_MAX];
    static uint64_t times[FUZZ_LIST_MAX];
    static uint64_t intervals[FUZZ_LIST_MAX];
    static uint64_t values[FUZZ_LIST_MAX];
    static uint8_t types[FUZZ_LIST_MAX];
    mdb_wal_list_t lists[FUZZ_LISTS];
    uint64_t seq = 1 + fuzz_rnd() % 1000;
    mdb_wal_t *wal = NULL;
    bool added = false;

    memset(prev, 0, sizeof(prev));
    for (size_t l = 0; l < FUZZ_LISTS; l++)
        lists[l] = (mdb_wal_list_t){.prev = prev[l]};

    mdb_io_t *io = mdb_io_mem_new();
    if (io == NULL)
        return false;

    if ((mdb_io_mkdir(io, "db") == 0) && (mdb_io_mkdir(io, "db/wal") == 0) &&
        (mdb_wal_segment_create(io, "db", uuid, seq) == 0) &&
        (mdb_wal_open(io, "db", uuid, seq, 0, &wal) == 0)) {
        for (size_t i = 0; i < records; i++) {
            char value[600];
            size_t value_size = 1 + (size_t)(fuzz_rnd() % ((i % 9) == 0 ? 590 : 30));
            memset(value, 'a' + (int)(i % 26), value_size);
            value[value_size] = '\0';
            mdb_catalog_label_t labels[] = {{"hostname", value}, {"job", "node"}, {"zone", ""}};
            size_t n = 1 + (size_t)(fuzz_rnd() % FUZZ_LIST_MAX);
            size_t l = (size_t)(fuzz_rnd() % FUZZ_LISTS);

            for (size_t j = 0; j < FUZZ_LIST_MAX; j++) {
                ids[j] = 1000 * (l + 1) + j * (1 + i % 3);
                times[j] = 1798000000000ULL + i * 1000 + fuzz_rnd() % 100;
                intervals[j] = (i % 4) == 0 ? 0 : 10000;
                types[j] = (uint8_t)((l + j) % (MDB_VALUE_TYPE_STATE_SET + 1));
                values[j] = (j % 3) == 0 ? fuzz_rnd() : 1000 * j + i;
            }

            switch (fuzz_rnd() % 8) {
            case 0:
                mdb_wal_append_removal(wal, 1 + fuzz_rnd() % (i + 1), times[0], NULL);
                break;
            case 1:
                mdb_wal_append_family(wal, value, (uint8_t)(i % 8), (i % 2) != 0 ? "bytes" : NULL,
                                      "The help of a family.", NULL);
                break;
            case 2:
                mdb_wal_append_series(wal, i + 1, 1 + (uint32_t)(i % 5), "system_load_1m", times[0],
                                      labels, (size_t)(fuzz_rnd() % 4), NULL);
                break;
            case 3:
                mdb_wal_append_points(wal, n, ids, times, types, intervals, values, NULL);
                break;
            case 4: {
                const char *states[] = {"active", "failed", value, ""};
                mdb_wal_append_states(wal, 1 + fuzz_rnd() % (i + 1), (uint32_t)(fuzz_rnd() % 61),
                                      (i % 2) != 0 ? 0 : times[0], states,
                                      1 + (size_t)(fuzz_rnd() % 4), NULL);
                break;
            }
            default:
                /* the series of a list are always the same ones */
                for (size_t j = 0; j < FUZZ_LIST_MAX; j++) {
                    ids[j] = 1000 * (l + 1) + j;
                    types[j] = (uint8_t)((l + j) % (MDB_VALUE_TYPE_STATE_SET + 1));
                    intervals[j] = 10000;
                }
                mdb_wal_append_sample(wal, &lists[l], list_sizes[l], ids, types, intervals,
                                      times[0], values, NULL);
                break;
            }
        }

        uint64_t size = mdb_wal_size(wal);
        mdb_wal_close(wal);

        if (!closed || (mdb_wal_segment_end(io, "db", seq, size) == 0)) {
            char path[128];
            mdb_io_file_t *file = NULL;
            uint64_t file_size = 0;
            if ((mdb_wal_path("db", seq, path, sizeof(path)) == 0) &&
                (mdb_io_open(io, path, MDB_IO_READ, &file) == 0)) {
                if ((mdb_io_size(file, &file_size) == 0) && (file_size < FUZZ_INPUT_MAX)) {
                    uint8_t *input = malloc((size_t)file_size);
                    if ((input != NULL) &&
                        (mdb_io_pread_all(file, input, (size_t)file_size, 0) == 0))
                        added = fuzz_corpus_add(input, (size_t)file_size);
                    free(input);
                }
                mdb_io_close(file);
            }
        }
    } else {
        mdb_wal_close(wal);
    }

    mdb_io_mem_free(io);

    return added;
}

int main(int argc, char **argv)
{
    int status = fuzz_options(argc, argv, "crash-wal.bin");
    if (status != 0)
        return status;

    static const size_t seeds[] = {0, 1, 5, 20, 60, 150};
    for (size_t i = 0; i < (sizeof(seeds) / sizeof(seeds[0])); i++) {
        if (!fuzz_seed(seeds[i], false) || !fuzz_seed(seeds[i], true)) {
            fprintf(stderr, "wal_fuzz: a segment of the start is not written\n");
            return 1;
        }
    }

    return fuzz_loop();
}

#endif
