// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/common.h"
#include "libmdb/wal.h"
#include "libmdb/crc32c.h"
#include "libmdb/test/io_mem.h"
#include "libmdb/le.h"
#include "libmdb/mdb.h"
#include "libmdb/test/sweep.h"
#include "libtest/testing.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const uint8_t test_uuid[WAL_UUID_SIZE] = {0x6f, 0x1c, 0x2a, 0x90, 0x5b, 0x7e, 0x4d, 0x11,
                                                 0x9a, 0x3c, 0x0e, 0x8d, 0x4f, 0x2b, 0x7a, 0x15};

#define SEQ 136
#define SEGMENT "db/wal/00000088.wal"
#define TIME UINT64_C(1798000000000)

static uint64_t rnd_state = 0x9e3779b97f4a7c15ULL;

/* What is read of a segment: how many things, and a hash of all of them
 * in their order. */
typedef struct {
    uint64_t events;
    uint64_t points;
    uint64_t hash;
    int fail_at; /* the event where a function returns an error, -1 none */
} events_t;

static void events_add(events_t *events, const void *data, size_t size)
{
    const uint8_t *bytes = data;

    for (size_t i = 0; i < size; i++) {
        events->hash ^= bytes[i];
        events->hash *= 0x100000001b3ULL;
    }
}

static void events_add_u64(events_t *events, uint64_t value)
{
    events_add(events, &value, sizeof(value));
}

static void events_add_str(events_t *events, const char *str)
{
    events_add(events, str, strlen(str) + 1);
}

static int events_end(events_t *events)
{
    events->events++;

    return (events->fail_at >= 0) && (events->events == ((uint64_t)events->fail_at + 1))
               ? ECANCELED : 0;
}

static int events_points(void *ctx, size_t n, const uint64_t *ids, const uint64_t *times,
                         const uint64_t *types, const uint64_t *intervals, const uint64_t *values)
{
    events_t *events = ctx;

    events_add_u64(events, 1);
    for (size_t i = 0; i < n; i++) {
        events_add_u64(events, ids[i]);
        events_add_u64(events, times[i]);
        events_add_u64(events, types[i]);
        events_add_u64(events, intervals[i]);
        events_add_u64(events, values[i]);
    }
    events->points += n;

    return events_end(events);
}

static int events_series(void *ctx, uint64_t id, uint32_t metric, const char *name,
                         uint64_t created, const mdb_catalog_label_t *labels, size_t labels_num)
{
    events_t *events = ctx;

    events_add_u64(events, 2);
    events_add_u64(events, id);
    events_add_u64(events, metric);
    events_add_str(events, name);
    events_add_u64(events, created);
    for (size_t i = 0; i < labels_num; i++) {
        events_add_str(events, labels[i].name);
        events_add_str(events, labels[i].value);
    }

    return events_end(events);
}

static int events_removal(void *ctx, uint64_t id, uint64_t time)
{
    events_t *events = ctx;

    events_add_u64(events, 3);
    events_add_u64(events, id);
    events_add_u64(events, time);

    return events_end(events);
}

static int events_family(void *ctx, const char *name, uint8_t type, const char *unit,
                         const char *help)
{
    events_t *events = ctx;

    events_add_u64(events, 4);
    events_add_str(events, name);
    events_add_u64(events, type);
    events_add_str(events, unit);
    events_add_str(events, help);

    return events_end(events);
}

static int events_states(void *ctx, uint64_t id, uint32_t first, uint64_t time,
                         const mdb_catalog_label_t *states, size_t states_num)
{
    events_t *events = ctx;

    events_add_u64(events, 5);
    events_add_u64(events, id);
    events_add_u64(events, first);
    events_add_u64(events, time);
    for (size_t i = 0; i < states_num; i++) {
        events_add_str(events, states[i].name);
        events_add_u64(events, states[i].value == NULL ? 0 : 1);
    }

    return events_end(events);
}

static const mdb_wal_reader_t events_reader = {
    .points = events_points,
    .series = events_series,
    .removal = events_removal,
    .family = events_family,
    .states = events_states,
};

#define EVENTS_INIT ((events_t){.hash = 0xcbf29ce484222325ULL, .fail_at = -1})

/* The things that are added to the WAL in the tests: the number n is always
 * the same one. Two of every seven are samples of one of three lists. */
enum { LISTS = 3, LIST_MAX = 300, POINTS_MAX = 200 };

static const size_t list_sizes[LISTS] = {1, 30, LIST_MAX};

typedef struct {
    mdb_wal_list_t wal;
    uint64_t prev[LIST_MAX];
    uint64_t ids[LIST_MAX];
    uint8_t types[LIST_MAX];
    uint64_t intervals[LIST_MAX];
} test_list_t;

typedef struct {
    test_list_t lists[LISTS];
} test_lists_t;

static void lists_init(test_lists_t *lists)
{
    memset(lists, 0, sizeof(*lists));

    for (size_t l = 0; l < LISTS; l++) {
        test_list_t *list = &lists->lists[l];
        list->wal.prev = list->prev;
        for (size_t j = 0; j < list_sizes[l]; j++) {
            list->ids[j] = 100000 * (l + 1) + j * (l + 1);
            list->types[j] = (uint8_t)(j % 2 == 0 ? MDB_VALUE_TYPE_COUNTER_UINT64
                                                  : MDB_VALUE_TYPE_GAUGE_FLOAT64);
            list->intervals[j] = l == 0 ? 60000 : 10000;
        }
    }
}

/* The values of the sample of a list that the thing number n is: counters
 * that grow, and doubles that change. */
static void sample_values(size_t n, size_t l, uint64_t *values)
{
    for (size_t j = 0; j < list_sizes[l]; j++) {
        if ((j % 2) == 0) {
            values[j] = 1000000 * (j + 1) + n * (j % 7) * 13;
        } else {
            double value = (double)(n * (j % 5)) / 4.0 + (double)j;
            memcpy(&values[j], &value, sizeof(value));
        }
    }
}

static size_t points_num(size_t n)
{
    return 1 + (n * 37) % POINTS_MAX;
}

static void points_values(size_t n, uint64_t *ids, uint64_t *times, uint8_t *types,
                          uint64_t *intervals, uint64_t *values)
{
    size_t num = points_num(n);
    uint64_t state = 0x9e3779b97f4a7c15ULL * (n + 1);

    for (size_t j = 0; j < num; j++) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;

        ids[j] = 500 + j * 3 + (n % 3);
        times[j] = TIME + n * 1000 + (state % 50);
        types[j] = (uint8_t)(state % (MDB_VALUE_TYPE_STATE_SET + 1));
        intervals[j] = (n % 4) == 0 ? 0 : 5000;
        values[j] = types[j] == MDB_VALUE_TYPE_INFO ? 1 : state >> 8;
    }
}

/* The states of the thing number n: some after the ones that a series has,
 * all the ones that it can have in some, with the time that they were added
 * or without it. */
typedef struct {
    uint32_t first;
    uint64_t time;
    size_t num;
    const char *names[WAL_STATES_MAX];
    mdb_catalog_label_t states[WAL_STATES_MAX];
    char strings[WAL_STATES_MAX][24];
} thing_states_t;

static void thing_states(size_t n, thing_states_t *states)
{
    states->first = (uint32_t)((n / 7) % 4);
    states->time = ((n / 7) % 2) == 0 ? 0 : TIME + n;
    states->num = ((n / 7) % 5) == 3 ? WAL_STATES_MAX - states->first : 1 + (n / 7) % 6;
    for (size_t i = 0; i < states->num; i++) {
        snprintf(states->strings[i], sizeof(states->strings[i]), "state_%zu_of_%zu", i, n);
        states->names[i] = states->strings[i];
        states->states[i] = (mdb_catalog_label_t){.name = states->strings[i]};
    }
}

static void thing_strings(size_t n, char *name, size_t name_size, char *other, size_t other_size)
{
    snprintf(name, name_size, "metric_number_%zu_total", n % 11);
    snprintf(other, other_size, "value-of-the-thing-%zu", n);
}

/* Add the thing number n to the WAL. */
static int thing_add(mdb_wal_t *wal, test_lists_t *lists, size_t n, uint64_t *ticket)
{
    char name[64];
    char other[64];
    thing_strings(n, name, sizeof(name), other, sizeof(other));

    switch (n % 7) {
    case 0: {
        mdb_catalog_label_t labels[] = {{"hostname", other}, {"zone", ""}};
        return mdb_wal_append_series(wal, 1000 + n, 1 + (uint32_t)(n % 3), name, TIME + n, labels,
                                     n % 3, ticket);
    }
    case 1:
        return mdb_wal_append_family(wal, name, (uint8_t)(n % 8), (n % 2) == 0 ? "bytes" : NULL,
                                     (n % 3) == 0 ? NULL : other, ticket);
    case 2:
        return mdb_wal_append_removal(wal, 1000 + n - 2, TIME + n, ticket);
    case 3: {
        uint64_t ids[POINTS_MAX];
        uint64_t times[POINTS_MAX];
        uint8_t types[POINTS_MAX];
        uint64_t intervals[POINTS_MAX];
        uint64_t values[POINTS_MAX];
        points_values(n, ids, times, types, intervals, values);
        return mdb_wal_append_points(wal, points_num(n), ids, times, types, intervals, values,
                                     ticket);
    }
    case 6: {
        /* of the series six things before */
        thing_states_t states;
        thing_states(n, &states);
        return mdb_wal_append_states(wal, 1000 + n - 6, states.first, states.time, states.names,
                                     states.num, ticket);
    }
    default: {
        size_t l = n % LISTS;
        test_list_t *list = &lists->lists[l];
        uint64_t values[LIST_MAX];
        sample_values(n, l, values);
        return mdb_wal_append_sample(wal, &list->wal, list_sizes[l], list->ids, list->types,
                                     list->intervals, TIME + n * 1000, values, ticket);
    }
    }
}

/* What reading the thing number n gives. */
static void thing_events(size_t n, events_t *events)
{
    char name[64];
    char other[64];
    thing_strings(n, name, sizeof(name), other, sizeof(other));

    switch (n % 7) {
    case 0: {
        mdb_catalog_label_t labels[] = {{"hostname", other}, {"zone", ""}};
        events_series(events, 1000 + n, 1 + (uint32_t)(n % 3), name, TIME + n, labels, n % 3);
        break;
    }
    case 1:
        events_family(events, name, (uint8_t)(n % 8), (n % 2) == 0 ? "bytes" : "",
                      (n % 3) == 0 ? "" : other);
        break;
    case 2:
        events_removal(events, 1000 + n - 2, TIME + n);
        break;
    case 3: {
        uint64_t ids[POINTS_MAX];
        uint64_t times[POINTS_MAX];
        uint8_t types8[POINTS_MAX];
        uint64_t types[POINTS_MAX];
        uint64_t intervals[POINTS_MAX];
        uint64_t values[POINTS_MAX];
        points_values(n, ids, times, types8, intervals, values);
        for (size_t j = 0; j < points_num(n); j++)
            types[j] = types8[j];
        events_points(events, points_num(n), ids, times, types, intervals, values);
        break;
    }
    case 6: {
        thing_states_t states;
        thing_states(n, &states);
        events_states(events, 1000 + n - 6, states.first, states.time, states.states, states.num);
        break;
    }
    default: {
        static test_lists_t lists;
        size_t l = n % LISTS;
        uint64_t values[LIST_MAX];
        uint64_t times[LIST_MAX];
        uint64_t types[LIST_MAX];
        lists_init(&lists);
        sample_values(n, l, values);
        for (size_t j = 0; j < list_sizes[l]; j++) {
            times[j] = TIME + n * 1000;
            types[j] = lists.lists[l].types[j];
        }
        events_points(events, list_sizes[l], lists.lists[l].ids, times, types,
                      lists.lists[l].intervals, values);
        break;
    }
    }
}

/* The events of the first things: how many they are and their hash, for
 * every number of them from 0 to num. */
typedef struct {
    size_t num;
    events_t *first;
} expect_t;

static int expect_init(expect_t *expect, size_t num)
{
    expect->num = num;
    expect->first = calloc(num + 1, sizeof(*expect->first));
    if (expect->first == NULL)
        return -1;

    events_t events = EVENTS_INIT;
    expect->first[0] = events;
    for (size_t n = 0; n < num; n++) {
        thing_events(n, &events);
        expect->first[n + 1] = events;
    }

    return 0;
}

/* How many of the first things were read: SIZE_MAX if what was read is not
 * the first things. */
static size_t expect_things(const expect_t *expect, const events_t *events)
{
    if (events->events > expect->num)
        return SIZE_MAX;

    const events_t *want = &expect->first[events->events];
    if ((want->hash != events->hash) || (want->points != events->points))
        return SIZE_MAX;

    return (size_t)events->events;
}

/* A database with its directory of the WAL, both durable */
static mdb_io_t *database(void)
{
    mdb_io_t *io = mdb_io_mem_new();
    if (io == NULL)
        return NULL;

    if ((mdb_io_mkdir(io, "db") != 0) || (mdb_io_mkdir(io, "db/wal") != 0) ||
        (mdb_io_sync_dir(io, "/") != 0) || (mdb_io_sync_dir(io, "db") != 0)) {
        mdb_io_mem_free(io);
        return NULL;
    }

    return io;
}

static uint8_t *file_bytes(mdb_io_t *io, const char *path, size_t *ret_size)
{
    mdb_io_file_t *file = NULL;
    uint64_t size = 0;

    *ret_size = 0;

    if (mdb_io_open(io, path, MDB_IO_READ, &file) != 0)
        return NULL;

    uint8_t *data = NULL;
    if (mdb_io_size(file, &size) == 0) {
        data = malloc(size > 0 ? (size_t)size : 1);
        if ((data != NULL) && (mdb_io_pread_all(file, data, (size_t)size, 0) != 0)) {
            sfree(&data);
        }
    }

    mdb_io_close(file);

    if (data != NULL)
        *ret_size = (size_t)size;

    return data;
}

static int file_put(mdb_io_t *io, const char *path, const uint8_t *data, size_t size)
{
    mdb_io_file_t *file = NULL;

    int status = mdb_io_open(io, path, MDB_IO_WRITE | MDB_IO_CREATE | MDB_IO_TRUNC, &file);
    if (status != 0)
        return status;

    status = mdb_io_pwrite(file, data, size, 0);
    /* the files in memory remember every write until this */
    if (status == 0)
        status = mdb_io_sync(file);

    mdb_io_close(file);

    return status;
}

/* Change a bit of a file. */
static int file_flip(mdb_io_t *io, const char *path, uint64_t offset, unsigned int bit)
{
    mdb_io_file_t *file = NULL;
    uint8_t byte = 0;

    int status = mdb_io_open(io, path, MDB_IO_WRITE, &file);
    if (status != 0)
        return status;

    status = mdb_io_pread_all(file, &byte, 1, offset);
    if (status == 0) {
        byte ^= (uint8_t)(1U << bit);
        status = mdb_io_pwrite(file, &byte, 1, offset);
    }
    if (status == 0)
        status = mdb_io_sync(file);

    mdb_io_close(file);

    return status;
}

/* The segment of reference: the one that fase-5/reference.py builds from
 * the specification of the format, without this code. */
static const uint8_t reference[] = {
    0x4e, 0x43, 0x4d, 0x44, 0x42, 0x57, 0x4c, 0x31, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x6f, 0x1c, 0x2a, 0x90, 0x5b, 0x7e, 0x4d, 0x11, 0x9a, 0x3c, 0x0e, 0x8d, 0x4f, 0x2b, 0x7a, 0x15,
    0x88, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xb5, 0x7a, 0xdf, 0x3d,
    0x2b, 0x00, 0x00, 0x00, 0xbb, 0xc5, 0x41, 0x0d, 0x02, 0x00, 0x00, 0x00, 0xac, 0x02, 0x01, 0x0e,
    0x73, 0x79, 0x73, 0x74, 0x65, 0x6d, 0x5f, 0x6c, 0x6f, 0x61, 0x64, 0x5f, 0x31, 0x6d, 0xfb, 0xf8,
    0x9a, 0x89, 0xaa, 0x34, 0x01, 0x08, 0x68, 0x6f, 0x73, 0x74, 0x6e, 0x61, 0x6d, 0x65, 0x08, 0x73,
    0x72, 0x76, 0x30, 0x30, 0x30, 0x30, 0x31, 0x17, 0x00, 0x00, 0x00, 0x15, 0x4f, 0xef, 0x98, 0x04,
    0x00, 0x00, 0x00, 0x0e, 0x73, 0x79, 0x73, 0x74, 0x65, 0x6d, 0x5f, 0x6c, 0x6f, 0x61, 0x64, 0x5f,
    0x31, 0x6d, 0x01, 0x00, 0x05, 0x4c, 0x6f, 0x61, 0x64, 0x2e, 0x1a, 0x00, 0x00, 0x00, 0x93, 0xcf,
    0x19, 0x83, 0x01, 0x00, 0x00, 0x00, 0x02, 0x04, 0x02, 0xd8, 0x04, 0x02, 0x07, 0x01, 0x80, 0xf0,
    0xb5, 0x92, 0xd4, 0x68, 0x02, 0x01, 0x02, 0x04, 0x01, 0xa0, 0x9c, 0x01, 0x03, 0x02, 0x0a, 0x04,
    0x0f, 0x00, 0x00, 0x00, 0xb1, 0xbf, 0x87, 0xbb, 0x05, 0x00, 0x00, 0x00, 0x00, 0x02, 0x04, 0x02,
    0xd8, 0x04, 0x02, 0x02, 0x01, 0x04, 0x04, 0x01, 0xa0, 0x9c, 0x01, 0x0d, 0x00, 0x00, 0x00, 0xa3,
    0x19, 0x18, 0xdc, 0x06, 0x00, 0x00, 0x00, 0x00, 0x90, 0xc6, 0x9b, 0x89, 0xaa, 0x34, 0x05, 0x02,
    0xd0, 0x0f, 0xd0, 0x0f, 0x0a, 0x00, 0x00, 0x00, 0xf1, 0x33, 0x62, 0x49, 0x06, 0x00, 0x00, 0x00,
    0x00, 0xa0, 0x94, 0x9c, 0x89, 0xaa, 0x34, 0x02, 0x01, 0x14, 0x08, 0x00, 0x00, 0x00, 0x84, 0x19,
    0x93, 0x39, 0x03, 0x00, 0x00, 0x00, 0xad, 0x02, 0xb0, 0xe2, 0x9c, 0x89, 0xaa, 0x34, 0x02, 0x00,
    0x00, 0x00, 0x65, 0x3a, 0xdf, 0x45, 0x07, 0x00, 0x00, 0x00, 0x88, 0x01,
};

typedef struct {
    char text[2048];
    size_t len;
} dump_t;

static void dump_add(dump_t *dump, const char *format, ...) __attribute__((format(printf, 2, 3)));

static void dump_add(dump_t *dump, const char *format, ...)
{
    va_list ap;

    va_start(ap, format);
    int n = vsnprintf(dump->text + dump->len, sizeof(dump->text) - dump->len, format, ap);
    va_end(ap);

    if ((n > 0) && ((size_t)n < (sizeof(dump->text) - dump->len)))
        dump->len += (size_t)n;
}

static int dump_points(void *ctx, size_t n, const uint64_t *ids, const uint64_t *times,
                       const uint64_t *types, const uint64_t *intervals, const uint64_t *values)
{
    for (size_t i = 0; i < n; i++)
        dump_add(ctx, "point %" PRIu64 " +%" PRIu64 " type %" PRIu64 " interval %" PRIu64
                 " value %" PRIu64 "\n", ids[i], times[i] - TIME, types[i], intervals[i],
                 values[i]);
    return 0;
}

static int dump_series(void *ctx, uint64_t id, uint32_t metric, const char *name,
                       uint64_t created, const mdb_catalog_label_t *labels, size_t labels_num)
{
    dump_add(ctx, "series %" PRIu64 " %" PRIu32 " %s +%" PRIu64, id, metric, name,
             created - TIME);
    for (size_t i = 0; i < labels_num; i++)
        dump_add(ctx, " %s=\"%s\"", labels[i].name, labels[i].value);
    dump_add(ctx, "\n");
    return 0;
}

static int dump_removal(void *ctx, uint64_t id, uint64_t time)
{
    dump_add(ctx, "removal %" PRIu64 " +%" PRIu64 "\n", id, time - TIME);
    return 0;
}

static int dump_family(void *ctx, const char *name, uint8_t type, const char *unit,
                       const char *help)
{
    dump_add(ctx, "family %s %u \"%s\" \"%s\"\n", name, (unsigned int)type, unit, help);
    return 0;
}

static int dump_states(void *ctx, uint64_t id, uint32_t first, uint64_t time,
                       const mdb_catalog_label_t *states, size_t states_num)
{
    dump_add(ctx, "states %" PRIu64 " %" PRIu32, id, first);
    if (time == 0)
        dump_add(ctx, " always");
    else
        dump_add(ctx, " +%" PRIu64, time - TIME);
    for (size_t i = 0; i < states_num; i++)
        dump_add(ctx, " %s", states[i].name);
    dump_add(ctx, "\n");
    return 0;
}

static const mdb_wal_reader_t dumper = {
    .points = dump_points,
    .series = dump_series,
    .removal = dump_removal,
    .family = dump_family,
    .states = dump_states,
};

/* The segment of reference of the states of a state set: the one that
 * fase-5/reference.py builds from the specification of the format, without
 * this code. Its number is 137. */
static const uint8_t reference_states[] = {
    0x4e, 0x43, 0x4d, 0x44, 0x42, 0x57, 0x4c, 0x31, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x6f, 0x1c, 0x2a, 0x90, 0x5b, 0x7e, 0x4d, 0x11, 0x9a, 0x3c, 0x0e, 0x8d, 0x4f, 0x2b, 0x7a, 0x15,
    0x89, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x85, 0xae, 0xae, 0x0c,
    0x1f, 0x00, 0x00, 0x00, 0xc3, 0xd6, 0x21, 0xd6, 0x02, 0x00, 0x00, 0x00, 0xac, 0x02, 0x01, 0x0a,
    0x75, 0x6e, 0x69, 0x74, 0x5f, 0x73, 0x74, 0x61, 0x74, 0x65, 0xfb, 0xf8, 0x9a, 0x89, 0xaa, 0x34,
    0x01, 0x04, 0x75, 0x6e, 0x69, 0x74, 0x04, 0x73, 0x73, 0x68, 0x64, 0x13, 0x00, 0x00, 0x00, 0x7a,
    0x12, 0x63, 0x65, 0x08, 0x00, 0x00, 0x00, 0xac, 0x02, 0x00, 0x00, 0x02, 0x06, 0x61, 0x63, 0x74,
    0x69, 0x76, 0x65, 0x06, 0x66, 0x61, 0x69, 0x6c, 0x65, 0x64, 0x11, 0x00, 0x00, 0x00, 0xe9, 0x44,
    0x6b, 0xb6, 0x08, 0x00, 0x00, 0x00, 0xac, 0x02, 0x02, 0xe0, 0xcc, 0x9e, 0x89, 0xaa, 0x34, 0x01,
    0x06, 0x6d, 0x61, 0x73, 0x6b, 0x65, 0x64, 0x02, 0x00, 0x00, 0x00, 0x12, 0xa2, 0x7d, 0x56, 0x07,
    0x00, 0x00, 0x00, 0x89, 0x01,
};

#define STATES_SEQ 137
#define STATES_SEGMENT "db/wal/00000089.wal"
/* where the first record of states starts, and where the second one does,
 * with its first bit and its number of states */
#define STATES_FIRST 91
#define STATES_SECOND 122
#define STATES_SECOND_FIRST 136
#define STATES_SECOND_NUM 143
#define STATES_SECOND_END 151

static const char reference_states_dump[] =
    "series 300 1 unit_state +123 unit=\"sshd\"\n"
    "states 300 0 always active failed\n"
    "states 300 2 +60000 masked\n";

/* The segment of reference with a byte of its second record of states
 * changed, and the CRC of what the record has now: what reading it gives. */
static int states_changed(mdb_io_t *io, size_t offset, uint8_t byte, dump_t *dump,
                          mdb_wal_read_t *info)
{
    uint8_t bytes[sizeof(reference_states)];

    memcpy(bytes, reference_states, sizeof(bytes));
    bytes[offset] = byte;
    mdb_le32_put(bytes + STATES_SECOND + 4,
                 mdb_crc32c(bytes + STATES_SECOND + 8, STATES_SECOND_END - STATES_SECOND - 8));

    if (file_put(io, STATES_SEGMENT, bytes, sizeof(bytes)) != 0)
        return -1;

    memset(dump, 0, sizeof(*dump));

    return mdb_wal_read(io, "db", test_uuid, STATES_SEQ, &dumper, dump, info);
}

/* The segment of reference until its series, and after it a record of
 * states with this content: what reading it gives. */
static int states_record(mdb_io_t *io, const uint8_t *content, size_t size, dump_t *dump,
                         mdb_wal_read_t *info)
{
    uint8_t bytes[STATES_FIRST + 12 + 64];

    if (size > 64)
        return -1;

    memcpy(bytes, reference_states, STATES_FIRST);
    uint8_t *record = bytes + STATES_FIRST;
    mdb_le32_put(record, (uint32_t)size);
    record[8] = 8;
    record[9] = 0;
    record[10] = 0;
    record[11] = 0;
    memcpy(record + 12, content, size);
    mdb_le32_put(record + 4, mdb_crc32c(record + 8, size + 4));

    if (file_put(io, STATES_SEGMENT, bytes, STATES_FIRST + 12 + size) != 0)
        return -1;

    memset(dump, 0, sizeof(*dump));

    return mdb_wal_read(io, "db", test_uuid, STATES_SEQ, &dumper, dump, info);
}

/* The records of the states of a state set are, byte by byte, the ones of
 * the format */
DEF_TEST(states)
{
    mdb_io_t *io = database();
    OK(io != NULL);

    EXPECT_EQ_INT(0, mdb_wal_segment_create(io, "db", test_uuid, STATES_SEQ));
    mdb_wal_t *wal = NULL;
    EXPECT_EQ_INT(0, mdb_wal_open(io, "db", test_uuid, STATES_SEQ, 0, &wal));
    OK(wal != NULL);

    /* a set with two states, and one more that is added later */
    uint64_t ticket = 0;
    mdb_catalog_label_t labels[] = {{"unit", "sshd"}};
    const char *first[] = {"active", "failed"};
    const char *second[] = {"masked"};
    EXPECT_EQ_INT(0, mdb_wal_append_series(wal, 300, 1, "unit_state", TIME + 123, labels, 1,
                                           &ticket));
    EXPECT_EQ_UINT64(STATES_FIRST, mdb_wal_size(wal));
    EXPECT_EQ_INT(0, mdb_wal_append_states(wal, 300, 0, 0, first, 2, &ticket));
    EXPECT_EQ_UINT64(2, ticket);
    EXPECT_EQ_UINT64(STATES_SECOND, mdb_wal_size(wal));
    EXPECT_EQ_INT(0, mdb_wal_append_states(wal, 300, 2, TIME + 60000, second, 1, NULL));
    EXPECT_EQ_UINT64(3, mdb_wal_ticket(wal));
    EXPECT_EQ_UINT64(STATES_SECOND_END, mdb_wal_size(wal));

    /* what is not a record of states */
    const char *none[] = {"active", NULL};
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_states(NULL, 300, 0, 0, first, 2, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_states(wal, 0, 0, 0, first, 2, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_states(wal, 300, 0, 0, NULL, 2, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_states(wal, 300, 0, 0, first, 0, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_states(wal, 300, 0, 0, none, 2, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_states(wal, 300, WAL_STATES_MAX, 0, first, 1, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_states(wal, 300, WAL_STATES_MAX - 1, 0, first, 2, NULL));
    EXPECT_EQ_UINT64(STATES_SECOND_END, mdb_wal_size(wal));
    EXPECT_EQ_UINT64(3, mdb_wal_ticket(wal));

    uint64_t durable = 0;
    EXPECT_EQ_INT(0, mdb_wal_sync(wal, &durable));
    EXPECT_EQ_UINT64(3, durable);
    mdb_wal_close(wal);

    static dump_t dump;
    memset(&dump, 0, sizeof(dump));
    mdb_wal_read_t info;
    EXPECT_EQ_INT(0, mdb_wal_read(io, "db", test_uuid, STATES_SEQ, &dumper, &dump, &info));
    EXPECT_EQ_STR(reference_states_dump, dump.text);
    EXPECT_EQ_UINT64(3, info.records);
    EXPECT_EQ_UINT64(STATES_SECOND_END, info.valid);
    EXPECT_EQ_INT(0, mdb_wal_segment_end(io, "db", STATES_SEQ, info.valid));

    size_t size = 0;
    uint8_t *got = file_bytes(io, STATES_SEGMENT, &size);
    OK(got != NULL);
    EXPECT_EQ_INT(sizeof(reference_states), size);
    size_t diff = SIZE_MAX;
    for (size_t i = 0; (i < size) && (i < sizeof(reference_states)); i++) {
        if (got[i] != reference_states[i]) {
            diff = i;
            printf("byte %zu: 0x%02x, want 0x%02x\n", i, (unsigned int)got[i],
                   (unsigned int)reference_states[i]);
            break;
        }
    }
    OK(diff == SIZE_MAX);
    free(got);

    /* the bytes of the specification are read */
    EXPECT_EQ_INT(0, file_put(io, STATES_SEGMENT, reference_states, sizeof(reference_states)));
    memset(&dump, 0, sizeof(dump));
    EXPECT_EQ_INT(0, mdb_wal_read(io, "db", test_uuid, STATES_SEQ, &dumper, &dump, &info));
    EXPECT_EQ_STR(reference_states_dump, dump.text);
    OK(info.closed);
    EXPECT_EQ_UINT64(3, info.records);
    EXPECT_EQ_UINT64(0, info.points);

    /* without the function of the states */
    mdb_wal_reader_t some = {.series = dump_series};
    memset(&dump, 0, sizeof(dump));
    EXPECT_EQ_INT(0, mdb_wal_read(io, "db", test_uuid, STATES_SEQ, &some, &dump, &info));
    EXPECT_EQ_STR("series 300 1 unit_state +123 unit=\"sshd\"\n", dump.text);
    EXPECT_EQ_UINT64(3, info.records);

    /* A record that is well written with states that are not: no states,
     * more than the ones of a mask, and a first bit that is not one of it.
     * The segment is read until it */
    EXPECT_EQ_UINT64(2, reference_states[STATES_SECOND_FIRST]);
    EXPECT_EQ_UINT64(1, reference_states[STATES_SECOND_NUM]);
    EXPECT_EQ_INT(0, states_changed(io, STATES_SECOND_FIRST, 63, &dump, &info));
    OK(strstr(dump.text, "states 300 63 +60000 masked\n") != NULL);
    EXPECT_EQ_UINT64(3, info.records);
    OK(info.closed);
    static const struct {
        size_t offset;
        uint8_t byte;
    } bad[] = {{STATES_SECOND_FIRST, 64}, {STATES_SECOND_NUM, 0}, {STATES_SECOND_NUM, 2},
               {STATES_SECOND_NUM, 65}};
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(bad); i++) {
        int status = states_changed(io, bad[i].offset, bad[i].byte, &dump, &info);
        OK1(status == 0, "a record of states that is not valid");
        EXPECT_EQ_STR("series 300 1 unit_state +123 unit=\"sshd\"\n"
                      "states 300 0 always active failed\n", dump.text);
        EXPECT_EQ_UINT64(2, info.records);
        EXPECT_EQ_UINT64(STATES_SECOND, info.valid);
        OK(!info.closed);
    }

    /* Records that only break one rule. The ones that are read: the state
     * of the last bit, and the two last ones */
    static const uint8_t last[] = {0xac, 0x02, 63, 0, 1, 1, 'a'};
    EXPECT_EQ_INT(0, states_record(io, last, sizeof(last), &dump, &info));
    EXPECT_EQ_STR("series 300 1 unit_state +123 unit=\"sshd\"\nstates 300 63 always a\n",
                  dump.text);
    EXPECT_EQ_UINT64(2, info.records);
    static const uint8_t two[] = {0xac, 0x02, 62, 0, 2, 1, 'a', 1, 'b'};
    EXPECT_EQ_INT(0, states_record(io, two, sizeof(two), &dump, &info));
    EXPECT_EQ_STR("series 300 1 unit_state +123 unit=\"sshd\"\nstates 300 62 always a b\n",
                  dump.text);

    /* and the ones that are not: two states from the last bit, a first bit
     * that is not of the mask, no states, and no series */
    static const uint8_t over[] = {0xac, 0x02, 63, 0, 2, 1, 'a', 1, 'b'};
    static const uint8_t bit[] = {0xac, 0x02, 64, 0, 1, 1, 'a'};
    static const uint8_t empty[] = {0xac, 0x02, 0, 0, 0};
    static const uint8_t nobody[] = {0, 0, 0, 1, 1, 'a'};
    static const uint8_t more[] = {0xac, 0x02, 0, 0, 1, 1, 'a', 1, 'b'};
    static const struct {
        const uint8_t *content;
        size_t size;
    } wrong[] = {{over, sizeof(over)}, {bit, sizeof(bit)}, {empty, sizeof(empty)},
                 {nobody, sizeof(nobody)}, {more, sizeof(more)}};
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(wrong); i++) {
        int status = states_record(io, wrong[i].content, wrong[i].size, &dump, &info);
        OK1(status == 0, "a record of states that breaks a rule");
        EXPECT_EQ_STR("series 300 1 unit_state +123 unit=\"sshd\"\n", dump.text);
        EXPECT_EQ_UINT64(1, info.records);
        EXPECT_EQ_UINT64(STATES_FIRST, info.valid);
    }

    mdb_io_mem_free(io);

    return 0;
}

static const char reference_dump[] =
    "series 300 1 system_load_1m +123 hostname=\"srv00001\"\n"
    "family system_load_1m 1 \"\" \"Load.\"\n"
    "point 300 +0 type 1 interval 10000 value 5\n"
    "point 301 +0 type 1 interval 10000 value 7\n"
    "point 300 +10000 type 2 interval 10000 value 1000\n"
    "point 301 +10000 type 2 interval 10000 value 2000\n"
    "point 300 +20000 type 2 interval 10000 value 1010\n"
    "point 301 +20000 type 2 interval 10000 value 2010\n"
    "removal 301 +30000\n";

/* The segment that is written is, byte by byte, the one of the format */
DEF_TEST(reference)
{
    mdb_io_t *io = database();
    OK(io != NULL);

    EXPECT_EQ_INT(0, mdb_wal_segment_create(io, "db", test_uuid, SEQ));
    EXPECT_EQ_INT(EEXIST, mdb_wal_segment_create(io, "db", test_uuid, SEQ));
    EXPECT_EQ_INT(0, mdb_io_mem_pending(io));

    mdb_wal_t *wal = NULL;
    EXPECT_EQ_INT(0, mdb_wal_open(io, "db", test_uuid, SEQ, 0, &wal));
    OK(wal != NULL);
    EXPECT_EQ_UINT64(SEQ, mdb_wal_seq(wal));
    EXPECT_EQ_UINT64(WAL_HEADER_SIZE, mdb_wal_size(wal));
    EXPECT_EQ_UINT64(0, mdb_wal_ticket(wal));
    EXPECT_EQ_UINT64(0, mdb_wal_durable(wal));
    OK(!mdb_wal_failed(wal));

    uint64_t ticket = 99;
    mdb_catalog_label_t labels[] = {{"hostname", "srv00001"}};
    EXPECT_EQ_INT(0, mdb_wal_append_series(wal, 300, 1, "system_load_1m", TIME + 123, labels, 1,
                                           &ticket));
    EXPECT_EQ_UINT64(1, ticket);
    EXPECT_EQ_UINT64(103, mdb_wal_size(wal));
    EXPECT_EQ_INT(0, mdb_wal_append_family(wal, "system_load_1m", 1, NULL, "Load.", &ticket));
    EXPECT_EQ_UINT64(2, ticket);

    uint64_t ids[] = {300, 301};
    uint64_t times[] = {TIME, TIME};
    uint8_t types[] = {MDB_VALUE_TYPE_GAUGE_INT64, MDB_VALUE_TYPE_GAUGE_INT64};
    uint64_t intervals[] = {10000, 10000};
    uint64_t values[] = {5, 7};
    EXPECT_EQ_INT(0, mdb_wal_append_points(wal, 2, ids, times, types, intervals, values, &ticket));
    EXPECT_EQ_UINT64(3, ticket);

    /* a list: its definition is written with its first sample */
    uint64_t prev[2] = {0};
    mdb_wal_list_t list = {.prev = prev};
    uint8_t list_types[] = {MDB_VALUE_TYPE_COUNTER_UINT64, MDB_VALUE_TYPE_COUNTER_UINT64};
    uint64_t first[] = {1000, 2000};
    uint64_t second[] = {1010, 2010};
    EXPECT_EQ_INT(0, mdb_wal_append_sample(wal, &list, 2, ids, list_types, intervals, TIME + 10000,
                                           first, &ticket));
    EXPECT_EQ_UINT64(4, ticket);
    EXPECT_EQ_UINT64(SEQ, list.seq);
    EXPECT_EQ_UINT64(0, list.number);
    EXPECT_EQ_UINT64(228, mdb_wal_size(wal));
    EXPECT_EQ_INT(0, mdb_wal_append_sample(wal, &list, 2, ids, list_types, intervals, TIME + 20000,
                                           second, &ticket));
    EXPECT_EQ_UINT64(5, ticket);
    EXPECT_EQ_UINT64(2010, prev[1]);
    EXPECT_EQ_INT(0, mdb_wal_append_removal(wal, 301, TIME + 30000, &ticket));
    EXPECT_EQ_UINT64(6, ticket);
    EXPECT_EQ_UINT64(6, mdb_wal_ticket(wal));
    EXPECT_EQ_UINT64(270, mdb_wal_size(wal));

    /* what was added is durable after the synchronization */
    EXPECT_EQ_UINT64(0, mdb_wal_durable(wal));
    EXPECT_EQ_INT(1, mdb_io_mem_pending(io));
    uint64_t durable = 0;
    EXPECT_EQ_INT(0, mdb_wal_sync(wal, &durable));
    EXPECT_EQ_UINT64(6, durable);
    EXPECT_EQ_UINT64(6, mdb_wal_durable(wal));
    EXPECT_EQ_INT(0, mdb_io_mem_pending(io));
    /* nothing more to synchronize: the file is not touched */
    uint64_t ops = mdb_io_mem_ops(io);
    EXPECT_EQ_INT(0, mdb_wal_sync(wal, &durable));
    EXPECT_EQ_UINT64(6, durable);
    EXPECT_EQ_UINT64(ops, mdb_io_mem_ops(io));
    mdb_wal_close(wal);
    mdb_wal_close(NULL);

    /* It has no close: it is read until its end */
    static dump_t dump;
    memset(&dump, 0, sizeof(dump));
    mdb_wal_read_t info;
    EXPECT_EQ_INT(0, mdb_wal_read(io, "db", test_uuid, SEQ, &dumper, &dump, &info));
    EXPECT_EQ_STR(reference_dump, dump.text);
    OK(!info.closed);
    EXPECT_EQ_UINT64(270, info.size);
    EXPECT_EQ_UINT64(270, info.valid);
    EXPECT_EQ_UINT64(7, info.records);
    EXPECT_EQ_UINT64(6, info.points);

    EXPECT_EQ_INT(0, mdb_wal_segment_end(io, "db", SEQ, info.valid));
    EXPECT_EQ_INT(0, mdb_io_mem_pending(io));

    size_t size = 0;
    uint8_t *got = file_bytes(io, SEGMENT, &size);
    OK(got != NULL);
    EXPECT_EQ_INT(sizeof(reference), size);
    size_t diff = SIZE_MAX;
    for (size_t i = 0; (i < size) && (i < sizeof(reference)); i++) {
        if (got[i] != reference[i]) {
            diff = i;
            printf("byte %zu: 0x%02x, want 0x%02x\n", i, (unsigned int)got[i],
                   (unsigned int)reference[i]);
            break;
        }
    }
    OK(diff == SIZE_MAX);
    free(got);

    /* The bytes of the specification are read: they were not written by
     * this code */
    EXPECT_EQ_INT(0, file_put(io, SEGMENT, reference, sizeof(reference)));
    memset(&dump, 0, sizeof(dump));
    EXPECT_EQ_INT(0, mdb_wal_read(io, "db", test_uuid, SEQ, &dumper, &dump, &info));
    EXPECT_EQ_STR(reference_dump, dump.text);
    OK(info.closed);
    EXPECT_EQ_UINT64(sizeof(reference), info.size);
    EXPECT_EQ_UINT64(sizeof(reference), info.valid);
    EXPECT_EQ_UINT64(7, info.records);
    EXPECT_EQ_UINT64(6, info.points);

    /* without functions, and without the uuid of the database */
    EXPECT_EQ_INT(0, mdb_wal_read(io, "db", NULL, SEQ, NULL, NULL, &info));
    EXPECT_EQ_UINT64(7, info.records);
    EXPECT_EQ_INT(0, mdb_wal_read(io, "db", NULL, SEQ, NULL, NULL, NULL));

    /* a segment with records is not opened to add more: its lists are not
     * known */
    EXPECT_EQ_INT(ENOTEMPTY, mdb_wal_open(io, "db", test_uuid, SEQ, 0, &wal));
    OK(wal == NULL);

    /* the names of the files */
    char path[64];
    EXPECT_EQ_INT(0, mdb_wal_path("db", SEQ, path, sizeof(path)));
    EXPECT_EQ_STR(SEGMENT, path);
    EXPECT_EQ_INT(0, mdb_wal_path("/var/db", 12345678901ULL, path, sizeof(path)));
    EXPECT_EQ_STR("/var/db/wal/2dfdc1c35.wal", path);
    EXPECT_EQ_INT(0, mdb_wal_path("db", UINT64_MAX, path, sizeof(path)));
    EXPECT_EQ_STR("db/wal/ffffffffffffffff.wal", path);
    EXPECT_EQ_INT(ENAMETOOLONG, mdb_wal_path("db", SEQ, path, 10));
    uint64_t seq = 0;
    OK(mdb_wal_parse_name("00000088.wal", &seq));
    EXPECT_EQ_UINT64(136, seq);
    OK(mdb_wal_parse_name("2dfdc1c35.wal", &seq));
    EXPECT_EQ_UINT64(12345678901ULL, seq);
    OK(mdb_wal_parse_name("ffffffffffffffff.wal", &seq));
    EXPECT_EQ_UINT64(UINT64_MAX, seq);
    /* less than 8 digits, zeros that are not needed, more than 64 bits, and
     * capital letters */
    OK(!mdb_wal_parse_name("0000088.wal", &seq));
    OK(!mdb_wal_parse_name("000000088.wal", &seq));
    OK(!mdb_wal_parse_name("0000000136.wal", &seq));
    OK(!mdb_wal_parse_name("10000000000000000.wal", &seq));
    OK(!mdb_wal_parse_name("0000008A.wal", &seq));
    OK(!mdb_wal_parse_name("00000088.wal.tmp", &seq));
    OK(!mdb_wal_parse_name("00000088", &seq));
    OK(!mdb_wal_parse_name("x0000088.wal", &seq));
    OK(!mdb_wal_parse_name("0000008g.wal", &seq));
    OK(!mdb_wal_parse_name("", &seq));

    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    return 0;
}

/* Add the first num things to a new segment. ends has, for every one, the
 * size of the segment with it, and every things a synchronization is done,
 * if it is not 0. */
static int things_add(mdb_io_t *io, size_t num, size_t every, uint64_t *ends, mdb_wal_t **ret_wal)
{
    static test_lists_t lists;
    mdb_wal_t *wal = NULL;

    lists_init(&lists);

    int status = mdb_wal_segment_create(io, "db", test_uuid, SEQ);
    if (status == 0)
        status = mdb_wal_open(io, "db", test_uuid, SEQ, 0, &wal);

    for (size_t n = 0; (status == 0) && (n < num); n++) {
        status = thing_add(wal, &lists, n, NULL);
        if ((status == 0) && (ends != NULL))
            ends[n] = mdb_wal_size(wal);
        if ((status == 0) && (every > 0) && (((n + 1) % every) == 0))
            status = mdb_wal_sync(wal, NULL);
    }

    if (ret_wal != NULL)
        *ret_wal = wal;
    else
        mdb_wal_close(wal);

    return status;
}

/* Many things of all the kinds: what is read is what was added */
DEF_TEST(roundtrip)
{
    enum { THINGS = 3000 };
    mdb_io_t *io = database();
    OK(io != NULL);
    expect_t expect;
    EXPECT_EQ_INT(0, expect_init(&expect, THINGS));

    mdb_wal_t *wal = NULL;
    EXPECT_EQ_INT(0, things_add(io, THINGS, 100, NULL, &wal));
    EXPECT_EQ_UINT64(THINGS, mdb_wal_ticket(wal));
    EXPECT_EQ_UINT64(THINGS, mdb_wal_durable(wal));
    uint64_t size = mdb_wal_size(wal);
    mdb_wal_close(wal);

    events_t events = EVENTS_INIT;
    mdb_wal_read_t info;
    EXPECT_EQ_INT(0, mdb_wal_read(io, "db", test_uuid, SEQ, &events_reader, &events, &info));
    EXPECT_EQ_INT(THINGS, expect_things(&expect, &events));
    OK(!info.closed);
    EXPECT_EQ_UINT64(size, info.size);
    EXPECT_EQ_UINT64(size, info.valid);
    /* the three lists are defined once */
    EXPECT_EQ_UINT64(THINGS + LISTS, info.records);
    EXPECT_EQ_UINT64(events.points, info.points);
    printf("%d things, %" PRIu64 " points: %" PRIu64 " bytes, %.2f per point\n", THINGS,
           info.points, size, (double)size / (double)info.points);

    /* with its close */
    EXPECT_EQ_INT(0, mdb_wal_segment_end(io, "db", SEQ, info.valid));
    events = EVENTS_INIT;
    EXPECT_EQ_INT(0, mdb_wal_read(io, "db", test_uuid, SEQ, &events_reader, &events, &info));
    EXPECT_EQ_INT(THINGS, expect_things(&expect, &events));
    OK(info.closed);
    OK(info.size > size);
    EXPECT_EQ_UINT64(info.size, info.valid);

    /* a function that returns an error stops the segment */
    events = EVENTS_INIT;
    events.fail_at = 777;
    EXPECT_EQ_INT(ECANCELED,
                  mdb_wal_read(io, "db", test_uuid, SEQ, &events_reader, &events, &info));
    EXPECT_EQ_UINT64(778, events.events);

    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    free(expect.first);
    mdb_io_mem_free(io);

    return 0;
}

/* More points than the ones of a record, lists that are in several
 * segments, and records that are compressed */
DEF_TEST(records)
{
    enum { POINTS = 150000 };
    mdb_io_t *io = database();
    OK(io != NULL);

    uint64_t *ids = malloc(POINTS * sizeof(*ids));
    uint64_t *times = malloc(POINTS * sizeof(*times));
    uint64_t *intervals = malloc(POINTS * sizeof(*intervals));
    uint64_t *values = malloc(POINTS * sizeof(*values));
    uint8_t *types = malloc(POINTS);
    uint64_t *types64 = malloc(POINTS * sizeof(*types64));
    OK((ids != NULL) && (times != NULL) && (intervals != NULL) && (values != NULL) &&
       (types != NULL) && (types64 != NULL));
    for (size_t i = 0; i < POINTS; i++) {
        ids[i] = 1 + i * 3;
        times[i] = TIME + (i % 100);
        intervals[i] = 10000;
        types[i] = MDB_VALUE_TYPE_COUNTER_UINT64;
        types64[i] = types[i];
        rnd_state ^= rnd_state << 13;
        rnd_state ^= rnd_state >> 7;
        rnd_state ^= rnd_state << 17;
        values[i] = rnd_state;
    }

    mdb_wal_t *wal = NULL;
    EXPECT_EQ_INT(0, mdb_wal_segment_create(io, "db", test_uuid, SEQ));
    EXPECT_EQ_INT(0, mdb_wal_open(io, "db", test_uuid, SEQ, 1000, &wal));
    EXPECT_EQ_UINT64(1000, mdb_wal_ticket(wal));
    EXPECT_EQ_UINT64(1000, mdb_wal_durable(wal));

    /* three records, and one ticket: they are written at once */
    uint64_t ticket = 0;
    uint64_t ops = mdb_io_mem_ops(io);
    EXPECT_EQ_INT(0, mdb_wal_append_points(wal, POINTS, ids, times, types, intervals, values,
                                           &ticket));
    EXPECT_EQ_UINT64(1001, ticket);
    EXPECT_EQ_UINT64(ops + 1, mdb_io_mem_ops(io));

    /* Strings that are the same ones: the record is compressed */
    char value[512];
    memset(value, 'a', sizeof(value) - 1);
    value[sizeof(value) - 1] = '\0';
    mdb_catalog_label_t labels[] = {{"hostname", value}, {"other", value}};
    uint64_t before = mdb_wal_size(wal);
    EXPECT_EQ_INT(0, mdb_wal_append_series(wal, 5, 1, "metric", TIME, labels, 2, &ticket));
    OK((mdb_wal_size(wal) - before) < 200);
    mdb_wal_close(wal);

    events_t events = EVENTS_INIT;
    events_t want = EVENTS_INIT;
    mdb_wal_read_t info;
    EXPECT_EQ_INT(0, mdb_wal_read(io, "db", test_uuid, SEQ, &events_reader, &events, &info));
    EXPECT_EQ_UINT64(4, info.records);
    EXPECT_EQ_UINT64(POINTS, info.points);
    events_points(&want, WAL_POINTS_MAX, ids, times, types64, intervals, values);
    events_points(&want, WAL_POINTS_MAX, ids + WAL_POINTS_MAX, times + WAL_POINTS_MAX,
                  types64 + WAL_POINTS_MAX, intervals + WAL_POINTS_MAX, values + WAL_POINTS_MAX);
    events_points(&want, POINTS - 2 * WAL_POINTS_MAX, ids + 2 * WAL_POINTS_MAX,
                  times + 2 * WAL_POINTS_MAX, types64 + 2 * WAL_POINTS_MAX,
                  intervals + 2 * WAL_POINTS_MAX, values + 2 * WAL_POINTS_MAX);
    events_series(&want, 5, 1, "metric", TIME, labels, 2);
    EXPECT_EQ_UINT64(want.hash, events.hash);
    EXPECT_EQ_UINT64(4, events.events);

    /* A list in a segment and in the next one: it is defined in both, and
     * its first sample of the second one has its values, not what they
     * changed. Two lists have the numbers 0 and 1 in every segment. */
    uint64_t prev_a[3] = {0};
    uint64_t prev_b[2] = {0};
    mdb_wal_list_t list_a = {.prev = prev_a};
    mdb_wal_list_t list_b = {.prev = prev_b};
    uint64_t values_a[3] = {10, 20, 30};
    uint64_t values_b[2] = {7, 8};

    EXPECT_EQ_INT(0, mdb_wal_segment_create(io, "db", test_uuid, SEQ + 1));
    EXPECT_EQ_INT(0, mdb_wal_open(io, "db", test_uuid, SEQ + 1, 0, &wal));
    EXPECT_EQ_INT(0, mdb_wal_append_sample(wal, &list_a, 3, ids, types, intervals, TIME, values_a,
                                           NULL));
    EXPECT_EQ_INT(0, mdb_wal_append_sample(wal, &list_b, 2, ids + 10, types, intervals, TIME,
                                           values_b, NULL));
    values_a[0] = 11;
    EXPECT_EQ_INT(0, mdb_wal_append_sample(wal, &list_a, 3, ids, types, intervals, TIME + 1,
                                           values_a, NULL));
    EXPECT_EQ_UINT64(0, list_a.number);
    EXPECT_EQ_UINT64(1, list_b.number);
    mdb_wal_close(wal);

    EXPECT_EQ_INT(0, mdb_wal_segment_create(io, "db", test_uuid, SEQ + 2));
    EXPECT_EQ_INT(0, mdb_wal_open(io, "db", test_uuid, SEQ + 2, 0, &wal));
    values_b[1] = 9;
    EXPECT_EQ_INT(0, mdb_wal_append_sample(wal, &list_b, 2, ids + 10, types, intervals, TIME + 2,
                                           values_b, NULL));
    values_a[2] = 33;
    EXPECT_EQ_INT(0, mdb_wal_append_sample(wal, &list_a, 3, ids, types, intervals, TIME + 3,
                                           values_a, NULL));
    EXPECT_EQ_UINT64(SEQ + 2, list_a.seq);
    EXPECT_EQ_UINT64(1, list_a.number);
    EXPECT_EQ_UINT64(0, list_b.number);
    mdb_wal_close(wal);

    static dump_t dump;
    memset(&dump, 0, sizeof(dump));
    EXPECT_EQ_INT(0, mdb_wal_read(io, "db", test_uuid, SEQ + 2, &dumper, &dump, &info));
    EXPECT_EQ_STR("point 31 +2 type 2 interval 10000 value 7\n"
                  "point 34 +2 type 2 interval 10000 value 9\n"
                  "point 1 +3 type 2 interval 10000 value 11\n"
                  "point 4 +3 type 2 interval 10000 value 20\n"
                  "point 7 +3 type 2 interval 10000 value 33\n", dump.text);
    EXPECT_EQ_UINT64(4, info.records);

    free(ids);
    free(times);
    free(intervals);
    free(values);
    free(types);
    free(types64);
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    return 0;
}

/* What is not added, and the segments that are not read */
DEF_TEST(invalid)
{
    mdb_io_t *io = database();
    OK(io != NULL);
    mdb_wal_t *wal = NULL;
    mdb_wal_read_t info;

    EXPECT_EQ_INT(EINVAL, mdb_wal_segment_create(NULL, "db", test_uuid, SEQ));
    EXPECT_EQ_INT(EINVAL, mdb_wal_segment_create(io, NULL, test_uuid, SEQ));
    EXPECT_EQ_INT(EINVAL, mdb_wal_segment_create(io, "db", NULL, SEQ));
    EXPECT_EQ_INT(EINVAL, mdb_wal_segment_create(io, "db", test_uuid, 0));
    EXPECT_EQ_INT(ENOENT, mdb_wal_segment_create(io, "none", test_uuid, SEQ));
    EXPECT_EQ_INT(EINVAL, mdb_wal_open(io, "db", test_uuid, SEQ, 0, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_open(io, "db", test_uuid, 0, 0, &wal));
    EXPECT_EQ_INT(ENOENT, mdb_wal_open(io, "db", test_uuid, SEQ, 0, &wal));
    OK(wal == NULL);
    EXPECT_EQ_INT(ENOENT, mdb_wal_read(io, "db", test_uuid, SEQ, NULL, NULL, &info));
    EXPECT_EQ_INT(EINVAL, mdb_wal_read(io, "db", test_uuid, 0, NULL, NULL, &info));
    EXPECT_EQ_INT(ENOENT, mdb_wal_segment_end(io, "db", SEQ, WAL_HEADER_SIZE));
    EXPECT_EQ_INT(EINVAL, mdb_wal_segment_end(io, "db", SEQ, 10));
    EXPECT_EQ_UINT64(0, mdb_wal_seq(NULL));
    EXPECT_EQ_UINT64(0, mdb_wal_size(NULL));
    EXPECT_EQ_UINT64(0, mdb_wal_ticket(NULL));
    EXPECT_EQ_UINT64(0, mdb_wal_durable(NULL));
    OK(mdb_wal_failed(NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_sync(NULL, NULL));

    EXPECT_EQ_INT(0, mdb_wal_segment_create(io, "db", test_uuid, SEQ));
    EXPECT_EQ_INT(0, mdb_wal_open(io, "db", test_uuid, SEQ, 0, &wal));

    uint64_t ids[2] = {1, 2};
    uint8_t types[2] = {0, 0};
    uint64_t prev[2] = {0};
    mdb_wal_list_t list = {.prev = prev};
    mdb_wal_list_t no_prev = {0};
    mdb_catalog_label_t labels[] = {{"name", "value"}};
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_points(wal, 0, ids, ids, types, ids, ids, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_points(wal, 2, NULL, ids, types, ids, ids, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_points(NULL, 2, ids, ids, types, ids, ids, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_sample(wal, &list, 0, ids, types, ids, TIME, ids, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_sample(wal, &list, WAL_POINTS_MAX + 1, ids, types, ids,
                                                TIME, ids, NULL));
    EXPECT_EQ_INT(EINVAL,
                  mdb_wal_append_sample(wal, &no_prev, 2, ids, types, ids, TIME, ids, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_sample(wal, NULL, 2, ids, types, ids, TIME, ids, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_series(wal, 0, 1, "metric", TIME, labels, 1, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_series(wal, 1, 0, "metric", TIME, labels, 1, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_series(wal, 1, 1, NULL, TIME, labels, 1, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_series(wal, 1, 1, "metric", TIME, NULL, 1, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_removal(wal, 0, TIME, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_wal_append_family(wal, NULL, 0, NULL, NULL, NULL));
    /* nothing was added */
    EXPECT_EQ_UINT64(WAL_HEADER_SIZE, mdb_wal_size(wal));
    EXPECT_EQ_UINT64(0, mdb_wal_ticket(wal));

    /* A record that is too big */
    char *big = malloc(WAL_CONTENT_MAX + 1);
    OK(big != NULL);
    for (size_t i = 0; i < WAL_CONTENT_MAX; i++)
        big[i] = (char)('a' + (i * 7 + i / 13) % 26);
    big[WAL_CONTENT_MAX] = '\0';
    mdb_catalog_label_t big_labels[] = {{"name", big}};
    OK(mdb_wal_append_series(wal, 1, 1, "metric", TIME, big_labels, 1, NULL) != 0);
    EXPECT_EQ_UINT64(WAL_HEADER_SIZE, mdb_wal_size(wal));
    OK(!mdb_wal_failed(wal));
    free(big);

    EXPECT_EQ_INT(0, mdb_wal_append_removal(wal, 5, TIME, NULL));
    mdb_wal_close(wal);

    /* The segment of another database, of another sequence, and of a
     * version that is not known */
    uint8_t other_uuid[WAL_UUID_SIZE];
    memcpy(other_uuid, test_uuid, sizeof(other_uuid));
    other_uuid[3] ^= 1;
    EXPECT_EQ_INT(EBADMSG, mdb_wal_read(io, "db", other_uuid, SEQ, NULL, NULL, &info));
    EXPECT_EQ_INT(0, mdb_io_rename(io, SEGMENT, "db/wal/00000089.wal"));
    EXPECT_EQ_INT(EBADMSG, mdb_wal_read(io, "db", test_uuid, 137, NULL, NULL, &info));
    EXPECT_EQ_INT(EBADMSG, mdb_wal_open(io, "db", test_uuid, 137, 0, &wal));
    EXPECT_EQ_INT(0, mdb_io_rename(io, "db/wal/00000089.wal", SEGMENT));
    EXPECT_EQ_INT(0, mdb_wal_read(io, "db", test_uuid, SEQ, NULL, NULL, &info));
    EXPECT_EQ_UINT64(1, info.records);

    size_t size = 0;
    uint8_t *data = file_bytes(io, SEGMENT, &size);
    OK(data != NULL);
    data[8] = 2;
    EXPECT_EQ_INT(0, file_put(io, SEGMENT, data, size));
    EXPECT_EQ_INT(ENOTSUP, mdb_wal_read(io, "db", test_uuid, SEQ, NULL, NULL, &info));
    data[8] = 0;
    EXPECT_EQ_INT(0, file_put(io, SEGMENT, data, size));
    EXPECT_EQ_INT(EBADMSG, mdb_wal_read(io, "db", test_uuid, SEQ, NULL, NULL, &info));
    EXPECT_EQ_INT(0, file_put(io, SEGMENT, data, 20));
    EXPECT_EQ_INT(EBADMSG, mdb_wal_read(io, "db", test_uuid, SEQ, NULL, NULL, &info));
    EXPECT_EQ_INT(0, file_put(io, SEGMENT, data, 0));
    EXPECT_EQ_INT(EBADMSG, mdb_wal_read(io, "db", test_uuid, SEQ, NULL, NULL, &info));
    free(data);

    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    return 0;
}

/* Number of the first things that are whole in the first size bytes. */
static size_t things_before(const uint64_t *ends, size_t num, uint64_t size)
{
    size_t n = 0;

    while ((n < num) && (ends[n] <= size))
        n++;

    return n;
}

/* A segment that is cut in any byte, and with any bit changed: what is
 * read is the first things, all the ones that are before */
DEF_TEST(damage)
{
    enum { THINGS = 36 };
    mdb_io_t *io = database();
    OK(io != NULL);
    expect_t expect;
    EXPECT_EQ_INT(0, expect_init(&expect, THINGS));

    uint64_t ends[THINGS];
    EXPECT_EQ_INT(0, things_add(io, THINGS, 0, ends, NULL));

    size_t size = 0;
    uint8_t *data = file_bytes(io, SEGMENT, &size);
    OK(data != NULL);
    EXPECT_EQ_UINT64(ends[THINGS - 1], size);
    printf("%d things in %zu bytes\n", THINGS, size);

    /* cut: and then it is ended there, with its close */
    int fails = 0;
    for (size_t cut = WAL_HEADER_SIZE; cut <= size; cut++) {
        /* some of them in the test: the ones of the first record too */
        if ((cut > 120) && (cut != size) && !SWEEP_PICK(cut, 41))
            continue;

        if (file_put(io, SEGMENT, data, cut) != 0)
            fails++;

        size_t want = things_before(ends, THINGS, cut);
        events_t events = EVENTS_INIT;
        mdb_wal_read_t info;
        int status = mdb_wal_read(io, "db", test_uuid, SEQ, &events_reader, &events, &info);
        if ((status != 0) || (expect_things(&expect, &events) != want) || info.closed ||
            (info.size != cut) || (info.valid > cut) ||
            (info.valid < (want == 0 ? WAL_HEADER_SIZE : ends[want - 1]))) {
            printf("cut at %zu: status %d, %" PRIu64 " events, want %zu things\n", cut, status,
                   events.events, want);
            fails++;
            continue;
        }

        if ((cut % 5) != 0)
            continue;

        events = EVENTS_INIT;
        mdb_wal_read_t ended;
        if ((mdb_wal_segment_end(io, "db", SEQ, info.valid) != 0) ||
            (mdb_wal_read(io, "db", test_uuid, SEQ, &events_reader, &events, &ended) != 0) ||
            (expect_things(&expect, &events) != want) || !ended.closed ||
            (ended.valid != ended.size) || (ended.size <= info.valid))
            fails++;
    }
    EXPECT_EQ_INT(0, fails);

    /* every bit: also the ones of its header, that is not a segment then */
    size_t refused = 0;
    EXPECT_EQ_INT(0, file_put(io, SEGMENT, data, size));
    size_t flips = 0;
    for (size_t offset = 0; offset < size; offset++) {
        for (unsigned int bit = 0; bit < 8; bit++) {
            /* in the test all the bits of the header, and some of the rest */
            if ((offset >= WAL_HEADER_SIZE) && !SWEEP_PICK(offset * 8 + bit, 331))
                continue;
            flips++;

            if (file_flip(io, SEGMENT, offset, bit) != 0)
                fails++;

            events_t events = EVENTS_INIT;
            mdb_wal_read_t info;
            int status = mdb_wal_read(io, "db", test_uuid, SEQ, &events_reader, &events, &info);

            if (file_flip(io, SEGMENT, offset, bit) != 0)
                fails++;

            if (offset < WAL_HEADER_SIZE) {
                /* the bytes that are reserved are not read */
                bool reserved = ((offset >= 12) && (offset < 16)) ||
                                ((offset >= 40) && (offset < 44));
                if (reserved ? (status != 0) && !reserved
                             : (status != EBADMSG) && (status != ENOTSUP))
                    fails++;
                refused++;
                continue;
            }

            size_t want = things_before(ends, THINGS, offset);
            if ((status != 0) || (expect_things(&expect, &events) != want) || info.closed) {
                printf("bit %u of the byte %zu: status %d, %" PRIu64 " events, want %zu "
                       "things\n", bit, offset, status, events.events, want);
                fails++;
            }
        }
    }
    printf("%zu bits changed: %zu in the header\n", flips, refused);
    EXPECT_EQ_INT(0, fails);

    /* Bytes that are not a record after the last one: zeros and other
     * bytes, and a record that is valid after them, that is not read */
    uint8_t *more = malloc(2 * size);
    OK(more != NULL);
    memcpy(more, data, (size_t)ends[19]);
    memset(more + ends[19], 0, 64);
    memcpy(more + ends[19] + 64, data + ends[19], size - (size_t)ends[19]);
    EXPECT_EQ_INT(0, file_put(io, SEGMENT, more, size + 64));
    events_t events = EVENTS_INIT;
    mdb_wal_read_t info;
    EXPECT_EQ_INT(0, mdb_wal_read(io, "db", test_uuid, SEQ, &events_reader, &events, &info));
    EXPECT_EQ_INT(20, expect_things(&expect, &events));
    EXPECT_EQ_UINT64(ends[19], info.valid);
    OK(!info.closed);
    free(more);

    free(data);
    free(expect.first);
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    return 0;
}

/* What is written with the power cut after every operation */
enum { POWER_THINGS = 45 };

typedef struct {
    const expect_t *expect;
    size_t added;   /* things that were given to the WAL */
    size_t durable; /* things that were added before the last synchronization */
    bool created;
    size_t states;
    size_t read;
    size_t lost;   /* things that were durable are not read */
    size_t wrong;  /* what is read is not the first things */
    size_t failed; /* the segment is not read */
    size_t partial;
    char first[160];
} power_t;

static void power_look(power_t *power, mdb_io_t *after, const mdb_io_mem_op_t *op)
{
    events_t events = EVENTS_INIT;
    mdb_wal_read_t info;
    const char *what = NULL;

    power->states++;

    int status = mdb_wal_read(after, "db", test_uuid, SEQ, &events_reader, &events, &info);
    if (status != 0) {
        /* it was not created yet */
        if (power->created) {
            power->failed++;
            what = "the segment is not read";
        }
    } else {
        power->read++;

        size_t things = expect_things(power->expect, &events);
        if ((things == SIZE_MAX) || (things > power->added)) {
            power->wrong++;
            what = "what is read was not written";
        } else if (things < power->durable) {
            power->lost++;
            what = "something that was durable is lost";
        }

        /* and it is ended there */
        events = EVENTS_INIT;
        if ((mdb_wal_segment_end(after, "db", SEQ, info.valid) != 0) ||
            (mdb_wal_read(after, "db", test_uuid, SEQ, &events_reader, &events, &info) != 0) ||
            (expect_things(power->expect, &events) != things) || !info.closed) {
            power->wrong++;
            what = "the segment is not ended";
        }
    }

    if ((what != NULL) && (power->first[0] == '\0'))
        snprintf(power->first, sizeof(power->first), "%s after %s of %s", what,
                 op != NULL ? mdb_io_mem_kind_name(op->kind) : "the end",
                 op != NULL ? op->path : "all");
}

static void power_cut(power_t *power, mdb_io_t *io, const mdb_io_mem_op_t *op)
{
    /* all the ways, with holes: a record that is written when one before
     * it is not */
    mdb_io_mem_enum_t all = {.holes = true};
    size_t states = 0;

    do {
        mdb_io_t *after = mdb_io_mem_clone(io);
        if ((after == NULL) || (mdb_io_mem_crash(after, mdb_io_mem_choose_enum, &all) != 0)) {
            power->failed++;
            mdb_io_mem_free(after);
            return;
        }
        power_look(power, after, op);
        mdb_io_mem_free(after);
    } while (mdb_io_mem_enum_next(&all) && (++states < SWEEP_NUM(600, 6)));

    if (!all.overflow && (states < SWEEP_NUM(600, 6)))
        return;

    power->partial++;
    for (int n = 0; n < SWEEP_NUM(20, 2); n++) {
        mdb_io_t *after = mdb_io_mem_clone(io);
        if ((after == NULL) ||
            (mdb_io_mem_crash(after, mdb_io_mem_choose_random, &rnd_state) != 0)) {
            power->failed++;
            mdb_io_mem_free(after);
            return;
        }
        power_look(power, after, op);
        mdb_io_mem_free(after);
    }
}

static void power_hook(void *ctx, mdb_io_t *io, const mdb_io_mem_op_t *op)
{
    if (mdb_io_mem_kind_writes(op->kind))
        power_cut(ctx, io, op);
}

/* Create a segment and add things to it, with a synchronization after
 * some of them. */
static int power_steps(mdb_io_t *io, power_t *power, size_t every)
{
    static test_lists_t lists;
    mdb_wal_t *wal = NULL;

    lists_init(&lists);

    int status = mdb_wal_segment_create(io, "db", test_uuid, SEQ);
    if (status != 0)
        return status;
    power->created = true;

    status = mdb_wal_open(io, "db", test_uuid, SEQ, 0, &wal);

    for (size_t n = 0; (status == 0) && (n < POWER_THINGS); n++) {
        power->added = n + 1;
        uint64_t ticket = 0;
        status = thing_add(wal, &lists, n, &ticket);
        if ((status == 0) && (ticket != (n + 1)))
            status = -1;

        if ((status == 0) && (((n + 1) % every) == 0)) {
            uint64_t durable = 0;
            status = mdb_wal_sync(wal, &durable);
            /* all the tickets that were given are durable */
            if ((status == 0) && (durable != (n + 1)))
                status = -1;
            if (status == 0)
                power->durable = n + 1;
        }
    }

    mdb_wal_close(wal);

    return status;
}

static int power_run(power_t *power, const expect_t *expect, size_t every, uint64_t skip)
{
    memset(power, 0, sizeof(*power));
    power->expect = expect;

    mdb_io_t *io = database();
    if (io == NULL)
        return -1;

    if (skip > 0)
        mdb_io_mem_fault(io, skip, MDB_IO_MEM_FAULT_SKIP, 0, false);
    mdb_io_mem_hook(io, power_hook, power);
    uint64_t before = mdb_io_mem_ops(io);
    int status = power_steps(io, power, every);
    int ops = (int)(mdb_io_mem_ops(io) - before);
    mdb_io_mem_hook(io, NULL, NULL);

    if (status == 0)
        power_cut(power, io, NULL);

    mdb_io_mem_free(io);

    return status == 0 ? ops : -1;
}

typedef struct {
    size_t num;
    uint64_t numbers[64];
} syncs_t;

static void syncs_hook(void *ctx, __attribute__((unused)) mdb_io_t *io, const mdb_io_mem_op_t *op)
{
    syncs_t *syncs = ctx;

    if (((op->kind == MDB_IO_MEM_SYNC) || (op->kind == MDB_IO_MEM_SYNC_DIR)) &&
        (syncs->num < 64))
        syncs->numbers[syncs->num++] = op->number;
}

/* The power is cut after every operation: what is read is always the first
 * things that were added, and all the ones that were synchronized. Without
 * a synchronization it is not so. */
DEF_TEST(power)
{
    static power_t power;
    expect_t expect;
    EXPECT_EQ_INT(0, expect_init(&expect, POWER_THINGS));

    int ops = power_run(&power, &expect, 6, 0);
    printf("%d operations, %zu states, %zu with the segment, %zu cuts with only some of "
           "them. %s\n", ops, power.states, power.read, power.partial, power.first);
    OK(ops > 50);
    OK(power.read > SWEEP_NUM(1000, 100));
    EXPECT_EQ_INT(0, power.failed);
    EXPECT_EQ_INT(0, power.wrong);
    EXPECT_EQ_INT(0, power.lost);

    /* with a synchronization after every thing */
    ops = power_run(&power, &expect, 1, 0);
    printf("%d operations, %zu states. %s\n", ops, power.states, power.first);
    EXPECT_EQ_INT(0, power.failed);
    EXPECT_EQ_INT(0, power.wrong);
    EXPECT_EQ_INT(0, power.lost);

    /* The synchronizations: the file and the directory of the new segment,
     * and the ones of the things */
    mdb_io_t *io = database();
    OK(io != NULL);
    static syncs_t syncs;
    static power_t count;
    memset(&syncs, 0, sizeof(syncs));
    memset(&count, 0, sizeof(count));
    mdb_io_mem_hook(io, syncs_hook, &syncs);
    uint64_t before = mdb_io_mem_ops(io);
    EXPECT_EQ_INT(0, power_steps(io, &count, 6));
    mdb_io_mem_free(io);
    EXPECT_EQ_INT(2 + POWER_THINGS / 6, syncs.num);

    size_t seen = 0;
    size_t tried = 0;
    for (size_t i = 0; i < syncs.num; i++) {
        /* in the test, some of them */
        if (!SWEEP_PICK(i, 4))
            continue;
        tried++;

        ops = power_run(&power, &expect, 6, syncs.numbers[i] - before);
        OK1(ops > 0, "power_run");
        if ((power.lost > 0) || (power.failed > 0))
            seen++;
        else
            printf("without the synchronization %zu nothing is seen\n", i);
    }
    EXPECT_EQ_INT(tried, seen);

    free(expect.first);

    return 0;
}

/* Every operation fails, one by one: the error is returned, nothing more
 * is added, and what was synchronized is read */
DEF_TEST(faults)
{
    static power_t count;
    expect_t expect;
    EXPECT_EQ_INT(0, expect_init(&expect, POWER_THINGS));

    memset(&count, 0, sizeof(count));
    mdb_io_t *io = database();
    OK(io != NULL);
    uint64_t before = mdb_io_mem_ops(io);
    EXPECT_EQ_INT(0, power_steps(io, &count, 6));
    uint64_t ops = mdb_io_mem_ops(io) - before;
    mdb_io_mem_free(io);
    printf("%" PRIu64 " operations\n", ops);

    int fails = 0;
    for (int fault = 0; fault < 3; fault++) {
        for (uint64_t n = 1; n <= ops; n++) {
            static power_t power;
            memset(&power, 0, sizeof(power));
            power.expect = &expect;

            io = database();
            OK1(io != NULL, "database");
            mdb_io_mem_fault(io, n, fault == 2 ? MDB_IO_MEM_FAULT_SHORT : MDB_IO_MEM_FAULT_ERROR,
                             fault == 0 ? EIO : ENOSPC, false);
            int status = power_steps(io, &power, 6);
            mdb_io_mem_fault(io, 0, MDB_IO_MEM_FAULT_ERROR, 0, false);

            if (status != (fault == 0 ? EIO : ENOSPC)) {
                printf("fault %d at the operation %" PRIu64 ": the steps return %d\n", fault, n,
                       status);
                fails++;
            }

            if (mdb_io_mem_open_files(io) != 0)
                fails++;

            /* as it is, and with the power cut */
            for (int cut = 0; power.created && (cut < 2); cut++) {
                if ((cut == 1) && (mdb_io_mem_crash(io, NULL, NULL) != 0))
                    fails++;

                mdb_io_t *copy = mdb_io_mem_clone(io);
                OK1(copy != NULL, "mdb_io_mem_clone");
                power_look(&power, copy, NULL);
                mdb_io_mem_free(copy);
                if ((power.failed > 0) || (power.lost > 0) || (power.wrong > 0)) {
                    printf("fault %d at the operation %" PRIu64 ": %s\n", fault, n, power.first);
                    fails++;
                    break;
                }
            }

            mdb_io_mem_free(io);
        }
    }
    EXPECT_EQ_INT(0, fails);

    /* After a write that fails nothing more is added: the file can have a
     * part of a record */
    io = database();
    OK(io != NULL);
    mdb_wal_t *wal = NULL;
    EXPECT_EQ_INT(0, mdb_wal_segment_create(io, "db", test_uuid, SEQ));
    EXPECT_EQ_INT(0, mdb_wal_open(io, "db", test_uuid, SEQ, 0, &wal));
    uint64_t ticket = 0;
    EXPECT_EQ_INT(0, mdb_wal_append_removal(wal, 1, TIME, &ticket));
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_SHORT, ENOSPC, false);
    EXPECT_EQ_INT(ENOSPC, mdb_wal_append_removal(wal, 2, TIME, &ticket));
    OK(mdb_wal_failed(wal));
    EXPECT_EQ_INT(EIO, mdb_wal_append_removal(wal, 3, TIME, &ticket));
    EXPECT_EQ_INT(EIO, mdb_wal_sync(wal, NULL));
    EXPECT_EQ_UINT64(1, mdb_wal_ticket(wal));
    EXPECT_EQ_UINT64(0, mdb_wal_durable(wal));
    mdb_wal_close(wal);
    mdb_wal_read_t info;
    EXPECT_EQ_INT(0, mdb_wal_read(io, "db", test_uuid, SEQ, NULL, NULL, &info));
    EXPECT_EQ_UINT64(1, info.records);
    OK(info.size > info.valid);
    mdb_io_mem_free(io);

    /* and after a synchronization that fails */
    io = database();
    OK(io != NULL);
    EXPECT_EQ_INT(0, mdb_wal_segment_create(io, "db", test_uuid, SEQ));
    EXPECT_EQ_INT(0, mdb_wal_open(io, "db", test_uuid, SEQ, 0, &wal));
    EXPECT_EQ_INT(0, mdb_wal_append_removal(wal, 1, TIME, &ticket));
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, EIO, false);
    uint64_t durable = 99;
    EXPECT_EQ_INT(EIO, mdb_wal_sync(wal, &durable));
    EXPECT_EQ_UINT64(0, durable);
    OK(mdb_wal_failed(wal));
    EXPECT_EQ_INT(EIO, mdb_wal_append_removal(wal, 2, TIME, &ticket));
    EXPECT_EQ_INT(EIO, mdb_wal_sync(wal, &durable));
    mdb_wal_close(wal);
    mdb_io_mem_free(io);

    /* An error when a segment is read is not its end */
    io = database();
    OK(io != NULL);
    EXPECT_EQ_INT(0, things_add(io, POWER_THINGS, 0, NULL, NULL));
    before = mdb_io_mem_ops(io);
    EXPECT_EQ_INT(0, mdb_wal_read(io, "db", test_uuid, SEQ, NULL, NULL, &info));
    ops = mdb_io_mem_ops(io) - before;
    for (uint64_t n = 1; n <= ops; n++) {
        mdb_io_mem_fault(io, n, MDB_IO_MEM_FAULT_ERROR, EIO, false);
        if (mdb_wal_read(io, "db", test_uuid, SEQ, NULL, NULL, &info) != EIO)
            fails++;
        if (mdb_io_mem_open_files(io) != 0)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    mdb_io_mem_free(io);

    free(expect.first);

    return 0;
}

enum { THREADS = 4, THREAD_BATCHES = 1500, THREAD_POINTS = 8 };

typedef struct {
    mdb_wal_t *wal;
    uint64_t id;
    int fails;
    uint64_t last_ticket;
} thread_ctx_t;

/* Points of the series of the thread, with times that grow */
static void *thread_append(void *arg)
{
    thread_ctx_t *ctx = arg;
    uint64_t ids[THREAD_POINTS];
    uint64_t times[THREAD_POINTS];
    uint8_t types[THREAD_POINTS];
    uint64_t intervals[THREAD_POINTS];
    uint64_t values[THREAD_POINTS];
    uint64_t prev[THREAD_POINTS] = {0};
    mdb_wal_list_t list = {.prev = prev};

    for (size_t i = 0; i < THREAD_POINTS; i++) {
        ids[i] = ctx->id * 100 + i;
        types[i] = MDB_VALUE_TYPE_COUNTER_UINT64;
        intervals[i] = 1000;
    }

    for (uint64_t n = 0; n < THREAD_BATCHES; n++) {
        uint64_t ticket = 0;
        int status = 0;

        for (size_t i = 0; i < THREAD_POINTS; i++) {
            times[i] = TIME + n;
            values[i] = n * (i + 1);
        }

        /* a batch of points, and a sample of its list */
        if ((n % 2) == 0)
            status = mdb_wal_append_points(ctx->wal, THREAD_POINTS, ids, times, types, intervals,
                                           values, &ticket);
        else
            status = mdb_wal_append_sample(ctx->wal, &list, THREAD_POINTS, ids, types, intervals,
                                           TIME + n, values, &ticket);

        /* the tickets grow */
        if ((status != 0) || (ticket <= ctx->last_ticket))
            ctx->fails++;
        ctx->last_ticket = ticket;

        if ((n % 100) == 99) {
            uint64_t durable = 0;
            if ((mdb_wal_sync(ctx->wal, &durable) != 0) || (durable < ticket))
                ctx->fails++;
        }
    }

    return NULL;
}

typedef struct {
    uint64_t next[THREADS + 1]; /* the batch of every thread that has to come */
    uint64_t wrong;
} thread_read_t;

static int thread_points(void *ctx, size_t n, const uint64_t *ids, const uint64_t *times,
                         __attribute__((unused)) const uint64_t *types,
                         __attribute__((unused)) const uint64_t *intervals,
                         const uint64_t *values)
{
    thread_read_t *read = ctx;
    uint64_t thread = ids[0] / 100;

    if ((n != THREAD_POINTS) || (thread == 0) || (thread > THREADS)) {
        read->wrong++;
        return 0;
    }

    uint64_t batch = read->next[thread]++;
    for (size_t i = 0; i < n; i++) {
        if ((ids[i] != (thread * 100 + i)) || (times[i] != (TIME + batch)) ||
            (values[i] != (batch * (i + 1))))
            read->wrong++;
    }

    return 0;
}

/* Several threads add records and synchronize: the ones of every thread
 * are read in the order in which it added them */
DEF_TEST(threads)
{
    pthread_t threads[THREADS];
    thread_ctx_t ctx[THREADS];

    mdb_io_t *io = database();
    OK(io != NULL);
    mdb_wal_t *wal = NULL;
    EXPECT_EQ_INT(0, mdb_wal_segment_create(io, "db", test_uuid, SEQ));
    EXPECT_EQ_INT(0, mdb_wal_open(io, "db", test_uuid, SEQ, 0, &wal));

    for (int i = 0; i < THREADS; i++) {
        ctx[i] = (thread_ctx_t){.wal = wal, .id = (uint64_t)i + 1};
        OK(pthread_create(&threads[i], NULL, thread_append, &ctx[i]) == 0);
    }
    for (int i = 0; i < THREADS; i++) {
        OK(pthread_join(threads[i], NULL) == 0);
        EXPECT_EQ_INT(0, ctx[i].fails);
    }

    EXPECT_EQ_UINT64(THREADS * THREAD_BATCHES, mdb_wal_ticket(wal));
    EXPECT_EQ_INT(0, mdb_wal_sync(wal, NULL));
    EXPECT_EQ_UINT64(THREADS * THREAD_BATCHES, mdb_wal_durable(wal));
    mdb_wal_close(wal);

    static thread_read_t read;
    memset(&read, 0, sizeof(read));
    mdb_wal_reader_t reader = {.points = thread_points};
    mdb_wal_read_t info;
    EXPECT_EQ_INT(0, mdb_wal_read(io, "db", test_uuid, SEQ, &reader, &read, &info));
    EXPECT_EQ_UINT64(0, read.wrong);
    for (int i = 1; i <= THREADS; i++)
        EXPECT_EQ_UINT64(THREAD_BATCHES, read.next[i]);
    /* every thread has its list */
    EXPECT_EQ_UINT64(THREADS * THREAD_BATCHES + THREADS, info.records);
    EXPECT_EQ_UINT64(THREADS * THREAD_BATCHES * THREAD_POINTS, info.points);

    mdb_io_mem_free(io);

    return 0;
}

/* The files of the system */
DEF_TEST(posix)
{
    enum { THINGS = 500 };
    char dir[] = "wal_test.XXXXXX";
    OK(mkdtemp(dir) != NULL);

    char wal_dir[64];
    char path[96];
    snprintf(wal_dir, sizeof(wal_dir), "%s/wal", dir);

    mdb_io_t *io = mdb_io_posix();
    static test_lists_t lists;
    lists_init(&lists);
    expect_t expect;
    EXPECT_EQ_INT(0, expect_init(&expect, THINGS));

    mdb_wal_t *wal = NULL;
    int status = mdb_io_mkdir(io, wal_dir);
    if (status == 0)
        status = mdb_wal_segment_create(io, dir, test_uuid, 7);
    if (status == 0)
        status = mdb_wal_open(io, dir, test_uuid, 7, 0, &wal);
    for (size_t n = 0; (status == 0) && (n < THINGS); n++) {
        status = thing_add(wal, &lists, n, NULL);
        if ((status == 0) && ((n % 50) == 49))
            status = mdb_wal_sync(wal, NULL);
    }
    mdb_wal_close(wal);

    events_t events = EVENTS_INIT;
    mdb_wal_read_t info = {0};
    if (status == 0)
        status = mdb_wal_read(io, dir, test_uuid, 7, &events_reader, &events, &info);
    size_t things = expect_things(&expect, &events);
    bool closed = info.closed;
    if (status == 0)
        status = mdb_wal_segment_end(io, dir, 7, info.valid);
    if (status == 0)
        status = mdb_wal_read(io, dir, test_uuid, 7, NULL, NULL, &info);

    mdb_wal_path(dir, 7, path, sizeof(path));
    mdb_io_unlink(io, path);
    mdb_io_rmdir(io, wal_dir);
    EXPECT_EQ_INT(0, mdb_io_rmdir(io, dir));
    EXPECT_EQ_INT(0, status);
    EXPECT_EQ_INT(THINGS, things);
    OK(!closed);
    OK(info.closed);

    free(expect.first);

    return 0;
}

int main(int argc, char **argv)
{
    /* the segments of reference in a file, for the test of the tool: the
     * one of the states of a state set, and the one of the other records */
    if ((argc == 3) && (strcmp(argv[1], "--states") == 0)) {
        FILE *file = fopen(argv[2], "wb");
        if (file == NULL)
            return 1;
        size_t written = fwrite(reference_states, 1, sizeof(reference_states), file);
        return (fclose(file) == 0) && (written == sizeof(reference_states)) ? 0 : 1;
    }

    if ((argc == 3) && (strcmp(argv[1], "--reference") == 0)) {
        FILE *file = fopen(argv[2], "wb");
        if (file == NULL)
            return 1;
        size_t written = fwrite(reference, 1, sizeof(reference), file);
        return (fclose(file) == 0) && (written == sizeof(reference)) ? 0 : 1;
    }

    RUN_TEST(reference);
    RUN_TEST(states);
    RUN_TEST(roundtrip);
    RUN_TEST(records);
    RUN_TEST(invalid);
    RUN_TEST(damage);
    RUN_TEST(power);
    RUN_TEST(faults);
    RUN_TEST(threads);
    RUN_TEST(posix);

    END_TEST;
}
