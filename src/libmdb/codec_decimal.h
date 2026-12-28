/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

/* The doubles that were decimal numbers as integers: the operations of the
 * encodings of the blocks (codec_alp.c) and of the points one by one
 * (codec_stream.c). It is not part of the interface of the codecs. */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* 10^18 is the biggest power of 10 in an integer of 64 bits with sign */
#define ALP_MAX_EXPONENT 18

/* 2^51 + 2^52: a double plus and minus it is rounded to an integer */
#define ALP_MAGIC_NUMBER 6755399441055744.0

/* The doubles over these limits are not cast to an integer of 64 bits */
#define ALP_ENCODING_UPPER_LIMIT 9223372036854774784.0
#define ALP_ENCODING_LOWER_LIMIT -9223372036854774784.0

static const double alp_exp[ALP_MAX_EXPONENT + 1] = {
    1.0, 10.0, 100.0, 1000.0, 10000.0, 100000.0, 1000000.0, 10000000.0, 100000000.0,
    1000000000.0, 10000000000.0, 100000000000.0, 1000000000000.0, 10000000000000.0,
    100000000000000.0, 1000000000000000.0, 10000000000000000.0, 100000000000000000.0,
    1000000000000000000.0,
};

static inline double mdb_alp_double(uint64_t bits)
{
    double value = 0;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static inline uint64_t mdb_alp_bits(double value)
{
    uint64_t bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

/* The double of an integer: it is the same operation, with the same result,
 * when it is encoded and when it is decoded. */
static inline double mdb_alp_decode_value(int64_t digits, uint8_t exponent)
{
    return (double)digits / alp_exp[exponent];
}

/* The integer of a double, false if it is not the same double when it is
 * decoded: an exception. NaN, the infinites and -0.0 are always exceptions. */
static inline bool mdb_alp_encode_value(uint64_t bits, uint8_t exponent, int64_t *digits)
{
    double value = mdb_alp_double(bits);

    double scaled = value * alp_exp[exponent];
    if (!(scaled <= ALP_ENCODING_UPPER_LIMIT) || !(scaled >= ALP_ENCODING_LOWER_LIMIT))
        return false;

    scaled = scaled + ALP_MAGIC_NUMBER - ALP_MAGIC_NUMBER;
    if (!(scaled <= ALP_ENCODING_UPPER_LIMIT) || !(scaled >= ALP_ENCODING_LOWER_LIMIT))
        return false;

    int64_t result = (int64_t)scaled;

    /* with all its bits: -0.0 is not 0.0 */
    if (mdb_alp_bits(mdb_alp_decode_value(result, exponent)) != bits)
        return false;

    *digits = result;
    return true;
}
