// SPDX-License-Identifier: GPL-2.0-only OR MIT

/*
 * PNG writer, extracted from stb_image_write v1.16 (public domain / MIT,
 * Sean Barrett and contributors): the filter selection of the scanlines and
 * the layout of the file are the same.
 *
 * The differences are that the input is the premultiplied ARGB of the image
 * surfaces, that is converted to RGBA one row at a time, and that the image
 * data is compressed with SLZ.
 */

#include <limits.h>

#include "private.h"
#include "utils.h"
#include "png.h"

#include "libcompress/slz.h"

#define PNG_CHANNELS  4
#define PNG_FILTERS   5
#define PNG_MAX_CHUNK ((size_t)1 << 30)

/* Converts a row of premultiplied ARGB pixels to RGBA. */
static void png_convert_row(unsigned char *dst, const unsigned char *src, int width)
{
    for (int x = 0; x < width; x++) {
        uint32_t pixel;
        memcpy(&pixel, src + (size_t)x * 4, sizeof(pixel));

        uint32_t a = (pixel >> 24) & 0xff;
        uint32_t r = (pixel >> 16) & 0xff;
        uint32_t g = (pixel >> 8) & 0xff;
        uint32_t b = (pixel >> 0) & 0xff;

        if (a == 0) {
            r = g = b = 0;
        } else if (a != 255) {
            r = (r * 255) / a;
            g = (g * 255) / a;
            b = (b * 255) / a;
        }

        *dst++ = r;
        *dst++ = g;
        *dst++ = b;
        *dst++ = a;
    }
}

static inline int png_paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = abs(p - a);
    int pb = abs(p - b);
    int pc = abs(p - c);
    if ((pa <= pb) && (pa <= pc))
        return a;
    if (pb <= pc)
        return b;
    return c;
}

/* Filters a row of 'size' bytes, 'prev' is the row above (zeros for the first row). */
static void png_filter_row(unsigned char *out, const unsigned char *row,
                           const unsigned char *prev, size_t size, int filter)
{
    const size_t n = PNG_CHANNELS;

    switch(filter) {
    case 0: /* none */
        memcpy(out, row, size);
        break;
    case 1: /* sub */
        for (size_t i = 0; i < n; i++)
            out[i] = row[i];
        for (size_t i = n; i < size; i++)
            out[i] = row[i] - row[i - n];
        break;
    case 2: /* up */
        for (size_t i = 0; i < size; i++)
            out[i] = row[i] - prev[i];
        break;
    case 3: /* average */
        for (size_t i = 0; i < n; i++)
            out[i] = row[i] - (prev[i] >> 1);
        for (size_t i = n; i < size; i++)
            out[i] = row[i] - ((row[i - n] + prev[i]) >> 1);
        break;
    case 4: /* paeth */
        /* Without a pixel to the left the predictor is the byte above:
         * png_paeth(0, b, 0) is always b. */
        for (size_t i = 0; i < n; i++)
            out[i] = row[i] - prev[i];
        for (size_t i = n; i < size; i++)
            out[i] = row[i] - png_paeth(row[i - n], prev[i], prev[i - n]);
        break;
    }
}

static inline void png_put32(unsigned char *out, uint32_t value)
{
    out[0] = (value >> 24) & 0xff;
    out[1] = (value >> 16) & 0xff;
    out[2] = (value >> 8) & 0xff;
    out[3] = value & 0xff;
}

static void png_write(xvg_write_func_t write_func, void *closure, const unsigned char *data,
                      size_t size)
{
    union { const unsigned char *in; void *out; } ptr = { .in = data };
    write_func(closure, ptr.out, (int)size);
}

/* Writes a chunk: length, type, data and the CRC of the type and the data. */
static void png_write_chunk(xvg_write_func_t write_func, void *closure, const char *type,
                            const unsigned char *data, size_t size)
{
    unsigned char head[8];
    png_put32(head, (uint32_t)size);
    memcpy(head + 4, type, 4);
    png_write(write_func, closure, head, sizeof(head));

    uint32_t crc = slz_crc32_by4(0, head + 4, 4);
    if (size > 0) {
        crc = slz_crc32_by4(crc, data, (int)size);
        png_write(write_func, closure, data, size);
    }

    unsigned char tail[4];
    png_put32(tail, crc);
    png_write(write_func, closure, tail, sizeof(tail));
}

bool xvg_png_write(const unsigned char *data, int width, int height, int stride,
                   xvg_write_func_t write_func, void *closure)
{
    static const unsigned char signature[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };

    if ((data == NULL) || (width <= 0) || (height <= 0))
        return false;

    const size_t row_size = (size_t)width * PNG_CHANNELS;
    const size_t filtered_size = (row_size + 1) * (size_t)height;
    if (filtered_size > (size_t)LONG_MAX / 2)
        return false;

    /*
     * SLZ does not check the size of the output: the worst case is the input
     * sent as stored blocks, 5 bytes of overhead for every 65535 bytes, plus
     * the zlib header and trailer. The margin is far larger than that.
     */
    const size_t zlib_capacity = filtered_size + filtered_size / 32 + 1024;

    bool success = false;
    unsigned char *rows = calloc(3, row_size);       /* current, previous and filtered */
    unsigned char *filtered = malloc(filtered_size); /* filter type + filtered row */
    unsigned char *zlib = malloc(zlib_capacity);
    if ((rows == NULL) || (filtered == NULL) || (zlib == NULL))
        goto cleanup;

    unsigned char *row = rows;
    unsigned char *prev = rows + row_size;
    unsigned char *line = rows + row_size * 2;

    for (int y = 0; y < height; y++) {
        png_convert_row(row, data + (size_t)stride * y, width);

        /* Estimates the best filter by running through all of them. */
        int best_filter = 0;
        long best_estimate = LONG_MAX;
        int filter = 0;
        for (; filter < PNG_FILTERS; filter++) {
            png_filter_row(line, row, prev, row_size, filter);

            /* the entropy of the line with this filter: the less, the better */
            long estimate = 0;
            for (size_t i = 0; i < row_size; i++)
                estimate += abs((signed char)line[i]);

            if (estimate < best_estimate) {
                best_estimate = estimate;
                best_filter = filter;
            }
        }
        /* if the last iteration already got the best filter, it is not redone */
        if (filter - 1 != best_filter)
            png_filter_row(line, row, prev, row_size, best_filter);

        unsigned char *out = filtered + (row_size + 1) * (size_t)y;
        out[0] = best_filter;
        memcpy(out + 1, line, row_size);

        unsigned char *tmp = prev;
        prev = row;
        row = tmp;
    }

    struct slz_stream strm = {0};
    slz_init(&strm, 1, SLZ_FMT_ZLIB);
    long zlib_size = slz_encode(&strm, zlib, filtered, (long)filtered_size, 0);
    if (zlib_size < 0)
        goto cleanup;
    zlib_size += slz_finish(&strm, zlib + zlib_size);

    unsigned char header[13];
    png_put32(header, (uint32_t)width);
    png_put32(header + 4, (uint32_t)height);
    header[8] = 8;  /* bit depth */
    header[9] = 6;  /* color type: RGB with alpha */
    header[10] = 0; /* compression method */
    header[11] = 0; /* filter method */
    header[12] = 0; /* no interlace */

    png_write(write_func, closure, signature, sizeof(signature));
    png_write_chunk(write_func, closure, "IHDR", header, sizeof(header));
    for (size_t offset = 0; offset < (size_t)zlib_size; offset += PNG_MAX_CHUNK) {
        size_t size = xvg_min((size_t)zlib_size - offset, PNG_MAX_CHUNK);
        png_write_chunk(write_func, closure, "IDAT", zlib + offset, size);
    }
    png_write_chunk(write_func, closure, "IEND", NULL, 0);

    success = true;

cleanup:
    free(rows);
    free(filtered);
    free(zlib);
    return success;
}
