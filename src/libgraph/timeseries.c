// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright by Tobi Oetiker, 1997-2019
// SPDX-FileContributor: Tobi Oetiker

/* Elements of a graph of time series */

#include "libgraph/internal.h"

void graph_paint_hrule(graph_image_t *im, graph_item_t *item, xvg_canvas_t *canvas)
{
    if ((item->yrule >= im->minval) && (item->yrule <= im->maxval)) {
        if (item->dash) {
            graph_dashed_line(canvas, im->xorigin,
                               graph_ytr(im, item->yrule),
                               im->xorigin + im->xsize,
                               graph_ytr(im, item->yrule), 1.0, &item->col,
                               item->p_dashes, item->ndash, item->offset);
        } else {
            graph_line(canvas, im->xorigin, graph_ytr(im, item->yrule), im->xorigin + im->xsize,
                     graph_ytr(im, item->yrule), 1.0, &item->col);
        }
    }
}

/* The part of the band that is in the graph: it does not change the limits */
void graph_paint_band(graph_image_t *im, graph_item_t *item, xvg_canvas_t *canvas)
{
    double low = fmax(item->yrule, im->minval);
    double high = fmin(item->yrule_high, im->maxval);
    if (!(low < high))
        return;

    double x0 = im->xorigin;
    double x1 = im->xorigin + im->xsize;
    double y0 = graph_ytr(im, low);
    double y1 = graph_ytr(im, high);

    xvg_canvas_save(canvas);
    xvg_canvas_move_to(canvas, x0, y0);
    xvg_canvas_line_to(canvas, x0, y1);
    xvg_canvas_line_to(canvas, x1, y1);
    xvg_canvas_line_to(canvas, x1, y0);
    xvg_canvas_set_color(canvas, &item->col);
    xvg_canvas_close_path(canvas);
    xvg_canvas_fill(canvas);
    xvg_canvas_restore(canvas);
}

void graph_paint_vrule(graph_image_t *im, graph_item_t *item, xvg_canvas_t *canvas)
{
    if ((item->xrule >= im->start) && (item->xrule <= im->end)) {
        if (item->dash) {
            graph_dashed_line(canvas,
                               graph_xtr(im, item->xrule),
                               im->yorigin, graph_xtr(im, item->xrule),
                               im->yorigin - im->ysize, 1.0, &item->col,
                               item->p_dashes, item->ndash, item->offset);
        } else {
            graph_line(canvas, graph_xtr(im, item->xrule), im->yorigin, graph_xtr(im, item->xrule),
                      im->yorigin - im->ysize, 1.0, &item->col);
        }
    }
}

void graph_paint_tick(graph_image_t *im, graph_item_t *item, xvg_canvas_t *canvas)
{
    for (int i = 0; i < im->xsize; i++) {
        if (!isnan(item->p_data[i]) && (item->p_data[i] != 0.0)) {
            if (item->yrule > 0) {
                graph_line(canvas, im->xorigin + i, im->yorigin + 1.0,
                           im->xorigin + i, im->yorigin - item->yrule * im->ysize,
                           1.0, &item->col);
            } else if (item->yrule < 0) {
                graph_line(canvas, im->xorigin + i, im->yorigin - im->ysize - 1.0,
                           im->xorigin + i, im->yorigin - im->ysize - item->yrule * im->ysize,
                           1.0, &item->col);
            }
        }
    }
}

/* The values of a line or an area that are drawn: the infinite ones at the limits, and
 * the ones far from them near the graph, as some versions of cairo go unstable when
 * trying to draw way out of the canvas. With limits that are far from each other these
 * can be infinite: graph_ytr keeps what is out of the graph near it. It returns where
 * the areas start: the zero, or the limit nearest to it if it is not in the axis. */
static double clip_values(const graph_image_t *im, graph_item_t *item)
{
    double diffval = im->maxval - im->minval;
    double maxlimit = im->maxval + 9 * diffval;
    double minlimit = im->minval - 9 * diffval;

    for (int ii = 0; ii < im->xsize; ii++) {
        if (isinf(item->p_data[ii]))
            item->p_data[ii] = item->p_data[ii] > 0 ? im->maxval : im->minval;
        if (item->p_data[ii] > maxlimit)
            item->p_data[ii] = maxlimit;
        if (item->p_data[ii] < minlimit)
            item->p_data[ii] = minlimit;
    }

    /* the zero of the right axis, that with a shift is not the one of the left axis */
    double areazero = item->right ? graph_right_to_left(im, 0.0) : 0.0;
    if (!(areazero >= im->minval))
        areazero = im->minval;
    if (areazero > im->maxval)
        areazero = im->maxval;
    return areazero;
}

void graph_paint_line(graph_image_t *im, graph_item_t *item, xvg_canvas_t *canvas)
{
    double areazero = clip_values(im, item);

    /* *******************************************************
       a           ___. (a,t)
       |   |    ___
       ____|   |   |   |
       |       |___|
       -------|--t-1--t--------------------------------

       if we know the value at time t was a then
       we draw a square from t-1 to t with the value a.

       ********************************************************* */
    if (item->col.a != 0.0) {
        double last_y = 0.0;
        int draw_on = 0;

        xvg_canvas_save(canvas);
        xvg_canvas_set_color(canvas, &item->col);
        xvg_canvas_set_line_width(canvas, item->linewidth);
        xvg_canvas_set_line_join(canvas, XVG_LINE_JOIN_ROUND);
        xvg_canvas_set_line_cap(canvas, XVG_LINE_CAP_ROUND);
        if (item->dash) {
            xvg_canvas_set_dash(canvas, item->offset, item->p_dashes, item->ndash);
        }

        /* In steps the value of the pixel ii is drawn from ii to ii + 1, where its time
         * is: it was from ii - 1 to ii, as in rrdtool, a pixel before the cells of a
         * heatmap of the same times, and the value of the first pixel was not drawn.
         * With slopes the values are joined, from the one of the pixel before. */
        int first = im->slopemode ? 1 : 0;
        double shift = im->slopemode ? 0 : 1;
        for (int ii = first; ii < im->xsize; ii++) {
            if (isnan(item->p_data[ii]) || ((im->slopemode == 1) && isnan(item->p_data[ii - 1]))) {
                draw_on = 0;
                continue;
            }
            if (draw_on == 0) {
                last_y = graph_ytr(im, item->p_data[ii]);
                if (im->slopemode == 0) {
                    double x = ii - 1 + shift + im->xorigin;
                    double y = last_y;

                    xvg_canvas_move_to(canvas, x, y);
                    x = ii + shift + im->xorigin;
                    y = last_y;
                    xvg_canvas_line_to(canvas, x, y);
                } else {
                    double x = ii - 1 + im->xorigin;
                    double y = graph_ytr(im, item->p_data[ii - 1]);
                    xvg_canvas_move_to(canvas, x, y);
                    x = ii + im->xorigin;
                    y = last_y;
                    xvg_canvas_line_to(canvas, x, y);
                }
                draw_on = 1;
            } else {
                double x1 = ii + shift + im->xorigin;
                double y1 = graph_ytr(im, item->p_data[ii]);

                if ((im->slopemode) == 0 && !graph_almost_equal(y1, last_y, 4)) {
                    double x = ii - 1 + shift + im->xorigin;
                    double y = y1;

                    xvg_canvas_line_to(canvas, x, y);
                };
                last_y = y1;
                xvg_canvas_line_to(canvas, x1, y1);
            };
        }
        xvg_canvas_stroke(canvas);
        xvg_canvas_restore(canvas);
    }

    /* if color != 0x0 */
    /* make sure we do not run into trouble when stacking on NaN */
    for (int ii = 0; ii < im->xsize; ii++) {
        if (isnan(item->p_data[ii])) {
            if (item->stack) {
                item->p_data[ii] = im->items[item->stack_over].p_data[ii];
            } else {
                item->p_data[ii] = areazero;
            }
        }
    }

}

int graph_paint_area(graph_image_t *im, graph_item_t *item, xvg_canvas_t *canvas)
{
    double areazero = clip_values(im, item);

    /* *******************************************************
       a           ___. (a,t)
       |   |    ___
       ____|   |   |   |
       |       |___|
       -------|--t-1--t--------------------------------

       if we know the value at time t was a then
       we draw a square from t-1 to t with the value a.

       ********************************************************* */
    if (item->col.a != 0.0) {
        int idxI = -1;
        size_t size = sizeof(double) * (size_t) im->xsize * 2;
        double *foreY = malloc(size);
        double *foreX = malloc(size);
        double *backY = malloc(size);
        double *backX = malloc(size);
        int drawem = 0;

        if ((foreY == NULL) || (foreX == NULL) || (backY == NULL) || (backX == NULL)) {
            free(foreY);
            free(foreX);
            free(backY);
            free(backX);
            return -1;
        }

        xvg_canvas_save(canvas);

        for (int ii = 0; ii <= im->xsize; ii++) {
            double ybase, ytop;

            if (idxI > 0 && (drawem != 0 || ii == im->xsize)) {
                int cntI = 1;
                int lastI = 0;

                while ((cntI < idxI) &&
                       graph_almost_equal(foreY [lastI], foreY[cntI], 4) &&
                       graph_almost_equal(foreY [lastI], foreY[cntI + 1], 4)) {
                    cntI++;
                }
                xvg_canvas_move_to(canvas, backX[0], backY[0]);
                xvg_canvas_line_to(canvas, foreX[0], foreY[0]);
                xvg_canvas_line_to(canvas, foreX[cntI], foreY[cntI]);
                xvg_canvas_set_color(canvas, &item->col);
                while (cntI < idxI) {
                    lastI = cntI;
                    cntI++;
                    while ((cntI < idxI) &&
                           graph_almost_equal(foreY [lastI], foreY[cntI], 4) &&
                           graph_almost_equal(foreY [lastI], foreY[cntI + 1], 4)) {
                        cntI++;
                    }
                    xvg_canvas_line_to(canvas, foreX[cntI], foreY[cntI]);
                }
                xvg_canvas_line_to(canvas, backX[idxI], backY[idxI]);
                while (idxI > 1) {
                    lastI = idxI;
                    idxI--;
                    while ((idxI > 1) &&
                           graph_almost_equal(backY [lastI], backY[idxI], 4) &&
                           graph_almost_equal(backY [lastI], backY[idxI - 1], 4)) {
                        idxI--;
                    }
                    xvg_canvas_line_to(canvas, backX[idxI], backY[idxI]);
                }
                idxI = -1;
                drawem = 0;
                xvg_canvas_close_path(canvas);
                xvg_canvas_fill(canvas);
            }
            if (drawem != 0) {
                drawem = 0;
                idxI = -1;
            }
            if (ii == im->xsize)
                break;
            if (isnan(item->p_data[ii])) {
                drawem = 1;
                continue;
            }
            ytop = graph_ytr(im, item->p_data[ii]);
            if (item->stack) {
                ybase = graph_ytr(im, im->items[item->stack_over].p_data[ii]);
            } else {
                ybase = graph_ytr(im, areazero);
            }
            if (ybase == ytop) {
                drawem = 1;
                continue;
            }

            if (ybase > ytop) {
                double    extra = ytop;

                ytop = ybase;
                ybase = extra;
            }
            /* in steps, from ii to ii + 1: see graph_paint_line */
            if (im->slopemode == 0) {
                backY[++idxI] = ybase - 0.2;
                backX[idxI] = ii + im->xorigin;
                foreY[idxI] = ytop + 0.2;
                foreX[idxI] = ii + im->xorigin;
            }
            backY[++idxI] = ybase - 0.2;
            backX[idxI] = ii + im->xorigin + (im->slopemode == 0 ? 1 : 0);
            foreY[idxI] = ytop + 0.2;
            foreX[idxI] = ii + im->xorigin + (im->slopemode == 0 ? 1 : 0);
        }
        /* close up any remaining area */
        free(foreY);
        free(foreX);
        free(backY);
        free(backX);
        xvg_canvas_restore(canvas);
    }

    /* if color != 0x0 */
    /* make sure we do not run into trouble when stacking on NaN */
    for (int ii = 0; ii < im->xsize; ii++) {
        if (isnan(item->p_data[ii])) {
            if (item->stack) {
                item->p_data[ii] = im->items[item->stack_over].p_data[ii];
            } else {
                item->p_data[ii] = areazero;
            }
        }
    }

    return 0;
}
