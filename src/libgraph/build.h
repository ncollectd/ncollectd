/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include "libgraph/template.h"

/* A graph is made for every request, from a template that is loaded once:
 *   graph_new      the template with the parameters, the times and the size of the
 *                  request (graph_view_t)
 *   graph_resolve  run the queries: the series with their legends and colors
 *   graph_build    make with them the elements of the image
 *   graph_draw     draw it
 *   graph_free
 * The template is not changed: several threads can make graphs of it at the same time.
 * What graph_resolve returns does not depend on how it is drawn. */

/* A series of the result of the query of an element */
typedef struct {
    size_t elem;        /* index of the element in the definition */
    char *legend;
    double *data;       /* NAN: the step has no value */
    size_t num;
    xvg_color_t color;
    bool has_color;
    uint64_t group;     /* in a heatmap with a label and in a state timeline: the series
                           of the same group differ only in that label, as the buckets of
                           a histogram or the states of a metric. It is a hash of the
                           name and of the other labels. */
    char *state;        /* in a state timeline: the state that the series is of, and
                           legend is the name of its row. NULL: it has not the label.
                           A gauge with state.values has a series for every state, as
                           the ones of a state set. */
} graph_serie_t;

typedef struct {
    size_t num;
    graph_serie_t *ptr;
} graph_series_t;

void graph_series_reset(graph_series_t *series);

/* What a request changes of the template. The fields that are NULL or 0 keep the value
 * of the template, and utc with -1: its 0 is the local time zone. It is initialized with
 * GRAPH_VIEW_INIT, not with zeros, that would set the local time zone in a template
 * that has utc. A width or a height that are not 0 have to be valid sizes. */
typedef struct {
    graph_pairs_t params;   /* values of the parameters: one that is several times has
                               several values */
    const char *start;      /* times, as in the template */
    const char *end;
    const char *step;
    const char *title;
    long width;             /* of the graph area, in pixels */
    long height;
    double zoom;
    int utc;                /* 1: the times are in UTC, 0: in the local time zone */
    bool svg;               /* the image is SVG, not of pixels */
} graph_view_t;

#define GRAPH_VIEW_INIT ((graph_view_t){.utc = -1})

/* A graph of a request: the definition with the values of the request, its series and
 * its image. They can be read; they are changed only by the functions of libgraph. */
typedef struct {
    graph_def_t def;
    graph_series_t series;
    bool svg;
    bool resolved;
} graph_t;

/* The graph of a template with the values of a request. NULL on error, with a message
 * in errbuf: a parameter without value, or a value that is not valid in the template. */
graph_t *graph_new(const graph_template_t *tpl, const graph_view_t *view, char *errbuf);

/* The graph of a definition that is not of a template, as the one of some queries made
 * with graph_def_elem_append. The definition is taken: def is left as graph_def_init
 * leaves it, also on error, with memory of its own that graph_def_reset frees. The
 * parameters of the view are not used. */
graph_t *graph_new_def(graph_def_t *def, const graph_view_t *view, char *errbuf);

void graph_free(graph_t *graph);

/* Set the time range and run the queries. The first value of the series is the one of
 * the step that starts in def.im.start, and between them there are def.im.step
 * milliseconds.
 * It can be called again: the series of the resolve before are replaced, and the image
 * of a build before is removed: it is drawn without data until it is built again. On
 * error the graph has no series, and the times and the image of before. */
int graph_resolve(graph_t *graph, const graph_source_t *source, char *errbuf);

/* Make the elements of the image with the series of the last graph_resolve. The data of
 * the series of a graph of time series is taken: to build it again it has to be
 * resolved again. On error the series are left as they were, and the image has no
 * items: it is drawn without data. A graph that is not resolved, or whose last resolve
 * failed, is an error that leaves the image as it was. */
int graph_build(graph_t *graph, char *errbuf);

/* Draw the image in a new surface, of SVG or of pixels as the view said. The texts are
 * drawn with the fonts of the cache, as the ones of xvg_font_face_cache_load_sys: with
 * a cache without fonts the image has no texts, and it is not an error. It can be drawn
 * again, with the same result. A graph that was never resolved is an error. */
xvg_surface_t *graph_draw(graph_t *graph, xvg_font_face_cache_t *font_face_cache,
                          char *errbuf);
