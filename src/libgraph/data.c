// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright by Tobi Oetiker, 1997-2019
// SPDX-FileContributor: Tobi Oetiker

/* A value for every pixel of the graph, and the limits of the values */

#include "libgraph/internal.h"


/* If two numbers are at most max_ulps representable doubles apart, as in
 * http://www.cygnus-software.com/papers/comparingfloats/comparingfloats.htm . In double:
 * in float the limits of big values that are near, as the ones of counters, were equal. */
bool graph_almost_equal(double a, double b, int max_ulps)
{
    /* a NAN is not equal to anything, also if it has the same bits */
    if (isnan(a) || isnan(b))
        return false;
    if (a == b)
        return true;

    /* the bits in the order of the numbers, as unsigned integers that do not overflow */
    uint64_t ua, ub;
    memcpy(&ua, &a, sizeof(ua));
    memcpy(&ub, &b, sizeof(ub));
    const uint64_t sign = UINT64_C(1) << 63;
    ua = (ua & sign) ? ~ua : (ua | sign);
    ub = (ub & sign) ? ~ub : (ub | sign);

    uint64_t diff = ua > ub ? ua - ub : ub - ua;
    return (max_ulps >= 0) && (diff <= (uint64_t)max_ulps);
}

/* The values of some steps joined as the samples of a step: NAN if none has a value */
double graph_join_steps(const double *data, size_t num, cf_t cf)
{
    double value = NAN;
    double sum = 0;
    size_t values = 0;
    for (size_t i = 0; i < num; i++) {
        double sample = data[i];
        if (isnan(sample))
            continue;
        values++;
        sum += sample;
        if (values == 1)
            value = sample;
        else if (cf == GRAPH_CF_MINIMUM)
            value = sample < value ? sample : value;
        else if (cf == GRAPH_CF_MAXIMUM)
            value = sample > value ? sample : value;
        else if (cf == GRAPH_CF_LAST)
            value = sample;
    }
    if ((cf == GRAPH_CF_AVERAGE) && (values > 1))
        value = sum / (double)values;
    return value;
}

/* The value of an item in the pixel from time to next. A step that is not shorter than
 * the pixel has its value in all the pixels where it is. With shorter ones, as in full
 * size mode, where the graph area is narrower than the width that made the step, the
 * steps that start in the pixel are joined as the samples of a step: the value of a
 * pixel was only the one of the step at its start, and a peak in other one was not
 * drawn. */
static double pixel_value(const graph_item_t *data, cf_t cf, graph_ms_t time, graph_ms_t next,
                          double pixstep)
{
    if ((data->data == NULL) || (data->step <= 0) || (data->end <= data->start) ||
        (next <= data->start) || (time >= data->end))
        return NAN;

    size_t num = (size_t)((data->end - data->start) / data->step);
    if (num == 0)
        return NAN;
    /* every step has the start of some pixel: all of them are drawn */
    if ((double)data->step >= pixstep) {
        if (time < data->start)
            return NAN;
        size_t idx = (size_t)((time - data->start) / data->step);
        return idx < num ? data->data[idx] : NAN;
    }
    /* the steps that start in [time, next) */
    graph_ms_t from = time > data->start ? time - data->start : 0;
    size_t first = (size_t)(from / data->step) + (from % data->step != 0 ? 1 : 0);
    size_t after = (size_t)((next - data->start) / data->step) +
                   ((next - data->start) % data->step != 0 ? 1 : 0);
    if (after > num)
        after = num;
    if (first >= after) {
        /* none: the one where the pixel starts */
        if (time < data->start)
            return NAN;
        size_t idx = (size_t)(from / data->step);
        return idx < num ? data->data[idx] : NAN;
    }
    return graph_join_steps(&data->data[first], after - first, cf);
}

/* massage data so, that we get one value for each x coordinate in the graph */
int graph_data_proc(graph_image_t *im, char *errbuf)
{
    /* memory for the processed data */
    for (int i = 0; i < im->items_num; i++) {
        if ((im->items[i].gf == GF_LINE) ||
            (im->items[i].gf == GF_AREA) ||
            (im->items[i].gf == GF_TICK)) {
            /* the image can be drawn several times */
            free(im->items[i].p_data);
            im->items[i].p_data = malloc((im->xsize + 1) * sizeof(double));
            if (im->items[i].p_data == NULL) {
                graph_error(errbuf, "out of memory");
                return -1;
            }
        }
    }
    im->prepared_xsize = im->xsize;

    /* how much time passes in one pixel */
    double pixstep = (double) (im->end - im->start) / (double) im->xsize;
    double minval = NAN;
    double maxval = NAN;
    for (int i = 0; i < im->xsize; i++) { /* for each pixel */
        /* time of the current step, that can be before 1970 */
        graph_ms_t gr_time = im->start + (graph_ms_t)(pixstep * i);
        graph_ms_t gr_next = i + 1 < im->xsize ? im->start + (graph_ms_t)(pixstep * (i + 1))
                                               : im->end;

        for (int ii = 0; ii < im->items_num; ii++) {
            double paintval = 0.0;
            double value;

            switch (im->items[ii].gf) {
                case GF_LINE:
                case GF_AREA:
                case GF_TICK:
                    if (im->items[ii].stack)
                        paintval = im->items[im->items[ii].stack_over].stack_sum;
                    value = im->items[ii].yrule;
                    if (isnan(value) || (im->items[ii].gf == GF_TICK)) {
                        /* The time of the data doesn't necessarily match
                         ** the time of the graph. Beware.
                         */
                        const graph_item_t *data = &im->items[im->items[ii].vidx];
                        value = pixel_value(data, data->cf, gr_time, gr_next, pixstep);
                    };

                    if (!isnan(value)) {
                        paintval += value;
                        im->items[ii].p_data[i] = paintval;
                        im->items[ii].stack_sum = paintval;
                        /* GF_TICK: the data values are not
                         ** relevant for min and max
                         */
                        if (isfinite(paintval) && (im->items[ii].gf != GF_TICK)) {
                            if ((isnan(minval) || (paintval < minval)) &&
                                !(graph_axis_log(im) && paintval <= 0.0)) {
                                minval = paintval;
                            }
                            if (isnan(maxval) || paintval > maxval)
                                maxval = paintval;
                        }
                    } else {
                        im->items[ii].p_data[i] = NAN;
                        /* the ones over it are drawn over the ones below */
                        im->items[ii].stack_sum = paintval;
                    }
                    break;
                default:
                    break;
            }
        }
    }

    /* if min or max have not been assigned a value this is because
       there was no data in the graph ... this is not good ...
       lets set these to dummy values then ... */

    /* Without data the limits that were set are kept, also without rigid: the ones that
     * are not set are made from them, and only without any they are the dummy ones */
    bool set_min = !isnan(im->minval) && (!graph_axis_log(im) || (im->minval > 0));
    bool set_max = !isnan(im->maxval) && (!graph_axis_log(im) || (im->maxval > 0));
    if (graph_axis_log(im)) {
        if (isnan(minval) || isnan(maxval) || maxval <= 0) {
            if (set_min || set_max) {
                minval = set_min ? im->minval : im->maxval / 10;
                maxval = set_max ? im->maxval : im->minval * 10;
            } else {
                minval = 0.0;   /* catching this right away below */
                maxval = 5.1;
            }
        }
        /* in logarithm mode, where minval is smaller or equal
           to 0 make the beast just way smaller than maxval */
        if (minval <= 0)
            minval = maxval / 10e8;
    } else {
        if (isnan(minval) || isnan(maxval)) {
            if (set_min || set_max) {
                minval = set_min ? im->minval : im->maxval - 1;
                maxval = set_max ? im->maxval : im->minval + 1;
            } else {
                minval = 0.0;
                maxval = 1.0;
            }
        }
    }

    /* An area is read by its surface: without a limit that was set, the axis has the
     * zero, where the areas start. Lines are closer to their values, as in rrdtool. */
    if (!graph_axis_log(im)) {
        bool area = false;
        for (int i = 0; !area && (i < im->items_num); i++)
            area = im->items[i].gf == GF_AREA;
        if (area && isnan(im->minval) && (minval > 0))
            minval = 0;
        if (area && isnan(im->maxval) && (maxval < 0))
            maxval = 0;
    }

    /* adjust min and max values given by the user */
    /* for logscale we add something on top */
    if (isnan(im->minval) || ((!im->rigid) && im->minval > minval)) {
        if (graph_axis_log(im))
            im->minval = minval / 2.0;
        else
            im->minval = minval;
    }

    if (isnan(im->maxval) || ((!im->rigid) && im->maxval < maxval)) {
        if (graph_axis_log(im))
            im->maxval = maxval * 2.0;
        else
            im->maxval = maxval;
    }

    if (!isnan(im->minval) && (im->rigid && im->allow_shrink && im->minval < minval)) {
        if (graph_axis_log(im))
            im->minval = minval / 2.0;
        else
            im->minval = minval;
    }
    if (!isnan(im->maxval) && (im->rigid && im->allow_shrink && im->maxval > maxval)) {
        if (graph_axis_log(im))
            im->maxval = maxval * 2.0;
        else
            im->maxval = maxval;
    }

    /* make sure min is smaller than max: by the sign of max, a min of a rigid limit over
     * max, that are all negative, has to be below it. A limit that was set and is at the
     * other side of the data is kept, and the one of the data goes after it: the lower
     * limit that was set was lost, and the axis was the one of the data. */
    if (im->minval > im->maxval) {
        bool min_set = !isnan(im->minval_set) && (im->minval == im->minval_set);
        bool max_set = !isnan(im->maxval_set) && (im->maxval == im->maxval_set);
        if (min_set && !max_set) {
            if (graph_axis_log(im))
                im->maxval = im->minval * 10;
            else
                im->maxval = im->minval != 0 ? im->minval + fabs(im->minval) * 0.01 : 1.0;
        } else if (max_set && !min_set) {
            if (graph_axis_log(im))
                im->minval = im->maxval / 10;
            else
                im->minval = im->maxval != 0 ? im->maxval - fabs(im->maxval) * 0.01 : -1.0;
        } else if (im->maxval > 0) {
            im->minval = 0.99 * im->maxval;
        } else {
            im->minval = 1.01 * im->maxval;
        }
    }

    /* make sure min and max are not equal */
    if (graph_almost_equal(im->minval, im->maxval, 4)) {
        if (im->maxval > 0)
            im->maxval *= 1.01;
        else
            im->maxval *= 0.99;
        /* make sure min and max are not both zero */
        if (graph_almost_equal(im->maxval, 0, 4))
            im->maxval = 1.0;
    }

    return 0;
}
