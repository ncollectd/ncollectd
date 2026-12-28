// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/base.h"
#include "libmdb/wal.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

struct mdb_base_s {
    mdb_io_t *io;
    char *path;
    mdb_io_file_t *lock_file;
    uint8_t uuid[MANIFEST_UUID_SIZE]; /* it does not change: it is read
                                         without the lock */
    pthread_mutex_t lock;    /* of the fields after it */
    mdb_manifest_t manifest; /* the last one that was written, or the one that was read */
    mdb_catalog_t *catalog;
    uint64_t id_limit;
    uint64_t next_catalog; /* the number of the next catalog that is created */
    uint64_t next_seq;     /* the sequence of the next flush, if it is after
                              the one of the MANIFEST */
    bool unknown;          /* the last MANIFEST that failed had its name */
};

static const char *const base_dirs[] = {"catalog", "wal", "data", "tmp", "corrupt"};

/* The path of a name of the database, that is freed by the caller. */
static char *base_path(const char *path, const char *name)
{
    size_t size = strlen(path) + 1 + strlen(name) + 1;
    char *full = malloc(size);

    if (full != NULL)
        snprintf(full, size, "%s/%s", path, name);

    return full;
}

/* The directory that has the one of the database, that is freed by the
 * caller. */
static char *base_parent(const char *path)
{
    size_t len = strlen(path);

    /* without the bars of its end */
    while ((len > 1) && (path[len - 1] == '/'))
        len--;
    while ((len > 0) && (path[len - 1] != '/'))
        len--;
    while ((len > 1) && (path[len - 1] == '/'))
        len--;

    if (len == 0)
        return strdup(".");

    char *parent = malloc(len + 1);
    if (parent != NULL) {
        memcpy(parent, path, len);
        parent[len] = '\0';
    }

    return parent;
}

/* A uuid at random, of the version 4. */
static void base_uuid(uint8_t *uuid)
{
    size_t done = 0;

    FILE *random = fopen("/dev/urandom", "rb");
    if (random != NULL) {
        done = fread(uuid, 1, MANIFEST_UUID_SIZE, random);
        fclose(random);
    }

    if (done != MANIFEST_UUID_SIZE) {
        /* what this process and this moment have */
        struct timespec ts = {0};
        clock_gettime(CLOCK_REALTIME, &ts);
        uint64_t state = (uint64_t)ts.tv_sec * 1000000007ULL + (uint64_t)ts.tv_nsec;
        state ^= (uint64_t)getpid() << 32;
        state ^= (uint64_t)(uintptr_t)uuid;
        for (size_t i = 0; i < MANIFEST_UUID_SIZE; i++) {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            uuid[i] = (uint8_t)(state >> 24);
        }
    }

    uuid[6] = (uint8_t)((uuid[6] & 0x0f) | 0x40);
    uuid[8] = (uint8_t)((uuid[8] & 0x3f) | 0x80);
}

/* The number of entries of a directory of the database: 0 if it does not
 * exist. */
static int base_dir_entries(mdb_io_t *io, const char *path, const char *name, size_t *num)
{
    mdb_io_list_t list = {0};

    *num = 0;

    char *dir = base_path(path, name);
    if (dir == NULL)
        return ENOMEM;

    int status = mdb_io_list(io, dir, &list);
    if (status == 0)
        *num = list.num;
    else if (status == ENOENT)
        status = 0;

    mdb_io_list_free(&list);
    free(dir);

    return status;
}

/* Create the directories of the database that it does not have, and make
 * them durable. */
static int base_mkdirs(mdb_io_t *io, const char *path)
{
    bool created = false;

    for (size_t i = 0; i < (sizeof(base_dirs) / sizeof(base_dirs[0])); i++) {
        char *dir = base_path(path, base_dirs[i]);
        if (dir == NULL)
            return ENOMEM;

        int status = mdb_io_mkdir(io, dir);
        free(dir);
        if (status == 0)
            created = true;
        else if (status != EEXIST)
            return status;
    }

    return created ? mdb_io_sync_dir(io, path) : 0;
}

/* Delete the files of a directory of the database that keep says that are
 * not of it: all of them if keep is NULL. */
static int base_clean(mdb_io_t *io, const char *path, const char *name,
                      bool (*keep)(const char *file, uint64_t number), uint64_t number,
                      uint64_t *removed)
{
    mdb_io_list_t list = {0};

    char *dir = base_path(path, name);
    if (dir == NULL)
        return ENOMEM;

    int status = mdb_io_list(io, dir, &list);
    bool deleted = false;

    for (size_t i = 0; (status == 0) && (i < list.num); i++) {
        if (list.entries[i].dir || ((keep != NULL) && keep(list.entries[i].name, number)))
            continue;

        char *file = base_path(dir, list.entries[i].name);
        if (file == NULL) {
            status = ENOMEM;
            break;
        }

        status = mdb_io_unlink(io, file);
        free(file);
        if (status == 0) {
            deleted = true;
            (*removed)++;
        }
    }

    if ((status == 0) && deleted)
        status = mdb_io_sync_dir(io, dir);

    mdb_io_list_free(&list);
    free(dir);

    return status;
}

/* Delete the data files that are not in the MANIFEST: the ones of a flush
 * or of a merge that did not write its MANIFEST. */
static int base_clean_data(mdb_io_t *io, const char *path, const mdb_manifest_t *manifest,
                           uint64_t *removed)
{
    mdb_io_list_t parts = {0};
    bool emptied = false;

    char *data = base_path(path, "data");
    if (data == NULL)
        return ENOMEM;

    int status = mdb_io_list(io, data, &parts);

    for (size_t p = 0; (status == 0) && (p < parts.num); p++) {
        if (!parts.entries[p].dir)
            continue;

        mdb_io_list_t files = {0};
        char *dir = base_path(data, parts.entries[p].name);
        if (dir == NULL) {
            status = ENOMEM;
            break;
        }

        status = mdb_io_list(io, dir, &files);
        bool deleted = false;

        for (size_t f = 0; (status == 0) && (f < files.num); f++) {
            if (files.entries[f].dir)
                continue;

            char *file = base_path(dir, files.entries[f].name);
            if (file == NULL) {
                status = ENOMEM;
                break;
            }

            bool named = false;
            for (size_t i = 0; !named && (i < manifest->data_num); i++) {
                char name[4096];
                named = (mdb_manifest_data_path(path, &manifest->data[i], name,
                                                sizeof(name)) == 0) &&
                        (strcmp(name, file) == 0);
            }

            if (!named) {
                status = mdb_io_unlink(io, file);
                if (status == 0) {
                    deleted = true;
                    (*removed)++;
                }
            }
            free(file);
        }

        if ((status == 0) && deleted)
            status = mdb_io_sync_dir(io, dir);

        /* A partition that the retention deleted, or one of a flush that
         * did not write its MANIFEST: its directory has nothing */
        if (status == 0) {
            bool used = false;
            uint32_t day = (uint32_t)strtoul(parts.entries[p].name, NULL, 10);
            for (size_t i = 0; !used && (i < manifest->data_num); i++)
                used = manifest->data[i].partition == day;

            if (!used && (mdb_io_rmdir(io, dir) == 0))
                emptied = true;
        }

        mdb_io_list_free(&files);
        free(dir);
    }

    if ((status == 0) && emptied)
        status = mdb_io_sync_dir(io, data);

    mdb_io_list_free(&parts);
    free(data);

    return status;
}

/* The files of the directory of the WAL that are kept: the segments from
 * the one of the MANIFEST, and what is not a segment. */
static bool base_keep_wal(const char *file, uint64_t first)
{
    uint64_t seq = 0;

    if (!mdb_wal_parse_name(file, &seq))
        return true;

    return seq >= first;
}

/* A database that has no MANIFEST is new if it has no data: a directory
 * that is empty, or what a creation that was not finished left, that is its
 * first segment of the WAL without records. */
static int base_is_new(mdb_io_t *io, const char *path)
{
    size_t data = 0;
    char *wal_dir = base_path(path, "wal");
    if (wal_dir == NULL)
        return ENOMEM;

    int status = base_dir_entries(io, path, "data", &data);
    if ((status == 0) && (data > 0))
        status = ENOTEMPTY;

    mdb_io_list_t list = {0};
    if (status == 0) {
        status = mdb_io_list(io, wal_dir, &list);
        if (status == ENOENT)
            status = 0;
    }

    for (size_t i = 0; (status == 0) && (i < list.num); i++) {
        uint64_t seq = 0;
        if (!mdb_wal_parse_name(list.entries[i].name, &seq) || (seq != 1)) {
            status = ENOTEMPTY;
            break;
        }

        char *segment = base_path(wal_dir, list.entries[i].name);
        mdb_io_file_t *file = NULL;
        uint64_t size = 0;

        status = segment == NULL ? ENOMEM : mdb_io_open(io, segment, MDB_IO_READ, &file);
        if (status == 0)
            status = mdb_io_size(file, &size);
        mdb_io_close(file);
        if ((status == 0) && (size > WAL_HEADER_SIZE))
            status = ENOTEMPTY;
        /* it is created again */
        if (status == 0)
            status = mdb_io_unlink(io, segment);
        free(segment);
    }

    mdb_io_list_free(&list);
    free(wal_dir);

    return status;
}

/* The files of the directory of the catalogs that are kept: the copies of
 * the catalog of the MANIFEST, and what is not a catalog. */
static bool base_keep_catalog(const char *file, uint64_t number)
{
    uint64_t file_number = 0;
    unsigned int copy = 0;

    if (!mdb_catalog_parse_name(file, &file_number, &copy))
        return true;

    return file_number == number;
}

/* A new database: its directories, its first catalog and its MANIFEST. */
static int base_create(mdb_base_t *base, uint64_t now, const uint8_t *uuid)
{
    mdb_manifest_t *manifest = &base->manifest;

    int status = base_mkdirs(base->io, base->path);
    if (status != 0)
        return status;

    if (uuid != NULL)
        memcpy(manifest->uuid, uuid, MANIFEST_UUID_SIZE);
    else
        base_uuid(manifest->uuid);

    manifest->created = now;
    manifest->partition = MANIFEST_DAY;
    manifest->next_seq = 1;
    manifest->id_reserve = 1;
    manifest->wal = 1;
    manifest->catalog = 1;
    manifest->catalog_size = CATALOG_HEADER_SIZE;

    status = mdb_catalog_create(base->io, base->path, manifest->uuid, manifest->catalog,
                                &base->catalog);
    if (status != 0)
        return status;

    /* the segment of the WAL that a MANIFEST has exists before it */
    status = mdb_wal_segment_create(base->io, base->path, manifest->uuid, manifest->wal);
    if (status != 0)
        return status;

    /* the database exists when it has its MANIFEST */
    return mdb_manifest_write(base->io, base->path, manifest);
}

int mdb_base_open(mdb_io_t *io, const char *path, uint64_t now, const uint8_t *uuid,
                  const mdb_catalog_loader_t *loader, void *ctx, mdb_base_t **ret_base,
                  mdb_base_open_t *ret_open)
{
    if (ret_base == NULL)
        return EINVAL;

    *ret_base = NULL;

    if ((io == NULL) || (path == NULL) || (path[0] == '\0'))
        return EINVAL;

    mdb_base_t *base = calloc(1, sizeof(*base));
    if (base == NULL)
        return ENOMEM;

    base->io = io;
    base->path = strdup(path);
    if ((base->path == NULL) || (pthread_mutex_init(&base->lock, NULL) != 0)) {
        free(base->path);
        free(base);
        return ENOMEM;
    }

    mdb_base_open_t open = {0};

    /* Its directory: the one that has it is synchronized if it is new */
    int status = mdb_io_mkdir(io, path);
    if (status == 0) {
        char *parent = base_parent(path);
        status = parent == NULL ? ENOMEM : mdb_io_sync_dir(io, parent);
        free(parent);
    } else if (status == EEXIST) {
        status = 0;
    }

    /* Only one process has the database */
    if (status == 0) {
        char *lock_path = base_path(path, "LOCK");
        if (lock_path == NULL)
            status = ENOMEM;
        else
            status = mdb_io_open(io, lock_path, MDB_IO_WRITE | MDB_IO_CREATE, &base->lock_file);
        free(lock_path);
    }
    if (status == 0)
        status = mdb_io_lock(base->lock_file);

    if (status == 0) {
        status = mdb_manifest_read(io, path, &base->manifest);
        if (status == ENOENT) {
            /* It is new if it has no data: if it has, its MANIFEST is
             * missing, and nothing is touched */
            status = base_is_new(io, path);
            if (status == 0)
                status = base_create(base, now, uuid);
            if (status == 0)
                open.created = true;
        } else if (status == 0) {
            const mdb_manifest_t *manifest = &base->manifest;

            /* The segment of the WAL that the MANIFEST has is always there:
             * if not, it is not the MANIFEST of these files, and nothing is
             * deleted */
            status = mdb_wal_segment_check(io, path, manifest->uuid, manifest->wal);
            if ((status == ENOENT) || (status == EBADMSG))
                status = ESTALE;

            if (status == 0)
                status = base_mkdirs(io, path);
            if (status == 0)
                status = base_clean(io, path, "wal", base_keep_wal, manifest->wal, &open.removed);
            /* What is not in the MANIFEST: the temporary files, and the
             * catalogs with another number */
            if (status == 0)
                status = base_clean(io, path, "tmp", NULL, 0, &open.removed);
            if (status == 0)
                status = base_clean(io, path, "catalog", base_keep_catalog, manifest->catalog,
                                    &open.removed);
            if (status == 0)
                status = base_clean_data(io, path, manifest, &open.removed);
            if (status == 0)
                status = mdb_catalog_open(io, path, manifest->uuid, manifest->catalog,
                                          manifest->catalog_size, loader, ctx, &base->catalog,
                                          &open.catalog);
        }
    }

    if (status != 0) {
        mdb_base_close(base);
        return status;
    }

    memcpy(base->uuid, base->manifest.uuid, sizeof(base->uuid));
    base->id_limit = base->manifest.id_reserve;
    base->next_catalog = base->manifest.catalog + 1;
    open.wal = base->manifest.wal;

    if (ret_open != NULL)
        *ret_open = open;
    *ret_base = base;

    return 0;
}

void mdb_base_close(mdb_base_t *base)
{
    if (base == NULL)
        return;

    /* the records that are in memory are given to the system: if the
     * process ends they are in the files */
    if (base->catalog != NULL)
        mdb_catalog_write(base->catalog);
    mdb_catalog_close(base->catalog);
    mdb_manifest_reset(&base->manifest);
    /* the lock is released with its file */
    mdb_io_close(base->lock_file);
    pthread_mutex_destroy(&base->lock);
    free(base->path);
    free(base);
}

const char *mdb_base_path(const mdb_base_t *base)
{
    return base == NULL ? NULL : base->path;
}

const uint8_t *mdb_base_uuid(const mdb_base_t *base)
{
    /* The uuid of a database does not change, and the MANIFEST is written
     * again by other threads: it is not the one that is read here */
    return base == NULL ? NULL : base->uuid;
}

mdb_catalog_t *mdb_base_catalog(mdb_base_t *base)
{
    if (base == NULL)
        return NULL;

    pthread_mutex_lock(&base->lock);
    mdb_catalog_t *catalog = base->catalog;
    pthread_mutex_unlock(&base->lock);

    return catalog;
}

int mdb_base_manifest(mdb_base_t *base, mdb_manifest_t *manifest)
{
    if ((base == NULL) || (manifest == NULL))
        return EINVAL;

    pthread_mutex_lock(&base->lock);
    int status = mdb_manifest_copy(manifest, &base->manifest);
    pthread_mutex_unlock(&base->lock);

    return status;
}

uint64_t mdb_base_id_limit(mdb_base_t *base)
{
    if (base == NULL)
        return 0;

    pthread_mutex_lock(&base->lock);
    uint64_t limit = base->id_limit;
    pthread_mutex_unlock(&base->lock);

    return limit;
}

/* Write a MANIFEST that is the one of the database with some fields
 * changed, with the lock: it is the one of the database if it is written. */
/* Write a MANIFEST. If it fails the one of the database is the one before,
 * but the directory can have the new one if it had its name: unknown says
 * it. Who wrote it does not delete then what the new one has, nor what the
 * one before has. */
static int base_manifest_write(mdb_base_t *base, mdb_manifest_t *manifest)
{
    base->unknown = false;

    int status = mdb_manifest_write_named(base->io, base->path, manifest, &base->unknown);
    if (status != 0) {
        mdb_manifest_reset(manifest);
        return status;
    }

    mdb_manifest_reset(&base->manifest);
    base->manifest = *manifest;

    return 0;
}

int mdb_base_reserve(mdb_base_t *base, uint64_t next_id, uint64_t *limit)
{
    if (base == NULL)
        return EINVAL;

    if (next_id > (UINT64_MAX - MDB_BASE_ID_RESERVE))
        return ERANGE;

    pthread_mutex_lock(&base->lock);

    mdb_manifest_t manifest = {0};
    uint64_t size = 0;

    /* The catalog has all the series with the IDs before: its size is the
     * one of the new MANIFEST */
    int status = mdb_catalog_sync(base->catalog, &size);
    if (status == 0)
        status = mdb_manifest_copy(&manifest, &base->manifest);
    if (status == 0) {
        manifest.id_reserve = next_id + MDB_BASE_ID_RESERVE;
        manifest.catalog_size = size;
        status = base_manifest_write(base, &manifest);
    }

    if (status == 0)
        base->id_limit = base->manifest.id_reserve;
    if (limit != NULL)
        *limit = base->id_limit;

    pthread_mutex_unlock(&base->lock);

    return status;
}

int mdb_base_sync(mdb_base_t *base)
{
    if (base == NULL)
        return EINVAL;

    pthread_mutex_lock(&base->lock);

    mdb_manifest_t manifest = {0};
    uint64_t size = 0;

    int status = mdb_catalog_sync(base->catalog, &size);
    if ((status == 0) && (size != base->manifest.catalog_size)) {
        status = mdb_manifest_copy(&manifest, &base->manifest);
        if (status == 0) {
            manifest.catalog_size = size;
            status = base_manifest_write(base, &manifest);
        }
    }

    pthread_mutex_unlock(&base->lock);

    return status;
}

uint64_t mdb_base_next_seq(mdb_base_t *base)
{
    if (base == NULL)
        return 0;

    pthread_mutex_lock(&base->lock);
    uint64_t seq = MAX(base->manifest.next_seq, base->next_seq);
    pthread_mutex_unlock(&base->lock);

    return seq;
}

int mdb_base_flush(mdb_base_t *base, const mdb_manifest_data_t *add, size_t add_num, uint64_t wal,
                   uint64_t seq, bool *unknown)
{
    if (unknown != NULL)
        *unknown = false;

    if ((base == NULL) || ((add == NULL) && (add_num > 0)) || (wal == 0))
        return EINVAL;

    pthread_mutex_lock(&base->lock);

    mdb_manifest_t manifest = {0};
    uint64_t size = 0;

    int status = mdb_catalog_sync(base->catalog, &size);
    if (status == 0)
        status = mdb_manifest_copy(&manifest, &base->manifest);
    for (size_t i = 0; (status == 0) && (i < add_num); i++)
        status = mdb_manifest_data_add(&manifest, &add[i]);
    if (status == 0) {
        manifest.catalog_size = size;
        manifest.wal = wal;
        if (seq >= manifest.next_seq)
            manifest.next_seq = seq + 1;
        status = base_manifest_write(base, &manifest);
        if ((status != 0) && base->unknown) {
            /* The directory can have that MANIFEST, with the files of this
             * sequence: no other flush has it */
            if (unknown != NULL)
                *unknown = true;
            if (seq >= base->next_seq)
                base->next_seq = seq + 1;
        }
    } else {
        mdb_manifest_reset(&manifest);
    }

    pthread_mutex_unlock(&base->lock);

    return status;
}

int mdb_base_replace(mdb_base_t *base, const mdb_manifest_data_t *remove, size_t remove_num,
                     const mdb_manifest_data_t *add, size_t add_num, bool *unknown)
{
    if (unknown != NULL)
        *unknown = false;

    if ((base == NULL) || ((remove == NULL) && (remove_num > 0)) ||
        ((add == NULL) && (add_num > 0)))
        return EINVAL;

    pthread_mutex_lock(&base->lock);

    mdb_manifest_t manifest = {0};

    int status = mdb_manifest_copy(&manifest, &base->manifest);
    for (size_t i = 0; (status == 0) && (i < remove_num); i++)
        status = mdb_manifest_data_remove(&manifest, &remove[i]);
    for (size_t i = 0; (status == 0) && (i < add_num); i++)
        status = mdb_manifest_data_add(&manifest, &add[i]);

    if (status == 0) {
        status = base_manifest_write(base, &manifest);
        if ((status != 0) && base->unknown && (unknown != NULL))
            *unknown = true;
    } else {
        mdb_manifest_reset(&manifest);
    }

    pthread_mutex_unlock(&base->lock);

    return status;
}

int mdb_base_set_aside(mdb_base_t *base, const mdb_manifest_data_t *data)
{
    if ((base == NULL) || (data == NULL))
        return EINVAL;

    char path[4096];
    int status = mdb_manifest_data_path(base->path, data, path, sizeof(path));
    if (status != 0)
        return status;

    /* its name, after its directory */
    const char *name = strrchr(path, '/');
    name = name == NULL ? path : name + 1;

    char *corrupt = base_path(base->path, "corrupt");
    char *aside = corrupt != NULL ? base_path(corrupt, name) : NULL;
    if (aside == NULL) {
        free(corrupt);
        return ENOMEM;
    }

    pthread_mutex_lock(&base->lock);

    /* The file first: if not, the next start deletes it, because it is not
     * in the MANIFEST */
    status = mdb_io_rename(base->io, path, aside);
    if (status == 0) {
        status = mdb_io_sync_dir(base->io, corrupt);
        if (status == 0) {
            path[name - path - 1] = '\0';
            status = mdb_io_sync_dir(base->io, path);
        }
    } else if (status == ENOENT) {
        status = 0;
    }

    mdb_manifest_t manifest = {0};
    if (status == 0)
        status = mdb_manifest_copy(&manifest, &base->manifest);
    if (status == 0)
        status = mdb_manifest_data_remove(&manifest, data);
    if (status == 0)
        status = base_manifest_write(base, &manifest);
    else
        mdb_manifest_reset(&manifest);

    pthread_mutex_unlock(&base->lock);

    free(aside);
    free(corrupt);

    return status;
}

int mdb_base_rewrite_begin(mdb_base_t *base, mdb_catalog_t **catalog)
{
    if ((base == NULL) || (catalog == NULL))
        return EINVAL;

    pthread_mutex_lock(&base->lock);

    /* A number that no MANIFEST has had: one that could not be written can
     * be the one that the disk has */
    uint64_t number = base->next_catalog++;
    int status = mdb_catalog_create(base->io, base->path, base->manifest.uuid, number, catalog);

    pthread_mutex_unlock(&base->lock);

    return status;
}

int mdb_base_rewrite_end(mdb_base_t *base, mdb_catalog_t *catalog, bool commit)
{
    if ((base == NULL) || (catalog == NULL))
        return EINVAL;

    uint64_t number = mdb_catalog_number(catalog);

    if (!commit) {
        /* no MANIFEST has it */
        mdb_catalog_close(catalog);
        mdb_catalog_remove(base->io, base->path, number);
        return 0;
    }

    pthread_mutex_lock(&base->lock);

    mdb_manifest_t manifest = {0};
    uint64_t size = 0;

    int status = mdb_catalog_sync(catalog, &size);
    if (status != 0) {
        pthread_mutex_unlock(&base->lock);
        mdb_catalog_close(catalog);
        mdb_catalog_remove(base->io, base->path, number);
        return status;
    }

    status = mdb_manifest_copy(&manifest, &base->manifest);
    if (status == 0) {
        manifest.catalog = number;
        manifest.catalog_size = size;
        status = base_manifest_write(base, &manifest);
    }

    if (status != 0) {
        /* The MANIFEST that could not be written can be the one of the
         * disk: the new catalog is not deleted, and the next start deletes
         * the one that is not in the MANIFEST that it finds */
        pthread_mutex_unlock(&base->lock);
        mdb_catalog_close(catalog);
        return status;
    }

    mdb_catalog_t *old = base->catalog;
    base->catalog = catalog;

    pthread_mutex_unlock(&base->lock);

    /* the old one is not in the MANIFEST that is durable */
    uint64_t old_number = mdb_catalog_number(old);
    mdb_catalog_close(old);
    mdb_catalog_remove(base->io, base->path, old_number);

    return 0;
}
