// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright by Tobi Oetiker, 1997-2019
// SPDX-FileContributor: Tobi Oetiker

/* Grid, axis and title */

#include "libgraph/internal.h"
#include "libutils/common.h"

/* A value of the right axis with its format: the text after the number is empty */
static void right_axis_label(const graph_image_t *im, char *label, size_t size, double value)
{
    char format[GRAPH_FORMAT_SIZE];
    snprintf(format, sizeof(format), "%s", im->second_axis_format);
    graph_format_prefix(format);
    /* the number has no prefix: the %s after it is the unit of the axis, if it has one */
    GRAPH_FORMAT_CHECKED_BEGIN
    snprintf(label, size, format, value, im->right_unit.text);
    GRAPH_FORMAT_CHECKED_END
}

/* The unit of the numbers of the right axis: they are the ones that are written, with
 * the factor of the unit of the axis already. Without its prefixes they have none. */
static bool right_unit_scale(const graph_image_t *im, double *value, char *symbol,
                             size_t symbol_size, double *magfact)
{
    graph_unit_t unit = im->right_unit;
    unit.factor = 1;
    if (unit.no_prefix) {
        *magfact = 1;
        snprintf(symbol, symbol_size, " ");
        return true;
    }
    return graph_unit_scale(&unit, value, symbol, symbol_size, magfact);
}

/* A number of the right axis with its prefix and the unit of the axis: without unit
 * it is as it was, the number and the prefix, that is a space if there is none */
static void right_unit_label(const graph_image_t *im, char *label, size_t size, const char *number,
                             const char *symbol)
{
    if (im->right_unit.text[0] == '\0') {
        snprintf(label, size, "%s %s", number, symbol);
        return;
    }
    char text[GRAPH_UNIT_SIZE + GRAPH_SI_SYMBOL_SIZE + 1];
    graph_unit_text(&im->right_unit, symbol, text, sizeof(text));
    /* as in the left axis: the % is joined to the number */
    snprintf(label, size, "%s%s%s", number, strcmp(text, "%") != 0 ? " " : "", text);
}

/* The digits that a double has exactly */
#define GRID_DIGITS_MAX 15

/* Decimals that make the labels of a grid different: the ones of the step between them,
 * as 2 for 0.25, and at least min. A value far from zero with a small step, as
 * 2000000010 in G with a label every 10, has 2.00000001: with the decimals of its size
 * all the labels were 2.0. biggest is the biggest value of the axis: the digits before
 * the point and the decimals are not more than the ones of a double. */
static int grid_decimals(double biggest, double step, int min)
{
    if (!(step > 0) || !isfinite(step) || !isfinite(biggest))
        return min;
    int whole = biggest >= 1 ? (int)floor(log10(biggest)) + 1 : 1;
    int max = GRID_DIGITS_MAX - whole;
    for (int decimals = min; decimals <= max; decimals++) {
        double scaled = step * pow(10.0, decimals);
        if (fabs(scaled - round(scaled)) <= 1e-6 * scaled)
            return decimals;
    }
    return max > min ? max : min;
}

/* Digits after the point of a number with exponent, as 4.00e+300, that make the labels
 * of a grid different: 2 at least */
static int grid_exponent_digits(double biggest, double step)
{
    if (!(step > 0) || !isfinite(step) || !(biggest > 0) || !isfinite(biggest))
        return 2;
    int digits = (int)ceil(log10(biggest / step) - 1e-9);
    return digits < 2 ? 2 : digits > GRID_DIGITS_MAX ? GRID_DIGITS_MAX : digits;
}

/* Label of a value, already scaled, of the left axis, with that number of decimals.
 * With exponent digits, not less than 0, the number is written with them and with its
 * exponent, as 4.00e+300. */
static void left_axis_label(const graph_image_t *im, char *label, size_t size, double value,
                            bool zero, int decimals, int exponent)
{
    /* the prefix of the unit and the unit, like kB, or like k errors if the unit is a
     * word that is apart from it */
    char unit[sizeof(im->unit) + GRAPH_SI_SYMBOL_SIZE + 1] = "";
    char prefix[GRAPH_SI_SYMBOL_SIZE] = "";
    if (!zero && (graph_si_prefix(im->base, im->viewdigits, prefix, sizeof(prefix))) &&
        (prefix[0] == ' '))
        prefix[0] = '\0';
    snprintf(unit, sizeof(unit), "%s%s%s", prefix,
             im->unit_apart && (prefix[0] != '\0') ? " " : "", im->unit);

    if ((im->primary_axis_format != NULL) && (im->primary_axis_format[0] != '\0')) {
        /* the format can have a %s after the number, or a %S that is the same */
        char format[GRAPH_FORMAT_SIZE];
        snprintf(format, sizeof(format), "%s", im->primary_axis_format);
        graph_format_prefix(format);
        GRAPH_FORMAT_CHECKED_BEGIN
        snprintf(label, size, format, value, unit);
        GRAPH_FORMAT_CHECKED_END
        return;
    }

    char number[64];
    if ((exponent >= 0) && zero)
        snprintf(number, sizeof(number), "0");
    else if (exponent >= 0)
        snprintf(number, sizeof(number), "%.*e", exponent, value);
    else if (im->extra_flags & GRAPH_ALTYGRID)
        snprintf(number, sizeof(number), "%*.*f", im->ygrid_scale.labwidth, decimals, value);
    else
        snprintf(number, sizeof(number), "%4.*f", decimals, value);

    bool space = (unit[0] != '\0') && (strcmp(unit, "%") != 0);
    snprintf(label, size, "%s%s%s", number, space ? " " : "", unit);
}

/* Label of a value that is a time or a duration: the format is not one of printf. The
 * values are seconds in both, as the ones of the unit seconds: a duration was of
 * milliseconds, and an hour of a metric in seconds was 0:00:03. The ones of the left axis
 * are given with the factor of their unit, that makes seconds of the milliseconds. */
static void time_axis_label(const graph_image_t *im, enum value_formatter_en formatter,
                            const char *format, char *label, size_t size, double value)
{
    bool has_format = (format != NULL) && (format[0] != '\0');

    if (formatter == VALUE_FORMATTER_TIMESTAMP) {
        struct tm tm;
        long ms = 0;
        if (!graph_timestamp_to_tm(&tm, &ms, value, im->extra_flags & GRAPH_FORCE_UTC_TIME))
            snprintf(label, size, "%g", value);    /* not a date: %f had 300 digits */
        else if (graph_strftime(label, size, has_format ? format : GRAPH_DEFAULT_TIMESTAMP_FMT,
                                &tm, ms) == 0)
            label[0] = '\0';
    } else if (graph_strfduration(label, size, has_format ? format : GRAPH_DEFAULT_DURATION_FMT,
                                  value * GRAPH_MS_PER_S) < 0) {
        label[0] = '\0';
    }
}

/* The labels of the left axis, without a format of the template, have exponent: their
 * numbers without prefix are too big for their digits, or so small that they would be
 * zeros. With prefix they are from 1 to 1000. */
static double left_labels_biggest(const graph_image_t *im)
{
    return fmax(fabs(im->minval), fabs(im->maxval)) / im->magfact * im->viewfactor;
}

static bool left_labels_exponent(const graph_image_t *im)
{
    double biggest = left_labels_biggest(im);
    return (biggest >= 1e15) || ((biggest > 0) && (biggest < 0.05));
}

/* The numbers of the lines of the grid, from first to last, are integers that a double
 * has exactly, and they are not too many to be drawn. A grid with a step small for its
 * values, as 1 from 2e9 to 2e9 + 100, has numbers far from 0. */
#define GRID_INDEX_MAX 1e15
#define GRID_LINES_MAX 1e6

static bool grid_indexes_valid(double first, double last)
{
    return (fabs(first) < GRID_INDEX_MAX) && (fabs(last) < GRID_INDEX_MAX) &&
           (last - first < GRID_LINES_MAX);
}

/* The lines of an axis that is not logarithmic, from the lowest one: they are at the
 * multiples of the step of the grid */
typedef struct {
    long long line;     /* the number of the line, that is that multiple */
    long long last;
    double y;           /* its pixel */
    bool label;         /* it has a label */
    int labels;         /* the ones that there are up to this line */
    double scaledstep;  /* the step in the numbers of the labels, that have a prefix */
    double highest;     /* the highest one of these numbers */
} value_grid_t;

/* Before the first line: false if there is no grid that can be drawn */
static bool value_grid_start(const graph_image_t *im, value_grid_t *grid)
{
    double gridstep = im->ygrid_scale.gridstep;
    if (!(gridstep > 0) || (im->ygrid_scale.labfact < 1))
        return false;
    /* the numbers of the first and of the last line have to be integers */
    double first = im->minval / gridstep - 1;
    double last = im->maxval / gridstep + 1;
    if (!grid_indexes_valid(first, last))
        return false;

    double scaledstep = gridstep / (double) im->magfact * (double) im->viewfactor;
    *grid = (value_grid_t){.line = (long long) first - 1, .last = (long long) last,
                           .scaledstep = scaledstep, .highest = scaledstep * trunc(last)};
    return true;
}

/* Go to the next line that is in the graph: false after the last one. There is a label
 * every labfact lines, and two at least, even if it doesn't agree with the chosen
 * settings: with only one the last line in the graph has other. */
static bool value_grid_next(graph_image_t *im, value_grid_t *grid)
{
    double gridstep = im->ygrid_scale.gridstep;
    double top = (double) (im->yorigin - im->ysize);
    double bottom = (double) im->yorigin;

    while (++grid->line <= grid->last) {
        grid->y = graph_ytr(im, gridstep * (double) grid->line);
        if ((floor(grid->y + 0.5) < top) || (floor(grid->y + 0.5) > bottom))
            continue;
        double next = graph_ytr(im, gridstep * (double) (grid->line + 1));
        bool is_last = (next < top) || (next > bottom);
        grid->label = (grid->line % im->ygrid_scale.labfact == 0) ||
                      ((grid->labels == 1) && is_last);
        if (grid->label)
            grid->labels++;
        return true;
    }
    return false;
}

/* The lines from a label to the next one, that say its decimals. The label that is added
 * is in a line between the others: with their decimals it was other number, as 12 in the
 * line of 11.6. */
static double value_grid_label_lines(const graph_image_t *im, const value_grid_t *grid)
{
    int labfact = im->ygrid_scale.labfact;
    return grid->line % labfact == 0 ? labfact : 1;
}

/* Label of the line in the left axis */
static void left_grid_label(const graph_image_t *im, const value_grid_t *grid, char *label,
                            size_t size)
{
    double line = (double) grid->line;
    if (im->primary_axis_formatter != VALUE_FORMATTER_NUMERIC) {
        time_axis_label(im, im->primary_axis_formatter, im->primary_axis_format, label, size,
                        im->ygrid_scale.gridstep * line * im->unit_factor);
        return;
    }

    double biggest = left_labels_biggest(im);
    double step = grid->scaledstep * value_grid_label_lines(im, grid);
    int min = im->extra_flags & GRAPH_ALTYGRID ? im->ygrid_scale.labprecision
                                               : grid->highest < 10 ? 1 : 0;
    int decimals = grid_decimals(biggest, step, min);
    int exponent = left_labels_exponent(im) ? grid_exponent_digits(biggest, step) : -1;
    left_axis_label(im, label, size, grid->scaledstep * line, grid->line == 0, decimals,
                    exponent);
}

/* The value of the right axis where the left one has that one: the right axis is the
 * left one, in the unit that is written in it, by its factor and plus its shift. The
 * milliseconds are written as seconds: with a factor of 1 both axes have the same
 * numbers, and not the thousands of the values in the right one. */
static double right_axis_value(const graph_image_t *im, double value)
{
    return value * im->unit_factor * im->second_axis_scale + im->second_axis_shift;
}

/* Label of the line in the right axis. Without a format it has the prefix of the biggest
 * value of the axis, that is found once in magfact and symbol: 0 and "" before the first
 * label. It was the one of the middle of the axis, that in an axis around zero is zero:
 * the labels had no prefix, and all their digits. */
static void right_grid_label(graph_image_t *im, const value_grid_t *grid, double *magfact,
                             char *symbol, size_t symbol_size, char *label, size_t size)
{
    double sval = right_axis_value(im, im->ygrid_scale.gridstep * (double) grid->line);
    if (im->second_axis_formatter != VALUE_FORMATTER_NUMERIC) {
        time_axis_label(im, im->second_axis_formatter, im->second_axis_format, label, size, sval);
        return;
    }
    if ((im->second_axis_format != NULL) && (im->second_axis_format[0] != '\0')) {
        right_axis_label(im, label, size, sval);
        return;
    }

    double biggest = fmax(fabs(right_axis_value(im, im->minval)),
                          fabs(right_axis_value(im, im->maxval)));
    if (!(*magfact != 0)) {
        double dummy = biggest;
        right_unit_scale(im, &dummy, symbol, symbol_size, magfact);
        if (!(*magfact != 0) || !isfinite(*magfact))
            *magfact = 1;
    }
    sval /= *magfact;

    /* the labels of the right axis are different as the ones of the left one */
    double right_step = im->ygrid_scale.gridstep * value_grid_label_lines(im, grid) *
                        fabs(im->unit_factor * im->second_axis_scale) / *magfact;
    /* a decimal at least in the numbers of less than ten, as in the left axis: they are
     * the ones of this axis, that with the highest one of the left were 250.0 ms */
    int right_decimals = grid_decimals(biggest / *magfact, right_step,
                                       fabs(biggest / *magfact) < 10 ? 1 : 0);
    char number[64];
    snprintf(number, sizeof(number), "%5.*f", right_decimals, sval);
    right_unit_label(im, label, size, number, symbol);
}

/* The major lines of a logarithmic axis. In every decade, or in every exfrac ones, they
 * are at the values of a row of yloglab. */
static const double yloglab[][10] = {
    { 1.0, 10.0,  0.0, 0.0,  0.0,  0.0, 0.0, 0.0, 0.0,  0.0},
    { 1.0,  5.0, 10.0, 0.0,  0.0,  0.0, 0.0, 0.0, 0.0,  0.0},
    { 1.0,  2.0,  5.0, 7.0, 10.0,  0.0, 0.0, 0.0, 0.0,  0.0},
    { 1.0,  2.0,  4.0, 6.0,  8.0, 10.0, 0.0, 0.0, 0.0,  0.0},
    { 1.0,  2.0,  3.0, 4.0,  5.0,  6.0, 7.0, 8.0, 9.0, 10.0},
    { 0.0,  0.0,  0.0, 0.0,  0.0,  0.0, 0.0, 0.0, 0.0,  0.0}  /* last line */
};

typedef struct {
    int mid;        /* row of yloglab */
    int exfrac;     /* decades between the major lines */
    int flab;       /* the line: its value in the row, and its exponent */
    int val_exp;
    double pre_value;   /* the one of the line before it */
} log_grid_t;

/* this is frexp for base 10 */
static double frexp10(double x, double *e)
{
    int iexp = floor(log((double) fabs(x)) / log((double) 10));
    double mnt = x / pow(10.0, iexp);
    if (mnt >= 10.0) {
        iexp++;
        mnt = x / pow(10.0, iexp);
    }
    *e = iexp;
    return mnt;
}

/* The exponent of the first major line of a logarithmic axis, from the one of its lower
 * limit: the major lines are at the multiples of exfrac, and it is the next one, also if
 * it is positive (4 is 6 with 3, not 5) */
int graph_log_major_exp(int exp, int exfrac)
{
    if (exfrac <= 1)
        return exp;
    int rem = exp % exfrac;
    if (rem < 0)
        rem += exfrac;
    return rem == 0 ? exp : exp + (exfrac - rem);
}

/* The first major line: false if the axis can not have a grid */
static bool log_grid_first(const graph_image_t *im, log_grid_t *grid)
{
    /* decade spacing */
    int exfrac = 1;
    /* number of decades in data: the quotient of the limits can be infinite */
    double nex = log10(im->maxval) - log10(im->minval);
    /* scale in logarithmic space */
    double logscale = im->ysize / nex;
    if (!isfinite(logscale) || !(logscale > 0.0))
        return false;
    /* major spacing for data with high dynamic range */
    /* the lines are spaced for the labels, that are of the font of the axis */
    while (logscale * exfrac < 3 * im->text_prop[TEXT_PROP_AXIS].size) {
        if (exfrac == 1)
            exfrac = 3;
        else
            exfrac += 3;
    }
    /* smallest major grid spacing (pixels) */
    double mspac = 0;
    /* row in yloglab for major grid: the first one that is too dense, or the last
       line when none is, and then the one before it */
    int mid;
    /* major spacing for less dynamic data */
    for (mid = 0; yloglab[mid][0] > 0; mid++) {
        int i;
        for (i = 0; yloglab[mid][i + 1] < 10.0; i++);
        mspac = logscale * log10(10.0 / yloglab[mid][i]);
        if (mspac <= 2 * im->text_prop[TEXT_PROP_AXIS].size)
            break;
    }

    if (mid)
        mid--;
    /* find first value in yloglab */
    int flab = 0;
    double tmp = 0.0;
    while (yloglab[mid][flab] < 10 && frexp10(im->minval, &tmp) > yloglab[mid][flab])
        flab++;

    if (yloglab[mid][flab] == 10.0) {
        tmp += 1.0;
        flab = 0;
    }

    int val_exp = graph_log_major_exp((int)tmp, exfrac);
    if (val_exp != (int)tmp)
        flab = 0;

    *grid = (log_grid_t){.mid = mid, .exfrac = exfrac, .flab = flab, .val_exp = val_exp,
                         .pre_value = NAN};
    return true;
}

/* The value and the pixel of the line: false if it is over the graph */
static bool log_grid_line(graph_image_t *im, log_grid_t *grid, double *value, double *y)
{
    *value = yloglab[grid->mid][grid->flab] * pow(10.0, grid->val_exp);
    if (!isfinite(*value) || graph_almost_equal(*value, grid->pre_value, 4))
        return false;   /* it seems we are not converging */
    grid->pre_value = *value;
    *y = graph_ytr(im, *value);
    return floor(*y + 0.5) > (im->yorigin - im->ysize);
}

static void log_grid_next(log_grid_t *grid)
{
    /* next decade */
    if (yloglab[grid->mid][++grid->flab] == 10.0) {
        grid->flab = 0;
        grid->val_exp += grid->exfrac;
    }
}

/* Label of a major line in the left axis: with the formatter or the format of the axis if
 * it has them, as in an axis that is not logarithmic. The value is not scaled: there is
 * no prefix. */
static void log_left_label(const graph_image_t *im, const log_grid_t *grid, double value,
                           char *label, size_t size)
{
    /* A logarithmic axis has no prefix of its own (graph_prepare): the values are
     * written in their unit, with its factor, as the seconds of the milliseconds */
    double shown = value * im->unit_factor;
    /* the prefix of the decade, and the one of the factor of the unit */
    int scale = floor(grid->val_exp / 3.0) + (int)lround(log10(im->unit_factor) / 3.0);
    /* The unit has to have that prefix: the percentages and the texts without prefixes
     * have none, the bytes and what is counted have not the ones of less than one, and
     * the seconds have not the ones of more. Without it the label is the one of an axis
     * without the SI units, 1e+03 s and not 1 ks. */
    bool has_prefix = !im->unit_no_prefix && !(im->unit_whole && (scale < 0)) &&
                      !(im->unit_parts && (scale > 0));
    if (im->primary_axis_formatter != VALUE_FORMATTER_NUMERIC) {
        time_axis_label(im, im->primary_axis_formatter, im->primary_axis_format, label, size,
                        shown);
    } else if ((im->primary_axis_format != NULL) && (im->primary_axis_format[0] != '\0')) {
        left_axis_label(im, label, size, shown, false, 0, -1);
    } else if ((im->extra_flags & GRAPH_FORCE_UNITS_SI) && has_prefix) {
        double    pvalue;
        char      symbol[GRAPH_SI_SYMBOL_SIZE];

        if (value >= 1.0)
            pvalue = pow(10.0, grid->val_exp % 3);
        else
            pvalue = pow(10.0, ((grid->val_exp + 1) % 3) + 2);
        pvalue *= yloglab[grid->mid][grid->flab];
        graph_si_prefix(1000, scale, symbol, sizeof(symbol));
        /* a unit that is a word is apart from its prefix, that without one is a space */
        bool apart = im->unit_apart && (symbol[0] != ' ');
        snprintf(label, size, "%3.0f %s%s%s", pvalue, symbol, apart ? " " : "", im->unit);
    } else {
        /* as in an axis that is not logarithmic: the % is joined to the number */
        bool space = (im->unit[0] != '\0') && (strcmp(im->unit, "%") != 0);
        snprintf(label, size, "%3.0e%s%s", shown, space ? " " : "", im->unit);
    }
}

/* The one of the right axis */
static void log_right_label(graph_image_t *im, double value, char *label, size_t size)
{
    double sval = right_axis_value(im, value);
    if (im->second_axis_formatter != VALUE_FORMATTER_NUMERIC) {
        /* its format is one of strftime or of durations, not checked for printf */
        time_axis_label(im, im->second_axis_formatter, im->second_axis_format, label, size, sval);
    } else if ((im->second_axis_format == NULL) || (im->second_axis_format[0] == '\0')) {
        char number[64];
        if ((im->extra_flags & GRAPH_FORCE_UNITS_SI) && !im->right_unit.no_prefix) {
            double    mfac = 1;
            char      symb[GRAPH_SI_SYMBOL_SIZE] = "";

            right_unit_scale(im, &sval, symb, sizeof(symb), &mfac);
            snprintf(number, sizeof(number), "%4.0f", sval);
            right_unit_label(im, label, size, number, symb);
        } else if (im->right_unit.text[0] == '\0') {
            snprintf(label, size, "%3.0e", sval);
        } else {
            snprintf(number, sizeof(number), "%3.0e", sval);
            right_unit_label(im, label, size, number, "");
        }
    } else {
        right_axis_label(im, label, size, sval);
    }
}

/* The width of the widest label of the axes of values */
typedef struct {
    const text_prop_t *prop;
    xvg_font_face_cache_t *cache;
    float widest;
} labels_width_t;

static void labels_width_add(labels_width_t *labels, const char *label)
{
    float width = graph_text_width(labels->cache, labels->prop->font, labels->prop->size, label);
    if (width > labels->widest)
        labels->widest = width;
}

/* Width in characters of the widest label of the left axis, after graph_prepare. It is 0
 * if it is not known: the names of the rows of a heatmap have their own place. The labels
 * of the right axis have the same place as the ones of the left one: with a right axis it
 * is the widest one of both. */
int graph_left_labels_length(graph_image_t *im, xvg_font_face_cache_t *cache)
{
    const text_prop_t *prop = &im->text_prop[TEXT_PROP_AXIS];
    labels_width_t labels = {.prop = prop, .cache = cache};
    char label[512];

    if (!graph_axis_y_grid(im) || graph_row_labels(im, &(graph_row_labels_t){0}))
        return 0;

    float digit = graph_text_width(cache, prop->font, prop->size, "0");
    if (!(digit > 0))
        return 0;

    /* The ones of the left axis are aligned to the right: the spaces before the number
     * have no place. The ones of the right axis start after it, with their spaces. */
    if (graph_axis_log(im)) {
        log_grid_t grid;
        double value = 0;
        double y = 0;
        if (!log_grid_first(im, &grid))
            return 0;
        for (; log_grid_line(im, &grid, &value, &y); log_grid_next(&grid)) {
            log_left_label(im, &grid, value, label, sizeof(label));
            labels_width_add(&labels, label + strspn(label, " "));
            if (im->second_axis_scale != 0) {
                log_right_label(im, value, label, sizeof(label));
                labels_width_add(&labels, label);
            }
        }
        return (int) ceilf(labels.widest / digit);
    }

    value_grid_t grid;
    if (!value_grid_start(im, &grid))
        return 0;
    double right_magfact = 0;
    char right_symbol[GRAPH_SI_SYMBOL_SIZE] = "";
    while (value_grid_next(im, &grid)) {
        if (!grid.label)
            continue;
        left_grid_label(im, &grid, label, sizeof(label));
        labels_width_add(&labels, label + strspn(label, " "));
        if (im->second_axis_scale != 0) {
            right_grid_label(im, &grid, &right_magfact, right_symbol, sizeof(right_symbol),
                             label, sizeof(label));
            labels_width_add(&labels, label);
        }
    }

    return (int) ceilf(labels.widest / digit);
}

static void draw_horizontal_grid(graph_image_t *im, xvg_canvas_t *canvas)
{
    char      graph_label[512];
    double    x0 = im->xorigin;
    double    x1 = im->xorigin + im->xsize;
    double    second_axis_magfact = 0;
    char      second_axis_symb[GRAPH_SI_SYMBOL_SIZE] = "";
    value_grid_t grid;

    if (!value_grid_start(im, &grid))
        return;
    while (value_grid_next(im, &grid)) {
        double y0 = grid.y;
        if (grid.label) {
            left_grid_label(im, &grid, graph_label, sizeof(graph_label));
            if (im->second_axis_scale != 0) {
                char graph_label_right[512];
                right_grid_label(im, &grid, &second_axis_magfact, second_axis_symb,
                                 sizeof(second_axis_symb), graph_label_right,
                                 sizeof(graph_label_right));
                graph_text(im, canvas,
                           x1 + 7, y0,
                           &im->graph_col[GRC_FONT],
                           im->text_prop[TEXT_PROP_AXIS].font,
                           im->text_prop[TEXT_PROP_AXIS].size, 0.0, GRAPH_GFX_H_LEFT, GRAPH_GFX_V_CENTER,
                           graph_label_right);
            }

            graph_text(im, canvas,
                       x0 - im->text_prop[TEXT_PROP_AXIS].size, y0,
                       &im->graph_col[GRC_FONT],
                       im->text_prop[TEXT_PROP_AXIS].font,
                       im->text_prop[TEXT_PROP_AXIS].size, 0.0,
                       GRAPH_GFX_H_RIGHT, GRAPH_GFX_V_CENTER, graph_label);
            graph_line(canvas, x0 - 2, y0, x0, y0, GRAPH_MGRIDWIDTH, &im->graph_col[GRC_MGRID]);
            graph_line(canvas, x1, y0, x1 + 2, y0, GRAPH_MGRIDWIDTH, &im->graph_col[GRC_MGRID]);
            graph_dashed_line(canvas, x0 - 2, y0, x1 + 2, y0,
                               GRAPH_MGRIDWIDTH, &im->graph_col [GRC_MGRID], im->grid_dash, 2, 0);
        } else if (!(im->extra_flags & GRAPH_NOMINOR)) {
            graph_line(canvas, x0 - 2, y0, x0, y0, GRAPH_GRIDWIDTH, &im->graph_col[GRC_GRID]);
            graph_line(canvas, x1, y0, x1 + 2, y0, GRAPH_GRIDWIDTH, &im->graph_col[GRC_GRID]);
            graph_dashed_line(canvas, x0 - 1, y0, x1 + 1, y0,
                               GRAPH_GRIDWIDTH, &im->graph_col[GRC_GRID], im->grid_dash, 2, 0);
        }
    }
}

/* The minor lines of a logarithmic axis below a major one: between the values of the
 * row of yloglab, or at the powers of 10 between the major lines that are several
 * decades apart */
static void log_minor_lines(graph_image_t *im, xvg_canvas_t *canvas, const log_grid_t *grid,
                            double x0, double x1)
{
    int mid = grid->mid;
    int flab = grid->flab;
    int val_exp = grid->val_exp;
    int exfrac = grid->exfrac;
    int first = 0;
    int last = 0;
    int min_exp = 0;
    int step = 1;
    bool powers = false;

    if ((mid < 4) && (exfrac == 1)) {
        /* find first and last minor line behind current major line */
        if (flab == 0) {
            min_exp = val_exp - 1;
            int i;
            for (i = 1; yloglab[mid][i] < 10.0; i++);
            first = (int)yloglab[mid][i - 1] + 1;
            last = 10;
        } else {
            min_exp = val_exp;
            first = (int)yloglab[mid][flab - 1] + 1;
            last = (int)yloglab[mid][flab];
        }
    } else if (exfrac > 1) {
        powers = true;
        step = exfrac / 3;
        first = val_exp - step * 2;
        last = val_exp;
    } else {
        return;
    }

    for (int i = first; i < last; i += step) {
        double value = powers ? pow(10.0, i) : i * pow(10.0, min_exp);
        if (value < im->minval)
            continue;
        double y0 = graph_ytr(im, value);
        if (floor(y0 + 0.5) <= im->yorigin - im->ysize)
            break;
        graph_line(canvas, x0 - 2, y0, x0, y0, GRAPH_GRIDWIDTH, &im->graph_col[GRC_GRID]);
        graph_line(canvas, x1, y0, x1 + 2, y0, GRAPH_GRIDWIDTH, &im->graph_col[GRC_GRID]);
        graph_dashed_line(canvas, x0 - 1, y0, x1 + 1, y0, GRAPH_GRIDWIDTH, &im->graph_col[GRC_GRID],
                          im->grid_dash, 2, 0);
    }
}

/* logarithmic horizontal grid */
static void horizontal_log_grid(graph_image_t *im, xvg_canvas_t *canvas)
{
    const text_prop_t *prop = &im->text_prop[TEXT_PROP_AXIS];
    log_grid_t grid;
    if (!log_grid_first(im, &grid))
        return;

    double x0 = im->xorigin;
    double x1 = im->xorigin + im->xsize;
    double value = 0;
    double y0 = 0;
    /* draw grid */
    for (; log_grid_line(im, &grid, &value, &y0); log_grid_next(&grid)) {
        /* major grid line */
        graph_line(canvas, x0 - 2, y0, x0, y0, GRAPH_MGRIDWIDTH, &im->graph_col[GRC_MGRID]);
        graph_line(canvas, x1, y0, x1 + 2, y0, GRAPH_MGRIDWIDTH, &im->graph_col[GRC_MGRID]);
        graph_dashed_line(canvas, x0 - 2, y0, x1 + 2, y0, GRAPH_MGRIDWIDTH,
                           &im->graph_col[GRC_MGRID], im->grid_dash, 2, 0);

        char graph_label[512];
        if (im->second_axis_scale != 0) {
            log_right_label(im, value, graph_label, sizeof(graph_label));
            graph_text(im, canvas, x1 + 7, y0, &im->graph_col[GRC_FONT], prop->font, prop->size, 0.0,
                       GRAPH_GFX_H_LEFT, GRAPH_GFX_V_CENTER, graph_label);
        }
        log_left_label(im, &grid, value, graph_label, sizeof(graph_label));
        graph_text(im, canvas, x0 - prop->size, y0, &im->graph_col[GRC_FONT], prop->font, prop->size,
                   0.0, GRAPH_GFX_H_RIGHT, GRAPH_GFX_V_CENTER, graph_label);

        log_minor_lines(im, canvas, &grid, x0, x1);
    }

    /* the ones over the highest major line */
    log_minor_lines(im, canvas, &grid, x0, x1);
}

void graph_axis_paint(graph_image_t *im, xvg_canvas_t *canvas)
{
    /* draw x and y axis */

    graph_line(canvas, im->xorigin - 4, im->yorigin, im->xorigin + im->xsize + 4, im->yorigin,
                   GRAPH_MGRIDWIDTH, &im->graph_col[GRC_AXIS]);
    graph_line(canvas, im->xorigin, im->yorigin + 4, im->xorigin, im->yorigin - im->ysize - 4,
                   GRAPH_MGRIDWIDTH, &im->graph_col[GRC_AXIS]);

    /* arrow for X and Y axis direction */
    xvg_canvas_save(canvas);
    xvg_canvas_move_to(canvas, im->xorigin + im->xsize + 2, im->yorigin - 3);
    xvg_canvas_line_to(canvas, im->xorigin + im->xsize + 2, im->yorigin + 3);
    xvg_canvas_line_to(canvas, im->xorigin + im->xsize + 7, im->yorigin);  /* horizontal */
    xvg_canvas_set_color(canvas, &im->graph_col[GRC_ARROW]);
    xvg_canvas_close_path(canvas);
    xvg_canvas_fill(canvas);
    xvg_canvas_restore(canvas);

    xvg_canvas_save(canvas);
    xvg_canvas_move_to(canvas, im->xorigin - 3, im->yorigin - im->ysize - 2);
    xvg_canvas_line_to(canvas, im->xorigin + 3, im->yorigin - im->ysize - 2);
    xvg_canvas_line_to(canvas, im->xorigin, im->yorigin - im->ysize - 7);  /* vertical */
    xvg_canvas_set_color(canvas, &im->graph_col[GRC_ARROW]);
    xvg_canvas_close_path(canvas);
    xvg_canvas_fill(canvas);
    xvg_canvas_restore(canvas);

    if (im->second_axis_scale != 0) {
        graph_line(canvas, im->xorigin + im->xsize, im->yorigin + 4,
                           im->xorigin + im->xsize, im->yorigin - im->ysize - 4,
                           GRAPH_MGRIDWIDTH, &im->graph_col[GRC_AXIS]);

        xvg_canvas_save(canvas);
        xvg_canvas_move_to(canvas, im->xorigin + im->xsize - 3, im->yorigin - im->ysize - 2);
        xvg_canvas_line_to(canvas, im->xorigin + im->xsize + 3, im->yorigin - im->ysize - 2);
        xvg_canvas_line_to(canvas, im->xorigin + im->xsize, im->yorigin - im->ysize - 7);  /* LINEOFFSET */
        xvg_canvas_set_color(canvas, &im->graph_col[GRC_ARROW]);
        xvg_canvas_close_path(canvas);
        xvg_canvas_fill(canvas);
        xvg_canvas_restore(canvas);
    }

}

#define TITLE_ELLIPSIS "..."
#define TITLE_PARTS_MAX 16

static float title_width(const graph_image_t *im, xvg_font_face_cache_t *cache, char *text)
{
    const text_prop_t *prop = &im->text_prop[TEXT_PROP_TITLE];
    return graph_text_width(cache, prop->font, prop->size, text);
}

/* Add a line with the text, with place for the ellipsis */
static int title_add(graph_title_t *title, const char *text, size_t len)
{
    char **tmp = realloc(title->lines, sizeof(*tmp) * ((size_t) title->count + 2));
    if (tmp == NULL)
        return -1;
    title->lines = tmp;

    char *line = malloc(len + sizeof(TITLE_ELLIPSIS));
    if (line == NULL)
        return -1;
    memcpy(line, text, len);
    line[len] = '\0';
    title->lines[title->count++] = line;
    title->lines[title->count] = NULL;
    return 0;
}

/* The text cut at len, without the spaces at its end, and the ellipsis */
static void title_cut(char *line, const char *text, size_t len)
{
    while ((len > 0) && (text[len - 1] == ' '))
        len--;
    memcpy(line, text, len);
    strcpy(line + len, TITLE_ELLIPSIS);
}

/* End the line with the ellipsis, with the longest start of its text, cut at a character
 * of UTF-8, that is not wider than max with it. It is searched by halves: the width is
 * measured some times, and not once for every character of a long title. */
static int title_ellipsis(const graph_image_t *im, xvg_font_face_cache_t *cache, char *line,
                          float max)
{
    size_t full = strlen(line);
    char *text = strdup(line);
    /* the places where a character starts, and the end */
    size_t *cuts = malloc(sizeof(*cuts) * (full + 1));
    if ((text == NULL) || (cuts == NULL)) {
        free(text);
        free(cuts);
        return -1;
    }
    size_t num = 0;
    for (size_t i = 0; i <= full; i++) {
        if ((i == full) || (((unsigned char) text[i] & 0xc0) != 0x80))
            cuts[num++] = i;
    }

    /* the first cut, without text, is always taken: the greatest one that fits */
    size_t lo = 0;
    size_t hi = num - 1;
    while (lo < hi) {
        size_t mid = lo + (hi - lo + 1) / 2;
        title_cut(line, text, cuts[mid]);
        if (title_width(im, cache, line) <= max)
            lo = mid;
        else
            hi = mid - 1;
    }
    title_cut(line, text, cuts[lo]);

    free(cuts);
    free(text);
    return 0;
}

/* The lines of a part of the title: all of it, or the words that are not wider than max
 * in every one. It stops when there are more lines than the ones that are drawn. */
static int title_wrap(const graph_image_t *im, xvg_font_face_cache_t *cache,
                      graph_title_t *title, const char *text, size_t len, float max, int limit)
{
    char *buf = malloc(len + 1);
    if (buf == NULL)
        return -1;
    memcpy(buf, text, len);
    buf[len] = '\0';

    /* the ends of the words of a line: not more than half of its bytes, and one */
    char **ends = malloc(sizeof(*ends) * (len / 2 + 2));
    if (ends == NULL) {
        free(buf);
        return -1;
    }

    /* the lines are centered: they have no spaces at their ends */
    static const char spaces[] = " \t";
    int status = 0;
    char *start = buf + strspn(buf, spaces);
    while ((status == 0) && (*start != '\0') && (title->count <= limit)) {
        /* the end of the line is the end of the last word that fits in it, and
           without a width to fit in it is all the text. The first word is always in
           it, and the last one is searched by halves: the width was measured for every
           word, from the start of the line, and a long title took minutes. */
        char *end = start + (max > 0 ? strcspn(start, spaces) : strlen(start));
        size_t num = 0;
        ends[num++] = end;
        while (*ends[num - 1] != '\0') {
            char *next = ends[num - 1] + strspn(ends[num - 1], spaces);
            next += strcspn(next, spaces);
            if (next == ends[num - 1])
                break;
            /* the spaces at the end of the text are not a word */
            if (next[-1] == ' ' || next[-1] == '\t')
                break;
            ends[num++] = next;
        }
        size_t lo = 0;
        size_t hi = num - 1;
        while (lo < hi) {
            size_t mid = lo + (hi - lo + 1) / 2;
            char saved = *ends[mid];
            *ends[mid] = '\0';
            bool fits = title_width(im, cache, start) <= max;
            *ends[mid] = saved;
            if (fits)
                lo = mid;
            else
                hi = mid - 1;
        }
        end = ends[lo];
        char *last = end;
        while ((last > start) && (strchr(spaces, last[-1]) != NULL))
            last--;
        status = title_add(title, start, (size_t) (last - start));
        start = end + strspn(end, spaces);
    }

    free(ends);
    free(buf);
    return status;
}

/* The lines of the title of the image, that is placed: the ones that it has written,
 * with "\n", "\\n", "<br>" or "<br/>" between them, and if it has only one and it is
 * wider than the image, the ones of its words. What is not in the lines that are drawn
 * is an ellipsis at the end of the last one. */
graph_title_t graph_title_split(const graph_image_t *im, xvg_font_face_cache_t *cache)
{
    static const char *const delims[] = { "\n", "\\n", "<br>", "<br/>" };
    graph_title_t title = {0};
    struct { const char *text; size_t len; } parts[TITLE_PARTS_MAX];
    int parts_num = 0;

    if ((im->title == NULL) || (im->title[0] == '\0'))
        return title;

    /* the lines that are written, without the empty ones */
    for (const char *text = im->title; (*text != '\0') && (parts_num < TITLE_PARTS_MAX); ) {
        const char *found = NULL;
        size_t found_size = 0;
        for (size_t i = 0; i < DIM(delims); i++) {
            const char *pos = strstr(text, delims[i]);
            if ((pos != NULL) && ((found == NULL) || (pos < found))) {
                found = pos;
                found_size = strlen(delims[i]);
            }
        }
        size_t len = found != NULL ? (size_t) (found - text) : strlen(text);
        if (len > 0) {
            parts[parts_num].text = text;
            parts[parts_num].len = len;
            parts_num++;
        }
        text += len + found_size;
    }

    /* there is some margin at both sides. Without fonts nothing has a width. */
    float max = (float) im->ximg - 2 * ((float) im->draw_3d_border + 4);
    if (!(title_width(im, cache, "M") > 0))
        max = 0;
    int limit = parts_num > 1 ? GRAPH_MAX_IMAGE_TITLE_LINES : GRAPH_MAX_IMAGE_TITLE_LINES_AUTO;

    for (int i = 0; (i < parts_num) && (title.count <= limit); i++) {
        if (title_wrap(im, cache, &title, parts[i].text, parts[i].len, max, limit) != 0)
            goto failed;
    }

    bool more = title.count > limit;
    while (title.count > limit) {
        free(title.lines[--title.count]);
        title.lines[title.count] = NULL;
    }
    for (int i = 0; i < title.count; i++) {
        bool last = more && (i == title.count - 1);
        /* a word that is wider than the image */
        if ((last || ((max > 0) && (title_width(im, cache, title.lines[i]) > max))) &&
            (title_ellipsis(im, cache, title.lines[i], max) != 0))
            goto failed;
    }

    return title;

failed:
    graph_title_free(&title);
    title.failed = true;
    return title;
}


void graph_title_free(graph_title_t *title)
{
    for (int i = 0; (title->lines != NULL) && (i < title->count); i++)
        free(title->lines[i]);
    sfree(&title->lines);
    title->count = 0;
}

/* The names of the rows, where the axis of values has its numbers */
void graph_row_labels_paint(graph_image_t *im, xvg_canvas_t *canvas)
{
    graph_row_labels_t rows = {0};

    if (!graph_row_labels(im, &rows) || (rows.labels == NULL) || (rows.num == 0))
        return;

    /* not all of them if they would be one over the other */
    double height = (double)im->ysize / (double)rows.num;
    double needed = im->text_prop[TEXT_PROP_AXIS].size * 1.4;
    /* a graph area without height has no place for any: needed / 0 is infinite */
    if (!(height > 0))
        return;
    size_t every = height >= needed ? 1 : (size_t)ceil(needed / height);
    double x = (double)im->xorigin - im->text_prop[TEXT_PROP_AXIS].size;

    for (size_t row = 0; row < rows.num; row++) {
        /* the last name is the one that is always there: it is the highest limit */
        if (((rows.num - 1 - row) % every) != 0)
            continue;
        double y0 = (double)im->yorigin - (double)im->ysize * (double)row / (double)rows.num;
        double y1 = (double)im->yorigin - (double)im->ysize * (double)(row + 1) / (double)rows.num;
        double y = rows.at_edge ? y1 : (y0 + y1) / 2;
        graph_text(im, canvas, (float)x, (float)y, &im->graph_col[GRC_FONT],
                   im->text_prop[TEXT_PROP_AXIS].font, im->text_prop[TEXT_PROP_AXIS].size, 0.0,
                   GRAPH_GFX_H_RIGHT, GRAPH_GFX_V_CENTER, rows.labels[row]);

        graph_line(canvas, (float)(im->xorigin - 2), (float)round(y), (float)im->xorigin,
                   (float)round(y), GRAPH_MGRIDWIDTH, &im->graph_col[GRC_MGRID]);
    }
}

/* The colors of a heatmap, from the lowest value to the highest, in the place of a
 * text of the legend: (x, y) is its lower left corner */
static void paint_colorbar(graph_image_t *im, xvg_canvas_t *canvas, double x, double y,
                           char *text)
{
    const graph_heatmap_t *heatmap = im->heatmap;
    double width = graph_text_width(xvg_canvas_get_font_face_cache(canvas),
                                    im->text_prop[TEXT_PROP_LEGEND].font,
                                    im->text_prop[TEXT_PROP_LEGEND].size, text);
    double height = im->text_prop[TEXT_PROP_LEGEND].size;
    size_t num = heatmap->colors_num;

    if ((num == 0) || (width < 1))
        return;

    bool antialias = xvg_canvas_get_antialias(canvas);
    xvg_canvas_set_antialias(canvas, false);
    for (size_t i = 0; i < num; i++) {
        double x0 = floor(x + width * (double)i / (double)num);
        double x1 = floor(x + width * (double)(i + 1) / (double)num);
        if (x1 <= x0)
            continue;
        xvg_canvas_save(canvas);
        xvg_canvas_rect(canvas, (float)x0, (float)floor(y - height), (float)(x1 - x0),
                        (float)height);
        xvg_canvas_set_color(canvas, &heatmap->colors[i]);
        xvg_canvas_fill(canvas);
        xvg_canvas_restore(canvas);
    }
    xvg_canvas_set_antialias(canvas, antialias);
}

/* It returns -1 without memory for the title: the others are in the state of the canvas */
int graph_grid_paint(graph_image_t *im, xvg_canvas_t *canvas)
{
    long i;
    int j = 0;
    double X0, Y0;   /* points for filled graph and more */
    graph_title_t image_title;
    xvg_color_t water_color;

    if (im->draw_3d_border > 0) {
        /* draw 3d border */
        i = im->draw_3d_border;

        xvg_canvas_save(canvas);
        xvg_canvas_move_to(canvas, 0, im->yimg);
        xvg_canvas_line_to(canvas, i, im->yimg - i);
        xvg_canvas_line_to(canvas, i, i);
        xvg_canvas_line_to(canvas, im->ximg - i, i);
        xvg_canvas_line_to(canvas, im->ximg, 0);
        xvg_canvas_line_to(canvas, 0, 0);
        xvg_canvas_set_color(canvas, &im->graph_col[GRC_SHADEA]);
        xvg_canvas_close_path(canvas);
        xvg_canvas_fill(canvas);
        xvg_canvas_restore(canvas);


        xvg_canvas_save(canvas);
        xvg_canvas_move_to(canvas, i, im->yimg - i);
        xvg_canvas_line_to(canvas, im->ximg - i, im->yimg - i);
        xvg_canvas_line_to(canvas, im->ximg - i, i);
        xvg_canvas_line_to(canvas, im->ximg, 0);
        xvg_canvas_line_to(canvas, im->ximg, im->yimg);
        xvg_canvas_line_to(canvas, 0, im->yimg);
        xvg_canvas_set_color(canvas, &im->graph_col[GRC_SHADEB]);
        xvg_canvas_close_path(canvas);
        xvg_canvas_fill(canvas);
        xvg_canvas_restore(canvas);
    }

    if (im->draw_x_grid == 1)
        graph_vertical_grid(im, canvas);

    if (graph_axis_y_grid(im)) {
        if (graph_axis_log(im))
            horizontal_log_grid(im, canvas);
        else
            draw_horizontal_grid(im, canvas);
    }

    /* yaxis unit description */
    if (im->ylegend && im->ylegend[0] != '\0') {
        graph_text(im, canvas, im->xOriginLegendY + 10, im->yOriginLegendY,
                   &im->graph_col[GRC_FONT],
                   im->text_prop[TEXT_PROP_UNIT].font,
                   im->text_prop[TEXT_PROP_UNIT].size,
                   GRAPH_YLEGEND_ANGLE, GRAPH_GFX_H_CENTER, GRAPH_GFX_V_CENTER,
                   im->ylegend);

    }
    if (im->second_axis_legend && im->second_axis_legend[0] != '\0') {
        graph_text(im, canvas, im->xOriginLegendY2 + 10, im->yOriginLegendY2,
                   &im->graph_col[GRC_FONT],
                   im->text_prop[TEXT_PROP_UNIT].font,
                   im->text_prop[TEXT_PROP_UNIT].size,
                   GRAPH_YLEGEND_ANGLE,
                   GRAPH_GFX_H_CENTER, GRAPH_GFX_V_CENTER, im->second_axis_legend);
    }

    /* graph title */
    image_title = graph_title_split(im, xvg_canvas_get_font_face_cache(canvas));
    if (image_title.failed)
        return -1;
    while ((image_title.lines != NULL) && (image_title.lines[j] != NULL)) {
        graph_text(im, canvas, im->ximg / 2,
                   (im->text_prop[TEXT_PROP_TITLE].size * 1.3) +
                   (im->text_prop[TEXT_PROP_TITLE].size * 1.6 * j),
                   &im->graph_col[GRC_FONT],
                   im->text_prop[TEXT_PROP_TITLE].font,
                   im->text_prop[TEXT_PROP_TITLE].size, 0.0,
                   GRAPH_GFX_H_CENTER, GRAPH_GFX_V_TOP,
                   image_title.lines[j] ? image_title.lines[j] : "");
        j++;
    }
    graph_title_free(&image_title);

    /* graph watermark */
    if (im->watermark && im->watermark[0] != '\0') {
        water_color = im->graph_col[GRC_FONT];
        water_color.a = 0.3;
        graph_text(im, canvas, im->ximg / 2, im->yimg - 6,
                   &water_color,
                   im->text_prop[TEXT_PROP_WATERMARK].font,
                   im->text_prop[TEXT_PROP_WATERMARK].size,
                   0, GRAPH_GFX_H_CENTER, GRAPH_GFX_V_BOTTOM, im->watermark);
    }

    /* graph labels */
    if (!(im->extra_flags & GRAPH_NOLEGEND) && !(im->extra_flags & GRAPH_ONLY_GRAPH)) {
        long first_noncomment = im->items_num, last_noncomment = 0;

        /* get smallest and biggest leg_y values. Assumes
         * im->items[i].leg_y is in order. */
        double min = 0, max = 0;
        int gotcha = 0;

        for (i = 0; i < im->items_num; i++) {
            if (im->items[i].text[0] == '\0')
                continue;
            if (!gotcha) {
                min = im->items[i].leg_y;
                gotcha = 1;
            }
            if (im->items[i].gf != GF_COMMENT) {
                if (im->legenddirection == GRAPH_BOTTOM_UP2)
                    min = im->items[i].leg_y;
                first_noncomment = i;
                break;
            }
        }
        gotcha = 0;
        for (i = im->items_num - 1; i >= 0; i--) {
            if (im->items[i].text[0] == '\0')
                continue;
            if (!gotcha) {
                max = im->items[i].leg_y;
                gotcha = 1;
            }
            if (im->items[i].gf != GF_COMMENT) {
                if (im->legenddirection == GRAPH_BOTTOM_UP2)
                    max = im->items[i].leg_y;
                last_noncomment = i;
                break;
            }
        }
        for (i = 0; i < im->items_num; i++) {
            if (im->items[i].text[0] == '\0')
                continue;
            /* im->items[i].leg_y is the bottom of the legend */
            X0 = im->xOriginLegend + im->items[i].leg_x;
            int       reverse = 0;

            switch (im->legenddirection) {
            case GRAPH_TOP_DOWN:
                reverse = 0;
                break;
            case GRAPH_BOTTOM_UP:
                reverse = 1;
                break;
            case GRAPH_BOTTOM_UP2:
                reverse = i >= first_noncomment && i <= last_noncomment;
                break;
            }
            Y0 = reverse ?
                im->yOriginLegend + max + min - im->items[i].leg_y :
                im->yOriginLegend + im->items[i].leg_y;
            if (im->items[i].gf == GF_COLORBAR) {
                /* the text is only the place of the colors */
                if (im->heatmap != NULL)
                    paint_colorbar(im, canvas, X0, Y0, im->items[i].text);
                continue;
            }
            graph_text(im, canvas, X0, Y0,
                       &im->graph_col[GRC_FONT],
                       im->text_prop[TEXT_PROP_LEGEND].font,
                       im->text_prop[TEXT_PROP_LEGEND].size, 0.0,
                       GRAPH_GFX_H_LEFT, GRAPH_GFX_V_BOTTOM, im->items[i].text);
            /* The legend for GRAPH items starts with "M " to have
               enough space for the box */
            if (im->items[i].gf != GF_GPRINT && im->items[i].gf != GF_COMMENT) {
                double    boxH, boxV;
                double    X1, Y1;

                boxH = graph_text_width(xvg_canvas_get_font_face_cache(canvas),
                                        im->text_prop[TEXT_PROP_LEGEND].font,
                                        im->text_prop[TEXT_PROP_LEGEND].size, "o") * 1.2;
                boxV = boxH;
                /* shift the box up a bit */
                Y0 -= boxV * 0.4;


                if (im->dynamic_labels && im->items[i].gf == GF_HRULE) { /* [-] */
                    graph_line(canvas, X0, Y0 - boxV / 2, X0 + boxH, Y0 - boxV / 2,
                               1.0, &im->items[i].col);
                } else if (im->dynamic_labels && im->items[i].gf == GF_VRULE) {  /* [|] */
                    graph_line(canvas, X0 + boxH / 2, Y0, X0 + boxH / 2, Y0 - boxV,
                               1.0, &im->items[i].col);
                } else if (im->dynamic_labels && im->items[i].gf == GF_LINE) {   /* [/] */
                    graph_line(canvas, X0, Y0, X0 + boxH, Y0 - boxV,
                               im->items[i].linewidth, &im->items[i].col);
                } else {
                    /* make sure transparent colors show up the same way as in the graph */
                    xvg_canvas_save(canvas);
                    xvg_canvas_move_to(canvas, X0, Y0 - boxV);
                    xvg_canvas_line_to(canvas, X0, Y0);
                    xvg_canvas_line_to(canvas, X0 + boxH, Y0);
                    xvg_canvas_line_to(canvas, X0 + boxH, Y0 - boxV);
                    xvg_canvas_set_color(canvas, &im->graph_col[GRC_BACK]);
                    xvg_canvas_close_path(canvas);
                    xvg_canvas_fill(canvas);
                    xvg_canvas_restore(canvas);

                    xvg_canvas_save(canvas);
                    xvg_canvas_move_to(canvas, X0, Y0 - boxV);
                    xvg_canvas_line_to(canvas, X0, Y0);
                    xvg_canvas_line_to(canvas, X0 + boxH, Y0);
                    xvg_canvas_line_to(canvas, X0 + boxH, Y0 - boxV);
                    xvg_canvas_set_color(canvas, &im->items[i].col);
                    xvg_canvas_close_path(canvas);
                    xvg_canvas_fill(canvas);
                    xvg_canvas_restore(canvas);

                    xvg_canvas_save(canvas);
                    xvg_canvas_set_color(canvas, &im->graph_col[GRC_FRAME]);
                    xvg_canvas_set_line_width(canvas, 1.0);
                    xvg_canvas_set_line_join(canvas, XVG_LINE_JOIN_ROUND);
                    xvg_canvas_set_line_cap(canvas, XVG_LINE_CAP_ROUND);
                    if (im->items[i].dash) {
                        /* make box borders in legend dashed if the graph is dashed */
                        float dashes[] = { 3.0 };
                        xvg_canvas_set_dash(canvas, 0, dashes, DIM(dashes));
                    }
                    X1 = X0 + boxH;
                    Y1 = Y0 - boxV;
                    xvg_canvas_move_to(canvas, X0, Y0);
                    xvg_canvas_line_to(canvas, X1, Y0);
                    xvg_canvas_line_to(canvas, X1, Y1);
                    xvg_canvas_line_to(canvas, X0, Y1);
                    xvg_canvas_close_path(canvas);
                    xvg_canvas_stroke(canvas);
                    xvg_canvas_restore(canvas);
                }
            }
        }
    }

    return 0;
}
