// SPDX-License-Identifier: GPL-2.0-only

/* Make the cells of a heatmap with the series of its query */

#include "ncollectd.h"
#include "libutils/common.h"
#include "libgraph/build.h"
#include "libgraph/internal.h"

#include <math.h>

#define HEATMAP_COLORS      64
#define HEATMAP_COLORBAR    "MMMMMMMMMMMMMMMM"   /* width of the colors in the legend */

typedef struct {
    const char *name;
    bool is_number;
    double number;
    double *sum;    /* of the series with this name, NAN where there is none */
    size_t first;   /* the place of the row before they are sorted */
} heatmap_row_t;

/* A series of a cumulative histogram, in the row of its bucket */
typedef struct {
    uint64_t group;
    size_t row;
    const graph_serie_t *serie;
} heatmap_bucket_t;

static int bucket_cmp(const void *a, const void *b)
{
    const heatmap_bucket_t *ba = a;
    const heatmap_bucket_t *bb = b;
    if (ba->group != bb->group)
        return ba->group < bb->group ? -1 : 1;
    return (ba->row > bb->row) - (ba->row < bb->row);
}

/* The cells of the buckets of cumulative histograms: a bucket has also the ones below it,
 * and the cell has what is only of it. It is subtracted in every histogram, the series
 * of a group, before they are added: histograms with other buckets have other limits
 * below. The one below can have no value in a step, as a bucket that is new: it is the
 * closest one that has it, and the cell has what is between its limit and the one of
 * this. */
static int cumulative_cells(const graph_series_t *series, const size_t *serie_row,
                            size_t cols, double *cells)
{
    heatmap_bucket_t *buckets = calloc(series->num + 1, sizeof(*buckets));
    if (buckets == NULL)
        return -1;
    size_t num = 0;
    for (size_t i = 0; i < series->num; i++) {
        if (serie_row[i] != SIZE_MAX)
            buckets[num++] = (heatmap_bucket_t){.group = series->ptr[i].group,
                                                .row = serie_row[i], .serie = &series->ptr[i]};
    }
    qsort(buckets, num, sizeof(*buckets), bucket_cmp);

    for (size_t col = 0; col < cols; col++) {
        double below = NAN; /* what the closest bucket below with a value has */
        for (size_t i = 0; i < num;) {
            /* the series of the same bucket of a histogram are added */
            size_t end = i;
            double value = NAN;
            for (; (end < num) && (buckets[end].group == buckets[i].group) &&
                   (buckets[end].row == buckets[i].row); end++) {
                const graph_serie_t *serie = buckets[end].serie;
                if ((col < serie->num) && !isnan(serie->data[col]))
                    value = isnan(value) ? serie->data[col] : value + serie->data[col];
            }

            if (!isnan(value)) {
                double own = isnan(below) ? value : value - below;
                if (own < 0)
                    own = 0;
                below = value;
                double *cell = &cells[buckets[i].row * cols + col];
                *cell = isnan(*cell) ? own : *cell + own;
            }

            /* another histogram */
            if ((end < num) && (buckets[end].group != buckets[i].group))
                below = NAN;
            i = end;
        }
    }

    free(buckets);
    return 0;
}

static bool parse_number(const char *str, double *number)
{
    char *end = NULL;
    *number = strtod(str, &end);
    return (end != str) && (*end == '\0') && !isnan(*number);
}

/* The numbers are the rows at the bottom, from the smallest one. The names are over
 * them, and the first name is the row at the top. */
static int row_cmp(const void *a, const void *b)
{
    const heatmap_row_t *ra = a;
    const heatmap_row_t *rb = b;
    if (ra->is_number && rb->is_number)
        return (ra->number > rb->number) - (ra->number < rb->number);
    if (ra->is_number != rb->is_number)
        return ra->is_number ? -1 : 1;
    return strcmp(rb->name, ra->name);
}

/* The rows are the series, by the value of a label that is their legend */
static int heatmap_rows(const graph_def_t *def, const graph_series_t *series,
                        graph_heatmap_t *heatmap, char *errbuf)
{
    size_t cols = heatmap->cols;
    heatmap_row_t *rows = calloc(series->num + 1, sizeof(*rows));
    size_t *serie_row = calloc(series->num + 1, sizeof(*serie_row));  /* SIZE_MAX: none */
    size_t *sorted = calloc(series->num + 1, sizeof(*sorted));
    size_t num = 0;
    int status = 0;

    if ((rows == NULL) || (serie_row == NULL) || (sorted == NULL)) {
        free(rows);
        free(serie_row);
        free(sorted);
        graph_error(errbuf, "out of memory");
        return -1;
    }

    bool numbers = true;
    for (size_t i = 0; (status == 0) && (i < series->num); i++) {
        const graph_serie_t *serie = &series->ptr[i];
        serie_row[i] = SIZE_MAX;
        if (serie->legend[0] == '\0')
            continue;   /* it does not have the label */

        /* the same number, as 1 and 1.0, is the same row */
        double number = NAN;
        bool is_number = parse_number(serie->legend, &number);
        size_t n = 0;
        while ((n < num) && (strcmp(rows[n].name, serie->legend) != 0) &&
               !(is_number && rows[n].is_number && (rows[n].number == number)))
            n++;
        if (n == num) {
            rows[n].name = serie->legend;
            rows[n].first = n;
            rows[n].is_number = is_number;
            rows[n].number = number;
            rows[n].sum = malloc(sizeof(double) * (cols + 1));
            if (rows[n].sum == NULL) {
                graph_error(errbuf, "out of memory");
                status = -1;
                break;
            }
            for (size_t col = 0; col < cols; col++)
                rows[n].sum[col] = NAN;
            if (!is_number)
                numbers = false;
            num++;
        }
        serie_row[i] = n;

        for (size_t col = 0; (col < cols) && (col < serie->num); col++) {
            if (isnan(serie->data[col]))
                continue;
            rows[n].sum[col] = isnan(rows[n].sum[col]) ? serie->data[col]
                                                       : rows[n].sum[col] + serie->data[col];
        }
    }

    if ((status == 0) && (num == 0) && (series->num > 0)) {
        graph_error(errbuf, "the series of the heatmap do not have the label '%.100s'",
                            def->heatmap.label);
        status = -1;
    }

    /* The names that are not numbers are not buckets, and the rows are not cumulative. If
     * the option was set the legend says it: nothing else did. */
    if ((status == 0) && !numbers && (def->heatmap.cumulative > 0)) {
        size_t n = 0;
        while (rows[n].is_number)
            n++;
        char name[4 * GRAPH_ROW_NAME_MAX + 1];
        char notice[sizeof(name) + 64];
        graph_utf8_cut(name, sizeof(name), rows[n].name, GRAPH_ROW_NAME_MAX);
        ssnprintf(notice, sizeof(notice), "Not cumulative: '%s' is not a number", name);
        heatmap->notice = strdup(notice);
        if (heatmap->notice == NULL) {
            graph_error(errbuf, "out of memory");
            status = -1;
        }
    }

    if ((status == 0) && (num > 0)) {
        qsort(rows, num, sizeof(*rows), row_cmp);
        for (size_t n = 0; n < num; n++)
            sorted[rows[n].first] = n;
        for (size_t i = 0; i < series->num; i++) {
            if (serie_row[i] != SIZE_MAX)
                serie_row[i] = sorted[serie_row[i]];
        }

        heatmap->cells = malloc(sizeof(double) * num * (cols + 1));
        heatmap->labels = calloc(num, sizeof(*heatmap->labels));
        if ((heatmap->cells == NULL) || (heatmap->labels == NULL)) {
            graph_error(errbuf, "out of memory");
            status = -1;
        }
    }

    bool cumulative = graph_heatmap_cumulative(def) && numbers;
    if ((status == 0) && (num > 0)) {
        for (size_t n = 0; n < num; n++) {
            for (size_t col = 0; col < cols; col++)
                heatmap->cells[n * cols + col] = cumulative ? NAN : rows[n].sum[col];
        }
        if (cumulative && (cumulative_cells(series, serie_row, cols, heatmap->cells) != 0)) {
            graph_error(errbuf, "out of memory");
            status = -1;
        }
    }

    /* the names are the numbers of the series as they are: their unit is not the one
     * that is written with a prefix, as the ms of the milliseconds and not the s */
    char unit[GRAPH_UNIT_SIZE + 1] = "";
    if (numbers && (def->im.unit_raw[0] != '\0'))
        ssnprintf(unit, sizeof(unit), "%s%s", strcmp(def->im.unit_raw, "%") != 0 ? " " : "",
                  def->im.unit_raw);
    for (size_t n = 0; (status == 0) && (n < num); n++) {
        heatmap->labels[n] = graph_row_label(&def->im, rows[n].name, unit);
        if (heatmap->labels[n] == NULL) {
            graph_error(errbuf, "out of memory");
            status = -1;
        }
        heatmap->rows = n + 1;
    }
    /* The name is the upper limit of the row in the buckets of a histogram: cumulative,
     * or le also if they are not. Other numbers, as the ones of cores, are names. */
    heatmap->label_at_edge = numbers && (cumulative || (strcmp(def->heatmap.label, "le") == 0));

    for (size_t n = 0; n < num; n++)
        free(rows[n].sum);
    free(rows);
    free(serie_row);
    free(sorted);
    return status;
}

/* A size of bucket that is a round number: 1, 2 or 5 by a power of 10 */
static double nice_size(double size)
{
    double power = pow(10, floor(log10(size)));
    double part = size / power;
    return (part <= 1 ? 1 : part <= 2 ? 2 : part <= 5 ? 5 : 10) * power;
}

/* The rows are buckets where the values of all the series are counted */
static int heatmap_buckets(const graph_def_t *def, const graph_series_t *series,
                           graph_heatmap_t *heatmap, char *errbuf)
{
    const graph_image_t *im = &def->im;
    size_t cols = heatmap->cols;
    bool log_scale = im->logarithmic != 0;
    double min = NAN;
    double max = NAN;

    for (size_t i = 0; i < series->num; i++) {
        const graph_serie_t *serie = &series->ptr[i];
        for (size_t col = 0; (col < cols) && (col < serie->num); col++) {
            double value = serie->data[col];
            if (log_scale && (value <= 0))
                heatmap->not_positive = true;
            if (!isfinite(value) || (log_scale && (value <= 0)))
                continue;
            if (isnan(min) || (value < min))
                min = value;
            if (isnan(max) || (value > max))
                max = value;
        }
    }
    if (isnan(min))
        return 0;   /* there is no data */

    /* the limits of the axis are the ones of the buckets */
    bool fixed = isfinite(im->minval_set) && isfinite(im->maxval_set);
    if (isfinite(im->minval_set))
        min = im->minval_set;
    if (isfinite(im->maxval_set))
        max = im->maxval_set;
    if (!(max > min)) {
        /* the limit that was set is kept: the other one goes away from it */
        bool max_only = isfinite(im->maxval_set) && !isfinite(im->minval_set);
        if (log_scale) {
            if (max_only)
                min = max / 10;
            else
                max = min * 10;
        } else if (max_only) {
            min = max - (fabs(max) > 0 ? fabs(max) * 0.5 : 1);
        } else {
            double around = fabs(min) > 0 ? fabs(min) * 0.5 : 1;
            max = min + around;
            if (!isfinite(im->minval_set))
                min -= around;
        }
    }

    /* the values have to fit in the range of the numbers: in a logarithmic scale the
       logarithms of the limits are used, not their quotient */
    double log_min = log_scale ? log(min) : 0;
    double log_range = log_scale ? log(max) - log_min : 0;
    if (!isfinite(min) || !isfinite(max) || !isfinite(max - min) ||
        (log_scale && (!(min > 0) || !isfinite(log_range) || !(log_range > 0)))) {
        graph_error(errbuf, "the values, from %g to %g, can not be counted in buckets", min, max);
        return -1;
    }

    size_t rows = def->heatmap.count > 0 ? (size_t)def->heatmap.count : GRAPH_HEATMAP_BUCKETS;
    if (!log_scale && !fixed) {
        /* Round limits, if the size of the buckets is a number that can be rounded. With
         * them there can be some more buckets, a quarter at most: if not, the next round
         * size is tried. */
        double most = (double)rows + ceil((double)rows / 4.0);
        double size = nice_size((max - min) / (double)rows);
        for (int tries = 0; (tries < 4) && isfinite(size) && (size > 0); tries++) {
            /* the rounding errors can leave the limits of the data out of the buckets */
            double round_min = isfinite(im->minval_set) ? min
                                                        : fmin(floor(min / size) * size, min);
            double round_max = isfinite(im->maxval_set)
                               ? max
                               : fmax(round_min + ceil((max - round_min) / size - 1e-9) * size,
                                      max);
            double round_rows = round((round_max - round_min) / size);
            if (isfinite(round_min) && isfinite(round_max) && isfinite(round_max - round_min) &&
                (round_rows <= most)) {
                min = round_min;
                max = round_max;
                rows = round_rows < 1 ? 1 : (size_t)round_rows;
                break;
            }
            size = nice_size(size * 1.5);
        }
    }

    heatmap->bounds = malloc(sizeof(double) * (rows + 1));
    heatmap->cells = calloc(rows * (cols + 1), sizeof(double));
    if ((heatmap->bounds == NULL) || (heatmap->cells == NULL)) {
        graph_error(errbuf, "out of memory");
        return -1;
    }
    heatmap->rows = rows;

    for (size_t n = 0; n <= rows; n++) {
        double part = (double)n / (double)rows;
        heatmap->bounds[n] = log_scale ? exp(log_min + log_range * part) : min + (max - min) * part;
    }
    heatmap->bounds[rows] = max;

    for (size_t i = 0; i < series->num; i++) {
        const graph_serie_t *serie = &series->ptr[i];
        for (size_t col = 0; (col < cols) && (col < serie->num); col++) {
            double value = serie->data[col];
            if (!isfinite(value) || (value < min) || (value > max))
                continue;
            double part = log_scale ? (log(value) - log_min) / log_range
                                    : (value - min) / (max - min);
            size_t n = (size_t)(part * (double)rows);
            if (n >= rows)
                n = rows - 1;
            heatmap->cells[n * cols + col] += 1;
        }
    }

    return 0;
}

/* The values of the first and of the last color, and the cells that are not drawn */
static void heatmap_limits(const graph_def_t *def, graph_heatmap_t *heatmap)
{
    bool log_scale = def->heatmap.color_scale == HEATMAP_COLOR_LOG;
    double min = NAN;
    double max = NAN;

    for (size_t i = 0; i < heatmap->rows * heatmap->cols; i++) {
        double value = heatmap->cells[i];
        if (!isfinite(value) || (!def->heatmap.show_zero && (value == 0))) {
            heatmap->cells[i] = NAN;
            continue;
        }
        if (log_scale && (value <= 0))
            continue;   /* it has the first color */
        if (isnan(min) || (value < min))
            min = value;
        if (isnan(max) || (value > max))
            max = value;
    }

    if (isfinite(def->heatmap.color_min))
        min = def->heatmap.color_min;
    if (isfinite(def->heatmap.color_max))
        max = def->heatmap.color_max;
    if (isnan(min) || isnan(max)) {
        min = isnan(min) ? (log_scale ? 1 : 0) : min;
        max = isnan(max) ? min + 1 : max;
    }
    if (!(max > min)) {
        /* only one value: it has the last color */
        if (!log_scale && (max > 0) && !isfinite(def->heatmap.color_min))
            min = 0;
        else if (isfinite(def->heatmap.color_max) && !isfinite(def->heatmap.color_min))
            min = log_scale ? max / 10 : max - 1;   /* the one that was set is kept */
        else
            max = log_scale ? min * 10 : min + 1;
    }

    heatmap->color_min = min;
    heatmap->color_max = max;
}

static int heatmap_colors(const graph_def_t *def, graph_heatmap_t *heatmap)
{
    /* a list of colors is also a scale: the colors between them are mixed */
    graph_palette_t palette = def->heatmap.palette;
    palette.scale = true;

    heatmap->colors = malloc(sizeof(*heatmap->colors) * HEATMAP_COLORS);
    if (heatmap->colors == NULL)
        return -1;
    for (size_t i = 0; i < HEATMAP_COLORS; i++) {
        size_t n = def->heatmap.reverse ? HEATMAP_COLORS - 1 - i : i;
        heatmap->colors[i] = palette.num > 1 ? graph_palette_color(&palette, n, HEATMAP_COLORS)
                                             : palette.ptr[0];
    }
    heatmap->colors_num = HEATMAP_COLORS;
    return 0;
}

static graph_item_t *add_item(graph_image_t *im, gf_t gf, const char *legend)
{
    graph_item_t *item = graph_item_add(im, gf);
    if (item == NULL)
        return NULL;
    if (legend != NULL)
        sstrncpy(item->legend, legend, sizeof(item->legend));
    return item;
}

/* The legend: the colors between the values of the first and of the last one, and under
 * them the notice, if there is one */
static int heatmap_legend(graph_image_t *im, const graph_heatmap_t *heatmap)
{
    char min[64];
    char max[64];
    ssnprintf(min, sizeof(min), "%.4g", heatmap->color_min);
    ssnprintf(max, sizeof(max), "%.4g%s", heatmap->color_max,
              heatmap->notice != NULL ? "\\c" : "");

    graph_item_t *align = add_item(im, GF_TEXTALIGN, NULL);
    if (align == NULL)
        return -1;
    align->txtalign = GRAPH_TXA_CENTER;

    if ((add_item(im, GF_COMMENT, min) == NULL) ||
        (add_item(im, GF_COLORBAR, HEATMAP_COLORBAR) == NULL) ||
        (add_item(im, GF_COMMENT, max) == NULL) ||
        ((heatmap->notice != NULL) && (add_item(im, GF_COMMENT, heatmap->notice) == NULL)))
        return -1;
    return 0;
}

int graph_build_heatmap(graph_def_t *def, graph_series_t *series, char *errbuf)
{
    graph_image_t *im = &def->im;

    graph_heatmap_t *heatmap = calloc(1, sizeof(*heatmap));
    if (heatmap == NULL) {
        graph_error(errbuf, "out of memory");
        return -1;
    }
    graph_heatmap_free(im->heatmap);
    im->heatmap = heatmap;  /* freed with the image */

    heatmap->cols = (size_t)(im->end - im->start) / im->step;
    heatmap->gap = def->heatmap.gap;
    if (def->elems_num > 0) /* the one of the query: graph_def_check */
        heatmap->cf = graph_elem_cf(def, &def->elems[0]);
    heatmap->color_scale = (heatmap_color_scale_t)def->heatmap.color_scale;

    int status = def->heatmap.label != NULL ? heatmap_rows(def, series, heatmap, errbuf)
                                            : heatmap_buckets(def, series, heatmap, errbuf);
    if (status != 0)
        return -1;

    heatmap_limits(def, heatmap);

    /* The rows of a label, also without data: buckets without data have no bounds
     * either, and they keep the axis */
    heatmap->named_rows = def->heatmap.label != NULL;
    if (heatmap->named_rows) {
        /* the names of the rows are where the axis has its numbers, and they have all
         * the same height */
        size_t width = 0;
        for (size_t i = 0; i < heatmap->rows; i++) {
            /* the place is of characters, not of bytes */
            size_t len = graph_utf8_chars(heatmap->labels[i]);
            if (len > width)
                width = len;
        }
        /* the drawing uses it for the axis, that is not changed (graph_axis_labels_length) */
        heatmap->labels_width = width > INT_MAX ? INT_MAX : width > 0 ? (int)width : 1;
    }

    /* without data there are no values for the legend */
    if ((heatmap_colors(def, heatmap) != 0) ||
        ((heatmap->rows > 0) && (heatmap_legend(im, heatmap) != 0))) {
        graph_error(errbuf, "out of memory");
        return -1;
    }

    errbuf[0] = '\0';
    return 0;
}
