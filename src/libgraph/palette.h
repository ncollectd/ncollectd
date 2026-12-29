/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "libxvg/xvg.h"

typedef struct {
    size_t num;
    xvg_color_t *ptr;
    /* the colors are the ends of a scale, not a list */
    bool scale;
} graph_palette_t;

/* Parse a color: a name, #rgb, #rrggbb, #rrggbbaa, rgb() or hsl(). The digits in
 * hexadecimal have their #. */
int graph_color_parse(const char *str, xvg_color_t *color);

/* The text is a color in hexadecimal without its #, as ff0000 or 111: it is not a color,
 * and the message of the error can say what it needs */
bool graph_color_without_hash(const char *str);

/* The colors of a palette that have a number: from 1 to this one, of two digits. A
 * number of three is not one of them, as 111 that can be a gray without its #. */
#define GRAPH_PALETTE_NUMBER_MAX 99

/* The number of a color of the palette that the text is, from 1, or 0 if it is not one */
int graph_palette_number(const char *str);

/* Parse the name of a palette or a list of colors separated by spaces, that can be
 * inside the parentheses of a color as rgb(1, 2, 3). errbuf can be NULL. */
int graph_palette_parse(graph_palette_t *palette, const char *value, char *errbuf);

void graph_palette_reset(graph_palette_t *palette);

/* Times that the colors of a palette that is a list are used, every time with
 * other tone */
#define GRAPH_PALETTE_ROUNDS 4

/* Color n of the total that are used in the palette: black if it has no colors */
xvg_color_t graph_palette_color(const graph_palette_t *palette, size_t n, size_t total);
