// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright by Tobi Oetiker, 1997-2019
// SPDX-FileContributor: Tobi Oetiker

/* Legend */

#include "libgraph/internal.h"

/* The value of a consolidation function over the data of an element */
static double print_value(const graph_item_t *data, cf_t cf)
{
    long num = (long)((data->end - data->start) / data->step);
    double value = NAN;
    long valid = 0;

    for (long i = 0; i < num; i++) {
        if (!isfinite(data->data[i]))
            continue;
        if (isnan(value)) {
            value = data->data[i];
            valid++;
            continue;
        }

        switch (cf) {
        case GRAPH_CF_AVERAGE:
            valid++;
            value += data->data[i];
            break;
        case GRAPH_CF_MINIMUM:
            value = fmin(value, data->data[i]);
            break;
        case GRAPH_CF_MAXIMUM:
            value = fmax(value, data->data[i]);
            break;
        case GRAPH_CF_LAST:
            value = data->data[i];
            break;
        }
    }
    if ((cf == GRAPH_CF_AVERAGE) && (valid > 1))
        value /= valid;

    return value;
}

/* A value without a format of its own: the number, with two decimals or a dash if there
 * is no value, and after it the unit with its prefix, as in the axis. */
static void stat_text(graph_image_t *im, const graph_item_t *item, char *number,
                      size_t number_size, char *unit, size_t unit_size)
{
    double value = print_value(&im->items[item->vidx], item->cf);
    char symbol_buf[GRAPH_SI_SYMBOL_SIZE] = "";
    char *symbol = symbol_buf;
    double magfact = 1;

    unit[0] = '\0';
    if (isnan(value)) {
        snprintf(number, number_size, "-");
        return;
    }

    /* the unit is the one of the axis of the values: they are the ones of the series
     * as they are, also the ones that are drawn in the right axis */
    graph_unit_t axis = graph_axis_unit(im, im->items[item->vidx].right != 0);

    /* The number is the one of the unit that is written after it: with its prefix, or
     * with its factor only, as the percentage of a ratio, that had none and was 0.47%. */
    double number_value = value;
    bool prefixed = true;
    if (item->stat_prefix)
        prefixed = graph_unit_scale(&axis, &number_value, symbol_buf, sizeof(symbol_buf),
                                    &magfact);
    else
        number_value = value * axis.factor;

    /* Beyond the prefixes the number has its exponent, and no prefix. Also the numbers
     * that would have too many digits, or that would be zero: the ones without prefixes,
     * and the ones of a unit that has not the prefixes of less than one, or of more. */
    if (!prefixed) {
        snprintf(number, number_size, "%.2e", value * axis.factor);
        symbol_buf[0] = '\0';
    } else if ((number_value != 0) && isfinite(number_value) &&
               ((fabs(number_value) >= 1e15) || (fabs(number_value) < 0.005))) {
        snprintf(number, number_size, "%.2e", number_value);
    } else {
        snprintf(number, number_size, "%.2f", number_value);
    }

    /* the place of the prefix that is not there is not kept */
    symbol += strspn(symbol, " ");
    if (strcmp(axis.text, "%") == 0) {
        snprintf(unit, unit_size, "%%");
    } else if ((symbol[0] != '\0') || (axis.text[0] != '\0')) {
        char text[GRAPH_UNIT_SIZE + GRAPH_SI_SYMBOL_SIZE + 1];
        graph_unit_text(&axis, symbol, text, sizeof(text));
        snprintf(unit, unit_size, " %s", text);
    }
}

/* The text of a format of printf when there is no value: a dash where the number is,
 * with its width, and nothing where the prefix of the unit is. The format is one that
 * was checked. */
static void format_no_value(const char *format, char *text, size_t size)
{
    size_t len = 0;

    if (size == 0)
        return;

    for (const char *p = format; *p != '\0'; p++) {
        if (*p != '%') {
            if (len + 1 < size)
                text[len++] = *p;
            continue;
        }
        p++;
        if (*p == '%') {
            if (len + 1 < size)
                text[len++] = '%';
            continue;
        }
        if ((*p == 's') || (*p == 'S'))
            continue;

        int width = 0;
        while ((*p != '\0') && (strchr("-+ 0#", *p) != NULL))
            p++;
        for (; isdigit((unsigned char) *p); p++)
            width = width * 10 + (*p - '0');
        if (*p == '.') {
            p++;
            while (isdigit((unsigned char) *p))
                p++;
        }
        if (*p == 'l')
            p++;
        for (int i = 1; (i < width) && (len + 1 < size); i++)
            text[len++] = ' ';
        if (len + 1 < size)
            text[len++] = '-';
        if (*p == '\0')
            break;
    }
    text[len] = '\0';
}

/* Write the values of the legend (GF_GPRINT) */
void graph_print_calc(graph_image_t *im)
{
    /* the prefix of %S, that is the same in all the values of an axis of the legend: %s
     * has one of every value */
    double common_magfacts[2] = {-1, -1};
    char common_symbs[2][GRAPH_SI_SYMBOL_SIZE] = {"", ""};
    char number[64];
    char unit[GRAPH_UNIT_SIZE + 8];

    /* the values without a format are in columns: all of them as wide as the widest */
    int number_width = 6;
    int unit_width = 0;
    for (int i = 0; i < im->items_num; i++) {
        const graph_item_t *item = &im->items[i];
        if ((item->gf != GF_GPRINT) || !item->stat_auto)
            continue;
        stat_text(im, item, number, sizeof(number), unit, sizeof(unit));
        if ((int) strlen(number) > number_width)
            number_width = (int) strlen(number);
        /* a character of the unit, as the one of degrees, can have several bytes */
        if ((int) graph_utf8_chars(unit) > unit_width)
            unit_width = (int) graph_utf8_chars(unit);
    }

    for (int i = 0; i < im->items_num; i++) {
        graph_item_t *item = &im->items[i];

        switch (item->gf) {
        case GF_GPRINT: {
            if (item->stat_auto) {
                stat_text(im, item, number, sizeof(number), unit, sizeof(unit));
                /* the last one of the row is not filled, it ends the row */
                int fill = item->stat_end ? 0 : unit_width - (int) graph_utf8_chars(unit);
                snprintf(item->legend, sizeof(item->legend), "%s %*s%s%*s%s", item->format,
                         number_width, number, unit, fill, "", item->stat_end ? "\\l" : "");
                break;
            }

            double printval = print_value(&im->items[item->vidx], item->cf);
            if (isnan(printval)) {
                format_no_value(item->format, item->legend, sizeof(item->legend));
                break;
            }
            /* the format is not changed: the legend can be made several times */
            char format[sizeof(item->format)];
            snprintf(format, sizeof(format), "%s", item->format);
            int prefix = graph_format_prefix(format);
            double magfact = 1;
            char si_symb[GRAPH_SI_SYMBOL_SIZE] = "";
            /* the prefix is of the unit of the axis of the values */
            int right = im->items[item->vidx].right != 0;
            graph_unit_t axis = graph_axis_unit(im, right);

            if (prefix == 'S') {
                /* %S: all the values of the legend have the unit prefix of the first one
                 * of their axis that is not zero nor infinite, that have none.
                 * common_magfact is less than 0 until it is known. */
                double *common_magfact = &common_magfacts[right];
                char *common_symb = common_symbs[right];
                if (*common_magfact < 0.0) {
                    graph_unit_scale(&axis, &printval, common_symb, GRAPH_SI_SYMBOL_SIZE,
                                     common_magfact);
                    if ((printval == 0.0) || !isfinite(printval))
                        *common_magfact = -1.0;
                } else {
                    printval /= *common_magfact;
                }
                snprintf(si_symb, sizeof(si_symb), "%s", common_symb);
            } else if (prefix == 's') {
                graph_unit_scale(&axis, &printval, si_symb, sizeof(si_symb), &magfact);
            }

            /* the format of the template, that is checked when it is set */
            GRAPH_FORMAT_CHECKED_BEGIN
            snprintf(item->legend, sizeof(item->legend), format, printval, si_symb);
            GRAPH_FORMAT_CHECKED_END
            break;
        }
        case GF_LINE:
        case GF_AREA:
        case GF_TICK:
        case GF_BAND:
        case GF_HRULE:
        case GF_VRULE:
        case GF_COLORBAR:
        case GF_STATE:
        case GF_COMMENT:
        case GF_TEXTALIGN:
            break;
        }
    }
}

/* The legend of a rule out of the graph is not drawn: an hrule depends on the limits
 * of the axis, that are known after graph_prepare */
static bool rule_hidden(const graph_image_t *im, const graph_item_t *item)
{
    if (im->extra_flags & GRAPH_FORCE_RULES_LEGEND)
        return false;
    if (item->gf == GF_HRULE)
        return (item->yrule < im->minval) || (item->yrule > im->maxval);
    if (item->gf == GF_VRULE)
        return (item->xrule < im->start) || (item->xrule > im->end);
    return false;
}

bool graph_leg_rules_changed(const graph_image_t *im)
{
    for (long i = 0; i < im->items_num; i++) {
        const graph_item_t *item = &im->items[i];
        if ((item->gf == GF_HRULE) && (rule_hidden(im, item) != item->rule_hidden))
            return true;
    }
    return false;
}

/* place legends with color spots */
int graph_leg_place(graph_image_t *im, xvg_font_face_cache_t* cache, int calc_width,
                    char *errbuf)
{
    /* graph labels */
    int       interleg = im->text_prop[TEXT_PROP_LEGEND].size * 2.0;
    int       border = im->text_prop[TEXT_PROP_LEGEND].size * 2.0;
    int       fill = 0, fill_last;
    double    legendwidth;  // = im->ximg - 2 * border;
    int       leg_c = 0;
    int       leg_y = 0;    //im->yimg;
    int       leg_cc;
    double    glue = 0;
    int       i, ii, mark = 0;
    char      default_txtalign = GRAPH_TXA_JUSTIFIED; /*default line orientation */
    int      *legspace;

    if (calc_width) {
        legendwidth = 0;
    } else {
        legendwidth = im->legendwidth - 2 * border;
    }


    if (!(im->extra_flags & GRAPH_NOLEGEND) && !(im->extra_flags & GRAPH_ONLY_GRAPH)) {
        /* one more: with no items malloc(0) can be NULL, that is not an error */
        if ((legspace = calloc((size_t)im->items_num + 1, sizeof(int))) == NULL) {
            graph_error(errbuf, "out of memory");
            return -1;
        }

        for (i = 0; i < im->items_num; i++) {
            char      prt_fctn; /*special printfunctions */

            /* The text that is drawn is the legend without its control code. The
               legend is not changed: it can be placed several times. */
            char     *legend = im->items[i].text;
            snprintf(legend, sizeof(im->items[i].text), "%s", im->items[i].legend);

            fill_last = fill;
            /* hide legends for rules which are not displayed */
            if (im->items[i].gf == GF_TEXTALIGN) {
                default_txtalign = im->items[i].txtalign;
            }

            im->items[i].rule_hidden = rule_hidden(im, &im->items[i]);
            if (im->items[i].rule_hidden)
                legend[0] = '\0';

            leg_cc = strlen(legend);
            /* is there a control code at the end of the legend string ? */
            if (leg_cc >= 2 && legend[leg_cc - 2] == '\\') {
                prt_fctn = legend[leg_cc - 1];
                leg_cc -= 2;
                legend[leg_cc] = '\0';
            } else {
                prt_fctn = '\0';
            }
            /* only valid control codes */
            if ((prt_fctn != 'l') && (prt_fctn != 'n') &&   /* a synonym for l */
                (prt_fctn != 'r') && (prt_fctn != 'j') &&
                (prt_fctn != 'c') && (prt_fctn != 'u') &&
                (prt_fctn != '.') && (prt_fctn != 's') &&
                (prt_fctn != '\0') && (prt_fctn != 'g')) {
                free(legspace);
                graph_error(errbuf, "unknown control code '\\%c' at the end of the legend '%.200s'",
                                    prt_fctn, legend);
                return -1;
            }
            /* \n -> \l */
            if (prt_fctn == 'n') {
                prt_fctn = 'l';
            }
            /* \. is a null operation to allow strings ending in \x */
            if (prt_fctn == '.') {
                prt_fctn = '\0';
            }

            /* remove excess space from the end of the legend for \g */
            while (prt_fctn == 'g' &&
                   leg_cc > 0 && legend[leg_cc - 1] == ' ') {
                leg_cc--;
                legend[leg_cc] = '\0';
            }

            if (leg_cc != 0) {

                /* no interleg space if string ends in \g */
                legspace[i] = (prt_fctn == 'g' ? 0 : interleg);
                if (fill > 0) {
                    fill += legspace[i];
                }
                fill += graph_text_width(cache,
                                         im->text_prop[TEXT_PROP_LEGEND].font,
                                         im->text_prop[TEXT_PROP_LEGEND].size, legend);
                leg_c++;
            } else {
                legspace[i] = 0;
            }
            /* who said there was a special tag ... ? */
            if (prt_fctn == 'g') {
                prt_fctn = '\0';
            }
            /* One that ends its row and does not fit in it goes to the next one, that it
             * ends, as the ones without code do: the last value of the stats was drawn
             * out of the image. */
            if (!calc_width && (leg_cc != 0) && (leg_c > 1) && (fill > legendwidth)) {
                prt_fctn = '\0';
            }

            if (prt_fctn == '\0') {
                if (calc_width && (fill > legendwidth)) {
                    legendwidth = fill;
                }
                if (i == im->items_num - 1 || fill > legendwidth) {
                    /* just one legend item is left right or center */
                    switch (default_txtalign) {
                    case GRAPH_TXA_RIGHT:
                        prt_fctn = 'r';
                        break;
                    case GRAPH_TXA_CENTER:
                        prt_fctn = 'c';
                        break;
                    case GRAPH_TXA_JUSTIFIED:
                        prt_fctn = 'j';
                        break;
                    default:
                        prt_fctn = 'l';
                        break;
                    }
                }
                /* is it time to place the legends ? */
                if (fill > legendwidth) {
                    if (leg_c > 1) {
                        /* go back one */
                        i--;
                        fill = fill_last;
                        leg_c--;
                    }
                }
                if (leg_c == 1 && prt_fctn == 'j') {
                    prt_fctn = 'l';
                }
            }

            if (prt_fctn != '\0') {
                double leg_x = border;
                if (leg_c >= 2 && prt_fctn == 'j') {
                    glue =
                        (double) (legendwidth - fill) / (double) (leg_c - 1);
                } else {
                    glue = 0;
                }
                if (prt_fctn == 'c')
                    leg_x = border + (double) (legendwidth - fill) / 2.0;
                if (prt_fctn == 'r')
                    leg_x = legendwidth - fill + border;
                for (ii = mark; ii <= i; ii++) {
                    if (im->items[ii].text[0] == '\0')
                        continue;   /* skip empty legends */
                    im->items[ii].leg_x = leg_x;
                    im->items[ii].leg_y = leg_y + border;
                    leg_x += (double) graph_text_width(cache,
                                                       im->text_prop[TEXT_PROP_LEGEND].font,
                                                       im->text_prop[TEXT_PROP_LEGEND].size,
                                                       im->items[ii].text)
                        + (double) legspace[ii]
                        + glue;
                }
                if (leg_x > border || prt_fctn == 's')
                    leg_y += im->text_prop[TEXT_PROP_LEGEND].size * 1.8;
                if (prt_fctn == 's')
                    leg_y -= im->text_prop[TEXT_PROP_LEGEND].size;
                if (prt_fctn == 'u')
                    leg_y -= im->text_prop[TEXT_PROP_LEGEND].size * 1.8;

                if (calc_width && (fill > legendwidth)) {
                    legendwidth = fill;
                }
                fill = 0;
                leg_c = 0;
                mark = ii;
            }
        }

        if (calc_width) {
            im->legendwidth = legendwidth + 2 * border;
        } else {
            im->legendheight = leg_y + border * 0.6;
        }
        free(legspace);
    }

    return 0;
}
