// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (c) 2020-2025 Samuel Ugochukwu
// SPDX-FileContributor: Samuel Ugochukwu <sammycageagle@gmail.com>

#include "private.h"
#include "utils.h"

#include "ft-raster.h"
#include "ft-stroker.h"

#include <limits.h>

void xvg_span_buffer_init(xvg_span_buffer_t *span_buffer)
{
    xvg_array_init(span_buffer->spans);
    xvg_span_buffer_reset(span_buffer);
}

bool xvg_span_buffer_init_rect(xvg_span_buffer_t *span_buffer, int x, int y, int width, int height)
{
    xvg_span_buffer_reset(span_buffer);
    if (!xvg_array_ensure(span_buffer->spans, height))
        return false;
    xvg_span_t *spans = span_buffer->spans.data;
    for (int i = 0; i < height; i++) {
        spans[i].x = x;
        spans[i].y = y + i;
        spans[i].len = width;
        spans[i].coverage = 255;
    }

    span_buffer->x = x;
    span_buffer->y = y;
    span_buffer->w = width;
    span_buffer->h = height;
    span_buffer->spans.size = height;
    return true;
}

void xvg_span_buffer_reset(xvg_span_buffer_t *span_buffer)
{
    xvg_array_clear(span_buffer->spans);
    span_buffer->x = 0;
    span_buffer->y = 0;
    span_buffer->w = -1;
    span_buffer->h = -1;
}

void xvg_span_buffer_destroy(xvg_span_buffer_t *span_buffer)
{
    xvg_array_destroy(span_buffer->spans);
}

bool xvg_span_buffer_copy(xvg_span_buffer_t *span_buffer, const xvg_span_buffer_t *source)
{
    xvg_span_buffer_reset(span_buffer);
    if (!xvg_array_append(span_buffer->spans, source->spans))
        return false;
    span_buffer->x = source->x;
    span_buffer->y = source->y;
    span_buffer->w = source->w;
    span_buffer->h = source->h;
    return true;
}

bool xvg_span_buffer_contains(const xvg_span_buffer_t *span_buffer, float x, float y)
{
    const int ix = (int)floorf(x);
    const int iy = (int)floorf(y);

    for (int i = 0; i < span_buffer->spans.size; i++) {
        xvg_span_t *span = &span_buffer->spans.data[i];
        if (span->y != iy)
            continue;
        if (ix >= span->x && ix < (span->x + span->len)) {
            return true;
        }
    }

    return false;
}

static void xvg_span_buffer_update_extents(xvg_span_buffer_t *span_buffer)
{
    if (span_buffer->w != -1 && span_buffer->h != -1)
        return;
    if (span_buffer->spans.size == 0) {
        span_buffer->x = 0;
        span_buffer->y = 0;
        span_buffer->w = 0;
        span_buffer->h = 0;
        return;
    }

    xvg_span_t *spans = span_buffer->spans.data;
    int x1 = INT_MAX;
    int y1 = spans[0].y;
    int x2 = 0;
    int y2 = spans[span_buffer->spans.size - 1].y;
    for (int i = 0; i < span_buffer->spans.size; i++) {
        if (spans[i].x < x1) x1 = spans[i].x;
        if (spans[i].x + spans[i].len > x2) x2 = spans[i].x + spans[i].len;
    }

    span_buffer->x = x1;
    span_buffer->y = y1;
    span_buffer->w = x2 - x1;
    span_buffer->h = y2 - y1 + 1;
}

void xvg_span_buffer_extents(xvg_span_buffer_t *span_buffer, xvg_rect_t *extents)
{
    xvg_span_buffer_update_extents(span_buffer);
    extents->x = span_buffer->x;
    extents->y = span_buffer->y;
    extents->w = span_buffer->w;
    extents->h = span_buffer->h;
}

bool xvg_span_buffer_intersect(xvg_span_buffer_t *span_buffer, const xvg_span_buffer_t *a,
                                                               const xvg_span_buffer_t *b)
{
    xvg_span_buffer_reset(span_buffer);
    if (!xvg_array_ensure(span_buffer->spans, xvg_max(a->spans.size, b->spans.size)))
        return false;

    xvg_span_t *a_spans = a->spans.data;
    xvg_span_t *a_end = a_spans + a->spans.size;

    xvg_span_t *b_spans = b->spans.data;
    xvg_span_t *b_end = b_spans + b->spans.size;
    while (a_spans < a_end && b_spans < b_end) {
        if (b_spans->y > a_spans->y) {
            ++a_spans;
            continue;
        }

        if (a_spans->y != b_spans->y) {
            ++b_spans;
            continue;
        }

        int ax1 = a_spans->x;
        int ax2 = ax1 + a_spans->len;
        int bx1 = b_spans->x;
        int bx2 = bx1 + b_spans->len;
        if (bx1 < ax1 && bx2 < ax1) {
            ++b_spans;
            continue;
        }

        if (ax1 < bx1 && ax2 < bx1) {
            ++a_spans;
            continue;
        }

        int x = xvg_max(ax1, bx1);
        int len = xvg_min(ax2, bx2) - x;
        if (len) {
            if (!xvg_array_ensure(span_buffer->spans, 1)) {
                xvg_span_buffer_reset(span_buffer);
                return false;
            }
            xvg_span_t *span = span_buffer->spans.data + span_buffer->spans.size;
            span->x = x;
            span->len = len;
            span->y = a_spans->y;
            span->coverage = (a_spans->coverage * b_spans->coverage) / 255;
            span_buffer->spans.size += 1;
        }

        if (ax2 < bx2) {
            ++a_spans;
        } else {
            ++b_spans;
        }
    }

    return true;
}

#define ALIGN_SIZE(size) (((size) + 7ul) & ~7ul)
static XVG_FT_Outline *ft_outline_create(int points, int contours)
{
    size_t points_size = ALIGN_SIZE((points + contours) * sizeof(XVG_FT_Vector));
    size_t tags_size = ALIGN_SIZE((points + contours) * sizeof(char));
    size_t contours_size = ALIGN_SIZE(contours * sizeof(int));
    size_t contours_flag_size = ALIGN_SIZE(contours * sizeof(char));
    XVG_FT_Outline *outline = malloc(points_size + tags_size + contours_size +
                                     contours_flag_size + sizeof(XVG_FT_Outline));
    if (outline == NULL)
        return NULL;

    XVG_FT_Byte *outline_data = (XVG_FT_Byte*)(outline + 1);
    outline->points = (XVG_FT_Vector*)(outline_data);
    outline->tags = (char*)(outline_data + points_size);
    outline->contours = (int*)(outline_data + points_size + tags_size);
    outline->contours_flag = (char*)(outline_data + points_size + tags_size + contours_size);
    outline->n_points = 0;
    outline->n_contours = 0;
    outline->flags = 0x0;
    return outline;
}

static void ft_outline_destroy(XVG_FT_Outline *outline)
{
    free(outline);
}

#define FT_COORD(x) (XVG_FT_Pos)(roundf(x * 64))
static void ft_outline_move_to(XVG_FT_Outline *ft, float x, float y)
{
    ft->points[ft->n_points].x = FT_COORD(x);
    ft->points[ft->n_points].y = FT_COORD(y);
    ft->tags[ft->n_points] = XVG_FT_CURVE_TAG_ON;
    if (ft->n_points) {
        ft->contours[ft->n_contours] = ft->n_points - 1;
        ft->n_contours++;
    }

    ft->contours_flag[ft->n_contours] = 1;
    ft->n_points++;
}

static void ft_outline_line_to(XVG_FT_Outline *ft, float x, float y)
{
    ft->points[ft->n_points].x = FT_COORD(x);
    ft->points[ft->n_points].y = FT_COORD(y);
    ft->tags[ft->n_points] = XVG_FT_CURVE_TAG_ON;
    ft->n_points++;
}

static void ft_outline_cubic_to(XVG_FT_Outline *ft, float x1, float y1, float x2, float y2, float x3, float y3)
{
    ft->points[ft->n_points].x = FT_COORD(x1);
    ft->points[ft->n_points].y = FT_COORD(y1);
    ft->tags[ft->n_points] = XVG_FT_CURVE_TAG_CUBIC;
    ft->n_points++;

    ft->points[ft->n_points].x = FT_COORD(x2);
    ft->points[ft->n_points].y = FT_COORD(y2);
    ft->tags[ft->n_points] = XVG_FT_CURVE_TAG_CUBIC;
    ft->n_points++;

    ft->points[ft->n_points].x = FT_COORD(x3);
    ft->points[ft->n_points].y = FT_COORD(y3);
    ft->tags[ft->n_points] = XVG_FT_CURVE_TAG_ON;
    ft->n_points++;
}

static void ft_outline_close(XVG_FT_Outline *ft)
{
    ft->contours_flag[ft->n_contours] = 0;
    int index = ft->n_contours ? ft->contours[ft->n_contours - 1] + 1 : 0;
    if (index == ft->n_points)
        return;
    ft->points[ft->n_points].x = ft->points[index].x;
    ft->points[ft->n_points].y = ft->points[index].y;
    ft->tags[ft->n_points] = XVG_FT_CURVE_TAG_ON;
    ft->n_points++;
}

static void ft_outline_end(XVG_FT_Outline *ft)
{
    if (ft->n_points) {
        ft->contours[ft->n_contours] = ft->n_points - 1;
        ft->n_contours++;
    }
}

/* The outlines are NULL if there is no memory for them */
static XVG_FT_Outline *ft_outline_convert_stroke(const xvg_path_t *path, const xvg_matrix_t *matrix,
                                                 const xvg_stroke_data_t *stroke_data);

static XVG_FT_Outline *ft_outline_convert(const xvg_path_t *path, const xvg_matrix_t *matrix,
                                          const xvg_stroke_data_t *stroke_data)
{
    if (stroke_data)
        return ft_outline_convert_stroke(path, matrix, stroke_data);

    xvg_path_iterator_t it;
    xvg_path_iterator_init(&it, path);

    xvg_point_t points[3];
    XVG_FT_Outline *outline = ft_outline_create(path->num_points, path->num_contours);
    if (outline == NULL)
        return NULL;
    while (xvg_path_iterator_has_next(&it)) {
        switch(xvg_path_iterator_next(&it, points)) {
        case XVG_PATH_COMMAND_MOVE_TO:
            xvg_matrix_map_points(matrix, points, points, 1);
            ft_outline_move_to(outline, points[0].x, points[0].y);
            break;
        case XVG_PATH_COMMAND_LINE_TO:
            xvg_matrix_map_points(matrix, points, points, 1);
            ft_outline_line_to(outline, points[0].x, points[0].y);
            break;
        case XVG_PATH_COMMAND_CUBIC_TO:
            xvg_matrix_map_points(matrix, points, points, 3);
            ft_outline_cubic_to(outline, points[0].x, points[0].y, points[1].x, points[1].y,
                                         points[2].x, points[2].y);
            break;
        case XVG_PATH_COMMAND_CLOSE:
            ft_outline_close(outline);
            break;
        }
    }

    ft_outline_end(outline);
    return outline;
}

static XVG_FT_Outline *ft_outline_convert_dash(const xvg_path_t *path, const xvg_matrix_t *matrix,
                                               const xvg_stroke_dash_t *stroke_dash)
{
    if (stroke_dash->array.size == 0)
        return ft_outline_convert(path, matrix, NULL);
    xvg_path_t *dashed = xvg_path_clone_dashed(path, stroke_dash->offset, stroke_dash->array.data,
                                                     stroke_dash->array.size);
    if (dashed == NULL)
        return NULL;
    XVG_FT_Outline *outline = ft_outline_convert(dashed, matrix, NULL);
    xvg_path_destroy(dashed);
    return outline;
}

static XVG_FT_Outline *ft_outline_convert_stroke(const xvg_path_t *path, const xvg_matrix_t *matrix,
                                                 const xvg_stroke_data_t *stroke_data)
{
    double scale_x = sqrt(matrix->a * matrix->a + matrix->b * matrix->b);
    double scale_y = sqrt(matrix->c * matrix->c + matrix->d * matrix->d);

    double scale = hypot(scale_x, scale_y) / XVG_SQRT2;
    double width = stroke_data->style.width * scale;

    XVG_FT_Fixed ftWidth = (XVG_FT_Fixed)(width * 0.5 * (1 << 6));
    XVG_FT_Fixed ftMiterLimit = (XVG_FT_Fixed)(stroke_data->style.miter_limit * (1 << 16));

    XVG_FT_Stroker_LineCap ftCap;
    switch(stroke_data->style.cap) {
    case XVG_LINE_CAP_SQUARE:
        ftCap = XVG_FT_STROKER_LINECAP_SQUARE;
        break;
    case XVG_LINE_CAP_ROUND:
        ftCap = XVG_FT_STROKER_LINECAP_ROUND;
        break;
    default:
        ftCap = XVG_FT_STROKER_LINECAP_BUTT;
        break;
    }

    XVG_FT_Stroker_LineJoin ftJoin;
    switch(stroke_data->style.join) {
    case XVG_LINE_JOIN_BEVEL:
        ftJoin = XVG_FT_STROKER_LINEJOIN_BEVEL;
        break;
    case XVG_LINE_JOIN_ROUND:
        ftJoin = XVG_FT_STROKER_LINEJOIN_ROUND;
        break;
    default:
        ftJoin = XVG_FT_STROKER_LINEJOIN_MITER_FIXED;
        break;
    }

    XVG_FT_Stroker stroker;
    if (XVG_FT_Stroker_New(&stroker) != 0)
        return NULL;
    XVG_FT_Stroker_Set(stroker, ftWidth, ftCap, ftJoin, ftMiterLimit);

    XVG_FT_Outline *stroke_outline = NULL;
    XVG_FT_Outline *outline = ft_outline_convert_dash(path, matrix, &stroke_data->dash);
    /* the other errors are of a wrong outline: what the stroker has of it is drawn */
    if ((outline != NULL) &&
        (XVG_FT_Stroker_ParseOutline(stroker, outline) != XVG_FT_ERR_OUT_OF_MEMORY)) {
        XVG_FT_UInt points;
        XVG_FT_UInt contours;
        XVG_FT_Stroker_GetCounts(stroker, &points, &contours);

        stroke_outline = ft_outline_create(points, contours);
        if (stroke_outline != NULL)
            XVG_FT_Stroker_Export(stroker, stroke_outline);
    }

    XVG_FT_Stroker_Done(stroker);
    ft_outline_destroy(outline);
    return stroke_outline;
}

typedef struct {
    xvg_span_buffer_t *span_buffer;
    bool failed;
} spans_generation_t;

static void spans_generation_callback(int count, const XVG_FT_Span *spans, void *user)
{
    spans_generation_t *generation = (spans_generation_t*)(user);
    if (!xvg_array_append_data(generation->span_buffer->spans, spans, count))
        generation->failed = true;
}

bool xvg_rasterize(xvg_span_buffer_t *span_buffer, const xvg_path_t *path,
                   const xvg_matrix_t *matrix, const xvg_rect_t *clip_rect,
                   const xvg_stroke_data_t *stroke_data, xvg_fill_rule_t winding)
{
    xvg_span_buffer_reset(span_buffer);
    XVG_FT_Outline *outline = ft_outline_convert(path, matrix, stroke_data);
    if (outline == NULL)
        return false;
    if (stroke_data) {
        outline->flags = XVG_FT_OUTLINE_NONE;
    } else {
        switch(winding) {
        case XVG_FILL_RULE_EVEN_ODD:
            outline->flags = XVG_FT_OUTLINE_EVEN_ODD_FILL;
            break;
        default:
            outline->flags = XVG_FT_OUTLINE_NONE;
            break;
        }
    }

    spans_generation_t generation = {.span_buffer = span_buffer, .failed = false};
    XVG_FT_Raster_Params params;
    params.flags = XVG_FT_RASTER_FLAG_DIRECT | XVG_FT_RASTER_FLAG_AA;
    params.gray_spans = spans_generation_callback;
    params.user = &generation;
    params.source = outline;
    if (clip_rect) {
        params.flags |= XVG_FT_RASTER_FLAG_CLIP;
        params.clip_box.xMin = (XVG_FT_Pos)clip_rect->x;
        params.clip_box.yMin = (XVG_FT_Pos)clip_rect->y;
        params.clip_box.xMax = (XVG_FT_Pos)(clip_rect->x + clip_rect->w);
        params.clip_box.yMax = (XVG_FT_Pos)(clip_rect->y + clip_rect->h);
    }

    if (XVG_FT_Raster_Render(&params) != 0)
        generation.failed = true;
    ft_outline_destroy(outline);
    if (generation.failed)
        xvg_span_buffer_reset(span_buffer);
    return !generation.failed;
}
