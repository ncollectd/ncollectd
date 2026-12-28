// SPDX-License-Identifier: GPL-2.0-only

/* Make the rows of a state timeline with the series of its query */

#include "ncollectd.h"
#include "libutils/common.h"
#include "libgraph/build.h"
#include "libgraph/internal.h"

#include <math.h>

size_t graph_strings_index(const graph_strings_t *strings, const char *str)
{
    size_t n = 0;
    while ((n < strings->num) && (strcmp(strings->ptr[n], str) != 0))
        n++;
    return n;
}

/* A series that has a state, with its place in state.order */
typedef struct {
    const graph_serie_t *serie;
    size_t order;
    int state;      /* index of the state in the legend, -1: it is never active */
    bool active;
} state_serie_t;

/* The states in the order of the legend */
static int state_cmp(const void *a, const void *b)
{
    const state_serie_t *sa = a;
    const state_serie_t *sb = b;
    if (sa->order != sb->order)
        return sa->order < sb->order ? -1 : 1;
    int cmp = strcmp(sa->serie->state, sb->serie->state);
    if (cmp != 0)
        return cmp;
    return (sa->serie > sb->serie) - (sa->serie < sb->serie);
}

/* The rows from the lowest one: the first name is the one at the top. The states of a
 * row are together, in their order. */
static int row_cmp(const void *a, const void *b)
{
    const state_serie_t *sa = a;
    const state_serie_t *sb = b;
    int cmp = strcmp(sb->serie->legend, sa->serie->legend);
    if (cmp != 0)
        return cmp;
    if (sa->serie->group != sb->serie->group)
        return sa->serie->group < sb->serie->group ? -1 : 1;
    if (sa->state != sb->state)
        return sa->state < sb->state ? -1 : 1;
    return (sa->serie > sb->serie) - (sa->serie < sb->serie);
}

static bool same_row(const state_serie_t *a, const state_serie_t *b)
{
    return (a->serie->group == b->serie->group) &&
           (strcmp(a->serie->legend, b->serie->legend) == 0);
}

static bool is_active(double value)
{
    return value > 0;   /* false with NAN */
}

/* The states that are active in some step, with their colors: the others are not in
 * the legend. The series are left sorted by state. */
static int make_states(graph_states_t *states, state_serie_t *ptr, size_t num)
{
    states->states = calloc(num + 1, sizeof(*states->states));
    states->colors = calloc(num + 1, sizeof(*states->colors));
    if ((states->states == NULL) || (states->colors == NULL))
        return -1;

    qsort(ptr, num, sizeof(*ptr), state_cmp);
    for (size_t i = 0; i < num;) {
        const char *name = ptr[i].serie->state;
        size_t end = i;
        bool active = false;
        for (; (end < num) && (strcmp(ptr[end].serie->state, name) == 0); end++)
            active = active || ptr[end].active;
        if (active) {
            size_t n = states->states_num;
            states->states[n] = strdup(name);
            if (states->states[n] == NULL)
                return -1;
            states->colors[n] = ptr[i].serie->color;
            states->states_num++;
            for (size_t j = i; j < end; j++)
                ptr[j].state = (int)n;
        }
        i = end;
    }
    return 0;
}

/* A row for the series that differ only in the state, with the one that is active in
 * every step. Only one is: with other consolidation, as avg, a step can have parts of
 * several, and it is the one of the highest value. */
static int make_rows(const graph_image_t *im, graph_states_t *states, state_serie_t *ptr,
                     size_t num)
{
    qsort(ptr, num, sizeof(*ptr), row_cmp);
    size_t rows = 0;
    for (size_t i = 0; i < num; i++) {
        if ((i == 0) || !same_row(&ptr[i - 1], &ptr[i]))
            rows++;
    }

    size_t cols = states->cols;
    states->labels = calloc(rows + 1, sizeof(*states->labels));
    states->cells = malloc(sizeof(*states->cells) * (rows * cols + 1));
    double *best = malloc(sizeof(*best) * (cols + 1));
    if ((states->labels == NULL) || (states->cells == NULL) || (best == NULL)) {
        free(best);
        return -1;
    }

    size_t width = 1;
    for (size_t i = 0; i < num;) {
        char *label = graph_row_label(im, ptr[i].serie->legend, "");
        if (label == NULL) {
            free(best);
            return -1;
        }
        states->labels[states->rows] = label;
        size_t chars = graph_utf8_chars(label);
        if (chars > width)
            width = chars;
        int *cells = &states->cells[states->rows * cols];
        states->rows++;

        for (size_t col = 0; col < cols; col++) {
            cells[col] = -1;
            best[col] = 0;
        }
        size_t first = i;
        for (; (i < num) && same_row(&ptr[first], &ptr[i]); i++) {
            const graph_serie_t *serie = ptr[i].serie;
            for (size_t col = 0; (col < cols) && (col < serie->num); col++) {
                if (is_active(serie->data[col]) && (serie->data[col] > best[col])) {
                    best[col] = serie->data[col];
                    cells[col] = ptr[i].state;
                }
            }
        }
    }
    states->labels_width = (int)width;
    free(best);
    return 0;
}

static int states_legend(graph_image_t *im, const graph_states_t *states)
{
    graph_item_t *align = graph_item_add(im, GF_TEXTALIGN);
    if (align == NULL)
        return -1;
    align->txtalign = GRAPH_TXA_LEFT;

    for (size_t i = 0; i < states->states_num; i++) {
        graph_item_t *item = graph_item_add(im, GF_STATE);
        if (item == NULL)
            return -1;
        item->col = states->colors[i];
        graph_set_legend(item, states->states[i], 0, false);
    }
    return 0;
}

int graph_build_states(graph_def_t *def, const graph_series_t *series, char *errbuf)
{
    graph_image_t *im = &def->im;

    graph_states_t *states = calloc(1, sizeof(*states));
    state_serie_t *ptr = calloc(series->num + 1, sizeof(*ptr));
    if ((states == NULL) || (ptr == NULL)) {
        free(states);
        free(ptr);
        graph_error(errbuf, "out of memory");
        return -1;
    }
    graph_states_free(im->states);
    im->states = states;    /* freed with the image */
    states->cols = (size_t)(im->end - im->start) / im->step;
    states->height = def->state.height;
    states->show_value = def->state.show_value != 0;
    states->labels_width = 1;

    size_t num = 0;
    bool values = false;
    for (size_t i = 0; i < series->num; i++) {
        const graph_serie_t *serie = &series->ptr[i];
        if (serie->state == NULL)
            continue;   /* it does not have the label */
        bool active = false;
        for (size_t col = 0; col < serie->num; col++) {
            active = active || is_active(serie->data[col]);
            values = values || !isnan(serie->data[col]);
        }
        ptr[num++] = (state_serie_t){.serie = serie, .state = -1, .active = active,
                                     .order = graph_strings_index(&def->state.order, serie->state)};
    }

    if ((num == 0) && (series->num > 0)) {
        free(ptr);
        if (def->state.label != NULL)
            graph_error(errbuf, "the series of the state timeline do not have the label '%.100s'",
                                def->state.label);
        else
            graph_error(errbuf, "the series of the state timeline do not have a label with the name "
                                "of their metric, as the ones of a state set: it needs the label of "
                                "the states, or the names of the values of a gauge");
        return -1;
    }

    /* series without any value are as no series: the graph has no data */
    int status = 0;
    if (values) {
        status = make_states(states, ptr, num);
        if (status == 0)
            status = make_rows(im, states, ptr, num);
        if (status == 0)
            status = states_legend(im, states);
    }
    free(ptr);
    if (status != 0) {
        graph_error(errbuf, "out of memory");
        return -1;
    }

    errbuf[0] = '\0';
    return 0;
}
