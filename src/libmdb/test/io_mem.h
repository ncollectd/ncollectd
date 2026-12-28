/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libmdb/io.h"

/* The implementation of io.h of the tests: a file system in memory that
 * remembers what is durable of every file and of every directory. It is not
 * in the library: the tests link libmdb_iomem.
 *
 * With it a test can:
 *
 * - Cut the power (mdb_io_mem_crash): what is not durable is lost, all of it
 *   or any part, and the code of the library opens what is left.
 * - Do it after every operation, with a hook that is called after each one
 *   and a copy of the file system (mdb_io_mem_clone).
 * - Make an operation fail, do only a part of a write, or not do a
 *   synchronization that returns 0 (mdb_io_mem_fault).
 *
 * What is durable is what io.h says:
 *
 * - The bytes of a file when it is synchronized. Every write and every
 *   change of size after it is remembered, to lose them when the power is
 *   cut.
 * - A name, when its directory is synchronized: the one of the new name for
 *   a rename, that is durable with both names or with none. A name that is
 *   durable in a directory that is not durable in the one that has it is
 *   lost with it.
 * - If a synchronization of a file fails, its bytes that are not durable
 *   never are: the next ones return 0 and do nothing, as it happens in
 *   Linux. The file has to be written again with another name.
 *
 * The paths are the same ones of the system, with '/', and all of them start
 * in the root of the file system: "a/b" and "/a/b" are the same file. ".."
 * is not valid.
 *
 * The functions can be called from several threads.
 */

/* A file system that is empty: only its root, that is durable. Returns NULL
 * if there is no memory. */
mdb_io_t *mdb_io_mem_new(void);

/* Free the file system. All its files have to be closed before. */
void mdb_io_mem_free(mdb_io_t *io);

/* A copy of the file system, with what is durable and what is not, and
 * without its open files, its locks, its hook and its fault. It is what
 * another process finds if this one is killed: with the copy the test can
 * cut the power, or not. Returns NULL if there is no memory. */
mdb_io_t *mdb_io_mem_clone(mdb_io_t *io);

/* What the power cut asks to know what is lost:
 *
 *   MDB_IO_MEM_CHOOSE_NAME   a change of a name that is not durable, of num 2:
 *                            0 it is lost, 1 it is kept. They are asked in
 *                            the order in which they were done.
 *   MDB_IO_MEM_CHOOSE_WRITES how many of the num - 1 changes of a file that
 *                            are not durable, in order, are kept whole: from
 *                            0 to num - 1
 *   MDB_IO_MEM_CHOOSE_TEAR   if the first change that is not kept is a write
 *                            of num bytes, how many of its first bytes are
 *                            written: from 0 to num - 1
 *   MDB_IO_MEM_CHOOSE_HOLE   every change after that one, of num 2: 0 it is
 *                            lost, 1 it is done, so there is a hole before it
 */
typedef enum {
    MDB_IO_MEM_CHOOSE_NAME,
    MDB_IO_MEM_CHOOSE_WRITES,
    MDB_IO_MEM_CHOOSE_TEAR,
    MDB_IO_MEM_CHOOSE_HOLE,
} mdb_io_mem_choice_t;

/* Returns a number from 0 to num - 1. */
typedef uint32_t (*mdb_io_mem_choose_t)(void *ctx, mdb_io_mem_choice_t choice, uint32_t num);

/* Cut the power: every thing that is not durable is lost or kept as choose
 * says, and after it all that is left is durable. With choose NULL all of
 * it is lost. The files of the file system have to be closed: it is done
 * with a copy. Returns 0, EBUSY if there are open files or ENOMEM. */
int mdb_io_mem_crash(mdb_io_t *io, mdb_io_mem_choose_t choose, void *ctx);

/* Chooses at random: ctx is a uint64_t with the state of the generator, that
 * is not 0. */
uint32_t mdb_io_mem_choose_random(void *ctx, mdb_io_mem_choice_t choice, uint32_t num);

/* Chooses, one after another, all the combinations of what can be lost:
 *
 *     mdb_io_mem_enum_t all = {0};
 *     do {
 *         mdb_io_t *copy = mdb_io_mem_clone(io);
 *         mdb_io_mem_crash(copy, mdb_io_mem_choose_enum, &all);
 *         ...
 *     } while (mdb_io_mem_enum_next(&all));
 *
 * To have less of them, a write is only cut in its first byte, in its half
 * and in its last byte, and there are no holes if holes is not set. If
 * there are more choices than MDB_IO_MEM_ENUM_MAX the ones after them are 0
 * and overflow is set: not all the combinations were done. */
#define MDB_IO_MEM_ENUM_MAX 64

typedef struct {
    bool holes;
    bool overflow;
    uint32_t pos;
    uint32_t len;
    uint32_t num[MDB_IO_MEM_ENUM_MAX];
    uint32_t value[MDB_IO_MEM_ENUM_MAX];
} mdb_io_mem_enum_t;

uint32_t mdb_io_mem_choose_enum(void *ctx, mdb_io_mem_choice_t choice, uint32_t num);

/* Go to the next combination. Returns false if all of them are done. */
bool mdb_io_mem_enum_next(mdb_io_mem_enum_t *all);

/* The operations that are counted, the ones that can fail. */
typedef enum {
    MDB_IO_MEM_OPEN,
    MDB_IO_MEM_PREAD,
    MDB_IO_MEM_PWRITE,
    MDB_IO_MEM_SYNC,
    MDB_IO_MEM_TRUNCATE,
    MDB_IO_MEM_LOCK,
    MDB_IO_MEM_RENAME,
    MDB_IO_MEM_UNLINK,
    MDB_IO_MEM_MKDIR,
    MDB_IO_MEM_RMDIR,
    MDB_IO_MEM_SYNC_DIR,
    MDB_IO_MEM_LIST,
} mdb_io_mem_kind_t;

const char *mdb_io_mem_kind_name(mdb_io_mem_kind_t kind);

/* True if the operation can change what is on the disk. */
bool mdb_io_mem_kind_writes(mdb_io_mem_kind_t kind);

typedef struct {
    uint64_t number;        /* from 1, since the file system was created */
    mdb_io_mem_kind_t kind;
    const char *path;       /* of the file or the directory; the new one of a rename */
    int status;             /* what the operation returned */
} mdb_io_mem_op_t;

/* A function that is called after every operation that is counted, also if
 * it failed. It can use the file system, and what it does is not counted nor
 * reported to it. NULL to not have one. */
typedef void (*mdb_io_mem_hook_t)(void *ctx, mdb_io_t *io, const mdb_io_mem_op_t *op);

void mdb_io_mem_hook(mdb_io_t *io, mdb_io_mem_hook_t hook, void *ctx);

/* What happens to the operation of a fault:
 *
 *   MDB_IO_MEM_FAULT_ERROR  it fails with the error and does nothing
 *   MDB_IO_MEM_FAULT_SHORT  a write of more than a byte writes its first half
 *                           and fails with the error; the other operations
 *                           as MDB_IO_MEM_FAULT_ERROR
 *   MDB_IO_MEM_FAULT_SKIP   a synchronization, of a file or of a directory,
 *                           is not done and returns 0: it is to see that a
 *                           test notices that it is missing. The other
 *                           operations are done.
 */
typedef enum {
    MDB_IO_MEM_FAULT_ERROR,
    MDB_IO_MEM_FAULT_SHORT,
    MDB_IO_MEM_FAULT_SKIP,
} mdb_io_mem_fault_t;

/* Set the fault of the file system, that has only one: the operation number
 * after, counting from this call the ones that are counted, has it: 1 is the
 * next one, and 0 removes the fault. With sticky all the operations after
 * that one fail with the error too: the disk does not work anymore. */
void mdb_io_mem_fault(mdb_io_t *io, uint64_t after, mdb_io_mem_fault_t fault, int error,
                      bool sticky);

/* True if the fault was reached. */
bool mdb_io_mem_fault_fired(mdb_io_t *io);

/* Number of operations that were counted since the file system was
 * created. */
uint64_t mdb_io_mem_ops(mdb_io_t *io);

/* Number of open files. */
size_t mdb_io_mem_open_files(mdb_io_t *io);

/* The bytes that mdb_io_free_space says that can still be written: all the
 * ones of a uint64_t until it is set. The file system does not use them:
 * a write never fails because of them. */
void mdb_io_mem_set_free_space(mdb_io_t *io, uint64_t bytes);

/* Number of changes that are not durable: the ones of names, and the files
 * that can be seen with bytes that are not synchronized. */
size_t mdb_io_mem_pending(mdb_io_t *io);
