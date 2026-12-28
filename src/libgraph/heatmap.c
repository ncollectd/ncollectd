// SPDX-License-Identifier: GPL-2.0-only

/* Cells of a heatmap */

#include "libgraph/internal.h"

void graph_heatmap_free(graph_heatmap_t *heatmap)
{
    if (heatmap == NULL)
        return;

    for (size_t i = 0; (heatmap->labels != NULL) && (i < heatmap->rows); i++)
        free(heatmap->labels[i]);
    free(heatmap->labels);
    free(heatmap->bounds);
    free(heatmap->cells);
    free(heatmap->colors);
    free(heatmap->notice);
    free(heatmap);
}

/* Limits of the axis of values: the ones of the rows, that without bounds are counted.
 * With names in the rows the axis is not logarithmic (graph_axis_log). */
void graph_heatmap_prepare(graph_image_t *im)
{
    const graph_heatmap_t *heatmap = im->heatmap;

    if ((heatmap->bounds != NULL) && (heatmap->rows > 0)) {
        im->minval = heatmap->bounds[0];
        im->maxval = heatmap->bounds[heatmap->rows];
    } else if (graph_axis_log(im)) {
        /* buckets without data in a logarithmic axis, that has no zero */
        im->minval = 1;
        im->maxval = 10;
    } else {
        im->minval = 0;
        im->maxval = heatmap->rows > 0 ? (double)heatmap->rows : 1;
    }
}

static double color_position(heatmap_color_scale_t scale, double value)
{
    switch (scale) {
    case HEATMAP_COLOR_SQRT:
        return value > 0 ? sqrt(value) : 0;
    case HEATMAP_COLOR_LOG:
        return log10(value);
    case HEATMAP_COLOR_LINEAR:
        break;
    }
    return value;
}

xvg_color_t graph_heatmap_color(const graph_heatmap_t *heatmap, double value)
{
    /* without colors, as a heatmap that is not built, the cells are not seen */
    if ((heatmap->colors == NULL) || (heatmap->colors_num == 0))
        return (xvg_color_t){0};
    size_t last = heatmap->colors_num - 1;

    if (value <= heatmap->color_min)
        return heatmap->colors[0];
    if (value >= heatmap->color_max)
        return heatmap->colors[last];

    double min = color_position(heatmap->color_scale, heatmap->color_min);
    double max = color_position(heatmap->color_scale, heatmap->color_max);
    double pos = (color_position(heatmap->color_scale, value) - min) / (max - min);
    if (!(pos > 0))
        return heatmap->colors[0];

    /* pos is not more than 1 here, but with NaN in the limits it is not a number */
    double index = pos * (double)heatmap->colors_num;
    size_t n = index < (double)last ? (size_t)index : last;
    return heatmap->colors[n];
}

/* Pixel where the row starts: the rows with a name have the same height */
static double row_y(graph_image_t *im, size_t row)
{
    const graph_heatmap_t *heatmap = im->heatmap;

    if (heatmap->bounds == NULL)
        return round((double)im->yorigin -
                     (double)im->ysize * (double)row / (double)heatmap->rows);
    /* limits that are too near have an infinite scale: they are not over the graph */
    return fmax(round(graph_ytr(im, heatmap->bounds[row])), (double)(im->yorigin - im->ysize));
}

/* Pixel where the column starts. With more steps than pixels, a pixel has the steps that
 * start in it, as in the time series. */
static double col_x(const graph_image_t *im, size_t col)
{
    double cols = (double)im->heatmap->cols;
    double x = (double)im->xsize * (double)col / cols;
    return (double)im->xorigin + (cols > (double)im->xsize ? floor(x) : round(x));
}

/* The value of the cells of these rows and columns, that are drawn together: the steps
 * of a row are joined as the samples of a step, and of the rows it is the one with the
 * greatest value, that is the one to be seen. NAN: none is drawn. */
static double cells_value(const graph_heatmap_t *heatmap, size_t row, size_t row_end,
                          size_t col, size_t col_end)
{
    double value = NAN;
    for (; row < row_end; row++) {
        double joined = graph_join_steps(&heatmap->cells[row * heatmap->cols + col],
                                         col_end - col, heatmap->cf);
        if (isnan(value) || (joined > value))
            value = joined;
    }
    return value;
}

void graph_heatmap_paint(graph_image_t *im, xvg_canvas_t *canvas)
{
    const graph_heatmap_t *heatmap = im->heatmap;

    if ((heatmap->rows == 0) || (heatmap->cols == 0) || (heatmap->colors_num == 0))
        return;

    /* the cells are in whole pixels, for them to have sharp edges */
    bool antialias = xvg_canvas_get_antialias(canvas);
    xvg_canvas_set_antialias(canvas, false);

    /* With more rows or steps than pixels, the ones that do not make a pixel are drawn
     * with the next ones, or with the ones before them if they are the last: they were
     * not drawn at all. */
    double top = row_y(im, heatmap->rows);
    double right = col_x(im, heatmap->cols);

    for (size_t row = 0; row < heatmap->rows;) {
        size_t row_end = row + 1;
        double y0 = row_y(im, row_end);
        double y1 = row_y(im, row);
        while ((row_end < heatmap->rows) && ((y0 >= y1) || (y0 <= top)))
            y0 = row_y(im, ++row_end);
        double gap_y = (y1 - y0) > 2 * heatmap->gap ? heatmap->gap : 0;

        for (size_t col = 0; col < heatmap->cols;) {
            size_t col_end = col + 1;
            double x0 = col_x(im, col);
            double x1 = col_x(im, col_end);
            while ((col_end < heatmap->cols) && ((x1 <= x0) || (x1 >= right)))
                x1 = col_x(im, ++col_end);
            double gap_x = (x1 - x0) > 2 * heatmap->gap ? heatmap->gap : 0;

            double value = cells_value(heatmap, row, row_end, col, col_end);
            col = col_end;
            if (isnan(value))
                continue;

            xvg_color_t color = graph_heatmap_color(heatmap, value);
            xvg_canvas_save(canvas);
            xvg_canvas_rect(canvas, (float)x0, (float)y0, (float)(x1 - x0 - gap_x),
                            (float)(y1 - y0 - gap_y));
            xvg_canvas_set_color(canvas, &color);
            xvg_canvas_fill(canvas);
            xvg_canvas_restore(canvas);
        }
        row = row_end;
    }

    xvg_canvas_set_antialias(canvas, antialias);
}
