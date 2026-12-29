// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright by Tobi Oetiker, 1997-2019
// SPDX-FileContributor: Tobi Oetiker

/* Scale of the axis of values */

#include "libgraph/internal.h"

/* sensible y label intervals ...*/
static const ylab_t ylab[] = {
    {  0.1, {1, 2,  5, 10}},
    {  0.2, {1, 5, 10, 20}},
    {  0.5, {1, 2,  4, 10}},
    {  1.0, {1, 2,  5, 10}},
    {  2.0, {1, 5, 10, 20}},
    {  5.0, {1, 2,  4, 10}},
    { 10.0, {1, 2,  5, 10}},
    { 20.0, {1, 5, 10, 20}},
    { 50.0, {1, 2,  4, 10}},
    {100.0, {1, 2,  5, 10}},
    {200.0, {1, 5, 10, 20}},
    {500.0, {1, 2,  4, 10}},
    {  0.0, {0, 0,  0,  0}}
};

/* translate a time into the x coordinate, that is not of a whole pixel: what is drawn
   there is what rounds it */
double graph_xtr(const graph_image_t *im, graph_ms_t mytime)
{
    return (double) im->xorigin + (double) im->xsize * (double) (mytime - im->start) /
                                  (double) (im->end - im->start);
}

/* translate data values into y coordinates */
double graph_ytr(graph_image_t *im, double value)
{
    double yval;
    if (isnan(value)) {
        if (!graph_axis_log(im))
            im->y_pixie = (double) im->ysize / (im->maxval - im->minval);
        else
            im->y_pixie =
                (double) im->ysize / (log10(im->maxval) - log10(im->minval));
        yval = im->yorigin;
    } else if (!graph_axis_log(im)) {
        yval = im->yorigin - im->y_pixie * (value - im->minval);
    } else {
        if (value < im->minval) {
            yval = im->yorigin;
        } else {
            yval = im->yorigin - im->y_pixie * (log10(value) - log10(im->minval));
        }
    }
    /* A value far from the limits, as one near DBL_MAX with limits that are far from
     * each other, can be infinite: what is out of the graph is not drawn far away */
    double top = (double)im->yorigin - 10.0 * (double)im->ysize;
    double bottom = (double)im->yorigin + 10.0 * (double)im->ysize;
    if (!(yval >= top))
        yval = isnan(yval) ? (double)im->yorigin : top;
    else if (yval > bottom)
        yval = bottom;
    return yval;
}

/* The prefix of a power of the base, as k for 1000^1, and a space without power. Beyond
 * the prefixes that there are it is the power, as e303 or *2^1000, and it returns false. */
bool graph_si_prefix(long base, int sindex, char *buf, size_t size)
{
    if ((sindex >= -graph_si_symbcenter) &&
        (sindex < GRAPH_SI_SYMBOLS - graph_si_symbcenter)) {
        snprintf(buf, size, "%c", graph_si_symbol[sindex + graph_si_symbcenter]);
        return true;
    }
    if (base == 1024)
        snprintf(buf, size, "*2^%d", 10 * sindex);
    else
        snprintf(buf, size, "e%d", 3 * sindex);
    return false;
}

/* The unit of an axis: the one of the left axis is in the fields of the image */
graph_unit_t graph_axis_unit(const graph_image_t *im, bool right)
{
    if (right)
        return im->right_unit;
    graph_unit_t unit = {.base = im->base, .whole = im->unit_whole, .parts = im->unit_parts,
                         .apart = im->unit_apart, .no_prefix = im->unit_no_prefix,
                         .factor = im->unit_factor};
    snprintf(unit.text, sizeof(unit.text), "%s", im->unit);
    return unit;
}

/* The unit after a number, with its prefix: kB, or k errors if the unit is a word, that
 * is apart from it. The prefix that is a space is none. */
void graph_unit_text(const graph_unit_t *unit, const char *prefix, char *buf, size_t size)
{
    prefix += strspn(prefix, " ");
    snprintf(buf, size, "%s%s%s", prefix, unit->apart && (prefix[0] != '\0') ? " " : "",
             unit->text);
}

/* Find the SI prefix of a number: the number is divided by its factor. Beyond the
 * prefixes that there are, the prefix is the power of the factor, as e303 or *2^1000, and
 * it returns false. The number is by the factor of its unit, 1 if it has none: the
 * prefix is the one of the unit that is written, as the seconds of the milliseconds. */
bool graph_unit_scale(const graph_unit_t *unit, double *value, char *symbol_buf,
                      size_t symbol_size, double *magfact)
{
    int sindex = 0;
    double factor = unit->factor;
    *magfact = 1.0;
    /* an infinite value is written as it is */
    if ((*value != 0.0) && isfinite(*value)) {
        double number = *value * factor;
        double digits = floor(log(fabs(number)) / log((double) unit->base));
        /* bytes and bits have no parts: less than one is not in thousandths */
        if (unit->whole && (digits < 0))
            digits = 0;
        /* and seconds have only parts: a thousand of them is not a kilosecond */
        if (unit->parts && (digits > 0))
            digits = 0;
        /* the factor is not zero nor infinite */
        sindex = (int)graph_scale_digits(unit->base, digits);
        *magfact = pow((double) unit->base, (double) sindex);
        /* With the base 1024 a value can have four digits before the next prefix, and
           with two decimals 999.996 is written as 1000.00: the next prefix is used for
           it to have three at most. Less than one keeps as many as it has. */
        if ((fabs(number / *magfact) >= 999.995) && !(unit->parts && (sindex >= 0))) {
            double next = pow((double) unit->base, (double) (sindex + 1));
            if (isfinite(next)) {
                sindex++;
                *magfact = next;
            }
        }
        *value = number / *magfact;
        /* what the values are divided by, to be the ones that are written */
        *magfact /= factor;
    }

    return graph_si_prefix(unit->base, sindex, symbol_buf, symbol_size);
}

bool graph_auto_scale(graph_image_t *im, double *value, char *symbol_buf, size_t symbol_size,
                      double *magfact)
{
    graph_unit_t unit = graph_axis_unit(im, false);
    return graph_unit_scale(&unit, value, symbol_buf, symbol_size, magfact);
}

/* The value of the left axis where a value of the right one is: the right axis is the
 * left one, in the unit that is written in it, by its factor and plus its shift, and its
 * values are the ones of its unit. */
double graph_right_to_left(const graph_image_t *im, double value)
{
    return (value * im->right_unit.factor - im->second_axis_shift) /
           (im->second_axis_scale * im->unit_factor);
}

/* power prefixes */
const char graph_si_symbol[GRAPH_SI_SYMBOLS] = {
    'y',  /* 1e-24 Yocto */
    'z',  /* 1e-21 Zepto */
    'a',  /* 1e-18 Atto */
    'f',  /* 1e-15 Femto */
    'p',  /* 1e-12 Pico */
    'n',  /* 1e-9  Nano */
    'u',  /* 1e-6  Micro */
    'm',  /* 1e-3  Milli */
    ' ',  /* Base */
    'k',  /* 1e3   Kilo */
    'M',  /* 1e6   Mega */
    'G',  /* 1e9   Giga */
    'T',  /* 1e12  Tera */
    'P',  /* 1e15  Peta */
    'E',  /* 1e18  Exa */
    'Z',  /* 1e21  Zeta */
    'Y'   /* 1e24  Yotta */
};
const int graph_si_symbcenter = 8;

double graph_scale_digits(long base, double digits)
{
    double max = floor(log(DBL_MAX) / log((double) base)) - 1;
    double min = ceil(log(DBL_MIN) / log((double) base)) + 1;
    if (!isfinite(digits))
        return 0;
    return digits < min ? min : digits > max ? max : digits;
}

/* find SI magnitude symbol for the numbers on the y-axis*/
void graph_si_unit(graph_image_t *im)
{
    double biggest = fmax(fabs(im->minval), fabs(im->maxval));
    long base = im->base;
    double digits = floor(log(biggest) / log((double) base));
    /* Bytes and bits have no parts: less than one is not in thousandths, it has no prefix.
     * The scale of the grid is of thousandths, as with the other units: the least step
     * of the grid of values from one is 0.1, and an axis up to 0.05 had neither lines nor
     * labels. It is decimal also with the base 1024: the labels are round numbers. */
    bool parts = im->unit_whole && (digits < 0);
    if (parts) {
        base = 1000;
        digits = floor(log(biggest) / log((double) base));
    }
    digits = graph_scale_digits(base, digits);

    double viewdigits = 0;
    int unitsexponent = graph_axis_units_exponent(im);
    if (unitsexponent != 9999) {
        /* unitsexponent = 9, 6, 3, 0, -3, -6, -9, etc: one that is not a multiple of 3
           is the one below it, also if it is negative */
        viewdigits = floor((double) unitsexponent / 3.0);
    } else if (!parts) {
        /* the prefix is the one of the values in the unit that is written, that the
         * milliseconds are not: 7200 of them are 7.2 s */
        double shown = digits;
        if (im->unit_factor != 1)
            shown = graph_scale_digits(im->base, floor(log(biggest * im->unit_factor) /
                                                       log((double) im->base)));
        /* the seconds have only parts: over one the labels are their number, as with the
         * units without prefixes */
        viewdigits = im->unit_parts && (shown > 0) ? 0 : shown;
    }

    /* the grid is of round numbers of the values, and the labels are in the unit that
     * is written */
    im->magfact = pow((double) base, digits);
    im->viewfactor = im->magfact * im->unit_factor / pow((double) im->base, viewdigits);

    im->viewdigits = (int) viewdigits;
    if (((viewdigits + graph_si_symbcenter) < sizeof(graph_si_symbol)) &&
        ((viewdigits + graph_si_symbcenter) >= 0))
        im->symbol = graph_si_symbol[(int) viewdigits + graph_si_symbcenter];
    else
        im->symbol = '?';   /* its prefix is the power: graph_si_prefix */
}

/*  move min and max values around to become sensible */
void graph_expand_range(graph_image_t *im)
{
    double sensible_values[] = {
       1000.0, 900.0, 800.0, 750.0, 700.0,
        600.0, 500.0, 400.0, 300.0, 250.0,
        200.0, 125.0, 100.0,  90.0,  80.0,
         75.0,   70.0, 60.0,  50.0,  40.0, 30.0,
         25.0,   20.0, 10.0,   9.0,   8.0,
          7.0,    6.0,  5.0,   4.0,   3.5,  3.0,
          2.5,    2.0,  1.8,   1.5,   1.2,  1.0,
          0.8,    0.7,  0.6,   0.5,   0.4,  0.3, 0.2, 0.1, 0.0, -1
    };

    /* A date is not a number with a size: the round numbers of 1700000000 are of years,
     * and the values of an hour were a flat line in an axis of ten. The least amplitude
     * of the alternative scale, of the hundredths of the value, was of months. The limits
     * are the ones of the values, with a tenth of their range at both sides, or at the
     * one that was asked for. */
    bool dates = im->primary_axis_formatter == VALUE_FORMATTER_TIMESTAMP;
    if (isnan(im->ygridstep) && dates) {
        double margin = (im->maxval - im->minval) * 0.1;
        if (!(im->extra_flags & GRAPH_ALTAUTOSCALE_MAX))
            im->minval -= margin;
        if (!(im->extra_flags & GRAPH_ALTAUTOSCALE_MIN))
            im->maxval += margin;
    } else if (isnan(im->ygridstep)) {
        if (im->extra_flags & GRAPH_ALTAUTOSCALE) {
            /* measure the amplitude of the function. Make sure that
               graph boundaries are slightly higher then max/min vals
               so we can see amplitude on the graph */
            /* The least amplitude is two hundredths of the power of ten of the values, in
             * their units: with the factor of their prefix, a value less than one had an
             * axis four times wider than it. */
            double delt = im->maxval - im->minval;
            double adj = delt * 0.1;
            double biggest = fmax(fabs(im->minval), fabs(im->maxval));
            double fact = (biggest > 0) && isfinite(biggest)
                          ? 2.0 * pow(10.0, floor(log10(biggest)) - 2) : 0;
            if (isfinite(fact) && (delt < fact)) {
                adj = (fact - delt) * 0.55;
            }
            im->minval -= adj;
            im->maxval += adj;
        } else if (im->extra_flags & GRAPH_ALTAUTOSCALE_MIN) {
            /* measure the amplitude of the function. Make sure that
               graph boundaries are slightly lower than min vals
               so we can see amplitude on the graph */
            im->minval -= (im->maxval - im->minval) * 0.1;

        } else if (im->extra_flags & GRAPH_ALTAUTOSCALE_MAX) {
            /* measure the amplitude of the function. Make sure that
               graph boundaries are slightly higher than max vals
               so we can see amplitude on the graph */
            im->maxval += (im->maxval - im->minval) * 0.1;
        } else {
            double scaled_min = im->minval / im->magfact;
            double scaled_max = im->maxval / im->magfact;

            for (int i = 1; sensible_values[i] > 0; i++) {
                if (sensible_values[i - 1] >= scaled_min &&
                    sensible_values[i] <= scaled_min)
                    im->minval = sensible_values[i] * (im->magfact);

                if (-sensible_values[i - 1] <= scaled_min &&
                    -sensible_values[i] >= scaled_min)
                    im->minval = -sensible_values[i - 1] * (im->magfact);

                if (sensible_values[i - 1] >= scaled_max &&
                    sensible_values[i] <= scaled_max)
                    im->maxval = sensible_values[i - 1] * (im->magfact);

                if (-sensible_values[i - 1] <= scaled_max &&
                    -sensible_values[i] >= scaled_max)
                    im->maxval = -sensible_values[i] * (im->magfact);
            }
        }
    } else {
        /* adjust min and max to the grid definition if there is one */
        im->minval = (double) im->ylabfact * im->ygridstep *
                     floor(im->minval / ((double) im->ylabfact * im->ygridstep));
        im->maxval = (double) im->ylabfact * im->ygridstep *
                     ceil(im->maxval / ((double) im->ylabfact * im->ygridstep));
    }
}

/* A number of digits of a logarithm, that can be infinite or NaN, as an int */
static int digits_of(double digits)
{
    if (isnan(digits))
        return 0;
    return digits < -400 ? -400 : digits > 400 ? 400 : (int)digits;
}

/* The grid of an axis of dates, in the values of the axis: lines every some seconds,
 * minutes, hours or days, that are times of the clock, a dozen at most, and a label in
 * the ones that have place for it. The grid of the numbers is of the size of the value:
 * for a date it is of years, and an axis of an hour had one line. It returns false if
 * the range has no step, and the grid is the one of the numbers. */
static bool dates_grid(graph_image_t *im, double range)
{
    static const double steps[] = {
        1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 10800, 21600, 43200,
        86400, 2 * 86400, 7 * 86400, 14 * 86400,
    };
    const double lines = 12;
    /* the values by the factor of their unit are seconds */
    double seconds = range * im->unit_factor;
    if (!(seconds > 0) || !isfinite(seconds) || !(im->unit_factor > 0))
        return false;

    /* The range of dates that are near, as two seconds of the ones of now, has the
     * error of numbers of their size: what is over a step by it is that step. */
    double error = 8 * DBL_EPSILON * fmax(fabs(im->minval), fabs(im->maxval)) / fabs(range);
    double over = 1 + (error > 0.01 ? 0.01 : error > 1e-9 ? error : 1e-9);

    double step = 0;
    for (size_t i = 0; (step == 0) && (i < STATIC_ARRAY_SIZE(steps)); i++) {
        if (seconds / steps[i] <= lines * over)
            step = steps[i];
    }
    /* less than a second, or more than some months: 1, 2 or 5 by a power of ten, of
     * seconds or of days */
    if ((step == 0) || (seconds < lines / 2)) {
        double unit = step == 0 ? 86400 : 1;
        double least = seconds / unit / lines;
        double power = pow(10, floor(log10(least)));
        double part = least / power;
        step = (part <= over ? 1 : part <= 2 * over ? 2 : part <= 5 * over ? 5 : 10) *
               power * unit;
    }
    if (!isfinite(step) || !(step > 0) || !isfinite(seconds / step))
        return false;

    im->ygrid_scale.gridstep = step / im->unit_factor;
    /* a label where the ones before and after it are not over it */
    double pixels = (double)im->ysize * step / seconds;
    double needed = 1.8 * im->text_prop[TEXT_PROP_AXIS].size;
    int labfact = 1;
    while ((pixels * labfact < needed) && (labfact < 12))
        labfact++;
    im->ygrid_scale.labfact = labfact;
    return true;
}

/* create a grid on the graph. it determines what to do
   from the values of xsize, start and end */
/* the xaxis labels are determined from the number of seconds per pixel
   in the requested graph */
int graph_calc_horizontal_grid(graph_image_t *im)
{
    int       pixel;
    int       gridind = 0;
    int       decimals, fractionals;

    im->ygrid_scale.labfact = 2;
    im->grid_unitslength = 0;
    double range = im->maxval - im->minval;
    double scaledrange = range / im->magfact;
    /* does the scale of this graph make it impossible to put lines
       on it? If so, give up. */
    if (!isfinite(im->minval) || !isfinite(im->maxval) || !isfinite(range) ||
        !isfinite(scaledrange))
        return -1;

    /* find grid spacing */
    pixel = 1;
    if (isnan(im->ygridstep)) {
        bool alt = (im->extra_flags & GRAPH_ALTYGRID) != 0;
        /* the dates have their grid, if the other one was not asked for */
        if (!alt && (im->primary_axis_formatter == VALUE_FORMATTER_TIMESTAMP) &&
            dates_grid(im, range))
            return 0;
        if (alt) {
            /* find the value with max number of digits. Get number of digits. With
               limits that are 0 the logarithm is -inf, that is not an int. */
            decimals = digits_of(ceil(log10(fmax(fabs(im->maxval), fabs(im->minval)) *
                                            im->viewfactor / im->magfact)));
            if (decimals <= 0)  /* everything is small. make place for zero */
                decimals = 1;
            im->ygrid_scale.gridstep = pow((double) 10,
                                           floor(log10(range / im->magfact * im->viewfactor)))
                                           / im->viewfactor * im->magfact;
            if (im->ygrid_scale.gridstep == 0)  /* range is one -> 0.1 is reasonable scale */
                im->ygrid_scale.gridstep = 0.1;
            /* should have at least 5 lines but no more then 15 */
            if ((range / im->ygrid_scale.gridstep < 5) && im->ygrid_scale.gridstep >= 30)
                im->ygrid_scale.gridstep /= 10;
            if (range / im->ygrid_scale.gridstep > 15)
                im->ygrid_scale.gridstep *= 10;
            if (range / im->ygrid_scale.gridstep > 5) {
                im->ygrid_scale.labfact = 1;
                /* the lines are too near for a label in every one: the pixels between
                 * them, not the values */
                double line_pixels = (double)im->ysize * im->ygrid_scale.gridstep / range;
                if ((range / im->ygrid_scale.gridstep > 8) ||
                    (line_pixels < 1.8 * im->text_prop[TEXT_PROP_AXIS].size))
                    im->ygrid_scale.labfact = 2;
            } else {
                im->ygrid_scale.gridstep /= 5;
                im->ygrid_scale.labfact = 5;
            }
            fractionals = digits_of(floor(log10(im->ygrid_scale.gridstep *
                                                (double) im->ygrid_scale.labfact *
                                                im->viewfactor / im->magfact)));
            if (fractionals < 0) {  /* small amplitude. */
                int len = decimals - fractionals + 1;
                im->grid_unitslength = len + 2;
                im->ygrid_scale.labwidth = len;
                im->ygrid_scale.labprecision = -fractionals;
            } else {
                int len = decimals + 1;

                im->grid_unitslength = len + 2;
                im->ygrid_scale.labwidth = len;
                im->ygrid_scale.labprecision = 0;
            }
            /* The labels with exponent, as 5.00e+30, do not have these digits: their
             * place was the one of a number of 30 digits. And with values so big or so
             * small that the step is not a number, the grid is the classic one: it was
             * drawn without lines and without labels. */
            double biggest = fmax(fabs(im->maxval), fabs(im->minval)) / im->magfact *
                             im->viewfactor;
            if ((biggest >= 1e15) || ((biggest > 0) && (biggest < 0.05)))
                im->grid_unitslength = 0;
            if (!isfinite(im->ygrid_scale.gridstep) || !(im->ygrid_scale.gridstep > 0) ||
                !isfinite(range / im->ygrid_scale.gridstep)) {
                im->grid_unitslength = 0;
                im->ygrid_scale.labfact = 2;
                alt = false;
            }
        }
        if (!alt) { /* classic rrd grid */
            for (int i = 0; ylab[i].grid > 0; i++) {
                /* a range that is very small has many pixels for every line */
                double pixels = (double)im->ysize / (scaledrange / ylab[i].grid);
                pixel = !(pixels < (double)INT_MAX) ? INT_MAX : (int)pixels;
                gridind = i;
                if (pixel >= 5)
                    break;
            }

            for (int i = 0; i < 4; i++) {
                if ((double)pixel * ylab[gridind].lfac[i] >=
                    (1.8 * im->text_prop[TEXT_PROP_AXIS].size)) {
                    im->ygrid_scale.labfact = ylab[gridind].lfac[i];
                    break;
                }
            }

            im->ygrid_scale.gridstep = ylab[gridind].grid * im->magfact;
        }
    } else {
        im->ygrid_scale.gridstep = im->ygridstep;
        im->ygrid_scale.labfact = im->ylabfact;
    }
    return 0;
}
