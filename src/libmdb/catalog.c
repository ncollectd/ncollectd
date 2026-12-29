// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/common.h"
#include "libmdb/catalog.h"
#include "libmdb/crc32c.h"
#include "libmdb/le.h"
#include "libmdb/varint.h"
#include "libcompress/lz4.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* The format is in catalog.h. */

static const uint8_t cat_magic[8] = {'N', 'C', 'M', 'D', 'B', 'C', 'T', '1'};
static const uint8_t cat_block_magic[4] = {'N', 'C', 'B', 'K'};

enum {
    CAT_HDR_VERSION = 8,
    CAT_HDR_CRC = 12,
    CAT_HDR_UUID = 16,
    CAT_HDR_NUMBER = 32,
};

enum {
    CAT_BLK_FLAGS = 4,
    CAT_BLK_SIZE = 8,
    CAT_BLK_STORED = 12,
    CAT_BLK_CRC = 16,
    CAT_BLK_HEADER = 20,
};

#define CAT_FLAG_LZ4 0x01

enum {
    CAT_RECORD_METRIC = 1,
    CAT_RECORD_SERIES = 2,
    CAT_RECORD_REMOVAL = 3,
    CAT_RECORD_FAMILY = 4,
    CAT_RECORD_STATES = 5,
};

/* The records that are kept in memory before they are written in a block,
 * and the biggest block: one that has that size and a record more */
#define CAT_BLOCK_RECORDS (64 * 1024)
#define CAT_BLOCK_MAX (CAT_BLOCK_RECORDS + CATALOG_RECORD_MAX)

/* What is read at once to look for a block */
#define CAT_SCAN_SIZE (64 * 1024)

typedef struct {
    mdb_io_file_t *file;
    uint64_t size;
    bool usable; /* it has its header, and no block that is not valid */
} cat_copy_t;

struct catalog_s {
    mdb_io_t *io;
    char *dir;
    uint8_t uuid[CATALOG_UUID_SIZE];
    uint64_t number;
    pthread_mutex_t lock;
    cat_copy_t copies[CATALOG_COPIES];
    uint64_t size; /* bytes of both copies: where the next block is written */
    bool failed;   /* it is not written anymore */
    uint8_t *pending; /* the records that are not written yet */
    size_t pending_size;
    size_t pending_alloc;
    uint8_t *block; /* the block that is being written */
    size_t block_alloc;
};

/* A fuzzer does not find the CRC of what it changes: this is only set to
 * build it (see datafile.c). */
static bool cat_crc_ok(uint32_t stored, uint32_t computed)
{
#ifdef FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION
    (void)stored;
    (void)computed;
    return true;
#else
    return stored == computed;
#endif
}

/* The memory to read the blocks. */
typedef struct {
    uint8_t *stored;
    size_t stored_alloc;
    uint8_t *records;
    size_t records_alloc;
    char *strings;
    size_t strings_alloc;
    mdb_catalog_label_t *labels;
    size_t labels_alloc;
} cat_reader_t;

static void cat_reader_free(cat_reader_t *reader)
{
    free(reader->stored);
    free(reader->records);
    free(reader->strings);
    free(reader->labels);
}

/* Grow an array, that is at ptr, to have room for need items. */
static int cat_grow(void *ptr, size_t *alloc, size_t need, size_t item)
{
    if (need <= *alloc)
        return 0;

    size_t size = *alloc == 0 ? 256 : *alloc;
    while (size < need)
        size *= 2;

    void *array = NULL;
    memcpy(&array, ptr, sizeof(array));

    array = realloc(array, size * item);
    if (array == NULL)
        return ENOMEM;

    memcpy(ptr, &array, sizeof(array));
    *alloc = size;

    return 0;
}

int mdb_catalog_path(const char *dir, uint64_t number, unsigned int copy, char *buf,
                     size_t buf_size)
{
    int len = snprintf(buf, buf_size, "%s/catalog/" MDB_NAME_SEQ "-%u.cat", dir, number, copy);

    if ((len < 0) || ((size_t)len >= buf_size))
        return ENAMETOOLONG;

    return 0;
}

bool mdb_catalog_parse_name(const char *name, uint64_t *number, unsigned int *copy)
{
    uint64_t value = 0;
    size_t digits = 0;

    if (!mdb_io_name_number(name, MDB_NAME_SEQ_DIGITS, &value, &digits) ||
        (name[digits] != '-'))
        return false;

    char c = name[digits + 1];
    if (((c != '0') && (c != '1')) || (strcmp(name + digits + 2, ".cat") != 0))
        return false;

    *number = value;
    *copy = (unsigned int)(c - '0');

    return true;
}

static char *cat_copy_path(const char *dir, uint64_t number, unsigned int copy)
{
    size_t size = strlen(dir) + 64;
    char *path = malloc(size);

    if ((path != NULL) && (mdb_catalog_path(dir, number, copy, path, size) != 0)) {
        sfree(&path);
    }

    return path;
}

static char *cat_dir_path(const char *dir)
{
    size_t size = strlen(dir) + 16;
    char *path = malloc(size);

    if (path != NULL)
        snprintf(path, size, "%s/catalog", dir);

    return path;
}

static void cat_header_encode(uint8_t *header, const uint8_t *uuid, uint64_t number)
{
    memset(header, 0, CATALOG_HEADER_SIZE);
    memcpy(header, cat_magic, sizeof(cat_magic));
    mdb_le32_put(header + CAT_HDR_VERSION, CATALOG_VERSION);
    memcpy(header + CAT_HDR_UUID, uuid, CATALOG_UUID_SIZE);
    mdb_le64_put(header + CAT_HDR_NUMBER, number);
    mdb_le32_put(header + CAT_HDR_CRC,
                 mdb_crc32c(header + CAT_HDR_UUID, CATALOG_HEADER_SIZE - CAT_HDR_UUID));
}

static mdb_catalog_t *cat_alloc(mdb_io_t *io, const char *dir, const uint8_t *uuid, uint64_t number)
{
    mdb_catalog_t *cat = calloc(1, sizeof(*cat));
    if (cat == NULL)
        return NULL;

    cat->dir = strdup(dir);
    if ((cat->dir == NULL) || (pthread_mutex_init(&cat->lock, NULL) != 0)) {
        free(cat->dir);
        free(cat);
        return NULL;
    }

    cat->io = io;
    cat->number = number;
    memcpy(cat->uuid, uuid, CATALOG_UUID_SIZE);

    return cat;
}

void mdb_catalog_close(mdb_catalog_t *cat)
{
    if (cat == NULL)
        return;

    for (size_t i = 0; i < CATALOG_COPIES; i++)
        mdb_io_close(cat->copies[i].file);

    pthread_mutex_destroy(&cat->lock);
    free(cat->pending);
    free(cat->block);
    free(cat->dir);
    free(cat);
}

uint64_t mdb_catalog_number(const mdb_catalog_t *cat)
{
    return cat == NULL ? 0 : cat->number;
}

int mdb_catalog_create(mdb_io_t *io, const char *dir, const uint8_t *uuid, uint64_t number,
                       mdb_catalog_t **ret_cat)
{
    if (ret_cat == NULL)
        return EINVAL;

    *ret_cat = NULL;

    if ((io == NULL) || (dir == NULL) || (uuid == NULL) || (number == 0))
        return EINVAL;

    mdb_catalog_t *cat = cat_alloc(io, dir, uuid, number);
    if (cat == NULL)
        return ENOMEM;

    uint8_t header[CATALOG_HEADER_SIZE];
    cat_header_encode(header, uuid, number);

    int status = 0;
    for (unsigned int i = 0; (status == 0) && (i < CATALOG_COPIES); i++) {
        char *path = cat_copy_path(dir, number, i);
        if (path == NULL) {
            status = ENOMEM;
            break;
        }

        cat_copy_t *copy = &cat->copies[i];
        status = mdb_io_open(io, path, MDB_IO_WRITE | MDB_IO_CREATE | MDB_IO_TRUNC, &copy->file);
        if (status == 0)
            status = mdb_io_pwrite(copy->file, header, sizeof(header), 0);
        if (status == 0)
            status = mdb_io_sync(copy->file);
        if (status == 0) {
            copy->size = sizeof(header);
            copy->usable = true;
        }

        free(path);
    }

    if (status == 0) {
        char *cat_dir = cat_dir_path(dir);
        status = cat_dir == NULL ? ENOMEM : mdb_io_sync_dir(io, cat_dir);
        free(cat_dir);
    }

    if (status != 0) {
        mdb_catalog_close(cat);
        return status;
    }

    cat->size = sizeof(header);
    *ret_cat = cat;

    return 0;
}

int mdb_catalog_remove(mdb_io_t *io, const char *dir, uint64_t number)
{
    if ((io == NULL) || (dir == NULL))
        return EINVAL;

    int status = 0;
    for (unsigned int i = 0; i < CATALOG_COPIES; i++) {
        char *path = cat_copy_path(dir, number, i);
        if (path == NULL)
            return ENOMEM;

        int unlink_status = mdb_io_unlink(io, path);
        if ((unlink_status != 0) && (unlink_status != ENOENT) && (status == 0))
            status = unlink_status;

        free(path);
    }

    char *cat_dir = cat_dir_path(dir);
    if (cat_dir == NULL)
        return ENOMEM;

    int sync_status = mdb_io_sync_dir(io, cat_dir);
    free(cat_dir);

    return status != 0 ? status : sync_status;
}

/* Writing */

static int cat_pending_reserve(mdb_catalog_t *cat, size_t size)
{
    return cat_grow(&cat->pending, &cat->pending_alloc, cat->pending_size + size, 1);
}

static void cat_put_byte(mdb_catalog_t *cat, uint8_t byte)
{
    cat->pending[cat->pending_size++] = byte;
}

static void cat_put_uvarint(mdb_catalog_t *cat, uint64_t value)
{
    cat->pending_size += mdb_uvarint_encode(cat->pending + cat->pending_size, value);
}

static void cat_put_string(mdb_catalog_t *cat, const char *str, size_t len)
{
    cat_put_uvarint(cat, len);
    if (len > 0)
        memcpy(cat->pending + cat->pending_size, str, len);
    cat->pending_size += len;
}

/* The bytes of a string in a record: its size and its bytes. */
static size_t cat_string_size(size_t len)
{
    return mdb_uvarint_size(len) + len;
}

/* Write the records that are in memory as a block of both copies. */
static int cat_write(mdb_catalog_t *cat)
{
    if (cat->failed)
        return EIO;

    if (cat->pending_size == 0)
        return 0;

    size_t size = cat->pending_size;
    int bound = LZ4_compressBound((int)size);
    size_t max_stored = (bound > 0) && ((size_t)bound > size) ? (size_t)bound : size;

    int status = cat_grow(&cat->block, &cat->block_alloc, CAT_BLK_HEADER + max_stored, 1);
    if (status != 0)
        return status;

    uint8_t *block = cat->block;
    uint8_t *records = block + CAT_BLK_HEADER;
    size_t stored = size;
    uint8_t flags = 0;

    /* compressed only if they are less bytes */
    int compressed = bound > 0 ? LZ4_compress_default((const char *)cat->pending, (char *)records,
                                                      (int)size, bound)
                               : 0;
    if ((compressed > 0) && ((size_t)compressed < size)) {
        stored = (size_t)compressed;
        flags = CAT_FLAG_LZ4;
    } else {
        memcpy(records, cat->pending, size);
    }

    memset(block, 0, CAT_BLK_HEADER);
    memcpy(block, cat_block_magic, sizeof(cat_block_magic));
    block[CAT_BLK_FLAGS] = flags;
    mdb_le32_put(block + CAT_BLK_SIZE, (uint32_t)size);
    mdb_le32_put(block + CAT_BLK_STORED, (uint32_t)stored);
    mdb_le32_put(block + CAT_BLK_CRC,
                 mdb_crc32c_update(mdb_crc32c(block, CAT_BLK_CRC), records, stored));

    size_t total = CAT_BLK_HEADER + stored;
    for (size_t i = 0; i < CATALOG_COPIES; i++) {
        status = mdb_io_pwrite(cat->copies[i].file, block, total, cat->size);
        if (status != 0) {
            /* the copies are not the same now, or one has a part of a
             * block: nothing more is added to them */
            cat->failed = true;
            return status;
        }
        cat->copies[i].size = cat->size + total;
    }

    cat->size += total;
    cat->pending_size = 0;

    return 0;
}

/* A record was added: write them if they are enough for a block. */
static int cat_added(mdb_catalog_t *cat)
{
    if (cat->pending_size < CAT_BLOCK_RECORDS)
        return 0;

    return cat_write(cat);
}

int mdb_catalog_add_metric(mdb_catalog_t *cat, uint32_t number, const char *name)
{
    if ((cat == NULL) || (name == NULL) || (number == 0))
        return EINVAL;

    size_t len = strlen(name);
    size_t size = 1 + MDB_VARINT_MAX_SIZE + cat_string_size(len);
    if (size > CATALOG_RECORD_MAX)
        return EINVAL;

    pthread_mutex_lock(&cat->lock);

    int status = cat->failed ? EIO : cat_pending_reserve(cat, size);
    if (status == 0) {
        cat_put_byte(cat, CAT_RECORD_METRIC);
        cat_put_uvarint(cat, number);
        cat_put_string(cat, name, len);
        status = cat_added(cat);
    }

    pthread_mutex_unlock(&cat->lock);

    return status;
}

int mdb_catalog_add_series(mdb_catalog_t *cat, uint64_t id, uint32_t metric, uint64_t created,
                           const mdb_catalog_label_t *labels, size_t labels_num)
{
    if ((cat == NULL) || (id == 0) || (metric == 0) || ((labels == NULL) && (labels_num > 0)))
        return EINVAL;

    size_t size = 1 + 4 * MDB_VARINT_MAX_SIZE;
    for (size_t i = 0; i < labels_num; i++) {
        if ((labels[i].name == NULL) || (labels[i].value == NULL))
            return EINVAL;

        size += cat_string_size(strlen(labels[i].name)) + cat_string_size(strlen(labels[i].value));
        if (size > CATALOG_RECORD_MAX)
            return EINVAL;
    }

    pthread_mutex_lock(&cat->lock);

    int status = cat->failed ? EIO : cat_pending_reserve(cat, size);
    if (status == 0) {
        cat_put_byte(cat, CAT_RECORD_SERIES);
        cat_put_uvarint(cat, id);
        cat_put_uvarint(cat, metric);
        cat_put_uvarint(cat, created);
        cat_put_uvarint(cat, labels_num);
        for (size_t i = 0; i < labels_num; i++) {
            cat_put_string(cat, labels[i].name, strlen(labels[i].name));
            cat_put_string(cat, labels[i].value, strlen(labels[i].value));
        }
        status = cat_added(cat);
    }

    pthread_mutex_unlock(&cat->lock);

    return status;
}

int mdb_catalog_add_removal(mdb_catalog_t *cat, uint64_t id)
{
    if ((cat == NULL) || (id == 0))
        return EINVAL;

    pthread_mutex_lock(&cat->lock);

    int status = cat->failed ? EIO : cat_pending_reserve(cat, 1 + MDB_VARINT_MAX_SIZE);
    if (status == 0) {
        cat_put_byte(cat, CAT_RECORD_REMOVAL);
        cat_put_uvarint(cat, id);
        status = cat_added(cat);
    }

    pthread_mutex_unlock(&cat->lock);

    return status;
}

int mdb_catalog_add_states(mdb_catalog_t *cat, uint64_t id, uint32_t first, uint64_t time,
                           const char *const *names, size_t num)
{
    if ((cat == NULL) || (id == 0) || (names == NULL) || (num == 0) ||
        (first >= CATALOG_STATES_MAX) || (num > (CATALOG_STATES_MAX - first)))
        return EINVAL;

    size_t size = 1 + 4 * MDB_VARINT_MAX_SIZE;
    for (size_t i = 0; i < num; i++) {
        if (names[i] == NULL)
            return EINVAL;

        size += cat_string_size(strlen(names[i]));
        if (size > CATALOG_RECORD_MAX)
            return EINVAL;
    }

    pthread_mutex_lock(&cat->lock);

    int status = cat->failed ? EIO : cat_pending_reserve(cat, size);
    if (status == 0) {
        cat_put_byte(cat, CAT_RECORD_STATES);
        cat_put_uvarint(cat, id);
        cat_put_uvarint(cat, first);
        cat_put_uvarint(cat, time);
        cat_put_uvarint(cat, num);
        for (size_t i = 0; i < num; i++)
            cat_put_string(cat, names[i], strlen(names[i]));
        status = cat_added(cat);
    }

    pthread_mutex_unlock(&cat->lock);

    return status;
}

int mdb_catalog_add_family(mdb_catalog_t *cat, const char *name, uint8_t type, const char *unit,
                           const char *help)
{
    if ((cat == NULL) || (name == NULL))
        return EINVAL;

    size_t name_len = strlen(name);
    size_t unit_len = unit == NULL ? 0 : strlen(unit);
    size_t help_len = help == NULL ? 0 : strlen(help);
    size_t size = 2 + cat_string_size(name_len) + cat_string_size(unit_len) +
                  cat_string_size(help_len);
    if (size > CATALOG_RECORD_MAX)
        return EINVAL;

    pthread_mutex_lock(&cat->lock);

    int status = cat->failed ? EIO : cat_pending_reserve(cat, size);
    if (status == 0) {
        cat_put_byte(cat, CAT_RECORD_FAMILY);
        cat_put_string(cat, name, name_len);
        cat_put_byte(cat, type);
        cat_put_string(cat, unit, unit_len);
        cat_put_string(cat, help, help_len);
        status = cat_added(cat);
    }

    pthread_mutex_unlock(&cat->lock);

    return status;
}

int mdb_catalog_write(mdb_catalog_t *cat)
{
    if (cat == NULL)
        return EINVAL;

    pthread_mutex_lock(&cat->lock);
    int status = cat_write(cat);
    pthread_mutex_unlock(&cat->lock);

    return status;
}

bool mdb_catalog_failed(mdb_catalog_t *catalog)
{
    if (catalog == NULL)
        return true;

    pthread_mutex_lock(&catalog->lock);
    bool failed = catalog->failed;
    pthread_mutex_unlock(&catalog->lock);

    return failed;
}

int mdb_catalog_sync(mdb_catalog_t *cat, uint64_t *size)
{
    if (cat == NULL)
        return EINVAL;

    pthread_mutex_lock(&cat->lock);

    int status = cat_write(cat);
    for (size_t i = 0; (status == 0) && (i < CATALOG_COPIES); i++) {
        status = mdb_io_sync(cat->copies[i].file);
        /* a file that could not be synchronized is not written again */
        if (status != 0)
            cat->failed = true;
    }

    if ((status == 0) && (size != NULL))
        *size = cat->size;

    pthread_mutex_unlock(&cat->lock);

    return status;
}

/* Reading */

/* What is left of the records of a block. */
typedef struct {
    const uint8_t *pos;
    const uint8_t *end;
    char *strings; /* where the strings are copied, with their end */
} cat_records_t;

static bool cat_get_uvarint(cat_records_t *records, uint64_t *value)
{
    size_t size = mdb_uvarint_decode(records->pos, (size_t)(records->end - records->pos), value);
    if (size == 0)
        return false;

    records->pos += size;

    return true;
}

static bool cat_get_string(cat_records_t *records, const char **str)
{
    uint64_t len = 0;

    if (!cat_get_uvarint(records, &len) || (len > (uint64_t)(records->end - records->pos)))
        return false;

    /* a string of C: it has no byte that is 0 */
    if (memchr(records->pos, 0, (size_t)len) != NULL)
        return false;

    memcpy(records->strings, records->pos, (size_t)len);
    records->strings[len] = '\0';
    *str = records->strings;
    records->strings += len + 1;
    records->pos += len;

    return true;
}

/* Read the records of a block, and call the functions of the loader with
 * them if it is not NULL. Returns EBADMSG if they are not valid. */
static int cat_records_decode(cat_reader_t *reader, const uint8_t *data, size_t size,
                              const mdb_catalog_loader_t *loader, void *ctx, uint64_t *num)
{
    /* every string has a byte with its size at least: room for its end */
    int status = cat_grow(&reader->strings, &reader->strings_alloc, 2 * size + 1, 1);
    if (status != 0)
        return status;

    cat_records_t records = {.pos = data, .end = data + size, .strings = reader->strings};

    while (records.pos < records.end) {
        uint8_t type = *records.pos++;
        uint64_t number = 0;
        uint64_t id = 0;
        const char *name = NULL;

        switch (type) {
        case CAT_RECORD_METRIC:
            if (!cat_get_uvarint(&records, &number) || (number == 0) || (number > UINT32_MAX) ||
                !cat_get_string(&records, &name))
                return EBADMSG;

            if ((loader != NULL) && (loader->metric != NULL))
                status = loader->metric(ctx, (uint32_t)number, name);
            break;
        case CAT_RECORD_SERIES: {
            uint64_t created = 0;
            uint64_t labels_num = 0;

            if (!cat_get_uvarint(&records, &id) || (id == 0) ||
                !cat_get_uvarint(&records, &number) || (number == 0) || (number > UINT32_MAX) ||
                !cat_get_uvarint(&records, &created) || !cat_get_uvarint(&records, &labels_num))
                return EBADMSG;

            /* a label has two bytes at least */
            if (labels_num > ((uint64_t)(records.end - records.pos) / 2))
                return EBADMSG;

            status = cat_grow(&reader->labels, &reader->labels_alloc, (size_t)labels_num + 1,
                              sizeof(*reader->labels));
            if (status != 0)
                return status;

            for (size_t i = 0; i < labels_num; i++) {
                if (!cat_get_string(&records, &reader->labels[i].name) ||
                    !cat_get_string(&records, &reader->labels[i].value))
                    return EBADMSG;
            }

            if ((loader != NULL) && (loader->series != NULL))
                status = loader->series(ctx, id, (uint32_t)number, created, reader->labels,
                                        (size_t)labels_num);
            break;
        }
        case CAT_RECORD_REMOVAL:
            if (!cat_get_uvarint(&records, &id) || (id == 0))
                return EBADMSG;

            if ((loader != NULL) && (loader->removal != NULL))
                status = loader->removal(ctx, id);
            break;
        case CAT_RECORD_FAMILY: {
            const char *unit = NULL;
            const char *help = NULL;

            if (!cat_get_string(&records, &name) || (records.pos == records.end))
                return EBADMSG;

            uint8_t family_type = *records.pos++;
            if (!cat_get_string(&records, &unit) || !cat_get_string(&records, &help))
                return EBADMSG;

            if ((loader != NULL) && (loader->family != NULL))
                status = loader->family(ctx, name, family_type, unit, help);
            break;
        }
        case CAT_RECORD_STATES: {
            uint64_t first = 0;
            uint64_t time = 0;
            uint64_t states_num = 0;

            if (!cat_get_uvarint(&records, &id) || (id == 0) ||
                !cat_get_uvarint(&records, &first) || (first >= CATALOG_STATES_MAX) ||
                !cat_get_uvarint(&records, &time) || !cat_get_uvarint(&records, &states_num) ||
                (states_num == 0) || (states_num > (CATALOG_STATES_MAX - first)))
                return EBADMSG;

            status = cat_grow(&reader->labels, &reader->labels_alloc, (size_t)states_num + 1,
                              sizeof(*reader->labels));
            if (status != 0)
                return status;

            for (size_t i = 0; i < states_num; i++) {
                reader->labels[i].value = NULL;
                if (!cat_get_string(&records, &reader->labels[i].name))
                    return EBADMSG;
            }

            if ((loader != NULL) && (loader->states != NULL))
                status = loader->states(ctx, id, (uint32_t)first, time, reader->labels,
                                        (size_t)states_num);
            break;
        }
        default:
            return EBADMSG;
        }

        if (status != 0)
            return status;

        if (num != NULL)
            (*num)++;
    }

    return 0;
}

/* Read the block of a copy that starts at offset and ends before limit, and
 * check it: its records are in the memory of the reader. Returns EBADMSG if
 * the copy does not have a valid block there. */
static int cat_block_read(const cat_copy_t *copy, uint64_t offset, uint64_t limit,
                          cat_reader_t *reader, const uint8_t **records, size_t *records_size,
                          uint64_t *next)
{
    uint8_t header[CAT_BLK_HEADER];

    if (!copy->usable)
        return EBADMSG;

    if (limit > copy->size)
        limit = copy->size;

    if ((offset > limit) || ((limit - offset) < CAT_BLK_HEADER))
        return EBADMSG;

    int status = mdb_io_pread_all(copy->file, header, sizeof(header), offset);
    if (status != 0)
        return status;

    if (memcmp(header, cat_block_magic, sizeof(cat_block_magic)) != 0)
        return EBADMSG;

    uint8_t flags = header[CAT_BLK_FLAGS];
    size_t size = mdb_le32_get(header + CAT_BLK_SIZE);
    size_t stored = mdb_le32_get(header + CAT_BLK_STORED);

    if ((flags & ~CAT_FLAG_LZ4) != 0)
        return EBADMSG;

    if ((size == 0) || (size > CAT_BLOCK_MAX) || (stored == 0) ||
        (stored > (limit - offset - CAT_BLK_HEADER)))
        return EBADMSG;

    if ((flags & CAT_FLAG_LZ4) ? (stored >= size) : (stored != size))
        return EBADMSG;

    status = cat_grow(&reader->stored, &reader->stored_alloc, stored, 1);
    if (status != 0)
        return status;

    status = mdb_io_pread_all(copy->file, reader->stored, stored, offset + CAT_BLK_HEADER);
    if (status != 0)
        return status;

    uint32_t crc = mdb_crc32c_update(mdb_crc32c(header, CAT_BLK_CRC), reader->stored, stored);
    if (!cat_crc_ok(mdb_le32_get(header + CAT_BLK_CRC), crc))
        return EBADMSG;

    const uint8_t *data = reader->stored;
    if (flags & CAT_FLAG_LZ4) {
        status = cat_grow(&reader->records, &reader->records_alloc, size, 1);
        if (status != 0)
            return status;

        int got = LZ4_decompress_safe((const char *)reader->stored, (char *)reader->records,
                                      (int)stored, (int)size);
        if ((got < 0) || ((size_t)got != size))
            return EBADMSG;

        data = reader->records;
    }

    /* a block with a record that is not valid is not a block */
    status = cat_records_decode(reader, data, size, NULL, NULL, NULL);
    if (status != 0)
        return status;

    *records = data;
    *records_size = size;
    *next = offset + CAT_BLK_HEADER + stored;

    return 0;
}

/* Open a copy and check its header: it is not usable if it is not the copy
 * of this catalog. Returns ENOTSUP for a version that is not known, and the
 * errors of the file system that are not that the file is not there. */
static int cat_copy_open(mdb_catalog_t *cat, unsigned int n)
{
    cat_copy_t *copy = &cat->copies[n];
    uint8_t header[CATALOG_HEADER_SIZE];

    char *path = cat_copy_path(cat->dir, cat->number, n);
    if (path == NULL)
        return ENOMEM;

    int status = mdb_io_open(cat->io, path, MDB_IO_WRITE, &copy->file);
    free(path);
    if (status != 0)
        return status == ENOENT ? 0 : status;

    status = mdb_io_size(copy->file, &copy->size);
    if (status != 0)
        return status;

    if (copy->size < sizeof(header))
        return 0;

    status = mdb_io_pread_all(copy->file, header, sizeof(header), 0);
    if (status != 0)
        return status;

    if (memcmp(header, cat_magic, sizeof(cat_magic)) != 0)
        return 0;

    uint32_t version = mdb_le32_get(header + CAT_HDR_VERSION);
    if (version > CATALOG_VERSION)
        return ENOTSUP;

    if ((version == 0) ||
        !cat_crc_ok(mdb_le32_get(header + CAT_HDR_CRC),
                    mdb_crc32c(header + CAT_HDR_UUID, sizeof(header) - CAT_HDR_UUID)) ||
        (memcmp(header + CAT_HDR_UUID, cat->uuid, CATALOG_UUID_SIZE) != 0) ||
        (mdb_le64_get(header + CAT_HDR_NUMBER) != cat->number))
        return 0;

    copy->usable = true;

    return 0;
}

/* Look for the first valid block of a copy that starts after from and ends
 * before limit: found is limit if there is none. */
static int cat_block_scan(const cat_copy_t *copy, uint64_t from, uint64_t limit,
                          cat_reader_t *reader, uint64_t *found)
{
    *found = limit;

    if (!copy->usable)
        return 0;

    if (limit > copy->size)
        limit = copy->size;

    uint8_t *buf = malloc(CAT_SCAN_SIZE);
    if (buf == NULL)
        return ENOMEM;

    int status = 0;
    uint64_t offset = from;
    while ((status == 0) && ((offset + CAT_BLK_HEADER) <= limit)) {
        size_t size = (limit - offset) < CAT_SCAN_SIZE ? (size_t)(limit - offset) : CAT_SCAN_SIZE;

        status = mdb_io_pread_all(copy->file, buf, size, offset);
        if (status != 0)
            break;

        for (size_t i = 0; (i + sizeof(cat_block_magic)) <= size; i++) {
            if (memcmp(buf + i, cat_block_magic, sizeof(cat_block_magic)) != 0)
                continue;

            const uint8_t *records = NULL;
            size_t records_size = 0;
            uint64_t next = 0;
            int block_status = cat_block_read(copy, offset + i, limit, reader, &records,
                                              &records_size, &next);
            if (block_status == 0) {
                *found = offset + i;
                free(buf);
                return 0;
            }

            if (block_status != EBADMSG) {
                status = block_status;
                break;
            }
        }

        /* the bytes of a block that starts at the end of what was read */
        offset += size - (sizeof(cat_block_magic) - 1);
    }

    free(buf);

    return status;
}

/* Read all the records of the catalog, with what the two copies have. */
static int cat_load(mdb_catalog_t *cat, uint64_t synced, const mdb_catalog_loader_t *loader,
                    void *ctx, cat_reader_t *reader, mdb_catalog_load_t *load)
{
    const uint8_t *records = NULL;
    size_t records_size = 0;
    uint64_t next = 0;
    uint64_t offset = CATALOG_HEADER_SIZE;

    if (synced < offset)
        synced = offset;

    /* What was synchronized: every block is valid in one copy at least */
    while (offset < synced) {
        int status = EBADMSG;
        int io_status = 0;
        bool failed = false;

        for (size_t i = 0; (status != 0) && (i < CATALOG_COPIES); i++) {
            status = cat_block_read(&cat->copies[i], offset, synced, reader, &records,
                                    &records_size, &next);
            if (status == 0)
                break;

            if (status == ENOMEM)
                return status;

            if ((status != EBADMSG) && (io_status == 0))
                io_status = status;

            /* a copy with damage: the catalog is written again */
            failed = true;
            load->rewrite = true;
        }

        if (status == 0) {
            if (failed)
                load->repaired++;

            status = cat_records_decode(reader, records, records_size, loader, ctx,
                                        &load->records);
            if (status != 0)
                return status;

            load->blocks++;
            offset = next;
            continue;
        }

        /* The series of a block that cannot be read are not lost without
         * saying it: a file that fails is not a block that is damaged */
        if (io_status != 0)
            return io_status;

        /* It is damaged in both: go on from the next block of any of them */
        uint64_t found = synced;
        for (size_t i = 0; i < CATALOG_COPIES; i++) {
            uint64_t copy_found = synced;
            status = cat_block_scan(&cat->copies[i], offset + 1, synced, reader, &copy_found);
            if (status != 0)
                return status;
            if (copy_found < found)
                found = copy_found;
        }

        load->lost += found - offset;
        offset = found;
    }

    /* What was written after that: it ends where a copy does not have a
     * valid block. First where the second copy ends, then the records. */
    uint64_t end = UINT64_MAX;
    if (cat->copies[0].usable && cat->copies[1].usable) {
        end = offset;
        while (true) {
            int status = cat_block_read(&cat->copies[1], end, UINT64_MAX, reader, &records,
                                        &records_size, &next);
            if (status == EBADMSG)
                break;
            if (status != 0)
                return status;
            end = next;
        }
    }

    const cat_copy_t *copy = cat->copies[0].usable ? &cat->copies[0] : &cat->copies[1];
    while (offset < end) {
        int status = cat_block_read(copy, offset, end, reader, &records, &records_size, &next);
        if (status == EBADMSG)
            break;
        if (status != 0)
            return status;

        status = cat_records_decode(reader, records, records_size, loader, ctx, &load->records);
        if (status != 0)
            return status;

        load->blocks++;
        offset = next;
    }

    /* Both copies end there: the next block is written after it */
    for (size_t i = 0; i < CATALOG_COPIES; i++) {
        cat_copy_t *cut = &cat->copies[i];
        if (!cut->usable)
            continue;

        if (cut->size > offset) {
            if ((cut->size - offset) > load->cut)
                load->cut = cut->size - offset;

            int status = mdb_io_truncate(cut->file, offset);
            if (status != 0)
                return status;
            cut->size = offset;
        } else if (cut->size < offset) {
            /* it does not have all that was synchronized */
            load->rewrite = true;
        }
    }

    cat->size = offset;
    load->size = offset;

    return 0;
}

int mdb_catalog_open(mdb_io_t *io, const char *dir, const uint8_t *uuid, uint64_t number,
                     uint64_t synced, const mdb_catalog_loader_t *loader, void *ctx,
                     mdb_catalog_t **ret_cat, mdb_catalog_load_t *ret_load)
{
    if (ret_cat == NULL)
        return EINVAL;

    *ret_cat = NULL;

    if ((io == NULL) || (dir == NULL) || (uuid == NULL) || (number == 0))
        return EINVAL;

    mdb_catalog_t *cat = cat_alloc(io, dir, uuid, number);
    if (cat == NULL)
        return ENOMEM;

    mdb_catalog_load_t load = {0};
    cat_reader_t reader = {0};

    int status = 0;
    for (unsigned int i = 0; (status == 0) && (i < CATALOG_COPIES); i++)
        status = cat_copy_open(cat, i);

    if (status == 0) {
        if (!cat->copies[0].usable && !cat->copies[1].usable)
            status = EBADMSG;
        else if (!cat->copies[0].usable || !cat->copies[1].usable)
            load.rewrite = true;
    }

    if (status == 0)
        status = cat_load(cat, synced, loader, ctx, &reader, &load);

    cat_reader_free(&reader);

    if (status != 0) {
        mdb_catalog_close(cat);
        return status;
    }

    /* A catalog with damage is only read: its copies are not the same */
    if (load.rewrite)
        cat->failed = true;

    if (ret_load != NULL)
        *ret_load = load;
    *ret_cat = cat;

    return 0;
}

int mdb_catalog_read_file(mdb_io_t *io, const char *path, const mdb_catalog_loader_t *loader,
                          void *ctx, uint8_t *uuid, uint64_t *number, mdb_catalog_load_t *ret_load)
{
    if ((io == NULL) || (path == NULL))
        return EINVAL;

    cat_copy_t copy = {0};
    uint8_t header[CATALOG_HEADER_SIZE];

    int status = mdb_io_open(io, path, MDB_IO_READ, &copy.file);
    if (status != 0)
        return status;

    status = mdb_io_size(copy.file, &copy.size);
    if ((status == 0) && (copy.size < sizeof(header)))
        status = EBADMSG;
    if (status == 0)
        status = mdb_io_pread_all(copy.file, header, sizeof(header), 0);
    if ((status == 0) && (memcmp(header, cat_magic, sizeof(cat_magic)) != 0))
        status = EBADMSG;
    if (status == 0) {
        uint32_t version = mdb_le32_get(header + CAT_HDR_VERSION);
        if (version > CATALOG_VERSION)
            status = ENOTSUP;
        else if ((version == 0) ||
                 !cat_crc_ok(mdb_le32_get(header + CAT_HDR_CRC),
                             mdb_crc32c(header + CAT_HDR_UUID, sizeof(header) - CAT_HDR_UUID)))
            status = EBADMSG;
    }

    if (status != 0) {
        mdb_io_close(copy.file);
        return status;
    }

    if (uuid != NULL)
        memcpy(uuid, header + CAT_HDR_UUID, CATALOG_UUID_SIZE);
    if (number != NULL)
        *number = mdb_le64_get(header + CAT_HDR_NUMBER);

    copy.usable = true;

    mdb_catalog_load_t load = {0};
    cat_reader_t reader = {0};
    uint64_t offset = sizeof(header);

    while ((status == 0) && (offset < copy.size)) {
        const uint8_t *records = NULL;
        size_t records_size = 0;
        uint64_t next = 0;

        status = cat_block_read(&copy, offset, copy.size, &reader, &records, &records_size, &next);
        if (status == 0) {
            status = cat_records_decode(&reader, records, records_size, loader, ctx,
                                        &load.records);
            load.blocks++;
            offset = next;
            continue;
        }

        if (status != EBADMSG)
            break;

        /* the next block that is valid, or the end */
        uint64_t found = copy.size;
        status = cat_block_scan(&copy, offset + 1, copy.size, &reader, &found);
        load.lost += found - offset;
        load.rewrite = true;
        offset = found;
    }

    load.size = copy.size;

    cat_reader_free(&reader);
    mdb_io_close(copy.file);

    if ((status == 0) && (ret_load != NULL))
        *ret_load = load;

    return status;
}
