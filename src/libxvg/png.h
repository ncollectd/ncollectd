/* SPDX-License-Identifier: GPL-2.0-only OR MIT */

#ifndef XVG_PNG_H
#define XVG_PNG_H

#include "xvg.h"

/*
 * Writes an image as a 8-bit RGBA PNG. The pixels are 32-bit ARGB (0xAARRGGBB)
 * premultiplied by alpha, as they are stored in the image surfaces, they are
 * not modified. 'stride' is the number of bytes of a row.
 */
bool xvg_png_write(const unsigned char *data, int width, int height, int stride,
                   xvg_write_func_t write_func, void *closure);

#endif
