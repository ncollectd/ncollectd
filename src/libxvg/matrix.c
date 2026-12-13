// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (c) 2020-2025 Samuel Ugochukwu
// SPDX-FileContributor: Samuel Ugochukwu <sammycageagle@gmail.com>

#include "xvg.h"
#include "utils.h"

void xvg_matrix_init(xvg_matrix_t *matrix, float a, float b, float c, float d, float e, float f)
{
    matrix->a = a; matrix->b = b;
    matrix->c = c; matrix->d = d;
    matrix->e = e; matrix->f = f;
}

void xvg_matrix_init_identity(xvg_matrix_t *matrix)
{
    xvg_matrix_init(matrix, 1, 0, 0, 1, 0, 0);
}

void xvg_matrix_init_translate(xvg_matrix_t *matrix, float tx, float ty)
{
    xvg_matrix_init(matrix, 1, 0, 0, 1, tx, ty);
}

void xvg_matrix_init_scale(xvg_matrix_t *matrix, float sx, float sy)
{
    xvg_matrix_init(matrix, sx, 0, 0, sy, 0, 0);
}

void xvg_matrix_init_rotate(xvg_matrix_t *matrix, float angle)
{
    float c = cosf(angle);
    float s = sinf(angle);
    xvg_matrix_init(matrix, c, s, -s, c, 0, 0);
}

void xvg_matrix_init_shear(xvg_matrix_t *matrix, float shx, float shy)
{
    xvg_matrix_init(matrix, 1, tanf(shy), tanf(shx), 1, 0, 0);
}

void xvg_matrix_translate(xvg_matrix_t *matrix, float tx, float ty)
{
    xvg_matrix_t m;
    xvg_matrix_init_translate(&m, tx, ty);
    xvg_matrix_multiply(matrix, &m, matrix);
}

void xvg_matrix_scale(xvg_matrix_t *matrix, float sx, float sy)
{
    xvg_matrix_t m;
    xvg_matrix_init_scale(&m, sx, sy);
    xvg_matrix_multiply(matrix, &m, matrix);
}

void xvg_matrix_rotate(xvg_matrix_t *matrix, float angle)
{
    xvg_matrix_t m;
    xvg_matrix_init_rotate(&m, angle);
    xvg_matrix_multiply(matrix, &m, matrix);
}

void xvg_matrix_shear(xvg_matrix_t *matrix, float shx, float shy)
{
    xvg_matrix_t m;
    xvg_matrix_init_shear(&m, shx, shy);
    xvg_matrix_multiply(matrix, &m, matrix);
}

void xvg_matrix_multiply(xvg_matrix_t *matrix, const xvg_matrix_t *left, const xvg_matrix_t *right)
{
    float a = left->a * right->a + left->b * right->c;
    float b = left->a * right->b + left->b * right->d;
    float c = left->c * right->a + left->d * right->c;
    float d = left->c * right->b + left->d * right->d;
    float e = left->e * right->a + left->f * right->c + right->e;
    float f = left->e * right->b + left->f * right->d + right->f;
    xvg_matrix_init(matrix, a, b, c, d, e, f);
}

bool xvg_matrix_invert(const xvg_matrix_t *matrix, xvg_matrix_t *inverse)
{
    float det = (matrix->a * matrix->d - matrix->b * matrix->c);
    if (det == 0.f)
        return false;
    if (inverse) {
        float inv_det = 1.f / det;
        float a = matrix->a * inv_det;
        float b = matrix->b * inv_det;
        float c = matrix->c * inv_det;
        float d = matrix->d * inv_det;
        float e = (matrix->c * matrix->f - matrix->d * matrix->e) * inv_det;
        float f = (matrix->b * matrix->e - matrix->a * matrix->f) * inv_det;
        xvg_matrix_init(inverse, d, -b, -c, a, e, f);
    }

    return true;
}

void xvg_matrix_map(const xvg_matrix_t *matrix, float x, float y, float *xx, float *yy)
{
    *xx = x * matrix->a + y * matrix->c + matrix->e;
    *yy = x * matrix->b + y * matrix->d + matrix->f;
}

void xvg_matrix_map_point(const xvg_matrix_t *matrix, const xvg_point_t *src, xvg_point_t *dst)
{
    xvg_matrix_map(matrix, src->x, src->y, &dst->x, &dst->y);
}

void xvg_matrix_map_points(const xvg_matrix_t *matrix, const xvg_point_t *src, xvg_point_t *dst,
                           int count)
{
    for (int i = 0; i < count; ++i) {
        xvg_matrix_map_point(matrix, &src[i], &dst[i]);
    }
}

void xvg_matrix_map_rect(const xvg_matrix_t *matrix, const xvg_rect_t *src, xvg_rect_t *dst)
{
    xvg_point_t p[4];
    p[0].x = src->x;
    p[0].y = src->y;
    p[1].x = src->x + src->w;
    p[1].y = src->y;
    p[2].x = src->x + src->w;
    p[2].y = src->y + src->h;
    p[3].x = src->x;
    p[3].y = src->y + src->h;
    xvg_matrix_map_points(matrix, p, p, 4);

    float l = p[0].x;
    float t = p[0].y;
    float r = p[0].x;
    float b = p[0].y;

    for (int i = 1; i < 4; i++) {
        if (p[i].x < l) l = p[i].x;
        if (p[i].x > r) r = p[i].x;
        if (p[i].y < t) t = p[i].y;
        if (p[i].y > b) b = p[i].y;
    }

    dst->x = l;
    dst->y = t;
    dst->w = r - l;
    dst->h = b - t;
}

static int parse_matrix_parameters(const char **begin, const char *end, float values[6],
                                   int required, int optional)
{
    if (!xvg_skip_ws_and_delim(begin, end, '('))
        return 0;
    int count = 0;
    int max_count = required + optional;
    bool has_trailing_comma = false;
    for (; count < max_count; ++count) {
        if (!xvg_parse_number(begin, end, values + count))
            break;
        xvg_skip_ws_or_comma(begin, end, &has_trailing_comma);
    }

    if (!has_trailing_comma && (count == required || count == max_count)
        && xvg_skip_delim(begin, end, ')')) {
        return count;
    }

    return 0;
}

bool xvg_matrix_parse(xvg_matrix_t *matrix, const char *data, int length)
{
    float values[6];
    xvg_matrix_init_identity(matrix);
    if (length == -1)
        length = strlen(data);
    const char *it = data;
    const char *end = it + length;
    bool has_trailing_comma = false;
    xvg_skip_ws(&it, end);
    while (it < end) {
        if (xvg_skip_string(&it, end, "matrix")) {
            int count = parse_matrix_parameters(&it, end, values, 6, 0);
            if (count == 0)
                return false;
            xvg_matrix_t m = { values[0], values[1], values[2], values[3], values[4], values[5] };
            xvg_matrix_multiply(matrix, &m, matrix);
        } else if (xvg_skip_string(&it, end, "translate")) {
            int count = parse_matrix_parameters(&it, end, values, 1, 1);
            if (count == 0)
                return false;
            if (count == 1) {
                xvg_matrix_translate(matrix, values[0], 0);
            } else {
                xvg_matrix_translate(matrix, values[0], values[1]);
            }
        } else if (xvg_skip_string(&it, end, "scale")) {
            int count = parse_matrix_parameters(&it, end, values, 1, 1);
            if (count == 0)
                return false;
            if (count == 1) {
                xvg_matrix_scale(matrix, values[0], values[0]);
            } else {
                xvg_matrix_scale(matrix, values[0], values[1]);
            }
        } else if (xvg_skip_string(&it, end, "rotate")) {
            int count = parse_matrix_parameters(&it, end, values, 1, 2);
            if (count == 0)
                return false;
            if (count == 3)
                xvg_matrix_translate(matrix, values[1], values[2]);
            xvg_matrix_rotate(matrix, XVG_DEG2RAD(values[0]));
            if (count == 3) {
                xvg_matrix_translate(matrix, -values[1], -values[2]);
            }
        } else if (xvg_skip_string(&it, end, "skewX")) {
            int count = parse_matrix_parameters(&it, end, values, 1, 0);
            if (count == 0)
                return false;
            xvg_matrix_shear(matrix, XVG_DEG2RAD(values[0]), 0);
        } else if (xvg_skip_string(&it, end, "skewY")) {
            int count = parse_matrix_parameters(&it, end, values, 1, 0);
            if (count == 0)
                return false;
            xvg_matrix_shear(matrix, 0, XVG_DEG2RAD(values[0]));
        } else {
            return false;
        }

        xvg_skip_ws_or_comma(&it, end, &has_trailing_comma);
    }

    return !has_trailing_comma;
}
