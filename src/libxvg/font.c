// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (c) 2020-2025 Samuel Ugochukwu
// SPDX-FileContributor: Samuel Ugochukwu <sammycageagle@gmail.com>

#include "private.h"
#include "utils.h"

#include <stdio.h>
#include <assert.h>
#include <errno.h>

#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wcast-qual"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"

/* A glyph without memory for its outline is, for stb, as one that has none: the difference is
 * in the flag that the userdata of the font points to. */
static void *xvg_stbtt_malloc(size_t size, void *failed)
{
    void *data = malloc(size == 0 ? 1 : size);
    if (data == NULL && failed != NULL)
        *(bool*)(failed) = true;
    return data;
}

#define STBTT_malloc(x, u) xvg_stbtt_malloc(x, u)
#define STBTT_free(x, u) ((void)(u), free(x))
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb-truetype.h"

static int xvg_text_iterator_length(const void *data, xvg_text_encoding_t encoding)
{
    int length = 0;
    switch(encoding) {
    case XVG_TEXT_ENCODING_LATIN1:
    case XVG_TEXT_ENCODING_UTF8: {
        const uint8_t *text = data;
        while (*text++)
            length++;
        break;
    } case XVG_TEXT_ENCODING_UTF16: {
        const uint16_t *text = data;
        while (*text++)
            length++;
        break;
    } case XVG_TEXT_ENCODING_UTF32: {
        const uint32_t *text = data;
        while (*text++)
            length++;
        break;
    } default:
        assert(false);
    }

    return length;
}

void xvg_text_iterator_init(xvg_text_iterator_t *it, const void *text, int length,
                            xvg_text_encoding_t encoding)
{
    if (length == -1)
        length = xvg_text_iterator_length(text, encoding);
    it->text = text;
    it->length = length;
    it->encoding = encoding;
    it->index = 0;
}

bool xvg_text_iterator_has_next(const xvg_text_iterator_t *it)
{
    return it->index < it->length;
}

xvg_codepoint_t xvg_text_iterator_next(xvg_text_iterator_t *it)
{
    xvg_codepoint_t codepoint = 0;
    switch(it->encoding) {
    case XVG_TEXT_ENCODING_LATIN1: {
        const uint8_t *text = it->text;
        codepoint = text[it->index++];
        break;
    } case XVG_TEXT_ENCODING_UTF8: {
        static const uint8_t trailing[256] = {
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
            1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
            2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
            3, 3, 3, 3, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5
        };

        static const uint32_t offsets[6] = {
            0x00000000, 0x00003080, 0x000E2080, 0x03C82080, 0xFA082080, 0x82082080
        };

        const uint8_t *text = it->text;
        uint8_t trailing_offset = trailing[text[it->index]];
        uint32_t offset_value = offsets[trailing_offset];
        while (trailing_offset > 0 && it->index < it->length - 1) {
            codepoint += text[it->index++];
            codepoint <<= 6;
            trailing_offset--;
        }

        codepoint += text[it->index++];
        codepoint -= offset_value;
        break;
    } case XVG_TEXT_ENCODING_UTF16: {
        const uint16_t *text = it->text;
        codepoint = text[it->index++];
        if (((codepoint) & 0xfffffc00) == 0xd800) {
            if (it->index < it->length && (((text[it->index]) & 0xfffffc00) == 0xdc00)) {
                uint16_t trail = text[it->index++];
                codepoint = (codepoint << 10) + trail - ((0xD800u << 10) - 0x10000u + 0xDC00u);
            }
        }

        break;
    } case XVG_TEXT_ENCODING_UTF32: {
        const uint32_t *text = it->text;
        codepoint = text[it->index++];
        break;
    } default:
        assert(false);
    }

    return codepoint;
}

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__STDC_NO_THREADS__)

#include <threads.h>

typedef mtx_t xvg_mutex_t;

#define xvg_mutex_init(mutex) mtx_init(mutex, mtx_plain | mtx_recursive)
#define xvg_mutex_lock(mutex) mtx_lock(mutex)
#define xvg_mutex_unlock(mutex) mtx_unlock(mutex)
#define xvg_mutex_destroy(mutex) mtx_destroy(mutex)

#else

typedef int xvg_mutex_t;

#define xvg_mutex_init(mutex) ((void)(mutex))
#define xvg_mutex_lock(mutex) ((void)(mutex))
#define xvg_mutex_unlock(mutex) ((void)(mutex))
#define xvg_mutex_destroy(mutex) ((void)(mutex))

#endif

typedef struct xvg_glyph {
    xvg_codepoint_t codepoint;
    stbtt_vertex *vertices;
    int nvertices;
    int index;
    int advance_width;
    int left_side_bearing;
    int x1;
    int y1;
    int x2;
    int y2;
    bool failed; /* there was no memory for it: it has no outline, and it is not in the cache */
    struct xvg_glyph *next;
} xvg_glyph_t;

typedef struct {
    xvg_glyph_t **glyphs;
    size_t size;
    size_t capacity;
} xvg_glyph_cache_t;

struct xvg_font_face {
    xvg_ref_count_t ref_count;
    int ascent;
    int descent;
    int line_gap;
    int x1;
    int y1;
    int x2;
    int y2;
    stbtt_fontinfo info;
    xvg_mutex_t mutex;
    xvg_glyph_cache_t cache;
    xvg_destroy_func_t destroy_func;
    void *closure;
    char family[128];
    int weight;
    int stretch;
    bool italic;
    bool monospace;
    bool serif;
};

static void xvg_glyph_cache_init(xvg_glyph_cache_t *cache)
{
    cache->glyphs = NULL;
    cache->size = 0;
    cache->capacity = 0;
}

static void xvg_glyph_cache_finish(xvg_glyph_cache_t *cache, xvg_font_face_t *face)
{
    xvg_mutex_lock(&face->mutex);

    if (cache->glyphs) {
        for (size_t i = 0; i < cache->capacity; ++i) {
            xvg_glyph_t *glyph = cache->glyphs[i];
            while (glyph) {
                xvg_glyph_t *next = glyph->next;
                stbtt_FreeShape(&face->info, glyph->vertices);
                free(glyph);
                glyph = next;
            }
        }

        free(cache->glyphs);
        cache->glyphs = NULL;
        cache->capacity = 0;
        cache->size = 0;
    }

    xvg_mutex_unlock(&face->mutex);
}

#define GLYPH_CACHE_INIT_CAPACITY 128

/* Reads a glyph of the font. Only the outline needs memory. */
static void xvg_glyph_init(xvg_glyph_t *glyph, const xvg_font_face_t *face,
                           xvg_codepoint_t codepoint)
{
    stbtt_fontinfo info = face->info;
    glyph->failed = false;
    info.userdata = &glyph->failed;

    glyph->codepoint = codepoint;
    glyph->index = stbtt_FindGlyphIndex(&info, codepoint);
    glyph->nvertices = stbtt_GetGlyphShape(&info, glyph->index, &glyph->vertices);
    stbtt_GetGlyphHMetrics(&info, glyph->index, &glyph->advance_width,
                           &glyph->left_side_bearing);
    if (!stbtt_GetGlyphBox(&info, glyph->index, &glyph->x1, &glyph->y1,
                           &glyph->x2, &glyph->y2)) {
        glyph->x1 = glyph->y1 = glyph->x2 = glyph->y2 = 0;
    }
    glyph->next = NULL;
}

/* Adds a copy of the glyph, that has the same outline. It is NULL without memory. */
static xvg_glyph_t *xvg_glyph_cache_add(xvg_glyph_cache_t *cache, const xvg_glyph_t *source)
{
    xvg_glyph_t *glyph = malloc(sizeof(xvg_glyph_t));
    if (glyph == NULL)
        return NULL;
    *glyph = *source;

    size_t index = glyph->codepoint & (cache->capacity - 1);
    glyph->next = cache->glyphs[index];
    cache->glyphs[index] = glyph;
    cache->size += 1;

    if (cache->size > (cache->capacity * 3 / 4)) {
        size_t newcapacity = cache->capacity << 1;
        xvg_glyph_t **newglyphs = calloc(newcapacity, sizeof(xvg_glyph_t*));
        /* the table that it has is also good, only slower */
        if (newglyphs == NULL)
            return glyph;

        for (size_t i = 0; i < cache->capacity; ++i) {
            xvg_glyph_t *entry = cache->glyphs[i];
            while (entry) {
                xvg_glyph_t *next = entry->next;
                size_t newindex = entry->codepoint & (newcapacity - 1);
                entry->next = newglyphs[newindex];
                newglyphs[newindex] = entry;
                entry = next;
            }
        }

        free(cache->glyphs);
        cache->glyphs = newglyphs;
        cache->capacity = newcapacity;
    }

    return glyph;
}

/* Without memory for a glyph that is not in the cache it returns `spare`, with the metrics and
 * without the outline: a text can always be measured. */
static const xvg_glyph_t *xvg_glyph_cache_get(xvg_glyph_cache_t *cache, xvg_font_face_t *face,
                                              xvg_codepoint_t codepoint, xvg_glyph_t *spare)
{
    xvg_mutex_lock(&face->mutex);

    if (cache->glyphs == NULL) {
        assert(cache->size == 0);
        cache->glyphs = calloc(GLYPH_CACHE_INIT_CAPACITY, sizeof(xvg_glyph_t*));
        cache->capacity = cache->glyphs ? GLYPH_CACHE_INIT_CAPACITY : 0;
    }

    xvg_glyph_t *glyph = NULL;
    if (cache->glyphs)
        glyph = cache->glyphs[codepoint & (cache->capacity - 1)];
    while (glyph && glyph->codepoint != codepoint) {
        glyph = glyph->next;
    }

    if (glyph == NULL) {
        xvg_glyph_init(spare, face, codepoint);
        if (cache->glyphs && !spare->failed)
            glyph = xvg_glyph_cache_add(cache, spare);
        if (glyph == NULL) {
            /* the outline has no owner, and a glyph made of others can have only some of them */
            stbtt_FreeShape(&face->info, spare->vertices);
            spare->vertices = NULL;
            spare->nvertices = 0;
            spare->failed = true;
            glyph = spare;
        }
    }

    xvg_mutex_unlock(&face->mutex);
    return glyph;
}

xvg_font_face_t *xvg_font_face_load_from_file(const char *filename, int ttcindex)
{
    FILE *fp = fopen(filename, "rb");
    if (fp == NULL) {
        return NULL;
    }

    fseek(fp, 0, SEEK_END);
    long length = ftell(fp);
    if (length <= 0) {
        fclose(fp);
        errno = EIO;
        return NULL;
    }

    void *data = malloc(length);
    if (data == NULL) {
        fclose(fp);
        errno = ENOMEM;
        return NULL;
    }

    fseek(fp, 0, SEEK_SET);
    size_t nread = fread(data, 1, length, fp);
    fclose(fp);

    if (nread != length) {
        free(data);
        errno = EIO;
        return NULL;
    }

    return xvg_font_face_load_from_data(data, length, ttcindex, free, data);
}

/* Converts a string of the 'name' table to UTF-8. */
static void xvg_font_face_decode_name(char *dst, size_t dst_size, stbtt_uint8 *src,
                                      size_t src_length, bool utf16)
{
    size_t n = 0;
    size_t i = 0;

    while (i + (utf16 ? 2 : 1) <= src_length) {
        stbtt_uint32 ch;
        if (utf16) {
            ch = ttUSHORT(src + i);
            i += 2;
            if ((ch >= 0xd800) && (ch < 0xdc00) && (i + 2 <= src_length)) {
                stbtt_uint32 trail = ttUSHORT(src + i);
                if ((trail >= 0xdc00) && (trail < 0xe000)) {
                    ch = 0x10000 + ((ch - 0xd800) << 10) + (trail - 0xdc00);
                    i += 2;
                }
            }
        } else {
            /* Mac Roman, only the ASCII range is kept */
            ch = src[i++];
            if (ch >= 0x80)
                continue;
        }

        if ((ch < 0x20) || ((ch >= 0xd800) && (ch < 0xe000)))
            continue;
        if (n + 5 > dst_size)
            break;

        if (ch < 0x80) {
            dst[n++] = ch;
        } else if (ch < 0x800) {
            dst[n++] = 0xc0 | (ch >> 6);
            dst[n++] = 0x80 | (ch & 0x3f);
        } else if (ch < 0x10000) {
            dst[n++] = 0xe0 | (ch >> 12);
            dst[n++] = 0x80 | ((ch >> 6) & 0x3f);
            dst[n++] = 0x80 | (ch & 0x3f);
        } else {
            dst[n++] = 0xf0 | (ch >> 18);
            dst[n++] = 0x80 | ((ch >> 12) & 0x3f);
            dst[n++] = 0x80 | ((ch >> 6) & 0x3f);
            dst[n++] = 0x80 | (ch & 0x3f);
        }
    }

    dst[n] = '\0';
}

/* Reads the family name and the style of the font, to reference it by name. */
static void xvg_font_face_init_info(xvg_font_face_t *face, size_t length)
{
    stbtt_uint8 *data = face->info.data;
    stbtt_uint32 offset = face->info.fontstart;

    face->family[0] = '\0';
    face->weight = 400;
    face->stretch = 5;
    face->italic = false;
    face->monospace = false;
    face->serif = false;

    stbtt_uint32 hd = stbtt__find_table(data, offset, "head");
    if (hd && (hd + 46 <= length)) {
        stbtt_uint16 style = ttUSHORT(data + hd + 44);
        if (style & 0x1)
            face->weight = 700;
        if (style & 0x2)
            face->italic = true;
    }

    stbtt_uint32 os2 = stbtt__find_table(data, offset, "OS/2");
    if (os2 && (os2 + 64 <= length)) {
        stbtt_uint16 weight = ttUSHORT(data + os2 + 4);
        if ((weight >= 1) && (weight <= 1000))
            face->weight = weight;
        stbtt_uint16 width = ttUSHORT(data + os2 + 6);
        if ((width >= 1) && (width <= 9))
            face->stretch = width;
        if (ttUSHORT(data + os2 + 62) & 0x201) /* italic or oblique */
            face->italic = true;
        /* PANOSE: latin text family with a serif style */
        if ((data[os2 + 32] == 2) && (data[os2 + 33] >= 2) && (data[os2 + 33] <= 10))
            face->serif = true;
    }

    stbtt_uint32 post = stbtt__find_table(data, offset, "post");
    if (post && (post + 16 <= length))
        face->monospace = ttULONG(data + post + 12) != 0;

    stbtt_uint32 nm = stbtt__find_table(data, offset, "name");
    if (!nm || (nm + 6 > length))
        return;

    size_t count = ttUSHORT(data + nm + 2);
    size_t strings = nm + ttUSHORT(data + nm + 4);

    int best_score = 0;
    for (size_t i = 0; i < count; ++i) {
        size_t loc = nm + 6 + 12 * i;
        if (loc + 12 > length)
            break;

        stbtt_uint16 platform = ttUSHORT(data + loc + 0);
        stbtt_uint16 encoding = ttUSHORT(data + loc + 2);
        stbtt_uint16 language = ttUSHORT(data + loc + 4);
        stbtt_uint16 name_id = ttUSHORT(data + loc + 6);
        size_t name_length = ttUSHORT(data + loc + 8);
        size_t name_offset = strings + ttUSHORT(data + loc + 10);

        /* the typographic family (16) is preferred over the legacy family (1) */
        int score = 0;
        if (name_id == 16)
            score = 10;
        else if (name_id != 1)
            continue;

        bool utf16 = true;
        if ((platform == 3) && ((encoding == 1) || (encoding == 10))) {
            score += language == 0x409 ? 4 : 2;
        } else if (platform == 0) {
            score += 3;
        } else if ((platform == 1) && (encoding == 0) && (language == 0)) {
            score += 1;
            utf16 = false;
        } else {
            continue;
        }

        if ((score <= best_score) || (name_length == 0) || (name_offset + name_length > length))
            continue;

        char family[sizeof(face->family)];
        xvg_font_face_decode_name(family, sizeof(family), data + name_offset, name_length, utf16);
        if (family[0] == '\0')
            continue;

        memcpy(face->family, family, sizeof(family));
        best_score = score;
    }
}

void xvg_font_face_get_info(const xvg_font_face_t *face, xvg_font_face_info_t *info)
{
    info->family = face->family;
    info->weight = face->weight;
    info->stretch = face->stretch;
    info->italic = face->italic;
    info->monospace = face->monospace;
    info->serif = face->serif;
}

xvg_font_face_t *xvg_font_face_load_from_data(const void *data, unsigned int length, int ttcindex,
                                              xvg_destroy_func_t destroy_func, void *closure)
{
    stbtt_fontinfo info;
    int offset = stbtt_GetFontOffsetForIndex(data, ttcindex);
    if (offset == -1 || !stbtt_InitFont(&info, data, offset)) {
        if (destroy_func)
            destroy_func(closure);
        errno = EINVAL;
        return NULL;
    }

    xvg_font_face_t *face = malloc(sizeof(xvg_font_face_t));
    if (face == NULL) {
        if (destroy_func)
            destroy_func(closure);
        errno = ENOMEM;
        return NULL;
    }
    xvg_init_reference(face);
    info.userdata = NULL;
    face->info = info;
    stbtt_GetFontVMetrics(&face->info, &face->ascent, &face->descent, &face->line_gap);
    stbtt_GetFontBoundingBox(&face->info, &face->x1, &face->y1, &face->x2, &face->y2);
    xvg_mutex_init(&face->mutex);
    xvg_glyph_cache_init(&face->cache);
    face->destroy_func = destroy_func;
    face->closure = closure;
    xvg_font_face_init_info(face, length);
    return face;
}

xvg_font_face_t *xvg_font_face_reference(xvg_font_face_t *face)
{
    xvg_increment_reference(face);
    return face;
}

void xvg_font_face_destroy(xvg_font_face_t *face)
{
    if (xvg_destroy_reference(face)) {
        xvg_glyph_cache_finish(&face->cache, face);
        xvg_mutex_destroy(&face->mutex);
        if (face->destroy_func)
            face->destroy_func(face->closure);
        free(face);
    }
}

int xvg_font_face_get_reference_count(const xvg_font_face_t *face)
{
    return xvg_get_reference_count(face);
}

static float xvg_font_face_get_scale(const xvg_font_face_t *face, float size)
{
    return stbtt_ScaleForMappingEmToPixels(&face->info, size);
}

void xvg_font_face_get_metrics(const xvg_font_face_t *face, float size, float *ascent,
                               float *descent, float *line_gap, xvg_rect_t *extents)
{
    float scale = xvg_font_face_get_scale(face, size);
    if (ascent) *ascent = face->ascent * scale;
    if (descent) *descent = face->descent * scale;
    if (line_gap) *line_gap = face->line_gap * scale;
    if (extents) {
        extents->x = face->x1 * scale;
        extents->y = face->y2 * -scale;
        extents->w = (face->x2 - face->x1) * scale;
        extents->h = (face->y1 - face->y2) * -scale;
    }
}

static const xvg_glyph_t *xvg_font_face_get_glyph(xvg_font_face_t *face, xvg_codepoint_t codepoint,
                                                  xvg_glyph_t *spare)
{
    return xvg_glyph_cache_get(&face->cache, face, codepoint, spare);
}

void xvg_font_face_get_glyph_metrics(xvg_font_face_t *face, float size, xvg_codepoint_t codepoint,
                                     float *advance_width, float *left_side_bearing,
                                     xvg_rect_t *extents)
{
    float scale = xvg_font_face_get_scale(face, size);
    xvg_glyph_t spare;
    const xvg_glyph_t *glyph = xvg_font_face_get_glyph(face, codepoint, &spare);
    if (advance_width) *advance_width = glyph->advance_width * scale;
    if (left_side_bearing) *left_side_bearing = glyph->left_side_bearing * scale;
    if (extents) {
        extents->x = glyph->x1 * scale;
        extents->y = glyph->y2 * -scale;
        extents->w = (glyph->x2 - glyph->x1) * scale;
        extents->h = (glyph->y1 - glyph->y2) * -scale;
    }
}

static void glyph_traverse_func(void *closure, xvg_path_command_t command,
                                const xvg_point_t *points, int npoints)
{
    xvg_path_t *path = (xvg_path_t*)(closure);
    switch(command) {
    case XVG_PATH_COMMAND_MOVE_TO:
        xvg_path_move_to(path, points[0].x, points[0].y);
        break;
    case XVG_PATH_COMMAND_LINE_TO:
        xvg_path_line_to(path, points[0].x, points[0].y);
        break;
    case XVG_PATH_COMMAND_CUBIC_TO:
        xvg_path_cubic_to(path, points[0].x, points[0].y, points[1].x, points[1].y,
                          points[2].x, points[2].y);
        break;
    case XVG_PATH_COMMAND_CLOSE:
        assert(false);
    }
}

/* Without memory for the outline it is not traversed, and failed is true */
static float xvg_font_face_traverse_glyph(xvg_font_face_t *face, float size, float x, float y,
                                          xvg_codepoint_t codepoint,
                                          xvg_path_traverse_func_t traverse_func, void *closure,
                                          bool *failed)
{
    float scale = xvg_font_face_get_scale(face, size);
    xvg_matrix_t matrix;
    xvg_matrix_init_translate(&matrix, x, y);
    xvg_matrix_scale(&matrix, scale, -scale);

    xvg_point_t points[3];
    xvg_point_t current_point = {0, 0};
    xvg_glyph_t spare;
    const xvg_glyph_t *glyph = xvg_font_face_get_glyph(face, codepoint, &spare);
    *failed = glyph->failed;
    for (int i = 0; i < glyph->nvertices; i++) {
        switch(glyph->vertices[i].type) {
        case STBTT_vmove:
            points[0].x = glyph->vertices[i].x;
            points[0].y = glyph->vertices[i].y;
            current_point = points[0];
            xvg_matrix_map_points(&matrix, points, points, 1);
            traverse_func(closure, XVG_PATH_COMMAND_MOVE_TO, points, 1);
            break;
        case STBTT_vline:
            points[0].x = glyph->vertices[i].x;
            points[0].y = glyph->vertices[i].y;
            current_point = points[0];
            xvg_matrix_map_points(&matrix, points, points, 1);
            traverse_func(closure, XVG_PATH_COMMAND_LINE_TO, points, 1);
            break;
        case STBTT_vcurve:
            points[0].x = 2.f / 3.f * glyph->vertices[i].cx + 1.f / 3.f * current_point.x;
            points[0].y = 2.f / 3.f * glyph->vertices[i].cy + 1.f / 3.f * current_point.y;
            points[1].x = 2.f / 3.f * glyph->vertices[i].cx + 1.f / 3.f * glyph->vertices[i].x;
            points[1].y = 2.f / 3.f * glyph->vertices[i].cy + 1.f / 3.f * glyph->vertices[i].y;
            points[2].x = glyph->vertices[i].x;
            points[2].y = glyph->vertices[i].y;
            current_point = points[2];
            xvg_matrix_map_points(&matrix, points, points, 3);
            traverse_func(closure, XVG_PATH_COMMAND_CUBIC_TO, points, 3);
            break;
        case STBTT_vcubic:
            points[0].x = glyph->vertices[i].cx;
            points[0].y = glyph->vertices[i].cy;
            points[1].x = glyph->vertices[i].cx1;
            points[1].y = glyph->vertices[i].cy1;
            points[2].x = glyph->vertices[i].x;
            points[2].y = glyph->vertices[i].y;
            current_point = points[2];
            xvg_matrix_map_points(&matrix, points, points, 3);
            traverse_func(closure, XVG_PATH_COMMAND_CUBIC_TO, points, 3);
            break;
        default:
            assert(false);
        }
    }

    return glyph->advance_width * scale;
}

float xvg_font_face_get_glyph_path(xvg_font_face_t *face, float size, float x, float y,
                                   xvg_codepoint_t codepoint, xvg_path_t *path)
{
    bool failed;
    float advance_width = xvg_font_face_traverse_glyph(face, size, x, y, codepoint,
                                                       glyph_traverse_func, path, &failed);
    if (failed)
        path->failed = true;
    return advance_width;
}

float xvg_font_face_traverse_glyph_path(xvg_font_face_t *face, float size, float x, float y,
                                        xvg_codepoint_t codepoint,
                                        xvg_path_traverse_func_t traverse_func, void *closure)
{
    bool failed;
    return xvg_font_face_traverse_glyph(face, size, x, y, codepoint, traverse_func, closure,
                                        &failed);
}

float xvg_font_face_tracking_text_extents(xvg_font_face_t* face, float size, const void* text,
                                          int length, xvg_text_encoding_t encoding, float tracking,
                                          float width_scaling, xvg_rect_t* extents)
{
    xvg_text_iterator_t it;
    xvg_text_iterator_init(&it, text, length, encoding);
    xvg_rect_t *text_extents = NULL;
    float total_advance_width = 0.f;
    float tracking_width = tracking * size / 1000.0f;
    while (xvg_text_iterator_has_next(&it)) {
        xvg_codepoint_t codepoint = xvg_text_iterator_next(&it);

        float advance_width;
        if (extents == NULL) {
            xvg_font_face_get_glyph_metrics(face, size, codepoint, &advance_width, NULL, NULL);
            total_advance_width += advance_width * width_scaling + tracking_width;
            continue;
        }

        xvg_rect_t glyph_extents;
        xvg_font_face_get_glyph_metrics(face, size, codepoint, &advance_width, NULL, &glyph_extents);

        glyph_extents.x += total_advance_width;
        total_advance_width += advance_width * width_scaling + tracking_width;
        if (text_extents == NULL) {
            text_extents = extents;
            *text_extents = glyph_extents;
            continue;
        }

        float x1 = xvg_min(text_extents->x, glyph_extents.x);
        float y1 = xvg_min(text_extents->y, glyph_extents.y);
        float x2 = xvg_max(text_extents->x + text_extents->w, glyph_extents.x + glyph_extents.w);
        float y2 = xvg_max(text_extents->y + text_extents->h, glyph_extents.y + glyph_extents.h);

        text_extents->x = x1;
        text_extents->y = y1;
        text_extents->w = x2 - x1;
        text_extents->h = y2 - y1;
    }

    if (extents && !text_extents) {
        extents->x = 0;
        extents->y = 0;
        extents->w = 0;
        extents->h = 0;
    }

    return total_advance_width;
}

float xvg_font_face_text_extents(xvg_font_face_t* face, float size, const void* text, int length,
                                 xvg_text_encoding_t encoding, xvg_rect_t* extents)
{
    return xvg_font_face_tracking_text_extents(face, size, text, length, encoding,
                                               0.0f, 1.0f, extents);
}

typedef struct xvg_font_face_entry {
    xvg_font_face_t *face;
    char *family;
    char *filename;
    int ttcindex;
    bool bold;
    bool italic;
    struct xvg_font_face_entry *next;
} xvg_font_face_entry_t;

struct xvg_font_face_cache {
    xvg_ref_count_t ref_count;
    xvg_mutex_t mutex;
    xvg_font_face_entry_t **entries;
    int size;
    int capacity;
    bool is_sorted;
};

xvg_font_face_cache_t *xvg_font_face_cache_create(void)
{
    xvg_font_face_cache_t *cache = malloc(sizeof(xvg_font_face_cache_t));
    if (cache == NULL)
        return NULL;
    xvg_init_reference(cache);
    xvg_mutex_init(&cache->mutex);
    cache->entries = NULL;
    cache->size = 0;
    cache->capacity = 0;
    cache->is_sorted = false;
    return cache;
}

xvg_font_face_cache_t *xvg_font_face_cache_reference(xvg_font_face_cache_t *cache)
{
    xvg_increment_reference(cache);
    return cache;
}

void xvg_font_face_cache_destroy(xvg_font_face_cache_t *cache)
{
    if (xvg_destroy_reference(cache)) {
        xvg_font_face_cache_reset(cache);
        xvg_mutex_destroy(&cache->mutex);
        free(cache);
    }
}

int xvg_font_face_cache_reference_count(const xvg_font_face_cache_t *cache)
{
    return xvg_get_reference_count(cache);
}

void xvg_font_face_cache_reset(xvg_font_face_cache_t *cache)
{
    xvg_mutex_lock(&cache->mutex);

    for (int i = 0; i < cache->size; ++i) {
        xvg_font_face_entry_t *entry = cache->entries[i];
        do {
            xvg_font_face_entry_t *next = entry->next;
            xvg_font_face_destroy(entry->face);
            free(entry);
            entry = next;
        } while (entry);
    }

    free(cache->entries);
    cache->entries = NULL;
    cache->size = 0;
    cache->capacity = 0;
    cache->is_sorted = false;

    xvg_mutex_unlock(&cache->mutex);
}

/* The entry is of the cache. Without memory for it, it is released and the result is false. */
static bool xvg_font_face_cache_add_entry(xvg_font_face_cache_t *cache,
                                          xvg_font_face_entry_t *entry)
{
    bool added = true;
    xvg_mutex_lock(&cache->mutex);

    for (int i = 0; i < cache->size; ++i) {
        if (strcmp(entry->family, cache->entries[i]->family) == 0) {
            entry->next = cache->entries[i];
            cache->entries[i] = entry;
            goto unlock;
        }
    }

    if (cache->size >= cache->capacity) {
        int capacity = cache->capacity == 0 ? 8 : cache->capacity << 2;
        xvg_font_face_entry_t **entries = realloc(cache->entries,
                                                  capacity * sizeof(xvg_font_face_entry_t*));
        if (entries == NULL) {
            added = false;
            goto unlock;
        }
        cache->entries = entries;
        cache->capacity = capacity;
    }

    entry->next = NULL;
    cache->entries[cache->size++] = entry;
    cache->is_sorted = false;

unlock:
    xvg_mutex_unlock(&cache->mutex);
    if (!added) {
        xvg_font_face_destroy(entry->face);
        free(entry);
    }
    return added;
}

bool xvg_font_face_cache_add(xvg_font_face_cache_t *cache, const char *family, bool bold,
                             bool italic, xvg_font_face_t *face)
{
    if (family == NULL) family = "";
    size_t family_length = strlen(family) + 1;

    xvg_font_face_entry_t *entry = malloc(family_length + sizeof(xvg_font_face_entry_t));
    if (entry == NULL)
        return false;
    entry->face = xvg_font_face_reference(face);
    entry->family = (char*)(entry + 1);
    memcpy(entry->family, family, family_length);

    entry->filename = NULL;
    entry->ttcindex = 0;
    entry->bold = bold;
    entry->italic = italic;

    return xvg_font_face_cache_add_entry(cache, entry);
}

bool xvg_font_face_cache_add_file(xvg_font_face_cache_t *cache, const char *family, bool bold,
                                  bool italic, const char *filename, int ttcindex)
{
    xvg_font_face_t *face = xvg_font_face_load_from_file(filename, ttcindex);
    if (face == NULL)
        return false;
    bool added = xvg_font_face_cache_add(cache, family, bold, italic, face);
    xvg_font_face_destroy(face);
    return added;
}

static xvg_font_face_entry_t *xvg_font_face_entry_select(xvg_font_face_entry_t *a,
                                                         xvg_font_face_entry_t *b,
                                                         bool bold, bool italic)
{
    int a_score = (bold == a->bold) + (italic == a->italic);
    int b_score = (bold == b->bold) + (italic == b->italic);
    return a_score > b_score ? a : b;
}

static int xvg_font_face_entry_compare(const void *a, const void *b)
{
    const xvg_font_face_entry_t *a_entry = *(const xvg_font_face_entry_t**)a;
    const xvg_font_face_entry_t *b_entry = *(const xvg_font_face_entry_t**)b;
    return strcmp(a_entry->family, b_entry->family);
}

xvg_font_face_t *xvg_font_face_cache_get(xvg_font_face_cache_t *cache, const char *family,
                                         bool bold, bool italic)
{
    xvg_mutex_lock(&cache->mutex);

    if (!cache->is_sorted && cache->size > 0) {
        qsort(cache->entries, cache->size, sizeof(cache->entries[0]), xvg_font_face_entry_compare);
        cache->is_sorted = true;
    }

    xvg_font_face_entry_t entry_key;
    entry_key.family = (char*)(family);

    xvg_font_face_entry_t *entry_key_ptr = &entry_key;
    /* a cache without fonts has no entries: bsearch does not take NULL */
    xvg_font_face_entry_t **entry_result = cache->size == 0 ? NULL : bsearch(
        &entry_key_ptr,
        cache->entries,
        cache->size,
        sizeof(cache->entries[0]),
        xvg_font_face_entry_compare
    );

    xvg_font_face_t *face = NULL;
    if (entry_result) {
        xvg_font_face_entry_t *selected = *entry_result;
        xvg_font_face_entry_t *entry = selected->next;
        while (entry) {
            selected = xvg_font_face_entry_select(entry, selected, bold, italic);
            entry = entry->next;
        }

        if (selected->filename && selected->face == NULL)
            selected->face = xvg_font_face_load_from_file(selected->filename, selected->ttcindex);
        face = selected->face;
    } else {
        errno = ENOENT;
    }

    xvg_mutex_unlock(&cache->mutex);
    return face;
}

#ifndef XVG_DISABLE_FONT_FACE_CACHE_LOAD

#include <ctype.h>

#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <limits.h>
#ifndef PATH_MAX
#   define PATH_MAX 4096
#endif
#include <sys/mman.h>
#include <sys/stat.h>

static void *xvg_mmap(const char *filename, long *length)
{
    int fd = open(filename, O_RDONLY);
    if (fd < 0)
        return NULL;
    struct stat st;
    if (fstat(fd, &st) < 0) {
        close(fd);
        return NULL;
    }

    if (st.st_size == 0) {
        close(fd);
        errno = EINVAL;
        return NULL;
    }

    void *data = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    int error = errno;
    close(fd);

    if (data == MAP_FAILED) {
        errno = error;
        return NULL;
    }
    *length = st.st_size;
    return data;
}

static void xvg_unmap(void *data, long length)
{
    munmap(data, length);
}

int xvg_font_face_cache_load_file(xvg_font_face_cache_t *cache, const char *filename)
{
    long length;
    stbtt_uint8 *data = xvg_mmap(filename, &length);
    if (data == NULL)
        return errno == ENOMEM ? -1 : 0;

    int num_faces = 0;
    bool failed = false;

    int num_fonts = stbtt_GetNumberOfFonts(data);
    for (int index = 0; index < num_fonts; ++index) {
        int offset = stbtt_GetFontOffsetForIndex(data, index);
        if (offset == -1 || !stbtt__isfont(data + offset))
            continue;

        stbtt_uint32 nm = stbtt__find_table(data, offset, "name");
        stbtt_uint16 nm_count = ttUSHORT(data + nm + 2);

        const stbtt_uint8 *unicode_family_name = NULL;
        const stbtt_uint8 *roman_family_name = NULL;

        size_t family_length = 0;
        for (stbtt_int32 i = 0; i < nm_count; ++i) {
            stbtt_uint32 loc = nm + 6 + 12 * i;
            stbtt_uint16 nm_id = ttUSHORT(data + loc + 6);
            if (nm_id != 1)
                continue;

            stbtt_uint16 platform = ttUSHORT(data + loc + 0);
            stbtt_uint16 encoding = ttUSHORT(data + loc + 2);

            const stbtt_uint8 *family_name = data + nm + ttUSHORT(data + nm + 4) +
                                                         ttUSHORT(data + loc + 10);
            if (platform == 1 && encoding == 0) {
                family_length = ttUSHORT(data + loc + 8);
                roman_family_name = family_name;
                continue;
            }

            if (platform == 0 || (platform == 3 && encoding == 1) ||
                                 (platform == 3 && encoding == 10)) {
                family_length = ttUSHORT(data + loc + 8);
                unicode_family_name = family_name;
                break;
            }
        }

        if (unicode_family_name == NULL && roman_family_name == NULL)
            continue;
        size_t filename_length = strlen(filename) + 1;
        size_t max_family_length = (unicode_family_name ? 3 * (family_length / 2)
                                                        : family_length * 3) + 1;

        xvg_font_face_entry_t *entry = malloc(max_family_length + filename_length +
                                                                  sizeof(xvg_font_face_entry_t));
        if (entry == NULL) {
            failed = true;
            break;
        }
        entry->family = (char*)(entry + 1);
        entry->filename = entry->family + max_family_length;
        memcpy(entry->filename, filename, filename_length);

        size_t family_index = 0;
        if (unicode_family_name) {
            const stbtt_uint8 *family_name = unicode_family_name;
            while (family_length) {
                stbtt_uint16 ch = family_name[0] * 256 + family_name[1];
                if (ch < 0x80) {
                    entry->family[family_index++] = ch;
                } else if (ch < 0x800) {
                    entry->family[family_index++] = (0xc0 + (ch >> 6));
                    entry->family[family_index++] = (0x80 + (ch & 0x3f));
                } else if (ch >= 0xd800 && ch < 0xdc00) {
                    stbtt_uint16 ch2 = family_name[2] * 256 + family_name[3];
                    stbtt_uint32 c = ((ch - 0xd800) << 10) + (ch2 - 0xdc00) + 0x10000;

                    entry->family[family_index++] = (0xf0 + (c >> 18));
                    entry->family[family_index++] = (0x80 + ((c >> 12) & 0x3f));
                    entry->family[family_index++] = (0x80 + ((c >> 6) & 0x3f));
                    entry->family[family_index++] = (0x80 + ((c) & 0x3f));

                    family_name += 2;
                    family_length -= 2;
                } else {
                    entry->family[family_index++] = (0xe0 + (ch >> 12));
                    entry->family[family_index++] = (0x80 + ((ch >> 6) & 0x3f));
                    entry->family[family_index++] = (0x80 + ((ch) & 0x3f));
                }

                family_name += 2;
                family_length -= 2;
            }

            entry->family[family_index] = '\0';
        } else {
            static const stbtt_uint16 MAC_ROMAN_TABLE[256] = {
                0x0000, 0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x0007,
                0x0008, 0x0009, 0x000A, 0x000B, 0x000C, 0x000D, 0x000E, 0x000F,
                0x0010, 0x2318, 0x21E7, 0x2325, 0x2303, 0x0015, 0x0016, 0x0017,
                0x0018, 0x0019, 0x001A, 0x001B, 0x001C, 0x001D, 0x001E, 0x001F,
                0x0020, 0x0021, 0x0022, 0x0023, 0x0024, 0x0025, 0x0026, 0x0027,
                0x0028, 0x0029, 0x002A, 0x002B, 0x002C, 0x002D, 0x002E, 0x002F,
                0x0030, 0x0031, 0x0032, 0x0033, 0x0034, 0x0035, 0x0036, 0x0037,
                0x0038, 0x0039, 0x003A, 0x003B, 0x003C, 0x003D, 0x003E, 0x003F,
                0x0040, 0x0041, 0x0042, 0x0043, 0x0044, 0x0045, 0x0046, 0x0047,
                0x0048, 0x0049, 0x004A, 0x004B, 0x004C, 0x004D, 0x004E, 0x004F,
                0x0050, 0x0051, 0x0052, 0x0053, 0x0054, 0x0055, 0x0056, 0x0057,
                0x0058, 0x0059, 0x005A, 0x005B, 0x005C, 0x005D, 0x005E, 0x005F,
                0x0060, 0x0061, 0x0062, 0x0063, 0x0064, 0x0065, 0x0066, 0x0067,
                0x0068, 0x0069, 0x006A, 0x006B, 0x006C, 0x006D, 0x006E, 0x006F,
                0x0070, 0x0071, 0x0072, 0x0073, 0x0074, 0x0075, 0x0076, 0x0077,
                0x0078, 0x0079, 0x007A, 0x007B, 0x007C, 0x007D, 0x007E, 0x007F,
                0x00C4, 0x00C5, 0x00C7, 0x00C9, 0x00D1, 0x00D6, 0x00DC, 0x00E1,
                0x00E0, 0x00E2, 0x00E4, 0x00E3, 0x00E5, 0x00E7, 0x00E9, 0x00E8,
                0x00EA, 0x00EB, 0x00ED, 0x00EC, 0x00EE, 0x00EF, 0x00F1, 0x00F3,
                0x00F2, 0x00F4, 0x00F6, 0x00F5, 0x00FA, 0x00F9, 0x00FB, 0x00FC,
                0x2020, 0x00B0, 0x00A2, 0x00A3, 0x00A7, 0x2022, 0x00B6, 0x00DF,
                0x00AE, 0x00A9, 0x2122, 0x00B4, 0x00A8, 0x2260, 0x00C6, 0x00D8,
                0x221E, 0x00B1, 0x2264, 0x2265, 0x00A5, 0x00B5, 0x2202, 0x2211,
                0x220F, 0x03C0, 0x222B, 0x00AA, 0x00BA, 0x03A9, 0x00E6, 0x00F8,
                0x00BF, 0x00A1, 0x00AC, 0x221A, 0x0192, 0x2248, 0x2206, 0x00AB,
                0x00BB, 0x2026, 0x00A0, 0x00C0, 0x00C3, 0x00D5, 0x0152, 0x0153,
                0x2013, 0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0x00F7, 0x25CA,
                0x00FF, 0x0178, 0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02,
                0x2021, 0x00B7, 0x201A, 0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1,
                0x00CB, 0x00C8, 0x00CD, 0x00CE, 0x00CF, 0x00CC, 0x00D3, 0x00D4,
                0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9, 0x0131, 0x02C6, 0x02DC,
                0x00AF, 0x02D8, 0x02D9, 0x02DA, 0x00B8, 0x02DD, 0x02DB, 0x02C7,
            };

            const stbtt_uint8 *family_name = roman_family_name;
            while (family_length) {
                stbtt_uint16 ch = MAC_ROMAN_TABLE[family_name[0]];
                if (ch < 0x80) {
                    entry->family[family_index++] = ch;
                } else if (ch < 0x800) {
                    entry->family[family_index++] = (0xc0 + (ch >> 6));
                    entry->family[family_index++] = (0x80 + (ch & 0x3f));
                } else {
                    entry->family[family_index++] = (0xe0 + (ch >> 12));
                    entry->family[family_index++] = (0x80 + ((ch >> 6) & 0x3f));
                    entry->family[family_index++] = (0x80 + ((ch) & 0x3f));
                }

                family_name += 1;
                family_length -= 1;
            }

            entry->family[family_index] = '\0';
        }

        entry->face = NULL;
        entry->bold = false;
        entry->italic = false;
        entry->ttcindex = index;

        stbtt_uint32 hd = stbtt__find_table(data, offset, "head");
        stbtt_uint16 style = ttUSHORT(data + hd + 44);
        if (style & 0x1)
            entry->bold = true;
        if (style & 0x2) {
            entry->italic = true;
        }

        if (!xvg_font_face_cache_add_entry(cache, entry)) {
            failed = true;
            break;
        }
        num_faces++;
    }

    xvg_unmap(data, length);
    if (failed) {
        errno = ENOMEM;
        return -1;
    }
    return num_faces;
}

static bool xvg_font_face_supports_file(const char *filename)
{
    const char *extension = strrchr(filename, '.');
    if (extension) {
        char ext[5];
        size_t length = strlen(extension);
        if (length == 4) {
            for (size_t i = 0; i < length; ++i)
                ext[i] = tolower(extension[i]);
            ext[length] = '\0';
            return strcmp(ext, ".ttf") == 0
                || strcmp(ext, ".otf") == 0
                || strcmp(ext, ".ttc") == 0
                || strcmp(ext, ".otc") == 0;
        }
    }

    return false;
}

int xvg_font_face_cache_load_dir(xvg_font_face_cache_t *cache, const char *dirname)
{
    DIR *dir = opendir(dirname);
    if (dir == NULL)
        return errno == ENOMEM ? -1 : 0;

    int num_faces = 0;

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if ((strcmp(entry->d_name, ".") == 0) || (strcmp(entry->d_name, "..") == 0))
            continue;
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s/%s", dirname, entry->d_name);

        struct stat st;
        if (stat(path, &st) == -1)
            continue;
        int loaded = 0;
        if (S_ISDIR(st.st_mode)) {
            loaded = xvg_font_face_cache_load_dir(cache, path);
        } else if (S_ISREG(st.st_mode) && xvg_font_face_supports_file(path)) {
            loaded = xvg_font_face_cache_load_file(cache, path);
        }
        if (loaded < 0) {
            closedir(dir);
            errno = ENOMEM;
            return -1;
        }
        num_faces += loaded;
    }

    closedir(dir);
    return num_faces;
}

int xvg_font_face_cache_load_sys(xvg_font_face_cache_t *cache)
{
    static const char *const dirnames[] = {
#if defined(__APPLE__)
        "/Library/Fonts",
        "/System/Library/Fonts",
#elif defined(__linux__)
        "/usr/share/fonts",
        "/usr/local/share/fonts",
#endif
        NULL
    };

    int num_faces = 0;
    for (int i = 0; dirnames[i] != NULL; ++i) {
        int loaded = xvg_font_face_cache_load_dir(cache, dirnames[i]);
        if (loaded < 0)
            return -1;
        num_faces += loaded;
    }
    return num_faces;
}

#else

int xvg_font_face_cache_load_file(xvg_font_face_cache_t *cache, const char *filename)
{
    errno = ENOTSUP;
    return -1;
}

int xvg_font_face_cache_load_dir(xvg_font_face_cache_t *cache, const char *dirname)
{
    errno = ENOTSUP;
    return -1;
}

int xvg_font_face_cache_load_sys(xvg_font_face_cache_t *cache)
{
    errno = ENOTSUP;
    return -1;
}

#endif // XVG_DISABLE_FONT_FACE_CACHE_LOAD
