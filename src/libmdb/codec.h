/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <stddef.h>
#include <stdint.h>

/* Encoding of a sequence of 64 bit integers: the timestamps (in milliseconds),
 * the integer counters and gauges and the integers that ALP produces.
 * It is the first byte of the encoded sequence: the encoder calculates the
 * size of all of them and uses the smallest one.
 * The arithmetic is modulo 2^64: the same sequence is valid for int64_t and
 * uint64_t values, and nothing is lost.
 *
 * A "frame of reference" (FOR) stores every value as its distance to a base
 * in a fixed number of bits (the width). The base is the minimum of the
 * values as unsigned or as signed integers, the one that needs less bits:
 * values around zero or around 2^63 are both stored in few bits.
 *
 * After the first byte, where "int" is an integer of variable length
 * (zigzag and LEB128) and "packed" are integers of width bits, with the
 * least significant bit first:
 *
 *   RAW          n values of 8 bytes, little endian
 *   CONST        int value
 *   CONST_DELTA  int first, int delta
 *   FOR          int base, byte width, n packed (value - base)
 *   DELTA_FOR    int first, int base, byte width, n - 1 packed (delta - base)
 *   DELTA2_FOR   int first, int first delta, int base, byte width,
 *                n - 2 packed (delta of the deltas - base)
 *   RLE          runs of values that are the same one, until they have the
 *                n values: int (value - value of the run before, that is 0
 *                for the first run), uint number of values of the run
 *   DELTA_RLE    int first, and the runs of the n - 1 deltas, like the ones
 *                of RLE: a counter with a rate that changes few times, or
 *                regular timestamps where some points are missing
 *   DELTA_PFOR   a frame of reference of the deltas with exceptions (patches),
 *                the deltas that do not fit in the width, that is the one
 *                of the other ones: a counter that is reset, or timestamps
 *                with jitter where some points are missing.
 *                int first, uint number of exceptions, int base, byte width,
 *                n - 1 packed (delta - base, 0 in an exception), and for
 *                every exception: uint number of deltas between it and the
 *                exception before it (or the first delta), int (delta - base)
 *
 * "uint" is an unsigned integer of variable length (LEB128).
 */
typedef enum {
    MDB_CODEC_INT_RAW = 0,
    MDB_CODEC_INT_CONST,
    MDB_CODEC_INT_CONST_DELTA,
    MDB_CODEC_INT_FOR,
    MDB_CODEC_INT_DELTA_FOR,
    MDB_CODEC_INT_DELTA2_FOR,
    MDB_CODEC_INT_RLE,
    MDB_CODEC_INT_DELTA_RLE,
    MDB_CODEC_INT_DELTA_PFOR,
} mdb_codec_int_t;

/* Encoding of the values of a block. */
typedef enum {
    MDB_CODEC_VALUE_NONE = 0,  /* MDB_VALUE_TYPE_INFO: only timestamps */
    MDB_CODEC_VALUE_INT,       /* sequence of integers (mdb_codec_int_t) */
    MDB_CODEC_VALUE_BITMAP,    /* MDB_VALUE_TYPE_BOOL: one bit per point */
    MDB_CODEC_VALUE_FLOAT_RAW, /* n doubles of 8 bytes */
    MDB_CODEC_VALUE_ALP,       /* exponent, exceptions and a sequence of
                                  integers */
} mdb_codec_value_t;

/* Maximum size in bytes of the encoded sequence of n integers,
 * 0 if n is too big. */
size_t mdb_codec_int_bound(size_t n);

/* Encode the n integers of in. Returns the number of bytes written in out,
 * 0 if they do not fit in out_size bytes: mdb_codec_int_bound(n) bytes are
 * always enough. */
size_t mdb_codec_int_encode(const uint64_t *in, size_t n, uint8_t *out, size_t out_size);

/* Decode n integers, the number of them that was encoded, from the in_size
 * bytes of in. Returns the number of bytes read, 0 if the sequence is not
 * valid or it is not complete. It never reads after in_size bytes. */
size_t mdb_codec_int_decode(const uint8_t *in, size_t in_size, uint64_t *out, size_t n);

/* Set the encodings that mdb_codec_int_encode can use, one bit for every
 * mdb_codec_int_t (MDB_CODEC_INT_RAW is always used when no other is
 * smaller), and return the ones that it had: all of them by default.
 * It is to measure what every encoding saves (see codec_bench.c), and it
 * is not safe with other threads that encode. All of them are always decoded. */
uint32_t mdb_codec_int_set_modes(uint32_t modes);

/* ALP: the doubles that were decimal numbers with few digits are stored as
 * integers, see codec_alp.c. The doubles are given, and returned, with their
 * 64 bits in integers: no bit of them is lost, also in NaN, the infinites
 * and -0.0.
 *
 * The encoded sequence has: byte exponent, 2 bytes with the number of
 * exceptions, the sequence of integers (mdb_codec_int_t) of the
 * n doubles, the position of every exception in 2 bytes and the 8 bytes of
 * every exception. The integers of more than a byte are little endian.
 *
 * Encode the n doubles of in, from 1 to 65535. scratch has room for n
 * integers. Returns the number of bytes written in out, 0 if they do not fit
 * in out_size bytes or the doubles are not decimal numbers that can be stored
 * as integers: with out_size the size of another encoding, the result is 0
 * if this one is not smaller. */
size_t mdb_codec_alp_encode(const uint64_t *in, size_t n, uint64_t *scratch,
                            uint8_t *out, size_t out_size);

/* Decode n doubles, the number of them that was encoded, from the in_size
 * bytes of in. Returns the number of bytes read, 0 if the sequence is not
 * valid or it is not complete. It never reads after in_size bytes. */
size_t mdb_codec_alp_decode(const uint8_t *in, size_t in_size, uint64_t *out, size_t n);

/* Encoding of points one by one, to add a point to a sequence that is not
 * finished: the head of a series (see inmemory.h). It needs more bytes than
 * the encodings of a block, that see all its points.
 *
 * Every point has a byte with two numbers of bytes, from 0 to 8, the one of
 * its time in the 4 low bits and the one of its value in the 4 high bits,
 * and after it those bytes, little endian:
 *
 * - The time: the delta of its delta, with the sign in its lowest bit. A
 *   series with regular times needs no bytes, and with a jitter of some
 *   milliseconds one byte.
 * - The value, with the kind of the sequence:
 *     NONE    nothing
 *     DELTA   the delta of the integer, with the sign in its lowest bit:
 *             gauges
 *     DELTA2  the delta of the delta of the integer: counters, that have a
 *             rate that changes less than their value
 *     FLOAT   a double. If it was a decimal number, like in ALP (see
 *             mdb_codec_alp_encode), the delta of its integer with the
 *             exponent of the sequence. The first double, and one that needs
 *             a bigger exponent, has 9 as its number of bytes, and then a
 *             byte with the exponent, a byte with a number of bytes and the
 *             integer in them. The first double that is not a decimal number
 *             has 10 as its number of bytes, and then its 8 bytes: after it
 *             the doubles are the bits that are not the ones of the double
 *             before, without the bytes that are 0 at both ends, and before
 *             them there is a byte with how many are 0 at the low end.
 *   A value that does not change needs no bytes with DELTA and FLOAT, and
 *   a counter with a rate that does not change needs no bytes with DELTA2.
 */
typedef enum {
    MDB_CODEC_STREAM_NONE = 0,
    MDB_CODEC_STREAM_DELTA,
    MDB_CODEC_STREAM_DELTA2,
    MDB_CODEC_STREAM_FLOAT,
} mdb_codec_stream_kind_t;

/* The last point of the sequence: all 0 but the time, that is the one of the
 * first point, before the first point is encoded or decoded. */
typedef struct {
    uint64_t time;
    uint64_t delta;
    uint64_t value;
    uint64_t vdelta;  /* delta of the last integer, or integer of the last double */
    uint8_t mode;     /* of the doubles */
    uint8_t exponent; /* of the doubles */
} mdb_codec_stream_t;

/* Maximum size in bytes of an encoded point. */
#define MDB_CODEC_STREAM_MAX_SIZE 19

/* Encode a point after the ones of the state. value has the 64 bits of the
 * value. Returns the number of bytes written in out, that has room for
 * MDB_CODEC_STREAM_MAX_SIZE bytes. */
size_t mdb_codec_stream_encode(mdb_codec_stream_t *state, mdb_codec_stream_kind_t kind,
                               uint64_t time, uint64_t value, uint8_t *out);

/* Decode the point after the ones of the state. Returns the number of bytes
 * read, 0 if the point is not valid or it is not complete in in_size bytes. */
size_t mdb_codec_stream_decode(mdb_codec_stream_t *state, mdb_codec_stream_kind_t kind,
                               const uint8_t *in, size_t in_size,
                               uint64_t *time, uint64_t *value);
