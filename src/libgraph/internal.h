/* SPDX-License-Identifier: GPL-2.0-only */
/* SPDX-FileCopyrightText: Copyright by Tobi Oetiker, 1997-2019 */
#pragma once

/* What the files of libgraph share to draw a graph. It is not for the programs that
 * use the library: they have graph.h, template.h and build.h. */

#include "config.h"

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <limits.h>
#include <ctype.h>
#include <sys/stat.h>
#include <time.h>
#include <math.h>
#include <float.h>
#include <locale.h>

#define DIM(x) (sizeof(x)/sizeof(x[0]))

/* angle of the labels of the axes of values */
#define GRAPH_YLEGEND_ANGLE 90.0

#include "libxvg/xvg.h"
#include "libgraph/graph.h"
#include "libgraph/error.h"
#include "libgraph/parsetime.h"

/* the fonts of the texts, the first one that there is */
#ifndef DEFAULT_FONT
#define DEFAULT_FONT (char*[]){"DejaVu Sans Mono","Bitstream Vera Sans Mono","monospace","Courier", NULL}
#endif

/* A format of printf or strftime that is not a literal, as the ones of the templates:
 * the compiler can not check it, it was when it was set */
#define GRAPH_FORMAT_CHECKED_BEGIN                                  \
    _Pragma("GCC diagnostic push")                                  \
    _Pragma("GCC diagnostic ignored \"-Wformat-nonliteral\"")
#define GRAPH_FORMAT_CHECKED_END _Pragma("GCC diagnostic pop")

#define GRAPH_DEFAULT_TIMESTAMP_FMT "%Y-%m-%d %H:%M:%S"
#define GRAPH_DEFAULT_DURATION_FMT  "%H:%02m:%02s"

/* power prefixes, the one without prefix is graph_si_symbol[graph_si_symbcenter] */
#define GRAPH_SI_SYMBOLS 17
extern const char graph_si_symbol[GRAPH_SI_SYMBOLS];
extern const int graph_si_symbcenter;

/* locale.c: the public functions run with the locale C for the numbers, in the thread
 * that calls them, and they set again the one that it had */
locale_t graph_locale_enter(void);
void graph_locale_leave(locale_t old);
/* the public functions of graph.h without changing the locale, for the ones that did */
int graph_size_location_c(graph_image_t *im, xvg_font_face_cache_t *font_face_cache,
                          int elements, char *errbuf);
int graph_prepare_c(graph_image_t *im, char *errbuf);
/* The items have the data and the items that they read: 0, or -1 with a message */
int graph_items_check(const graph_image_t *im, char *errbuf);

/* The left axis that is drawn: the options of the image, with the unit applied by
 * graph_def_check, and with names in its rows (see graph_row_labels) without grid
 * nor logarithm and with the place of the names. The options are not changed. */
bool graph_axis_log(const graph_image_t *im);
bool graph_axis_y_grid(const graph_image_t *im);
bool graph_axis_left_space(const graph_image_t *im);   /* its place is kept without grid */
int graph_axis_labels_length(const graph_image_t *im);  /* characters of its labels */
int graph_axis_units_exponent(const graph_image_t *im); /* 9999: the one of the values */
int graph_paint_c(graph_image_t *im, xvg_canvas_t *canvas);

/* The names of the rows, that are where the axis has its numbers: the ones of a heatmap
 * with named_rows and of a state timeline. num is 0 without data. It returns false if
 * the axis is of values. */
typedef struct {
    char **labels;  /* the first one is of the lowest row */
    size_t num;
    int width;      /* characters of the longest name */
    bool at_edge;   /* the name is at the upper limit of the row, not in its middle */
} graph_row_labels_t;
bool graph_row_labels(const graph_image_t *im, graph_row_labels_t *rows);

/* draw.c */
/* The conversion of the text after the number in a format that is checked: 0 if it has
 * none, 's' or 'S'. The %S is changed to %s, that printf writes with a text. */
int graph_format_prefix(char *format);
size_t graph_utf8_chars(const char *str);
size_t graph_utf8_cut(char *dst, size_t size, const char *src, size_t max);
/* The width of the labels of the left axis that can be set by hand, in characters */
#define GRAPH_LABELS_WIDTH_MAX 100
/* The characters of the name of a row, without that width */
#define GRAPH_ROW_NAME_MAX 24
char *graph_row_label(const graph_image_t *im, const char *name, const char *unit);
void graph_line(xvg_canvas_t *canvas, float x0, float y0, float x1, float y1, double width, xvg_color_t *color);
void graph_dashed_line(xvg_canvas_t *canvas, float x0, float y0, float x1, float y1, float width, xvg_color_t *color, float *dashes, int ndashes, float dashoffset);
int graph_fonts_load(const graph_image_t *im, xvg_font_face_cache_t *cache);
float graph_text_width(xvg_font_face_cache_t *cache, char **font_family, float font_size,
                       const char *text);
void graph_text(const graph_image_t *im, xvg_canvas_t *canvas, float x, float y, xvg_color_t *color,
                char **font_family, float font_size, float angle, gfx_h_align_t h_align,
                gfx_v_align_t v_align, const char *text);

/* scale.c */
double graph_xtr(const graph_image_t *im, graph_ms_t mytime);
double graph_ytr(graph_image_t *im, double value);
int graph_log_major_exp(int exp, int exfrac);

/* Add an item of that kind, the last one, that is its own data: NULL without memory */
graph_item_t *graph_item_add(graph_image_t *im, gf_t gf);
#define GRAPH_SI_SYMBOL_SIZE 16
bool graph_si_prefix(long base, int sindex, char *buf, size_t size);
bool graph_auto_scale(graph_image_t *im, double *value, char *symbol_buf, size_t symbol_size,
                      double *magfact);
/* The unit of the left axis or of the right one, the text of a unit after a prefix, and
 * the prefix of a value of that unit */
graph_unit_t graph_axis_unit(const graph_image_t *im, bool right);
void graph_unit_text(const graph_unit_t *unit, const char *prefix, char *buf, size_t size);
bool graph_unit_scale(const graph_unit_t *unit, double *value, char *symbol_buf,
                      size_t symbol_size, double *magfact);
/* Where a value of the right axis is in the left one, that is the scale of the graph */
double graph_right_to_left(const graph_image_t *im, double value);
/* The prefix of the values of the left axis and its limits made round, after
 * graph_data_proc: the last part of the limits of the axis */
void graph_axis_limits(graph_image_t *im);
void graph_si_unit(graph_image_t *im);
/* The power of base of a prefix, limited for it to be a number that is not zero nor
 * infinite; beyond graph_si_symbol it has no symbol */
double graph_scale_digits(long base, double digits);
void graph_expand_range(graph_image_t *im);
int graph_calc_horizontal_grid(graph_image_t *im);  /* 0, or -1 if it can not be drawn */

/* data.c */
bool graph_almost_equal(double a, double b, int max_ulps);
double graph_join_steps(const double *data, size_t num, cf_t cf);
int graph_data_proc(graph_image_t *im, char *errbuf);

/* timeaxis.c */
/* The grid of time set by hand can be drawn in width pixels from start to end: 0, or -1
 * with a message in errbuf */
int graph_time_grid_check(const graph_image_t *im, graph_ms_t start, graph_ms_t end,
                          long width, char *errbuf);
/* The first line of a grid of time, at start or before it, and the next one: they
 * return GRAPH_MS_NONE if it can not be made */
graph_ms_t graph_time_grid_first(graph_ms_t start, tmt_t baseint, long basestep, int utc);
graph_ms_t graph_time_grid_next(graph_ms_t current, tmt_t baseint, long basestep, int utc);
int graph_strfduration(char *const dest, const size_t destlen, const char *const fmt, const double duration);
/* The date of a unix time in seconds, that can have a part of a second, and its
 * milliseconds (ms can be NULL) */
bool graph_timestamp_to_tm(struct tm *tm, long *ms, double timestamp, int utc);
/* strftime with %L, the milliseconds with three digits. The format has less than
 * GRAPH_STRFTIME_FORMAT_MAX bytes with them: a longer one makes an empty text. */
#define GRAPH_STRFTIME_FORMAT_MAX 512
size_t graph_strftime(char *dst, size_t size, const char *format, const struct tm *tm, long ms);
void graph_vertical_grid(graph_image_t *im, xvg_canvas_t *canvas);

/* legend.c */
void graph_print_calc(graph_image_t *im);
int graph_leg_place(graph_image_t *im, xvg_font_face_cache_t* cache, int calc_width, char *errbuf);
/* Some hrule is in the graph, or out of it, and its legend was placed as it was not */
bool graph_leg_rules_changed(const graph_image_t *im);

/* grid.c */
int graph_left_labels_length(graph_image_t *im, xvg_font_face_cache_t *cache);
void graph_axis_paint(graph_image_t *im, xvg_canvas_t *canvas);
graph_title_t graph_title_split(const graph_image_t *im, xvg_font_face_cache_t *cache);
void graph_title_free(graph_title_t *title);
int graph_grid_paint(graph_image_t *im, xvg_canvas_t *canvas);
void graph_row_labels_paint(graph_image_t *im, xvg_canvas_t *canvas);

/* build_heatmap.c: the part of graph_build of a heatmap, after it reset the image */
#include "libgraph/build.h"

/* The steps of graph_t with a definition and its series. The definition has to be
 * checked with graph_def_check. graph_def_resolve: series has to be initialized, empty
 * or with the series of a resolve before, that are freed; on error it is left empty and
 * def->im keeps the times of the resolve before. graph_def_build: the series have to be
 * the ones of the last resolve of def. */
int graph_def_resolve(graph_def_t *def, const graph_source_t *source, graph_series_t *series,
                      char *errbuf);
int graph_def_build(graph_def_t *def, graph_series_t *series, char *errbuf);
xvg_surface_t *graph_def_draw(graph_def_t *def, xvg_font_face_cache_t *font_face_cache,
                              bool svg, char *errbuf);
int graph_build_heatmap(graph_def_t *def, graph_series_t *series, char *errbuf);
/* The step of a definition, a duration or a number of seconds, in milliseconds: -1 with
 * a message if it is not one of a millisecond at least */
int graph_step_parse(const char *str, graph_ms_t *step, char *errbuf);
/* How the steps of an element that are in the same pixel are joined */
cf_t graph_elem_cf(const graph_def_t *def, const graph_elem_t *elem);
/* Set the legend of an item with a box of its color */
void graph_set_legend(graph_item_t *item, const char *text, size_t width, bool end_row);
/* The position of a text in the list, or its number of texts if it is not in it */
size_t graph_strings_index(const graph_strings_t *strings, const char *str);

/* build_state.c: the same of a state timeline. The series are not changed. */
int graph_build_states(graph_def_t *def, const graph_series_t *series, char *errbuf);

/* heatmap.c */
void graph_heatmap_prepare(graph_image_t *im);
void graph_heatmap_paint(graph_image_t *im, xvg_canvas_t *canvas);
xvg_color_t graph_heatmap_color(const graph_heatmap_t *heatmap, double value);

/* state.c */
void graph_states_prepare(graph_image_t *im);
void graph_states_paint(graph_image_t *im, xvg_canvas_t *canvas);

/* timeseries.c */
void graph_paint_hrule(graph_image_t *im, graph_item_t *item, xvg_canvas_t *canvas);
void graph_paint_band(graph_image_t *im, graph_item_t *item, xvg_canvas_t *canvas);
void graph_paint_vrule(graph_image_t *im, graph_item_t *item, xvg_canvas_t *canvas);
void graph_paint_tick(graph_image_t *im, graph_item_t *item, xvg_canvas_t *canvas);
void graph_paint_line(graph_image_t *im, graph_item_t *item, xvg_canvas_t *canvas);
int graph_paint_area(graph_image_t *im, graph_item_t *item, xvg_canvas_t *canvas);
