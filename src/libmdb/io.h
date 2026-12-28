/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* All the input and output of the files of the database is done with these
 * functions: the data files, the WAL, the catalog and the MANIFEST do not
 * call the system. There are two implementations of them:
 *
 *   mdb_io_posix()   the files of the system
 *   mdb_io_mem_*     files in memory that remember what is synchronized, to
 *                    cut the power and to inject errors in the tests (see
 *                    test/io_mem.h). It is not in the library.
 *
 * All the functions return 0, or the errno of the error.
 *
 * What is durable, what is still there after the power is cut:
 *
 * - The bytes of a file after mdb_io_sync, that is fdatasync. Before it any
 *   part of what was written can be lost, also in the middle of the file.
 *   If mdb_io_sync fails the file is not written again: in some systems the
 *   next one returns 0 and the bytes are lost.
 * - The name of a file or of a directory, after it is created, renamed or
 *   deleted, when the directory that has the name is synchronized with
 *   mdb_io_sync_dir: for a rename, the directory of the new name.
 *   mdb_io_sync of the file does not do it.
 *
 * So a file is created with these steps: write it with another name, in a
 * directory of temporary files of the same file system or with a suffix,
 * mdb_io_sync, mdb_io_rename and mdb_io_sync_dir of its directory. And a new
 * directory with mdb_io_mkdir and mdb_io_sync_dir of the one that has it,
 * before a file is renamed to it.
 *
 * What a system cannot do:
 *
 * - Some systems cannot synchronize a directory: fsync fails there with
 *   EBADF or EINVAL, or the directory cannot be opened. mdb_io_sync_dir
 *   returns 0 in them: the names are durable when the system writes them.
 * - Without flock the lock is the one of fcntl, that is of the process and
 *   not of the open file: another open of the same file in the process can
 *   also take it, and closing any of them releases it.
 * - Without posix_fadvise mdb_io_advise does nothing.
 */

typedef struct mdb_io_s mdb_io_t;
typedef struct mdb_io_file_s mdb_io_file_t;

/* How a file is opened: for reading if it is not MDB_IO_WRITE. */
enum {
    MDB_IO_READ   = 0,
    MDB_IO_WRITE  = 1 << 0, /* reading and writing */
    MDB_IO_CREATE = 1 << 1, /* create it if it does not exist */
    MDB_IO_EXCL   = 1 << 2, /* with MDB_IO_CREATE: EEXIST if it exists */
    MDB_IO_TRUNC  = 1 << 3, /* empty it */
};

/* What will be done with a part of a file. */
typedef enum {
    MDB_IO_ADVISE_WILLNEED,   /* it will be read soon: read it ahead */
    MDB_IO_ADVISE_DONTNEED,   /* it will not be read again: it can leave the cache */
    MDB_IO_ADVISE_SEQUENTIAL, /* it will be read in order */
} mdb_io_advice_t;

/* An entry of a directory. */
typedef struct {
    char *name;
    bool dir;
} mdb_io_entry_t;

/* The entries of a directory, sorted by name, without "." and "..". */
typedef struct {
    size_t num;
    mdb_io_entry_t *entries;
} mdb_io_list_t;

/* The functions of an implementation. */
typedef struct {
    int (*open)(mdb_io_t *io, const char *path, int flags, mdb_io_file_t **file);
    int (*close)(mdb_io_file_t *file);
    int (*pread)(mdb_io_file_t *file, void *buf, size_t size, uint64_t offset, size_t *done);
    int (*pwrite)(mdb_io_file_t *file, const void *buf, size_t size, uint64_t offset);
    int (*sync)(mdb_io_file_t *file);
    int (*size)(mdb_io_file_t *file, uint64_t *size);
    int (*truncate)(mdb_io_file_t *file, uint64_t size);
    int (*lock)(mdb_io_file_t *file);
    int (*advise)(mdb_io_file_t *file, uint64_t offset, uint64_t size, mdb_io_advice_t advice);
    int (*rename)(mdb_io_t *io, const char *from, const char *to);
    int (*unlink)(mdb_io_t *io, const char *path);
    int (*mkdir)(mdb_io_t *io, const char *path);
    int (*rmdir)(mdb_io_t *io, const char *path);
    int (*sync_dir)(mdb_io_t *io, const char *path);
    int (*list)(mdb_io_t *io, const char *path, mdb_io_list_t *list);
    int (*free_space)(mdb_io_t *io, const char *path, uint64_t *bytes);
} mdb_io_ops_t;

/* An implementation starts with this structure, and its open files with the
 * next one. */
struct mdb_io_s {
    const mdb_io_ops_t *ops;
};

struct mdb_io_file_s {
    mdb_io_t *io;
};

/* The files of the system. It is always the same one, and it is not freed. */
mdb_io_t *mdb_io_posix(void);

/* The numbers of the names of the files of a database are hexadecimal, in
 * lower case and with zeros before them: a sequence, the one of a segment
 * of the WAL, of a flush or of a catalog, has 8 digits, or more if it needs
 * them, and a chunk has 4. Only the day of a partition, a date, is decimal.
 * They are written in the same way in the MANIFEST and in the messages, so
 * what they say is found in the directory as it is. */
#define MDB_NAME_SEQ "%08" PRIx64
#define MDB_NAME_SEQ_DIGITS 8
#define MDB_NAME_CHUNK "%04x"

/* Read the number that a name starts with: digits is the number of its
 * characters. Returns false if it is not written as its name is, with min
 * digits or more and with zeros before it only to have them, or if it does
 * not fit in 64 bits. */
bool mdb_io_name_number(const char *name, size_t min, uint64_t *value, size_t *digits);

/* Open the file of path with the flags MDB_IO_*. A file that is created
 * is empty, and its name is not durable until the directory is synchronized.
 * Returns ENOENT if it does not exist and is not created. */
static inline int mdb_io_open(mdb_io_t *io, const char *path, int flags, mdb_io_file_t **file)
{
    return io->ops->open(io, path, flags, file);
}

/* Close the file: it is freed also if an error is returned. What is not
 * synchronized is not made durable. With NULL it does nothing. */
static inline int mdb_io_close(mdb_io_file_t *file)
{
    if (file == NULL)
        return 0;

    return file->io->ops->close(file);
}

/* Read up to size bytes that start at offset. done is the number of bytes
 * that were read: less than size only if the file ends before. */
static inline int mdb_io_pread(mdb_io_file_t *file, void *buf, size_t size, uint64_t offset,
                               size_t *done)
{
    return file->io->ops->pread(file, buf, size, offset, done);
}

/* Read the size bytes that start at offset. Returns EBADMSG if the file
 * ends before: it does not have what it should. */
int mdb_io_pread_all(mdb_io_file_t *file, void *buf, size_t size, uint64_t offset);

/* Write the size bytes at offset: the file grows if they are after its end,
 * and what is between its end and offset is read as zeros. If it fails a
 * part of the bytes can be written. */
static inline int mdb_io_pwrite(mdb_io_file_t *file, const void *buf, size_t size, uint64_t offset)
{
    return file->io->ops->pwrite(file, buf, size, offset);
}

/* Make durable the bytes of the file: fdatasync. */
static inline int mdb_io_sync(mdb_io_file_t *file)
{
    return file->io->ops->sync(file);
}

/* The size of the file in bytes. */
static inline int mdb_io_size(mdb_io_file_t *file, uint64_t *size)
{
    return file->io->ops->size(file, size);
}

/* Set the size of the file: what is after it is lost, and if the file grows
 * the new part is read as zeros. */
static inline int mdb_io_truncate(mdb_io_file_t *file, uint64_t size)
{
    return file->io->ops->truncate(file, size);
}

/* Take the lock of the file, that only one open file can have, without
 * waiting: EWOULDBLOCK if another one has it. It is released when the file
 * is closed, and when the process ends. */
static inline int mdb_io_lock(mdb_io_file_t *file)
{
    return file->io->ops->lock(file);
}

/* Say what will be done with size bytes that start at offset, all the file
 * after offset if size is 0. It is only a hint: it always returns 0. */
static inline int mdb_io_advise(mdb_io_file_t *file, uint64_t offset, uint64_t size,
                                mdb_io_advice_t advice)
{
    return file->io->ops->advise(file, offset, size, advice);
}

/* Rename a file or a directory: if there is a file with the new name it is
 * replaced, and at no moment the new name is without a file. Both names are
 * in the same file system. */
static inline int mdb_io_rename(mdb_io_t *io, const char *from, const char *to)
{
    return io->ops->rename(io, from, to);
}

/* Delete a file. Returns ENOENT if it does not exist. */
static inline int mdb_io_unlink(mdb_io_t *io, const char *path)
{
    return io->ops->unlink(io, path);
}

/* Create a directory. Returns EEXIST if the name exists. */
static inline int mdb_io_mkdir(mdb_io_t *io, const char *path)
{
    return io->ops->mkdir(io, path);
}

/* Delete a directory that is empty. Returns ENOTEMPTY if it is not. */
static inline int mdb_io_rmdir(mdb_io_t *io, const char *path)
{
    return io->ops->rmdir(io, path);
}

/* Make durable the names of the directory: the files and the directories
 * that were created, renamed to it and deleted in it. */
static inline int mdb_io_sync_dir(mdb_io_t *io, const char *path)
{
    return io->ops->sync_dir(io, path);
}

/* The entries of a directory. The list is freed with mdb_io_list_free, also
 * if an error is returned. */
static inline int mdb_io_list(mdb_io_t *io, const char *path, mdb_io_list_t *list)
{
    return io->ops->list(io, path, list);
}

void mdb_io_list_free(mdb_io_list_t *list);

/* The bytes that can still be written in the file system of a directory. */
static inline int mdb_io_free_space(mdb_io_t *io, const char *path, uint64_t *bytes)
{
    return io->ops->free_space(io, path, bytes);
}

/* Add an entry to the list, with a copy of the name, and sort the list: for
 * the implementations. They return 0, or ENOMEM. */
int mdb_io_list_add(mdb_io_list_t *list, const char *name, bool dir);

void mdb_io_list_sort(mdb_io_list_t *list);
