/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "libgraph/error.h"
#include "libgraph/graph.h"
#include "libgraph/palette.h"
#include "libmql/value.h"

/* Definition of a graph: what a template (YAML or JSON) and the options of a
 * program describe. Both end in the same functions, graph_def_set and
 * graph_def_elem_set, with the values as strings: the last value set is the
 * one used.
 *
 * The functions return 0, or -1 (or NULL) with a message in errbuf, of
 * GRAPH_ERROR_SIZE bytes. They do not use global state: they can be called from
 * several threads with different definitions. The numbers are read and written with
 * a point, also if the locale of the program has a comma: the functions use the
 * locale C for them in the thread that calls them, and set again the one that it had. */

typedef enum {
    GRAPH_ELEM_LINE,
    GRAPH_ELEM_AREA,
    GRAPH_ELEM_TICK,
    GRAPH_ELEM_BAND,
    GRAPH_ELEM_HRULE,
    GRAPH_ELEM_VRULE,
    GRAPH_ELEM_COMMENT
} graph_elem_type_t;

typedef struct {
    char *key;
    char *value;
} graph_pair_t;

typedef struct {
    size_t num;
    graph_pair_t *ptr;
} graph_pairs_t;

typedef struct {
    size_t num;
    char **ptr;
} graph_strings_t;

/* A query that is needed to make a graph */
typedef struct {
    const char *query;
    const char *consolidation;  /* of the selectors without function */
    graph_ms_t start;           /* time of the first value */
    graph_ms_t end;
    graph_ms_t step;            /* in milliseconds, 1 at least */
} graph_query_t;

/* Where the queries are run: libgraph does not know how to talk to a server.
 * The result is a set of series with a value for every step, from start to end: the ones
 * that a series does not have are steps without value. The value is of libgraph, that
 * frees it with mql_value_free: it is not one that the source keeps. On error it returns
 * NULL, with a message in errbuf, of GRAPH_ERROR_SIZE bytes, or without it. It is called
 * in the thread of graph_resolve. */
typedef struct {
    mql_value_t *(*query)(void *data, const graph_query_t *query, char *errbuf);
    void *data;
} graph_source_t;

/* A parameter of the template. How its values are chosen is not in the template:
 * it is of the program, or of the dashboard that has the graph. */
typedef struct {
    char *name;
    graph_strings_t values;  /* the ones that are used, none: it needs a value */
} graph_param_t;

typedef struct {
    size_t num;
    graph_param_t *ptr;
} graph_params_t;

typedef struct {
    graph_elem_type_t type;
    char *value;            /* query, value of the rule or text */
    char *legend;           /* NULL: made with the labels of the series */
    char *color;            /* NULL: the one of the colors of the graph or the palette */
    char *border_color;     /* of an area, NULL: the color of the series */
    graph_pairs_t colors;   /* legend or LABEL=VALUE -> color */
    graph_palette_t palette; /* empty: the palette of the graph */
    double line_width;      /* NAN: the default of the type */
    double opacity;         /* NAN: the default of the type */
    char *stack;            /* name of the stack, NULL: none */
    bool dashed;
    bool has_stats;
    unsigned int stats;     /* bits: 1 << cf_t */
    char *stats_format;
    char *consolidation;
    bool right;             /* its values are the ones of the right axis */
} graph_elem_t;

typedef enum {
    GRAPH_TYPE_TIMESERIES,
    GRAPH_TYPE_HEATMAP,
    GRAPH_TYPE_STATE_TIMELINE
} graph_type_t;

/* The prefixes of a text after the values, that is not one of the units, or of the
 * values without unit */
typedef enum {
    GRAPH_UNIT_PREFIXES_UNSET = 0,  /* count with a text, si without unit */
    GRAPH_UNIT_PREFIXES_SI,         /* all of them, joined to the text: 1.5 kW, 250 mW */
    GRAPH_UNIT_PREFIXES_COUNT,      /* the ones of more than one, apart from the text:
                                       1.5 k errors, 0.25 errors */
    GRAPH_UNIT_PREFIXES_NONE        /* the number as it is: 1500 rpm */
} graph_unit_prefixes_t;

/* The buckets of a heatmap where the values are counted, without a number of them */
#define GRAPH_HEATMAP_BUCKETS 20

/* A heatmap: the values of a query in cells with a color. The rows are the series,
 * by the value of a label, or buckets where the values of the series are counted. */
typedef struct {
    char *query;
    char *label;            /* label with the name of the row, NULL: the values are counted */
    int cumulative;         /* a row has also what the lower ones have: -1 if the label is le,
                               see graph_heatmap_cumulative */
    long count;             /* number of buckets, if they are not in a label. 0: it was not
                               set, and they are GRAPH_HEATMAP_BUCKETS */
    graph_palette_t palette;
    int reverse;            /* the palette from its last color */
    int color_scale;        /* heatmap_color_scale_t */
    double color_min;       /* value of the first color, NAN: the lowest one */
    double color_max;
    double gap;             /* pixels between the cells */
    int show_zero;          /* draw also the cells that are zero */
} graph_heatmap_def_t;

/* The name of a value of a gauge that is a state, as 0 DOWN and 1 UP */
typedef struct {
    double value;
    char *name;
} graph_state_value_t;

typedef struct {
    size_t num;
    graph_state_value_t *ptr;
} graph_state_values_t;

/* A state timeline: the states of the metrics of type STATE_SET. Each one has a series
 * for every state, that is 1 in the state that is active and 0 in the others, and the
 * state is in a label with the name of the metric. The series that differ only in that
 * label are a row, with the state that is active in every step.
 * With values the series are gauges, where the value is the state: each one is a row. */
typedef struct {
    char *query;
    char *label;            /* label with the state, NULL: the one with the name of the metric */
    graph_state_values_t values;    /* names of the values of a gauge, none: it is a STATE_SET */
    char *legend;           /* name of the rows, NULL: made with the labels of the series */
    graph_strings_t order;  /* states in the order of the legend: the others go after them */
    double height;          /* part of the height of the row that is drawn */
    int show_value;         /* write the name of the state where it fits */
} graph_state_def_t;

typedef struct {
    graph_type_t type;
    graph_heatmap_def_t heatmap;
    graph_state_def_t state;
    char *description;
    char *start;
    char *end;
    char *step;
    char *consolidation;
    bool consolidation_set; /* it is not the default one, that depends on the type */
    char *unit;             /* name of one of the units, or a text */
    bool unit_text;         /* it is a text, that is only written after the values */
    int unit_prefixes;      /* graph_unit_prefixes_t: the prefixes of that text, or of the
                               values without unit. The units have their own ones. */
    char *right_unit;       /* the same of the right axis: the unit of the elements that */
    bool right_unit_text;   /* are in it */
    int right_unit_prefixes;
    long base;              /* 0: the one of the unit */
    graph_palette_t palette;
    graph_pairs_t colors;   /* legend or LABEL=VALUE -> color */
    unsigned int stats;     /* of the elements that do not have them */
    char *stats_format;
    graph_params_t params;
    graph_image_t im;
    char **fonts[TEXT_PROP_MAX];    /* the names of the font of every part, in memory of
                                       their own: the definition can be moved */
    char *x_grid_format;
    unsigned int x_grid_parts;  /* the keys of the grid of time of a template that are
                                   set: they are a grid when the definition is checked */
    size_t elems_num;
    graph_elem_t *elems;
} graph_def_t;

/* Kind of the argument of an option */
typedef enum {
    GRAPH_ARG_FLAG,
    GRAPH_ARG_VALUE
} graph_arg_t;

struct graph_setter;

typedef struct {
    const char *name;   /* NULL: it is only in the templates */
    const char *key;    /* path of the key in the template, NULL: it has none */
    int short_name;     /* 0: it has only the long name */
    graph_arg_t arg;
    const char *help;
    const struct graph_setter *setter;
} graph_option_t;

typedef struct {
    const char *name;
    graph_arg_t arg;
    const char *help;
    unsigned int types; /* elements that have it: bits 1 << graph_elem_type_t */
} graph_elem_option_t;

/* Options of the graph and of its elements. The options end with a NULL help and
 * graph_elem_types, that is in the order of graph_elem_type_t, with a NULL name. */
extern const graph_option_t graph_options[];
extern const graph_elem_option_t graph_elem_types[];
extern const graph_elem_option_t graph_elem_options[];

int graph_def_init(graph_def_t *def);

void graph_def_reset(graph_def_t *def);

/* Set an option of the graph by its name */
int graph_def_set(graph_def_t *def, const char *name, const char *value, char *errbuf);

/* Append an element: type is the name of one of graph_elem_types. The pointer
 * returned is valid until the next element is appended. */
graph_elem_t *graph_def_elem_append(graph_def_t *def, const char *type, const char *value,
                                    char *errbuf);

/* Make the definition a heatmap of a query. label is the label of the series with the
 * name of their rows, or NULL to count the values of the series in buckets. */
int graph_def_set_heatmap(graph_def_t *def, const char *query, const char *label, char *errbuf);

/* Make the definition a state timeline of a query. label is the label of the series with
 * the state, or NULL if it has the name of the metric, as in the ones of STATE_SET. */
int graph_def_set_state_timeline(graph_def_t *def, const char *query, const char *label,
                                 char *errbuf);

/* Add the name of a value of the gauges of a state timeline: several values can have the
 * same name. The states are in the order that they are added, after the ones of
 * state.order. */
int graph_def_add_state_value(graph_def_t *def, const char *value, const char *name,
                              char *errbuf);

/* Set an option of an element */
int graph_def_elem_set(graph_elem_t *elem, const char *name, const char *value, char *errbuf);

/* Set the color of the series with a legend, or with a value of a label if the key is
 * LABEL=VALUE, as the keys of colors: of the graph if elem is NULL, or of that element,
 * that has a query. The color is a name, #rrggbb[aa] or the number of a color of the
 * palette. The one that the key had is replaced. */
int graph_def_set_color(graph_def_t *def, graph_elem_t *elem, const char *key,
                        const char *color, char *errbuf);

/* A key of a map of colors is the legend of a series, or LABEL=VALUE for the series
 * whose label has that value: the value of a label alone is not a key, it could be the
 * one of any label. It returns the value of a key LABEL=VALUE, and the length of the
 * name of the label in name_len, or NULL for a key that is only a legend. */
const char *graph_color_key_label(const char *key, size_t *name_len);

/* The rows of the heatmap have also what the lower ones have: the cumulative option, or
 * without it if the label of the rows is le */
bool graph_heatmap_cumulative(const graph_def_t *def);

/* The element draws the series of a query */
bool graph_elem_has_query(const graph_elem_t *elem);

/* Read the limits MIN:MAX of a band, infinite the ones that it does not have */
int graph_band_parse(const char *value, double *min, double *max);

/* Find a template by its name, that can have directories, like cpu/cpu-all, with the
 * suffix .yaml, .yml or .json or without it: only these files are templates, and
 * without suffix they are tried in this order. It is searched only in base_path (it can
 * be NULL), as the one of NCOLLECTD_GRAPH_BASE_PATH, and in the directory of the
 * templates, that is PKGLOCALSTATEDIR/graph, as /var/lib/ncollectd/graph. An absolute
 * path and one that starts with ./ or ../ are used as they are. */
int graph_template_find(const char *name, const char *base_path, char *path, size_t path_size,
                        char *errbuf);

/* Find a template by a name that is not trusted, as the one of a request. It is only
 * searched in base_path (it can be NULL) and in the directory of the templates: an
 * absolute path, a name with . or .. and a link that goes out of these directories are
 * not found. The
 * path is the one without links that was checked. Its error does not say where the
 * templates are, but the ones of graph_def_load have the path. */
int graph_template_find_inside(const char *name, const char *base_path, char *path,
                               size_t path_size, char *errbuf);

/* A template that is loaded: its parameters are not replaced. It is read once and it
 * does not change, and it can be used by several threads at the same time. When it is
 * loaded it is checked with the default values of its parameters, or with 1 if they
 * have none: what is not valid with them is checked with the values of every request:
 * the values in graph_def_from_template, and what depends on several options in
 * graph_def_check, that has to be called after it, as graph_new does. On error they return NULL and leave a message in errbuf,
 * that in graph_template_load starts with the path. */
typedef struct graph_template graph_template_t;
graph_template_t *graph_template_parse(const char *text, char *errbuf);
graph_template_t *graph_template_load(const char *path, char *errbuf);
void graph_template_free(graph_template_t *tpl);

/* The parameters of the template, with their default values: none if it needs one */
const graph_params_t *graph_template_params(const graph_template_t *tpl);

/* The definition of a request: the template with the values of its parameters, the
 * ones that are several times have several values, up to a thousand, of 4096 bytes at
 * most: the texts of the definition that have parameters are 4 MiB at most. params can be
 * NULL: the parameters have their default values. A parameter without a default value
 * needs one. def is reset first: it has to be initialized, by graph_def_init or with
 * zeros, or have a definition before. */
int graph_def_from_template(graph_def_t *def, const graph_template_t *tpl,
                            const graph_pairs_t *params, char *errbuf);

/* graph_template_parse and graph_def_from_template of a text. def is as in
 * graph_def_from_template. */
int graph_def_parse(graph_def_t *def, const char *text, const graph_pairs_t *params,
                    char *errbuf);

void graph_params_reset(graph_params_t *params);

/* Check and apply the options that depend on others. It has to be called when all of
 * them are set, and again if some is changed. */
int graph_def_check(graph_def_t *def, char *errbuf);

/* Set the value of a key, the one that it had is replaced */
int graph_pairs_set(graph_pairs_t *pairs, const char *key, const char *value);

/* Add a pair, also if the key has other values */
int graph_pairs_add(graph_pairs_t *pairs, const char *key, const char *value);

const char *graph_pairs_get(const graph_pairs_t *pairs, const char *key);

void graph_pairs_reset(graph_pairs_t *pairs);
