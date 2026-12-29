// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/common.h"
#include "libmdb/io.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#ifdef HAVE_FLOCK
#include <sys/file.h>
#endif

/* The files are of the user of the daemon, and its group can read them. */
#define IO_FILE_MODE 0640
#define IO_DIR_MODE  0750

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

#ifndef O_DIRECTORY
#define O_DIRECTORY 0
#endif

typedef struct {
    mdb_io_file_t file;
    int fd;
} io_posix_file_t;

/* errno is never 0 after a call that failed, but nothing is returned as
 * done if it is. */
static int io_errno(void)
{
    return errno != 0 ? errno : EIO;
}

static int io_posix_open(mdb_io_t *io, const char *path, int flags, mdb_io_file_t **file)
{
    *file = NULL;

    int oflags = (flags & MDB_IO_WRITE) ? O_RDWR : O_RDONLY;
    if (flags & MDB_IO_CREATE)
        oflags |= O_CREAT;
    if (flags & MDB_IO_EXCL)
        oflags |= O_EXCL;
    if (flags & MDB_IO_TRUNC)
        oflags |= O_TRUNC;
    oflags |= O_CLOEXEC;

    io_posix_file_t *pfile = calloc(1, sizeof(*pfile));
    if (pfile == NULL)
        return ENOMEM;

    int fd = -1;
    do {
        fd = open(path, oflags, IO_FILE_MODE);
    } while ((fd < 0) && (errno == EINTR));

    if (fd < 0) {
        int status = io_errno();
        free(pfile);
        return status;
    }

    pfile->file.io = io;
    pfile->fd = fd;
    *file = &pfile->file;

    return 0;
}

static int io_posix_close(mdb_io_file_t *file)
{
    io_posix_file_t *pfile = (io_posix_file_t *)file;

    /* The descriptor is closed also if close fails: it is not called again */
    int status = close(pfile->fd) == 0 ? 0 : io_errno();
    if (status == EINTR)
        status = 0;

    free(pfile);

    return status;
}

static int io_posix_pread(mdb_io_file_t *file, void *buf, size_t size, uint64_t offset,
                          size_t *done)
{
    io_posix_file_t *pfile = (io_posix_file_t *)file;
    uint8_t *out = buf;
    size_t total = 0;

    *done = 0;

    while (total < size) {
        ssize_t got = pread(pfile->fd, out + total, size - total, (off_t)(offset + total));
        if (got < 0) {
            if (errno == EINTR)
                continue;
            return io_errno();
        }
        if (got == 0)
            break;
        total += (size_t)got;
    }

    *done = total;

    return 0;
}

static int io_posix_pwrite(mdb_io_file_t *file, const void *buf, size_t size, uint64_t offset)
{
    io_posix_file_t *pfile = (io_posix_file_t *)file;
    const uint8_t *in = buf;
    size_t total = 0;

    while (total < size) {
        ssize_t put = pwrite(pfile->fd, in + total, size - total, (off_t)(offset + total));
        if (put < 0) {
            if (errno == EINTR)
                continue;
            return io_errno();
        }
        /* Nothing was written and there is no error: the next call would
         * do the same */
        if (put == 0)
            return EIO;
        total += (size_t)put;
    }

    return 0;
}

static int io_posix_fsync(int fd, bool data)
{
    int status = 0;

    do {
#if defined(F_FULLFSYNC)
        /* In macOS fsync does not wait for the disk */
        (void)data;
        status = fcntl(fd, F_FULLFSYNC);
        if ((status != 0) && (errno != EINTR))
            status = fsync(fd);
#elif defined(HAVE_FDATASYNC)
        status = data ? fdatasync(fd) : fsync(fd);
#else
        (void)data;
        status = fsync(fd);
#endif
    } while ((status != 0) && (errno == EINTR));

    return status == 0 ? 0 : io_errno();
}

static int io_posix_sync(mdb_io_file_t *file)
{
    io_posix_file_t *pfile = (io_posix_file_t *)file;

    return io_posix_fsync(pfile->fd, true);
}

static int io_posix_size(mdb_io_file_t *file, uint64_t *size)
{
    io_posix_file_t *pfile = (io_posix_file_t *)file;
    struct stat st;

    *size = 0;

    if (fstat(pfile->fd, &st) != 0)
        return io_errno();

    if (st.st_size < 0)
        return EIO;

    *size = (uint64_t)st.st_size;

    return 0;
}

static int io_posix_truncate(mdb_io_file_t *file, uint64_t size)
{
    io_posix_file_t *pfile = (io_posix_file_t *)file;
    int status = 0;

    do {
        status = ftruncate(pfile->fd, (off_t)size);
    } while ((status != 0) && (errno == EINTR));

    return status == 0 ? 0 : io_errno();
}

static int io_posix_lock(mdb_io_file_t *file)
{
    io_posix_file_t *pfile = (io_posix_file_t *)file;
    int status = 0;

#ifdef HAVE_FLOCK
    do {
        status = flock(pfile->fd, LOCK_EX | LOCK_NB);
    } while ((status != 0) && (errno == EINTR));
#else
    struct flock fl = {.l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = 0, .l_len = 0};
    do {
        status = fcntl(pfile->fd, F_SETLK, &fl);
    } while ((status != 0) && (errno == EINTR));
#endif

    if (status == 0)
        return 0;

    /* fcntl says EACCES or EAGAIN when another one has the lock */
    status = io_errno();
    if ((status == EAGAIN) || (status == EACCES))
        return EWOULDBLOCK;

    return status;
}

static int io_posix_advise(mdb_io_file_t *file, uint64_t offset, uint64_t size,
                           mdb_io_advice_t advice)
{
#ifdef HAVE_POSIX_FADVISE
    io_posix_file_t *pfile = (io_posix_file_t *)file;
    int padvice = POSIX_FADV_NORMAL;

    switch (advice) {
    case MDB_IO_ADVISE_WILLNEED:
        padvice = POSIX_FADV_WILLNEED;
        break;
    case MDB_IO_ADVISE_DONTNEED:
        padvice = POSIX_FADV_DONTNEED;
        break;
    case MDB_IO_ADVISE_SEQUENTIAL:
        padvice = POSIX_FADV_SEQUENTIAL;
        break;
    }

    (void)posix_fadvise(pfile->fd, (off_t)offset, (off_t)size, padvice);
#else
    (void)file;
    (void)offset;
    (void)size;
    (void)advice;
#endif

    return 0;
}

static int io_posix_rename(__attribute__((unused)) mdb_io_t *io, const char *from, const char *to)
{
    return rename(from, to) == 0 ? 0 : io_errno();
}

static int io_posix_unlink(__attribute__((unused)) mdb_io_t *io, const char *path)
{
    return unlink(path) == 0 ? 0 : io_errno();
}

static int io_posix_mkdir(__attribute__((unused)) mdb_io_t *io, const char *path)
{
    return mkdir(path, IO_DIR_MODE) == 0 ? 0 : io_errno();
}

static int io_posix_rmdir(__attribute__((unused)) mdb_io_t *io, const char *path)
{
    if (rmdir(path) == 0)
        return 0;

    /* Some systems say EEXIST for a directory that is not empty */
    int status = io_errno();
    if (status == EEXIST)
        return ENOTEMPTY;

    return status;
}

static int io_posix_sync_dir(__attribute__((unused)) mdb_io_t *io, const char *path)
{
    int fd = -1;
    do {
        fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    } while ((fd < 0) && (errno == EINTR));

    if (fd < 0) {
        int status = io_errno();
        /* A system where a directory cannot be opened (see io.h) */
        if ((status == EACCES) || (status == EISDIR))
            return 0;
        return status;
    }

    int status = io_posix_fsync(fd, false);
    /* A system where a directory cannot be synchronized (see io.h) */
    if ((status == EBADF) || (status == EINVAL))
        status = 0;

    close(fd);

    return status;
}

static int io_posix_list(__attribute__((unused)) mdb_io_t *io, const char *path,
                         mdb_io_list_t *list)
{
    list->num = 0;
    list->entries = NULL;

    DIR *dir = opendir(path);
    if (dir == NULL)
        return io_errno();

    size_t path_len = strlen(path);
    int status = 0;

    while (true) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (entry == NULL) {
            status = errno;
            break;
        }

        const char *name = entry->d_name;
        if ((strcmp(name, ".") == 0) || (strcmp(name, "..") == 0))
            continue;

        /* d_type is not in all the systems, nor in all the file systems */
        size_t name_len = strlen(name);
        char *full = malloc(path_len + 1 + name_len + 1);
        if (full == NULL) {
            status = ENOMEM;
            break;
        }
        memcpy(full, path, path_len);
        full[path_len] = '/';
        memcpy(full + path_len + 1, name, name_len + 1);

        struct stat st;
        bool is_dir = (stat(full, &st) == 0) && S_ISDIR(st.st_mode);
        free(full);

        status = mdb_io_list_add(list, name, is_dir);
        if (status != 0)
            break;
    }

    closedir(dir);

    mdb_io_list_sort(list);

    return status;
}

bool mdb_io_name_number(const char *name, size_t min, uint64_t *value, size_t *digits)
{
    uint64_t number = 0;
    size_t num = 0;

    while (true) {
        char c = name[num];
        uint64_t digit = 0;

        if ((c >= '0') && (c <= '9'))
            digit = (uint64_t)(c - '0');
        else if ((c >= 'a') && (c <= 'f'))
            digit = (uint64_t)(c - 'a') + 10;
        else
            break;

        if (number > (UINT64_MAX >> 4))
            return false;
        number = (number << 4) | digit;
        num++;
    }

    /* only the name that is written for the number: the zeros are the ones
     * that fill its digits */
    if ((num < min) || ((num > min) && (name[0] == '0')))
        return false;

    *value = number;
    *digits = num;

    return true;
}

static int io_posix_free_space(__attribute__((unused)) mdb_io_t *io, const char *path,
                               uint64_t *bytes)
{
    struct statvfs st;

    if (statvfs(path, &st) != 0)
        return io_errno();

    /* what a process that is not root can use */
    *bytes = (uint64_t)st.f_bavail * (uint64_t)st.f_frsize;

    return 0;
}

static const mdb_io_ops_t io_posix_ops = {
    .open = io_posix_open,
    .close = io_posix_close,
    .pread = io_posix_pread,
    .pwrite = io_posix_pwrite,
    .sync = io_posix_sync,
    .size = io_posix_size,
    .truncate = io_posix_truncate,
    .lock = io_posix_lock,
    .advise = io_posix_advise,
    .rename = io_posix_rename,
    .unlink = io_posix_unlink,
    .mkdir = io_posix_mkdir,
    .rmdir = io_posix_rmdir,
    .sync_dir = io_posix_sync_dir,
    .list = io_posix_list,
    .free_space = io_posix_free_space,
};

static mdb_io_t io_posix = {.ops = &io_posix_ops};

mdb_io_t *mdb_io_posix(void)
{
    return &io_posix;
}

int mdb_io_pread_all(mdb_io_file_t *file, void *buf, size_t size, uint64_t offset)
{
    size_t done = 0;

    int status = mdb_io_pread(file, buf, size, offset, &done);
    if (status != 0)
        return status;

    return done == size ? 0 : EBADMSG;
}

void mdb_io_list_free(mdb_io_list_t *list)
{
    if (list == NULL)
        return;

    for (size_t i = 0; i < list->num; i++)
        free(list->entries[i].name);
    sfree(&list->entries);
    list->num = 0;
}

int mdb_io_list_add(mdb_io_list_t *list, const char *name, bool dir)
{
    /* The size of the array is the power of 2 that has its entries */
    if ((list->num & (list->num - 1)) == 0) {
        size_t alloc = list->num == 0 ? 1 : list->num * 2;
        mdb_io_entry_t *entries = realloc(list->entries, alloc * sizeof(*entries));
        if (entries == NULL)
            return ENOMEM;
        list->entries = entries;
    }

    char *copy = strdup(name);
    if (copy == NULL)
        return ENOMEM;

    list->entries[list->num].name = copy;
    list->entries[list->num].dir = dir;
    list->num++;

    return 0;
}

static int io_entry_cmp(const void *a, const void *b)
{
    const mdb_io_entry_t *ea = a;
    const mdb_io_entry_t *eb = b;

    return strcmp(ea->name, eb->name);
}

void mdb_io_list_sort(mdb_io_list_t *list)
{
    if (list->num > 1)
        qsort(list->entries, list->num, sizeof(*list->entries), io_entry_cmp);
}
