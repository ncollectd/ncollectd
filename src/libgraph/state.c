// SPDX-License-Identifier: GPL-2.0-only

/* Rows of a state timeline */

#include "libgraph/internal.h"

void graph_states_free(graph_states_t *states)
{
    if (states == NULL)
        return;

    for (size_t i = 0; (states->labels != NULL) && (i < states->rows); i++)
        free(states->labels[i]);
    for (size_t i = 0; (states->states != NULL) && (i < states->states_num); i++)
        free(states->states[i]);
    free(states->labels);
    free(states->states);
    free(states->colors);
    free(states->cells);
    free(states);
}

/* The axis is not of values: its limits only count the rows */
void graph_states_prepare(graph_image_t *im)
{
    im->minval = 0;
    im->maxval = im->states->rows > 0 ? (double)im->states->rows : 1;
}

/* Black or white, the one that is read better over the color */
static xvg_color_t text_color(const xvg_color_t *color, const xvg_color_t *canvas)
{
    /* the color that is seen, also if it is transparent */
    double r = color->r * color->a + canvas->r * (1 - color->a);
    double g = color->g * color->a + canvas->g * (1 - color->a);
    double b = color->b * color->a + canvas->b * (1 - color->a);
    float text = (0.299 * r + 0.587 * g + 0.114 * b) > 0.55 ? 0 : 1;
    return (xvg_color_t){.r = text, .g = text, .b = text, .a = 1};
}

void graph_states_paint(graph_image_t *im, xvg_canvas_t *canvas)
{
    const graph_states_t *states = im->states;
    const text_prop_t *prop = &im->text_prop[TEXT_PROP_AXIS];

    if ((states->rows == 0) || (states->cols == 0))
        return;

    bool antialias = xvg_canvas_get_antialias(canvas);
    double row_height = (double)im->ysize / (double)states->rows;
    double left = (double)im->xorigin;
    double right = left + (double)im->xsize;

    for (size_t row = 0; row < states->rows; row++) {
        const int *cells = &states->cells[row * states->cols];
        double bottom = (double)im->yorigin - row_height * (double)row;
        double margin = row_height * (1 - states->height) / 2;
        double y0 = round(bottom - row_height + margin);
        double y1 = round(bottom - margin);
        if (y1 <= y0) {
            /* with many rows each one is of a pixel, not of none */
            y0 = floor(bottom - row_height / 2);
            y1 = y0 + 1;
        }

        /* from the last state, that is the one of now: the one after it, and its pixels */
        int next = -1;
        double next0 = right;
        double next1 = right;
        for (size_t end = states->cols; end > 0;) {
            /* the steps with the same state are drawn together */
            size_t col = end - 1;
            while ((col > 0) && (cells[col - 1] == cells[col]))
                col--;
            int state = cells[col];
            double x0 = left + round((double)im->xsize * (double)col / (double)states->cols);
            double x1 = left + round((double)im->xsize * (double)end / (double)states->cols);
            end = col;
            /* With more steps than pixels, as in full size mode, a state can be less than
             * a pixel wide, and it was not drawn. It has the pixel before it, and the state
             * of that pixel ends before. It has none only if the ones after it, that are
             * as short, needed that pixel. */
            if ((state < 0) || (x0 > next0) || ((x0 == next0) && (state == next)))
                continue;
            if (x1 > next0)
                x1 = next0;
            if (x0 == x1)
                x0--;
            if (x0 < left) {
                /* the first one has no pixel before it: it takes one of the state after
                 * it, if that one has more */
                if (next1 - left < 2)
                    continue;
                x0 = left;
                x1 = left + 1;
            }
            next = state;
            next0 = x0;
            next1 = x1;

            /* in whole pixels, for them to have sharp edges */
            xvg_canvas_set_antialias(canvas, false);
            xvg_canvas_save(canvas);
            xvg_canvas_rect(canvas, (float)x0, (float)y0, (float)(x1 - x0), (float)(y1 - y0));
            xvg_canvas_set_color(canvas, &states->colors[state]);
            xvg_canvas_fill(canvas);
            xvg_canvas_restore(canvas);
            xvg_canvas_set_antialias(canvas, antialias);

            const char *name = states->states[state];
            if (!states->show_value || (y1 - y0 < prop->size * 1.2) ||
                (graph_text_width(xvg_canvas_get_font_face_cache(canvas), prop->font, prop->size,
                                  name) + prop->size > x1 - x0))
                continue;
            xvg_color_t color = text_color(&states->colors[state], &im->graph_col[GRC_CANVAS]);
            graph_text(im, canvas, (float)((x0 + x1) / 2), (float)((y0 + y1) / 2), &color,
                       prop->font, prop->size, 0.0, GRAPH_GFX_H_CENTER, GRAPH_GFX_V_CENTER, name);
        }
    }
}
