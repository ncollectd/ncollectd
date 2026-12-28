/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <stddef.h>
#include <stdint.h>

/* Integers of variable length of the formats of libmdb: the sequences of
 * integers of the blocks (see codec.h) and the fields of the files. */

/* Maximum size of an integer of variable length: 64 bits in groups of 7. */
#define MDB_VARINT_MAX_SIZE 10

/* The sign in the lowest bit: the small integers, positive or negative, are
 * small unsigned integers. */
static inline uint64_t mdb_zigzag_encode(uint64_t value)
{
    return (value << 1) ^ (uint64_t)-(int64_t)(value >> 63);
}

static inline uint64_t mdb_zigzag_decode(uint64_t value)
{
    return (value >> 1) ^ (uint64_t)-(int64_t)(value & 1);
}

/* Unsigned integers of variable length (LEB128): 7 bits per byte, the least
 * significant ones first. */
static inline size_t mdb_uvarint_size(uint64_t value)
{
    size_t size = 1;
    while (value >= 0x80) {
        value >>= 7;
        size++;
    }

    return size;
}

/* Returns the number of bytes written in out, that has room for
 * MDB_VARINT_MAX_SIZE bytes, or for mdb_uvarint_size(value). */
static inline size_t mdb_uvarint_encode(uint8_t *out, uint64_t value)
{
    size_t size = 0;
    while (value >= 0x80) {
        out[size++] = (uint8_t)(value | 0x80);
        value >>= 7;
    }
    out[size++] = (uint8_t)value;

    return size;
}

/* Returns the number of bytes read, 0 if the integer is not complete in
 * in_size bytes or it has more than 64 bits: its last byte, the tenth one,
 * can only be 0 or 1. */
static inline size_t mdb_uvarint_decode(const uint8_t *in, size_t in_size, uint64_t *value)
{
    uint64_t result = 0;

    for (size_t i = 0; (i < in_size) && (i < MDB_VARINT_MAX_SIZE); i++) {
        uint64_t byte = in[i];

        if ((i == (MDB_VARINT_MAX_SIZE - 1)) && (byte > 1))
            return 0;

        result |= (byte & 0x7f) << (7 * i);
        if ((byte & 0x80) == 0) {
            *value = result;
            return i + 1;
        }
    }

    return 0;
}

/* Integers of variable length with sign: the small ones, positive or
 * negative, in few bytes. The value has the 64 bits of the integer. */
static inline size_t mdb_varint_size(uint64_t value)
{
    return mdb_uvarint_size(mdb_zigzag_encode(value));
}

static inline size_t mdb_varint_encode(uint8_t *out, uint64_t value)
{
    return mdb_uvarint_encode(out, mdb_zigzag_encode(value));
}

static inline size_t mdb_varint_decode(const uint8_t *in, size_t in_size, uint64_t *value)
{
    uint64_t result = 0;

    size_t size = mdb_uvarint_decode(in, in_size, &result);
    if (size > 0)
        *value = mdb_zigzag_decode(result);

    return size;
}
