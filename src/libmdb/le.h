/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The integers of fixed size of the formats of libmdb are little endian in
 * all the machines. A little endian machine reads and writes them at once:
 * the compiler does not always see that a loop over their bytes is one load
 * or one store. The other ones do it byte by byte. */
#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && \
    (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
#define MDB_LE_NATIVE 1
#endif

static inline uint16_t mdb_le16_get(const uint8_t *in)
{
    return (uint16_t)(in[0] | (in[1] << 8));
}

static inline void mdb_le16_put(uint8_t *out, uint16_t value)
{
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
}

static inline uint32_t mdb_le32_get(const uint8_t *in)
{
#ifdef MDB_LE_NATIVE
    uint32_t value;
    memcpy(&value, in, sizeof(value));
    return value;
#else
    uint32_t value = 0;
    for (size_t i = 0; i < sizeof(value); i++)
        value |= (uint32_t)in[i] << (8 * i);
    return value;
#endif
}

static inline void mdb_le32_put(uint8_t *out, uint32_t value)
{
#ifdef MDB_LE_NATIVE
    memcpy(out, &value, sizeof(value));
#else
    for (size_t i = 0; i < sizeof(value); i++)
        out[i] = (uint8_t)(value >> (8 * i));
#endif
}

static inline uint64_t mdb_le64_get(const uint8_t *in)
{
#ifdef MDB_LE_NATIVE
    uint64_t value;
    memcpy(&value, in, sizeof(value));
    return value;
#else
    uint64_t value = 0;
    for (size_t i = 0; i < sizeof(value); i++)
        value |= (uint64_t)in[i] << (8 * i);
    return value;
#endif
}

static inline void mdb_le64_put(uint8_t *out, uint64_t value)
{
#ifdef MDB_LE_NATIVE
    memcpy(out, &value, sizeof(value));
#else
    for (size_t i = 0; i < sizeof(value); i++)
        out[i] = (uint8_t)(value >> (8 * i));
#endif
}
