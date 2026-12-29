// SPDX-License-Identifier: GPL-2.0-only

#include "ncollectd.h"
#include "libutils/common.h"

#include "libgraph/palette.h"
#include "libgraph/internal.h"
#include "libgraph/error.h"

/* Palettes. The colors are used in the order that they have, the one of the
 * default palette keeps apart the neighbours also for color blind people. */
static const struct {
    const char *name;
    bool scale;
    const char *colors;
} palettes[] = {
    {"default",   false, "#257de0 #f47230 #00b894 #f2a600 #ee7fac #008a17 #6a4ce2 #ec4647"},
    {"classic",   false, "#0000ff #00e000 #ff0000 #ffb000 #ff00ff #a000a0 #00c0c0 #000000"},
    {"tableau",   false, "#4e79a7 #f28e2b #e15759 #76b7b2 #59a14f #edc948 #b07aa1 #ff9da7 "
                         "#9c755f #bab0ac"},
    {"okabe-ito", false, "#0072b2 #e69f00 #009e73 #cc79a7 #56b4e9 #d55e00 #f0e442 #000000"},
    {"blues",     true,  "#84b9f3 #0e3d7e"},
    {"oranges",   true,  "#f9b48f #8a3208"},
    {"greens",    true,  "#7fcf8b #00500d"},
    {"heat",      true,  "#f2a600 #ec4647 #5c1a3c"},
};
/* A color in hexadecimal has its #, that in YAML needs quotes. Without it the digits
 * were a color with six or eight of them and not with three, where 111 was the number of
 * a color of the palette, and a word like decade was a color. */
static int graph_color_parse_c(const char *str, xvg_color_t *color)
{
    size_t len = strlen(str);

    return (len > 0) && (xvg_color_parse(color, str, -1) == (int)len) ? 0 : -1;
}

bool graph_color_without_hash(const char *str)
{
    size_t len = strlen(str);
    return ((len == 3) || (len == 4) || (len == 6) || (len == 8)) &&
           (strspn(str, "0123456789abcdefABCDEF") == len);
}


int graph_color_parse(const char *str, xvg_color_t *color)
{
    locale_t old = graph_locale_enter();
    int result = graph_color_parse_c(str, color);
    graph_locale_leave(old);
    return result;
}

int graph_palette_number(const char *str)
{
    size_t len = strlen(str);
    if ((len == 0) || (len > 2) || (strspn(str, "0123456789") != len))
        return 0;
    return atoi(str);
}

void graph_palette_reset(graph_palette_t *palette)
{
    free(palette->ptr);
    *palette = (graph_palette_t){0};
}

/* Length of the color at the start of the list: until a space that is not inside
 * parentheses, as the ones of rgb(1, 2, 3) */
static size_t color_length(const char *list)
{
    int depth = 0;
    size_t len = 0;
    for (; list[len] != '\0'; len++) {
        char c = list[len];
        if (c == '(')
            depth++;
        else if ((c == ')') && (depth > 0))
            depth--;
        else if ((depth == 0) && (strchr(" \t\n", c) != NULL))
            break;
    }
    return len;
}

/* The name of a palette or a list of colors separated by spaces */
static int graph_palette_parse_c(graph_palette_t *palette, const char *value, char *errbuf)
{
    graph_palette_t new = {0};
    const char *list = value;

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(palettes); i++) {
        if (strcasecmp(value, palettes[i].name) == 0) {
            list = palettes[i].colors;
            new.scale = palettes[i].scale;
            break;
        }
    }

    while (true) {
        list += strspn(list, " \t\n");
        size_t len = color_length(list);
        if (len == 0)
            break;
        char name[64];
        sstrnncpy(name, sizeof(name), list, len);

        xvg_color_t color = {0};
        if ((len >= sizeof(name)) || (graph_color_parse_c(name, &color) != 0)) {
            /* a text that is a color, wrong, is not one of the names of the palettes */
            if ((len < sizeof(name)) && graph_color_without_hash(name)) {
                graph_error(errbuf, "invalid color '%s' in the palette: a color in hexadecimal "
                                    "starts with #, that in YAML needs quotes", name);
            } else if ((list[0] == '#') || (memchr(list, '(', len) != NULL)) {
                graph_error(errbuf, "invalid color '%.*s' in the palette", (int) (len > 100 ? 100 : len),
                                     list);
            } else {
                int pos = graph_error(errbuf, "unknown palette or color '%.*s', the palettes are:",
                                               (int) (len > 100 ? 100 : len), list);
                for (size_t i = 0; i < STATIC_ARRAY_SIZE(palettes); i++)
                    pos += snprintf(errbuf + pos, GRAPH_ERROR_SIZE - pos, " %s",
                                             palettes[i].name);
            }
            graph_palette_reset(&new);
            return -1;
        }
        list += len;

        xvg_color_t *tmp = realloc(new.ptr, sizeof(*tmp) * (new.num + 1));
        if (tmp == NULL) {
            graph_error(errbuf, "out of memory");
            graph_palette_reset(&new);
            return -1;
        }
        new.ptr = tmp;
        new.ptr[new.num++] = color;
    }

    if (new.num == 0) {
        graph_error(errbuf, "the palette is empty");
        return -1;
    }

    graph_palette_reset(palette);
    *palette = new;
    return 0;
}

int graph_palette_parse(graph_palette_t *palette, const char *value, char *errbuf)
{
    /* the message is not wanted */
    char unused[GRAPH_ERROR_SIZE];
    if (errbuf == NULL)
        errbuf = unused;
    locale_t old = graph_locale_enter();
    int result = graph_palette_parse_c(palette, value, errbuf);
    graph_locale_leave(old);
    return result;
}

static xvg_color_t color_mix(xvg_color_t a, xvg_color_t b, float part)
{
    a.r += (b.r - a.r) * part;
    a.g += (b.g - a.g) * part;
    a.b += (b.b - a.b) * part;
    a.a += (b.a - a.a) * part;
    return a;
}

xvg_color_t graph_palette_color(const graph_palette_t *palette, size_t n, size_t total)
{
    /* a palette that is not parsed, or that was reset: black */
    if ((palette->num == 0) || (palette->ptr == NULL))
        return (xvg_color_t){0, 0, 0, 1};
    if (palette->scale && (palette->num > 1)) {
        double pos = total > 1 ? (double)(n % total) / (double)(total - 1) : 1.0;
        pos *= (double)(palette->num - 1);
        size_t i = (size_t)pos;
        if (i >= palette->num - 1)
            return palette->ptr[palette->num - 1];
        return color_mix(palette->ptr[i], palette->ptr[i + 1], (float)(pos - (double)i));
    }

    /* When there are no more colors they are used again darker and lighter */
    static const struct { float tone; float part; } rounds[GRAPH_PALETTE_ROUNDS] = {
        {0.0f, 0.0f}, {0.0f, 0.4f}, {1.0f, 0.5f}, {0.0f, 0.65f}
    };
    size_t round = (n / palette->num) % STATIC_ARRAY_SIZE(rounds);
    xvg_color_t color = palette->ptr[n % palette->num];
    xvg_color_t tone = {rounds[round].tone, rounds[round].tone, rounds[round].tone, color.a};
    return color_mix(color, tone, rounds[round].part);
}
