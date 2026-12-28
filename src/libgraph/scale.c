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

/* Find the SI prefix of a number: the number is divided by its factor. Beyond the
 * prefixes that there are, the prefix is the power of the factor, as e303 or *2^1000, and
 * it returns false. */
bool graph_auto_scale(graph_image_t *im, double *value, char *symbol_buf, size_t symbol_size,
                      double *magfact)
{
    int sindex = 0;
    *magfact = 1.0;
    /* an infinite value is written as it is */
    if ((*value != 0.0) && isfinite(*value)) {
        double number = *value;
        double digits = floor(log(fabs(number)) / log((double) im->base));
        /* bytes and bits have no parts: less than one is not in thousandths */
        if (im->unit_whole && (digits < 0))
            digits = 0;
        /* the factor is not zero nor infinite */
        sindex = (int)graph_scale_digits(im->base, digits);
        *magfact = pow((double) im->base, (double) sindex);
        /* With the base 1024 a value can have four digits before the next prefix, and
           with two decimals 999.996 is written as 1000.00: the next prefix is used for
           it to have three at most. Less than one keeps as many as it has. */
        if (fabs(number / *magfact) >= 999.995) {
            double next = pow((double) im->base, (double) (sindex + 1));
            if (isfinite(next)) {
                sindex++;
                *magfact = next;
            }
        }
        *value = number / *magfact;
    }

    return graph_si_prefix(im->base, sindex, symbol_buf, symbol_size);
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
        viewdigits = digits;
    }

    im->magfact = pow((double) base, digits);
    im->viewfactor = im->magfact / pow((double) im->base, viewdigits);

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

    if (isnan(im->ygridstep)) {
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
