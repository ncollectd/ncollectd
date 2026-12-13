// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "libmdb/codec.h"

/* Maximum size of an integer of variable length: 64 bits in groups of 7. */
#define VARINT_MAX_SIZE 10

/* Minimum and maximum of a sequence, as unsigned and as signed integers. */
typedef struct {
    uint64_t umin;
    uint64_t umax;
    int64_t smin;
    int64_t smax;
} codec_range_t;

static inline void codec_range_init(codec_range_t *range)
{
    range->umin = UINT64_MAX;
    range->umax = 0;
    range->smin = INT64_MAX;
    range->smax = INT64_MIN;
}

static inline void codec_range_add(codec_range_t *range, uint64_t value)
{
    int64_t svalue = (int64_t)value;

    if (value < range->umin)
        range->umin = value;
    if (value > range->umax)
        range->umax = value;
    if (svalue < range->smin)
        range->smin = svalue;
    if (svalue > range->smax)
        range->smax = svalue;
}

/* The base of the frame of reference of a sequence that is not empty, and
 * the number of bits of the distance of its values to it. */
static inline uint8_t codec_range_width(const codec_range_t *range, uint64_t *base)
{
    uint64_t uspan = range->umax - range->umin;
    uint64_t sspan = (uint64_t)range->smax - (uint64_t)range->smin;

    uint64_t span = uspan;
    *base = range->umin;
    if (sspan < uspan) {
        span = sspan;
        *base = (uint64_t)range->smin;
    }

    if (span == 0)
        return 0;

    return (uint8_t)(64 - __builtin_clzll(span));
}

static inline uint64_t zigzag_encode(uint64_t value)
{
    return (value << 1) ^ (uint64_t)-(int64_t)(value >> 63);
}

static inline uint64_t zigzag_decode(uint64_t value)
{
    return (value >> 1) ^ (uint64_t)-(int64_t)(value & 1);
}

/* Unsigned integers of variable length: 7 bits per byte, the least
 * significant ones first */
static inline size_t uvarint_size(uint64_t value)
{
    size_t size = 1;
    while (value >= 0x80) {
        value >>= 7;
        size++;
    }

    return size;
}

static inline size_t uvarint_encode(uint8_t *out, uint64_t value)
{
    size_t size = 0;
    while (value >= 0x80) {
        out[size++] = (uint8_t)(value | 0x80);
        value >>= 7;
    }
    out[size++] = (uint8_t)value;

    return size;
}

/* Returns the number of bytes read, 0 if the integer is not complete or it
 * has more than 64 bits. */
static inline size_t uvarint_decode(const uint8_t *in, size_t in_size, uint64_t *value)
{
    uint64_t result = 0;

    for (size_t i = 0; (i < in_size) && (i < VARINT_MAX_SIZE); i++) {
        uint64_t byte = in[i];

        if ((i == (VARINT_MAX_SIZE - 1)) && (byte > 1))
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
 * negative, in few bytes */
static inline size_t varint_size(uint64_t value)
{
    return uvarint_size(zigzag_encode(value));
}

static inline size_t varint_encode(uint8_t *out, uint64_t value)
{
    return uvarint_encode(out, zigzag_encode(value));
}

static inline size_t varint_decode(const uint8_t *in, size_t in_size, uint64_t *value)
{
    uint64_t result = 0;

    size_t size = uvarint_decode(in, in_size, &result);
    if (size > 0)
        *value = zigzag_decode(result);

    return size;
}

/* The runs of a sequence: the values are added one by one, to know the size
 * of the runs or to write them. */
typedef struct {
    uint64_t value; /* value of the run that is not finished */
    uint64_t prev;  /* value of the run before it */
    size_t num;     /* values of the run that is not finished */
    size_t size;    /* bytes of the runs that are finished */
    uint8_t *out;   /* NULL to only calculate the size */
} codec_runs_t;

static inline void codec_runs_end(codec_runs_t *runs)
{
    if (runs->num == 0)
        return;

    if (runs->out != NULL) {
        runs->out += varint_encode(runs->out, runs->value - runs->prev);
        runs->out += uvarint_encode(runs->out, runs->num);
    } else {
        runs->size += varint_size(runs->value - runs->prev) + uvarint_size(runs->num);
    }

    runs->prev = runs->value;
    runs->num = 0;
}

static inline void codec_runs_add(codec_runs_t *runs, uint64_t value)
{
    if ((runs->num > 0) && (runs->value == value)) {
        runs->num++;
        return;
    }

    codec_runs_end(runs);
    runs->value = value;
    runs->num = 1;
}

/* Decode the runs of num values. Returns the number of bytes read, 0 if
 * they are not valid or they are not complete. */
static size_t codec_runs_decode(const uint8_t *in, size_t in_size, uint64_t *out, size_t num)
{
    const uint8_t *ptr = in;
    size_t left = in_size;
    uint64_t value = 0;

    while (num > 0) {
        uint64_t diff = 0;
        size_t size = varint_decode(ptr, left, &diff);
        if (size == 0)
            return 0;
        ptr += size;
        left -= size;

        uint64_t run = 0;
        size = uvarint_decode(ptr, left, &run);
        if ((size == 0) || (run == 0) || (run > num))
            return 0;
        ptr += size;
        left -= size;

        value += diff;
        for (size_t i = 0; i < run; i++)
            out[i] = value;
        out += run;
        num -= (size_t)run;
    }

    return (size_t)(ptr - in);
}

static inline size_t packed_size(size_t n, uint8_t width)
{
    return (n * (size_t)width + 7) / 8;
}

static inline uint64_t width_mask(uint8_t width)
{
    return width >= 64 ? UINT64_MAX : (((uint64_t)1 << width) - 1);
}

/* Writer of integers of a fixed number of bits, the least significant bit
 * first: acc has the bits (less than 64) that are not written yet. */
typedef struct {
    uint8_t *out;
    uint64_t acc;
    uint8_t bits;
} codec_bit_writer_t;

static inline void bit_writer_bytes(codec_bit_writer_t *writer, uint64_t value, size_t size)
{
    for (size_t i = 0; i < size; i++)
        writer->out[i] = (uint8_t)(value >> (8 * i));
    writer->out += size;
}

/* value must not have bits set over the width */
static inline void bit_writer_put(codec_bit_writer_t *writer, uint64_t value, uint8_t width)
{
    if (width == 0)
        return;

    writer->acc |= value << writer->bits;

    uint8_t bits = (uint8_t)(writer->bits + width);
    if (bits < 64) {
        writer->bits = bits;
        return;
    }

    bit_writer_bytes(writer, writer->acc, sizeof(uint64_t));

    /* the bits of the value that did not fit */
    writer->acc = writer->bits == 0 ? 0 : value >> (64 - writer->bits);
    writer->bits = (uint8_t)(bits - 64);
}

static inline uint8_t *bit_writer_end(codec_bit_writer_t *writer)
{
    bit_writer_bytes(writer, writer->acc, ((size_t)writer->bits + 7) / 8);
    writer->acc = 0;
    writer->bits = 0;

    return writer->out;
}

/* Reader of the integers of the writer. The caller checks before that all
 * the integers that it reads are in the size bytes of in. */
typedef struct {
    const uint8_t *in;
    size_t size;
    uint64_t acc;
    uint8_t bits;
} codec_bit_reader_t;

static inline uint64_t bit_reader_get(codec_bit_reader_t *reader, uint8_t width)
{
    if (width == 0)
        return 0;

    if (reader->bits >= width) {
        uint64_t value = reader->acc & width_mask(width);
        reader->acc = width >= 64 ? 0 : reader->acc >> width;
        reader->bits = (uint8_t)(reader->bits - width);
        return value;
    }

    size_t size = reader->size < sizeof(uint64_t) ? reader->size : sizeof(uint64_t);
    uint64_t next = 0;
    for (size_t i = 0; i < size; i++)
        next |= (uint64_t)reader->in[i] << (8 * i);
    reader->in += size;
    reader->size -= size;

    /* bits of the value that are in the bytes read now: from 1 to 64 */
    uint8_t need = (uint8_t)(width - reader->bits);

    uint64_t value = reader->acc | ((next & width_mask(need)) << reader->bits);

    reader->acc = need >= 64 ? 0 : next >> need;
    /* a sequence that is not complete is checked by the caller: here it only
     * must not have a negative number of bits */
    uint8_t got = (uint8_t)(8 * size);
    reader->bits = got > need ? (uint8_t)(got - need) : 0;

    return value;
}

/* Deltas of the sequence that are sorted to have a delta that is not an
 * exception */
#define PFOR_SAMPLES 9

/* A frame of reference of the deltas with exceptions. The deltas that are
 * near ref, the ones with a distance to it of limit bits or less, are in
 * the frame of base and width. The other ones are the exceptions. */
typedef struct {
    uint64_t ref;
    uint8_t limit;
    uint64_t base;
    uint8_t width;
    size_t exceptions;
    size_t size; /* bytes of the encoded sequence */
} codec_pfor_t;

static inline bool codec_pfor_exception(const codec_pfor_t *pfor, uint64_t delta)
{
    return (zigzag_encode(delta - pfor->ref) >> pfor->limit) != 0;
}

/* Returns false if the deltas have no exceptions, or all of them are. */
static bool codec_pfor_analyze(const uint64_t *in, size_t n, codec_pfor_t *pfor)
{
    if (n < 3)
        return false;

    size_t deltas = n - 1;

    /* The median of some deltas: with few exceptions it is not one of them,
     * and the minimum or the maximum can be */
    int64_t sample[PFOR_SAMPLES];
    size_t samples = deltas < PFOR_SAMPLES ? deltas : PFOR_SAMPLES;
    for (size_t i = 0; i < samples; i++) {
        size_t pos = 1 + i * deltas / samples;
        int64_t delta = (int64_t)(in[pos] - in[pos - 1]);
        size_t j = i;
        while ((j > 0) && (sample[j - 1] > delta)) {
            sample[j] = sample[j - 1];
            j--;
        }
        sample[j] = delta;
    }
    pfor->ref = (uint64_t)sample[samples / 2];

    /* How many deltas there are with every number of bits of distance to it */
    size_t count[65] = {0};
    for (size_t i = 1; i < n; i++) {
        uint64_t distance = zigzag_encode(in[i] - in[i - 1] - pfor->ref);
        count[distance == 0 ? 0 : 64 - __builtin_clzll(distance)]++;
    }

    /* The limit with the smallest size: the bits of all the deltas, and
     * for every exception its position and the bytes of its distance */
    size_t best_size = SIZE_MAX;
    size_t exceptions = 0;
    size_t exceptions_size = 0;
    pfor->limit = 64;
    for (int bits = 63; bits >= 0; bits--) {
        exceptions += count[bits + 1];
        exceptions_size += count[bits + 1] * (size_t)(1 + (bits + 1 + 6) / 7);
        if (exceptions == deltas)
            break;

        size_t size = packed_size(deltas, (uint8_t)bits) + exceptions_size;
        if ((exceptions > 0) && (size < best_size)) {
            best_size = size;
            pfor->limit = (uint8_t)bits;
        }
    }

    if (pfor->limit == 64)
        return false;

    /* The frame of the deltas that are not exceptions */
    codec_range_t range;
    codec_range_init(&range);
    pfor->exceptions = 0;
    for (size_t i = 1; i < n; i++) {
        uint64_t delta = in[i] - in[i - 1];
        if (codec_pfor_exception(pfor, delta))
            pfor->exceptions++;
        else
            codec_range_add(&range, delta);
    }

    if ((pfor->exceptions == 0) || (pfor->exceptions == deltas))
        return false;

    pfor->width = codec_range_width(&range, &pfor->base);

    pfor->size = 1 + varint_size(in[0]) + uvarint_size(pfor->exceptions) +
                 varint_size(pfor->base) + 1 + packed_size(deltas, pfor->width);

    size_t prev = 0;
    for (size_t i = 1; i < n; i++) {
        uint64_t delta = in[i] - in[i - 1];
        if (!codec_pfor_exception(pfor, delta))
            continue;
        pfor->size += uvarint_size(i - 1 - prev) + varint_size(delta - pfor->base);
        prev = i;
    }

    return true;
}

static uint8_t *codec_pfor_encode(const uint64_t *in, size_t n, const codec_pfor_t *pfor,
                                  uint8_t *ptr)
{
    ptr += varint_encode(ptr, in[0]);
    ptr += uvarint_encode(ptr, pfor->exceptions);
    ptr += varint_encode(ptr, pfor->base);
    *(ptr++) = pfor->width;

    codec_bit_writer_t writer = {.out = ptr};
    for (size_t i = 1; i < n; i++) {
        uint64_t delta = in[i] - in[i - 1];
        if (codec_pfor_exception(pfor, delta))
            bit_writer_put(&writer, 0, pfor->width);
        else
            bit_writer_put(&writer, delta - pfor->base, pfor->width);
    }
    ptr = bit_writer_end(&writer);

    size_t prev = 0;
    for (size_t i = 1; i < n; i++) {
        uint64_t delta = in[i] - in[i - 1];
        if (!codec_pfor_exception(pfor, delta))
            continue;
        ptr += uvarint_encode(ptr, i - 1 - prev);
        ptr += varint_encode(ptr, delta - pfor->base);
        prev = i;
    }

    return ptr;
}

/* The encodings that the encoder can use, one bit for every one */
static uint32_t codec_int_modes = UINT32_MAX;

static inline bool codec_int_allowed(mdb_codec_int_t codec)
{
    return (codec_int_modes & ((uint32_t)1 << codec)) != 0;
}

uint32_t mdb_codec_int_set_modes(uint32_t modes)
{
    uint32_t prev = codec_int_modes;
    codec_int_modes = modes;
    return prev;
}

size_t mdb_codec_int_bound(size_t n)
{
    if (n > ((SIZE_MAX - 1) / (8 * sizeof(uint64_t))))
        return 0;

    return 1 + n * sizeof(uint64_t);
}

size_t mdb_codec_int_encode(const uint64_t *in, size_t n, uint8_t *out, size_t out_size)
{
    if ((out == NULL) || ((in == NULL) && (n > 0)))
        return 0;

    size_t raw_size = mdb_codec_int_bound(n);
    if (raw_size == 0)
        return 0;

    /* The frames of reference of the values, of their deltas and of the
     * deltas of their deltas */
    codec_range_t range[3];
    for (size_t i = 0; i < 3; i++)
        codec_range_init(&range[i]);

    /* The runs of the values and of their deltas */
    codec_runs_t runs[2] = {{0}, {0}};

    uint64_t prev = 0;
    uint64_t prev_delta = 0;
    for (size_t i = 0; i < n; i++) {
        uint64_t value = in[i];
        uint64_t delta = value - prev;

        codec_range_add(&range[0], value);
        codec_runs_add(&runs[0], value);
        if (i > 0) {
            codec_range_add(&range[1], delta);
            codec_runs_add(&runs[1], delta);
        }
        if (i > 1)
            codec_range_add(&range[2], delta - prev_delta);

        prev = value;
        prev_delta = delta;
    }
    codec_runs_end(&runs[0]);
    codec_runs_end(&runs[1]);

    uint64_t base[3] = {0, 0, 0};
    uint8_t width[3] = {0, 0, 0};
    for (size_t i = 0; (i < 3) && (i < n); i++)
        width[i] = codec_range_width(&range[i], &base[i]);

    uint64_t first = n > 0 ? in[0] : 0;
    uint64_t first_delta = n > 1 ? in[1] - in[0] : 0;

    /* With the same size the first one is used: the one that costs less
     * to decode */
    mdb_codec_int_t codec = MDB_CODEC_INT_RAW;
    size_t size = raw_size;

    if (n > 0) {
        if (width[0] == 0) {
            size_t csize = 1 + varint_size(first);
            if ((csize < size) && codec_int_allowed(MDB_CODEC_INT_CONST)) {
                codec = MDB_CODEC_INT_CONST;
                size = csize;
            }
        }

        if ((n > 1) && (width[1] == 0)) {
            size_t csize = 1 + varint_size(first) + varint_size(first_delta);
            if ((csize < size) && codec_int_allowed(MDB_CODEC_INT_CONST_DELTA)) {
                codec = MDB_CODEC_INT_CONST_DELTA;
                size = csize;
            }
        }

        size_t csize = 1 + varint_size(base[0]) + 1 + packed_size(n, width[0]);
        if ((csize < size) && codec_int_allowed(MDB_CODEC_INT_FOR)) {
            codec = MDB_CODEC_INT_FOR;
            size = csize;
        }

        if (n > 1) {
            csize = 1 + varint_size(first) + varint_size(base[1]) + 1 +
                    packed_size(n - 1, width[1]);
            if ((csize < size) && codec_int_allowed(MDB_CODEC_INT_DELTA_FOR)) {
                codec = MDB_CODEC_INT_DELTA_FOR;
                size = csize;
            }
        }

        if (n > 2) {
            csize = 1 + varint_size(first) + varint_size(first_delta) +
                    varint_size(base[2]) + 1 + packed_size(n - 2, width[2]);
            if ((csize < size) && codec_int_allowed(MDB_CODEC_INT_DELTA2_FOR)) {
                codec = MDB_CODEC_INT_DELTA2_FOR;
                size = csize;
            }
        }

        csize = 1 + runs[0].size;
        if ((csize < size) && codec_int_allowed(MDB_CODEC_INT_RLE)) {
            codec = MDB_CODEC_INT_RLE;
            size = csize;
        }

        if (n > 1) {
            csize = 1 + varint_size(first) + runs[1].size;
            if ((csize < size) && codec_int_allowed(MDB_CODEC_INT_DELTA_RLE)) {
                codec = MDB_CODEC_INT_DELTA_RLE;
                size = csize;
            }
        }
    }

    /* Only if the deltas need bits: with exceptions some of them need less */
    codec_pfor_t pfor = {0};
    if ((width[1] > 0) && codec_int_allowed(MDB_CODEC_INT_DELTA_PFOR) &&
        codec_pfor_analyze(in, n, &pfor) && (pfor.size < size)) {
        codec = MDB_CODEC_INT_DELTA_PFOR;
        size = pfor.size;
    }

    if (size > out_size)
        return 0;

    uint8_t *ptr = out;
    *(ptr++) = (uint8_t)codec;

    codec_bit_writer_t writer = {0};

    switch (codec) {
    case MDB_CODEC_INT_RAW:
        writer.out = ptr;
        for (size_t i = 0; i < n; i++)
            bit_writer_bytes(&writer, in[i], sizeof(uint64_t));
        ptr = writer.out;
        break;
    case MDB_CODEC_INT_CONST:
        ptr += varint_encode(ptr, first);
        break;
    case MDB_CODEC_INT_CONST_DELTA:
        ptr += varint_encode(ptr, first);
        ptr += varint_encode(ptr, first_delta);
        break;
    case MDB_CODEC_INT_FOR:
        ptr += varint_encode(ptr, base[0]);
        *(ptr++) = width[0];
        writer.out = ptr;
        for (size_t i = 0; i < n; i++)
            bit_writer_put(&writer, in[i] - base[0], width[0]);
        ptr = bit_writer_end(&writer);
        break;
    case MDB_CODEC_INT_DELTA_FOR:
        ptr += varint_encode(ptr, first);
        ptr += varint_encode(ptr, base[1]);
        *(ptr++) = width[1];
        writer.out = ptr;
        for (size_t i = 1; i < n; i++)
            bit_writer_put(&writer, in[i] - in[i - 1] - base[1], width[1]);
        ptr = bit_writer_end(&writer);
        break;
    case MDB_CODEC_INT_DELTA2_FOR:
        ptr += varint_encode(ptr, first);
        ptr += varint_encode(ptr, first_delta);
        ptr += varint_encode(ptr, base[2]);
        *(ptr++) = width[2];
        writer.out = ptr;
        for (size_t i = 2; i < n; i++) {
            uint64_t delta = in[i] - in[i - 1];
            uint64_t delta_prev = in[i - 1] - in[i - 2];
            bit_writer_put(&writer, delta - delta_prev - base[2], width[2]);
        }
        ptr = bit_writer_end(&writer);
        break;
    case MDB_CODEC_INT_RLE:
        runs[0] = (codec_runs_t){.out = ptr};
        for (size_t i = 0; i < n; i++)
            codec_runs_add(&runs[0], in[i]);
        codec_runs_end(&runs[0]);
        ptr = runs[0].out;
        break;
    case MDB_CODEC_INT_DELTA_RLE:
        ptr += varint_encode(ptr, first);
        runs[1] = (codec_runs_t){.out = ptr};
        for (size_t i = 1; i < n; i++)
            codec_runs_add(&runs[1], in[i] - in[i - 1]);
        codec_runs_end(&runs[1]);
        ptr = runs[1].out;
        break;
    case MDB_CODEC_INT_DELTA_PFOR:
        ptr = codec_pfor_encode(in, n, &pfor, ptr);
        break;
    }

    return (size_t)(ptr - out);
}

/* Reads the base and the width of a frame of reference with num integers, and
 * sets the reader at the first one. Returns the number of bytes of all of it,
 * 0 if it is not valid or the integers are not complete. */
static size_t codec_for_decode(const uint8_t *in, size_t in_size, size_t num,
                               uint64_t *base, uint8_t *width, codec_bit_reader_t *reader)
{
    size_t size = varint_decode(in, in_size, base);
    if ((size == 0) || (size >= in_size))
        return 0;

    *width = in[size++];
    if (*width > 64)
        return 0;

    size_t psize = packed_size(num, *width);
    if (psize > (in_size - size))
        return 0;

    reader->in = in + size;
    reader->size = psize;
    reader->acc = 0;
    reader->bits = 0;

    return size + psize;
}

size_t mdb_codec_int_decode(const uint8_t *in, size_t in_size, uint64_t *out, size_t n)
{
    if ((in == NULL) || (in_size == 0) || ((out == NULL) && (n > 0)))
        return 0;

    if (mdb_codec_int_bound(n) == 0)
        return 0;

    uint8_t codec = in[0];
    const uint8_t *ptr = in + 1;
    size_t left = in_size - 1;

    uint64_t first = 0;
    uint64_t delta = 0;
    uint64_t base = 0;
    uint8_t width = 0;
    codec_bit_reader_t reader = {0};
    size_t size = 0;

    /* These encodings start with an integer */
    if ((codec != MDB_CODEC_INT_RAW) && (codec != MDB_CODEC_INT_RLE)) {
        size = varint_decode(ptr, left, &first);
        if (size == 0)
            return 0;
        ptr += size;
        left -= size;
    }

    switch (codec) {
    case MDB_CODEC_INT_RAW:
        if ((left / sizeof(uint64_t)) < n)
            return 0;
        for (size_t i = 0; i < n; i++) {
            uint64_t value = 0;
            for (size_t j = 0; j < sizeof(uint64_t); j++)
                value |= (uint64_t)ptr[j] << (8 * j);
            out[i] = value;
            ptr += sizeof(uint64_t);
        }
        break;
    case MDB_CODEC_INT_CONST:
        for (size_t i = 0; i < n; i++)
            out[i] = first;
        break;
    case MDB_CODEC_INT_CONST_DELTA:
        size = varint_decode(ptr, left, &delta);
        if (size == 0)
            return 0;
        ptr += size;
        for (size_t i = 0; i < n; i++) {
            out[i] = first;
            first += delta;
        }
        break;
    case MDB_CODEC_INT_FOR:
        /* the integer read is the base: read it again with its width */
        ptr -= size;
        left += size;
        size = codec_for_decode(ptr, left, n, &base, &width, &reader);
        if (size == 0)
            return 0;
        ptr += size;
        for (size_t i = 0; i < n; i++)
            out[i] = base + bit_reader_get(&reader, width);
        break;
    case MDB_CODEC_INT_DELTA_FOR:
        if (n < 1)
            return 0;
        size = codec_for_decode(ptr, left, n - 1, &base, &width, &reader);
        if (size == 0)
            return 0;
        ptr += size;
        out[0] = first;
        for (size_t i = 1; i < n; i++)
            out[i] = out[i - 1] + base + bit_reader_get(&reader, width);
        break;
    case MDB_CODEC_INT_DELTA2_FOR:
        if (n < 2)
            return 0;
        size = varint_decode(ptr, left, &delta);
        if (size == 0)
            return 0;
        ptr += size;
        left -= size;
        size = codec_for_decode(ptr, left, n - 2, &base, &width, &reader);
        if (size == 0)
            return 0;
        ptr += size;
        out[0] = first;
        out[1] = first + delta;
        for (size_t i = 2; i < n; i++) {
            delta += base + bit_reader_get(&reader, width);
            out[i] = out[i - 1] + delta;
        }
        break;
    case MDB_CODEC_INT_RLE:
        size = codec_runs_decode(ptr, left, out, n);
        if ((size == 0) && (n > 0))
            return 0;
        ptr += size;
        break;
    case MDB_CODEC_INT_DELTA_RLE:
        if (n < 1)
            return 0;
        /* the deltas, and then the values from the last one to the first one
         * to not need another array */
        size = codec_runs_decode(ptr, left, out, n - 1);
        if ((size == 0) && (n > 1))
            return 0;
        ptr += size;
        for (size_t i = n - 1; i > 0; i--)
            out[i] = out[i - 1];
        out[0] = first;
        for (size_t i = 1; i < n; i++)
            out[i] += out[i - 1];
        break;
    case MDB_CODEC_INT_DELTA_PFOR: {
        if (n < 2)
            return 0;
        uint64_t exceptions = 0;
        size = uvarint_decode(ptr, left, &exceptions);
        if ((size == 0) || (exceptions >= n))
            return 0;
        ptr += size;
        left -= size;
        size = codec_for_decode(ptr, left, n - 1, &base, &width, &reader);
        if (size == 0)
            return 0;
        ptr += size;
        left -= size;
        /* the deltas, the ones of the exceptions over them, and the values */
        for (size_t i = 1; i < n; i++)
            out[i] = base + bit_reader_get(&reader, width);
        size_t pos = 0;
        for (uint64_t i = 0; i < exceptions; i++) {
            uint64_t skip = 0;
            size = uvarint_decode(ptr, left, &skip);
            if ((size == 0) || (skip >= (n - 1 - pos)))
                return 0;
            ptr += size;
            left -= size;
            size = varint_decode(ptr, left, &delta);
            if (size == 0)
                return 0;
            ptr += size;
            left -= size;
            pos += (size_t)skip + 1;
            out[pos] = base + delta;
        }
        out[0] = first;
        for (size_t i = 1; i < n; i++)
            out[i] += out[i - 1];
        break;
    }
    default:
        return 0;
    }

    return (size_t)(ptr - in);
}
