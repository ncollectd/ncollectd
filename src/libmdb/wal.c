// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/common.h"
#include "libmdb/wal.h"
#include "libmdb/codec.h"
#include "libmdb/crc32c.h"
#include "libmdb/le.h"
#include "libmdb/varint.h"
#include "libcompress/lz4.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* The format is in wal.h. */

static const uint8_t wal_magic[8] = {'N', 'C', 'M', 'D', 'B', 'W', 'L', '1'};

enum {
    WAL_HDR_VERSION = 8,
    WAL_HDR_UUID = 16,
    WAL_HDR_SEQ = 32,
    WAL_HDR_CRC = 44,
};

enum {
    WAL_REC_SIZE = 0,
    WAL_REC_CRC = 4,
    WAL_REC_TYPE = 8,
    WAL_REC_FLAGS = 9,
};

#define WAL_FLAG_LZ4 0x01

/* A content of less bytes than this is not compressed: it does not get
 * smaller */
#define WAL_COMPRESS_MIN 256

/* What is read of a segment at once */
#define WAL_READ_SIZE (1024 * 1024)

/* The integers of the records that fit in the stack */
#define WAL_STACK_INTS 256

/* A fuzzer does not find the CRC of what it changes: this is only set to
 * build it (see datafile.c). */
static bool wal_crc_ok(uint32_t stored, uint32_t computed)
{
#ifdef FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION
    (void)stored;
    (void)computed;
    return true;
#else
    return stored == computed;
#endif
}

int mdb_wal_path(const char *dir, uint64_t seq, char *buf, size_t buf_size)
{
    int len = snprintf(buf, buf_size, "%s/wal/" MDB_NAME_SEQ ".wal", dir, seq);

    if ((len < 0) || ((size_t)len >= buf_size))
        return ENAMETOOLONG;

    return 0;
}

bool mdb_wal_parse_name(const char *name, uint64_t *seq)
{
    uint64_t value = 0;
    size_t digits = 0;

    if (!mdb_io_name_number(name, MDB_NAME_SEQ_DIGITS, &value, &digits) ||
        (strcmp(name + digits, ".wal") != 0))
        return false;

    *seq = value;

    return true;
}

static char *wal_segment_path(const char *dir, uint64_t seq)
{
    size_t size = strlen(dir) + 48;
    char *path = malloc(size);

    if ((path != NULL) && (mdb_wal_path(dir, seq, path, size) != 0)) {
        sfree(&path);
    }

    return path;
}

static void wal_header_encode(uint8_t *header, const uint8_t *uuid, uint64_t seq)
{
    memset(header, 0, WAL_HEADER_SIZE);
    memcpy(header, wal_magic, sizeof(wal_magic));
    mdb_le32_put(header + WAL_HDR_VERSION, WAL_VERSION);
    memcpy(header + WAL_HDR_UUID, uuid, WAL_UUID_SIZE);
    mdb_le64_put(header + WAL_HDR_SEQ, seq);
    mdb_le32_put(header + WAL_HDR_CRC, mdb_crc32c(header, WAL_HDR_CRC));
}

/* Read the header of a segment and check it: uuid is NULL for a segment of
 * any database. */
/* Read the header of a segment: the one of the database of the uuid, or of
 * any if it is NULL, and with the sequence seq, or with any if it is 0. */
static int wal_header_read(mdb_io_file_t *file, const uint8_t *uuid, uint64_t seq,
                           uint8_t *ret_uuid, uint64_t *ret_seq)
{
    uint8_t header[WAL_HEADER_SIZE];
    size_t done = 0;

    int status = mdb_io_pread(file, header, sizeof(header), 0, &done);
    if (status != 0)
        return status;

    if ((done != sizeof(header)) || (memcmp(header, wal_magic, sizeof(wal_magic)) != 0))
        return EBADMSG;

    uint32_t version = mdb_le32_get(header + WAL_HDR_VERSION);
    if (version > WAL_VERSION)
        return ENOTSUP;

    if ((version == 0) ||
        !wal_crc_ok(mdb_le32_get(header + WAL_HDR_CRC), mdb_crc32c(header, WAL_HDR_CRC)))
        return EBADMSG;

    uint64_t header_seq = mdb_le64_get(header + WAL_HDR_SEQ);
    if (((uuid != NULL) && (memcmp(header + WAL_HDR_UUID, uuid, WAL_UUID_SIZE) != 0)) ||
        (header_seq == 0) || ((seq != 0) && (header_seq != seq)))
        return EBADMSG;

    if (ret_uuid != NULL)
        memcpy(ret_uuid, header + WAL_HDR_UUID, WAL_UUID_SIZE);
    if (ret_seq != NULL)
        *ret_seq = header_seq;

    return 0;
}

int mdb_wal_segment_check(mdb_io_t *io, const char *dir, const uint8_t *uuid, uint64_t seq)
{
    if ((io == NULL) || (dir == NULL) || (seq == 0))
        return EINVAL;

    char *path = wal_segment_path(dir, seq);
    if (path == NULL)
        return ENOMEM;

    mdb_io_file_t *file = NULL;
    int status = mdb_io_open(io, path, MDB_IO_READ, &file);
    free(path);
    if (status != 0)
        return status;

    status = wal_header_read(file, uuid, seq, NULL, NULL);

    mdb_io_close(file);

    return status;
}

int mdb_wal_segment_create(mdb_io_t *io, const char *dir, const uint8_t *uuid, uint64_t seq)
{
    if ((io == NULL) || (dir == NULL) || (uuid == NULL) || (seq == 0))
        return EINVAL;

    char *path = wal_segment_path(dir, seq);
    size_t dir_size = strlen(dir) + 8;
    char *wal_dir = malloc(dir_size);
    if ((path == NULL) || (wal_dir == NULL)) {
        free(path);
        free(wal_dir);
        return ENOMEM;
    }
    snprintf(wal_dir, dir_size, "%s/wal", dir);

    uint8_t header[WAL_HEADER_SIZE];
    wal_header_encode(header, uuid, seq);

    mdb_io_file_t *file = NULL;
    int status = mdb_io_open(io, path, MDB_IO_WRITE | MDB_IO_CREATE | MDB_IO_EXCL, &file);
    if (status == 0) {
        status = mdb_io_pwrite(file, header, sizeof(header), 0);
        if (status == 0)
            status = mdb_io_sync(file);

        int close_status = mdb_io_close(file);
        if (status == 0)
            status = close_status;

        if (status == 0)
            status = mdb_io_sync_dir(io, wal_dir);
        else
            mdb_io_unlink(io, path);
    }

    free(path);
    free(wal_dir);

    return status;
}

/* The bytes of a record that is being built. */
typedef struct {
    uint8_t *data;
    size_t size;
    size_t alloc;
    bool failed; /* there was no memory: it has not all its bytes */
} wal_buf_t;

static bool wal_buf_reserve(wal_buf_t *buf, size_t size)
{
    if (buf->failed)
        return false;

    if (size > (SIZE_MAX - buf->size)) {
        buf->failed = true;
        return false;
    }

    size_t need = buf->size + size;
    if (need <= buf->alloc)
        return true;

    size_t alloc = buf->alloc == 0 ? 256 : buf->alloc;
    while (alloc < need)
        alloc *= 2;

    uint8_t *data = realloc(buf->data, alloc);
    if (data == NULL) {
        buf->failed = true;
        return false;
    }

    buf->data = data;
    buf->alloc = alloc;

    return true;
}

static void wal_put_bytes(wal_buf_t *buf, const void *data, size_t size)
{
    if (!wal_buf_reserve(buf, size))
        return;

    if (size > 0)
        memcpy(buf->data + buf->size, data, size);
    buf->size += size;
}

static void wal_put_uvarint(wal_buf_t *buf, uint64_t value)
{
    if (!wal_buf_reserve(buf, MDB_VARINT_MAX_SIZE))
        return;

    buf->size += mdb_uvarint_encode(buf->data + buf->size, value);
}

static void wal_put_string(wal_buf_t *buf, const char *str)
{
    size_t len = str == NULL ? 0 : strlen(str);

    wal_put_uvarint(buf, len);
    wal_put_bytes(buf, str, len);
}

/* A column: the size of the sequence of the n integers, and the sequence. */
static void wal_put_column(wal_buf_t *buf, const uint64_t *values, size_t n)
{
    size_t bound = mdb_codec_int_bound(n);

    if ((bound == 0) || !wal_buf_reserve(buf, MDB_VARINT_MAX_SIZE + bound)) {
        buf->failed = true;
        return;
    }

    /* the sequence after the room of its size, and then in its place */
    uint8_t *out = buf->data + buf->size;
    size_t size = mdb_codec_int_encode(values, n, out + MDB_VARINT_MAX_SIZE, bound);
    if (size == 0) {
        buf->failed = true;
        return;
    }

    size_t size_size = mdb_uvarint_encode(out, size);
    memmove(out + size_size, out + MDB_VARINT_MAX_SIZE, size);
    buf->size += size_size + size;
}

/* Start a record: the room of its header. */
static void wal_record_begin(wal_buf_t *buf)
{
    static const uint8_t header[WAL_RECORD_HEADER_SIZE];

    wal_put_bytes(buf, header, sizeof(header));
}

/* End the record that starts at start: its content is compressed if it is
 * smaller so, and its header is set. */
static void wal_record_end(wal_buf_t *buf, size_t start, uint8_t type)
{
    if (buf->failed)
        return;

    uint8_t *record = buf->data + start;
    uint8_t *content = record + WAL_RECORD_HEADER_SIZE;
    size_t size = buf->size - start - WAL_RECORD_HEADER_SIZE;
    uint8_t flags = 0;

    if ((size == 0) || (size > WAL_CONTENT_MAX)) {
        buf->failed = true;
        return;
    }

    if (size >= WAL_COMPRESS_MIN) {
        int bound = LZ4_compressBound((int)size);
        uint8_t *tmp = bound > 0 ? malloc(MDB_VARINT_MAX_SIZE + (size_t)bound) : NULL;
        if (tmp != NULL) {
            size_t size_size = mdb_uvarint_encode(tmp, size);
            int compressed = LZ4_compress_default((const char *)content, (char *)tmp + size_size,
                                                  (int)size, bound);
            if ((compressed > 0) && ((size_size + (size_t)compressed) < size)) {
                size = size_size + (size_t)compressed;
                memcpy(content, tmp, size);
                buf->size = start + WAL_RECORD_HEADER_SIZE + size;
                flags = WAL_FLAG_LZ4;
            }
            free(tmp);
        }
    }

    mdb_le32_put(record + WAL_REC_SIZE, (uint32_t)size);
    record[WAL_REC_TYPE] = type;
    record[WAL_REC_FLAGS] = flags;
    record[WAL_REC_FLAGS + 1] = 0;
    record[WAL_REC_FLAGS + 2] = 0;
    mdb_le32_put(record + WAL_REC_CRC,
                 mdb_crc32c(record + WAL_REC_TYPE, WAL_RECORD_HEADER_SIZE - WAL_REC_TYPE + size));
}

/* Writing */

struct wal_s {
    mdb_io_t *io;
    mdb_io_file_t *file;
    uint64_t seq;
    pthread_mutex_t lock; /* of the fields after it */
    uint64_t size;        /* where the next record is written */
    uint64_t synced;      /* bytes that are durable */
    uint64_t ticket;      /* of the last record */
    uint64_t durable;     /* the last ticket that is durable */
    uint64_t lists;       /* the number of the next list of the segment */
    bool failed;
    bool ended;           /* it has its close: nothing more is added */
};

int mdb_wal_open(mdb_io_t *io, const char *dir, const uint8_t *uuid, uint64_t seq, uint64_t ticket,
                 mdb_wal_t **ret_wal)
{
    if (ret_wal == NULL)
        return EINVAL;

    *ret_wal = NULL;

    if ((io == NULL) || (dir == NULL) || (uuid == NULL) || (seq == 0))
        return EINVAL;

    mdb_wal_t *wal = calloc(1, sizeof(*wal));
    if (wal == NULL)
        return ENOMEM;

    if (pthread_mutex_init(&wal->lock, NULL) != 0) {
        free(wal);
        return ENOMEM;
    }

    wal->io = io;
    wal->seq = seq;
    wal->ticket = ticket;
    wal->durable = ticket;

    char *path = wal_segment_path(dir, seq);
    int status = path == NULL ? ENOMEM : mdb_io_open(io, path, MDB_IO_WRITE, &wal->file);
    free(path);

    if (status == 0)
        status = wal_header_read(wal->file, uuid, seq, NULL, NULL);
    if (status == 0)
        status = mdb_io_size(wal->file, &wal->size);
    /* the numbers of the lists of its records are not known */
    if ((status == 0) && (wal->size != WAL_HEADER_SIZE))
        status = ENOTEMPTY;
    /* its header was made durable when it was created */
    wal->synced = wal->size;

    if (status != 0) {
        mdb_wal_close(wal);
        return status;
    }

    *ret_wal = wal;

    return 0;
}

void mdb_wal_close(mdb_wal_t *wal)
{
    if (wal == NULL)
        return;

    mdb_io_close(wal->file);
    pthread_mutex_destroy(&wal->lock);
    free(wal);
}

uint64_t mdb_wal_seq(mdb_wal_t *wal)
{
    return wal == NULL ? 0 : wal->seq;
}

uint64_t mdb_wal_size(mdb_wal_t *wal)
{
    if (wal == NULL)
        return 0;

    pthread_mutex_lock(&wal->lock);
    uint64_t size = wal->size;
    pthread_mutex_unlock(&wal->lock);

    return size;
}

uint64_t mdb_wal_ticket(mdb_wal_t *wal)
{
    if (wal == NULL)
        return 0;

    pthread_mutex_lock(&wal->lock);
    uint64_t ticket = wal->ticket;
    pthread_mutex_unlock(&wal->lock);

    return ticket;
}

uint64_t mdb_wal_durable(mdb_wal_t *wal)
{
    if (wal == NULL)
        return 0;

    pthread_mutex_lock(&wal->lock);
    uint64_t durable = wal->durable;
    pthread_mutex_unlock(&wal->lock);

    return durable;
}

bool mdb_wal_failed(mdb_wal_t *wal)
{
    if (wal == NULL)
        return true;

    pthread_mutex_lock(&wal->lock);
    bool failed = wal->failed;
    pthread_mutex_unlock(&wal->lock);

    return failed;
}

/* Write the records of the buffer at the end of the segment, with the lock:
 * the ticket is given after they are written. */
static int wal_write(mdb_wal_t *wal, const wal_buf_t *buf, uint64_t *ticket)
{
    if (wal->failed || wal->ended)
        return EIO;

    int status = mdb_io_pwrite(wal->file, buf->data, buf->size, wal->size);
    if (status != 0) {
        /* a part of a record can be in the file: what is added after it
         * would not be read */
        wal->failed = true;
        return status;
    }

    wal->size += buf->size;
    wal->ticket++;
    if (ticket != NULL)
        *ticket = wal->ticket;

    return 0;
}

/* Add the records of a buffer that is complete, and free it. */
static int wal_append(mdb_wal_t *wal, wal_buf_t *buf, uint64_t *ticket)
{
    int status = ENOMEM;

    if (!buf->failed) {
        pthread_mutex_lock(&wal->lock);
        status = wal_write(wal, buf, ticket);
        pthread_mutex_unlock(&wal->lock);
    }

    free(buf->data);

    return status;
}

/* The record of n points, from 1 to WAL_POINTS_MAX. ints has room for n
 * integers. */
static void wal_points_record(wal_buf_t *buf, size_t n, const uint64_t *ids,
                              const uint64_t *times, const uint8_t *types,
                              const uint64_t *intervals, const uint64_t *values, uint64_t *ints)
{
    size_t start = buf->size;

    wal_record_begin(buf);
    wal_put_uvarint(buf, n);
    wal_put_column(buf, ids, n);
    wal_put_column(buf, times, n);
    for (size_t i = 0; i < n; i++)
        ints[i] = types[i];
    wal_put_column(buf, ints, n);
    wal_put_column(buf, intervals, n);
    wal_put_column(buf, values, n);
    wal_record_end(buf, start, WAL_RECORD_POINTS);
}

int mdb_wal_append_points(mdb_wal_t *wal, size_t n, const uint64_t *ids, const uint64_t *times,
                          const uint8_t *types, const uint64_t *intervals, const uint64_t *values,
                          uint64_t *ticket)
{
    if ((wal == NULL) || (n == 0) || (ids == NULL) || (times == NULL) || (types == NULL) ||
        (intervals == NULL) || (values == NULL))
        return EINVAL;

    uint64_t stack[WAL_STACK_INTS];
    uint64_t *ints = stack;
    size_t max = n < WAL_POINTS_MAX ? n : WAL_POINTS_MAX;
    if (max > WAL_STACK_INTS) {
        ints = malloc(max * sizeof(*ints));
        if (ints == NULL)
            return ENOMEM;
    }

    /* All the records are written at once: all the points, or none */
    wal_buf_t buf = {0};
    for (size_t done = 0; done < n; done += max) {
        size_t num = (n - done) < max ? n - done : max;
        wal_points_record(&buf, num, ids + done, times + done, types + done, intervals + done,
                          values + done, ints);
    }

    if (ints != stack)
        free(ints);

    return wal_append(wal, &buf, ticket);
}

int mdb_wal_append_sample(mdb_wal_t *wal, mdb_wal_list_t *list, size_t n, const uint64_t *ids,
                          const uint8_t *types, const uint64_t *intervals, uint64_t time,
                          const uint64_t *values, uint64_t *ticket)
{
    if ((wal == NULL) || (list == NULL) || (list->prev == NULL) || (n == 0) ||
        (n > WAL_POINTS_MAX) || (values == NULL))
        return EINVAL;

    /* its series are only needed to define it */
    if ((list->seq != wal->seq) && ((ids == NULL) || (types == NULL) || (intervals == NULL)))
        return EINVAL;

    uint64_t stack[WAL_STACK_INTS];
    uint64_t *ints = stack;
    if (n > WAL_STACK_INTS) {
        ints = malloc(n * sizeof(*ints));
        if (ints == NULL)
            return ENOMEM;
    }

    wal_buf_t buf = {0};

    /* The list has its number in this segment: if not, the next one, and
     * its definition before the sample, that is the first one */
    pthread_mutex_lock(&wal->lock);
    bool defined = list->seq == wal->seq;
    uint64_t number = defined ? list->number : wal->lists;
    pthread_mutex_unlock(&wal->lock);

    if (!defined) {
        size_t start = buf.size;
        wal_record_begin(&buf);
        wal_put_uvarint(&buf, number);
        wal_put_uvarint(&buf, n);
        wal_put_column(&buf, ids, n);
        for (size_t i = 0; i < n; i++)
            ints[i] = types[i];
        wal_put_column(&buf, ints, n);
        wal_put_column(&buf, intervals, n);
        wal_record_end(&buf, start, WAL_RECORD_LIST);
    }

    size_t start = buf.size;
    wal_record_begin(&buf);
    wal_put_uvarint(&buf, number);
    wal_put_uvarint(&buf, time);
    for (size_t i = 0; i < n; i++)
        ints[i] = values[i] - (defined ? list->prev[i] : 0);
    wal_put_column(&buf, ints, n);
    wal_record_end(&buf, start, WAL_RECORD_SAMPLE);

    if (ints != stack)
        free(ints);

    int status = ENOMEM;
    if (!buf.failed) {
        pthread_mutex_lock(&wal->lock);
        /* the number is the one of the list if no other list took it */
        if (!defined && (number != wal->lists)) {
            status = EAGAIN;
        } else {
            status = wal_write(wal, &buf, ticket);
            if ((status == 0) && !defined)
                wal->lists++;
        }
        pthread_mutex_unlock(&wal->lock);
    }

    free(buf.data);

    /* another list was defined meanwhile: again, with the next number */
    if (status == EAGAIN)
        return mdb_wal_append_sample(wal, list, n, ids, types, intervals, time, values, ticket);

    if (status == 0) {
        list->seq = wal->seq;
        list->number = number;
        memcpy(list->prev, values, n * sizeof(*values));
    }

    return status;
}

int mdb_wal_append_series(mdb_wal_t *wal, uint64_t id, uint32_t metric, const char *name,
                          uint64_t created, const mdb_catalog_label_t *labels, size_t labels_num,
                          uint64_t *ticket)
{
    if ((wal == NULL) || (id == 0) || (metric == 0) || (name == NULL) ||
        ((labels == NULL) && (labels_num > 0)))
        return EINVAL;

    wal_buf_t buf = {0};

    wal_record_begin(&buf);
    wal_put_uvarint(&buf, id);
    wal_put_uvarint(&buf, metric);
    wal_put_string(&buf, name);
    wal_put_uvarint(&buf, created);
    wal_put_uvarint(&buf, labels_num);
    for (size_t i = 0; i < labels_num; i++) {
        wal_put_string(&buf, labels[i].name);
        wal_put_string(&buf, labels[i].value);
    }
    wal_record_end(&buf, 0, WAL_RECORD_SERIES);

    return wal_append(wal, &buf, ticket);
}

int mdb_wal_append_removal(mdb_wal_t *wal, uint64_t id, uint64_t time, uint64_t *ticket)
{
    if ((wal == NULL) || (id == 0))
        return EINVAL;

    wal_buf_t buf = {0};

    wal_record_begin(&buf);
    wal_put_uvarint(&buf, id);
    wal_put_uvarint(&buf, time);
    wal_record_end(&buf, 0, WAL_RECORD_REMOVAL);

    return wal_append(wal, &buf, ticket);
}

int mdb_wal_append_states(mdb_wal_t *wal, uint64_t id, uint32_t first, uint64_t time,
                          const char *const *names, size_t num, uint64_t *ticket)
{
    if ((wal == NULL) || (id == 0) || (names == NULL) || (num == 0) ||
        (first >= WAL_STATES_MAX) || (num > (WAL_STATES_MAX - first)))
        return EINVAL;

    for (size_t i = 0; i < num; i++) {
        if (names[i] == NULL)
            return EINVAL;
    }

    wal_buf_t buf = {0};

    wal_record_begin(&buf);
    wal_put_uvarint(&buf, id);
    wal_put_uvarint(&buf, first);
    wal_put_uvarint(&buf, time);
    wal_put_uvarint(&buf, num);
    for (size_t i = 0; i < num; i++)
        wal_put_string(&buf, names[i]);
    wal_record_end(&buf, 0, WAL_RECORD_STATES);

    return wal_append(wal, &buf, ticket);
}

int mdb_wal_append_family(mdb_wal_t *wal, const char *name, uint8_t type, const char *unit,
                          const char *help, uint64_t *ticket)
{
    if ((wal == NULL) || (name == NULL))
        return EINVAL;

    wal_buf_t buf = {0};

    wal_record_begin(&buf);
    wal_put_string(&buf, name);
    wal_put_bytes(&buf, &type, 1);
    wal_put_string(&buf, unit);
    wal_put_string(&buf, help);
    wal_record_end(&buf, 0, WAL_RECORD_FAMILY);

    return wal_append(wal, &buf, ticket);
}

void mdb_wal_set_ticket(mdb_wal_t *wal, uint64_t ticket)
{
    if (wal == NULL)
        return;

    pthread_mutex_lock(&wal->lock);
    if (ticket > wal->ticket)
        wal->ticket = ticket;
    if (wal->size == wal->synced)
        wal->durable = wal->ticket;
    pthread_mutex_unlock(&wal->lock);
}

int mdb_wal_end(mdb_wal_t *wal)
{
    if (wal == NULL)
        return EINVAL;

    wal_buf_t buf = {0};
    wal_record_begin(&buf);
    wal_put_uvarint(&buf, wal->seq);
    wal_record_end(&buf, 0, WAL_RECORD_CLOSE);

    int status = ENOMEM;

    pthread_mutex_lock(&wal->lock);
    if (wal->ended) {
        status = 0;
    } else if (wal->failed) {
        status = EIO;
    } else if (!buf.failed) {
        status = mdb_io_pwrite(wal->file, buf.data, buf.size, wal->size);
        if (status == 0) {
            wal->size += buf.size;
            wal->ended = true;
        } else {
            wal->failed = true;
        }
    }
    pthread_mutex_unlock(&wal->lock);

    free(buf.data);

    return status;
}

int mdb_wal_sync(mdb_wal_t *wal, uint64_t *durable)
{
    if (wal == NULL)
        return EINVAL;

    /* What was written before this moment is durable when the
     * synchronization ends: the records that are added meanwhile do not
     * wait for it */
    pthread_mutex_lock(&wal->lock);
    uint64_t ticket = wal->ticket;
    uint64_t size = wal->size;
    bool failed = wal->failed;
    bool pending = size > wal->synced;
    pthread_mutex_unlock(&wal->lock);

    int status = failed ? EIO : 0;
    if ((status == 0) && pending)
        status = mdb_io_sync(wal->file);

    pthread_mutex_lock(&wal->lock);
    if (status != 0) {
        wal->failed = true;
    } else {
        if (size > wal->synced)
            wal->synced = size;
        if (ticket > wal->durable)
            wal->durable = ticket;
    }
    if (durable != NULL)
        *durable = wal->durable;
    pthread_mutex_unlock(&wal->lock);

    return status;
}

int mdb_wal_segment_end(mdb_io_t *io, const char *dir, uint64_t seq, uint64_t valid)
{
    if ((io == NULL) || (dir == NULL) || (seq == 0) || (valid < WAL_HEADER_SIZE))
        return EINVAL;

    char *path = wal_segment_path(dir, seq);
    if (path == NULL)
        return ENOMEM;

    mdb_io_file_t *file = NULL;
    int status = mdb_io_open(io, path, MDB_IO_WRITE, &file);
    free(path);
    if (status != 0)
        return status;

    wal_buf_t buf = {0};
    wal_record_begin(&buf);
    wal_put_uvarint(&buf, seq);
    wal_record_end(&buf, 0, WAL_RECORD_CLOSE);

    uint64_t size = 0;
    status = buf.failed ? ENOMEM : mdb_io_size(file, &size);
    /* what is after the last record that is valid is not of the segment */
    if ((status == 0) && (size > valid))
        status = mdb_io_truncate(file, valid);
    if ((status == 0) && (size < valid))
        status = EBADMSG;
    if (status == 0)
        status = mdb_io_pwrite(file, buf.data, buf.size, valid);
    if (status == 0)
        status = mdb_io_sync(file);

    free(buf.data);
    mdb_io_close(file);

    return status;
}

/* Reading */

/* A list of a segment that is read. */
typedef struct {
    size_t n;
    uint64_t *ids;
    uint64_t *types;
    uint64_t *intervals;
    uint64_t *prev;
} wal_read_list_t;

/* What is used to read the records of a segment. */
typedef struct {
    uint64_t seq;
    const mdb_wal_reader_t *reader;
    void *ctx;
    mdb_wal_read_t *info;
    wal_read_list_t *lists;
    size_t lists_num;
    size_t lists_alloc;
    uint8_t *content; /* of a record that was compressed */
    size_t content_alloc;
    uint64_t *ints; /* the columns of a record */
    size_t ints_alloc;
    char *strings;
    size_t strings_alloc;
    mdb_catalog_label_t *labels;
    size_t labels_alloc;
} wal_reading_t;

static void wal_reading_free(wal_reading_t *reading)
{
    for (size_t i = 0; i < reading->lists_num; i++)
        free(reading->lists[i].ids);
    free(reading->lists);
    free(reading->content);
    free(reading->ints);
    free(reading->strings);
    free(reading->labels);
}

/* What is left of the content of a record. */
typedef struct {
    const uint8_t *pos;
    const uint8_t *end;
    char *strings;
} wal_content_t;

static bool wal_get_uvarint(wal_content_t *content, uint64_t *value)
{
    size_t size = mdb_uvarint_decode(content->pos, (size_t)(content->end - content->pos), value);
    if (size == 0)
        return false;

    content->pos += size;

    return true;
}

static bool wal_get_string(wal_content_t *content, const char **str)
{
    uint64_t len = 0;

    if (!wal_get_uvarint(content, &len) || (len > (uint64_t)(content->end - content->pos)))
        return false;

    if (memchr(content->pos, 0, (size_t)len) != NULL)
        return false;

    memcpy(content->strings, content->pos, (size_t)len);
    content->strings[len] = '\0';
    *str = content->strings;
    content->strings += len + 1;
    content->pos += len;

    return true;
}

/* A column of n integers, in out. */
static bool wal_get_column(wal_content_t *content, uint64_t *out, size_t n)
{
    uint64_t size = 0;

    if (!wal_get_uvarint(content, &size) || (size == 0) ||
        (size > (uint64_t)(content->end - content->pos)))
        return false;

    if (mdb_codec_int_decode(content->pos, (size_t)size, out, n) != size)
        return false;

    content->pos += size;

    return true;
}

static int wal_grow(void *ptr, size_t *alloc, size_t need, size_t item)
{
    if (need <= *alloc)
        return 0;

    size_t size = *alloc == 0 ? 64 : *alloc;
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

/* What reading a record returns that is not an error: the record is not
 * valid, and it is the close of the segment. The functions of the reader
 * return an errno, that is not any of them. */
#define WAL_INVALID (-2)
#define WAL_CLOSE (-1)

/* The records: they return 0, WAL_INVALID, or the error: the one of the
 * function of the reader, or that there is no memory. */

static int wal_read_points(wal_reading_t *reading, wal_content_t *content)
{
    uint64_t n = 0;

    if (!wal_get_uvarint(content, &n) || (n == 0) || (n > WAL_POINTS_MAX))
        return WAL_INVALID;

    int status = wal_grow(&reading->ints, &reading->ints_alloc, 5 * (size_t)n,
                          sizeof(*reading->ints));
    if (status != 0)
        return status;

    uint64_t *columns = reading->ints;
    for (size_t i = 0; i < 5; i++) {
        if (!wal_get_column(content, columns + i * n, (size_t)n))
            return WAL_INVALID;
    }

    if (content->pos != content->end)
        return WAL_INVALID;

    reading->info->points += n;

    if (reading->reader->points == NULL)
        return 0;

    return reading->reader->points(reading->ctx, (size_t)n, columns, columns + n,
                                   columns + 2 * n, columns + 3 * n, columns + 4 * n);
}

static int wal_read_list(wal_reading_t *reading, wal_content_t *content)
{
    uint64_t number = 0;
    uint64_t n = 0;

    /* the lists of a segment have their numbers in order */
    if (!wal_get_uvarint(content, &number) || (number != reading->lists_num) ||
        !wal_get_uvarint(content, &n) || (n == 0) || (n > WAL_POINTS_MAX))
        return WAL_INVALID;

    int status = wal_grow(&reading->lists, &reading->lists_alloc, reading->lists_num + 1,
                          sizeof(*reading->lists));
    if (status != 0)
        return status;

    /* its three columns, and the values of its last sample */
    uint64_t *ints = calloc(4 * (size_t)n, sizeof(*ints));
    if (ints == NULL)
        return ENOMEM;

    for (size_t i = 0; i < 3; i++) {
        if (!wal_get_column(content, ints + i * n, (size_t)n)) {
            free(ints);
            return WAL_INVALID;
        }
    }

    if (content->pos != content->end) {
        free(ints);
        return WAL_INVALID;
    }

    wal_read_list_t *list = &reading->lists[reading->lists_num++];
    list->n = (size_t)n;
    list->ids = ints;
    list->types = ints + n;
    list->intervals = ints + 2 * n;
    list->prev = ints + 3 * n;

    return 0;
}

static int wal_read_sample(wal_reading_t *reading, wal_content_t *content)
{
    uint64_t number = 0;
    uint64_t time = 0;

    if (!wal_get_uvarint(content, &number) || (number >= reading->lists_num) ||
        !wal_get_uvarint(content, &time))
        return WAL_INVALID;

    wal_read_list_t *list = &reading->lists[number];
    size_t n = list->n;

    int status = wal_grow(&reading->ints, &reading->ints_alloc, 2 * n, sizeof(*reading->ints));
    if (status != 0)
        return status;

    uint64_t *values = reading->ints;
    uint64_t *times = reading->ints + n;
    if (!wal_get_column(content, values, n) || (content->pos != content->end))
        return WAL_INVALID;

    /* every value is the one of the sample before and what it has changed */
    for (size_t i = 0; i < n; i++) {
        values[i] += list->prev[i];
        list->prev[i] = values[i];
        times[i] = time;
    }

    reading->info->points += n;

    if (reading->reader->points == NULL)
        return 0;

    return reading->reader->points(reading->ctx, n, list->ids, times, list->types,
                                   list->intervals, values);
}

static int wal_read_series(wal_reading_t *reading, wal_content_t *content)
{
    uint64_t id = 0;
    uint64_t metric = 0;
    uint64_t created = 0;
    uint64_t labels_num = 0;
    const char *name = NULL;

    if (!wal_get_uvarint(content, &id) || (id == 0) || !wal_get_uvarint(content, &metric) ||
        (metric == 0) || (metric > UINT32_MAX) || !wal_get_string(content, &name) ||
        !wal_get_uvarint(content, &created) || !wal_get_uvarint(content, &labels_num))
        return WAL_INVALID;

    /* a label has two bytes at least */
    if (labels_num > ((uint64_t)(content->end - content->pos) / 2))
        return WAL_INVALID;

    int status = wal_grow(&reading->labels, &reading->labels_alloc, (size_t)labels_num + 1,
                          sizeof(*reading->labels));
    if (status != 0)
        return status;

    for (size_t i = 0; i < labels_num; i++) {
        if (!wal_get_string(content, &reading->labels[i].name) ||
            !wal_get_string(content, &reading->labels[i].value))
            return WAL_INVALID;
    }

    if (content->pos != content->end)
        return WAL_INVALID;

    if (reading->reader->series == NULL)
        return 0;

    return reading->reader->series(reading->ctx, id, (uint32_t)metric, name, created,
                                   reading->labels, (size_t)labels_num);
}

static int wal_read_states(wal_reading_t *reading, wal_content_t *content)
{
    uint64_t id = 0;
    uint64_t first = 0;
    uint64_t time = 0;
    uint64_t num = 0;

    if (!wal_get_uvarint(content, &id) || (id == 0) || !wal_get_uvarint(content, &first) ||
        (first >= WAL_STATES_MAX) || !wal_get_uvarint(content, &time) ||
        !wal_get_uvarint(content, &num) || (num == 0) || (num > (WAL_STATES_MAX - first)))
        return WAL_INVALID;

    int status = wal_grow(&reading->labels, &reading->labels_alloc, (size_t)num + 1,
                          sizeof(*reading->labels));
    if (status != 0)
        return status;

    for (size_t i = 0; i < num; i++) {
        reading->labels[i].value = NULL;
        if (!wal_get_string(content, &reading->labels[i].name))
            return WAL_INVALID;
    }

    if (content->pos != content->end)
        return WAL_INVALID;

    if (reading->reader->states == NULL)
        return 0;

    return reading->reader->states(reading->ctx, id, (uint32_t)first, time, reading->labels,
                                   (size_t)num);
}

static int wal_read_removal(wal_reading_t *reading, wal_content_t *content)
{
    uint64_t id = 0;
    uint64_t time = 0;

    if (!wal_get_uvarint(content, &id) || (id == 0) || !wal_get_uvarint(content, &time) ||
        (content->pos != content->end))
        return WAL_INVALID;

    if (reading->reader->removal == NULL)
        return 0;

    return reading->reader->removal(reading->ctx, id, time);
}

static int wal_read_family(wal_reading_t *reading, wal_content_t *content)
{
    const char *name = NULL;
    const char *unit = NULL;
    const char *help = NULL;

    if (!wal_get_string(content, &name) || (content->pos == content->end))
        return WAL_INVALID;

    uint8_t type = *content->pos++;
    if (!wal_get_string(content, &unit) || !wal_get_string(content, &help) ||
        (content->pos != content->end))
        return WAL_INVALID;

    if (reading->reader->family == NULL)
        return 0;

    return reading->reader->family(reading->ctx, name, type, unit, help);
}

/* Read a record that has its CRC: record are its bytes from the type.
 * Returns WAL_INVALID if it is not valid, and WAL_CLOSE for the one of
 * close. */
static int wal_read_record(wal_reading_t *reading, const uint8_t *record, size_t size)
{
    uint8_t type = record[0];
    uint8_t flags = record[1];
    const uint8_t *data = record + (WAL_RECORD_HEADER_SIZE - WAL_REC_TYPE);

    if ((flags & ~WAL_FLAG_LZ4) != 0)
        return WAL_INVALID;

    if (flags & WAL_FLAG_LZ4) {
        uint64_t full = 0;
        size_t full_size = mdb_uvarint_decode(data, size, &full);
        if ((full_size == 0) || (full == 0) || (full > WAL_CONTENT_MAX) ||
            (full <= (size - full_size)))
            return WAL_INVALID;

        int status = wal_grow(&reading->content, &reading->content_alloc, (size_t)full, 1);
        if (status != 0)
            return status;

        int got = LZ4_decompress_safe((const char *)data + full_size, (char *)reading->content,
                                      (int)(size - full_size), (int)full);
        if ((got < 0) || ((uint64_t)got != full))
            return WAL_INVALID;

        data = reading->content;
        size = (size_t)full;
    }

    /* room for the end of every string */
    int status = wal_grow(&reading->strings, &reading->strings_alloc, 2 * size + 1, 1);
    if (status != 0)
        return status;

    wal_content_t content = {.pos = data, .end = data + size, .strings = reading->strings};

    switch ((mdb_wal_record_type_t)type) {
    case WAL_RECORD_POINTS:
        return wal_read_points(reading, &content);
    case WAL_RECORD_SERIES:
        return wal_read_series(reading, &content);
    case WAL_RECORD_REMOVAL:
        return wal_read_removal(reading, &content);
    case WAL_RECORD_STATES:
        return wal_read_states(reading, &content);
    case WAL_RECORD_FAMILY:
        return wal_read_family(reading, &content);
    case WAL_RECORD_LIST:
        return wal_read_list(reading, &content);
    case WAL_RECORD_SAMPLE:
        return wal_read_sample(reading, &content);
    case WAL_RECORD_CLOSE: {
        uint64_t seq = 0;
        if (!wal_get_uvarint(&content, &seq) || (seq != reading->seq) ||
            (content.pos != content.end))
            return WAL_INVALID;
        return WAL_CLOSE;
    }
    }

    return WAL_INVALID;
}

int mdb_wal_read(mdb_io_t *io, const char *dir, const uint8_t *uuid, uint64_t seq,
                 const mdb_wal_reader_t *reader, void *ctx, mdb_wal_read_t *ret_info)
{
    if ((io == NULL) || (dir == NULL) || (seq == 0))
        return EINVAL;

    char *path = wal_segment_path(dir, seq);
    if (path == NULL)
        return ENOMEM;

    int status = mdb_wal_read_file(io, path, uuid, seq, reader, ctx, ret_info);

    free(path);

    return status;
}

int mdb_wal_read_file(mdb_io_t *io, const char *path, const uint8_t *uuid, uint64_t seq,
                      const mdb_wal_reader_t *reader, void *ctx, mdb_wal_read_t *ret_info)
{
    static const mdb_wal_reader_t no_reader;

    if ((io == NULL) || (path == NULL))
        return EINVAL;

    mdb_io_file_t *file = NULL;
    int status = mdb_io_open(io, path, MDB_IO_READ, &file);
    if (status != 0)
        return status;

    mdb_wal_read_t info = {0};
    wal_reading_t reading = {.reader = reader != NULL ? reader : &no_reader, .ctx = ctx,
                             .info = &info};
    uint8_t *buf = NULL;

    status = wal_header_read(file, uuid, seq, info.uuid, &info.seq);
    reading.seq = info.seq;
    if (status == 0)
        status = mdb_io_size(file, &info.size);

    /* The records, one after another: the buffer has the bytes of the file
     * from buf_offset. A small segment is read at once. */
    size_t buf_alloc = WAL_READ_SIZE;
    if ((status == 0) && (info.size < WAL_READ_SIZE))
        buf_alloc = info.size < 4096 ? 4096 : (size_t)info.size;
    if (status == 0) {
        buf = malloc(buf_alloc);
        if (buf == NULL)
            status = ENOMEM;
    }

    size_t buf_size = 0;
    uint64_t buf_offset = WAL_HEADER_SIZE;
    uint64_t offset = WAL_HEADER_SIZE;
    info.valid = offset;

    while (status == 0) {
        size_t have = (size_t)(buf_offset + buf_size - offset);
        const uint8_t *record = buf + (offset - buf_offset);
        size_t need = WAL_RECORD_HEADER_SIZE;

        if (have >= WAL_RECORD_HEADER_SIZE) {
            size_t size = mdb_le32_get(record + WAL_REC_SIZE);
            /* a record that is not valid: the segment ends here */
            if ((size == 0) || (size > WAL_CONTENT_MAX))
                break;
            need += size;
        }

        if (have < need) {
            /* more bytes of the file, after the ones that are not read yet */
            if ((info.size - offset) < need)
                break;

            if (need > buf_alloc) {
                uint8_t *tmp = realloc(buf, need);
                if (tmp == NULL) {
                    status = ENOMEM;
                    break;
                }
                buf = tmp;
                buf_alloc = need;
                record = buf + (offset - buf_offset);
            }

            memmove(buf, record, have);
            buf_offset = offset;
            buf_size = have;

            size_t more = buf_alloc - buf_size;
            if (more > (info.size - buf_offset - buf_size))
                more = (size_t)(info.size - buf_offset - buf_size);

            status = mdb_io_pread_all(file, buf + buf_size, more, buf_offset + buf_size);
            buf_size += more;
            continue;
        }

        size_t size = need - WAL_RECORD_HEADER_SIZE;
        uint32_t crc = mdb_crc32c(record + WAL_REC_TYPE,
                                  WAL_RECORD_HEADER_SIZE - WAL_REC_TYPE + size);
        if (!wal_crc_ok(mdb_le32_get(record + WAL_REC_CRC), crc))
            break;

        status = wal_read_record(&reading, record + WAL_REC_TYPE, size);
        if (status == WAL_CLOSE) {
            /* its close: what is after it is not of the segment */
            info.closed = true;
            info.valid = offset + need;
            status = 0;
            break;
        }

        if (status == WAL_INVALID) {
            status = 0;
            break;
        }

        if (status != 0)
            break;

        offset += need;
        info.valid = offset;
        info.records++;
    }

    free(buf);
    wal_reading_free(&reading);
    mdb_io_close(file);

    if ((status == 0) && (ret_info != NULL))
        *ret_info = info;

    return status;
}
