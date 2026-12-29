// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/common.h"
#include "libmdb/catalog.h"
#include "libmdb/crc32c.h"
#include "libmdb/test/io_mem.h"
#include "libmdb/le.h"
#include "libmdb/test/sweep.h"
#include "libtest/testing.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const uint8_t test_uuid[CATALOG_UUID_SIZE] = {0x6f, 0x1c, 0x2a, 0x90, 0x5b, 0x7e,
                                                     0x4d, 0x11, 0x9a, 0x3c, 0x0e, 0x8d,
                                                     0x4f, 0x2b, 0x7a, 0x15};

#define COPY0 "db/catalog/00000007-0.cat"
#define COPY1 "db/catalog/00000007-1.cat"

static uint64_t rnd_state = 0x9e3779b97f4a7c15ULL;

static uint64_t rnd(void)
{
    rnd_state ^= rnd_state << 13;
    rnd_state ^= rnd_state >> 7;
    rnd_state ^= rnd_state << 17;
    return rnd_state;
}

/* The records of the tests: the record number n is always the same one. */
typedef enum {
    RECORD_METRIC,
    RECORD_SERIES,
    RECORD_REMOVAL,
    RECORD_FAMILY,
    RECORD_STATES,
} record_kind_t;

typedef struct {
    record_kind_t kind;
    uint64_t id;
    uint32_t metric;
    uint64_t created;
    size_t labels_num;
    mdb_catalog_label_t labels[4];
    char name[64];
    char unit[16];
    char help[64];
    uint8_t type;
    char label_names[4][16];
    char label_values[4][48];
    uint32_t first;
    size_t states_num;
    const char *states[CATALOG_STATES_MAX];
    char state_names[CATALOG_STATES_MAX][24];
} record_t;

static void record_make(size_t n, record_t *record)
{
    memset(record, 0, sizeof(*record));

    record->metric = (uint32_t)(n / 10 + 1);
    record->id = n + 1;

    switch (n % 10) {
    case 0:
        record->kind = RECORD_METRIC;
        snprintf(record->name, sizeof(record->name), "metric_number_%zu_total", n / 10);
        break;
    case 6:
        /* Of the series of the record before: some states after the ones
         * that it has, all the ones that a series can have in some, and
         * with the time that they were added or without it */
        record->kind = RECORD_STATES;
        record->id = n;
        record->first = (uint32_t)((n / 10) % 4);
        record->states_num = ((n / 10) % 7) == 3 ? CATALOG_STATES_MAX - record->first
                                                 : 1 + (n / 10) % 5;
        record->created = ((n / 10) % 2) == 0 ? 0 : 1798000000000ULL + n * 1000;
        for (size_t i = 0; i < record->states_num; i++) {
            snprintf(record->state_names[i], sizeof(record->state_names[i]), "state_%zu_of_%zu",
                     i, n);
            record->states[i] = record->state_names[i];
        }
        break;
    case 7:
        /* of the series three records before */
        record->kind = RECORD_REMOVAL;
        record->id = n - 2;
        break;
    case 8:
    case 9:
        record->kind = RECORD_FAMILY;
        snprintf(record->name, sizeof(record->name), "family_%zu", n);
        record->type = (uint8_t)(n % 8);
        if ((n % 20) == 8) {
            snprintf(record->unit, sizeof(record->unit), "bytes");
            snprintf(record->help, sizeof(record->help), "What the family %zu counts.", n);
        }
        break;
    default:
        record->kind = RECORD_SERIES;
        record->created = 1798000000000ULL + n * 1000;
        record->labels_num = n % 4;
        for (size_t i = 0; i < record->labels_num; i++) {
            snprintf(record->label_names[i], sizeof(record->label_names[i]), "label%zu", i);
            /* a value that is empty too */
            if ((n % 13) != (i + 1))
                snprintf(record->label_values[i], sizeof(record->label_values[i]),
                         "value-%zu-of-the-series-%zu", i, n);
            record->labels[i].name = record->label_names[i];
            record->labels[i].value = record->label_values[i];
        }
        break;
    }
}

static int record_add(mdb_catalog_t *cat, size_t n)
{
    record_t record;
    record_make(n, &record);

    switch (record.kind) {
    case RECORD_METRIC:
        return mdb_catalog_add_metric(cat, record.metric, record.name);
    case RECORD_SERIES:
        return mdb_catalog_add_series(cat, record.id, record.metric, record.created, record.labels,
                                      record.labels_num);
    case RECORD_REMOVAL:
        return mdb_catalog_add_removal(cat, record.id);
    case RECORD_FAMILY:
        /* without unit and help: NULL, or strings that are empty */
        if ((record.unit[0] == '\0') && ((n % 3) == 0))
            return mdb_catalog_add_family(cat, record.name, record.type, NULL, NULL);
        return mdb_catalog_add_family(cat, record.name, record.type, record.unit, record.help);
    case RECORD_STATES:
        return mdb_catalog_add_states(cat, record.id, record.first, record.created, record.states,
                                      record.states_num);
    }

    return -1;
}

/* The records that have to be read, in their order: the numbers of want,
 * or all the numbers from 0 if it is NULL. */
typedef struct {
    const size_t *want;
    size_t want_num;
    size_t got;
    size_t wrong;
    int fail_at; /* the record where a function returns an error, -1 none */
} loaded_t;

static bool loaded_next(loaded_t *loaded, record_kind_t kind, record_t *record)
{
    size_t n = loaded->got;

    if (loaded->want != NULL) {
        if (loaded->got >= loaded->want_num) {
            loaded->wrong++;
            loaded->got++;
            return false;
        }
        n = loaded->want[loaded->got];
    }
    loaded->got++;

    record_make(n, record);
    if (record->kind != kind) {
        loaded->wrong++;
        return false;
    }

    return true;
}

static int loaded_status(const loaded_t *loaded)
{
    return (loaded->fail_at >= 0) && (loaded->got == ((size_t)loaded->fail_at + 1)) ? ECANCELED
                                                                                    : 0;
}

static int load_metric(void *ctx, uint32_t number, const char *name)
{
    loaded_t *loaded = ctx;
    record_t record;

    if (loaded_next(loaded, RECORD_METRIC, &record) &&
        ((number != record.metric) || (strcmp(name, record.name) != 0)))
        loaded->wrong++;

    return loaded_status(loaded);
}

static int load_series(void *ctx, uint64_t id, uint32_t metric, uint64_t created,
                       const mdb_catalog_label_t *labels, size_t labels_num)
{
    loaded_t *loaded = ctx;
    record_t record;

    if (loaded_next(loaded, RECORD_SERIES, &record)) {
        if ((id != record.id) || (metric != record.metric) || (created != record.created) ||
            (labels_num != record.labels_num)) {
            loaded->wrong++;
        } else {
            for (size_t i = 0; i < labels_num; i++) {
                if ((strcmp(labels[i].name, record.labels[i].name) != 0) ||
                    (strcmp(labels[i].value, record.labels[i].value) != 0))
                    loaded->wrong++;
            }
        }
    }

    return loaded_status(loaded);
}

static int load_removal(void *ctx, uint64_t id)
{
    loaded_t *loaded = ctx;
    record_t record;

    if (loaded_next(loaded, RECORD_REMOVAL, &record) && (id != record.id))
        loaded->wrong++;

    return loaded_status(loaded);
}

static int load_family(void *ctx, const char *name, uint8_t type, const char *unit,
                       const char *help)
{
    loaded_t *loaded = ctx;
    record_t record;

    if (loaded_next(loaded, RECORD_FAMILY, &record) &&
        ((strcmp(name, record.name) != 0) || (type != record.type) ||
         (strcmp(unit, record.unit) != 0) || (strcmp(help, record.help) != 0)))
        loaded->wrong++;

    return loaded_status(loaded);
}

static int load_states(void *ctx, uint64_t id, uint32_t first, uint64_t time,
                       const mdb_catalog_label_t *states, size_t states_num)
{
    loaded_t *loaded = ctx;
    record_t record;

    if (loaded_next(loaded, RECORD_STATES, &record)) {
        if ((id != record.id) || (first != record.first) || (time != record.created) ||
            (states_num != record.states_num)) {
            loaded->wrong++;
        } else {
            for (size_t i = 0; i < states_num; i++) {
                if ((strcmp(states[i].name, record.states[i]) != 0) || (states[i].value != NULL))
                    loaded->wrong++;
            }
        }
    }

    return loaded_status(loaded);
}

static const mdb_catalog_loader_t loader = {
    .metric = load_metric,
    .series = load_series,
    .removal = load_removal,
    .family = load_family,
    .states = load_states,
};

/* A database with its directory of catalogs, both durable */
static mdb_io_t *database(void)
{
    mdb_io_t *io = mdb_io_mem_new();
    if (io == NULL)
        return NULL;

    if ((mdb_io_mkdir(io, "db") != 0) || (mdb_io_mkdir(io, "db/catalog") != 0) ||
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

    mdb_io_close(file);

    return status;
}

static uint64_t file_size(mdb_io_t *io, const char *path)
{
    mdb_io_file_t *file = NULL;
    uint64_t size = UINT64_MAX;

    if (mdb_io_open(io, path, MDB_IO_READ, &file) != 0)
        return UINT64_MAX;

    if (mdb_io_size(file, &size) != 0)
        size = UINT64_MAX;
    mdb_io_close(file);

    return size;
}

static bool files_equal(mdb_io_t *io, const char *a, const char *b)
{
    size_t size_a = 0;
    size_t size_b = 0;
    uint8_t *data_a = file_bytes(io, a, &size_a);
    uint8_t *data_b = file_bytes(io, b, &size_b);

    bool equal = (data_a != NULL) && (data_b != NULL) && (size_a == size_b) &&
                 (memcmp(data_a, data_b, size_a) == 0);

    free(data_a);
    free(data_b);

    return equal;
}

static const char *names(mdb_io_t *io, const char *path)
{
    static char buf[512];
    mdb_io_list_t list = {0};
    size_t len = 0;

    buf[0] = '\0';
    if (mdb_io_list(io, path, &list) == 0) {
        for (size_t i = 0; i < list.num; i++) {
            int n = snprintf(buf + len, sizeof(buf) - len, "%s%s", i > 0 ? " " : "",
                             list.entries[i].name);
            if ((n < 0) || ((size_t)n >= (sizeof(buf) - len)))
                break;
            len += (size_t)n;
        }
    }
    mdb_io_list_free(&list);

    return buf;
}

/* The catalog of reference: the one that fase-4/reference.py builds from
 * the specification of the format, without this code. */
static const uint8_t reference[] = {
    0x4e, 0x43, 0x4d, 0x44, 0x42, 0x43, 0x54, 0x31, 0x01, 0x00, 0x00, 0x00, 0x7c, 0xfc, 0xda, 0x03,
    0x6f, 0x1c, 0x2a, 0x90, 0x5b, 0x7e, 0x4d, 0x11, 0x9a, 0x3c, 0x0e, 0x8d, 0x4f, 0x2b, 0x7a, 0x15,
    0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x4e, 0x43, 0x42, 0x4b, 0x00, 0x00, 0x00, 0x00,
    0x4b, 0x00, 0x00, 0x00, 0x4b, 0x00, 0x00, 0x00, 0x3c, 0x7d, 0x5c, 0x91, 0x01, 0x01, 0x0e, 0x73,
    0x79, 0x73, 0x74, 0x65, 0x6d, 0x5f, 0x6c, 0x6f, 0x61, 0x64, 0x5f, 0x31, 0x6d, 0x02, 0xac, 0x02,
    0x01, 0xfb, 0xf8, 0x9a, 0x89, 0xaa, 0x34, 0x02, 0x08, 0x68, 0x6f, 0x73, 0x74, 0x6e, 0x61, 0x6d,
    0x65, 0x08, 0x73, 0x72, 0x76, 0x30, 0x30, 0x30, 0x30, 0x31, 0x04, 0x7a, 0x6f, 0x6e, 0x65, 0x00,
    0x04, 0x09, 0x63, 0x70, 0x75, 0x5f, 0x75, 0x73, 0x61, 0x67, 0x65, 0x01, 0x01, 0x31, 0x08, 0x41,
    0x76, 0x65, 0x72, 0x61, 0x67, 0x65, 0x2e, 0x4e, 0x43, 0x42, 0x4b, 0x00, 0x00, 0x00, 0x00, 0x16,
    0x00, 0x00, 0x00, 0x16, 0x00, 0x00, 0x00, 0x02, 0xca, 0x54, 0x6f, 0x02, 0xf0, 0xa2, 0x04, 0x01,
    0xe0, 0xcc, 0x9e, 0x89, 0xaa, 0x34, 0x00, 0x03, 0xac, 0x02, 0x04, 0x02, 0x75, 0x70, 0x00, 0x00,
    0x00,
};

#define REFERENCE_FIRST_BLOCK 135

typedef struct {
    char text[1024];
    size_t len;
} dump_t;

static void dump_add(dump_t *dump, const char *format, ...) __attribute__((format(printf, 2, 3)));

static void dump_add(dump_t *dump, const char *format, ...)
{
    va_list ap;

    va_start(ap, format);
    int n = vsnprintf(dump->text + dump->len, sizeof(dump->text) - dump->len, format, ap);
    va_end(ap);

    /* what does not fit is cut */
    if ((n > 0) && ((size_t)n < (sizeof(dump->text) - dump->len)))
        dump->len += (size_t)n;
    else if (n > 0)
        dump->len = sizeof(dump->text) - 1;
}

static int dump_metric(void *ctx, uint32_t number, const char *name)
{
    dump_add(ctx, "metric %" PRIu32 " %s\n", number, name);
    return 0;
}

static int dump_series(void *ctx, uint64_t id, uint32_t metric, uint64_t created,
                       const mdb_catalog_label_t *labels, size_t labels_num)
{
    dump_add(ctx, "series %" PRIu64 " %" PRIu32 " %" PRIu64, id, metric, created);
    for (size_t i = 0; i < labels_num; i++)
        dump_add(ctx, " %s=\"%s\"", labels[i].name, labels[i].value);
    dump_add(ctx, "\n");
    return 0;
}

static int dump_removal(void *ctx, uint64_t id)
{
    dump_add(ctx, "removal %" PRIu64 "\n", id);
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
    dump_add(ctx, "states %" PRIu64 " %" PRIu32 " %" PRIu64, id, first, time);
    for (size_t i = 0; i < states_num; i++)
        dump_add(ctx, " %s", states[i].name);
    dump_add(ctx, "\n");
    return 0;
}

static const mdb_catalog_loader_t dumper = {
    .metric = dump_metric,
    .series = dump_series,
    .removal = dump_removal,
    .family = dump_family,
    .states = dump_states,
};

static const char reference_dump[] = "metric 1 system_load_1m\n"
                                     "series 300 1 1798000000123 hostname=\"srv00001\" zone=\"\"\n"
                                     "family cpu_usage 1 \"1\" \"Average.\"\n"
                                     "series 70000 1 1798000060000\n"
                                     "removal 300\n"
                                     "family up 0 \"\" \"\"\n";

/* The catalog that is written is, byte by byte, the one of the format */
DEF_TEST(reference)
{
    mdb_io_t *io = database();
    OK(io != NULL);

    mdb_catalog_t *cat = NULL;
    EXPECT_EQ_INT(0, mdb_catalog_create(io, "db", test_uuid, 7, &cat));
    OK(cat != NULL);
    EXPECT_EQ_UINT64(7, mdb_catalog_number(cat));
    EXPECT_EQ_STR("00000007-0.cat 00000007-1.cat", names(io, "db/catalog"));

    uint64_t size = 0;
    EXPECT_EQ_INT(0, mdb_catalog_sync(cat, &size));
    EXPECT_EQ_UINT64(CATALOG_HEADER_SIZE, size);

    mdb_catalog_label_t labels[] = {{"hostname", "srv00001"}, {"zone", ""}};
    EXPECT_EQ_INT(0, mdb_catalog_add_metric(cat, 1, "system_load_1m"));
    EXPECT_EQ_INT(0, mdb_catalog_add_series(cat, 300, 1, 1798000000123ULL, labels, 2));
    EXPECT_EQ_INT(0, mdb_catalog_add_family(cat, "cpu_usage", 1, "1", "Average."));
    /* they are in memory */
    EXPECT_EQ_UINT64(CATALOG_HEADER_SIZE, file_size(io, COPY0));
    EXPECT_EQ_INT(0, mdb_catalog_write(cat));
    EXPECT_EQ_INT(0, mdb_catalog_write(cat));
    EXPECT_EQ_UINT64(REFERENCE_FIRST_BLOCK, file_size(io, COPY0));
    EXPECT_EQ_UINT64(REFERENCE_FIRST_BLOCK, file_size(io, COPY1));

    EXPECT_EQ_INT(0, mdb_catalog_add_series(cat, 70000, 1, 1798000060000ULL, NULL, 0));
    EXPECT_EQ_INT(0, mdb_catalog_add_removal(cat, 300));
    EXPECT_EQ_INT(0, mdb_catalog_add_family(cat, "up", 0, NULL, NULL));
    EXPECT_EQ_INT(0, mdb_catalog_sync(cat, &size));
    EXPECT_EQ_UINT64(sizeof(reference), size);
    EXPECT_EQ_INT(0, mdb_io_mem_pending(io));
    mdb_catalog_close(cat);
    mdb_catalog_close(NULL);
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));

    for (int copy = 0; copy < 2; copy++) {
        size_t got_size = 0;
        uint8_t *got = file_bytes(io, copy == 0 ? COPY0 : COPY1, &got_size);
        OK(got != NULL);
        EXPECT_EQ_INT(sizeof(reference), got_size);
        size_t diff = SIZE_MAX;
        for (size_t i = 0; i < got_size; i++) {
            if (got[i] != reference[i]) {
                diff = i;
                printf("byte %zu: 0x%02x, want 0x%02x\n", i, (unsigned int)got[i],
                       (unsigned int)reference[i]);
                break;
            }
        }
        OK(diff == SIZE_MAX);
        free(got);
    }

    /* The bytes of the specification are read: they were not written by
     * this code */
    EXPECT_EQ_INT(0, file_put(io, COPY0, reference, sizeof(reference)));
    EXPECT_EQ_INT(0, file_put(io, COPY1, reference, sizeof(reference)));
    static dump_t dump;
    memset(&dump, 0, sizeof(dump));
    mdb_catalog_load_t load;
    EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 7, sizeof(reference), &dumper, &dump,
                                      &cat, &load));
    EXPECT_EQ_STR(reference_dump, dump.text);
    EXPECT_EQ_UINT64(sizeof(reference), load.size);
    EXPECT_EQ_UINT64(2, load.blocks);
    EXPECT_EQ_UINT64(6, load.records);
    EXPECT_EQ_UINT64(0, load.repaired);
    EXPECT_EQ_UINT64(0, load.lost);
    EXPECT_EQ_UINT64(0, load.cut);
    OK(!load.rewrite);
    mdb_catalog_close(cat);

    /* without the functions of some records, and without any */
    mdb_catalog_loader_t some = {.removal = dump_removal};
    memset(&dump, 0, sizeof(dump));
    EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 7, sizeof(reference), &some, &dump, &cat,
                                      NULL));
    EXPECT_EQ_STR("removal 300\n", dump.text);
    mdb_catalog_close(cat);
    EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 7, sizeof(reference), NULL, NULL, &cat,
                                      &load));
    EXPECT_EQ_UINT64(6, load.records);
    mdb_catalog_close(cat);

    /* the names of the files */
    char path[64];
    EXPECT_EQ_INT(0, mdb_catalog_path("db", 7, 1, path, sizeof(path)));
    EXPECT_EQ_STR(COPY1, path);
    EXPECT_EQ_INT(0, mdb_catalog_path("/var/db", 123456789, 0, path, sizeof(path)));
    EXPECT_EQ_STR("/var/db/catalog/075bcd15-0.cat", path);
    EXPECT_EQ_INT(ENAMETOOLONG, mdb_catalog_path("db", 7, 1, path, 10));
    uint64_t number = 0;
    unsigned int copy = 9;
    OK(mdb_catalog_parse_name("00000007-1.cat", &number, &copy));
    EXPECT_EQ_UINT64(7, number);
    EXPECT_EQ_INT(1, copy);
    OK(mdb_catalog_parse_name("075bcd15-0.cat", &number, &copy));
    EXPECT_EQ_UINT64(123456789, number);
    EXPECT_EQ_INT(0, copy);
    OK(mdb_catalog_parse_name("ffffffffffffffff-1.cat", &number, &copy));
    EXPECT_EQ_UINT64(UINT64_MAX, number);
    OK(!mdb_catalog_parse_name("10000000000000000-0.cat", &number, &copy));
    OK(!mdb_catalog_parse_name("075BCD15-0.cat", &number, &copy));
    OK(!mdb_catalog_parse_name("0075bcd15-0.cat", &number, &copy));
    OK(!mdb_catalog_parse_name("0000007-0.cat", &number, &copy));
    OK(!mdb_catalog_parse_name("00000007-2.cat", &number, &copy));
    OK(!mdb_catalog_parse_name("00000007-0.cat.tmp", &number, &copy));
    OK(!mdb_catalog_parse_name("00000007.cat", &number, &copy));
    OK(!mdb_catalog_parse_name("x0000007-0.cat", &number, &copy));
    OK(!mdb_catalog_parse_name("", &number, &copy));

    mdb_io_mem_free(io);

    return 0;
}

/* Write the records from first to last, in blocks of every records. ends
 * has, for every record, where the block that has it ends: the size of the
 * catalog with it. */
static int records_add(mdb_catalog_t *cat, size_t first, size_t last, size_t every, uint64_t *ends)
{
    size_t start = first;

    for (size_t n = first; n < last; n++) {
        int status = record_add(cat, n);
        if (status != 0)
            return status;

        if ((((n + 1 - first) % every) == 0) || ((n + 1) == last)) {
            uint64_t size = 0;
            status = mdb_catalog_sync(cat, &size);
            if (status != 0)
                return status;
            if (ends != NULL) {
                for (size_t i = start; i <= n; i++)
                    ends[i] = size;
            }
            start = n + 1;
        }
    }

    return 0;
}

/* The catalog of reference of the states of a state set: the one that
 * fase-4/reference.py builds from the specification of the format, without
 * this code. Its number is 9. */
static const uint8_t reference_states[] = {
    0x4e, 0x43, 0x4d, 0x44, 0x42, 0x43, 0x54, 0x31, 0x01, 0x00, 0x00, 0x00, 0x85, 0x80, 0x84, 0xf2,
    0x6f, 0x1c, 0x2a, 0x90, 0x5b, 0x7e, 0x4d, 0x11, 0x9a, 0x3c, 0x0e, 0x8d, 0x4f, 0x2b, 0x7a, 0x15,
    0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x4e, 0x43, 0x42, 0x4b, 0x00, 0x00, 0x00, 0x00,
    0x48, 0x00, 0x00, 0x00, 0x48, 0x00, 0x00, 0x00, 0xfd, 0x21, 0xb0, 0xd6, 0x01, 0x01, 0x0a, 0x75,
    0x6e, 0x69, 0x74, 0x5f, 0x73, 0x74, 0x61, 0x74, 0x65, 0x02, 0xac, 0x02, 0x01, 0xfb, 0xf8, 0x9a,
    0x89, 0xaa, 0x34, 0x01, 0x04, 0x75, 0x6e, 0x69, 0x74, 0x04, 0x73, 0x73, 0x68, 0x64, 0x05, 0xac,
    0x02, 0x00, 0x00, 0x02, 0x06, 0x61, 0x63, 0x74, 0x69, 0x76, 0x65, 0x06, 0x66, 0x61, 0x69, 0x6c,
    0x65, 0x64, 0x05, 0xac, 0x02, 0x02, 0xe0, 0xcc, 0x9e, 0x89, 0xaa, 0x34, 0x01, 0x06, 0x6d, 0x61,
    0x73, 0x6b, 0x65, 0x64,
};

#define STATES_COPY0 "db/catalog/00000009-0.cat"
#define STATES_COPY1 "db/catalog/00000009-1.cat"
/* where the block starts, and the number of states of its first record of
 * states and of the second one */
#define STATES_BLOCK 40
#define STATES_FIRST_FIRST 97
#define STATES_FIRST_NUM 99
#define STATES_SECOND_FIRST 117
#define STATES_SECOND_NUM 124

static const char reference_states_dump[] = "metric 1 unit_state\n"
                                            "series 300 1 1798000000123 unit=\"sshd\"\n"
                                            "states 300 0 0 active failed\n"
                                            "states 300 2 1798000060000 masked\n";

/* The catalog of reference with a byte changed, in a block that has the CRC
 * of what it has now: what reading it gives. */
static int states_changed(mdb_io_t *io, size_t offset, uint8_t byte, size_t size, dump_t *dump,
                          mdb_catalog_load_t *load)
{
    uint8_t bytes[sizeof(reference_states)];

    /* the block ends where the catalog does */
    memcpy(bytes, reference_states, sizeof(bytes));
    bytes[offset] = byte;
    mdb_le32_put(bytes + STATES_BLOCK + 8, (uint32_t)(size - STATES_BLOCK - 20));
    mdb_le32_put(bytes + STATES_BLOCK + 12, (uint32_t)(size - STATES_BLOCK - 20));
    uint32_t crc = mdb_crc32c(bytes + STATES_BLOCK, 16);
    crc = mdb_crc32c_update(crc, bytes + STATES_BLOCK + 20, size - STATES_BLOCK - 20);
    mdb_le32_put(bytes + STATES_BLOCK + 16, crc);

    if ((file_put(io, STATES_COPY0, bytes, size) != 0) ||
        (file_put(io, STATES_COPY1, bytes, size) != 0))
        return -1;

    memset(dump, 0, sizeof(*dump));
    mdb_catalog_t *cat = NULL;
    int status = mdb_catalog_open(io, "db", test_uuid, 9, size, &dumper, dump, &cat, load);
    mdb_catalog_close(cat);

    return status;
}

/* The records of the states of a state set are, byte by byte, the ones of
 * the format */
DEF_TEST(states)
{
    mdb_io_t *io = database();
    OK(io != NULL);

    mdb_catalog_t *cat = NULL;
    EXPECT_EQ_INT(0, mdb_catalog_create(io, "db", test_uuid, 9, &cat));
    OK(cat != NULL);

    /* a set with two states, and one more that is added later */
    mdb_catalog_label_t labels[] = {{"unit", "sshd"}};
    const char *first[] = {"active", "failed"};
    const char *second[] = {"masked"};
    EXPECT_EQ_INT(0, mdb_catalog_add_metric(cat, 1, "unit_state"));
    EXPECT_EQ_INT(0, mdb_catalog_add_series(cat, 300, 1, 1798000000123ULL, labels, 1));
    EXPECT_EQ_INT(0, mdb_catalog_add_states(cat, 300, 0, 0, first, 2));
    EXPECT_EQ_INT(0, mdb_catalog_add_states(cat, 300, 2, 1798000060000ULL, second, 1));
    uint64_t size = 0;
    EXPECT_EQ_INT(0, mdb_catalog_sync(cat, &size));
    EXPECT_EQ_UINT64(sizeof(reference_states), size);

    /* what is not a record of states */
    const char *none[] = {"active", NULL};
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_states(NULL, 300, 0, 0, first, 2));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_states(cat, 0, 0, 0, first, 2));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_states(cat, 300, 0, 0, NULL, 2));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_states(cat, 300, 0, 0, first, 0));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_states(cat, 300, 0, 0, none, 2));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_states(cat, 300, CATALOG_STATES_MAX, 0, first, 1));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_states(cat, 300, CATALOG_STATES_MAX - 1, 0, first, 2));
    EXPECT_EQ_INT(0, mdb_catalog_sync(cat, &size));
    EXPECT_EQ_UINT64(sizeof(reference_states), size);
    mdb_catalog_close(cat);

    for (int copy = 0; copy < 2; copy++) {
        size_t got_size = 0;
        uint8_t *got = file_bytes(io, copy == 0 ? STATES_COPY0 : STATES_COPY1, &got_size);
        OK(got != NULL);
        EXPECT_EQ_INT(sizeof(reference_states), got_size);
        size_t diff = SIZE_MAX;
        for (size_t i = 0; (i < got_size) && (i < sizeof(reference_states)); i++) {
            if (got[i] != reference_states[i]) {
                diff = i;
                printf("byte %zu: 0x%02x, want 0x%02x\n", i, (unsigned int)got[i],
                       (unsigned int)reference_states[i]);
                break;
            }
        }
        OK(diff == SIZE_MAX);
        free(got);
    }

    /* the bytes of the specification are read */
    EXPECT_EQ_INT(0, file_put(io, STATES_COPY0, reference_states, sizeof(reference_states)));
    EXPECT_EQ_INT(0, file_put(io, STATES_COPY1, reference_states, sizeof(reference_states)));
    static dump_t dump;
    memset(&dump, 0, sizeof(dump));
    mdb_catalog_load_t load;
    EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 9, sizeof(reference_states), &dumper,
                                      &dump, &cat, &load));
    EXPECT_EQ_STR(reference_states_dump, dump.text);
    EXPECT_EQ_UINT64(4, load.records);
    OK(!load.rewrite);

    /* the last bit of a set, and a record with all of them */
    char strings[CATALOG_STATES_MAX][8];
    const char *all[CATALOG_STATES_MAX];
    for (size_t i = 0; i < CATALOG_STATES_MAX; i++) {
        snprintf(strings[i], sizeof(strings[i]), "s%02zu", i);
        all[i] = strings[i];
    }
    EXPECT_EQ_INT(0, mdb_catalog_add_states(cat, 300, CATALOG_STATES_MAX - 1, 5, first, 1));
    EXPECT_EQ_INT(0, mdb_catalog_add_states(cat, 301, 0, 0, all, CATALOG_STATES_MAX));
    EXPECT_EQ_INT(0, mdb_catalog_sync(cat, &size));
    mdb_catalog_close(cat);
    static dump_t more;
    memset(&more, 0, sizeof(more));
    EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 9, size, &dumper, &more, &cat, &load));
    EXPECT_EQ_UINT64(6, load.records);
    OK(strstr(more.text, "states 300 63 5 active\n") != NULL);
    OK(strstr(more.text, "states 301 0 0 s00 s01 ") != NULL);
    OK(strstr(more.text, " s62 s63\n") != NULL);
    mdb_catalog_close(cat);

    /* without the function of the states */
    mdb_catalog_loader_t some = {.series = dump_series};
    memset(&dump, 0, sizeof(dump));
    EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 9, size, &some, &dump, &cat, &load));
    EXPECT_EQ_STR("series 300 1 1798000000123 unit=\"sshd\"\n", dump.text);
    EXPECT_EQ_UINT64(6, load.records);
    mdb_catalog_close(cat);

    /* A block that is well written with states that are not: no states, more
     * than the ones of a mask, and a first bit that is not one of it. The
     * block is not valid, in any of the copies: no record of it is read */
    EXPECT_EQ_UINT64(2, reference_states[STATES_FIRST_NUM]);
    EXPECT_EQ_UINT64(2, reference_states[STATES_SECOND_FIRST]);
    EXPECT_EQ_UINT64(1, reference_states[STATES_SECOND_NUM]);
    EXPECT_EQ_UINT64(0, reference_states[STATES_FIRST_FIRST]);
    EXPECT_EQ_INT(0, states_changed(io, STATES_SECOND_FIRST, 63, sizeof(reference_states), &dump,
                                    &load));
    OK(strstr(dump.text, "states 300 63 1798000060000 masked\n") != NULL);
    EXPECT_EQ_UINT64(4, load.records);
    OK(!load.rewrite);
    /* the first record of states, with its two names, from the bit 62 */
    EXPECT_EQ_INT(0, states_changed(io, STATES_FIRST_FIRST, 62, sizeof(reference_states), &dump,
                                    &load));
    OK(strstr(dump.text, "states 300 62 0 active failed\n") != NULL);
    EXPECT_EQ_UINT64(4, load.records);
    static const struct {
        size_t offset;
        uint8_t byte;
        size_t size;
    } bad[] = {
        {STATES_SECOND_FIRST, 64, sizeof(reference_states)},
        {STATES_SECOND_NUM, 2, sizeof(reference_states)},
        {STATES_FIRST_NUM, 65, sizeof(reference_states)},
        {STATES_FIRST_NUM, 3, sizeof(reference_states)},
        /* two states from the last bit: the second one is not of the mask */
        {STATES_FIRST_FIRST, 63, sizeof(reference_states)},
        /* no states, in a record that ends there */
        {STATES_SECOND_NUM, 0, STATES_SECOND_NUM + 1},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(bad); i++) {
        int status = states_changed(io, bad[i].offset, bad[i].byte, bad[i].size, &dump, &load);
        OK1(status == 0, "a record of states that is not valid");
        EXPECT_EQ_STR("", dump.text);
        EXPECT_EQ_UINT64(0, load.records);
        EXPECT_EQ_UINT64(bad[i].size - STATES_BLOCK, load.lost + load.cut);
        OK(load.rewrite);
    }
    /* that record, with a state, is read */
    EXPECT_EQ_INT(0, states_changed(io, STATES_SECOND_NUM, 1, sizeof(reference_states), &dump,
                                    &load));
    EXPECT_EQ_STR(reference_states_dump, dump.text);

    mdb_io_mem_free(io);

    return 0;
}

/* Many records: what is read is what was written, also after the catalog
 * is closed and more records are added */
DEF_TEST(roundtrip)
{
    enum { RECORDS = 20000 };
    mdb_io_t *io = database();
    OK(io != NULL);

    mdb_catalog_t *cat = NULL;
    mdb_catalog_load_t load;
    loaded_t loaded = {.fail_at = -1};

    /* the blocks that the catalog makes: 64 KiB of records */
    EXPECT_EQ_INT(0, mdb_catalog_create(io, "db", test_uuid, 7, &cat));
    int fails = 0;
    for (size_t n = 0; n < RECORDS; n++) {
        if (record_add(cat, n) != 0)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    /* the last ones are in memory */
    uint64_t written = file_size(io, COPY0);
    OK(written > CATALOG_HEADER_SIZE);
    uint64_t size = 0;
    EXPECT_EQ_INT(0, mdb_catalog_sync(cat, &size));
    OK(size > written);
    EXPECT_EQ_UINT64(size, file_size(io, COPY0));
    OK(files_equal(io, COPY0, COPY1));
    mdb_catalog_close(cat);

    EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 7, size, &loader, &loaded, &cat, &load));
    EXPECT_EQ_INT(RECORDS, loaded.got);
    EXPECT_EQ_INT(0, loaded.wrong);
    EXPECT_EQ_UINT64(RECORDS, load.records);
    EXPECT_EQ_UINT64(size, load.size);
    OK(load.blocks > 5);
    OK(!load.rewrite);
    /* the records are compressed: they have the same words */
    printf("%d records in %" PRIu64 " blocks: %" PRIu64 " bytes, %.1f per record\n", RECORDS,
           load.blocks, size, (double)size / RECORDS);
    OK(size < (RECORDS * 20));

    /* more records, in small blocks: some of them are not compressed */
    EXPECT_EQ_INT(0, records_add(cat, RECORDS, RECORDS + 500, 3, NULL));
    mdb_catalog_close(cat);
    OK(files_equal(io, COPY0, COPY1));

    /* with the size of the MANIFEST before them, and with nothing: all is
     * what is after it */
    for (int pass = 0; pass < 3; pass++) {
        uint64_t synced = pass == 0 ? size : pass == 1 ? file_size(io, COPY0) : 0;
        loaded = (loaded_t){.fail_at = -1};
        EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 7, synced, &loader, &loaded, &cat,
                                          &load));
        EXPECT_EQ_INT(RECORDS + 500, loaded.got);
        EXPECT_EQ_INT(0, loaded.wrong);
        EXPECT_EQ_UINT64(0, load.cut);
        OK(!load.rewrite);
        mdb_catalog_close(cat);
    }

    /* a function that returns an error stops the catalog */
    loaded = (loaded_t){.fail_at = 1234};
    EXPECT_EQ_INT(ECANCELED, mdb_catalog_open(io, "db", test_uuid, 7, size, &loader, &loaded, &cat,
                                              &load));
    OK(cat == NULL);
    EXPECT_EQ_INT(1235, loaded.got);
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));

    mdb_io_mem_free(io);

    return 0;
}

/* What is not added, and what is not opened */
DEF_TEST(invalid)
{
    mdb_io_t *io = database();
    OK(io != NULL);
    mdb_catalog_t *cat = NULL;
    mdb_catalog_load_t load;

    EXPECT_EQ_INT(EINVAL, mdb_catalog_create(NULL, "db", test_uuid, 7, &cat));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_create(io, NULL, test_uuid, 7, &cat));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_create(io, "db", NULL, 7, &cat));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_create(io, "db", test_uuid, 0, &cat));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_create(io, "db", test_uuid, 7, NULL));
    EXPECT_EQ_INT(ENOENT, mdb_catalog_create(io, "none", test_uuid, 7, &cat));
    OK(cat == NULL);
    EXPECT_EQ_INT(EINVAL, mdb_catalog_open(io, "db", test_uuid, 0, 0, NULL, NULL, &cat, &load));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_open(io, "db", test_uuid, 7, 0, NULL, NULL, NULL, &load));
    /* there is no catalog */
    EXPECT_EQ_INT(EBADMSG, mdb_catalog_open(io, "db", test_uuid, 7, 0, NULL, NULL, &cat, &load));
    OK(cat == NULL);
    EXPECT_EQ_INT(0, mdb_catalog_number(NULL));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_write(NULL));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_sync(NULL, NULL));

    EXPECT_EQ_INT(0, mdb_catalog_create(io, "db", test_uuid, 7, &cat));
    mdb_catalog_label_t labels[] = {{"name", "value"}, {"other", NULL}};
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_metric(cat, 0, "metric"));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_metric(cat, 1, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_metric(NULL, 1, "metric"));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_series(cat, 0, 1, 0, labels, 1));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_series(cat, 1, 0, 0, labels, 1));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_series(cat, 1, 1, 0, NULL, 1));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_series(cat, 1, 1, 0, labels, 2));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_removal(cat, 0));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_family(cat, NULL, 0, NULL, NULL));

    /* A record that is too big, and the biggest one */
    char *big = malloc(CATALOG_RECORD_MAX + 1);
    OK(big != NULL);
    memset(big, 'x', CATALOG_RECORD_MAX);
    big[CATALOG_RECORD_MAX] = '\0';
    mdb_catalog_label_t big_labels[] = {{"name", big}};
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_series(cat, 5, 1, 0, big_labels, 1));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_metric(cat, 1, big));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_add_family(cat, "family", 0, NULL, big));
    big[CATALOG_RECORD_MAX - 64] = '\0';
    EXPECT_EQ_INT(0, mdb_catalog_add_series(cat, 5, 1, 0, big_labels, 1));
    /* a value that does not compress */
    for (size_t i = 0; i < (CATALOG_RECORD_MAX - 64); i++)
        big[i] = (char)('a' + rnd() % 26);
    EXPECT_EQ_INT(0, mdb_catalog_add_series(cat, 6, 1, 0, big_labels, 1));
    uint64_t size = 0;
    EXPECT_EQ_INT(0, mdb_catalog_sync(cat, &size));
    OK(size > CATALOG_RECORD_MAX);
    OK(size < (2 * CATALOG_RECORD_MAX));
    mdb_catalog_close(cat);

    static dump_t dump;
    memset(&dump, 0, sizeof(dump));
    EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 7, size, &dumper, &dump, &cat, &load));
    EXPECT_EQ_UINT64(2, load.records);
    EXPECT_EQ_UINT64(2, load.blocks);
    OK(strncmp(dump.text, "series 5 1 0 name=\"xxxxxxxx", 27) == 0);
    mdb_catalog_close(cat);
    free(big);

    /* The catalog of another database, of another number, and of a version
     * that is not known */
    uint8_t other_uuid[CATALOG_UUID_SIZE];
    memcpy(other_uuid, test_uuid, sizeof(other_uuid));
    other_uuid[0] ^= 1;
    EXPECT_EQ_INT(EBADMSG,
                  mdb_catalog_open(io, "db", other_uuid, 7, size, NULL, NULL, &cat, &load));
    EXPECT_EQ_INT(0, mdb_io_rename(io, COPY0, "db/catalog/00000008-0.cat"));
    EXPECT_EQ_INT(0, mdb_io_rename(io, COPY1, "db/catalog/00000008-1.cat"));
    EXPECT_EQ_INT(EBADMSG, mdb_catalog_open(io, "db", test_uuid, 8, size, NULL, NULL, &cat, &load));
    EXPECT_EQ_INT(0, mdb_io_rename(io, "db/catalog/00000008-0.cat", COPY0));
    EXPECT_EQ_INT(0, mdb_io_rename(io, "db/catalog/00000008-1.cat", COPY1));
    EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 7, size, NULL, NULL, &cat, &load));
    mdb_catalog_close(cat);

    mdb_io_file_t *file = NULL;
    uint8_t version[4] = {2, 0, 0, 0};
    EXPECT_EQ_INT(0, mdb_io_open(io, COPY1, MDB_IO_WRITE, &file));
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, version, sizeof(version), 8));
    EXPECT_EQ_INT(0, mdb_io_close(file));
    EXPECT_EQ_INT(ENOTSUP, mdb_catalog_open(io, "db", test_uuid, 7, size, NULL, NULL, &cat, &load));
    OK(cat == NULL);

    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    return 0;
}

/* A catalog of RECORDS records in blocks of three, all of them
 * synchronized, and where every block ends */
enum { SMALL_RECORDS = 60, SMALL_EVERY = 3 };

static mdb_io_t *small_catalog(uint64_t *ends)
{
    mdb_io_t *io = database();
    if (io == NULL)
        return NULL;

    mdb_catalog_t *cat = NULL;
    if ((mdb_catalog_create(io, "db", test_uuid, 7, &cat) != 0) ||
        (records_add(cat, 0, SMALL_RECORDS, SMALL_EVERY, ends) != 0)) {
        mdb_catalog_close(cat);
        mdb_io_mem_free(io);
        return NULL;
    }

    mdb_catalog_close(cat);

    return io;
}

/* Number of the first records that are in the first size bytes. */
static size_t records_before(const uint64_t *ends, size_t num, uint64_t size)
{
    size_t n = 0;

    while ((n < num) && (ends[n] <= size))
        n++;

    return n;
}

/* The end of a catalog that was not synchronized, cut in any byte of any
 * of its copies: the catalog ends in its last block that is whole in both,
 * and more records are added after it */
DEF_TEST(tail)
{
    uint64_t ends[SMALL_RECORDS];
    mdb_io_t *io = small_catalog(ends);
    OK(io != NULL);

    size_t size = 0;
    uint8_t *data = file_bytes(io, COPY0, &size);
    OK(data != NULL);
    EXPECT_EQ_UINT64(ends[SMALL_RECORDS - 1], size);

    /* what the MANIFEST has: the first 21 records */
    uint64_t synced = ends[20];
    OK(synced < size);

    int fails = 0;
    size_t opens = 0;
    for (size_t cut = (size_t)synced; cut <= size; cut++) {
        /* both copies cut there, one of them, and the other one in another
         * place */
        for (int how = 0; how < 4; how++) {
            size_t cut0 = how == 2 ? size : cut;
            size_t cut1 = how == 1 ? size : how == 3 ? (size_t)synced + (size_t)(rnd() % (size - synced + 1)) : cut;
            size_t min = cut0 < cut1 ? cut0 : cut1;
            size_t max = cut0 < cut1 ? cut1 : cut0;

            if ((file_put(io, COPY0, data, cut0) != 0) || (file_put(io, COPY1, data, cut1) != 0))
                fails++;

            size_t want = records_before(ends, SMALL_RECORDS, min);
            uint64_t want_size = want == 0 ? CATALOG_HEADER_SIZE : ends[want - 1];

            mdb_catalog_t *cat = NULL;
            mdb_catalog_load_t load;
            loaded_t loaded = {.fail_at = -1};
            int status = mdb_catalog_open(io, "db", test_uuid, 7, synced, &loader, &loaded, &cat,
                                          &load);
            opens++;
            if ((status != 0) || (loaded.got != want) || (loaded.wrong != 0) || load.rewrite ||
                (load.lost != 0) || (load.repaired != 0) || (load.size != want_size) ||
                (load.cut != (max - want_size))) {
                printf("cut at %zu and %zu: status %d, %zu records, want %zu; %" PRIu64
                       " bytes cut\n", cut0, cut1, status, loaded.got, want, load.cut);
                fails++;
                mdb_catalog_close(cat);
                continue;
            }

            /* both copies end there, and what is added is read */
            if ((file_size(io, COPY0) != want_size) || (file_size(io, COPY1) != want_size))
                fails++;

            if ((how == 0) && ((cut % 7) == 0)) {
                size_t more[SMALL_RECORDS + 2];
                for (size_t i = 0; i < want; i++)
                    more[i] = i;
                more[want] = 1000;
                more[want + 1] = 1001;
                if ((record_add(cat, 1000) != 0) || (record_add(cat, 1001) != 0) ||
                    (mdb_catalog_sync(cat, NULL) != 0))
                    fails++;
                mdb_catalog_close(cat);

                loaded = (loaded_t){.want = more, .want_num = want + 2, .fail_at = -1};
                status = mdb_catalog_open(io, "db", test_uuid, 7, synced, &loader, &loaded, &cat,
                                          &load);
                if ((status != 0) || (loaded.got != (want + 2)) || (loaded.wrong != 0) ||
                    !files_equal(io, COPY0, COPY1))
                    fails++;
            }

            mdb_catalog_close(cat);
        }
    }
    printf("%zu catalogs opened\n", opens);
    EXPECT_EQ_INT(0, fails);

    /* Bytes that are not a block after the last one: zeros, and other
     * bytes */
    uint8_t *more = malloc(size + 64);
    OK(more != NULL);
    memcpy(more, data, size);
    memset(more + size, 0, 64);
    EXPECT_EQ_INT(0, file_put(io, COPY0, more, size + 64));
    memset(more + size, 0xa5, 64);
    EXPECT_EQ_INT(0, file_put(io, COPY1, more, size + 30));
    mdb_catalog_t *cat = NULL;
    mdb_catalog_load_t load;
    loaded_t loaded = {.fail_at = -1};
    EXPECT_EQ_INT(0,
                  mdb_catalog_open(io, "db", test_uuid, 7, synced, &loader, &loaded, &cat, &load));
    EXPECT_EQ_INT(SMALL_RECORDS, loaded.got);
    EXPECT_EQ_INT(0, loaded.wrong);
    EXPECT_EQ_UINT64(64, load.cut);
    OK(!load.rewrite);
    EXPECT_EQ_UINT64(size, file_size(io, COPY0));
    EXPECT_EQ_UINT64(size, file_size(io, COPY1));
    mdb_catalog_close(cat);
    free(more);

    free(data);
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    return 0;
}

/* Change a byte of a file. */
static int file_flip(mdb_io_t *io, const char *path, uint64_t offset, uint8_t mask)
{
    mdb_io_file_t *file = NULL;
    uint8_t byte = 0;

    int status = mdb_io_open(io, path, MDB_IO_WRITE, &file);
    if (status != 0)
        return status;

    status = mdb_io_pread_all(file, &byte, 1, offset);
    if (status == 0) {
        byte ^= mask;
        status = mdb_io_pwrite(file, &byte, 1, offset);
    }

    mdb_io_close(file);

    return status;
}

/* Blocks that are damaged in what was synchronized: in a copy they are read
 * from the other one, and in both their records are lost and the other ones
 * are not */
DEF_TEST(damage)
{
    uint64_t ends[SMALL_RECORDS];
    mdb_io_t *io = small_catalog(ends);
    OK(io != NULL);

    size_t size = 0;
    uint8_t *data = file_bytes(io, COPY0, &size);
    OK(data != NULL);

    mdb_catalog_t *cat = NULL;
    mdb_catalog_load_t load;
    loaded_t loaded;

    /* Every bit of a copy, with the other one right: no record is lost.
     * The second copy is only read where the first one is not valid: a
     * block of it that is damaged is not seen while the first one is right. */
    int fails = 0;
    size_t repaired = 0;
    size_t unusable = 0;
    size_t unseen = 0;
    size_t flips = 0;
    for (int copy = 0; copy < 2; copy++) {
        const char *path = copy == 0 ? COPY0 : COPY1;
        for (size_t offset = 0; offset < size; offset++) {
            for (unsigned int bit = 0; bit < 8; bit++) {
                /* in the test the bits of the header, and some of the rest */
                if ((offset >= CATALOG_HEADER_SIZE) && !SWEEP_PICK(offset * 8 + bit, 61))
                    continue;
                flips++;

                if (file_flip(io, path, offset, (uint8_t)(1U << bit)) != 0)
                    fails++;

                loaded = (loaded_t){.fail_at = -1};
                int status = mdb_catalog_open(io, "db", test_uuid, 7, size, &loader, &loaded, &cat,
                                              &load);
                /* a version that is not known is not damage */
                bool version = (offset >= 8) && (offset < 12);
                bool header = offset < CATALOG_HEADER_SIZE;
                /* without its header all the blocks are of the other copy */
                uint64_t want_repaired = copy == 1 ? 0 : header ? SMALL_RECORDS / SMALL_EVERY : 1;
                bool want_rewrite = header || (copy == 0);
                if (version && (status == ENOTSUP)) {
                    unusable++;
                } else if ((status != 0) || (loaded.got != SMALL_RECORDS) ||
                           (loaded.wrong != 0) || (load.rewrite != want_rewrite) ||
                           (load.lost != 0) || (load.cut != 0) ||
                           (load.repaired != want_repaired)) {
                    printf("copy %d, bit %u of the byte %zu: status %d, %zu records, %" PRIu64
                           " blocks from the other copy\n", copy, bit, offset, status,
                           loaded.got, load.repaired);
                    fails++;
                } else {
                    if (header)
                        unusable++;
                    else if (copy == 0)
                        repaired++;
                    else
                        unseen++;

                    /* a catalog with damage that was seen is not written */
                    if (want_rewrite &&
                        ((record_add(cat, 1000) != EIO) || (mdb_catalog_write(cat) != EIO) ||
                         (mdb_catalog_sync(cat, NULL) != EIO)))
                        fails++;
                }
                mdb_catalog_close(cat);
                cat = NULL;

                if (file_flip(io, path, offset, (uint8_t)(1U << bit)) != 0)
                    fails++;
            }
        }
    }
    printf("%zu bits changed: a block read from the other copy %zu times, all the blocks "
           "%zu, and %zu in the second copy that are not read\n", 2 * size * 8, repaired,
           unusable, unseen);
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_INT(flips, repaired + unusable + unseen);
    OK(SWEEP ? flips == (2 * size * 8) : flips > (2 * CATALOG_HEADER_SIZE * 8));
    EXPECT_EQ_INT(repaired, unseen);

    /* A block in a copy and another one in the other copy: nothing is lost */
    EXPECT_EQ_INT(0, file_flip(io, COPY0, ends[2] + 30, 0x40));
    EXPECT_EQ_INT(0, file_flip(io, COPY1, ends[30] + 5, 0x01));
    EXPECT_EQ_INT(0, file_flip(io, COPY0, ends[45] + 1, 0x80));
    loaded = (loaded_t){.fail_at = -1};
    EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 7, size, &loader, &loaded, &cat, &load));
    EXPECT_EQ_INT(SMALL_RECORDS, loaded.got);
    EXPECT_EQ_INT(0, loaded.wrong);
    EXPECT_EQ_UINT64(2, load.repaired);
    EXPECT_EQ_UINT64(0, load.lost);
    OK(load.rewrite);
    mdb_catalog_close(cat);

    /* The same block in both copies: its three records are lost, and the
     * other ones are read. The block before, the first one and the last
     * one too. */
    static const size_t blocks[] = {3, 0, SMALL_RECORDS / SMALL_EVERY - 1, 9, 10};
    for (size_t i = 0; i < (sizeof(blocks) / sizeof(blocks[0])); i++) {
        size_t first = blocks[i] * SMALL_EVERY;
        uint64_t start = first == 0 ? CATALOG_HEADER_SIZE : ends[first - 1];
        uint64_t end = ends[first];

        OK1(file_put(io, COPY0, data, size) == 0, "file_put");
        OK1(file_put(io, COPY1, data, size) == 0, "file_put");
        /* its CRC in one, and its records in the other: or its first bytes
         * in both */
        if ((i % 2) == 0) {
            OK1(file_flip(io, COPY0, start + 17, 0x04) == 0, "file_flip");
            OK1(file_flip(io, COPY1, end - 1, 0x10) == 0, "file_flip");
        } else {
            OK1(file_flip(io, COPY0, start, 0xff) == 0, "file_flip");
            OK1(file_flip(io, COPY1, start, 0xff) == 0, "file_flip");
        }

        size_t want[SMALL_RECORDS];
        size_t want_num = 0;
        for (size_t n = 0; n < SMALL_RECORDS; n++) {
            if ((n < first) || (n >= (first + SMALL_EVERY)))
                want[want_num++] = n;
        }

        loaded = (loaded_t){.want = want, .want_num = want_num, .fail_at = -1};
        EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 7, size, &loader, &loaded, &cat,
                                          &load));
        EXPECT_EQ_INT(SMALL_RECORDS - SMALL_EVERY, loaded.got);
        EXPECT_EQ_INT(0, loaded.wrong);
        EXPECT_EQ_UINT64(end - start, load.lost);
        EXPECT_EQ_UINT64(0, load.cut);
        OK1(load.rewrite, "it has to be written again");
        mdb_catalog_close(cat);
    }

    /* Two blocks that are one after the other, in both copies */
    EXPECT_EQ_INT(0, file_put(io, COPY0, data, size));
    EXPECT_EQ_INT(0, file_put(io, COPY1, data, size));
    for (uint64_t offset = ends[8]; offset < ends[14]; offset += 11) {
        EXPECT_EQ_INT(0, file_flip(io, COPY0, offset, 0x5a));
        EXPECT_EQ_INT(0, file_flip(io, COPY1, offset + 1, 0x5a));
    }
    loaded = (loaded_t){.fail_at = -1};
    EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 7, size, NULL, NULL, &cat, &load));
    EXPECT_EQ_UINT64(SMALL_RECORDS - 6, load.records);
    EXPECT_EQ_UINT64(ends[14] - ends[8], load.lost);
    mdb_catalog_close(cat);

    /* A copy that is not there, that is empty, that is shorter than what
     * was synchronized, and that is of another catalog: the other one has
     * all */
    for (int how = 0; how < 8; how++) {
        const char *path = (how % 2) == 0 ? COPY0 : COPY1;

        OK1(file_put(io, COPY0, data, size) == 0, "file_put");
        OK1(file_put(io, COPY1, data, size) == 0, "file_put");
        switch (how / 2) {
        case 0:
            OK1(mdb_io_unlink(io, path) == 0, "mdb_io_unlink");
            break;
        case 1:
            OK1(file_put(io, path, data, 0) == 0, "file_put");
            break;
        case 2:
            OK1(file_put(io, path, data, (size_t)ends[25] + 9) == 0, "file_put");
            break;
        default:
            OK1(file_flip(io, path, 32, 0x0f) == 0, "file_flip");
            break;
        }

        loaded = (loaded_t){.fail_at = -1};
        EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 7, size, &loader, &loaded, &cat,
                                          &load));
        EXPECT_EQ_INT(SMALL_RECORDS, loaded.got);
        EXPECT_EQ_INT(0, loaded.wrong);
        EXPECT_EQ_UINT64(0, load.lost);
        OK1(load.rewrite, "it has to be written again");
        EXPECT_EQ_INT(EIO, record_add(cat, 1000));
        mdb_catalog_close(cat);
    }

    /* Both copies without their header: there is no catalog */
    EXPECT_EQ_INT(0, file_put(io, COPY0, data, size));
    EXPECT_EQ_INT(0, file_put(io, COPY1, data, size));
    EXPECT_EQ_INT(0, file_flip(io, COPY0, 3, 0x01));
    EXPECT_EQ_INT(0, file_flip(io, COPY1, 20, 0x01));
    EXPECT_EQ_INT(EBADMSG, mdb_catalog_open(io, "db", test_uuid, 7, size, NULL, NULL, &cat, &load));
    OK(cat == NULL);

    free(data);
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    return 0;
}

/* A catalog with removals is written again with another number: only what
 * is alive, and the old one is deleted */
DEF_TEST(rewrite)
{
    enum { RECORDS = 300 };
    mdb_io_t *io = database();
    OK(io != NULL);

    mdb_catalog_t *cat = NULL;
    mdb_catalog_load_t load;
    EXPECT_EQ_INT(0, mdb_catalog_create(io, "db", test_uuid, 7, &cat));
    EXPECT_EQ_INT(0, records_add(cat, 0, RECORDS, 50, NULL));
    uint64_t old_size = 0;
    EXPECT_EQ_INT(0, mdb_catalog_sync(cat, &old_size));

    /* The new one: the series that are not removed, with their metrics
     * and the families */
    size_t want[RECORDS];
    size_t want_num = 0;
    for (size_t n = 0; n < RECORDS; n++) {
        record_t record;
        record_make(n, &record);
        /* the removal is of the record n - 3 */
        bool removed = (record.kind == RECORD_SERIES) && ((n % 10) == 4);
        if ((record.kind != RECORD_REMOVAL) && !removed)
            want[want_num++] = n;
    }
    EXPECT_EQ_INT(RECORDS - 2 * (RECORDS / 10), want_num);

    mdb_catalog_t *new_cat = NULL;
    EXPECT_EQ_INT(0, mdb_catalog_create(io, "db", test_uuid, 8, &new_cat));
    for (size_t i = 0; i < want_num; i++)
        OK1(record_add(new_cat, want[i]) == 0, "record_add");
    uint64_t new_size = 0;
    EXPECT_EQ_INT(0, mdb_catalog_sync(new_cat, &new_size));
    OK(new_size < old_size);
    EXPECT_EQ_UINT64(8, mdb_catalog_number(new_cat));
    mdb_catalog_close(new_cat);
    mdb_catalog_close(cat);
    EXPECT_EQ_STR("00000007-0.cat 00000007-1.cat 00000008-0.cat 00000008-1.cat",
                  names(io, "db/catalog"));

    /* the old one is deleted when the MANIFEST has the new one */
    EXPECT_EQ_INT(0, mdb_catalog_remove(io, "db", 7));
    EXPECT_EQ_INT(0, mdb_catalog_remove(io, "db", 7));
    EXPECT_EQ_STR("00000008-0.cat 00000008-1.cat", names(io, "db/catalog"));
    EXPECT_EQ_INT(0, mdb_io_mem_pending(io));
    EXPECT_EQ_INT(EINVAL, mdb_catalog_remove(NULL, "db", 7));

    loaded_t loaded = {.want = want, .want_num = want_num, .fail_at = -1};
    EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 8, new_size, &loader, &loaded, &cat,
                                      &load));
    EXPECT_EQ_INT(want_num, loaded.got);
    EXPECT_EQ_INT(0, loaded.wrong);
    OK(!load.rewrite);
    mdb_catalog_close(cat);

    /* A catalog that exists is emptied when it is created again: what a
     * rewrite that was not finished left */
    EXPECT_EQ_INT(0, mdb_catalog_create(io, "db", test_uuid, 8, &cat));
    EXPECT_EQ_INT(0, record_add(cat, 0));
    EXPECT_EQ_INT(0, mdb_catalog_sync(cat, &new_size));
    mdb_catalog_close(cat);
    loaded = (loaded_t){.fail_at = -1};
    EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 8, new_size, &loader, &loaded, &cat,
                                      &load));
    EXPECT_EQ_INT(1, loaded.got);
    EXPECT_EQ_INT(0, loaded.wrong);
    mdb_catalog_close(cat);

    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    return 0;
}

/* What is written with the power cut after every operation */
enum { POWER_RECORDS = 40 };

typedef struct {
    size_t added;   /* records that were given to the catalog */
    uint64_t mark;  /* the size that the last synchronization returned */
    size_t durable; /* records that it had: they have to be read */
    bool created;
    bool random;
    size_t states;
    size_t opened;
    size_t lost;    /* records that were durable are not read */
    size_t wrong;   /* what is read is not what was written */
    size_t failed;  /* the catalog is not opened, or it says that it is damaged */
    size_t overflow;
    char first[256];
} power_t;

static void power_look(power_t *power, mdb_io_t *after, const mdb_io_mem_op_t *op)
{
    mdb_catalog_t *cat = NULL;
    mdb_catalog_load_t load;
    loaded_t loaded = {.fail_at = -1};
    bool bad = false;

    power->states++;

    int status = mdb_catalog_open(after, "db", test_uuid, 7, power->mark, &loader, &loaded, &cat,
                                  &load);
    if (status != 0) {
        /* it was not created yet */
        if (power->created) {
            power->failed++;
            bad = true;
        }
    } else {
        power->opened++;
        /* while it is created it can have only one of its copies */
        if ((load.rewrite && power->created) || (load.lost != 0) || (load.repaired != 0)) {
            power->failed++;
            bad = true;
        }
        /* the first records, in order, and all the ones that were durable */
        if ((loaded.wrong != 0) || (loaded.got > power->added)) {
            power->wrong++;
            bad = true;
        }
        if (loaded.got < power->durable) {
            power->lost++;
            bad = true;
        }
        if (power->created && !files_equal(after, COPY0, COPY1)) {
            power->wrong++;
            bad = true;
        }
    }
    mdb_catalog_close(cat);

    if (bad && (power->first[0] == '\0'))
        snprintf(power->first, sizeof(power->first), "after %s of %s: status %d, %zu records "
                 "of %zu, mark %" PRIu64 ", %" PRIu64 " lost, %" PRIu64 " repaired",
                 op != NULL ? mdb_io_mem_kind_name(op->kind) : "the end",
                 op != NULL ? op->path : "all", status, loaded.got, power->durable, power->mark,
                 status == 0 ? load.lost : 0, status == 0 ? load.repaired : 0);
}

static void power_cut(power_t *power, mdb_io_t *io, const mdb_io_mem_op_t *op)
{
    if (power->random) {
        for (int n = 0; n < SWEEP_NUM(16, 3); n++) {
            mdb_io_t *after = mdb_io_mem_clone(io);
            if ((after == NULL) ||
                (mdb_io_mem_crash(after, n == 0 ? NULL : mdb_io_mem_choose_random,
                                  &rnd_state) != 0)) {
                power->overflow++;
                mdb_io_mem_free(after);
                return;
            }
            power_look(power, after, op);
            mdb_io_mem_free(after);
        }
        return;
    }

    mdb_io_mem_enum_t all = {.holes = true};
    size_t states = 0;
    do {
        mdb_io_t *after = mdb_io_mem_clone(io);
        if ((after == NULL) || (mdb_io_mem_crash(after, mdb_io_mem_choose_enum, &all) != 0)) {
            power->overflow++;
            mdb_io_mem_free(after);
            return;
        }
        power_look(power, after, op);
        mdb_io_mem_free(after);
    } while (mdb_io_mem_enum_next(&all) && (++states < SWEEP_NUM(3000, 12)));

    /* the test does not try all the ways */
    if (SWEEP && (all.overflow || (states >= 3000)))
        power->overflow++;
}

static void power_hook(void *ctx, mdb_io_t *io, const mdb_io_mem_op_t *op)
{
    if (mdb_io_mem_kind_writes(op->kind))
        power_cut(ctx, io, op);
}

/* Create a catalog and add records to it, in blocks of every records with a
 * synchronization after some of them. */
static int power_steps(mdb_io_t *io, power_t *power, size_t every)
{
    mdb_catalog_t *cat = NULL;

    int status = mdb_catalog_create(io, "db", test_uuid, 7, &cat);
    if (status != 0)
        return status;
    power->created = true;

    for (size_t n = 0; (status == 0) && (n < POWER_RECORDS); n++) {
        power->added = n + 1;
        status = record_add(cat, n);
        if ((status != 0) || (((n + 1) % every) != 0))
            continue;

        /* one block of every three is only written */
        if (((n + 1) % (3 * every)) != 0) {
            uint64_t size = 0;
            status = mdb_catalog_sync(cat, &size);
            if (status == 0) {
                power->mark = size;
                power->durable = n + 1;
            }
        } else {
            status = mdb_catalog_write(cat);
        }
    }

    mdb_catalog_close(cat);

    return status;
}

static int power_run(power_t *power, bool random, size_t every, uint64_t skip)
{
    memset(power, 0, sizeof(*power));
    power->random = random;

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

    if ((op->kind == MDB_IO_MEM_SYNC) && (syncs->num < 64))
        syncs->numbers[syncs->num++] = op->number;
}

/* The power is cut after every operation: the records that were synchronized
 * are read, and what is read is always the first records that were added,
 * in both copies. Without a synchronization of a file it is not so. */
DEF_TEST(power)
{
    power_t power;

    /* all the ways to lose what is not durable, with blocks of four */
    int ops = power_run(&power, false, 4, 0);
    printf("%d operations, %zu states, %zu with the catalog %s\n", ops, power.states,
           power.opened, power.first);
    OK(ops > 20);
    OK(power.states > SWEEP_NUM(500, 100));
    OK(power.opened > SWEEP_NUM(400, 50));
    EXPECT_EQ_INT(0, power.overflow);
    EXPECT_EQ_INT(0, power.failed);
    EXPECT_EQ_INT(0, power.wrong);
    EXPECT_EQ_INT(0, power.lost);

    /* at random, with blocks of one record: more operations */
    rnd_state = 0x452821e638d01377ULL;
    ops = power_run(&power, true, 1, 0);
    printf("%d operations, %zu states, %zu with the catalog\n", ops, power.states, power.opened);
    OK(ops > 100);
    EXPECT_EQ_INT(0, power.overflow);
    EXPECT_EQ_INT(0, power.failed);
    EXPECT_EQ_INT(0, power.wrong);
    EXPECT_EQ_INT(0, power.lost);

    /* The synchronizations of the files: without any of them something
     * that was durable is lost, or the catalog is not there */
    mdb_io_t *io = database();
    OK(io != NULL);
    static syncs_t syncs;
    memset(&syncs, 0, sizeof(syncs));
    static power_t count;
    memset(&count, 0, sizeof(count));
    mdb_io_mem_hook(io, syncs_hook, &syncs);
    uint64_t before = mdb_io_mem_ops(io);
    EXPECT_EQ_INT(0, power_steps(io, &count, 4));
    mdb_io_mem_free(io);
    printf("%zu synchronizations of files\n", syncs.num);
    OK(syncs.num >= 10);

    int seen = 0;
    for (size_t i = 0; i < syncs.num; i++) {
        ops = power_run(&power, false, 4, syncs.numbers[i] - before);
        OK1(ops > 0, "power_run");
        if ((power.lost > 0) || (power.failed > 0))
            seen++;
        else
            printf("without the synchronization %zu nothing is seen\n", i);
    }
    EXPECT_EQ_INT(syncs.num, seen);

    return 0;
}

/* Every operation fails, one by one: the error is returned, the catalog is
 * not written anymore, and what was synchronized is read */
DEF_TEST(faults)
{
    static power_t count;
    memset(&count, 0, sizeof(count));
    mdb_io_t *io = database();
    OK(io != NULL);
    uint64_t before = mdb_io_mem_ops(io);
    EXPECT_EQ_INT(0, power_steps(io, &count, 4));
    uint64_t ops = mdb_io_mem_ops(io) - before;
    mdb_io_mem_free(io);
    printf("%" PRIu64 " operations\n", ops);

    static const struct {
        mdb_io_mem_fault_t fault;
        int error;
    } faults[] = {
        {MDB_IO_MEM_FAULT_ERROR, EIO},
        {MDB_IO_MEM_FAULT_ERROR, ENOSPC},
        {MDB_IO_MEM_FAULT_SHORT, ENOSPC},
    };

    int fails = 0;
    for (size_t f = 0; f < (sizeof(faults) / sizeof(faults[0])); f++) {
        for (uint64_t n = 1; n <= ops; n++) {
            static power_t power;
            memset(&power, 0, sizeof(power));

            io = database();
            OK1(io != NULL, "database");
            mdb_io_mem_fault(io, n, faults[f].fault, faults[f].error, false);
            int status = power_steps(io, &power, 4);
            mdb_io_mem_fault(io, 0, MDB_IO_MEM_FAULT_ERROR, 0, false);

            if (status != faults[f].error) {
                printf("fault %zu at the operation %" PRIu64 ": the steps return %d\n", f, n,
                       status);
                fails++;
            }

            if (mdb_io_mem_open_files(io) != 0)
                fails++;

            /* what was synchronized is read, also if the power is cut */
            if (power.created) {
                for (int cut = 0; cut < 2; cut++) {
                    if ((cut == 1) && (mdb_io_mem_crash(io, NULL, NULL) != 0))
                        fails++;

                    mdb_catalog_t *cat = NULL;
                    mdb_catalog_load_t load;
                    loaded_t loaded = {.fail_at = -1};
                    status = mdb_catalog_open(io, "db", test_uuid, 7, power.mark, &loader, &loaded,
                                              &cat, &load);
                    if ((status != 0) || (loaded.wrong != 0) || (loaded.got < power.durable) ||
                        (loaded.got > power.added) || load.rewrite ||
                        !files_equal(io, COPY0, COPY1)) {
                        printf("fault %zu at the operation %" PRIu64 ": status %d, %zu records "
                               "of %zu\n", f, n, status, loaded.got, power.durable);
                        fails++;
                    }
                    mdb_catalog_close(cat);
                }
            }

            mdb_io_mem_free(io);
        }
    }
    EXPECT_EQ_INT(0, fails);

    /* After an error of a file the catalog is not written */
    io = database();
    OK(io != NULL);
    mdb_catalog_t *cat = NULL;
    EXPECT_EQ_INT(0, mdb_catalog_create(io, "db", test_uuid, 7, &cat));
    EXPECT_EQ_INT(0, record_add(cat, 0));
    mdb_io_mem_fault(io, 2, MDB_IO_MEM_FAULT_ERROR, EIO, false);
    EXPECT_EQ_INT(EIO, mdb_catalog_write(cat));
    EXPECT_EQ_INT(EIO, mdb_catalog_write(cat));
    EXPECT_EQ_INT(EIO, record_add(cat, 1));
    EXPECT_EQ_INT(EIO, mdb_catalog_sync(cat, NULL));
    mdb_catalog_close(cat);

    /* An error when it is read is not a catalog that is damaged */
    EXPECT_EQ_INT(0, mdb_catalog_create(io, "db", test_uuid, 7, &cat));
    EXPECT_EQ_INT(0, records_add(cat, 0, 30, 3, NULL));
    uint64_t size = 0;
    EXPECT_EQ_INT(0, mdb_catalog_sync(cat, &size));
    mdb_catalog_close(cat);

    before = mdb_io_mem_ops(io);
    mdb_catalog_load_t load;
    EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 7, size, NULL, NULL, &cat, &load));
    mdb_catalog_close(cat);
    ops = mdb_io_mem_ops(io) - before;
    for (uint64_t n = 1; n <= ops; n++) {
        mdb_io_mem_fault(io, n, MDB_IO_MEM_FAULT_ERROR, EIO, false);
        cat = NULL;
        int status = mdb_catalog_open(io, "db", test_uuid, 7, size, NULL, NULL, &cat, &load);
        mdb_io_mem_fault(io, 0, MDB_IO_MEM_FAULT_ERROR, 0, false);
        /* a block that is not read from a copy is read from the other one */
        if ((status != EIO) && !((status == 0) && (load.records == 30) && load.rewrite))
            fails++;
        mdb_catalog_close(cat);
        if (mdb_io_mem_open_files(io) != 0)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);

    mdb_io_mem_free(io);

    return 0;
}

typedef struct {
    mdb_catalog_t *cat;
    uint64_t first;
    int fails;
} thread_ctx_t;

enum { THREAD_SERIES = 3000 };

static void *thread_add(void *arg)
{
    thread_ctx_t *ctx = arg;
    mdb_catalog_label_t labels[] = {{"hostname", "srv00001"}, {"device", "eth0"}};

    for (uint64_t i = 0; i < THREAD_SERIES; i++) {
        if (mdb_catalog_add_series(ctx->cat, ctx->first + i, 1, i, labels, 2) != 0)
            ctx->fails++;
        if (((i % 500) == 499) && (mdb_catalog_sync(ctx->cat, NULL) != 0))
            ctx->fails++;
    }

    return NULL;
}

typedef struct {
    uint8_t seen[4 * THREAD_SERIES + 1];
    size_t num;
    size_t wrong;
} thread_loaded_t;

static int thread_series(void *ctx, uint64_t id, __attribute__((unused)) uint32_t metric,
                         __attribute__((unused)) uint64_t created,
                         const mdb_catalog_label_t *labels, size_t labels_num)
{
    thread_loaded_t *loaded = ctx;

    if ((id == 0) || (id > (4 * THREAD_SERIES)) || (loaded->seen[id] != 0) ||
        (labels_num != 2) || (strcmp(labels[1].value, "eth0") != 0))
        loaded->wrong++;
    else
        loaded->seen[id] = 1;
    loaded->num++;

    return 0;
}

/* Several threads add records to a catalog */
DEF_TEST(threads)
{
    enum { THREADS = 4 };
    pthread_t threads[THREADS];
    thread_ctx_t ctx[THREADS];

    mdb_io_t *io = database();
    OK(io != NULL);
    mdb_catalog_t *cat = NULL;
    EXPECT_EQ_INT(0, mdb_catalog_create(io, "db", test_uuid, 7, &cat));

    for (int i = 0; i < THREADS; i++) {
        ctx[i] = (thread_ctx_t){.cat = cat, .first = 1 + (uint64_t)i * THREAD_SERIES};
        OK(pthread_create(&threads[i], NULL, thread_add, &ctx[i]) == 0);
    }
    for (int i = 0; i < THREADS; i++) {
        OK(pthread_join(threads[i], NULL) == 0);
        EXPECT_EQ_INT(0, ctx[i].fails);
    }

    uint64_t size = 0;
    EXPECT_EQ_INT(0, mdb_catalog_sync(cat, &size));
    mdb_catalog_close(cat);

    static thread_loaded_t loaded;
    memset(&loaded, 0, sizeof(loaded));
    mdb_catalog_loader_t series_loader = {.series = thread_series};
    EXPECT_EQ_INT(0, mdb_catalog_open(io, "db", test_uuid, 7, size, &series_loader, &loaded, &cat,
                                      NULL));
    EXPECT_EQ_INT(THREADS * THREAD_SERIES, loaded.num);
    EXPECT_EQ_INT(0, loaded.wrong);
    mdb_catalog_close(cat);

    mdb_io_mem_free(io);

    return 0;
}

/* The files of the system */
DEF_TEST(posix)
{
    char dir[] = "catalog_test.XXXXXX";
    OK(mkdtemp(dir) != NULL);

    char cat_dir[64];
    snprintf(cat_dir, sizeof(cat_dir), "%s/catalog", dir);

    mdb_io_t *io = mdb_io_posix();
    mdb_catalog_t *cat = NULL;
    mdb_catalog_load_t load = {0};
    loaded_t loaded = {.fail_at = -1};
    uint64_t size = 0;

    int status = mdb_io_mkdir(io, cat_dir);
    if (status == 0)
        status = mdb_catalog_create(io, dir, test_uuid, 7, &cat);
    if (status == 0)
        status = records_add(cat, 0, 5000, 700, NULL);
    if (status == 0)
        status = mdb_catalog_sync(cat, &size);
    mdb_catalog_close(cat);
    cat = NULL;
    if (status == 0)
        status = mdb_catalog_open(io, dir, test_uuid, 7, size, &loader, &loaded, &cat, &load);
    if (status == 0)
        status = records_add(cat, 5000, 5100, 10, NULL);
    mdb_catalog_close(cat);
    cat = NULL;
    loaded = (loaded_t){.fail_at = -1};
    if (status == 0)
        status = mdb_catalog_open(io, dir, test_uuid, 7, size, &loader, &loaded, &cat, &load);
    mdb_catalog_close(cat);

    int remove_status = mdb_catalog_remove(io, dir, 7);
    mdb_io_rmdir(io, cat_dir);
    EXPECT_EQ_INT(0, mdb_io_rmdir(io, dir));
    EXPECT_EQ_INT(0, status);
    EXPECT_EQ_INT(0, remove_status);
    EXPECT_EQ_INT(5100, loaded.got);
    EXPECT_EQ_INT(0, loaded.wrong);
    OK(!load.rewrite);

    return 0;
}

int main(void)
{
    RUN_TEST(reference);
    RUN_TEST(states);
    RUN_TEST(roundtrip);
    RUN_TEST(invalid);
    RUN_TEST(tail);
    RUN_TEST(damage);
    RUN_TEST(rewrite);
    RUN_TEST(power);
    RUN_TEST(faults);
    RUN_TEST(threads);
    RUN_TEST(posix);

    END_TEST;
}
