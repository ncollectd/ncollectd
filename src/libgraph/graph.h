/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "libxvg/xvg.h"

/* A time, in milliseconds since 1970 in UTC, or a duration in milliseconds. It has a
 * sign: the times before 1970 are negative. */
typedef int64_t graph_ms_t;

#define GRAPH_MS_PER_S 1000
/* No time: what the functions that make one return when they can not */
#define GRAPH_MS_NONE INT64_MIN

typedef enum {
    GRAPH_CF_AVERAGE = 0,    /* how the values of an element are joined in the legend */
    GRAPH_CF_MINIMUM,
    GRAPH_CF_MAXIMUM,
    GRAPH_CF_LAST
} cf_t;

#define GRAPH_ALTYGRID           0x01    /* use alternative y grid algorithm */
#define GRAPH_ALTAUTOSCALE       0x02    /* use alternative algorithm to find lower and upper bounds */
#define GRAPH_ALTAUTOSCALE_MIN   0x04    /* use alternative algorithm to find lower bounds */
#define GRAPH_ALTAUTOSCALE_MAX   0x08    /* use alternative algorithm to find upper bounds */
#define GRAPH_NOLEGEND           0x10    /* use no legend */
#define GRAPH_NOMINOR            0x20    /* Turn off minor gridlines */
#define GRAPH_ONLY_GRAPH         0x40    /* use only graph */
#define GRAPH_FORCE_RULES_LEGEND 0x80    /* force printing of HRULE and VRULE legend */

#define GRAPH_FORCE_UNITS_SI     0x100   /* force use of SI units in Y axis (no effect in linear graph, SI instead of E in log graph) */

#define GRAPH_FULL_SIZE_MODE     0x200   /* -width and -height indicate the total size of the image */
#define GRAPH_FORCE_UTC_TIME     0x1000  /* Work in UTC timezone instead of localtime */


typedef enum {
    TMT_MILLISECOND = 0,
    TMT_SECOND,
    TMT_MINUTE,
    TMT_HOUR,
    TMT_DAY,
    TMT_WEEK,
    TMT_MONTH,
    TMT_YEAR
} tmt_t;

enum grc_en {
    GRC_CANVAS = 0,
    GRC_BACK,
    GRC_SHADEA,
    GRC_SHADEB,
    GRC_GRID,
    GRC_MGRID,
    GRC_FONT,
    GRC_ARROW,
    GRC_AXIS,
    GRC_FRAME,
    GRC_MAX
};

#define GRAPH_MGRIDWIDTH 0.6
#define GRAPH_GRIDWIDTH  0.4

typedef enum {
    GF_GPRINT = 0,  /* value in the legend, of the element vidx */
    GF_COMMENT,
    GF_HRULE,
    GF_VRULE,
    GF_LINE,
    GF_AREA,
    GF_TICK,
    GF_TEXTALIGN,
    GF_BAND,     /* horizontal band, from yrule to yrule_high */
    GF_COLORBAR, /* the colors of a heatmap in the legend, as wide as its text */
    GF_STATE     /* a state of a state timeline: it is only in the legend */
} gf_t;

typedef enum {
    GRAPH_TXA_LEFT = 0,
    GRAPH_TXA_RIGHT,
    GRAPH_TXA_CENTER,
    GRAPH_TXA_JUSTIFIED
} txa_t;

enum text_prop_en {
    TEXT_PROP_DEFAULT = 0,  /* default settings */
    TEXT_PROP_TITLE,    /* properties for the title */
    TEXT_PROP_AXIS,     /* for the numbers next to the axis */
    TEXT_PROP_UNIT,     /* for the vertical unit description */
    TEXT_PROP_LEGEND,   /* for the legend below the graph */
    TEXT_PROP_WATERMARK, /* for the little text to the side of the graph */
    TEXT_PROP_MAX
};

typedef enum {
    GRAPH_GFX_H_NULL = 0,
    GRAPH_GFX_H_LEFT,
    GRAPH_GFX_H_RIGHT,
    GRAPH_GFX_H_CENTER
} gfx_h_align_t;

typedef enum {
    GRAPH_GFX_V_NULL = 0,
    GRAPH_GFX_V_TOP,
    GRAPH_GFX_V_BOTTOM,
    GRAPH_GFX_V_CENTER
} gfx_v_align_t;

enum legend_pos {
    GRAPH_NORTH = 0,
    GRAPH_WEST,
    GRAPH_SOUTH,
    GRAPH_EAST
};

enum legend_direction {
    GRAPH_TOP_DOWN = 0,
    GRAPH_BOTTOM_UP,
    GRAPH_BOTTOM_UP2
};

typedef struct text_prop_t {
    float size;
    char  **font;
    char  *font_desc;
} text_prop_t;

typedef struct {
    double minsec;  /* minimum sec per pix */
    long   length;  /* number of secs on the image */
    tmt_t  gridtm;  /* grid interval in what ? */
    long   gridst;  /* how many whats per grid */
    tmt_t  mgridtm; /* label interval in what ? */
    long   mgridst; /* how many whats per label */
    tmt_t  labtm;   /* label interval in what ? */
    long   labst;   /* how many whats per label */
    long   precis;  /* label precision -> label placement */
    char  *stst;   /* strftime string */
} xlab_t;

typedef struct {  /* y axis grid scaling info */
    double gridstep;
    int    labfact;
    int    labwidth;    /* of the numbers of the alternative grid */
    int    labprecision;
} ygrid_scale_t;

/* sensible y label intervals ...*/

typedef struct ylab_t {
    double grid;     /* grid spacing */
    int    lfac[4];  /* associated label spacing */
} ylab_t;

enum value_formatter_en {
    VALUE_FORMATTER_NUMERIC,    /* printf */
    VALUE_FORMATTER_TIMESTAMP,  /* strftime */
    VALUE_FORMATTER_DURATION,   /* graph_strfduration */
};

/* this structure describes the elements which can make up a graph.
   because they are quite diverse, not all elements will use all the
   possible parts of the structure. */

/* A legend has 200 characters at most, of 4 bytes at most in UTF-8, the place of the
 * mark of its color and a control code; a format, the name of a value and one of 64. */
#define GRAPH_LEGEND_SIZE 1024
#define GRAPH_FORMAT_SIZE 128

/* a unit like B, b/s or % */
#define GRAPH_UNIT_SIZE 16

/* The unit of the values of an axis, as it is written after them: the one of the left
 * axis is in the image, in its fields unit*, and the one of the right axis is this */
typedef struct {
    char   text[GRAPH_UNIT_SIZE];   /* after the prefix */
    long   base;        /* of the prefixes: 1000 or 1024 */
    int    whole;       /* there are no prefixes for less than one */
    int    parts;       /* there are no prefixes for more than one */
    int    apart;       /* the prefix is apart from the text, that is a word */
    int    no_prefix;   /* there are no prefixes */
    double factor;      /* the values by it are the ones that are written */
} graph_unit_t;

/* Lines of a title: the ones that it has written, and the ones that are made when it
 * is wider than the image */
#define GRAPH_MAX_IMAGE_TITLE_LINES 3
#define GRAPH_MAX_IMAGE_TITLE_LINES_AUTO 2

typedef struct {
    gf_t      gf;       /* graphing function */

    long      vidx;      /* item reference */

    bool      stack;      /* drawn over the element stack_over, that is before it */
    long      stack_over;
    double    stack_sum;  /* for graph_data_proc: the sum in the pixel */

    cf_t cf;      /* consolidation function of a value of the legend, and in an item
                     with data how the values of the steps of a pixel are joined */
    xvg_color_t col;    /* graph color */
    char      format[GRAPH_FORMAT_SIZE];  /* format for GPRINT */
    /* GF_GPRINT without a format of its own: format is the name of the value, that is
       written with the unit of the axis in columns of the same width */
    int       stat_auto;
    int       stat_prefix;  /* with the prefixes of the unit: k, M ... */
    int       stat_end;     /* it is the last one of its row */
    char      legend[GRAPH_LEGEND_SIZE];  /* legend, that can end with a control code */
    char      text[GRAPH_LEGEND_SIZE];    /* the legend as it is drawn, set when it is placed */
    double    leg_x, leg_y; /* location of legend */
    double    yrule;    /* value for y rule line, lower limit of a band, height of a tick */
    bool      rule_hidden; /* the legend of the rule, out of the graph, was not placed */
    double    yrule_high; /* upper limit of a band */
    /* An element of the right axis: its values are the ones of that axis, and it is
     * drawn where they are in the left one, that is the only scale of the graph. The data
     * are not changed, they are the ones of the legend: the values of the pixels are. */
    int       right;
    double    right_yrule;      /* the values of a rule or of a band, as they were written: */
    double    right_yrule_high; /* yrule and yrule_high are set by graph_data_proc */
    graph_ms_t xrule;   /* time for x rule line */

    /* the data of the element, a value for every step */
    graph_ms_t start, end;  /* times of the first data element and after the last one */
    graph_ms_t step;    /* time between samples */
    long      data_first;   /* the data is of this element, that frees it */
    double   *data;     /* the values */
    double   *p_data;   /* processed data, xsize elements */
    double    linewidth;    /* linewidth */

    /* dashed line stuff */
    int      dash;     /* boolean, draw dashed line? */
    float   *p_dashes; /* pointer do dash array which keeps the lengths of dashes */
    int      ndash;    /* number of dash segments */
    float    offset;   /* dash offset along the line */


    txa_t  txtalign;   /* change default alignment strategy for text */
} graph_item_t;

typedef enum {
    HEATMAP_COLOR_LINEAR = 0,
    HEATMAP_COLOR_SQRT,
    HEATMAP_COLOR_LOG
} heatmap_color_scale_t;

/* The cells of a heatmap: a row for every bucket of values and a column for every
 * step of time. */
typedef struct {
    size_t    rows, cols;
    double   *cells;        /* rows * cols values, the first row is the lowest one;
                               NAN: the cell is not drawn */
    double   *bounds;       /* rows + 1 limits of the rows in the axis of values, or
                               NULL: the rows have a name and the same height */
    char    **labels;       /* names of the rows if they have no bounds */
    bool      named_rows;   /* the rows are the series by a label, not buckets of values:
                               without data neither has bounds. The names are where the
                               axis has its numbers: it is drawn without grid, nor
                               logarithmic, and with the place of the longest name */
    int       labels_width; /* characters of the longest name, at least 1 */
    bool      label_at_edge;    /* the name is the upper limit of the row */
    char     *notice;       /* a text for the legend, NULL: none */
    size_t    colors_num;
    xvg_color_t *colors;    /* from the lowest value to the highest */
    heatmap_color_scale_t color_scale;
    double    color_min, color_max; /* values of the first and of the last color */
    double    gap;          /* pixels between the cells */
    cf_t      cf;           /* how the steps that are in the same pixel are joined */
    bool      not_positive; /* it has values that are not over zero, that are not counted
                               in a logarithmic axis */
} graph_heatmap_t;

/* The rows of a state timeline, with a state in every step of time */
typedef struct {
    size_t    rows, cols;
    int      *cells;        /* rows * cols indexes of the states, the first row is the
                               lowest one; -1: it has no state, and it is not drawn */
    char    **labels;       /* names of the rows */
    int       labels_width; /* characters of the longest name, at least 1 */
    size_t    states_num;
    char    **states;       /* names of the states, in the order of the legend */
    xvg_color_t *colors;    /* of every state */
    double    height;       /* part of the height of the row that is drawn */
    bool      show_value;   /* write the name of the state where it fits */
} graph_states_t;

/* configuration of graph */
typedef struct {

    long      xsize, ysize; /* graph area size in pixels */
    xvg_color_t graph_col[GRC_MAX];  /* real colors for the graph */
    text_prop_t text_prop[TEXT_PROP_MAX];  /* text properties */
    char      *ylegend; /* legend along the yaxis */
    char      *title;   /* title for graph */
    char      *watermark;

    int       draw_x_grid;  /* no x-grid at all */
    int       draw_y_grid;  /* no y-grid at all */
    unsigned int draw_3d_border; /* size of border in pixels, 0 for off */
    unsigned int dynamic_labels; /* pick the label shape according to the line drawn */
    float     grid_dash[2];
    xlab_t    xlab_user;    /* user defined labeling for xaxis */
    char      *week_format; /* strftime format of the labels of weeks, NULL: the default */
    int       graph_mono;   /* draw the shapes without smoothing */
    int       font_mono;    /* draw the texts without smoothing */
    double    font_smoothing_threshold; /* and the ones up to this size */
    double    second_axis_scale; /* relative to the first axis (0 to disable) */
    double    second_axis_shift; /* how much is it shifted vs the first axis */
    int       second_axis_auto;  /* set by graph_def_check: there are elements in the right
                                    axis and no factor. graph_data_proc sets the scale,
                                    with the values of both axes */
    graph_unit_t right_unit;     /* set by graph_def_check: the unit of the right axis.
                                    Without one it has the prefixes of the left one. */
    char      *second_axis_legend; /* label to put on the second axis */
    char      *second_axis_format; /* format for the numbers on the second axis */
    enum value_formatter_en second_axis_formatter;  /* How to format axis values */
    char      *primary_axis_format; /* format for the numbers on the primary axis */
    enum value_formatter_en primary_axis_formatter; /* How to format axis values */
    double    ygridstep;    /* user defined step for y grid */
    int       ylabfact; /* every how many y grid shall a label be written ? */
    graph_ms_t start, end;  /* what time does the graph cover */
    graph_ms_t step;    /* the time between the values of the data */
    /* the limits of the left axis that were set, NAN: the ones of the data */
    double    minval_set, maxval_set;
    /* the limits of the drawing: graph_prepare makes them from the ones set */
    double    minval, maxval;
    int       rigid;    /* do not expand range even with values outside */
    int       allow_shrink; /* less "rigid" --rigid */
    ygrid_scale_t ygrid_scale;  /* calculated y axis grid info */
    int       slopemode;    /* connect the dots of the curve directly, not using a stair */
    enum legend_pos legendposition; /* the position of the legend: north, west, south or east */
    enum legend_direction legenddirection; /* The direction of the legend topdown or bottomup */
    int       logarithmic;  /* scale the yaxis logarithmic */

    /* status information */
    long      xorigin, yorigin; /* where is (0,0) of the graph */
    long      xOriginLegendY, yOriginLegendY; /* where is the origin of the y legend */
    long      xOriginLegendY2, yOriginLegendY2; /* where is the origin of the second y legend */
    long      xOriginLegend, yOriginLegend; /* where is the origin of the legend */
    long      ximg, yimg;   /* total size of the image */
    /* in full size mode xsize and ysize are changed to the graph area: the size of
       the image that was set, and the area that was made with it */
    long      full_xsize, full_ysize;
    long      full_xmain, full_ymain;
    long      legendwidth, legendheight; /* the calculated height and width of the legend */
    double    zoom;
    double    magfact;  /* numerical magnitude */
    long      base;     /* 1000 or 1024 depending on what we graph */
    char      unit[GRAPH_UNIT_SIZE]; /* unit of the values, after the prefix */
    int       unit_whole;   /* it has no parts: there are no prefixes for less than one */
    int       unit_parts;   /* it has only parts: there are no prefixes for more than one,
                               as the ones of the seconds, that have no kiloseconds */
    int       unit_apart;   /* the prefix is apart from the unit, that is a word and not a
                               symbol: 1.5 k errors, not 1.5 kerrors */
    double    unit_factor;  /* the values by it are the ones of the unit that is written:
                               0.001 for the milliseconds, that are written as seconds, and
                               100 for the ratios, that are written as percentages */
    char      unit_raw[GRAPH_UNIT_SIZE]; /* unit of the values as they are, where they are
                                            written without the factor: ms */
    char      symbol;   /* magnitude symbol for y-axis, '?' beyond the prefixes */
    int       viewdigits; /* power of the base of the prefix of the y-axis */
    double    viewfactor;   /* how should the numbers on the y-axis be scaled for viewing ?
                               In float it was infinite or zero beyond 1e38 or 1e-38 */
    int       unitsexponent;    /* power of 10 of the numbers of the y-axis, from -24 to 24:
                                   9999 is the one of the values */
    int       unitslength;  /* width of the yaxis labels */
    int       grid_unitslength; /* set by graph_prepare: the width that the labels of the
                                   alternative grid need, 0 without it. It does not change
                                   unitslength */
    int       unit_length;  /* set by graph_def_check: the characters of the unit after the
                               prefix, that the labels have more than unitslength */
    bool      unit_no_prefix; /* set by graph_def_check: the unit has no prefixes, and
                                 without unitsexponent it is 0 */
    int       labels_needed; /* set by graph_draw: the characters that the labels of the
                                left axis need, if they are more than the ones of the
                                options. 0: the ones of the options */
    int       forceleftspace;   /* do not kill the space to the left of the y-axis if there is no grid */

    int       extra_flags;  /* flags for boolean options */
    /* data elements */

    long      items_num;    /* number of items */
    graph_item_t *items;    /* what is drawn and what is in the legend, in order */
    graph_heatmap_t *heatmap;   /* NULL: it is not a heatmap */
    graph_states_t *states;     /* NULL: it is not a state timeline */
    int       no_data;  /* set by graph_prepare: the queries have nothing to draw (1), or
                           in a logarithmic axis they have no value over zero (2) */
    double y_pixie; /* scale for Y (see graph_ytr() for reference) */
    long prepared_xsize; /* set by graph_prepare: the width of the values of the pixels of
                            the items, that graph_paint needs to be xsize */
} graph_image_t;

typedef struct {
    char **lines;   /* every one in its own memory, and a NULL after the last */
    int count;
    bool failed;    /* there was no memory for the lines, and there are none */
} graph_title_t;

void graph_image_init(graph_image_t *im);
void graph_image_free(graph_image_t *im);
/* Remove the items, for the image to be built again */
void graph_items_reset(graph_image_t *im);
/* Set again the limits of the values that were set, if the last drawing changed them */
void graph_limits_restore(graph_image_t *im);
void graph_heatmap_free(graph_heatmap_t *heatmap);
void graph_states_free(graph_states_t *states);
int graph_item_alloc(graph_image_t *im);


/* An image is drawn in three steps, that can be done again: the place of its parts,
 * the limits and the grid of the values, that need the size of the graph area, and
 * the drawing. On error the first two leave a message in errbuf, of GRAPH_ERROR_SIZE
 * bytes, and the drawing fails only without memory, or if the graph area is not the one
 * of the last graph_prepare. The drawing changes the values of the pixels:
 * graph_prepare has to be before every graph_paint. graph_prepare checks
 * what the drawing needs: an end after the start, a graph area, a step in the items with
 * data, a base of 1000 or 1024, limits over zero in a logarithmic axis, and grids of
 * values and of time with units and steps that fit in the pixels. The
 * three use the locale C for the numbers, and leave the one of the thread as it was. */
int graph_size_location(graph_image_t *im, xvg_font_face_cache_t *font_face_cache, int elements,
                        char *errbuf);
int graph_prepare(graph_image_t *im, char *errbuf);
int graph_paint(graph_image_t *im, xvg_canvas_t *canvas);

