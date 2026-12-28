/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libmdb/catalog.h"
#include "libmdb/io.h"

/* The WAL of a database: what was inserted and is not in the data files yet.
 * It is a succession of segments, files where records are added at their
 * end: wal/00000088.wal is the segment of the sequence 0x88, its number in
 * hexadecimal as all the ones of the names of the files (see io.h). The flush
 * number n writes in data files what the segment n has, and after it the
 * segment is deleted.
 *
 * All the integers of fixed size are little endian. "uvarint" is an unsigned
 * integer of variable length (LEB128), and a string is a uvarint with its
 * size in bytes and its bytes. A CRC is the CRC-32C of crc32c.h.
 *
 * The header of a segment:
 *
 *      0   8  "NCMDBWL1"
 *      8   4  version of the format: 1
 *     12   4  reserved
 *     16  16  uuid of the database
 *     32   8  sequence, that is in its name
 *     40   4  reserved
 *     44   4  CRC of the bytes 0..43
 *
 * A record:
 *
 *      0   4  size of the content in bytes
 *      4   4  CRC from the byte 8 to the end of the record
 *      8   1  type
 *      9   1  flags: bit 0, the content is compressed with lz4
 *     10   2  reserved
 *     12      content
 *
 * A record with a size of 0, with a type that is not known or with a CRC
 * that is not the one of its bytes is not valid. A content that is
 * compressed starts with a uvarint with its size without compression: it is
 * only compressed if it is smaller.
 *
 * A column is a uvarint with its size in bytes and a sequence of integers
 * (see mdb_codec_int_t), as many as the record says.
 *
 *   1  points   uvarint number of points n, from 1 to 65536, and five
 *               columns of n integers: the ID of the series of every point,
 *               its time in milliseconds, the type of its value
 *               (mdb_value_type_t), the interval of its series in
 *               milliseconds and the 64 bits of its value: 1 for an info,
 *               the mask of its states for a state set
 *   2  series   uvarint ID, uvarint number of its metric, string name of
 *               the metric, uvarint time when it was created in
 *               milliseconds, uvarint number of labels and, for every one,
 *               string name and string value
 *   3  removal  uvarint ID, uvarint time of the removal in milliseconds
 *   4  family   string name, byte type (metric_type_t), string unit, string
 *               help
 *   5  list     uvarint number of the list, uvarint number of series n, from
 *               1 to 65536, and three columns of n integers: the ID, the
 *               type of the value and the interval of every series
 *   6  sample   uvarint number of the list, uvarint time in milliseconds,
 *               and a column with, for every series of the list, its value
 *               minus the one that it had in the sample before of the list
 *               in the segment, or its value in the first one: the 64 bits,
 *               modulo 2^64
 *   7  close    uvarint sequence of the segment
 *   8  states   uvarint ID of a series that is a state set, uvarint number
 *               of the bit of the first state, from 0 to 63, uvarint time
 *               when they were added in milliseconds, uvarint number of
 *               states, from 1 to 64, and for every one string name: as
 *               the record of the catalog (see catalog.h)
 *
 * A list is defined in every segment before its first sample, with a number
 * that is only of that segment: the first list of a segment is the 0, and
 * every one has the next number. So a segment is read without the ones
 * before it. The record of a series is before its points, and the points of
 * a series are in a segment in the order of their times. The record of the
 * states of a state set is before the first point that has their bits.
 *
 * A segment that is not written anymore ends with a record of close. The
 * one that is being written does not have it: it ends at the end of the file
 * or in the first record that is not valid, that is where the power was cut.
 * When the segments are read, one that ends without its close is the last
 * one that is read: what is read is always the first part of what was
 * written.
 *
 * What is written is durable after mdb_wal_sync. Every record that is added
 * has a ticket, a number that grows: after it all the tickets that were
 * given before it started are durable.
 *
 * If a write or a synchronization fails nothing more is added: the segment
 * can end in a part of a record, and what is after it would not be read.
 *
 * The functions return 0, or an errno:
 *
 *   EBADMSG  the segment has not its header, or it is of another database
 *   ENOTSUP  the segment is of a version that is not known
 *
 * and the ones of the file system. A WAL can be used by several threads.
 */

#define WAL_VERSION 1
#define WAL_UUID_SIZE 16
#define WAL_HEADER_SIZE 48
#define WAL_RECORD_HEADER_SIZE 12

/* The points of a record, and the series of a list. */
#define WAL_POINTS_MAX 65536

/* The states of a state set: the bits of a mask of 64. */
#define WAL_STATES_MAX 64

/* The biggest content of a record that is written and read. */
#define WAL_CONTENT_MAX (16 * 1024 * 1024)

typedef enum {
    WAL_RECORD_POINTS = 1,
    WAL_RECORD_SERIES = 2,
    WAL_RECORD_REMOVAL = 3,
    WAL_RECORD_FAMILY = 4,
    WAL_RECORD_LIST = 5,
    WAL_RECORD_SAMPLE = 6,
    WAL_RECORD_CLOSE = 7,
    WAL_RECORD_STATES = 8,
} mdb_wal_record_type_t;

/* The path of a segment of the database of dir, in buf. Returns
 * ENAMETOOLONG if it does not fit. */
int mdb_wal_path(const char *dir, uint64_t seq, char *buf, size_t buf_size);

/* The sequence of a segment from the name of its file: false if it is not
 * the name of one. */
bool mdb_wal_parse_name(const char *name, uint64_t *seq);

/* Create a segment, with its header: when it returns 0 it is durable, with
 * its name. Returns EEXIST if it exists. */
int mdb_wal_segment_create(mdb_io_t *io, const char *dir, const uint8_t *uuid, uint64_t seq);

/* Writing */

typedef struct wal_s mdb_wal_t;

/* What a list has of the WAL: where it is defined, and the values of its
 * last sample there. It is of who has the list, that sets all to 0 and prev
 * with room for the values of the list. It is used by one thread at a time. */
typedef struct {
    uint64_t seq;    /* the segment where it is defined, 0 if in none */
    uint64_t number; /* its number in that segment */
    uint64_t *prev;  /* the 64 bits of every value of its last sample */
} mdb_wal_list_t;

/* Look at the header of a segment: 0 if it is the segment seq of the
 * database (uuid can be NULL for any), ENOENT if there is no file, EBADMSG
 * if it is not, ENOTSUP if it is of a version that is not known. Its
 * records are not read. */
int mdb_wal_segment_check(mdb_io_t *io, const char *dir, const uint8_t *uuid, uint64_t seq);

/* Open a segment that was created and has no records, to add them. ticket
 * is the last one that was given: the ones of this WAL are after it.
 * Returns ENOTEMPTY if the segment has records. */
int mdb_wal_open(mdb_io_t *io, const char *dir, const uint8_t *uuid, uint64_t seq, uint64_t ticket,
                 mdb_wal_t **wal);

/* Close the segment: what is not synchronized is not made durable. */
void mdb_wal_close(mdb_wal_t *wal);

uint64_t mdb_wal_seq(mdb_wal_t *wal);

/* The size of the segment in bytes. */
uint64_t mdb_wal_size(mdb_wal_t *wal);

/* The last ticket that was given, and the last one that is durable. */
uint64_t mdb_wal_ticket(mdb_wal_t *wal);

uint64_t mdb_wal_durable(mdb_wal_t *wal);

/* True if a write or a synchronization failed: nothing more is added. */
bool mdb_wal_failed(mdb_wal_t *wal);

/* Add the points: n of them, in one record or in several if they are more
 * than WAL_POINTS_MAX. types has the mdb_value_type_t of every one and
 * values the 64 bits of its value. ticket, that can be NULL, is the one of
 * the last record. Returns EIO if the WAL has failed. */
int mdb_wal_append_points(mdb_wal_t *wal, size_t n, const uint64_t *ids, const uint64_t *times,
                          const uint8_t *types, const uint64_t *intervals, const uint64_t *values,
                          uint64_t *ticket);

/* Add a sample of a list: its n values, from 1 to WAL_POINTS_MAX, at a
 * time. If the list is not defined in the segment (list->seq is not
 * mdb_wal_seq) its definition is added before, with the IDs, the types and the
 * intervals of its series: they can be NULL if it is defined. */
int mdb_wal_append_sample(mdb_wal_t *wal, mdb_wal_list_t *list, size_t n, const uint64_t *ids,
                          const uint8_t *types, const uint64_t *intervals, uint64_t time,
                          const uint64_t *values, uint64_t *ticket);

int mdb_wal_append_series(mdb_wal_t *wal, uint64_t id, uint32_t metric, const char *name,
                          uint64_t created, const mdb_catalog_label_t *labels, size_t labels_num,
                          uint64_t *ticket);

int mdb_wal_append_removal(mdb_wal_t *wal, uint64_t id, uint64_t time, uint64_t *ticket);

/* The states of a state set: num of them from the bit first, that were
 * added at time. */
int mdb_wal_append_states(mdb_wal_t *wal, uint64_t id, uint32_t first, uint64_t time,
                          const char *const *names, size_t num, uint64_t *ticket);

/* unit and help can be NULL. */
int mdb_wal_append_family(mdb_wal_t *wal, const char *name, uint8_t type, const char *unit,
                          const char *help, uint64_t *ticket);

/* Make durable what was added. durable, that can be NULL, is the last
 * ticket that is durable: the last one that was given before the call, or
 * one after it. */
int mdb_wal_sync(mdb_wal_t *wal, uint64_t *durable);

/* The last ticket that was given before this segment has records: its ones
 * are after it. It is for a segment that was opened before the one before
 * it was left. */
void mdb_wal_set_ticket(mdb_wal_t *wal, uint64_t ticket);

/* Add the close of the segment: it is the last record of a segment that is
 * left for another one, and nothing more is added after it. It is durable
 * after the next mdb_wal_sync. Returns 0, also if it had it, or EIO if the WAL
 * has failed. */
int mdb_wal_end(mdb_wal_t *wal);

/* Reading */

/* The functions that are called with what the records of a segment have, in
 * their order. The samples of the lists are given as points. The arrays and
 * the strings are only valid in the call. If one of them does not return 0
 * the segment is not read anymore, and that is what mdb_wal_read returns. The
 * ones that are NULL are not called. */
typedef struct {
    int (*points)(void *ctx, size_t n, const uint64_t *ids, const uint64_t *times,
                  const uint64_t *types, const uint64_t *intervals, const uint64_t *values);
    int (*series)(void *ctx, uint64_t id, uint32_t metric, const char *name, uint64_t created,
                  const mdb_catalog_label_t *labels, size_t labels_num);
    int (*removal)(void *ctx, uint64_t id, uint64_t time);
    int (*family)(void *ctx, const char *name, uint8_t type, const char *unit, const char *help);
    /* the name of every state is the name of a label, that has no value */
    int (*states)(void *ctx, uint64_t id, uint32_t first, uint64_t time,
                  const mdb_catalog_label_t *states, size_t states_num);
} mdb_wal_reader_t;

/* What was found when a segment was read. */
typedef struct {
    uint8_t uuid[WAL_UUID_SIZE]; /* the ones of its header */
    uint64_t seq;
    bool closed;      /* it ends with its record of close */
    uint64_t size;    /* bytes of the file */
    uint64_t valid;   /* bytes of the header and of the records that are valid */
    uint64_t records; /* without the one of close */
    uint64_t points;
} mdb_wal_read_t;

/* Read the records of a segment, until its close, its end or the first
 * record that is not valid. info can be NULL. */
int mdb_wal_read(mdb_io_t *io, const char *dir, const uint8_t *uuid, uint64_t seq,
                 const mdb_wal_reader_t *reader, void *ctx, mdb_wal_read_t *info);

/* The same with the path of the file, for a segment that is not in the
 * directory of its database. With seq 0 it can be any segment. */
int mdb_wal_read_file(mdb_io_t *io, const char *path, const uint8_t *uuid, uint64_t seq,
                      const mdb_wal_reader_t *reader, void *ctx, mdb_wal_read_t *info);

/* End a segment that has no close: it is cut after its valid first bytes,
 * the ones that mdb_wal_read says, its close is added and it is made durable. */
int mdb_wal_segment_end(mdb_io_t *io, const char *dir, uint64_t seq, uint64_t valid);
