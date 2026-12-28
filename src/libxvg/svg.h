/* SPDX-License-Identifier: GPL-2.0-only OR MIT */

#ifndef XVG_SVG_H
#define XVG_SVG_H

#include "private.h"

/* Recording state of a SVG surface. */
xvg_svg_t *xvg_svg_create(int width, int height);
void xvg_svg_destroy(xvg_svg_t *svg);

/* True if there was no memory for some part of the document: it is not written. */
bool xvg_svg_failed(const xvg_svg_t *svg);

/* Drops everything drawn so far and optionally paints a background color. */
void xvg_svg_clear(xvg_svg_t *svg, const xvg_color_t *color);

/* Serializes the whole document. */
bool xvg_svg_write(const xvg_svg_t *svg, xvg_write_func_t write_func, void *closure);

/* Drawing operations, they use the current path and state of the canvas. */
void xvg_svg_fill(xvg_canvas_t *canvas);
void xvg_svg_stroke(xvg_canvas_t *canvas);
void xvg_svg_paint(xvg_canvas_t *canvas);

/* Intersects the current clip with the current path. */
void xvg_svg_clip(xvg_canvas_t *canvas);

/*
 * Emits the text as a <text> element that references the current font face
 * by name. Returns false if the text cannot be represented that way, in that
 * case the caller must draw the glyph outlines instead.
 */
bool xvg_svg_text(xvg_canvas_t *canvas, const void *text, int length,
                  xvg_text_encoding_t encoding, float x, float y, bool stroke,
                  float advance_width);

#endif
