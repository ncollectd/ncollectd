// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Fuzzer of the readers of the catalog and of the MANIFEST: they read bytes
 * that are not the ones that were written, and they must not crash, hang,
 * nor read or write out of their memory (see fuzz.h).
 *
 * An input has the two copies of a catalog:
 *
 *      0   4  size of the first copy
 *      4   4  bytes that the MANIFEST says that were synchronized
 *      8      the first copy, and the second one after it
 *
 * and what is after its first 8 bytes is also read as a MANIFEST.
 */

#include "ncollectd.h"
#include "libmdb/catalog.h"
#include "libmdb/test/io_mem.h"
#include "libmdb/le.h"
#include "libmdb/manifest.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define FUZZ_CHECK(cond)                                                                 \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            fprintf(stderr, "catalog_fuzz: %s is not true (line %d)\n", #cond, __LINE__); \
            abort();                                                                     \
        }                                                                                \
    } while (0)

#define FUZZ_INPUT_HEADER 8

typedef struct {
    uint64_t records;
    uint64_t bytes;
} fuzz_loaded_t;

static int fuzz_metric(void *ctx, uint32_t number, const char *name)
{
    fuzz_loaded_t *loaded = ctx;

    FUZZ_CHECK(number != 0);
    loaded->records++;
    loaded->bytes += strlen(name);

    return 0;
}

static int fuzz_series(void *ctx, uint64_t id, uint32_t metric, __attribute__((unused)) uint64_t created,
                       const mdb_catalog_label_t *labels, size_t labels_num)
{
    fuzz_loaded_t *loaded = ctx;

    FUZZ_CHECK((id != 0) && (metric != 0));
    loaded->records++;
    for (size_t i = 0; i < labels_num; i++)
        loaded->bytes += strlen(labels[i].name) + strlen(labels[i].value);

    return 0;
}

static int fuzz_removal(void *ctx, uint64_t id)
{
    fuzz_loaded_t *loaded = ctx;

    FUZZ_CHECK(id != 0);
    loaded->records++;

    return 0;
}

static int fuzz_family(void *ctx, const char *name, __attribute__((unused)) uint8_t type,
                       const char *unit, const char *help)
{
    fuzz_loaded_t *loaded = ctx;

    loaded->records++;
    loaded->bytes += strlen(name) + strlen(unit) + strlen(help);

    return 0;
}

static int fuzz_states(void *ctx, uint64_t id, uint32_t first, __attribute__((unused)) uint64_t time,
                       const mdb_catalog_label_t *states, size_t states_num)
{
    fuzz_loaded_t *loaded = ctx;

    /* the bits of a mask of 64 */
    FUZZ_CHECK((id != 0) && (states_num > 0) && (first < CATALOG_STATES_MAX) &&
               (states_num <= (CATALOG_STATES_MAX - first)));
    loaded->records++;
    for (size_t i = 0; i < states_num; i++) {
        FUZZ_CHECK(states[i].value == NULL);
        loaded->bytes += strlen(states[i].name);
    }

    return 0;
}

static const mdb_catalog_loader_t fuzz_loader = {
    .metric = fuzz_metric,
    .series = fuzz_series,
    .removal = fuzz_removal,
    .family = fuzz_family,
    .states = fuzz_states,
};

static int fuzz_put(mdb_io_t *io, const char *path, const uint8_t *data, size_t size)
{
    mdb_io_file_t *file = NULL;

    int status = mdb_io_open(io, path, MDB_IO_WRITE | MDB_IO_CREATE | MDB_IO_TRUNC, &file);
    if (status != 0)
        return status;

    status = mdb_io_pwrite(file, data, size, 0);
    mdb_io_close(file);

    return status;
}

/* The two copies of a catalog: what its header says is what is asked for. */
static void fuzz_catalog(const uint8_t *first, size_t first_size, const uint8_t *second,
                         size_t second_size, uint64_t synced)
{
    uint8_t uuid[CATALOG_UUID_SIZE] = {0};
    uint64_t number = 1;
    char path[2][128];

    if (first_size >= CATALOG_HEADER_SIZE) {
        memcpy(uuid, first + 16, sizeof(uuid));
        number = mdb_le64_get(first + 32);
        if (number == 0)
            number = 1;
    }

    mdb_io_t *io = mdb_io_mem_new();
    if (io == NULL)
        return;

    if ((mdb_io_mkdir(io, "db") == 0) && (mdb_io_mkdir(io, "db/catalog") == 0) &&
        (mdb_catalog_path("db", number, 0, path[0], sizeof(path[0])) == 0) &&
        (mdb_catalog_path("db", number, 1, path[1], sizeof(path[1])) == 0) &&
        (fuzz_put(io, path[0], first, first_size) == 0) &&
        (fuzz_put(io, path[1], second, second_size) == 0)) {
        /* every copy alone */
        for (int copy = 0; copy < 2; copy++) {
            fuzz_loaded_t loaded = {0};
            mdb_catalog_load_t load = {0};
            if (mdb_catalog_read_file(io, path[copy], &fuzz_loader, &loaded, NULL, NULL,
                                      &load) == 0)
                FUZZ_CHECK(load.records == loaded.records);
        }

        fuzz_loaded_t loaded = {0};
        mdb_catalog_load_t load = {0};
        mdb_catalog_t *catalog = NULL;
        if (mdb_catalog_open(io, "db", uuid, number, synced, &fuzz_loader, &loaded, &catalog,
                             &load) == 0) {
            FUZZ_CHECK(load.records == loaded.records);

            /* A catalog that is right is written, and what is read after it
             * is what it had and what was added */
            bool added = !load.rewrite && (mdb_catalog_add_removal(catalog, 12345) == 0) &&
                         (mdb_catalog_sync(catalog, NULL) == 0);
            mdb_catalog_close(catalog);

            if (added) {
                fuzz_loaded_t again = {0};
                mdb_catalog_load_t reload = {0};
                FUZZ_CHECK(mdb_catalog_open(io, "db", uuid, number, load.size, &fuzz_loader, &again,
                                            &catalog, &reload) == 0);
                FUZZ_CHECK(again.records == (loaded.records + 1));
                FUZZ_CHECK(again.bytes == loaded.bytes);
                FUZZ_CHECK(!reload.rewrite && (reload.lost == 0) && (reload.cut == 0));
                mdb_catalog_close(catalog);
            }
        }
    }

    FUZZ_CHECK(mdb_io_mem_open_files(io) == 0);
    mdb_io_mem_free(io);
}

/* A MANIFEST: the one that is read is written with the same fields. */
static void fuzz_manifest(const uint8_t *data, size_t size)
{
    mdb_manifest_t manifest = {0};

    if (mdb_manifest_decode((const char *)data, size, &manifest) != 0)
        return;

    char *text = NULL;
    size_t text_size = 0;
    FUZZ_CHECK(mdb_manifest_encode(&manifest, &text, &text_size) == 0);

    mdb_manifest_t again = {0};
    FUZZ_CHECK(mdb_manifest_decode(text, text_size, &again) == 0);
    FUZZ_CHECK(again.data_num == manifest.data_num);
    FUZZ_CHECK(again.id_reserve == manifest.id_reserve);
    FUZZ_CHECK(again.catalog_size == manifest.catalog_size);
    FUZZ_CHECK(memcmp(again.uuid, manifest.uuid, sizeof(again.uuid)) == 0);

    for (size_t i = 0; i < manifest.data_num; i++) {
        char path[128];
        FUZZ_CHECK(mdb_manifest_data_path("db", &manifest.data[i], path, sizeof(path)) == 0);
        uint32_t day = manifest.data[i].partition;
        FUZZ_CHECK(mdb_manifest_partition_day(mdb_manifest_partition_start(day)) == day);
    }

    free(text);
    mdb_manifest_reset(&again);
    mdb_manifest_reset(&manifest);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < FUZZ_INPUT_HEADER) {
        fuzz_manifest(data, size);
        return 0;
    }

    const uint8_t *rest = data + FUZZ_INPUT_HEADER;
    size_t rest_size = size - FUZZ_INPUT_HEADER;

    size_t first_size = mdb_le32_get(data);
    if (first_size > rest_size)
        first_size = rest_size;

    fuzz_catalog(rest, first_size, rest + first_size, rest_size - first_size,
                 mdb_le32_get(data + 4));
    fuzz_manifest(rest, rest_size);

    return 0;
}

#ifdef CATALOG_FUZZ_MAIN

/* The fuzzer of the program (see fuzz.h) */

static size_t fuzz_place(const uint8_t *data, size_t size);

#define FUZZ_PAGE 4096
#include "libtest/fuzz.h"

/* One of every three changes is in what says where the other bytes are: the
 * sizes of the input, the header of the first copy and its first block. */
static size_t fuzz_place(__attribute__((unused)) const uint8_t *data, size_t size)
{
    if ((size > 96) && ((fuzz_rnd() % 3) == 0))
        return (size_t)(fuzz_rnd() % 96);

    return fuzz_place_any(size);
}

static bool fuzz_file(mdb_io_t *io, const char *path, uint8_t **data, size_t *size)
{
    mdb_io_file_t *file = NULL;
    uint64_t file_size = 0;
    bool done = false;

    if (mdb_io_open(io, path, MDB_IO_READ, &file) != 0)
        return false;

    if ((mdb_io_size(file, &file_size) == 0) && (file_size < FUZZ_INPUT_MAX / 2)) {
        *data = malloc((size_t)file_size + 1);
        if ((*data != NULL) && (mdb_io_pread_all(file, *data, (size_t)file_size, 0) == 0)) {
            *size = (size_t)file_size;
            done = true;
        }
    }
    mdb_io_close(file);

    return done;
}

/* A catalog that is right, with this number of records in blocks of every
 * of them: the first synced blocks are the ones that the MANIFEST has. The
 * second copy has less blocks if it is short. */
static bool fuzz_seed(size_t records, size_t every, bool short_copy)
{
    static const uint8_t uuid[CATALOG_UUID_SIZE] = {1, 2, 3, 4, 5, 6, 7, 8,
                                                    9, 10, 11, 12, 13, 14, 15, 16};
    mdb_io_t *io = mdb_io_mem_new();
    mdb_catalog_t *catalog = NULL;
    uint64_t synced = CATALOG_HEADER_SIZE;
    bool added = false;

    if (io == NULL)
        return false;

    if ((mdb_io_mkdir(io, "db") == 0) && (mdb_io_mkdir(io, "db/catalog") == 0) &&
        (mdb_catalog_create(io, "db", uuid, 3, &catalog) == 0)) {
        mdb_catalog_add_metric(catalog, 1, "system_load_1m");
        for (size_t i = 0; i < records; i++) {
            char value[64];
            snprintf(value, sizeof(value), "host%zu.example.com", i % 50);
            mdb_catalog_label_t labels[] = {{"hostname", value}, {"job", "node"}, {"zone", ""}};

            switch (fuzz_rnd() % 8) {
            case 0:
                mdb_catalog_add_removal(catalog, 1 + fuzz_rnd() % (i + 1));
                break;
            case 1:
                mdb_catalog_add_family(catalog, value, (uint8_t)(i % 8), i % 2 ? "bytes" : NULL,
                                       "The help of a family.");
                break;
            case 2:
                mdb_catalog_add_metric(catalog, (uint32_t)(i + 2), value);
                break;
            case 3: {
                const char *states[] = {"active", "failed", value, ""};
                mdb_catalog_add_states(catalog, 1 + fuzz_rnd() % (i + 1),
                                       (uint32_t)(fuzz_rnd() % 61),
                                       (i % 2) != 0 ? 0 : 1798000000000ULL, states,
                                       1 + (size_t)(fuzz_rnd() % 4));
                break;
            }
            default:
                mdb_catalog_add_series(catalog, i + 1, 1, 1798000000000ULL + i, labels,
                                       (size_t)(fuzz_rnd() % 4));
                break;
            }

            if (((i + 1) % every) == 0) {
                uint64_t size = 0;
                mdb_catalog_sync(catalog, &size);
                if (i < (records / 2))
                    synced = size;
            }
        }
        mdb_catalog_sync(catalog, NULL);
        mdb_catalog_close(catalog);

        uint8_t *first = NULL;
        uint8_t *second = NULL;
        size_t first_size = 0;
        size_t second_size = 0;
        if (fuzz_file(io, "db/catalog/00000003-0.cat", &first, &first_size) &&
            fuzz_file(io, "db/catalog/00000003-1.cat", &second, &second_size)) {
            if (short_copy && (second_size > synced))
                second_size = (size_t)synced + (second_size - (size_t)synced) / 2;

            uint8_t *input = malloc(FUZZ_INPUT_HEADER + first_size + second_size);
            if (input != NULL) {
                mdb_le32_put(input, (uint32_t)first_size);
                mdb_le32_put(input + 4, (uint32_t)synced);
                memcpy(input + FUZZ_INPUT_HEADER, first, first_size);
                memcpy(input + FUZZ_INPUT_HEADER + first_size, second, second_size);
                added = fuzz_corpus_add(input, FUZZ_INPUT_HEADER + first_size + second_size);
                free(input);
            }
        }
        free(first);
        free(second);
    }

    mdb_io_mem_free(io);

    return added;
}

/* The text of a MANIFEST with this number of files, after the 8 bytes of
 * an input. */
static bool fuzz_seed_manifest(size_t files)
{
    mdb_manifest_t manifest = {.created = 1798000000000ULL, .partition = MANIFEST_DAY,
                               .next_seq = 137, .id_reserve = 15073280, .wal = 136, .catalog = 7,
                               .catalog_size = 13689912};
    bool added = false;

    for (size_t i = 0; i < files; i++) {
        mdb_manifest_data_t data = {.partition = 20261201 + (uint32_t)(i % 28),
                                    .level = (uint8_t)(i % 3), .seq_min = 1 + i, .seq_max = 1 + i + i % 3,
                                    .chunk = (uint16_t)(i % 2), .size = 4096 * (i + 6),
                                    .footer_crc = (uint32_t)fuzz_rnd()};
        mdb_manifest_data_add(&manifest, &data);
    }

    char *text = NULL;
    size_t size = 0;
    if (mdb_manifest_encode(&manifest, &text, &size) == 0) {
        uint8_t *input = calloc(1, FUZZ_INPUT_HEADER + size);
        if (input != NULL) {
            memcpy(input + FUZZ_INPUT_HEADER, text, size);
            added = fuzz_corpus_add(input, FUZZ_INPUT_HEADER + size);
            free(input);
        }
    }
    free(text);
    mdb_manifest_reset(&manifest);

    return added;
}

int main(int argc, char **argv)
{
    int status = fuzz_options(argc, argv, "crash-catalog.bin");
    if (status != 0)
        return status;

    /* catalogs with one block, with many of them, with blocks that are
     * compressed, and with a second copy that is shorter */
    if (!fuzz_seed(3, 100, false) || !fuzz_seed(40, 3, false) || !fuzz_seed(40, 3, true) ||
        !fuzz_seed(3000, 700, false) || !fuzz_seed(300, 20, true) || !fuzz_seed_manifest(0) ||
        !fuzz_seed_manifest(4) || !fuzz_seed_manifest(60)) {
        fprintf(stderr, "an input to start with cannot be written\n");
        return 1;
    }

    return fuzz_loop();
}

#endif
