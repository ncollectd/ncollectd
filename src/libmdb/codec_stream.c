// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Encoding of points one by one, see mdb_codec_stream_t in codec.h */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "libmdb/codec.h"
#include "libmdb/codec_decimal.h"

/* State of the doubles of a sequence, in mdb_codec_stream_t.mode */
enum {
    STREAM_FLOAT_START = 0, /* before the first double */
    STREAM_FLOAT_DECIMAL,   /* integers with the exponent of the state */
    STREAM_FLOAT_XOR,       /* the bits that change */
};

/* Number of bytes of a value, in the 4 high bits of the first byte of a
 * point, when it is not from 0 to 8 */
#define STREAM_VALUE_EXPONENT 9 /* a double with a new exponent */
#define STREAM_VALUE_RAW 10     /* a double that is not a decimal number */

static inline uint64_t stream_zigzag_encode(uint64_t value)
{
    return (value << 1) ^ (uint64_t)-(int64_t)(value >> 63);
}

static inline uint64_t stream_zigzag_decode(uint64_t value)
{
    return (value >> 1) ^ (uint64_t)-(int64_t)(value & 1);
}

/* Bytes of the value without its most significant bytes that are 0 */
static inline uint8_t stream_bytes(uint64_t value)
{
    if (value == 0)
        return 0;
    return (uint8_t)(8 - (__builtin_clzll(value) / 8));
}

static inline uint8_t *stream_put(uint8_t *out, uint64_t value, uint8_t len)
{
    for (uint8_t i = 0; i < len; i++)
        *(out++) = (uint8_t)(value >> (8 * i));
    return out;
}

static inline uint64_t stream_get(const uint8_t *in, uint8_t len)
{
    uint64_t value = 0;
    for (uint8_t i = 0; i < len; i++)
        value |= (uint64_t)in[i] << (8 * i);
    return value;
}

/* Encode a double after the first byte of the point. Returns the 4 bits of
 * the value of that byte. */
static uint8_t stream_encode_float(mdb_codec_stream_t *state, uint64_t value, uint8_t **out)
{
    uint8_t *ptr = *out;
    int64_t digits = 0;

    if (state->mode == STREAM_FLOAT_XOR) {
        uint64_t bits = value ^ state->value;
        if (bits == 0)
            return 0;

        uint8_t shift = (uint8_t)(__builtin_ctzll(bits) / 8);
        bits >>= 8 * shift;
        uint8_t len = stream_bytes(bits);
        *(ptr++) = shift;
        *out = stream_put(ptr, bits, len);
        return len;
    }

    if ((state->mode == STREAM_FLOAT_DECIMAL) &&
        mdb_alp_encode_value(value, state->exponent, &digits)) {
        uint64_t delta = stream_zigzag_encode((uint64_t)digits - state->vdelta);
        uint8_t len = stream_bytes(delta);
        *out = stream_put(ptr, delta, len);
        state->vdelta = (uint64_t)digits;
        return len;
    }

    /* The smallest exponent that has the double as an integer. After an
     * exponent the smaller ones are not tried: a double that is an integer
     * with one of them is also one with it. */
    int exponent = state->mode == STREAM_FLOAT_DECIMAL ? state->exponent + 1 : 0;
    for (; exponent <= ALP_MAX_EXPONENT; exponent++) {
        if (mdb_alp_encode_value(value, (uint8_t)exponent, &digits))
            break;
    }

    if (exponent <= ALP_MAX_EXPONENT) {
        uint64_t zdigits = stream_zigzag_encode((uint64_t)digits);
        uint8_t len = stream_bytes(zdigits);
        *(ptr++) = (uint8_t)exponent;
        *(ptr++) = len;
        *out = stream_put(ptr, zdigits, len);
        state->mode = STREAM_FLOAT_DECIMAL;
        state->exponent = (uint8_t)exponent;
        state->vdelta = (uint64_t)digits;
        return STREAM_VALUE_EXPONENT;
    }

    /* It is not a decimal number: the next doubles of the sequence are not
     * tried, they are the bits that change. */
    *out = stream_put(ptr, value, sizeof(uint64_t));
    state->mode = STREAM_FLOAT_XOR;
    return STREAM_VALUE_RAW;
}

size_t mdb_codec_stream_encode(mdb_codec_stream_t *state, mdb_codec_stream_kind_t kind,
                               uint64_t time, uint64_t value, uint8_t *out)
{
    uint64_t delta = time - state->time;
    uint64_t ztime = stream_zigzag_encode(delta - state->delta);
    uint8_t tlen = stream_bytes(ztime);

    uint8_t *ptr = stream_put(out + 1, ztime, tlen);

    uint64_t zvalue = 0;
    uint8_t vlen = 0;

    switch (kind) {
    case MDB_CODEC_STREAM_NONE:
        break;
    case MDB_CODEC_STREAM_DELTA:
        zvalue = stream_zigzag_encode(value - state->value);
        vlen = stream_bytes(zvalue);
        ptr = stream_put(ptr, zvalue, vlen);
        break;
    case MDB_CODEC_STREAM_DELTA2: {
        uint64_t vdelta = value - state->value;
        zvalue = stream_zigzag_encode(vdelta - state->vdelta);
        vlen = stream_bytes(zvalue);
        ptr = stream_put(ptr, zvalue, vlen);
        state->vdelta = vdelta;
        break;
    }
    case MDB_CODEC_STREAM_FLOAT:
        vlen = stream_encode_float(state, value, &ptr);
        break;
    }

    out[0] = (uint8_t)(tlen | (vlen << 4));

    state->time = time;
    state->delta = delta;
    state->value = value;

    return (size_t)(ptr - out);
}

/* Decode a double after the first byte of the point and its time. Returns
 * the number of bytes read, or SIZE_MAX if it is not valid. */
static size_t stream_decode_float(mdb_codec_stream_t *state, uint8_t vlen,
                                  const uint8_t *in, size_t in_size, uint64_t *value)
{
    if (vlen == STREAM_VALUE_RAW) {
        if (in_size < sizeof(uint64_t))
            return SIZE_MAX;
        *value = stream_get(in, sizeof(uint64_t));
        state->mode = STREAM_FLOAT_XOR;
        return sizeof(uint64_t);
    }

    if (vlen == STREAM_VALUE_EXPONENT) {
        if ((state->mode == STREAM_FLOAT_XOR) || (in_size < 2))
            return SIZE_MAX;
        uint8_t exponent = in[0];
        uint8_t len = in[1];
        if ((exponent > ALP_MAX_EXPONENT) || (len > 8) || (in_size < ((size_t)2 + len)))
            return SIZE_MAX;
        int64_t digits = (int64_t)stream_zigzag_decode(stream_get(in + 2, len));
        *value = mdb_alp_bits(mdb_alp_decode_value(digits, exponent));
        state->mode = STREAM_FLOAT_DECIMAL;
        state->exponent = exponent;
        state->vdelta = (uint64_t)digits;
        return (size_t)2 + len;
    }

    if (vlen > 8)
        return SIZE_MAX;

    if (state->mode == STREAM_FLOAT_DECIMAL) {
        if (in_size < vlen)
            return SIZE_MAX;
        uint64_t digits = state->vdelta + stream_zigzag_decode(stream_get(in, vlen));
        *value = mdb_alp_bits(mdb_alp_decode_value((int64_t)digits, state->exponent));
        state->vdelta = digits;
        return vlen;
    }

    if (state->mode != STREAM_FLOAT_XOR)
        return SIZE_MAX;

    if (vlen == 0) {
        *value = state->value;
        return 0;
    }

    if (in_size < ((size_t)1 + vlen))
        return SIZE_MAX;
    uint8_t shift = in[0];
    if ((shift + vlen) > 8)
        return SIZE_MAX;
    *value = state->value ^ (stream_get(in + 1, vlen) << (8 * shift));
    return (size_t)1 + vlen;
}

size_t mdb_codec_stream_decode(mdb_codec_stream_t *state, mdb_codec_stream_kind_t kind,
                               const uint8_t *in, size_t in_size,
                               uint64_t *time, uint64_t *value)
{
    if (in_size < 1)
        return 0;

    uint8_t tlen = in[0] & 0x0f;
    uint8_t vlen = in[0] >> 4;
    if ((tlen > 8) || (((size_t)1 + tlen) > in_size))
        return 0;

    const uint8_t *ptr = in + 1;
    uint64_t delta = state->delta + stream_zigzag_decode(stream_get(ptr, tlen));
    ptr += tlen;
    size_t left = in_size - 1 - tlen;

    uint64_t result = 0;

    switch (kind) {
    case MDB_CODEC_STREAM_NONE:
        if (vlen != 0)
            return 0;
        result = state->value;
        break;
    case MDB_CODEC_STREAM_DELTA:
        if ((vlen > 8) || (vlen > left))
            return 0;
        result = state->value + stream_zigzag_decode(stream_get(ptr, vlen));
        ptr += vlen;
        break;
    case MDB_CODEC_STREAM_DELTA2: {
        if ((vlen > 8) || (vlen > left))
            return 0;
        uint64_t vdelta = state->vdelta + stream_zigzag_decode(stream_get(ptr, vlen));
        result = state->value + vdelta;
        state->vdelta = vdelta;
        ptr += vlen;
        break;
    }
    case MDB_CODEC_STREAM_FLOAT: {
        size_t size = stream_decode_float(state, vlen, ptr, left, &result);
        if (size == SIZE_MAX)
            return 0;
        ptr += size;
        break;
    }
    default:
        return 0;
    }

    state->time += delta;
    state->delta = delta;
    state->value = result;

    *time = state->time;
    *value = result;

    return (size_t)(ptr - in);
}
