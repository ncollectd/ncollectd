// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (c) 2020-2025 Samuel Ugochukwu
// SPDX-FileContributor: Samuel Ugochukwu <sammycageagle@gmail.com>

#include <stdio.h>

#include "private.h"
#include "utils.h"

#pragma GCC diagnostic ignored "-Wcast-qual"
#pragma GCC diagnostic ignored "-Wduplicated-branches"
#pragma GCC diagnostic ignored "-Wunused-function"

#include "png.h"
#include "sixel.h"
#include "svg.h"

static xvg_surface_t *xvg_surface_create(xvg_surface_type_t type, int width, int height)
{
    static const ssize_t kMaxSize = 1 << 15;
    if (width <= 0 || height <= 0 || width >= kMaxSize || height >= kMaxSize)
        return NULL;

    xvg_surface_t *surface = malloc(sizeof(xvg_surface_t));
    if (surface == NULL)
        return NULL;

    xvg_init_reference(surface);
    surface->type = type;
    surface->width = width;
    surface->height = height;
    surface->stride = 0;
    surface->data = NULL;
    surface->svg = NULL;
    return surface;
}

xvg_surface_t *xvg_surface_svg_create(int width, int height)
{
    xvg_surface_t *surface = xvg_surface_create(XVG_SURFACE_SVG, width, height);
    if (surface == NULL)
        return NULL;

    surface->svg = xvg_svg_create(width, height);
    if (surface->svg == NULL) {
        free(surface);
        return NULL;
    }

    return surface;
}

xvg_surface_t *xvg_surface_pdf_create(int width, int height)
{
    return xvg_surface_create(XVG_SURFACE_PDF, width, height);
}

xvg_surface_t *xvg_surface_ps_create(int width, int height)
{
    return xvg_surface_create(XVG_SURFACE_PS, width, height);
}

static xvg_surface_t *xvg_surface_image_create_uninitialized(int width, int height)
{
    static const int kMaxSize = 1 << 15;
    if (width <= 0 || height <= 0 || width >= kMaxSize || height >= kMaxSize)
        return NULL;
    const size_t size = width * height * 4;
    xvg_surface_t *surface = malloc(size + sizeof(xvg_surface_t));
    if (surface == NULL)
        return NULL;
    xvg_init_reference(surface);
    surface->type = XVG_SURFACE_IMAGE;
    surface->width = width;
    surface->height = height;
    surface->stride = width * 4;
    surface->data = (uint8_t*)(surface + 1);
    surface->svg = NULL;
    return surface;
}

xvg_surface_t *xvg_surface_image_create(int width, int height)
{
    xvg_surface_t *surface = xvg_surface_image_create_uninitialized(width, height);
    if (surface)
        memset(surface->data, 0, surface->height * surface->stride);
    return surface;
}

xvg_surface_t *xvg_surface_image_create_for_data(unsigned char *data, int width, int height,
                                                 int stride)
{
    xvg_surface_t *surface = malloc(sizeof(xvg_surface_t));
    if (surface == NULL)
        return NULL;
    xvg_init_reference(surface);
    surface->type = XVG_SURFACE_IMAGE;
    surface->width = width;
    surface->height = height;
    surface->stride = stride;
    surface->data = data;
    surface->svg = NULL;
    return surface;
}

xvg_surface_t *xvg_surface_reference(xvg_surface_t *surface)
{
    xvg_increment_reference(surface);
    return surface;
}

void xvg_surface_destroy(xvg_surface_t *surface)
{
    if (xvg_destroy_reference(surface)) {
        xvg_svg_destroy(surface->svg);
        free(surface);
    }
}

int xvg_surface_get_reference_count(const xvg_surface_t *surface)
{
    return xvg_get_reference_count(surface);
}

unsigned char *xvg_surface_get_data(const xvg_surface_t *surface)
{
    return surface->data;
}

xvg_surface_type_t xvg_surface_get_type(const xvg_surface_t *surface)
{
    return surface->type;
}

int xvg_surface_get_width(const xvg_surface_t *surface)
{
    return surface->width;
}

int xvg_surface_get_height(const xvg_surface_t *surface)
{
    return surface->height;
}

int xvg_surface_get_stride(const xvg_surface_t *surface)
{
    return surface->stride;
}

void xvg_surface_clear(xvg_surface_t *surface, const xvg_color_t *color)
{
    switch(surface->type) {
    case XVG_SURFACE_IMAGE: {
        uint32_t pixel = xvg_premultiply_argb(xvg_color_to_argb32(color));
        for (int y = 0; y < surface->height; y++) {
            uint32_t *pixels = (uint32_t*)(surface->data + surface->stride * y);
            xvg_memfill32(pixels, surface->width, pixel);
        }
    }   break;
    case XVG_SURFACE_SVG:
        xvg_svg_clear(surface->svg, color);
        break;
    case XVG_SURFACE_PDF:
        break;
    case XVG_SURFACE_PS:
        break;
    }
}

static void xvg_file_write(void *closure, void *data, int size)
{
    fwrite(data, 1, size, closure);
}

bool xvg_surface_write_to_svg(const xvg_surface_t *surface, const char *filename)
{
    if (surface->type != XVG_SURFACE_SVG)
        return false;

    FILE *fp = fopen(filename, "w");
    if (fp == NULL)
        return false;

    bool success = xvg_svg_write(surface->svg, xvg_file_write, fp);
    if (ferror(fp))
        success = false;
    if (fclose(fp) != 0)
        success = false;

    return success;
}

bool xvg_surface_write_to_svg_stream(const xvg_surface_t *surface, xvg_write_func_t write_func,
                                     void *closure)
{
    if (surface->type != XVG_SURFACE_SVG)
        return false;

    return xvg_svg_write(surface->svg, write_func, closure);
}

bool xvg_surface_write_to_png(const xvg_surface_t *surface, const char *filename)
{
    if (surface->type != XVG_SURFACE_IMAGE)
        return false;

    FILE *fp = fopen(filename, "wb");
    if (fp == NULL)
        return false;

    bool success = xvg_png_write(surface->data, surface->width, surface->height, surface->stride,
                                 xvg_file_write, fp);
    if (ferror(fp))
        success = false;
    if (fclose(fp) != 0)
        success = false;

    return success;
}

bool xvg_surface_write_to_png_stream(const xvg_surface_t *surface, xvg_write_func_t write_func,
                                     void *closure)
{
    if (surface->type != XVG_SURFACE_IMAGE)
        return false;

    return xvg_png_write(surface->data, surface->width, surface->height, surface->stride,
                         write_func, closure);
}

static int xvg_sixel_write(char *data, int size, void *priv)
{
    FILE *fp = priv;
    fwrite(data, size, 1, fp);
    return 0;
}

bool xvg_surface_write_to_sixel(const xvg_surface_t *surface, const char *filename)
{
    if (surface->type != XVG_SURFACE_IMAGE)
        return false;

    /* The encoder reads the ARGB pixels of the surface, but the dithering
     * modifies them, so it works on a copy without the padding of the rows. */
    const size_t row_size = (size_t)surface->width * 4;
    unsigned char *pixels = malloc(row_size * surface->height);
    if (pixels == NULL)
        return false;
    for (int y = 0; y < surface->height; y++)
        memcpy(pixels + row_size * y, surface->data + (size_t)surface->stride * y, row_size);

    FILE *fp = fopen(filename, "w");
    if (fp == NULL) {
        free(pixels);
        return false;
    }

    sixel_output_t *output = sixel_output_new(xvg_sixel_write, fp);
    sixel_dither_t *dither = sixel_dither_new();

    bool success = false;
    if ((output != NULL) && (dither != NULL))
        success = sixel_encode(pixels, surface->width, surface->height, dither, output) == 0;

    sixel_output_free(output);
    sixel_dither_free(dither);
    free(pixels);

    if (ferror(fp))
        success = false;
    if (fclose(fp) != 0)
        success = false;

    return success;
}

typedef struct {
    xvg_write_func_t write_func;
    void *closure;
} xvg_sixel_stream_t;

static int xvg_sixel_stream_write(char *data, int size, void *priv)
{
    xvg_sixel_stream_t *stream = priv;
    stream->write_func(stream->closure, data, size);
    return 0;
}

bool xvg_surface_write_to_sixel_stream(const xvg_surface_t *surface, xvg_write_func_t write_func,
                                       void *closure)
{
    if (surface->type != XVG_SURFACE_IMAGE)
        return false;

    /* as in xvg_surface_write_to_sixel: the dithering modifies the pixels */
    const size_t row_size = (size_t)surface->width * 4;
    unsigned char *pixels = malloc(row_size * surface->height);
    if (pixels == NULL)
        return false;
    for (int y = 0; y < surface->height; y++)
        memcpy(pixels + row_size * y, surface->data + (size_t)surface->stride * y, row_size);

    xvg_sixel_stream_t stream = {.write_func = write_func, .closure = closure};
    sixel_output_t *output = sixel_output_new(xvg_sixel_stream_write, &stream);
    sixel_dither_t *dither = sixel_dither_new();

    bool success = false;
    if ((output != NULL) && (dither != NULL))
        success = sixel_encode(pixels, surface->width, surface->height, dither, output) == 0;

    sixel_output_free(output);
    sixel_dither_free(dither);
    free(pixels);

    return success;
}


void xvg_convert_argb_to_rgba(unsigned char *dst, const unsigned char *src, int width, int height,
                              int stride)
{
    for (int y = 0; y < height; y++) {
        const uint32_t *src_row = (const uint32_t*)(src + stride * y);
        unsigned char *dst_row = dst + stride * y;
        for (int x = 0; x < width; x++) {
            uint32_t pixel = src_row[x];
            uint32_t a = (pixel >> 24) & 0xFF;
            if (a == 0) {
                *dst_row++ = 0;
                *dst_row++ = 0;
                *dst_row++ = 0;
                *dst_row++ = 0;
            } else {
                uint32_t r = (pixel >> 16) & 0xFF;
                uint32_t g = (pixel >> 8) & 0xFF;
                uint32_t b = (pixel >> 0) & 0xFF;
                if (a != 255) {
                    r = (r * 255) / a;
                    g = (g * 255) / a;
                    b = (b * 255) / a;
                }

                *dst_row++ = r;
                *dst_row++ = g;
                *dst_row++ = b;
                *dst_row++ = a;
            }
        }
    }
}

void xvg_convert_rgba_to_argb(unsigned char *dst, const unsigned char *src, int width, int height,
                              int stride)
{
    for (int y = 0; y < height; y++) {
        const unsigned char *src_row = src + stride * y;
        uint32_t *dst_row = (uint32_t*)(dst + stride * y);
        for (int x = 0; x < width; x++) {
            uint32_t a = src_row[4 * x + 3];
            if (a == 0) {
                dst_row[x] = 0x00000000;
            } else {
                uint32_t r = src_row[4 * x + 0];
                uint32_t g = src_row[4 * x + 1];
                uint32_t b = src_row[4 * x + 2];
                if (a != 255) {
                    r = (r * a) / 255;
                    g = (g * a) / 255;
                    b = (b * a) / 255;
                }

                dst_row[x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        }
    }
}
