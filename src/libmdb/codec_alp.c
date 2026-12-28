// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* ALP: Adaptive Lossless floating-Point Compression
 * Azim Afroozeh, Leonardo Kuffo and Peter Boncz, SIGMOD 2024
 * https://github.com/cwida/ALP
 *
 * Most of the doubles of a series were decimal numbers with few digits:
 * a double d is stored as the integer round(d * 10^e), with the same
 * exponent e for all the doubles of the sequence, if it is the same double
 * when it is decoded. The doubles that are not the same ones are stored
 * apart, as exceptions.
 *
 * It is not the same encoding of the paper:
 *
 * - The integer is decoded with a division, integer / 10^e, and not with
 *   the product integer * 10^f * 10^-e of ALP, that is faster in the vectors
 *   of a column. The integer and 10^e are exact doubles, and the division
 *   is rounded to the nearest double, that is the double that the decimal
 *   number had when it was read: every number with up to 15 digits is
 *   decoded with the exponent of its decimals. With the product, that has
 *   the error of 10^-e, only some exponents decode it. The second exponent
 *   of ALP (f) is not used: it is for the integers that end in zeros.
 *
 * - The sequence is a block of a series, not the vectors of a column: the
 *   exponent is searched in a sample of the block, and the integers are a
 *   sequence of integers (see mdb_codec_int_t), that also stores them as
 *   deltas: the ones of a counter, or of a gauge that changes slowly, are
 *   small. */

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "libmdb/codec.h"
#include "libmdb/codec_decimal.h"

/* Doubles of the block where the exponent is searched */
#define ALP_SAMPLES 32

/* Bytes of an exception: its position and its double */
#define ALP_EXCEPTION_SIZE (sizeof(uint16_t) + sizeof(uint64_t))

/* Bytes before the integers: exponent and number of exceptions */
#define ALP_HEADER_SIZE (1 + sizeof(uint16_t))

/* The exponent that stores the doubles of the sample in less bits, false if
 * none of them does it in less bits than the doubles. */
static bool alp_find_exponent(const uint64_t *in, size_t n, uint8_t *exponent)
{
    uint64_t sample[ALP_SAMPLES];
    size_t samples = n < ALP_SAMPLES ? n : ALP_SAMPLES;

    for (size_t i = 0; i < samples; i++)
        sample[i] = in[i * n / samples];

    uint64_t best_size = samples * 8 * sizeof(uint64_t);
    bool found = false;

    /* With the same size the smallest exponent, the one that is tried first:
     * its integers are smaller */
    for (int e = 0; e <= ALP_MAX_EXPONENT; e++) {
        int64_t min = INT64_MAX;
        int64_t max = INT64_MIN;
        size_t exceptions = 0;

        for (size_t i = 0; i < samples; i++) {
            int64_t digits = 0;
            if (!mdb_alp_encode_value(sample[i], (uint8_t)e, &digits)) {
                exceptions++;
                continue;
            }
            if (digits < min)
                min = digits;
            if (digits > max)
                max = digits;
        }

        if (exceptions == samples)
            continue;

        uint64_t span = (uint64_t)max - (uint64_t)min;
        uint64_t width = span == 0 ? 0 : (uint64_t)(64 - __builtin_clzll(span));
        uint64_t size = samples * width + exceptions * 8 * ALP_EXCEPTION_SIZE;

        if (size < best_size) {
            best_size = size;
            *exponent = (uint8_t)e;
            found = true;
        }

        /* all the doubles of the sample are integers with this exponent:
         * with a bigger one they only have more digits */
        if (exceptions == 0)
            break;
    }

    return found;
}

size_t mdb_codec_alp_encode(const uint64_t *in, size_t n, uint64_t *scratch,
                            uint8_t *out, size_t out_size)
{
    if ((in == NULL) || (scratch == NULL) || (out == NULL) || (n == 0) || (n > UINT16_MAX))
        return 0;

    if (out_size <= ALP_HEADER_SIZE)
        return 0;

    uint8_t exponent = 0;
    if (!alp_find_exponent(in, n, &exponent))
        return 0;

    /* The integer of an exception is the one of the double before it, the
     * delta that needs less bits. Before the first double that has one, it
     * is the integer of that double. */
    size_t exceptions = 0;
    size_t first = n;
    int64_t prev = 0;
    for (size_t i = 0; i < n; i++) {
        int64_t digits = 0;
        if (mdb_alp_encode_value(in[i], exponent, &digits)) {
            if (first == n)
                first = i;
            prev = digits;
        } else {
            exceptions++;
        }
        scratch[i] = (uint64_t)prev;
    }

    if (first == n)
        return 0;
    for (size_t i = 0; i < first; i++)
        scratch[i] = scratch[first];

    size_t exceptions_size = exceptions * ALP_EXCEPTION_SIZE;
    if (exceptions_size >= (out_size - ALP_HEADER_SIZE))
        return 0;

    uint8_t *ptr = out;
    *(ptr++) = exponent;
    *(ptr++) = (uint8_t)(exceptions & 0xff);
    *(ptr++) = (uint8_t)(exceptions >> 8);

    size_t size = mdb_codec_int_encode(scratch, n, ptr,
                                       out_size - ALP_HEADER_SIZE - exceptions_size);
    if (size == 0)
        return 0;
    ptr += size;

    if (exceptions == 0)
        return (size_t)(ptr - out);

    /* The positions of all the exceptions, and after them their doubles */
    uint8_t *values = ptr + exceptions * sizeof(uint16_t);
    for (size_t i = 0; i < n; i++) {
        int64_t digits = 0;
        if (mdb_alp_encode_value(in[i], exponent, &digits))
            continue;

        *(ptr++) = (uint8_t)(i & 0xff);
        *(ptr++) = (uint8_t)(i >> 8);
        for (size_t j = 0; j < sizeof(uint64_t); j++)
            *(values++) = (uint8_t)(in[i] >> (8 * j));
    }

    return (size_t)(values - out);
}

size_t mdb_codec_alp_decode(const uint8_t *in, size_t in_size, uint64_t *out, size_t n)
{
    if ((in == NULL) || (out == NULL) || (n == 0) || (n > UINT16_MAX))
        return 0;

    if (in_size <= ALP_HEADER_SIZE)
        return 0;

    uint8_t exponent = in[0];
    size_t exceptions = (size_t)in[1] | ((size_t)in[2] << 8);
    if ((exponent > ALP_MAX_EXPONENT) || (exceptions >= n))
        return 0;

    const uint8_t *ptr = in + ALP_HEADER_SIZE;
    size_t left = in_size - ALP_HEADER_SIZE;

    size_t size = mdb_codec_int_decode(ptr, left, out, n);
    if (size == 0)
        return 0;
    ptr += size;
    left -= size;

    if ((left / ALP_EXCEPTION_SIZE) < exceptions)
        return 0;

    for (size_t i = 0; i < n; i++)
        out[i] = mdb_alp_bits(mdb_alp_decode_value((int64_t)out[i], exponent));

    const uint8_t *values = ptr + exceptions * sizeof(uint16_t);
    for (size_t i = 0; i < exceptions; i++) {
        size_t pos = (size_t)ptr[0] | ((size_t)ptr[1] << 8);
        if (pos >= n)
            return 0;
        ptr += sizeof(uint16_t);

        uint64_t bits = 0;
        for (size_t j = 0; j < sizeof(uint64_t); j++)
            bits |= (uint64_t)values[j] << (8 * j);
        values += sizeof(uint64_t);

        out[pos] = bits;
    }

    return (size_t)(values - in);
}
