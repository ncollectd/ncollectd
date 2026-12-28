// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (c) 2020-2025 Samuel Ugochukwu
// SPDX-FileContributor: Samuel Ugochukwu <sammycageagle@gmail.com>

#include "private.h"
#include "utils.h"
#include "svg.h"

#define XVG_DEFAULT_STROKE_STYLE ((xvg_stroke_style_t){1.f, XVG_LINE_CAP_BUTT, XVG_LINE_JOIN_MITER, 10.f})

static xvg_state_t *xvg_state_create(void)
{
    xvg_state_t *state = malloc(sizeof(xvg_state_t));
    if (state == NULL)
        return NULL;
    state->paint = NULL;
    state->font_face = NULL;
    state->color = XVG_BLACK_COLOR;
    state->matrix = XVG_IDENTITY_MATRIX;
    state->stroke.style = XVG_DEFAULT_STROKE_STYLE;
    state->stroke.dash.offset = 0.f;
    xvg_array_init(state->stroke.dash.array);
    xvg_span_buffer_init(&state->clip_spans);
    state->winding = XVG_FILL_RULE_NON_ZERO;
    state->op = XVG_OPERATOR_SRC_OVER;
    state->font_size = 12.f;
    state->font_tracking = 0.0f;
    state->font_width_scaling = 1.0f;
    state->opacity = 1.f;
    state->antialias = true;
    state->clipping = false;
    state->clip_id = 0;
    state->next = NULL;
    return state;
}

static void xvg_state_reset(xvg_state_t *state)
{
    xvg_paint_destroy(state->paint);
    xvg_font_face_destroy(state->font_face);
    state->paint = NULL;
    state->font_face = NULL;
    state->color = XVG_BLACK_COLOR;
    state->matrix = XVG_IDENTITY_MATRIX;
    state->stroke.style = XVG_DEFAULT_STROKE_STYLE;
    state->stroke.dash.offset = 0.f;
    xvg_array_clear(state->stroke.dash.array);
    xvg_span_buffer_reset(&state->clip_spans);
    state->winding = XVG_FILL_RULE_NON_ZERO;
    state->op = XVG_OPERATOR_SRC_OVER;
    state->font_size = 12.f;
    state->font_tracking = 0.0f;
    state->font_width_scaling = 1.0f;
    state->opacity = 1.f;
    state->antialias = true;
    state->clipping = false;
    state->clip_id = 0;
}

/* Returns false if there is no memory for the dashes or for the clip */
static bool xvg_state_copy(xvg_state_t *state, const xvg_state_t *source)
{
    state->paint = xvg_paint_reference(source->paint);
    state->font_face = xvg_font_face_reference(source->font_face);
    state->color = source->color;
    state->matrix = source->matrix;
    state->stroke.style = source->stroke.style;
    state->stroke.dash.offset = source->stroke.dash.offset;
    xvg_array_clear(state->stroke.dash.array);
    bool copied = xvg_array_append(state->stroke.dash.array, source->stroke.dash.array);
    if (!xvg_span_buffer_copy(&state->clip_spans, &source->clip_spans))
        copied = false;
    state->winding = source->winding;
    state->op = source->op;
    state->font_size = source->font_size;
    state->font_tracking = source->font_tracking;
    state->font_width_scaling = source->font_width_scaling;
    state->opacity = source->opacity;
    state->antialias = source->antialias;
    state->clipping = source->clipping;
    state->clip_id = source->clip_id;
    return copied;
}

static void xvg_state_destroy(xvg_state_t *state)
{
    xvg_paint_destroy(state->paint);
    xvg_font_face_destroy(state->font_face);
    xvg_array_destroy(state->stroke.dash.array);
    xvg_span_buffer_destroy(&state->clip_spans);
    free(state);
}

xvg_canvas_t *xvg_canvas_create(xvg_surface_t *surface)
{
    if (surface == NULL)
        return NULL;

    xvg_canvas_t *canvas = malloc(sizeof(xvg_canvas_t));
    xvg_path_t *path = xvg_path_create();
    xvg_state_t *state = xvg_state_create();
    if (canvas == NULL || path == NULL || state == NULL) {
        if (state != NULL)
            xvg_state_destroy(state);
        xvg_path_destroy(path);
        free(canvas);
        return NULL;
    }

    xvg_init_reference(canvas);
    canvas->failed = false;
    canvas->surface = xvg_surface_reference(surface);
    canvas->path = path;
    canvas->state = state;
    canvas->freed_state = NULL;
    canvas->face_cache = NULL;
    canvas->clip_rect = XVG_MAKE_RECT(0, 0, surface->width, surface->height);
    xvg_span_buffer_init(&canvas->clip_spans);
    xvg_span_buffer_init(&canvas->fill_spans);
    return canvas;
}

xvg_canvas_t *xvg_canvas_reference(xvg_canvas_t *canvas)
{
    xvg_increment_reference(canvas);
    return canvas;
}

void xvg_canvas_destroy(xvg_canvas_t *canvas)
{
    if (xvg_destroy_reference(canvas)) {
        while (canvas->state) {
            xvg_state_t *state = canvas->state;
            canvas->state = state->next;
            xvg_state_destroy(state);
        }

        while (canvas->freed_state) {
            xvg_state_t *state = canvas->freed_state;
            canvas->freed_state = state->next;
            xvg_state_destroy(state);
        }

        xvg_font_face_cache_destroy(canvas->face_cache);
        xvg_span_buffer_destroy(&canvas->fill_spans);
        xvg_span_buffer_destroy(&canvas->clip_spans);
        xvg_surface_destroy(canvas->surface);
        xvg_path_destroy(canvas->path);
        free(canvas);
    }
}

int xvg_canvas_get_reference_count(const xvg_canvas_t *canvas)
{
    return xvg_get_reference_count(canvas);
}

bool xvg_canvas_failed(const xvg_canvas_t *canvas)
{
    return canvas->failed || canvas->path->failed ||
           (canvas->surface->svg != NULL && xvg_svg_failed(canvas->surface->svg));
}

/* Returns false if nothing can be drawn. The canvas remembers it: the mark of the path, or the
 * one of the surface, can be removed. */
static bool xvg_canvas_check(xvg_canvas_t *canvas)
{
    if (xvg_canvas_failed(canvas))
        canvas->failed = true;
    return !canvas->failed;
}

xvg_surface_t *xvg_canvas_get_surface(const xvg_canvas_t *canvas)
{
    return canvas->surface;
}

void xvg_canvas_save(xvg_canvas_t *canvas)
{
    xvg_state_t *new_state = canvas->freed_state;
    if (new_state == NULL)
        new_state = xvg_state_create();
    else
        canvas->freed_state = new_state->next;
    if (new_state == NULL) {
        /* the restore of this save restores another one: nothing is drawn with it */
        canvas->failed = true;
        return;
    }
    if (!xvg_state_copy(new_state, canvas->state))
        canvas->failed = true;
    new_state->next = canvas->state;
    canvas->state = new_state;
}

void xvg_canvas_restore(xvg_canvas_t *canvas)
{
    if (canvas->state->next == NULL)
        return;
    xvg_state_t *old_state = canvas->state;
    canvas->state = old_state->next;
    xvg_state_reset(old_state);
    old_state->next = canvas->freed_state;
    canvas->freed_state = old_state;
}

void xvg_canvas_set_rgb(xvg_canvas_t *canvas, float r, float g, float b)
{
    xvg_canvas_set_rgba(canvas, r, g, b, 1.f);
}

void xvg_canvas_set_rgba(xvg_canvas_t *canvas, float r, float g, float b, float a)
{
    xvg_color_init_rgba(&canvas->state->color, r, g, b, a);
    xvg_canvas_set_paint(canvas, NULL);
}

void xvg_canvas_set_color(xvg_canvas_t *canvas, const xvg_color_t *color)
{
    xvg_canvas_set_rgba(canvas, color->r, color->g, color->b, color->a);
}

/* Sets a paint that was just created, that is NULL without memory */
static void xvg_canvas_set_new_paint(xvg_canvas_t *canvas, xvg_paint_t *paint)
{
    if (paint == NULL) {
        canvas->failed = true;
        return;
    }
    xvg_canvas_set_paint(canvas, paint);
    xvg_paint_destroy(paint);
}

void xvg_canvas_set_linear_gradient(xvg_canvas_t *canvas, float x1, float y1, float x2, float y2,
                                    xvg_spread_method_t spread, const xvg_gradient_stop_t *stops,
                                    int nstops, const xvg_matrix_t *matrix)
{
    xvg_paint_t *paint = xvg_paint_create_linear_gradient(x1, y1, x2, y2, spread, stops, nstops,
                                                          matrix);
    xvg_canvas_set_new_paint(canvas, paint);
}

void xvg_canvas_set_radial_gradient(xvg_canvas_t *canvas, float cx, float cy, float cr, float fx,
                                    float fy, float fr, xvg_spread_method_t spread,
                                    const xvg_gradient_stop_t *stops, int nstops,
                                    const xvg_matrix_t *matrix)
{
    xvg_paint_t *paint = xvg_paint_create_radial_gradient(cx, cy, cr, fx, fy, fr, spread, stops,
                                                          nstops, matrix);
    xvg_canvas_set_new_paint(canvas, paint);
}

void xvg_canvas_set_texture(xvg_canvas_t *canvas, xvg_surface_t *surface, xvg_texture_type_t type,
                            float opacity, const xvg_matrix_t *matrix)
{
    xvg_paint_t *paint = xvg_paint_create_texture(surface, type, opacity, matrix);
    xvg_canvas_set_new_paint(canvas, paint);
}

void xvg_canvas_set_paint(xvg_canvas_t *canvas, xvg_paint_t *paint)
{
    paint = xvg_paint_reference(paint);
    xvg_paint_destroy(canvas->state->paint);
    canvas->state->paint = paint;
}

xvg_paint_t *xvg_canvas_get_paint(const xvg_canvas_t *canvas, xvg_color_t *color)
{
    if (color)
        *color = canvas->state->color;
    return canvas->state->paint;
}

void xvg_canvas_set_font_face_cache(xvg_canvas_t *canvas, xvg_font_face_cache_t *cache)
{
    cache = xvg_font_face_cache_reference(cache);
    xvg_font_face_cache_destroy(canvas->face_cache);
    canvas->face_cache = cache;
}

xvg_font_face_cache_t *xvg_canvas_get_font_face_cache(const xvg_canvas_t *canvas)
{
    return canvas->face_cache;
}

void xvg_canvas_add_font_face(xvg_canvas_t *canvas, const char *family, bool bold, bool italic,
                              xvg_font_face_t *face)
{
    if (canvas->face_cache == NULL)
        canvas->face_cache = xvg_font_face_cache_create();
    if (canvas->face_cache == NULL ||
        !xvg_font_face_cache_add(canvas->face_cache, family, bold, italic, face))
        canvas->failed = true;
}

bool xvg_canvas_add_font_file(xvg_canvas_t *canvas, const char *family, bool bold, bool italic,
                              const char *filename, int ttcindex)
{
    if (canvas->face_cache == NULL)
        canvas->face_cache = xvg_font_face_cache_create();
    if (canvas->face_cache == NULL)
        return false;
    return xvg_font_face_cache_add_file(canvas->face_cache, family, bold, italic, filename, ttcindex);
}

bool xvg_canvas_select_font_face(xvg_canvas_t *canvas, const char *family, bool bold, bool italic)
{
    if (canvas->face_cache == NULL)
        return false;
    xvg_font_face_t *face = xvg_font_face_cache_get(canvas->face_cache, family, bold, italic);
    if (face == NULL)
        return false;
    xvg_canvas_set_font_face(canvas, face);
    return true;
}

void xvg_canvas_set_font(xvg_canvas_t *canvas, xvg_font_face_t *face, float size)
{
    xvg_canvas_set_font_face(canvas, face);
    xvg_canvas_set_font_size(canvas, size);
}

void xvg_canvas_set_font_face(xvg_canvas_t *canvas, xvg_font_face_t *face)
{
    face = xvg_font_face_reference(face);
    xvg_font_face_destroy(canvas->state->font_face);
    canvas->state->font_face = face;
}

xvg_font_face_t *xvg_canvas_get_font_face(const xvg_canvas_t *canvas)
{
    return canvas->state->font_face;
}

void xvg_canvas_set_font_size(xvg_canvas_t *canvas, float size)
{
    canvas->state->font_size = size;
}

void xvg_canvas_set_font_tracking(xvg_canvas_t* canvas, float tracking)
		
{
    canvas->state->font_tracking = tracking;
}
		
void xvg_canvas_set_font_width_scaling(xvg_canvas_t* canvas, float width_scaling)
{
    canvas->state->font_width_scaling = width_scaling;
}
		
float xvg_canvas_get_font_size(const xvg_canvas_t *canvas)
{
    return canvas->state->font_size;
}

float xvg_canvas_get_font_tracking(const xvg_canvas_t* canvas)
{
    return canvas->state->font_tracking;
}
		
float xvg_canvas_get_font_width_scaling(const xvg_canvas_t* canvas)
{
    return canvas->state->font_width_scaling;
}
		
void xvg_canvas_set_fill_rule(xvg_canvas_t *canvas, xvg_fill_rule_t winding)
{
    canvas->state->winding = winding;
}

xvg_fill_rule_t xvg_canvas_get_fill_rule(const xvg_canvas_t *canvas)
{
    return canvas->state->winding;
}

void xvg_canvas_set_operator(xvg_canvas_t *canvas, xvg_operator_t op)
{
    canvas->state->op = op;
}

xvg_operator_t xvg_canvas_get_operator(const xvg_canvas_t *canvas)
{
    return canvas->state->op;
}

void xvg_canvas_set_opacity(xvg_canvas_t *canvas, float opacity)
{
    canvas->state->opacity = xvg_clamp(opacity, 0.f, 1.f);
}

float xvg_canvas_get_opacity(const xvg_canvas_t *canvas)
{
    return canvas->state->opacity;
}

void xvg_canvas_set_line_width(xvg_canvas_t *canvas, float line_width)
{
    canvas->state->stroke.style.width = line_width;
}

float xvg_canvas_get_line_width(const xvg_canvas_t *canvas)
{
    return canvas->state->stroke.style.width;
}

void xvg_canvas_set_line_cap(xvg_canvas_t *canvas, xvg_line_cap_t line_cap)
{
    canvas->state->stroke.style.cap = line_cap;
}

xvg_line_cap_t xvg_canvas_get_line_cap(const xvg_canvas_t *canvas)
{
    return canvas->state->stroke.style.cap;
}

void xvg_canvas_set_line_join(xvg_canvas_t *canvas, xvg_line_join_t line_join)
{
    canvas->state->stroke.style.join = line_join;
}

xvg_line_join_t xvg_canvas_get_line_join(const xvg_canvas_t *canvas)
{
    return canvas->state->stroke.style.join;
}

void xvg_canvas_set_miter_limit(xvg_canvas_t *canvas, float miter_limit)
{
    canvas->state->stroke.style.miter_limit = miter_limit;
}

float xvg_canvas_get_miter_limit(const xvg_canvas_t *canvas)
{
    return canvas->state->stroke.style.miter_limit;
}

void xvg_canvas_set_antialias(xvg_canvas_t *canvas, bool antialias)
{
    canvas->state->antialias = antialias;
}

bool xvg_canvas_get_antialias(const xvg_canvas_t *canvas)
{
    return canvas->state->antialias;
}

void xvg_canvas_set_dash(xvg_canvas_t *canvas, float offset, const float *dashes, int ndashes)
{
    xvg_canvas_set_dash_offset(canvas, offset);
    xvg_canvas_set_dash_array(canvas, dashes, ndashes);
}

void xvg_canvas_set_dash_offset(xvg_canvas_t *canvas, float offset)
{
    canvas->state->stroke.dash.offset = offset;
}

float xvg_canvas_get_dash_offset(const xvg_canvas_t *canvas)
{
    return canvas->state->stroke.dash.offset;
}

void xvg_canvas_set_dash_array(xvg_canvas_t *canvas, const float *dashes, int ndashes)
{
    xvg_array_clear(canvas->state->stroke.dash.array);
    if (!xvg_array_append_data(canvas->state->stroke.dash.array, dashes, ndashes))
        canvas->failed = true;
}

int xvg_canvas_get_dash_array(const xvg_canvas_t *canvas, const float **dashes)
{
    if (dashes)
        *dashes = canvas->state->stroke.dash.array.data;
    return canvas->state->stroke.dash.array.size;
}

void xvg_canvas_translate(xvg_canvas_t *canvas, float tx, float ty)
{
    xvg_matrix_translate(&canvas->state->matrix, tx, ty);
}

void xvg_canvas_scale(xvg_canvas_t *canvas, float sx, float sy)
{
    xvg_matrix_scale(&canvas->state->matrix, sx, sy);
}

void xvg_canvas_shear(xvg_canvas_t *canvas, float shx, float shy)
{
    xvg_matrix_shear(&canvas->state->matrix, shx, shy);
}

void xvg_canvas_rotate(xvg_canvas_t *canvas, float angle)
{
    xvg_matrix_rotate(&canvas->state->matrix, angle);
}

void xvg_canvas_transform(xvg_canvas_t *canvas, const xvg_matrix_t *matrix)
{
    xvg_matrix_multiply(&canvas->state->matrix, matrix, &canvas->state->matrix);
}

void xvg_canvas_reset_matrix(xvg_canvas_t *canvas)
{
    xvg_matrix_init_identity(&canvas->state->matrix);
}

void xvg_canvas_set_matrix(xvg_canvas_t *canvas, const xvg_matrix_t *matrix)
{
    canvas->state->matrix = matrix ? *matrix : XVG_IDENTITY_MATRIX;
}

void xvg_canvas_get_matrix(const xvg_canvas_t *canvas, xvg_matrix_t *matrix)
{
    *matrix = canvas->state->matrix;
}

void xvg_canvas_map(const xvg_canvas_t *canvas, float x, float y, float *xx, float *yy)
{
    xvg_matrix_map(&canvas->state->matrix, x, y, xx, yy);
}

void xvg_canvas_map_point(const xvg_canvas_t *canvas, const xvg_point_t *src, xvg_point_t *dst)
{
    xvg_matrix_map_point(&canvas->state->matrix, src, dst);
}

void xvg_canvas_map_rect(const xvg_canvas_t *canvas, const xvg_rect_t *src, xvg_rect_t *dst)
{
    xvg_matrix_map_rect(&canvas->state->matrix, src, dst);
}

void xvg_canvas_move_to(xvg_canvas_t *canvas, float x, float y)
{
    xvg_path_move_to(canvas->path, x, y);
}

void xvg_canvas_line_to(xvg_canvas_t *canvas, float x, float y)
{
    xvg_path_line_to(canvas->path, x, y);
}

void xvg_canvas_quad_to(xvg_canvas_t *canvas, float x1, float y1, float x2, float y2)
{
    xvg_path_quad_to(canvas->path, x1, y1, x2, y2);
}

void xvg_canvas_cubic_to(xvg_canvas_t *canvas, float x1, float y1, float x2, float y2,
                         float x3, float y3)
{
    xvg_path_cubic_to(canvas->path, x1, y1, x2, y2, x3, y3);
}

void xvg_canvas_arc_to(xvg_canvas_t *canvas, float rx, float ry, float angle, bool large_arc_flag,
                       bool sweep_flag, float x, float y)
{
    xvg_path_arc_to(canvas->path, rx, ry, angle, large_arc_flag, sweep_flag, x, y);
}

void xvg_canvas_rect(xvg_canvas_t *canvas, float x, float y, float w, float h)
{
    xvg_path_add_rect(canvas->path, x, y, w, h);
}

void xvg_canvas_round_rect(xvg_canvas_t *canvas, float x, float y, float w, float h, float rx,
                           float ry)
{
    xvg_path_add_round_rect(canvas->path, x, y, w, h, rx, ry);
}

void xvg_canvas_ellipse(xvg_canvas_t *canvas, float cx, float cy, float rx, float ry)
{
    xvg_path_add_ellipse(canvas->path, cx, cy, rx, ry);
}

void xvg_canvas_circle(xvg_canvas_t *canvas, float cx, float cy, float r)
{
    xvg_path_add_circle(canvas->path, cx, cy, r);
}

void xvg_canvas_arc(xvg_canvas_t *canvas, float cx, float cy, float r, float a0, float a1, bool ccw)
{
    xvg_path_add_arc(canvas->path, cx, cy, r, a0, a1, ccw);
}

void xvg_canvas_add_path(xvg_canvas_t *canvas, const xvg_path_t *path)
{
    xvg_path_add_path(canvas->path, path, NULL);
}

void xvg_canvas_new_path(xvg_canvas_t *canvas)
{
    xvg_canvas_check(canvas);
    xvg_path_reset(canvas->path);
}

void xvg_canvas_close_path(xvg_canvas_t *canvas)
{
    xvg_path_close(canvas->path);
}

void xvg_canvas_get_current_point(const xvg_canvas_t *canvas, float *x, float *y)
{
    xvg_path_get_current_point(canvas->path, x, y);
}

xvg_path_t *xvg_canvas_get_path(const xvg_canvas_t *canvas)
{
    return canvas->path;
}

/* Makes the spans of the path without the clip, for the queries. Without memory there are
 * none. */
static void xvg_canvas_path_spans(xvg_canvas_t *canvas, const xvg_stroke_data_t *stroke,
                                  xvg_fill_rule_t winding)
{
    if (!xvg_rasterize(&canvas->fill_spans, canvas->path, &canvas->state->matrix, NULL, stroke,
                       winding))
        canvas->failed = true;
}

bool xvg_canvas_fill_contains(xvg_canvas_t *canvas, float x, float y)
{
    xvg_canvas_path_spans(canvas, NULL, canvas->state->winding);
    return xvg_span_buffer_contains(&canvas->fill_spans, x, y);
}

bool xvg_canvas_stroke_contains(xvg_canvas_t *canvas, float x, float y)
{
    xvg_canvas_path_spans(canvas, NULL, canvas->state->winding);
    return xvg_span_buffer_contains(&canvas->fill_spans, x, y);
}

bool xvg_canvas_clip_contains(xvg_canvas_t *canvas, float x, float y)
{
    if (canvas->state->clipping) {
        return xvg_span_buffer_contains(&canvas->state->clip_spans, x, y);
    }

    float l = canvas->clip_rect.x;
    float t = canvas->clip_rect.y;
    float r = canvas->clip_rect.x + canvas->clip_rect.w;
    float b = canvas->clip_rect.y + canvas->clip_rect.h;

    return x >= l && x <= r && y >= t && y <= b;
}

void xvg_canvas_fill_extents(xvg_canvas_t *canvas, xvg_rect_t *extents)
{
    xvg_canvas_path_spans(canvas, NULL, canvas->state->winding);
    xvg_span_buffer_extents(&canvas->fill_spans, extents);
}

void xvg_canvas_stroke_extents(xvg_canvas_t *canvas, xvg_rect_t *extents)
{
    xvg_canvas_path_spans(canvas, &canvas->state->stroke, XVG_FILL_RULE_NON_ZERO);
    xvg_span_buffer_extents(&canvas->fill_spans, extents);
}

void xvg_canvas_clip_extents(xvg_canvas_t *canvas, xvg_rect_t *extents)
{
    if (canvas->state->clipping) {
        xvg_span_buffer_extents(&canvas->state->clip_spans, extents);
    } else {
        extents->x = canvas->clip_rect.x;
        extents->y = canvas->clip_rect.y;
        extents->w = canvas->clip_rect.w;
        extents->h = canvas->clip_rect.h;
    }
}

void xvg_canvas_fill(xvg_canvas_t *canvas)
{
    xvg_canvas_fill_preserve(canvas);
    xvg_canvas_new_path(canvas);
}

void xvg_canvas_stroke(xvg_canvas_t *canvas)
{
    xvg_canvas_stroke_preserve(canvas);
    xvg_canvas_new_path(canvas);
}

void xvg_canvas_clip(xvg_canvas_t *canvas)
{
    xvg_canvas_clip_preserve(canvas);
    xvg_canvas_new_path(canvas);
}

void xvg_canvas_paint(xvg_canvas_t *canvas)
{
    if (!xvg_canvas_check(canvas))
        return;

    if (canvas->surface->type != XVG_SURFACE_IMAGE) {
        if (canvas->surface->type == XVG_SURFACE_SVG)
            xvg_svg_paint(canvas);
        return;
    }

    if (canvas->state->clipping) {
        xvg_blend(canvas, &canvas->state->clip_spans);
    } else if (xvg_span_buffer_init_rect(&canvas->clip_spans, 0, 0, canvas->surface->width,
                                         canvas->surface->height)) {
        xvg_blend(canvas, &canvas->clip_spans);
    } else {
        canvas->failed = true;
    }
}

/* Leave the pixels that are, about, half covered or more, and completely */
static void xvg_spans_without_antialias(xvg_span_buffer_t *span_buffer)
{
    int num = 0;
    for (int i = 0; i < span_buffer->spans.size; i++) {
        if (span_buffer->spans.data[i].coverage < 120)
            continue;
        span_buffer->spans.data[num] = span_buffer->spans.data[i];
        span_buffer->spans.data[num++].coverage = 255;
    }
    span_buffer->spans.size = num;
}

/* Draws the path in an image: its stroke, or filled if it is NULL */
static void xvg_canvas_draw_path(xvg_canvas_t *canvas, const xvg_stroke_data_t *stroke,
                                 xvg_fill_rule_t winding)
{
    const xvg_span_buffer_t *spans = &canvas->fill_spans;
    if (!xvg_rasterize(&canvas->fill_spans, canvas->path, &canvas->state->matrix,
                       &canvas->clip_rect, stroke, winding)) {
        canvas->failed = true;
        return;
    }

    if (!canvas->state->antialias)
        xvg_spans_without_antialias(&canvas->fill_spans);
    if (canvas->state->clipping) {
        if (!xvg_span_buffer_intersect(&canvas->clip_spans, &canvas->fill_spans,
                                       &canvas->state->clip_spans)) {
            canvas->failed = true;
            return;
        }
        spans = &canvas->clip_spans;
    }
    xvg_blend(canvas, spans);
}

void xvg_canvas_fill_preserve(xvg_canvas_t *canvas)
{
    if (!xvg_canvas_check(canvas))
        return;

    switch(canvas->surface->type) {
    case XVG_SURFACE_IMAGE:
        xvg_canvas_draw_path(canvas, NULL, canvas->state->winding);
        break;
    case XVG_SURFACE_SVG:
        xvg_svg_fill(canvas);
        break;
    case XVG_SURFACE_PDF:
        break;
    case XVG_SURFACE_PS:
        break;
    }
}

void xvg_canvas_stroke_preserve(xvg_canvas_t *canvas)
{
    if (!xvg_canvas_check(canvas))
        return;

    xvg_stroke_data_t stroke = canvas->state->stroke;
    if (!canvas->state->antialias) {
        /* a thinner line could cover no pixel */
        const xvg_matrix_t *matrix = &canvas->state->matrix;
        float scale = sqrtf(fabsf(matrix->a * matrix->d - matrix->b * matrix->c));
        if ((scale > 0.f) && (stroke.style.width * scale < 1.f))
            stroke.style.width = 1.f / scale;
    }

    switch(canvas->surface->type) {
    case XVG_SURFACE_IMAGE:
        xvg_canvas_draw_path(canvas, &stroke, XVG_FILL_RULE_NON_ZERO);
        break;
    case XVG_SURFACE_SVG:
        xvg_svg_stroke(canvas);
        break;
    case XVG_SURFACE_PDF:
        break;
    case XVG_SURFACE_PS:
        break;
    }
}

void xvg_canvas_clip_preserve(xvg_canvas_t *canvas)
{
    if (!xvg_canvas_check(canvas))
        return;

    /* The clip of a vector surface must be recorded before the state is updated. */
    if (canvas->surface->type == XVG_SURFACE_SVG)
        xvg_svg_clip(canvas);

    /* The spans are kept for all the surfaces, they answer the clip queries. */
    bool clipped;
    if (canvas->state->clipping) {
        clipped = xvg_rasterize(&canvas->fill_spans, canvas->path, &canvas->state->matrix,
                                &canvas->clip_rect, NULL, canvas->state->winding) &&
                  xvg_span_buffer_intersect(&canvas->clip_spans, &canvas->fill_spans,
                                            &canvas->state->clip_spans) &&
                  xvg_span_buffer_copy(&canvas->state->clip_spans, &canvas->clip_spans);
    } else {
        clipped = xvg_rasterize(&canvas->state->clip_spans, canvas->path, &canvas->state->matrix,
                                &canvas->clip_rect, NULL, canvas->state->winding);
        canvas->state->clipping = true;
    }
    if (!clipped)
        canvas->failed = true;
}

void xvg_canvas_fill_rect(xvg_canvas_t *canvas, float x, float y, float w, float h)
{
    xvg_canvas_new_path(canvas);
    xvg_canvas_rect(canvas, x, y, w, h);
    xvg_canvas_fill(canvas);
}

void xvg_canvas_fill_path(xvg_canvas_t *canvas, const xvg_path_t *path)
{
    xvg_canvas_new_path(canvas);
    xvg_canvas_add_path(canvas, path);
    xvg_canvas_fill(canvas);
}

void xvg_canvas_stroke_rect(xvg_canvas_t *canvas, float x, float y, float w, float h)
{
    xvg_canvas_new_path(canvas);
    xvg_canvas_rect(canvas, x, y, w, h);
    xvg_canvas_stroke(canvas);
}

void xvg_canvas_stroke_path(xvg_canvas_t *canvas, const xvg_path_t *path)
{
    xvg_canvas_new_path(canvas);
    xvg_canvas_add_path(canvas, path);
    xvg_canvas_stroke(canvas);
}

void xvg_canvas_clip_rect(xvg_canvas_t *canvas, float x, float y, float w, float h)
{
    xvg_canvas_new_path(canvas);
    xvg_canvas_rect(canvas, x, y, w, h);
    xvg_canvas_clip(canvas);
}

void xvg_canvas_clip_path(xvg_canvas_t *canvas, const xvg_path_t *path)
{
    xvg_canvas_new_path(canvas);
    xvg_canvas_add_path(canvas, path);
    xvg_canvas_clip(canvas);
}

float xvg_canvas_add_glyph(xvg_canvas_t *canvas, xvg_codepoint_t codepoint, float x, float y)
{
    xvg_state_t *state = canvas->state;
    if (state->font_face && state->font_size > 0.f)
        return xvg_font_face_get_glyph_path(state->font_face, state->font_size, x, y, codepoint,
                                            canvas->path);
    return 0.f;
}

float xvg_canvas_add_text(xvg_canvas_t *canvas, const void *text, int length,
                          xvg_text_encoding_t encoding, float x, float y)
{
    xvg_state_t *state = canvas->state;
    if (state->font_face == NULL || state->font_size <= 0.f)
        return 0.f;
    xvg_text_iterator_t it;
    xvg_text_iterator_init(&it, text, length, encoding);
    float advance_width = 0.f;
    float tracking_width = state->font_tracking * state->font_size / 1000.0f;
    while (xvg_text_iterator_has_next(&it)) {
        xvg_codepoint_t codepoint = xvg_text_iterator_next(&it);
        float char_width = xvg_font_face_get_glyph_path(state->font_face, state->font_size,
                                                        x + advance_width, y, codepoint,
                                                        canvas->path);
        advance_width += (char_width * state->font_width_scaling) + tracking_width;
    }

    return advance_width;
}

/*
 * On the surfaces that can reference fonts the text is kept as text,
 * instead of being converted to the outlines of the glyphs.
 */
static bool xvg_canvas_draw_text(xvg_canvas_t *canvas, const void *text, int length,
                                 xvg_text_encoding_t encoding, float x, float y, bool stroke,
                                 float *advance_width)
{
    xvg_state_t *state = canvas->state;
    if (canvas->surface->type != XVG_SURFACE_SVG)
        return false;
    if (state->font_face == NULL || state->font_size <= 0.f)
        return false;

    *advance_width = xvg_font_face_tracking_text_extents(state->font_face, state->font_size,
                                                         text, length, encoding,
                                                         state->font_tracking,
                                                         state->font_width_scaling, NULL);
    if (xvg_canvas_check(canvas) &&
        !xvg_svg_text(canvas, text, length, encoding, x, y, stroke, *advance_width))
        return false;

    xvg_canvas_new_path(canvas);
    return true;
}

float xvg_canvas_fill_text(xvg_canvas_t *canvas, const void *text, int length,
                           xvg_text_encoding_t encoding, float x, float y)
{
    float text_width = 0.f;
    if (xvg_canvas_draw_text(canvas, text, length, encoding, x, y, false, &text_width))
        return text_width;

    xvg_canvas_new_path(canvas);
    float advance_width = xvg_canvas_add_text(canvas, text, length, encoding, x, y);
    xvg_canvas_fill(canvas);
    return advance_width;
}

float xvg_canvas_stroke_text(xvg_canvas_t *canvas, const void *text, int length,
                             xvg_text_encoding_t encoding, float x, float y)
{
    float text_width = 0.f;
    if (xvg_canvas_draw_text(canvas, text, length, encoding, x, y, true, &text_width))
        return text_width;

    xvg_canvas_new_path(canvas);
    float advance_width = xvg_canvas_add_text(canvas, text, length, encoding, x, y);
    xvg_canvas_stroke(canvas);
    return advance_width;
}

float xvg_canvas_clip_text(xvg_canvas_t *canvas, const void *text, int length,
                           xvg_text_encoding_t encoding, float x, float y)
{
    xvg_canvas_new_path(canvas);
    float advance_width = xvg_canvas_add_text(canvas, text, length, encoding, x, y);
    xvg_canvas_clip(canvas);
    return advance_width;
}

void xvg_canvas_font_metrics(const xvg_canvas_t *canvas, float *ascent, float *descent,
                             float *line_gap, xvg_rect_t *extents)
{
    xvg_state_t *state = canvas->state;
    if (state->font_face && state->font_size > 0.f) {
        xvg_font_face_get_metrics(state->font_face, state->font_size, ascent, descent, line_gap,
                                  extents);
        return;
    }

    if (ascent)
        *ascent = 0.f;
    if (descent)
        *descent = 0.f;
    if (line_gap)
        *line_gap = 0.f;
    if (extents) {
        extents->x = 0.f;
        extents->y = 0.f;
        extents->w = 0.f;
        extents->h = 0.f;
    }
}

void xvg_canvas_glyph_metrics(xvg_canvas_t *canvas, xvg_codepoint_t codepoint,
                              float *advance_width, float *left_side_bearing, xvg_rect_t *extents)
{
    xvg_state_t *state = canvas->state;
    if (state->font_face && state->font_size > 0.f) {
        xvg_font_face_get_glyph_metrics(state->font_face, state->font_size, codepoint,
                                        advance_width, left_side_bearing, extents);
        return;
    }

    if (advance_width)
        *advance_width = 0.f;
    if (left_side_bearing)
        *left_side_bearing = 0.f;
    if (extents) {
        extents->x = 0.f;
        extents->y = 0.f;
        extents->w = 0.f;
        extents->h = 0.f;
    }
}

float xvg_canvas_text_extents(xvg_canvas_t *canvas, const void *text, int length,
                              xvg_text_encoding_t encoding, xvg_rect_t *extents)
{
    xvg_state_t *state = canvas->state;
    if (state->font_face && state->font_size > 0.f) {
        return xvg_font_face_tracking_text_extents(state->font_face, state->font_size, text,
                                                   length, encoding, state->font_tracking,
                                                   state->font_width_scaling, extents);
    }

    if (extents) {
        extents->x = 0.f;
        extents->y = 0.f;
        extents->w = 0.f;
        extents->h = 0.f;
    }

    return 0.f;
}
