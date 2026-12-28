/* SPDX-License-Identifier: GPL-2.0-only OR MIT                     */
/* SPDX-FileCopyrightText: Copyright (c) 2020-2025 Samuel Ugochukwu */
/* SPDX-FileContributor: Samuel Ugochukwu <sammycageagle@gmail.com> */

#ifndef XVG_PRIVATE_H
#define XVG_PRIVATE_H

#include "xvg.h"


#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__STDC_NO_ATOMICS__)

#include <stdatomic.h>

typedef atomic_int xvg_ref_count_t;

#define xvg_init_reference(ob) atomic_init(&(ob)->ref_count, 1)
#define xvg_increment_reference(ob) (void)(ob && atomic_fetch_add(&(ob)->ref_count, 1))
#define xvg_destroy_reference(ob) (ob && atomic_fetch_sub(&(ob)->ref_count, 1) == 1)
#define xvg_get_reference_count(ob) ((ob) ? atomic_load(&(ob)->ref_count) : 0)

#else

typedef int xvg_ref_count_t;

#define xvg_init_reference(ob) ((ob)->ref_count = 1)
#define xvg_increment_reference(ob) (void)(ob && ++(ob)->ref_count)
#define xvg_destroy_reference(ob) (ob && --(ob)->ref_count == 0)
#define xvg_get_reference_count(ob) ((ob) ? (ob)->ref_count : 0)

#endif

typedef enum {
    XVG_SURFACE_IMAGE,
    XVG_SURFACE_SVG,
    XVG_SURFACE_PDF,
    XVG_SURFACE_PS
} xvg_surface_type_t;

typedef struct xvg_svg xvg_svg_t;

struct xvg_surface {
    xvg_ref_count_t ref_count;
    xvg_surface_type_t type;
    int width;
    int height;
    int stride;
    unsigned char *data;
    xvg_svg_t *svg;
};

struct xvg_path {
    xvg_ref_count_t ref_count;
    int num_points;
    int num_contours;
    int num_curves;
    bool failed; /* a command had no memory: the path is not complete, and takes no more */
    xvg_point_t start_point;
    struct {
        xvg_path_element_t *data;
        int size;
        int capacity;
    } elements;
};

typedef enum {
    XVG_PAINT_TYPE_COLOR,
    XVG_PAINT_TYPE_GRADIENT,
    XVG_PAINT_TYPE_TEXTURE
} xvg_paint_type_t;

struct xvg_paint {
    xvg_ref_count_t ref_count;
    xvg_paint_type_t type;
};

typedef struct {
    xvg_paint_t base;
    xvg_color_t color;
} xvg_solid_paint_t;

typedef enum {
    XVG_GRADIENT_TYPE_LINEAR,
    XVG_GRADIENT_TYPE_RADIAL
} xvg_gradient_type_t;

typedef struct {
    xvg_paint_t base;
    xvg_gradient_type_t type;
    xvg_spread_method_t spread;
    xvg_matrix_t matrix;
    xvg_gradient_stop_t *stops;
    int nstops;
    float values[6];
} xvg_gradient_paint_t;

typedef struct {
    xvg_paint_t base;
    xvg_texture_type_t type;
    float opacity;
    xvg_matrix_t matrix;
    xvg_surface_t *surface;
} xvg_texture_paint_t;

typedef struct {
    int x;
    int len;
    int y;
    unsigned char coverage;
} xvg_span_t;

typedef struct {
    struct {
        xvg_span_t *data;
        int size;
        int capacity;
    } spans;

    int x;
    int y;
    int w;
    int h;
} xvg_span_buffer_t;

typedef struct {
    float offset;
    struct {
        float *data;
        int size;
        int capacity;
    } array;
} xvg_stroke_dash_t;

typedef struct {
    float width;
    xvg_line_cap_t cap;
    xvg_line_join_t join;
    float miter_limit;
} xvg_stroke_style_t;

typedef struct {
    xvg_stroke_style_t style;
    xvg_stroke_dash_t dash;
} xvg_stroke_data_t;

typedef struct xvg_state {
    xvg_paint_t *paint;
    xvg_font_face_t *font_face;
    xvg_color_t color;
    xvg_matrix_t matrix;
    xvg_stroke_data_t stroke;
    xvg_span_buffer_t clip_spans;
    xvg_fill_rule_t winding;
    xvg_operator_t op;
    float font_size;
    float font_tracking;
    float font_width_scaling;
    float opacity;
    bool antialias;
    bool clipping;
    int clip_id;
    struct xvg_state *next;
} xvg_state_t;

struct xvg_canvas {
    xvg_ref_count_t ref_count;
    bool failed; /* there was no memory: the drawing is not complete, and nothing is drawn */
    xvg_surface_t *surface;
    xvg_path_t *path;
    xvg_state_t *state;
    xvg_state_t *freed_state;
    xvg_font_face_cache_t *face_cache;
    xvg_rect_t clip_rect;
    xvg_span_buffer_t clip_spans;
    xvg_span_buffer_t fill_spans;
};

/* The functions that fill a buffer return false without memory: the buffer is empty */
void xvg_span_buffer_init(xvg_span_buffer_t *span_buffer);
bool xvg_span_buffer_init_rect(xvg_span_buffer_t *span_buffer, int x, int y, int width, int height);
void xvg_span_buffer_reset(xvg_span_buffer_t *span_buffer);
void xvg_span_buffer_destroy(xvg_span_buffer_t *span_buffer);
bool xvg_span_buffer_copy(xvg_span_buffer_t *span_buffer, const xvg_span_buffer_t *source);
bool xvg_span_buffer_contains(const xvg_span_buffer_t *span_buffer, float x, float y);
void xvg_span_buffer_extents(xvg_span_buffer_t *span_buffer, xvg_rect_t *extents);
bool xvg_span_buffer_intersect(xvg_span_buffer_t *span_buffer, const xvg_span_buffer_t *a,
                                                               const xvg_span_buffer_t *b);

bool xvg_rasterize(xvg_span_buffer_t *span_buffer, const xvg_path_t *path,
                                                   const xvg_matrix_t *matrix,
                                                   const xvg_rect_t *clip_rect,
                                                   const xvg_stroke_data_t *stroke_data,
                                                   xvg_fill_rule_t winding);
void xvg_blend(xvg_canvas_t *canvas, const xvg_span_buffer_t *span_buffer);

/* Description of a font face, as it is needed to reference the font by name. */
typedef struct {
    const char *family; /* UTF-8, empty if the font has no family name */
    int weight;         /* 1-1000, 400 is normal and 700 is bold */
    int stretch;        /* 1-9, 5 is normal */
    bool italic;
    bool monospace;
    bool serif;
} xvg_font_face_info_t;

void xvg_font_face_get_info(const xvg_font_face_t *face, xvg_font_face_info_t *info);
void xvg_memfill32(unsigned int *dest, int length, unsigned int value);

#endif // XVG_PRIVATE_H
