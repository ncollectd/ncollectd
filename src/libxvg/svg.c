// SPDX-License-Identifier: GPL-2.0-only OR MIT

#include <stdarg.h>
#include <stdio.h>

#include "libutils/common.h"
#include "private.h"
#include "utils.h"
#include "svg.h"

typedef struct {
    char *data;
    size_t size;
    size_t capacity;
    bool error;
} svg_buf_t;

typedef struct {
    uint32_t hash;
    int width;
    int height;
    int id;
} svg_image_t;

struct xvg_svg {
    int width;
    int height;
    int next_id;
    svg_buf_t defs;
    svg_buf_t body;
    /* last paint server emitted, to not repeat it for every element */
    xvg_paint_t *server_paint;
    xvg_matrix_t server_matrix;
    int server_id;
    struct {
        svg_image_t *data;
        int size;
        int capacity;
    } images;
    /* parent of every clip path, the id of a clip is its index plus one */
    struct {
        int *data;
        int size;
        int capacity;
    } clips;
};

typedef enum {
    SVG_SHAPE_FILL,
    SVG_SHAPE_STROKE,
    SVG_SHAPE_PAINT
} svg_shape_t;

typedef enum {
    SVG_PAINT_NONE,   /* nothing to draw */
    SVG_PAINT_COLOR,  /* solid color */
    SVG_PAINT_SERVER, /* gradient or pattern */
    SVG_PAINT_IMAGE   /* plain texture */
} svg_paint_type_t;

typedef struct {
    svg_paint_type_t type;
    unsigned int rgb;
    char server;
    int id;
    float opacity;
    xvg_matrix_t matrix;
} svg_paint_t;

static void svg_buf_write(svg_buf_t *buf, const char *data, size_t size)
{
    if (buf->error)
        return;

    if (buf->size + size > buf->capacity) {
        size_t capacity = buf->capacity == 0 ? 1024 : buf->capacity;
        while (capacity < buf->size + size)
            capacity *= 2;
        char *newdata = realloc(buf->data, capacity);
        if (newdata == NULL) {
            buf->error = true;
            return;
        }
        buf->data = newdata;
        buf->capacity = capacity;
    }

    memcpy(buf->data + buf->size, data, size);
    buf->size += size;
}

static void svg_buf_puts(svg_buf_t *buf, const char *str)
{
    svg_buf_write(buf, str, strlen(str));
}

static void svg_buf_reset(svg_buf_t *buf)
{
    buf->size = 0;
    buf->error = false;
}

static void svg_buf_destroy(svg_buf_t *buf)
{
    sfree(&buf->data);
    buf->size = 0;
    buf->capacity = 0;
}

static void svg_buf_uint(svg_buf_t *buf, unsigned long long value, int min_digits)
{
    char tmp[24];
    int n = sizeof(tmp);
    do {
        tmp[--n] = '0' + (value % 10);
        value /= 10;
        min_digits--;
    } while (value > 0 || min_digits > 0);
    svg_buf_write(buf, tmp + n, sizeof(tmp) - n);
}

/* Numbers are not written with printf because the output depends on the locale. */
static void svg_buf_num(svg_buf_t *buf, double value, int decimals)
{
    static const unsigned long long scales[] = {1, 10, 100, 1000, 10000, 100000, 1000000};

    if (!isfinite(value))
        value = 0;
    bool negative = value < 0;
    if (negative)
        value = -value;
    if (value > 1e12)
        value = 1e12;

    unsigned long long scale = scales[decimals];
    unsigned long long scaled = (unsigned long long)(value * (double)scale + 0.5);
    unsigned long long fraction = scaled % scale;

    if (negative && scaled != 0)
        svg_buf_write(buf, "-", 1);
    svg_buf_uint(buf, scaled / scale, 1);

    if (fraction != 0) {
        while (fraction % 10 == 0) {
            fraction /= 10;
            decimals--;
        }
        svg_buf_write(buf, ".", 1);
        svg_buf_uint(buf, fraction, decimals);
    }
}

/*
 * Minimal locale independent printf:
 *   %s string, %d int, %f number with 3 decimals, %F number with 6 decimals,
 *   %x color as six hexadecimal digits.
 */
static void svg_buf_printf(svg_buf_t *buf, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);

    const char *start = format;
    for (const char *c = format; *c != '\0'; c++) {
        if (*c != '%')
            continue;

        svg_buf_write(buf, start, c - start);
        c++;
        switch(*c) {
        case 's':
            svg_buf_puts(buf, va_arg(ap, const char *));
            break;
        case 'd': {
            int value = va_arg(ap, int);
            if (value < 0)
                svg_buf_write(buf, "-", 1);
            svg_buf_uint(buf, value < 0 ? -(unsigned long long)value : (unsigned long long)value, 1);
        }   break;
        case 'f':
            svg_buf_num(buf, va_arg(ap, double), 3);
            break;
        case 'F':
            svg_buf_num(buf, va_arg(ap, double), 6);
            break;
        case 'x': {
            static const char hex[] = "0123456789abcdef";
            unsigned int rgb = va_arg(ap, unsigned int);
            char tmp[6];
            for (int i = 0; i < 6; i++)
                tmp[i] = hex[(rgb >> (20 - 4 * i)) & 0xf];
            svg_buf_write(buf, tmp, sizeof(tmp));
        }   break;
        default:
            svg_buf_write(buf, c, 1);
            break;
        }
        start = c + 1;
    }

    svg_buf_puts(buf, start);
    va_end(ap);
}

static void svg_buf_matrix(svg_buf_t *buf, const char *name, const xvg_matrix_t *matrix)
{
    svg_buf_printf(buf, " %s=\"matrix(%F %F %F %F %f %f)\"", name,
                   (double)matrix->a, (double)matrix->b, (double)matrix->c, (double)matrix->d,
                   (double)matrix->e, (double)matrix->f);
}

static void svg_buf_codepoint(svg_buf_t *buf, xvg_codepoint_t cp)
{
    char utf8[4];

    switch(cp) {
    case '&':
        svg_buf_puts(buf, "&amp;");
        return;
    case '<':
        svg_buf_puts(buf, "&lt;");
        return;
    case '>':
        svg_buf_puts(buf, "&gt;");
        return;
    case '"':
        svg_buf_puts(buf, "&quot;");
        return;
    }

    /* characters that are not allowed in a XML document */
    if ((cp < 0x20) && (cp != '\t') && (cp != '\n') && (cp != '\r'))
        return;
    if (((cp >= 0xd800) && (cp <= 0xdfff)) || (cp == 0xfffe) || (cp == 0xffff) || (cp > 0x10ffff))
        return;

    if (cp < 0x80) {
        utf8[0] = cp;
        svg_buf_write(buf, utf8, 1);
    } else if (cp < 0x800) {
        utf8[0] = 0xc0 | (cp >> 6);
        utf8[1] = 0x80 | (cp & 0x3f);
        svg_buf_write(buf, utf8, 2);
    } else if (cp < 0x10000) {
        utf8[0] = 0xe0 | (cp >> 12);
        utf8[1] = 0x80 | ((cp >> 6) & 0x3f);
        utf8[2] = 0x80 | (cp & 0x3f);
        svg_buf_write(buf, utf8, 3);
    } else {
        utf8[0] = 0xf0 | (cp >> 18);
        utf8[1] = 0x80 | ((cp >> 12) & 0x3f);
        utf8[2] = 0x80 | ((cp >> 6) & 0x3f);
        utf8[3] = 0x80 | (cp & 0x3f);
        svg_buf_write(buf, utf8, 4);
    }
}

static void svg_buf_base64(svg_buf_t *buf, const unsigned char *data, size_t size)
{
    static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    size_t i = 0;
    for (; i + 2 < size; i += 3) {
        char out[4];
        out[0] = table[data[i] >> 2];
        out[1] = table[((data[i] & 0x03) << 4) | (data[i + 1] >> 4)];
        out[2] = table[((data[i + 1] & 0x0f) << 2) | (data[i + 2] >> 6)];
        out[3] = table[data[i + 2] & 0x3f];
        svg_buf_write(buf, out, 4);
    }

    if (i < size) {
        char out[4];
        out[0] = table[data[i] >> 2];
        if (i + 1 < size) {
            out[1] = table[((data[i] & 0x03) << 4) | (data[i + 1] >> 4)];
            out[2] = table[(data[i + 1] & 0x0f) << 2];
        } else {
            out[1] = table[(data[i] & 0x03) << 4];
            out[2] = '=';
        }
        out[3] = '=';
        svg_buf_write(buf, out, 4);
    }
}

static unsigned int svg_color_rgb(const xvg_color_t *color)
{
    unsigned int r = lroundf(xvg_clamp(color->r, 0.f, 1.f) * 255);
    unsigned int g = lroundf(xvg_clamp(color->g, 0.f, 1.f) * 255);
    unsigned int b = lroundf(xvg_clamp(color->b, 0.f, 1.f) * 255);
    return (r << 16) | (g << 8) | b;
}

static bool svg_matrix_is_identity(const xvg_matrix_t *matrix)
{
    return (matrix->a == 1.f) && (matrix->b == 0.f) && (matrix->c == 0.f) &&
           (matrix->d == 1.f) && (matrix->e == 0.f) && (matrix->f == 0.f);
}

static bool svg_matrix_equal(const xvg_matrix_t *a, const xvg_matrix_t *b)
{
    return (a->a == b->a) && (a->b == b->b) && (a->c == b->c) &&
           (a->d == b->d) && (a->e == b->e) && (a->f == b->f);
}

/* Same scale factor that the rasterizer applies to the stroke width. */
static double svg_matrix_scale(const xvg_matrix_t *matrix)
{
    double scale_x = sqrt(matrix->a * matrix->a + matrix->b * matrix->b);
    double scale_y = sqrt(matrix->c * matrix->c + matrix->d * matrix->d);
    return hypot(scale_x, scale_y) / XVG_SQRT2;
}

xvg_svg_t *xvg_svg_create(int width, int height)
{
    xvg_svg_t *svg = calloc(1, sizeof(*svg));
    if (svg == NULL)
        return NULL;
    svg->width = width;
    svg->height = height;
    return svg;
}

void xvg_svg_destroy(xvg_svg_t *svg)
{
    if (svg == NULL)
        return;
    xvg_paint_destroy(svg->server_paint);
    svg_buf_destroy(&svg->defs);
    svg_buf_destroy(&svg->body);
    xvg_array_destroy(svg->images);
    xvg_array_destroy(svg->clips);
    free(svg);
}

bool xvg_svg_failed(const xvg_svg_t *svg)
{
    return svg->defs.error || svg->body.error;
}

void xvg_svg_clear(xvg_svg_t *svg, const xvg_color_t *color)
{
    /* The definitions are kept, a canvas can still reference its clip paths. */
    svg_buf_reset(&svg->body);

    if ((color != NULL) && (color->a > 0.f)) {
        svg_buf_printf(&svg->body, "<rect width=\"%d\" height=\"%d\" fill=\"#%x\"",
                       svg->width, svg->height, svg_color_rgb(color));
        if (color->a < 1.f)
            svg_buf_printf(&svg->body, " fill-opacity=\"%f\"", (double)color->a);
        svg_buf_puts(&svg->body, "/>\n");
    }
}

static void svg_write_chunks(xvg_write_func_t write_func, void *closure,
                             const char *data, size_t size)
{
    const size_t max_chunk = 1 << 20;

    while (size > 0) {
        size_t chunk = xvg_min(size, max_chunk);
        union { const char *in; void *out; } ptr = { .in = data };
        write_func(closure, ptr.out, (int)chunk);
        data += chunk;
        size -= chunk;
    }
}

bool xvg_svg_write(const xvg_svg_t *svg, xvg_write_func_t write_func, void *closure)
{
    if ((svg == NULL) || xvg_svg_failed(svg))
        return false;

    svg_buf_t head = {0};
    svg_buf_printf(&head, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                          "<svg xmlns=\"http://www.w3.org/2000/svg\""
                          " xmlns:xlink=\"http://www.w3.org/1999/xlink\" version=\"1.1\""
                          " width=\"%d\" height=\"%d\" viewBox=\"0 0 %d %d\">\n",
                          svg->width, svg->height, svg->width, svg->height);
    if (svg->defs.size > 0)
        svg_buf_puts(&head, "<defs>\n");
    bool error = head.error;
    if (!error) {
        static const char defs_end[] = "</defs>\n";
        static const char svg_end[] = "</svg>\n";

        svg_write_chunks(write_func, closure, head.data, head.size);
        if (svg->defs.size > 0) {
            svg_write_chunks(write_func, closure, svg->defs.data, svg->defs.size);
            svg_write_chunks(write_func, closure, defs_end, sizeof(defs_end) - 1);
        }
        svg_write_chunks(write_func, closure, svg->body.data, svg->body.size);
        svg_write_chunks(write_func, closure, svg_end, sizeof(svg_end) - 1);
    }
    svg_buf_destroy(&head);

    return !error;
}

static void svg_path_data(svg_buf_t *buf, const xvg_path_t *path, const xvg_matrix_t *matrix)
{
    xvg_path_iterator_t it;
    xvg_path_iterator_init(&it, path);

    svg_buf_puts(buf, " d=\"");
    while (xvg_path_iterator_has_next(&it)) {
        xvg_point_t p[3];
        switch(xvg_path_iterator_next(&it, p)) {
        case XVG_PATH_COMMAND_MOVE_TO:
            xvg_matrix_map_points(matrix, p, p, 1);
            svg_buf_printf(buf, "M%f %f", (double)p[0].x, (double)p[0].y);
            break;
        case XVG_PATH_COMMAND_LINE_TO:
            xvg_matrix_map_points(matrix, p, p, 1);
            svg_buf_printf(buf, "L%f %f", (double)p[0].x, (double)p[0].y);
            break;
        case XVG_PATH_COMMAND_CUBIC_TO:
            xvg_matrix_map_points(matrix, p, p, 3);
            svg_buf_printf(buf, "C%f %f %f %f %f %f", (double)p[0].x, (double)p[0].y,
                                                      (double)p[1].x, (double)p[1].y,
                                                      (double)p[2].x, (double)p[2].y);
            break;
        case XVG_PATH_COMMAND_CLOSE:
            svg_buf_puts(buf, "Z");
            break;
        }
    }
    svg_buf_puts(buf, "\"");
}

static void svg_stroke_attributes(svg_buf_t *buf, const xvg_stroke_data_t *stroke, double scale)
{
    svg_buf_printf(buf, " stroke-width=\"%f\"", stroke->style.width * scale);

    switch(stroke->style.cap) {
    case XVG_LINE_CAP_SQUARE:
        svg_buf_puts(buf, " stroke-linecap=\"square\"");
        break;
    case XVG_LINE_CAP_ROUND:
        svg_buf_puts(buf, " stroke-linecap=\"round\"");
        break;
    case XVG_LINE_CAP_BUTT:
        break;
    }

    switch(stroke->style.join) {
    case XVG_LINE_JOIN_BEVEL:
        svg_buf_puts(buf, " stroke-linejoin=\"bevel\"");
        break;
    case XVG_LINE_JOIN_ROUND:
        svg_buf_puts(buf, " stroke-linejoin=\"round\"");
        break;
    case XVG_LINE_JOIN_MITER:
        if (stroke->style.miter_limit != 4.f)
            svg_buf_printf(buf, " stroke-miterlimit=\"%f\"", (double)stroke->style.miter_limit);
        break;
    }

    const xvg_stroke_dash_t *dash = &stroke->dash;
    if (dash->array.size > 0) {
        svg_buf_puts(buf, " stroke-dasharray=\"");
        for (int i = 0; i < dash->array.size; i++) {
            if (i > 0)
                svg_buf_puts(buf, " ");
            svg_buf_num(buf, dash->array.data[i] * scale, 3);
        }
        svg_buf_puts(buf, "\"");
        if (dash->offset != 0.f)
            svg_buf_printf(buf, " stroke-dashoffset=\"%f\"", dash->offset * scale);
    }
}

static void svg_png_write(void *closure, void *data, int size)
{
    svg_buf_write(closure, data, size);
}

/* Returns the id of the <image> definition with the pixels of the surface. */
static int svg_image(xvg_svg_t *svg, const xvg_surface_t *surface)
{
    if ((surface == NULL) || (surface->type != XVG_SURFACE_IMAGE) || (surface->data == NULL) ||
        (surface->width <= 0) || (surface->height <= 0))
        return 0;

    uint32_t hash = 2166136261u;
    for (int y = 0; y < surface->height; y++) {
        const unsigned char *row = surface->data + (size_t)surface->stride * y;
        for (int x = 0; x < surface->width * 4; x++)
            hash = (hash ^ row[x]) * 16777619u;
    }

    for (int i = 0; i < svg->images.size; i++) {
        const svg_image_t *image = &svg->images.data[i];
        if ((image->hash == hash) && (image->width == surface->width) &&
            (image->height == surface->height))
            return image->id;
    }

    svg_buf_t png = {0};
    if (!xvg_surface_write_to_png_stream(surface, svg_png_write, &png) || png.error ||
        !xvg_array_ensure(svg->images, 1)) {
        /* there was no memory: without its image the document is not complete */
        svg->defs.error = true;
        svg_buf_destroy(&png);
        return 0;
    }

    svg_image_t image = {
        .hash = hash, .width = surface->width, .height = surface->height, .id = ++svg->next_id
    };
    svg_buf_printf(&svg->defs, "<image id=\"i%d\" width=\"%d\" height=\"%d\""
                               " preserveAspectRatio=\"none\""
                               " xlink:href=\"data:image/png;base64,",
                               image.id, image.width, image.height);
    svg_buf_base64(&svg->defs, (const unsigned char *)png.data, png.size);
    svg_buf_puts(&svg->defs, "\"/>\n");
    svg_buf_destroy(&png);

    svg->images.data[svg->images.size++] = image;
    return image.id;
}

static int svg_gradient(xvg_svg_t *svg, const xvg_gradient_paint_t *gradient,
                        const xvg_matrix_t *matrix)
{
    svg_buf_t *buf = &svg->defs;
    int id = ++svg->next_id;

    if (gradient->type == XVG_GRADIENT_TYPE_LINEAR) {
        svg_buf_printf(buf, "<linearGradient id=\"g%d\" gradientUnits=\"userSpaceOnUse\""
                            " x1=\"%f\" y1=\"%f\" x2=\"%f\" y2=\"%f\"", id,
                            (double)gradient->values[0], (double)gradient->values[1],
                            (double)gradient->values[2], (double)gradient->values[3]);
    } else {
        svg_buf_printf(buf, "<radialGradient id=\"g%d\" gradientUnits=\"userSpaceOnUse\""
                            " cx=\"%f\" cy=\"%f\" r=\"%f\" fx=\"%f\" fy=\"%f\"", id,
                            (double)gradient->values[0], (double)gradient->values[1],
                            (double)gradient->values[2], (double)gradient->values[3],
                            (double)gradient->values[4]);
        if (gradient->values[5] > 0.f)
            svg_buf_printf(buf, " fr=\"%f\"", (double)gradient->values[5]);
    }

    switch(gradient->spread) {
    case XVG_SPREAD_METHOD_PAD:
        break;
    case XVG_SPREAD_METHOD_REFLECT:
        svg_buf_puts(buf, " spreadMethod=\"reflect\"");
        break;
    case XVG_SPREAD_METHOD_REPEAT:
        svg_buf_puts(buf, " spreadMethod=\"repeat\"");
        break;
    }

    if (!svg_matrix_is_identity(matrix))
        svg_buf_matrix(buf, "gradientTransform", matrix);
    svg_buf_puts(buf, ">\n");

    for (int i = 0; i < gradient->nstops; i++) {
        const xvg_gradient_stop_t *stop = &gradient->stops[i];
        svg_buf_printf(buf, "<stop offset=\"%f\" stop-color=\"#%x\"", (double)stop->offset,
                            svg_color_rgb(&stop->color));
        if (stop->color.a < 1.f)
            svg_buf_printf(buf, " stop-opacity=\"%f\"", (double)stop->color.a);
        svg_buf_puts(buf, "/>\n");
    }

    if (gradient->type == XVG_GRADIENT_TYPE_LINEAR)
        svg_buf_puts(buf, "</linearGradient>\n");
    else
        svg_buf_puts(buf, "</radialGradient>\n");

    return id;
}

static int svg_pattern(xvg_svg_t *svg, const xvg_texture_paint_t *texture, int image_id,
                       const xvg_matrix_t *matrix)
{
    svg_buf_t *buf = &svg->defs;
    int id = ++svg->next_id;

    svg_buf_printf(buf, "<pattern id=\"p%d\" patternUnits=\"userSpaceOnUse\""
                        " width=\"%d\" height=\"%d\"", id,
                        texture->surface->width, texture->surface->height);
    if (!svg_matrix_is_identity(matrix))
        svg_buf_matrix(buf, "patternTransform", matrix);
    svg_buf_printf(buf, "><use xlink:href=\"#i%d\"/></pattern>\n", image_id);

    return id;
}

/*
 * Resolves the source of the canvas. The paint is defined in user space,
 * 'ctm' maps the user space to the coordinate system of the element that
 * is going to reference it, NULL if they are the same.
 */
static void svg_resolve_paint(xvg_svg_t *svg, const xvg_state_t *state, const xvg_matrix_t *ctm,
                              svg_paint_t *ref)
{
    const xvg_paint_t *paint = state->paint;

    ref->type = SVG_PAINT_NONE;
    ref->opacity = state->opacity;

    if ((paint == NULL) || (paint->type == XVG_PAINT_TYPE_COLOR)) {
        const xvg_color_t *color = &state->color;
        if (paint != NULL)
            color = &((const xvg_solid_paint_t *)paint)->color;
        ref->type = SVG_PAINT_COLOR;
        ref->rgb = svg_color_rgb(color);
        ref->opacity *= color->a;
        return;
    }

    xvg_matrix_t matrix = XVG_IDENTITY_MATRIX;
    int image_id = 0;

    if (paint->type == XVG_PAINT_TYPE_GRADIENT) {
        const xvg_gradient_paint_t *gradient = (const xvg_gradient_paint_t *)paint;
        if (gradient->nstops == 0)
            return;
        if (gradient->nstops == 1) {
            ref->type = SVG_PAINT_COLOR;
            ref->rgb = svg_color_rgb(&gradient->stops[0].color);
            ref->opacity *= gradient->stops[0].color.a;
            return;
        }
        matrix = gradient->matrix;
        ref->server = 'g';
    } else {
        const xvg_texture_paint_t *texture = (const xvg_texture_paint_t *)paint;
        image_id = svg_image(svg, texture->surface);
        if (image_id == 0)
            return;
        matrix = texture->matrix;
        ref->opacity *= texture->opacity;
        ref->server = 'p';
    }

    if (ctm != NULL)
        xvg_matrix_multiply(&matrix, &matrix, ctm);
    if (!xvg_matrix_invert(&matrix, NULL))
        return;

    if ((paint->type == XVG_PAINT_TYPE_TEXTURE) &&
        (((const xvg_texture_paint_t *)paint)->type == XVG_TEXTURE_TYPE_PLAIN)) {
        ref->type = SVG_PAINT_IMAGE;
        ref->id = image_id;
        ref->matrix = matrix;
        return;
    }

    ref->type = SVG_PAINT_SERVER;
    if ((svg->server_paint == paint) && svg_matrix_equal(&svg->server_matrix, &matrix)) {
        ref->id = svg->server_id;
        return;
    }

    if (paint->type == XVG_PAINT_TYPE_GRADIENT)
        ref->id = svg_gradient(svg, (const xvg_gradient_paint_t *)paint, &matrix);
    else
        ref->id = svg_pattern(svg, (const xvg_texture_paint_t *)paint, image_id, &matrix);

    /* the reference guarantees that the pointer is not reused by other paint */
    xvg_paint_t *reference = xvg_paint_reference(state->paint);
    xvg_paint_destroy(svg->server_paint);
    svg->server_paint = reference;
    svg->server_matrix = matrix;
    svg->server_id = ref->id;
}

/* Writes the fill or the stroke properties of an element. */
static void svg_paint_attributes(svg_buf_t *buf, const svg_paint_t *ref, bool stroke)
{
    const char *name = stroke ? "stroke" : "fill";

    if (stroke)
        svg_buf_puts(buf, " fill=\"none\"");

    if (ref->type == SVG_PAINT_COLOR) {
        svg_buf_printf(buf, " %s=\"#%x\"", name, ref->rgb);
    } else {
        char server[2] = { ref->server, '\0' };
        svg_buf_printf(buf, " %s=\"url(#%s%d)\"", name, server, ref->id);
    }

    if (ref->opacity < 1.f)
        svg_buf_printf(buf, " %s-opacity=\"%f\"", name, (double)ref->opacity);
}

/* Writes the geometry of a shape, without the paint and without closing the element. */
static void svg_shape_open(svg_buf_t *buf, const xvg_svg_t *svg, const xvg_canvas_t *canvas,
                           svg_shape_t shape)
{
    const xvg_state_t *state = canvas->state;

    switch(shape) {
    case SVG_SHAPE_FILL:
        svg_buf_puts(buf, "<path");
        svg_path_data(buf, canvas->path, &state->matrix);
        if (state->winding == XVG_FILL_RULE_EVEN_ODD)
            svg_buf_puts(buf, " fill-rule=\"evenodd\"");
        break;
    case SVG_SHAPE_STROKE:
        svg_buf_puts(buf, "<path");
        svg_path_data(buf, canvas->path, &state->matrix);
        svg_stroke_attributes(buf, &state->stroke, svg_matrix_scale(&state->matrix));
        break;
    case SVG_SHAPE_PAINT:
        svg_buf_printf(buf, "<rect width=\"%d\" height=\"%d\"", svg->width, svg->height);
        break;
    }
}

/*
 * The clip of the canvas is the intersection of a chain of clip paths, it is
 * applied with one group for every clip path, the outermost first. A clip-path
 * property in the <clipPath> element would be shorter, but there are renderers
 * that ignore it.
 */
static void svg_clip_open(svg_buf_t *buf, const xvg_svg_t *svg, int clip_id)
{
    if ((clip_id <= 0) || (clip_id > svg->clips.size))
        return;
    svg_clip_open(buf, svg, svg->clips.data[clip_id - 1]);
    svg_buf_printf(buf, "<g clip-path=\"url(#c%d)\">", clip_id);
}

static int svg_clip_begin(svg_buf_t *buf, const xvg_svg_t *svg, const xvg_state_t *state)
{
    if (!state->clipping)
        return 0;

    int depth = 0;
    for (int id = state->clip_id; (id > 0) && (id <= svg->clips.size); id = svg->clips.data[id - 1])
        depth++;
    svg_clip_open(buf, svg, state->clip_id);
    return depth;
}

static void svg_clip_end(svg_buf_t *buf, int depth)
{
    while (depth-- > 0)
        svg_buf_puts(buf, "</g>");
    svg_buf_puts(buf, "\n");
}

static void svg_draw(xvg_canvas_t *canvas, svg_shape_t shape)
{
    xvg_svg_t *svg = canvas->surface->svg;
    const xvg_state_t *state = canvas->state;

    if ((svg == NULL) || (state->op == XVG_OPERATOR_DST))
        return;
    if ((shape != SVG_SHAPE_PAINT) && (canvas->path->elements.size == 0))
        return;

    svg_paint_t ref;
    svg_resolve_paint(svg, state, &state->matrix, &ref);
    if (ref.type == SVG_PAINT_NONE)
        return;

    bool stroke = shape == SVG_SHAPE_STROKE;

    if (ref.type != SVG_PAINT_IMAGE) {
        int depth = svg_clip_begin(&svg->body, svg, state);
        svg_shape_open(&svg->body, svg, canvas, shape);
        svg_paint_attributes(&svg->body, &ref, stroke);
        if (!state->antialias)
            svg_buf_puts(&svg->body, " shape-rendering=\"crispEdges\"");
        svg_buf_puts(&svg->body, "/>");
        svg_clip_end(&svg->body, depth);
        return;
    }

    /* A plain texture is not repeated: the image is drawn masked by the shape. */
    int mask_id = ++svg->next_id;
    svg_buf_printf(&svg->defs, "<mask id=\"m%d\" maskUnits=\"userSpaceOnUse\""
                               " x=\"0\" y=\"0\" width=\"%d\" height=\"%d\">",
                               mask_id, svg->width, svg->height);
    svg_shape_open(&svg->defs, svg, canvas, shape);
    svg_buf_puts(&svg->defs, stroke ? " fill=\"none\" stroke=\"#ffffff\"" : " fill=\"#ffffff\"");
    svg_buf_puts(&svg->defs, "/></mask>\n");

    int depth = svg_clip_begin(&svg->body, svg, state);
    svg_buf_printf(&svg->body, "<g mask=\"url(#m%d)\"><use xlink:href=\"#i%d\"", mask_id, ref.id);
    if (!svg_matrix_is_identity(&ref.matrix))
        svg_buf_matrix(&svg->body, "transform", &ref.matrix);
    if (ref.opacity < 1.f)
        svg_buf_printf(&svg->body, " opacity=\"%f\"", (double)ref.opacity);
    svg_buf_puts(&svg->body, "/></g>");
    svg_clip_end(&svg->body, depth);
}

void xvg_svg_fill(xvg_canvas_t *canvas)
{
    svg_draw(canvas, SVG_SHAPE_FILL);
}

void xvg_svg_stroke(xvg_canvas_t *canvas)
{
    svg_draw(canvas, SVG_SHAPE_STROKE);
}

void xvg_svg_paint(xvg_canvas_t *canvas)
{
    svg_draw(canvas, SVG_SHAPE_PAINT);
}

void xvg_svg_clip(xvg_canvas_t *canvas)
{
    xvg_svg_t *svg = canvas->surface->svg;
    xvg_state_t *state = canvas->state;

    if (svg == NULL)
        return;

    if (!xvg_array_ensure(svg->clips, 1)) {
        svg->defs.error = true;
        return;
    }

    /* The new clip is the intersection with the clip that is already set. */
    svg->clips.data[svg->clips.size++] = state->clipping ? state->clip_id : 0;
    int id = svg->clips.size;

    svg_buf_printf(&svg->defs, "<clipPath id=\"c%d\">", id);

    /* A clip path without children clips everything. */
    if (canvas->path->elements.size > 0) {
        svg_buf_puts(&svg->defs, "<path");
        svg_path_data(&svg->defs, canvas->path, &state->matrix);
        if (state->winding == XVG_FILL_RULE_EVEN_ODD)
            svg_buf_puts(&svg->defs, " clip-rule=\"evenodd\"");
        svg_buf_puts(&svg->defs, "/>");
    }
    svg_buf_puts(&svg->defs, "</clipPath>\n");

    state->clip_id = id;
}

static void svg_font_attributes(svg_buf_t *buf, const xvg_font_face_info_t *info, double size)
{
    static const char *stretch[] = {
        "ultra-condensed", "extra-condensed", "condensed", "semi-condensed", "normal",
        "semi-expanded", "expanded", "extra-expanded", "ultra-expanded"
    };

    const char *generic = "sans-serif";
    if (info->monospace)
        generic = "monospace";
    else if (info->serif)
        generic = "serif";

    svg_buf_puts(buf, " font-family=\"");
    if (info->family[0] != '\0') {
        svg_buf_puts(buf, "'");
        xvg_text_iterator_t it;
        xvg_text_iterator_init(&it, info->family, -1, XVG_TEXT_ENCODING_UTF8);
        while (xvg_text_iterator_has_next(&it)) {
            xvg_codepoint_t cp = xvg_text_iterator_next(&it);
            /* characters that would need to be escaped inside a CSS string */
            if ((cp < 0x20) || (cp == '\'') || (cp == '"') || (cp == '\\'))
                continue;
            svg_buf_codepoint(buf, cp);
        }
        svg_buf_puts(buf, "', ");
    }
    svg_buf_printf(buf, "%s\" font-size=\"%f\"", generic, size);

    if (info->weight != 400)
        svg_buf_printf(buf, " font-weight=\"%d\"", info->weight);
    if (info->italic)
        svg_buf_puts(buf, " font-style=\"italic\"");
    if ((info->stretch >= 1) && (info->stretch <= 9) && (info->stretch != 5))
        svg_buf_printf(buf, " font-stretch=\"%s\"", stretch[info->stretch - 1]);
}

bool xvg_svg_text(xvg_canvas_t *canvas, const void *text, int length,
                  xvg_text_encoding_t encoding, float x, float y, bool stroke,
                  float advance_width)
{
    xvg_svg_t *svg = canvas->surface->svg;
    const xvg_state_t *state = canvas->state;

    if ((svg == NULL) || (state->font_face == NULL))
        return false;
    if (state->op == XVG_OPERATOR_DST)
        return true;

    xvg_text_iterator_t it;
    xvg_text_iterator_init(&it, text, length, encoding);
    if (!xvg_text_iterator_has_next(&it))
        return true;

    /*
     * A translation or a positive uniform scale is applied to the position
     * and to the size of the font, any other matrix needs a transform.
     */
    const xvg_matrix_t *matrix = &state->matrix;
    bool transform = (matrix->b != 0.f) || (matrix->c != 0.f) || (matrix->a != matrix->d) ||
                     (matrix->a <= 0.f);

    svg_paint_t ref;
    svg_resolve_paint(svg, state, transform ? NULL : matrix, &ref);
    if (ref.type == SVG_PAINT_NONE)
        return true;
    if (ref.type == SVG_PAINT_IMAGE)
        return false;

    double scale = 1.0;
    if (!transform) {
        scale = matrix->a;
        xvg_matrix_map(matrix, x, y, &x, &y);
    }

    svg_buf_t *buf = &svg->body;

    /* The clip paths are defined in device space, the groups are not transformed. */
    int depth = svg_clip_begin(buf, svg, state);

    svg_buf_printf(buf, "<text x=\"%f\" y=\"%f\"", (double)x, (double)y);
    if (transform)
        svg_buf_matrix(buf, "transform", matrix);

    xvg_font_face_info_t info;
    xvg_font_face_get_info(state->font_face, &info);
    svg_font_attributes(buf, &info, state->font_size * scale);

    /* Keeps the width that was computed with the metrics of the font. */
    float tracking = state->font_tracking * state->font_size / 1000.0f;
    if (tracking != 0.f)
        svg_buf_printf(buf, " letter-spacing=\"%f\"", tracking * scale);
    if (advance_width > 0.f)
        svg_buf_printf(buf, " textLength=\"%f\"", advance_width * scale);

    svg_paint_attributes(buf, &ref, stroke);
    if (stroke)
        svg_stroke_attributes(buf, &state->stroke, scale);

    svg_buf_puts(buf, " xml:space=\"preserve\">");
    while (xvg_text_iterator_has_next(&it))
        svg_buf_codepoint(buf, xvg_text_iterator_next(&it));
    svg_buf_puts(buf, "</text>");
    svg_clip_end(buf, depth);

    return true;
}
