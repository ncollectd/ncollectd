// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright by Tobi Oetiker, 1997-2019
// SPDX-FileContributor: Tobi Oetiker

/* Image of a graph */

#include "libgraph/internal.h"

#include <pthread.h>

static const text_prop_t text_prop[TEXT_PROP_MAX] = {
    [TEXT_PROP_DEFAULT]   = {8.0, DEFAULT_FONT, NULL},
    [TEXT_PROP_TITLE]     = {11.0, DEFAULT_FONT, NULL},
    [TEXT_PROP_AXIS]      = {9.0, DEFAULT_FONT, NULL},
    [TEXT_PROP_UNIT]      = {8.0, DEFAULT_FONT, NULL},
    [TEXT_PROP_LEGEND]    = {8.0, DEFAULT_FONT, NULL},
    [TEXT_PROP_WATERMARK] = {5.5, DEFAULT_FONT, NULL},
};

static const xvg_color_t graph_col[GRC_MAX] = {
    [GRC_CANVAS] = {1.00, 1.00, 1.00, 1.00},
    [GRC_BACK]   = {0.95, 0.95, 0.95, 1.00},
    [GRC_SHADEA] = {0.81, 0.81, 0.81, 1.00},
    [GRC_SHADEB] = {0.62, 0.62, 0.62, 1.00},
    [GRC_GRID]   = {0.56, 0.56, 0.56, 0.75},
    [GRC_MGRID]  = {0.87, 0.31, 0.31, 0.60},
    [GRC_FONT]   = {0.00, 0.00, 0.00, 1.00},
    [GRC_ARROW]  = {0.50, 0.12, 0.12, 1.00},
    [GRC_AXIS]   = {0.12, 0.12, 0.12, 1.00},
    [GRC_FRAME]  = {0.00, 0.00, 0.00, 1.00}
};

static void graph_paint_setup(graph_image_t *im, xvg_canvas_t *canvas)
{

    xvg_canvas_save(canvas);
    xvg_canvas_move_to(canvas, 0, 0);
    xvg_canvas_line_to(canvas, 0, im->yimg);
    xvg_canvas_line_to(canvas, im->ximg, im->yimg);
    xvg_canvas_line_to(canvas, im->ximg, 0);
    xvg_canvas_set_color(canvas, &im->graph_col[GRC_BACK]);
    xvg_canvas_close_path(canvas);
    xvg_canvas_fill(canvas);
    xvg_canvas_restore(canvas);

    xvg_canvas_save(canvas);
    xvg_canvas_move_to(canvas, im->xorigin, im->yorigin);
    xvg_canvas_line_to(canvas, im->xorigin + im->xsize, im->yorigin);
    xvg_canvas_line_to(canvas, im->xorigin + im->xsize, im->yorigin - im->ysize);
    xvg_canvas_line_to(canvas, im->xorigin, im->yorigin - im->ysize);
    xvg_canvas_set_color(canvas, &im->graph_col[GRC_CANVAS]);
    xvg_canvas_close_path(canvas);
    xvg_canvas_fill(canvas);
    xvg_canvas_restore(canvas);
}

/* The limits that were set, not the ones that the last time were made with the data */
void graph_limits_restore(graph_image_t *im)
{
    im->minval = im->minval_set;
    im->maxval = im->maxval_set;
}

/* If some series has a value in the time of the graph, or the heatmap or the state
 * timeline has some row: 0.
 * Without them 1, and 2 if a logarithmic axis has values but none over zero. */
static int graph_no_data(const graph_image_t *im)
{
    if (im->heatmap != NULL)
        return im->heatmap->rows > 0 ? 0 : im->heatmap->not_positive ? 2 : 1;
    if (im->states != NULL)
        return im->states->rows > 0 ? 0 : 1;

    bool values = false;
    for (long i = 0; i < im->items_num; i++) {
        const graph_item_t *item = &im->items[i];
        if (((item->gf != GF_LINE) && (item->gf != GF_AREA) && (item->gf != GF_TICK)) ||
            (item->p_data == NULL))
            continue;
        for (long x = 0; x < im->xsize; x++) {
            if (isnan(item->p_data[x]))
                continue;
            if (!graph_axis_log(im) || (item->p_data[x] > 0))
                return 0;
            values = true;
        }
    }
    return values ? 2 : 1;
}

/* An empty graph is not one of values that are zero: it says that there is no data */
static void graph_paint_no_data(graph_image_t *im, xvg_canvas_t *canvas)
{
    if (!im->no_data)
        return;
    graph_text(im, canvas, (float)im->xorigin + (float)im->xsize / 2,
               (float)im->yorigin - (float)im->ysize / 2, &im->graph_col[GRC_FONT],
               im->text_prop[TEXT_PROP_TITLE].font, im->text_prop[TEXT_PROP_TITLE].size, 0.0,
               GRAPH_GFX_H_CENTER, GRAPH_GFX_V_CENTER,
               im->no_data == 2 ? "No data over zero for the logarithmic scale" : "No data");
}

/* What the legend and the drawing read of the items of an image that is not made by
 * graph_build: the data of the ones that have values, and the item that a stacked one
 * is over. The legend is placed before the image is prepared: it is checked in both. */
int graph_items_check(const graph_image_t *im, char *errbuf)
{
    for (long i = 0; i < im->items_num; i++) {
        const graph_item_t *item = &im->items[i];
        if ((item->data != NULL) && (!(item->step > 0) || !(item->end > item->start))) {
            graph_error(errbuf, "the data of the item %ld have no step or no time", i + 1);
            return -1;
        }
        /* the items whose values are of data read the ones of the item vidx: a line
         * without a value of its own, a tick and a value of the legend */
        bool series = (item->gf == GF_LINE) || (item->gf == GF_AREA) || (item->gf == GF_TICK);
        if ((item->gf == GF_GPRINT) || (series && ((item->gf == GF_TICK) || isnan(item->yrule)))) {
            if ((item->vidx < 0) || (item->vidx >= im->items_num) ||
                (im->items[item->vidx].data == NULL)) {
                graph_error(errbuf, "the item %ld has no data", i + 1);
                return -1;
            }
        }
        /* it is over an item that is before it and that has values in the pixels */
        if (series && item->stack) {
            gf_t under = (item->stack_over >= 0) && (item->stack_over < i)
                         ? im->items[item->stack_over].gf : GF_COMMENT;
            if ((under != GF_LINE) && (under != GF_AREA) && (under != GF_TICK)) {
                graph_error(errbuf, "the item %ld is stacked over an item that is not a line "
                                    "or an area before it", i + 1);
                return -1;
            }
        }
    }
    return 0;
}

/* What the drawing needs of an image that is not made by graph_build: the times, the
 * steps of the data, the size of the graph area, the base of the prefixes and the grids
 * that were set by hand */
static int graph_check(const graph_image_t *im, char *errbuf)
{
    if (!(im->end > im->start)) {
        graph_error(errbuf, "the end %lld ms is not after the start %lld ms", (long long)im->end,
                            (long long)im->start);
        return -1;
    }
    if ((im->xsize < 1) || (im->ysize < 1)) {
        graph_error(errbuf, "the graph area of %ldx%ld pixels is empty", im->xsize, im->ysize);
        return -1;
    }
    if (graph_items_check(im, errbuf) != 0)
        return -1;
    if ((im->heatmap != NULL) && (im->step <= 0)) {
        graph_error(errbuf, "the heatmap has no step");
        return -1;
    }
    /* the prefixes of the values are of one of them: other is a log(0) or a power of 1 */
    if ((im->base != 1000) && (im->base != 1024)) {
        graph_error(errbuf, "the base of the prefixes, %ld, is not 1000 or 1024", im->base);
        return -1;
    }
    /* the number of its lines is checked with the limits of the values */
    if (!isnan(im->ygridstep) && (!(im->ygridstep > 0) || !isfinite(im->ygridstep) ||
                                  (im->ylabfact < 1))) {
        graph_error(errbuf, "the grid of the left axis, every %g with a label every %d lines, "
                            "is not valid", im->ygridstep, im->ylabfact);
        return -1;
    }
    /* in full size mode the lines of the grid are of the width that was set, as in
     * graph_build: the graph area is smaller */
    long width = im->xsize;
    if ((im->extra_flags & GRAPH_FULL_SIZE_MODE) && (im->full_xsize > width))
        width = im->full_xsize;
    return graph_time_grid_check(im, im->start, im->end, width, errbuf);
}

/* The prefix of the values of the left axis, and its limits made round: what is after
 * the limits of the values. graph_data_proc makes it also with the values of the left
 * axis alone, to see what the right one is by. */
void graph_axis_limits(graph_image_t *im)
{
    /* identify si magnitude Kilo, Mega Giga ? A logarithmic axis has no prefix: the
     * scale of a drawing before is not kept */
    if (!graph_axis_log(im)) {
        graph_si_unit(im);
    } else {
        im->magfact = 1;
        im->viewfactor = 1;
        im->viewdigits = 0;
        im->symbol = ' ';
    }

    /* make sure the upper and lower limit are sensible values
       if rigid is without alow_shrink skip expanding limits.
       The limits of a heatmap and of a state timeline are the ones of its rows. */
    if ((im->heatmap == NULL) && (im->states == NULL) &&
        (!im->rigid || im->allow_shrink) && !graph_axis_log(im))
        graph_expand_range(im);
}

/* The values of every pixel, the limits of the axis and its grid. It needs the size of
 * the graph area, and it can be called again when it changes. */
int graph_prepare_c(graph_image_t *im, char *errbuf)
{
    if (graph_check(im, errbuf) != 0)
        return -1;

    graph_limits_restore(im);

    /* get actual drawing data and find min and max values */
    if (im->heatmap != NULL)
        graph_heatmap_prepare(im);
    else if (im->states != NULL)
        graph_states_prepare(im);
    else if (graph_data_proc(im, errbuf) == -1)
        return -1;
    im->no_data = graph_no_data(im);

    graph_axis_limits(im);

    int status = 0;
    if (graph_calc_horizontal_grid(im) != 0) {
        graph_error(errbuf, "the limits of the left axis, %g and %g, can not be drawn", im->minval,
                            im->maxval);
        status = -1;
    }
    /* reset precalc */
    graph_ytr(im, NAN);
    if (status != 0)
        return status;

    /* a logarithmic axis needs limits over zero: the ones set by hand can be not. Without
     * data the image only says so. */
    if (graph_axis_log(im) && (im->no_data == 0) && !((im->minval > 0) && (im->maxval > im->minval) &&
                             isfinite(log10(im->maxval) - log10(im->minval)))) {
        graph_error(errbuf, "the limits of the logarithmic axis, %g and %g, have to be over zero",
                            im->minval, im->maxval);
        return -1;
    }

    /* a grid set by hand, with the limits that the data have */
    if (graph_axis_y_grid(im) && !graph_axis_log(im) && !isnan(im->ygridstep) &&
        !((im->maxval - im->minval) / im->ygridstep <= (double)im->ysize)) {
        graph_error(errbuf, "the grid of the left axis, every %g, has more lines than the %ld pixels "
                            "of the graph from %g to %g", im->ygridstep, im->ysize, im->minval,
                            im->maxval);
        return -1;
    }

    return 0;
}

bool graph_row_labels(const graph_image_t *im, graph_row_labels_t *rows)
{
    if (im->states != NULL) {
        const graph_states_t *states = im->states;
        *rows = (graph_row_labels_t){.labels = states->labels, .num = states->rows,
                                     .width = states->labels_width};
        return true;
    }
    if ((im->heatmap != NULL) && im->heatmap->named_rows) {
        const graph_heatmap_t *heatmap = im->heatmap;
        *rows = (graph_row_labels_t){.labels = heatmap->labels, .num = heatmap->rows,
                                     .width = heatmap->labels_width,
                                     .at_edge = heatmap->label_at_edge};
        return true;
    }
    return false;
}

bool graph_axis_log(const graph_image_t *im)
{
    return im->logarithmic && !graph_row_labels(im, &(graph_row_labels_t){0});
}

bool graph_axis_y_grid(const graph_image_t *im)
{
    return im->draw_y_grid && !graph_row_labels(im, &(graph_row_labels_t){0});
}

bool graph_axis_left_space(const graph_image_t *im)
{
    return im->forceleftspace || graph_row_labels(im, &(graph_row_labels_t){0});
}

int graph_axis_labels_length(const graph_image_t *im)
{
    graph_row_labels_t rows = {0};
    /* a width set by hand is also the one of the names of the rows */
    if (!im->forceleftspace && graph_row_labels(im, &rows))
        return rows.width > 0 ? rows.width : 1;
    int length = im->unitslength + im->unit_length;
    return im->labels_needed > length ? im->labels_needed : length;
}

int graph_axis_units_exponent(const graph_image_t *im)
{
    return (im->unitsexponent == 9999) && im->unit_no_prefix ? 0 : im->unitsexponent;
}

int graph_prepare(graph_image_t *im, char *errbuf)
{
    locale_t old = graph_locale_enter();
    int result = graph_prepare_c(im, errbuf);
    graph_locale_leave(old);
    return result;
}

static int graph_paint_timestring(graph_image_t *im, xvg_canvas_t *canvas)
{
    graph_paint_setup(im, canvas);

    /* the cells are over the grid, that is seen where there are none */
    if ((im->heatmap != NULL) || (im->states != NULL)) {
        if (!(im->extra_flags & GRAPH_ONLY_GRAPH) && (graph_grid_paint(im, canvas) != 0))
            return -1;
        if (im->heatmap != NULL)
            graph_heatmap_paint(im, canvas);
        else
            graph_states_paint(im, canvas);
        if (!(im->extra_flags & GRAPH_ONLY_GRAPH)) {
            graph_row_labels_paint(im, canvas);
            graph_axis_paint(im, canvas);
        }
        graph_paint_no_data(im, canvas);
        return 0;
    }

    /* what is out of the limits of the axis is not drawn over the title, the labels
     * and the legend */
    xvg_canvas_save(canvas);
    xvg_canvas_rect(canvas, (float)im->xorigin, (float)(im->yorigin - im->ysize),
                    (float)im->xsize, (float)im->ysize);
    xvg_canvas_clip(canvas);

    /* the bands are behind all the others */
    for (int i = 0; i < im->items_num; i++) {
        if (im->items[i].gf == GF_BAND)
            graph_paint_band(im, &im->items[i], canvas);
    }

    int status = 0;
    for (int i = 0; (status == 0) && (i < im->items_num); i++) {
        switch (im->items[i].gf) {
        case GF_GPRINT:
        case GF_COMMENT:
        case GF_TEXTALIGN:
        case GF_HRULE:
        case GF_VRULE:
        case GF_BAND:
        case GF_COLORBAR:
        case GF_STATE:
            break;
        case GF_TICK:
            graph_paint_tick(im, &im->items[i], canvas);
            break;
        case GF_LINE:
            graph_paint_line(im, &im->items[i], canvas);
            break;
        case GF_AREA:
            status = graph_paint_area(im, &im->items[i], canvas);
            break;
        }
    }
    xvg_canvas_restore(canvas);
    if (status != 0)
        return -1;

    /* graph_grid_paint also does the text */
    if (!(im->extra_flags & GRAPH_ONLY_GRAPH)) {
        if (graph_grid_paint(im, canvas) != 0)
            return -1;
        graph_axis_paint(im, canvas);
    }
    graph_paint_no_data(im, canvas);

    /* the RULES are the last thing to paint ... */
    for (int i = 0; i < im->items_num; i++) {
        switch (im->items[i].gf) {
            case GF_HRULE:
                graph_paint_hrule(im, &im->items[i], canvas);
                break;
            case GF_VRULE:
                graph_paint_vrule(im, &im->items[i], canvas);
                break;
            default:
                break;
        }
    }

    return 0;
}

/* draw that picture thing: after graph_size_location and graph_prepare */
int graph_paint_c(graph_image_t *im, xvg_canvas_t *canvas)
{
    /* the values of the pixels are of the graph area of graph_prepare: one that changed
     * after it, in graph_size_location, would be drawn out of them */
    if ((im->heatmap == NULL) && (im->states == NULL) && (im->prepared_xsize != im->xsize))
        return -1;
    xvg_canvas_set_antialias(canvas, !im->graph_mono);
    if (graph_paint_timestring(im, canvas) != 0)
        return -1;
    /* without memory for some part, the others were not drawn either */
    return xvg_canvas_failed(canvas) ? -1 : 0;
}

int graph_paint(graph_image_t *im, xvg_canvas_t *canvas)
{
    locale_t old = graph_locale_enter();
    int result = graph_paint_c(im, canvas);
    graph_locale_leave(old);
    return result;
}


int graph_item_alloc(graph_image_t *im)
{
    graph_item_t *tmp = realloc(im->items, (im->items_num + 1) * sizeof(graph_item_t));
    if (tmp == NULL)
        return -1;
    im->items = tmp;

    graph_item_t *item = &im->items[im->items_num++];
    memset(item, 0, sizeof(*item));
    item->step = im->step;
    item->start = im->start;
    item->end = im->end;
    item->cf = GRAPH_CF_AVERAGE;
    item->yrule = NAN;

    return 0;
}


graph_item_t *graph_item_add(graph_image_t *im, gf_t gf)
{
    if (graph_item_alloc(im) != 0)
        return NULL;
    graph_item_t *item = &im->items[im->items_num - 1];
    item->gf = gf;
    item->vidx = im->items_num - 1;
    return item;
}

void graph_items_reset(graph_image_t *im)
{
    for (int i = 0; i < im->items_num; i++) {
        /* the data is of the item that has data_first */
        if (im->items[i].data_first)
            free(im->items[i].data);
        free(im->items[i].p_dashes);
        free(im->items[i].p_data);
    }
    free(im->items);
    im->items = NULL;
    im->items_num = 0;
}

void graph_image_free(graph_image_t *im)
{
    if (im == NULL)
        return;

    /* it can be freed again, or initialized again */
    graph_items_reset(im);
    graph_heatmap_free(im->heatmap);
    im->heatmap = NULL;
    graph_states_free(im->states);
    im->states = NULL;

    free(im->ylegend);
    im->ylegend = NULL;
    free(im->title);
    im->title = NULL;
    free(im->watermark);
    im->watermark = NULL;
    free(im->week_format);
    im->week_format = NULL;
    free(im->second_axis_legend);
    im->second_axis_legend = NULL;
    free(im->second_axis_format);
    im->second_axis_format = NULL;
    free(im->primary_axis_format);
    im->primary_axis_format = NULL;
}

void graph_image_init(graph_image_t *im)
{
    /* zero the whole structure first */
    memset(im, 0, sizeof(graph_image_t));

    /* The local time zone of the axis of time. localtime_r does not have to read TZ, and
     * tzset is not safe with other threads that read the time zone: it is called once,
     * and a program that changes TZ calls it. */
    static pthread_once_t zone_once = PTHREAD_ONCE_INIT;
    pthread_once(&zone_once, tzset);

    im->base = 1000;
    im->draw_x_grid = 1;
    im->draw_y_grid = 1;
    im->draw_3d_border = 2;
    im->dynamic_labels = 0;
    im->extra_flags = 0;
    im->forceleftspace = 0;
    im->items_num = 0;
    im->items = NULL;
    im->grid_dash[0] = 1;
    im->grid_dash[1] = 1;
    im->legenddirection = GRAPH_TOP_DOWN;
    im->legendheight = 0;
    im->legendposition = GRAPH_SOUTH;
    im->legendwidth = 0;
    im->logarithmic = 0;
    im->maxval = NAN;
    im->minval = NAN;
    im->maxval_set = NAN;
    im->minval_set = NAN;
    im->magfact = 1;
    im->rigid = 0;
    im->allow_shrink = 0;
    im->slopemode = 0;
    im->step = 0;
    im->symbol = ' ';
    im->title = NULL;
    im->unitsexponent = 9999;
    im->unitslength = 6;
    im->unit_factor = 1;
    im->viewfactor = 1.0;
    im->watermark = NULL;
    im->ximg = 0;
    im->xlab_user.minsec = -1.0;
    im->xorigin = 0;
    im->xOriginLegend = 0;
    im->xOriginLegendY = 0;
    im->xOriginLegendY2 = 0;
    im->xsize = 400;
    im->ygridstep = NAN;
    im->yimg = 0;
    im->ylegend = NULL;
    im->second_axis_scale = 0;  /* 0 disables it */
    im->second_axis_shift = 0;  /* no shift by default */
    im->second_axis_legend = NULL;
    im->second_axis_format = NULL;
    im->second_axis_formatter = VALUE_FORMATTER_NUMERIC;
    im->primary_axis_format = NULL;
    im->primary_axis_formatter = VALUE_FORMATTER_NUMERIC;
    im->yorigin = 0;
    im->yOriginLegend = 0;
    im->yOriginLegendY = 0;
    im->yOriginLegendY2 = 0;
    im->ysize = 100;
    im->zoom = 1;


    memcpy(im->text_prop, text_prop, TEXT_PROP_MAX*sizeof(text_prop[0]));


    for (long unsigned int i = 0; i < DIM(graph_col); i++)
        im->graph_col[i] = graph_col[i];
}
