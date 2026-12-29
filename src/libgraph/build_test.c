// SPDX-License-Identifier: GPL-2.0-only

#include "ncollectd.h"
#include "libgraph/build.h"
#include "libgraph/internal.h"
#include "libtest/testing.h"
#include "libutils/common.h"

#include <locale.h>
#include <math.h>
#include <time.h>
#include <pthread.h>

static char errbuf[GRAPH_ERROR_SIZE];

/* A time of seconds in the milliseconds of libgraph */
#define S(seconds) ((int64_t)(seconds) * 1000)

#define DRAW_TS(elem) "timeseries:\n  draw:\n    - " elem

/* Series for the queries "NAME:VALUE,NAME:VALUE...", with the name in the label "name".
 * A value x has no samples. In "NAME@HOST" the host is in the label "host", and in
 * "METRIC/NAME" the series is of that metric, not of "metric". */
static mql_value_t *fake_query(void *data, const graph_query_t *query, char *err)
{
    graph_query_t *last = data;
    if (last != NULL)
        *last = (graph_query_t){.start = query->start, .end = query->end, .step = query->step};
    err[0] = '\0';

    if (strcmp(query->query, "fail") == 0)
        return NULL;
    if (strcmp(query->query, "text") == 0)
        return mql_value_string("a text");
    if (strcmp(query->query, "nothing") == 0) {
        /* a value without kind: the text is not of it */
        mql_value_t *none = mql_value_string("");
        free(none->string);
        none->string = NULL;
        none->kind = MQL_VALUE_NONE;
        return none;
    }
    if (strcmp(query->query, "said") == 0) {
        sstrncpy(err, "the server is not there", GRAPH_ERROR_SIZE);
        return NULL;
    }

    mql_value_t *value = mql_value_series();
    size_t num = (size_t)(query->end - query->start) / query->step + 1;

    /* "many:N": N series of the name "a", of the hosts h0, h1 ... */
    if (strncmp(query->query, "many:", 5) == 0) {
        long many = atol(query->query + 5);
        for (long n = 0; n < many; n++) {
            char host[32];
            ssnprintf(host, sizeof(host), "h%ld", n);
            mql_timeseries_t *ts = calloc(1, sizeof(*ts));
            ts->name = strdup("metric");
            label_set_add(&ts->labels, true, "name", "a");
            label_set_add(&ts->labels, true, "host", host);
            ts->num = num;
            ts->value = calloc(num, sizeof(double));
            ts->valid = mql_bitmap_alloc(num);
            for (size_t i = 0; i < num; i++)
                mql_bitmap_set(ts->valid, i);
            mql_timeseries_set_append(&value->series, ts);
        }
        return value;
    }

    char text[256];
    sstrncpy(text, query->query, sizeof(text));
    char *save = NULL;
    for (char *item = strtok_r(text, ",", &save); item != NULL; item = strtok_r(NULL, ",", &save)) {
        char *number = strchr(item, ':');
        *number++ = '\0';
        char *host = strchr(item, '@');
        if (host != NULL)
            *host++ = '\0';
        const char *metric = "metric";
        char *name = strchr(item, '/');
        if (name != NULL) {
            *name++ = '\0';
            metric = item;
            item = name;
        }

        mql_timeseries_t *ts = calloc(1, sizeof(*ts));
        ts->name = strdup(metric);
        label_set_add(&ts->labels, true, "name", item);
        if (host != NULL)
            label_set_add(&ts->labels, true, "host", host);
        ts->num = num;
        ts->value = calloc(num, sizeof(double));
        ts->valid = mql_bitmap_alloc(num);
        for (size_t i = 0; i < num; i++) {
            ts->value[i] = atof(number);
            if (number[0] != 'x')
                mql_bitmap_set(ts->valid, i);
        }
        mql_timeseries_set_append(&value->series, ts);
    }

    return value;
}

/* Resolve the elements "line QUERY", or "area QUERY" ... separated with ';'. After it there
 * can be options NAME=VALUE. */
static int resolve(graph_def_t *def, graph_series_t *series, const char *elems, graph_query_t *last)
{
    const graph_source_t source = {.query = fake_query, .data = last};
    char text[512];
    char *save = NULL;

    graph_def_init(def);
    *series = (graph_series_t){0};
    graph_def_set(def, "start", "1700000000", errbuf);
    graph_def_set(def, "end", "1700003600", errbuf);

    sstrncpy(text, elems, sizeof(text));
    for (char *str = strtok_r(text, ";", &save); str != NULL; str = strtok_r(NULL, ";", &save)) {
        char *save_elem = NULL;
        char *type = strtok_r(str, " ", &save_elem);
        char *query = strtok_r(NULL, " ", &save_elem);
        graph_elem_t *elem = graph_def_elem_append(def, type, query, errbuf);
        if (elem == NULL)
            return -1;
        char *option = NULL;
        while ((option = strtok_r(NULL, " ", &save_elem)) != NULL) {
            char *value = strchr(option, '=');
            *value++ = '\0';
            if (graph_def_elem_set(elem, option, value, errbuf) != 0)
                return -1;
        }
    }

    if (graph_def_check(def, errbuf) != 0)
        return -1;
    return graph_def_resolve(def, &source, series, errbuf);
}

static void reset(graph_def_t *def, graph_series_t *series)
{
    graph_series_reset(series);
    graph_def_reset(def);
}

static int draw(graph_def_t *def, graph_series_t *series)
{
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    int status = graph_def_build(def, series, errbuf);
    if (status == 0) {
        xvg_surface_t *surface = graph_def_draw(def, cache, false, errbuf);
        status = surface != NULL ? 0 : -1;
        xvg_surface_destroy(surface);
    }
    xvg_font_face_cache_destroy(cache);
    return status;
}

/* Draw a graph that is built */
static int draw_built(graph_def_t *def)
{
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_surface_t *surface = graph_def_draw(def, cache, false, errbuf);
    int status = surface != NULL ? 0 : -1;
    xvg_surface_destroy(surface);
    xvg_font_face_cache_destroy(cache);
    return status;
}

/* Draw a graph that is built with the fonts of the system: the left of the graph area */
static long left_place(graph_def_t *def)
{
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);
    xvg_surface_t *surface = graph_def_draw(def, cache, false, errbuf);
    long xorigin = surface != NULL ? def->im.xorigin : -1;
    xvg_surface_destroy(surface);
    xvg_font_face_cache_destroy(cache);
    return xorigin;
}

static uint32_t color_of(const graph_series_t *series, const char *legend)
{
    for (size_t i = 0; i < series->num; i++) {
        if (strcmp(series->ptr[i].legend, legend) == 0)
            return xvg_color_to_rgba32(&series->ptr[i].color);
    }
    printf("# there is no series '%s'\n", legend);
    return 0;
}

DEF_TEST(resolve)
{
    graph_def_t def;
    graph_series_t series;
    graph_query_t last;

    EXPECT_EQ_INT(0, resolve(&def, &series, "line a:1,b:x", &last));
    EXPECT_EQ_INT(2, (int)series.num);
    EXPECT_EQ_STR("a", series.ptr[0].legend);
    EXPECT_EQ_DOUBLE(1.0, series.ptr[0].data[0]);
    OK(isnan(series.ptr[1].data[0]));
    /* the first value is the one of the first step of the graph */
    EXPECT_EQ_INT64((int64_t)def.im.start + (int64_t)def.im.step, (int64_t)last.start);
    EXPECT_EQ_INT64((int64_t)def.im.end, (int64_t)last.end);
    reset(&def, &series);

    EXPECT_EQ_INT(-1, resolve(&def, &series, "line fail", NULL));
    EXPECT_EQ_STR("the query 'fail' failed", errbuf);
    reset(&def, &series);

    /* what the query returns, if it is not series, and what the source says */
    EXPECT_EQ_INT(-1, resolve(&def, &series, "line a:1;line text", NULL));
    EXPECT_EQ_STR("the query 'text' returns a text, not series that can be drawn", errbuf);
    reset(&def, &series);
    EXPECT_EQ_INT(-1, resolve(&def, &series, "line nothing", NULL));
    EXPECT_EQ_STR("the query 'nothing' returns nothing, not series that can be drawn", errbuf);
    reset(&def, &series);
    EXPECT_EQ_INT(-1, resolve(&def, &series, "line said", NULL));
    EXPECT_EQ_STR("the server is not there", errbuf);
    reset(&def, &series);

    return 0;
}

DEF_TEST(legends)
{
    graph_def_t def;
    graph_series_t series;

    /* the same legend in several hosts */
    EXPECT_EQ_INT(0, resolve(&def, &series, "line load@h1:1,load@h2:2 legend=x", NULL));
    EXPECT_EQ_STR("x (h1)", series.ptr[0].legend);
    EXPECT_EQ_STR("x (h2)", series.ptr[1].legend);
    reset(&def, &series);

    EXPECT_EQ_INT(0, resolve(&def, &series, "line a@h1:1,a@h2:2,b@h1:1 legend={{name}}", NULL));
    EXPECT_EQ_STR("a (h1)", series.ptr[0].legend);
    EXPECT_EQ_STR("a (h2)", series.ptr[1].legend);
    EXPECT_EQ_STR("b", series.ptr[2].legend);
    reset(&def, &series);

    /* the same legend in two metrics: it has their names, as without legend, and the
     * labels that differ */
    EXPECT_EQ_INT(0, resolve(&def, &series, "line in/a@web:1,out/a@web:2 legend={{host}}", NULL));
    EXPECT_EQ_STR("web (in)", series.ptr[0].legend);
    EXPECT_EQ_STR("web (out)", series.ptr[1].legend);
    reset(&def, &series);

    EXPECT_EQ_INT(0, resolve(&def, &series, "line in/a@web:1,out/b@web:2 legend={{host}}", NULL));
    EXPECT_EQ_STR("web (in a)", series.ptr[0].legend);
    EXPECT_EQ_STR("web (out b)", series.ptr[1].legend);
    reset(&def, &series);

    /* it is not there twice if the legend has it */
    EXPECT_EQ_INT(0, resolve(&def, &series, "line in/a:1,out/a:2,in/b:3 legend={{__name__}}", NULL));
    EXPECT_EQ_STR("in (a)", series.ptr[0].legend);
    EXPECT_EQ_STR("out", series.ptr[1].legend);
    EXPECT_EQ_STR("in (b)", series.ptr[2].legend);
    reset(&def, &series);

    /* without legend: the labels that differ in the series of all the elements */
    EXPECT_EQ_INT(0, resolve(&def, &series, "line a:1", NULL));
    EXPECT_EQ_STR("metric", series.ptr[0].legend);
    reset(&def, &series);

    EXPECT_EQ_INT(0, resolve(&def, &series, "line a:1;area b:2", NULL));
    EXPECT_EQ_STR("a", series.ptr[0].legend);
    EXPECT_EQ_STR("b", series.ptr[1].legend);
    reset(&def, &series);

    EXPECT_EQ_INT(0, resolve(&def, &series, "line a@h1:1;line a@h2:2", NULL));
    EXPECT_EQ_STR("h1", series.ptr[0].legend);
    EXPECT_EQ_STR("h2", series.ptr[1].legend);
    reset(&def, &series);

    /* a label that only some series have */
    EXPECT_EQ_INT(0, resolve(&def, &series, "line a:1;line a@h2:2", NULL));
    EXPECT_EQ_STR("metric", series.ptr[0].legend);
    EXPECT_EQ_STR("h2", series.ptr[1].legend);
    reset(&def, &series);

    /* the same series in two elements: the query is what tells them apart */
    EXPECT_EQ_INT(0, resolve(&def, &series, "line a:1;line a:2", NULL));
    EXPECT_EQ_STR("a:1", series.ptr[0].legend);
    EXPECT_EQ_STR("a:2", series.ptr[1].legend);
    reset(&def, &series);

    EXPECT_EQ_INT(0, resolve(&def, &series, "line a:1,b:1;line a:2,c:2", NULL));
    EXPECT_EQ_STR("a (a:1,b:1)", series.ptr[0].legend);
    EXPECT_EQ_STR("b", series.ptr[1].legend);
    EXPECT_EQ_STR("a (a:2,c:2)", series.ptr[2].legend);
    EXPECT_EQ_STR("c", series.ptr[3].legend);
    reset(&def, &series);

    /* the elements with a legend do not count */
    EXPECT_EQ_INT(0, resolve(&def, &series, "line a:1 legend=x;line b:2", NULL));
    EXPECT_EQ_STR("x", series.ptr[0].legend);
    EXPECT_EQ_STR("metric", series.ptr[1].legend);
    reset(&def, &series);

    /* a color set by the legend, also when the query is added to it */
    EXPECT_EQ_INT(0, resolve(&def, &series, "line a:1 color=red;line a:2", NULL));
    EXPECT_EQ_UINT64(0xff0000ff, color_of(&series, "a:1"));
    reset(&def, &series);

    /* a backslash in a legend is not a tab nor a control code */
    EXPECT_EQ_INT(0, resolve(&def, &series, "line a\\tb:1,c\\n:2,d\\q:3", NULL));
    EXPECT_EQ_STR("a\\tb", series.ptr[0].legend);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    static const char *const drawn_legends[] = {"  a\\tb", "  c\\n", "  d\\q"};
    size_t lines = 0;
    for (long i = 0; i < def.im.items_num; i++) {
        if (def.im.items[i].gf == GF_LINE)
            EXPECT_EQ_STR(drawn_legends[lines++], def.im.items[i].text);
    }
    EXPECT_EQ_INT(3, (int)lines);
    reset(&def, &series);

    return 0;
}

DEF_TEST(colors)
{
    graph_def_t def;
    graph_series_t series;

    /* the color does not change with the other series */
    EXPECT_EQ_INT(0, resolve(&def, &series, "line user:1,system:1,wait:1", NULL));
    uint32_t user = color_of(&series, "user");
    uint32_t wait = color_of(&series, "wait");
    OK(user != wait);
    reset(&def, &series);
    EXPECT_EQ_INT(0, resolve(&def, &series, "line wait:1,user:1", NULL));
    OK(user == color_of(&series, "user"));
    OK(wait == color_of(&series, "wait"));
    reset(&def, &series);

    /* nor the ones with a fixed legend when another has no data */
    EXPECT_EQ_INT(0, resolve(&def, &series, "line a:1 legend=x;line b:1 legend=y", NULL));
    uint32_t y = color_of(&series, "y");
    OK(color_of(&series, "x") == xvg_color_to_rgba32(&def.palette.ptr[0]));
    reset(&def, &series);
    EXPECT_EQ_INT(0, resolve(&def, &series, "line , legend=x;line b:1 legend=y", NULL));
    OK(y == color_of(&series, "y"));
    reset(&def, &series);

    /* all of them are different while there are colors */
    EXPECT_EQ_INT(0, resolve(&def, &series, "line a:1,b:1,c:1,d:1,e:1,f:1,g:1 color=2;"
                                            "line h:1,i:1,j:1,k:1,l:1,m:1,n:1,o:1,p:1", NULL));
    bool repeated = false;
    for (size_t i = 7; i < series.num; i++) {
        for (size_t j = i + 1; j < series.num; j++)
            repeated |= xvg_color_to_rgba32(&series.ptr[i].color) ==
                        xvg_color_to_rgba32(&series.ptr[j].color);
        repeated |= xvg_color_to_rgba32(&series.ptr[i].color) ==
                    xvg_color_to_rgba32(&def.palette.ptr[1]);
    }
    OK(!repeated);
    OK(color_of(&series, "a") == color_of(&series, "g"));
    reset(&def, &series);

    /* a number in the colors of the graph is of the palette of the element of the series:
     * that color is not taken by the other series */
    const graph_source_t source = {.query = fake_query};
    graph_def_init(&def);
    series = (graph_series_t){0};
    CHECK_ZERO(graph_def_set(&def, "start", "1700000000", errbuf));
    CHECK_ZERO(graph_def_set(&def, "end", "1700003600", errbuf));
    graph_elem_t *elem = graph_def_elem_append(&def, "line", "foo:1,a:1,b:1,c:1,d:1,e:1,f:1",
                                               errbuf);
    CHECK_NOT_NULL(elem);
    CHECK_ZERO(graph_def_elem_set(elem, "palette", "red green", errbuf));
    CHECK_ZERO(graph_def_set_color(&def, NULL, "foo", "2", errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
    uint32_t green = xvg_color_to_rgba32(&def.elems[0].palette.ptr[1]);
    EXPECT_EQ_INT(green, color_of(&series, "foo"));
    for (size_t i = 0; i < series.num; i++) {
        if (strcmp(series.ptr[i].legend, "foo") != 0)
            OK1(xvg_color_to_rgba32(&series.ptr[i].color) != green, series.ptr[i].legend);
    }
    reset(&def, &series);

    return 0;
}

/* Draw it and leave the limits of the axis: they are the ones of the data */
/* Value drawn for the element of the image */
static double drawn(const graph_def_t *def, gf_t gf, size_t n)
{
    for (long i = 0; i < def->im.items_num; i++) {
        if ((def->im.items[i].gf == gf) && (n-- == 0))
            return def->im.items[i].p_data[def->im.xsize / 2];
    }
    return NAN;
}

DEF_TEST(stacks)
{
    graph_def_t def;
    graph_series_t series;

    /* what is between the elements of a stack does not break it, and there can be
     * several */
    EXPECT_EQ_INT(0, resolve(&def, &series, "area a:1 stack=s;line b:5;area c:10 stack=t;"
                                            "area d:2,e:3 stack=s;area f:20 stack=t;area g:7",
                             NULL));
    EXPECT_EQ_INT(0, draw(&def, &series));
    EXPECT_EQ_DOUBLE(1.0, drawn(&def, GF_AREA, 0));
    EXPECT_EQ_DOUBLE(10.0, drawn(&def, GF_AREA, 1));
    EXPECT_EQ_DOUBLE(3.0, drawn(&def, GF_AREA, 2));
    EXPECT_EQ_DOUBLE(6.0, drawn(&def, GF_AREA, 3));
    EXPECT_EQ_DOUBLE(30.0, drawn(&def, GF_AREA, 4));
    EXPECT_EQ_DOUBLE(7.0, drawn(&def, GF_AREA, 5));
    /* the line over the area a, and the line b */
    EXPECT_EQ_DOUBLE(1.0, drawn(&def, GF_LINE, 0));
    EXPECT_EQ_DOUBLE(5.0, drawn(&def, GF_LINE, 1));
    reset(&def, &series);

    /* a series without data is not a hole in the ones over it */
    EXPECT_EQ_INT(0, resolve(&def, &series, "area a:1,b:x,c:2 stack=s", NULL));
    EXPECT_EQ_INT(0, draw(&def, &series));
    EXPECT_EQ_DOUBLE(3.0, drawn(&def, GF_AREA, 2));
    reset(&def, &series);

    /* negative values are added as the others: the stack goes down */
    EXPECT_EQ_INT(0, resolve(&def, &series, "area a:5,b:-2,c:-4 stack=s", NULL));
    EXPECT_EQ_INT(0, draw(&def, &series));
    EXPECT_EQ_DOUBLE(5.0, drawn(&def, GF_AREA, 0));
    EXPECT_EQ_DOUBLE(3.0, drawn(&def, GF_AREA, 1));
    EXPECT_EQ_DOUBLE(-1.0, drawn(&def, GF_AREA, 2));
    OK(def.im.minval <= -1.0);
    reset(&def, &series);
    /* and the first one without data is not a hole either */
    EXPECT_EQ_INT(0, resolve(&def, &series, "area a:x,b:2,c:3 stack=s", NULL));
    EXPECT_EQ_INT(0, draw(&def, &series));
    EXPECT_EQ_DOUBLE(2.0, drawn(&def, GF_AREA, 1));
    EXPECT_EQ_DOUBLE(5.0, drawn(&def, GF_AREA, 2));
    reset(&def, &series);
    /* a line in a stack is drawn over the area below it */
    EXPECT_EQ_INT(0, resolve(&def, &series, "area a:1 stack=s;line b:2 stack=s", NULL));
    EXPECT_EQ_INT(0, draw(&def, &series));
    EXPECT_EQ_DOUBLE(3.0, drawn(&def, GF_LINE, 1));
    reset(&def, &series);

    return 0;
}

/* Color of the element of the image */
static xvg_color_t painted(const graph_def_t *def, gf_t gf, size_t n)
{
    for (long i = 0; i < def->im.items_num; i++) {
        if ((def->im.items[i].gf == gf) && (n-- == 0))
            return def->im.items[i].col;
    }
    return (xvg_color_t){0};
}

/* The fill of an area is its color with opacity, the border is opaque */
DEF_TEST(area_border)
{
    graph_def_t def;
    graph_series_t series;

    EXPECT_EQ_INT(0, resolve(&def, &series, "area a:1 color=#ff0000;"
                                            "area b:2 color=#ff0000 stack=s;"
                                            "area c:3 color=#ff0000 border-color=#0000ff "
                                            "opacity=0.5;"
                                            "area d:4 color=#ff0000 line-width=0", NULL));
    EXPECT_EQ_INT(0, draw(&def, &series));
    EXPECT_EQ_DOUBLE((float)0.3, painted(&def, GF_AREA, 0).a);
    EXPECT_EQ_DOUBLE((float)0.6, painted(&def, GF_AREA, 1).a);
    EXPECT_EQ_DOUBLE(0.5, painted(&def, GF_AREA, 2).a);
    EXPECT_EQ_DOUBLE(1.0, painted(&def, GF_AREA, 2).r);
    /* only three borders */
    EXPECT_EQ_DOUBLE(1.0, painted(&def, GF_LINE, 0).a);
    EXPECT_EQ_DOUBLE(1.0, painted(&def, GF_LINE, 0).r);
    EXPECT_EQ_DOUBLE(1.0, painted(&def, GF_LINE, 2).a);
    EXPECT_EQ_DOUBLE(0.0, painted(&def, GF_LINE, 2).r);
    EXPECT_EQ_DOUBLE(1.0, painted(&def, GF_LINE, 2).b);
    EXPECT_EQ_DOUBLE(0.0, painted(&def, GF_LINE, 3).a);
    reset(&def, &series);

    /* it is only of the areas */
    EXPECT_EQ_INT(-1, resolve(&def, &series, "line a:1 border-color=#0000ff", NULL));
    reset(&def, &series);

    return 0;
}

/* Resolve and build a heatmap of a query, with a label for its rows or without it */
static int heatmap(graph_def_t *def, graph_series_t *series, const char *query,
                   const char *label, const char *options)
{
    const graph_source_t source = {.query = fake_query};
    char text[512];
    ssnprintf(text, sizeof(text), "start: 1700000000\nend: 1700003600\nstep: 10m\n"
                                  "heatmap:\n  query: \"%s\"\n%s%s%s%s", query,
                                  label != NULL ? "  buckets:\n    label: " : "",
                                  label != NULL ? label : "", label != NULL ? "\n" : "", options);
    graph_pairs_t params = {0};
    graph_def_init(def);
    *series = (graph_series_t){0};
    if ((graph_def_parse(def, text, &params, errbuf) != 0) || (graph_def_check(def, errbuf) != 0) ||
        (graph_def_resolve(def, &source, series, errbuf) != 0))
        return -1;
    return graph_def_build(def, series, errbuf);
}

static double cell(const graph_def_t *def, size_t row, size_t col)
{
    const graph_heatmap_t *hm = def->im.heatmap;
    return hm->cells[row * hm->cols + col];
}

DEF_TEST(heatmap)
{
    graph_def_t def;
    graph_series_t series;

    /* The rows are the series by the label, in the order of its numbers. The buckets of
     * le have also the lower ones, and the series of the same bucket are added. */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "+Inf:10,0.5:4,0.1:1,0.5:2,2:10", "name", ""),
                      errbuf);
    const graph_heatmap_t *hm = def.im.heatmap;
    CHECK_NOT_NULL(hm);
    EXPECT_EQ_INT(4, hm->rows);
    EXPECT_EQ_INT(6, hm->cols);
    EXPECT_EQ_STR("0.1", hm->labels[0]);
    EXPECT_EQ_STR("+Inf", hm->labels[3]);
    OK(hm->bounds == NULL);
    /* name is not le: the values are the ones of the series, and the numbers are names,
     * in the middle of their rows */
    OK(!hm->label_at_edge);
    EXPECT_EQ_DOUBLE(1.0, cell(&def, 0, 0));
    EXPECT_EQ_DOUBLE(6.0, cell(&def, 1, 0));
    EXPECT_EQ_DOUBLE(10.0, cell(&def, 3, 5));
    EXPECT_EQ_DOUBLE(1.0, hm->color_min);
    EXPECT_EQ_DOUBLE(10.0, hm->color_max);
    EXPECT_EQ_INT(0, draw(&def, &series));
    reset(&def, &series);

    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "+Inf:10,0.5:4,0.1:1,0.5:2,2:10", "name",
                                 "    cumulative: true\n"), errbuf);
    EXPECT_EQ_DOUBLE(1.0, cell(&def, 0, 0));
    EXPECT_EQ_DOUBLE(5.0, cell(&def, 1, 0));
    EXPECT_EQ_DOUBLE(4.0, cell(&def, 2, 0));
    /* nothing more in the last one: a cell that is zero is not drawn */
    OK(isnan(cell(&def, 3, 0)));
    reset(&def, &series);

    /* a bucket without value in the step: the ones over it have what is between the
     * closest one that has a value and them, not all that they have */
    static const char *const cumulative = "    cumulative: true\n  cells:\n    show-zero: true\n";
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "0.1:5,0.5:x,1:9,+Inf:10", "name", cumulative),
                      errbuf);
    EXPECT_EQ_DOUBLE(5.0, cell(&def, 0, 0));
    OK(isnan(cell(&def, 1, 0)));
    EXPECT_EQ_DOUBLE(4.0, cell(&def, 2, 0));
    EXPECT_EQ_DOUBLE(1.0, cell(&def, 3, 0));
    reset(&def, &series);

    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "0.1:5,0.5:x,1:x,+Inf:10", "name", cumulative),
                      errbuf);
    OK(isnan(cell(&def, 1, 0)));
    OK(isnan(cell(&def, 2, 0)));
    EXPECT_EQ_DOUBLE(5.0, cell(&def, 3, 0));
    reset(&def, &series);

    /* without any below it, it is all that it has */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "0.1:x,0.5:8,1:9", "name", cumulative), errbuf);
    OK(isnan(cell(&def, 0, 0)));
    EXPECT_EQ_DOUBLE(8.0, cell(&def, 1, 0));
    EXPECT_EQ_DOUBLE(1.0, cell(&def, 2, 0));
    reset(&def, &series);

    /* Histograms of instances with other buckets: what is below a bucket is of the
     * same histogram. A has 10 to 1, 20 to 5 and 10 over it; B 7 to 2 and 13 over
     * it; C has no value in 1, and 5 in all. */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series,
                                 "1@a:10,5@a:30,+Inf@a:40,2@b:7,+Inf@b:20,1@c:x,+Inf@c:5",
                                 "name", cumulative), errbuf);
    hm = def.im.heatmap;
    EXPECT_EQ_INT(4, hm->rows);
    EXPECT_EQ_STR("1", hm->labels[0]);
    EXPECT_EQ_STR("2", hm->labels[1]);
    EXPECT_EQ_STR("5", hm->labels[2]);
    EXPECT_EQ_STR("+Inf", hm->labels[3]);
    for (size_t col = 0; col < hm->cols; col++) {
        EXPECT_EQ_DOUBLE(10.0, cell(&def, 0, col));
        EXPECT_EQ_DOUBLE(7.0, cell(&def, 1, col));
        EXPECT_EQ_DOUBLE(20.0, cell(&def, 2, col));
        EXPECT_EQ_DOUBLE(28.0, cell(&def, 3, col));
    }
    reset(&def, &series);
    /* the order of the series and of their labels is not of the histogram */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series,
                                 "+Inf@b:20,5@a:30,2@b:7,+Inf@a:40,1@a:10", "name", cumulative),
                      errbuf);
    EXPECT_EQ_DOUBLE(10.0, cell(&def, 0, 0));
    EXPECT_EQ_DOUBLE(7.0, cell(&def, 1, 0));
    EXPECT_EQ_DOUBLE(20.0, cell(&def, 2, 0));
    EXPECT_EQ_DOUBLE(23.0, cell(&def, 3, 0));
    reset(&def, &series);

    /* names that are not numbers: the first one is at the top */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "web:1,db:x,api:3", "name",
                                 "  color:\n    min: 0\n    max: 4\n"), errbuf);
    hm = def.im.heatmap;
    EXPECT_EQ_INT(3, hm->rows);
    EXPECT_EQ_STR("web", hm->labels[0]);
    EXPECT_EQ_STR("api", hm->labels[2]);
    OK(!hm->label_at_edge);
    OK(isnan(cell(&def, 1, 0)));
    EXPECT_EQ_DOUBLE(4.0, hm->color_max);
    EXPECT_EQ_INT(0, draw(&def, &series));
    reset(&def, &series);

    /* the same number written in other ways is the same row */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "1:2,1.0:3,+Inf:5,1e0:1,inf:1", "name",
                                 "    cumulative: true\n"), errbuf);
    hm = def.im.heatmap;
    EXPECT_EQ_INT(2, hm->rows);
    EXPECT_EQ_STR("1", hm->labels[0]);
    EXPECT_EQ_STR("+Inf", hm->labels[1]);
    EXPECT_EQ_DOUBLE(6.0, cell(&def, 0, 0));
    OK(isnan(cell(&def, 1, 0)));
    reset(&def, &series);

    /* numbers and names: the numbers are below, in their order, and they are not
     * cumulative, as the names are not buckets */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "other:3,+Inf:10,0.005:1,0.5:4", "name",
                                 "    cumulative: true\n"), errbuf);
    hm = def.im.heatmap;
    EXPECT_EQ_INT(4, hm->rows);
    EXPECT_EQ_STR("0.005", hm->labels[0]);
    EXPECT_EQ_STR("0.5", hm->labels[1]);
    EXPECT_EQ_STR("+Inf", hm->labels[2]);
    EXPECT_EQ_STR("other", hm->labels[3]);
    OK(!hm->label_at_edge);
    EXPECT_EQ_DOUBLE(4.0, cell(&def, 1, 0));
    EXPECT_EQ_DOUBLE(10.0, cell(&def, 2, 0));
    EXPECT_EQ_INT(0, draw(&def, &series));
    reset(&def, &series);

    /* the series do not have the label */
    EXPECT_EQ_INT(-1, heatmap(&def, &series, "a:1,b:2", "other", ""));
    reset(&def, &series);

    /* Without label the values of the series are counted in buckets with a round size */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:1,b:2,c:2,d:18,e:x",  NULL,
                                 "  buckets:\n    count: 4\n"), errbuf);
    hm = def.im.heatmap;
    EXPECT_EQ_INT(4, hm->rows);
    EXPECT_EQ_DOUBLE(0.0, hm->bounds[0]);
    EXPECT_EQ_DOUBLE(5.0, hm->bounds[1]);
    EXPECT_EQ_DOUBLE(20.0, hm->bounds[4]);
    EXPECT_EQ_DOUBLE(3.0, cell(&def, 0, 0));
    OK(isnan(cell(&def, 1, 0)));
    EXPECT_EQ_DOUBLE(1.0, cell(&def, 3, 2));
    EXPECT_EQ_INT(0, draw(&def, &series));
    /* the axis has the limits of the buckets */
    EXPECT_EQ_DOUBLE(0.0, def.im.minval);
    EXPECT_EQ_DOUBLE(20.0, def.im.maxval);
    reset(&def, &series);

    /* the round limits have a quarter more of the buckets at most */
    static const struct { const char *values; int count; int most; } counts[] = {
        {"a:3,b:6", 1, 2}, {"a:9,b:11", 1, 2}, {"a:1,b:2,c:18", 1, 2}, {"a:0.3,b:9.7", 2, 3},
        {"a:1,b:2,c:18", 20, 25}, {"a:-7,b:1013", 20, 25}, {"a:5,b:5", 1, 2},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(counts); i++) {
        char options[64];
        ssnprintf(options, sizeof(options), "  buckets:\n    count: %d\n", counts[i].count);
        EXPECT_EQ_INT_STR(0, heatmap(&def, &series, counts[i].values, NULL, options), errbuf);
        hm = def.im.heatmap;
        OK1((hm->rows >= 1) && ((int)hm->rows <= counts[i].most), counts[i].values);
        EXPECT_EQ_INT(0, draw(&def, &series));
        reset(&def, &series);
    }

    /* with limits the buckets are between them, and what is out is not counted */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:1,b:2,c:7,d:18", NULL,
                                 "  buckets:\n    count: 2\n"
                                 "  axis:\n    left:\n      min: 0\n      max: 8\n"
                                 "  cells:\n    show-zero: true\n"), errbuf);
    hm = def.im.heatmap;
    EXPECT_EQ_INT(2, hm->rows);
    EXPECT_EQ_DOUBLE(4.0, hm->bounds[1]);
    EXPECT_EQ_DOUBLE(2.0, cell(&def, 0, 0));
    EXPECT_EQ_DOUBLE(1.0, cell(&def, 1, 0));
    reset(&def, &series);

    /* a logarithmic axis, and no data at all */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:1,b:10,c:1000,d:0", NULL,
                                 "  buckets:\n    count: 3\n"
                                 "  axis:\n    left:\n      scale: log\n"), errbuf);
    hm = def.im.heatmap;
    EXPECT_EQ_INT(3, hm->rows);
    EXPECT_EQ_DOUBLE(1.0, hm->bounds[0]);
    EXPECT_EQ_DOUBLE(1000.0, hm->bounds[3]);
    EXPECT_EQ_DOUBLE(1.0, cell(&def, 0, 0));
    EXPECT_EQ_DOUBLE(1.0, cell(&def, 1, 0));
    EXPECT_EQ_DOUBLE(1.0, cell(&def, 2, 0));
    EXPECT_EQ_INT(0, draw(&def, &series));
    reset(&def, &series);

    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:x", NULL, ""), errbuf);
    EXPECT_EQ_INT(0, def.im.heatmap->rows);
    /* buckets without data keep the axis with its grid: they are not rows with names */
    int draw_y_grid = def.im.draw_y_grid;
    int unitslength = def.im.unitslength;
    EXPECT_EQ_INT(0, draw(&def, &series));
    OK(!def.im.heatmap->named_rows);
    EXPECT_EQ_INT(draw_y_grid, def.im.draw_y_grid);
    EXPECT_EQ_INT(unitslength, def.im.unitslength);
    reset(&def, &series);
    /* and in a logarithmic axis, that has no zero */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:x", NULL,
                                 "  axis:\n    left:\n      scale: log\n"), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(1.0, def.im.minval);
    EXPECT_EQ_DOUBLE(10.0, def.im.maxval);
    reset(&def, &series);
    /* rows with names without data are rows with names */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:x", "name", ""), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    OK(def.im.heatmap->named_rows);
    EXPECT_EQ_INT(1, def.im.heatmap->labels_width);
    EXPECT_EQ_INT(1, def.im.draw_y_grid);   /* the drawing is without it, not the image */
    reset(&def, &series);

    /* The rows with names are drawn without the logarithmic axis, that the image keeps
     * for buckets. A definition with both is an error of its check, that said nothing:
     * one that is not checked again is drawn as it was. */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:1,b:2", "name", ""), errbuf);
    CHECK_ZERO(graph_def_set(&def, "logarithmic", "true", errbuf));
    EXPECT_EQ_INT(-1, graph_def_check(&def, errbuf));
    OK1(strstr(errbuf, "'axis.left.scale' can not be together with 'buckets.label'") != NULL,
        errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
    OK(def.im.heatmap->named_rows);
    EXPECT_EQ_INT(1, def.im.logarithmic);
    graph_series_reset(&series);
    free(def.heatmap.label);
    def.heatmap.label = NULL;
    const graph_source_t source = {.query = fake_query};
    CHECK_ZERO(graph_def_check(&def, errbuf));
    CHECK_ZERO(graph_def_resolve(&def, &source, &series, errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    EXPECT_EQ_INT(1, def.im.logarithmic);
    OK(def.im.heatmap->bounds != NULL);
    reset(&def, &series);

    /* the rounding errors of the round limits do not leave out the least and the
     * greatest values: floor(46.66 / 0.02) * 0.02 is 46.660000000000004 */
    static const struct { const char *values; int count; } edges[] = {
        {"a:46.66,b:46.91", 15}, {"a:-84.6,b:-83.6", 39},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(edges); i++) {
        char options[64];
        ssnprintf(options, sizeof(options), "  buckets:\n    count: %d\n", edges[i].count);
        EXPECT_EQ_INT_STR(0, heatmap(&def, &series, edges[i].values, NULL, options), errbuf);
        hm = def.im.heatmap;
        double counted = 0;
        for (size_t row = 0; row < hm->rows; row++) {
            if (!isnan(cell(&def, row, 0)))
                counted += cell(&def, row, 0);
        }
        OK1(counted == 2.0, edges[i].values);
        reset(&def, &series);
    }

    return 0;
}

/* The metric "st" of the hosts in "HOST=CODES HOST=CODES ...": a letter for every step,
 * the state U, D or W, or - when none is active, or x without samples */
static mql_value_t *state_query(void *data, const graph_query_t *query, char *err)
{
    static const struct { char code; const char *name; } states[] = {
        {'U', "UP"}, {'D', "DOWN"}, {'W', "WAIT"},
    };
    const char *label = data;
    size_t num = (size_t)(query->end - query->start) / query->step + 1;
    err[0] = '\0';

    mql_value_t *value = mql_value_series();
    char text[256];
    sstrncpy(text, query->query, sizeof(text));
    char *save = NULL;
    for (char *host = strtok_r(text, " ", &save); host != NULL; host = strtok_r(NULL, " ", &save)) {
        char *codes = strchr(host, '=');
        *codes++ = '\0';
        for (size_t s = 0; s < STATIC_ARRAY_SIZE(states); s++) {
            mql_timeseries_t *ts = calloc(1, sizeof(*ts));
            ts->name = strdup("st");
            label_set_add(&ts->labels, true, "host", host);
            label_set_add(&ts->labels, true, "zone", host[0] == 'a' ? "eu" : "us");
            label_set_add(&ts->labels, true, label, states[s].name);
            ts->num = num;
            ts->value = calloc(num, sizeof(double));
            ts->valid = mql_bitmap_alloc(num);
            for (size_t i = 0; (i < num) && (codes[i] != '\0'); i++) {
                ts->value[i] = codes[i] == states[s].code ? 1 : 0;
                if (codes[i] != 'x')
                    mql_bitmap_set(ts->valid, i);
            }
            mql_timeseries_set_append(&value->series, ts);
        }
    }
    return value;
}

/* The graph of the hosts, with steps of 10 minutes in an hour */
static int states(graph_def_t *def, graph_series_t *series, const char *query, char *label,
                  const char *options)
{
    const graph_source_t source = {.query = state_query, .data = label};
    char text[512];
    ssnprintf(text, sizeof(text), "start: 1700000000\nend: 1700003600\nstep: 10m\n"
                                  "state-timeline:\n  query: \"%s\"\n%s", query, options);
    graph_def_init(def);
    *series = (graph_series_t){0};
    if ((graph_def_parse(def, text, NULL, errbuf) != 0) || (graph_def_check(def, errbuf) != 0) ||
        (graph_def_resolve(def, &source, series, errbuf) != 0))
        return -1;
    return graph_def_build(def, series, errbuf);
}

/* The states of a row, by the first letter of their name */
static const char *row_of(const graph_def_t *def, size_t row)
{
    static char text[64];
    const graph_states_t *st = def->im.states;
    size_t col = 0;
    for (; col < st->cols; col++) {
        int cell = st->cells[row * st->cols + col];
        text[col] = cell < 0 ? '-' : st->states[cell][0];
    }
    text[col] = '\0';
    return text;
}

/* Gauges "HOST=DIGITS ...": a value for every step, or x without samples. "ramp" has other
 * value in every step. */
static mql_value_t *gauge_query(__attribute__((unused)) void *data, const graph_query_t *query,
                                char *err)
{
    size_t num = (size_t)(query->end - query->start) / query->step + 1;
    err[0] = '\0';

    mql_value_t *value = mql_value_series();
    char text[256];
    sstrncpy(text, query->query, sizeof(text));
    char *save = NULL;
    for (char *host = strtok_r(text, " ", &save); host != NULL; host = strtok_r(NULL, " ", &save)) {
        char *codes = strchr(host, '=');
        if (codes != NULL)
            *codes++ = '\0';
        mql_timeseries_t *ts = calloc(1, sizeof(*ts));
        ts->name = strdup("up");
        label_set_add(&ts->labels, true, "host", host);
        ts->num = num;
        ts->value = calloc(num, sizeof(double));
        ts->valid = mql_bitmap_alloc(num);
        for (size_t i = 0; (i < num) && ((codes == NULL) || (codes[i] != '\0')); i++) {
            ts->value[i] = codes == NULL ? (double)i : codes[i] - '0';
            if ((codes == NULL) || (codes[i] != 'x'))
                mql_bitmap_set(ts->valid, i);
        }
        mql_timeseries_set_append(&value->series, ts);
    }
    return value;
}

DEF_TEST(state_timeline)
{
    graph_def_t def;
    graph_series_t series;

    /* the label of the states is the name of the metric, and the first row the one at the top */
    EXPECT_EQ_INT_STR(0, states(&def, &series, "a=UUDDUU b=DxxU-U", "st", ""), errbuf);
    const graph_states_t *st = def.im.states;
    EXPECT_EQ_INT(2, (int)st->rows);
    EXPECT_EQ_INT(6, (int)st->cols);
    EXPECT_EQ_STR("b us", st->labels[0]);
    EXPECT_EQ_STR("a eu", st->labels[1]);
    EXPECT_EQ_INT(4, st->labels_width);
    EXPECT_EQ_STR("D--U-U", row_of(&def, 0));
    EXPECT_EQ_STR("UUDDUU", row_of(&def, 1));
    /* WAIT is never active: it is not in the legend */
    EXPECT_EQ_INT(2, (int)st->states_num);
    EXPECT_EQ_STR("DOWN", st->states[0]);
    EXPECT_EQ_STR("UP", st->states[1]);
    EXPECT_EQ_INT(3, (int)def.im.items_num);
    EXPECT_EQ_INT(GF_STATE, def.im.items[1].gf);
    OK(xvg_color_to_rgba32(&st->colors[0]) != xvg_color_to_rgba32(&st->colors[1]));
    uint32_t up = xvg_color_to_rgba32(&st->colors[1]);
    EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
    /* it is built again with the same series, that are not taken */
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_STR("UUDDUU", row_of(&def, 1));
    reset(&def, &series);

    /* the color of a state does not depend on the ones that are active */
    EXPECT_EQ_INT_STR(0, states(&def, &series, "a=UUUUUU", "st", ""), errbuf);
    OK(xvg_color_to_rgba32(&def.im.states->colors[0]) == up);
    /* a single row has the name of the metric */
    EXPECT_EQ_STR("st", def.im.states->labels[0]);
    reset(&def, &series);

    /* order, colors and names of the rows */
    EXPECT_EQ_INT_STR(0, states(&def, &series, "a=UDWUUU a2=WWWWWW", "st",
                                "  state:\n    order:\n      - WAIT\n      - UP\n"
                                "  colors:\n    UP: \"#00ff00\"\n"
                                "  rows:\n    legend: \"{{host}}\"\n"), errbuf);
    st = def.im.states;
    EXPECT_EQ_STR("a2", st->labels[0]);
    EXPECT_EQ_STR("a", st->labels[1]);
    EXPECT_EQ_STR("WAIT", st->states[0]);
    EXPECT_EQ_STR("UP", st->states[1]);
    EXPECT_EQ_STR("DOWN", st->states[2]);
    OK(xvg_color_to_rgba32(&st->colors[1]) == xvg_color_to_rgba32(&(xvg_color_t){0, 1, 0, 1}));
    EXPECT_EQ_STR("UDWUUU", row_of(&def, 1));
    reset(&def, &series);

    /* two rows with the same name have what makes them different */
    EXPECT_EQ_INT_STR(0, states(&def, &series, "a=UUUUUU a2=DDDDDD b=UUUUUU", "st",
                                "  rows:\n    legend: \"{{zone}}\"\n"), errbuf);
    st = def.im.states;
    EXPECT_EQ_INT(3, (int)st->rows);
    EXPECT_EQ_STR("us", st->labels[0]);
    EXPECT_EQ_STR("eu (a2)", st->labels[1]);
    EXPECT_EQ_STR("eu (a)", st->labels[2]);
    reset(&def, &series);

    /* the states in other label */
    EXPECT_EQ_INT(-1, states(&def, &series, "a=UUUUUU", "state", ""));
    OK(strstr(errbuf, "do not have a label with the name of their metric") != NULL);
    OK(def.im.states == NULL);
    reset(&def, &series);
    EXPECT_EQ_INT_STR(0, states(&def, &series, "a=UDUUUU", "state",
                                "  state:\n    label: state\n"), errbuf);
    EXPECT_EQ_STR("UDUUUU", row_of(&def, 0));
    reset(&def, &series);
    EXPECT_EQ_INT(-1, states(&def, &series, "a=UUUUUU", "st", "  state:\n    label: other\n"));
    EXPECT_EQ_STR("the series of the state timeline do not have the label 'other'", errbuf);
    reset(&def, &series);

    /* without samples, or without series, there is no data; a row without active state is
     * a row that is empty */
    static const struct { const char *query; int rows; int no_data; } empty[] = {
        {"a=xxxxxx", 0, 1}, {" ", 0, 1}, {"a=------", 1, 0},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(empty); i++) {
        EXPECT_EQ_INT_STR(0, states(&def, &series, empty[i].query, "st", ""), errbuf);
        EXPECT_EQ_INT(empty[i].rows, (int)def.im.states->rows);
        EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
        EXPECT_EQ_INT(empty[i].no_data, def.im.no_data);
        reset(&def, &series);
    }

    /* the values of a gauge are the states: each series is a row */
    const char *gauge = "  state:\n    values:\n      0: DOWN\n      1: UP\n      2: DOWN\n";
    const graph_source_t source = {.query = gauge_query};
    static const struct { const char *query; const char *rows[2]; const char *labels[2]; } gauges[] = {
        {"a=0110x2 b=111111", {"UUUUUU", "DUUD-D"}, {"b", "a"}},
        /* a value without name has its number, and a series without samples an empty row */
        {"a=0171x1 b=xxxxxx", {"------", "DU7U-U"}, {"b", "a"}},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(gauges); i++) {
        char text[512];
        ssnprintf(text, sizeof(text), "start: 1700000000\nend: 1700003600\nstep: 10m\n"
                                      "state-timeline:\n  query: \"%s\"\n%s%s", gauges[i].query, gauge,
                                      i == 1 ? "  rows:\n    legend: \"{{host}}\"\n" : "");
        graph_def_init(&def);
        CHECK_ZERO(graph_def_parse(&def, text, NULL, errbuf));
        CHECK_ZERO(graph_def_check(&def, errbuf));
        EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
        EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
        st = def.im.states;
        EXPECT_EQ_INT(2, (int)st->rows);
        for (size_t row = 0; row < 2; row++) {
            EXPECT_EQ_STR(gauges[i].labels[row], st->labels[row]);
            EXPECT_EQ_STR(gauges[i].rows[row], row_of(&def, row));
        }
        EXPECT_EQ_STR("DOWN", st->states[0]);
        EXPECT_EQ_STR("UP", st->states[1]);
        EXPECT_EQ_INT(i == 0 ? 2 : 3, (int)st->states_num);
        EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
        /* the rows with the same name */
        if (i == 0) {
            graph_series_reset(&series);
            CHECK_ZERO(graph_def_elem_set(&def.elems[0], "legend", "x", errbuf));
            CHECK_ZERO(graph_def_resolve(&def, &source, &series, errbuf));
            CHECK_ZERO(graph_def_build(&def, &series, errbuf));
            EXPECT_EQ_STR("x (b)", def.im.states->labels[0]);
        }
        reset(&def, &series);
    }

    /* a gauge that is not of states */
    graph_def_init(&def);
    char many[512];
    ssnprintf(many, sizeof(many), "start: 1700000000\nend: 1700003600\nstep: 10s\n"
                                  "state-timeline:\n  query: ramp\n%s", gauge);
    CHECK_ZERO(graph_def_parse(&def, many, NULL, errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT(-1, graph_def_resolve(&def, &source, &series, errbuf));
    OK(strstr(errbuf, "more than 100 different values") != NULL);
    reset(&def, &series);

    /* more rows than pixels, and a scale of colors */
    EXPECT_EQ_INT_STR(0, states(&def, &series, "a=UDWUUU b=UUUUUU c=DDDDDD d=UUUUUU e=WWWWWW "
                                "f=UUUUUU g=UUUUUU h=UUUUUU i=UUUUUU j=UUUUUU k=UUUUUU l=UUUUUU",
                                "st", "  palette: blues\n"), errbuf);
    CHECK_ZERO(graph_def_set(&def, "height", "10", errbuf));
    EXPECT_EQ_INT(12, (int)def.im.states->rows);
    EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
    EXPECT_EQ_INT(10, (int)def.im.ysize);
    reset(&def, &series);

    return 0;
}

/* A time that is not a date has no lines of the grid */
DEF_TEST(time_grid_out_of_range)
{
    /* the last milliseconds are a date of the year 292277026, and the day after them is
     * not a time */
    graph_ms_t huge = INT64_MAX;
    graph_ms_t first = graph_time_grid_first(huge, TMT_DAY, 1, 1);
    OK((first == GRAPH_MS_NONE) || (first <= huge));
    EXPECT_EQ_INT64(GRAPH_MS_NONE, graph_time_grid_next(huge, TMT_DAY, 1, 1));
    EXPECT_EQ_INT64(GRAPH_MS_NONE, graph_time_grid_next(huge - 5, TMT_MILLISECOND, 10, 1));
    first = graph_time_grid_first(huge, TMT_HOUR, 1, 0);
    OK((first == GRAPH_MS_NONE) || (first <= huge));
    EXPECT_EQ_INT64(GRAPH_MS_NONE, graph_time_grid_next(huge, TMT_HOUR, 1, 0));
    first = graph_time_grid_first(-huge, TMT_SECOND, 1, 1);
    OK((first == GRAPH_MS_NONE) || (first <= -huge));
    return 0;
}

/* These formats are given to printf with the prefix and the unit */
DEF_TEST(axis)
{
    static const struct { const char *name; const char *value; const char *elem; } cases[] = {
        {"left-axis-format", "%5.1lf%s", "line a:5"},
        {"left-axis-format", "%5.1lf%s", "line a:5000"},
        {"left-axis-format", "%.0lf", "line a:5000000"},
        {"right-axis", "2:0", "line a:5000"},
        {"alt-y-grid", "true", "line a:5000"},
        {"logarithmic", "true", "line a:5000"},
        {"graph-render-mode", "mono", "line a:5000"},
        {"font-render-mode", "mono", "line a:5000"},
        {"unit", "percent", "line a:50 stats=avg"},
        {"unit", "bytes/s", "line a:5000 stats=avg"},
        {"unit", "none", "line a:5000 stats=avg"},
        {"unit-text", "req/s", "band 10: ;line a:5000"},
    };

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        const graph_source_t source = {.query = fake_query};
        graph_def_t def;
        graph_series_t series = {0};
        char elems[128];
        sstrncpy(elems, cases[i].elem, sizeof(elems));

        CHECK_ZERO(graph_def_init(&def));
        char *save = NULL;
        for (char *str = strtok_r(elems, ";", &save); str != NULL;
             str = strtok_r(NULL, ";", &save)) {
            char *args[3] = {strtok(str, " "), strtok(NULL, " "), strtok(NULL, " ")};
            graph_elem_t *elem = graph_def_elem_append(&def, args[0], args[1], errbuf);
            CHECK_NOT_NULL(elem);
            if (args[2] != NULL)
                CHECK_ZERO(graph_def_elem_set(elem, "stats", strchr(args[2], '=') + 1, errbuf));
        }
        CHECK_ZERO(graph_def_set(&def, cases[i].name, cases[i].value, errbuf));
        CHECK_ZERO(graph_def_check(&def, errbuf));
        CHECK_ZERO(graph_def_resolve(&def, &source, &series, errbuf));
        EXPECT_EQ_INT_STR(0, draw(&def, &series), cases[i].value);

        for (long n = 0; n < def.im.items_num; n++) {
            const graph_item_t *item = &def.im.items[n];
            if (item->gf != GF_GPRINT)
                continue;
            static const char *const expected[] = {"Avg  50.00%", "Avg   4.88 kB/s", "Avg 5000.00"};
            EXPECT_EQ_STR(expected[i - 8], item->text);
        }
        reset(&def, &series);
    }

    return 0;
}

/* Colors of the image without the antialias */
static size_t count_colors(const char *graph_mode, const char *font_mode)
{
    graph_def_t def;
    graph_series_t series;
    uint32_t colors[512];
    size_t num = 0;

    if (resolve(&def, &series, "line a:1", NULL) != 0)
        return 0;
    graph_def_set(&def, "slope-mode", "true", errbuf);
    graph_def_set(&def, "graph-render-mode", graph_mode, errbuf);
    graph_def_set(&def, "font-render-mode", font_mode, errbuf);
    /* a diagonal */
    for (size_t i = 0; i < series.ptr[0].num; i++)
        series.ptr[0].data[i] = (double)i;

    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);
    if (graph_def_build(&def, &series, errbuf) == 0) {
        xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
        const unsigned char *data = xvg_surface_get_data(surface);
        for (int y = 0; y < xvg_surface_get_height(surface); y++) {
            for (int x = 0; x < xvg_surface_get_width(surface); x++) {
                uint32_t color = 0;
                memcpy(&color, data + y * xvg_surface_get_stride(surface) + 4 * x, 4);
                size_t i = 0;
                while ((i < num) && (colors[i] != color))
                    i++;
                if ((i == num) && (num < STATIC_ARRAY_SIZE(colors)))
                    colors[num++] = color;
            }
        }
        xvg_surface_destroy(surface);
    }
    xvg_font_face_cache_destroy(cache);
    reset(&def, &series);
    return num;
}

DEF_TEST(render_modes)
{
    size_t normal = count_colors("normal", "normal");
    size_t mono = count_colors("mono", "mono");
    OK(mono > 1);
    OK(mono < normal);
    OK(count_colors("mono", "normal") <= normal);
    return 0;
}

/* Text of the labels of the weeks */
DEF_TEST(week_format)
{
    static const struct { const char *start; bool used; } cases[] = {
        {"1692000000", true},   /* about three months */
        {"1699996400", false},  /* an hour */
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        const graph_source_t source = {.query = fake_query};
        graph_def_t def;
        graph_series_t series = {0};
        CHECK_ZERO(graph_def_init(&def));
        CHECK_ZERO(graph_def_set(&def, "start", cases[i].start, errbuf));
        CHECK_ZERO(graph_def_set(&def, "end", "1700000000", errbuf));
        CHECK_ZERO(graph_def_set(&def, "width", "1000", errbuf));
        CHECK_ZERO(graph_def_set(&def, "week-fmt", "S%V", errbuf));
        CHECK_NOT_NULL(graph_def_elem_append(&def, "line", "a:1", errbuf));
        CHECK_ZERO(graph_def_check(&def, errbuf));
        CHECK_ZERO(graph_def_resolve(&def, &source, &series, errbuf));
        EXPECT_EQ_INT(0, draw(&def, &series));
        EXPECT_EQ_INT(cases[i].used, strcmp(def.im.xlab_user.stst, "S%V") == 0);
        reset(&def, &series);
    }
    return 0;
}

/* A graph of an hour, 600 pixels wide, with these options set after the elements */
static int resolve_with(graph_def_t *def, graph_series_t *series, const char *elems,
                        const char *const options[][2], size_t num)
{
    const graph_source_t source = {.query = fake_query};
    char text[128];
    sstrncpy(text, elems, sizeof(text));

    graph_def_init(def);
    *series = (graph_series_t){0};
    graph_def_set(def, "start", "1700000000", errbuf);
    graph_def_set(def, "end", "1700003600", errbuf);
    const char *type = strtok(text, " ");
    const char *value = strtok(NULL, " ");
    if (graph_def_elem_append(def, type, value, errbuf) == NULL)
        return -1;
    for (size_t i = 0; i < num; i++) {
        if (graph_def_set(def, options[i][0], options[i][1], errbuf) != 0)
            return -1;
    }
    if (graph_def_check(def, errbuf) != 0)
        return -1;
    return graph_def_resolve(def, &source, series, errbuf);
}

/* A grid of time set by hand can not have more lines than pixels: it took forever */
DEF_TEST(time_grid_lines)
{
    static const char *const dense[][2] = {{"x-grid", "second:1:minute:10:minute:10:0:%H:%M"}};
    static const char *const labels[][2] = {{"x-grid", "minute:1:minute:10:second:5:0:%H:%M"}};
    static const char *const fine[][2] = {{"x-grid", "minute:1:minute:10:minute:10:0:%H:%M"}};
    static const char *const none[][2] = {{"x-grid", "second:1:second:1:second:1:0:%S"},
                                          {"x-grid", "none"}};
    graph_def_t def;
    graph_series_t series;

    EXPECT_EQ_INT(-1, resolve_with(&def, &series, "line a:1", dense, 1));
    EXPECT_EQ_STR("the grid of the bottom axis, every 1 seconds, has more lines than the "
                  "600 pixels of the graph", errbuf);
    reset(&def, &series);

    EXPECT_EQ_INT(-1, resolve_with(&def, &series, "line a:1", labels, 1));
    OK(strstr(errbuf, "the labels of the bottom axis, every 5 seconds") != NULL);
    reset(&def, &series);

    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", fine, 1), errbuf);
    EXPECT_EQ_INT(0, draw(&def, &series));
    reset(&def, &series);

    /* without grid it does not matter what it had */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", none, 2), errbuf);
    EXPECT_EQ_INT(0, draw(&def, &series));
    reset(&def, &series);

    return 0;
}

/* The format of an axis of times is not one of printf, also in a logarithmic axis */
DEF_TEST(log_axis_format)
{
    static const char *const timestamp[][2] = {
        {"logarithmic", "true"}, {"right-axis", "1:0"},
        {"right-axis-formatter", "timestamp"}, {"right-axis-format", "%n%H:%M"},
    };
    static const char *const duration[][2] = {
        {"logarithmic", "true"}, {"right-axis", "1:0"},
        {"right-axis-formatter", "duration"}, {"right-axis-format", "%H:%02m"},
    };
    graph_def_t def;
    graph_series_t series;

    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5000", timestamp, 4), errbuf);
    EXPECT_EQ_INT(0, draw(&def, &series));
    reset(&def, &series);

    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5000", duration, 4), errbuf);
    EXPECT_EQ_INT(0, draw(&def, &series));
    reset(&def, &series);

    /* the same image drawn linear and then logarithmic: the prefix of the linear axis,
     * the k of 5000, is not kept in the labels of the other one */
    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a:5000", NULL), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT(1, def.im.viewdigits);
    def.im.logarithmic = 1;
    EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
    EXPECT_EQ_INT(0, def.im.viewdigits);
    EXPECT_EQ_DOUBLE(1.0, def.im.magfact);
    EXPECT_EQ_INT(' ', def.im.symbol);
    reset(&def, &series);

    return 0;
}

static uint32_t pixel(const xvg_surface_t *surface, long x, long y)
{
    uint32_t color = 0;
    memcpy(&color, xvg_surface_get_data(surface) + y * xvg_surface_get_stride(surface) + 4 * x, 4);
    return color;
}

/* What is over the limits of a rigid axis is not drawn out of the graph area */
DEF_TEST(clip)
{
    static const char *const options[][2] = {
        {"lower-limit", "0"}, {"upper-limit", "10"}, {"rigid", "true"},
    };
    graph_def_t def;
    graph_series_t series;

    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "area a:1000", options, 3), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);

    /* without fonts there is no text: the margins have only the background */
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
    CHECK_NOT_NULL(surface);
    const graph_image_t *im = &def.im;
    long middle = im->xorigin + im->xsize / 2;
    long top = im->yorigin - im->ysize;
    uint32_t background = pixel(surface, im->xorigin / 2, im->yorigin - im->ysize / 2);
    OK(top > 8);
    OK(pixel(surface, middle, im->yorigin - im->ysize / 2) != background);
    EXPECT_EQ_UINT64(background, pixel(surface, middle, top / 2));
    EXPECT_EQ_UINT64(background, pixel(surface, middle, top - 4));
    xvg_surface_destroy(surface);
    xvg_font_face_cache_destroy(cache);
    reset(&def, &series);

    return 0;
}

/* The grid of time in seconds, -1 if it can not be made */
static time_t grid_first_s(time_t start, tmt_t unit, long step, int utc)
{
    graph_ms_t first = graph_time_grid_first(S(start), unit, step, utc);
    return first == GRAPH_MS_NONE ? -1 : (time_t)(first / 1000);
}

static time_t grid_next_s(time_t current, tmt_t unit, long step, int utc)
{
    graph_ms_t next = graph_time_grid_next(S(current), unit, step, utc);
    return next == GRAPH_MS_NONE ? -1 : (time_t)(next / 1000);
}

static time_t local_time(int year, int mon, int mday, int hour)
{
    struct tm tm = {.tm_year = year - 1900, .tm_mon = mon - 1, .tm_mday = mday, .tm_hour = hour,
                    .tm_isdst = -1};
    return mktime(&tm);
}

/* The lines of the grid stay at the same hours of the clock when the daylight saving
 * time starts or ends */
DEF_TEST(time_grid_dst)
{
    /* the last Sunday of March at 2:00 and the last one of October at 3:00 */
    setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
    tzset();

    static const struct { int mon; int mday; } changes[] = {{10, 24}, {3, 28}};
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(changes); i++) {
        time_t start = local_time(2026, changes[i].mon, changes[i].mday, 12);
        struct tm tm;

        /* every six hours, and every day */
        time_t ti = grid_first_s(start, TMT_HOUR, 6, 0);
        EXPECT_EQ_INT64((int64_t)start, (int64_t)ti);
        for (int n = 0; n < 12; n++) {
            time_t next = grid_next_s(ti, TMT_HOUR, 6, 0);
            OK(next > ti);
            ti = next;
            localtime_r(&ti, &tm);
            EXPECT_EQ_INT(0, tm.tm_hour % 6);
            EXPECT_EQ_INT(0, tm.tm_min);
        }
        localtime_r(&ti, &tm);
        EXPECT_EQ_INT(changes[i].mday + 3, tm.tm_mday);
        EXPECT_EQ_INT(12, tm.tm_hour);

        ti = grid_first_s(start, TMT_DAY, 1, 0);
        for (int n = 0; n < 4; n++) {
            localtime_r(&ti, &tm);
            EXPECT_EQ_INT(changes[i].mday + n, tm.tm_mday);
            EXPECT_EQ_INT(0, tm.tm_hour);
            ti = grid_next_s(ti, TMT_DAY, 1, 0);
        }

        /* every hour and every minute the grid goes on, without going back */
        ti = grid_first_s(start, TMT_HOUR, 1, 0);
        for (int n = 0; n < 48; n++) {
            time_t next = grid_next_s(ti, TMT_HOUR, 1, 0);
            OK(next > ti);
            OK(next - ti <= 2 * 3600);
            ti = next;
        }
        OK(ti >= start + 47 * 3600);
        OK(ti <= start + 49 * 3600);

        /* the day of the change has a line every hour: 23 or 25 lines, as its hours */
        ti = local_time(2026, changes[i].mon, changes[i].mday + 1, 0);
        time_t day_end = local_time(2026, changes[i].mon, changes[i].mday + 2, 0);
        int lines = 0;
        while (ti < day_end) {
            time_t next = grid_next_s(ti, TMT_HOUR, 1, 0);
            EXPECT_EQ_INT64((int64_t)ti + 3600, (int64_t)next);
            ti = next;
            lines++;
        }
        EXPECT_EQ_INT(changes[i].mon == 10 ? 25 : 23, lines);

        ti = local_time(2026, changes[i].mon, changes[i].mday + 1, 0);
        for (int n = 0; n < 6 * 60; n++) {
            time_t next = grid_next_s(ti, TMT_MINUTE, 1, 0);
            EXPECT_EQ_INT64((int64_t)ti + 60, (int64_t)next);
            ti = next;
        }
    }

    /* the daylight saving time starts at midnight: the 29th of March starts at 01:00, and
     * the next days at 00:00 */
    setenv("TZ", "AAA3BBB,M3.5.0/0,M10.5.0/1", 1);
    tzset();
    time_t ti = grid_first_s(local_time(2026, 3, 27, 12), TMT_DAY, 1, 0);
    static const int day_hours[] = {0, 0, 1, 0, 0};
    for (size_t n = 0; n < STATIC_ARRAY_SIZE(day_hours); n++) {
        struct tm tm;
        localtime_r(&ti, &tm);
        EXPECT_EQ_INT(27 + (int)n, tm.tm_mday);
        EXPECT_EQ_INT(day_hours[n], tm.tm_hour);
        ti = grid_next_s(ti, TMT_DAY, 1, 0);
    }

    unsetenv("TZ");
    tzset();
    return 0;
}

/* The labels of the left axis have the place that they need */
DEF_TEST(axis_labels_width)
{
    static const char *const none[][2] = {{"unit", "none"}};
    static const char *const fixed[][2] = {{"unit", "none"}, {"units-length", "6"}};
    graph_def_t def;
    graph_series_t series;

    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);
    graph_def_init(&def);
    const text_prop_t *prop = &def.im.text_prop[TEXT_PROP_AXIS];
    float digit = graph_text_width(cache, prop->font, prop->size, "0");
    graph_def_reset(&def);
    if (!(digit > 0)) {
        printf("# there are no fonts: the width of the labels is not tested\n");
        xvg_font_face_cache_destroy(cache);
        return 0;
    }

    /* short labels have the default place */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5", none, 1), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    xvg_surface_destroy(graph_def_draw(&def, cache, false, errbuf));
    long xorigin = def.im.xorigin;
    reset(&def, &series);

    /* 4000000000 has ten digits */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:4000000000", none, 1), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    int unitslength = def.im.unitslength;
    xvg_surface_destroy(graph_def_draw(&def, cache, false, errbuf));
    OK(def.im.xorigin > xorigin);
    OK((float)def.im.xorigin >= 10 * digit);
    EXPECT_EQ_INT(unitslength, def.im.unitslength);
    long wide = def.im.xorigin;
    /* and the same place when it is drawn again */
    xvg_surface_destroy(graph_def_draw(&def, cache, false, errbuf));
    EXPECT_EQ_INT((int)wide, (int)def.im.xorigin);
    reset(&def, &series);

    /* a width set by hand is not changed */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:4000000000", fixed, 2), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    xvg_surface_destroy(graph_def_draw(&def, cache, false, errbuf));
    EXPECT_EQ_INT((int)xorigin, (int)def.im.xorigin);
    reset(&def, &series);

    xvg_font_face_cache_destroy(cache);
    return 0;
}

/* An image can be drawn several times, and it is the same image */
DEF_TEST(draw_again)
{
    static const char *const options[][2] = {
        {"full-size-mode", "true"}, {"width", "500"}, {"height", "250"}, {"title", "again"},
        {"start", "1699900000"},
    };
    graph_def_t def;
    graph_series_t series;

    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:4321", options, 5), errbuf);
    CHECK_ZERO(graph_def_elem_set(&def.elems[0], "stats", "avg max", errbuf));
    CHECK_ZERO(graph_def_elem_set(&def.elems[0], "stats-format", "%6.2lf%S", errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);

    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);

    xvg_surface_t *first = graph_def_draw(&def, cache, false, errbuf);
    CHECK_NOT_NULL(first);
    const graph_image_t *im = &def.im;
    long xsize = im->xsize;
    long ysize = im->ysize;
    double maxval = im->maxval;
    char texts[512] = "";
    for (long i = 0; i < im->items_num; i++)
        ssnprintf(texts + strlen(texts), sizeof(texts) - strlen(texts), "[%s]", im->items[i].text);
    EXPECT_EQ_INT(500, (int)im->ximg);
    EXPECT_EQ_INT(250, (int)im->yimg);
    OK((xsize < 500) && (ysize < 250));
    OK(strstr(texts, "[Avg   4.32k][Max   4.32k]") != NULL);

    xvg_surface_t *second = graph_def_draw(&def, cache, false, errbuf);
    CHECK_NOT_NULL(second);
    EXPECT_EQ_INT(500, (int)im->ximg);
    EXPECT_EQ_INT(250, (int)im->yimg);
    EXPECT_EQ_INT((int)xsize, (int)im->xsize);
    EXPECT_EQ_INT((int)ysize, (int)im->ysize);
    EXPECT_EQ_DOUBLE(maxval, im->maxval);
    char again[512] = "";
    for (long i = 0; i < im->items_num; i++)
        ssnprintf(again + strlen(again), sizeof(again) - strlen(again), "[%s]", im->items[i].text);
    EXPECT_EQ_STR(texts, again);
    EXPECT_EQ_INT(0, memcmp(xvg_surface_get_data(first), xvg_surface_get_data(second),
                            (size_t)xvg_surface_get_stride(first) * 250));

    /* resolved again, the step is the one of the width of the image, as the first time */
    unsigned long step = im->step;
    size_t num = series.ptr[0].num;
    const graph_source_t source = {.query = fake_query};
    EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
    EXPECT_EQ_INT((int)step, (int)im->step);
    EXPECT_EQ_INT((int)num, (int)series.ptr[0].num);

    /* another size of the image is the one that is drawn */
    CHECK_ZERO(graph_def_set(&def, "width", "400", errbuf));
    CHECK_ZERO(graph_def_set(&def, "height", "200", errbuf));
    xvg_surface_t *third = graph_def_draw(&def, cache, false, errbuf);
    CHECK_NOT_NULL(third);
    EXPECT_EQ_INT(400, (int)im->ximg);
    EXPECT_EQ_INT(200, (int)im->yimg);

    xvg_surface_destroy(first);
    xvg_surface_destroy(second);
    xvg_surface_destroy(third);
    xvg_font_face_cache_destroy(cache);
    reset(&def, &series);
    return 0;
}

/* A text that is too long is cut between two characters, and it ends with an ellipsis */
DEF_TEST(utf8_cut)
{
    char text[64];

    EXPECT_EQ_INT(5, (int)graph_utf8_chars("se\xc3\xb1""al"));
    EXPECT_EQ_INT(0, (int)graph_utf8_chars(""));
    EXPECT_EQ_INT(5, (int)graph_utf8_cut(text, sizeof(text), "se\xc3\xb1""al", 5));
    EXPECT_EQ_STR("se\xc3\xb1""al", text);
    EXPECT_EQ_INT(4, (int)graph_utf8_cut(text, sizeof(text), "se\xc3\xb1""al", 4));
    EXPECT_EQ_STR("s...", text);
    EXPECT_EQ_INT(6, (int)graph_utf8_cut(text, sizeof(text), "\xc3\xb1\xc3\xb1\xc3\xb1\xc3\xb1"
                                                             "\xc3\xb1\xc3\xb1\xc3\xb1", 6));
    EXPECT_EQ_STR("\xc3\xb1\xc3\xb1\xc3\xb1...", text);
    EXPECT_EQ_INT(0, (int)graph_utf8_cut(text, sizeof(text), "", 5));
    EXPECT_EQ_STR("", text);
    /* a buffer that is too small has whole characters */
    EXPECT_EQ_INT(2, (int)graph_utf8_cut(text, 4, "a\xc3\xb1\xc3\xb1", 10));
    EXPECT_EQ_STR("a\xc3\xb1", text);

    /* the names of the rows of a heatmap: 24 characters, that can be more bytes */
    graph_def_t def;
    graph_series_t series;
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series,
                                 "almac\xc3\xa9n-de-configuraci\xc3\xb3n-n\xc3\xbamero-uno:1,"
                                 "configuraci\xc3\xb3n-n\xc3\xbamero-uno:2,se\xc3\xb1""al:3",
                                 "name", ""), errbuf);
    const graph_heatmap_t *hm = def.im.heatmap;
    EXPECT_EQ_INT(3, (int)hm->rows);
    EXPECT_EQ_STR("se\xc3\xb1""al", hm->labels[0]);
    EXPECT_EQ_STR("configuraci\xc3\xb3n-n\xc3\xbamero-uno", hm->labels[1]);
    EXPECT_EQ_STR("almac\xc3\xa9n-de-configurac...", hm->labels[2]);
    EXPECT_EQ_INT(24, def.im.heatmap->labels_width);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    reset(&def, &series);

    /* a comment of the legend: 200 characters */
    char elems[1024] = "line a:1;comment ";
    for (int i = 0; i < 250; i++)
        sstrncpy(elems + strlen(elems), "\xc3\xb1", sizeof(elems) - strlen(elems));
    char expected[512] = "";
    for (int i = 0; i < 197; i++)
        sstrncpy(expected + strlen(expected), "\xc3\xb1", sizeof(expected) - strlen(expected));
    sstrncpy(expected + strlen(expected), "...\\l", sizeof(expected) - strlen(expected));
    EXPECT_EQ_INT(0, resolve(&def, &series, elems, NULL));
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    int comments = 0;
    for (long i = 0; i < def.im.items_num; i++) {
        if (def.im.items[i].gf == GF_COMMENT) {
            EXPECT_EQ_STR(expected, def.im.items[i].legend);
            comments++;
        }
    }
    EXPECT_EQ_INT(1, comments);
    reset(&def, &series);

    /* the longest comment, of characters of 4 bytes, fits in a legend */
    elems[0] = '\0';
    for (int i = 0; i < 210; i++)
        sstrncpy(elems + strlen(elems), "\xf0\x9f\x98\x80", sizeof(elems) - strlen(elems));
    EXPECT_EQ_INT(0, resolve(&def, &series, "line a:1", NULL));
    CHECK_NOT_NULL(graph_def_elem_append(&def, "comment", elems, errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    for (long i = 0; i < def.im.items_num; i++) {
        if (def.im.items[i].gf == GF_COMMENT) {
            EXPECT_EQ_INT(197 * 4 + 3 + 2, (int)strlen(def.im.items[i].legend));
            EXPECT_EQ_INT(200, (int)graph_utf8_chars(def.im.items[i].legend) - 2);
        }
    }
    reset(&def, &series);

    /* and an element of the image is not of several kilobytes */
    OK(sizeof(graph_item_t) < 2500);

    return 0;
}

/* A locale that writes the numbers with a decimal comma, NULL if there is none */
static const char *comma_locale(void)
{
    static const char *const names[] = {
        "es_ES.UTF-8", "es_ES.utf8", "de_DE.UTF-8", "de_DE.utf8", "fr_FR.UTF-8", "fr_FR.utf8",
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(names); i++) {
        if (setlocale(LC_NUMERIC, names[i]) == NULL)
            continue;
        char number[16];
        snprintf(number, sizeof(number), "%.1f", 0.5);
        if (strcmp(number, "0,5") == 0)
            return names[i];
    }
    setlocale(LC_NUMERIC, "C");
    return NULL;
}

/* The numbers of the templates and of the image have a point, whatever the locale of
 * the program that uses the library is */
/* Only the numbers are of the locale C: the characters and the names of the dates are
 * the ones of the locale of the program */
DEF_TEST(locale_categories)
{
    if (setlocale(LC_ALL, "C.UTF-8") == NULL && setlocale(LC_ALL, "C.utf8") == NULL) {
        printf("# there is no locale C.UTF-8: the categories are not tested\n");
        return 0;
    }
    size_t chars = MB_CUR_MAX;
    OK(chars > 1);

    locale_t before = uselocale((locale_t) 0);
    locale_t old = graph_locale_enter();
    EXPECT_EQ_INT(chars, MB_CUR_MAX);
    EXPECT_EQ_STR(".", localeconv()->decimal_point);
    /* the library calls itself */
    locale_t inner = graph_locale_enter();
    EXPECT_EQ_INT(chars, MB_CUR_MAX);
    graph_locale_leave(inner);
    EXPECT_EQ_INT(chars, MB_CUR_MAX);
    graph_locale_leave(old);
    OK(uselocale((locale_t) 0) == before);
    EXPECT_EQ_INT(chars, MB_CUR_MAX);

    setlocale(LC_ALL, "C");
    return 0;
}

/* The functions of graph.h with an image that is not made by graph_build: they check
 * what they need, and they use the locale C for the numbers */
DEF_TEST(public_api)
{
    graph_image_t im;
    graph_image_init(&im);
    im.xsize = 400;
    im.ysize = 100;

    /* without times */
    EXPECT_EQ_INT(-1, graph_prepare(&im, errbuf));
    EXPECT_EQ_STR("the end 0 ms is not after the start 0 ms", errbuf);

    /* an item with data and without step */
    im.start = S(1700000000);
    im.end = S(1700003600);
    CHECK_ZERO(graph_item_alloc(&im));
    im.items[0].gf = GF_LINE;
    im.items[0].data = calloc(10, sizeof(double));
    im.items[0].data_first = true;
    EXPECT_EQ_INT(-1, graph_prepare(&im, errbuf));
    EXPECT_EQ_STR("the data of the item 1 have no step or no time", errbuf);

    /* without fonts the size of the texts is 0, and they are not drawn */
    im.step = S(360);
    im.items[0].step = S(360);
    EXPECT_EQ_INT_STR(0, graph_size_location(&im, NULL, 1, errbuf), errbuf);
    EXPECT_EQ_INT_STR(0, graph_prepare(&im, errbuf), errbuf);

    /* the base and the grids that are set without graph_build: a step 0 in the grid of
     * days did not end, and the base 0 was a log(0) */
    im.base = 0;
    EXPECT_EQ_INT(-1, graph_prepare(&im, errbuf));
    EXPECT_EQ_STR("the base of the prefixes, 0, is not 1000 or 1024", errbuf);
    im.base = 1024;
    im.ygridstep = 0;
    im.ylabfact = 1;
    EXPECT_EQ_INT(-1, graph_prepare(&im, errbuf));
    OK1(strstr(errbuf, "the grid of the left axis, every 0 ") != NULL, errbuf);
    im.ygridstep = 10;
    im.ylabfact = 0;
    EXPECT_EQ_INT(-1, graph_prepare(&im, errbuf));
    im.ygridstep = NAN;

    im.draw_x_grid = 1;
    im.xlab_user = (xlab_t){.minsec = 1, .gridtm = TMT_DAY, .gridst = 0, .mgridtm = TMT_DAY,
                            .mgridst = 1, .labtm = TMT_DAY, .labst = 1, .stst = (char *)"%d"};
    EXPECT_EQ_INT(-1, graph_prepare(&im, errbuf));
    EXPECT_EQ_STR("invalid grid of the bottom axis: it has no unit or no step", errbuf);
    im.xlab_user.gridst = 1;
    im.xlab_user.labtm = (tmt_t)99;
    EXPECT_EQ_INT(-1, graph_prepare(&im, errbuf));
    EXPECT_EQ_STR("invalid labels of the bottom axis: it has no unit or no step", errbuf);
    im.xlab_user.labtm = TMT_DAY;
    im.xlab_user.stst = NULL;
    EXPECT_EQ_INT(-1, graph_prepare(&im, errbuf));
    EXPECT_EQ_STR("the grid of the bottom axis has no format of its labels", errbuf);
    /* a line every second of an hour in 400 pixels */
    im.xlab_user.stst = (char *)"%H:%M";
    im.xlab_user.gridtm = TMT_SECOND;
    EXPECT_EQ_INT(-1, graph_prepare(&im, errbuf));
    OK1(strstr(errbuf, "every 1 seconds, has more lines than the 400 pixels") != NULL, errbuf);
    im.xlab_user.gridtm = TMT_MINUTE;
    EXPECT_EQ_INT_STR(0, graph_prepare(&im, errbuf), errbuf);
    im.xlab_user.minsec = -1;

    /* the graph area of the drawing is the one of graph_prepare: the values of its
     * pixels were drawn out of their memory in a wider one */
    CHECK_ZERO(graph_prepare(&im, errbuf));
    xvg_surface_t *surface = xvg_surface_image_create(600, 300);
    xvg_canvas_t *canvas = xvg_canvas_create(surface);
    EXPECT_EQ_INT(0, graph_paint(&im, canvas));
    im.xsize = 450;
    EXPECT_EQ_INT(-1, graph_paint(&im, canvas));
    im.xsize = 400;
    EXPECT_EQ_INT(0, graph_paint(&im, canvas));
    xvg_canvas_destroy(canvas);
    xvg_surface_destroy(surface);

    /* a value of the legend of an item that has no data */
    CHECK_ZERO(graph_item_alloc(&im));
    im.items[1].gf = GF_GPRINT;
    im.items[1].vidx = 5;
    EXPECT_EQ_INT(-1, graph_prepare(&im, errbuf));
    EXPECT_EQ_STR("the item 2 has no data", errbuf);
    im.items[1].vidx = 1;
    EXPECT_EQ_INT(-1, graph_prepare(&im, errbuf));
    im.items[1].vidx = 0;
    EXPECT_EQ_INT_STR(0, graph_prepare(&im, errbuf), errbuf);
    im.items_num--;

    /* a logarithmic axis with limits that are not over zero */
    for (size_t i = 0; i < 10; i++)
        im.items[0].data[i] = 5;
    im.logarithmic = 1;
    im.minval_set = -1;
    im.maxval_set = 10;
    im.minval = -1;
    im.maxval = 10;
    im.rigid = 1;
    EXPECT_EQ_INT(-1, graph_prepare(&im, errbuf));
    EXPECT_EQ_STR("the limits of the logarithmic axis, -1 and 10, have to be over zero", errbuf);
    graph_image_free(&im);

    /* a heatmap without resolve has no step */
    graph_def_t def;
    graph_series_t series = {0};
    graph_pairs_t params = {0};
    graph_def_init(&def);
    CHECK_ZERO(graph_def_parse(&def, "heatmap:\n  query: a:1\n", &params, errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT(-1, graph_def_build(&def, &series, errbuf));
    EXPECT_EQ_STR("the series were not resolved: there are no times nor step", errbuf);
    graph_def_reset(&def);

    /* the values of the legend, made in graph_size_location, are not of the locale */
    const char *name = comma_locale();
    if (name == NULL)
        return 0;
    const graph_source_t source = {.query = fake_query};
    graph_def_init(&def);
    int status = graph_def_parse(&def, "start: 1700000000\nend: 1700003600\n"
                                       "timeseries:\n  legend:\n    stats: avg\n"
                                       "  draw:\n    - line: a:0.5\n", &params, errbuf);
    if (status == 0)
        status = graph_def_check(&def, errbuf);
    if (status == 0)
        status = graph_def_resolve(&def, &source, &series, errbuf);
    if (status == 0)
        status = graph_def_build(&def, &series, errbuf);
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    if (status == 0)
        status = graph_size_location(&def.im, cache, 1, errbuf);
    char legend[64] = "";
    for (long i = 0; i < def.im.items_num; i++) {
        if (def.im.items[i].gf == GF_GPRINT)
            sstrncpy(legend, def.im.items[i].text, sizeof(legend));
    }
    xvg_font_face_cache_destroy(cache);
    reset(&def, &series);
    setlocale(LC_NUMERIC, "C");

    EXPECT_EQ_INT_STR(0, status, errbuf);
    EXPECT_EQ_STR("Avg 500.00 m", legend);
    return 0;
}

DEF_TEST(locale)
{
    const char *name = comma_locale();
    if (name == NULL) {
        printf("# there is no locale with a decimal comma: the locale is not tested\n");
        return 0;
    }
    printf("# with the locale %s\n", name);

    graph_def_t def;
    graph_series_t series;
    graph_pairs_t params = {0};
    const graph_source_t source = {.query = fake_query};

    graph_def_init(&def);
    series = (graph_series_t){0};
    int status = graph_def_parse(&def, "start: 1700000000\nend: 1700003600\n"
                                       "timeseries:\n  axis:\n    left:\n      max: 2.5\n"
                                       "  legend:\n    stats: avg\n"
                                       "  draw:\n    - line: a:0.5\n      opacity: 0.5\n"
                                       "    - hrule: 1.5\n", &params, errbuf);
    if (status == 0)
        status = graph_def_check(&def, errbuf);
    if (status == 0)
        status = graph_def_resolve(&def, &source, &series, errbuf);
    if (status == 0)
        status = draw(&def, &series);
    char legend[64] = "";
    for (long i = 0; i < def.im.items_num; i++) {
        if (def.im.items[i].gf == GF_GPRINT)
            sstrncpy(legend, def.im.items[i].text, sizeof(legend));
    }
    double maxval = def.im.maxval_set;
    double opacity = def.elems_num > 0 ? def.elems[0].opacity : 0;
    reset(&def, &series);

    /* the locale of the program is not changed */
    char number[16];
    snprintf(number, sizeof(number), "%.1f", 0.5);
    setlocale(LC_NUMERIC, "C");

    EXPECT_EQ_INT_STR(0, status, errbuf);
    EXPECT_EQ_DOUBLE(2.5, maxval);
    EXPECT_EQ_DOUBLE(0.5, opacity);
    EXPECT_EQ_STR("Avg 500.00 m", legend);
    EXPECT_EQ_STR("0,5", number);
    return 0;
}

/* Small things of the axis */
DEF_TEST(axis_details)
{
    /* an exponent of the units that is not a multiple of 3 is the one below it */
    static const struct { const char *exponent; char symbol; } exponents[] = {
        {"6", 'M'}, {"4", 'k'}, {"3", 'k'}, {"2", ' '}, {"0", ' '}, {"-1", 'm'}, {"-3", 'm'},
        {"-4", 'u'}, {"-6", 'u'}, {"-7", 'n'},
    };
    graph_def_t def;
    graph_series_t series;

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(exponents); i++) {
        const char *const options[][2] = {{"units-exponent", exponents[i].exponent}};
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5", options, 1), errbuf);
        EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
        EXPECT_EQ_INT_STR(exponents[i].symbol, def.im.symbol, exponents[i].exponent);
        reset(&def, &series);
    }

    /* the labels of a logarithmic axis have the format and the formatter of the axis:
     * with fonts, the place of the labels is not the same image */
    static const char *const plain[][2] = {{"logarithmic", "true"}};
    static const char *const format[][2] = {{"logarithmic", "true"},
                                            {"left-axis-format", "%.0lf units"}};
    static const char *const duration[][2] = {{"logarithmic", "true"},
                                              {"left-axis-formatter", "duration"},
                                              {"left-axis-format", "%H:%02m:%02s"}};
    static const char *const timestamp[][2] = {{"logarithmic", "true"},
                                               {"left-axis-formatter", "timestamp"},
                                               {"left-axis-format", "%n%H:%M"}};
    const struct { const char *const (*options)[2]; size_t num; } cases[] = {
        {plain, 1}, {format, 2}, {duration, 3}, {timestamp, 3},
    };
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);
    xvg_surface_t *surfaces[STATIC_ARRAY_SIZE(cases)] = {0};
    long xorigin = 0;
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5000", cases[i].options,
                                          cases[i].num), errbuf);
        EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
        surfaces[i] = graph_def_draw(&def, cache, false, errbuf);
        CHECK_NOT_NULL(surfaces[i]);
        xorigin = def.im.xorigin;
        reset(&def, &series);
    }
    graph_def_init(&def);
    const text_prop_t *prop = &def.im.text_prop[TEXT_PROP_AXIS];
    bool fonts = graph_text_width(cache, prop->font, prop->size, "0") > 0;
    graph_def_reset(&def);
    for (size_t i = 1; i < STATIC_ARRAY_SIZE(cases); i++) {
        size_t differ = 0;
        for (long y = 0; y < xvg_surface_get_height(surfaces[0]); y++) {
            for (long x = 3; x < xorigin - 3; x++)
                differ += pixel(surfaces[0], x, y) != pixel(surfaces[i], x, y);
        }
        if (fonts)
            OK(differ > 20);
    }
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++)
        xvg_surface_destroy(surfaces[i]);

    /* the place of a time in the graph area: the times of the start and of the end are
     * its sides, and no time is another thing */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5", plain, 0), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE((double)def.im.xorigin, graph_xtr(&def.im, def.im.start));
    EXPECT_EQ_DOUBLE((double)(def.im.xorigin + def.im.xsize), graph_xtr(&def.im, def.im.end));
    EXPECT_EQ_DOUBLE((double)def.im.xorigin + (double)def.im.xsize / 2,
                     graph_xtr(&def.im, def.im.start + (def.im.end - def.im.start) / 2));
    /* a second is a sixth of a pixel: the place is not cut to the pixel before it */
    EXPECT_EQ_DOUBLE((double)def.im.xorigin + 5.0 / 6.0, graph_xtr(&def.im, def.im.start + S(5)));
    OK(graph_xtr(&def.im, 0) < 0);
    reset(&def, &series);

    /* the arrow of the right axis is as the one of the left one */
    static const char *const right[][2] = {{"right-axis", "2:0"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5", right, 1), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
    CHECK_NOT_NULL(surface);
    long top = def.im.yorigin - def.im.ysize - 3;
    long axes[2] = {def.im.xorigin, def.im.xorigin + def.im.xsize};
    long before[2] = {0, 0};
    long after[2] = {0, 0};
    for (size_t i = 0; i < 2; i++) {
        uint32_t background = pixel(surface, axes[i] - 8, top);
        for (long d = 1; d <= 6; d++) {
            before[i] += pixel(surface, axes[i] - d, top) != background;
            after[i] += pixel(surface, axes[i] + d, top) != background;
        }
    }
    OK(before[0] > 0);
    EXPECT_EQ_INT((int)before[0], (int)before[1]);
    EXPECT_EQ_INT((int)after[0], (int)after[1]);
    xvg_surface_destroy(surface);
    reset(&def, &series);
    xvg_font_face_cache_destroy(cache);

    return 0;
}

/* The lines of the title of a graph that is drawn, with / between them */
static const char *title_of(graph_def_t *def, xvg_font_face_cache_t *cache, const char *title,
                            const char *width)
{
    static char lines[1024];
    const char *const options[][2] = {{"title", title}, {"width", width}};
    graph_series_t series;

    lines[0] = '\0';
    if ((resolve_with(def, &series, "line a:1", options, 2) != 0) ||
        (graph_def_build(def, &series, errbuf) != 0)) {
        ssnprintf(lines, sizeof(lines), "error: %s", errbuf);
        graph_series_reset(&series);
        return lines;
    }
    xvg_surface_destroy(graph_def_draw(def, cache, false, errbuf));
    graph_title_t split = graph_title_split(&def->im, cache);
    for (int i = 0; i < split.count; i++)
        ssnprintf(lines + strlen(lines), sizeof(lines) - strlen(lines), "%s%s", i > 0 ? "/" : "",
                  split.lines[i]);
    graph_title_free(&split);
    graph_series_reset(&series);
    return lines;
}

/* A title that is wider than the image is in two lines, and what is not in them or in
 * the three that it can have written is an ellipsis */
DEF_TEST(title)
{
    graph_def_t def;

    /* the lines that are written, without fonts: nothing has a width */
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    EXPECT_EQ_STR("one line of title", title_of(&def, cache, "one line of title", "300"));
    long yimg = def.im.yimg;
    graph_def_reset(&def);
    EXPECT_EQ_STR("a/b c/d", title_of(&def, cache, "a\\nb c<br>d", "300"));
    OK(def.im.yimg > yimg);
    graph_def_reset(&def);
    EXPECT_EQ_STR("a/b/c...", title_of(&def, cache, "a\\nb<br/>c\\nd\\ne", "300"));
    graph_def_reset(&def);
    EXPECT_EQ_STR("a/b", title_of(&def, cache, "\\na\\n\\nb\\n", "300"));
    graph_def_reset(&def);
    xvg_font_face_cache_destroy(cache);

    cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);
    graph_def_init(&def);
    const text_prop_t *prop = &def.im.text_prop[TEXT_PROP_TITLE];
    float letter = graph_text_width(cache, prop->font, prop->size, "M");
    graph_def_reset(&def);
    if (!(letter > 0)) {
        printf("# there are no fonts: the width of the title is not tested\n");
        xvg_font_face_cache_destroy(cache);
        return 0;
    }

    /* one line if it is not wider than the image, that is not higher */
    EXPECT_EQ_STR("CPU of web1", title_of(&def, cache, "CPU of web1", "300"));
    EXPECT_EQ_INT((int)yimg, (int)def.im.yimg);
    graph_def_reset(&def);

    /* two lines of words */
    const char *lines = title_of(&def, cache, "CPU usage of the web servers of the production "
                                              "cluster", "300");
    OK(strncmp(lines, "CPU usage of the ", 17) == 0);
    OK(strchr(lines, '/') != NULL);
    OK(strchr(lines, '/') == strrchr(lines, '/'));
    OK(strstr(lines, "...") == NULL);
    OK(strcmp(lines + strlen(lines) - 7, "cluster") == 0);
    OK(strchr(lines, '/')[-1] != ' ');
    OK(def.im.yimg > yimg);
    graph_def_reset(&def);

    /* and no more: the end of the second one is the ellipsis, inside the image */
    lines = title_of(&def, cache, "CPU usage of the web servers of the production cluster in "
                                  "the datacenter of Madrid by state and by core, in percent "
                                  "of the time of every one of them", "300");
    OK(strncmp(lines, "CPU usage of the ", 17) == 0);
    OK(strchr(lines, '/') == strrchr(lines, '/'));
    OK(strcmp(lines + strlen(lines) - 3, "...") == 0);
    graph_title_t split = graph_title_split(&def.im, cache);
    EXPECT_EQ_INT(2, split.count);
    for (int i = 0; i < split.count; i++)
        OK(graph_text_width(cache, prop->font, prop->size, split.lines[i]) <=
           (float)def.im.ximg);
    graph_title_free(&split);
    graph_def_reset(&def);

    /* a word that is wider than the image */
    lines = title_of(&def, cache, "/var/lib/a-directory-with-a-long-name/another-one-that-is-not-"
                                  "short/and-the-file-that-is-there.log", "200");
    OK(strncmp(lines, "/var/lib/a-directory", 20) == 0);
    OK(strcmp(lines + strlen(lines) - 3, "...") == 0);
    split = graph_title_split(&def.im, cache);
    EXPECT_EQ_INT(1, split.count);
    OK(graph_text_width(cache, prop->font, prop->size, split.lines[0]) <= (float)def.im.ximg);
    graph_title_free(&split);
    graph_def_reset(&def);

    /* the lines that are written are also made of words, three at most */
    lines = title_of(&def, cache, "CPU usage of the web servers of the production cluster\\n"
                                  "in the datacenter of Madrid by state and by core\\nthird",
                     "300");
    split = graph_title_split(&def.im, cache);
    EXPECT_EQ_INT(3, split.count);
    OK(strcmp(lines + strlen(lines) - 3, "...") == 0);
    graph_title_free(&split);
    graph_def_reset(&def);

    /* a long title without spaces is cut by halves: its width is not measured for every
     * character, that would take minutes */
    size_t long_size = 20000;
    char *long_title = malloc(long_size + 1);
    memset(long_title, 'x', long_size);
    long_title[long_size] = '\0';
    clock_t begin = clock();
    lines = title_of(&def, cache, long_title, "300");
    double seconds = (double)(clock() - begin) / CLOCKS_PER_SEC;
    printf("# a title of %zu characters in %.2f seconds\n", long_size, seconds);
    OK(seconds < 20);
    OK(strncmp(lines, "xxx", 3) == 0);
    OK(strcmp(lines + strlen(lines) - 3, "...") == 0);
    split = graph_title_split(&def.im, cache);
    EXPECT_EQ_INT(1, split.count);
    float title_max = (float)def.im.ximg - 2 * ((float)def.im.draw_3d_border + 4);
    OK(graph_text_width(cache, prop->font, prop->size, split.lines[0]) <= title_max);
    /* and one more character would not fit */
    char *more = malloc(strlen(split.lines[0]) + 2);
    size_t keep = strlen(split.lines[0]) - 3;
    memcpy(more, split.lines[0], keep);
    strcpy(more + keep, "x...");
    OK(graph_text_width(cache, prop->font, prop->size, more) > title_max);
    free(more);
    graph_title_free(&split);
    graph_def_reset(&def);
    free(long_title);

    /* the lines are centered: the spaces and tabs at their ends are not drawn */
    EXPECT_EQ_STR("CPU load", title_of(&def, cache, "  CPU load \t  ", "600"));
    graph_def_reset(&def);
    EXPECT_EQ_STR("CPU/of web", title_of(&def, cache, " CPU  \\n\t of web\t\n  ", "600"));
    graph_def_reset(&def);
    lines = title_of(&def, cache, "CPU usage of the web servers of the production cluster in "
                                  "the datacenter                   ", "300");
    OK(strchr(lines, '/') != NULL);
    OK(strchr(lines, '/')[-1] != ' ');
    OK(lines[strlen(lines) - 1] != ' ');
    graph_def_reset(&def);
    /* also without fonts, when the lines are not wrapped */
    xvg_font_face_cache_t *empty = xvg_font_face_cache_create();
    graph_image_t im;
    graph_image_init(&im);
    im.title = strdup("  title with spaces   ");
    split = graph_title_split(&im, empty);
    EXPECT_EQ_INT(1, split.count);
    EXPECT_EQ_STR("title with spaces", split.lines[0]);
    graph_title_free(&split);
    graph_image_free(&im);
    xvg_font_face_cache_destroy(empty);

    xvg_font_face_cache_destroy(cache);
    return 0;
}

/* Many series with the same legend have the labels that make them different, and they
 * are found sorted: not comparing every one with all the others */
DEF_TEST(many_series)
{
    graph_def_t def;
    graph_series_t series;
    clock_t begin = clock();
    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line many:20000 legend={{name}}", NULL),
                      errbuf);
    double seconds = (double)(clock() - begin) / CLOCKS_PER_SEC;
    printf("# 20000 series with the same legend in %.2f seconds\n", seconds);
    OK(seconds < 20);
    EXPECT_EQ_INT(20000, (int)series.num);
    EXPECT_EQ_STR("a (h0)", series.ptr[0].legend);
    EXPECT_EQ_STR("a (h19999)", series.ptr[19999].legend);
    reset(&def, &series);

    /* a label that only some of them have differs: the ones without legend */
    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a:1,a@web:2 legend={{name}}", NULL),
                      errbuf);
    EXPECT_EQ_STR("a", series.ptr[0].legend);
    EXPECT_EQ_STR("a (web)", series.ptr[1].legend);
    reset(&def, &series);
    return 0;
}

/* A legend at a side of the graph is whole, or it has the rows that are in the image */
DEF_TEST(legend_side)
{
    static const char *const queries = "line a:1,b:2,c:3,d:4,e:5,f:6,g:7,h:8,i:9,j:10,k:11,l:12";
    static const char *const right[][2] = {{"legend-position", "right"}};
    static const char *const left[][2] = {{"legend-position", "left"}, {"watermark", "w"}};
    static const char *const full[][2] = {{"legend-position", "right"}, {"full-size-mode", "true"},
                                          {"width", "700"}, {"height", "160"}};
    static const char *const top[][2] = {{"legend-position", "top"}, {"right-axis", "2:0"},
                                         {"vertical-label", "left"}, {"right-axis-label", "right"}};
    graph_def_t def;
    graph_series_t series;
    const graph_image_t *im = &def.im;

    /* with the legend over the graph, the labels of the axis are at its middle */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, queries, top, 4), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT((int)(im->yorigin - im->ysize / 2), (int)im->yOriginLegendY);
    EXPECT_EQ_INT((int)(im->yorigin - im->ysize / 2), (int)im->yOriginLegendY2);
    reset(&def, &series);

    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);
    graph_def_init(&def);
    const text_prop_t *prop = &def.im.text_prop[TEXT_PROP_LEGEND];
    bool fonts = graph_text_width(cache, prop->font, prop->size, "a") > 0;
    graph_def_reset(&def);
    if (!fonts) {
        printf("# there are no fonts: the height of the legend is not tested\n");
        xvg_font_face_cache_destroy(cache);
        return 0;
    }

    /* the image is as high as the legend, with the graph area that was set */
    for (size_t n = 0; n < 2; n++) {
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, queries, n == 0 ? right : left,
                                          n == 0 ? 1 : 2), errbuf);
        CHECK_ZERO(graph_def_elem_set(&def.elems[0], "stats", "avg", errbuf));
        EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
        xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
        CHECK_NOT_NULL(surface);
        EXPECT_EQ_INT((int)im->yimg, xvg_surface_get_height(surface));
        xvg_surface_destroy(surface);
        EXPECT_EQ_INT(150, (int)im->ysize);
        OK(im->legendheight > im->ysize);
        OK(im->yimg >= im->yOriginLegend + im->legendheight);
        int rows = 0;
        for (long i = 0; i < im->items_num; i++) {
            if (im->items[i].gf != GF_LINE)
                continue;
            OK(im->items[i].text[0] != '\0');
            OK((double)im->yOriginLegend + im->items[i].leg_y <= (double)im->yimg);
            rows++;
        }
        EXPECT_EQ_INT(12, rows);
        reset(&def, &series);
    }

    /* an image with its size set has the rows that are in it, with their values */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, queries, full, 4), errbuf);
    CHECK_ZERO(graph_def_elem_set(&def.elems[0], "stats", "avg", errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
    CHECK_NOT_NULL(surface);
    xvg_surface_destroy(surface);
    EXPECT_EQ_INT(160, (int)im->yimg);
    int rows = 0;
    int values = 0;
    for (long i = 0; i < im->items_num; i++) {
        if (im->items[i].text[0] == '\0')
            continue;
        OK((double)im->yOriginLegend + im->items[i].leg_y <= 160.0);
        rows += im->items[i].gf == GF_LINE;
        values += im->items[i].gf == GF_GPRINT;
    }
    OK((rows > 2) && (rows < 12));
    EXPECT_EQ_INT(rows, values);
    /* the first ones are the ones that are drawn */
    for (long i = 0, line = 0; i < im->items_num; i++) {
        if (im->items[i].gf == GF_LINE)
            EXPECT_EQ_INT(line++ < rows, im->items[i].text[0] != '\0');
    }
    reset(&def, &series);

    xvg_font_face_cache_destroy(cache);
    return 0;
}

/* The values of the legend of an element, as they are drawn: [text][text]... */
/* The option of a unit: the ones of the list are "unit", and a text that is not one of
 * them is "unit-text" */
static const char *unit_option(const char *unit)
{
    static const char *const names[] = {"none", "percent", "ratio", "bytes", "bytes/s", "bits",
                                        "bits/s", "seconds", "milliseconds"};
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(names); i++) {
        if (strcmp(unit, names[i]) == 0)
            return "unit";
    }
    return "unit-text";
}

static const char *stats_with(const char *elem, const char *const options[][2], size_t num,
                              const char *stats, const char *format)
{
    static char texts[512];
    graph_def_t def;
    graph_series_t series;

    texts[0] = '\0';
    if ((resolve_with(&def, &series, elem, options, num) != 0) ||
        (graph_def_elem_set(&def.elems[0], "stats", stats, errbuf) != 0) ||
        ((format != NULL) &&
         (graph_def_elem_set(&def.elems[0], "stats-format", format, errbuf) != 0)) ||
        (draw(&def, &series) != 0)) {
        ssnprintf(texts, sizeof(texts), "error: %s", errbuf);
    } else {
        for (long i = 0; i < def.im.items_num; i++) {
            if (def.im.items[i].gf == GF_GPRINT)
                ssnprintf(texts + strlen(texts), sizeof(texts) - strlen(texts), "[%s]",
                          def.im.items[i].text);
        }
    }
    reset(&def, &series);
    return texts;
}

static const char *stats_of(const char *elem, const char *unit, const char *stats,
                            const char *format)
{
    const char *const options[][2] = {{unit_option(unit), unit}};
    return stats_with(elem, options, 1, stats, format);
}

/* The ones of a text after the values with those prefixes: without a text, NULL, the
 * prefixes are the ones of the values, and without prefixes they are the ones of the
 * text */
static const char *stats_text(const char *elem, const char *text, const char *prefixes)
{
    const char *const options[][2] = {{text != NULL ? "unit-text" : "unit-prefixes",
                                       text != NULL ? text : prefixes},
                                      {"unit-prefixes", prefixes}};
    return stats_with(elem, options, (text != NULL) && (prefixes != NULL) ? 2 : 1, "avg", NULL);
}

/* The characters of the legend of an element, before its stats */
static size_t legend_chars(const graph_image_t *im, size_t n)
{
    for (long i = 0; i < im->items_num; i++) {
        if ((im->items[i].gf == GF_LINE) && (n-- == 0))
            return graph_utf8_chars(im->items[i].legend);
    }
    return 0;
}

/* The names of the table of stats are filled to the same characters, also the ones in
 * UTF-8 and the ones that are cut */
DEF_TEST(stats_names)
{
    graph_def_t def;
    graph_series_t series;

    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line se\xc3\xb1""al:1,b:2 stats=avg", NULL),
                      errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT(2 + 5, (int)legend_chars(&def.im, 0));   /* the box and the name */
    EXPECT_EQ_INT(2 + 5, (int)legend_chars(&def.im, 1));
    reset(&def, &series);

    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a:1,b:2 stats=avg", NULL), errbuf);
    char *legend = malloc(301 * 2 + 1);
    for (size_t i = 0; i < 301; i++)
        memcpy(legend + 2 * i, "\xc3\xb1", 2);
    legend[301 * 2] = '\0';
    free(series.ptr[0].legend);
    series.ptr[0].legend = legend;
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT(2 + 200, (int)legend_chars(&def.im, 0));
    EXPECT_EQ_INT(2 + 200, (int)legend_chars(&def.im, 1));
    reset(&def, &series);

    return 0;
}

/* The values of the legend have the unit as in the axis, and they are in columns */
DEF_TEST(stats)
{
    /* a space before the unit, and none for the prefix that is not there */
    EXPECT_EQ_STR("[Avg 500.00 B]", stats_of("line a:500", "bytes", "avg", NULL));
    EXPECT_EQ_STR("[Avg   4.88 kB]", stats_of("line a:5000", "bytes", "avg", NULL));
    EXPECT_EQ_STR("[Avg  50.00%]", stats_of("line a:50", "percent", "avg", NULL));
    EXPECT_EQ_STR("[Avg   5.00 k]", stats_of("line a:5000", "", "avg", NULL));
    /* a text is a word, apart from the prefix: it was kreq/s */
    EXPECT_EQ_STR("[Avg   5.00 k req/s]", stats_of("line a:5000", "req/s", "avg", NULL));

    /* the columns have the same width in all the rows */
    EXPECT_EQ_STR("[Min 500.00 B ][Max 500.00 B][Min   4.88 kB][Max   4.88 kB]",
                  stats_of("line a:500,b:5000", "bytes", "min max", NULL));
    EXPECT_EQ_STR("[Min   5.00  ][Max   5.00][Min   5.00 k][Max   5.00 k]",
                  stats_of("line a:5,b:5000", "", "min max", NULL));

    /* never four digits before the decimals: the next prefix from 1000, not from 1024 */
    EXPECT_EQ_STR("[Avg 999.00 B]", stats_of("line a:999", "bytes", "avg", NULL));
    EXPECT_EQ_STR("[Avg   0.98 kB]", stats_of("line a:1000", "bytes", "avg", NULL));
    EXPECT_EQ_STR("[Avg   0.99 kB]", stats_of("line a:1010", "bytes", "avg", NULL));
    EXPECT_EQ_STR("[Avg   1.00 kB]", stats_of("line a:1024", "bytes", "avg", NULL));
    EXPECT_EQ_STR("[Avg   1.00 kb]", stats_of("line a:999.999", "bits", "avg", NULL));

    /* without prefixes the number is whole, and the others are as wide as it */
    EXPECT_EQ_STR("[Avg          5.00][Avg 2027512410.83]",
                  stats_of("line a:5,b:2027512410.83", "none", "avg", NULL));
    EXPECT_EQ_STR("[Avg -1234.50][Avg     3.00]",
                  stats_of("line a:-1234.5,b:3", "none", "avg", NULL));

    /* a dash where there is no value */
    EXPECT_EQ_STR("[Avg      -]", stats_of("line a:x", "bytes", "avg", NULL));
    EXPECT_EQ_STR("[Min      -   ][Max      -][Min   4.88 kB][Max   4.88 kB]",
                  stats_of("line a:x,b:5000", "bytes", "min max", NULL));
    EXPECT_EQ_STR("[Avg      -B]", stats_of("line a:x", "none", "avg", "%6.2lf%sB"));
    EXPECT_EQ_STR("[Avg -%]", stats_of("line a:x", "none", "avg", "%.1lf%%"));

    /* bytes and bits have no parts, seconds have them */
    EXPECT_EQ_STR("[Avg   0.50 B]", stats_of("line a:0.5", "bytes", "avg", NULL));
    EXPECT_EQ_STR("[Avg   0.25 b/s]", stats_of("line a:0.25", "bits/s", "avg", NULL));
    EXPECT_EQ_STR("[Avg   5.00 ms]", stats_of("line a:0.005", "seconds", "avg", NULL));
    EXPECT_EQ_STR("[Avg   0.50 B]", stats_of("line a:0.5", "bytes", "avg", "%6.2lf%sB"));

    /* %S: the prefix of all is the one of the first value that is not zero nor infinite */
    EXPECT_EQ_STR("[Avg    inf  ][Avg   5.00 k]",
                  stats_of("line a:1e308,b:5000", "", "avg", "%6.2lf %S"));

    /* beyond the prefixes the number has its exponent: with a format, the prefix is it */
    EXPECT_EQ_STR("[Avg 5.00e+30]", stats_of("line a:5e30", "", "avg", NULL));
    EXPECT_EQ_STR("[Min 5.00e+30 B][Max 5.00e+30 B][Min   500.00 B][Max   500.00 B]",
                  stats_of("line a:5e30,b:500", "bytes", "min max", NULL));
    EXPECT_EQ_STR("[Avg 5.00e-30 s]", stats_of("line a:5e-30", "seconds", "avg", NULL));
    EXPECT_EQ_STR("[Avg   5.00 e30]", stats_of("line a:5e30", "", "avg", "%6.2lf %s"));
    EXPECT_EQ_STR("[Avg   3.94 *2^100B]", stats_of("line a:5e30", "bytes", "avg", "%6.2lf %sB"));

    /* without prefixes, the numbers that would have too many digits or be zero have
     * their exponent */
    EXPECT_EQ_STR("[Avg 4.00e+300]", stats_of("line a:4e300", "none", "avg", NULL));
    EXPECT_EQ_STR("[Avg 1.00e-300]", stats_of("line a:1e-300", "none", "avg", NULL));
    EXPECT_EQ_STR("[Avg 1.00e-03%]", stats_of("line a:0.001", "percent", "avg", NULL));
    EXPECT_EQ_STR("[Avg   0.00]", stats_of("line a:0", "none", "avg", NULL));
    EXPECT_EQ_STR("[Avg   0.01]", stats_of("line a:0.006", "none", "avg", NULL));

    /* a format of the template is the one of printf, as before */
    EXPECT_EQ_STR("[Avg   4.88kB]", stats_of("line a:5000", "bytes", "avg", "%6.2lf%sB"));
    EXPECT_EQ_STR("[Avg 500.00 B]", stats_of("line a:500", "bytes", "avg", "%6.2lf%sB"));
    /* %S is the prefix as %s, and %%S is a text that does not scale the value */
    EXPECT_EQ_STR("[Avg 1.5 k]", stats_of("line a:1500", "none", "avg", "%.1lf %S"));
    EXPECT_EQ_STR("[Avg 1500.0%S]", stats_of("line a:1500", "none", "avg", "%.1lf%%S"));
    EXPECT_EQ_STR("[Avg 1.5%S k]", stats_of("line a:1500", "none", "avg", "%.1lf%%S %S"));

    /* %s does not change the prefix of the %S of the legend, that is the one of the first */
    graph_def_t def;
    graph_series_t series;
    const char *const mixed[] = {"%.2lf %S", "%.2lf %s", "%.2lf %S"};
    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a:2000000;line b:3000;line c:5000000",
                                 NULL), errbuf);
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(mixed); i++) {
        CHECK_ZERO(graph_def_elem_set(&def.elems[i], "stats", "avg", errbuf));
        CHECK_ZERO(graph_def_elem_set(&def.elems[i], "stats-format", mixed[i], errbuf));
    }
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    char texts[256] = "";
    for (long i = 0; i < def.im.items_num; i++) {
        if (def.im.items[i].gf == GF_GPRINT)
            ssnprintf(texts + strlen(texts), sizeof(texts) - strlen(texts), "[%s]",
                      def.im.items[i].text);
    }
    EXPECT_EQ_STR("[Avg 2.00 M][Avg 3.00 k][Avg 5.00 M]", texts);
    reset(&def, &series);

    /* the conversion of the prefix, that printf writes with a text */
    static const struct { const char *format; int prefix; const char *made; } formats[] = {
        {"%.1lf", 0, "%.1lf"}, {"%.1lf %s", 's', "%.1lf %s"}, {"%.1lf%S", 'S', "%.1lf%s"},
        {"%.1lf%%S", 0, "%.1lf%%S"}, {"%%%.1lf%%%S", 'S', "%%%.1lf%%%s"}, {"%", 0, "%"},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(formats); i++) {
        char format[GRAPH_FORMAT_SIZE];
        sstrncpy(format, formats[i].format, sizeof(format));
        EXPECT_EQ_INT_STR(formats[i].prefix, graph_format_prefix(format), formats[i].format);
        EXPECT_EQ_STR(formats[i].made, format);
    }

    return 0;
}

/* A graph without data says it: it is not one of values that are zero */
DEF_TEST(no_data)
{
    static const struct { const char *elems; int no_data; } cases[] = {
        {"line a:x", 1}, {"area a:x,b:x;hrule 3", 1}, {"line a:0", 0}, {"line a:x,b:2", 0},
        {"tick a:1", 0}, {"tick a:x", 1},
    };
    graph_def_t def;
    graph_series_t series;

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        EXPECT_EQ_INT_STR(0, resolve(&def, &series, cases[i].elems, NULL), cases[i].elems);
        EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
        EXPECT_EQ_INT_STR(cases[i].no_data, def.im.no_data, cases[i].elems);
        reset(&def, &series);
    }

    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:x", NULL, ""), errbuf);
    EXPECT_EQ_INT(0, draw(&def, &series));
    EXPECT_EQ_INT(1, def.im.no_data);
    reset(&def, &series);
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:1", NULL, ""), errbuf);
    EXPECT_EQ_INT(0, draw(&def, &series));
    EXPECT_EQ_INT(0, def.im.no_data);
    reset(&def, &series);

    /* in a logarithmic axis, values that are not over zero are not drawn: it says so */
    static const char *const log[][2] = {{"logarithmic", "true"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:-5,b:0", log, 1), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT(2, def.im.no_data);
    reset(&def, &series);
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:-5,b:3", log, 1), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT(0, def.im.no_data);
    reset(&def, &series);
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:x", log, 1), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT(1, def.im.no_data);
    reset(&def, &series);
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:0,b:-1", NULL,
                                 "  axis:\n    left:\n      scale: log\n"), errbuf);
    EXPECT_EQ_INT(0, draw(&def, &series));
    EXPECT_EQ_INT(2, def.im.no_data);
    reset(&def, &series);

    /* the text is in the middle of the graph area: with fonts it has pixels there */
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);
    size_t dark[2] = {0, 0};
    for (size_t i = 0; i < 2; i++) {
        /* without grid, and the line of the values far from the middle */
        static const char *const options[][2] = {{"x-grid", "none"}, {"y-grid", "none"},
                                                 {"lower-limit", "0"}, {"upper-limit", "10"}};
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, i == 0 ? "line a:x" : "line a:9",
                                          options, 4), errbuf);
        EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
        xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
        CHECK_NOT_NULL(surface);
        const graph_image_t *im = &def.im;
        long middle = im->yorigin - im->ysize / 2;
        uint32_t canvas = pixel(surface, im->xorigin + 5, middle + 30);
        for (long y = middle - 10; y <= middle + 10; y++) {
            for (long x = im->xorigin + im->xsize / 2 - 40; x <= im->xorigin + im->xsize / 2 + 40; x++)
                dark[i] += pixel(surface, x, y) != canvas;
        }
        xvg_surface_destroy(surface);
        reset(&def, &series);
    }
    graph_def_init(&def);
    const text_prop_t *prop = &def.im.text_prop[TEXT_PROP_TITLE];
    bool fonts = graph_text_width(cache, prop->font, prop->size, "No data") > 0;
    graph_def_reset(&def);
    xvg_font_face_cache_destroy(cache);
    EXPECT_EQ_INT(0, (int)dark[1]);
    if (fonts)
        OK(dark[0] > 20);

    return 0;
}

/* With utc the times are not the ones of the local time zone */
DEF_TEST(utc)
{
    static const char *const local[][2] = {{"start", "00:00 20231115"}, {"end", "06:00 20231115"}};
    static const char *const utc[][2] = {{"utc", "true"}, {"start", "00:00 20231115"},
                                         {"end", "06:00 20231115"}};
    graph_def_t def;
    graph_series_t series;

    setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
    tzset();

    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", local, 2), errbuf);
    EXPECT_EQ_INT64(S(1700002800), (int64_t)def.im.start);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    reset(&def, &series);

    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", utc, 3), errbuf);
    EXPECT_EQ_INT64(S(1700006400), (int64_t)def.im.start);
    EXPECT_EQ_INT64(S(1700006400 + 6 * 3600), (int64_t)def.im.end);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    reset(&def, &series);

    /* the labels of an axis of times are as the ones of the axis of time */
    struct tm tm = {0};
    OK(graph_timestamp_to_tm(&tm, NULL, 1700006400, 1));
    EXPECT_EQ_INT(0, tm.tm_hour);
    OK(graph_timestamp_to_tm(&tm, NULL, 1700006400, 0));
    EXPECT_EQ_INT(1, tm.tm_hour);

    unsetenv("TZ");
    tzset();
    return 0;
}

/* A graph can be built again, with its series resolved again */
DEF_TEST(build_again)
{
    const graph_source_t source = {.query = fake_query};
    graph_def_t def;
    graph_series_t series;

    EXPECT_EQ_INT(0, resolve(&def, &series, "area a:1,b:2 stats=avg;hrule 3", NULL));
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    long items = def.im.items_num;
    double maxval = def.im.maxval;
    OK(items > 4);

    /* the data of the series is in the image */
    EXPECT_EQ_INT(-1, graph_def_build(&def, &series, errbuf));
    EXPECT_EQ_STR("the series have no data: they were used to build the graph before", errbuf);

    graph_series_reset(&series);
    EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT((int)items, (int)def.im.items_num);
    EXPECT_EQ_DOUBLE(maxval, def.im.maxval);
    reset(&def, &series);

    /* the limits of the buckets of a heatmap are the ones of the data, not the ones
     * of the image that was drawn before, and the options are not changed */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:1,b:2,c:7,d:18", NULL,
                                 "  buckets:\n    count: 3\n"), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    const graph_heatmap_t *hm = def.im.heatmap;
    size_t rows = hm->rows;
    double top = hm->bounds[rows];
    items = def.im.items_num;
    EXPECT_EQ_INT(2, (int)rows);
    EXPECT_EQ_DOUBLE(20.0, top);
    EXPECT_EQ_INT(0, def.im.rigid);

    graph_series_reset(&series);
    EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    hm = def.im.heatmap;
    EXPECT_EQ_INT((int)rows, (int)hm->rows);
    EXPECT_EQ_DOUBLE(0.0, hm->bounds[0]);
    EXPECT_EQ_DOUBLE(top, hm->bounds[hm->rows]);
    EXPECT_EQ_INT((int)items, (int)def.im.items_num);
    reset(&def, &series);

    /* the place of the names of the rows is the one of these names */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "long-name-of-a-row:1,b:2", "name", ""), errbuf);
    int unitslength = def.im.unitslength;
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT((int)strlen("long-name-of-a-row"), def.im.heatmap->labels_width);
    long xorigin = left_place(&def);
    OK(xorigin > 0);
    EXPECT_EQ_INT64(xorigin, left_place(&def));
    EXPECT_EQ_INT(unitslength, def.im.unitslength);
    EXPECT_EQ_INT(1, def.im.draw_y_grid);
    reset(&def, &series);
    /* the names are where the numbers of the axis are: the longest one has its place */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:1,b:2", "name", ""), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    long short_names = left_place(&def);
    OK(short_names > 0);
    OK(short_names < xorigin);
    reset(&def, &series);

    return 0;
}

/* What can ask for any amount of memory or of time has a limit */
/* The limits set are not the ones that a drawing made with the data: the options can
 * be changed and checked again after it */
DEF_TEST(check_after_draw)
{
    const graph_source_t source = {.query = fake_query};
    graph_def_t def;
    graph_series_t series;

    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a:5", NULL), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    OK(isnan(def.im.maxval_set));
    OK(isfinite(def.im.maxval));
    /* only the lower limit is set: the upper one is the one of the data */
    EXPECT_EQ_INT_STR(0, graph_def_set(&def, "lower-limit", "20", errbuf), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_check(&def, errbuf), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(20.0, def.im.minval_set);
    reset(&def, &series);

    /* the lowest value of the data is not a limit set */
    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a:0,b:5", NULL), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_set(&def, "logarithmic", "true", errbuf), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_check(&def, errbuf), errbuf);
    reset(&def, &series);

    /* a limit set to the value that the data made is still set */
    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a:0,b:5", NULL), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    char made[64];
    ssnprintf(made, sizeof(made), "%.17g", def.im.minval);
    EXPECT_EQ_INT_STR(0, graph_def_set(&def, "lower-limit", made, errbuf), errbuf);
    EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
    OK(isfinite(def.im.minval_set));
    reset(&def, &series);

    return 0;
}

/* The legend of an hrule out of the limits that the data make is not drawn, the first
 * time and the next ones */
DEF_TEST(hrule_legend)
{
    graph_def_t def;
    graph_series_t series;

    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a:-1000,b:1000;hrule 5000 legend=out;"
                                               "hrule 500 legend=in", NULL), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    for (int n = 0; n < 2; n++) {
        EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
        int out = 0;
        int in = 0;
        for (long i = 0; i < def.im.items_num; i++) {
            const graph_item_t *item = &def.im.items[i];
            if (item->gf != GF_HRULE)
                continue;
            if (item->yrule == 5000)
                out = item->text[0] != '\0';
            else
                in = item->text[0] != '\0';
        }
        EXPECT_EQ_INT_STR(0, out, n == 0 ? "first" : "again");
        EXPECT_EQ_INT_STR(1, in, n == 0 ? "first" : "again");
    }
    reset(&def, &series);

    return 0;
}

/* A heatmap with names in its rows, checked again between its builds: the labels are
 * the names, and the unit is of the axis that it had */
DEF_TEST(heatmap_check_again)
{
    const graph_source_t source = {.query = fake_query};
    graph_def_t def;
    graph_series_t series;
    graph_pairs_t params = {0};

    graph_def_init(&def);
    series = (graph_series_t){0};
    CHECK_ZERO(graph_def_parse(&def, "start: 1700000000\nend: 1700003600\nstep: 10m\n"
                                      "heatmap:\n  query: \"1:1,22:3\"\n  buckets:\n"
                                      "    label: name\n  axis:\n    left:\n      unit-text: B\n",
                               &params, errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    int axis = def.im.unitslength;
    for (int n = 0; n < 3; n++) {
        EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
        EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
        EXPECT_EQ_INT(4, def.im.heatmap->labels_width);   /* "22 B" */
        EXPECT_EQ_INT(axis, def.im.unitslength);
        CHECK_ZERO(graph_def_check(&def, errbuf));
        EXPECT_EQ_INT(axis, def.im.unitslength);
        EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
        EXPECT_EQ_INT(axis, def.im.unitslength);
    }

    /* what is changed between two builds is kept, also with names in the rows: the
     * logarithmic axis is of the buckets, after the label */
    CHECK_ZERO(graph_def_set(&def, "units-length", "12", errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    free(def.heatmap.label);
    def.heatmap.label = NULL;
    CHECK_ZERO(graph_def_set(&def, "logarithmic", "true", errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    EXPECT_EQ_INT(12, def.im.unitslength);
    EXPECT_EQ_INT(1, def.im.forceleftspace);
    EXPECT_EQ_INT(1, def.im.logarithmic);
    reset(&def, &series);

    return 0;
}

DEF_TEST(limits)
{
    static const char *const grid[][2] = {{"y-grid", "0.001:1"}};
    static const char *const grid_fine[][2] = {{"y-grid", "100000:5"}};
    static const char *const step[][2] = {{"start", "1600000000"}, {"step", "10"}};
    static const char *const step_fine[][2] = {{"start", "1699000000"}, {"step", "10"}};
    static const char *const step_big[][2] = {{"step", "1m"}};
    static const char *const pixels[][2] = {{"width", "10000"}, {"height", "10000"}};
    static const char *const side[][2] = {{"width", "10000"}, {"zoom", "10"}};
    static const char *const side_fine[][2] = {{"width", "2000"}, {"zoom", "2"}};
    graph_def_t def;
    graph_series_t series;

    /* a grid of the left axis with more lines than pixels */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1000000", grid, 1), errbuf);
    EXPECT_EQ_INT(-1, draw(&def, &series));
    OK(strstr(errbuf, "the grid of the left axis, every 0.001, has more lines") != NULL);
    reset(&def, &series);

    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1000000", grid_fine, 1), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    reset(&def, &series);

    /* a step smaller than a pixel is not used: it is its first multiple that is not */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", step, 2), errbuf);
    EXPECT_EQ_INT64(S(166680), def.im.step);    /* 100003600 seconds in 600 pixels */
    OK(series.ptr[0].num <= 601);
    reset(&def, &series);

    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", step_fine, 2), errbuf);
    EXPECT_EQ_INT64(S(1680), def.im.step);
    reset(&def, &series);

    /* a step of parts of a second: the first multiple of it that is not smaller than the
     * 6 seconds of a pixel */
    static const char *const step_part[][2] = {{"step", "2500ms"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", step_part, 1), errbuf);
    EXPECT_EQ_INT64(7500, def.im.step);
    reset(&def, &series);

    /* and one that is not smaller is the one used */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", step_big, 1), errbuf);
    EXPECT_EQ_INT64(S(60), def.im.step);
    EXPECT_EQ_INT(60, (int)series.ptr[0].num);
    reset(&def, &series);

    /* a heatmap has no more columns than pixels */
    const graph_source_t source = {.query = fake_query};
    graph_pairs_t params = {0};
    graph_def_init(&def);
    series = (graph_series_t){0};
    CHECK_ZERO(graph_def_parse(&def, "start: 1699000000\nend: 1700000000\nstep: 10m\n"
                                     "heatmap:\n  query: \"a:1\"\n", &params, errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
    EXPECT_EQ_INT64(S(1800), def.im.step);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    OK(def.im.heatmap->cols <= 600);
    reset(&def, &series);

    /* an image that is too big, by its pixels or by one of its sides */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", pixels, 2), errbuf);
    EXPECT_EQ_INT(-1, draw(&def, &series));
    OK(strstr(errbuf, "pixels is too big") != NULL);
    reset(&def, &series);

    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", side, 2), errbuf);
    EXPECT_EQ_INT(-1, draw(&def, &series));
    OK(strstr(errbuf, "pixels is too big") != NULL);
    reset(&def, &series);

    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", side_fine, 2), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    reset(&def, &series);

    /* a rigid limit beyond all the values, that are of the other sign: the axis is not
     * upside down. The minimum was put by the sign of the minimum, 0.99 * -3 */
    static const char *const min_over[][2] = {{"lower-limit", "5"}, {"rigid", "true"}};
    static const char *const max_under[][2] = {{"upper-limit", "-5"}, {"rigid", "true"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:-3", min_over, 2), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    OK(def.im.minval < def.im.maxval);
    OK(def.im.y_pixie > 0);
    reset(&def, &series);
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:3", max_under, 2), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    OK(def.im.minval < def.im.maxval);
    OK(def.im.y_pixie > 0);
    reset(&def, &series);

    return 0;
}

/* An area starts at zero: the axis has it, if its limit was not set. A line has the
 * axis near its values. */
DEF_TEST(area_zero)
{
    static const char *const min50[][2] = {{"lower-limit", "50"}};
    static const char *const log[][2] = {{"logarithmic", "true"}};
    static const struct {
        const char *elems;
        const char *const (*options)[2];
        size_t options_num;
        double min;     /* the lowest one that the axis can have, or NAN */
        double max;     /* the highest one, or NAN */
        bool zero;      /* the axis has the zero */
    } cases[] = {
        {"area a:5,b:5 stack=s", NULL, 0, NAN, NAN, true},
        {"area a:5,b:5 stack=s;line c:5", NULL, 0, NAN, NAN, true},
        {"area a:100,b:110", NULL, 0, NAN, NAN, true},
        {"area a:-100,b:-110", NULL, 0, NAN, NAN, true},
        {"line a:100,b:110;area c:105", NULL, 0, NAN, NAN, true},
        {"line a:100,b:110", NULL, 0, 90, 125, false},
        {"line a:5", NULL, 0, 4, 6, false},
        {"area a:100,b:110", min50, 1, 40, NAN, false},
        {"area a:100,b:110", log, 1, 1, NAN, false},
    };
    graph_def_t def;
    graph_series_t series;

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        int status = cases[i].options_num == 0
                     ? resolve(&def, &series, cases[i].elems, NULL)
                     : resolve_with(&def, &series, cases[i].elems, cases[i].options,
                                    cases[i].options_num);
        EXPECT_EQ_INT_STR(0, status, errbuf);
        EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
        bool zero = (def.im.minval <= 0) && (def.im.maxval >= 0);
        OK1(zero == cases[i].zero, cases[i].elems);
        if (!isnan(cases[i].min))
            OK1(def.im.minval >= cases[i].min, cases[i].elems);
        if (!isnan(cases[i].max))
            OK1(def.im.maxval <= cases[i].max, cases[i].elems);
        reset(&def, &series);
    }

    return 0;
}

/* The axis without prefixes, of values beyond the ones of a float, has a factor that is
 * a number: it was infinite or zero, and the labels were inf and nan */
DEF_TEST(axis_no_prefix)
{
    static const char *const none[][2] = {{"unit", "none"}};
    static const char *const elems[] = {"line a:4e300,b:1e300", "line a:4e-300,b:1e-300"};
    graph_def_t def;
    graph_series_t series;

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(elems); i++) {
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, elems[i], none, 1), errbuf);
        EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
        OK1(isfinite(def.im.viewfactor) && (def.im.viewfactor > 0), elems[i]);
        reset(&def, &series);
    }
    return 0;
}

/* With alt-autoscale the axis of values that hardly change is some thousandths of them,
 * whatever their prefix is: a value less than one had an axis four times wider than it,
 * and below zero */
DEF_TEST(alt_autoscale)
{
    static const char *const alt[][2] = {{"alt-autoscale", "true"}};
    static const char *const elems[] = {
        "line a:0.005,b:0.005005", "line a:0.5,b:0.5005", "line a:5,b:5.005",
        "line a:500,b:500.5", "line a:5000,b:5005", "line a:5000000,b:5005000",
    };
    graph_def_t def;
    graph_series_t series;

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(elems); i++) {
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, elems[i], alt, 1), errbuf);
        EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
        double value = atof(strchr(elems[i], ':') + 1);
        double width = (def.im.maxval - def.im.minval) / value;
        OK1(def.im.minval > 0, elems[i]);
        OK1((width > 0.001) && (width < 0.03), elems[i]);
        reset(&def, &series);
    }
    return 0;
}

/* Functions that had undefined behavior with these values */
DEF_TEST(numbers)
{
    graph_def_t def;
    graph_series_t series;

    EXPECT_EQ_INT(1, graph_almost_equal(1.0, 1.0, 4));
    EXPECT_EQ_INT(1, graph_almost_equal(0.0, -0.0, 4));
    EXPECT_EQ_INT(1, graph_almost_equal(1.0, nextafter(1.0, 2.0), 4));
    EXPECT_EQ_INT(1, graph_almost_equal(-1.0, nextafter(-1.0, -2.0), 4));
    EXPECT_EQ_INT(1, graph_almost_equal(-nextafter(0.0, 1.0), nextafter(0.0, 1.0), 4));
    EXPECT_EQ_INT(0, graph_almost_equal(1.0, 1.001, 4));
    EXPECT_EQ_INT(0, graph_almost_equal(1e12, 1.0000001e12, 4));
    EXPECT_EQ_INT(0, graph_almost_equal(1.0, -1.0, 4));
    EXPECT_EQ_INT(0, graph_almost_equal(DBL_MAX, -DBL_MAX, INT_MAX));
    EXPECT_EQ_INT(0, graph_almost_equal(-5.0, 9.5, 4));
    EXPECT_EQ_INT(0, graph_almost_equal(INFINITY, -INFINITY, 4));
    EXPECT_EQ_INT(0, graph_almost_equal(NAN, NAN, 4));
    EXPECT_EQ_INT(0, graph_almost_equal(NAN, 1.0, 4));

    /* limits that were set, big and near: in float they were equal, and the axis was
     * opened a hundredth of them */
    static const char *const near[][2] = {
        {"lower-limit", "1000000000000"}, {"upper-limit", "1000000001000"}, {"rigid", "true"},
    };
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1000000000500", near, 3), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(1000000000000.0, def.im.minval);
    EXPECT_EQ_DOUBLE(1000000001000.0, def.im.maxval);
    reset(&def, &series);

    /* a grid set by hand with values far from zero: the numbers of its lines were too
     * big, and the axis had neither grid nor labels. Then all of them were 2.0 G: they
     * have the decimals of the step between them, 2.00000001 G */
    static const char *const far[][2] = {
        {"lower-limit", "2000000000"}, {"upper-limit", "2000000100"}, {"rigid", "true"},
        {"y-grid", "1:10"},
    };
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:2000000050", far, 4), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);
    xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
    OK1(surface != NULL, errbuf);
    xvg_surface_destroy(surface);
    const text_prop_t *axis = &def.im.text_prop[TEXT_PROP_AXIS];
    if (graph_text_width(cache, axis->font, axis->size, "0") > 0)
        EXPECT_EQ_INT(12, graph_left_labels_length(&def.im, cache));
    else
        printf("# without fonts the labels are not measured\n");
    xvg_font_face_cache_destroy(cache);
    reset(&def, &series);

    struct tm tm = {0};
    OK(graph_timestamp_to_tm(&tm, NULL, 1700000000, 1));
    EXPECT_EQ_INT(2023, tm.tm_year + 1900);
    OK(!graph_timestamp_to_tm(&tm, NULL, NAN, 1));
    OK(!graph_timestamp_to_tm(&tm, NULL, INFINITY, 1));
    OK(!graph_timestamp_to_tm(&tm, NULL, -1e300, 1));
    OK(!graph_timestamp_to_tm(&tm, NULL, 9e17, 1));

    /* areas and lines over and below zero, and all of them drawn */
    EXPECT_EQ_INT(0, resolve(&def, &series, "area a:-5,b:9 stack=s;line c:-3e30;area d:x", NULL));
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    reset(&def, &series);

    return 0;
}

/* Values and limits at the ends of the numbers: they are drawn, or there is an error,
 * but the drawing does not hang nor goes out of its memory */
DEF_TEST(extremes)
{
    static const char *const log_narrow[][2] = {
        {"logarithmic", "true"}, {"lower-limit", "1"}, {"upper-limit", "2"}, {"rigid", "true"},
    };
    static const char *const log_wide[][2] = {
        {"logarithmic", "true"}, {"lower-limit", "1e-200"}, {"upper-limit", "1e200"},
    };
    static const char *const log_only[][2] = {{"logarithmic", "true"}};
    graph_def_t def;
    graph_series_t series;

    /* the densest row of the grid of a logarithmic axis is the last one */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1.5", log_narrow, 4), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    reset(&def, &series);

    /* the quotient of the limits is infinite */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", log_wide, 3), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    reset(&def, &series);

    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1e-170,b:1e170", log_only, 1),
                      errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    reset(&def, &series);

    /* the range of the values is infinite */
    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a:-1e308,b:1e308", NULL), errbuf);
    EXPECT_EQ_INT(-1, draw(&def, &series));
    OK(strstr(errbuf, "can not be drawn") != NULL);
    reset(&def, &series);

    /* buckets of a heatmap */
    EXPECT_EQ_INT(-1, heatmap(&def, &series, "a:1e308,b:-1e308", NULL, ""));
    OK(strstr(errbuf, "can not be counted in buckets") != NULL);
    reset(&def, &series);

    EXPECT_EQ_INT(-1, heatmap(&def, &series, "a:1e308", NULL,
                              "  axis:\n    left:\n      min: -1e308\n"));
    reset(&def, &series);

    /* a range too small for round buckets */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:5e-324,b:1e-323", NULL, ""), errbuf);
    CHECK_NOT_NULL(def.im.heatmap);
    EXPECT_EQ_INT(20, def.im.heatmap->rows);
    EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
    reset(&def, &series);

    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:1e-300,b:1e300", NULL,
                                 "  axis:\n    left:\n      scale: log\n"), errbuf);
    EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
    reset(&def, &series);

    return 0;
}

/* The series of a resolve are replaced by the ones of the next one */
DEF_TEST(resolve_again)
{
    const graph_source_t source = {.query = fake_query};
    graph_def_t def;
    graph_series_t series;

    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a:1,b:2;area c:3", NULL), errbuf);
    EXPECT_EQ_INT(3, series.num);
    EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
    EXPECT_EQ_INT(3, series.num);
    EXPECT_EQ_STR("a", series.ptr[0].legend);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    reset(&def, &series);

    /* the one that fails leaves no series */
    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a:1", NULL), errbuf);
    graph_elem_t *elem = graph_def_elem_append(&def, "line", "fail", errbuf);
    CHECK_NOT_NULL(elem);
    graph_ms_t start = def.im.start;
    graph_ms_t end = def.im.end;
    graph_ms_t step = def.im.step;
    OK(end > start);
    CHECK_ZERO(graph_def_set(&def, "end", "1700007200", errbuf));
    EXPECT_EQ_INT(-1, graph_def_resolve(&def, &source, &series, errbuf));
    EXPECT_EQ_INT(0, series.num);
    OK(series.ptr == NULL);
    /* nor changes the times of the image, those of the resolve before */
    EXPECT_EQ_INT64(start, def.im.start);
    EXPECT_EQ_INT64(end, def.im.end);
    EXPECT_EQ_INT64(step, def.im.step);
    reset(&def, &series);

    /* the times that fail, and a resolve that fails before any other */
    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a:1", NULL), errbuf);
    start = def.im.start;
    end = def.im.end;
    step = def.im.step;
    const char *bad[][2] = {
        {"start", "1700007200"},    /* after the end */
        {"step", "1000000"},        /* bigger than the range */
        {"step", "x"},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(bad); i++) {
        CHECK_ZERO(graph_def_set(&def, bad[i][0], bad[i][1], errbuf));
        EXPECT_EQ_INT(-1, graph_def_resolve(&def, &source, &series, errbuf));
        EXPECT_EQ_INT(0, series.num);
        EXPECT_EQ_INT64(start, def.im.start);
        EXPECT_EQ_INT64(end, def.im.end);
        EXPECT_EQ_INT64(step, def.im.step);
        CHECK_ZERO(graph_def_set(&def, "start", "1700000000", errbuf));
        free(def.step);
        def.step = NULL;
    }
    graph_def_reset(&def);
    graph_def_init(&def);
    graph_elem_t *line = graph_def_elem_append(&def, "line", "a:1", errbuf);
    CHECK_NOT_NULL(line);
    CHECK_ZERO(graph_def_set(&def, "start", "x", errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT(-1, graph_def_resolve(&def, &source, &series, errbuf));
    EXPECT_EQ_INT64(0, def.im.start);
    EXPECT_EQ_INT64(0, def.im.end);
    EXPECT_EQ_INT64(0, def.im.step);
    reset(&def, &series);

    return 0;
}

/* graph_build takes only the series of graph_resolve of the same definition, and one
 * that fails leaves the series as they were and an image without items */
/* A source that leaves a warning in a query that does not fail */
static mql_value_t *warning_query(void *data, const graph_query_t *query, char *err)
{
    mql_value_t *value = fake_query(data, query, err);
    sstrncpy(err, "a warning", GRAPH_ERROR_SIZE);
    return value;
}

DEF_TEST(build_misuse)
{
    graph_def_t def;
    graph_series_t series;

    /* series of another definition, or out of order, or of other times */
    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a:1,b:2", NULL), errbuf);
    EXPECT_EQ_INT(2, series.num);
    series.ptr[1].elem = 1;
    EXPECT_EQ_INT(-1, graph_def_build(&def, &series, errbuf));
    EXPECT_EQ_STR("the series are not the ones of the elements of the graph", errbuf);
    series.ptr[1].elem = 0;
    series.ptr[1].num--;
    EXPECT_EQ_INT(-1, graph_def_build(&def, &series, errbuf));
    series.ptr[1].num++;
    OK(series.ptr[0].data != NULL);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    OK(series.ptr[0].data == NULL);
    /* to build it again it has to be resolved again: the build that fails does not
     * leave the items of the one before */
    OK(def.im.items_num > 0);
    EXPECT_EQ_INT(-1, graph_def_build(&def, &series, errbuf));
    EXPECT_EQ_INT(0, def.im.items_num);
    OK(def.im.items == NULL);
    reset(&def, &series);

    /* the image of a build is of its series: a resolve removes it */
    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a:1", NULL), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    OK(def.im.items_num > 0);
    const graph_source_t warns = {.query = warning_query};
    EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &warns, &series, errbuf), errbuf);
    EXPECT_EQ_INT(0, def.im.items_num);
    /* and the warning of a query that did not fail is not an error */
    EXPECT_EQ_STR("", errbuf);
    EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
    EXPECT_EQ_INT(1, def.im.no_data);
    reset(&def, &series);

    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a:1;line b:2", NULL), errbuf);
    graph_serie_t swap = series.ptr[0];
    series.ptr[0] = series.ptr[1];
    series.ptr[1] = swap;
    EXPECT_EQ_INT(-1, graph_def_build(&def, &series, errbuf));
    EXPECT_EQ_STR("the series are not the ones of the elements of the graph", errbuf);
    reset(&def, &series);

    /* a build that fails half made: a time that is out of range with the times of the
     * graph. The image has no items, and the series keep their data. */
    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a:1;line b:2;vrule start+7990y", NULL),
                      errbuf);
    EXPECT_EQ_INT(-1, graph_def_build(&def, &series, errbuf));
    EXPECT_EQ_STR("the time 'start+7990y' is out of range", errbuf);
    EXPECT_EQ_INT(0, def.im.items_num);
    OK(def.im.items == NULL);
    EXPECT_EQ_INT(2, series.num);
    OK(series.ptr[0].data != NULL);
    OK(series.ptr[1].data != NULL);
    EXPECT_EQ_DOUBLE(1.0, series.ptr[0].data[0]);
    /* that is drawn without data */
    EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
    EXPECT_EQ_INT(1, def.im.no_data);
    /* and the series can be built without what failed */
    def.elems_num--;
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    def.elems_num++;
    EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
    EXPECT_EQ_INT(0, def.im.no_data);
    reset(&def, &series);

    /* the image can be freed again */
    graph_image_t im;
    graph_image_init(&im);
    im.title = strdup("title");
    im.watermark = strdup("mark");
    CHECK_NOT_NULL(im.title);
    graph_image_free(&im);
    OK(im.title == NULL);
    OK(im.heatmap == NULL);
    graph_image_free(&im);

    return 0;
}

/* The alternative grid needs a width for its labels: the one that was set is the
 * same after any number of drawings */
DEF_TEST(alt_grid_width)
{
    graph_def_t def;
    graph_series_t series;

    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line 0.0001:1", NULL), errbuf);
    CHECK_ZERO(graph_def_set(&def, "alt-y-grid", "true", errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    int unitslength = def.im.unitslength;
    long xorigin = left_place(&def);
    OK(xorigin > 0);
    OK(def.im.grid_unitslength > 0);
    for (int i = 0; i < 3; i++) {
        EXPECT_EQ_INT64(xorigin, left_place(&def));
        EXPECT_EQ_INT(unitslength, def.im.unitslength);
    }

    /* the public functions do not change it either */
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    for (int i = 0; i < 3; i++) {
        CHECK_ZERO(graph_size_location(&def.im, cache, 1, errbuf));
        CHECK_ZERO(graph_prepare(&def.im, errbuf));
        EXPECT_EQ_INT(unitslength, def.im.unitslength);
    }
    xvg_font_face_cache_destroy(cache);
    reset(&def, &series);

    return 0;
}

/* A parameter in a legend is text: its {{label}} is not replaced, and \{ is a { */
DEF_TEST(legend_params)
{
    const graph_source_t source = {.query = fake_query};
    graph_def_t def;
    graph_series_t series = {0};
    graph_pairs_t params = {0};

    graph_def_init(&def);
    CHECK_ZERO(graph_pairs_add(&params, "who", "{{host}} {{__name__}} {x} \\{{name}}"));
    EXPECT_EQ_INT_STR(0, graph_def_parse(&def, "start: 1700000000\nend: 1700003600\n"
                                         "params:\n  who:\n"
                                         "timeseries:\n  draw:\n"
                                         "    - line: a@web:1\n"
                                         "      legend: \"${who} {{host}} \\\\{{host}}\"\n"
                                         "    - hrule: 5\n      legend: \"${who}\"\n",
                                         &params, errbuf), errbuf);
    graph_pairs_reset(&params);
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
    EXPECT_EQ_INT(1, series.num);
    EXPECT_EQ_STR("{{host}} {{__name__}} {x} \\{{name}} web {{host}}", series.ptr[0].legend);
    /* the legend of a rule has no labels: the value is as it is */
    EXPECT_EQ_STR("{{host}} {{__name__}} {x} \\{{name}}", def.elems[1].legend);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    reset(&def, &series);

    /* a \ at the end of a value does not escape the {{label}} after it, and in the
     * template \\ is a \ */
    graph_def_init(&def);
    CHECK_ZERO(graph_pairs_add(&params, "who", "foo\\"));
    EXPECT_EQ_INT_STR(0, graph_def_parse(&def, "start: 1700000000\nend: 1700003600\n"
                                         "params:\n  who:\n"
                                         "timeseries:\n  draw:\n"
                                         "    - line: a@web:1\n"
                                         "      legend: \"${who}{{host}} \\\\\\\\{{host}}\"\n",
                                         &params, errbuf), errbuf);
    graph_pairs_reset(&params);
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
    EXPECT_EQ_INT(1, series.num);
    EXPECT_EQ_STR("foo\\web \\web", series.ptr[0].legend);
    reset(&def, &series);

    /* a legend with only a value of a parameter is fixed: it is the same in all */
    graph_def_init(&def);
    CHECK_ZERO(graph_pairs_add(&params, "who", "{{host}}"));
    EXPECT_EQ_INT_STR(0, graph_def_parse(&def, "start: 1700000000\nend: 1700003600\n"
                                         "params:\n  who:\n"
                                         "timeseries:\n  draw:\n"
                                         "    - line: a@web:1,a@db:2\n"
                                         "      legend: \"${who}\"\n",
                                         &params, errbuf), errbuf);
    graph_pairs_reset(&params);
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
    EXPECT_EQ_INT(2, series.num);
    /* the same legend twice: the labels that differ are added */
    EXPECT_EQ_STR("{{host}} (web)", series.ptr[0].legend);
    EXPECT_EQ_STR("{{host}} (db)", series.ptr[1].legend);
    reset(&def, &series);

    return 0;
}

/* Steps and times with milliseconds, and the axis of time of a few seconds */
DEF_TEST(milliseconds)
{
    graph_def_t def;
    graph_series_t series;

    /* a step of 250 ms in a minute: 240 values, from the multiples of the step */
    static const char *const quarter[][2] = {
        {"start", "1700000000.130"}, {"end", "1700000060.130"}, {"step", "250ms"},
    };
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", quarter, 3), errbuf);
    EXPECT_EQ_INT64(250, def.im.step);
    EXPECT_EQ_INT64(S(1700000000), def.im.start);
    EXPECT_EQ_INT64(S(1700000060), def.im.end);
    EXPECT_EQ_INT(240, (int)series.ptr[0].num);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    reset(&def, &series);

    /* without a step it is not less than 10 seconds, as the samples */
    static const char *const minute[][2] = {
        {"start", "1700000000.130"}, {"end", "1700000060.130"},
    };
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", minute, 2), errbuf);
    EXPECT_EQ_INT64(S(10), def.im.step);
    reset(&def, &series);

    /* two seconds: a grid of 100 ms with labels every 500 ms */
    static const char *const two[][2] = {
        {"start", "1700000000"}, {"end", "1700000002"}, {"step", "10ms"}, {"utc", "true"},
    };
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", two, 4), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT(TMT_MILLISECOND, def.im.xlab_user.gridtm);
    EXPECT_EQ_INT(100, (int)def.im.xlab_user.gridst);
    EXPECT_EQ_INT(TMT_MILLISECOND, def.im.xlab_user.labtm);
    EXPECT_EQ_INT(500, (int)def.im.xlab_user.labst);
    EXPECT_EQ_STR("%H:%M:%S.%L", def.im.xlab_user.stst);
    reset(&def, &series);

    /* the lines of milliseconds are at their multiples, also before 1970 */
    EXPECT_EQ_INT64(S(1700000000) + 500,
                    graph_time_grid_first(S(1700000000) + 730, TMT_MILLISECOND, 500, 1));
    EXPECT_EQ_INT64(-1000, graph_time_grid_first(-730, TMT_MILLISECOND, 500, 1));
    EXPECT_EQ_INT64(-500, graph_time_grid_next(-1000, TMT_MILLISECOND, 500, 1));
    /* and the ones of seconds at whole seconds */
    EXPECT_EQ_INT64(S(1700000000), graph_time_grid_first(S(1700000000) + 730, TMT_SECOND, 1, 1));
    EXPECT_EQ_INT64(S(1700000001), graph_time_grid_next(S(1700000000), TMT_SECOND, 1, 1));

    /* %L is the milliseconds, and %%L is not */
    struct tm tm;
    long ms = 0;
    char label[64];
    OK(graph_timestamp_to_tm(&tm, &ms, 1700000000.25, 1));
    EXPECT_EQ_INT(250, (int)ms);
    EXPECT_EQ_INT(20, tm.tm_sec);
    OK(graph_strftime(label, sizeof(label), "%S.%L %%L", &tm, ms) > 0);
    EXPECT_EQ_STR("20.250 %L", label);
    /* a time before 1970 is in the second before it */
    OK(graph_timestamp_to_tm(&tm, &ms, -0.5, 1));
    EXPECT_EQ_INT(500, (int)ms);
    EXPECT_EQ_INT(59, tm.tm_sec);
    EXPECT_EQ_INT(69, tm.tm_year);
    /* a format that does not fit makes no text */
    char format[GRAPH_STRFTIME_FORMAT_MAX + 10];
    memset(format, 'x', sizeof(format) - 1);
    format[sizeof(format) - 1] = '\0';
    EXPECT_EQ_INT(0, (int)graph_strftime(label, sizeof(label), format, &tm, ms));

    return 0;
}

/* The steps start at the multiples of the step in the clock of the graph: a day starts
 * at midnight of the local time, and an hour at its minute 0 also with an offset of half
 * an hour. The times in UTC are aligned to the ones of UTC. */
DEF_TEST(local_steps)
{
    static const struct {
        const char *tz;
        const char *step;
        bool utc;
        int hour;   /* of the start, -1: any */
        int min;
    } cases[] = {
        {"CET-1CEST,M3.5.0,M10.5.0/3", "1d", false, 0, 0},
        {"CET-1CEST,M3.5.0,M10.5.0/3", "1d", true, 0, 0},
        {"CET-1CEST,M3.5.0,M10.5.0/3", "1h", false, -1, 0},
        {"IST-5:30", "1h", false, -1, 0},
        {"IST-5:30", "1d", false, 0, 0},
        {"IST-5:30", "1d", true, 0, 0},
        {"<-03>3", "6h", false, -1, 0},
        {"UTC0", "1d", false, 0, 0},
    };
    char *saved = getenv("TZ") != NULL ? strdup(getenv("TZ")) : NULL;

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        setenv("TZ", cases[i].tz, 1);
        tzset();
        const char *const options[][2] = {
            {"start", "1700000000"}, {"end", "1701000000"}, {"step", cases[i].step},
            {"utc", cases[i].utc ? "true" : "false"},
        };
        graph_def_t def;
        graph_series_t series;
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", options, 4), errbuf);
        struct tm tm;
        time_t start = (time_t)(def.im.start / 1000);
        OK(def.im.start % 1000 == 0);
        CHECK_NOT_NULL(cases[i].utc ? gmtime_r(&start, &tm) : localtime_r(&start, &tm));
        if (cases[i].hour >= 0)
            OK1(tm.tm_hour == cases[i].hour, cases[i].tz);
        OK1(tm.tm_min == cases[i].min, cases[i].tz);
        OK1(tm.tm_sec == 0, cases[i].tz);
        OK(def.im.start <= S(1700000000));
        OK((def.im.end - def.im.start) % def.im.step == 0);
        OK(S(1701000000) - def.im.end < def.im.step);
        reset(&def, &series);
    }

    if (saved != NULL)
        setenv("TZ", saved, 1);
    else
        unsetenv("TZ");
    tzset();
    free(saved);
    return 0;
}

/* What the review found in the drawing */
DEF_TEST(drawing)
{
    graph_def_t def;
    graph_series_t series;

    /* the major lines of a logarithmic axis with many decades are at the exponents that
     * are multiples of the step between them, also when they are positive */
    static const char *const decades[][2] = {
        {"logarithmic", "true"}, {"lower-limit", "10000"}, {"upper-limit", "1e16"},
        {"rigid", "true"}, {"height", "100"},
    };
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:100000", decades, 5), errbuf);
    CHECK_ZERO(graph_def_build(&def, &series, errbuf));
    EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
    reset(&def, &series);
    static const struct { int exp, exfrac, major; } majors[] = {
        {4, 3, 6}, {3, 3, 3}, {5, 3, 6}, {-4, 3, -3}, {-3, 3, -3}, {-2, 3, 0}, {0, 3, 0},
        {7, 6, 12}, {-7, 6, -6}, {4, 1, 4}, {-4, 1, -4},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(majors); i++)
        EXPECT_EQ_INT(majors[i].major, graph_log_major_exp(majors[i].exp, majors[i].exfrac));

    /* the labels of the alternative grid are in every line if they have place for it:
     * the pixels between them, not the values */
    static const char *const alt[][2] = {
        {"alt-y-grid", "true"}, {"lower-limit", "0"}, {"upper-limit", "7"}, {"rigid", "true"},
        {"height", "400"},
    };
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:0,b:7", alt, 5), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT(1, def.im.ygrid_scale.labfact);
    reset(&def, &series);
    static const char *const alt_low[][2] = {
        {"alt-y-grid", "true"}, {"lower-limit", "0"}, {"upper-limit", "7"}, {"rigid", "true"},
        {"height", "60"},
    };
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:0,b:7", alt_low, 5), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT(2, def.im.ygrid_scale.labfact);
    reset(&def, &series);
    /* and with values that are zero */
    static const char *const alt_zero[][2] = {{"alt-y-grid", "true"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:0", alt_zero, 1), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    reset(&def, &series);

    /* a value near DBL_MAX with limits far from each other is not drawn at infinity */
    static const char *const far[][2] = {
        {"lower-limit", "-1e308"}, {"upper-limit", "5e307"}, {"rigid", "true"},
    };
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1.7e308;area b:1.7e308", far, 3),
                      errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    OK(isfinite(graph_ytr(&def.im, 1.7e308)));
    OK(isfinite(graph_ytr(&def.im, -1.7e308)));
    reset(&def, &series);

    /* without data the limits that were set are kept, also without rigid */
    static const char *const min_set[][2] = {{"lower-limit", "5"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:x", min_set, 1), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT(1, def.im.no_data);
    /* the range is made round, as with data, from the limit and not from 0 */
    OK1((def.im.minval >= 4.0) && (def.im.minval <= 5.0), "the lower limit is near 5");
    OK(def.im.maxval > 5.0);
    reset(&def, &series);
    static const char *const max_set[][2] = {{"upper-limit", "-5"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:x", max_set, 1), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    OK1((def.im.maxval >= -5.0) && (def.im.maxval <= -4.0), "the upper limit is near -5");
    OK(def.im.minval < -5.0);
    reset(&def, &series);
    static const char *const both_set[][2] = {{"lower-limit", "100"}, {"upper-limit", "200"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "area a:x", both_set, 2), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    OK1((def.im.minval >= 90.0) && (def.im.minval <= 100.0), "the lower limit is near 100");
    OK1((def.im.maxval >= 200.0) && (def.im.maxval <= 210.0), "the upper limit is near 200");
    reset(&def, &series);
    static const char *const log_set[][2] = {{"logarithmic", "true"}, {"lower-limit", "1000"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:x", log_set, 2), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(1000.0, def.im.minval);
    OK(def.im.maxval > 1000.0);
    reset(&def, &series);
    /* and without any, the dummy ones */
    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a:x", NULL), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(0.0, def.im.minval);
    reset(&def, &series);

    /* the names of the rows are at the upper edge only in the buckets of a histogram */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "0.1:1,1:2", "name",
                                 "    cumulative: true\n"), errbuf);
    OK(def.im.heatmap->label_at_edge);
    reset(&def, &series);
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "0:1,1:2,2:3", "name", ""), errbuf);
    OK(!def.im.heatmap->label_at_edge);
    reset(&def, &series);

    /* a heatmap without colors, as one that is not built, has cells that are not seen */
    graph_heatmap_t empty = {0};
    xvg_color_t none = graph_heatmap_color(&empty, 5);
    OK(none.a == 0);

    return 0;
}

/* The pixels of an image, to compare it with others */
static uint64_t image_hash(const xvg_surface_t *surface)
{
    uint64_t hash = 1469598103934665603ull;
    const unsigned char *data = xvg_surface_get_data(surface);
    size_t size = (size_t)xvg_surface_get_stride(surface) * (size_t)xvg_surface_get_height(surface);
    for (size_t i = 0; i < size; i++)
        hash = (hash ^ data[i]) * 1099511628211ull;
    return hash;
}

static const char api_template[] =
    "title: CPU of ${host}\n"
    "start: '1700000000'\n"
    "end: '1700003600'\n"
    "width: ${width}\n"
    "params:\n"
    "  host:\n"
    "  width: 400\n"
    "  position: bottom\n"
    "timeseries:\n"
    "  legend:\n"
    "    position: ${position}\n"
    "  draw:\n"
    "    - area: ${host}:1,b:2\n"
    "      stack: s\n"
    "    - line: c:3\n";

/* The graph of a template with the values of a request, drawn: the hash of its pixels,
 * or 0 on error */
static uint64_t draw_request(const graph_template_t *tpl, const char *host, char *err)
{
    const graph_source_t source = {.query = fake_query};
    graph_view_t view = GRAPH_VIEW_INIT;
    uint64_t hash = 0;

    if (graph_pairs_add(&view.params, "host", host) != 0)
        return 0;
    graph_t *graph = graph_new(tpl, &view, err);
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);
    if ((graph != NULL) && (graph_resolve(graph, &source, err) == 0) &&
        (graph_build(graph, err) == 0)) {
        xvg_surface_t *surface = graph_draw(graph, cache, err);
        if (surface != NULL)
            hash = image_hash(surface);
        xvg_surface_destroy(surface);
    }
    xvg_font_face_cache_destroy(cache);
    graph_free(graph);
    graph_pairs_reset(&view.params);
    return hash;
}

typedef struct {
    const graph_template_t *tpl;
    const char *host;
    uint64_t hash;
    char errbuf[GRAPH_ERROR_SIZE];
} api_thread_t;

static void *api_thread(void *arg)
{
    api_thread_t *t = arg;
    for (int i = 0; i < 5; i++) {
        uint64_t hash = draw_request(t->tpl, t->host, t->errbuf);
        /* every drawing of the same request is the same image */
        if ((i > 0) && (hash != t->hash)) {
            t->hash = 0;
            break;
        }
        t->hash = hash;
    }
    return NULL;
}

/* A template is loaded once and drawn for several requests, also at the same time from
 * several threads: it does not change */
DEF_TEST(api)
{
    graph_template_t *tpl = graph_template_parse(api_template, errbuf);
    CHECK_NOT_NULL(tpl);
    EXPECT_EQ_INT(3, graph_template_params(tpl)->num);

    /* the requests have their parameters, and the template keeps its defaults */
    const graph_source_t source = {.query = fake_query};
    graph_view_t view = GRAPH_VIEW_INIT;
    CHECK_ZERO(graph_pairs_add(&view.params, "host", "web1"));
    graph_t *web = graph_new(tpl, &view, errbuf);
    CHECK_NOT_NULL(web);
    EXPECT_EQ_STR("CPU of web1", web->def.im.title);
    EXPECT_EQ_STR("web1:1,b:2", web->def.elems[0].value);
    EXPECT_EQ_INT(400, (int)web->def.im.xsize);
    graph_pairs_reset(&view.params);
    CHECK_ZERO(graph_pairs_add(&view.params, "host", "db1"));
    CHECK_ZERO(graph_pairs_add(&view.params, "width", "300"));
    view.title = "the title of the request";
    view.height = 200;
    view.utc = 1;
    graph_t *db = graph_new(tpl, &view, errbuf);
    CHECK_NOT_NULL(db);
    EXPECT_EQ_STR("the title of the request", db->def.im.title);
    EXPECT_EQ_STR("db1:1,b:2", db->def.elems[0].value);
    EXPECT_EQ_INT(300, (int)db->def.im.xsize);
    EXPECT_EQ_INT(200, (int)db->def.im.ysize);
    OK(db->def.im.extra_flags & GRAPH_FORCE_UTC_TIME);
    OK(!(web->def.im.extra_flags & GRAPH_FORCE_UTC_TIME));
    EXPECT_EQ_STR("CPU of web1", web->def.im.title);
    const graph_params_t *params = graph_template_params(tpl);
    EXPECT_EQ_INT(0, params->ptr[0].values.num);
    EXPECT_EQ_STR("400", params->ptr[1].values.ptr[0]);
    graph_pairs_reset(&view.params);
    view = GRAPH_VIEW_INIT;

    /* resolved, built and drawn, and drawn again with the same result */
    EXPECT_EQ_INT(-1, graph_build(web, errbuf));
    EXPECT_EQ_STR("the graph is not resolved", errbuf);
    EXPECT_EQ_INT_STR(0, graph_resolve(web, &source, errbuf), errbuf);
    EXPECT_EQ_INT(3, (int)web->series.num);
    EXPECT_EQ_INT_STR(0, graph_build(web, errbuf), errbuf);
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);
    xvg_surface_t *first = graph_draw(web, cache, errbuf);
    xvg_surface_t *second = graph_draw(web, cache, errbuf);
    CHECK_NOT_NULL(first);
    CHECK_NOT_NULL(second);
    OK(image_hash(first) == image_hash(second));
    xvg_surface_destroy(first);
    xvg_surface_destroy(second);
    xvg_font_face_cache_destroy(cache);
    graph_free(web);
    graph_free(db);

    /* the errors of a request: a parameter without value, one that the template does not
     * have, and a value that is not valid where it is */
    OK(graph_new(tpl, &view, errbuf) == NULL);
    EXPECT_EQ_STR("the template needs a value of: host", errbuf);
    CHECK_ZERO(graph_pairs_add(&view.params, "host", "web1"));
    CHECK_ZERO(graph_pairs_add(&view.params, "other", "x"));
    OK(graph_new(tpl, &view, errbuf) == NULL);
    EXPECT_EQ_STR("the template has no parameter 'other'", errbuf);
    graph_pairs_reset(&view.params);
    CHECK_ZERO(graph_pairs_add(&view.params, "host", "web1"));
    CHECK_ZERO(graph_pairs_add(&view.params, "width", "wide"));
    OK(graph_new(tpl, &view, errbuf) == NULL);
    EXPECT_EQ_STR("width: invalid value 'wide'", errbuf);
    graph_pairs_reset(&view.params);
    CHECK_ZERO(graph_pairs_add(&view.params, "host", "web1"));
    CHECK_ZERO(graph_pairs_add(&view.params, "position", "middle"));
    OK(graph_new(tpl, &view, errbuf) == NULL);
    EXPECT_EQ_STR("timeseries.legend.position: invalid value 'middle'", errbuf);
    graph_pairs_reset(&view.params);
    /* a value of the view */
    CHECK_ZERO(graph_pairs_add(&view.params, "host", "web1"));
    view.zoom = 50;
    OK(graph_new(tpl, &view, errbuf) == NULL);
    EXPECT_EQ_STR("invalid value '50' of 'zoom'", errbuf);
    graph_pairs_reset(&view.params);
    view = GRAPH_VIEW_INIT;

    /* the same template from several threads */
    api_thread_t threads[4] = {
        {.tpl = tpl, .host = "web1"}, {.tpl = tpl, .host = "db1"},
        {.tpl = tpl, .host = "web1"}, {.tpl = tpl, .host = "db1"},
    };
    pthread_t ids[STATIC_ARRAY_SIZE(threads)];
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(threads); i++)
        CHECK_ZERO(pthread_create(&ids[i], NULL, api_thread, &threads[i]));
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(threads); i++)
        CHECK_ZERO(pthread_join(ids[i], NULL));
    char alone[GRAPH_ERROR_SIZE];
    uint64_t web_hash = draw_request(tpl, "web1", alone);
    uint64_t db_hash = draw_request(tpl, "db1", alone);
    OK(web_hash != 0);
    OK(db_hash != 0);
    OK(web_hash != db_hash);
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(threads); i++)
        OK1(threads[i].hash == (strcmp(threads[i].host, "web1") == 0 ? web_hash : db_hash),
            threads[i].errbuf);
    graph_template_free(tpl);

    /* a definition that is not of a template is taken by the graph */
    graph_def_t def;
    CHECK_ZERO(graph_def_init(&def));
    CHECK_NOT_NULL(graph_def_elem_append(&def, "line", "a:1", errbuf));
    CHECK_ZERO(graph_def_set(&def, "start", "1700000000", errbuf));
    CHECK_ZERO(graph_def_set(&def, "end", "1700003600", errbuf));
    view.width = 500;
    graph_t *lines = graph_new_def(&def, &view, errbuf);
    CHECK_NOT_NULL(lines);
    EXPECT_EQ_INT(0, (int)def.elems_num);
    EXPECT_EQ_INT(500, (int)lines->def.im.xsize);
    EXPECT_EQ_INT_STR(0, graph_resolve(lines, &source, errbuf), errbuf);
    EXPECT_EQ_INT_STR(0, graph_build(lines, errbuf), errbuf);
    graph_free(lines);
    graph_def_reset(&def);

    /* and a font of the template is the one of its graph, also when it is moved */
    tpl = graph_template_parse("theme:\n  fonts:\n    title: 12:DejaVu Serif\n"
                               DRAW_TS("line: a:1\n"), errbuf);
    CHECK_NOT_NULL(tpl);
    graph_t *fonts = graph_new(tpl, &view, errbuf);
    CHECK_NOT_NULL(fonts);
    EXPECT_EQ_STR("DejaVu Serif", fonts->def.im.text_prop[TEXT_PROP_TITLE].font[0]);
    OK(fonts->def.im.text_prop[TEXT_PROP_TITLE].font == fonts->def.fonts[TEXT_PROP_TITLE]);
    graph_free(fonts);
    graph_template_free(tpl);

    return 0;
}

/* The errors of a template that is loaded, and the ones of its requests */
DEF_TEST(api_load)
{
    static const struct { const char *text; const char *error; } load[] = {
        {"title: ${none}\n" DRAW_TS("line: a\n"), "unknown parameter '${none}'"},
        {"params:\n  p: a\ntitle: ${p:quote}\n" DRAW_TS("line: a\n"), "is only for queries"},
        {"params:\n  p: a\ntitle: ${p:}\n" DRAW_TS("line: a\n"), "has no modifier"},
        {"params:\n  p: a\n" DRAW_TS("line: m{l=${p:other}}\n"), "it can be quote"},
        {"width: wide\n" DRAW_TS("line: a\n"), "width: invalid value 'wide'"},
        {"params:\n  p: a\n" DRAW_TS("line: a\n      nokey: ${p}\n"), "unknown option"},
        {"title: a\n", "it has no type of graph"},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(load); i++) {
        graph_template_t *tpl = graph_template_parse(load[i].text, errbuf);
        OK1(tpl == NULL, load[i].text);
        OK1(strstr(errbuf, load[i].error) != NULL, errbuf);
        graph_template_free(tpl);
    }

    /* what depends on the values is checked in the requests: also the defaults, that a
     * request can replace */
    static const char *const later[] = {
        "params:\n  w:\nwidth: ${w}\n" DRAW_TS("line: a\n"),
        "params:\n  w: wide\nwidth: ${w}\n" DRAW_TS("line: a\n"),
        "params:\n  p:\n    - a\n    - b\n" DRAW_TS("line: m{l=${p:quote}}\n"),
        "params:\n  p: web-1\n" DRAW_TS("line: m{l=\"${p}\"}\n"),
        "params:\n  c: nocolor\n" DRAW_TS("line: a\n      color: ${c}\n"),
        "params:\n  h: x\nheatmap:\n  query: m\n  axis:\n    left:\n      scale: log\n"
        "      min: ${h}\n",
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(later); i++) {
        graph_template_t *tpl = graph_template_parse(later[i], errbuf);
        OK1(tpl != NULL, errbuf);
        graph_template_free(tpl);
    }
    graph_template_t *tpl = graph_template_parse(later[2], errbuf);
    CHECK_NOT_NULL(tpl);
    graph_view_t view = GRAPH_VIEW_INIT;
    OK(graph_new(tpl, &view, errbuf) == NULL);
    OK1(strstr(errbuf, "use ${p:quotelist}") != NULL, errbuf);
    CHECK_ZERO(graph_pairs_add(&view.params, "p", "x"));
    graph_t *graph = graph_new(tpl, &view, errbuf);
    CHECK_NOT_NULL(graph);
    EXPECT_EQ_STR("m{l=\"x\"}", graph->def.elems[0].value);
    graph_free(graph);
    graph_pairs_reset(&view.params);
    graph_template_free(tpl);

    return 0;
}

/* What a request can not do: a step over its range, a grid of time that does not end
 * and a legend that ends as a control code */
DEF_TEST(request_limits)
{
    graph_def_t def;
    graph_series_t series;

    /* a step that is longer than the range: aligned to it the graph was the step before
     * the one of the end, that was not asked */
    static const char *const over[][2] = {{"start", "1699998000"}, {"end", "1700001600"},
                                          {"step", "7200"}};
    EXPECT_EQ_INT(-1, resolve_with(&def, &series, "line a:1", over, 3));
    EXPECT_EQ_STR("the step of 7200s is too big for the graph", errbuf);
    reset(&def, &series);
    static const char *const forever[][2] = {{"start", "end-57y"}, {"end", "1700000000"},
                                             {"step", "31536000000000"}};
    EXPECT_EQ_INT(-1, resolve_with(&def, &series, "line a:1", forever, 3));
    EXPECT_EQ_STR("the step of 31536000000000s is too big for the graph", errbuf);
    reset(&def, &series);
    static const char *const whole[][2] = {{"step", "3600"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", whole, 1), errbuf);
    EXPECT_EQ_INT64(S(3600), def.im.end - def.im.start);   /* a step, as long as the range */
    reset(&def, &series);

    /* a step of seconds that is not an int goes on, it does not go back */
    EXPECT_EQ_INT64(S(3000000000LL), graph_time_grid_next(0, TMT_SECOND, 3000000000L, 1));
    EXPECT_EQ_INT64(S(1700000000LL + 3162240000LL),
                    graph_time_grid_next(S(1700000000), TMT_SECOND, 3162240000L, 0));
    EXPECT_EQ_INT64(S(90), graph_time_grid_next(S(30), TMT_SECOND, 60, 1));
    static const char *const seconds[][2] = {
        {"x-grid", "second:3000000000:second:3000000000:second:3000000000:0:%H"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", seconds, 1), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    reset(&def, &series);

    /* a range of centuries has lines of years, not of months: 2020 years in 600 pixels
     * have a label every 200 years */
    static const char *const centuries[][2] = {{"start", "end-2020y"}, {"end", "1700000000"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", centuries, 2), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT(TMT_YEAR, (int)def.im.xlab_user.gridtm);
    EXPECT_EQ_INT(100, (int)def.im.xlab_user.gridst);
    EXPECT_EQ_INT(TMT_YEAR, (int)def.im.xlab_user.labtm);
    EXPECT_EQ_INT(200, (int)def.im.xlab_user.labst);
    reset(&def, &series);
    /* and the ones of the table are as they were */
    static const char *const decades[][2] = {{"start", "end-30y"}, {"end", "1700000000"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", decades, 2), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT(TMT_MONTH, (int)def.im.xlab_user.labtm);
    reset(&def, &series);

    /* a name that ends with a backslash, with a space after it in the table of stats: they
     * were taken as a control code that is not known */
    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line a\\:1,b\\q:2 stats=avg", NULL), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    bool found = false;
    for (long i = 0; i < def.im.items_num; i++)
        found = found || (strcmp(def.im.items[i].legend, "  a\\ \\.") == 0);
    OK(found);
    reset(&def, &series);

    return 0;
}

/* The second part of the review: the hours of the grid after a change of the daylight
 * saving time, the steps of a pixel, the limits that were set and a title of many words */
DEF_TEST(review_medium)
{
    graph_def_t def;
    graph_series_t series;

    /* every two and every four hours: the hour 2 of the 29th of March does not exist, and
     * the lines after it are at the hours of the grid, not at 3, 5, 7 ... */
    setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
    tzset();
    static const long hours[] = {2, 3, 4};
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(hours); i++) {
        time_t ti = grid_first_s(local_time(2026, 3, 28, 12), TMT_HOUR, hours[i], 0);
        struct tm tm;
        int lines = 0;
        while (ti < local_time(2026, 3, 30, 12)) {
            time_t next = grid_next_s(ti, TMT_HOUR, hours[i], 0);
            OK(next > ti);
            OK(next - ti <= (hours[i] + 1) * 3600);
            ti = next;
            localtime_r(&ti, &tm);
            if ((tm.tm_hour % hours[i] != 0) || (tm.tm_min != 0))
                printf("# a line every %ld hours at %02d:%02d of the day %d\n", hours[i],
                       tm.tm_hour, tm.tm_min, tm.tm_mday);
            EXPECT_EQ_INT(0, tm.tm_hour % (int)hours[i]);
            EXPECT_EQ_INT(0, tm.tm_min);
            lines++;
        }
        /* 48 hours of the clock, and the one that does not exist has no line */
        EXPECT_EQ_INT((int)(48 / hours[i]) - (hours[i] == 2 ? 1 : 0), lines);
    }
    unsetenv("TZ");
    tzset();

    /* steps that are shorter than a pixel are joined, they are not lost: 8 steps in 4
     * pixels, with a peak in the second one of a pixel */
    static const double samples[] = {0, 9, 0, 0, NAN, NAN, 7, 1};
    static const struct { cf_t cf; double want[4]; } joined[] = {
        {GRAPH_CF_MAXIMUM, {9, 0, NAN, 7}}, {GRAPH_CF_MINIMUM, {0, 0, NAN, 1}},
        {GRAPH_CF_AVERAGE, {4.5, 0, NAN, 4}}, {GRAPH_CF_LAST, {9, 0, NAN, 1}},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(joined); i++) {
        graph_image_t im;
        graph_image_init(&im);
        im.xsize = 4;
        im.start = 0;
        im.end = 8000;
        im.step = 1000;
        graph_item_t *item = graph_item_add(&im, GF_LINE);
        CHECK_NOT_NULL(item);
        item->data = malloc(sizeof(samples));
        CHECK_NOT_NULL(item->data);
        memcpy(item->data, samples, sizeof(samples));
        item->data_first = 1;   /* the item frees it */
        item->start = 0;
        item->end = 8000;
        item->step = 1000;
        item->cf = joined[i].cf;
        EXPECT_EQ_INT_STR(0, graph_data_proc(&im, errbuf), errbuf);
        for (size_t n = 0; n < 4; n++) {
            if (isnan(joined[i].want[n]))
                OK(isnan(im.items[0].p_data[n]));
            else
                EXPECT_EQ_DOUBLE(joined[i].want[n], im.items[0].p_data[n]);
        }
        /* a step that is not shorter than the pixel is in all its pixels, as it was */
        im.items[0].step = 4000;
        EXPECT_EQ_INT_STR(0, graph_data_proc(&im, errbuf), errbuf);
        EXPECT_EQ_DOUBLE(0, im.items[0].p_data[0]);
        EXPECT_EQ_DOUBLE(0, im.items[0].p_data[1]);
        EXPECT_EQ_DOUBLE(9, im.items[0].p_data[2]);
        EXPECT_EQ_DOUBLE(9, im.items[0].p_data[3]);
        graph_image_free(&im);
    }

    /* a rigid limit at the other side of the data is the limit of the axis */
    static const char *const lower[][2] = {{"lower-limit", "100"}, {"rigid", "true"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5", lower, 2), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(100, def.im.minval);
    OK(def.im.maxval > 100);
    reset(&def, &series);
    static const char *const upper[][2] = {{"upper-limit", "0"}, {"rigid", "true"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5", upper, 2), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(0, def.im.maxval);
    OK(def.im.minval < 0);
    reset(&def, &series);
    static const char *const zero[][2] = {{"lower-limit", "0"}, {"rigid", "true"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:-5", zero, 2), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(0, def.im.minval);
    OK(def.im.maxval > 0);
    reset(&def, &series);

    /* the zoom of a request in a locale with a decimal comma: it was written with it,
     * and read with a point */
    if (comma_locale() != NULL) {
        graph_template_t *tpl = graph_template_parse("timeseries:\n  draw:\n    - line: a:1\n",
                                                     errbuf);
        CHECK_NOT_NULL(tpl);
        graph_view_t view = GRAPH_VIEW_INIT;
        view.zoom = 1.5;
        graph_t *graph = graph_new(tpl, &view, errbuf);
        OK(graph != NULL);
        if (graph != NULL)
            EXPECT_EQ_DOUBLE(1.5, graph->def.im.zoom);
        else
            printf("# %s\n", errbuf);
        graph_free(graph);
        graph_template_free(tpl);
        setlocale(LC_NUMERIC, "C");
    } else {
        printf("# there is no locale with a decimal comma: the zoom is not tested\n");
    }

    /* a title of many words in a font where all of them fit: its width is not measured
     * for every word */
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);
    size_t words = 12000;
    char *title = malloc(words * 3 + 1);
    CHECK_NOT_NULL(title);
    for (size_t i = 0; i < words; i++)
        memcpy(title + 3 * i, "ab ", 3);
    title[words * 3] = '\0';
    const char *const small[][2] = {{"title", title}, {"font", "title:0.01"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", small, 2), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    xvg_surface_destroy(graph_def_draw(&def, cache, false, errbuf));
    clock_t begin = clock();
    graph_title_t split = graph_title_split(&def.im, cache);
    double seconds = (double)(clock() - begin) / CLOCKS_PER_SEC;
    printf("# a title of %zu words in %.2f seconds, in %d lines\n", words, seconds, split.count);
    OK(seconds < 5);
    OK(split.count >= 1);
    if (split.count >= 1)
        OK(strncmp(split.lines[0], "ab ab ab", 8) == 0);
    graph_title_free(&split);
    reset(&def, &series);
    /* and the lines of words are the ones that they were */
    static const char *const wrapped[][2] = {
        {"title", "one two three four five six seven eight nine ten eleven twelve "}, {"width", "100"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", wrapped, 2), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    xvg_surface_destroy(graph_def_draw(&def, cache, false, errbuf));
    split = graph_title_split(&def.im, cache);
    if (split.count > 0) {  /* with the fonts of the system */
        EXPECT_EQ_INT(2, split.count);
        OK(strncmp(split.lines[0], "one two", 7) == 0);
        size_t len = strlen(split.lines[0]);
        OK(split.lines[0][len - 1] != ' ');
        const text_prop_t *prop = &def.im.text_prop[TEXT_PROP_TITLE];
        OK(graph_text_width(cache, prop->font, prop->size, split.lines[0]) <= (float)def.im.ximg);
    }
    graph_title_free(&split);
    reset(&def, &series);
    xvg_font_face_cache_destroy(cache);
    free(title);

    return 0;
}

/* The last part of the review: the place of the labels of the axes, the graph area in
 * full size mode, the first pixel of a line and the checks of an image made by hand */
DEF_TEST(review_low)
{
    graph_def_t def;
    graph_series_t series;
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);

    /* the alternative grid with numbers that have exponent: their place was the one of
     * 30 digits, and with 1e300 the step was infinite and nothing was drawn */
    static const char *const alt[][2] = {{"alt-y-grid", "true"}, {"units-exponent", "0"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1e30,b:5e30", alt, 2), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    long xorigin = left_place(&def);
    printf("# the left of the graph with labels of 1e30: %ld\n", xorigin);
    OK(xorigin < 130);
    reset(&def, &series);
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1e300,b:5e300", alt, 2), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    OK(isfinite(def.im.ygrid_scale.gridstep));
    OK(def.im.ygrid_scale.gridstep > 0);
    reset(&def, &series);

    /* a label of an axis has place for some characters, not for hundreds of them */
    static const char *const stamp[][2] = {{"left-axis-formatter", "timestamp"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1e300,b:2e300", stamp, 1), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    xorigin = left_place(&def);
    OK(xorigin >= 0);
    OK(def.im.labels_needed <= 48);
    OK(def.im.ximg < 1200);
    reset(&def, &series);

    /* the right axis around zero has the prefix of its biggest value, and its labels
     * have their place */
    static const char *const right[][2] = {{"right-axis", "1:0"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:-5e9,b:5e9", right, 1), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
    CHECK_NOT_NULL(surface);
    xvg_surface_destroy(surface);
    OK(graph_left_labels_length(&def.im, cache) <= 12);    /* "-4.0 G", not -4000000000 */
    reset(&def, &series);
    static const char *const right_wide[][2] = {{"right-axis", "1000000:0"},
                                                {"right-axis-format", "%.0lf"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1,b:5", right_wide, 2), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    surface = graph_def_draw(&def, cache, false, errbuf);
    CHECK_NOT_NULL(surface);
    xvg_surface_destroy(surface);
    if (graph_text_width(cache, def.im.text_prop[TEXT_PROP_AXIS].font, 8, "0") > 0)
        OK(graph_left_labels_length(&def.im, cache) >= 7);  /* 5000000 */
    reset(&def, &series);

    /* full size mode: the legend of many series leaves a graph area, and an image
     * without place for it is an error */
    static const char *const full[][2] = {{"full-size-mode", "true"}, {"width", "600"},
                                          {"height", "200"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line many:40", full, 3), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    surface = graph_def_draw(&def, cache, false, errbuf);
    CHECK_NOT_NULL(surface);
    xvg_surface_destroy(surface);
    printf("# the graph area with 40 series in 600x200: %ldx%ld\n", def.im.xsize, def.im.ysize);
    EXPECT_EQ_INT(200, (int)def.im.yimg);
    OK(def.im.ysize >= 8);
    reset(&def, &series);
    static const char *const tiny[][2] = {{"full-size-mode", "true"}, {"width", "10"},
                                          {"height", "10"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1", tiny, 3), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    surface = graph_def_draw(&def, cache, false, errbuf);
    if (graph_text_width(cache, def.im.text_prop[TEXT_PROP_AXIS].font, 8, "0") > 0) {
        OK(surface == NULL);
        OK(strstr(errbuf, "has no place for the graph") != NULL);
    }
    xvg_surface_destroy(surface);
    reset(&def, &series);

    /* a series with a value only in its first step, that is the first pixel: it is drawn
     * there, in a line and in an area */
    static const char *const first[][2] = {{"width", "360"}, {"lower-limit", "0"},
                                           {"upper-limit", "10"}, {"rigid", "true"},
                                           {"x-grid", "none"}, {"y-grid", "none"}};
    static const char *const elems[] = {"line a:5", "area a:5"};
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(elems); i++) {
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, elems[i], first, 6), errbuf);
        for (size_t n = 1; n < series.ptr[0].num; n++)
            series.ptr[0].data[n] = NAN;
        EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
        surface = graph_def_draw(&def, cache, false, errbuf);
        CHECK_NOT_NULL(surface);
        long y = (long)graph_ytr(&def.im, i == 0 ? 5 : 2.5);
        OK(pixel(surface, def.im.xorigin, y) != pixel(surface, def.im.xorigin + 20, y));
        xvg_surface_destroy(surface);
        reset(&def, &series);
    }

    /* an image made by hand: the legend reads the data of the items before the image is
     * prepared, and a stacked item reads the one that it is over */
    graph_image_t im;
    graph_image_init(&im);
    im.xsize = 100;
    im.ysize = 50;
    im.start = 0;
    im.end = 8000;
    graph_item_t *item = graph_item_add(&im, GF_GPRINT);
    CHECK_NOT_NULL(item);
    item->vidx = 5;
    EXPECT_EQ_INT(-1, graph_size_location(&im, cache, 1, errbuf));
    EXPECT_EQ_STR("the item 1 has no data", errbuf);
    graph_image_free(&im);

    graph_image_init(&im);
    im.xsize = 100;
    im.ysize = 50;
    im.start = 0;
    im.end = 8000;
    item = graph_item_add(&im, GF_LINE);
    CHECK_NOT_NULL(item);
    item->data = calloc(8, sizeof(double));
    CHECK_NOT_NULL(item->data);
    item->data_first = 1;
    item->start = 0;
    item->end = 8000;
    item->step = 1000;
    item->stack = true;
    item->stack_over = 7;
    EXPECT_EQ_INT(-1, graph_size_location(&im, cache, 1, errbuf));
    OK(strstr(errbuf, "the item 1 is stacked over an item that is not") != NULL);
    im.items[0].step = 0;
    EXPECT_EQ_INT(-1, graph_size_location(&im, cache, 1, errbuf));
    EXPECT_EQ_STR("the data of the item 1 have no step or no time", errbuf);
    graph_image_free(&im);

    /* a graph that was never resolved says it when it is drawn */
    graph_template_t *tpl = graph_template_parse("timeseries:\n  draw:\n    - line: a:1\n", errbuf);
    CHECK_NOT_NULL(tpl);
    graph_view_t view = GRAPH_VIEW_INIT;
    graph_t *graph = graph_new(tpl, &view, errbuf);
    CHECK_NOT_NULL(graph);
    OK(graph_draw(graph, cache, errbuf) == NULL);
    EXPECT_EQ_STR("the graph is not resolved", errbuf);
    /* a range of some seconds without a step has steps of a second, or of milliseconds */
    const graph_source_t source = {.query = fake_query};
    graph_free(graph);
    view.start = "end-5s";
    graph = graph_new(tpl, &view, errbuf);
    CHECK_NOT_NULL(graph);
    EXPECT_EQ_INT_STR(0, graph_resolve(graph, &source, errbuf), errbuf);
    EXPECT_EQ_INT64(1000, graph->def.im.step);
    graph_free(graph);
    view.start = "end-500ms";
    graph = graph_new(tpl, &view, errbuf);
    CHECK_NOT_NULL(graph);
    EXPECT_EQ_INT_STR(0, graph_resolve(graph, &source, errbuf), errbuf);
    EXPECT_EQ_INT64(1, graph->def.im.step);
    graph_free(graph);
    /* and a step that is too big says it */
    view.start = NULL;
    view.step = "1000000y";
    graph = graph_new(tpl, &view, errbuf);
    CHECK_NOT_NULL(graph);
    EXPECT_EQ_INT(-1, graph_resolve(graph, &source, errbuf));
    EXPECT_EQ_STR("invalid step '1000000y': it is too big", errbuf);
    view.step = "99999999999999999999";
    graph_free(graph);
    graph = graph_new(tpl, &view, errbuf);
    CHECK_NOT_NULL(graph);
    EXPECT_EQ_INT(-1, graph_resolve(graph, &source, errbuf));
    EXPECT_EQ_STR("invalid step '99999999999999999999': it is too big", errbuf);
    graph_free(graph);
    graph_template_free(tpl);

    xvg_font_face_cache_destroy(cache);
    return 0;
}

/* The pixels of that color, and the last one of them */
static long count_pixels(const xvg_surface_t *surface, const xvg_color_t *color, long *x, long *y)
{
    uint32_t want = xvg_color_to_argb32(color);
    long count = 0;
    for (long j = 0; j < xvg_surface_get_height(surface); j++) {
        for (long i = 0; i < xvg_surface_get_width(surface); i++) {
            if (pixel(surface, i, j) != want)
                continue;
            count++;
            *x = i;
            *y = j;
        }
    }
    return count;
}

/* A heatmap without its axes, of these cells, with colors from 0 to 10 */
static graph_heatmap_t *cells_image(graph_image_t *im, long width, long height, size_t rows,
                                    size_t cols)
{
    graph_image_init(im);
    im->xsize = width;
    im->ysize = height;
    im->yorigin = height;
    graph_heatmap_t *hm = calloc(1, sizeof(*hm));
    im->heatmap = hm;   /* it is freed with the image */
    hm->rows = rows;
    hm->cols = cols;
    hm->gap = 1;
    hm->color_max = 10;
    hm->colors_num = 21;
    hm->colors = malloc(sizeof(*hm->colors) * hm->colors_num);
    for (size_t i = 0; i < hm->colors_num; i++)
        hm->colors[i] = (xvg_color_t){.r = (float)i / 20, .b = 1 - (float)i / 20, .a = 1};
    hm->cells = malloc(sizeof(*hm->cells) * rows * cols);
    for (size_t i = 0; i < rows * cols; i++)
        hm->cells[i] = NAN;
    return hm;
}

static xvg_surface_t *paint_cells(graph_image_t *im)
{
    xvg_surface_t *surface = xvg_surface_image_create((int)im->xsize, (int)im->ysize);
    xvg_canvas_t *canvas = xvg_canvas_create(surface);
    if (im->heatmap != NULL)
        graph_heatmap_paint(im, canvas);
    else
        graph_states_paint(im, canvas);
    xvg_canvas_destroy(canvas);
    return surface;
}

/* With more rows or steps than pixels, as in the full size mode, the ones in the same
 * pixel are joined: the ones that did not make a pixel were not drawn, and the host
 * that was looked for could be one of them */
DEF_TEST(heatmap_joined)
{
    const size_t rows = 130;
    const size_t cols = 140;
    graph_image_t im;
    long x = 0;
    long y = 0;

    /* a cell that is alone is a pixel, the one where it is, wherever it is */
    graph_heatmap_t *hm = cells_image(&im, 60, 50, rows, cols);
    size_t wrong = 0;
    for (size_t row = 0; row < rows; row++) {
        for (size_t col = row % 7; col < cols; col += 7) {
            double *cell = &hm->cells[row * cols + col];
            *cell = 10;
            xvg_surface_t *surface = paint_cells(&im);
            *cell = NAN;
            long count = count_pixels(surface, &hm->colors[20], &x, &y);
            xvg_surface_destroy(surface);
            double want_x = ((double)col + 0.5) * 60 / (double)cols;
            double want_y = 50 - ((double)row + 0.5) * 50 / (double)rows;
            if ((count == 1) && (fabs((double)x + 0.5 - want_x) <= 1) &&
                (fabs((double)y + 0.5 - want_y) <= 1))
                continue;
            if (wrong++ == 0)
                printf("# the cell %zu,%zu has %ld pixels, the last one in %ld,%ld\n", row, col,
                       count, x, y);
        }
    }
    EXPECT_EQ_INT(0, (int)wrong);

    /* of several rows it is the greatest one that is seen */
    static const size_t high[] = {0, 1, 2, 64, 65, 127, 128, 129};
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(high); i++) {
        for (size_t n = 0; n < rows * cols; n++)
            hm->cells[n] = n / cols == high[i] ? 10 : 1;
        xvg_surface_t *surface = paint_cells(&im);
        EXPECT_EQ_INT(60, (int)count_pixels(surface, &hm->colors[20], &x, &y));
        EXPECT_EQ_INT(60 * 49, (int)count_pixels(surface, &hm->colors[2], &x, &y));
        xvg_surface_destroy(surface);
    }
    graph_image_free(&im);

    /* the steps are joined with the consolidation, as the ones of the time series */
    static const double samples[] = {0, 9, 0, 0, NAN, NAN, 7, 1};
    static const struct { cf_t cf; double want[4]; } joined[] = {
        {GRAPH_CF_MAXIMUM, {9, 0, NAN, 7}}, {GRAPH_CF_MINIMUM, {0, 0, NAN, 1}},
        {GRAPH_CF_AVERAGE, {4.5, 0, NAN, 4}}, {GRAPH_CF_LAST, {9, 0, NAN, 1}},
    };
    hm = cells_image(&im, 4, 1, 1, STATIC_ARRAY_SIZE(samples));
    memcpy(hm->cells, samples, sizeof(samples));
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(joined); i++) {
        hm->cf = joined[i].cf;
        xvg_surface_t *surface = paint_cells(&im);
        for (long n = 0; n < 4; n++) {
            double want = joined[i].want[n];
            xvg_color_t color = isnan(want) ? (xvg_color_t){0} : graph_heatmap_color(hm, want);
            EXPECT_EQ_UINT64(xvg_color_to_argb32(&color), pixel(surface, n, 0));
        }
        xvg_surface_destroy(surface);
    }
    graph_image_free(&im);

    /* the consolidation is the one of the heatmap */
    graph_def_t def;
    graph_series_t series;
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:1,b:2", "name", "  consolidation: last\n"),
                      errbuf);
    EXPECT_EQ_INT(GRAPH_CF_LAST, def.im.heatmap->cf);
    reset(&def, &series);
    /* and more buckets than pixels are seen: each step has one in three of them */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:0,b:377,c:1000", NULL,
                                 "  buckets:\n    count: 1000\n"), errbuf);
    EXPECT_EQ_INT(1000, (int)def.im.heatmap->rows);
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
    CHECK_NOT_NULL(surface);
    xvg_color_t color = graph_heatmap_color(def.im.heatmap, 1);
    long found = 0;
    for (long j = def.im.yorigin - def.im.ysize; j < def.im.yorigin; j++)
        found += pixel(surface, def.im.xorigin + 50, j) == xvg_color_to_argb32(&color);
    EXPECT_EQ_INT(3, (int)found);
    xvg_surface_destroy(surface);
    reset(&def, &series);

    /* rows with the same limits, that are the least numbers: they are not over the graph */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:0,b:5e-324,c:1e-323", NULL, ""), errbuf);
    surface = graph_def_draw(&def, cache, false, errbuf);
    CHECK_NOT_NULL(surface);
    found = 0;
    /* after the arrow of the axis */
    for (long i = def.im.xorigin + 10; i < def.im.xorigin + def.im.xsize; i++)
        found += pixel(surface, i, def.im.yorigin - def.im.ysize - 4) != pixel(surface, 3, 3);
    EXPECT_EQ_INT(0, (int)found);
    xvg_surface_destroy(surface);
    xvg_font_face_cache_destroy(cache);
    reset(&def, &series);

    return 0;
}

/* A row of states as a text: "U30 D1" are 30 of UP and one of DOWN, and "-" are the ones
 * without state */
static size_t states_of_text(const char *text, int *cells, size_t max)
{
    size_t num = 0;
    while (*text != '\0') {
        int state = *text == 'U' ? 0 : *text == 'D' ? 1 : *text == 'W' ? 2 : -1;
        char *end = NULL;
        for (long n = strtol(text + 1, &end, 10); (n > 0) && (num < max); n--)
            cells[num++] = state;
        text = *end == ' ' ? end + 1 : end;
    }
    return num;
}

/* and the pixels of the first line of an image of states */
static const char *text_of_states(const xvg_surface_t *surface, const xvg_color_t *colors)
{
    static char text[256];
    long width = xvg_surface_get_width(surface);
    text[0] = '\0';
    for (long x = 0; x < width;) {
        uint32_t color = pixel(surface, x, 0);
        long end = x + 1;
        while ((end < width) && (pixel(surface, end, 0) == color))
            end++;
        char state = '?';
        if (color == 0)
            state = '-';
        for (size_t i = 0; i < 3; i++) {
            if (color == xvg_color_to_argb32(&colors[i]))
                state = "UDW"[i];
        }
        size_t len = strlen(text);
        ssnprintf(text + len, sizeof(text) - len, "%s%c%ld", len > 0 ? " " : "", state, end - x);
        x = end;
    }
    return text;
}

/* A state that is less than a pixel wide has one, next to where it is, and it does not
 * hide the others: it was not drawn, and an outage could be one of them */
DEF_TEST(states_narrow)
{
    static const xvg_color_t colors[] = {{0, 1, 0, 1}, {1, 0, 0, 1}, {0, 0, 1, 1}};
    static const char *const names[] = {"UP", "DOWN", "WAIT"};
    /* 600 steps in 60 pixels */
    static const struct { const char *steps; const char *pixels; } rows[] = {
        {"U600", "U60"},
        {"U300 D300", "U30 D30"},
        {"U304 D10 U286", "U30 D1 U29"},
        {"U302 D1 U297", "U29 D1 U30"},
        {"U308 D1 U291", "U30 D1 U29"},
        /* the first one, and the last, that is the state of now */
        {"D1 U598 D1", "D1 U58 D1"},
        {"D4 U592 W3 D1", "D1 U58 D1"},
        {"D590 W3 U7", "D58 W1 U1"},
        /* the last ones when there is no place for all of them */
        {"U301 D1 U1 W1 U296", "U29 W1 U30"},
        {"U302 D1 W1 U1 D1 U294", "U30 D1 U29"},
        /* the longer ones are not hidden by the ones around them */
        {"U100 W4 D12 W4 U480", "U9 W1 D1 W1 U48"},
        {"U104 W4 D10 W4 U478", "U9 W1 D1 W1 U48"},
        {"U582 W4 D10 U4", "U57 W1 D1 U1"},
        {"U4 D10 W4 U582", "D1 W1 U58"},
        /* it changes several times in a pixel */
        {"U300 D2 U3 D2 U3 D2 U3 D2 U3 D2 U3 D2 U3 D2 U3 D2 U3 U260",
         "U29 D1 U1 D1 U1 D1 U26"},
        /* without state nothing is drawn, and what is less than a pixel is not seen */
        {"-455 D1 -144", "-45 D1 -14"},
        {"U300 -3 U297", "U60"},
        {"U300 -20 D1 -279", "U30 -1 D1 -28"},
    };
    graph_image_t im;
    graph_image_init(&im);
    im.xsize = 60;
    im.ysize = 5;
    im.yorigin = 5;
    graph_states_t *st = calloc(1, sizeof(*st));
    CHECK_NOT_NULL(st);
    im.states = st;     /* it is freed with the image */
    st->rows = 1;
    st->height = 1;
    st->labels = calloc(1, sizeof(*st->labels));
    st->labels[0] = strdup("a");
    st->states = calloc(3, sizeof(*st->states));
    st->colors = malloc(sizeof(colors));
    memcpy(st->colors, colors, sizeof(colors));
    for (size_t i = 0; i < 3; i++)
        st->states[st->states_num++] = strdup(names[i]);
    st->cells = calloc(600, sizeof(*st->cells));

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(rows); i++) {
        st->cols = states_of_text(rows[i].steps, st->cells, 600);
        EXPECT_EQ_INT_STR(600, (int)st->cols, rows[i].steps);
        xvg_surface_t *surface = paint_cells(&im);
        EXPECT_EQ_STR(rows[i].pixels, text_of_states(surface, colors));
        xvg_surface_destroy(surface);
    }

    /* a step that is down in a row that is up is a pixel, wherever it is */
    size_t wrong = 0;
    st->cols = 100;
    memset(st->cells, 0, st->cols * sizeof(*st->cells));
    for (size_t col = 0; col < st->cols; col++) {
        st->cells[col] = 1;
        xvg_surface_t *surface = paint_cells(&im);
        st->cells[col] = 0;
        long x = 0;
        long y = 0;
        long down = count_pixels(surface, &colors[1], &x, &y);
        xvg_surface_destroy(surface);
        /* five rows of pixels */
        if ((down == 5) && (fabs((double)x + 0.5 - ((double)col + 0.5) * 60 / 100) <= 1))
            continue;
        if (wrong++ == 0)
            printf("# the step %zu has %ld pixels, in %ld\n", col, down, x);
    }
    EXPECT_EQ_INT(0, (int)wrong);
    graph_image_free(&im);

    return 0;
}

/* The axis of bytes and bits, that have no prefix for less than one, has labels as the
 * ones of the other units: up to 0.05 it had only the zero, or none */
DEF_TEST(axis_less_than_one)
{
    static const char *const units[] = {"bytes", "bits/s", "none"};
    static const char *const values[] = {"0.9", "0.15", "0.09", "0.05", "0.0007", "1e-9"};
    graph_def_t def;
    graph_series_t series;

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(units); i++) {
        for (size_t n = 0; n < 2 * STATIC_ARRAY_SIZE(values); n++) {
            const char *const options[][2] = {{"unit", units[i]}, {"lower-limit", "0"}};
            const char *value = values[n / 2];
            char elem[64];
            /* from zero, and around the values */
            ssnprintf(elem, sizeof(elem), "line a:%s,b:%g", value, atof(value) / 3);
            EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, elem, options, 1 + n % 2), errbuf);
            EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
            const graph_image_t *im = &def.im;
            double step = im->ygrid_scale.gridstep * im->ygrid_scale.labfact;
            double labels = floor(im->maxval / step + 1e-6) - ceil(im->minval / step - 1e-6) + 1;
            if ((labels < 2) || (labels > 15))
                printf("# %s of %s: %g labels from %g to %g\n", value, units[i], labels,
                       im->minval, im->maxval);
            OK((labels >= 2) && (labels <= 15));
            /* they are round numbers, also with the base 1024 */
            double digit = step / pow(10, floor(log10(step) + 1e-9));
            OK1(fabs(digit - round(digit)) < 1e-6, units[i]);
            if (strcmp(units[i], "none") != 0)
                EXPECT_EQ_INT(0, im->viewdigits);
            reset(&def, &series);
        }
    }

    /* the ones from one have their prefix, and its base */
    static const char *const bytes[][2] = {{"unit", "bytes"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5000", bytes, 1), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT(1, def.im.viewdigits);
    EXPECT_EQ_DOUBLE(1024.0, def.im.magfact);
    reset(&def, &series);

    return 0;
}

/* The lines of a grid of hours are at the same hours every day, also if its step does not
 * divide the 24: with 5 the midnight had none, and with 36 they were every 84 and 36 */
DEF_TEST(time_grid_hours)
{
    static const long steps[] = {1, 5, 6, 7, 9, 10, 11, 13, 16, 18, 23};
    static const long longer[] = {24, 25, 30, 36, 48, 60, 168};
    struct tm tm;

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(steps); i++) {
        time_t ti = grid_first_s(1700000000, TMT_HOUR, steps[i], 1);
        size_t wrong = 0;
        for (int n = 0; n < 100; n++) {
            gmtime_r(&ti, &tm);
            long left = 24 - tm.tm_hour;    /* to the midnight */
            time_t next = grid_next_s(ti, TMT_HOUR, steps[i], 1);
            if ((tm.tm_hour % steps[i] != 0) || (tm.tm_min != 0) ||
                (next != ti + 3600 * (left < steps[i] ? left : steps[i])))
                wrong++;
            ti = next;
        }
        if (wrong > 0)
            printf("# every %ld hours: %zu lines are not where they have to be\n", steps[i], wrong);
        EXPECT_EQ_INT(0, (int)wrong);
    }

    /* longer than a day: always the same time between them, from a midnight */
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(longer); i++) {
        time_t ti = grid_first_s(1700000000, TMT_HOUR, longer[i], 1);
        EXPECT_EQ_INT64(1699920000, (int64_t)ti);
        for (int n = 0; n < 10; n++) {
            time_t next = grid_next_s(ti, TMT_HOUR, longer[i], 1);
            EXPECT_EQ_INT64((int64_t)ti + 3600 * longer[i], (int64_t)next);
            ti = next;
        }
    }

    /* and in the clock of a zone where the hour changes: the 29th of March has no hour 2,
     * or no midnight */
    static const struct {
        const char *zone;
        int month, day;     /* where the grid starts */
        long step;
        int lines[8];
    } zones[] = {
        /* the day and the hour of every line */
        {"CET-1CEST,M3.5.0,M10.5.0/3", 3, 28, 5, {2815, 2820, 2900, 2905, 2910, 2915, 2920, 3000}},
        {"CET-1CEST,M3.5.0,M10.5.0/3", 10, 24, 5, {2415, 2420, 2500, 2505, 2510, 2515, 2520, 2600}},
        {"CET-1CEST,M3.5.0,M10.5.0/3", 3, 28, 23, {2823, 2900, 2923, 3000, 3023, 3100, 3123, 100}},
        {"CET-1CEST,M3.5.0,M10.5.0/3", 3, 28, 36, {2912, 3100, 112, 300, 412, 600, 712, 900}},
        {"AAA3BBB,M3.5.0/0,M10.5.0/1", 3, 28, 5, {2815, 2820, 2905, 2910, 2915, 2920, 3000, 3005}},
        {"AAA3BBB,M3.5.0/0,M10.5.0/1", 3, 28, 24, {2901, 3000, 3100, 100, 200, 300, 400, 500}},
        {"AAA3BBB,M3.5.0/0,M10.5.0/1", 3, 26, 36, {2712, 2901, 3012, 100, 212, 400, 512, 700}},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(zones); i++) {
        setenv("TZ", zones[i].zone, 1);
        tzset();
        time_t ti = grid_first_s(local_time(2026, zones[i].month, zones[i].day, 12), TMT_HOUR,
                                 zones[i].step, 0);
        for (size_t n = 0; n < STATIC_ARRAY_SIZE(zones[i].lines); n++) {
            ti = grid_next_s(ti, TMT_HOUR, zones[i].step, 0);
            localtime_r(&ti, &tm);
            EXPECT_EQ_INT(zones[i].lines[n], tm.tm_mday * 100 + tm.tm_hour);
            EXPECT_EQ_INT(0, tm.tm_min);
        }
    }
    unsetenv("TZ");
    tzset();

    return 0;
}

/* All the values of the legend are in the image: the last one of a row that did not have
 * place in it was drawn out of the image, as only the others went to the next row */
DEF_TEST(stats_width)
{
    graph_def_t def;
    graph_series_t series;

    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);
    EXPECT_EQ_INT_STR(0, resolve(&def, &series, "line name_of_a_series:20 legend={{name}}", NULL),
                      errbuf);
    CHECK_ZERO(graph_def_elem_set(&def.elems[0], "stats", "min avg max last", errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    CHECK_ZERO(graph_def_set(&def, "height", "20", errbuf));
    const graph_image_t *im = &def.im;
    const text_prop_t *prop = &im->text_prop[TEXT_PROP_LEGEND];
    size_t out = 0;
    size_t rows = 0;
    for (int width = 100; width <= 500; width += 10) {
        char number[16];
        ssnprintf(number, sizeof(number), "%d", width);
        CHECK_ZERO(graph_def_set(&def, "width", number, errbuf));
        xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
        CHECK_NOT_NULL(surface);
        xvg_surface_destroy(surface);
        size_t values = 0;
        rows = 1;
        double y = NAN;
        for (long n = 0; n < im->items_num; n++) {
            const graph_item_t *item = &im->items[n];
            if (item->text[0] == '\0')
                continue;
            double end = item->leg_x + graph_text_width(cache, prop->font, prop->size, item->text);
            if (end > (double)im->ximg)
                out++;
            if (item->leg_y > y)
                rows++;
            y = item->leg_y;
            values += item->gf == GF_GPRINT;
        }
        EXPECT_EQ_INT(4, (int)values);
    }
    if (out > 0)
        printf("# %zu values are out of the image\n", out);
    EXPECT_EQ_INT(0, (int)out);
    EXPECT_EQ_INT(1, (int)rows);    /* in the widest one they are in a row */
    reset(&def, &series);
    xvg_font_face_cache_destroy(cache);

    return 0;
}

/* Pixels that are not of the background in a column of the image, inside its border */
static size_t ink_in_column(const xvg_surface_t *surface, long x)
{
    size_t ink = 0;
    for (long y = 3; y < xvg_surface_get_height(surface) - 3; y++)
        ink += pixel(surface, x, y) != pixel(surface, 3, 3);
    return ink;
}

/* The labels of a logarithmic axis have the place that they need, as the ones of an axis
 * that is not: with a format they were cut at the edge of the image */
DEF_TEST(log_labels_width)
{
    static const char *const cases[][3][2] = {
        {{"left-axis-formatter", "timestamp"}, {"utc", "true"}, {"unit", "none"}},
        {{"left-axis-formatter", "duration"}, {"left-axis-format", "%H hours and %M min"},
         {"unit", "none"}},
        {{"left-axis-format", "%.3lf units/day"}, {"unit", "none"}, {"utc", "true"}},
        /* the ones at the right have the same place */
        {{"right-axis", "1:0"}, {"right-axis-formatter", "timestamp"}, {"unit", "none"}},
    };
    graph_def_t def;
    graph_series_t series;

    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);

    /* the short ones, as 1e+02, have the place of the other axis */
    long places[2];
    for (size_t n = 0; n < 2; n++) {
        const char *const plain[][2] = {
            {"unit", "none"}, {"logarithmic", n == 0 ? "false" : "true"},
        };
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5,b:900", plain, 2), errbuf);
        EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
        places[n] = left_place(&def);
        reset(&def, &series);
    }
    EXPECT_EQ_INT((int)places[0], (int)places[1]);

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        const char *const options[][2] = {
            {"logarithmic", "true"}, {cases[i][0][0], cases[i][0][1]},
            {cases[i][1][0], cases[i][1][1]}, {cases[i][2][0], cases[i][2][1]},
        };
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5000,b:90000000", options, 4),
                          errbuf);
        EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
        xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
        CHECK_NOT_NULL(surface);
        size_t ink = 0;
        for (long x = 3; x < 6; x++) {
            ink += ink_in_column(surface, x);
            ink += ink_in_column(surface, xvg_surface_get_width(surface) - 1 - x);
        }
        if (ink > 0)
            printf("# case %zu: there are labels cut at the edge of the image\n", i);
        EXPECT_EQ_INT(0, (int)ink);
        xvg_surface_destroy(surface);
        /* and they have not much more than that */
        OK(def.im.xorigin < def.im.xsize / 2);
        reset(&def, &series);
    }
    xvg_font_face_cache_destroy(cache);

    return 0;
}

/* In full size mode the size of the graph area depends on the legend, and the legend of a
 * rule out of the graph is not drawn: the grid was the one of the height with it, and it
 * was other when the image was drawn again. */
DEF_TEST(full_size_rules)
{
    const graph_source_t source = {.query = fake_query};
    graph_def_t def;
    graph_series_t series;

    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);

    /* the stats end their row, also without fonts: the rule has other one */
    static const char *const heights[] = {"115", "155", "235"};
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(heights); i++) {
        const char *const options[][2] = {{"full-size-mode", "true"}, {"width", "400"},
                                          {"height", heights[i]}};
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:3", options, 3), errbuf);
        CHECK_ZERO(graph_def_elem_set(&def.elems[0], "stats", "max", errbuf));
        CHECK_NOT_NULL(graph_def_elem_append(&def, "hrule", "50", errbuf));
        CHECK_ZERO(graph_def_elem_set(&def.elems[1], "legend", "out of the graph", errbuf));
        EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
        xvg_surface_t *first = graph_def_draw(&def, cache, false, errbuf);
        CHECK_NOT_NULL(first);
        const graph_image_t *im = &def.im;
        EXPECT_EQ_STR("", im->items[im->items_num - 1].text);
        long ysize = im->ysize;
        double gridstep = im->ygrid_scale.gridstep;
        int labfact = im->ygrid_scale.labfact;

        /* the grid is the one of the area that was drawn */
        EXPECT_EQ_INT_STR(0, graph_prepare(&def.im, errbuf), errbuf);
        EXPECT_EQ_DOUBLE(im->ygrid_scale.gridstep, gridstep);
        EXPECT_EQ_INT(im->ygrid_scale.labfact, labfact);

        xvg_surface_t *second = graph_def_draw(&def, cache, false, errbuf);
        CHECK_NOT_NULL(second);
        EXPECT_EQ_INT((int)ysize, (int)im->ysize);
        EXPECT_EQ_UINT64(image_hash(first), image_hash(second));
        xvg_surface_destroy(first);
        xvg_surface_destroy(second);
        reset(&def, &series);
    }

    /* At a side the graph is wider without the legend of the rule: a peak that was joined
     * with other samples is alone in its pixel, and the rule is in the graph. It was drawn
     * without its legend. */
    static const char *const options[][2] = {{"full-size-mode", "true"}, {"width", "400"},
                                             {"height", "150"}, {"legend-position", "right"}};
    for (size_t peak = 100; peak < 105; peak++) {
        graph_def_init(&def);
        series = (graph_series_t){0};
        CHECK_ZERO(graph_def_set(&def, "start", "1700000000", errbuf));
        CHECK_ZERO(graph_def_set(&def, "end", "1700003600", errbuf));
        for (size_t i = 0; i < STATIC_ARRAY_SIZE(options); i++)
            CHECK_ZERO(graph_def_set(&def, options[i][0], options[i][1], errbuf));
        CHECK_NOT_NULL(graph_def_elem_append(&def, "line", "a:10", errbuf));
        CHECK_NOT_NULL(graph_def_elem_append(&def, "hrule", "70", errbuf));
        CHECK_ZERO(graph_def_elem_set(&def.elems[1], "legend", "the most that was agreed",
                                      errbuf));
        EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
        OK(peak < series.ptr[0].num);
        series.ptr[0].data[peak] = 100;
        EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
        xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
        CHECK_NOT_NULL(surface);
        const graph_item_t *rule = &def.im.items[def.im.items_num - 1];
        EXPECT_EQ_INT(GF_HRULE, rule->gf);
        OK((def.im.maxval < rule->yrule) || (rule->text[0] != '\0'));
        xvg_surface_destroy(surface);
        reset(&def, &series);
    }

    xvg_font_face_cache_destroy(cache);
    return 0;
}

/* The height of the legend of a number of series, with a row for each one */
static long legend_height(xvg_font_face_cache_t *cache, long num, const char *position)
{
    char elems[32];
    ssnprintf(elems, sizeof(elems), "line many:%ld", num);
    const char *const options[][2] = {{"legend-position", position}};
    graph_def_t def;
    graph_series_t series;
    long height = -1;
    if ((resolve_with(&def, &series, elems, options, 1) == 0) &&
        (graph_def_elem_set(&def.elems[0], "stats", "max", errbuf) == 0) &&
        (graph_def_build(&def, &series, errbuf) == 0)) {
        xvg_surface_destroy(graph_def_draw(&def, cache, false, errbuf));
        height = def.im.legendheight;
    }
    reset(&def, &series);
    return height;
}

/* In full size mode a legend over or under the graph has half of the image at most, with
 * all the rows that fit there: the last one of them was not drawn if it had less than a
 * row free under it. */
DEF_TEST(legend_rows_half)
{
    static const char *const positions[] = {"top", "bottom"};
    static const char *const heights[] = {"200", "204", "208", "212"};
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(positions) * STATIC_ARRAY_SIZE(heights); i++) {
        const char *position = positions[i % 2];
        const char *const options[][2] = {{"full-size-mode", "true"}, {"width", "600"},
                                          {"height", heights[i / 2]},
                                          {"legend-position", position}};
        graph_def_t def;
        graph_series_t series;
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line many:40", options, 4), errbuf);
        CHECK_ZERO(graph_def_elem_set(&def.elems[0], "stats", "max", errbuf));
        EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
        xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
        CHECK_NOT_NULL(surface);
        xvg_surface_destroy(surface);
        long half = def.im.yimg / 2;
        long rows = 0;
        for (long n = 0; n < def.im.items_num; n++)
            rows += (def.im.items[n].gf == GF_LINE) && (def.im.items[n].text[0] != '\0');
        EXPECT_EQ_INT((int)half, (int)def.im.legendheight);
        reset(&def, &series);

        OK((rows > 2) && (rows < 40));
        OK(legend_height(cache, rows, position) <= half);
        OK(legend_height(cache, rows + 1, position) > half);
    }

    xvg_font_face_cache_destroy(cache);
    return 0;
}

/* A drawing that fails does not change the size that was set in full size mode: the image
 * after it was as wide as its graph area. */
DEF_TEST(full_size_error)
{
    static const char *const options[][2] = {{"full-size-mode", "true"}, {"width", "400"},
                                             {"height", "200"}};
    graph_def_t def;
    graph_series_t series;
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();

    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:3", options, 3), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    graph_item_t *item = &def.im.items[def.im.items_num - 1];
    char legend[sizeof(item->legend)];
    sstrncpy(legend, item->legend, sizeof(legend));
    sstrncpy(item->legend, "bad\\z", sizeof(item->legend));
    OK(graph_def_draw(&def, cache, false, errbuf) == NULL);
    OK(strstr(errbuf, "unknown control code") != NULL);
    EXPECT_EQ_INT(400, (int)def.im.xsize);
    EXPECT_EQ_INT(200, (int)def.im.ysize);

    sstrncpy(item->legend, legend, sizeof(item->legend));
    xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
    CHECK_NOT_NULL(surface);
    EXPECT_EQ_INT(400, xvg_surface_get_width(surface));
    EXPECT_EQ_INT(200, xvg_surface_get_height(surface));
    xvg_surface_destroy(surface);
    reset(&def, &series);

    xvg_font_face_cache_destroy(cache);
    return 0;
}

/* The names of the rows have their place: the one of the same number of digits was not
 * enough with a font whose letters are wider, and the names were cut at the left. */
DEF_TEST(row_names_width)
{
    static const char *const fonts[] = {"axis:9", "axis:9:DejaVu Sans", "axis:9:Liberation Sans"};
    graph_def_t def;
    graph_series_t series;
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(fonts) * 2; i++) {
        if (i % 2 == 0)
            EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "MMMMMMMMMMMMMMMM:1,b:2", "name", ""),
                              errbuf);
        else
            EXPECT_EQ_INT_STR(0, states(&def, &series, "MMMMMMMMMMMMMMMM=UUDD b=DDUU", "st", ""),
                              errbuf);
        CHECK_ZERO(graph_def_set(&def, "font", fonts[i / 2], errbuf));
        xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
        CHECK_NOT_NULL(surface);
        const text_prop_t *prop = &def.im.text_prop[TEXT_PROP_AXIS];
        double name = graph_text_width(cache, prop->font, prop->size, "MMMMMMMMMMMMMMMM");
        /* it ends its size before the axis */
        OK((double)def.im.xorigin - prop->size - name >= 0);
        OK((double)def.im.xorigin - prop->size - name < 16);
        EXPECT_EQ_INT(0, (int)(ink_in_column(surface, 3) + ink_in_column(surface, 4)));
        xvg_surface_destroy(surface);
        reset(&def, &series);
    }
    xvg_font_face_cache_destroy(cache);

    /* a width set by hand is the one of the names too, that have their characters at most:
     * it was not used */
    static const struct {
        const char *width;
        const char *name;
    } cases[] = {
        {"40", "a-name-of-more-than-24-characters"}, {"24", "a-name-of-more-than-2..."},
        {"10", "a-name-..."}, {"2", ".."}, {"0", ""},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        char options[64];
        ssnprintf(options, sizeof(options), "  axis:\n    left:\n      width: %s\n",
                  cases[i].width);
        EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a-name-of-more-than-24-characters:1", "name",
                                     options), errbuf);
        EXPECT_EQ_STR(cases[i].name, def.im.heatmap->labels[0]);
        EXPECT_EQ_INT(atoi(cases[i].width), graph_axis_labels_length(&def.im));
        long place = left_place(&def);
        reset(&def, &series);
        /* the same place as the one of the numbers of a graph of time series */
        const char *const width[][2] = {{"units-length", cases[i].width}};
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:3", width, 1), errbuf);
        EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
        EXPECT_EQ_INT((int)left_place(&def), (int)place);
        reset(&def, &series);
    }
    /* the unit is in that width */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "0.25:1,0.5:2", "name", "  axis:\n    left:\n"
                                 "      unit: seconds\n      width: 6\n"), errbuf);
    EXPECT_EQ_STR("0.25 s", def.im.heatmap->labels[0]);
    reset(&def, &series);

    return 0;
}

static bool same_pixels(const xvg_surface_t *a, const xvg_surface_t *b, long x0, long x1,
                        long y0, long y1)
{
    for (long y = y0; y < y1; y++) {
        for (long x = x0; x < x1; x++) {
            if (pixel(a, x, y) != pixel(b, x, y))
                return false;
        }
    }
    return true;
}

/* An axis with only one label has other in its last line, that is between the ones that
 * have labels. It was written with their decimals, and it was other number: 103 in the
 * line of 102.8. */
DEF_TEST(axis_added_label)
{
    static const struct {
        const char *min;
        const char *max;
        const char *height;
        const char *alt;
        double line;    /* the last one, that is not in the ones of the labels */
    } cases[] = {
        {"101.95", "102.95", "36", "false", 102.8}, {"9.95", "10.95", "48", "false", 10.8},
        {"11.9", "13.6", "24", "false", 13.5},      {"101.95", "102.95", "36", "true", 102.8},
    };
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        xvg_surface_t *surfaces[2];
        long x0 = 0, x1 = 0, y = 0;
        /* the labels are the ones that a format with the decimals of that line writes */
        for (size_t n = 0; n < 2; n++) {
            const char *const options[][2] = {
                {"lower-limit", cases[i].min}, {"upper-limit", cases[i].max}, {"rigid", "true"},
                {"height", cases[i].height}, {"alt-y-grid", cases[i].alt},
                {"right-axis", "0.1:0"}, {"units-length", "8"},
                {"left-axis-format", "%.1lf"}, {"right-axis-format", "%5.2lf"},
            };
            graph_def_t def;
            graph_series_t series;
            EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:0", options, n == 0 ? 7 : 9),
                              errbuf);
            EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
            surfaces[n] = graph_def_draw(&def, cache, false, errbuf);
            CHECK_NOT_NULL(surfaces[n]);
            const graph_image_t *im = &def.im;
            double lines = cases[i].line / im->ygrid_scale.gridstep;
            EXPECT_EQ_DOUBLE(0, round((lines - round(lines)) * 1e6));
            OK(((long)round(lines) % im->ygrid_scale.labfact) != 0);
            x0 = im->xorigin;
            x1 = im->xorigin + im->xsize;
            y = (long)graph_ytr(&def.im, cases[i].line);
            /* and they have their place */
            const text_prop_t *prop = &im->text_prop[TEXT_PROP_AXIS];
            float digit = graph_text_width(cache, prop->font, prop->size, "0");
            if ((n == 0) && (digit > 0))
                OK(graph_left_labels_length(&def.im, cache) >= (cases[i].line > 100 ? 5 : 4));
            reset(&def, &series);
        }
        long width = xvg_surface_get_width(surfaces[0]);
        EXPECT_EQ_INT((int)width, xvg_surface_get_width(surfaces[1]));
        OK(same_pixels(surfaces[0], surfaces[1], 0, x0 - 4, y - 5, y + 6));
        OK(same_pixels(surfaces[0], surfaces[1], x1 + 4, width, y - 5, y + 6));
        xvg_surface_destroy(surfaces[0]);
        xvg_surface_destroy(surfaces[1]);
    }

    xvg_font_face_cache_destroy(cache);
    return 0;
}

/* The text of the last comment of the legend */
static const char *last_comment(const graph_def_t *def)
{
    for (long i = def->im.items_num - 1; i >= 0; i--) {
        if (def->im.items[i].gf == GF_COMMENT)
            return def->im.items[i].text;
    }
    return "";
}

/* The rows of a heatmap with a name that is not a number are not cumulative. If they were
 * set as cumulative, nothing said that they were not: it is in the legend. */
DEF_TEST(cumulative_notice)
{
    graph_def_t def;
    graph_series_t series;

    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "1:1,other:2,5:7", "name",
                                 "    cumulative: true\n"), errbuf);
    EXPECT_EQ_DOUBLE(7.0, cell(&def, 1, 0));
    EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
    EXPECT_EQ_STR("Not cumulative: 'other' is not a number", last_comment(&def));
    /* under the colors */
    const graph_item_t *items = def.im.items;
    long num = def.im.items_num;
    EXPECT_EQ_STR("7", items[num - 2].text);
    OK(items[num - 1].leg_y > items[num - 2].leg_y);
    reset(&def, &series);

    /* the numbers are, and without the option there is nothing to say */
    static const char *const cases[][2] = {
        {"1:1,+Inf:9,5:7", "    cumulative: true\n"}, {"1:1,other:9,5:7", ""},
        {"1:1,other:9,5:7", "    cumulative: false\n"},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        EXPECT_EQ_INT_STR(0, heatmap(&def, &series, cases[i][0], "name", cases[i][1]), errbuf);
        EXPECT_EQ_DOUBLE(i == 0 ? 6.0 : 7.0, cell(&def, 1, 0));
        EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
        EXPECT_EQ_STR(i == 0 ? "6" : "9", last_comment(&def));
        reset(&def, &series);
    }

    return 0;
}

/* The columns of the values of the legend are of characters: with a unit that has more
 * bytes, the one of a series without values was wider than the others */
DEF_TEST(stats_unit_utf8)
{
    static const char *const options[][2] = {{"unit-text", "\xc2\xb0""C"}};
    graph_def_t def;
    graph_series_t series;

    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5,b:x,c:5000", options, 1), errbuf);
    CHECK_ZERO(graph_def_elem_set(&def.elems[0], "stats", "min avg max", errbuf));
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    int chars = 0;
    int values = 0;
    for (long i = 0; i < def.im.items_num; i++) {
        const graph_item_t *item = &def.im.items[i];
        if ((item->gf != GF_GPRINT) || item->stat_end)
            continue;
        if (chars == 0)
            chars = (int)graph_utf8_chars(item->text);
        EXPECT_EQ_INT(chars, (int)graph_utf8_chars(item->text));
        values++;
    }
    EXPECT_EQ_INT(6, values);
    /* and the labels of the axis have place for its characters, not for its bytes, and
     * for the space between the prefix and it */
    EXPECT_EQ_INT(def.im.unitslength + 2 + 1, graph_axis_labels_length(&def.im));
    reset(&def, &series);

    return 0;
}

/* The parts of a duration are cut, but not because of the rounding errors: a second and a
 * millisecond were 1.000 seconds */
DEF_TEST(duration_parts)
{
    static const struct {
        double ms;
        const char *format;
        const char *text;
    } cases[] = {
        {1001, "%.3S", "1.001"},   {61005, "%M:%06.3s", "1:01.005"}, {16200, "%.2M", "0.27"},
        {1000.3, "%.1f", "0.3"},   {-1001, "%.3S", "-1.001"},        {0, "%H:%02m", "0:00"},
        {1999, "%S", "1"},         {59999, "%M:%02s", "0:59"},       {3599999, "%H:%02m", "0:59"},
        {3599999.99, "%H:%02m:%02s", "0:59:59"},
        {90061001, "%dd %h:%02m:%06.3s", "1d 1:01:01.001"},
        {8 * 86400000.0, "%Ww %dd", "1w 1d"},
        /* the number before 3600000, that is one that was calculated */
        {3599999.9999999995, "%H:%02m:%02s", "1:00:00"},
    };
    char text[64];
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        OK(graph_strfduration(text, sizeof(text), cases[i].format, cases[i].ms) >= 0);
        EXPECT_EQ_STR(cases[i].text, text);
    }

    int wrong = 0;
    for (int ms = 0; ms < 70000; ms++) {
        char expected[64];
        ssnprintf(expected, sizeof(expected), "%d:%02d.%03d", ms / 60000, ms / 1000 % 60,
                  ms % 1000);
        graph_strfduration(text, sizeof(text), "%M:%06.3s", ms);
        wrong += strcmp(expected, text) != 0;
    }
    EXPECT_EQ_INT(0, wrong);

    return 0;
}

/* The colors of the map of the graph for the series of a query: a graph of these keys */
static int resolve_colors(graph_def_t *def, graph_series_t *series, const char *query,
                          const char *legend, const char *const colors[][2], size_t num)
{
    const graph_source_t source = {.query = fake_query};

    graph_def_init(def);
    *series = (graph_series_t){0};
    graph_def_set(def, "start", "1700000000", errbuf);
    graph_def_set(def, "end", "1700003600", errbuf);
    graph_elem_t *elem = graph_def_elem_append(def, "line", query, errbuf);
    if (elem == NULL)
        return -1;
    if ((legend != NULL) && (graph_def_elem_set(elem, "legend", legend, errbuf) != 0))
        return -1;
    for (size_t i = 0; i < num; i++) {
        if (graph_def_set_color(def, NULL, colors[i][0], colors[i][1], errbuf) != 0)
            return -1;
    }
    if (graph_def_check(def, errbuf) != 0)
        return -1;
    return graph_def_resolve(def, &source, series, errbuf);
}

/* A key of colors is the legend of a series or LABEL=VALUE. It was also the value of any
 * label: the color of the state user was the one of the host with that name. */
DEF_TEST(color_keys)
{
    static const char query[] = "user@web1:1,idle@user:2,wait@db:3,user@user:4";
    const uint32_t red = 0xff0000ff;
    const uint32_t blue = 0x0000ffff;
    const uint32_t green = 0x00ff00ff;
    graph_def_t def;
    graph_series_t series;

    /* the label of the key, not another one with that value */
    static const char *const name[][2] = {{"name=user", "#ff0000"}};
    EXPECT_EQ_INT_STR(0, resolve_colors(&def, &series, query, NULL, name, 1), errbuf);
    EXPECT_EQ_UINT64(red, color_of(&series, "web1 user"));
    EXPECT_EQ_UINT64(red, color_of(&series, "user user"));
    OK(color_of(&series, "user idle") != red);
    OK(color_of(&series, "db wait") != red);
    reset(&def, &series);

    /* the value of a label alone is not a key: it is only a legend */
    static const char *const value[][2] = {{"user", "#ff0000"}};
    EXPECT_EQ_INT_STR(0, resolve_colors(&def, &series, query, NULL, value, 1), errbuf);
    for (size_t i = 0; i < series.num; i++)
        OK1(xvg_color_to_rgba32(&series.ptr[i].color) != red, series.ptr[i].legend);
    reset(&def, &series);
    EXPECT_EQ_INT_STR(0, resolve_colors(&def, &series, "user@web1:1,idle@user:2", "{{name}}",
                                        value, 1), errbuf);
    EXPECT_EQ_UINT64(red, color_of(&series, "user"));
    OK(color_of(&series, "idle") != red);
    reset(&def, &series);

    /* a series with the labels of two keys has the color of the first one of the map */
    static const char *const first[][2] = {{"name=user", "#ff0000"}, {"host=user", "#0000ff"}};
    EXPECT_EQ_INT_STR(0, resolve_colors(&def, &series, query, NULL, first, 2), errbuf);
    EXPECT_EQ_UINT64(red, color_of(&series, "web1 user"));
    EXPECT_EQ_UINT64(blue, color_of(&series, "user idle"));
    EXPECT_EQ_UINT64(red, color_of(&series, "user user"));
    reset(&def, &series);
    static const char *const second[][2] = {{"host=user", "#0000ff"}, {"name=user", "#ff0000"}};
    EXPECT_EQ_INT_STR(0, resolve_colors(&def, &series, query, NULL, second, 2), errbuf);
    EXPECT_EQ_UINT64(red, color_of(&series, "web1 user"));
    EXPECT_EQ_UINT64(blue, color_of(&series, "user user"));
    reset(&def, &series);

    /* and the one of its legend before them, wherever it is */
    static const char *const legend[][2] = {{"name=user", "#ff0000"}, {"user user", "#00ff00"},
                                            {"host=user", "#0000ff"}};
    EXPECT_EQ_INT_STR(0, resolve_colors(&def, &series, query, NULL, legend, 3), errbuf);
    EXPECT_EQ_UINT64(green, color_of(&series, "user user"));
    EXPECT_EQ_UINT64(red, color_of(&series, "web1 user"));
    EXPECT_EQ_UINT64(blue, color_of(&series, "user idle"));
    reset(&def, &series);

    /* the name of the metric is __name__, as in the legends, and the value has what is
     * after the first = */
    static const char *const metric[][2] = {{"__name__=other", "#ff0000"},
                                            {"name=a=b", "#0000ff"}};
    EXPECT_EQ_INT_STR(0, resolve_colors(&def, &series, "other/x:1,y:2,a=b:3", "{{name}}",
                                        metric, 2), errbuf);
    EXPECT_EQ_UINT64(red, color_of(&series, "x"));
    OK(color_of(&series, "y") != red);
    EXPECT_EQ_UINT64(blue, color_of(&series, "a=b"));
    reset(&def, &series);

    /* the map of an element is before the one of the graph */
    static const char *const graph[][2] = {{"name=user", "#ff0000"}};
    const graph_source_t source = {.query = fake_query};
    EXPECT_EQ_INT_STR(0, resolve_colors(&def, &series, query, NULL, graph, 1), errbuf);
    graph_series_reset(&series);
    CHECK_ZERO(graph_def_set_color(&def, &def.elems[0], "host=web1", "#0000ff", errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
    EXPECT_EQ_UINT64(blue, color_of(&series, "web1 user"));
    EXPECT_EQ_UINT64(red, color_of(&series, "user user"));
    reset(&def, &series);

    return 0;
}

/* The seconds have the prefixes of less than one, and no kiloseconds: two hours were
 * 7.20 ks in the legend and in the axis */
DEF_TEST(unit_seconds)
{
    EXPECT_EQ_STR("[Avg 7200.00 s]", stats_of("line a:7200", "seconds", "avg", NULL));
    EXPECT_EQ_STR("[Avg   7.20 ms]", stats_of("line a:0.0072", "seconds", "avg", NULL));
    EXPECT_EQ_STR("[Avg  72.00 us]", stats_of("line a:0.000072", "seconds", "avg", NULL));
    /* the next prefix of a number that is written with four digits is not over one */
    EXPECT_EQ_STR("[Avg 1000.00 s]", stats_of("line a:999.999", "seconds", "avg", NULL));
    EXPECT_EQ_STR("[Avg   1.00 s]", stats_of("line a:0.9999999", "seconds", "avg", NULL));
    EXPECT_EQ_STR("[Avg 2600000.00 s]", stats_of("line a:2600000", "seconds", "avg", NULL));
    EXPECT_EQ_STR("[Avg 1.00e+16 s]", stats_of("line a:1e16", "seconds", "avg", NULL));
    /* in columns, as the other units */
    EXPECT_EQ_STR("[Min 7200.00 s ][Max 7200.00 s][Min    7.20 ms][Max    7.20 ms]",
                  stats_of("line a:7200,b:0.0072", "seconds", "min max", NULL));
    /* a format has no prefix where there is none */
    EXPECT_EQ_STR("[Avg 7200.0  s]", stats_of("line a:7200", "seconds", "avg", "%.1lf %ss"));
    EXPECT_EQ_STR("[Avg 7.2 ms]", stats_of("line a:0.0072", "seconds", "avg", "%.1lf %ss"));
    /* the other units have them, also a text with the name of a unit */
    EXPECT_EQ_STR("[Avg   7.20 k]", stats_of("line a:7200", "", "avg", NULL));
    EXPECT_EQ_STR("[Avg   7.20 k s]", stats_of("line a:7200", "s", "avg", NULL));
    static const char *const text[][2] = {{"unit-text", "none"}};
    graph_def_t named;
    graph_series_t named_series;
    EXPECT_EQ_INT_STR(0, resolve_with(&named, &named_series, "line a:7200", text, 1), errbuf);
    CHECK_ZERO(graph_def_elem_set(&named.elems[0], "stats", "avg", errbuf));
    EXPECT_EQ_INT_STR(0, draw(&named, &named_series), errbuf);
    bool found = false;
    for (long i = 0; i < named.im.items_num; i++) {
        if (named.im.items[i].gf == GF_GPRINT) {
            EXPECT_EQ_STR("Avg   7.20 k none", named.im.items[i].text);
            found = true;
        }
    }
    OK(found);
    reset(&named, &named_series);

    /* the labels of the axis: the number of seconds, or their parts */
    static const struct { const char *elem; int viewdigits; char symbol; } cases[] = {
        {"line a:5000", 0, ' '}, {"line a:5000000", 0, ' '}, {"line a:5", 0, ' '},
        {"line a:0.005", -1, 'm'}, {"line a:0.000005", -2, 'u'},
    };
    static const char *const seconds[][2] = {{"unit", "seconds"}};
    graph_def_t def;
    graph_series_t series;
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, cases[i].elem, seconds, 1), errbuf);
        EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
        EXPECT_EQ_INT(cases[i].viewdigits, def.im.viewdigits);
        EXPECT_EQ_INT(cases[i].symbol, def.im.symbol);
        reset(&def, &series);
    }
    /* the bytes are as they were, and an exponent that is set is the one of the axis */
    static const char *const bytes[][2] = {{"unit", "bytes"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5000", bytes, 1), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT(1, def.im.viewdigits);
    reset(&def, &series);
    static const char *const exponent[][2] = {{"unit", "seconds"}, {"units-exponent", "3"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5000", exponent, 2), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT(1, def.im.viewdigits);
    reset(&def, &series);

    return 0;
}

/* The values of an axis of durations are seconds, as the ones of a timestamp and of the
 * unit seconds: they were milliseconds, and 5000 seconds were 0:00:05 */
DEF_TEST(duration_seconds)
{
    static const char *const left[][2] = {{"left-axis-formatter", "duration"},
                                          {"left-axis-format", "%S"}};
    static const char *const right[][2] = {{"right-axis", "1:0"}, {"left-axis-format", "%.0lf"},
                                           {"unit", "none"}, {"units-exponent", "3"},
                                           {"right-axis-formatter", "duration"},
                                           {"right-axis-format", "%S"}};
    static const char *const log_left[][2] = {{"left-axis-formatter", "duration"},
                                              {"left-axis-format", "%S"}, {"logarithmic", "true"}};
    static const struct { const char *const (*options)[2]; size_t num; } cases[] = {
        {left, 2}, {right, 6}, {log_left, 3},
    };
    graph_def_t def;
    graph_series_t series;

    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5000", cases[i].options,
                                          cases[i].num), errbuf);
        EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
        xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
        CHECK_NOT_NULL(surface);
        xvg_surface_destroy(surface);
        /* 5000, that as milliseconds was 5 */
        if (graph_text_width(cache, def.im.text_prop[TEXT_PROP_AXIS].font, 8, "0") > 0)
            EXPECT_EQ_INT(4, graph_left_labels_length(&def.im, cache));
        reset(&def, &series);
    }
    xvg_font_face_cache_destroy(cache);

    return 0;
}

/* The milliseconds are written as seconds, with the prefixes of the seconds: as a text
 * 7200 of them were 7.20 kms, and less than one were mms */
DEF_TEST(unit_milliseconds)
{
    EXPECT_EQ_STR("[Avg   7.20 s]", stats_of("line a:7200", "milliseconds", "avg", NULL));
    EXPECT_EQ_STR("[Avg 250.00 ms]", stats_of("line a:250", "milliseconds", "avg", NULL));
    EXPECT_EQ_STR("[Avg 450.00 us]", stats_of("line a:0.45", "milliseconds", "avg", NULL));
    EXPECT_EQ_STR("[Avg 7200.00 s]", stats_of("line a:7200000", "milliseconds", "avg", NULL));
    EXPECT_EQ_STR("[Avg   1.00 s]", stats_of("line a:1000", "milliseconds", "avg", NULL));
    EXPECT_EQ_STR("[Avg   1.00 s]", stats_of("line a:999.9999", "milliseconds", "avg", NULL));
    EXPECT_EQ_STR("[Avg 1000.00 s]", stats_of("line a:999999", "milliseconds", "avg", NULL));
    EXPECT_EQ_STR("[Avg   0.00 s]", stats_of("line a:0", "milliseconds", "avg", NULL));
    EXPECT_EQ_STR("[Avg  -7.20 s]", stats_of("line a:-7200", "milliseconds", "avg", NULL));
    /* beyond the prefixes the number is the one of seconds */
    EXPECT_EQ_STR("[Avg 1.00e-33 s]", stats_of("line a:1e-30", "milliseconds", "avg", NULL));
    EXPECT_EQ_STR("[Min   7.20 s ][Max   7.20 s][Min 450.00 us][Max 450.00 us]",
                  stats_of("line a:7200,b:0.45", "milliseconds", "min max", NULL));
    /* a format has the number of its prefix, and without it the value as it is */
    EXPECT_EQ_STR("[Avg 7.2  s]", stats_of("line a:7200", "milliseconds", "avg", "%.1lf %ss"));
    EXPECT_EQ_STR("[Avg 450.0 us]", stats_of("line a:0.45", "milliseconds", "avg", "%.1lf %ss"));
    EXPECT_EQ_STR("[Avg 7.2  s][Avg 0.4  s]",
                  stats_of("line a:7200,b:400", "milliseconds", "avg", "%.1lf %Ss"));
    EXPECT_EQ_STR("[Avg 7200 ms]", stats_of("line a:7200", "milliseconds", "avg", "%.0lf ms"));
    /* the seconds are as they were */
    EXPECT_EQ_STR("[Avg   7.20 ms]", stats_of("line a:0.0072", "seconds", "avg", NULL));

    /* the labels of the axis: the prefix of the seconds, and the number with it */
    static const struct {
        const char *elem;
        const char *exponent;
        int viewdigits;
        char symbol;
        double value;
        double label;
    } cases[] = {
        {"line a:5000", NULL, 0, ' ', 5000, 5}, {"line a:5", NULL, -1, 'm', 5, 5},
        {"line a:0.005", NULL, -2, 'u', 0.005, 5}, {"line a:5000000", NULL, 0, ' ', 5e6, 5000},
        {"line a:900", NULL, -1, 'm', 900, 900}, {"line a:1500", NULL, 0, ' ', 1500, 1.5},
        /* an exponent that is set is the one of the seconds */
        {"line a:5000", "-3", -1, 'm', 5000, 5000}, {"line a:5", "0", 0, ' ', 5, 0.005},
    };
    graph_def_t def;
    graph_series_t series;
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        const char *const options[][2] = {{"unit", "milliseconds"},
                                          {"units-exponent", cases[i].exponent}};
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, cases[i].elem, options,
                                          cases[i].exponent != NULL ? 2 : 1), errbuf);
        EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
        EXPECT_EQ_INT(cases[i].viewdigits, def.im.viewdigits);
        EXPECT_EQ_INT(cases[i].symbol, def.im.symbol);
        double label = cases[i].value / def.im.magfact * def.im.viewfactor;
        OK1(fabs(label - cases[i].label) <= 1e-9 * cases[i].label, cases[i].elem);
        /* the limits of the axis are of the values, not of what is written */
        OK1(def.im.maxval >= cases[i].value, cases[i].elem);
        reset(&def, &series);
    }

    /* a rule and the limits of the axis are values of the metric: milliseconds */
    static const char *const limits[][2] = {{"unit", "milliseconds"}, {"upper-limit", "8000"},
                                            {"lower-limit", "0"}, {"rigid", "true"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5000", limits, 4), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(8000.0, def.im.maxval);
    EXPECT_EQ_DOUBLE(0.0, def.im.minval);
    reset(&def, &series);

    /* durations and the right axis: the seconds that are written in the left one */
    static const char *const left[][2] = {{"unit", "milliseconds"},
                                          {"left-axis-formatter", "duration"},
                                          {"left-axis-format", "%S"}};
    static const char *const log_left[][2] = {{"unit", "milliseconds"}, {"logarithmic", "true"},
                                              {"left-axis-formatter", "duration"},
                                              {"left-axis-format", "%S"}};
    static const char *const right[][2] = {{"unit", "milliseconds"}, {"right-axis", "1:0"},
                                           {"left-axis-formatter", "duration"},
                                           {"left-axis-format", "%S"},
                                           {"right-axis-formatter", "duration"},
                                           {"right-axis-format", "%S"}};
    static const char *const log_right[][2] = {{"unit", "milliseconds"}, {"right-axis", "1:0"},
                                               {"logarithmic", "true"},
                                               {"left-axis-formatter", "duration"},
                                               {"left-axis-format", "%S"},
                                               {"right-axis-formatter", "duration"},
                                               {"right-axis-format", "%S"}};
    static const char *const mirror[][2] = {{"unit", "milliseconds"}, {"right-axis", "1:0"},
                                            {"left-axis-format", "%.0lf"},
                                            {"right-axis-format", "%.0lf"}};
    static const struct { const char *const (*options)[2]; size_t num; } axes[] = {
        {left, 3}, {log_left, 4}, {right, 6}, {log_right, 7}, {mirror, 4},
    };
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(axes); i++) {
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5000000", axes[i].options,
                                          axes[i].num), errbuf);
        EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
        xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
        CHECK_NOT_NULL(surface);
        xvg_surface_destroy(surface);
        /* 5000 seconds, not the 5000000 of the values */
        if (graph_text_width(cache, def.im.text_prop[TEXT_PROP_AXIS].font, 8, "0") > 0)
            EXPECT_EQ_INT(4, graph_left_labels_length(&def.im, cache));
        reset(&def, &series);
    }
    xvg_font_face_cache_destroy(cache);

    /* the names of the rows of a heatmap are the values as they are, with their unit */
    const graph_source_t source = {.query = fake_query};
    graph_pairs_t params = {0};
    graph_def_init(&def);
    series = (graph_series_t){0};
    CHECK_ZERO(graph_def_parse(&def, "start: 1700000000\nend: 1700003600\nstep: 10m\n"
                                      "heatmap:\n  query: \"1:1,2500:3\"\n  buckets:\n"
                                      "    label: name\n  axis:\n    left:\n"
                                      "      unit: milliseconds\n", &params, errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    CHECK_NOT_NULL(def.im.heatmap);
    EXPECT_EQ_INT(2, (int)def.im.heatmap->rows);
    EXPECT_EQ_STR("1 ms", def.im.heatmap->labels[0]);
    EXPECT_EQ_STR("2500 ms", def.im.heatmap->labels[1]);
    reset(&def, &series);

    return 0;
}

/* The ratios are written as percentages: with the unit percent 0.47 was 0.47%, and the
 * queries had to be by 100, with their rules and the limits of the axis */
DEF_TEST(unit_ratio)
{
    EXPECT_EQ_STR("[Avg  47.00%]", stats_of("line a:0.47", "ratio", "avg", NULL));
    EXPECT_EQ_STR("[Avg 100.00%]", stats_of("line a:1", "ratio", "avg", NULL));
    /* more than the whole, as the cores of the seconds of CPU by second */
    EXPECT_EQ_STR("[Avg 250.00%]", stats_of("line a:2.5", "ratio", "avg", NULL));
    EXPECT_EQ_STR("[Avg   0.00%]", stats_of("line a:0", "ratio", "avg", NULL));
    EXPECT_EQ_STR("[Avg  -5.00%]", stats_of("line a:-0.05", "ratio", "avg", NULL));
    EXPECT_EQ_STR("[Avg   0.50%]", stats_of("line a:0.005", "ratio", "avg", NULL));
    /* no prefixes, and the exponent of the percentage in a number that would be zeros */
    EXPECT_EQ_STR("[Avg 150000.00%]", stats_of("line a:1500", "ratio", "avg", NULL));
    EXPECT_EQ_STR("[Avg 1.00e-03%]", stats_of("line a:0.00001", "ratio", "avg", NULL));
    EXPECT_EQ_STR("[Avg 1.00e+17%]", stats_of("line a:1e15", "ratio", "avg", NULL));
    /* in columns */
    EXPECT_EQ_STR("[Min  47.00%][Max  47.00%][Min 100.00%][Max 100.00%]",
                  stats_of("line a:0.47,b:1", "ratio", "min max", NULL));
    /* a format has the value as it is, as with the milliseconds, and with the prefix
     * the number that is written */
    EXPECT_EQ_STR("[Avg 0.47]", stats_of("line a:0.47", "ratio", "avg", "%.2lf"));
    EXPECT_EQ_STR("[Avg 47.0 x]", stats_of("line a:0.47", "ratio", "avg", "%.1lf%sx"));
    /* the percentages are as they were */
    EXPECT_EQ_STR("[Avg   0.47%]", stats_of("line a:0.47", "percent", "avg", NULL));
    EXPECT_EQ_STR("[Avg  47.00%]", stats_of("line a:47", "percent", "avg", NULL));

    /* the labels of the axis: the percentage, without prefix */
    static const struct { const char *elem; double value; double label; } cases[] = {
        {"line a:0.47", 0.47, 47}, {"line a:2.5", 2.5, 250}, {"line a:0.0005", 0.0005, 0.05},
        {"line a:1500", 1500, 150000}, {"line a:1", 1, 100},
    };
    static const char *const unit[][2] = {{"unit", "ratio"}};
    graph_def_t def;
    graph_series_t series;
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, cases[i].elem, unit, 1), errbuf);
        EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
        EXPECT_EQ_INT(0, def.im.viewdigits);
        EXPECT_EQ_INT(' ', def.im.symbol);
        EXPECT_EQ_STR("%", def.im.unit);
        double label = cases[i].value / def.im.magfact * def.im.viewfactor;
        OK1(fabs(label - cases[i].label) <= 1e-9 * cases[i].label, cases[i].elem);
        /* the limits of the axis are of the values, not of what is written */
        OK1(def.im.maxval >= cases[i].value, cases[i].elem);
        OK1(def.im.maxval < cases[i].value * 50, cases[i].elem);
        reset(&def, &series);
    }

    /* a rule and the limits of the axis are values of the metric: 1 is the whole */
    static const char *const limits[][2] = {{"unit", "ratio"}, {"upper-limit", "1"},
                                            {"lower-limit", "0"}, {"rigid", "true"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:0.47", limits, 4), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(1.0, def.im.maxval);
    EXPECT_EQ_DOUBLE(0.0, def.im.minval);
    reset(&def, &series);

    /* the labels of the axes, the ones of the right one too: up to 100, not up to 1 */
    static const char *const left[][2] = {{"unit", "ratio"}, {"upper-limit", "1"},
                                          {"lower-limit", "0"}, {"rigid", "true"},
                                          {"left-axis-format", "%.0lf"}};
    static const char *const mirror[][2] = {{"unit", "ratio"}, {"upper-limit", "1"},
                                            {"lower-limit", "0"}, {"rigid", "true"},
                                            {"left-axis-format", "%.0lf"},
                                            {"right-axis", "1:0"}, {"right-axis-format", "%.0lf"}};
    static const char *const plain[][2] = {{"unit", "ratio"}, {"upper-limit", "1"},
                                           {"lower-limit", "0"}, {"rigid", "true"}};
    static const char *const percent[][2] = {{"unit", "percent"}, {"upper-limit", "100"},
                                             {"lower-limit", "0"}, {"rigid", "true"}};
    static const struct { const char *const (*options)[2]; size_t num; const char *elem;
                          int chars; } axes[] = {
        {left, 5, "line a:0.47", 3}, {mirror, 7, "line a:0.47", 3},
        /* 100%: the same ones as the percentages */
        {plain, 4, "line a:0.47", 4}, {percent, 4, "line a:47", 4},
    };
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(axes); i++) {
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, axes[i].elem, axes[i].options,
                                          axes[i].num), errbuf);
        EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
        xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
        CHECK_NOT_NULL(surface);
        xvg_surface_destroy(surface);
        if (graph_text_width(cache, def.im.text_prop[TEXT_PROP_AXIS].font, 8, "0") > 0)
            EXPECT_EQ_INT(axes[i].chars, graph_left_labels_length(&def.im, cache));
        reset(&def, &series);
    }
    xvg_font_face_cache_destroy(cache);

    /* the names of the rows of a heatmap are the values as they are: they are not
     * percentages */
    const graph_source_t source = {.query = fake_query};
    graph_pairs_t params = {0};
    graph_def_init(&def);
    series = (graph_series_t){0};
    CHECK_ZERO(graph_def_parse(&def, "start: 1700000000\nend: 1700003600\nstep: 10m\n"
                                      "heatmap:\n  query: \"0.25:1,0.5:3\"\n  buckets:\n"
                                      "    label: name\n  axis:\n    left:\n"
                                      "      unit: ratio\n", &params, errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
    CHECK_NOT_NULL(def.im.heatmap);
    EXPECT_EQ_INT(2, (int)def.im.heatmap->rows);
    EXPECT_EQ_STR("0.25", def.im.heatmap->labels[0]);
    EXPECT_EQ_STR("0.5", def.im.heatmap->labels[1]);
    reset(&def, &series);

    return 0;
}

/* A text after the values is a word that is counted, or the symbol of a unit, or a unit
 * without prefixes. It was always as the symbol: 1.5 kerrors/s, 250 merrors/s, 2.5 mppm
 * and 1.4 krpm. */
DEF_TEST(unit_prefixes)
{
    /* what is counted: the prefix apart, and no thousandths */
    EXPECT_EQ_STR("[Avg   5.00 k req/s]", stats_text("line a:5000", "req/s", NULL));
    EXPECT_EQ_STR("[Avg   5.00 k req/s]", stats_text("line a:5000", "req/s", "count"));
    EXPECT_EQ_STR("[Avg   1.50 M errors/s]", stats_text("line a:1500000", "errors/s", NULL));
    EXPECT_EQ_STR("[Avg 850.00 k errors/s]", stats_text("line a:850000", "errors/s", NULL));
    EXPECT_EQ_STR("[Avg 999.00 errors/s]", stats_text("line a:999", "errors/s", NULL));
    EXPECT_EQ_STR("[Avg   0.25 errors/s]", stats_text("line a:0.25", "errors/s", NULL));
    EXPECT_EQ_STR("[Avg   0.00 errors/s]", stats_text("line a:0", "errors/s", NULL));
    EXPECT_EQ_STR("[Avg  -5.00 k errors/s]", stats_text("line a:-5000", "errors/s", NULL));
    /* a number that would be zeros has its exponent */
    EXPECT_EQ_STR("[Avg 3.30e-03 errors/s]", stats_text("line a:0.0033", "errors/s", NULL));
    /* a slash is joined to the prefix, and not to the number */
    EXPECT_EQ_STR("[Avg   5.00 k/s]", stats_text("line a:5000", "/s", NULL));
    EXPECT_EQ_STR("[Avg   0.25 /s]", stats_text("line a:0.25", "/s", NULL));

    /* the symbol of a unit: all the prefixes, joined to it */
    EXPECT_EQ_STR("[Avg   5.00 kW]", stats_text("line a:5000", "W", "si"));
    EXPECT_EQ_STR("[Avg 250.00 mW]", stats_text("line a:0.25", "W", "si"));
    EXPECT_EQ_STR("[Avg   3.20 GHz]", stats_text("line a:3200000000", "Hz", "si"));
    EXPECT_EQ_STR("[Avg   5.00 kreq/s]", stats_text("line a:5000", "req/s", "si"));

    /* a unit without them: the number as it is */
    EXPECT_EQ_STR("[Avg 1350.00 rpm]", stats_text("line a:1350", "rpm", "none"));
    EXPECT_EQ_STR("[Avg 1500000.00 rpm]", stats_text("line a:1500000", "rpm", "none"));
    EXPECT_EQ_STR("[Avg   0.25 ppm]", stats_text("line a:0.25", "ppm", "none"));
    EXPECT_EQ_STR("[Avg 2.50e-03 ppm]", stats_text("line a:0.0025", "ppm", "none"));
    EXPECT_EQ_STR("[Avg  45.00 \xc2\xb0""C]", stats_text("line a:45", "\xc2\xb0""C", "none"));

    /* without unit: all of them, as they were, or the ones that are asked for */
    EXPECT_EQ_STR("[Avg 250.00 m]", stats_with("line a:0.25", NULL, 0, "avg", NULL));
    EXPECT_EQ_STR("[Avg 250.00 m]", stats_text("line a:0.25", NULL, "si"));
    EXPECT_EQ_STR("[Avg   0.25]", stats_text("line a:0.25", NULL, "count"));
    EXPECT_EQ_STR("[Avg   5.00 k]", stats_text("line a:5000", NULL, "count"));
    EXPECT_EQ_STR("[Avg 5000.00]", stats_text("line a:5000", NULL, "none"));
    /* and an empty text is what is counted, without its name */
    EXPECT_EQ_STR("[Avg   0.25]", stats_text("line a:0.25", "", NULL));
    EXPECT_EQ_STR("[Avg   5.00 k]", stats_text("line a:5000", "", NULL));

    /* in columns, with the place of the widest unit */
    static const char *const text[][2] = {{"unit-text", "req/s"}};
    EXPECT_EQ_STR("[Min   5.00 req/s  ][Max   5.00 req/s][Min   5.00 k req/s][Max   5.00 k req/s]",
                  stats_with("line a:5,b:5000", text, 1, "min max", NULL));
    /* a format has the prefix, and the text is the one that it writes */
    EXPECT_EQ_STR("[Avg 5.0 k req/s]", stats_with("line a:5000", text, 1, "avg", "%.1lf %s req/s"));
    static const char *const rpm[][2] = {{"unit-text", "rpm"}, {"unit-prefixes", "none"}};
    EXPECT_EQ_STR("[Avg 1350 rpm]", stats_with("line a:1350", rpm, 2, "avg", "%.0lf rpm"));

    /* the units of the list are as they were: no parts of a byte, and the number that
     * would be zeros has its exponent too */
    EXPECT_EQ_STR("[Avg   4.88 kB]", stats_of("line a:5000", "bytes", "avg", NULL));
    EXPECT_EQ_STR("[Avg   0.25 B]", stats_of("line a:0.25", "bytes", "avg", NULL));
    EXPECT_EQ_STR("[Avg 4.00e-04 B]", stats_of("line a:0.0004", "bytes", "avg", NULL));
    EXPECT_EQ_STR("[Avg 5000.00]", stats_of("line a:5000", "none", "avg", NULL));

    /* the labels of the axis: the prefix, the number with it, and the place of the text
     * after the prefix, with its space */
    static const struct {
        const char *elem;
        const char *text;
        const char *prefixes;
        int viewdigits;
        char symbol;
        double value;
        double label;
        int unit_length;
    } cases[] = {
        {"line a:5000", "req/s", NULL, 1, 'k', 5000, 5, 6},
        {"line a:5000", "req/s", "count", 1, 'k', 5000, 5, 6},
        {"line a:0.25", "req/s", NULL, 0, ' ', 0.25, 0.25, 6},
        {"line a:5000", "/s", NULL, 1, 'k', 5000, 5, 2},
        {"line a:5000", "", NULL, 1, 'k', 5000, 5, 0},
        {"line a:5000", "W", "si", 1, 'k', 5000, 5, 1},
        {"line a:0.25", "W", "si", -1, 'm', 0.25, 250, 1},
        {"line a:5000", "rpm", "none", 0, ' ', 5000, 5000, 0},
        {"line a:0.0025", "ppm", "none", 0, ' ', 0.0025, 0.0025, 0},
        {"line a:0.25", NULL, "count", 0, ' ', 0.25, 0.25, 0},
        {"line a:5000", NULL, "count", 1, 'k', 5000, 5, 0},
        {"line a:0.25", NULL, "si", -1, 'm', 0.25, 250, 0},
        {"line a:5000", NULL, "none", 0, ' ', 5000, 5000, 0},
    };
    graph_def_t def;
    graph_series_t series;
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        const char *const options[][2] = {
            {cases[i].text != NULL ? "unit-text" : "unit-prefixes",
             cases[i].text != NULL ? cases[i].text : cases[i].prefixes},
            {"unit-prefixes", cases[i].prefixes},
        };
        size_t num = (cases[i].text != NULL) && (cases[i].prefixes != NULL) ? 2 : 1;
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, cases[i].elem, options, num), errbuf);
        EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
        EXPECT_EQ_INT(cases[i].viewdigits, def.im.viewdigits);
        EXPECT_EQ_INT(cases[i].symbol, def.im.symbol);
        double label = cases[i].value / def.im.magfact * def.im.viewfactor;
        OK1(fabs(label - cases[i].label) <= 1e-9 * cases[i].label, cases[i].elem);
        EXPECT_EQ_INT(cases[i].unit_length, def.im.unit_length);
        reset(&def, &series);
    }

    /* the labels that are drawn: 5.0 k req/s, 5.0 kreq/s and 5000 req/s */
    static const char *const count[][2] = {{"unit-text", "req/s"}};
    static const char *const si[][2] = {{"unit-text", "req/s"}, {"unit-prefixes", "si"}};
    static const char *const none[][2] = {{"unit-text", "req/s"}, {"unit-prefixes", "none"}};
    static const char *const slash[][2] = {{"unit-text", "/s"}};
    static const struct { const char *const (*options)[2]; size_t num; int chars; } axes[] = {
        {count, 1, 11}, {si, 2, 10}, {none, 2, 10}, {slash, 1, 7},
    };
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(axes); i++) {
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:5000", axes[i].options,
                                          axes[i].num), errbuf);
        EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
        xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
        CHECK_NOT_NULL(surface);
        xvg_surface_destroy(surface);
        if (graph_text_width(cache, def.im.text_prop[TEXT_PROP_AXIS].font, 8, "0") > 0)
            EXPECT_EQ_INT(axes[i].chars, graph_left_labels_length(&def.im, cache));
        reset(&def, &series);
    }
    xvg_font_face_cache_destroy(cache);

    return 0;
}

/* A graph with those elements, "TYPE QUERY OPTION=VALUE ...;...", and those options, that
 * is drawn */
static int axes_graph(graph_def_t *def, graph_series_t *series, const char *elems,
                      const char *const options[][2], size_t num)
{
    if (resolve(def, series, elems, NULL) != 0)
        return -1;
    for (size_t i = 0; i < num; i++) {
        if (graph_def_set(def, options[i][0], options[i][1], errbuf) != 0)
            return -1;
    }
    if (graph_def_check(def, errbuf) != 0)
        return -1;
    return draw(def, series);
}

/* The values of its legend, as they are drawn: [text][text]... */
static const char *legend_stats(const graph_def_t *def)
{
    static char texts[512];
    texts[0] = '\0';
    for (long i = 0; i < def->im.items_num; i++) {
        if (def->im.items[i].gf == GF_GPRINT)
            ssnprintf(texts + strlen(texts), sizeof(texts) - strlen(texts), "[%s]",
                      def->im.items[i].text);
    }
    return texts;
}

/* The item of the image with the values of the series n, the first one is 0: the line
 * over an area, that is other item, is not one */
static const graph_item_t *serie_item(const graph_def_t *def, size_t n)
{
    for (long i = 0; i < def->im.items_num; i++) {
        const graph_item_t *item = &def->im.items[i];
        bool outline = (item->gf == GF_LINE) && item->stack && (item->stack_over == i - 1) &&
                       (def->im.items[i - 1].gf == GF_AREA) && (item->cf == GRAPH_CF_MAXIMUM);
        if (((item->gf == GF_LINE) || (item->gf == GF_AREA)) && (item->data != NULL) &&
            !outline && (n-- == 0))
            return item;
    }
    return NULL;
}

static const graph_item_t *rule_item(const graph_def_t *def, gf_t gf)
{
    for (long i = 0; i < def->im.items_num; i++) {
        if (def->im.items[i].gf == gf)
            return &def->im.items[i];
    }
    return NULL;
}

/* The elements of the right axis. The axis was only the left one with other numbers:
 * requests and latency were drawn together with the latency by a number in its query,
 * and its legend was that number with the unit of the requests. An element says that
 * its values are the ones of the right axis, that has its unit: it is drawn where they
 * are in the left one, and its legend has its values. */
DEF_TEST(right_axis)
{
    static const char *const units[][2] = {{"unit-text", "req/s"}, {"right-axis-unit", "seconds"}};
    graph_def_t def;
    graph_series_t series;

    /* the factor is the one of the values: the right axis has the height of the left
     * one, and its labels are round numbers */
    EXPECT_EQ_INT_STR(0, axes_graph(&def, &series, "line a:200,c:1800 stats=avg;"
                                    "line b:0.4 axis=right stats=avg", units, 2), errbuf);
    EXPECT_EQ_INT(1, def.im.second_axis_auto);
    EXPECT_EQ_DOUBLE(1800.0, def.im.maxval);
    EXPECT_EQ_DOUBLE(0.0005, def.im.second_axis_scale);
    const graph_item_t *left = serie_item(&def, 0);
    const graph_item_t *right = serie_item(&def, 2);
    CHECK_NOT_NULL(left);
    CHECK_NOT_NULL(right);
    EXPECT_EQ_INT(0, left->right);
    EXPECT_EQ_INT(1, right->right);
    /* it is drawn where 0.4 is in the left axis, and its data are as they were */
    EXPECT_EQ_DOUBLE(200.0, left->p_data[0]);
    EXPECT_EQ_DOUBLE(800.0, right->p_data[0]);
    EXPECT_EQ_DOUBLE(0.4, right->data[0]);
    /* the legend has its values, with the unit of its axis */
    EXPECT_EQ_STR("[Avg 200.00 req/s][Avg   1.80 k req/s][Avg 400.00 ms]", legend_stats(&def));
    /* drawn again it is the same: the values are not changed twice */
    EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
    EXPECT_EQ_DOUBLE(0.0005, def.im.second_axis_scale);
    EXPECT_EQ_DOUBLE(800.0, serie_item(&def, 2)->p_data[0]);
    EXPECT_EQ_DOUBLE(1800.0, def.im.maxval);
    /* and checked again the factor is not one that was set */
    EXPECT_EQ_INT_STR(0, graph_def_check(&def, errbuf), errbuf);
    EXPECT_EQ_INT(1, def.im.second_axis_auto);
    EXPECT_EQ_DOUBLE(1.0, def.im.second_axis_scale);
    EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
    EXPECT_EQ_DOUBLE(0.0005, def.im.second_axis_scale);
    /* one that is set is the one of the axis */
    CHECK_ZERO(graph_def_set(&def, "right-axis", "0.001:0", errbuf));
    EXPECT_EQ_INT(0, def.im.second_axis_auto);
    EXPECT_EQ_INT_STR(0, graph_def_check(&def, errbuf), errbuf);
    EXPECT_EQ_INT(0, def.im.second_axis_auto);
    EXPECT_EQ_INT_STR(0, draw_built(&def), errbuf);
    EXPECT_EQ_DOUBLE(0.001, def.im.second_axis_scale);
    EXPECT_EQ_DOUBLE(400.0, serie_item(&def, 2)->p_data[0]);
    reset(&def, &series);

    /* the factors: 1, 2 or 5 by a power of ten, for the values to be in the axis */
    static const struct { const char *left; const char *right; double factor; } factors[] = {
        {"a:200,c:1800", "b:0.4", 0.0005}, {"a:200,c:1800", "b:0.36", 0.0002},
        {"a:200,c:1800", "b:0.18", 0.0001}, {"a:200,c:1800", "b:0.9", 0.0005},
        {"a:200,c:1800", "b:0.91", 0.001}, {"a:200,c:1800", "b:1800", 1},
        {"a:200,c:1800", "b:9000000", 5000}, {"a:0.2,c:0.8", "b:4000", 5000},
        /* the values below zero too, and the ones of both sides */
        {"a:200,c:1800", "b:-0.4", 0.0005}, {"a:-1800,c:-200", "b:0.4", 0.0005},
        {"a:200,c:1800", "b:-0.4,d:0.1", 0.0005},
        /* without values, or with zeros, it is 1 */
        {"a:200,c:1800", "b:x", 1}, {"a:200,c:1800", "b:0", 1},
        /* without values in the left axis its limits are 0 and 1 */
        {"a:x", "b:0.4", 0.5}, {"a:x", "b:40", 50},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(factors); i++) {
        char elems[256];
        ssnprintf(elems, sizeof(elems), "line %s;line %s axis=right", factors[i].left,
                  factors[i].right);
        EXPECT_EQ_INT_STR(0, axes_graph(&def, &series, elems, units, 2), errbuf);
        OK1(fabs(def.im.second_axis_scale - factors[i].factor) <= 1e-9 * factors[i].factor, elems);
        reset(&def, &series);
    }

    /* the values below zero of the right axis are in the graph: the left one has them */
    EXPECT_EQ_INT_STR(0, axes_graph(&def, &series, "line a:200,c:1800;line b:-0.4 axis=right",
                                    units, 2), errbuf);
    EXPECT_EQ_DOUBLE(-800.0, serie_item(&def, 2)->p_data[0]);
    OK(def.im.minval <= -800.0);
    EXPECT_EQ_DOUBLE(1800.0, def.im.maxval);
    reset(&def, &series);

    /* the limits of the left axis that are set are the height of the right one */
    static const char *const rigid[][2] = {{"unit-text", "req/s"}, {"right-axis-unit", "seconds"},
                                           {"lower-limit", "0"}, {"upper-limit", "4000"},
                                           {"rigid", "true"}};
    EXPECT_EQ_INT_STR(0, axes_graph(&def, &series, "line a:200,c:1800;line b:0.4 axis=right",
                                    rigid, 5), errbuf);
    EXPECT_EQ_DOUBLE(0.0001, def.im.second_axis_scale);
    EXPECT_EQ_DOUBLE(4000.0, serie_item(&def, 2)->p_data[0]);
    EXPECT_EQ_DOUBLE(0.0, def.im.minval);
    EXPECT_EQ_DOUBLE(4000.0, def.im.maxval);
    reset(&def, &series);

    /* a logarithmic axis: twice its values */
    static const char *const log[][2] = {{"unit-text", "req/s"}, {"right-axis-unit", "seconds"},
                                         {"logarithmic", "true"}};
    EXPECT_EQ_INT_STR(0, axes_graph(&def, &series, "line a:200,c:1800;line b:0.4 axis=right",
                                    log, 3), errbuf);
    EXPECT_EQ_DOUBLE(0.0002, def.im.second_axis_scale);
    EXPECT_EQ_DOUBLE(2000.0, serie_item(&def, 2)->p_data[0]);
    reset(&def, &series);

    /* the unit of the right axis has its factor: 450 milliseconds are 0.45 s. With bytes
     * in the left axis its labels are of 1024: the megabyte is 0.2 s, and not 0.2097 */
    static const char *const bytes[][2] = {{"unit", "bytes/s"}, {"right-axis-unit", "milliseconds"}};
    EXPECT_EQ_INT_STR(0, axes_graph(&def, &series, "area a:1048576,c:4194304 stats=avg;"
                                    "line b:450 axis=right stats=avg", bytes, 2), errbuf);
    OK(fabs(1048576.0 * def.im.second_axis_scale - 0.2) <= 1e-12);
    OK(fabs(serie_item(&def, 2)->p_data[0] - 0.45 / 0.2 * 1048576.0) <= 1e-6);
    EXPECT_EQ_STR("[Avg   1.00 MB/s][Avg   4.00 MB/s][Avg 450.00 ms]", legend_stats(&def));
    reset(&def, &series);

    /* a stack of the right axis: the sum is drawn where it is, not the sum of where its
     * parts are, that with a shift is other */
    static const char *const ratio[][2] = {{"unit-text", "req/s"}, {"right-axis-unit", "ratio"}};
    EXPECT_EQ_INT_STR(0, axes_graph(&def, &series, "line a:200,c:1800;"
                                    "area b:0.2 axis=right stack=s stats=avg;"
                                    "area d:0.3 axis=right stack=s stats=avg", ratio, 2), errbuf);
    EXPECT_EQ_DOUBLE(0.05, def.im.second_axis_scale);    /* 50% in 1800 */
    EXPECT_EQ_STR("[Avg  20.00%][Avg  30.00%]", legend_stats(&def));
    reset(&def, &series);
    static const char *const shift[][2] = {{"unit-text", "\xc2\xb0""C"}, {"unit-prefixes", "none"},
                                           {"right-axis-unit-text", "\xc2\xb0""F"},
                                           {"right-axis-unit-prefixes", "none"},
                                           {"right-axis", "1.8:32"}};
    EXPECT_EQ_INT_STR(0, axes_graph(&def, &series, "line a:10,c:45 stats=avg;"
                                    "line b:113 axis=right stats=avg;"
                                    "area e:50 axis=right stack=s line-width=0;"
                                    "area g:36 axis=right stack=s line-width=0", shift, 5), errbuf);
    EXPECT_EQ_INT(0, def.im.second_axis_auto);
    EXPECT_EQ_DOUBLE(45.0, serie_item(&def, 2)->p_data[0]);     /* 113 F */
    EXPECT_EQ_DOUBLE(10.0, serie_item(&def, 3)->p_data[0]);     /* 50 F */
    EXPECT_EQ_DOUBLE(30.0, serie_item(&def, 4)->p_data[0]);     /* 86 F, not 10 + 2.22 */
    EXPECT_EQ_STR("[Avg  10.00 \xc2\xb0""C][Avg  45.00 \xc2\xb0""C][Avg 113.00 \xc2\xb0""F]",
                  legend_stats(&def));
    /* the areas of the right axis start at its zero, that is in the graph */
    OK(def.im.minval <= -32.0 / 1.8);
    reset(&def, &series);

    /* the rules and the bands of the right axis are written with its values */
    EXPECT_EQ_INT_STR(0, axes_graph(&def, &series, "line a:200,c:1800;line b:0.4 axis=right;"
                                    "hrule 0.3 axis=right;band 0.1:0.2 axis=right;hrule 500",
                                    units, 2), errbuf);
    const graph_item_t *rule = rule_item(&def, GF_HRULE);
    const graph_item_t *band = rule_item(&def, GF_BAND);
    CHECK_NOT_NULL(rule);
    CHECK_NOT_NULL(band);
    EXPECT_EQ_DOUBLE(600.0, rule->yrule);
    EXPECT_EQ_DOUBLE(0.3, rule->right_yrule);
    EXPECT_EQ_DOUBLE(200.0, band->yrule);
    EXPECT_EQ_DOUBLE(400.0, band->yrule_high);
    /* and the ones of the left axis are as they were */
    EXPECT_EQ_DOUBLE(500.0, def.im.items[def.im.items_num - 1].yrule);
    EXPECT_EQ_INT(0, def.im.items[def.im.items_num - 1].right);
    reset(&def, &series);
    /* a factor that is less than zero turns the band over */
    static const char *const negative[][2] = {{"right-axis", "-0.001:0"}};
    EXPECT_EQ_INT_STR(0, axes_graph(&def, &series, "line a:-900,c:900;band 0.1:0.2 axis=right",
                                    negative, 1), errbuf);
    band = rule_item(&def, GF_BAND);
    CHECK_NOT_NULL(band);
    EXPECT_EQ_DOUBLE(-200.0, band->yrule);
    EXPECT_EQ_DOUBLE(-100.0, band->yrule_high);
    reset(&def, &series);
    /* without values in the right axis its factor is the one of its rules: the axis has
     * their numbers, and not the ones of the left one */
    EXPECT_EQ_INT_STR(0, axes_graph(&def, &series, "line a:200,c:1800;line b:x axis=right;"
                                    "hrule 0.3 axis=right", units, 2), errbuf);
    EXPECT_EQ_DOUBLE(0.0002, def.im.second_axis_scale);
    EXPECT_EQ_DOUBLE(1500.0, rule_item(&def, GF_HRULE)->yrule);
    EXPECT_EQ_INT(0, def.im.no_data);
    reset(&def, &series);

    /* the right axis without unit has the prefixes of the left one, as it was: the ones
     * of what is counted, that has no thousandths */
    static const char *const no_unit[][2] = {{"unit-text", "req/s"}};
    EXPECT_EQ_INT_STR(0, axes_graph(&def, &series, "line a:200,c:1800;"
                                    "line b:0.4 axis=right stats=avg", no_unit, 1), errbuf);
    EXPECT_EQ_STR("[Avg   0.40]", legend_stats(&def));
    reset(&def, &series);
    EXPECT_EQ_INT_STR(0, axes_graph(&def, &series, "line a:200,c:1800;"
                                    "line b:0.4 axis=right stats=avg", NULL, 0), errbuf);
    EXPECT_EQ_STR("[Avg 400.00 m]", legend_stats(&def));
    reset(&def, &series);

    /* a format has the prefix of the unit of its axis, and %S the one of the first value
     * of that axis */
    EXPECT_EQ_INT_STR(0, axes_graph(&def, &series,
                                    "line a:200,c:1800 stats=avg stats-format=%.1lf%Sreq;"
                                    "line b:0.4,d:0.0004 axis=right stats=avg stats-format=%.1lf%Ss",
                                    units, 2), errbuf);
    EXPECT_EQ_STR("[Avg 200.0 req][Avg 1800.0 req][Avg 400.0ms][Avg 0.4ms]", legend_stats(&def));
    reset(&def, &series);

    /* the labels of the right axis have its unit, and the place of the widest one */
    static const char *const wide[][2] = {{"right-axis-unit-text", "milliseconds"},
                                          {"right-axis-unit-prefixes", "none"}};
    static const char *const narrow[][2] = {{"right-axis", "1:0"}};
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(cache);
    int chars[2] = {0, 0};
    for (size_t i = 0; i < 2; i++) {
        EXPECT_EQ_INT_STR(0, resolve(&def, &series, i == 0 ? "line a:200,c:1800;line b:400 axis=right"
                                                           : "line a:200,c:1800", NULL), errbuf);
        CHECK_ZERO(graph_def_set(&def, i == 0 ? wide[0][0] : narrow[0][0],
                                 i == 0 ? wide[0][1] : narrow[0][1], errbuf));
        if (i == 0)
            CHECK_ZERO(graph_def_set(&def, wide[1][0], wide[1][1], errbuf));
        CHECK_ZERO(graph_def_check(&def, errbuf));
        EXPECT_EQ_INT_STR(0, graph_def_build(&def, &series, errbuf), errbuf);
        xvg_surface_t *surface = graph_def_draw(&def, cache, false, errbuf);
        CHECK_NOT_NULL(surface);
        xvg_surface_destroy(surface);
        chars[i] = graph_left_labels_length(&def.im, cache);
        reset(&def, &series);
    }
    if (chars[1] > 0) {
        OK(chars[0] >= 16);     /* 400 milliseconds */
        OK(chars[1] < 10);      /* 1.5 k */
    }
    xvg_font_face_cache_destroy(cache);

    return 0;
}

/* The grid of time of a template, that is a map, is the one of the value of a program:
 * it is drawn the same, and it has its checks */
DEF_TEST(time_grid_map)
{
    const graph_source_t source = {.query = fake_query};
    static const char *const same[][2] = {{"x-grid", "MINUTE:10:MINUTE:30:HOUR:1:3600:%H h"}};
    graph_pairs_t params = {0};
    graph_def_t def;
    graph_def_t other;
    graph_series_t series = {0};
    graph_series_t other_series;

    graph_def_init(&def);
    CHECK_ZERO(graph_def_parse(&def, "start: 1700000000\nend: 1700003600\n"
                                      "timeseries:\n  axis:\n    bottom:\n      grid:\n"
                                      "        lines: 10m\n        major: 30m\n"
                                      "        labels: 1h\n        span: 1h\n"
                                      "        format: \"%H h\"\n"
                                      "  draw:\n    - line: \"a:1\"\n", &params, errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_check(&def, errbuf), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_resolve(&def, &source, &series, errbuf), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT_STR(0, resolve_with(&other, &other_series, "line a:1", same, 1), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&other, &other_series), errbuf);
    const xlab_t *map = &def.im.xlab_user;
    const xlab_t *value = &other.im.xlab_user;
    EXPECT_EQ_INT(value->gridtm, map->gridtm);
    EXPECT_EQ_INT((int)value->gridst, (int)map->gridst);
    EXPECT_EQ_INT(value->mgridtm, map->mgridtm);
    EXPECT_EQ_INT((int)value->mgridst, (int)map->mgridst);
    EXPECT_EQ_INT(value->labtm, map->labtm);
    EXPECT_EQ_INT((int)value->labst, (int)map->labst);
    EXPECT_EQ_INT((int)value->precis, (int)map->precis);
    EXPECT_EQ_STR(value->stst, map->stst);
    EXPECT_EQ_DOUBLE(value->minsec, map->minsec);
    EXPECT_EQ_INT(other.im.draw_x_grid, def.im.draw_x_grid);
    reset(&def, &series);
    reset(&other, &other_series);

    /* it can not have more lines than pixels, as the other */
    graph_def_init(&def);
    series = (graph_series_t){0};
    CHECK_ZERO(graph_def_parse(&def, "start: 1700000000\nend: 1700003600\n"
                                      "timeseries:\n  axis:\n    bottom:\n      grid:\n"
                                      "        lines: 1s\n        labels: 10m\n"
                                      "        format: \"%H:%M\"\n"
                                      "  draw:\n    - line: \"a:1\"\n", &params, errbuf));
    EXPECT_EQ_INT_STR(0, graph_def_check(&def, errbuf), errbuf);
    EXPECT_EQ_INT(-1, graph_def_resolve(&def, &source, &series, errbuf));
    EXPECT_EQ_STR("the grid of the bottom axis, every 1 seconds, has more lines than the "
                  "600 pixels of the graph", errbuf);
    reset(&def, &series);

    /* in a heatmap and in a state timeline */
    EXPECT_EQ_INT_STR(0, heatmap(&def, &series, "a:1,b:2", "name",
                                 "  axis:\n    bottom:\n      grid:\n        lines: 10m\n"
                                 "        labels: 30m\n        format: \"%H:%M\"\n"), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_INT(TMT_MINUTE, def.im.xlab_user.labtm);
    EXPECT_EQ_INT(30, (int)def.im.xlab_user.labst);
    reset(&def, &series);

    return 0;
}

/* The axis of the dates of a formatter timestamp. Its limits were the round numbers of
 * a value of the size of 1700000000, that are of years: the dates of an hour were a flat
 * line from 2017 to 2027. They are the ones of the values, and the lines of the grid are
 * at times of the clock. */
DEF_TEST(timestamp_axis)
{
    static const char *const dates[][2] = {{"left-axis-formatter", "timestamp"}};
    static const char *const both[][2] = {{"left-axis-formatter", "timestamp"},
                                          {"alt-autoscale", "true"}};
    static const char *const top[][2] = {{"left-axis-formatter", "timestamp"},
                                         {"alt-autoscale-max", "true"}};
    static const char *const bottom[][2] = {{"left-axis-formatter", "timestamp"},
                                            {"alt-autoscale-min", "true"}};
    static const char *const number[][2] = {{"left-axis-formatter", "numeric"}};
    static const char *const duration[][2] = {{"left-axis-formatter", "duration"}};
    const double first = 1700000000;
    const double last = 1700003600;
    graph_def_t def;
    graph_series_t series;

    /* an hour: a tenth of it more at both sides, and a line every ten minutes */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1700000000,b:1700003600", dates, 1),
                      errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(first - 360, def.im.minval);
    EXPECT_EQ_DOUBLE(last + 360, def.im.maxval);
    EXPECT_EQ_DOUBLE(600.0, def.im.ygrid_scale.gridstep);
    OK(def.im.ygrid_scale.labfact >= 1);
    reset(&def, &series);
    /* the alternative scale is the same one: without its least amplitude, of months */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1700000000,b:1700003600", both, 2),
                      errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(first - 360, def.im.minval);
    EXPECT_EQ_DOUBLE(last + 360, def.im.maxval);
    reset(&def, &series);
    /* and the ones of a limit have the margin at it */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1700000000,b:1700003600", top, 2),
                      errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(first, def.im.minval);
    EXPECT_EQ_DOUBLE(last + 360, def.im.maxval);
    reset(&def, &series);
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1700000000,b:1700003600", bottom, 2),
                      errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(first - 360, def.im.minval);
    EXPECT_EQ_DOUBLE(last, def.im.maxval);
    reset(&def, &series);

    /* the numbers and the durations are as they were: round limits of their size */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1700000000,b:1700003600", number, 1),
                      errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    OK(def.im.minval <= 1.6e9);
    OK(def.im.maxval >= 1.8e9);
    reset(&def, &series);
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1700000000,b:1700003600", duration, 1),
                      errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    OK(def.im.minval <= 1.6e9);
    reset(&def, &series);

    /* the steps of the grid: seconds, minutes, hours and days, a dozen lines at most */
    static const struct { const char *elem; double step; } steps[] = {
        {"line a:1700000000,b:1700000010", 1}, {"line a:1700000000,b:1700000060", 10},
        {"line a:1700000000,b:1700000300", 30}, {"line a:1700000000,b:1700003600", 600},
        {"line a:1700000000,b:1700021600", 3600}, {"line a:1700000000,b:1700086400", 10800},
        {"line a:1700000000,b:1700172800", 21600}, {"line a:1700000000,b:1700604800", 86400},
        {"line a:1700000000,b:1702592000", 604800},
        /* more than some months: days by 1, 2 or 5 by a power of ten */
        {"line a:1700000000,b:1731536000", 50 * 86400.0},
        {"line a:1000000000,b:1700000000", 1000 * 86400.0},
        /* and less than some seconds, the same of seconds */
        {"line a:1700000000,b:1700000002", 0.2}, {"line a:1700000000.1,b:1700000000.2", 0.01},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(steps); i++) {
        EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, steps[i].elem, dates, 1), errbuf);
        EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
        OK1(fabs(def.im.ygrid_scale.gridstep - steps[i].step) <= 1e-9 * steps[i].step,
            steps[i].elem);
        /* a dozen, with the error of the range of dates that are near */
        double lines = (def.im.maxval - def.im.minval) / def.im.ygrid_scale.gridstep;
        OK1((lines >= 4) && (lines <= 12.01), steps[i].elem);
        reset(&def, &series);
    }

    /* the dates in milliseconds: the lines are of the same times */
    static const char *const ms[][2] = {{"left-axis-formatter", "timestamp"},
                                        {"unit", "milliseconds"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1700000000000,b:1700003600000", ms, 2),
                      errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(600000.0, def.im.ygrid_scale.gridstep);
    EXPECT_EQ_DOUBLE(first * 1000 - 360000, def.im.minval);
    reset(&def, &series);

    /* a date that does not change has the time of the graph around it: a hundredth of
     * its value, as the one of a number, was half a year */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1700001800", dates, 1), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(first - 360, def.im.minval);
    EXPECT_EQ_DOUBLE(last + 360, def.im.maxval);
    EXPECT_EQ_DOUBLE(600.0, def.im.ygrid_scale.gridstep);
    reset(&def, &series);
    /* at the side of the limit that was not set */
    static const char *const from[][2] = {{"left-axis-formatter", "timestamp"},
                                          {"lower-limit", "1700001800"}, {"rigid", "true"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1700001800", from, 3), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(1700001800.0, def.im.minval);
    EXPECT_EQ_DOUBLE(1700001800.0 + 3600, def.im.maxval);
    reset(&def, &series);
    /* the number that does not change is as it was */
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1700001800", number, 1), errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    OK(def.im.maxval - def.im.minval > 1e6);
    reset(&def, &series);

    /* the limits and the grid that are set are the ones of the axis */
    static const char *const limits[][2] = {{"left-axis-formatter", "timestamp"},
                                            {"lower-limit", "1699999000"},
                                            {"upper-limit", "1700005000"}, {"rigid", "true"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1700000000,b:1700003600", limits, 4),
                      errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(1699999000.0, def.im.minval);
    EXPECT_EQ_DOUBLE(1700005000.0, def.im.maxval);
    EXPECT_EQ_DOUBLE(600.0, def.im.ygrid_scale.gridstep);
    reset(&def, &series);
    static const char *const grid[][2] = {{"left-axis-formatter", "timestamp"},
                                          {"y-grid", "900:2"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1700000000,b:1700003600", grid, 2),
                      errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(900.0, def.im.ygrid_scale.gridstep);
    EXPECT_EQ_INT(2, def.im.ygrid_scale.labfact);
    reset(&def, &series);
    /* and the other grid, of the powers of ten of the range, if it is asked for */
    static const char *const alt[][2] = {{"left-axis-formatter", "timestamp"},
                                         {"alt-y-grid", "true"}};
    EXPECT_EQ_INT_STR(0, resolve_with(&def, &series, "line a:1700000000,b:1700003600", alt, 2),
                      errbuf);
    EXPECT_EQ_INT_STR(0, draw(&def, &series), errbuf);
    EXPECT_EQ_DOUBLE(200.0, def.im.ygrid_scale.gridstep);     /* a label every 1000 */
    EXPECT_EQ_INT(5, def.im.ygrid_scale.labfact);
    EXPECT_EQ_DOUBLE(first - 360, def.im.minval);
    reset(&def, &series);

    return 0;
}

int main(void)
{
    RUN_TEST(resolve);
    RUN_TEST(legends);
    RUN_TEST(colors);
    RUN_TEST(stacks);
    RUN_TEST(area_border);
    RUN_TEST(heatmap);
    RUN_TEST(state_timeline);
    RUN_TEST(time_grid_out_of_range);
    RUN_TEST(axis);
    RUN_TEST(render_modes);
    RUN_TEST(week_format);
    RUN_TEST(time_grid_lines);
    RUN_TEST(request_limits);
    RUN_TEST(review_medium);
    RUN_TEST(review_low);
    RUN_TEST(log_axis_format);
    RUN_TEST(clip);
    RUN_TEST(axis_labels_width);
    RUN_TEST(draw_again);
    RUN_TEST(locale);
    RUN_TEST(many_series);
    RUN_TEST(public_api);
    RUN_TEST(locale_categories);
    RUN_TEST(utf8_cut);
    RUN_TEST(axis_details);
    RUN_TEST(title);
    RUN_TEST(legend_side);
    RUN_TEST(stats_names);
    RUN_TEST(stats);
    RUN_TEST(no_data);
    RUN_TEST(utc);
    RUN_TEST(build_again);
    RUN_TEST(limits);
    RUN_TEST(check_after_draw);
    RUN_TEST(hrule_legend);
    RUN_TEST(heatmap_check_again);
    RUN_TEST(area_zero);
    RUN_TEST(axis_no_prefix);
    RUN_TEST(alt_autoscale);
    RUN_TEST(numbers);
    RUN_TEST(time_grid_dst);
    RUN_TEST(extremes);
    RUN_TEST(resolve_again);
    RUN_TEST(build_misuse);
    RUN_TEST(alt_grid_width);
    RUN_TEST(legend_params);
    RUN_TEST(local_steps);
    RUN_TEST(milliseconds);
    RUN_TEST(drawing);
    RUN_TEST(api);
    RUN_TEST(api_load);
    RUN_TEST(heatmap_joined);
    RUN_TEST(states_narrow);
    RUN_TEST(axis_less_than_one);
    RUN_TEST(time_grid_hours);
    RUN_TEST(stats_width);
    RUN_TEST(log_labels_width);
    RUN_TEST(full_size_rules);
    RUN_TEST(legend_rows_half);
    RUN_TEST(full_size_error);
    RUN_TEST(row_names_width);
    RUN_TEST(axis_added_label);
    RUN_TEST(cumulative_notice);
    RUN_TEST(stats_unit_utf8);
    RUN_TEST(duration_parts);
    RUN_TEST(color_keys);
    RUN_TEST(unit_seconds);
    RUN_TEST(duration_seconds);
    RUN_TEST(unit_milliseconds);
    RUN_TEST(unit_ratio);
    RUN_TEST(unit_prefixes);
    RUN_TEST(right_axis);
    RUN_TEST(time_grid_map);
    RUN_TEST(timestamp_axis);

    END_TEST;
}
