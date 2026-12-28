// SPDX-License-Identifier: GPL-2.0-only

/* Without memory the functions of the API give an error with its reason, and what they had is
 * released (the leaks and the wrong accesses are found with the address sanitizer). A graph
 * without one of its parts, as the title or a series, is not a graph with less things: it is
 * an error. Every allocation fails once, alone and with all the ones after it.
 *
 * The images are SVG: the memory for the pixels is of the tests of libxvg. */

#include "ncollectd.h"
#include "libgraph/build.h"
#include "libutils/common.h"
#include "libtest/alloc.h"
#include "libtest/font.h"
#include "libtest/testing.h"

#define HASH_INIT 1469598103934665603u

static char errbuf[GRAPH_ERROR_SIZE];

static char font_path[] = "/tmp/ncollectd-graph-test-XXXXXX";

/* The query is a number of series, of the hosts h0, h1 ... The values are of the test, and
 * they do not fail. */
static mql_value_t *query_series(__attribute__((unused)) void *data, const graph_query_t *query,
                                 char *err)
{
    long paused = test_alloc_pause();
    mql_value_t *value = mql_value_series();
    size_t num = (size_t)(query->end - query->start) / query->step + 1;
    long series = atol(query->query);
    for (long n = 0; n < series; n++) {
        char host[32];
        ssnprintf(host, sizeof(host), "h%ld", n);
        mql_timeseries_t *ts = calloc(1, sizeof(*ts));
        ts->name = strdup("metric");
        label_set_add(&ts->labels, true, "host", host);
        ts->num = num;
        ts->value = calloc(num, sizeof(double));
        ts->valid = mql_bitmap_alloc(num);
        for (size_t i = 0; i < num; i++) {
            ts->value[i] = (double)((i / 8 + (size_t)n) % 5);
            if (i % 50 != 49)
                mql_bitmap_set(ts->valid, i);
        }
        mql_timeseries_set_append(&value->series, ts);
    }
    err[0] = '\0';
    test_alloc_resume(paused);
    return value;
}

static void add_hash(void *closure, void *data, int size)
{
    uint64_t *hash = closure;
    for (int i = 0; i < size; i++)
        *hash = (*hash ^ ((const unsigned char *)data)[i]) * 1099511628211u;
}

static bool draw(graph_t *graph, xvg_font_face_cache_t *fonts, uint64_t *hash)
{
    const graph_source_t source = {.query = query_series};

    if ((graph_resolve(graph, &source, errbuf) != 0) || (graph_build(graph, errbuf) != 0))
        return false;
    xvg_surface_t *surface = graph_draw(graph, fonts, errbuf);
    if (surface == NULL)
        return false;
    /* the document is of libxvg, and it only says that it failed */
    long paused = test_alloc_pause();
    bool written = xvg_surface_write_to_svg_stream(surface, add_hash, hash);
    test_alloc_resume(paused);
    xvg_surface_destroy(surface);
    return written;
}

/* From the text of a template to its image, whose hash is added. The fonts are not loaded. */
static bool draw_template(const char *text, uint64_t *hash, uint64_t expected)
{
    long paused = test_alloc_pause();
    xvg_font_face_cache_t *fonts = xvg_font_face_cache_create();
    xvg_font_face_cache_load_file(fonts, font_path);
    test_alloc_resume(paused);

    errbuf[0] = '\0';
    bool done = false;
    graph_t *graph = NULL;
    graph_template_t *tpl = graph_template_parse(text, errbuf);
    if (tpl != NULL) {
        graph_view_t view = GRAPH_VIEW_INIT;
        view.svg = true;
        graph = graph_new(tpl, &view, errbuf);
    }
    if (graph != NULL)
        done = draw(graph, fonts, hash);

    /* after the error the same graph can be drawn */
    paused = test_alloc_pause();
    if ((graph != NULL) && !done) {
        char error[GRAPH_ERROR_SIZE];
        sstrncpy(error, errbuf, sizeof(error));
        uint64_t again = HASH_INIT;
        if (!draw(graph, fonts, &again) || (again != expected)) {
            printf("after '%s' the graph is not the same: '%s'\n", error, errbuf);
            sstrncpy(error, "", sizeof(error));
        }
        sstrncpy(errbuf, error, sizeof(errbuf));
    }
    test_alloc_resume(paused);

    graph_free(graph);
    graph_template_free(tpl);
    xvg_font_face_cache_destroy(fonts);
    return done;
}

/* Without some allocations the image is the same, as the ones of the glyphs that are only
 * measured. Returns the number of errors, or -1 if a try was wrong. */
static long try_all(const char *text, bool more)
{
    uint64_t expected = HASH_INIT;
    if (!draw_template(text, &expected, 0)) {
        printf("with memory: '%s'\n", errbuf);
        return -1;
    }

    long errors = 0;
    for (long n = 1;; n++) {
        uint64_t hash = HASH_INIT;
        test_alloc_fail(n, more);
        bool done = draw_template(text, &hash, expected);
        bool failed = test_alloc_restore();
        if (done && (hash != expected)) {
            printf("allocation %ld: there is no error, and the image is not the same\n", n);
            return -1;
        }
        if (!done && (!failed || (strstr(errbuf, "memory") == NULL))) {
            printf("allocation %ld: the error is '%s'\n", n, errbuf);
            return -1;
        }
        if (!failed)
            return errors;
        if (!done)
            errors++;
    }
}

#define TRY_ALL(text)                    \
    do {                                 \
        OK(try_all(text, false) > 0);    \
        OK(try_all(text, true) > 0);     \
    } while (0)

#define VIEW "start: '1700000000'\nend: '1700003600'\n"

static const char timeseries_template[] =
    VIEW
    "width: 200\n"
    "height: 80\n"
    "title: ${what} of the servers of the ${place}, a title with more than two lines\n"
    "watermark: test\n"
    "params:\n"
    "  what: Load\n"
    "  place: house\n"
    "  hosts:\n"
    "    - web\n"
    "    - db\n"
    "timeseries:\n"
    "  axis:\n"
    "    left:\n"
    "      label: ${what}\n"
    "      unit: bytes\n"
    "    right:\n"
    "      label: right\n"
    "      factor: 2\n"
    "  legend:\n"
    "    stats:\n"
    "      - min\n"
    "      - max\n"
    "  colors:\n"
    "    h1: red\n"
    "  draw:\n"
    "    - area: 3\n"
    "      stack: s\n"
    "      legend: '{{host}}'\n"
    "    - line: 2\n"
    "      dashed: true\n"
    "      legend: 'line {{host}}'\n"
    "    - tick: 1\n"
    "    - band: '1:2'\n"
    "    - hrule: 3\n"
    "      legend: limit\n"
    "    - vrule: '1700001000'\n"
    "      legend: start\n"
    "    - comment: only ${hosts}\n";

/* The size is the one of the image */
static const char full_size_template[] =
    VIEW
    "full-size-mode: true\n"
    "width: 400\n"
    "height: 200\n"
    "title: Load\n"
    "timeseries:\n"
    "  legend:\n"
    "    position: right\n"
    "  draw:\n"
    "    - line: 3\n"
    "    - hrule: 4000\n"
    "      legend: out of the graph\n";

DEF_TEST(timeseries)
{
    TRY_ALL(timeseries_template);
    TRY_ALL(full_size_template);

    return 0;
}

static const char heatmap_template[] =
    VIEW
    "width: 200\n"
    "height: 80\n"
    "title: Values\n"
    "heatmap:\n"
    "  query: 4\n"
    "  buckets:\n"
    "    count: 5\n";

static const char heatmap_labels_template[] =
    VIEW
    "width: 200\n"
    "height: 80\n"
    "heatmap:\n"
    "  query: 4\n"
    "  buckets:\n"
    "    label: host\n";

DEF_TEST(heatmap)
{
    TRY_ALL(heatmap_template);
    TRY_ALL(heatmap_labels_template);

    return 0;
}

static const char states_template[] =
    VIEW
    "width: 200\n"
    "height: 80\n"
    "title: States\n"
    "state-timeline:\n"
    "  query: 3\n"
    "  state:\n"
    "    values:\n"
    "      0: down\n"
    "      1: up\n"
    "      2: other\n"
    "    order:\n"
    "      - up\n"
    "  colors:\n"
    "    up: green\n"
    "  rows:\n"
    "    legend: 'host {{host}}'\n";

DEF_TEST(state_timeline)
{
    TRY_ALL(states_template);

    return 0;
}

int main(void)
{
    /* the family is the first one that libgraph looks for */
    int fd = mkstemp(font_path);
    if ((fd < 0) || (close(fd) != 0) || (test_font_write(font_path, "DejaVu Sans Mono") != 0)) {
        printf("cannot write the font of the tests in %s: %s\n", font_path, STRERRNO);
        return 1;
    }

    RUN_TEST(timeseries);
    RUN_TEST(heatmap);
    RUN_TEST(state_timeline);

    unlink(font_path);

    END_TEST;
}
