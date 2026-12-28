// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright by Tobi Oetiker, 1997-2019
// SPDX-FileContributor: Tobi Oetiker

/* Sizes and places of the parts of the image */

#include "libgraph/internal.h"

/* Height of the title, whose lines depend on the width of the image, or of the clearing
 * at the top of an image without title. It is -1 without memory. */
static int title_height(const graph_image_t *im, xvg_font_face_cache_t *font_face_cache,
                        int spacing, char *errbuf)
{
    /* The title is placed "in between" two text lines so it automatically has some
     * vertical spacing. */
    graph_title_t image_title = graph_title_split(im, font_face_cache);
    if (image_title.failed) {
        graph_error(errbuf, "out of memory for the title");
        return -1;
    }
    int height = spacing;
    if (image_title.count > 0)
        height = im->text_prop[TEXT_PROP_TITLE].size * (image_title.count + 1) * 1.6;
    graph_title_free(&image_title);
    return height;
}

/* Width of the labels of the left axis. The ones of the values have the place of a number
 * of digits. The names of the rows are measured, if the width was not set by hand: with a
 * font whose letters are not all as wide as a digit, they were cut at the left. */
static int axis_labels_width(const graph_image_t *im, xvg_font_face_cache_t *font_face_cache)
{
    const text_prop_t *prop = &im->text_prop[TEXT_PROP_AXIS];
    float digit = graph_text_width(font_face_cache, prop->font, prop->size, "0");
    graph_row_labels_t rows = {0};

    if (im->forceleftspace || !graph_row_labels(im, &rows) || (rows.labels == NULL))
        return (int)(digit * (float)graph_axis_labels_length(im));

    float widest = digit;
    for (size_t row = 0; row < rows.num; row++) {
        float width = graph_text_width(font_face_cache, prop->font, prop->size, rows.labels[row]);
        if (width > widest)
            widest = width;
    }
    return (int)widest;
}

/* The pixels that the graph area has at least in full size mode, in width and in height */
#define GRAPH_AREA_MIN 8

/* The image has no place for the graph, or no memory, in full size mode: the size that was
 * set is kept for the next time, not the one of a graph area that was not finished */
static int full_size_failed(graph_image_t *im)
{
    im->xsize = im->full_xsize;
    im->ysize = im->full_ysize;
    im->full_xmain = im->xsize;
    im->full_ymain = im->ysize;
    return -1;
}

/* The rows of a legend over or under the graph that is higher than its place: the ones
 * that are not whole in it are not drawn. The last one that is drawn has under it the
 * same space as the last one of a legend. */
static void legend_rows_cut(graph_image_t *im, long place)
{
    double last = 0;
    for (long i = 0; i < im->items_num; i++) {
        if ((im->items[i].text[0] != '\0') && (im->items[i].leg_y > last))
            last = im->items[i].leg_y;
    }
    double under = (double)im->legendheight - last;
    for (long i = 0; i < im->items_num; i++) {
        if (im->items[i].leg_y + under > (double)place)
            im->items[i].text[0] = '\0';
    }
    im->legendheight = place;
}

int graph_size_location_c(graph_image_t *im, xvg_font_face_cache_t *font_face_cache, int elements,
                        char *errbuf)
{
    /* The actual size of the image to draw is determined from
     ** several sources.  The size given on the command line is
     ** the graph area but we need more as we have to draw labels
     ** and other things outside the graph area. If the option
     ** --full-size-mode is selected the size defines the total
     ** image size and the size available for the graph is
     ** calculated.
     */

    /** +---+-----------------------------------+
     ** | y |...............graph title.........|
     ** |   +---+-------------------------------+
     ** | a | y |                               |
     ** | x |   |                               |
     ** | i | a |                               |
     ** | s | x |       main graph area         |
     ** |   | i |                               |
     ** | t | s |                               |
     ** | i |   |                               |
     ** | t | l |                               |
     ** | l | b +-------------------------------+
     ** | e | l |       x axis labels           |
     ** +---+---+-------------------------------+
     ** |....................legends............|
     ** +---------------------------------------+
     ** |                   watermark           |
     ** +---------------------------------------+
     */

    /* the values of the legend read the data of the items */
    if (graph_items_check(im, errbuf) != 0)
        return -1;

    /* calculate the PRINT and GPRINT definitions. We have to do it at
     * this point because it will affect the length of the legends
     */
    graph_print_calc(im);

    int xvertical = 0;
    int xvertical2 = 0;
    int ytitle = 0;
    int Xylabel = 0;
    int Xmain = 0;
    int Ymain = 0;
    int Yxlabel = 0;
    int Xspacing = 15;
    int Yspacing = 15;
    int Ywatermark = 4;

    // no legends and no the shall be plotted it's easy
    if (im->extra_flags & GRAPH_ONLY_GRAPH) {
        im->xorigin = 0;
        im->ximg = im->xsize;
        im->yimg = im->ysize;
        im->yorigin = im->ysize;
        graph_ytr(im, NAN);
        return 0;
    }

    if (im->watermark && im->watermark[0] != '\0') {
        Ywatermark = im->text_prop[TEXT_PROP_WATERMARK].size * 2;
    }

    // calculate the width of the left vertical legend
    if (im->ylegend && im->ylegend[0] != '\0') {
        xvertical = im->text_prop[TEXT_PROP_UNIT].size * 2;
    }

    // calculate the width of the right vertical legend
    if (im->second_axis_legend && im->second_axis_legend[0] != '\0') {
        xvertical2 = im->text_prop[TEXT_PROP_UNIT].size * 2;
    } else {
        xvertical2 = Xspacing;
    }

    if (elements) {
        if (im->draw_x_grid) {
            // calculate the height of the horizontal labelling
            Yxlabel = im->text_prop[TEXT_PROP_AXIS].size * 2.5;
        }
        if (graph_axis_y_grid(im) || graph_axis_left_space(im)) {
            // calculate the width of the vertical labelling
            Xylabel = axis_labels_width(im, font_face_cache);
        }
    }

    // add some space to the labelling
    Xylabel += Xspacing;

    /* If the legend is printed besides the graph the width has to be
     ** calculated first. Placing the legend north or south of the
     ** graph requires the width calculation first, so the legend is
     ** skipped for the moment.
     */
    im->legendheight = 0;
    im->legendwidth = 0;
    if (!(im->extra_flags & GRAPH_NOLEGEND)) {
        if (im->legendposition == GRAPH_WEST || im->legendposition == GRAPH_EAST) {
            if (graph_leg_place(im, font_face_cache, 1, errbuf) == -1) {
                return -1;
            }
        }
    }

    if (im->extra_flags & GRAPH_FULL_SIZE_MODE) {

        /* The actual size of the image to draw has been determined by the user.
         ** The graph area is the space remaining after accounting for the legend,
         ** the watermark, the axis labels, and the title.
         */
        /* xsize and ysize are changed below to the graph area: when it is placed
           again they are not the size of the image, if they were not set again */
        if ((im->full_xsize == 0) || (im->xsize != im->full_xmain) ||
            (im->ysize != im->full_ymain)) {
            im->full_xsize = im->xsize;
            im->full_ysize = im->ysize;
        }
        im->ximg = im->full_xsize;
        im->yimg = im->full_ysize;
        Xmain = im->ximg;
        Ymain = im->yimg;
        ytitle = title_height(im, font_face_cache, Yspacing, errbuf);
        if (ytitle < 0)
            return full_size_failed(im);

        /* Now calculate the total size.  Insert some spacing where
           desired.  im->xorigin and im->yorigin need to correspond
           with the lower left corner of the main graph area or, if
           this one is not set, the imaginary box surrounding the
           pie chart area. */
        /* Initial size calculation for the main graph area */

        Xmain -= Xylabel;   // + Xspacing;
        if ((im->legendposition == GRAPH_WEST || im->legendposition == GRAPH_EAST)
            && !(im->extra_flags & GRAPH_NOLEGEND)) {
            Xmain -= im->legendwidth;   // + Xspacing;
        }
        if (im->second_axis_scale != 0) {
            Xmain -= Xylabel;
        }

        Xmain -= xvertical + xvertical2;

        /* it is checked below, with the height: the legend is placed with a width */
        im->xsize = Xmain < 1 ? 1 : Xmain;

        /* Putting the legend north or south, the height can now be calculated */
        if (!(im->extra_flags & GRAPH_NOLEGEND)) {
            if (im->legendposition == GRAPH_NORTH || im->legendposition == GRAPH_SOUTH) {
                im->legendwidth = im->ximg;
                if (graph_leg_place(im, font_face_cache, 0, errbuf) == -1)
                    return full_size_failed(im);
                /* The legend of many series was higher than the image, and the graph
                 * area was a pixel: it has half of the image at most, and the rows that
                 * are not in it are not drawn, as the ones of a legend at a side. */
                long legend_max = im->yimg / 2;
                if (im->legendheight > legend_max)
                    legend_rows_cut(im, legend_max);
            }
        }

        if ((im->legendposition == GRAPH_NORTH || im->legendposition == GRAPH_SOUTH)
            && !(im->extra_flags & GRAPH_NOLEGEND)) {
            Ymain -= Yxlabel + im->legendheight;
        } else {
            Ymain -= Yxlabel;
        }

        /* reserve space for the title *or* some padding above the graph */
        Ymain -= ytitle;

        /* reserve space for padding below the graph */
        if (im->extra_flags & GRAPH_NOLEGEND) {
            Ymain -= 0.5 * Yspacing;
        }

        if (im->watermark && im->watermark[0] != '\0') {
            Ymain -= Ywatermark;
        }
        /* The graph area has some pixels: with one it was drawn out of the image, or
         * with the limits of the values of a pixel, and it was not an error */
        if ((Xmain < GRAPH_AREA_MIN) || (Ymain < GRAPH_AREA_MIN)) {
            graph_error(errbuf, "the image of %ldx%ld pixels has no place for the graph: its "
                                "labels, title and legend leave %ldx%ld pixels", im->ximg,
                                im->yimg, (long)(Xmain > 0 ? Xmain : 0), (long)(Ymain > 0 ? Ymain : 0));
            return full_size_failed(im);
        }
        im->ysize = Ymain;
        im->full_xmain = im->xsize;
        im->full_ymain = im->ysize;
    } else {
        /* dimension options -width and -height refer to the dimensions of the main graph area */

        /* The actual size of the image to draw is determined from
         ** several sources.  The size given on the command line is
         ** the graph area but we need more as we have to draw labels
         ** and other things outside the graph area.
         */

        if (elements) {
            Xmain = im->xsize;  // + Xspacing;
            Ymain = im->ysize;
        }

        im->ximg = Xmain + Xylabel;

        if ((im->legendposition == GRAPH_WEST || im->legendposition == GRAPH_EAST)
            && !(im->extra_flags & GRAPH_NOLEGEND)) {
            im->ximg += im->legendwidth;    // + Xspacing;
        }
        if (im->second_axis_scale != 0) {
            im->ximg += Xylabel;
        }

        im->ximg += xvertical + xvertical2;
        /* with the width of the image the title has its lines */
        ytitle = title_height(im, font_face_cache, Yspacing, errbuf);
        if (ytitle < 0)
            return -1;

        if (!(im->extra_flags & GRAPH_NOLEGEND)) {
            if (im->legendposition == GRAPH_NORTH || im->legendposition == GRAPH_SOUTH) {
                im->legendwidth = im->ximg;
                if (graph_leg_place(im, font_face_cache, 0, errbuf) == -1) {
                    return -1;
                }
            }
        }

        im->yimg = Ymain + Yxlabel;
        if ((im->legendposition == GRAPH_NORTH || im->legendposition == GRAPH_SOUTH)
            && !(im->extra_flags & GRAPH_NOLEGEND)) {
            im->yimg += im->legendheight;
        }

        /* reserve space for the title *or* some padding above the graph */
        if (ytitle) {
            im->yimg += ytitle;
        } else {
            im->yimg += 1.5 * Yspacing;
        }
        /* reserve space for padding below the graph */
        if (im->extra_flags & GRAPH_NOLEGEND) {
            im->yimg += 0.5 * Yspacing;
        }

        if (im->watermark && im->watermark[0] != '\0') {
            im->yimg += Ywatermark;
        }
    }


    /* In case of putting the legend in west or east position the first
     ** legend calculation might lead to wrong positions if some items
     ** are not aligned on the left hand side (e.g. centered) as the
     ** legendwidth might have been increased after the item was placed.
     ** In this case the positions have to be recalculated.
     */
    if (!(im->extra_flags & GRAPH_NOLEGEND)) {
        if (im->legendposition == GRAPH_WEST || im->legendposition == GRAPH_EAST) {
            if (graph_leg_place(im, font_face_cache, 0, errbuf) == -1) {
                return -1;
            }

            /* The legend is at a side of the graph, from the title down, and it can
             ** be higher than the graph. The image grows for it to be whole or, if its
             ** size is the one that was set, the rows that are not in it are not drawn.
             */
            long bottom = 0;
            if (im->watermark && im->watermark[0] != '\0')
                bottom = Ywatermark;
            if (!(im->extra_flags & GRAPH_FULL_SIZE_MODE)) {
                if (im->yimg < ytitle + im->legendheight + bottom)
                    im->yimg = ytitle + im->legendheight + bottom;
            } else {
                for (long i = 0; i < im->items_num; i++) {
                    if (ytitle + im->items[i].leg_y > (double)(im->yimg - bottom))
                        im->items[i].text[0] = '\0';
                }
            }
        }
    }

    /* After calculating all dimensions
     ** it is now possible to calculate
     ** all offsets.
     */
    switch (im->legendposition) {
        case GRAPH_NORTH:

            im->xOriginLegend = 0;
            im->yOriginLegend = ytitle;

            im->xOriginLegendY = 0;
            /* the middle of the graph, that has the labels of the time below it */
            im->yOriginLegendY = ytitle + im->legendheight + (Ymain / 2);

            im->xorigin = xvertical + Xylabel;
            im->yorigin = ytitle + im->legendheight + Ymain;

            im->xOriginLegendY2 = xvertical + Xylabel + Xmain;
            if (im->second_axis_scale != 0)
                im->xOriginLegendY2 += Xylabel;
            im->yOriginLegendY2 = ytitle + im->legendheight + (Ymain / 2);
            break;
        case GRAPH_WEST:

            im->xOriginLegend = 0;
            im->yOriginLegend = ytitle;

            im->xOriginLegendY = im->legendwidth;
            im->yOriginLegendY = ytitle + (Ymain / 2);

            im->xorigin = im->legendwidth + xvertical + Xylabel;
            im->yorigin = ytitle + Ymain;

            im->xOriginLegendY2 = im->legendwidth + xvertical + Xylabel + Xmain;
            if (im->second_axis_scale != 0)
                im->xOriginLegendY2 += Xylabel;
            im->yOriginLegendY2 = ytitle + (Ymain / 2);
            break;
        case GRAPH_SOUTH:

            im->xOriginLegend = 0;
            im->yOriginLegend = ytitle + Ymain + Yxlabel;

            im->xOriginLegendY = 0;
            im->yOriginLegendY = ytitle + (Ymain / 2);

            im->xorigin = xvertical + Xylabel;
            im->yorigin = ytitle + Ymain;

            im->xOriginLegendY2 = xvertical + Xylabel + Xmain;
            if (im->second_axis_scale != 0)
                im->xOriginLegendY2 += Xylabel;
            im->yOriginLegendY2 = ytitle + (Ymain / 2);
            break;
        case GRAPH_EAST:

            im->xOriginLegend = xvertical + Xylabel + Xmain + xvertical2;
            if (im->second_axis_scale != 0)
                im->xOriginLegend += Xylabel;
            im->yOriginLegend = ytitle;

            im->xOriginLegendY = 0;
            im->yOriginLegendY = ytitle + (Ymain / 2);

            im->xorigin = xvertical + Xylabel;
            im->yorigin = ytitle + Ymain;

            im->xOriginLegendY2 = xvertical + Xylabel + Xmain;
            if (im->second_axis_scale != 0)
                im->xOriginLegendY2 += Xylabel;
            im->yOriginLegendY2 = ytitle + (Ymain / 2);
            break;
    }

    graph_ytr(im, NAN);
    return 0;
}

int graph_size_location(graph_image_t *im, xvg_font_face_cache_t *font_face_cache, int elements,
                        char *errbuf)
{
    locale_t old = graph_locale_enter();
    int result = graph_size_location_c(im, font_face_cache, elements, errbuf);
    graph_locale_leave(old);
    return result;
}
