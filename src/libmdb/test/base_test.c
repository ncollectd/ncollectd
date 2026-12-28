// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/base.h"
#include "libmdb/test/io_mem.h"
#include "libmdb/wal.h"
#include "libmdb/test/sweep.h"
#include "libtest/testing.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NOW 1798000000000ULL
#define MAX_SERIES 64

static const uint8_t test_uuid[MANIFEST_UUID_SIZE] = {0x6f, 0x1c, 0x2a, 0x90, 0x5b, 0x7e,
                                                      0x4d, 0x11, 0x9a, 0x3c, 0x0e, 0x8d,
                                                      0x4f, 0x2b, 0x7a, 0x15};

static uint64_t rnd_state = 0x9e3779b97f4a7c15ULL;

/* The series that a catalog has: the ones with an ID that is less than
 * MAX_SERIES. Every series has a label with its ID. */
typedef struct {
    bool series[MAX_SERIES];
    size_t num;
    size_t wrong;
    size_t metrics;
    size_t families;
} loaded_t;

static int load_metric(void *ctx, uint32_t number, const char *name)
{
    loaded_t *loaded = ctx;

    if ((number != 1) || (strcmp(name, "metric") != 0))
        loaded->wrong++;
    loaded->metrics++;

    return 0;
}

static int load_series(void *ctx, uint64_t id, uint32_t metric, uint64_t created,
                       const mdb_catalog_label_t *labels, size_t labels_num)
{
    loaded_t *loaded = ctx;
    char value[32];

    snprintf(value, sizeof(value), "%" PRIu64, id);
    if ((id >= MAX_SERIES) || loaded->series[id] || (metric != 1) || (created != (NOW + id)) ||
        (labels_num != 1) || (strcmp(labels[0].name, "series") != 0) ||
        (strcmp(labels[0].value, value) != 0)) {
        loaded->wrong++;
        return 0;
    }

    loaded->series[id] = true;
    loaded->num++;

    return 0;
}

static int load_removal(void *ctx, uint64_t id)
{
    loaded_t *loaded = ctx;

    if ((id >= MAX_SERIES) || !loaded->series[id]) {
        loaded->wrong++;
        return 0;
    }

    loaded->series[id] = false;
    loaded->num--;

    return 0;
}

static int load_family(void *ctx, __attribute__((unused)) const char *name,
                       __attribute__((unused)) uint8_t type,
                       __attribute__((unused)) const char *unit,
                       __attribute__((unused)) const char *help)
{
    loaded_t *loaded = ctx;

    loaded->families++;

    return 0;
}

static const mdb_catalog_loader_t loader = {
    .metric = load_metric,
    .series = load_series,
    .removal = load_removal,
    .family = load_family,
};

static int add_series(mdb_catalog_t *catalog, uint64_t id)
{
    char value[32];
    snprintf(value, sizeof(value), "%" PRIu64, id);
    mdb_catalog_label_t label = {.name = "series", .value = value};

    return mdb_catalog_add_series(catalog, id, 1, NOW + id, &label, 1);
}

static const char *names(mdb_io_t *io, const char *path)
{
    static char bufs[4][512];
    static unsigned int next;

    char *buf = bufs[next++ % 4];
    mdb_io_list_t list = {0};
    size_t len = 0;

    buf[0] = '\0';
    int status = mdb_io_list(io, path, &list);
    if (status != 0)
        snprintf(buf, sizeof(bufs[0]), "<%d>", status);
    for (size_t i = 0; (status == 0) && (i < list.num); i++) {
        int n = snprintf(buf + len, sizeof(bufs[0]) - len, "%s%s%s", i > 0 ? " " : "",
                         list.entries[i].name, list.entries[i].dir ? "/" : "");
        if ((n < 0) || ((size_t)n >= (sizeof(bufs[0]) - len)))
            break;
        len += (size_t)n;
    }
    mdb_io_list_free(&list);

    return buf;
}

static int put_file(mdb_io_t *io, const char *path, const char *text)
{
    mdb_io_file_t *file = NULL;

    int status = mdb_io_open(io, path, MDB_IO_WRITE | MDB_IO_CREATE | MDB_IO_TRUNC, &file);
    if (status != 0)
        return status;

    status = mdb_io_pwrite(file, text, strlen(text), 0);
    mdb_io_close(file);

    return status;
}

static int flip_file(mdb_io_t *io, const char *path, uint64_t offset)
{
    mdb_io_file_t *file = NULL;
    uint8_t byte = 0;

    int status = mdb_io_open(io, path, MDB_IO_WRITE, &file);
    if (status != 0)
        return status;

    status = mdb_io_pread_all(file, &byte, 1, offset);
    if (status == 0) {
        byte ^= 0x20;
        status = mdb_io_pwrite(file, &byte, 1, offset);
    }
    mdb_io_close(file);

    return status;
}

/* A database is created, closed and opened again */
DEF_TEST(open)
{
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);

    mdb_base_t *base = NULL;
    mdb_base_open_t open;
    loaded_t loaded;
    mdb_manifest_t manifest = {0};

    EXPECT_EQ_INT(EINVAL, mdb_base_open(NULL, "db", NOW, NULL, NULL, NULL, &base, &open));
    EXPECT_EQ_INT(EINVAL, mdb_base_open(io, NULL, NOW, NULL, NULL, NULL, &base, &open));
    EXPECT_EQ_INT(EINVAL, mdb_base_open(io, "", NOW, NULL, NULL, NULL, &base, &open));
    EXPECT_EQ_INT(EINVAL, mdb_base_open(io, "db", NOW, NULL, NULL, NULL, NULL, &open));
    /* only its last directory is created */
    EXPECT_EQ_INT(ENOENT, mdb_base_open(io, "var/db", NOW, NULL, NULL, NULL, &base, &open));
    OK(base == NULL);
    EXPECT_EQ_STR("", names(io, "/"));
    mdb_base_close(NULL);
    OK(mdb_base_catalog(NULL) == NULL);
    EXPECT_EQ_UINT64(0, mdb_base_id_limit(NULL));

    /* a new database */
    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "var"));
    EXPECT_EQ_INT(0, mdb_base_open(io, "var/db/", NOW, test_uuid, &loader, &loaded, &base,
                                   &open));
    OK(base != NULL);
    OK(open.created);
    EXPECT_EQ_UINT64(0, open.removed);
    EXPECT_EQ_STR("LOCK MANIFEST catalog/ corrupt/ data/ tmp/ wal/", names(io, "var/db"));
    EXPECT_EQ_STR("00000001-0.cat 00000001-1.cat", names(io, "var/db/catalog"));
    EXPECT_EQ_STR("", names(io, "var/db/tmp"));
    /* all of it is durable */
    EXPECT_EQ_INT(1, mdb_io_mem_pending(io));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    EXPECT_EQ_INT(0, mdb_io_mem_pending(io));

    EXPECT_EQ_INT(0, mdb_base_manifest(base, &manifest));
    OK(memcmp(manifest.uuid, test_uuid, sizeof(test_uuid)) == 0);
    EXPECT_EQ_UINT64(NOW, manifest.created);
    EXPECT_EQ_UINT64(MANIFEST_DAY, manifest.partition);
    EXPECT_EQ_UINT64(1, manifest.next_seq);
    EXPECT_EQ_UINT64(1, manifest.id_reserve);
    EXPECT_EQ_UINT64(1, manifest.wal);
    EXPECT_EQ_UINT64(1, manifest.catalog);
    EXPECT_EQ_UINT64(CATALOG_HEADER_SIZE, manifest.catalog_size);
    EXPECT_EQ_INT(0, manifest.data_num);
    mdb_manifest_reset(&manifest);

    /* Only one has the database */
    mdb_base_t *other = NULL;
    EXPECT_EQ_INT(EWOULDBLOCK, mdb_base_open(io, "var/db", NOW, NULL, NULL, NULL, &other, NULL));
    OK(other == NULL);

    /* No ID can be given before they are reserved */
    uint64_t limit = 0;
    EXPECT_EQ_UINT64(1, mdb_base_id_limit(base));
    EXPECT_EQ_INT(0, mdb_base_reserve(base, 1, &limit));
    EXPECT_EQ_UINT64(1 + MDB_BASE_ID_RESERVE, limit);
    EXPECT_EQ_UINT64(1 + MDB_BASE_ID_RESERVE, mdb_base_id_limit(base));
    EXPECT_EQ_INT(ERANGE, mdb_base_reserve(base, UINT64_MAX - 5, &limit));
    EXPECT_EQ_INT(0, mdb_io_mem_pending(io));

    mdb_catalog_t *catalog = mdb_base_catalog(base);
    OK(catalog != NULL);
    EXPECT_EQ_UINT64(1, mdb_catalog_number(catalog));
    EXPECT_EQ_INT(0, mdb_catalog_add_metric(catalog, 1, "metric"));
    for (uint64_t id = 1; id <= 5; id++)
        EXPECT_EQ_INT(0, add_series(catalog, id));
    EXPECT_EQ_INT(0, mdb_catalog_add_family(catalog, "metric", 1, NULL, "A metric."));
    EXPECT_EQ_INT(0, mdb_base_sync(base));
    EXPECT_EQ_INT(0, mdb_io_mem_pending(io));
    EXPECT_EQ_INT(0, mdb_base_manifest(base, &manifest));
    OK(manifest.catalog_size > CATALOG_HEADER_SIZE);
    uint64_t synced = manifest.catalog_size;
    mdb_manifest_reset(&manifest);
    /* nothing has changed: the MANIFEST is not written */
    uint64_t ops = mdb_io_mem_ops(io);
    EXPECT_EQ_INT(0, mdb_base_sync(base));
    EXPECT_EQ_UINT64(ops + 2, mdb_io_mem_ops(io));

    /* what is not synchronized */
    EXPECT_EQ_INT(0, add_series(catalog, 6));
    EXPECT_EQ_INT(0, mdb_catalog_write(catalog));
    mdb_base_close(base);
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));

    /* It is opened again, with what it had: also the series that was not
     * synchronized, that the system has */
    EXPECT_EQ_INT(0, put_file(io, "var/db/tmp/L0-00000001-00000001-0000.dat", "half a file"));
    EXPECT_EQ_INT(0, put_file(io, "var/db/tmp/MANIFEST", "half a MANIFEST"));
    EXPECT_EQ_INT(0, put_file(io, "var/db/catalog/00000002-0.cat", "a catalog that was not "
                                                                    "finished"));
    EXPECT_EQ_INT(0, put_file(io, "var/db/catalog/00000000-1.cat", "an old catalog"));
    EXPECT_EQ_INT(0, put_file(io, "var/db/catalog/README", "not a catalog"));
    EXPECT_EQ_INT(0, mdb_io_rmdir(io, "var/db/corrupt"));

    memset(&loaded, 0, sizeof(loaded));
    EXPECT_EQ_INT(0, mdb_base_open(io, "var/db", NOW + 1000, NULL, &loader, &loaded, &base,
                                   &open));
    OK(!open.created);
    EXPECT_EQ_UINT64(4, open.removed);
    OK(!open.catalog.rewrite);
    EXPECT_EQ_INT(6, loaded.num);
    EXPECT_EQ_INT(0, loaded.wrong);
    EXPECT_EQ_INT(1, loaded.metrics);
    EXPECT_EQ_INT(1, loaded.families);
    EXPECT_EQ_STR("LOCK MANIFEST catalog/ corrupt/ data/ tmp/ wal/", names(io, "var/db"));
    EXPECT_EQ_STR("00000001-0.cat 00000001-1.cat README", names(io, "var/db/catalog"));
    EXPECT_EQ_STR("", names(io, "var/db/tmp"));
    EXPECT_EQ_INT(0, mdb_base_manifest(base, &manifest));
    EXPECT_EQ_UINT64(NOW, manifest.created);
    EXPECT_EQ_UINT64(synced, manifest.catalog_size);
    EXPECT_EQ_UINT64(1 + MDB_BASE_ID_RESERVE, manifest.id_reserve);
    mdb_manifest_reset(&manifest);
    /* the IDs that were reserved can be of series that were lost */
    EXPECT_EQ_UINT64(1 + MDB_BASE_ID_RESERVE, mdb_base_id_limit(base));
    EXPECT_EQ_INT(0, mdb_base_reserve(base, 1 + MDB_BASE_ID_RESERVE, &limit));
    EXPECT_EQ_UINT64(1 + 2 * MDB_BASE_ID_RESERVE, limit);
    mdb_base_close(base);

    /* A directory that exists and is empty is a new database, and one with
     * other files too */
    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "empty"));
    EXPECT_EQ_INT(0, put_file(io, "empty/notes.txt", "a file"));
    EXPECT_EQ_INT(0, mdb_base_open(io, "empty", NOW, NULL, NULL, NULL, &base, &open));
    OK(open.created);
    EXPECT_EQ_INT(0, mdb_base_manifest(base, &manifest));
    /* its uuid is at random, of the version 4 */
    EXPECT_EQ_INT(0x40, manifest.uuid[6] & 0xf0);
    EXPECT_EQ_INT(0x80, manifest.uuid[8] & 0xc0);
    OK(memcmp(manifest.uuid, test_uuid, sizeof(test_uuid)) != 0);
    mdb_manifest_reset(&manifest);
    mdb_base_close(base);
    EXPECT_EQ_STR("LOCK MANIFEST catalog/ corrupt/ data/ notes.txt tmp/ wal/", names(io, "empty"));

    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    return 0;
}

/* The databases that are not opened: nothing of them is deleted */
DEF_TEST(refused)
{
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);

    mdb_base_t *base = NULL;
    mdb_base_open_t open;
    loaded_t loaded;

    EXPECT_EQ_INT(0, mdb_base_open(io, "db", NOW, test_uuid, NULL, NULL, &base, &open));
    uint64_t limit = 0;
    EXPECT_EQ_INT(0, mdb_base_reserve(base, 1, &limit));
    mdb_catalog_t *catalog = mdb_base_catalog(base);
    EXPECT_EQ_INT(0, mdb_catalog_add_metric(catalog, 1, "metric"));
    for (uint64_t id = 1; id <= 20; id++) {
        EXPECT_EQ_INT(0, add_series(catalog, id));
        if ((id % 5) == 0)
            EXPECT_EQ_INT(0, mdb_base_sync(base));
    }
    mdb_base_close(base);
    EXPECT_EQ_INT(0, put_file(io, "db/tmp/half", "half a file"));
    EXPECT_EQ_INT(0, put_file(io, "db/catalog/00000002-0.cat", "another catalog"));
    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "db/data/20261231"));
    EXPECT_EQ_INT(0, put_file(io, "db/data/20261231/L0-00000001-00000001-0000.dat", "data"));

    /* A MANIFEST that is damaged, one of another version and none: the
     * directory has data */
    mdb_io_t *copy = mdb_io_mem_clone(io);
    OK(copy != NULL);
    EXPECT_EQ_INT(0, flip_file(copy, "db/MANIFEST", 20));
    EXPECT_EQ_INT(EBADMSG, mdb_base_open(copy, "db", NOW, NULL, NULL, NULL, &base, &open));
    OK(base == NULL);
    EXPECT_EQ_INT(0, put_file(copy, "db/MANIFEST", "ncmdb 2\n"));
    EXPECT_EQ_INT(ENOTSUP, mdb_base_open(copy, "db", NOW, NULL, NULL, NULL, &base, &open));
    EXPECT_EQ_INT(0, mdb_io_unlink(copy, "db/MANIFEST"));
    EXPECT_EQ_INT(ENOTEMPTY, mdb_base_open(copy, "db", NOW, NULL, NULL, NULL, &base, &open));
    EXPECT_EQ_STR("LOCK catalog/ corrupt/ data/ tmp/ wal/", names(copy, "db"));
    EXPECT_EQ_STR("half", names(copy, "db/tmp"));
    EXPECT_EQ_STR("00000001-0.cat 00000001-1.cat 00000002-0.cat", names(copy, "db/catalog"));
    EXPECT_EQ_STR("20261231/", names(copy, "db/data"));
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(copy));
    mdb_io_mem_free(copy);

    /* the same with a segment of the WAL */
    copy = mdb_io_mem_clone(io);
    OK(copy != NULL);
    EXPECT_EQ_INT(0, mdb_io_unlink(copy, "db/data/20261231/L0-00000001-00000001-0000.dat"));
    EXPECT_EQ_INT(0, mdb_io_rmdir(copy, "db/data/20261231"));
    EXPECT_EQ_INT(0, mdb_io_unlink(copy, "db/catalog/00000001-0.cat"));
    EXPECT_EQ_INT(0, mdb_io_unlink(copy, "db/catalog/00000001-1.cat"));
    EXPECT_EQ_INT(0, mdb_io_unlink(copy, "db/catalog/00000002-0.cat"));
    EXPECT_EQ_INT(0, mdb_io_unlink(copy, "db/tmp/half"));
    EXPECT_EQ_INT(0, put_file(copy, "db/wal/00000001.wal",
                              "a segment that has more bytes than the ones of its header"));
    EXPECT_EQ_INT(0, mdb_io_unlink(copy, "db/MANIFEST"));
    EXPECT_EQ_INT(ENOTEMPTY, mdb_base_open(copy, "db", NOW, NULL, NULL, NULL, &base, &open));
    EXPECT_EQ_STR("00000001.wal", names(copy, "db/wal"));
    /* and with another segment */
    EXPECT_EQ_INT(0, mdb_io_rename(copy, "db/wal/00000001.wal", "db/wal/00000002.wal"));
    EXPECT_EQ_INT(ENOTEMPTY, mdb_base_open(copy, "db", NOW, NULL, NULL, NULL, &base, &open));
    /* The first segment with its header, or with less: the database was
     * being created, and it is created again */
    EXPECT_EQ_INT(0, mdb_io_unlink(copy, "db/wal/00000002.wal"));
    EXPECT_EQ_INT(0, put_file(copy, "db/wal/00000001.wal", "a segment"));
    EXPECT_EQ_INT(0, mdb_base_open(copy, "db", NOW, NULL, NULL, NULL, &base, &open));
    OK(open.created);
    EXPECT_EQ_STR("00000001.wal", names(copy, "db/wal"));
    EXPECT_EQ_INT(0, mdb_wal_segment_check(copy, "db", mdb_base_uuid(base), 1));
    EXPECT_EQ_STR("db", mdb_base_path(base));
    mdb_base_close(base);
    base = NULL;
    mdb_io_mem_free(copy);

    /* The segment of the WAL that the MANIFEST has is not there, or it is
     * the one of another database: nothing is deleted */
    copy = mdb_io_mem_clone(io);
    OK(copy != NULL);
    EXPECT_EQ_INT(0, mdb_io_rename(copy, "db/wal/00000001.wal", "db/wal/00000002.wal"));
    EXPECT_EQ_INT(ESTALE, mdb_base_open(copy, "db", NOW, NULL, NULL, NULL, &base, &open));
    OK(base == NULL);
    EXPECT_EQ_STR("00000002.wal", names(copy, "db/wal"));
    EXPECT_EQ_STR("half", names(copy, "db/tmp"));
    EXPECT_EQ_STR("00000001-0.cat 00000001-1.cat 00000002-0.cat", names(copy, "db/catalog"));
    /* A directory whose files have their numbers in decimal, as they were
     * written before they were hexadecimal, is not opened either, and it
     * is left as it is */
    EXPECT_EQ_INT(0, mdb_io_rename(copy, "db/wal/00000002.wal", "db/wal/0000000001.wal"));
    EXPECT_EQ_INT(ESTALE, mdb_base_open(copy, "db", NOW, NULL, NULL, NULL, &base, &open));
    OK(base == NULL);
    EXPECT_EQ_STR("0000000001.wal", names(copy, "db/wal"));
    EXPECT_EQ_STR("half", names(copy, "db/tmp"));
    EXPECT_EQ_STR("00000001-0.cat 00000001-1.cat 00000002-0.cat", names(copy, "db/catalog"));

    EXPECT_EQ_INT(0, mdb_io_rename(copy, "db/wal/0000000001.wal", "db/wal/00000001.wal"));
    EXPECT_EQ_INT(0, flip_file(copy, "db/wal/00000001.wal", 20));
    EXPECT_EQ_INT(ESTALE, mdb_base_open(copy, "db", NOW, NULL, NULL, NULL, &base, &open));
    EXPECT_EQ_STR("half", names(copy, "db/tmp"));
    EXPECT_EQ_INT(0, flip_file(copy, "db/wal/00000001.wal", 20));
    EXPECT_EQ_INT(0, mdb_base_open(copy, "db", NOW, NULL, NULL, NULL, &base, &open));
    EXPECT_EQ_STR("", names(copy, "db/tmp"));
    mdb_base_close(base);
    base = NULL;
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(copy));
    mdb_io_mem_free(copy);

    /* Both copies of the catalog without their header, and no catalog */
    copy = mdb_io_mem_clone(io);
    OK(copy != NULL);
    EXPECT_EQ_INT(0, flip_file(copy, "db/catalog/00000001-0.cat", 2));
    EXPECT_EQ_INT(0, flip_file(copy, "db/catalog/00000001-1.cat", 18));
    EXPECT_EQ_INT(EBADMSG, mdb_base_open(copy, "db", NOW, NULL, NULL, NULL, &base, &open));
    EXPECT_EQ_INT(0, mdb_io_unlink(copy, "db/catalog/00000001-0.cat"));
    EXPECT_EQ_INT(0, mdb_io_unlink(copy, "db/catalog/00000001-1.cat"));
    EXPECT_EQ_INT(EBADMSG, mdb_base_open(copy, "db", NOW, NULL, NULL, NULL, &base, &open));
    EXPECT_EQ_STR("LOCK MANIFEST catalog/ corrupt/ data/ tmp/ wal/", names(copy, "db"));
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(copy));
    mdb_io_mem_free(copy);

    /* A copy of the catalog that is damaged: the database is opened, and
     * its catalog has to be written again */
    copy = mdb_io_mem_clone(io);
    OK(copy != NULL);
    EXPECT_EQ_INT(0, flip_file(copy, "db/catalog/00000001-0.cat", 70));
    memset(&loaded, 0, sizeof(loaded));
    EXPECT_EQ_INT(0, mdb_base_open(copy, "db", NOW, NULL, &loader, &loaded, &base, &open));
    EXPECT_EQ_INT(20, loaded.num);
    EXPECT_EQ_INT(0, loaded.wrong);
    OK(open.catalog.rewrite);
    EXPECT_EQ_UINT64(1, open.catalog.repaired);
    EXPECT_EQ_UINT64(0, open.catalog.lost);
    /* it is not written until then */
    EXPECT_EQ_INT(EIO, add_series(mdb_base_catalog(base), 21));
    EXPECT_EQ_INT(EIO, mdb_base_sync(base));
    EXPECT_EQ_INT(EIO, mdb_base_reserve(base, limit, &limit));

    mdb_catalog_t *new_catalog = NULL;
    EXPECT_EQ_INT(0, mdb_base_rewrite_begin(base, &new_catalog));
    EXPECT_EQ_UINT64(2, mdb_catalog_number(new_catalog));
    EXPECT_EQ_INT(0, mdb_catalog_add_metric(new_catalog, 1, "metric"));
    for (uint64_t id = 1; id <= 20; id++)
        EXPECT_EQ_INT(0, add_series(new_catalog, id));
    EXPECT_EQ_INT(0, mdb_base_rewrite_end(base, new_catalog, true));
    OK(mdb_base_catalog(base) == new_catalog);
    EXPECT_EQ_STR("00000002-0.cat 00000002-1.cat", names(copy, "db/catalog"));
    EXPECT_EQ_INT(0, add_series(mdb_base_catalog(base), 21));
    EXPECT_EQ_INT(0, mdb_base_sync(base));
    mdb_base_close(base);

    memset(&loaded, 0, sizeof(loaded));
    EXPECT_EQ_INT(0, mdb_base_open(copy, "db", NOW, NULL, &loader, &loaded, &base, &open));
    EXPECT_EQ_INT(21, loaded.num);
    EXPECT_EQ_INT(0, loaded.wrong);
    OK(!open.catalog.rewrite);
    mdb_manifest_t manifest = {0};
    EXPECT_EQ_INT(0, mdb_base_manifest(base, &manifest));
    EXPECT_EQ_UINT64(2, manifest.catalog);
    mdb_manifest_reset(&manifest);
    mdb_base_close(base);
    mdb_io_mem_free(copy);

    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    return 0;
}

/* The catalog is written again */
DEF_TEST(rewrite)
{
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);

    mdb_base_t *base = NULL;
    mdb_base_open_t open;
    loaded_t loaded;
    mdb_manifest_t manifest = {0};
    uint64_t limit = 0;

    EXPECT_EQ_INT(0, mdb_base_open(io, "db", NOW, test_uuid, NULL, NULL, &base, &open));
    EXPECT_EQ_INT(0, mdb_base_reserve(base, 1, &limit));
    mdb_catalog_t *catalog = mdb_base_catalog(base);
    EXPECT_EQ_INT(0, mdb_catalog_add_metric(catalog, 1, "metric"));
    for (uint64_t id = 1; id <= 10; id++)
        EXPECT_EQ_INT(0, add_series(catalog, id));
    EXPECT_EQ_INT(0, mdb_catalog_add_removal(catalog, 4));
    EXPECT_EQ_INT(0, mdb_base_sync(base));
    EXPECT_EQ_INT(EINVAL, mdb_base_rewrite_begin(NULL, &catalog));
    EXPECT_EQ_INT(EINVAL, mdb_base_rewrite_begin(base, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_base_rewrite_end(base, NULL, true));

    /* One that is not finished: the database has the one that it had */
    mdb_catalog_t *new_catalog = NULL;
    EXPECT_EQ_INT(0, mdb_base_rewrite_begin(base, &new_catalog));
    EXPECT_EQ_UINT64(2, mdb_catalog_number(new_catalog));
    EXPECT_EQ_INT(0, mdb_catalog_add_metric(new_catalog, 1, "metric"));
    EXPECT_EQ_INT(0, mdb_base_rewrite_end(base, new_catalog, false));
    OK(mdb_base_catalog(base) == catalog);
    EXPECT_EQ_STR("00000001-0.cat 00000001-1.cat", names(io, "db/catalog"));
    EXPECT_EQ_INT(0, mdb_io_mem_pending(io));

    /* The new one, without the series that was removed: its number is not
     * the one of the one that was not finished */
    EXPECT_EQ_INT(0, mdb_base_rewrite_begin(base, &new_catalog));
    EXPECT_EQ_UINT64(3, mdb_catalog_number(new_catalog));
    EXPECT_EQ_STR("00000001-0.cat 00000001-1.cat 00000003-0.cat 00000003-1.cat",
                  names(io, "db/catalog"));
    EXPECT_EQ_INT(0, mdb_catalog_add_metric(new_catalog, 1, "metric"));
    for (uint64_t id = 1; id <= 10; id++) {
        if (id != 4)
            EXPECT_EQ_INT(0, add_series(new_catalog, id));
    }
    EXPECT_EQ_INT(0, mdb_base_rewrite_end(base, new_catalog, true));
    OK(mdb_base_catalog(base) == new_catalog);
    EXPECT_EQ_STR("00000003-0.cat 00000003-1.cat", names(io, "db/catalog"));
    EXPECT_EQ_INT(0, mdb_io_mem_pending(io));
    EXPECT_EQ_INT(0, mdb_base_manifest(base, &manifest));
    EXPECT_EQ_UINT64(3, manifest.catalog);
    EXPECT_EQ_UINT64(limit, manifest.id_reserve);
    mdb_manifest_reset(&manifest);

    EXPECT_EQ_INT(0, add_series(mdb_base_catalog(base), 11));
    EXPECT_EQ_INT(0, mdb_base_sync(base));
    mdb_base_close(base);

    memset(&loaded, 0, sizeof(loaded));
    EXPECT_EQ_INT(0, mdb_base_open(io, "db", NOW, NULL, &loader, &loaded, &base, &open));
    EXPECT_EQ_INT(10, loaded.num);
    EXPECT_EQ_INT(0, loaded.wrong);
    OK(!loaded.series[4]);
    OK(loaded.series[11]);

    /* The MANIFEST of the new one cannot be written: the database has the
     * old one, and the new one is not deleted, because the disk can have
     * that MANIFEST. The next one has another number. */
    EXPECT_EQ_INT(0, mdb_base_rewrite_begin(base, &new_catalog));
    EXPECT_EQ_UINT64(4, mdb_catalog_number(new_catalog));
    EXPECT_EQ_INT(0, mdb_catalog_add_metric(new_catalog, 1, "metric"));
    EXPECT_EQ_INT(0, add_series(new_catalog, 1));
    /* its two copies are synchronized, and then the MANIFEST is renamed */
    mdb_io_mem_fault(io, 2 + 2 + 5, MDB_IO_MEM_FAULT_ERROR, EIO, false);
    EXPECT_EQ_INT(EIO, mdb_base_rewrite_end(base, new_catalog, true));
    OK(mdb_io_mem_fault_fired(io));
    mdb_io_mem_fault(io, 0, MDB_IO_MEM_FAULT_ERROR, 0, false);
    EXPECT_EQ_UINT64(3, mdb_catalog_number(mdb_base_catalog(base)));
    EXPECT_EQ_STR("00000003-0.cat 00000003-1.cat 00000004-0.cat 00000004-1.cat",
                  names(io, "db/catalog"));
    EXPECT_EQ_INT(0, add_series(mdb_base_catalog(base), 12));
    EXPECT_EQ_INT(0, mdb_base_sync(base));
    EXPECT_EQ_INT(0, mdb_base_rewrite_begin(base, &new_catalog));
    EXPECT_EQ_UINT64(5, mdb_catalog_number(new_catalog));
    EXPECT_EQ_INT(0, mdb_base_rewrite_end(base, new_catalog, false));
    mdb_base_close(base);

    /* the start deletes the one that is not in the MANIFEST */
    memset(&loaded, 0, sizeof(loaded));
    EXPECT_EQ_INT(0, mdb_base_open(io, "db", NOW, NULL, &loader, &loaded, &base, &open));
    EXPECT_EQ_INT(11, loaded.num);
    EXPECT_EQ_UINT64(2, open.removed);
    EXPECT_EQ_STR("00000003-0.cat 00000003-1.cat", names(io, "db/catalog"));
    mdb_base_close(base);

    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_io_mem_free(io);

    return 0;
}

/* What is done with a database, with the power cut after every operation */
typedef struct {
    bool given[MAX_SERIES];   /* series that were added to the catalog */
    bool durable[MAX_SERIES]; /* series that have to be there */
    bool removed[MAX_SERIES]; /* series that cannot be there */
    uint64_t max_id;          /* the last ID that was given */
    uint64_t limit;           /* the last reserve that was returned */
    bool random;
    size_t cuts;
    size_t states;
    size_t failed;  /* the database is not opened, or its catalog is damaged */
    size_t lost;    /* a series that was durable is not there */
    size_t wrong;   /* a series that was never added, or that was removed */
    size_t reused;  /* an ID that was given can be given again */
    size_t partial; /* states that were not looked at: too many */
    char first[200];
} power_t;

static void power_look(power_t *power, mdb_io_t *after, const mdb_io_mem_op_t *op)
{
    mdb_base_t *base = NULL;
    mdb_base_open_t open = {0};
    loaded_t loaded = {0};
    const char *what = NULL;

    power->states++;

    int status = mdb_base_open(after, "db", NOW + 5000, test_uuid, &loader, &loaded, &base,
                               &open);
    if ((status != 0) || open.catalog.rewrite || (open.catalog.lost != 0) ||
        (loaded.wrong != 0)) {
        power->failed++;
        what = "the database is not opened";
    } else {
        for (size_t id = 1; id < MAX_SERIES; id++) {
            if (power->durable[id] && !loaded.series[id]) {
                power->lost++;
                what = "a series is lost";
            }
            if (loaded.series[id] && (!power->given[id] || power->removed[id])) {
                power->wrong++;
                what = "a series that should not be there";
            }
        }

        /* the first ID that can be given is after all the ones that were */
        /* and a reserve that was returned is the one of the database, or
         * one after it */
        uint64_t limit = 0;
        if ((mdb_base_id_limit(base) <= power->max_id) ||
            (mdb_base_id_limit(base) < power->limit) ||
            (mdb_base_reserve(base, mdb_base_id_limit(base), &limit) != 0)) {
            power->reused++;
            what = "an ID can be given again";
        }
    }
    mdb_base_close(base);

    if ((what != NULL) && (power->first[0] == '\0'))
        snprintf(power->first, sizeof(power->first), "%s after %s of %s (status %d)", what,
                 op != NULL ? mdb_io_mem_kind_name(op->kind) : "the end",
                 op != NULL ? op->path : "all", status);
}

static void power_cut(power_t *power, mdb_io_t *io, const mdb_io_mem_op_t *op)
{
    power->cuts++;

    if (!power->random) {
        mdb_io_mem_enum_t all = {0};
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
        } while (mdb_io_mem_enum_next(&all) && (++states < SWEEP_NUM(400, 6)));

        if (all.overflow || (states >= SWEEP_NUM(400, 6)))
            power->partial++;
        else
            return;
    }

    /* all is lost, and what the generator says */
    for (int n = 0; n < SWEEP_NUM(12, 2); n++) {
        mdb_io_t *after = mdb_io_mem_clone(io);
        if ((after == NULL) ||
            (mdb_io_mem_crash(after, n == 0 ? NULL : mdb_io_mem_choose_random, &rnd_state) != 0)) {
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

/* Add the series from first to last to the catalog of the database: every
 * one has the next ID, that is reserved before. */
static int steps_add(mdb_base_t *base, power_t *power, uint64_t first, uint64_t last)
{
    for (uint64_t id = first; id <= last; id++) {
        power->given[id] = true;
        power->max_id = id;

        int status = add_series(mdb_base_catalog(base), id);
        if (status != 0)
            return status;
    }

    return 0;
}

static void steps_durable(power_t *power)
{
    for (size_t id = 0; id < MAX_SERIES; id++)
        power->durable[id] = power->given[id] && !power->removed[id];
}

/* Create a database, add series to it, write its catalog again without
 * some of them, close it and open it again. The IDs are the ones of a
 * database with a reserve of 65536: here the reserve only says when the
 * MANIFEST is written. */
static int steps(mdb_io_t *io, power_t *power)
{
    mdb_base_t *base = NULL;
    uint64_t limit = 0;

    int status = mdb_base_open(io, "db", NOW, test_uuid, NULL, NULL, &base, NULL);
    if (status != 0)
        return status;

    /* the IDs are reserved before they are given */
    status = mdb_base_reserve(base, 1, &limit);
    if (status == 0)
        power->limit = limit;
    if (status == 0)
        status = mdb_catalog_add_metric(mdb_base_catalog(base), 1, "metric");
    if (status == 0)
        status = steps_add(base, power, 1, 5);
    if (status == 0)
        status = mdb_base_sync(base);
    if (status == 0)
        steps_durable(power);

    if (status == 0)
        status = steps_add(base, power, 6, 10);
    if (status == 0)
        status = mdb_catalog_write(mdb_base_catalog(base));
    if (status == 0)
        status = steps_add(base, power, 11, 12);
    /* a new reserve: the series before it are durable */
    if (status == 0)
        status = mdb_base_reserve(base, 13, &limit);
    if (status == 0) {
        power->limit = limit;
        steps_durable(power);
    }

    /* The catalog again, without three series */
    mdb_catalog_t *catalog = NULL;
    if (status == 0)
        status = mdb_base_rewrite_begin(base, &catalog);
    if (status == 0) {
        status = mdb_catalog_add_metric(catalog, 1, "metric");
        for (uint64_t id = 1; (status == 0) && (id <= 12); id++) {
            if ((id != 3) && (id != 7) && (id != 12))
                status = add_series(catalog, id);
        }

        /* until the new one is the one of the database they can be there */
        power->durable[3] = false;
        power->durable[7] = false;
        power->durable[12] = false;
        int end_status = mdb_base_rewrite_end(base, catalog, status == 0);
        if (status == 0)
            status = end_status;
        if (status == 0) {
            power->removed[3] = true;
            power->removed[7] = true;
            power->removed[12] = true;
        }
    }

    if (status == 0)
        status = steps_add(base, power, 13, 15);
    if (status == 0)
        status = mdb_base_sync(base);
    if (status == 0)
        steps_durable(power);

    /* what is not synchronized when it is closed */
    if (status == 0)
        status = steps_add(base, power, 16, 17);
    if (status == 0)
        status = mdb_catalog_write(mdb_base_catalog(base));
    mdb_base_close(base);
    if (status != 0)
        return status;

    /* It is opened again: more series, and a removal */
    status = mdb_base_open(io, "db", NOW + 1000, NULL, NULL, NULL, &base, NULL);
    if (status != 0)
        return status;

    status = mdb_base_reserve(base, mdb_base_id_limit(base), &limit);
    if (status == 0) {
        power->limit = limit;
        steps_durable(power);
    }
    if (status == 0)
        status = steps_add(base, power, 18, 20);
    if (status == 0) {
        power->durable[2] = false;
        status = mdb_catalog_add_removal(mdb_base_catalog(base), 2);
    }
    if (status == 0)
        status = mdb_base_sync(base);
    if (status == 0) {
        power->removed[2] = true;
        steps_durable(power);
    }
    mdb_base_close(base);

    return status;
}

static int power_run(power_t *power, bool random, uint64_t skip)
{
    memset(power, 0, sizeof(*power));
    power->random = random;

    mdb_io_t *io = mdb_io_mem_new();
    if (io == NULL)
        return -1;

    if (skip > 0)
        mdb_io_mem_fault(io, skip, MDB_IO_MEM_FAULT_SKIP, 0, false);
    mdb_io_mem_hook(io, power_hook, power);
    int status = steps(io, power);
    int ops = (int)mdb_io_mem_ops(io);
    mdb_io_mem_hook(io, NULL, NULL);

    if (status == 0)
        power_cut(power, io, NULL);

    mdb_io_mem_free(io);

    return status == 0 ? ops : -1;
}

typedef struct {
    size_t num;
    uint64_t numbers[128];
    char names[128][96];
} syncs_t;

static void syncs_hook(void *ctx, __attribute__((unused)) mdb_io_t *io, const mdb_io_mem_op_t *op)
{
    syncs_t *syncs = ctx;


    if (((op->kind != MDB_IO_MEM_SYNC) && (op->kind != MDB_IO_MEM_SYNC_DIR)) ||
        (syncs->num >= 128))
        return;

    snprintf(syncs->names[syncs->num], sizeof(syncs->names[0]), "%s of %s",
             mdb_io_mem_kind_name(op->kind), op->path);
    syncs->numbers[syncs->num++] = op->number;
}

/* The power is cut after every operation: the database is opened, with the
 * series that were durable and their IDs, without the ones that were
 * removed, and no ID that was given is given again */
DEF_TEST(power)
{
    static power_t power;

    int ops = power_run(&power, false, 0);
    printf("%d operations, the power cut after %zu: %zu states, %zu cuts with only some of "
           "them. %s\n", ops, power.cuts, power.states, power.partial, power.first);
    OK(ops > 80);
    OK(power.states > SWEEP_NUM(500, 100));
    EXPECT_EQ_INT(0, power.failed);
    EXPECT_EQ_INT(0, power.lost);
    EXPECT_EQ_INT(0, power.wrong);
    EXPECT_EQ_INT(0, power.reused);

    rnd_state = 0xbe5466cf34e90c6cULL;
    ops = power_run(&power, true, 0);
    printf("at random: %zu states. %s\n", power.states, power.first);
    OK(ops > 80);
    EXPECT_EQ_INT(0, power.failed);
    EXPECT_EQ_INT(0, power.lost);
    EXPECT_EQ_INT(0, power.wrong);
    EXPECT_EQ_INT(0, power.reused);

    /* The synchronizations, of the files and of the directories: without
     * most of them something is lost, an ID can be given again or the
     * database is not opened. The other ones are not needed when the power
     * is cut:
     * - the ones of a catalog that has nothing new, and of the header of a
     *   new one, that is synchronized again before a MANIFEST has it;
     * - the directory of the first MANIFEST: a database that is lost before
     *   it has anything is created again;
     * - the directory of a MANIFEST that only has a new size of the
     *   catalog: what is after the size of the old one is read while it is
     *   valid. That size is to know what is damage and what was not
     *   written;
     * - the directory of the catalogs after the old one is deleted: the
     *   start deletes it again. */
    static syncs_t syncs;
    static power_t count;
    memset(&syncs, 0, sizeof(syncs));
    memset(&count, 0, sizeof(count));
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    mdb_io_mem_hook(io, syncs_hook, &syncs);
    EXPECT_EQ_INT(0, steps(io, &count));
    mdb_io_mem_free(io);

    size_t seen = 0;
    size_t unseen = 0;
    for (size_t i = 0; i < syncs.num; i++) {
        ops = power_run(&power, false, syncs.numbers[i]);
        OK1(ops > 0, "power_run");
        if ((power.failed > 0) || (power.lost > 0) || (power.wrong > 0) || (power.reused > 0)) {
            seen++;
        } else {
            unseen++;
            printf("without the %s (operation %" PRIu64 ") nothing is seen\n", syncs.names[i],
                   syncs.numbers[i]);
        }
    }
    printf("%zu synchronizations: without %zu of them something is wrong, and without %zu "
           "nothing is seen\n", syncs.num, seen, unseen);
    EXPECT_EQ_INT(41, syncs.num);
    EXPECT_EQ_INT(32, seen);

    return 0;
}

/* Every operation fails, one by one: the error is returned, and the
 * database is opened after it with what was durable */
DEF_TEST(faults)
{
    static power_t count;
    memset(&count, 0, sizeof(count));
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    EXPECT_EQ_INT(0, steps(io, &count));
    uint64_t ops = mdb_io_mem_ops(io);
    mdb_io_mem_free(io);
    printf("%" PRIu64 " operations\n", ops);

    int fails = 0;
    size_t returned = 0;
    for (int fault = 0; fault < 2; fault++) {
        for (uint64_t n = 1; n <= ops; n++) {
            static power_t power;
            memset(&power, 0, sizeof(power));

            io = mdb_io_mem_new();
            OK1(io != NULL, "mdb_io_mem_new");
            mdb_io_mem_fault(io, n, fault == 0 ? MDB_IO_MEM_FAULT_ERROR : MDB_IO_MEM_FAULT_SHORT,
                             fault == 0 ? EIO : ENOSPC, false);
            int status = steps(io, &power);
            mdb_io_mem_fault(io, 0, MDB_IO_MEM_FAULT_ERROR, 0, false);

            /* The error, but for the files that are deleted after their
             * time: they are deleted when the database is opened. A copy of
             * the catalog that cannot be read is a copy with damage: the
             * catalog is read from the other one and is not written, EIO,
             * until it is written again. */
            if ((status == (fault == 0 ? EIO : ENOSPC)) || (status == EIO)) {
                returned++;
            } else if (status != 0) {
                printf("fault %d at the operation %" PRIu64 ": the steps return %d\n", fault, n,
                       status);
                fails++;
            }

            if (mdb_io_mem_open_files(io) != 0)
                fails++;

            /* as it is, and with the power cut */
            for (int cut = 0; cut < 2; cut++) {
                if ((cut == 1) && (mdb_io_mem_crash(io, NULL, NULL) != 0))
                    fails++;

                power.states = 0;
                power.first[0] = '\0';
                mdb_io_t *copy = mdb_io_mem_clone(io);
                OK1(copy != NULL, "mdb_io_mem_clone");
                power_look(&power, copy, NULL);
                mdb_io_mem_free(copy);
                if ((power.failed > 0) || (power.lost > 0) || (power.wrong > 0) ||
                    (power.reused > 0)) {
                    printf("fault %d at the operation %" PRIu64 ": %s\n", fault, n, power.first);
                    fails++;
                    break;
                }
            }

            mdb_io_mem_free(io);
        }
    }
    printf("%zu of %" PRIu64 " faults return their error\n", returned, 2 * ops);
    EXPECT_EQ_INT(0, fails);
    OK(returned > ops);

    return 0;
}

/* The files of the system */
DEF_TEST(posix)
{
    char dir[] = "base_test.XXXXXX";
    OK(mkdtemp(dir) != NULL);

    char path[64];
    snprintf(path, sizeof(path), "%s/db", dir);

    mdb_io_t *io = mdb_io_posix();
    mdb_base_t *base = NULL;
    mdb_base_t *other = NULL;
    mdb_base_open_t open = {0};
    loaded_t loaded = {0};
    uint64_t limit = 0;

    int status = mdb_base_open(io, path, NOW, NULL, NULL, NULL, &base, &open);
    bool created = open.created;
    /* the lock is of the open file: also for this process */
    int other_status = status == 0 ? mdb_base_open(io, path, NOW, NULL, NULL, NULL, &other, NULL)
                                   : 0;
    if (status == 0)
        status = mdb_base_reserve(base, 1, &limit);
    if (status == 0)
        status = mdb_catalog_add_metric(mdb_base_catalog(base), 1, "metric");
    for (uint64_t id = 1; (status == 0) && (id <= 30); id++)
        status = add_series(mdb_base_catalog(base), id);
    if (status == 0)
        status = mdb_base_sync(base);
    mdb_base_close(base);
    base = NULL;

    if (status == 0)
        status = mdb_base_open(io, path, NOW, NULL, &loader, &loaded, &base, &open);
    uint64_t new_limit = mdb_base_id_limit(base);
    mdb_base_close(base);

    /* what the test left */
    static const char *const files[] = {"catalog/00000001-0.cat", "catalog/00000001-1.cat",
                                        "wal/00000001.wal", "MANIFEST", "LOCK"};
    static const char *const dirs[] = {"catalog", "wal", "data", "tmp", "corrupt"};
    char name[128];
    for (size_t i = 0; i < (sizeof(files) / sizeof(files[0])); i++) {
        snprintf(name, sizeof(name), "%s/%s", path, files[i]);
        mdb_io_unlink(io, name);
    }
    for (size_t i = 0; i < (sizeof(dirs) / sizeof(dirs[0])); i++) {
        snprintf(name, sizeof(name), "%s/%s", path, dirs[i]);
        mdb_io_rmdir(io, name);
    }
    EXPECT_EQ_INT(0, mdb_io_rmdir(io, path));
    EXPECT_EQ_INT(0, mdb_io_rmdir(io, dir));

    EXPECT_EQ_INT(0, status);
    OK(created);
    OK(!open.created);
#ifdef HAVE_FLOCK
    EXPECT_EQ_INT(EWOULDBLOCK, other_status);
#else
    mdb_base_close(other);
    (void)other_status;
#endif
    EXPECT_EQ_INT(30, loaded.num);
    EXPECT_EQ_INT(0, loaded.wrong);
    EXPECT_EQ_UINT64(1 + MDB_BASE_ID_RESERVE, limit);
    EXPECT_EQ_UINT64(limit, new_limit);

    return 0;
}

/* A database in a directory of the system, with some series, and a byte of
 * a file changed: they are what the test of the tool reads. */
static int write_base(const char *path)
{
    mdb_base_t *base = NULL;
    uint64_t limit = 0;

    int status = mdb_base_open(mdb_io_posix(), path, NOW, test_uuid, NULL, NULL, &base, NULL);
    if (status != 0)
        return status;

    status = mdb_base_reserve(base, 1, &limit);
    if (status == 0)
        status = mdb_catalog_add_metric(mdb_base_catalog(base), 1, "metric");
    for (uint64_t id = 1; (status == 0) && (id <= 5); id++)
        status = add_series(mdb_base_catalog(base), id);
    if (status == 0)
        status = mdb_catalog_add_removal(mdb_base_catalog(base), 2);
    if (status == 0)
        status = mdb_catalog_add_family(mdb_base_catalog(base), "metric", 1, "bytes", "A metric.");
    if (status == 0)
        status = mdb_base_sync(base);

    /* and in its WAL: a series and two points */
    mdb_wal_t *wal = NULL;
    if (status == 0)
        status = mdb_wal_open(mdb_io_posix(), path, test_uuid, 1, 0, &wal);
    if (status == 0) {
        mdb_catalog_label_t labels[] = {{"series", "1"}};
        status = mdb_wal_append_series(wal, 1, 1, "metric", NOW + 1, labels, 1, NULL);
    }
    if (status == 0) {
        uint64_t ids[] = {1, 3};
        uint64_t times[] = {NOW + 1000, NOW + 1000};
        uint8_t types[] = {2, 2};
        uint64_t intervals[] = {10000, 10000};
        uint64_t values[] = {7, 9};
        status = mdb_wal_append_points(wal, 2, ids, times, types, intervals, values, NULL);
    }
    if (status == 0)
        status = mdb_wal_sync(wal, NULL);
    mdb_wal_close(wal);

    mdb_base_close(base);

    return status;
}

int main(int argc, char **argv)
{
    if ((argc == 3) && (strcmp(argv[1], "--base") == 0))
        return write_base(argv[2]) == 0 ? 0 : 1;

    if ((argc == 4) && (strcmp(argv[1], "--damage") == 0))
        return flip_file(mdb_io_posix(), argv[2], strtoull(argv[3], NULL, 10)) == 0 ? 0 : 1;

    RUN_TEST(open);
    RUN_TEST(refused);
    RUN_TEST(rewrite);
    RUN_TEST(power);
    RUN_TEST(faults);
    RUN_TEST(posix);

    END_TEST;
}
