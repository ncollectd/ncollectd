// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright by Tobi Oetiker, 1997-2019
// SPDX-FileContributor: Tobi Oetiker

/* Lines and text over libxvg */

#include "libgraph/internal.h"

int graph_format_prefix(char *format)
{
    for (char *p = format; *p != '\0'; p++) {
        if (*p != '%')
            continue;
        p++;
        if (*p == '%')
            continue;
        if ((*p == 's') || (*p == 'S')) {
            int conversion = *p;
            *p = 's';
            return conversion;
        }
        if (*p == '\0')
            break;
    }
    return 0;
}

/* Number of characters of a text in UTF-8, that can have several bytes each */
size_t graph_utf8_chars(const char *str)
{
    size_t chars = 0;
    for (; *str != '\0'; str++) {
        if (((unsigned char) *str & 0xc0) != 0x80)
            chars++;
    }
    return chars;
}

/* Copy a text in UTF-8 with max characters at most: one that has more ends with an
 * ellipsis, that is in these characters. The cut is never inside a character. It
 * returns the number of characters of the copy. */
size_t graph_utf8_cut(char *dst, size_t size, const char *src, size_t max)
{
    static const char ellipsis[] = "...";
    /* the ones that fit in one or two characters */
    size_t dots = max < sizeof(ellipsis) - 1 ? max : sizeof(ellipsis) - 1;
    size_t total = graph_utf8_chars(src);
    size_t keep = total;
    bool cut = total > max;
    if (cut)
        keep = max - dots;

    /* the bytes of the characters that are kept, that have to be in the buffer */
    size_t tail = cut ? dots : 0;
    size_t len = 0;
    size_t chars = 0;
    while (src[len] != '\0') {
        size_t next = len + 1;
        while (((unsigned char) src[next] & 0xc0) == 0x80)
            next++;
        if ((chars == keep) || (next + tail + 1 > size))
            break;
        len = next;
        chars++;
    }

    if (size == 0)
        return 0;
    if (len + 1 > size)
        len = 0;
    memcpy(dst, src, len);
    dst[len] = '\0';
    if (cut && (len + tail + 1 <= size)) {
        memcpy(dst + len, ellipsis, tail);
        dst[len + tail] = '\0';
        chars += tail;
    }
    return chars;
}

/* The label of a row, that is its name and its unit, or "". The name has a number of
 * characters at most, and with the width of the labels set by hand the label has the ones
 * of that width: one that is longer ends with an ellipsis. It is NULL without memory. */
char *graph_row_label(const graph_image_t *im, const char *name, const char *unit)
{
    bool width_set = im->forceleftspace && (im->unitslength >= 0);
    size_t max = width_set ? (size_t)im->unitslength : GRAPH_ROW_NAME_MAX;
    char text[4 * GRAPH_LABELS_WIDTH_MAX + 1];  /* a character has 4 bytes at most */
    char label[sizeof(text) + GRAPH_UNIT_SIZE + 2];

    graph_utf8_cut(text, sizeof(text), name, max);
    ssnprintf(label, sizeof(label), "%s%s", text, unit);
    if (!width_set)
        return strdup(label);
    graph_utf8_cut(text, sizeof(text), label, max);
    return strdup(text);
}

void graph_line(xvg_canvas_t *canvas, float x0, float y0, float x1, float y1,
                double width, xvg_color_t *color)
{
    x0 = roundf(x0) + 0.5;
    y0 = roundf(y0) + 0.5;
    x1 = roundf(x1) + 0.5;
    y1 = roundf(y1) + 0.5;

    xvg_canvas_save(canvas);
    xvg_canvas_set_line_width(canvas, width);
    xvg_canvas_set_color(canvas, color);
    xvg_canvas_move_to(canvas, x0, y0);
    xvg_canvas_line_to(canvas, x1, y1);
    xvg_canvas_stroke(canvas);
    xvg_canvas_restore(canvas);
}

void graph_dashed_line(xvg_canvas_t *canvas, float x0, float y0, float x1, float y1,
                       float width, xvg_color_t *color, float *dashes, int ndashes,
                       float dashoffset)
{
    x0 = roundf(x0) + 0.5;
    y0 = roundf(y0) + 0.5;
    x1 = roundf(x1) + 0.5;
    y1 = roundf(y1) + 0.5;

    xvg_canvas_save(canvas);
    xvg_canvas_set_line_width(canvas, width);
    xvg_canvas_set_color(canvas, color);
    if (ndashes > 0)
        xvg_canvas_set_dash(canvas, dashoffset, dashes, ndashes);
    xvg_canvas_move_to(canvas, x0, y0);
    xvg_canvas_line_to(canvas, x1, y1);
    xvg_canvas_stroke(canvas);
    xvg_canvas_restore(canvas);
}

/* The first of the fonts that is in the cache, or NULL: without fonts the texts are not
 * drawn. It is also NULL if there is no memory to load it, and then errno is ENOMEM. */
static xvg_font_face_t *graph_font_face(xvg_font_face_cache_t *cache, char **font_family)
{
    errno = 0;
    if ((cache == NULL) || (font_family == NULL))
        return NULL;

    for (size_t i = 0; font_family[i] != NULL; i++) {
        xvg_font_face_t *font_face = xvg_font_face_cache_get(cache, font_family[i], false, false);
        if ((font_face != NULL) || (errno == ENOMEM))
            return font_face;
    }
    return NULL;
}

/* Load the fonts of the texts, before the first one is measured: later they are in the cache.
 * It returns -1 without memory, that is not as not having the font. */
int graph_fonts_load(const graph_image_t *im, xvg_font_face_cache_t *cache)
{
    for (int i = 0; i < TEXT_PROP_MAX; i++) {
        if ((graph_font_face(cache, im->text_prop[i].font) == NULL) && (errno == ENOMEM))
            return -1;
    }
    return 0;
}

float graph_text_width(xvg_font_face_cache_t *cache, char **font_family, float font_size,
                       const char *text)
{
    xvg_font_face_t *font_face = graph_font_face(cache, font_family);
    if (font_face == NULL)
        return 0;

    /* the advance, not the extents, that do not have the spaces at the end */
    return xvg_font_face_text_extents(font_face, font_size, text, -1,
                                      XVG_TEXT_ENCODING_UTF8, NULL);
}

void graph_text(const graph_image_t *im, xvg_canvas_t *canvas, float x, float y, xvg_color_t *color,
                char **font_family, float font_size, float angle,
                gfx_h_align_t h_align, gfx_v_align_t v_align, const char *text)
{
    float sx = 0;
    float sy = 0;

    xvg_font_face_t *font_face = graph_font_face(xvg_canvas_get_font_face_cache(canvas),
                                                 font_family);
    if (font_face == NULL)
        return;

    xvg_canvas_save(canvas);

    xvg_canvas_set_antialias(canvas, !im->font_mono &&
                                     (font_size > im->font_smoothing_threshold));
    xvg_canvas_set_font_size(canvas, font_size);
    xvg_canvas_set_font_face(canvas, font_face);
    xvg_canvas_set_color(canvas, color);

    float width = xvg_canvas_text_extents(canvas, text, -1, XVG_TEXT_ENCODING_UTF8, NULL);
    float ascent = 0;
    float descent = 0;
    xvg_canvas_font_metrics(canvas, &ascent, &descent, NULL, NULL);
    descent = fabsf(descent);


    sx = 0;
    switch (h_align) {
    case GRAPH_GFX_H_RIGHT: // 2
        sx -= width;
        break;
    case GRAPH_GFX_H_CENTER: // 3
        sx -= width / 2;
        break;
    case GRAPH_GFX_H_LEFT: // 1
        break;
    case GRAPH_GFX_H_NULL:
        break;
    }

    /* from y to the baseline of the text */
    sy = 0;
    switch (v_align) {
    case GRAPH_GFX_V_TOP: // 1
        sy += ascent;
        break;
    case GRAPH_GFX_V_CENTER: // 3
        sy += (ascent - descent) / 2;
        break;
    case GRAPH_GFX_V_BOTTOM: // 2
        sy -= descent;
        break;
    case GRAPH_GFX_V_NULL:
        break;
    }

    if (angle != 0) {
        /* around the point of the text */
        xvg_canvas_translate(canvas, roundf(x), roundf(y));
        xvg_canvas_rotate(canvas, XVG_DEG2RAD(-angle));
        x = 0;
        y = 0;
    }

    xvg_canvas_new_path(canvas);
    xvg_canvas_add_text(canvas, text, -1, XVG_TEXT_ENCODING_UTF8, roundf(x + sx) + 0.5,
                                                                  roundf(y + sy) + 0.5);
    xvg_canvas_fill(canvas);

    xvg_canvas_restore(canvas);
}
