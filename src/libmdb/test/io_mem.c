// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/test/io_mem.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

typedef struct mem_node_s mem_node_t;
typedef struct mem_file_s mem_file_t;

typedef struct {
    char *name;
    mem_node_t *node;
} mem_name_t;

/* The names of a directory. */
typedef struct {
    size_t num;
    size_t alloc;
    mem_name_t *names;
} mem_dir_t;

typedef struct {
    size_t size;
    size_t alloc;
    uint8_t *data;
} mem_bytes_t;

/* A change of a file that is not durable: a write of size bytes at offset,
 * or a change of its size to offset. */
typedef struct {
    bool truncate;
    uint64_t offset;
    size_t size;
    uint8_t *data;
} mem_change_t;

/* A file or a directory. */
struct mem_node_s {
    size_t idx; /* in the nodes of the file system */
    bool dir;
    bool mark;
    bool locked;
    bool sync_failed; /* a synchronization failed: it is never durable */
    /* a file */
    mem_bytes_t now;  /* what is read */
    mem_bytes_t disk; /* what is durable */
    size_t changes_num;
    size_t changes_alloc;
    mem_change_t *changes; /* what was done after disk, in order */
    /* a directory */
    mem_dir_t names;   /* the names that are seen */
    mem_dir_t durable; /* the names that are durable */
};

/* A change of a name that is not durable: name of dir is node, name of dir
 * is no longer node, or node has now name in dir and not from_name in
 * from_dir. */
typedef enum {
    MEM_NAME_SET,
    MEM_NAME_UNSET,
    MEM_NAME_MOVE,
} mem_name_kind_t;

typedef struct {
    mem_name_kind_t kind;
    bool done;
    mem_node_t *dir;
    char *name;
    mem_node_t *node;
    mem_node_t *from_dir;
    char *from_name;
} mem_name_op_t;

typedef struct {
    mdb_io_t io;
    pthread_mutex_t lock;
    mem_node_t *root;
    size_t nodes_num;
    size_t nodes_alloc;
    mem_node_t **nodes;
    size_t gc_at; /* number of nodes to look for the ones that nobody has */
    size_t ops_num;
    size_t ops_alloc;
    mem_name_op_t *ops; /* in the order in which they were done */
    mem_file_t *files;  /* the open ones */
    size_t files_num;
    uint64_t count;
    uint64_t fault_at;
    mdb_io_mem_fault_t fault;
    int fault_error;
    bool fault_sticky;
    bool fault_fired;
    mdb_io_mem_hook_t hook;
    void *hook_ctx;
    bool in_hook;
    uint64_t free_space; /* what mdb_io_free_space says */
} mem_fs_t;

struct mem_file_s {
    mdb_io_file_t file;
    mem_node_t *node;
    char *path;
    bool write;
    bool locked;
    mem_file_t *next;
    mem_file_t *prev;
};

/* What is done with an operation. */
typedef enum {
    MEM_DO,
    MEM_FAIL,
    MEM_SHORT,
    MEM_SKIP,
} mem_do_t;

#define MEM_GC_MIN 64

static mem_fs_t *mem_fs(mdb_io_t *io)
{
    return (mem_fs_t *)io;
}

/* The bytes of a file */

static int mem_bytes_resize(mem_bytes_t *bytes, size_t size)
{
    if (size > bytes->alloc) {
        size_t alloc = bytes->alloc < 256 ? 256 : bytes->alloc;
        while (alloc < size) {
            if (alloc > (SIZE_MAX / 2))
                return ENOMEM;
            alloc *= 2;
        }

        uint8_t *data = realloc(bytes->data, alloc);
        if (data == NULL)
            return ENOMEM;

        bytes->data = data;
        bytes->alloc = alloc;
    }

    /* The new part is read as zeros */
    if (size > bytes->size)
        memset(bytes->data + bytes->size, 0, size - bytes->size);

    bytes->size = size;

    return 0;
}

static int mem_bytes_write(mem_bytes_t *bytes, uint64_t offset, const uint8_t *data, size_t size)
{
    if (size == 0)
        return 0;

    if ((offset > SIZE_MAX) || (size > (SIZE_MAX - (size_t)offset)))
        return EFBIG;

    size_t end = (size_t)offset + size;
    if (end > bytes->size) {
        int status = mem_bytes_resize(bytes, end);
        if (status != 0)
            return status;
    }

    memcpy(bytes->data + offset, data, size);

    return 0;
}

static int mem_bytes_copy(mem_bytes_t *dst, const mem_bytes_t *src)
{
    dst->size = 0;

    int status = mem_bytes_resize(dst, src->size);
    if (status != 0)
        return status;

    if (src->size > 0)
        memcpy(dst->data, src->data, src->size);

    return 0;
}

static void mem_bytes_free(mem_bytes_t *bytes)
{
    free(bytes->data);
    bytes->data = NULL;
    bytes->size = 0;
    bytes->alloc = 0;
}

/* Do the first size bytes of a change, all of it for a change of size. */
static int mem_change_apply(mem_bytes_t *bytes, const mem_change_t *change, size_t size)
{
    if (change->truncate) {
        if (change->offset > SIZE_MAX)
            return EFBIG;
        return mem_bytes_resize(bytes, (size_t)change->offset);
    }

    return mem_bytes_write(bytes, change->offset, change->data, size);
}

static void mem_changes_free(mem_node_t *node)
{
    for (size_t i = 0; i < node->changes_num; i++)
        free(node->changes[i].data);
    free(node->changes);

    node->changes = NULL;
    node->changes_num = 0;
    node->changes_alloc = 0;
}

static int mem_change_add(mem_node_t *node, bool truncate, uint64_t offset, const uint8_t *data,
                          size_t size)
{
    if (node->changes_num == node->changes_alloc) {
        size_t alloc = node->changes_alloc == 0 ? 8 : node->changes_alloc * 2;
        mem_change_t *changes = realloc(node->changes, alloc * sizeof(*changes));
        if (changes == NULL)
            return ENOMEM;
        node->changes = changes;
        node->changes_alloc = alloc;
    }

    mem_change_t *change = &node->changes[node->changes_num];
    change->truncate = truncate;
    change->offset = offset;
    change->size = size;
    change->data = NULL;

    if (size > 0) {
        change->data = malloc(size);
        if (change->data == NULL)
            return ENOMEM;
        memcpy(change->data, data, size);
    }

    node->changes_num++;

    return 0;
}

/* The names of a directory */

static size_t mem_dir_find(const mem_dir_t *dir, const char *name)
{
    for (size_t i = 0; i < dir->num; i++) {
        if (strcmp(dir->names[i].name, name) == 0)
            return i;
    }

    return SIZE_MAX;
}

static mem_node_t *mem_dir_get(const mem_dir_t *dir, const char *name)
{
    size_t n = mem_dir_find(dir, name);

    return n == SIZE_MAX ? NULL : dir->names[n].node;
}

static int mem_dir_set(mem_dir_t *dir, const char *name, mem_node_t *node)
{
    size_t n = mem_dir_find(dir, name);
    if (n != SIZE_MAX) {
        dir->names[n].node = node;
        return 0;
    }

    if (dir->num == dir->alloc) {
        size_t alloc = dir->alloc == 0 ? 8 : dir->alloc * 2;
        mem_name_t *names = realloc(dir->names, alloc * sizeof(*names));
        if (names == NULL)
            return ENOMEM;
        dir->names = names;
        dir->alloc = alloc;
    }

    char *copy = strdup(name);
    if (copy == NULL)
        return ENOMEM;

    dir->names[dir->num].name = copy;
    dir->names[dir->num].node = node;
    dir->num++;

    return 0;
}

static void mem_dir_unset(mem_dir_t *dir, const char *name)
{
    size_t n = mem_dir_find(dir, name);
    if (n == SIZE_MAX)
        return;

    free(dir->names[n].name);
    dir->num--;
    if (n < dir->num)
        memmove(&dir->names[n], &dir->names[n + 1], (dir->num - n) * sizeof(*dir->names));
}

static void mem_dir_free(mem_dir_t *dir)
{
    for (size_t i = 0; i < dir->num; i++)
        free(dir->names[i].name);
    free(dir->names);

    dir->names = NULL;
    dir->num = 0;
    dir->alloc = 0;
}

static int mem_dir_copy(mem_dir_t *dst, const mem_dir_t *src)
{
    mem_dir_free(dst);

    for (size_t i = 0; i < src->num; i++) {
        int status = mem_dir_set(dst, src->names[i].name, src->names[i].node);
        if (status != 0)
            return status;
    }

    return 0;
}

/* The files and the directories */

static void mem_node_free(mem_node_t *node)
{
    if (node == NULL)
        return;

    mem_bytes_free(&node->now);
    mem_bytes_free(&node->disk);
    mem_changes_free(node);
    mem_dir_free(&node->names);
    mem_dir_free(&node->durable);
    free(node);
}

static mem_node_t *mem_node_new(mem_fs_t *fs, bool dir)
{
    if (fs->nodes_num == fs->nodes_alloc) {
        size_t alloc = fs->nodes_alloc == 0 ? 16 : fs->nodes_alloc * 2;
        mem_node_t **nodes = realloc(fs->nodes, alloc * sizeof(*nodes));
        if (nodes == NULL)
            return NULL;
        fs->nodes = nodes;
        fs->nodes_alloc = alloc;
    }

    mem_node_t *node = calloc(1, sizeof(*node));
    if (node == NULL)
        return NULL;

    node->dir = dir;
    node->idx = fs->nodes_num;
    fs->nodes[fs->nodes_num++] = node;

    return node;
}

/* The changes of names */

static void mem_name_op_free(mem_name_op_t *op)
{
    free(op->name);
    free(op->from_name);
    op->name = NULL;
    op->from_name = NULL;
}

static void mem_name_ops_free(mem_fs_t *fs)
{
    for (size_t i = 0; i < fs->ops_num; i++)
        mem_name_op_free(&fs->ops[i]);
    free(fs->ops);

    fs->ops = NULL;
    fs->ops_num = 0;
    fs->ops_alloc = 0;
}

/* The change after the last one, that is not counted until all is done. */
static mem_name_op_t *mem_name_op_new(mem_fs_t *fs, mem_name_kind_t kind, mem_node_t *dir,
                                      const char *name, mem_node_t *node, mem_node_t *from_dir,
                                      const char *from_name)
{
    if (fs->ops_num == fs->ops_alloc) {
        size_t alloc = fs->ops_alloc == 0 ? 16 : fs->ops_alloc * 2;
        mem_name_op_t *ops = realloc(fs->ops, alloc * sizeof(*ops));
        if (ops == NULL)
            return NULL;
        fs->ops = ops;
        fs->ops_alloc = alloc;
    }

    mem_name_op_t *op = &fs->ops[fs->ops_num];
    memset(op, 0, sizeof(*op));
    op->kind = kind;
    op->dir = dir;
    op->node = node;
    op->from_dir = from_dir;

    op->name = strdup(name);
    if (from_name != NULL)
        op->from_name = strdup(from_name);

    if ((op->name == NULL) || ((from_name != NULL) && (op->from_name == NULL))) {
        mem_name_op_free(op);
        return NULL;
    }

    return op;
}

/* Do the change in the names that are durable. */
static int mem_name_apply(const mem_name_op_t *op)
{
    int status = 0;

    switch (op->kind) {
    case MEM_NAME_SET:
        status = mem_dir_set(&op->dir->durable, op->name, op->node);
        break;
    case MEM_NAME_UNSET:
        if (mem_dir_get(&op->dir->durable, op->name) == op->node)
            mem_dir_unset(&op->dir->durable, op->name);
        break;
    case MEM_NAME_MOVE:
        status = mem_dir_set(&op->dir->durable, op->name, op->node);
        if (status != 0)
            break;
        if (mem_dir_get(&op->from_dir->durable, op->from_name) == op->node)
            mem_dir_unset(&op->from_dir->durable, op->from_name);
        break;
    }

    return status;
}

/* Make durable the change number n. A file that is moved had its old name
 * from a change before this one: if it is not durable it is done first, as
 * a file system does, so that the file is not left with both names. */
static int mem_name_commit(mem_fs_t *fs, size_t n)
{
    mem_name_op_t *op = &fs->ops[n];
    if (op->done)
        return 0;

    if (op->kind == MEM_NAME_MOVE) {
        for (size_t i = n; i-- > 0;) {
            mem_name_op_t *before = &fs->ops[i];
            if (before->done || (before->kind == MEM_NAME_UNSET) || (before->node != op->node) ||
                (before->dir != op->from_dir) || (strcmp(before->name, op->from_name) != 0))
                continue;

            int status = mem_name_commit(fs, i);
            if (status != 0)
                return status;
            break;
        }
    }

    int status = mem_name_apply(op);
    if (status == 0)
        op->done = true;

    return status;
}

/* Forget the changes that are done. */
static void mem_name_ops_compact(mem_fs_t *fs)
{
    size_t num = 0;

    for (size_t i = 0; i < fs->ops_num; i++) {
        if (fs->ops[i].done) {
            mem_name_op_free(&fs->ops[i]);
            continue;
        }
        if (num != i)
            fs->ops[num] = fs->ops[i];
        num++;
    }

    fs->ops_num = num;
}

/* The nodes that nobody has are freed */

static void mem_mark(mem_node_t *node, bool durable)
{
    if ((node == NULL) || node->mark)
        return;

    node->mark = true;

    for (size_t i = 0; i < node->names.num; i++)
        mem_mark(node->names.names[i].node, durable);

    if (durable) {
        for (size_t i = 0; i < node->durable.num; i++)
            mem_mark(node->durable.names[i].node, durable);
    }
}

static void mem_sweep(mem_fs_t *fs)
{
    size_t num = 0;

    for (size_t i = 0; i < fs->nodes_num; i++) {
        mem_node_t *node = fs->nodes[i];
        if (!node->mark) {
            mem_node_free(node);
            continue;
        }
        node->mark = false;
        node->idx = num;
        fs->nodes[num++] = node;
    }

    fs->nodes_num = num;
}

/* Free the files and the directories that have no name, durable or not,
 * that are in no change of a name and that are not open. */
static void mem_gc(mem_fs_t *fs)
{
    mem_mark(fs->root, true);

    for (size_t i = 0; i < fs->ops_num; i++) {
        mem_mark(fs->ops[i].dir, true);
        mem_mark(fs->ops[i].node, true);
        mem_mark(fs->ops[i].from_dir, true);
    }

    for (mem_file_t *file = fs->files; file != NULL; file = file->next)
        mem_mark(file->node, true);

    mem_sweep(fs);

    fs->gc_at = fs->nodes_num * 2 < MEM_GC_MIN ? MEM_GC_MIN : fs->nodes_num * 2;
}

/* The paths */

/* Find the node of a path. node is NULL if the last name of the path does
 * not exist: dir is then the directory where it would be and name a copy of
 * that name, that is freed by the caller. They are also set if it exists,
 * and they are NULL for the root. */
static int mem_resolve(mem_fs_t *fs, const char *path, mem_node_t **dir, char **name,
                       mem_node_t **node)
{
    *dir = NULL;
    *name = NULL;
    *node = NULL;

    if (path == NULL)
        return EINVAL;

    char *copy = strdup(path);
    if (copy == NULL)
        return ENOMEM;

    mem_node_t *parent = NULL;
    mem_node_t *current = fs->root;
    const char *last = NULL;
    int status = 0;

    char *save = NULL;
    for (char *part = strtok_r(copy, "/", &save); part != NULL;
         part = strtok_r(NULL, "/", &save)) {
        if (strcmp(part, ".") == 0)
            continue;

        if (strcmp(part, "..") == 0) {
            status = EINVAL;
            break;
        }

        /* The name before this one has to be a directory that exists */
        if (current == NULL) {
            status = ENOENT;
            break;
        }

        if (!current->dir) {
            status = ENOTDIR;
            break;
        }

        parent = current;
        last = part;
        current = mem_dir_get(&parent->names, part);
    }

    if ((status == 0) && (last != NULL)) {
        *name = strdup(last);
        if (*name == NULL)
            status = ENOMEM;
    }

    if (status == 0) {
        *dir = parent;
        *node = current;
    }

    free(copy);

    return status;
}

/* The operations that are counted */

static mem_do_t mem_enter(mem_fs_t *fs, mdb_io_mem_kind_t kind, int *error)
{
    *error = 0;

    if (fs->in_hook)
        return MEM_DO;

    fs->count++;

    if ((fs->fault_at == 0) || (fs->count < fs->fault_at))
        return MEM_DO;

    bool first = fs->count == fs->fault_at;
    if (!first && !fs->fault_sticky)
        return MEM_DO;

    fs->fault_fired = true;

    if (fs->fault == MDB_IO_MEM_FAULT_SKIP) {
        if ((kind == MDB_IO_MEM_SYNC) || (kind == MDB_IO_MEM_SYNC_DIR))
            return MEM_SKIP;
        return MEM_DO;
    }

    *error = fs->fault_error != 0 ? fs->fault_error : EIO;

    if (first && (fs->fault == MDB_IO_MEM_FAULT_SHORT) && (kind == MDB_IO_MEM_PWRITE))
        return MEM_SHORT;

    return MEM_FAIL;
}

static void mem_leave(mem_fs_t *fs, mdb_io_mem_kind_t kind, const char *path, int status)
{
    if (fs->in_hook || (fs->hook == NULL))
        return;

    mdb_io_mem_op_t op = {.number = fs->count, .kind = kind, .path = path, .status = status};

    fs->in_hook = true;
    fs->hook(fs->hook_ctx, &fs->io, &op);
    fs->in_hook = false;
}

static int mem_open_do(mem_fs_t *fs, const char *path, int flags, mdb_io_file_t **file)
{
    mem_node_t *dir = NULL;
    mem_node_t *node = NULL;
    char *name = NULL;

    int status = mem_resolve(fs, path, &dir, &name, &node);
    if (status != 0)
        return status;

    bool write = (flags & MDB_IO_WRITE) != 0;

    mem_file_t *mfile = calloc(1, sizeof(*mfile));
    if (mfile != NULL)
        mfile->path = strdup(path);
    if ((mfile == NULL) || (mfile->path == NULL)) {
        status = ENOMEM;
        goto error;
    }

    if (node != NULL) {
        if (node->dir) {
            status = EISDIR;
            goto error;
        }

        if ((flags & MDB_IO_CREATE) && (flags & MDB_IO_EXCL)) {
            status = EEXIST;
            goto error;
        }

        if (flags & MDB_IO_TRUNC) {
            if (!write) {
                status = EINVAL;
                goto error;
            }

            if (node->now.size > 0) {
                status = mem_change_add(node, true, 0, NULL, 0);
                if (status != 0)
                    goto error;
                node->now.size = 0;
            }
        }
    } else {
        if (!(flags & MDB_IO_CREATE) || (dir == NULL)) {
            status = dir == NULL ? EISDIR : ENOENT;
            goto error;
        }

        if (fs->nodes_num >= fs->gc_at)
            mem_gc(fs);

        mem_name_op_t *op = mem_name_op_new(fs, MEM_NAME_SET, dir, name, NULL, NULL, NULL);
        if (op == NULL) {
            status = ENOMEM;
            goto error;
        }

        node = mem_node_new(fs, false);
        if (node == NULL) {
            mem_name_op_free(op);
            status = ENOMEM;
            goto error;
        }

        /* A node without name is freed when the nodes are looked at */
        status = mem_dir_set(&dir->names, name, node);
        if (status != 0) {
            mem_name_op_free(op);
            goto error;
        }

        op->node = node;
        fs->ops_num++;
    }

    mfile->file.io = &fs->io;
    mfile->node = node;
    mfile->write = write;
    mfile->next = fs->files;
    if (fs->files != NULL)
        fs->files->prev = mfile;
    fs->files = mfile;
    fs->files_num++;

    free(name);
    *file = &mfile->file;

    return 0;

error:
    if (mfile != NULL)
        free(mfile->path);
    free(mfile);
    free(name);

    return status;
}

static int mem_open(mdb_io_t *io, const char *path, int flags, mdb_io_file_t **file)
{
    mem_fs_t *fs = mem_fs(io);

    *file = NULL;

    pthread_mutex_lock(&fs->lock);

    int error = 0;
    mem_do_t what = mem_enter(fs, MDB_IO_MEM_OPEN, &error);
    int status = what == MEM_FAIL ? error : mem_open_do(fs, path, flags, file);

    mem_leave(fs, MDB_IO_MEM_OPEN, path, status);

    pthread_mutex_unlock(&fs->lock);

    return status;
}

static int mem_close(mdb_io_file_t *file)
{
    mem_file_t *mfile = (mem_file_t *)file;
    mem_fs_t *fs = mem_fs(file->io);

    pthread_mutex_lock(&fs->lock);

    if (mfile->locked)
        mfile->node->locked = false;

    if (mfile->prev != NULL)
        mfile->prev->next = mfile->next;
    else
        fs->files = mfile->next;
    if (mfile->next != NULL)
        mfile->next->prev = mfile->prev;
    fs->files_num--;

    pthread_mutex_unlock(&fs->lock);

    free(mfile->path);
    free(mfile);

    return 0;
}

static int mem_pread(mdb_io_file_t *file, void *buf, size_t size, uint64_t offset, size_t *done)
{
    mem_file_t *mfile = (mem_file_t *)file;
    mem_fs_t *fs = mem_fs(file->io);

    *done = 0;

    pthread_mutex_lock(&fs->lock);

    int error = 0;
    mem_do_t what = mem_enter(fs, MDB_IO_MEM_PREAD, &error);
    int status = what == MEM_FAIL ? error : 0;

    if (status == 0) {
        const mem_bytes_t *bytes = &mfile->node->now;
        if (offset < bytes->size) {
            size_t left = bytes->size - (size_t)offset;
            size_t num = size < left ? size : left;
            if (num > 0)
                memcpy(buf, bytes->data + offset, num);
            *done = num;
        }
    }

    mem_leave(fs, MDB_IO_MEM_PREAD, mfile->path, status);

    pthread_mutex_unlock(&fs->lock);

    return status;
}

static int mem_pwrite_do(mem_file_t *mfile, const uint8_t *buf, size_t size, uint64_t offset)
{
    mem_node_t *node = mfile->node;

    if (!mfile->write)
        return EBADF;

    if (size == 0)
        return 0;

    if ((offset > SIZE_MAX) || (size > (SIZE_MAX - (size_t)offset)))
        return EFBIG;

    /* All the memory is taken before the file changes */
    size_t end = (size_t)offset + size;
    size_t old_size = node->now.size;
    if (end > old_size) {
        int status = mem_bytes_resize(&node->now, end);
        if (status != 0)
            return status;
    }

    int status = mem_change_add(node, false, offset, buf, size);
    if (status != 0) {
        node->now.size = old_size;
        return status;
    }

    memcpy(node->now.data + offset, buf, size);

    return 0;
}

static int mem_pwrite(mdb_io_file_t *file, const void *buf, size_t size, uint64_t offset)
{
    mem_file_t *mfile = (mem_file_t *)file;
    mem_fs_t *fs = mem_fs(file->io);

    pthread_mutex_lock(&fs->lock);

    int error = 0;
    mem_do_t what = mem_enter(fs, MDB_IO_MEM_PWRITE, &error);
    int status = 0;

    switch (what) {
    case MEM_FAIL:
        status = error;
        break;
    case MEM_SHORT:
        /* Its first half is written, and then it fails */
        status = mem_pwrite_do(mfile, buf, size > 1 ? size / 2 : 0, offset);
        if (status == 0)
            status = error;
        break;
    case MEM_DO:
    case MEM_SKIP:
        status = mem_pwrite_do(mfile, buf, size, offset);
        break;
    }

    mem_leave(fs, MDB_IO_MEM_PWRITE, mfile->path, status);

    pthread_mutex_unlock(&fs->lock);

    return status;
}

static int mem_sync_do(mem_node_t *node)
{
    /* Like in Linux: the pages that could not be written are not dirty
     * after the error, and the next synchronization has nothing to do */
    if (node->sync_failed)
        return 0;

    for (size_t i = 0; i < node->changes_num; i++) {
        const mem_change_t *change = &node->changes[i];
        int status = mem_change_apply(&node->disk, change, change->size);
        if (status != 0)
            return status;
    }

    mem_changes_free(node);

    return 0;
}

static int mem_sync(mdb_io_file_t *file)
{
    mem_file_t *mfile = (mem_file_t *)file;
    mem_fs_t *fs = mem_fs(file->io);

    pthread_mutex_lock(&fs->lock);

    int error = 0;
    mem_do_t what = mem_enter(fs, MDB_IO_MEM_SYNC, &error);
    int status = 0;

    switch (what) {
    case MEM_FAIL:
    case MEM_SHORT:
        mfile->node->sync_failed = true;
        status = error;
        break;
    case MEM_SKIP:
        break;
    case MEM_DO:
        status = mem_sync_do(mfile->node);
        break;
    }

    mem_leave(fs, MDB_IO_MEM_SYNC, mfile->path, status);

    pthread_mutex_unlock(&fs->lock);

    return status;
}

static int mem_size(mdb_io_file_t *file, uint64_t *size)
{
    mem_file_t *mfile = (mem_file_t *)file;
    mem_fs_t *fs = mem_fs(file->io);

    pthread_mutex_lock(&fs->lock);
    *size = mfile->node->now.size;
    pthread_mutex_unlock(&fs->lock);

    return 0;
}

static int mem_truncate_do(mem_file_t *mfile, uint64_t size)
{
    mem_node_t *node = mfile->node;

    if (!mfile->write)
        return EBADF;

    if (size > SIZE_MAX)
        return EFBIG;

    if (size == node->now.size)
        return 0;

    size_t old_size = node->now.size;
    int status = mem_bytes_resize(&node->now, (size_t)size);
    if (status != 0)
        return status;

    /* The bytes that were after the new size are still in the memory */
    status = mem_change_add(node, true, size, NULL, 0);
    if (status != 0)
        node->now.size = old_size;

    return status;
}

static int mem_truncate(mdb_io_file_t *file, uint64_t size)
{
    mem_file_t *mfile = (mem_file_t *)file;
    mem_fs_t *fs = mem_fs(file->io);

    pthread_mutex_lock(&fs->lock);

    int error = 0;
    mem_do_t what = mem_enter(fs, MDB_IO_MEM_TRUNCATE, &error);
    int status = what == MEM_FAIL ? error : mem_truncate_do(mfile, size);

    mem_leave(fs, MDB_IO_MEM_TRUNCATE, mfile->path, status);

    pthread_mutex_unlock(&fs->lock);

    return status;
}

static int mem_lock(mdb_io_file_t *file)
{
    mem_file_t *mfile = (mem_file_t *)file;
    mem_fs_t *fs = mem_fs(file->io);

    pthread_mutex_lock(&fs->lock);

    int error = 0;
    mem_do_t what = mem_enter(fs, MDB_IO_MEM_LOCK, &error);
    int status = what == MEM_FAIL ? error : 0;

    if ((status == 0) && !mfile->locked) {
        if (mfile->node->locked) {
            status = EWOULDBLOCK;
        } else {
            mfile->node->locked = true;
            mfile->locked = true;
        }
    }

    mem_leave(fs, MDB_IO_MEM_LOCK, mfile->path, status);

    pthread_mutex_unlock(&fs->lock);

    return status;
}

static int mem_advise(__attribute__((unused)) mdb_io_file_t *file,
                      __attribute__((unused)) uint64_t offset,
                      __attribute__((unused)) uint64_t size,
                      __attribute__((unused)) mdb_io_advice_t advice)
{
    return 0;
}

static int mem_rename_do(mem_fs_t *fs, const char *from, const char *to)
{
    mem_node_t *from_dir = NULL;
    mem_node_t *from_node = NULL;
    char *from_name = NULL;
    mem_node_t *to_dir = NULL;
    mem_node_t *to_node = NULL;
    char *to_name = NULL;

    int status = mem_resolve(fs, from, &from_dir, &from_name, &from_node);
    if (status == 0)
        status = mem_resolve(fs, to, &to_dir, &to_name, &to_node);
    if (status != 0)
        goto done;

    if (from_node == NULL) {
        status = ENOENT;
        goto done;
    }

    /* The root has no name, and a directory cannot be inside itself */
    if ((from_dir == NULL) || (to_dir == NULL) || (to_dir == from_node)) {
        status = EINVAL;
        goto done;
    }

    if (to_node == from_node)
        goto done;

    if (to_node != NULL) {
        if (to_node->dir && !from_node->dir) {
            status = EISDIR;
            goto done;
        }

        if (!to_node->dir && from_node->dir) {
            status = ENOTDIR;
            goto done;
        }

        if (to_node->dir && (to_node->names.num > 0)) {
            status = ENOTEMPTY;
            goto done;
        }
    }

    mem_name_op_t *op = mem_name_op_new(fs, MEM_NAME_MOVE, to_dir, to_name, from_node,
                                        from_dir, from_name);
    if (op == NULL) {
        status = ENOMEM;
        goto done;
    }

    status = mem_dir_set(&to_dir->names, to_name, from_node);
    if (status != 0) {
        mem_name_op_free(op);
        goto done;
    }

    mem_dir_unset(&from_dir->names, from_name);
    fs->ops_num++;

done:
    free(from_name);
    free(to_name);

    return status;
}

static int mem_rename(mdb_io_t *io, const char *from, const char *to)
{
    mem_fs_t *fs = mem_fs(io);

    pthread_mutex_lock(&fs->lock);

    int error = 0;
    mem_do_t what = mem_enter(fs, MDB_IO_MEM_RENAME, &error);
    int status = what == MEM_FAIL ? error : mem_rename_do(fs, from, to);

    mem_leave(fs, MDB_IO_MEM_RENAME, to, status);

    pthread_mutex_unlock(&fs->lock);

    return status;
}

/* Remove the name of a file, or of a directory that is empty. */
static int mem_remove_do(mem_fs_t *fs, const char *path, bool want_dir)
{
    mem_node_t *dir = NULL;
    mem_node_t *node = NULL;
    char *name = NULL;

    int status = mem_resolve(fs, path, &dir, &name, &node);
    if (status != 0)
        return status;

    if (node == NULL) {
        status = ENOENT;
    } else if (dir == NULL) {
        status = EBUSY;
    } else if (want_dir && !node->dir) {
        status = ENOTDIR;
    } else if (!want_dir && node->dir) {
        status = EISDIR;
    } else if (node->dir && (node->names.num > 0)) {
        status = ENOTEMPTY;
    } else if (mem_name_op_new(fs, MEM_NAME_UNSET, dir, name, node, NULL, NULL) == NULL) {
        status = ENOMEM;
    } else {
        mem_dir_unset(&dir->names, name);
        fs->ops_num++;
    }

    free(name);

    return status;
}

static int mem_unlink(mdb_io_t *io, const char *path)
{
    mem_fs_t *fs = mem_fs(io);

    pthread_mutex_lock(&fs->lock);

    int error = 0;
    mem_do_t what = mem_enter(fs, MDB_IO_MEM_UNLINK, &error);
    int status = what == MEM_FAIL ? error : mem_remove_do(fs, path, false);

    mem_leave(fs, MDB_IO_MEM_UNLINK, path, status);

    pthread_mutex_unlock(&fs->lock);

    return status;
}

static int mem_mkdir_do(mem_fs_t *fs, const char *path)
{
    mem_node_t *dir = NULL;
    mem_node_t *node = NULL;
    char *name = NULL;

    int status = mem_resolve(fs, path, &dir, &name, &node);
    if (status != 0)
        return status;

    if (node != NULL) {
        free(name);
        return EEXIST;
    }

    if (fs->nodes_num >= fs->gc_at)
        mem_gc(fs);

    status = ENOMEM;

    mem_name_op_t *op = mem_name_op_new(fs, MEM_NAME_SET, dir, name, NULL, NULL, NULL);
    if (op != NULL) {
        node = mem_node_new(fs, true);
        if (node != NULL)
            status = mem_dir_set(&dir->names, name, node);

        if (status == 0) {
            op->node = node;
            fs->ops_num++;
        } else {
            mem_name_op_free(op);
        }
    }

    free(name);

    return status;
}

static int mem_mkdir(mdb_io_t *io, const char *path)
{
    mem_fs_t *fs = mem_fs(io);

    pthread_mutex_lock(&fs->lock);

    int error = 0;
    mem_do_t what = mem_enter(fs, MDB_IO_MEM_MKDIR, &error);
    int status = what == MEM_FAIL ? error : mem_mkdir_do(fs, path);

    mem_leave(fs, MDB_IO_MEM_MKDIR, path, status);

    pthread_mutex_unlock(&fs->lock);

    return status;
}

static int mem_rmdir(mdb_io_t *io, const char *path)
{
    mem_fs_t *fs = mem_fs(io);

    pthread_mutex_lock(&fs->lock);

    int error = 0;
    mem_do_t what = mem_enter(fs, MDB_IO_MEM_RMDIR, &error);
    int status = what == MEM_FAIL ? error : mem_remove_do(fs, path, true);

    mem_leave(fs, MDB_IO_MEM_RMDIR, path, status);

    pthread_mutex_unlock(&fs->lock);

    return status;
}

static int mem_sync_dir_do(mem_fs_t *fs, const char *path)
{
    mem_node_t *dir = NULL;
    mem_node_t *node = NULL;
    char *name = NULL;

    int status = mem_resolve(fs, path, &dir, &name, &node);
    if (status != 0)
        return status;
    free(name);

    if (node == NULL)
        return ENOENT;

    if (!node->dir)
        return ENOTDIR;

    /* The changes of the names of this directory, in their order */
    for (size_t i = 0; i < fs->ops_num; i++) {
        if (fs->ops[i].dir != node)
            continue;

        status = mem_name_commit(fs, i);
        if (status != 0)
            break;
    }

    mem_name_ops_compact(fs);

    return status;
}

static int mem_sync_dir(mdb_io_t *io, const char *path)
{
    mem_fs_t *fs = mem_fs(io);

    pthread_mutex_lock(&fs->lock);

    int error = 0;
    mem_do_t what = mem_enter(fs, MDB_IO_MEM_SYNC_DIR, &error);
    int status = 0;

    if ((what == MEM_FAIL) || (what == MEM_SHORT))
        status = error;
    else if (what == MEM_DO)
        status = mem_sync_dir_do(fs, path);

    mem_leave(fs, MDB_IO_MEM_SYNC_DIR, path, status);

    pthread_mutex_unlock(&fs->lock);

    return status;
}

static int mem_list_do(mem_fs_t *fs, const char *path, mdb_io_list_t *list)
{
    mem_node_t *dir = NULL;
    mem_node_t *node = NULL;
    char *name = NULL;

    int status = mem_resolve(fs, path, &dir, &name, &node);
    if (status != 0)
        return status;
    free(name);

    if (node == NULL)
        return ENOENT;

    if (!node->dir)
        return ENOTDIR;

    for (size_t i = 0; i < node->names.num; i++) {
        status = mdb_io_list_add(list, node->names.names[i].name, node->names.names[i].node->dir);
        if (status != 0)
            return status;
    }

    mdb_io_list_sort(list);

    return 0;
}

static int mem_list(mdb_io_t *io, const char *path, mdb_io_list_t *list)
{
    mem_fs_t *fs = mem_fs(io);

    list->num = 0;
    list->entries = NULL;

    pthread_mutex_lock(&fs->lock);

    int error = 0;
    mem_do_t what = mem_enter(fs, MDB_IO_MEM_LIST, &error);
    int status = what == MEM_FAIL ? error : mem_list_do(fs, path, list);

    mem_leave(fs, MDB_IO_MEM_LIST, path, status);

    pthread_mutex_unlock(&fs->lock);

    return status;
}

/* It is not an operation of the files: it is not counted, and it does not
 * fail. */
static int mem_free_space(mdb_io_t *io, __attribute__((unused)) const char *path,
                          uint64_t *bytes)
{
    mem_fs_t *fs = mem_fs(io);

    pthread_mutex_lock(&fs->lock);
    *bytes = fs->free_space;
    pthread_mutex_unlock(&fs->lock);

    return 0;
}

void mdb_io_mem_set_free_space(mdb_io_t *io, uint64_t bytes)
{
    mem_fs_t *fs = mem_fs(io);

    pthread_mutex_lock(&fs->lock);
    fs->free_space = bytes;
    pthread_mutex_unlock(&fs->lock);
}

static const mdb_io_ops_t mem_ops = {
    .open = mem_open,
    .close = mem_close,
    .pread = mem_pread,
    .pwrite = mem_pwrite,
    .sync = mem_sync,
    .size = mem_size,
    .truncate = mem_truncate,
    .lock = mem_lock,
    .advise = mem_advise,
    .rename = mem_rename,
    .unlink = mem_unlink,
    .mkdir = mem_mkdir,
    .rmdir = mem_rmdir,
    .sync_dir = mem_sync_dir,
    .list = mem_list,
    .free_space = mem_free_space,
};

/* The file system */

static mem_fs_t *mem_fs_new(void)
{
    mem_fs_t *fs = calloc(1, sizeof(*fs));
    if (fs == NULL)
        return NULL;

    pthread_mutexattr_t attr;
    if (pthread_mutexattr_init(&attr) != 0) {
        free(fs);
        return NULL;
    }
    /* The hook uses the file system inside an operation */
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    int status = pthread_mutex_init(&fs->lock, &attr);
    pthread_mutexattr_destroy(&attr);
    if (status != 0) {
        free(fs);
        return NULL;
    }

    fs->io.ops = &mem_ops;
    fs->gc_at = MEM_GC_MIN;
    fs->free_space = UINT64_MAX;

    return fs;
}

mdb_io_t *mdb_io_mem_new(void)
{
    mem_fs_t *fs = mem_fs_new();
    if (fs == NULL)
        return NULL;

    fs->root = mem_node_new(fs, true);
    if (fs->root == NULL) {
        mdb_io_mem_free(&fs->io);
        return NULL;
    }

    return &fs->io;
}

void mdb_io_mem_free(mdb_io_t *io)
{
    if (io == NULL)
        return;

    mem_fs_t *fs = mem_fs(io);

    /* The open files are of their owners, that should have closed them */
    mem_name_ops_free(fs);

    for (size_t i = 0; i < fs->nodes_num; i++)
        mem_node_free(fs->nodes[i]);
    free(fs->nodes);

    pthread_mutex_destroy(&fs->lock);
    free(fs);
}

/* The node of the copy that is the one of the original. */
static mem_node_t *mem_clone_node(const mem_fs_t *copy, const mem_node_t *node)
{
    return node == NULL ? NULL : copy->nodes[node->idx];
}

static int mem_clone_dir(const mem_fs_t *copy, mem_dir_t *dst, const mem_dir_t *src)
{
    for (size_t i = 0; i < src->num; i++) {
        int status = mem_dir_set(dst, src->names[i].name, mem_clone_node(copy, src->names[i].node));
        if (status != 0)
            return status;
    }

    return 0;
}

static int mem_clone_do(mem_fs_t *copy, mem_fs_t *fs)
{
    /* Only what somebody has */
    mem_gc(fs);

    for (size_t i = 0; i < fs->nodes_num; i++) {
        const mem_node_t *node = fs->nodes[i];
        mem_node_t *cnode = mem_node_new(copy, node->dir);
        if (cnode == NULL)
            return ENOMEM;

        cnode->sync_failed = node->sync_failed;

        int status = mem_bytes_copy(&cnode->now, &node->now);
        if (status == 0)
            status = mem_bytes_copy(&cnode->disk, &node->disk);
        if (status != 0)
            return status;

        for (size_t j = 0; j < node->changes_num; j++) {
            const mem_change_t *change = &node->changes[j];
            status = mem_change_add(cnode, change->truncate, change->offset, change->data,
                                    change->size);
            if (status != 0)
                return status;
        }
    }

    for (size_t i = 0; i < fs->nodes_num; i++) {
        const mem_node_t *node = fs->nodes[i];
        mem_node_t *cnode = copy->nodes[i];

        int status = mem_clone_dir(copy, &cnode->names, &node->names);
        if (status == 0)
            status = mem_clone_dir(copy, &cnode->durable, &node->durable);
        if (status != 0)
            return status;
    }

    for (size_t i = 0; i < fs->ops_num; i++) {
        const mem_name_op_t *op = &fs->ops[i];
        mem_name_op_t *cop = mem_name_op_new(copy, op->kind, mem_clone_node(copy, op->dir),
                                             op->name, mem_clone_node(copy, op->node),
                                             mem_clone_node(copy, op->from_dir), op->from_name);
        if (cop == NULL)
            return ENOMEM;
        copy->ops_num++;
    }

    copy->root = mem_clone_node(copy, fs->root);
    copy->count = fs->count;
    copy->gc_at = fs->gc_at;

    return 0;
}

mdb_io_t *mdb_io_mem_clone(mdb_io_t *io)
{
    mem_fs_t *fs = mem_fs(io);

    mem_fs_t *copy = mem_fs_new();
    if (copy == NULL)
        return NULL;

    pthread_mutex_lock(&fs->lock);
    int status = mem_clone_do(copy, fs);
    pthread_mutex_unlock(&fs->lock);

    if (status != 0) {
        mdb_io_mem_free(&copy->io);
        return NULL;
    }

    return &copy->io;
}

/* What is left of a file after the power is cut. */
static int mem_crash_file(mem_node_t *node, mdb_io_mem_choose_t choose, void *ctx)
{
    size_t num = node->changes_num;
    size_t kept = 0;
    int status = 0;

    if ((num > 0) && (choose != NULL)) {
        uint32_t options = num >= UINT32_MAX ? UINT32_MAX : (uint32_t)(num + 1);
        kept = choose(ctx, MDB_IO_MEM_CHOOSE_WRITES, options);
        if (kept > num)
            kept = num;
    }

    for (size_t i = 0; (i < kept) && (status == 0); i++)
        status = mem_change_apply(&node->disk, &node->changes[i], node->changes[i].size);

    if ((status == 0) && (kept < num) && (choose != NULL)) {
        /* The first one that is not whole can be done in part */
        const mem_change_t *torn = &node->changes[kept];
        if (!torn->truncate && (torn->size > 1)) {
            uint32_t options = torn->size >= UINT32_MAX ? UINT32_MAX : (uint32_t)torn->size;
            size_t bytes = choose(ctx, MDB_IO_MEM_CHOOSE_TEAR, options);
            if (bytes >= torn->size)
                bytes = torn->size - 1;
            status = mem_change_apply(&node->disk, torn, bytes);
        }

        /* And the ones after it can be done without it */
        for (size_t i = kept + 1; (i < num) && (status == 0); i++) {
            if (choose(ctx, MDB_IO_MEM_CHOOSE_HOLE, 2) != 0)
                status = mem_change_apply(&node->disk, &node->changes[i], node->changes[i].size);
        }
    }

    if (status != 0)
        return status;

    mem_changes_free(node);

    return mem_bytes_copy(&node->now, &node->disk);
}

static int mem_crash_do(mem_fs_t *fs, mdb_io_mem_choose_t choose, void *ctx)
{
    if (fs->files_num > 0)
        return EBUSY;

    /* The names: every change is lost or kept, in their order */
    for (size_t i = 0; i < fs->ops_num; i++) {
        if ((choose == NULL) || (choose(ctx, MDB_IO_MEM_CHOOSE_NAME, 2) == 0))
            continue;

        int status = mem_name_apply(&fs->ops[i]);
        if (status != 0)
            return status;
    }

    mem_name_ops_free(fs);

    for (size_t i = 0; i < fs->nodes_num; i++) {
        mem_node_t *node = fs->nodes[i];
        node->locked = false;
        node->sync_failed = false;

        if (!node->dir)
            continue;

        int status = mem_dir_copy(&node->names, &node->durable);
        if (status != 0)
            return status;
    }

    /* Only what has a name is left, and the choices are only of its files */
    mem_mark(fs->root, false);
    mem_sweep(fs);

    for (size_t i = 0; i < fs->nodes_num; i++) {
        mem_node_t *node = fs->nodes[i];
        if (node->dir)
            continue;

        int status = mem_crash_file(node, choose, ctx);
        if (status != 0)
            return status;
    }

    return 0;
}

int mdb_io_mem_crash(mdb_io_t *io, mdb_io_mem_choose_t choose, void *ctx)
{
    mem_fs_t *fs = mem_fs(io);

    pthread_mutex_lock(&fs->lock);
    int status = mem_crash_do(fs, choose, ctx);
    pthread_mutex_unlock(&fs->lock);

    return status;
}

uint32_t mdb_io_mem_choose_random(void *ctx, mdb_io_mem_choice_t choice, uint32_t num)
{
    uint64_t *state = ctx;

    uint64_t x = *state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *state = x;

    if (num <= 1)
        return 0;

    uint64_t value = x >> 16;

    /* Half of the times a write is lost whole: it is the most usual */
    if ((choice == MDB_IO_MEM_CHOOSE_TEAR) && ((value & 1) == 0))
        return 0;

    return (uint32_t)((value >> 1) % num);
}

uint32_t mdb_io_mem_choose_enum(void *ctx, mdb_io_mem_choice_t choice, uint32_t num)
{
    mdb_io_mem_enum_t *all = ctx;
    uint32_t options = num;

    if ((choice == MDB_IO_MEM_CHOOSE_HOLE) && !all->holes)
        return 0;

    /* A write is cut in its first byte, in its half and in its last byte */
    if ((choice == MDB_IO_MEM_CHOOSE_TEAR) && (num > 4))
        options = 4;

    if (options <= 1)
        return 0;

    if (all->pos >= MDB_IO_MEM_ENUM_MAX) {
        all->overflow = true;
        return 0;
    }

    uint32_t value = 0;
    if (all->pos < all->len) {
        value = all->value[all->pos];
        if (value >= options)
            value = options - 1;
    } else {
        all->num[all->pos] = options;
        all->value[all->pos] = 0;
        all->len = all->pos + 1;
    }
    all->pos++;

    if ((choice == MDB_IO_MEM_CHOOSE_TEAR) && (num > 4)) {
        switch (value) {
        case 2:
            return num / 2;
        case 3:
            return num - 1;
        default:
            break;
        }
    }

    return value;
}

bool mdb_io_mem_enum_next(mdb_io_mem_enum_t *all)
{
    all->pos = 0;

    /* The last choice that has another value takes it, and the ones that
     * were after it are asked again */
    while (all->len > 0) {
        uint32_t last = all->len - 1;
        if ((all->value[last] + 1) < all->num[last]) {
            all->value[last]++;
            return true;
        }
        all->len--;
    }

    return false;
}

const char *mdb_io_mem_kind_name(mdb_io_mem_kind_t kind)
{
    switch (kind) {
    case MDB_IO_MEM_OPEN:
        return "open";
    case MDB_IO_MEM_PREAD:
        return "pread";
    case MDB_IO_MEM_PWRITE:
        return "pwrite";
    case MDB_IO_MEM_SYNC:
        return "sync";
    case MDB_IO_MEM_TRUNCATE:
        return "truncate";
    case MDB_IO_MEM_LOCK:
        return "lock";
    case MDB_IO_MEM_RENAME:
        return "rename";
    case MDB_IO_MEM_UNLINK:
        return "unlink";
    case MDB_IO_MEM_MKDIR:
        return "mkdir";
    case MDB_IO_MEM_RMDIR:
        return "rmdir";
    case MDB_IO_MEM_SYNC_DIR:
        return "sync_dir";
    case MDB_IO_MEM_LIST:
        return "list";
    }

    return "unknown";
}

bool mdb_io_mem_kind_writes(mdb_io_mem_kind_t kind)
{
    switch (kind) {
    case MDB_IO_MEM_PREAD:
    case MDB_IO_MEM_LOCK:
    case MDB_IO_MEM_LIST:
        return false;
    case MDB_IO_MEM_OPEN:
    case MDB_IO_MEM_PWRITE:
    case MDB_IO_MEM_SYNC:
    case MDB_IO_MEM_TRUNCATE:
    case MDB_IO_MEM_RENAME:
    case MDB_IO_MEM_UNLINK:
    case MDB_IO_MEM_MKDIR:
    case MDB_IO_MEM_RMDIR:
    case MDB_IO_MEM_SYNC_DIR:
        return true;
    }

    return false;
}

void mdb_io_mem_hook(mdb_io_t *io, mdb_io_mem_hook_t hook, void *ctx)
{
    mem_fs_t *fs = mem_fs(io);

    pthread_mutex_lock(&fs->lock);
    fs->hook = hook;
    fs->hook_ctx = ctx;
    pthread_mutex_unlock(&fs->lock);
}

void mdb_io_mem_fault(mdb_io_t *io, uint64_t after, mdb_io_mem_fault_t fault, int error,
                      bool sticky)
{
    mem_fs_t *fs = mem_fs(io);

    pthread_mutex_lock(&fs->lock);
    fs->fault_at = after == 0 ? 0 : fs->count + after;
    fs->fault = fault;
    fs->fault_error = error;
    fs->fault_sticky = sticky;
    fs->fault_fired = false;
    pthread_mutex_unlock(&fs->lock);
}

bool mdb_io_mem_fault_fired(mdb_io_t *io)
{
    mem_fs_t *fs = mem_fs(io);

    pthread_mutex_lock(&fs->lock);
    bool fired = fs->fault_fired;
    pthread_mutex_unlock(&fs->lock);

    return fired;
}

uint64_t mdb_io_mem_ops(mdb_io_t *io)
{
    mem_fs_t *fs = mem_fs(io);

    pthread_mutex_lock(&fs->lock);
    uint64_t count = fs->count;
    pthread_mutex_unlock(&fs->lock);

    return count;
}

size_t mdb_io_mem_open_files(mdb_io_t *io)
{
    mem_fs_t *fs = mem_fs(io);

    pthread_mutex_lock(&fs->lock);
    size_t num = fs->files_num;
    pthread_mutex_unlock(&fs->lock);

    return num;
}

size_t mdb_io_mem_pending(mdb_io_t *io)
{
    mem_fs_t *fs = mem_fs(io);

    pthread_mutex_lock(&fs->lock);

    size_t num = fs->ops_num;

    mem_mark(fs->root, false);
    for (size_t i = 0; i < fs->nodes_num; i++) {
        mem_node_t *node = fs->nodes[i];
        if (node->mark && !node->dir && (node->changes_num > 0))
            num++;
        node->mark = false;
    }

    pthread_mutex_unlock(&fs->lock);

    return num;
}
