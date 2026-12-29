// SPDX-License-Identifier: GPL-2.0-only

#include "ncollectd.h"
#include "libgraph/build.h"
#include "libgraph/internal.h"
#include "libgraph/parsetime.h"
#include "libmql/util.h"
#include "libutils/common.h"
#include "libutils/strbuf.h"

#include <inttypes.h>
#include <math.h>

#define GRAPH_STEP_MIN      (10 * GRAPH_MS_PER_S)    /* without a step that is set */
#define GRAPH_IMAGE_SIDE_MAX    32767       /* pixels of the width or of the height */
#define GRAPH_IMAGE_PIXELS_MAX  50000000L   /* 200 MB of image */
#define GRAPH_HEATMAP_CELL  12  /* pixels of the columns of a heatmap without a step */
#define GRAPH_STATE_CELL    2   /* and of the ones of a state timeline */
#define GRAPH_AREA_OPACITY  0.3
#define GRAPH_STACK_OPACITY 0.6 /* the stacked areas do not overlap */
#define GRAPH_BAND_OPACITY  0.15
#define GRAPH_TICK_HEIGHT   0.1
#define GRAPH_RULE_COLOR    "#dc3c3d"
#define GRAPH_LEGEND_MAX    200
#define GRAPH_STATES_MAX    100 /* different values of a gauge that is of states */

static const char *serie_label(const mql_timeseries_t *ts, const char *name, size_t len)
{
    if ((len == strlen("__name__")) && (strncmp(name, "__name__", len) == 0))
        return ts->name != NULL ? ts->name : "";
    for (size_t i = 0; i < ts->labels.num; i++) {
        if ((strlen(ts->labels.ptr[i].name) == len) &&
            (strncmp(ts->labels.ptr[i].name, name, len) == 0))
            return ts->labels.ptr[i].value;
    }
    return "";
}

/* A \{ is a { that does not start a {{label}}, and a \\ is a \, that does not escape the
 * brace after it */
static bool legend_escape(const char *text)
{
    return (text[0] == '\\') && ((text[1] == '{') || (text[1] == '\\'));
}

/* The first {{label}} of a legend */
static const char *legend_next_label(const char *text)
{
    for (; *text != '\0'; text++) {
        if (legend_escape(text))
            text++;
        else if ((text[0] == '{') && (text[1] == '{'))
            return strstr(text + 2, "}}") != NULL ? text : NULL; /* none closes after it */
    }
    return NULL;
}

/* The {{label}} of the legend are the values of the labels of the series. It returns -1
 * without memory. */
static int legend_template(strbuf_t *buf, const char *text, const mql_timeseries_t *ts)
{
    int status = 0;
    while (*text != '\0') {
        const char *label = legend_next_label(text);
        /* the text before it, without the \ of the \{ and of the \\ */
        for (const char *last = label != NULL ? label : text + strlen(text); text < last;) {
            if (legend_escape(text))
                text++;
            status |= strbuf_putchar(buf, *text++);
        }
        if (label == NULL)
            break;
        const char *end = strstr(text + 2, "}}");
        const char *name = text + 2;
        while ((name < end) && (*name == ' '))
            name++;
        size_t len = (size_t)(end - name);
        while ((len > 0) && (name[len - 1] == ' '))
            len--;
        status |= strbuf_putstr(buf, serie_label(ts, name, len));
        text = end + 2;
    }
    return status != 0 ? -1 : 0;
}

/* The legend has {{name}} */
static bool legend_has_label(const char *legend, const char *name)
{
    size_t len = strlen(name);
    while ((legend != NULL) && ((legend = legend_next_label(legend)) != NULL)) {
        legend += 2;
        legend += strspn(legend, " ");
        if ((strncmp(legend, name, len) == 0) &&
            (strncmp(legend + len + strspn(legend + len, " "), "}}", 2) == 0))
            return true;
    }
    return false;
}

/*
 * Legend of the series of the elements that have none: the name of the metric and the
 * values of the labels that are not the same in all these series, of all the elements.
 * Two elements with a series each, that are of different hosts, have the host as legend.
 */

typedef struct {
    const char *name;
    const char *value;  /* the one of the first series that has it */
    size_t num;         /* series that have it */
    bool differs;
} legend_label_t;

typedef struct {
    size_t num;
    legend_label_t *ptr;
    size_t series;      /* series without a legend of their own */
    const char *metric; /* name of the first one */
    bool metric_differs;
    const graph_def_t *def; /* the label of the states, that is not of the row, is left out */
} legend_labels_t;

/* The label with the state of a series of a state timeline: without one that is set it
 * is the one with the name of the metric. NULL: it has no name, or the states are not in
 * a label. */
static const char *state_label(const graph_def_t *def, const mql_timeseries_t *ts)
{
    if ((def->type != GRAPH_TYPE_STATE_TIMELINE) || (def->state.values.num > 0))
        return NULL;
    return def->state.label != NULL ? def->state.label : ts->name;
}

static legend_label_t *legend_labels_find(const legend_labels_t *labels, const char *name)
{
    for (size_t i = 0; i < labels->num; i++) {
        if (strcmp(labels->ptr[i].name, name) == 0)
            return &labels->ptr[i];
    }
    return NULL;
}

/* The names and the values are the ones of the series: they are not copied */
static int legend_labels_add(legend_labels_t *labels, const mql_timeseries_t *ts)
{
    const char *metric = ts->name != NULL ? ts->name : "";
    const char *state = state_label(labels->def, ts);
    if (labels->series == 0)
        labels->metric = metric;
    else if (strcmp(labels->metric, metric) != 0)
        labels->metric_differs = true;

    for (size_t i = 0; i < ts->labels.num; i++) {
        const char *name = ts->labels.ptr[i].name;
        const char *value = ts->labels.ptr[i].value;
        if (value[0] == '\0')
            continue;   /* as if the series did not have it */
        if ((state != NULL) && (strcmp(name, state) == 0))
            continue;

        legend_label_t *label = legend_labels_find(labels, name);
        if (label != NULL) {
            label->num++;
            if (strcmp(label->value, value) != 0)
                label->differs = true;
            continue;
        }

        legend_label_t *tmp = realloc(labels->ptr, sizeof(*tmp) * (labels->num + 1));
        if (tmp == NULL)
            return -1;
        labels->ptr = tmp;
        labels->ptr[labels->num++] = (legend_label_t){.name = name, .value = value, .num = 1};
    }

    labels->series++;
    return 0;
}

/* The name of the metric and the values of the labels that are not the same in all the
 * series of the element and that are not in its legend. labels are the ones of all the
 * series of the element: a label that some do not have differs. */
static int differing_labels(strbuf_t *buf, const graph_elem_t *elem,
                            const legend_labels_t *labels, const mql_timeseries_t *ts)
{
    int status = 0;
    if (labels->metric_differs && (ts->name != NULL) && !legend_has_label(elem->legend, "__name__"))
        status |= strbuf_putstr(buf, ts->name);

    for (size_t i = 0; i < ts->labels.num; i++) {
        const char *name = ts->labels.ptr[i].name;
        const char *value = ts->labels.ptr[i].value;
        if ((value[0] == '\0') || legend_has_label(elem->legend, name))
            continue;
        const legend_label_t *label = legend_labels_find(labels, name);
        if ((label == NULL) || (!label->differs && (label->num == labels->series)))
            continue;
        if (strbuf_len(buf) > 0)
            status |= strbuf_putchar(buf, ' ');
        status |= strbuf_putstr(buf, value);
    }
    return status != 0 ? -1 : 0;
}

static int legend_default(strbuf_t *buf, const legend_labels_t *labels,
                          const graph_elem_t *elem, const mql_timeseries_t *ts)
{
    int status = 0;
    if (labels->metric_differs && (ts->name != NULL))
        status |= strbuf_putstr(buf, ts->name);

    for (size_t i = 0; i < ts->labels.num; i++) {
        const char *value = ts->labels.ptr[i].value;
        const legend_label_t *label = legend_labels_find(labels, ts->labels.ptr[i].name);
        /* a label that some series do not have is also one that differs */
        if ((value[0] == '\0') || (label == NULL) ||
            (!label->differs && (label->num == labels->series)))
            continue;
        if (strbuf_len(buf) > 0)
            status |= strbuf_putchar(buf, ' ');
        status |= strbuf_putstr(buf, value);
    }

    if (strbuf_len(buf) == 0)
        status |= strbuf_putstr(buf, ts->name != NULL ? ts->name : elem->value);
    return status != 0 ? -1 : 0;
}

/* The color of a map for a series: the one of the key that is its legend, or of the first
 * key LABEL=VALUE, in the order of the map, of a label that the series has with that
 * value. The value of a label alone is not a key: the user of a state was also the host
 * with that name. */
static const char *find_color(const graph_pairs_t *colors, const mql_timeseries_t *ts,
                              const char *legend)
{
    const char *color = graph_pairs_get(colors, legend);
    for (size_t i = 0; (color == NULL) && (i < colors->num); i++) {
        size_t len = 0;
        const char *value = graph_color_key_label(colors->ptr[i].key, &len);
        if ((value != NULL) && (value[0] != '\0') &&
            (strcmp(serie_label(ts, colors->ptr[i].key, len), value) == 0))
            color = colors->ptr[i].value;
    }
    return color;
}

/* The color set by hand: in the map of the element, in the element and in the map of
 * the graph. The maps are by the legend, or by the value of a label with LABEL=VALUE. */
static const char *serie_color(const graph_def_t *def, const graph_elem_t *elem,
                               const mql_timeseries_t *ts, const char *legend)
{
    const char *color = find_color(&elem->colors, ts, legend);
    if (color == NULL)
        color = elem->color;
    if (color == NULL)
        color = find_color(&def->colors, ts, legend);
    return color;
}

/* A color, or the number of one of the palette counted from 1 */
static xvg_color_t get_color(const char *str, const graph_palette_t *palette)
{
    xvg_color_t color = {0};
    int number = graph_palette_number(str);
    if (number >= 1)
        return graph_palette_color(palette, (size_t)number - 1, palette->num);
    graph_color_parse(str, &color);
    return color;
}

static const graph_palette_t *elem_palette(const graph_def_t *def, const graph_elem_t *elem)
{
    return elem->palette.num > 0 ? &elem->palette : &def->palette;
}

/* What the queries return, until the legends and the colors of the series are set */
typedef struct {
    mql_value_t **values;           /* the result of every element, NULL without query */
    const mql_timeseries_t **ts;    /* the series of the result of every series */
} graph_results_t;

static void results_reset(graph_results_t *results, size_t elems_num)
{
    for (size_t i = 0; (results->values != NULL) && (i < elems_num); i++)
        mql_value_free(results->values[i]);
    free(results->values);
    free(results->ts);
    *results = (graph_results_t){0};
}

static uint64_t hash_text(uint64_t hash, const char *str)
{
    for (; *str != '\0'; str++)
        hash = (hash ^ (unsigned char)*str) * 1099511628211ull;
    return (hash ^ (unsigned char)'\0') * 1099511628211ull;
}

/* The series of a histogram, without the label of its buckets. The labels are added
 * in any order: the hash of each one is mixed before the sum. */
static uint64_t series_group(const mql_timeseries_t *ts, const char *label)
{
    static const uint64_t basis = 14695981039346656037ull;
    uint64_t group = hash_text(basis, ts->name != NULL ? ts->name : "");
    uint64_t labels = 0;
    for (size_t i = 0; i < ts->labels.num; i++) {
        if (strcmp(ts->labels.ptr[i].name, label) == 0)
            continue;
        uint64_t hash = hash_text(hash_text(basis, ts->labels.ptr[i].name),
                                  ts->labels.ptr[i].value);
        hash ^= hash >> 29;
        hash *= 0xbf58476d1ce4e5b9ull;
        hash ^= hash >> 32;
        labels += hash;
    }
    return group ^ (labels * 0x94d049bb133111ebull);
}

/* A series with its data: the legend is the one of the element, if it has it. data is NULL,
 * or the values of the state of a gauge, that are not the ones of ts */
static int series_append(graph_series_t *series, graph_results_t *results,
                         const graph_def_t *def, size_t elem_idx, const mql_timeseries_t *ts,
                         size_t num, const double *data, const char *state)
{
    const graph_elem_t *elem = &def->elems[elem_idx];

    /* The arrays are full when they have a power of two of series: they are made twice
     * as big then, not one more for every series, that is a copy of all of them */
    size_t n = series->num;
    if ((n == 0) || ((n & (n - 1)) == 0)) {
        size_t size = n == 0 ? 1 : 2 * n;
        graph_serie_t *tmp = realloc(series->ptr, sizeof(*tmp) * size);
        if (tmp == NULL)
            return -1;
        series->ptr = tmp;

        const mql_timeseries_t **tmp_ts = realloc(results->ts, sizeof(*tmp_ts) * size);
        if (tmp_ts == NULL)
            return -1;
        results->ts = tmp_ts;
    }

    strbuf_t buf = STRBUF_CREATE;
    if ((elem->legend != NULL) && (legend_template(&buf, elem->legend, ts) != 0)) {
        strbuf_destroy(&buf);
        return -1;
    }

    graph_serie_t serie = {
        .elem = elem_idx,
        .num = num,
        .legend = strdup(buf.ptr != NULL ? buf.ptr : ""),
        .data = malloc(sizeof(double) * num),
    };
    strbuf_destroy(&buf);
    if ((def->type == GRAPH_TYPE_HEATMAP) && (def->heatmap.label != NULL))
        serie.group = series_group(ts, def->heatmap.label);
    const char *label = state_label(def, ts);
    if (state == NULL)
        state = label != NULL ? serie_label(ts, label, strlen(label)) : "";
    if (state[0] != '\0') {
        serie.group = series_group(ts, label != NULL ? label : "");
        serie.state = strdup(state);
    }
    if ((serie.legend == NULL) || (serie.data == NULL) ||
        ((state[0] != '\0') && (serie.state == NULL))) {
        free(serie.legend);
        free(serie.data);
        free(serie.state);
        return -1;
    }

    for (size_t i = 0; i < num; i++)
        serie.data[i] = data != NULL ? data[i] : mql_timeseries_has(ts, i) ? ts->value[i] : NAN;

    results->ts[series->num] = ts;
    series->ptr[series->num++] = serie;
    return 0;
}

/* The state of a value of a gauge: without a name it is the number */
static const char *value_state(const graph_def_t *def, double value, char *buf, size_t size)
{
    for (size_t i = 0; i < def->state.values.num; i++) {
        if (def->state.values.ptr[i].value == value)
            return def->state.values.ptr[i].name;
    }
    snprintf(buf, size, "%.15g", value);
    return buf;
}

/* A gauge where the value is the state is made as a state set: a series for every state
 * that it has, that is 1 where it is active and 0 where it is not. */
static int gauge_append(graph_series_t *series, graph_results_t *results,
                        const graph_def_t *def, size_t elem_idx, const mql_timeseries_t *ts,
                        size_t num, char *errbuf)
{
    double *data = malloc(sizeof(*data) * (num + 1));
    bool *done = calloc(num + 1, sizeof(*done));
    int status = (data == NULL) || (done == NULL) ? -1 : 0;
    size_t states = 0;

    for (size_t i = 0; (status == 0) && (i < num); i++) {
        if (done[i] || !mql_timeseries_has(ts, i) || isnan(ts->value[i]))
            continue;
        if (states++ == GRAPH_STATES_MAX) {
            graph_error(errbuf, "a series of the query '%.500s' has more than %d different values: "
                                "it is not of states", def->elems[elem_idx].value, GRAPH_STATES_MAX);
            free(data);
            free(done);
            return -2;
        }
        char buf[64], other[64];
        const char *state = value_state(def, ts->value[i], buf, sizeof(buf));
        for (size_t j = 0; j < num; j++) {
            bool has = mql_timeseries_has(ts, j) && !isnan(ts->value[j]);
            data[j] = has ? 0 : NAN;
            if (has && !done[j] &&
                (strcmp(value_state(def, ts->value[j], other, sizeof(other)), state) == 0)) {
                data[j] = 1;
                done[j] = true;
            }
        }
        status = series_append(series, results, def, elem_idx, ts, num, data, state);
    }

    /* without samples it is a row that is empty */
    if ((status == 0) && (states == 0)) {
        for (size_t i = 0; i < num; i++)
            data[i] = NAN;
        status = series_append(series, results, def, elem_idx, ts, num, data,
                               def->state.values.ptr[0].name);
    }

    free(data);
    free(done);
    return status;
}

static int serie_set_legend(graph_serie_t *serie, const strbuf_t *buf)
{
    char *legend = strdup(buf->ptr != NULL ? buf->ptr : "");
    if (legend == NULL)
        return -1;
    free(serie->legend);
    serie->legend = legend;
    return 0;
}

/* The legends of the series of the elements that have none */
static int series_default_legends(const graph_def_t *def, graph_series_t *series,
                                  const graph_results_t *results)
{
    legend_labels_t labels = {.def = def};
    int status = 0;

    for (size_t i = 0; (status == 0) && (i < series->num); i++) {
        if (def->elems[series->ptr[i].elem].legend == NULL)
            status = legend_labels_add(&labels, results->ts[i]);
    }

    for (size_t i = 0; (status == 0) && (i < series->num); i++) {
        const graph_elem_t *elem = &def->elems[series->ptr[i].elem];
        if (elem->legend != NULL)
            continue;
        strbuf_t buf = STRBUF_CREATE;
        status = legend_default(&buf, &labels, elem, results->ts[i]);
        if (status == 0)
            status = serie_set_legend(&series->ptr[i], &buf);
        strbuf_destroy(&buf);
    }

    free(labels.ptr);
    return status;
}

/* Series of an element with the same legend, as the ones of several hosts: the labels
 * that make them different are added. They are found sorted, and the labels that differ
 * are found once for all the series. */
typedef struct {
    const char *legend;
    size_t index;
} legend_index_t;

static int legend_index_cmp(const void *a, const void *b)
{
    const legend_index_t *la = a;
    const legend_index_t *lb = b;
    int cmp = strcmp(la->legend, lb->legend);
    if (cmp != 0)
        return cmp;
    return (la->index > lb->index) - (la->index < lb->index);
}

static int series_name_repeated(const graph_def_t *def, graph_series_t *series, size_t first,
                                size_t num, const graph_elem_t *elem,
                                const mql_timeseries_t *const *ts)
{
    bool states = def->type == GRAPH_TYPE_STATE_TIMELINE;
    graph_serie_t *ptr = &series->ptr[first];

    bool *repeated = calloc(num + 1, sizeof(*repeated));
    legend_index_t *order = calloc(num + 1, sizeof(*order));
    if ((repeated == NULL) || (order == NULL)) {
        free(repeated);
        free(order);
        return -1;
    }
    for (size_t i = 0; i < num; i++)
        order[i] = (legend_index_t){.legend = ptr[i].legend, .index = i};
    qsort(order, num, sizeof(*order), legend_index_cmp);
    bool any = false;
    for (size_t i = 0; i < num; ) {
        size_t end = i + 1;
        /* the states of a row have the same name: it is repeated if it is of two rows */
        bool rows = false;
        for (; (end < num) && (strcmp(order[i].legend, order[end].legend) == 0); end++) {
            if (ptr[order[end].index].group != ptr[order[i].index].group)
                rows = true;
        }
        if (states ? rows : (end - i) > 1) {
            for (size_t n = i; n < end; n++)
                repeated[order[n].index] = true;
            any = true;
        }
        i = end;
    }
    free(order);

    legend_labels_t labels = {.def = def};
    int status = 0;
    for (size_t i = 0; any && (status == 0) && (i < num); i++)
        status = legend_labels_add(&labels, ts[i]);

    for (size_t i = 0; any && (status == 0) && (i < num); i++) {
        if (!repeated[i])
            continue;
        strbuf_t text = STRBUF_CREATE;
        strbuf_t buf = STRBUF_CREATE;
        status = differing_labels(&text, elem, &labels, ts[i]);
        if ((status == 0) && (strbuf_putstr(&buf, ptr[i].legend) != 0))
            status = -1;
        if ((status == 0) && (strbuf_len(&text) > 0) &&
            (strbuf_printf(&buf, strbuf_len(&buf) > 0 ? " (%s)" : "%s", text.ptr) != 0))
            status = -1;
        if (status == 0)
            status = serie_set_legend(&ptr[i], &buf);
        strbuf_destroy(&text);
        strbuf_destroy(&buf);
    }

    free(labels.ptr);
    free(repeated);
    return status;
}

static int serie_legend_elem_cmp(const void *a, const void *b)
{
    const graph_serie_t *sa = *(graph_serie_t *const *)a;
    const graph_serie_t *sb = *(graph_serie_t *const *)b;
    int cmp = strcmp(sa->legend, sb->legend);
    if (cmp != 0)
        return cmp;
    return (sa->elem > sb->elem) - (sa->elem < sb->elem);
}

/* Series without a legend of their own that have the same one in several elements, as
 * the same metric at two times: what makes them different is the query. */
static int series_query_repeated(const graph_def_t *def, graph_series_t *series)
{
    graph_serie_t **sorted = calloc(series->num + 1, sizeof(*sorted));
    size_t *elem_series = calloc(def->elems_num + 1, sizeof(*elem_series));
    size_t num = 0;
    int status = 0;

    if ((sorted == NULL) || (elem_series == NULL)) {
        free(sorted);
        free(elem_series);
        return -1;
    }

    for (size_t i = 0; i < series->num; i++) {
        elem_series[series->ptr[i].elem]++;
        if (def->elems[series->ptr[i].elem].legend == NULL)
            sorted[num++] = &series->ptr[i];
    }
    qsort(sorted, num, sizeof(*sorted), serie_legend_elem_cmp);

    for (size_t first = 0; (status == 0) && (first < num); ) {
        size_t end = first + 1;
        while ((end < num) && (strcmp(sorted[first]->legend, sorted[end]->legend) == 0))
            end++;
        /* they are sorted also by element */
        bool repeated = sorted[first]->elem != sorted[end - 1]->elem;
        for (size_t i = first; repeated && (status == 0) && (i < end); i++) {
            const char *query = def->elems[sorted[i]->elem].value;
            strbuf_t buf = STRBUF_CREATE;
            if ((elem_series[sorted[i]->elem] == 1) || (strcmp(sorted[i]->legend, query) == 0))
                status = strbuf_putstr(&buf, query) == 0 ? 0 : -1;
            else
                status = strbuf_printf(&buf, "%s (%s)", sorted[i]->legend, query) == 0 ? 0 : -1;
            if (status == 0)
                status = serie_set_legend(sorted[i], &buf);
            strbuf_destroy(&buf);
        }
        first = end;
    }

    free(sorted);
    free(elem_series);
    return status;
}

/* The legends and the colors set by hand, with the results of all the queries */
static int series_set_legends(const graph_def_t *def, graph_series_t *series,
                              const graph_results_t *results)
{
    if (series_default_legends(def, series, results) != 0)
        return -1;

    /* a color is set by the legend before what is added to the repeated ones */
    for (size_t i = 0; i < series->num; i++) {
        graph_serie_t *serie = &series->ptr[i];
        const graph_elem_t *elem = &def->elems[serie->elem];
        if (def->type == GRAPH_TYPE_STATE_TIMELINE)
            break;  /* they are of the states: states_set_colors */
        const char *color = serie_color(def, elem, results->ts[i], serie->legend);
        if (color != NULL) {
            serie->color = get_color(color, elem_palette(def, elem));
            serie->has_color = true;
        }
    }

    /* the series of a heatmap with the same name are the same row */
    if (def->type == GRAPH_TYPE_HEATMAP)
        return 0;

    for (size_t first = 0; first < series->num; ) {
        size_t elem_idx = series->ptr[first].elem;
        size_t end = first;
        while ((end < series->num) && (series->ptr[end].elem == elem_idx))
            end++;
        if ((def->elems[elem_idx].legend != NULL) &&
            (series_name_repeated(def, series, first, end - first, &def->elems[elem_idx],
                                  &results->ts[first]) != 0))
            return -1;
        first = end;
    }

    return series_query_repeated(def, series);
}

void graph_series_reset(graph_series_t *series)
{
    for (size_t i = 0; i < series->num; i++) {
        free(series->ptr[i].legend);
        free(series->ptr[i].data);
        free(series->ptr[i].state);
    }
    free(series->ptr);
    *series = (graph_series_t){0};
}

/*
 * Colors
 *
 * The color of a series has to be the same when the other series change. The ones of
 * an element with a fixed legend take the colors of the palette in the order of the
 * template, and the others one that depends on their legend. Two series have the same
 * color only if there are more series than colors: if the color is in use the next one
 * that is free is taken, and only these series can change.
 */

typedef struct {
    size_t num;
    size_t max;
    uint32_t *ptr;
} graph_colors_t;

static bool colors_has(const graph_colors_t *colors, xvg_color_t color)
{
    uint32_t rgba = xvg_color_to_rgba32(&color);
    for (size_t i = 0; i < colors->num; i++) {
        if (colors->ptr[i] == rgba)
            return true;
    }
    return false;
}

static int colors_add(graph_colors_t *colors, xvg_color_t color)
{
    if (colors->num == colors->max) {
        size_t max = colors->max == 0 ? 32 : 2 * colors->max;
        uint32_t *tmp = realloc(colors->ptr, sizeof(*tmp) * max);
        if (tmp == NULL)
            return -1;
        colors->ptr = tmp;
        colors->max = max;
    }
    colors->ptr[colors->num++] = xvg_color_to_rgba32(&color);
    return 0;
}

/* The first color of the palette from n that is not used */
static int colors_take(graph_colors_t *colors, const graph_palette_t *palette, size_t n,
                       xvg_color_t *color)
{
    *color = graph_palette_color(palette, n, palette->num);
    for (size_t round = 0; round < GRAPH_PALETTE_ROUNDS; round++) {
        for (size_t i = 0; i < palette->num; i++) {
            size_t idx = round * palette->num + (n + i) % palette->num;
            xvg_color_t next = graph_palette_color(palette, idx, palette->num);
            if (!colors_has(colors, next)) {
                *color = next;
                return colors_add(colors, next);
            }
        }
    }
    return 0; /* all of them are used: it is repeated */
}

static int colors_reserve(graph_colors_t *colors, const graph_pairs_t *pairs,
                          const graph_palette_t *palette)
{
    for (size_t i = 0; i < pairs->num; i++) {
        if (colors_add(colors, get_color(pairs->ptr[i].value, palette)) != 0)
            return -1;
    }
    return 0;
}

static uint32_t hash_string(const char *str)
{
    uint32_t hash = 2166136261u;
    for (; *str != '\0'; str++)
        hash = (hash ^ (unsigned char)*str) * 16777619u;
    return hash ^ (hash >> 15);
}

static int serie_legend_cmp(const void *a, const void *b)
{
    const graph_serie_t *sa = *(graph_serie_t *const *)a;
    const graph_serie_t *sb = *(graph_serie_t *const *)b;
    int cmp = strcmp(sa->legend, sb->legend);
    if (cmp != 0)
        return cmp;
    return sa < sb ? -1 : sa > sb;
}

/* The colors of a scale are divided between the series that use it */
static void scale_set_colors(const graph_def_t *def, graph_series_t *series,
                             const graph_palette_t *palette)
{
    size_t total = 0;
    for (int round = 0; round < 2; round++) {
        size_t n = 0;
        for (size_t i = 0; i < series->num; i++) {
            graph_serie_t *serie = &series->ptr[i];
            if (serie->has_color || (elem_palette(def, &def->elems[serie->elem]) != palette))
                continue;
            if (round == 0) {
                total++;
            } else {
                serie->color = graph_palette_color(palette, n++, total);
                serie->has_color = true;
            }
        }
    }
}

static int list_set_colors(const graph_def_t *def, graph_series_t *series, graph_colors_t *used)
{
    /* The colors set by hand are not used for others, also the ones of series that now
     * have no data. */
    if (colors_reserve(used, &def->colors, &def->palette) != 0)
        return -1;
    for (size_t i = 0; i < def->elems_num; i++) {
        const graph_elem_t *elem = &def->elems[i];
        const graph_palette_t *palette = elem_palette(def, elem);
        /* a number of the map of the graph is a color of the palette of the element of
         * the series that has it */
        if ((palette != &def->palette) && (colors_reserve(used, &def->colors, palette) != 0))
            return -1;
        if (colors_reserve(used, &elem->colors, palette) != 0)
            return -1;
        if ((elem->color != NULL) && (colors_add(used, get_color(elem->color, palette)) != 0))
            return -1;
        if ((elem->border_color != NULL) &&
            (colors_add(used, get_color(elem->border_color, palette)) != 0))
            return -1;
    }

    /* The elements with a fixed legend, or with a single series. One without data also
     * takes its color. */
    size_t n = 0;
    for (size_t i = 0; i < def->elems_num; i++) {
        const graph_elem_t *elem = &def->elems[i];
        const graph_palette_t *palette = elem_palette(def, elem);
        while ((n < series->num) && (series->ptr[n].elem < i))
            n++;
        size_t end = n;
        while ((end < series->num) && (series->ptr[end].elem == i))
            end++;

        bool fixed = elem->legend != NULL ? legend_next_label(elem->legend) == NULL
                                          : (end - n) <= 1;
        if (!graph_elem_has_query(elem) || (elem->color != NULL) || palette->scale || !fixed)
            continue;

        xvg_color_t color;
        if ((n == end) && (colors_take(used, palette, 0, &color) != 0))
            return -1;
        for (; n < end; n++) {
            graph_serie_t *serie = &series->ptr[n];
            if (serie->has_color)
                continue;
            if (colors_take(used, palette, 0, &serie->color) != 0)
                return -1;
            serie->has_color = true;
        }
    }

    /* The others, in an order that does not depend on the one of the series */
    graph_serie_t **sorted = calloc(series->num + 1, sizeof(*sorted));
    if (sorted == NULL)
        return -1;
    size_t sorted_num = 0;
    for (size_t i = 0; i < series->num; i++) {
        if (!series->ptr[i].has_color)
            sorted[sorted_num++] = &series->ptr[i];
    }
    qsort(sorted, sorted_num, sizeof(*sorted), serie_legend_cmp);

    int status = 0;
    for (size_t i = 0; (status == 0) && (i < sorted_num); i++) {
        const graph_palette_t *palette = elem_palette(def, &def->elems[sorted[i]->elem]);
        status = colors_take(used, palette, hash_string(sorted[i]->legend) % palette->num,
                             &sorted[i]->color);
        sorted[i]->has_color = true;
    }
    free(sorted);
    return status;
}

static int serie_state_cmp(const void *a, const void *b)
{
    const graph_serie_t *sa = *(graph_serie_t *const *)a;
    const graph_serie_t *sb = *(graph_serie_t *const *)b;
    int cmp = strcmp(sa->state, sb->state);
    if (cmp != 0)
        return cmp;
    return sa < sb ? -1 : sa > sb;
}

/* The color of the state with that name, in all the rows. The ones of state.order take
 * the colors of the palette in that order, also if they have no series, and the others
 * one that depends on their name: it is the same when the other states change. */
static int states_set_colors(const graph_def_t *def, graph_series_t *series)
{
    const graph_palette_t *palette = &def->palette;
    const graph_strings_t *order = &def->state.order;
    graph_serie_t **sorted = calloc(series->num + 1, sizeof(*sorted));
    xvg_color_t *order_colors = calloc(order->num + 1, sizeof(*order_colors));
    graph_colors_t used = {0};
    int status = (sorted == NULL) || (order_colors == NULL) ? -1 : 0;

    if (status == 0)
        status = colors_reserve(&used, &def->colors, palette);

    size_t num = 0;
    for (size_t i = 0; (status == 0) && (i < series->num); i++) {
        if (series->ptr[i].state != NULL)
            sorted[num++] = &series->ptr[i];
    }
    if (num > 0)
        qsort(sorted, num, sizeof(*sorted), serie_state_cmp);

    /* a scale is divided between all the states */
    size_t total = order->num;
    for (size_t i = 0; i < num; i++) {
        if (((i == 0) || (strcmp(sorted[i - 1]->state, sorted[i]->state) != 0)) &&
            (graph_strings_index(order, sorted[i]->state) == order->num))
            total++;
    }

    for (size_t i = 0; (status == 0) && (i < order->num); i++) {
        const char *color = graph_pairs_get(&def->colors, order->ptr[i]);
        if (color != NULL)
            order_colors[i] = get_color(color, palette);
        else if (palette->scale)
            order_colors[i] = graph_palette_color(palette, i, total);
        else
            status = colors_take(&used, palette, 0, &order_colors[i]);
    }

    size_t others = order->num;
    for (size_t i = 0; (status == 0) && (i < num); i++) {
        graph_serie_t *serie = sorted[i];
        size_t n = graph_strings_index(order, serie->state);
        const char *color = graph_pairs_get(&def->colors, serie->state);
        if ((i > 0) && (strcmp(sorted[i - 1]->state, serie->state) == 0))
            serie->color = sorted[i - 1]->color;
        else if (n < order->num)
            serie->color = order_colors[n];
        else if (palette->scale)
            serie->color = color != NULL ? get_color(color, palette)
                                         : graph_palette_color(palette, others++, total);
        else if (color != NULL)
            serie->color = get_color(color, palette);
        else
            status = colors_take(&used, palette, hash_string(serie->state) % palette->num,
                                 &serie->color);
        serie->has_color = true;
    }

    free(used.ptr);
    free(order_colors);
    free(sorted);
    return status;
}

static int series_set_colors(const graph_def_t *def, graph_series_t *series)
{
    if (def->type == GRAPH_TYPE_STATE_TIMELINE)
        return states_set_colors(def, series);

    if (def->palette.scale)
        scale_set_colors(def, series, &def->palette);
    for (size_t i = 0; i < def->elems_num; i++) {
        if (def->elems[i].palette.scale)
            scale_set_colors(def, series, &def->elems[i].palette);
    }

    graph_colors_t used = {0};
    int status = list_set_colors(def, series, &used);
    free(used.ptr);
    return status;
}

/* The width that was set. In full size mode it is the one of the image: xsize is the
 * graph area once it is placed, and the step is the same before and after it. */
static long graph_width(const graph_image_t *im)
{
    if ((im->extra_flags & GRAPH_FULL_SIZE_MODE) && (im->full_xsize != 0) &&
        (im->xsize == im->full_xmain))
        return im->full_xsize;
    return im->xsize;
}

typedef struct {
    graph_ms_t start;
    graph_ms_t end;
    graph_ms_t step;
} graph_time_t;

/* The remainder of the division that is not negative, also before 1970 */
static graph_ms_t floor_mod(graph_ms_t value, graph_ms_t divisor)
{
    graph_ms_t mod = value % divisor;
    return mod < 0 ? mod + divisor : mod;
}

/* Milliseconds that the clock of the graph is ahead of UTC at that time: 3600000 in
 * CET */
static graph_ms_t utc_offset(graph_ms_t time, bool utc)
{
    graph_ms_t whole = time / GRAPH_MS_PER_S;
    time_t seconds = (time_t)((time % GRAPH_MS_PER_S) < 0 ? whole - 1 : whole);
    struct tm tm;
    if (utc || (graph_break_time(&seconds, &tm, false) == NULL))
        return 0;
    /* the local date taken as one of UTC; timegm and tm_gmtoff are not in POSIX */
    time_t as_utc = graph_make_time(&tm, true);
    return (graph_ms_t)(as_utc - seconds) * GRAPH_MS_PER_S;
}

/* A step as it is written: 10s, or 250ms if it is not of whole seconds */
static void step_text(graph_ms_t step, char *text, size_t size)
{
    if ((step % GRAPH_MS_PER_S) == 0)
        snprintf(text, size, "%llds", (long long)(step / GRAPH_MS_PER_S));
    else
        snprintf(text, size, "%lldms", (long long)step);
}

/* The step of a definition as it is written, a duration or a number of seconds, in
 * milliseconds */
int graph_step_parse(const char *str, graph_ms_t *step, char *errbuf)
{
    int64_t ms = 0;
    char *last = NULL;
    *step = 0;
    if (mql_parse_duration(str, &ms) == 0) {
        *step = ms;
    } else {
        /* seconds, only with digits: strtoll also takes spaces and a sign */
        errno = 0;
        long long seconds = strtoll(str, &last, 10);
        if ((last != str) && (*last == '\0') && (errno == 0) &&
            (str[strspn(str, "0123456789")] == '\0') &&
            (seconds <= INT64_MAX / GRAPH_MS_PER_S))
            *step = seconds * GRAPH_MS_PER_S;
    }
    if (*step <= 0) {
        /* a number that is not zero with a unit that is one: it is out of range */
        size_t digits = strspn(str, "0123456789");
        char unit[16] = "1";
        int64_t one = 0;
        bool big = (digits > 0) && (strspn(str, "0") < digits) &&
                   ((str[digits] == '\0') ||
                    ((strlen(str + digits) < sizeof(unit) - 1) &&
                     (strcpy(unit + 1, str + digits) != NULL) &&
                     (mql_parse_duration(unit, &one) == 0)));
        snprintf(errbuf, GRAPH_ERROR_SIZE, big ? "invalid step '%.200s': it is too big"
                 : "invalid step '%.200s': it has to be at least a millisecond", str);
        return -1;
    }
    return 0;
}

/* The time range of the image, aligned to the step. It does not change the image:
 * graph_resolve sets it only if it does not fail. */
static int graph_get_time(const graph_def_t *def, graph_time_t *tm, char *errbuf)
{
    const graph_image_t *im = &def->im;
    long width = graph_width(im);
    graph_ms_t start = 0;
    graph_ms_t end = 0;

    if (graph_parse_start_end(def->start, def->end, (im->extra_flags & GRAPH_FORCE_UTC_TIME) != 0,
                              &start, &end, errbuf, GRAPH_ERROR_SIZE) != 0)
        return -1;

    graph_ms_t range = end - start;
    /* milliseconds of a pixel: a step that is set is not smaller */
    graph_ms_t pixel = (range + width - 1) / width;
    graph_ms_t step = 0;
    if (def->step != NULL) {
        if (graph_step_parse(def->step, &step, errbuf) != 0)
            return -1;
        /* As in rrdtool, a step smaller than a pixel is not used: several values in a
         * pixel are not seen. It is the first multiple of the step that is not smaller,
         * and the query joins the samples of each one with its consolidation. */
        if (step < pixel)
            step = (pixel / step + (pixel % step != 0)) * step;
        /* A step that is longer than the range has no value in it. Aligned to the step,
         * the graph was of the step and not of the range that was asked: with a step of
         * a million years it took forever to draw its grid. */
        if (step > range) {
            char text[32];
            step_text(step, text, sizeof(text));
            snprintf(errbuf, GRAPH_ERROR_SIZE, "the step of %s is too big for the graph", text);
            return -1;
        }
    } else {
        /* a value for every pixel, or for every column of a heatmap, but not less than
         * the usual interval of the samples: without a step that is set it is not of
         * milliseconds */
        long values = width;
        if (def->type == GRAPH_TYPE_HEATMAP)
            values = width >= 2 * GRAPH_HEATMAP_CELL ? width / GRAPH_HEATMAP_CELL : 1;
        else if (def->type == GRAPH_TYPE_STATE_TIMELINE)
            values = width >= 2 * GRAPH_STATE_CELL ? width / GRAPH_STATE_CELL : 1;
        step = (range + values - 1) / values;
        /* A range that has not two of these steps had none, and it was an error of a
         * step that was not set: it has steps of a second, or of milliseconds if it
         * has not two seconds. */
        if (range >= 2 * GRAPH_STEP_MIN) {
            if (step < GRAPH_STEP_MIN)
                step = GRAPH_STEP_MIN;
        } else if ((range >= 2 * GRAPH_MS_PER_S) && (step < GRAPH_MS_PER_S)) {
            step = GRAPH_MS_PER_S;
        }
        /* in whole seconds, as the ones of the samples */
        if (range >= 2 * GRAPH_MS_PER_S)
            step = (step + GRAPH_MS_PER_S - 1) / GRAPH_MS_PER_S * GRAPH_MS_PER_S;
        if (step < 1)
            step = 1;
    }

    /* The steps start at the times that are multiples of the step in the clock of the
     * graph: the days at midnight of the local time, not of UTC. The offset is the one
     * of the start, for all the range: the steps have the same length. */
    bool utc = (im->extra_flags & GRAPH_FORCE_UTC_TIME) != 0;
    graph_ms_t offset = utc_offset(start, utc);
    start -= floor_mod(start + offset, step);
    end -= floor_mod(end + offset, step);
    if (start >= end) {
        char text[32];
        step_text(step, text, sizeof(text));
        snprintf(errbuf, GRAPH_ERROR_SIZE, "the step of %s is too big for the graph", text);
        return -1;
    }
    if (graph_time_grid_check(im, start, end, graph_width(im), errbuf) != 0)
        return -1;

    *tm = (graph_time_t){.start = start, .end = end, .step = step};
    return 0;
}

static int graph_resolve_c(graph_def_t *def, const graph_source_t *source, graph_series_t *series,
                  char *errbuf)
{
    graph_time_t tm = {0};
    if (graph_get_time(def, &tm, errbuf) != 0)
        return -1;

    size_t num = (size_t)(tm.end - tm.start) / tm.step;

    graph_results_t results = {.values = calloc(def->elems_num + 1, sizeof(mql_value_t *))};
    if (results.values == NULL) {
        graph_error(errbuf, "out of memory");
        return -1;
    }

    for (size_t i = 0; i < def->elems_num; i++) {
        const graph_elem_t *elem = &def->elems[i];
        if (!graph_elem_has_query(elem))
            continue;

        /* The value of a step is the one of the time before it: the first one that
         * is drawn is a step after the start. */
        graph_query_t query = {
            .query = elem->value,
            .consolidation = elem->consolidation != NULL ? elem->consolidation
                                                                 : def->consolidation,
            .start = tm.start + tm.step,
            .end = tm.end,
            .step = tm.step,
        };

        errbuf[0] = '\0';
        mql_value_t *value = source->query(source->data, &query, errbuf);
        results.values[i] = value;
        /* A number is a series: what can not be drawn is a text or nothing. The source
         * that fails says why, if it knows it. */
        if ((value == NULL) || (value->kind != MQL_VALUE_SERIES)) {
            if (value != NULL)
                graph_error(errbuf, "the query '%.800s' returns %s, not series that can be drawn",
                                    elem->value, value->kind == MQL_VALUE_STRING ? "a text" : "nothing");
            else if (errbuf[0] == '\0')
                graph_error(errbuf, "the query '%.800s' failed", elem->value);
            results_reset(&results, def->elems_num);
            return -1;
        }

        int status = 0;
        for (size_t j = 0; (status == 0) && (j < value->series.num); j++)
            status = (def->type == GRAPH_TYPE_STATE_TIMELINE) && (def->state.values.num > 0)
                     ? gauge_append(series, &results, def, i, value->series.ptr[j], num, errbuf)
                     : series_append(series, &results, def, i, value->series.ptr[j], num, NULL,
                                     NULL);
        if (status != 0) {
            if (status != -2)
                graph_error(errbuf, "out of memory");
            results_reset(&results, def->elems_num);
            return -1;
        }
    }

    int status = series_set_legends(def, series, &results);
    results_reset(&results, def->elems_num);

    if ((status != 0) || (series_set_colors(def, series) != 0)) {
        graph_error(errbuf, "out of memory");
        return -1;
    }

    def->im.start = tm.start;
    def->im.end = tm.end;
    def->im.step = tm.step;
    /* the items of a build before are of other series, and maybe of other times: the
     * image is drawn without data until it is built again */
    graph_items_reset(&def->im);
    graph_heatmap_free(def->im.heatmap);
    def->im.heatmap = NULL;
    graph_states_free(def->im.states);
    def->im.states = NULL;
    /* a source can leave a warning of a query that did not fail */
    errbuf[0] = '\0';
    return 0;
}

int graph_def_resolve(graph_def_t *def, const graph_source_t *source, graph_series_t *series,
                  char *errbuf)
{
    locale_t old = graph_locale_enter();
    /* the series of a resolve before are replaced, and the ones of a resolve that
       fails are not left half made */
    graph_series_reset(series);
    int result = graph_resolve_c(def, source, series, errbuf);
    if (result != 0)
        graph_series_reset(series);
    graph_locale_leave(old);
    return result;
}


static int set_dashes(graph_item_t *item)
{
    item->p_dashes = malloc(sizeof(float) * 2);
    if (item->p_dashes == NULL)
        return -1;
    item->p_dashes[0] = 5;
    item->p_dashes[1] = 3;
    item->ndash = 2;
    item->dash = 1;
    return 0;
}

/* The legend of an element that has a box with its color, for which are the two
 * spaces. With width the text is filled to that width and, if it is the end of
 * the row, the next one starts in other line. */
void graph_set_legend(graph_item_t *item, const char *text, size_t width, bool end_row)
{
    if (text[0] == '\0')
        return;

    /* a text that is longer ends with an ellipsis: a character has 4 bytes at most, and
     * the width is in characters */
    char cut[4 * GRAPH_LEGEND_MAX + 1];
    size_t chars = graph_utf8_cut(cut, sizeof(cut), text, GRAPH_LEGEND_MAX);
    int len = (int)strlen(cut);
    int fill = (width > chars) && (width <= GRAPH_LEGEND_MAX) ? (int)(width - chars) : 0;

    /* a text can end with what libgraph takes as a control code, the \. at the
     * end is another one that does nothing */
    const char *control = "";
    if (end_row)
        control = "\\l";
    else if (((fill == 0) && (len >= 2) && (cut[len - 2] == '\\')) ||
             ((fill == 1) && (len >= 1) && (cut[len - 1] == '\\')))
        control = "\\.";  /* the last two characters, with the space of the fill */

    snprintf(item->legend, sizeof(item->legend), "  %s%*s%s", cut, fill, "", control);
}

static int add_stats(const graph_def_t *def, graph_image_t *im, const graph_elem_t *elem,
                     unsigned int left, long vidx)
{
    static const struct {
        cf_t cf;
        const char *name;
    } stats[] = {
        {GRAPH_CF_MINIMUM, "Min"}, {GRAPH_CF_AVERAGE, "Avg"}, {GRAPH_CF_MAXIMUM, "Max"}, {GRAPH_CF_LAST, "Last"}
    };

    /* Without a format the values have the unit of the axis and are in columns. With
     * one, it is given to printf with the value and the prefix of the unit. */
    const char *format = elem->stats_format != NULL ? elem->stats_format : def->stats_format;
    /* the unit of the axis of the element says it, graph_def_check: the names of the
     * ones without prefixes were here, and a text had them always */
    bool prefix = elem->right ? !im->right_unit.no_prefix : !im->unit_no_prefix;

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(stats); i++) {
        if ((left & (1u << stats[i].cf)) == 0)
            continue;
        left &= ~(1u << stats[i].cf);

        graph_item_t *item = graph_item_add(im, GF_GPRINT);
        if (item == NULL)
            return -1;
        item->vidx = vidx;
        item->cf = stats[i].cf;
        if (format != NULL) {
            snprintf(item->format, sizeof(item->format), "%s %s%s", stats[i].name, format,
                                                         left == 0 ? "\\l" : "");
        } else {
            sstrncpy(item->format, stats[i].name, sizeof(item->format));
            item->stat_auto = 1;
            item->stat_prefix = prefix;
            item->stat_end = left == 0;
        }
    }

    return 0;
}

static unsigned int elem_stats(const graph_def_t *def, const graph_elem_t *elem)
{
    if ((elem->type != GRAPH_ELEM_LINE) && (elem->type != GRAPH_ELEM_AREA))
        return 0;
    return elem->has_stats ? elem->stats : def->stats;
}

/* How the values of the steps of a pixel are joined: as the samples of a step */
cf_t graph_elem_cf(const graph_def_t *def, const graph_elem_t *elem)
{
    const char *name = elem->consolidation != NULL ? elem->consolidation : def->consolidation;
    if (name == NULL)
        return GRAPH_CF_AVERAGE;
    if (strcasecmp(name, "min") == 0)
        return GRAPH_CF_MINIMUM;
    if (strcasecmp(name, "max") == 0)
        return GRAPH_CF_MAXIMUM;
    if (strcasecmp(name, "last") == 0)
        return GRAPH_CF_LAST;
    return GRAPH_CF_AVERAGE;
}

/* over is the element of the image below this one in the stack, -1 if there is none. It
 * is changed to the one added. */
static int add_serie(const graph_def_t *def, graph_image_t *im, const graph_elem_t *elem,
                     graph_serie_t *serie, long *over, size_t width, bool rows)
{
    unsigned int stats = elem_stats(def, elem);
    bool is_area = elem->type == GRAPH_ELEM_AREA;
    bool end_row = rows && (stats == 0);
    double line_width = !isnan(elem->line_width) ? elem->line_width : (is_area ? 1.0 : 1.5);
    bool outline = is_area && (line_width > 0);

    graph_item_t *item = graph_item_add(im, is_area ? GF_AREA :
                                       elem->type == GRAPH_ELEM_TICK ? GF_TICK : GF_LINE);
    if (item == NULL)
        return -1;
    long idx = im->items_num - 1;

    double *outline_data = NULL;
    if (outline) {
        outline_data = malloc(sizeof(double) * serie->num);
        if (outline_data == NULL)
            return -1;
        for (size_t i = 0; i < serie->num; i++)
            outline_data[i] = isnan(serie->data[i]) ? NAN : 0.0;
    }

    /* It is of the series until the whole image is built (give_data): if the build
     * fails, the series keep it and the item does not free it */
    item->data = serie->data;
    item->data_first = 0;
    /* a tick has no values of an axis */
    item->right = elem->right && (elem->type != GRAPH_ELEM_TICK);
    item->cf = graph_elem_cf(def, elem);
    item->step = im->step;
    item->start = im->start;
    item->end = im->start + (graph_ms_t)serie->num * im->step;
    if (*over >= 0) {
        item->stack = true;
        item->stack_over = *over;
    }
    *over = idx;
    item->linewidth = line_width;
    item->col = serie->color;
    if (elem->type == GRAPH_ELEM_TICK)
        item->yrule = GRAPH_TICK_HEIGHT;
    if (!isnan(elem->opacity))
        item->col.a = (float)elem->opacity;
    else if (is_area)
        item->col.a *= (float)(elem->stack != NULL ? GRAPH_STACK_OPACITY : GRAPH_AREA_OPACITY);

    if (outline) {
        /* The line over the area is a line of zeros stacked on it. It has the
         * legend, with the color without the opacity of the area. */
        graph_item_t *line = graph_item_add(im, GF_LINE);
        if (line == NULL) {
            free(outline_data);
            return -1;
        }
        line->data = outline_data;
        line->data_first = 1;
        line->cf = GRAPH_CF_MAXIMUM;    /* a zero where the area has some value */
        line->step = im->step;
        line->start = im->start;
        line->end = im->start + (graph_ms_t)serie->num * im->step;
        line->stack = true;
        line->stack_over = idx;
        /* it is over the area, with its values */
        line->right = im->items[idx].right;
        line->linewidth = line_width;
        line->col = elem->border_color != NULL ?
                    get_color(elem->border_color, elem_palette(def, elem)) : serie->color;
        item = line;
    }

    if (elem->dashed && (item->gf == GF_LINE) && (set_dashes(item) != 0))
        return -1;

    /* the stats need a row, also if the series has no name */
    graph_set_legend(item, (stats != 0) && (serie->legend[0] == '\0') ? " " : serie->legend,
                     rows ? width : 0, end_row);

    return add_stats(def, im, elem, stats, idx);
}

static int add_rule(graph_image_t *im, const graph_elem_t *elem, size_t width, bool rows,
                    const graph_palette_t *palette, char *errbuf)
{
    gf_t gf = elem->type == GRAPH_ELEM_HRULE ? GF_HRULE :
              elem->type == GRAPH_ELEM_VRULE ? GF_VRULE : GF_BAND;
    graph_item_t *item = graph_item_add(im, gf);
    if (item == NULL)
        return -1;

    /* the values were checked when the element was added */
    if (gf == GF_HRULE) {
        item->yrule = strtod(elem->value, NULL);
    } else if (gf == GF_BAND) {
        graph_band_parse(elem->value, &item->yrule, &item->yrule_high);
    } else if (graph_parse_time(elem->value, im->start, im->end,
                                (im->extra_flags & GRAPH_FORCE_UTC_TIME) != 0, &item->xrule,
                                errbuf, GRAPH_ERROR_SIZE) != 0) {
        return -1;
    }
    /* the ones of the right axis are where they are in the left one when its factor
     * is known: graph_data_proc */
    if (elem->right && (gf != GF_VRULE)) {
        item->right = 1;
        item->right_yrule = item->yrule;
        item->right_yrule_high = item->yrule_high;
    }

    item->col = get_color(elem->color != NULL ? elem->color : GRAPH_RULE_COLOR, palette);
    if (!isnan(elem->opacity))
        item->col.a = (float)elem->opacity;
    else if (gf == GF_BAND)
        item->col.a *= (float)GRAPH_BAND_OPACITY;

    if (elem->dashed && (set_dashes(item) != 0))
        return -1;

    if (elem->legend != NULL)
        graph_set_legend(item, elem->legend, rows ? width : 0, rows);

    return 0;
}

typedef struct {
    const char *name;
    long over;  /* last element of the image of the stack */
} graph_stack_t;

/* The series of graph_resolve, of this definition and with these times: build_test
 * can give others, or these after the definition is changed */
static int check_series(const graph_def_t *def, const graph_series_t *series, char *errbuf)
{
    const graph_image_t *im = &def->im;
    size_t num = (size_t)(im->end - im->start) / im->step;

    for (size_t i = 0; i < series->num; i++) {
        const graph_serie_t *serie = &series->ptr[i];
        if ((serie->elem >= def->elems_num) || !graph_elem_has_query(&def->elems[serie->elem]) ||
            ((i > 0) && (serie->elem < series->ptr[i - 1].elem))) {
            graph_error(errbuf, "the series are not the ones of the elements of the graph");
            return -1;
        }
        if (serie->data == NULL) {
            graph_error(errbuf, "the series have no data: they were used to build the graph before");
            return -1;
        }
        if ((serie->num != num) || (serie->legend == NULL)) {
            graph_error(errbuf, "the series are not the ones of the times of the graph: "
                                "they have to be resolved again");
            return -1;
        }
    }
    return 0;
}

/* The image is built: the data of the series is of its items now */
static void give_data(graph_image_t *im, graph_series_t *series)
{
    for (long i = 0; i < im->items_num; i++) {
        graph_item_t *item = &im->items[i];
        if ((item->data != NULL) && !item->data_first)
            item->data_first = 1;
    }
    for (size_t i = 0; i < series->num; i++)
        series->ptr[i].data = NULL;
}

/* A build that fails leaves an image without items, that is drawn without data, and
 * the series as they were */
static int build_failed(graph_image_t *im)
{
    graph_items_reset(im);
    graph_heatmap_free(im->heatmap);
    im->heatmap = NULL;
    graph_states_free(im->states);
    im->states = NULL;
    return -1;
}
static int graph_build_c(graph_def_t *def, graph_series_t *series, char *errbuf)
{
    graph_image_t *im = &def->im;
    size_t width = 0;
    bool rows = false;

    /* the times and the step are the ones of graph_resolve */
    if ((im->step <= 0) || !(im->end > im->start)) {
        graph_error(errbuf, "the series were not resolved: there are no times nor step");
        return build_failed(im);
    }

    /* the image can be built again, with the series resolved again; on error the items
     * of the build before are not left, that are not of these series */
    if (check_series(def, series, errbuf) != 0)
        return build_failed(im);
    graph_items_reset(im);
    /* the limits of the last drawing are not the ones that were set */
    graph_limits_restore(im);

    if (def->type == GRAPH_TYPE_HEATMAP)
        return graph_build_heatmap(def, series, errbuf) == 0 ? 0 : build_failed(im);
    if (def->type == GRAPH_TYPE_STATE_TIMELINE)
        return graph_build_states(def, series, errbuf) == 0 ? 0 : build_failed(im);

    graph_error(errbuf, "out of memory");

    /* With stats the legend is a table, with a series in every row */
    for (size_t i = 0; i < series->num; i++) {
        size_t len = graph_utf8_chars(series->ptr[i].legend);
        if (len > GRAPH_LEGEND_MAX)
            len = GRAPH_LEGEND_MAX;
        if (len > width)
            width = len;
        if (elem_stats(def, &def->elems[series->ptr[i].elem]) != 0)
            rows = true;
    }

    graph_item_t *align = graph_item_add(im, GF_TEXTALIGN);
    if (align == NULL)
        return build_failed(im);
    align->txtalign = GRAPH_TXA_LEFT;

    graph_stack_t *stacks = calloc(def->elems_num + 1, sizeof(*stacks));
    if (stacks == NULL)
        return build_failed(im);
    size_t stacks_num = 0;

    int status = 0;
    size_t n = 0;
    for (size_t i = 0; (status == 0) && (i < def->elems_num); i++) {
        const graph_elem_t *elem = &def->elems[i];

        if (elem->type == GRAPH_ELEM_COMMENT) {
            graph_item_t *item = graph_item_add(im, GF_COMMENT);
            if (item == NULL)
                status = -1;
            else {
                /* one that is longer ends with an ellipsis */
                char text[4 * GRAPH_LEGEND_MAX + 1];
                graph_utf8_cut(text, sizeof(text), elem->value, GRAPH_LEGEND_MAX);
                snprintf(item->legend, sizeof(item->legend), "%s\\l", text);
            }
            continue;
        }

        if (!graph_elem_has_query(elem)) {
            status = add_rule(im, elem, width, rows, &def->palette, errbuf);
            continue;
        }

        graph_stack_t *stack = NULL;
        if (elem->stack != NULL) {
            size_t s = 0;
            while ((s < stacks_num) && (strcmp(stacks[s].name, elem->stack) != 0))
                s++;
            if (s == stacks_num)
                stacks[stacks_num++] = (graph_stack_t){.name = elem->stack, .over = -1};
            stack = &stacks[s];
        }

        for (; (status == 0) && (n < series->num) && (series->ptr[n].elem == i); n++) {
            long none = -1;
            status = add_serie(def, im, elem, &series->ptr[n],
                                       stack != NULL ? &stack->over : &none, width, rows);
        }
    }

    free(stacks);
    if (status != 0)
        return build_failed(im);
    give_data(im, series);
    errbuf[0] = '\0';
    return 0;
}


int graph_def_build(graph_def_t *def, graph_series_t *series, char *errbuf)
{
    locale_t old = graph_locale_enter();
    int result = graph_build_c(def, series, errbuf);
    graph_locale_leave(old);
    return result;
}
/* The characters that the labels of an axis of values have place for, at most */
#define GRAPH_AXIS_LABELS_MAX 48

/* Place the parts of the image again, with what is known after graph_prepare. In full
 * size mode the graph area can have another width, or another height if the legend has
 * other rows: the limits and the grid are of its size, and they are made again. */
static int place_again(graph_image_t *im, xvg_font_face_cache_t *font_face_cache, char *errbuf)
{
    long xsize = im->xsize;
    long ysize = im->ysize;
    if (graph_size_location_c(im, font_face_cache, 1, errbuf) != 0)
        return -1;
    if ((im->xsize == xsize) && (im->ysize == ysize))
        return 0;
    return graph_prepare_c(im, errbuf);
}

static xvg_surface_t *graph_draw_c(graph_def_t *def, xvg_font_face_cache_t *font_face_cache, bool svg,
                                   char *errbuf)
{
    graph_image_t *im = &def->im;

    if (graph_fonts_load(im, font_face_cache) != 0) {
        graph_error(errbuf, "out of memory to load the fonts");
        return NULL;
    }

    /* the place of the labels of the options, and the limits that were set: a drawing
     * before does not change them */
    im->labels_needed = 0;
    graph_limits_restore(im);
    int placed = graph_axis_labels_length(im);
    if ((graph_size_location_c(im, font_face_cache, 1, errbuf) != 0) ||
        (graph_prepare_c(im, errbuf) != 0))
        return NULL;

    /* The legends of the hrules out of the graph are not drawn, and the limits of the
     * axis are known now: if the legend was placed with others, it is placed again. In
     * full size mode the graph can be wider without the one of a rule, and have a peak
     * that was not in the limits, with the rule in them: the rule has its legend then,
     * also if with it the graph is narrow and the rule is out again. */
    for (int tries = 0; (tries < 2) && graph_leg_rules_changed(im); tries++) {
        if (place_again(im, font_face_cache, errbuf) != 0)
            return NULL;
    }

    /* The labels of the left axis are known now. If they are wider than their place,
     * that is of a number of characters, the image is placed again with more: only
     * for this drawing, and not if the width was set by hand. The alternative grid
     * also sets, with the limits, the width of its labels. */
    if (!graph_axis_left_space(im) && !(im->extra_flags & GRAPH_ONLY_GRAPH)) {
        int needed = graph_left_labels_length(im, font_face_cache);
        if (needed < im->grid_unitslength)
            needed = im->grid_unitslength;
        /* a label of hundreds of characters, as the ones of a format with a long text or
         * of a value that is not a date, was the width of the image: it is cut */
        if (needed > GRAPH_AXIS_LABELS_MAX)
            needed = GRAPH_AXIS_LABELS_MAX;
        if (needed > placed) {
            im->labels_needed = needed;
            if (place_again(im, font_face_cache, errbuf) != 0)
                return NULL;
        }
    }

    double zoomed_width = ceil((double)im->ximg * im->zoom);
    double zoomed_height = ceil((double)im->yimg * im->zoom);
    if (!(zoomed_width >= 1) || !(zoomed_height >= 1) ||
        (zoomed_width > GRAPH_IMAGE_SIDE_MAX) || (zoomed_height > GRAPH_IMAGE_SIDE_MAX) ||
        (!svg && (zoomed_width * zoomed_height > (double)GRAPH_IMAGE_PIXELS_MAX))) {
        graph_error(errbuf, "the image of %.0fx%.0f pixels is too big", zoomed_width, zoomed_height);
        return NULL;
    }
    int width = (int)zoomed_width;
    int height = (int)zoomed_height;
    xvg_surface_t *surface = svg ? xvg_surface_svg_create(width, height)
                                          : xvg_surface_image_create(width, height);
    if (surface == NULL) {
        graph_error(errbuf, "out of memory for an image of %dx%d pixels", width, height);
        return NULL;
    }

    xvg_canvas_t *canvas = xvg_canvas_create(surface);
    bool success = false;
    if (canvas != NULL) {
        xvg_canvas_set_font_face_cache(canvas, font_face_cache);
        xvg_canvas_scale(canvas, (float)im->zoom, (float)im->zoom);
        success = graph_paint_c(im, canvas) == 0;
    }
    xvg_canvas_destroy(canvas);

    if (!success) {
        /* the only thing that the drawing needs is memory */
        graph_error(errbuf, "out of memory to draw the graph");
        xvg_surface_destroy(surface);
        return NULL;
    }
    errbuf[0] = '\0';
    return surface;
}


xvg_surface_t *graph_def_draw(graph_def_t *def, xvg_font_face_cache_t *font_face_cache, bool svg,
                          char *errbuf)
{
    locale_t old = graph_locale_enter();
    xvg_surface_t *result = graph_draw_c(def, font_face_cache, svg, errbuf);
    graph_locale_leave(old);
    return result;
}

/*
 * The graphs of the requests
 */

/* What the request changes of the definition, as the options of graph_def_set */
static int view_apply(graph_def_t *def, const graph_view_t *view, char *errbuf)
{
    char number[64];
    const struct { const char *name; const char *value; } texts[] = {
        {"start", view->start}, {"end", view->end}, {"step", view->step},
        {"title", view->title},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(texts); i++) {
        if ((texts[i].value != NULL) && (graph_def_set(def, texts[i].name, texts[i].value,
                                                       errbuf) != 0))
            return -1;
    }
    const struct { const char *name; long value; } sizes[] = {
        {"width", view->width}, {"height", view->height},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(sizes); i++) {
        if (sizes[i].value == 0)
            continue;
        snprintf(number, sizeof(number), "%ld", sizes[i].value);
        if (graph_def_set(def, sizes[i].name, number, errbuf) != 0)
            return -1;
    }
    if (view->zoom != 0) {
        /* with a point, as graph_def_set reads it, also if the locale has a comma */
        locale_t old = graph_locale_enter();
        snprintf(number, sizeof(number), "%.17g", view->zoom);
        graph_locale_leave(old);
        if (graph_def_set(def, "zoom", number, errbuf) != 0)
            return -1;
    }
    if ((view->utc >= 0) &&
        (graph_def_set(def, "utc", view->utc ? "true" : "false", errbuf) != 0))
        return -1;
    return 0;
}

/* The graph of a definition that has the values of the template */
/* The definition is taken: it is left with zeros, or as graph_def_init leaves it with
 * init, as graph_new_def says */
static graph_t *graph_make(graph_def_t *def, const graph_view_t *view, bool init, char *errbuf)
{
    graph_t *graph = calloc(1, sizeof(*graph));
    if (graph == NULL) {
        graph_error(errbuf, "out of memory");
        graph_def_reset(def);
        if (init)
            graph_def_init(def);
        return NULL;
    }
    /* the definition is of the graph: nothing in it points inside it */
    graph->def = *def;
    *def = (graph_def_t){0};
    if (init)
        graph_def_init(def);
    graph->svg = view->svg;

    if ((view_apply(&graph->def, view, errbuf) != 0) ||
        (graph_def_check(&graph->def, errbuf) != 0)) {
        graph_free(graph);
        return NULL;
    }
    return graph;
}

graph_t *graph_new(const graph_template_t *tpl, const graph_view_t *view, char *errbuf)
{
    /* graph_def_from_template makes it: with zeros there is nothing to free before */
    graph_def_t def = {0};
    if (graph_def_from_template(&def, tpl, &view->params, errbuf) != 0) {
        graph_def_reset(&def);
        return NULL;
    }
    return graph_make(&def, view, false, errbuf);
}

graph_t *graph_new_def(graph_def_t *def, const graph_view_t *view, char *errbuf)
{
    return graph_make(def, view, true, errbuf);
}

void graph_free(graph_t *graph)
{
    if (graph == NULL)
        return;
    graph_series_reset(&graph->series);
    graph_def_reset(&graph->def);
    free(graph);
}

int graph_resolve(graph_t *graph, const graph_source_t *source, char *errbuf)
{
    int status = graph_def_resolve(&graph->def, source, &graph->series, errbuf);
    graph->resolved = status == 0;
    return status;
}

int graph_build(graph_t *graph, char *errbuf)
{
    if (!graph->resolved) {
        graph_error(errbuf, "the graph is not resolved");
        return -1;
    }
    return graph_def_build(&graph->def, &graph->series, errbuf);
}

xvg_surface_t *graph_draw(graph_t *graph, xvg_font_face_cache_t *font_face_cache,
                          char *errbuf)
{
    /* it has no times: the message was the one of an end that is not after the start */
    if (!graph->resolved && (graph->def.im.end <= graph->def.im.start)) {
        graph_error(errbuf, "the graph is not resolved");
        return NULL;
    }
    return graph_def_draw(&graph->def, font_face_cache, graph->svg, errbuf);
}
