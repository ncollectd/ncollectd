// SPDX-License-Identifier: GPL-2.0-only

#include "ncollectdctl.h"

#include "libgraph/build.h"
#include "ncollectdctl/client.h"

#include <inttypes.h>

extern char *program_name;

typedef enum {
    FORMAT_AUTO,
    FORMAT_PNG,
    FORMAT_SVG,
    FORMAT_SIXEL
} graph_format_t;

typedef enum {
    GRAPH_TEMPLATE,     /* graph: a template and the values of its parameters */
    GRAPH_LINES,        /* graph-line: a line for every series of the queries */
    GRAPH_AREAS,        /* graph-area: the same with areas */
    GRAPH_HEATMAP,      /* graph-heatmap: the series of a query in cells with a color */
    GRAPH_STATE         /* graph-state: the states of the metrics of a query */
} graph_mode_t;

enum {
    OPT_HELP = 'H',
    OPT_OUTPUT = 'O',
    OPT_FORMAT = 'a',
    OPT_PARAMS = 'p',
    OPT_BASE_PATH = 'b',
    OPT_LABEL = 'l',
    OPT_UNIX_SOCKET = 256,
    OPT_NO_STACK,
    OPT_VALUE,
    OPT_ZOOM,
    OPT_UTC
};

/* The graph is described in the template: these are only the options about the
 * time, the size and the output. set is the name of the field of graph_view_t. */
static const struct {
    const char *name;
    int letter;
    bool arg;
    const char *set;
    const char *help;
} graph_cmd_options[] = {
    {"output",      OPT_OUTPUT,      true,  NULL,     "File to write, - is the standard output"},
    {"format",      OPT_FORMAT,      true,  NULL,     "Image format: png, svg or sixel"},
    {"start",       's',             true,  "start",  "Start of the graph (end-1h)"},
    {"end",         'e',             true,  "end",    "End of the graph (now)"},
    {"step",        'S',             true,  "step",   "Step of the queries, seconds or a duration"},
    {"utc",         OPT_UTC,         false, "utc",    "Times in UTC, not in the local time zone"},
    {"width",       'w',             true,  "width",  "Width of the graph area in pixels"},
    {"height",      'h',             true,  "height", "Height of the graph area in pixels"},
    {"title",       't',             true,  "title",  "Title of the graph"},
    {"zoom",        OPT_ZOOM,        true,  "zoom",   "Scale of the image"},
    {"base-path",   OPT_BASE_PATH,   true,  NULL,
                    "Directory of the templates, also $NCOLLECTD_GRAPH_BASE_PATH"},
    {"params",      OPT_PARAMS,      false, NULL,
                    "List the parameters of the template with their default values"},
    {"no-stack",    OPT_NO_STACK,    false, NULL,     "Do not stack the areas"},
    {"label",       OPT_LABEL,       true,  NULL,
                    "Label with the name of the rows, like le, or with the states"},
    {"value",       OPT_VALUE,       true,  NULL,
                    "NUMBER=STATE, the state of a value of a gauge, several times"},
    {"unix-socket", OPT_UNIX_SOCKET, true,  NULL,     "Path to the UNIX socket of ncollectd"},
    {"help",        OPT_HELP,        false, NULL,     "This help"},
};

#define GRAPH_CMD_OPTIONS STATIC_ARRAY_SIZE(graph_cmd_options)

typedef struct {
    graph_mode_t mode;
    char *unix_socket;
    const char *output;
    graph_format_t format;
    const char *base_path;
    bool list_params;
    bool no_stack;
    const char *label;
    graph_pairs_t values;   /* names of the values of a gauge in graph-state */
    const char *set[GRAPH_CMD_OPTIONS]; /* values of the options of libgraph */
    client_t *client;
} graph_run_t;

static bool option_is_of(int letter, graph_mode_t mode)
{
    if ((letter == OPT_PARAMS) || (letter == OPT_BASE_PATH))
        return mode == GRAPH_TEMPLATE;
    if (letter == OPT_NO_STACK)
        return mode == GRAPH_AREAS;
    if (letter == OPT_VALUE)
        return mode == GRAPH_STATE;
    if (letter == OPT_LABEL)
        return (mode == GRAPH_HEATMAP) || (mode == GRAPH_STATE);
    return true;
}

static void graph_usage(FILE *fh, graph_mode_t mode)
{
    switch (mode) {
    case GRAPH_TEMPLATE:
        fprintf(fh, "Usage: %s graph [OPTIONS] TEMPLATE [PARAMETER=VALUE ...]\n\n"
                    "Draw the graph of a template.\n\n"
                    "TEMPLATE is the path of a YAML or JSON file, that starts with /, ./ or ../,\n"
                    "or the name of one, like cpu/cpu-all, in the directory of --base-path or "
                    "in\n" LOCALSTATEDIR "/lib/" PACKAGE_NAME "/graph. A parameter can be "
                    "several times,\nto give it several values.\n\n", program_name);
        break;
    case GRAPH_LINES:
        fprintf(fh, "Usage: %s graph-line [OPTIONS] QUERY [QUERY ...]\n\n"
                    "Draw a line for every series of the queries.\n\n", program_name);
        break;
    case GRAPH_AREAS:
        fprintf(fh, "Usage: %s graph-area [OPTIONS] QUERY [QUERY ...]\n\n"
                    "Draw an area for every series of the queries, one over the other.\n\n",
                    program_name);
        break;
    case GRAPH_HEATMAP:
        fprintf(fh, "Usage: %s graph-heatmap [OPTIONS] QUERY\n\n"
                    "Draw a heatmap: the values of the series of the query are counted in "
                    "buckets,\nor with --label every series is a row.\n\n", program_name);
        break;
    case GRAPH_STATE:
        fprintf(fh, "Usage: %s graph-state [OPTIONS] QUERY\n\n"
                    "Draw a state timeline: a row for every metric of type state set of the "
                    "query,\nwith the state that is active in every moment. The state is in "
                    "the label with\nthe name of the metric, or in the one of --label. "
                    "With --value the series are\ngauges, and their values are the states: "
                    "--value 0=DOWN --value 1=UP\n\n",
                    program_name);
        break;
    }

    for (size_t i = 0; i < GRAPH_CMD_OPTIONS; i++) {
        char text[64];
        if (!option_is_of(graph_cmd_options[i].letter, mode))
            continue;
        snprintf(text, sizeof(text), "%s%s", graph_cmd_options[i].name,
                                     graph_cmd_options[i].arg ? "=VALUE" : "");
        if (graph_cmd_options[i].letter < 256)
            fprintf(fh, "  -%c, --%-18s %s\n", graph_cmd_options[i].letter, text,
                        graph_cmd_options[i].help);
        else
            fprintf(fh, "      --%-18s %s\n", text, graph_cmd_options[i].help);
    }
}

/* A time in milliseconds as seconds with three decimals: 1700000000.250 */
static void ms_text(graph_ms_t time, char *text, size_t size)
{
    int64_t seconds = time / GRAPH_MS_PER_S;
    int64_t ms = time % GRAPH_MS_PER_S;
    if (ms < 0) {
        seconds--;
        ms += GRAPH_MS_PER_S;
    }
    snprintf(text, size, "%" PRId64 ".%03" PRId64, seconds, ms);
}

/* Run the queries of libgraph in ncollectd */
static mql_value_t *graph_query(void *data, const graph_query_t *query, char *errbuf)
{
    graph_run_t *run = data;

    if (run->client == NULL) {
        run->client = client_create(run->unix_socket);
        if (run->client == NULL) {
            graph_error(errbuf, "out of memory");
            return NULL;
        }
    }

    /* the times are in seconds with their milliseconds, and the step in milliseconds */
    char start[32], end[32], step[32];
    ms_text(query->start, start, sizeof(start));
    ms_text(query->end, end, sizeof(end));
    snprintf(step, sizeof(step), "%" PRId64 "ms", (int64_t)query->step);

    return client_post_query_range_value(run->client, query->query, start, end, step,
                                         query->consolidation);
}

static void write_stdout(void *closure, void *data, int size)
{
    bool *failed = closure;
    if (fwrite(data, 1, (size_t)size, stdout) != (size_t)size)
        *failed = true;
}

static graph_format_t graph_get_format(const graph_run_t *run, bool to_stdout)
{
    if (run->format != FORMAT_AUTO)
        return run->format;

    if (to_stdout)
        return isatty(STDOUT_FILENO) ? FORMAT_SIXEL : FORMAT_PNG;

    const char *suffix = strrchr(run->output, '.');
    if ((suffix != NULL) && (strcasecmp(suffix, ".svg") == 0))
        return FORMAT_SVG;
    if ((suffix != NULL) && ((strcasecmp(suffix, ".sixel") == 0) ||
                             (strcasecmp(suffix, ".six") == 0)))
        return FORMAT_SIXEL;
    return FORMAT_PNG;
}

static int graph_write(const graph_run_t *run, graph_t *graph, char *errbuf)
{
    bool to_stdout = (run->output == NULL) || (strcmp(run->output, "-") == 0);
    graph_format_t format = graph_get_format(run, to_stdout);

    xvg_font_face_cache_t *font_face_cache = xvg_font_face_cache_create();
    if (font_face_cache == NULL) {
        graph_error(errbuf, "out of memory");
        return -1;
    }
    if ((xvg_font_face_cache_load_sys(font_face_cache) < 0) && (errno == ENOMEM)) {
        graph_error(errbuf, "out of memory to load the fonts");
        xvg_font_face_cache_destroy(font_face_cache);
        return -1;
    }

    xvg_surface_t *surface = graph_draw(graph, font_face_cache, errbuf);
    if (surface == NULL) {
        xvg_font_face_cache_destroy(font_face_cache);
        return -1;
    }

    const char *path = to_stdout ? "/dev/stdout" : run->output;
    bool success = false;
    bool failed = false;
    errno = 0;

    switch (format) {
    case FORMAT_SVG:
        success = to_stdout ? xvg_surface_write_to_svg_stream(surface, write_stdout, &failed)
                            : xvg_surface_write_to_svg(surface, path);
        break;
    case FORMAT_SIXEL:
        /* the standard output is not opened again by its path: a file where it is
         * appended was truncated */
        success = to_stdout ? xvg_surface_write_to_sixel_stream(surface, write_stdout, &failed)
                            : xvg_surface_write_to_sixel(surface, path);
        break;
    case FORMAT_AUTO:
    case FORMAT_PNG:
        success = to_stdout ? xvg_surface_write_to_png_stream(surface, write_stdout, &failed)
                            : xvg_surface_write_to_png(surface, path);
        break;
    }

    if (to_stdout && (fflush(stdout) != 0))
        failed = true;
    success = success && !failed;
    if (!success)
        graph_error(errbuf, "cannot write '%.500s'%s%s", path, errno != 0 ? ": " : "",
                            errno != 0 ? STRERRNO : "");

    xvg_surface_destroy(surface);
    xvg_font_face_cache_destroy(font_face_cache);

    return success ? 0 : -1;
}

static int graph_list_params(const char *path, char *errbuf)
{
    graph_template_t *tpl = graph_template_load(path, errbuf);
    if (tpl == NULL)
        return -1;

    const graph_params_t *params = graph_template_params(tpl);
    for (size_t i = 0; i < params->num; i++) {
        const graph_param_t *param = &params->ptr[i];
        printf("%s=", param->name);
        for (size_t j = 0; j < param->values.num; j++)
            printf("%s%s", j > 0 ? "," : "", param->values.ptr[j]);
        printf("\n");
    }

    graph_template_free(tpl);
    return 0;
}

/* The graph of the template with the values of its parameters */
static graph_t *graph_from_template(const graph_run_t *run, graph_view_t *view, int argc,
                                    char **argv, char *errbuf)
{
    char path[PATH_MAX];

    for (int i = 1; i < argc; i++) {
        char *sep = strchr(argv[i], '=');
        if ((sep == NULL) || (sep == argv[i])) {
            graph_error(errbuf, "'%.200s' is not PARAMETER=VALUE", argv[i]);
            return NULL;
        }
        *sep = '\0';
        int status = graph_pairs_add(&view->params, argv[i], sep + 1);
        *sep = '=';
        if (status != 0) {
            graph_error(errbuf, "out of memory");
            return NULL;
        }
    }

    if (graph_template_find(argv[0], run->base_path, path, sizeof(path), errbuf) != 0)
        return NULL;
    graph_template_t *tpl = graph_template_load(path, errbuf);
    if (tpl == NULL)
        return NULL;
    graph_t *graph = graph_new(tpl, view, errbuf);
    graph_template_free(tpl);

    /* how the values are given here */
    size_t len = strlen(errbuf);
    if ((graph == NULL) && (strstr(errbuf, "the template needs a value of:") != NULL) &&
        (len < GRAPH_ERROR_SIZE))
        snprintf(errbuf + len, GRAPH_ERROR_SIZE - len, ": give them as NAME=VALUE");
    return graph;
}

/* A line or an area for every series of the queries */
static int graph_queries(const graph_run_t *run, graph_def_t *def, int argc, char **argv,
                         char *errbuf)
{
    bool areas = run->mode == GRAPH_AREAS;

    if (run->mode == GRAPH_HEATMAP) {
        if (argc != 1) {
            graph_error(errbuf, "a heatmap has only one query");
            return -1;
        }
        return graph_def_set_heatmap(def, argv[0], run->label, errbuf);
    }
    if (run->mode == GRAPH_STATE) {
        if (argc != 1) {
            graph_error(errbuf, "a state timeline has only one query");
            return -1;
        }
        if (graph_def_set_state_timeline(def, argv[0], run->label, errbuf) != 0)
            return -1;
        for (size_t i = 0; i < run->values.num; i++) {
            if (graph_def_add_state_value(def, run->values.ptr[i].key, run->values.ptr[i].value,
                                          errbuf) != 0)
                return -1;
        }
        return 0;
    }

    for (int i = 0; i < argc; i++) {
        graph_elem_t *elem = graph_def_elem_append(def, areas ? "area" : "line", argv[i], errbuf);
        if (elem == NULL)
            return -1;
        if (areas && !run->no_stack && (graph_def_elem_set(elem, "stack", "true", errbuf) != 0))
            return -1;
    }

    return 0;
}

/* The graph of the queries */
static graph_t *graph_from_queries(const graph_run_t *run, const graph_view_t *view, int argc,
                                   char **argv, char *errbuf)
{
    graph_def_t def;
    if (graph_def_init(&def) != 0) {
        graph_error(errbuf, "out of memory");
        return NULL;
    }
    graph_t *graph = NULL;
    if (graph_queries(run, &def, argc, argv, errbuf) == 0)
        graph = graph_new_def(&def, view, errbuf);
    graph_def_reset(&def);
    return graph;
}

/* The options of the command line in the view */
static int graph_view_options(const graph_run_t *run, graph_view_t *view, char *errbuf)
{
    for (size_t i = 0; i < GRAPH_CMD_OPTIONS; i++) {
        const char *name = graph_cmd_options[i].set;
        const char *value = run->set[i];
        if ((name == NULL) || (value == NULL))
            continue;
        char *end = NULL;
        errno = 0;
        if (strcmp(name, "start") == 0) {
            view->start = value;
        } else if (strcmp(name, "end") == 0) {
            view->end = value;
        } else if (strcmp(name, "step") == 0) {
            view->step = value;
        } else if (strcmp(name, "title") == 0) {
            view->title = value;
        } else if (strcmp(name, "utc") == 0) {
            view->utc = 1;
        } else if ((strcmp(name, "width") == 0) || (strcmp(name, "height") == 0)) {
            long number = strtol(value, &end, 10);
            if ((end == value) || (*end != '\0') || (errno != 0) || (number <= 0)) {
                graph_error(errbuf, "invalid value '%.200s' of '%s'", value, name);
                return -1;
            }
            if (strcmp(name, "width") == 0)
                view->width = number;
            else
                view->height = number;
        } else if (strcmp(name, "zoom") == 0) {
            view->zoom = strtod(value, &end);
            if ((end == value) || (*end != '\0') || !(view->zoom > 0)) {
                graph_error(errbuf, "invalid value '%.200s' of '%s'", value, name);
                return -1;
            }
        }
    }
    return 0;
}

static int graph_run(graph_run_t *run, int argc, char **argv)
{
    char errbuf[GRAPH_ERROR_SIZE] = "";
    const graph_source_t source = {.query = graph_query, .data = run};
    graph_view_t view = GRAPH_VIEW_INIT;
    graph_t *graph = NULL;
    int status = 0;

    if (run->list_params) {
        char path[PATH_MAX];
        status = graph_template_find(argv[0], run->base_path, path,
                                     sizeof(path), errbuf);
        if (status == 0)
            status = graph_list_params(path, errbuf);
        if (status != 0)
            fprintf(stderr, "%s: %s\n", program_name, errbuf);
        return status;
    }

    /* the command line has the last word */
    status = graph_view_options(run, &view, errbuf);
    if (status == 0) {
        bool to_stdout = (run->output == NULL) || (strcmp(run->output, "-") == 0);
        view.svg = graph_get_format(run, to_stdout) == FORMAT_SVG;
        graph = run->mode == GRAPH_TEMPLATE ? graph_from_template(run, &view, argc, argv, errbuf)
                                            : graph_from_queries(run, &view, argc, argv, errbuf);
        status = graph != NULL ? 0 : -1;
    }
    if (status == 0)
        status = graph_resolve(graph, &source, errbuf);
    if (status == 0) {
        const graph_def_t *def = &graph->def;
        const graph_series_t *series = &graph->series;
        size_t n = 0;
        for (size_t i = 0; i < def->elems_num; i++) {
            if ((n < series->num) && (series->ptr[n].elem == i)) {
                while ((n < series->num) && (series->ptr[n].elem == i))
                    n++;
            } else if (graph_elem_has_query(&def->elems[i])) {
                fprintf(stderr, "%s: query without data: %s\n", program_name,
                                def->elems[i].value);
            }
        }
        status = graph_build(graph, errbuf);
    }
    if (status == 0)
        status = graph_write(run, graph, errbuf);

    if (status != 0)
        fprintf(stderr, "%s: %s\n", program_name, errbuf[0] != '\0' ? errbuf : "failed");

    client_destroy(run->client);
    run->client = NULL;
    graph_free(graph);
    graph_pairs_reset(&view.params);
    return status;
}

static int parse_format(const char *value, graph_format_t *format)
{
    if (strcasecmp(value, "png") == 0)
        *format = FORMAT_PNG;
    else if (strcasecmp(value, "svg") == 0)
        *format = FORMAT_SVG;
    else if (strcasecmp(value, "sixel") == 0)
        *format = FORMAT_SIXEL;
    else
        return -1;
    return 0;
}

static int graph_main(graph_mode_t mode, int argc, char **argv)
{
    struct option long_options[GRAPH_CMD_OPTIONS + 1] = {0};
    char short_options[2 * GRAPH_CMD_OPTIONS + 1] = "";
    size_t num = 0;
    size_t len = 0;

    for (size_t i = 0; i < GRAPH_CMD_OPTIONS; i++) {
        if (!option_is_of(graph_cmd_options[i].letter, mode))
            continue;
        long_options[num++] = (struct option){
            graph_cmd_options[i].name, graph_cmd_options[i].arg ? required_argument : no_argument,
            NULL, graph_cmd_options[i].letter
        };
        if (graph_cmd_options[i].letter < 256) {
            short_options[len++] = (char)graph_cmd_options[i].letter;
            if (graph_cmd_options[i].arg)
                short_options[len++] = ':';
        }
    }

    char unix_socket[UNIX_PATH_MAX];
    get_default_unix_socket(unix_socket);
    graph_run_t run = {.mode = mode, .unix_socket = unix_socket,
                       .base_path = getenv("NCOLLECTD_GRAPH_BASE_PATH")};

    while (true) {
        int c = getopt_long(argc, argv, short_options, long_options, NULL);
        if (c == -1)
            break;

        switch (c) {
        case '?':
            return -1;
        case OPT_HELP:
            graph_usage(stdout, mode);
            return 0;
        case OPT_OUTPUT:
            run.output = optarg;
            break;
        case OPT_FORMAT:
            if (parse_format(optarg, &run.format) != 0) {
                fprintf(stderr, "%s: invalid value '%s' of 'format'\n", program_name, optarg);
                return -1;
            }
            break;
        case OPT_BASE_PATH:
            run.base_path = optarg;
            break;
        case OPT_PARAMS:
            run.list_params = true;
            break;
        case OPT_NO_STACK:
            run.no_stack = true;
            break;
        case OPT_LABEL:
            run.label = optarg;
            break;
        case OPT_VALUE: {
            char *sep = strchr(optarg, '=');
            if ((sep == NULL) || (sep == optarg)) {
                fprintf(stderr, "%s: '%s' of 'value' is not NUMBER=STATE\n", program_name, optarg);
                graph_pairs_reset(&run.values);
                return -1;
            }
            *sep = '\0';
            int status = graph_pairs_add(&run.values, optarg, sep + 1);
            *sep = '=';
            if (status != 0) {
                fprintf(stderr, "%s: out of memory\n", program_name);
                graph_pairs_reset(&run.values);
                return -1;
            }
        }   break;
        case OPT_UNIX_SOCKET:
            set_unix_socket(unix_socket, optarg);
            break;
        default:
            for (size_t i = 0; i < GRAPH_CMD_OPTIONS; i++) {
                /* an option of libgraph without argument is a flag that is set */
                if (graph_cmd_options[i].letter == c)
                    run.set[i] = graph_cmd_options[i].arg ? optarg : "true";
            }
            break;
        }
    }

    if (optind >= argc) {
        graph_usage(stderr, mode);
        graph_pairs_reset(&run.values);
        return -1;
    }

    int status = graph_run(&run, argc - optind, argv + optind);
    graph_pairs_reset(&run.values);
    return status;
}

int cmd_graph(int argc, char **argv)
{
    return graph_main(GRAPH_TEMPLATE, argc, argv);
}

int cmd_graph_line(int argc, char **argv)
{
    return graph_main(GRAPH_LINES, argc, argv);
}

int cmd_graph_area(int argc, char **argv)
{
    return graph_main(GRAPH_AREAS, argc, argv);
}

int cmd_graph_heatmap(int argc, char **argv)
{
    return graph_main(GRAPH_HEATMAP, argc, argv);
}

int cmd_graph_state(int argc, char **argv)
{
    return graph_main(GRAPH_STATE, argc, argv);
}
