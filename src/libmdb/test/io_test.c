// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/io.h"
#include "libmdb/test/io_mem.h"
#include "libtest/testing.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The path of a name in the directory of the test: every call has its own
 * buffer, of the eight last ones. */
static const char *in(const char *base, const char *name)
{
    static char bufs[8][512];
    static unsigned int next;

    char *buf = bufs[next++ % 8];
    snprintf(buf, sizeof(bufs[0]), "%s/%s", base, name);

    return buf;
}

/* Write a file that is new: its bytes are not synchronized. */
static int put_file(mdb_io_t *io, const char *path, const char *text, bool sync)
{
    mdb_io_file_t *file = NULL;

    int status = mdb_io_open(io, path, MDB_IO_WRITE | MDB_IO_CREATE | MDB_IO_TRUNC, &file);
    if (status != 0)
        return status;

    status = mdb_io_pwrite(file, text, strlen(text), 0);
    if ((status == 0) && sync)
        status = mdb_io_sync(file);

    int cstatus = mdb_io_close(file);

    return status != 0 ? status : cstatus;
}

/* The bytes of a file as a string in buf: "<errno>" with its number if it
 * cannot be read. The bytes that are 0 are read as '.'. */
static const char *get_file_buf(mdb_io_t *io, const char *path, char *buf, size_t buf_size)
{
    mdb_io_file_t *file = NULL;

    int status = mdb_io_open(io, path, MDB_IO_READ, &file);
    if (status != 0) {
        snprintf(buf, buf_size, "<%d>", status);
        return buf;
    }

    size_t done = 0;
    status = mdb_io_pread(file, buf, buf_size - 1, 0, &done);
    mdb_io_close(file);
    if (status != 0) {
        snprintf(buf, buf_size, "<%d>", status);
        return buf;
    }

    for (size_t i = 0; i < done; i++) {
        if (buf[i] == '\0')
            buf[i] = '.';
    }
    buf[done] = '\0';

    return buf;
}

/* The same in a buffer of the eight last calls: not for several threads. */
static const char *get_file(mdb_io_t *io, const char *path)
{
    static char bufs[8][256];
    static unsigned int next;

    return get_file_buf(io, path, bufs[next++ % 8], sizeof(bufs[0]));
}

static bool exists(mdb_io_t *io, const char *path)
{
    mdb_io_file_t *file = NULL;

    if (mdb_io_open(io, path, MDB_IO_READ, &file) != 0)
        return false;

    mdb_io_close(file);

    return true;
}

/* The names of a directory in a string: "a b/ c", with '/' after the
 * directories. */
static const char *names(mdb_io_t *io, const char *path)
{
    static char bufs[8][512];
    static unsigned int next;

    char *buf = bufs[next++ % 8];
    mdb_io_list_t list = {0};

    int status = mdb_io_list(io, path, &list);
    if (status != 0) {
        snprintf(buf, sizeof(bufs[0]), "<%d>", status);
        mdb_io_list_free(&list);
        return buf;
    }

    size_t len = 0;
    buf[0] = '\0';
    for (size_t i = 0; i < list.num; i++) {
        int n = snprintf(buf + len, sizeof(bufs[0]) - len, "%s%s%s", i > 0 ? " " : "",
                         list.entries[i].name, list.entries[i].dir ? "/" : "");
        if ((n < 0) || ((size_t)n >= (sizeof(bufs[0]) - len)))
            break;
        len += (size_t)n;
    }

    mdb_io_list_free(&list);

    return buf;
}

/* What both implementations do: the files */
static int check_files(mdb_io_t *io, const char *base)
{
    mdb_io_file_t *file = NULL;
    uint8_t buf[64];
    uint64_t size = 99;
    size_t done = 99;

    /* a file that does not exist */
    EXPECT_EQ_INT(ENOENT, mdb_io_open(io, in(base, "none"), MDB_IO_READ, &file));
    OK(file == NULL);
    EXPECT_EQ_INT(ENOENT, mdb_io_open(io, in(base, "none"), MDB_IO_WRITE, &file));
    EXPECT_EQ_INT(ENOENT, mdb_io_open(io, in(base, "nodir/none"), MDB_IO_WRITE | MDB_IO_CREATE,
                                      &file));
    EXPECT_EQ_INT(ENOENT, mdb_io_unlink(io, in(base, "none")));
    EXPECT_EQ_INT(0, mdb_io_close(NULL));

    /* a new file is empty */
    EXPECT_EQ_INT(0, mdb_io_open(io, in(base, "f"), MDB_IO_WRITE | MDB_IO_CREATE | MDB_IO_EXCL,
                                 &file));
    OK(file != NULL);
    EXPECT_EQ_INT(0, mdb_io_size(file, &size));
    EXPECT_EQ_UINT64(0, size);
    EXPECT_EQ_INT(0, mdb_io_pread(file, buf, sizeof(buf), 0, &done));
    EXPECT_EQ_INT(0, done);
    EXPECT_EQ_INT(EBADMSG, mdb_io_pread_all(file, buf, 1, 0));
    EXPECT_EQ_INT(0, mdb_io_pread_all(file, buf, 0, 0));

    /* write, and read what is there */
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "0123456789", 10, 0));
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "", 0, 100));
    EXPECT_EQ_INT(0, mdb_io_size(file, &size));
    EXPECT_EQ_UINT64(10, size);
    memset(buf, 'x', sizeof(buf));
    EXPECT_EQ_INT(0, mdb_io_pread(file, buf, sizeof(buf), 0, &done));
    EXPECT_EQ_INT(10, done);
    OK(memcmp(buf, "0123456789x", 11) == 0);
    EXPECT_EQ_INT(0, mdb_io_pread(file, buf, 4, 3, &done));
    EXPECT_EQ_INT(4, done);
    OK(memcmp(buf, "3456", 4) == 0);
    EXPECT_EQ_INT(0, mdb_io_pread(file, buf, 4, 8, &done));
    EXPECT_EQ_INT(2, done);
    EXPECT_EQ_INT(0, mdb_io_pread(file, buf, 4, 10, &done));
    EXPECT_EQ_INT(0, done);
    EXPECT_EQ_INT(0, mdb_io_pread(file, buf, 4, 1000, &done));
    EXPECT_EQ_INT(0, done);
    EXPECT_EQ_INT(0, mdb_io_pread_all(file, buf, 10, 0));
    EXPECT_EQ_INT(EBADMSG, mdb_io_pread_all(file, buf, 11, 0));
    EXPECT_EQ_INT(EBADMSG, mdb_io_pread_all(file, buf, 4, 8));

    /* in the middle, and after the end: what is between is zeros */
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "ab", 2, 4));
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "yz", 2, 14));
    EXPECT_EQ_INT(0, mdb_io_sync(file));
    EXPECT_EQ_INT(0, mdb_io_advise(file, 0, 0, MDB_IO_ADVISE_SEQUENTIAL));
    EXPECT_EQ_INT(0, mdb_io_advise(file, 0, 8, MDB_IO_ADVISE_WILLNEED));
    EXPECT_EQ_INT(0, mdb_io_advise(file, 0, 8, MDB_IO_ADVISE_DONTNEED));
    EXPECT_EQ_INT(0, mdb_io_close(file));
    EXPECT_EQ_STR("0123ab6789....yz", get_file(io, in(base, "f")));

    /* it exists */
    EXPECT_EQ_INT(EEXIST, mdb_io_open(io, in(base, "f"),
                                      MDB_IO_WRITE | MDB_IO_CREATE | MDB_IO_EXCL, &file));
    OK(file == NULL);

    /* the size: what is after it is lost, and the new part is zeros */
    EXPECT_EQ_INT(0, mdb_io_open(io, in(base, "f"), MDB_IO_WRITE | MDB_IO_CREATE, &file));
    EXPECT_EQ_INT(0, mdb_io_truncate(file, 6));
    EXPECT_EQ_INT(0, mdb_io_size(file, &size));
    EXPECT_EQ_UINT64(6, size);
    EXPECT_EQ_INT(0, mdb_io_truncate(file, 9));
    EXPECT_EQ_INT(0, mdb_io_truncate(file, 9));
    EXPECT_EQ_INT(0, mdb_io_close(file));
    EXPECT_EQ_STR("0123ab...", get_file(io, in(base, "f")));

    /* a file that is opened to read is not written */
    EXPECT_EQ_INT(0, mdb_io_open(io, in(base, "f"), MDB_IO_READ, &file));
    OK(mdb_io_pwrite(file, "no", 2, 0) != 0);
    OK(mdb_io_truncate(file, 0) != 0);
    EXPECT_EQ_INT(0, mdb_io_close(file));
    EXPECT_EQ_STR("0123ab...", get_file(io, in(base, "f")));

    /* open it empty */
    EXPECT_EQ_INT(0, mdb_io_open(io, in(base, "f"), MDB_IO_WRITE | MDB_IO_TRUNC, &file));
    EXPECT_EQ_INT(0, mdb_io_size(file, &size));
    EXPECT_EQ_UINT64(0, size);
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "new", 3, 0));
    EXPECT_EQ_INT(0, mdb_io_close(file));
    EXPECT_EQ_STR("new", get_file(io, in(base, "f")));

    /* two open files of the same file see the same bytes */
    mdb_io_file_t *other = NULL;
    EXPECT_EQ_INT(0, mdb_io_open(io, in(base, "f"), MDB_IO_WRITE, &file));
    EXPECT_EQ_INT(0, mdb_io_open(io, in(base, "f"), MDB_IO_READ, &other));
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "NEWER", 5, 0));
    EXPECT_EQ_INT(0, mdb_io_pread_all(other, buf, 5, 0));
    OK(memcmp(buf, "NEWER", 5) == 0);

    /* a file that is deleted is read by the ones that have it open */
    EXPECT_EQ_INT(0, mdb_io_unlink(io, in(base, "f")));
    OK(!exists(io, in(base, "f")));
    EXPECT_EQ_INT(0, mdb_io_pread_all(other, buf, 5, 0));
    EXPECT_EQ_INT(0, mdb_io_close(file));
    EXPECT_EQ_INT(0, mdb_io_close(other));
    EXPECT_EQ_INT(ENOENT, mdb_io_unlink(io, in(base, "f")));

    return 0;
}

/* What both implementations do: the names */
static int check_names(mdb_io_t *io, const char *base)
{
    mdb_io_file_t *file = NULL;
    mdb_io_list_t list = {0};

    EXPECT_EQ_STR("", names(io, base));
    EXPECT_EQ_INT(ENOENT, mdb_io_list(io, in(base, "none"), &list));
    mdb_io_list_free(&list);
    mdb_io_list_free(&list);
    mdb_io_list_free(NULL);
    EXPECT_EQ_INT(ENOENT, mdb_io_sync_dir(io, in(base, "none")));

    /* directories */
    EXPECT_EQ_INT(0, mdb_io_mkdir(io, in(base, "tmp")));
    EXPECT_EQ_INT(EEXIST, mdb_io_mkdir(io, in(base, "tmp")));
    EXPECT_EQ_INT(0, mdb_io_mkdir(io, in(base, "data")));
    EXPECT_EQ_INT(ENOENT, mdb_io_mkdir(io, in(base, "none/sub")));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, base));
    EXPECT_EQ_INT(0, put_file(io, in(base, "b"), "bb", true));
    EXPECT_EQ_INT(EEXIST, mdb_io_mkdir(io, in(base, "b")));
    EXPECT_EQ_INT(0, put_file(io, in(base, "a"), "aa", true));
    EXPECT_EQ_STR("a b data/ tmp/", names(io, base));
    OK(mdb_io_open(io, in(base, "tmp"), MDB_IO_WRITE, &file) != 0);
    OK(file == NULL);
    OK(mdb_io_unlink(io, in(base, "tmp")) != 0);
    EXPECT_EQ_INT(ENOTDIR, mdb_io_rmdir(io, in(base, "a")));
    EXPECT_EQ_INT(ENOTDIR, mdb_io_list(io, in(base, "a"), &list));
    mdb_io_list_free(&list);

    /* a file is written with another name and renamed, also to another
     * directory */
    EXPECT_EQ_INT(0, put_file(io, in(base, "tmp/x"), "one", true));
    EXPECT_EQ_INT(0, mdb_io_rename(io, in(base, "tmp/x"), in(base, "data/x")));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, in(base, "data")));
    EXPECT_EQ_STR("", names(io, in(base, "tmp")));
    EXPECT_EQ_STR("x", names(io, in(base, "data")));
    EXPECT_EQ_STR("one", get_file(io, in(base, "data/x")));
    EXPECT_EQ_INT(ENOENT, mdb_io_rename(io, in(base, "tmp/x"), in(base, "data/y")));
    EXPECT_EQ_INT(ENOENT, mdb_io_rename(io, in(base, "data/x"), in(base, "none/x")));

    /* the new name replaces a file that has it */
    EXPECT_EQ_INT(0, put_file(io, in(base, "tmp/x"), "two", true));
    EXPECT_EQ_INT(0, mdb_io_rename(io, in(base, "tmp/x"), in(base, "data/x")));
    EXPECT_EQ_STR("two", get_file(io, in(base, "data/x")));
    EXPECT_EQ_STR("x", names(io, in(base, "data")));
    EXPECT_EQ_INT(0, mdb_io_rename(io, in(base, "data/x"), in(base, "data/x")));
    EXPECT_EQ_STR("two", get_file(io, in(base, "data/x")));
    EXPECT_EQ_INT(0, mdb_io_rename(io, in(base, "a"), in(base, "c")));
    EXPECT_EQ_STR("b c data/ tmp/", names(io, base));

    /* a directory is renamed with what it has */
    EXPECT_EQ_INT(0, mdb_io_rename(io, in(base, "data"), in(base, "old")));
    EXPECT_EQ_STR("two", get_file(io, in(base, "old/x")));
    EXPECT_EQ_STR("b c old/ tmp/", names(io, base));

    /* only a directory that is empty is deleted */
    EXPECT_EQ_INT(ENOTEMPTY, mdb_io_rmdir(io, in(base, "old")));
    EXPECT_EQ_INT(0, mdb_io_unlink(io, in(base, "old/x")));
    EXPECT_EQ_INT(0, mdb_io_rmdir(io, in(base, "old")));
    EXPECT_EQ_INT(ENOENT, mdb_io_rmdir(io, in(base, "old")));
    EXPECT_EQ_INT(0, mdb_io_rmdir(io, in(base, "tmp")));
    EXPECT_EQ_INT(0, mdb_io_unlink(io, in(base, "b")));
    EXPECT_EQ_INT(0, mdb_io_unlink(io, in(base, "c")));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, base));
    EXPECT_EQ_STR("", names(io, base));

    return 0;
}

/* What both implementations do: the lock */
static int check_lock(mdb_io_t *io, const char *base, bool per_file)
{
    mdb_io_file_t *first = NULL;
    mdb_io_file_t *second = NULL;

    EXPECT_EQ_INT(0, mdb_io_open(io, in(base, "LOCK"), MDB_IO_WRITE | MDB_IO_CREATE, &first));
    EXPECT_EQ_INT(0, mdb_io_open(io, in(base, "LOCK"), MDB_IO_WRITE | MDB_IO_CREATE, &second));

    EXPECT_EQ_INT(0, mdb_io_lock(first));
    EXPECT_EQ_INT(0, mdb_io_lock(first));

    /* The lock of fcntl is of the process: both files are of this one */
    if (per_file) {
        EXPECT_EQ_INT(EWOULDBLOCK, mdb_io_lock(second));
        EXPECT_EQ_INT(0, mdb_io_close(first));
        EXPECT_EQ_INT(0, mdb_io_lock(second));
        EXPECT_EQ_INT(0, mdb_io_close(second));
    } else {
        EXPECT_EQ_INT(0, mdb_io_close(second));
        EXPECT_EQ_INT(0, mdb_io_close(first));
    }

    EXPECT_EQ_INT(0, mdb_io_unlink(io, in(base, "LOCK")));

    return 0;
}

/* The lock is of the open file: another process does not take it */
static int check_lock_process(const char *base)
{
    mdb_io_t *io = mdb_io_posix();
    mdb_io_file_t *file = NULL;

    EXPECT_EQ_INT(0, mdb_io_open(io, in(base, "LOCK"), MDB_IO_WRITE | MDB_IO_CREATE, &file));
    EXPECT_EQ_INT(0, mdb_io_lock(file));

    fflush(stdout);
    pid_t pid = fork();
    OK(pid >= 0);
    if (pid == 0) {
        /* 0 if the lock is not taken, as it has to be */
        mdb_io_file_t *other = NULL;
        int status = mdb_io_open(io, in(base, "LOCK"), MDB_IO_WRITE, &other);
        if (status == 0)
            status = mdb_io_lock(other) == EWOULDBLOCK ? 0 : 1;
        _exit(status == 0 ? 0 : 1);
    }

    int wstatus = 0;
    OK(waitpid(pid, &wstatus, 0) == pid);
    OK(WIFEXITED(wstatus));
    EXPECT_EQ_INT(0, WEXITSTATUS(wstatus));

    EXPECT_EQ_INT(0, mdb_io_close(file));
    EXPECT_EQ_INT(0, mdb_io_unlink(io, in(base, "LOCK")));

    return 0;
}

DEF_TEST(posix)
{
    char base[] = "io_test.XXXXXX";
    OK(mkdtemp(base) != NULL);

    mdb_io_t *io = mdb_io_posix();
    OK(io != NULL);
    OK(io == mdb_io_posix());

    int status = check_files(io, base);
    if (status == 0)
        status = check_names(io, base);
#ifdef HAVE_FLOCK
    if (status == 0)
        status = check_lock(io, base, true);
#else
    if (status == 0)
        status = check_lock(io, base, false);
#endif
    if (status == 0)
        status = check_lock_process(base);

    /* the free space of its file system: some bytes, and of a directory
     * that is there */
    uint64_t free_bytes = 0;
    EXPECT_EQ_INT(0, mdb_io_free_space(io, base, &free_bytes));
    OK(free_bytes > 0);
    EXPECT_EQ_INT(ENOENT, mdb_io_free_space(io, in(base, "none"), &free_bytes));

    /* what a failed check left */
    mdb_io_list_t list = {0};
    if (mdb_io_list(io, base, &list) == 0) {
        for (size_t i = 0; i < list.num; i++) {
            mdb_io_list_t sub = {0};
            if (list.entries[i].dir && (mdb_io_list(io, in(base, list.entries[i].name), &sub) == 0)) {
                for (size_t j = 0; j < sub.num; j++) {
                    char name[512];
                    snprintf(name, sizeof(name), "%s/%s", list.entries[i].name, sub.entries[j].name);
                    mdb_io_unlink(io, in(base, name));
                }
            }
            mdb_io_list_free(&sub);
            if (list.entries[i].dir)
                mdb_io_rmdir(io, in(base, list.entries[i].name));
            else
                mdb_io_unlink(io, in(base, list.entries[i].name));
        }
    }
    mdb_io_list_free(&list);

    EXPECT_EQ_INT(0, mdb_io_rmdir(io, base));
    EXPECT_EQ_INT(0, status);

    return 0;
}

DEF_TEST(mem)
{
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);

    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "base"));
    EXPECT_EQ_INT(0, check_files(io, "base"));
    EXPECT_EQ_INT(0, check_names(io, "base"));
    EXPECT_EQ_INT(0, check_lock(io, "base", true));
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));

    /* the free space is the one that the test says, and it is not an
     * operation that is counted */
    uint64_t free_bytes = 0;
    uint64_t counted = mdb_io_mem_ops(io);
    EXPECT_EQ_INT(0, mdb_io_free_space(io, "base", &free_bytes));
    EXPECT_EQ_UINT64(UINT64_MAX, free_bytes);
    mdb_io_mem_set_free_space(io, 4096);
    EXPECT_EQ_INT(0, mdb_io_free_space(io, "base", &free_bytes));
    EXPECT_EQ_UINT64(4096, free_bytes);
    EXPECT_EQ_UINT64(counted, mdb_io_mem_ops(io));

    /* the paths start in the root */
    EXPECT_EQ_INT(0, put_file(io, "/base/f", "abc", false));
    EXPECT_EQ_STR("abc", get_file(io, "base/f"));
    EXPECT_EQ_STR("abc", get_file(io, "//base/./f"));
    EXPECT_EQ_STR("abc", get_file(io, "./base//f/"));
    EXPECT_EQ_STR("base/", names(io, "/"));
    EXPECT_EQ_STR("base/", names(io, ""));
    EXPECT_EQ_STR("base/", names(io, "."));
    EXPECT_EQ_STR("f", names(io, "/base/"));
    OK(!exists(io, "base/../base/f"));
    OK(!exists(io, "f"));
    OK(!exists(io, "base/f/g"));
    EXPECT_EQ_INT(ENOTDIR, mdb_io_mkdir(io, "base/f/g"));
    EXPECT_EQ_INT(EINVAL, mdb_io_mkdir(io, "base/.."));
    OK(mdb_io_rmdir(io, "/") != 0);
    OK(mdb_io_rename(io, "base", "base/sub") != 0);
    OK(mdb_io_rename(io, "/", "other") != 0);
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    EXPECT_EQ_INT(ENOTDIR, mdb_io_sync_dir(io, "base/f"));

    mdb_io_mem_free(io);
    mdb_io_mem_free(NULL);

    return 0;
}

/* What is left after the power is cut with all that is not durable lost: a
 * copy of the file system, that is freed by the caller. */
static mdb_io_t *crash(mdb_io_t *io)
{
    mdb_io_t *copy = mdb_io_mem_clone(io);
    if (copy == NULL)
        return NULL;

    if (mdb_io_mem_crash(copy, NULL, NULL) != 0) {
        mdb_io_mem_free(copy);
        return NULL;
    }

    return copy;
}

/* The bytes of a file are durable when it is synchronized, and its name
 * when its directory is */
DEF_TEST(durable)
{
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    EXPECT_EQ_INT(0, mdb_io_mem_pending(io));

    /* nothing is durable */
    EXPECT_EQ_INT(0, put_file(io, "a", "aaaa", false));
    EXPECT_EQ_INT(2, mdb_io_mem_pending(io));
    mdb_io_t *after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("", names(after, "/"));
    EXPECT_EQ_INT(0, mdb_io_mem_pending(after));
    mdb_io_mem_free(after);

    /* the name, and not the bytes: the file is empty */
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    EXPECT_EQ_INT(1, mdb_io_mem_pending(io));
    after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("a", names(after, "/"));
    EXPECT_EQ_STR("", get_file(after, "a"));
    mdb_io_mem_free(after);

    /* the bytes, and not the name: the file is not there */
    EXPECT_EQ_INT(0, put_file(io, "b", "bbbb", true));
    EXPECT_EQ_INT(2, mdb_io_mem_pending(io));
    after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("a", names(after, "/"));
    mdb_io_mem_free(after);

    /* both of them */
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("a b", names(after, "/"));
    EXPECT_EQ_STR("bbbb", get_file(after, "b"));
    EXPECT_EQ_STR("", get_file(after, "a"));
    mdb_io_mem_free(after);

    /* what was written after the synchronization is lost, and what was
     * before it is not: also a change of the size */
    mdb_io_file_t *file = NULL;
    EXPECT_EQ_INT(0, mdb_io_open(io, "b", MDB_IO_WRITE, &file));
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "BB", 2, 1));
    EXPECT_EQ_INT(0, mdb_io_truncate(file, 3));
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "cccc", 4, 3));
    EXPECT_EQ_STR("bBBcccc", get_file(io, "b"));
    after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("bbbb", get_file(after, "b"));
    mdb_io_mem_free(after);

    EXPECT_EQ_INT(0, mdb_io_sync(file));
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "dd", 2, 7));
    after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("bBBcccc", get_file(after, "b"));
    mdb_io_mem_free(after);

    /* the copy is another file system: the file is still here, with all */
    EXPECT_EQ_STR("bBBccccdd", get_file(io, "b"));
    EXPECT_EQ_INT(0, mdb_io_close(file));

    /* a file that is deleted is there until its directory is synchronized */
    EXPECT_EQ_INT(0, mdb_io_unlink(io, "b"));
    OK(!exists(io, "b"));
    after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("bBBcccc", get_file(after, "b"));
    mdb_io_mem_free(after);

    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("a", names(after, "/"));
    mdb_io_mem_free(after);

    /* with open files the power is not cut: it is done with a copy */
    EXPECT_EQ_INT(0, mdb_io_open(io, "a", MDB_IO_READ, &file));
    EXPECT_EQ_INT(1, mdb_io_mem_open_files(io));
    EXPECT_EQ_INT(EBUSY, mdb_io_mem_crash(io, NULL, NULL));
    EXPECT_EQ_INT(0, mdb_io_close(file));
    EXPECT_EQ_INT(0, mdb_io_mem_crash(io, NULL, NULL));
    EXPECT_EQ_STR("", get_file(io, "a"));
    EXPECT_EQ_INT(0, mdb_io_mem_pending(io));

    mdb_io_mem_free(io);

    return 0;
}

/* A directory that is new is durable when the one that has it is
 * synchronized: what it has is lost with it */
DEF_TEST(durable_dir)
{
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);

    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "data"));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));

    /* the file is durable in its directory, that is not */
    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "data/day"));
    EXPECT_EQ_INT(0, put_file(io, "data/day/f", "points", true));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "data/day"));
    mdb_io_t *after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("", names(after, "data"));
    OK(!exists(after, "data/day/f"));
    mdb_io_mem_free(after);

    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "data"));
    after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("day/", names(after, "data"));
    EXPECT_EQ_STR("points", get_file(after, "data/day/f"));
    mdb_io_mem_free(after);

    /* a directory that is deleted, and one that is renamed */
    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "data/old"));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "data"));
    EXPECT_EQ_INT(0, mdb_io_rmdir(io, "data/old"));
    EXPECT_EQ_INT(0, mdb_io_rename(io, "data/day", "data/night"));
    after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("day/ old/", names(after, "data"));
    mdb_io_mem_free(after);

    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "data"));
    after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("night/", names(after, "data"));
    EXPECT_EQ_STR("points", get_file(after, "data/night/f"));
    mdb_io_mem_free(after);

    mdb_io_mem_free(io);

    return 0;
}

/* A file that is renamed is durable with its new name when the directory of
 * that name is synchronized, and then it does not have the old one */
DEF_TEST(durable_rename)
{
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);

    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "tmp"));
    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "data"));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));

    /* the directory of the old name is not the one */
    EXPECT_EQ_INT(0, put_file(io, "tmp/f", "points", true));
    EXPECT_EQ_INT(0, mdb_io_rename(io, "tmp/f", "data/f"));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "tmp"));
    mdb_io_t *after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("", names(after, "data"));
    EXPECT_EQ_STR("f", names(after, "tmp"));
    mdb_io_mem_free(after);

    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "data"));
    EXPECT_EQ_INT(0, mdb_io_mem_pending(io));
    after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("f", names(after, "data"));
    EXPECT_EQ_STR("", names(after, "tmp"));
    EXPECT_EQ_STR("points", get_file(after, "data/f"));
    mdb_io_mem_free(after);

    /* the usual way: the directory of the temporary files is never
     * synchronized, and the file is not left in it */
    EXPECT_EQ_INT(0, put_file(io, "tmp/g", "more", true));
    EXPECT_EQ_INT(0, mdb_io_rename(io, "tmp/g", "tmp/h"));
    EXPECT_EQ_INT(0, mdb_io_rename(io, "tmp/h", "data/g"));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "data"));
    EXPECT_EQ_INT(0, mdb_io_mem_pending(io));
    after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("f g", names(after, "data"));
    EXPECT_EQ_STR("", names(after, "tmp"));
    EXPECT_EQ_STR("more", get_file(after, "data/g"));
    mdb_io_mem_free(after);

    /* a file with the name of one that was renamed is another file */
    EXPECT_EQ_INT(0, put_file(io, "tmp/g", "first", true));
    EXPECT_EQ_INT(0, mdb_io_rename(io, "tmp/g", "data/i"));
    EXPECT_EQ_INT(0, put_file(io, "tmp/g", "second", true));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "data"));
    EXPECT_EQ_INT(1, mdb_io_mem_pending(io));
    after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("f g i", names(after, "data"));
    EXPECT_EQ_STR("first", get_file(after, "data/i"));
    EXPECT_EQ_STR("", names(after, "tmp"));
    mdb_io_mem_free(after);

    mdb_io_mem_free(io);

    return 0;
}

/* All the states that the power cut can leave, as the names of the root and
 * the bytes of its files: "a=xx b=" */
typedef struct {
    size_t num;
    char states[256][128];
    bool overflow;
} states_t;

static int states_cmp(const void *a, const void *b)
{
    return strcmp(a, b);
}

static int all_states(mdb_io_t *io, bool holes, states_t *states)
{
    mdb_io_mem_enum_t all = {.holes = holes};

    states->num = 0;
    states->overflow = false;

    do {
        mdb_io_t *copy = mdb_io_mem_clone(io);
        if (copy == NULL)
            return ENOMEM;

        int status = mdb_io_mem_crash(copy, mdb_io_mem_choose_enum, &all);
        if (status != 0) {
            mdb_io_mem_free(copy);
            return status;
        }

        char state[128] = "";
        size_t len = 0;
        mdb_io_list_t list = {0};
        status = mdb_io_list(copy, "/", &list);
        for (size_t i = 0; (status == 0) && (i < list.num); i++) {
            int n = snprintf(state + len, sizeof(state) - len, "%s%s=%s", i > 0 ? " " : "",
                             list.entries[i].name, get_file(copy, list.entries[i].name));
            if ((n > 0) && ((size_t)n < (sizeof(state) - len)))
                len += (size_t)n;
        }
        mdb_io_list_free(&list);
        mdb_io_mem_free(copy);
        if (status != 0)
            return status;

        /* every state one time */
        bool found = false;
        for (size_t i = 0; i < states->num; i++) {
            if (strcmp(states->states[i], state) == 0)
                found = true;
        }
        if (!found) {
            if (states->num == 256)
                return ENOSPC;
            memcpy(states->states[states->num++], state, sizeof(state));
        }
    } while (mdb_io_mem_enum_next(&all));

    states->overflow = all.overflow;

    qsort(states->states, states->num, sizeof(states->states[0]), states_cmp);

    return 0;
}

/* The states in a string, one per line */
static const char *states_str(const states_t *states)
{
    static char buf[8192];
    size_t len = 0;

    buf[0] = '\0';
    for (size_t i = 0; i < states->num; i++) {
        int n = snprintf(buf + len, sizeof(buf) - len, "%s\n", states->states[i]);
        if ((n < 0) || ((size_t)n >= (sizeof(buf) - len)))
            break;
        len += (size_t)n;
    }

    return buf;
}

/* Any part of what is not durable can be lost */
DEF_TEST(crash_states)
{
    static states_t states;
    mdb_io_file_t *file = NULL;

    /* A file that grows: its end is lost, also in the middle of a write */
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    EXPECT_EQ_INT(0, put_file(io, "w", "aa", true));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    EXPECT_EQ_INT(0, mdb_io_open(io, "w", MDB_IO_WRITE, &file));
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "bbb", 3, 2));
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "c", 1, 5));
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "dd", 2, 6));
    EXPECT_EQ_INT(0, mdb_io_close(file));

    EXPECT_EQ_INT(0, all_states(io, false, &states));
    OK(!states.overflow);
    EXPECT_EQ_STR("w=aa\n"
                  "w=aab\n"
                  "w=aabb\n"
                  "w=aabbb\n"
                  "w=aabbbc\n"
                  "w=aabbbcd\n"
                  "w=aabbbcdd\n", states_str(&states));

    /* A write can also be done when one that was before it is not: the
     * file has zeros in its place, or the bytes that it had */
    EXPECT_EQ_INT(0, all_states(io, true, &states));
    OK(!states.overflow);
    EXPECT_EQ_STR("w=aa\n"
                  "w=aa....dd\n"
                  "w=aa...c\n"
                  "w=aa...cdd\n"
                  "w=aab\n"
                  "w=aab...dd\n"
                  "w=aab..c\n"
                  "w=aab..cdd\n"
                  "w=aabb\n"
                  "w=aabb..dd\n"
                  "w=aabb.c\n"
                  "w=aabb.cdd\n"
                  "w=aabbb\n"
                  "w=aabbb.dd\n"
                  "w=aabbbc\n"
                  "w=aabbbcd\n"
                  "w=aabbbcdd\n", states_str(&states));
    mdb_io_mem_free(io);

    /* A file with another name: if it is not synchronized before it is
     * renamed, its name can be durable without its bytes */
    io = mdb_io_mem_new();
    OK(io != NULL);
    EXPECT_EQ_INT(0, put_file(io, "M", "old", true));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    EXPECT_EQ_INT(0, put_file(io, "M.tmp", "new", false));
    EXPECT_EQ_INT(0, mdb_io_rename(io, "M.tmp", "M"));
    EXPECT_EQ_INT(0, all_states(io, false, &states));
    EXPECT_EQ_STR("M=\n"
                  "M=n\n"
                  "M=ne\n"
                  "M=new\n"
                  "M=old\n"
                  "M=old M.tmp=\n"
                  "M=old M.tmp=n\n"
                  "M=old M.tmp=ne\n"
                  "M=old M.tmp=new\n", states_str(&states));
    mdb_io_mem_free(io);

    /* With the steps of io.h the name always has a file that is whole: the
     * old one or the new one */
    io = mdb_io_mem_new();
    OK(io != NULL);
    EXPECT_EQ_INT(0, put_file(io, "M", "old", true));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    EXPECT_EQ_INT(0, put_file(io, "M.tmp", "new", true));
    EXPECT_EQ_INT(0, all_states(io, false, &states));
    EXPECT_EQ_STR("M=old\n"
                  "M=old M.tmp=new\n", states_str(&states));
    EXPECT_EQ_INT(0, mdb_io_rename(io, "M.tmp", "M"));
    EXPECT_EQ_INT(0, all_states(io, false, &states));
    EXPECT_EQ_STR("M=new\n"
                  "M=old\n"
                  "M=old M.tmp=new\n", states_str(&states));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    EXPECT_EQ_INT(0, all_states(io, false, &states));
    EXPECT_EQ_STR("M=new\n", states_str(&states));
    mdb_io_mem_free(io);

    /* The changes of the names are lost one by one: a file that is created
     * and deleted, and another one that is renamed two times. If only its
     * first rename is lost it has its first name and the last one. */
    io = mdb_io_mem_new();
    OK(io != NULL);
    EXPECT_EQ_INT(0, put_file(io, "a", "1", true));
    EXPECT_EQ_INT(0, mdb_io_rename(io, "a", "b"));
    EXPECT_EQ_INT(0, mdb_io_rename(io, "b", "c"));
    EXPECT_EQ_INT(0, put_file(io, "x", "2", true));
    EXPECT_EQ_INT(0, mdb_io_unlink(io, "x"));
    EXPECT_EQ_INT(0, all_states(io, false, &states));
    EXPECT_EQ_STR("\n"
                  "a=1\n"
                  "a=1 c=1\n"
                  "a=1 c=1 x=2\n"
                  "a=1 x=2\n"
                  "b=1\n"
                  "b=1 x=2\n"
                  "c=1\n"
                  "c=1 x=2\n"
                  "x=2\n", states_str(&states));
    mdb_io_mem_free(io);

    /* The choices at random: only states of the ones before */
    io = mdb_io_mem_new();
    OK(io != NULL);
    EXPECT_EQ_INT(0, put_file(io, "M", "old", true));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    EXPECT_EQ_INT(0, put_file(io, "M.tmp", "new", true));
    EXPECT_EQ_INT(0, mdb_io_rename(io, "M.tmp", "M"));
    uint64_t seed = 0x9e3779b97f4a7c15ULL;
    int seen_old = 0;
    int seen_new = 0;
    for (int i = 0; i < 200; i++) {
        mdb_io_t *copy = mdb_io_mem_clone(io);
        OK1(copy != NULL, "mdb_io_mem_clone");
        OK1(mdb_io_mem_crash(copy, mdb_io_mem_choose_random, &seed) == 0, "mdb_io_mem_crash");
        const char *text = get_file(copy, "M");
        if (strcmp(text, "old") == 0)
            seen_old++;
        else if (strcmp(text, "new") == 0)
            seen_new++;
        mdb_io_mem_free(copy);
    }
    EXPECT_EQ_INT(200, seen_old + seen_new);
    OK(seen_old > 20);
    OK(seen_new > 20);
    mdb_io_mem_free(io);

    return 0;
}

/* The operations that fail */
DEF_TEST(faults)
{
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    mdb_io_file_t *file = NULL;

    EXPECT_EQ_INT(0, put_file(io, "f", "0123456789", true));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    uint64_t ops = mdb_io_mem_ops(io);
    EXPECT_EQ_UINT64(4, ops);

    /* the next operation fails and does nothing, and the ones after it are
     * done */
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, ENOSPC, false);
    OK(!mdb_io_mem_fault_fired(io));
    EXPECT_EQ_INT(ENOSPC, mdb_io_open(io, "g", MDB_IO_WRITE | MDB_IO_CREATE, &file));
    OK(file == NULL);
    OK(mdb_io_mem_fault_fired(io));
    EXPECT_EQ_STR("f", names(io, "/"));
    EXPECT_EQ_INT(0, mdb_io_open(io, "f", MDB_IO_WRITE, &file));

    /* the third one: a write */
    mdb_io_mem_fault(io, 3, MDB_IO_MEM_FAULT_ERROR, EIO, false);
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "a", 1, 0));
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "b", 1, 1));
    OK(!mdb_io_mem_fault_fired(io));
    EXPECT_EQ_INT(EIO, mdb_io_pwrite(file, "cccc", 4, 2));
    OK(mdb_io_mem_fault_fired(io));
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "d", 1, 9));
    EXPECT_EQ_STR("ab2345678d", get_file(io, "f"));

    /* a write that is done in part */
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_SHORT, ENOSPC, false);
    EXPECT_EQ_INT(ENOSPC, mdb_io_pwrite(file, "EEEEEE", 6, 2));
    EXPECT_EQ_STR("abEEE5678d", get_file(io, "f"));
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_SHORT, ENOSPC, false);
    EXPECT_EQ_INT(ENOSPC, mdb_io_pwrite(file, "F", 1, 0));
    EXPECT_EQ_STR("abEEE5678d", get_file(io, "f"));

    /* the other operations that fail: nothing is done */
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_SHORT, EIO, false);
    EXPECT_EQ_INT(EIO, mdb_io_truncate(file, 2));
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, EIO, false);
    uint8_t byte = 0;
    size_t done = 0;
    EXPECT_EQ_INT(EIO, mdb_io_pread(file, &byte, 1, 0, &done));
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, EIO, false);
    EXPECT_EQ_INT(EIO, mdb_io_pread_all(file, &byte, 1, 0));
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, EIO, false);
    EXPECT_EQ_INT(EIO, mdb_io_lock(file));
    EXPECT_EQ_INT(0, mdb_io_lock(file));
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, EACCES, false);
    EXPECT_EQ_INT(EACCES, mdb_io_rename(io, "f", "g"));
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, EACCES, false);
    EXPECT_EQ_INT(EACCES, mdb_io_unlink(io, "f"));
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, ENOSPC, false);
    EXPECT_EQ_INT(ENOSPC, mdb_io_mkdir(io, "d"));
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, EIO, false);
    EXPECT_EQ_INT(EIO, mdb_io_rmdir(io, "d"));
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, EIO, false);
    EXPECT_EQ_INT(EIO, mdb_io_sync_dir(io, "/"));
    mdb_io_list_t list = {0};
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, EIO, false);
    EXPECT_EQ_INT(EIO, mdb_io_list(io, "/", &list));
    mdb_io_list_free(&list);
    EXPECT_EQ_STR("f", names(io, "/"));
    EXPECT_EQ_STR("abEEE5678d", get_file(io, "f"));

    /* the fault is removed */
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, EIO, false);
    mdb_io_mem_fault(io, 0, MDB_IO_MEM_FAULT_ERROR, 0, false);
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "g", 1, 9));
    OK(!mdb_io_mem_fault_fired(io));

    /* A synchronization that fails: the file is never durable, and the
     * next one says that it is */
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, EIO, false);
    EXPECT_EQ_INT(EIO, mdb_io_sync(file));
    EXPECT_EQ_INT(0, mdb_io_sync(file));
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "h", 1, 9));
    EXPECT_EQ_INT(0, mdb_io_sync(file));
    EXPECT_EQ_INT(1, mdb_io_mem_pending(io));
    mdb_io_t *after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("0123456789", get_file(after, "f"));

    /* after the power cut it is a file as the other ones */
    EXPECT_EQ_INT(0, put_file(after, "f", "again", true));
    EXPECT_EQ_INT(0, mdb_io_mem_crash(after, NULL, NULL));
    EXPECT_EQ_STR("again", get_file(after, "f"));
    mdb_io_mem_free(after);
    EXPECT_EQ_INT(0, mdb_io_close(file));

    /* A synchronization that is not done, and returns 0: a file and a
     * directory. The other operations are done. */
    EXPECT_EQ_INT(0, mdb_io_open(io, "s", MDB_IO_WRITE | MDB_IO_CREATE, &file));
    mdb_io_mem_fault(io, 2, MDB_IO_MEM_FAULT_SKIP, 0, false);
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "sync", 4, 0));
    EXPECT_EQ_INT(0, mdb_io_sync(file));
    OK(mdb_io_mem_fault_fired(io));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("", get_file(after, "s"));
    mdb_io_mem_free(after);

    EXPECT_EQ_INT(0, mdb_io_sync(file));
    EXPECT_EQ_INT(0, mdb_io_close(file));
    EXPECT_EQ_INT(0, put_file(io, "t", "name", true));
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_SKIP, 0, false);
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("f s", names(after, "/"));
    EXPECT_EQ_STR("sync", get_file(after, "s"));
    mdb_io_mem_free(after);

    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_SKIP, 0, false);
    EXPECT_EQ_INT(0, put_file(io, "u", "done", false));
    EXPECT_EQ_STR("done", get_file(io, "u"));

    /* The disk that does not work anymore: all fails after the fault */
    mdb_io_mem_fault(io, 2, MDB_IO_MEM_FAULT_ERROR, EIO, true);
    EXPECT_EQ_INT(0, mdb_io_open(io, "f", MDB_IO_WRITE, &file));
    EXPECT_EQ_INT(EIO, mdb_io_pwrite(file, "x", 1, 0));
    EXPECT_EQ_INT(EIO, mdb_io_pwrite(file, "x", 1, 0));
    EXPECT_EQ_INT(EIO, mdb_io_sync(file));
    EXPECT_EQ_INT(EIO, mdb_io_sync_dir(io, "/"));
    EXPECT_EQ_INT(EIO, mdb_io_unlink(io, "f"));
    EXPECT_EQ_INT(0, mdb_io_close(file));
    mdb_io_mem_fault(io, 0, MDB_IO_MEM_FAULT_ERROR, 0, false);
    EXPECT_EQ_STR("f s t u", names(io, "/"));

    /* No synchronization is done after the fault */
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_SKIP, 0, true);
    EXPECT_EQ_INT(0, put_file(io, "v", "lost", true));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("f s", names(after, "/"));
    mdb_io_mem_free(after);

    mdb_io_mem_free(io);

    return 0;
}

typedef struct {
    size_t num;
    char log[1024];
    size_t copies;
    size_t names_after[32];
} hook_ctx_t;

static void hook_log(void *ctx, mdb_io_t *io, const mdb_io_mem_op_t *op)
{
    hook_ctx_t *hook = ctx;
    size_t len = strlen(hook->log);

    snprintf(hook->log + len, sizeof(hook->log) - len, "%" PRIu64 " %s %s %d\n", op->number,
             mdb_io_mem_kind_name(op->kind), op->path, op->status);
    hook->num++;

    /* what the hook does is not counted, nor comes here */
    mdb_io_list_t list = {0};
    if (mdb_io_list(io, "/", &list) != 0)
        hook->num += 1000;
    mdb_io_list_free(&list);

    /* the power is cut after every operation that can change the disk */
    if (!mdb_io_mem_kind_writes(op->kind) || (hook->copies >= 32))
        return;

    mdb_io_t *copy = mdb_io_mem_clone(io);
    if ((copy != NULL) && (mdb_io_mem_crash(copy, NULL, NULL) == 0) &&
        (mdb_io_list(copy, "/", &list) == 0))
        hook->names_after[hook->copies++] = list.num;
    mdb_io_list_free(&list);
    mdb_io_mem_free(copy);
}

/* A function that is called after every operation */
DEF_TEST(hook)
{
    static hook_ctx_t hook;
    memset(&hook, 0, sizeof(hook));

    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    mdb_io_mem_hook(io, hook_log, &hook);

    mdb_io_file_t *file = NULL;
    uint8_t byte = 0;
    size_t done = 0;
    uint64_t size = 0;
    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "tmp"));
    EXPECT_EQ_INT(0, mdb_io_open(io, "tmp/f", MDB_IO_WRITE | MDB_IO_CREATE, &file));
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "abc", 3, 0));
    EXPECT_EQ_INT(0, mdb_io_pread(file, &byte, 1, 0, &done));
    EXPECT_EQ_INT(0, mdb_io_size(file, &size));
    EXPECT_EQ_INT(0, mdb_io_lock(file));
    EXPECT_EQ_INT(0, mdb_io_truncate(file, 2));
    EXPECT_EQ_INT(0, mdb_io_sync(file));
    EXPECT_EQ_INT(0, mdb_io_advise(file, 0, 0, MDB_IO_ADVISE_DONTNEED));
    EXPECT_EQ_INT(0, mdb_io_close(file));
    EXPECT_EQ_INT(0, mdb_io_rename(io, "tmp/f", "f"));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    EXPECT_EQ_INT(ENOENT, mdb_io_unlink(io, "none"));
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, EIO, false);
    EXPECT_EQ_INT(EIO, mdb_io_unlink(io, "f"));
    EXPECT_EQ_INT(EBUSY, mdb_io_rmdir(io, "/"));
    mdb_io_list_t list = {0};
    EXPECT_EQ_INT(0, mdb_io_list(io, "tmp", &list));
    mdb_io_list_free(&list);
    EXPECT_EQ_INT(0, mdb_io_rmdir(io, "tmp"));

    EXPECT_EQ_STR("1 mkdir tmp 0\n"
                  "2 open tmp/f 0\n"
                  "3 pwrite tmp/f 0\n"
                  "4 pread tmp/f 0\n"
                  "5 lock tmp/f 0\n"
                  "6 truncate tmp/f 0\n"
                  "7 sync tmp/f 0\n"
                  "8 rename f 0\n"
                  "9 sync_dir / 0\n"
                  "10 unlink none 2\n"
                  "11 unlink f 5\n"
                  "12 rmdir / 16\n"
                  "13 list tmp 0\n"
                  "14 rmdir tmp 0\n", hook.log);
    EXPECT_EQ_INT(14, hook.num);
    EXPECT_EQ_UINT64(14, mdb_io_mem_ops(io));

    /* the names that were durable after every one of the eleven that can
     * change the disk: none until the root is synchronized, the ninth
     * operation, that is the seventh of them */
    EXPECT_EQ_INT(11, hook.copies);
    for (size_t i = 0; i < 6; i++)
        OK1(hook.names_after[i] == 0, "nothing is durable");
    for (size_t i = 6; i < 11; i++)
        OK1(hook.names_after[i] == 2, "the file and the directory are durable");

    /* without the hook */
    mdb_io_mem_hook(io, NULL, NULL);
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    EXPECT_EQ_INT(14, hook.num);
    EXPECT_EQ_UINT64(15, mdb_io_mem_ops(io));

    /* the copy has the same count, and no hook nor fault */
    mdb_io_mem_hook(io, hook_log, &hook);
    mdb_io_mem_fault(io, 1, MDB_IO_MEM_FAULT_ERROR, EIO, true);
    mdb_io_t *copy = mdb_io_mem_clone(io);
    OK(copy != NULL);
    EXPECT_EQ_UINT64(15, mdb_io_mem_ops(copy));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(copy, "/"));
    EXPECT_EQ_INT(14, hook.num);
    OK(!mdb_io_mem_fault_fired(copy));
    mdb_io_mem_free(copy);

    mdb_io_mem_free(io);

    return 0;
}

/* All the combinations, one time each */
DEF_TEST(enumerate)
{
    mdb_io_mem_enum_t all = {0};
    size_t num = 0;
    uint32_t seen[2][3][4] = {{{0}}};

    do {
        uint32_t a = mdb_io_mem_choose_enum(&all, MDB_IO_MEM_CHOOSE_NAME, 2);
        uint32_t b = mdb_io_mem_choose_enum(&all, MDB_IO_MEM_CHOOSE_WRITES, 3);
        uint32_t c = 0;
        /* a choice that is only made after another one */
        if (b == 1) {
            uint32_t bytes = mdb_io_mem_choose_enum(&all, MDB_IO_MEM_CHOOSE_TEAR, 100);
            c = bytes == 0 ? 0 : bytes == 1 ? 1 : bytes == 50 ? 2 : bytes == 99 ? 3 : 99;
        }
        /* choices that are not made */
        OK1(mdb_io_mem_choose_enum(&all, MDB_IO_MEM_CHOOSE_HOLE, 2) == 0, "no holes");
        OK1(mdb_io_mem_choose_enum(&all, MDB_IO_MEM_CHOOSE_NAME, 1) == 0, "one option");
        OK1((a < 2) && (b < 3) && (c < 4), "choices");
        seen[a][b][c]++;
        num++;
    } while (mdb_io_mem_enum_next(&all));

    EXPECT_EQ_INT(2 * (1 + 4 + 1), num);
    for (size_t a = 0; a < 2; a++) {
        for (size_t b = 0; b < 3; b++) {
            for (size_t c = 0; c < 4; c++)
                OK1(seen[a][b][c] == (((b == 1) || (c == 0)) ? 1U : 0U), "every one a time");
        }
    }
    OK(!all.overflow);

    /* a write of few bytes is cut in all of them */
    memset(&all, 0, sizeof(all));
    num = 0;
    do {
        OK1(mdb_io_mem_choose_enum(&all, MDB_IO_MEM_CHOOSE_TEAR, 3) == num, "bytes");
        num++;
    } while (mdb_io_mem_enum_next(&all));
    EXPECT_EQ_INT(3, num);

    /* with holes */
    memset(&all, 0, sizeof(all));
    all.holes = true;
    num = 0;
    do {
        mdb_io_mem_choose_enum(&all, MDB_IO_MEM_CHOOSE_HOLE, 2);
        mdb_io_mem_choose_enum(&all, MDB_IO_MEM_CHOOSE_HOLE, 2);
        num++;
    } while (mdb_io_mem_enum_next(&all));
    EXPECT_EQ_INT(4, num);

    /* more choices than the ones that are remembered */
    memset(&all, 0, sizeof(all));
    for (size_t i = 0; i < MDB_IO_MEM_ENUM_MAX; i++)
        mdb_io_mem_choose_enum(&all, MDB_IO_MEM_CHOOSE_NAME, 2);
    OK(!all.overflow);
    EXPECT_EQ_INT(0, mdb_io_mem_choose_enum(&all, MDB_IO_MEM_CHOOSE_NAME, 2));
    OK(all.overflow);

    return 0;
}

/* Many files: the ones that nobody has are freed, and the other ones are
 * not */
DEF_TEST(many)
{
    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);

    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "tmp"));
    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "data"));
    EXPECT_EQ_INT(0, put_file(io, "data/keep", "kept", true));
    mdb_io_file_t *open_file = NULL;
    EXPECT_EQ_INT(0, mdb_io_open(io, "tmp/open", MDB_IO_WRITE | MDB_IO_CREATE, &open_file));
    EXPECT_EQ_INT(0, mdb_io_pwrite(open_file, "open", 4, 0));
    EXPECT_EQ_INT(0, mdb_io_unlink(io, "tmp/open"));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "data"));

    int fails = 0;
    for (int i = 0; i < 2000; i++) {
        char tmp[64];
        char path[64];
        char text[64];
        snprintf(tmp, sizeof(tmp), "tmp/%d", i);
        snprintf(path, sizeof(path), "data/%d", i % 7);
        snprintf(text, sizeof(text), "file %d", i);

        if (put_file(io, tmp, text, true) != 0)
            fails++;
        if ((i % 3) == 0) {
            if (mdb_io_unlink(io, tmp) != 0)
                fails++;
        } else if (mdb_io_rename(io, tmp, path) != 0) {
            fails++;
        }
        if (((i % 50) == 0) && (mdb_io_sync_dir(io, "data") != 0))
            fails++;
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_STR("0 1 2 3 4 5 6 keep", names(io, "data"));
    EXPECT_EQ_STR("file 1999", get_file(io, "data/4"));
    EXPECT_EQ_STR("kept", get_file(io, "data/keep"));

    /* the file that is open and has no name */
    uint8_t buf[4];
    EXPECT_EQ_INT(0, mdb_io_pread_all(open_file, buf, 4, 0));
    OK(memcmp(buf, "open", 4) == 0);
    EXPECT_EQ_INT(0, mdb_io_close(open_file));

    /* what was durable the last time, when the file 1950 was written: the
     * last ones before it that were renamed to every name */
    mdb_io_t *after = crash(io);
    OK(after != NULL);
    EXPECT_EQ_STR("0 1 2 3 4 5 6 keep", names(after, "data"));
    EXPECT_EQ_STR("file 1940", get_file(after, "data/1"));
    EXPECT_EQ_STR("file 1943", get_file(after, "data/4"));
    EXPECT_EQ_STR("", names(after, "tmp"));
    mdb_io_mem_free(after);

    mdb_io_mem_free(io);

    return 0;
}

typedef struct {
    mdb_io_t *io;
    int id;
    int fails;
} thread_ctx_t;

static void *thread_files(void *arg)
{
    thread_ctx_t *ctx = arg;

    for (int i = 0; i < 300; i++) {
        char tmp[64];
        char path[64];
        char text[64];
        snprintf(tmp, sizeof(tmp), "tmp/%d-%d", ctx->id, i);
        snprintf(path, sizeof(path), "data/%d", ctx->id);
        snprintf(text, sizeof(text), "thread %d file %d", ctx->id, i);

        if (put_file(ctx->io, tmp, text, true) != 0)
            ctx->fails++;
        if (mdb_io_rename(ctx->io, tmp, path) != 0)
            ctx->fails++;
        if (mdb_io_sync_dir(ctx->io, "data") != 0)
            ctx->fails++;
        char buf[64];
        if (strcmp(get_file_buf(ctx->io, "data/shared", buf, sizeof(buf)), "shared") != 0)
            ctx->fails++;

        mdb_io_t *copy = mdb_io_mem_clone(ctx->io);
        if ((copy == NULL) || (mdb_io_mem_crash(copy, NULL, NULL) != 0))
            ctx->fails++;
        mdb_io_mem_free(copy);
    }

    return NULL;
}

/* Several threads */
DEF_TEST(threads)
{
    enum { THREADS = 4 };
    pthread_t threads[THREADS];
    thread_ctx_t ctx[THREADS];

    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "tmp"));
    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "data"));
    EXPECT_EQ_INT(0, mdb_io_sync_dir(io, "/"));
    EXPECT_EQ_INT(0, put_file(io, "data/shared", "shared", true));

    for (int i = 0; i < THREADS; i++) {
        ctx[i] = (thread_ctx_t){.io = io, .id = i};
        OK(pthread_create(&threads[i], NULL, thread_files, &ctx[i]) == 0);
    }

    for (int i = 0; i < THREADS; i++) {
        OK(pthread_join(threads[i], NULL) == 0);
        EXPECT_EQ_INT(0, ctx[i].fails);
    }

    /* every thread: a file, its rename, the directory, and a file read */
    EXPECT_EQ_UINT64(3 + 3 + THREADS * 300 * (3 + 1 + 1 + 2), mdb_io_mem_ops(io));
    EXPECT_EQ_STR("0 1 2 3 shared", names(io, "data"));
    EXPECT_EQ_STR("thread 2 file 299", get_file(io, "data/2"));
    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));

    mdb_io_mem_free(io);

    return 0;
}

int main(void)
{
    RUN_TEST(posix);
    RUN_TEST(mem);
    RUN_TEST(durable);
    RUN_TEST(durable_dir);
    RUN_TEST(durable_rename);
    RUN_TEST(crash_states);
    RUN_TEST(faults);
    RUN_TEST(hook);
    RUN_TEST(enumerate);
    RUN_TEST(many);
    RUN_TEST(threads);

    END_TEST;
}
