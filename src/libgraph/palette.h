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

/* Parse a color: a name, #rgb, #rrggbb, #rrggbbaa, rrggbb, rgb() or hsl() */
int graph_color_parse(const char *str, xvg_color_t *color);

/* Parse the name of a palette or a list of colors separated by spaces, that can be
 * inside the parentheses of a color as rgb(1, 2, 3). errbuf can be NULL. */
int graph_palette_parse(graph_palette_t *palette, const char *value, char *errbuf);

void graph_palette_reset(graph_palette_t *palette);

/* Times that the colors of a palette that is a list are used, every time with
 * other tone */
#define GRAPH_PALETTE_ROUNDS 4

/* Color n of the total that are used in the palette: black if it has no colors */
xvg_color_t graph_palette_color(const graph_palette_t *palette, size_t n, size_t total);
