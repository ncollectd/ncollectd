// SPDX-License-Identifier: GPL-2.0-only

#include "ncollectd.h"
#include "libutils/common.h"
#include "libgraph/parsetime.h"
#include "libgraph/template.h"
#include "libgraph/internal.h"
#include "libtest/testing.h"

#include <sys/stat.h>

/* A time of seconds in the milliseconds of libgraph */
#define S(seconds) ((int64_t)(seconds) * 1000)

/* The date in UTC of a time in milliseconds */
static struct tm *utc_tm(graph_ms_t ms, struct tm *tm)
{
    time_t seconds = (time_t)(ms >= 0 ? ms / 1000 : -((-ms + 999) / 1000));
    return gmtime_r(&seconds, tm);
}

static char errbuf[GRAPH_ERROR_SIZE];

/* Parse a template, with a param if name is not NULL: the values separated by
 * commas are given as the ones of a parameter that is several times */
static int parse(graph_def_t *def, const char *text, const char *name, const char *value)
{
    graph_pairs_t params = {0};
    graph_def_init(def);
    for (const char *p = value; (name != NULL) && (p != NULL); ) {
        char one[256];
        size_t len = strcspn(p, ",");
        sstrnncpy(one, sizeof(one), p, len);
        graph_pairs_add(&params, name, one);
        p = p[len] == ',' ? p + len + 1 : NULL;
    }
    int status = graph_def_parse(def, text, &params, errbuf);
    if (status == 0)
        status = graph_def_check(def, errbuf);
    graph_pairs_reset(&params);
    return status;
}

/* Parse a template that has to fail, with that text in the message */
static bool fails_with(const char *text, const char *message)
{
    graph_def_t def;
    int status = parse(&def, text, NULL, NULL);
    graph_def_reset(&def);
    bool ok = (status != 0) && (strstr(errbuf, message) != NULL);
    if (!ok)
        printf("# status %d, message: %s\n", status, errbuf);
    return ok;
}

/* A template that is parsed without errors */
static bool parses(const char *text)
{
    graph_def_t def;
    int status = parse(&def, text, NULL, NULL);
    if (status != 0)
        printf("# %s\n", errbuf);
    graph_def_reset(&def);
    return status == 0;
}

/* The query of a template with that param */
static bool query_is(const char *param, const char *value, const char *query, const char *expected)
{
    char text[1024];
    if (strchr(query, '\n') == NULL) {
        snprintf(text, sizeof(text), "params:\n%stimeseries:\n  draw:\n    - line: %s\n", param,
                 query);
    } else {
        /* a query of several lines is a literal block, without the last line break */
        int len = snprintf(text, sizeof(text), "params:\n%stimeseries:\n  draw:\n    - line: |-\n",
                           param);
        for (const char *line = query; line != NULL; ) {
            size_t size = strcspn(line, "\n");
            len += snprintf(text + len, sizeof(text) - (size_t)len, "        %.*s\n", (int)size,
                            line);
            line = line[size] == '\n' ? line + size + 1 : NULL;
        }
    }
    graph_def_t def;
    int status = parse(&def, text, value != NULL ? "p" : NULL, value);
    bool ok = expected == NULL ? status != 0
                               : (status == 0) && (strcmp(def.elems[0].value, expected) == 0);
    if (!ok)
        printf("# status %d: %s\n", status, status != 0 ? errbuf : def.elems[0].value);
    graph_def_reset(&def);
    return ok;
}

DEF_TEST(template)
{
    static const char *const texts[] = {
        "title: Load of ${host} $${x}\n"
        "width: 800\n"
        "params:\n"
        "  host: web1\n"
        "theme:\n"
        "  colors:\n"
        "    canvas: black\n"
        "  fonts:\n"
        "    title: 20\n"
        "    default: 7\n"
        "timeseries:\n"
        "  axis:\n"
        "    left:\n"
        "      label: processes\n"
        "      unit: bytes\n"
        "      min: 1\n"
        "      rigid: true\n"
        "      scale: log\n"
        "  legend:\n"
        "    position: right\n"
        "    stats:\n"
        "      - avg\n"
        "  palette:\n"
        "    - red\n"
        "    - \"#00f\"\n"
        "  colors:\n"
        "    web2: red\n"
        "  draw:\n"
        "    - area: load{hostname=${host:quote}}\n"
        "      stack: load\n"
        "      legend: \"{{hostname}}\"\n"
        "      stats: min last\n"
        "      colors:\n"
        "        db1: 00ff00\n"
        "    - hrule: 10\n"
        "    - band:\n"
        "        min: 80\n",

        "{\"title\": \"Load of ${host} $${x}\", \"width\": 800, \"params\": {\"host\": \"web1\"},"
        " \"theme\": {\"colors\": {\"canvas\": \"black\"}, \"fonts\": {\"title\": 20,"
        " \"default\": 7}}, \"timeseries\": {\"axis\": {\"left\": {\"label\": \"processes\","
        " \"unit\": \"bytes\", \"min\": 1, \"rigid\": true, \"scale\": \"log\"}},"
        " \"legend\": {\"position\": \"right\", \"stats\": [\"avg\"]},"
        " \"palette\": [\"red\", \"#00f\"], \"colors\": {\"web2\": \"red\"}, \"draw\": ["
        " {\"area\": \"load{hostname=${host:quote}}\", \"stack\": \"load\","
        "  \"legend\": \"{{hostname}}\", \"stats\": [\"min\", \"last\"],"
        "  \"colors\": {\"db1\": \"00ff00\"}}, {\"hrule\": 10}, {\"band\": {\"min\": 80}}]}}"
    };

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(texts); i++) {
        graph_def_t def;
        EXPECT_EQ_INT(0, parse(&def, texts[i], "host", "db1"));

        EXPECT_EQ_STR("Load of db1 ${x}", def.im.title);
        EXPECT_EQ_INT(800, (int)def.im.xsize);
        EXPECT_EQ_STR("processes", def.im.ylegend);
        EXPECT_EQ_STR("B", def.im.unit);
        EXPECT_EQ_INT(1024, (int)def.im.base);
        EXPECT_EQ_DOUBLE(1.0, def.im.minval_set);
        EXPECT_EQ_INT(1, def.im.rigid);
        EXPECT_EQ_INT(1, def.im.logarithmic);
        EXPECT_EQ_INT(GRAPH_EAST, def.im.legendposition);
        EXPECT_EQ_STR("avg", def.consolidation);
        /* the default font does not depend on its position */
        EXPECT_EQ_DOUBLE(20.0, def.im.text_prop[TEXT_PROP_TITLE].size);
        EXPECT_EQ_DOUBLE(7.0, def.im.text_prop[TEXT_PROP_AXIS].size);
        EXPECT_EQ_INT(1 << GRAPH_CF_AVERAGE, (int)def.stats);
        EXPECT_EQ_INT(2, (int)def.palette.num);
        EXPECT_EQ_DOUBLE(1.0, def.palette.ptr[1].b);
        EXPECT_EQ_STR("red", graph_pairs_get(&def.colors, "web2"));
        EXPECT_EQ_DOUBLE(0.0, def.im.graph_col[GRC_CANVAS].r);
        EXPECT_EQ_INT(3, (int)def.elems_num);
        EXPECT_EQ_INT(GRAPH_ELEM_AREA, def.elems[0].type);
        EXPECT_EQ_STR("load{hostname=\"db1\"}", def.elems[0].value);
        EXPECT_EQ_STR("{{hostname}}", def.elems[0].legend);
        EXPECT_EQ_STR("load", def.elems[0].stack);
        EXPECT_EQ_INT((1 << GRAPH_CF_MINIMUM) | (1 << GRAPH_CF_LAST), (int)def.elems[0].stats);
        EXPECT_EQ_STR("00ff00", graph_pairs_get(&def.elems[0].colors, "db1"));
        EXPECT_EQ_INT(GRAPH_ELEM_HRULE, def.elems[1].type);
        EXPECT_EQ_STR("10", def.elems[1].value);
        EXPECT_EQ_INT(GRAPH_ELEM_BAND, def.elems[2].type);
        EXPECT_EQ_STR("80:", def.elems[2].value);

        /* what is set later is what is used */
        EXPECT_EQ_INT(0, graph_def_set(&def, "title", "other", errbuf));
        EXPECT_EQ_INT(0, graph_def_set(&def, "rigid", "false", errbuf));
        EXPECT_EQ_INT(0, graph_def_set(&def, "palette", "blues", errbuf));
        EXPECT_EQ_STR("other", def.im.title);
        EXPECT_EQ_INT(0, def.im.rigid);
        OK(def.palette.scale);

        graph_def_reset(&def);
    }

    return 0;
}

#define DRAW(elem) "timeseries:\n  draw:\n    - " elem

DEF_TEST(errors)
{
    OK(fails_with("titel: x\n", "unknown key 'titel'"));
    OK(fails_with("width: big\n", "width: invalid value 'big'"));
    OK(fails_with("- a\n", "has to be a map"));
    OK(fails_with("title: x\n", "has no type of graph"));
    OK(fails_with("timeseries:\n  slope-mode: true\n", "nothing to draw"));
    OK(fails_with("timeseries:\n  heat: 1\n", "unknown key 'heat' in timeseries"));
    OK(fails_with("timeseries:\n  axis:\n    left:\n      mix: 1\n",
                  "unknown key 'mix' in timeseries.axis.left"));
    OK(fails_with("timeseries:\n  axis: 1\n", "timeseries.axis has to be a map"));
    OK(fails_with("draw:\n  - line: a\n", "'draw' has to be inside 'timeseries'"));
    /* the keys of the other type of graph, out of it */
    OK(fails_with("palette: red\nheatmap:\n  query: m\n",
                  "the palette of a heatmap is 'color.palette' inside 'heatmap'"));
    OK(fails_with("consolidation: max\nheatmap:\n  query: m\n",
                  "'consolidation' has to be inside 'heatmap'"));
    OK(fails_with("buckets:\n  count: 5\nheatmap:\n  query: m\n",
                  "'buckets' has to be inside 'heatmap'"));
    OK(fails_with("draw:\n  - line: a\nheatmap:\n  query: m\n",
                  "'draw' is of 'timeseries', a heatmap has not it"));
    OK(fails_with("buckets:\n  count: 5\n" DRAW("line: a\n"),
                  "'buckets' is of 'heatmap', a graph of time series has not it"));
    OK(fails_with("other: 5\n" DRAW("line: a\n"), "unknown key 'other'"));
    /* the fonts say what is wrong */
    OK(fails_with("theme:\n  fonts:\n    nopart: 10\n" DRAW("line: a\n"),
                  "unknown part 'nopart', the parts with font are: default title"));
    OK(fails_with("theme:\n  fonts:\n    title: 300\n" DRAW("line: a\n"),
                  "invalid font '300' of 'title': it is SIZE or SIZE:NAME"));
    OK(fails_with("theme:\n  fonts:\n    title: big\n" DRAW("line: a\n"),
                  "invalid font 'big' of 'title'"));
    /* a name that is empty was not used, without error */
    OK(fails_with("theme:\n  fonts:\n    title: \"10:\"\n" DRAW("line: a\n"),
                  "invalid font '10:' of 'title'"));
    /* a template is a map, also in JSON */
    OK(fails_with("[1, 2]", "has to be a map"));
    OK(fails_with("timeseries: a\nheatmap: b\n", "only one type"));
    OK(fails_with("dashboard:\n  query: a\n", "not implemented yet"));
    OK(fails_with("state-timeline:\n  palette: red\n", "the state timeline has no 'query'"));
    OK(fails_with("state-timeline:\n  query: \"\"\n", "'query' is empty"));
    OK(fails_with("state-timeline:\n  query: a\n  state:\n    label: \"\"\n",
                  "the label of the states is empty"));
    OK(fails_with("state-timeline:\n  query: a\n  rows:\n    height: 2\n",
                  "state-timeline.rows.height: invalid value '2'"));
    OK(fails_with("state-timeline:\n  query: a\n  draw: 1\n",
                  "unknown key 'draw' in state-timeline"));
    OK(fails_with("rows:\n  height: 1\nstate-timeline:\n  query: a\n",
                  "'rows' has to be inside 'state-timeline'"));
    OK(fails_with("buckets:\n  count: 5\nstate-timeline:\n  query: a\n",
                  "'buckets' is of 'heatmap', a state timeline has not it"));
    OK(fails_with("rows:\n  height: 1\n" DRAW("line: a\n"),
                  "'rows' is of 'state-timeline', a graph of time series has not it"));
    OK(fails_with("output: /tmp/x\n" DRAW("line: a\n"), "unknown key 'output'"));
    OK(fails_with("title: x\ntitle: y\n" DRAW("line: a\n"), "'title' is repeated"));
    /* a key with dots is not another name of the one in the maps, that would be twice */
    OK(fails_with("timeseries:\n  axis.left.min: 1\n  axis:\n    left:\n      min: 2\n"
                  "  draw:\n    - line: a\n",
                  "unknown key 'axis.left.min' in timeseries: the keys inside others are in maps"));
    OK(fails_with("timeseries.title: x\n" DRAW("line: a\n"), "unknown key 'timeseries.title'"));
    /* the name of a part that is not known is cut in the message */
    char theme[2048];
    char part[1101];
    memset(part, 'a', sizeof(part) - 1);
    part[sizeof(part) - 1] = '\0';
    ssnprintf(theme, sizeof(theme), "theme:\n  colors:\n    %s: red\n" DRAW("line: a\n"), part);
    OK(fails_with(theme, "the parts with color are:"));
    OK(fails_with(DRAW("line: a\n      color: red\n      color: blue\n"),
                  "'color' is repeated in timeseries.draw[1]"));
    OK(fails_with("title: ${host}\n" DRAW("line: a\n"),
                  "unknown parameter '${host}': it is not in 'params'"));
    OK(fails_with("params:\n  host:\n" DRAW("line: a\n"), "the template needs a value of: host"));
    OK(fails_with(DRAW("line: a\n      colour: red\n"), "element 1 of draw: unknown option"));
    OK(fails_with(DRAW("legend: a\n"), "has no line"));
    OK(fails_with(DRAW("line: a\n      area: b\n"), "only one is possible"));
    OK(fails_with(DRAW("line: a\n      color: #ff0000\n"), "needs quotes"));
    OK(fails_with(DRAW("line: a\n      colors:\n        x: #ff0000\n"), "needs quotes"));
    OK(fails_with(DRAW("hrule: 1\n      stats: max\n"), "'hrule' has no 'stats'"));
    OK(fails_with(DRAW("hrule: 1\n      colors:\n        a: red\n"), "'hrule' has no 'colors'"));
    OK(fails_with(DRAW("hrule: abc\n"), "has to be a number"));
    OK(fails_with(DRAW("vrule: abc\n"), "element 1 of draw"));
    OK(fails_with(DRAW("band: 3\n"), "MIN:MAX"));
    OK(fails_with(DRAW("band: 3:2\n"), "MIN:MAX"));
    OK(fails_with("timeseries:\n  palette: nothing\n", "the palettes are: default"));
    OK(fails_with("timeseries:\n  axis:\n    left:\n      min: 5\n      max: 2\n"
                  "  draw:\n    - line: a\n", "is not less than"));
    /* a logarithmic axis has no zero: its grid would never end */
    OK(fails_with("timeseries:\n  axis:\n    left:\n      scale: log\n      min: 0\n"
                  "  draw:\n    - line: a\n", "have to be more than zero"));
    OK(fails_with("timeseries:\n  axis:\n    left:\n      scale: log\n      max: -1\n"
                  "  draw:\n    - line: a\n", "have to be more than zero"));
    /* the format of durations is checked, with its width and its precision */
    OK(fails_with("timeseries:\n  axis:\n    left:\n      formatter: duration\n"
                  "      format: \"%Q\"\n  draw:\n    - line: a\n",
                  "invalid format '%Q' of the left axis"));
    OK(fails_with("timeseries:\n  axis:\n    right:\n      factor: 2\n      formatter: duration\n"
                  "      format: \"%999999999s\"\n  draw:\n    - line: a\n",
                  "of the right axis"));
    OK(fails_with("timeseries:\n  axis:\n    left:\n      formatter: duration\n"
                  "      format: \"%.99s\"\n  draw:\n    - line: a\n", "of the left axis"));
    OK(fails_with("utc: maybe\n" DRAW("line: a\n"), "utc: invalid value 'maybe'"));
    /* options of rrdtool that are not of these graphs */
    OK(fails_with("theme:\n  tab-width: 10\n" DRAW("line: a\n"), "unknown key 'tab-width' in theme"));
    OK(fails_with("timeseries:\n  axis:\n    left:\n      gridfit: true\n  draw:\n    - line: a\n",
                  "unknown key 'gridfit' in timeseries.axis.left"));
    OK(fails_with("a: b: c\n", ""));
    OK(fails_with("{\"title\": ", ""));

    graph_def_t def;
    EXPECT_EQ_INT(-1, parse(&def, "params:\n  host: a\n" DRAW("line: a\n"), "other", "x"));
    EXPECT_EQ_STR("the template has no parameter 'other'", errbuf);
    graph_def_reset(&def);

    return 0;
}

DEF_TEST(params)
{
    static const char simple[] = "  p: a\n";
    static const char several[] = "  p:\n    - a\n    - b.c\n";
    static const char needed[] = "  p:\n";

    OK(query_is(simple, NULL, "m{l=${p:quote}}", "m{l=\"a\"}"));
    OK(query_is(simple, "x\"} or y{z=\"", "m{l=${p:quote}}", "m{l=\"x\\\"} or y{z=\\\"\"}"));
    OK(query_is(simple, "a\\", "m{l=${p:quote}}", "m{l=\"a\\\\\"}"));
    OK(query_is(simple, "a.b", "m{l=~${p:regex}}", "m{l=~\"a\\\\.b\"}"));
    /* the plain ones can not change the query */
    OK(query_is(simple, "5m", "m[avg(${p})]", "m[avg(5m)]"));
    OK(query_is(simple, "-0.95", "m * ${p}", "m * -0.95"));
    OK(query_is(simple, "web1", "m{l=\"${p}\"}", "m{l=\"web1\"}"));
    OK(query_is(simple, "x\"} or y", "m{l=\"${p}\"}", NULL));
    OK(query_is(simple, "web-1", "m{l=\"${p}\"}", NULL));
    OK(query_is(simple, "", "m{l=\"${p}\"}", NULL));
    /* inside quotes they would end the string */
    OK(query_is(simple, "a", "m{l=\"${p:quote}\"}", NULL));
    OK(query_is(simple, "a", "m{k='\\'',l=${p:quote}}", "m{k='\\'',l=\"a\"}"));
    OK(query_is(simple, "a", "m{l=${p:other}}", NULL));
    /* the quotes of a comment do not start a string, and in it nothing is replaced */
    OK(query_is(simple, "y\") or secret{k='", "# a \" in a comment\nload{host=\"x${p:quote}\"}",
                NULL));
    OK(query_is(simple, "web1", "# the host's load\nload{host=${p:quote}}",
                "# the host's load\nload{host=\"web1\"}"));
    OK(query_is(simple, "web1", "load{host=${p:quote}} # of ${p}\n* 2",
                "load{host=\"web1\"} # of ${p}\n* 2"));
    OK(query_is(simple, "web1", "load{host=\"#\", h=${p:quote}}",
                "load{host=\"#\", h=\"web1\"}"));
    /* a parameter that is several times has several values: a list, also with one, or
     * a regular expression. quote is a string, of one value. */
    OK(query_is(simple, "a,b", "m{l=${p:quotelist}}", "m{l=(\"a\",\"b\")}"));
    OK(query_is(simple, "a", "m{l=${p:quotelist}}", "m{l=(\"a\")}"));
    OK(query_is(simple, "a,b", "m{l=${p:quote}}", NULL));
    OK(strstr(errbuf, "use ${p:quotelist}") != NULL);
    OK(query_is(simple, "a,b.c", "m{l=~${p:regex}}", "m{l=~\"a|b\\\\.c\"}"));
    OK(query_is(simple, "a,b", "m * ${p}", NULL));
    OK(strstr(errbuf, "use ${p:quotelist}") != NULL);
    OK(query_is(simple, "a\"", "m{l=${p:quotelist}}", "m{l=(\"a\\\"\")}"));
    OK(query_is(simple, "a", "m{l=\"${p:quotelist}\"}", NULL));
    /* and the default can be a list, that the values given replace */
    OK(query_is(several, NULL, "m{l=${p:quotelist}}", "m{l=(\"a\",\"b.c\")}"));
    OK(query_is(several, "x", "m{l=${p:quote}}", "m{l=\"x\"}"));
    OK(query_is(several, "x", "m{l=${p:quotelist}}", "m{l=(\"x\")}"));
    OK(query_is(several, ",", "m{l=${p:quotelist}}", NULL));
    /* a modifier is not empty, and out of the queries the values are text */
    OK(query_is(simple, "a", "m{l=${p:}}", NULL));
    OK(strstr(errbuf, "'${p:}' has no modifier") != NULL);
    OK(fails_with("params:\n  p: a\ntitle: ${p:}\n" DRAW("line: a\n"), "'${p:}' has no modifier"));
    static const char *const modifiers[] = {"quote", "quotelist", "regex"};
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(modifiers); i++) {
        char text[256];
        ssnprintf(text, sizeof(text), "params:\n  p: a\n" DRAW("line: a\n      legend: ${p:%s}\n"),
                  modifiers[i]);
        OK1(fails_with(text, "is only for queries: out of them use ${p}"), modifiers[i]);
        ssnprintf(text, sizeof(text), "params:\n  p: a\ntitle: x ${p:%s}\n" DRAW("line: a\n"),
                  modifiers[i]);
        OK1(fails_with(text, "is only for queries"), modifiers[i]);
    }
    OK(fails_with("params:\n  p: a\n" DRAW("line: m{l=${p:other}}\n"),
                  "it can be quote, quotelist or regex"));
    /* without a default it needs a value */
    OK(query_is(needed, NULL, "m{l=${p:quote}}", NULL));
    OK(query_is(needed, "x", "m{l=${p:quote}}", "m{l=\"x\"}"));
    /* how the values are chosen is not in the template */
    OK(query_is("  p:\n    default: a\n", "a", "m", NULL));
    OK(query_is("  p:\n    - a\n    -\n", "a", "m", NULL));

    OK(fails_with("params:\n  host:\n  range: 1h\n  job:\n" DRAW("line: a\n"),
                  "the template needs a value of: host job"));

    /* the parameters of a template, to show them */
    graph_template_t *tpl = graph_template_parse("title: ${host}\nparams:\n  host:\n"
                                                 "  range: 1h\n  job:\n    - a\n    - b\n"
                                                 DRAW("line: a\n"), errbuf);
    CHECK_NOT_NULL(tpl);
    const graph_params_t *params = graph_template_params(tpl);
    EXPECT_EQ_INT(3, params->num);
    EXPECT_EQ_STR("host", params->ptr[0].name);
    EXPECT_EQ_INT(0, params->ptr[0].values.num);
    EXPECT_EQ_STR("1h", params->ptr[1].values.ptr[0]);
    EXPECT_EQ_INT(2, params->ptr[2].values.num);
    graph_template_free(tpl);
    tpl = graph_template_parse("title: a\n" DRAW("line: a\n"), errbuf);
    CHECK_NOT_NULL(tpl);
    EXPECT_EQ_INT(0, graph_template_params(tpl)->num);
    graph_template_free(tpl);
    OK(graph_template_parse("params: a\n" DRAW("line: a\n"), errbuf) == NULL);
    /* the parameters that are not in params are an error of the template */
    OK(graph_template_parse("title: ${other}\n" DRAW("line: a\n"), errbuf) == NULL);
    EXPECT_EQ_STR("title: unknown parameter '${other}': it is not in 'params'", errbuf);

    /* a definition read again has the parameters of the last template */
    graph_def_t def;
    graph_pairs_t values = {0};
    graph_def_init(&def);
    EXPECT_EQ_INT_STR(0, graph_def_parse(&def, "params:\n  a: 1\n  b: 2\n" DRAW("line: m\n"),
                                         &values, errbuf), errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_parse(&def, "params:\n  c: 3\n" DRAW("line: m\n"),
                                         &values, errbuf), errbuf);
    EXPECT_EQ_INT(1, def.params.num);
    EXPECT_EQ_STR("c", def.params.ptr[0].name);
    EXPECT_EQ_INT_STR(0, graph_def_parse(&def, DRAW("line: m\n"), &values, errbuf), errbuf);
    EXPECT_EQ_INT(0, def.params.num);
    graph_def_reset(&def);

    return 0;
}

DEF_TEST(heatmap)
{
    graph_def_t def;

    EXPECT_EQ_INT(0, parse(&def, "params:\n  job: a\nheatmap:\n"
                                 "  query: m{job=${job:quote}}\n"
                                 "  consolidation: max\n"
                                 "  buckets:\n    label: le\n"
                                 "  color:\n    palette:\n      - red\n      - blue\n"
                                 "    scale: sqrt\n    min: 1\n    max: 50\n    reverse: true\n"
                                 "  cells:\n    gap: 0\n    show-zero: true\n"
                                 "  axis:\n    left:\n      label: Time\n      unit: seconds\n"
                                 "    bottom:\n      grid: none\n"
                                 "  legend:\n    show: false\n", NULL, NULL));
    EXPECT_EQ_INT(GRAPH_TYPE_HEATMAP, def.type);
    EXPECT_EQ_STR("m{job=\"a\"}", def.heatmap.query);
    EXPECT_EQ_STR("le", def.heatmap.label);
    OK(graph_heatmap_cumulative(&def));
    EXPECT_EQ_INT(2, def.heatmap.palette.num);
    EXPECT_EQ_INT(HEATMAP_COLOR_SQRT, def.heatmap.color_scale);
    EXPECT_EQ_DOUBLE(50.0, def.heatmap.color_max);
    EXPECT_EQ_INT(1, def.heatmap.reverse);
    EXPECT_EQ_INT(1, def.heatmap.show_zero);
    EXPECT_EQ_STR("max", def.consolidation);
    EXPECT_EQ_STR("Time", def.im.ylegend);
    /* its query is the one of an element, with the label as legend */
    EXPECT_EQ_INT(1, def.elems_num);
    EXPECT_EQ_STR("{{le}}", def.elems[0].legend);
    graph_def_reset(&def);

    /* the values are counted: there is no label */
    EXPECT_EQ_INT(0, parse(&def, "heatmap:\n  query: m\n  buckets:\n    count: 5\n", NULL, NULL));
    EXPECT_EQ_INT(5, def.heatmap.count);
    OK(!graph_heatmap_cumulative(&def));
    EXPECT_EQ_INT(1, def.heatmap.palette.scale);
    graph_def_reset(&def);

    /* a label that is not le is not cumulative */
    EXPECT_EQ_INT(0, parse(&def, "heatmap:\n  query: m\n  buckets:\n    label: host\n", NULL, NULL));
    OK(!graph_heatmap_cumulative(&def));
    graph_def_reset(&def);

    OK(fails_with("heatmap:\n  buckets:\n    label: le\n", "has no 'query'"));
    OK(fails_with("heatmap:\n  query: m\n  draw:\n    - line: a\n", "unknown key 'draw'"));
    OK(fails_with("heatmap:\n  query: m\ntimeseries:\n  draw:\n    - line: a\n",
                  "a graph has only one type"));
    OK(fails_with("heatmap:\n  query: m\n  color:\n    scale: cubic\n", "invalid value 'cubic'"));
    OK(fails_with("heatmap:\n  query: m\n  color:\n    min: 5\n    max: 1\n", "is not less than"));
    OK(fails_with("heatmap:\n  query: m\n  color:\n    scale: log\n    min: 0\n",
                  "the value of the first one has to be more than zero"));
    /* the last one neither: all the cells had its color, and the legend went down */
    OK(fails_with("heatmap:\n  query: m\n  color:\n    scale: log\n    max: 0\n",
                  "the value of the last one has to be more than zero"));
    OK(fails_with("heatmap:\n  query: m\n  color:\n    max: -5\n    scale: log\n",
                  "the value of the last one has to be more than zero"));
    OK(parses("heatmap:\n  query: m\n  color:\n    scale: log\n    max: 0.5\n"));
    OK(parses("heatmap:\n  query: m\n  color:\n    scale: linear\n    max: -5\n"));
    /* with a parameter it is checked with the value of the request */
    static const char max_param[] = "params:\n  top: 10\nheatmap:\n  query: m\n"
                                    "  color:\n    scale: log\n    max: ${top}\n";
    EXPECT_EQ_INT_STR(0, parse(&def, max_param, NULL, NULL), errbuf);
    graph_def_reset(&def);
    EXPECT_EQ_INT(-1, parse(&def, max_param, "top", "0"));
    OK(strstr(errbuf, "the value of the last one has to be more than zero") != NULL);
    graph_def_reset(&def);
    OK(fails_with("heatmap:\n  query: m\n  buckets:\n    count: 0\n", "invalid value '0'"));
    OK(fails_with("heatmap:\n  query: m{l=\"${x}\"}\n", "unknown parameter '${x}'"));
    /* the keys of a heatmap are not the ones of the time series */
    OK(fails_with("timeseries:\n  buckets:\n    label: le\n  draw:\n    - line: a\n",
                  "unknown key 'buckets'"));

    return 0;
}

/* A name with directories is searched in the base path */
DEF_TEST(find)
{
    char base[] = "/tmp/ncollectd-graph-test-XXXXXX";
    char dir[PATH_MAX], file[PATH_MAX], path[PATH_MAX];

    CHECK_NOT_NULL(mkdtemp(base));
    ssnprintf(dir, sizeof(dir), "%s/cpu", base);
    ssnprintf(file, sizeof(file), "%s/cpu/cpu-all.yml", base);
    CHECK_ZERO(mkdir(dir, 0700));
    FILE *fh = fopen(file, "w");
    CHECK_NOT_NULL(fh);
    fclose(fh);

    EXPECT_EQ_INT(0, graph_template_find("cpu/cpu-all.yml", base, path, sizeof(path), errbuf));
    EXPECT_EQ_STR(file, path);
    EXPECT_EQ_INT(0, graph_template_find("cpu/cpu-all", base, path, sizeof(path), errbuf));
    EXPECT_EQ_STR(file, path);
    /* a path that does not fit is not a template that is not there */
    char small[16];
    EXPECT_EQ_INT(-1, graph_template_find("cpu/cpu-all", base, small, sizeof(small), errbuf));
    EXPECT_EQ_STR("the path of the template 'cpu/cpu-all' is too long", errbuf);
    EXPECT_EQ_INT(-1, graph_template_find_inside("cpu/cpu-all", base, small, sizeof(small),
                                                 errbuf));
    EXPECT_EQ_STR("the path of the template 'cpu/cpu-all' is too long", errbuf);
    /* only the files with the suffix of a template */
    char plain[PATH_MAX];
    ssnprintf(plain, sizeof(plain), "%s/cpu/notes", base);
    fh = fopen(plain, "w");
    CHECK_NOT_NULL(fh);
    fclose(fh);
    EXPECT_EQ_INT(-1, graph_template_find("cpu/notes", base, path, sizeof(path), errbuf));
    EXPECT_EQ_INT(-1, graph_template_find_inside("cpu/notes", base, path, sizeof(path),
                                                 errbuf));
    unlink(plain);
    ssnprintf(plain, sizeof(plain), "%s/cpu/both.json", base);
    fh = fopen(plain, "w");
    CHECK_NOT_NULL(fh);
    fclose(fh);
    EXPECT_EQ_INT(0, graph_template_find_inside("cpu/both", base, path, sizeof(path), errbuf));
    EXPECT_EQ_INT(0, graph_template_find_inside("cpu/both.json", base, path, sizeof(path),
                                                errbuf));
    EXPECT_EQ_INT(-1, graph_template_find_inside("cpu/both.yml", base, path, sizeof(path),
                                                 errbuf));
    /* a suffix is not a name */
    EXPECT_EQ_INT(-1, graph_template_find_inside("cpu/.json", base, path, sizeof(path),
                                                 errbuf));
    /* with the suffix the name is not tried with another one */
    char yaml[PATH_MAX];
    ssnprintf(yaml, sizeof(yaml), "%s/cpu/both.json.yaml", base);
    fh = fopen(yaml, "w");
    CHECK_NOT_NULL(fh);
    fclose(fh);
    unlink(plain);
    EXPECT_EQ_INT(-1, graph_template_find_inside("cpu/both.json", base, path, sizeof(path),
                                                 errbuf));
    unlink(yaml);
    /* a directory is not a template */
    EXPECT_EQ_INT(-1, graph_template_find("cpu", base, path, sizeof(path), errbuf));
    EXPECT_EQ_INT(-1, graph_template_find("cpu/other", base, path, sizeof(path), errbuf));
    EXPECT_EQ_INT(-1, graph_template_find("cpu/cpu-all", NULL, path, sizeof(path), errbuf));
    /* the name can not go out of the directory */
    EXPECT_EQ_INT(-1, graph_template_find("cpu/../cpu/cpu-all.yml", base, path, sizeof(path),
                                          errbuf));
    /* the paths that say where they are, also if the file is not there */
    EXPECT_EQ_INT(0, graph_template_find(file, NULL, path, sizeof(path), errbuf));
    EXPECT_EQ_STR(file, path);
    EXPECT_EQ_INT(0, graph_template_find("./none.yaml", base, path, sizeof(path), errbuf));
    EXPECT_EQ_STR("./none.yaml", path);

    /* only the base path and the directory of the templates are searched: not the
     * current directory, nor the configuration of the user */
    char cwd[PATH_MAX];
    CHECK_NOT_NULL(getcwd(cwd, sizeof(cwd)));
    CHECK_ZERO(chdir(base));
    EXPECT_EQ_INT(-1, graph_template_find("cpu/cpu-all.yml", NULL, path, sizeof(path), errbuf));
    EXPECT_EQ_INT(0, graph_template_find("./cpu/cpu-all.yml", NULL, path, sizeof(path), errbuf));
    CHECK_ZERO(chdir(cwd));
    char *home = getenv("HOME") != NULL ? strdup(getenv("HOME")) : NULL;
    char user[PATH_MAX];
    ssnprintf(user, sizeof(user), "%s/home", base);
    CHECK_ZERO(mkdir(user, 0700));
    ssnprintf(dir, sizeof(dir), "%s/.config", user);
    CHECK_ZERO(mkdir(dir, 0700));
    ssnprintf(dir, sizeof(dir), "%s/.config/ncollectd", user);
    CHECK_ZERO(mkdir(dir, 0700));
    ssnprintf(dir, sizeof(dir), "%s/.config/ncollectd/graph", user);
    CHECK_ZERO(mkdir(dir, 0700));
    char user_file[PATH_MAX];
    ssnprintf(user_file, sizeof(user_file), "%s/mine.yml", dir);
    fh = fopen(user_file, "w");
    CHECK_NOT_NULL(fh);
    fclose(fh);
    setenv("HOME", user, 1);
    setenv("XDG_CONFIG_HOME", dir, 1);
    EXPECT_EQ_INT(-1, graph_template_find("mine", NULL, path, sizeof(path), errbuf));
    EXPECT_EQ_INT(-1, graph_template_find("mine", base, path, sizeof(path), errbuf));
    unsetenv("XDG_CONFIG_HOME");
    if (home != NULL)
        setenv("HOME", home, 1);
    else
        unsetenv("HOME");
    free(home);
    unlink(user_file);
    rmdir(dir);
    ssnprintf(dir, sizeof(dir), "%s/.config/ncollectd", user);
    rmdir(dir);
    ssnprintf(dir, sizeof(dir), "%s/.config", user);
    rmdir(dir);
    rmdir(user);
    ssnprintf(dir, sizeof(dir), "%s/cpu", base);

    /* a name that is not trusted is only found inside the directories of templates */
    EXPECT_EQ_INT(0, graph_template_find_inside("cpu/cpu-all", base, path, sizeof(path), errbuf));
    EXPECT_EQ_STR(file, path);
    EXPECT_EQ_INT(0, graph_template_find_inside("cpu/cpu-all.yml", base, path, sizeof(path),
                                                errbuf));
    static const char *const outside[] = {
        "", "/etc/passwd", "./cpu/cpu-all", "../cpu/cpu-all", "cpu/../cpu/cpu-all.yml",
        "cpu/./cpu-all", "cpu//cpu-all", "cpu/", "cpu/..", "..", "cpu", "cpu/other",
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(outside); i++)
        EXPECT_EQ_INT_STR(-1, graph_template_find_inside(outside[i], base, path, sizeof(path),
                                                         errbuf), outside[i]);
    EXPECT_EQ_INT(-1, graph_template_find_inside(file, base, path, sizeof(path), errbuf));
    EXPECT_EQ_INT(-1, graph_template_find_inside("cpu/cpu-all", NULL, path, sizeof(path),
                                                 errbuf));
    EXPECT_EQ_STR("there is no template 'cpu/cpu-all'", errbuf);

    /* a link to a file that is out of the directory */
    char secret[] = "/tmp/ncollectd-graph-secret-XXXXXX";
    char link_path[PATH_MAX];
    int fd = mkstemp(secret);
    OK(fd >= 0);
    close(fd);
    ssnprintf(link_path, sizeof(link_path), "%s/cpu/link.yml", base);
    CHECK_ZERO(symlink(secret, link_path));
    EXPECT_EQ_INT(0, graph_template_find("cpu/link", base, path, sizeof(path), errbuf));
    EXPECT_EQ_INT(-1, graph_template_find_inside("cpu/link", base, path, sizeof(path), errbuf));
    /* a name without suffix that is a link out of it: the one with the suffix is found */
    char bare_link[PATH_MAX];
    ssnprintf(bare_link, sizeof(bare_link), "%s/cpu/cpu-all", base);
    CHECK_ZERO(symlink(secret, bare_link));
    EXPECT_EQ_INT(0, graph_template_find_inside("cpu/cpu-all", base, path, sizeof(path), errbuf));
    char real_file[PATH_MAX];
    CHECK_NOT_NULL(realpath(file, real_file));
    EXPECT_EQ_STR(real_file, path);
    unlink(bare_link);
    /* and to one that is inside: the path is the one of the file */
    unlink(link_path);
    CHECK_ZERO(symlink("cpu-all.yml", link_path));
    EXPECT_EQ_INT(0, graph_template_find_inside("cpu/link", base, path, sizeof(path), errbuf));
    EXPECT_EQ_STR(real_file, path);
    unlink(link_path);
    unlink(secret);

    /* the root as the directory of the templates */
    char from_root[PATH_MAX];
    ssnprintf(from_root, sizeof(from_root), "%s", real_file + 1);
    EXPECT_EQ_INT_STR(0, graph_template_find_inside(from_root, "/", path, sizeof(path), errbuf),
                      errbuf);
    EXPECT_EQ_STR(real_file, path);

    unlink(file);
    rmdir(dir);
    rmdir(base);
    return 0;
}

/* The formats are given to printf */
DEF_TEST(state_timeline)
{
    graph_def_t def;
    CHECK_ZERO(parse(&def, "params:\n  host: a\nstate-timeline:\n"
                           "  query: st{host=${host:quote}}\n"
                           "  state:\n    label: st\n    order:\n      - no state\n      - UP\n"
                           "  colors:\n    UP: green\n"
                           "  rows:\n    legend: \"{{host}}\"\n    height: 0.5\n"
                           "    show-value: false\n", NULL, NULL));
    EXPECT_EQ_INT(GRAPH_TYPE_STATE_TIMELINE, def.type);
    EXPECT_EQ_STR("last", def.consolidation);
    EXPECT_EQ_STR("st{host=\"a\"}", def.elems[0].value);
    EXPECT_EQ_STR("{{host}}", def.elems[0].legend);
    EXPECT_EQ_INT(2, (int)def.state.order.num);
    EXPECT_EQ_STR("no state", def.state.order.ptr[0]);
    EXPECT_EQ_STR("green", graph_pairs_get(&def.colors, "UP"));
    EXPECT_EQ_DOUBLE(0.5, def.state.height);
    EXPECT_EQ_INT(0, def.state.show_value);
    CHECK_ZERO(graph_def_check(&def, errbuf));

    /* the names of the values of a gauge */
    graph_def_reset(&def);
    CHECK_ZERO(parse(&def, "state-timeline:\n  query: up\n  state:\n    values:\n"
                           "      0: DOWN\n      1: UP\n      2.5: DOWN\n"
                           "    order:\n      - UP\n", NULL, NULL));
    EXPECT_EQ_INT(3, (int)def.state.values.num);
    EXPECT_EQ_DOUBLE(2.5, def.state.values.ptr[2].value);
    EXPECT_EQ_INT(2, (int)def.state.order.num);
    EXPECT_EQ_STR("UP", def.state.order.ptr[0]);
    EXPECT_EQ_STR("DOWN", def.state.order.ptr[1]);
    static const struct { const char *state; const char *error; } wrong[] = {
        {"    values:\n      a: UP\n", "state-timeline.state.values: the value 'a' of a state is not a number"},
        {"    values:\n      1: UP\n      1.0: DOWN\n", "the value 1.0 has already a state"},
        {"    values:\n      1: \"\"\n", "the state of the value 1 has no name"},
        {"    values: UP\n", "it has to be a map of values to names of states"},
        {"    label: x\n    values:\n      1: UP\n", "can not be together"},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(wrong); i++) {
        char text[256];
        ssnprintf(text, sizeof(text), "state-timeline:\n  query: up\n  state:\n%s", wrong[i].state);
        OK1(fails_with(text, wrong[i].error), wrong[i].error);
    }

    /* the type can be set again, with other query */
    CHECK_ZERO(graph_def_set_state_timeline(&def, "other", NULL, errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT(1, (int)def.elems_num);
    EXPECT_EQ_STR("other", def.elems[0].value);
    OK(def.state.label == NULL);

    graph_def_reset(&def);
    CHECK_ZERO(parse(&def, "state-timeline:\n  query: a\n  consolidation: max\n", NULL, NULL));
    EXPECT_EQ_STR("max", def.consolidation);
    graph_def_reset(&def);
    return 0;
}

DEF_TEST(formats)
{
    static const struct { const char *format; int status; } cases[] = {
        {"%6.2lf%s", 0}, {"%.0f%%", 0}, {"%lf", 0}, {"%g %S", 0}, {"%-8.3le", 0},
        {"%s", -1}, {"%n", -1}, {"%d", -1}, {"%lf%lf", -1}, {"%lf%s%s", -1}, {"%s%lf", -1},
        {"%*f", -1}, {"%999f", -1}, {"%.999f", -1}, {"%", -1}, {"%lf%", -1}, {"text", -1},
        {"%llf", -1}, {"%1$f", -1}, {"", -1},
    };

    graph_def_t def;
    CHECK_ZERO(graph_def_init(&def));
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        graph_elem_t *elem = graph_def_elem_append(&def, "line", "a", errbuf);
        CHECK_NOT_NULL(elem);
        EXPECT_EQ_INT_STR(cases[i].status,
                          graph_def_elem_set(elem, "stats-format", cases[i].format, errbuf),
                          cases[i].format);
    }

    EXPECT_EQ_INT(0, graph_def_set(&def, "left-axis-format", "%n", errbuf));
    EXPECT_EQ_INT(-1, graph_def_check(&def, errbuf));
    graph_def_reset(&def);

    return 0;
}

DEF_TEST(options)
{
    static const struct { const char *name; const char *value; int status; } cases[] = {
        {"x-grid", "MINUTE:10:HOUR:1:HOUR:4:0:%X", 0}, {"x-grid", "none", 0}, {"x-grid", "a:1", -1},
        {"x-grid", "HOUR:0:HOUR:1:HOUR:1:0:%X", -1},
        /* a hundred years at most, in any unit */
        {"x-grid", "YEAR:100:YEAR:100:YEAR:100:3162240000:%Y", 0},
        {"x-grid", "YEAR:101:YEAR:100:YEAR:100:0:%Y", -1},
        {"x-grid", "SECOND:100001:HOUR:1:HOUR:1:0:%X", 0},
        {"x-grid", "SECOND:3162240000:HOUR:1:HOUR:1:0:%X", 0},
        {"x-grid", "SECOND:3162240001:HOUR:1:HOUR:1:0:%X", -1},
        {"x-grid", "MONTH:1180:HOUR:1:HOUR:1:0:%X", 0},
        {"x-grid", "MILLISECOND:100:MILLISECOND:500:SECOND:1:0:%S.%L", 0},
        {"x-grid", "MILLISECOND:3162240000000:SECOND:1:SECOND:1:0:%X", 0},
        {"x-grid", "MILLISECOND:3162240000001:SECOND:1:SECOND:1:0:%X", -1},
        {"x-grid", "MONTH:1181:HOUR:1:HOUR:1:0:%X", -1},
        {"x-grid", "SECOND:1:HOUR:1:YEAR:9999999999:0:%X", -1},
        {"x-grid", "SECOND:1:HOUR:1:HOUR:1:3162240001:%X", -1},
        /* numbers that do not fit in a long, and what sscanf took */
        {"x-grid", "SECOND:99999999999999999999:HOUR:1:HOUR:1:0:%X", -1},
        {"x-grid", "SECOND:1:HOUR:1:HOUR:1:99999999999999999999:%X", -1},
        {"x-grid", "SECOND: 1:HOUR:1:HOUR:1:0:%X", -1}, {"x-grid", "SECOND:+1:HOUR:1:HOUR:1:0:%X", -1},
        {"x-grid", "SECONDS1:1:HOUR:1:HOUR:1:0:%X", -1}, {"x-grid", "SECOND:1:HOUR:1:HOUR:1:0:", -1},
        {"x-grid", "SECOND:1:HOUR:1:HOUR:1:0", -1}, {"x-grid", ":1:HOUR:1:HOUR:1:0:%X", -1},
        {"x-grid", "minute:10:hour:1:hour:4:0:%H:%M", 0},
        {"y-grid", "0.5:2", 0}, {"y-grid", "0:2", -1}, {"y-grid", "none", 0},
        {"font", "title:12", 0}, {"font", "default:0:DejaVu Sans", 0}, {"font", "x:1", -1},
        {"font", "title", -1},
        {"unit", "bytes/s", 0}, {"unit", "req/s", 0}, {"unit", "100%", -1}, {"unit", "a\\l", -1},
        {"consolidation", "max", 0}, {"consolidation", "rate", -1}, {"output", "x", -1},
        {"color", "canvas#fff", 0}, {"color", "back#red", 0}, {"color", "x#fff", -1},
        {"right-axis", "2:1", 0}, {"right-axis", "2", -1}, {"grid-dash", "1:3", 0},
        {"base", "1024", 0}, {"base", "1010", -1}, {"zoom", "0", -1}, {"width", "-5", -1},
        {"legend-position", "east", 0}, {"legend-position", "bottom", 0}, {"format", "gif", -1}, {"rigid", "maybe", -1},
    };

    graph_def_t def;
    CHECK_ZERO(graph_def_init(&def));
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++)
        EXPECT_EQ_INT_STR(cases[i].status,
                          graph_def_set(&def, cases[i].name, cases[i].value, errbuf),
                          cases[i].value);
    graph_def_reset(&def);

    return 0;
}

/* The options of rrdtool graph: all of them have to be in the command line */
DEF_TEST(rrdtool_options)
{
    static const struct { const char *name; const char *value; } cases[] = {
        {"start", "end-1h"}, {"end", "now"}, {"step", "60"}, {"title", "a"},
        {"vertical-label", "a"}, {"right-axis", "1:0"}, {"right-axis-label", "a"},
        {"right-axis-formatter", "numeric"}, {"right-axis-format", "%lf"}, {"width", "100"},
        {"height", "100"}, {"only-graph", "true"}, {"full-size-mode", "true"},
        {"upper-limit", "1"}, {"lower-limit", "0"}, {"rigid", "true"}, {"allow-shrink", "true"},
        {"alt-autoscale", "true"}, {"alt-autoscale-min", "true"}, {"alt-autoscale-max", "true"},
        {"x-grid", "none"}, {"week-fmt", "W%V"}, {"y-grid", "none"},
        {"left-axis-formatter", "numeric"}, {"left-axis-format", "%lf"}, {"alt-y-grid", "true"},
        {"logarithmic", "true"}, {"units-exponent", "3"}, {"units-length", "5"}, {"units", "si"},
        {"color", "back#ffffff"}, {"grid-dash", "1:1"}, {"border", "0"},
        {"dynamic-labels", "true"}, {"font", "title:10"}, {"zoom", "2"},
        {"font-render-mode", "mono"}, {"font-smoothing-threshold", "8"},
        {"graph-render-mode", "mono"}, {"slope-mode", "true"}, {"no-legend", "true"},
        {"legend-position", "north"}, {"legend-direction", "topdown"},
        {"force-rules-legend", "true"}, {"base", "1024"}, {"watermark", "a"},
    };

    graph_def_t def;
    CHECK_ZERO(graph_def_init(&def));
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++)
        EXPECT_EQ_INT_STR(0, graph_def_set(&def, cases[i].name, cases[i].value, errbuf),
                          cases[i].name);
    EXPECT_EQ_INT(-1, graph_def_set(&def, "no-gridfit", "true", errbuf));
    EXPECT_EQ_INT(-1, graph_def_set(&def, "tabwidth", "10", errbuf));
    EXPECT_EQ_STR("W%V", def.im.week_format);
    EXPECT_EQ_INT(1, def.im.graph_mono);
    EXPECT_EQ_INT(1, def.im.font_mono);
    EXPECT_EQ_INT(-1, graph_def_set(&def, "graph-render-mode", "light", errbuf));
    graph_def_reset(&def);

    return 0;
}

DEF_TEST(palette)
{
    graph_def_t def;
    CHECK_ZERO(graph_def_init(&def));

    /* the second time that a color is used it is not the same */
    /* a palette without colors, and a message that is not wanted */
    graph_palette_t empty = {0};
    xvg_color_t black = graph_palette_color(&empty, 3, 5);
    OK((black.r == 0) && (black.g == 0) && (black.b == 0) && (black.a == 1));
    EXPECT_EQ_INT(-1, graph_palette_parse(&empty, "nopalette", NULL));
    EXPECT_EQ_INT(0, (int)empty.num);
    CHECK_ZERO(graph_palette_parse(&empty, "red green", NULL));
    EXPECT_EQ_INT(2, (int)empty.num);
    graph_palette_reset(&empty);

    xvg_color_t a = graph_palette_color(&def.palette, 0, 9);
    xvg_color_t b = graph_palette_color(&def.palette, def.palette.num, 9);
    OK(a.b != b.b);

    /* a scale goes from one end to the other */
    CHECK_ZERO(graph_def_set(&def, "palette", "blues", errbuf));
    a = graph_palette_color(&def.palette, 0, 3);
    b = graph_palette_color(&def.palette, 2, 3);
    EXPECT_EQ_DOUBLE(def.palette.ptr[0].r, a.r);
    EXPECT_EQ_DOUBLE(def.palette.ptr[1].r, b.r);
    b = graph_palette_color(&def.palette, 0, 1);
    EXPECT_EQ_DOUBLE(def.palette.ptr[1].r, b.r);

    graph_def_reset(&def);

    /* the colors can have spaces inside their parentheses */
    static const struct { const char *value; size_t num; uint32_t first; } lists[] = {
        {"rgb(1,2,3) red", 2, 0x010203ff},
        {"rgb(1, 2, 3) red", 2, 0x010203ff},
        {"  rgb( 1 , 2 , 3 )\t#00ff00\n", 2, 0x010203ff},
        {"red rgba(1, 2, 3, 0.5)", 2, 0xff0000ff},
        {"hsl(0, 100%, 50%)", 1, 0xff0000ff},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(lists); i++) {
        graph_palette_t palette = {0};
        EXPECT_EQ_INT_STR(0, graph_palette_parse(&palette, lists[i].value, errbuf), errbuf);
        EXPECT_EQ_INT_STR((int)lists[i].num, (int)palette.num, lists[i].value);
        if (palette.num > 0)
            EXPECT_EQ_UINT64(lists[i].first, xvg_color_to_rgba32(&palette.ptr[0]));
        graph_palette_reset(&palette);
    }

    /* and in a list of YAML, that is joined with spaces */
    EXPECT_EQ_INT_STR(0, parse(&def, "timeseries:\n  palette:\n    - rgb(1, 2, 3)\n    - red\n"
                               "  draw:\n    - line: a\n      palette:\n        - hsl(0, 100%, 50%)\n"
                               "        - blue\n", NULL, NULL), errbuf);
    EXPECT_EQ_INT(2, (int)def.palette.num);
    EXPECT_EQ_UINT64(0x010203ff, xvg_color_to_rgba32(&def.palette.ptr[0]));
    EXPECT_EQ_INT(2, (int)def.elems[0].palette.num);
    graph_def_reset(&def);

    /* a color that is wrong is not said to be a palette */
    graph_palette_t palette = {0};
    EXPECT_EQ_INT(-1, graph_palette_parse(&palette, "red rgb(1, 2) blue", errbuf));
    EXPECT_EQ_STR("invalid color 'rgb(1, 2)' in the palette", errbuf);
    EXPECT_EQ_INT(-1, graph_palette_parse(&palette, "#12345z", errbuf));
    EXPECT_EQ_STR("invalid color '#12345z' in the palette", errbuf);
    EXPECT_EQ_INT(-1, graph_palette_parse(&palette, "rgb(1, 2, 3", errbuf));
    EXPECT_EQ_STR("invalid color 'rgb(1, 2, 3' in the palette", errbuf);
    EXPECT_EQ_INT(-1, graph_palette_parse(&palette, "blu", errbuf));
    OK(strncmp(errbuf, "unknown palette or color 'blu', the palettes are: default", 57) == 0);
    EXPECT_EQ_INT(0, (int)palette.num);

    return 0;
}

DEF_TEST(times)
{
    graph_ms_t start = 0;
    graph_ms_t end = 0;

    EXPECT_EQ_INT(0, graph_parse_start_end("end-1h", "1700000000", false, &start, &end,
                                           errbuf, sizeof(errbuf)));
    EXPECT_EQ_INT64(S(1700000000), end);
    EXPECT_EQ_INT64(S(1700000000 - 3600), start);

    /* minutes, not months */
    EXPECT_EQ_INT(0, graph_parse_start_end("end-5m", "1700000000", false, &start, &end,
                                           errbuf, sizeof(errbuf)));
    EXPECT_EQ_INT64(S(1700000000 - 300), start);

    EXPECT_EQ_INT(-1, graph_parse_start_end("now", "now-1h", false, &start, &end,
                                            errbuf, sizeof(errbuf)));
    EXPECT_EQ_INT(-1, graph_parse_start_end("end-1h", "start+1h", false, &start, &end,
                                            errbuf, sizeof(errbuf)));
    EXPECT_EQ_INT(-1, graph_parse_start_end("nonsense", "now", false, &start, &end,
                                            errbuf, sizeof(errbuf)));

    /* a typo in the unit was taken as seconds, and what could not be read was ignored */
    static const char *const wrong[] = {
        "end-1hh", "end-1mo", "end-1foo", "end-1h;rm", "end-1h!", "end-1h 30x",
        "end-99999999999d", "end-99999999999999999999s", "end-1000000000000h",
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(wrong); i++)
        EXPECT_EQ_INT_STR(-1, graph_parse_start_end(wrong[i], "1700000000", false, &start, &end,
                                                    errbuf, sizeof(errbuf)), wrong[i]);
    EXPECT_EQ_INT(-1, graph_parse_start_end("end-1hh", "1700000000", false, &start, &end,
                                            errbuf, sizeof(errbuf)));

    EXPECT_EQ_STR("invalid start 'end-1hh': unknown time unit 'hh' after 1", errbuf);

    /* a long text: it took a time of the square of its length */
    char longer[GRAPH_TIME_TEXT_MAX + 4];
    sstrncpy(longer, "end", sizeof(longer));
    while (strlen(longer) + 3 <= GRAPH_TIME_TEXT_MAX)
        strcat(longer, "-1s");
    EXPECT_EQ_INT_STR(0, graph_parse_start_end(longer, "1700000000", false, &start, &end,
                                               errbuf, sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT64(S((GRAPH_TIME_TEXT_MAX - 3) / 3), end - start);
    strcat(longer, "-1s");
    EXPECT_EQ_INT(-1, graph_parse_start_end(longer, "1700000000", false, &start, &end,
                                            errbuf, sizeof(errbuf)));
    OK(strstr(errbuf, "longer than 256 characters") != NULL);
    EXPECT_EQ_INT(-1, graph_parse_start_end("end-1h", "now!", false, &start, &end,
                                            errbuf, sizeof(errbuf)));
    EXPECT_EQ_INT(-1, graph_parse_start_end("end-1h", "1700000000 #x", false, &start, &end,
                                            errbuf, sizeof(errbuf)));

    /* offsets with several parts, with and without sign and unit */
    static const struct { const char *start; int64_t seconds; } offsets[] = {
        {"end-3600", 3600}, {"end-1h30m", 5400}, {"end-1h 30m", 5400}, {"end-1h-30m", 5400},
        {"end-1h+30m", 1800}, {"end-90 min", 5400}, {"end-2hours", 7200}, {"end-1000000h", 3600000000},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(offsets); i++) {
        EXPECT_EQ_INT_STR(0, graph_parse_start_end(offsets[i].start, "1700000000", false, &start, &end,
                                                   errbuf, sizeof(errbuf)), offsets[i].start);
        EXPECT_EQ_INT64(S(1700000000 - offsets[i].seconds), start);
    }

    /* the epoch is the first second of 1970 in UTC */
    EXPECT_EQ_INT(0, graph_parse_start_end("epoch+1700000000s", "epoch+1700003600s", false, &start,
                                           &end, errbuf, sizeof(errbuf)));
    EXPECT_EQ_INT64(S(1700000000), start);
    EXPECT_EQ_INT64(S(1700003600), end);
    EXPECT_EQ_INT(0, graph_parse_start_end("epoch+54y+2mon+3d", "now", false, &start, &end,
                                           errbuf, sizeof(errbuf)));
    EXPECT_EQ_INT64(S(1709510400), start);     /* 2024-03-04 */

    /* a month or a year from the end of a month is in the last day of the other one,
     * not in the next month: the days are added after them */
    static const struct { const char *start; const char *end; int64_t time; } month_ends[] = {
        {"end-1mon", "00:00 20240331", 1709164800},         /* 2024-02-29 */
        {"end-1y", "00:00 20240229", 1677542400},           /* 2023-02-28 */
        {"end-13mon", "00:00 20240331", 1677542400},        /* 2023-02-28 */
        {"end-1mon-1d", "00:00 20240331", 1709078400},      /* 2024-02-28 */
        {"end-1mon+1d", "00:00 20240331", 1709251200},      /* 2024-03-01 */
        {"end-1y-1mon", "00:00 20240331", 1677542400},      /* 2023-02-28 */
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(month_ends); i++) {
        EXPECT_EQ_INT_STR(0, graph_parse_start_end(month_ends[i].start, month_ends[i].end, true,
                                                   &start, &end, errbuf, sizeof(errbuf)),
                          month_ends[i].start);
        EXPECT_EQ_INT64(S(month_ends[i].time), start);
    }
    /* also from the start, and in a date with offsets */
    EXPECT_EQ_INT_STR(0, graph_parse_start_end("00:00 20240131", "start+1mon", true, &start, &end,
                                               errbuf, sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT64(S(1709164800), end);       /* 2024-02-29 */
    EXPECT_EQ_INT_STR(0, graph_parse_start_end("end-1h", "12:00 20240229+1y", true, &start, &end,
                                               errbuf, sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT64(S(1740744000), end);       /* 2025-02-28 12:00 */
    EXPECT_EQ_INT_STR(0, graph_parse_start_end("end-1h", "12:00 20240331-1mon", true, &start, &end,
                                               errbuf, sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT64(S(1709208000), end);       /* 2024-02-29 12:00 */

    /* a day alone is that day at the time of now */
    time_t now = time(NULL);
    EXPECT_EQ_INT_STR(0, graph_parse_start_end("yesterday", "today", false, &start, &end,
                                               errbuf, sizeof(errbuf)), errbuf);
    OK((end >= S(now)) && (end <= S(now + 5)));
    OK((end - start >= S(23 * 3600)) && (end - start <= S(25 * 3600)));
    EXPECT_EQ_INT_STR(0, graph_parse_start_end("today", "tomorrow", false, &start, &end,
                                               errbuf, sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT_STR(0, graph_parse_start_end("yesterday 10:00", "now", false, &start, &end,
                                               errbuf, sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT_STR(0, graph_parse_start_end("monday", "now+8d", false, &start, &end,
                                               errbuf, sizeof(errbuf)), errbuf);

    /* in UTC the hours and the days are not the ones of the local time zone */
    setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
    tzset();
    EXPECT_EQ_INT(0, graph_parse_start_end("00:00 20231115", "midnight 11/16/2023", true, &start,
                                           &end, errbuf, sizeof(errbuf)));
    EXPECT_EQ_INT64(S(1700006400), start);
    EXPECT_EQ_INT64(S(1700006400 + 86400), end);
    EXPECT_EQ_INT(0, graph_parse_start_end("00:00 20231115", "midnight 11/16/2023", false, &start,
                                           &end, errbuf, sizeof(errbuf)));
    EXPECT_EQ_INT64(S(1700006400 - 3600), start);
    /* the days, the weeks and the months keep the hour of the clock over a change of
     * the daylight saving time, and the hours are seconds */
    static const struct {
        const char *start;
        const char *end;
        int64_t hours;
        int hour;       /* of the start, or of the end if it is the relative one */
    } dst[] = {
        {"end-1d",         "12:00 20261025", 25,  12},
        {"end-1w",         "12:00 20261027", 169, 12},
        {"end-1mon",       "12:00 20261110", 745, 12},
        {"end-24h",        "12:00 20261025", 24,  13},
        {"end-1d",         "12:00 20260329", 23,  12},
        {"end-1d",         "12:00 20261115", 24,  12},
        {"12:00 20261024", "start+1d",       25,  12},
        {"12:00 20260328", "start+1d",       23,  12},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(dst); i++) {
        char name[64];
        ssnprintf(name, sizeof(name), "%s %s", dst[i].start, dst[i].end);
        EXPECT_EQ_INT_STR(0, graph_parse_start_end(dst[i].start, dst[i].end, false, &start, &end,
                                                   errbuf, sizeof(errbuf)), name);
        EXPECT_EQ_INT64(S(dst[i].hours * 3600), (int64_t)(end - start));
        struct tm tm;
        time_t relative = (time_t)((strncmp(dst[i].end, "start", 5) == 0 ? end : start) / 1000);
        localtime_r(&relative, &tm);
        EXPECT_EQ_INT_STR(dst[i].hour, tm.tm_hour, name);
        EXPECT_EQ_INT(0, tm.tm_min);
    }
    /* a vrule relative to the start or to the end, as these */
    EXPECT_EQ_INT(0, graph_parse_start_end("12:00 20261024", "12:00 20261026", false, &start,
                                           &end, errbuf, sizeof(errbuf)));
    graph_ms_t vrule = 0;
    EXPECT_EQ_INT(0, graph_parse_time("start+1d", start, end, false, &vrule, errbuf,
                                      sizeof(errbuf)));
    EXPECT_EQ_INT64(S(25 * 3600), (int64_t)(vrule - start));
    EXPECT_EQ_INT(0, graph_parse_time("end-1d", start, end, false, &vrule, errbuf,
                                      sizeof(errbuf)));
    EXPECT_EQ_INT64(S(24 * 3600), (int64_t)(end - vrule));

    /* a month before the end, over a change of the hour that UTC does not have */
    EXPECT_EQ_INT(0, graph_parse_start_end("end-1mon", "12:00 20231115", true, &start, &end,
                                           errbuf, sizeof(errbuf)));
    EXPECT_EQ_INT64(S(1700049600), end);
    EXPECT_EQ_INT64(S(1700049600 - 31 * 86400), start);

    /* in the hour that is repeated, 02:30 CEST (1792888200) and then 02:30 CET (1792891800),
     * an hour before is an hour before, and a day before keeps the hour of the clock */
    static const struct {
        const char *start;
        const char *end;
        int64_t seconds;
    } repeated[] = {
        {"end-1h",  "1792891800", 3600},
        {"end-1h",  "1792888200", 3600},
        {"end-30m", "1792891800", 1800},
        {"end-1d",  "1792891800", 25 * 3600},
        {"end-1d",  "1792888200", 24 * 3600},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(repeated); i++) {
        char name[64];
        ssnprintf(name, sizeof(name), "%s %s", repeated[i].start, repeated[i].end);
        EXPECT_EQ_INT_STR(0, graph_parse_start_end(repeated[i].start, repeated[i].end, false,
                                                   &start, &end, errbuf, sizeof(errbuf)), name);
        EXPECT_EQ_INT64(S(repeated[i].seconds), (int64_t)(end - start));
    }
    EXPECT_EQ_INT(0, graph_parse_time("start+1h", S(1792888200), S(1792895400), false, &vrule, errbuf,
                                      sizeof(errbuf)));
    EXPECT_EQ_INT64(S(1792891800), vrule);
    unsetenv("TZ");
    tzset();

    graph_ms_t time = 0;
    EXPECT_EQ_INT(0, graph_parse_time("start+10min", S(1700000000), S(1700003600), false, &time,
                                      errbuf, sizeof(errbuf)));
    EXPECT_EQ_INT64(S(1700000600), time);

    /* a date without a year is in the year of now */
    struct tm now_tm;
    gmtime_r(&now, &now_tm);
    static const char *const no_year[] = {"12:00 05/12", "05/12 12:00", "12.05", "10:00 may 12",
                                          "may 12 10:00"};
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(no_year); i++) {
        EXPECT_EQ_INT_STR(0, graph_parse_time(no_year[i], 0, 0, true, &time, errbuf,
                                              sizeof(errbuf)), no_year[i]);
        struct tm tm;
        utc_tm(time, &tm);
        EXPECT_EQ_INT_STR(now_tm.tm_year, tm.tm_year, no_year[i]);
        EXPECT_EQ_INT_STR(4, tm.tm_mon, no_year[i]);
        EXPECT_EQ_INT_STR(12, tm.tm_mday, no_year[i]);
    }

    /* an offset after a date without the time of day, that is the one of now */
    static const char *const date_offset[] = {"20260512-1h", "20260512 -1h", "05/12/2026-1h",
                                              "12.05.2026 - 1h"};
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(date_offset); i++) {
        EXPECT_EQ_INT_STR(0, graph_parse_time(date_offset[i], 0, 0, true, &time, errbuf,
                                              sizeof(errbuf)), errbuf);
        OK((time >= S(1778544000 - 3600)) && (time < S(1778544000 + 86400 - 3600)));
    }
    EXPECT_EQ_INT(0, graph_parse_time("00:00 20260512-1h", 0, 0, true, &time, errbuf,
                                      sizeof(errbuf)));
    EXPECT_EQ_INT64(S(1778544000 - 3600), time);
    EXPECT_EQ_INT(0, graph_parse_time("20260512 00:00 -1h", 0, 0, true, &time, errbuf,
                                      sizeof(errbuf)));
    EXPECT_EQ_INT64(S(1778544000 - 3600), time);

    /* the seconds since 1970 have to be after 1980, to not be taken as a date */
    EXPECT_EQ_INT(-1, graph_parse_time("100000000", 0, 0, true, &time, errbuf, sizeof(errbuf)));
    EXPECT_EQ_STR("invalid time '100000000': the number 100000000 is not a date (YYYYMMDD, "
                  "MM/DD/[YY]YY or DD.MM.[YY]YY), a time of day or the seconds since 1970 of a "
                  "time after 1980", errbuf);
    EXPECT_EQ_INT(-1, graph_parse_time("05/12/1960", 0, 0, true, &time, errbuf, sizeof(errbuf)));
    EXPECT_EQ_STR("invalid time '05/12/1960': invalid year 1960 (should be either 00-99 or 1970-9999)",
                  errbuf);

    /* milliseconds: in the offsets, after a unix time, and the ones of a base */
    EXPECT_EQ_INT_STR(0, graph_parse_start_end("end-500ms", "1700000000", true, &start, &end,
                                               errbuf, sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT64(S(1700000000) - 500, start);
    EXPECT_EQ_INT_STR(0, graph_parse_start_end("1700000000.250", "start+1s+250msec", true,
                                               &start, &end, errbuf, sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT64(S(1700000000) + 250, start);
    EXPECT_EQ_INT64(S(1700000001) + 500, end);
    EXPECT_EQ_INT_STR(0, graph_parse_time("1700000000.5", 0, 0, true, &time, errbuf,
                                          sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT64(S(1700000000) + 500, time);
    EXPECT_EQ_INT_STR(0, graph_parse_time("start+1d", S(1700000000) + 7, 0, true, &time, errbuf,
                                          sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT64(S(1700000000 + 86400) + 7, time);
    EXPECT_EQ_INT(-1, graph_parse_time("1700000000.1234", 0, 0, true, &time, errbuf,
                                       sizeof(errbuf)));
    EXPECT_EQ_STR("invalid time '1700000000.1234': the milliseconds 1234 have three digits at "
                  "most", errbuf);
    /* a time of day and a date have no milliseconds, now has the ones of now */
    EXPECT_EQ_INT_STR(0, graph_parse_time("10:00 20260512", 0, 0, true, &time, errbuf,
                                          sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT64(0, time % 1000);
    EXPECT_EQ_INT_STR(0, graph_parse_start_end("end-1h", "now", true, &start, &end, errbuf,
                                               sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT64(S(3600), end - start);

    /* a year of three digits was taken from 1900: 100 was 2000 */
    EXPECT_EQ_INT(-1, graph_parse_time("00:00 1/1/100", 0, 0, true, &time, errbuf,
                                       sizeof(errbuf)));
    EXPECT_EQ_STR("invalid time '00:00 1/1/100': invalid year 100 (should be either 00-99 or "
                  "1970-9999)", errbuf);
    /* and one of two digits is from 1970 to 2069 */
    EXPECT_EQ_INT_STR(0, graph_parse_time("00:00 1/1/50", 0, 0, true, &time, errbuf,
                                          sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT64(S(2524608000), time);
    /* YYYYMMDD has eight digits: with zeros before them it was the year 2000 */
    EXPECT_EQ_INT(-1, graph_parse_time("00:00 0000020240101", 0, 0, true, &time, errbuf,
                                       sizeof(errbuf)));
    /* a time of day is not lost before the seconds since 1970 */
    EXPECT_EQ_INT(-1, graph_parse_time("noon 1700000000", 0, 0, true, &time, errbuf,
                                       sizeof(errbuf)));
    EXPECT_EQ_STR("invalid time 'noon 1700000000': the time of day can not be with the seconds "
                  "since 1970 1700000000", errbuf);
    EXPECT_EQ_INT(-1, graph_parse_time("10:00 1700000000", 0, 0, true, &time, errbuf,
                                       sizeof(errbuf)));
    EXPECT_EQ_INT_STR(0, graph_parse_time("1700000000", 0, 0, true, &time, errbuf,
                                          sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT64(S(1700000000), time);

    return 0;
}

/* graph_def_check can be called again, when an option is changed */
DEF_TEST(check_again)
{
    graph_def_t def;

    EXPECT_EQ_INT_STR(0, parse(&def, "timeseries:\n  axis:\n    left:\n      unit: bytes\n"
                               "      formatter: duration\n      format: \"%H:%02m:%05.2s\"\n"
                               "  draw:\n    - line: a\n", NULL, NULL), errbuf);
    /* the options are not changed: the axis has the unit added to them */
    EXPECT_EQ_INT(6, def.im.unitslength);
    EXPECT_EQ_INT(7, graph_axis_labels_length(&def.im));  /* the default and the B */
    EXPECT_EQ_INT(9999, graph_axis_units_exponent(&def.im));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT(7, graph_axis_labels_length(&def.im));
    EXPECT_EQ_INT(6, def.im.unitslength);
    EXPECT_EQ_INT(1, (int)def.elems_num);

    /* another unit, and what the one before applied */
    CHECK_ZERO(graph_def_set(&def, "unit", "none", errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT(6, graph_axis_labels_length(&def.im));
    EXPECT_EQ_INT(0, graph_axis_units_exponent(&def.im));
    EXPECT_EQ_INT(9999, def.im.unitsexponent);
    CHECK_ZERO(graph_def_set(&def, "unit", "bits/s", errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT(9, graph_axis_labels_length(&def.im));
    EXPECT_EQ_INT(9999, graph_axis_units_exponent(&def.im));
    EXPECT_EQ_INT(1000, (int)def.im.base);

    /* what is set by hand is not of the unit */
    CHECK_ZERO(graph_def_set(&def, "units-exponent", "3", errbuf));
    CHECK_ZERO(graph_def_set(&def, "units-length", "12", errbuf));
    CHECK_ZERO(graph_def_set(&def, "unit", "none", errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT(3, graph_axis_units_exponent(&def.im));
    EXPECT_EQ_INT(12, graph_axis_labels_length(&def.im));
    /* and the width set by hand has no place added for the unit */
    CHECK_ZERO(graph_def_set(&def, "unit", "bytes", errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT(12, graph_axis_labels_length(&def.im));
    graph_def_reset(&def);

    /* the element of the query of a heatmap is not added again */
    EXPECT_EQ_INT_STR(0, parse(&def, "heatmap:\n  query: m\n  buckets:\n    label: le\n"
                               "  axis:\n    left:\n      scale: log\n", NULL, NULL), errbuf);
    EXPECT_EQ_INT(1, (int)def.elems_num);
    EXPECT_EQ_INT(1, def.im.logarithmic);   /* the build draws the rows with names without it */
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT(1, (int)def.elems_num);
    EXPECT_EQ_STR("m", def.elems[0].value);
    EXPECT_EQ_STR("{{le}}", def.elems[0].legend);
    CHECK_ZERO(graph_def_set_heatmap(&def, "other", "le", errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    EXPECT_EQ_INT(1, (int)def.elems_num);
    EXPECT_EQ_STR("other", def.elems[0].value);
    EXPECT_EQ_STR("{{le}}", def.elems[0].legend);
    OK(graph_heatmap_cumulative(&def));

    /* the element of a definition that was not a heatmap is not its query */
    graph_def_t lines;
    CHECK_ZERO(graph_def_init(&lines));
    CHECK_NOT_NULL(graph_def_elem_append(&lines, "line", "a", errbuf));
    CHECK_ZERO(graph_def_set_heatmap(&lines, "m", "le", errbuf));
    EXPECT_EQ_INT(2, (int)lines.elems_num);
    EXPECT_EQ_STR("a", lines.elems[0].value);
    EXPECT_EQ_INT(-1, graph_def_check(&lines, errbuf));
    EXPECT_EQ_STR("a heatmap has only a query, not elements to draw", errbuf);
    graph_def_reset(&lines);

    /* without label the values are counted, and what was automatic is again */
    CHECK_ZERO(graph_def_set_heatmap(&def, "third", NULL, errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    OK(def.heatmap.label == NULL);
    OK(!graph_heatmap_cumulative(&def));
    OK(def.elems[0].legend == NULL);
    EXPECT_EQ_INT(-1, def.heatmap.cumulative);
    /* and the cumulative option that is set is kept */
    def.heatmap.cumulative = 1;   /* as the template sets it */
    CHECK_ZERO(graph_def_set_heatmap(&def, "third", "host", errbuf));
    CHECK_ZERO(graph_def_check(&def, errbuf));
    OK(graph_heatmap_cumulative(&def));
    graph_def_reset(&def);

    /* a label too long for the legend of the element */
    char label[200];
    memset(label, 'l', sizeof(label) - 1);
    label[sizeof(label) - 1] = '\0';
    CHECK_ZERO(graph_def_init(&def));
    CHECK_ZERO(graph_def_set_heatmap(&def, "m", label, errbuf));
    EXPECT_EQ_INT(-1, graph_def_check(&def, errbuf));
    OK(strstr(errbuf, "invalid label") != NULL);
    graph_def_reset(&def);

    return 0;
}

/* A template is checked when it is loaded: what reads a value with parameters is checked
 * in every request, with the values that they have, and the rest are errors of the
 * template, also when other values have parameters */
static int load_with(const char *text, const char *name, const char *value)
{
    graph_template_t *tpl = graph_template_parse(text, errbuf);
    if (tpl == NULL)
        return -2;
    graph_pairs_t params = {0};
    graph_def_t def;
    int status = graph_def_init(&def);
    if ((status == 0) && (name != NULL))
        status = graph_pairs_add(&params, name, value);
    if (status == 0)
        status = graph_def_from_template(&def, tpl, &params, errbuf);
    if (status == 0)
        status = graph_def_check(&def, errbuf);
    graph_def_reset(&def);
    graph_pairs_reset(&params);
    graph_template_free(tpl);
    return status;
}

DEF_TEST(load_checks)
{
    /* errors that are not of the parameters */
    static const struct {
        const char *text;
        const char *error;
    } wrong[] = {
        {"params:\n  h: a\ntimeseries:\n  axis:\n    left:\n      format: \"%d %n\"\n"
         "  draw:\n    - line: up{h=${h:quote}}\n", "invalid format '%d %n' of the left axis"},
        {"params:\n  h: a\ntimeseries:\n  axis:\n    left:\n      min: 10\n      max: 5\n"
         "  draw:\n    - line: up{h=${h:quote}}\n", "the lower limit, 10, is not less"},
        {"params:\n  h: a\ntimeseries:\n  axis:\n    left:\n      scale: log\n      min: -1\n"
         "  draw:\n    - line: up{h=${h:quote}}\n", "the limits have to be more than zero"},
        {"params:\n  q: m\nheatmap:\n  query: ${q}\n  color:\n    min: 5\n    max: 1\n",
         "the value of the first color, 5, is not less"},
        /* the options of an element whose value is checked in the requests */
        {"params:\n  t: abc\n" DRAW("hrule: ${t}\n      colour: red\n"), "unknown option 'colour'"},
        {"params:\n  t: abc\n" DRAW("hrule: ${t}\n      color: nocolor\n"), "nocolor"},
        {"params:\n  t: abc\n" DRAW("hrule: ${t}\n      stack: s\n"), "'hrule' has no 'stack'"},
        {"params:\n  q: \"\"\n" DRAW("line: ${q}\n      line-width: 1000\n"), "line-width"},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(wrong); i++) {
        EXPECT_EQ_INT_STR(-2, load_with(wrong[i].text, NULL, NULL), wrong[i].text);
        OK1(strstr(errbuf, wrong[i].error) != NULL, errbuf);
    }

    /* errors of the values of the parameters, that other values do not have */
    static const char limit[] = "params:\n  lo: 10\ntimeseries:\n  axis:\n    left:\n"
                                "      min: ${lo}\n      max: 5\n  draw:\n    - line: a\n";
    EXPECT_EQ_INT_STR(0, load_with(limit, "lo", "1"), errbuf);
    EXPECT_EQ_INT(-1, load_with(limit, "lo", "10"));
    OK1(strstr(errbuf, "the lower limit, 10, is not less") != NULL, errbuf);

    static const char rule[] = "params:\n  t: abc\n" DRAW("hrule: ${t}\n      color: red\n");
    EXPECT_EQ_INT_STR(0, load_with(rule, "t", "5"), errbuf);
    EXPECT_EQ_INT(-1, load_with(rule, "t", "abc"));
    OK1(strstr(errbuf, "invalid value 'abc' of 'hrule'") != NULL, errbuf);

    static const char time_format[] = "params:\n  f:\ntimeseries:\n  axis:\n    left:\n"
                                      "      formatter: ${f}\n      format: \"%Y %n\"\n"
                                      "  draw:\n    - line: a\n";
    EXPECT_EQ_INT_STR(0, load_with(time_format, "f", "timestamp"), errbuf);
    EXPECT_EQ_INT(-1, load_with(time_format, "f", "numeric"));
    OK1(strstr(errbuf, "invalid format") != NULL, errbuf);

    static const char heatmap[] = "params:\n  q:\nheatmap:\n  query: ${q}\n";
    EXPECT_EQ_INT_STR(0, load_with(heatmap, "q", "m"), errbuf);

    /* a query that is empty with the default value of its parameter */
    static const char empty_line[] = "params:\n  q: \"\"\n" DRAW("line: ${q}\n      color: red\n");
    EXPECT_EQ_INT_STR(0, load_with(empty_line, "q", "m"), errbuf);
    static const char empty_heatmap[] = "params:\n  q: \"\"\nheatmap:\n  query: ${q}\n"
                                        "  buckets:\n    label: le\n";
    EXPECT_EQ_INT_STR(0, load_with(empty_heatmap, "q", "m"), errbuf);
    EXPECT_EQ_INT(-1, load_with(empty_heatmap, "q", ""));

    return 0;
}

/* What the review of the code found, of low priority */
DEF_TEST(details)
{
    graph_def_t def;

    /* a font with a name keeps the default ones after it, for the systems without it */
    EXPECT_EQ_INT_STR(0, parse(&def, "theme:\n  fonts:\n    title: \"10:Nofont\"\n"
                               DRAW("line: a\n"), NULL, NULL), errbuf);
    char **font = def.im.text_prop[TEXT_PROP_TITLE].font;
    EXPECT_EQ_STR("Nofont", font[0]);
    EXPECT_EQ_STR("DejaVu Sans Mono", font[1]);
    EXPECT_EQ_STR("Courier", font[4]);
    OK(font[5] == NULL);
    graph_def_reset(&def);

    /* the values of a parameter in a request: they are compared with the ones before */
    graph_template_t *tpl = graph_template_parse("params:\n  h:\n" DRAW("line: a\n"), errbuf);
    CHECK_NOT_NULL(tpl);
    graph_pairs_t params = {0};
    for (int i = 0; i < 1001; i++) {
        char value[16];
        ssnprintf(value, sizeof(value), "h%d", i);
        CHECK_ZERO(graph_pairs_add(&params, "h", value));
    }
    CHECK_ZERO(graph_def_init(&def));
    EXPECT_EQ_INT(-1, graph_def_from_template(&def, tpl, &params, errbuf));
    EXPECT_EQ_STR("the parameter 'h' has more than 1000 values", errbuf);
    graph_pairs_reset(&params);
    for (int i = 0; i < 1000; i++) {
        char value[16];
        ssnprintf(value, sizeof(value), "h%d", i);
        CHECK_ZERO(graph_pairs_add(&params, "h", value));
    }
    EXPECT_EQ_INT_STR(0, graph_def_from_template(&def, tpl, &params, errbuf), errbuf);
    graph_pairs_reset(&params);
    graph_def_reset(&def);
    graph_template_free(tpl);

    return 0;
}

/* What the review of the code found */
DEF_TEST(review)
{
    /* dashes smaller than a pixel would be millions of them in a line */
    OK(fails_with("theme:\n  grid-dash: \"0.00001:0.00001\"\n" DRAW("line: a\n"),
                  "grid-dash"));
    OK(fails_with("theme:\n  grid-dash: \"0.5:0.2\"\n" DRAW("line: a\n"), "grid-dash"));
    OK(fails_with("theme:\n  grid-dash: \"101:1\"\n" DRAW("line: a\n"), "grid-dash"));
    OK(parses("theme:\n  grid-dash: \"0:0\"\n" DRAW("line: a\n")));
    OK(parses("theme:\n  grid-dash: \"0.5:0.5\"\n" DRAW("line: a\n")));

    /* the numbers of the colors of the palette are the ones that are drawn */
    OK(fails_with(DRAW("line: a\n      color: \"+2\"\n"), "color"));
    OK(fails_with(DRAW("line: a\n      color: \"0003\"\n"), "color"));
    OK(fails_with(DRAW("line: a\n      color: \"0\"\n"), "color"));
    OK(parses(DRAW("line: a\n      color: \"3\"\n")));
    OK(parses(DRAW("line: a\n      color: \"003\"\n")));

    /* the limits of a band are not cut */
    graph_def_t def;
    char text[512];
    char tiny[80] = "0.";
    memset(tiny + 2, '0', 67);
    tiny[69] = '1';
    tiny[70] = '\0';
    snprintf(text, sizeof(text), DRAW("band:\n        min: %s\n        max: 1\n"), tiny);
    EXPECT_EQ_INT_STR(0, parse(&def, text, NULL, NULL), errbuf);
    char band[128];
    snprintf(band, sizeof(band), "%s:1", tiny);
    EXPECT_EQ_STR(band, def.elems[0].value);
    graph_def_reset(&def);

    /* a big map, whose keys are sorted to find the one that is twice */
    char big[4096] = "params:\n";
    for (int i = 0; i < 40; i++)
        snprintf(big + strlen(big), sizeof(big) - strlen(big), "  p%02d: x\n", i);
    snprintf(big + strlen(big), sizeof(big) - strlen(big), "  p17: y\n" DRAW("line: a\n"));
    OK(fails_with(big, "the key 'p17' is repeated in params"));

    /* the parameters that are twice */
    OK(graph_template_parse("params:\n  host: a\n  host: b\n" DRAW("line: a\n"), errbuf) == NULL);
    EXPECT_EQ_STR("the key 'host' is repeated in params", errbuf);

    /* a definition read again is only the last template, also of other type */
    graph_pairs_t values = {0};
    CHECK_ZERO(graph_def_init(&def));
    EXPECT_EQ_INT_STR(0, graph_def_parse(&def, DRAW("line: a\n    - line: b\n"), &values,
                                         errbuf), errbuf);
    EXPECT_EQ_INT(2, (int)def.elems_num);
    EXPECT_EQ_INT_STR(0, graph_def_parse(&def, "heatmap:\n  query: c\n", &values, errbuf),
                      errbuf);
    EXPECT_EQ_INT_STR(0, graph_def_check(&def, errbuf), errbuf);
    EXPECT_EQ_INT(GRAPH_TYPE_HEATMAP, def.type);
    EXPECT_EQ_INT_STR(0, graph_def_parse(&def, DRAW("line: d\n"), &values, errbuf), errbuf);
    EXPECT_EQ_INT(GRAPH_TYPE_TIMESERIES, def.type);
    EXPECT_EQ_INT(1, (int)def.elems_num);
    EXPECT_EQ_STR("d", def.elems[0].value);
    /* and after an error it has nothing */
    EXPECT_EQ_INT(-1, graph_def_parse(&def, DRAW("line: e\n") "bogus: 1\n", &values, errbuf));
    EXPECT_EQ_INT(0, (int)def.elems_num);
    EXPECT_EQ_STR("end-1h", def.start);
    graph_def_reset(&def);

    /* the dates that do not exist, and the years that do not fit */
    graph_ms_t time;
    CHECK_ZERO(graph_parse_time("00:00 19700101", 0, 0, true, &time, errbuf, sizeof(errbuf)));
    EXPECT_EQ_INT64(S(0), time);
    CHECK_ZERO(graph_parse_time("00:00 02/29/2024", 0, 0, true, &time, errbuf, sizeof(errbuf)));
    EXPECT_EQ_INT64(S(1709164800), time);
    static const char *const no_date[] = {
        "jan 99", "jan 0", "20230231", "00:00 02/30/2023", "00:00 02/29/2023",
        "jan 99999999999999999999", "jan 1 4294969266", "1/1/4294969266",
        "1/1/99999999999999999999", "jan 1 10000",
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(no_date); i++) {
        EXPECT_EQ_INT(-1, graph_parse_time(no_date[i], 0, 0, true, &time, errbuf,
                                           sizeof(errbuf)));
        printf("# %s\n", errbuf);
    }
    /* a number that is too big says it, not the one that strtol made */
    EXPECT_EQ_INT(-1, graph_parse_time("jan 99999999999999999999", 0, 0, true, &time, errbuf,
                                       sizeof(errbuf)));
    OK1(strstr(errbuf, "invalid day of the month 99999999999999999999") != NULL, errbuf);
    EXPECT_EQ_INT(-1, graph_parse_time("1/1/99999999999999999999", 0, 0, true, &time, errbuf,
                                       sizeof(errbuf)));
    OK1(strstr(errbuf, "invalid year 99999999999999999999") != NULL, errbuf);
    OK(strstr(errbuf, "9223372036854775807") == NULL);

    /* the hour with am or pm after a month and a day, also with the year */
    struct tm tm;
    CHECK_ZERO(graph_parse_time("jan 1 10pm", 0, 0, true, &time, errbuf, sizeof(errbuf)));
    CHECK_NOT_NULL(utc_tm(time, &tm));
    EXPECT_EQ_INT(0, tm.tm_mon);
    EXPECT_EQ_INT(1, tm.tm_mday);
    EXPECT_EQ_INT(22, tm.tm_hour);
    CHECK_ZERO(graph_parse_time("jan 2 10am", 0, 0, true, &time, errbuf, sizeof(errbuf)));
    CHECK_NOT_NULL(utc_tm(time, &tm));
    EXPECT_EQ_INT(2, tm.tm_mday);
    EXPECT_EQ_INT(10, tm.tm_hour);
    CHECK_ZERO(graph_parse_time("jan 1 2024 10pm", 0, 0, true, &time, errbuf, sizeof(errbuf)));
    EXPECT_EQ_INT64(S(1704146400), time);
    CHECK_ZERO(graph_parse_time("jan 1 2024", 0, 0, true, &time, errbuf, sizeof(errbuf)));
    CHECK_NOT_NULL(utc_tm(time, &tm));
    EXPECT_EQ_INT(124, tm.tm_year);

    /* the second before 1970 is -1, that is a time */
    graph_ms_t start = 0;
    graph_ms_t end = 0;
    EXPECT_EQ_INT_STR(0, graph_parse_start_end("end-1d", "epoch+1d-1s", true, &start, &end,
                                               errbuf, sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT64(S(-1), start);
    EXPECT_EQ_INT64(S(86399), end);

    /* a long text does not leave out why it is not valid */
    char long_time[2000];
    ssnprintf(long_time, sizeof(long_time), "now+1d");
    memset(long_time + 6, 'x', sizeof(long_time) - 7);
    long_time[sizeof(long_time) - 1] = '\0';
    EXPECT_EQ_INT(-1, graph_parse_start_end(long_time, "now", true, &start, &end, errbuf,
                                            sizeof(errbuf)));
    OK1(strstr(errbuf, "...': ") != NULL, errbuf);
    OK1(strlen(errbuf) < 400, errbuf);

    /* the times that can not be dates of the axis */
    EXPECT_EQ_INT(-1, graph_parse_time("9999999999999999", 0, 0, true, &time, errbuf,
                                       sizeof(errbuf)));
    EXPECT_EQ_STR("the time '9999999999999999' is out of range", errbuf);
    /* offsets that would overflow when they are added */
    char offsets[32000] = "epoch";
    for (size_t i = 0; i < 2200; i++)
        strcat(offsets, "+1000000d");
    /* the message has the whole text before the reason, that does not fit */
    EXPECT_EQ_INT(-1, graph_parse_time(offsets, 0, 0, true, &time, errbuf, sizeof(errbuf)));
    EXPECT_EQ_INT(-1, graph_parse_time("now+1000000y+1000000y+1000000y+1000000y+1000000y"
                                       "+1000000y+1000000y+1000000y+1000000y+1000000y"
                                       "+1000000y+1000000y+1000000y+1000000y+1000000y"
                                       "+1000000y+1000000y+1000000y+1000000y+1000000y"
                                       "+1000000y+1000000y+1000000y+1000000y+1000000y"
                                       "+1000000y+1000000y+1000000y+1000000y+1000000y"
                                       "+1000000y+1000000y+1000000y+1000000y+1000000y"
                                       "+1000000y+1000000y+1000000y+1000000y+1000000y",
                                       0, 0, true, &time, errbuf, sizeof(errbuf)));
    snprintf(offsets, sizeof(offsets), "now");
    for (size_t i = 0; i < 200; i++)
        strcat(offsets, "+99999999999h");
    EXPECT_EQ_INT(-1, graph_parse_time(offsets, 0, 0, true, &time, errbuf, sizeof(errbuf)));
    start = 0;
    end = 0;
    EXPECT_EQ_INT(-1, graph_parse_start_end("end-1000000d", "now+1000000d+1000000d+1000000d",
                                            true, &start, &end, errbuf, sizeof(errbuf)));
    EXPECT_EQ_STR("start 'end-1000000d' or end 'now+1000000d+1000000d+1000000d' is out of range",
                  errbuf);

    return 0;
}

/* null is not an empty value, a file with a byte 0 is not a template, and the
 * parameters can be read again */
DEF_TEST(values)
{
    /* only a parameter can be without value */
    OK(fails_with("{\"title\": null, \"timeseries\": {\"draw\": [{\"line\": \"a\"}]}}",
                  "it has no value"));
    OK(fails_with("{\"timeseries\": {\"draw\": [{\"line\": \"a\", \"legend\": null}]}}",
                  "it has no value"));
    OK(fails_with("{\"timeseries\": {\"draw\": [{\"line\": null}]}}", "it has no value"));
    /* in StrictYAML all the values are text: without value it is an empty one */
    OK(parses("title:\n" DRAW("line: a\n")));
    OK(parses("{\"params\": {\"host\": null, \"range\": \"1h\"}, "
              "\"timeseries\": {\"draw\": [{\"line\": \"a\", \"legend\": \"\"}]}}") == false);
    OK(parses("{\"timeseries\": {\"draw\": [{\"line\": \"a\", \"legend\": \"\"}]}}"));

    /* the stack true is the one of the elements with true, false is none */
    graph_def_t def;
    EXPECT_EQ_INT_STR(0, parse(&def, DRAW("area: a\n      stack: true\n"
                                          "    - area: b\n      stack: false\n"), NULL, NULL),
                      errbuf);
    EXPECT_EQ_STR("true", def.elems[0].stack);
    OK(def.elems[1].stack == NULL);
    graph_def_reset(&def);

    /* without the values of the parameters they have the default ones */
    graph_def_init(&def);
    EXPECT_EQ_INT_STR(0, graph_def_parse(&def, "params:\n  range: 1h\ntitle: ${range}\n"
                                         DRAW("line: a\n"), NULL, errbuf), errbuf);
    EXPECT_EQ_STR("1h", def.im.title);
    EXPECT_EQ_INT(-1, graph_def_parse(&def, "params:\n  host:\ntitle: ${host}\n"
                                      DRAW("line: a\n"), NULL, errbuf));
    EXPECT_EQ_STR("the template needs a value of: host", errbuf);
    graph_def_reset(&def);

    /* the keys of colors have the values of the parameters */
    EXPECT_EQ_INT_STR(0, parse(&def, "params:\n  host: web1\n  other: db\n"
                               "timeseries:\n  colors:\n    ${host}: red\n    \"${other}-2\": blue\n"
                               "  draw:\n    - line: a\n      colors:\n        ${host}: '#00ff00'\n"
                               "        $${host}: green\n",
                               "host", "web2"), errbuf);
    EXPECT_EQ_STR("red", graph_pairs_get(&def.colors, "web2"));
    EXPECT_EQ_STR("blue", graph_pairs_get(&def.colors, "db-2"));
    OK(graph_pairs_get(&def.colors, "${host}") == NULL);
    EXPECT_EQ_STR("#00ff00", graph_pairs_get(&def.elems[0].colors, "web2"));
    EXPECT_EQ_STR("green", graph_pairs_get(&def.elems[0].colors, "${host}"));
    graph_def_reset(&def);
    /* a key is one value, not empty, and two keys are not the same one */
#define COLORS(params, key, color) params "timeseries:\n  colors:\n    " key ": " color "\n" \
                                   "    web: blue\n  draw:\n    - line: a\n"
    static const char colors[] = COLORS("params:\n  host: a\n", "${host}", "red");
    EXPECT_EQ_INT(-1, parse(&def, colors, "host", "web"));
    OK1(strstr(errbuf, "the key 'web' is repeated in colors") != NULL, errbuf);
    graph_def_reset(&def);
    EXPECT_EQ_INT(-1, parse(&def, colors, "host", "a,b"));
    EXPECT_EQ_STR("timeseries.colors: 'host' has several values, and a key has only one",
                  errbuf);
    graph_def_reset(&def);
    OK(fails_with("{\"timeseries\": {\"colors\": {\"\": \"red\"}, \"draw\": [{\"line\": \"a\"}]}}",
                  "the key '' of colors is empty"));
    OK(fails_with(COLORS("", "${none}", "red"), "unknown parameter '${none}'"));
    OK(fails_with(COLORS("params:\n  host: a\n", "${host:quote}", "red"), "is only for queries"));
    OK(fails_with(COLORS("params:\n  host: a\n", "${host}", "nocolor"),
                  "a: invalid color 'nocolor'"));
#undef COLORS


    /* a byte 0 in the file: what is after it would be lost */
    char path[] = "/tmp/ncollectd-graph-nul-XXXXXX";
    int fd = mkstemp(path);
    OK(fd >= 0);
    static const char text[] = "timeseries:\n  draw:\n    - line: a\n\0    - line: b\n";
    OK(write(fd, text, sizeof(text) - 1) == (ssize_t)(sizeof(text) - 1));
    close(fd);
    OK(graph_template_load(path, errbuf) == NULL);
    OK(strstr(errbuf, "it is not a text: it has a byte 0") != NULL);
    unlink(path);

    return 0;
}

/* The numbers of a template are decimal, the values of floats have limits, and the
 * colors of the series can be set with the API */
DEF_TEST(numbers)
{
    static const struct { const char *name; const char *value; int status; } cases[] = {
        {"width", "0x200", -1}, {"width", " 400", -1}, {"width", "+400", 0}, {"width", "400", 0},
        {"width", "4e2", -1}, {"zoom", "0x1p1", -1}, {"zoom", " 2", -1}, {"zoom", "2.5", 0},
        {"zoom", "inf", -1}, {"zoom", "nan", -1}, {"zoom", "1e0", 0}, {"zoom", "100", -1},
        {"upper-limit", "-1.5e3", 0}, {"upper-limit", "0x10", -1}, {"upper-limit", "infinity", -1},
        {"right-axis", "0x2:1", -1}, {"right-axis", " 2:1", -1}, {"right-axis", "2:-1e2", 0},
        {"font", "title:0x10", -1}, {"font", "title: 10", -1}, {"font", "title:10.5", 0},
        {"step", "60", 0}, {"grid-dash", "1e400:1", -1},
    };
    graph_def_t def;
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        graph_def_init(&def);
        int status = graph_def_set(&def, cases[i].name, cases[i].value, errbuf);
        EXPECT_EQ_INT_STR(cases[i].status, status, cases[i].value);
        graph_def_reset(&def);
    }

    /* the options of the elements that end in a float have limits */
    OK(fails_with(DRAW("line: a\n      line-width: 1e40\n"), "invalid value"));
    OK(fails_with(DRAW("line: a\n      line-width: 0x10\n"), "invalid value"));
    OK(fails_with(DRAW("area: a\n      opacity: 2\n"), "invalid value"));
    OK(fails_with(DRAW("hrule: 0x10\n"), "it has to be a number"));
    OK(fails_with(DRAW("hrule: ' 10'\n"), "it has to be a number"));
    OK(fails_with(DRAW("band: 0x10:20\n"), "MIN:MAX"));
    OK(parses(DRAW("band: '-1e3:'\n")));
    OK(fails_with("theme:\n  fonts:\n    title: 0x10\n" DRAW("line: a\n"), "invalid font"));

    /* a number of JSON is the shortest text that is the same number */
    EXPECT_EQ_INT_STR(0, parse(&def, "{\"title\": 0.1, \"timeseries\": {\"axis\": {\"left\": "
                               "{\"max\": 0.30000000000000004}}, \"draw\": [{\"line\": \"a\"}]}}",
                               NULL, NULL), errbuf);
    EXPECT_EQ_STR("0.1", def.im.title);
    EXPECT_EQ_DOUBLE(0.30000000000000004, def.im.maxval_set);
    OK(def.im.maxval_set != 0.3);
    graph_def_reset(&def);

    /* the colors of the graph and of an element */
    graph_def_init(&def);
    graph_elem_t *line = graph_def_elem_append(&def, "line", "a", errbuf);
    CHECK_NOT_NULL(line);
    CHECK_ZERO(graph_def_set_color(&def, NULL, "web", "red", errbuf));
    CHECK_ZERO(graph_def_set_color(&def, NULL, "web", "#00ff00", errbuf));
    EXPECT_EQ_STR("#00ff00", graph_pairs_get(&def.colors, "web"));
    CHECK_ZERO(graph_def_set_color(&def, line, "db", "3", errbuf));
    EXPECT_EQ_STR("3", graph_pairs_get(&line->colors, "db"));
    EXPECT_EQ_INT(-1, graph_def_set_color(&def, NULL, "web", "nocolor", errbuf));
    EXPECT_EQ_STR("invalid color 'nocolor' of 'web'", errbuf);
    EXPECT_EQ_INT(-1, graph_def_set_color(&def, NULL, "web", "0", errbuf));
    EXPECT_EQ_INT(-1, graph_def_set_color(&def, NULL, "", "red", errbuf));
    EXPECT_EQ_INT(-1, graph_def_set_color(&def, NULL, "web", NULL, errbuf));
    graph_elem_t *rule = graph_def_elem_append(&def, "hrule", "5", errbuf);
    CHECK_NOT_NULL(rule);
    EXPECT_EQ_INT(-1, graph_def_set_color(&def, rule, "x", "red", errbuf));
    EXPECT_EQ_STR("#00ff00", graph_pairs_get(&def.colors, "web"));
    graph_def_reset(&def);

    return 0;
}

/* The values of the parameters have a size, and so do the texts that are made with them */
DEF_TEST(params_size)
{
    graph_template_t *tpl = graph_template_parse(
        "params:\n  p: a\ntimeseries:\n  draw:\n    - line: m{l=${p:quote}}\n", errbuf);
    CHECK_NOT_NULL(tpl);

    char *value = malloc(4098);
    CHECK_NOT_NULL(value);
    memset(value, 'x', 4097);
    value[4097] = '\0';
    graph_view_t view = GRAPH_VIEW_INIT;
    graph_pairs_add(&view.params, "p", value);
    graph_t *graph = graph_new(tpl, &view, errbuf);
    OK(graph == NULL);
    EXPECT_EQ_STR("a value of the parameter 'p' has more than 4096 bytes", errbuf);
    graph_free(graph);
    graph_pairs_reset(&view.params);

    value[4096] = '\0';
    graph_pairs_add(&view.params, "p", value);
    graph = graph_new(tpl, &view, errbuf);
    CHECK_NOT_NULL(graph);
    EXPECT_EQ_INT(4096 + 7, (int)strlen(graph->def.elems[0].value));   /* in m{l=""} */
    graph_free(graph);
    graph_pairs_reset(&view.params);
    graph_template_free(tpl);

    /* a parameter that is many times in the template: 50 times 1000 values of 100 bytes
     * are more than the 4 MiB of the texts of a graph */
    strbuf_t text = STRBUF_CREATE;
    strbuf_putstr(&text, "params:\n  p: a\ntimeseries:\n  draw:\n    - line: m{l=~\"x\"");
    for (size_t i = 0; i < 50; i++)
        strbuf_putstr(&text, ",l=~${p:regex}");
    strbuf_putstr(&text, "}\n");
    tpl = graph_template_parse(text.ptr, errbuf);
    CHECK_NOT_NULL(tpl);
    for (size_t i = 0; i < 1000; i++) {
        snprintf(value, 4098, "%0100zu", i);
        graph_pairs_add(&view.params, "p", value);
    }
    graph = graph_new(tpl, &view, errbuf);
    OK(graph == NULL);
    OK(strstr(errbuf, "the texts with the values of the parameters have more than 4194304 "
                      "bytes") != NULL);
    graph_free(graph);
    graph_pairs_reset(&view.params);
    /* with its default value it is a graph */
    graph = graph_new(tpl, &view, errbuf);
    CHECK_NOT_NULL(graph);
    graph_free(graph);
    graph_template_free(tpl);

    /* a default value of the template has the same size */
    strbuf_reset(&text);
    memset(value, 'x', 4097);
    value[4097] = '\0';
    strbuf_putstr(&text, "params:\n  p: ");
    strbuf_putstr(&text, value);
    strbuf_putstr(&text, "\ntimeseries:\n  draw:\n    - line: m\n");
    tpl = graph_template_parse(text.ptr, errbuf);
    OK(tpl == NULL);
    OK(strstr(errbuf, "it has a value of more than 4096 bytes") != NULL);
    graph_template_free(tpl);

    /* a text that is not of a file has the size of the ones that are */
    strbuf_reset(&text);
    strbuf_putstr(&text, "timeseries:\n  draw:\n    - line: m\n");
    while (strbuf_len(&text) <= 1024 * 1024)
        strbuf_putstr(&text, "# a comment that makes the template longer than it can be\n");
    tpl = graph_template_parse(text.ptr, errbuf);
    OK(tpl == NULL);
    EXPECT_EQ_STR("the template has more than 1048576 bytes", errbuf);
    graph_template_free(tpl);

    strbuf_destroy(&text);
    free(value);
    return 0;
}

static bool loads(const char *text)
{
    graph_template_t *tpl = graph_template_parse(text, errbuf);
    graph_template_free(tpl);
    if (tpl == NULL)
        printf("# %s\n", errbuf);
    return tpl != NULL;
}

/* The second part of the review: the keys of colors in any order, the times that are
 * read when the template is loaded and the sizes of its lists */
DEF_TEST(review_medium)
{
#define TS_DRAW "timeseries:\n  draw:\n    - line: m\n"
    /* a key with a parameter and one that is its default value, in both orders: they are
     * the same key only with that value */
    static const char first[] = "params:\n  f: web\ntimeseries:\n  colors:\n    ${f}: red\n"
                                "    web: blue\n  draw:\n    - line: m\n";
    static const char second[] = "params:\n  f: web\ntimeseries:\n  colors:\n    web: blue\n"
                                 "    ${f}: red\n  draw:\n    - line: m\n";
    static const char *const orders[] = {first, second};
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(orders); i++) {
        graph_template_t *tpl = graph_template_parse(orders[i], errbuf);
        CHECK_NOT_NULL(tpl);
        graph_view_t view = GRAPH_VIEW_INIT;
        graph_t *graph = graph_new(tpl, &view, errbuf);
        OK(graph == NULL);
        EXPECT_EQ_STR("timeseries.colors: the key 'web' is repeated in colors", errbuf);
        graph_free(graph);
        graph_pairs_add(&view.params, "f", "db");
        graph = graph_new(tpl, &view, errbuf);
        CHECK_NOT_NULL(graph);
        EXPECT_EQ_STR("red", graph_pairs_get(&graph->def.colors, "db"));
        EXPECT_EQ_STR("blue", graph_pairs_get(&graph->def.colors, "web"));
        graph_free(graph);
        graph_pairs_reset(&view.params);
        graph_template_free(tpl);
    }
    /* without parameters it is an error of the template */
    OK(!loads("timeseries:\n  colors:\n    web: red\n    web: blue\n  draw:\n    - line: m\n"));

    /* the times without parameters are read when the template is loaded */
    OK(!loads("start: 2024-01-15\n" TS_DRAW));
    OK(strstr(errbuf, "invalid start '2024-01-15'") != NULL);
    OK(!loads("end: the end\n" TS_DRAW));
    OK(strstr(errbuf, "invalid end 'the end'") != NULL);
    OK(!loads("step: abc\n" TS_DRAW));
    EXPECT_EQ_STR("invalid step 'abc': it has to be at least a millisecond", errbuf);
    OK(!loads("step: 0\n" TS_DRAW));
    OK(loads("start: end-2h\nend: now-5m\nstep: 30s\n" TS_DRAW));
    OK(loads("start: 20240101\nend: start+1d\nstep: 250ms\n" TS_DRAW));
    /* the range is of the request, that can set other times */
    OK(loads("start: 20240101\nend: 20230101\n" TS_DRAW));
    /* with parameters they are checked with their values, in the request */
    OK(loads("params:\n  range:\n  s: x\nstart: end-${range}\nstep: ${s}\n" TS_DRAW));

    /* a template has not more parameters, elements or colors than these */
    strbuf_t text = STRBUF_CREATE;
    strbuf_putstr(&text, "params:\n");
    for (int i = 0; i < 101; i++)
        strbuf_printf(&text, "  p%d: 1\n", i);
    strbuf_putstr(&text, TS_DRAW);
    OK(!loads(text.ptr));
    EXPECT_EQ_STR("'params' has more than 100 parameters", errbuf);

    strbuf_reset(&text);
    strbuf_putstr(&text, "timeseries:\n  draw:\n");
    for (int i = 0; i < 500; i++)
        strbuf_putstr(&text, "    - line: m\n");
    OK(loads(text.ptr));
    strbuf_putstr(&text, "    - line: m\n");
    OK(!loads(text.ptr));
    OK(strstr(errbuf, "'draw' has more than 500 elements") != NULL);

    strbuf_reset(&text);
    strbuf_putstr(&text, "timeseries:\n  draw:\n    - line: m\n  colors:\n");
    for (int i = 0; i < 1000; i++)
        strbuf_printf(&text, "    k%d: red\n", i);
    OK(loads(text.ptr));
    strbuf_putstr(&text, "    last: red\n");
    OK(!loads(text.ptr));
    OK(strstr(errbuf, "'colors' has more than 1000 keys") != NULL);
    strbuf_destroy(&text);
#undef TS_DRAW

    return 0;
}

/* The last part of the review: the dates, the flags of a stack and the formats of the
 * values of the legend */
DEF_TEST(review_low)
{
    graph_ms_t time = 0;
    graph_ms_t other = 0;

    /* YYYYMMDD up to the year 9999, as the other dates */
    EXPECT_EQ_INT_STR(0, graph_parse_time("00:00 25001231", 0, 0, true, &time, errbuf,
                                          sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT_STR(0, graph_parse_time("00:00 12/31/2500", 0, 0, true, &other, errbuf,
                                          sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT64(other, time);
    EXPECT_EQ_INT_STR(0, graph_parse_time("99991231", 0, 0, true, &time, errbuf,
                                          sizeof(errbuf)), errbuf);
    /* a date has no milliseconds, also with the time of day of now */
    EXPECT_EQ_INT_STR(0, graph_parse_time("20240101", 0, 0, true, &time, errbuf,
                                          sizeof(errbuf)), errbuf);
    EXPECT_EQ_INT64(0, time % 1000);

    /* a date in the hour that is repeated is the same time whatever the season of now
     * is: the first one of the two, as mktime says. The 25th of October of 2026 at 02:30
     * is 00:30 or 01:30 in UTC. */
    setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
    tzset();
    EXPECT_EQ_INT_STR(0, graph_parse_time("02:30 10/25/2026", 0, 0, false, &time, errbuf,
                                          sizeof(errbuf)), errbuf);
    struct tm tm = {.tm_year = 126, .tm_mon = 9, .tm_mday = 25, .tm_hour = 2, .tm_min = 30,
                    .tm_isdst = -1};
    EXPECT_EQ_INT64((int64_t)mktime(&tm) * 1000, time);
    unsetenv("TZ");
    tzset();

    /* the messages of the times that are relative */
    EXPECT_EQ_INT(-1, graph_parse_start_end("start-1h", "now", true, &time, &other, errbuf,
                                            sizeof(errbuf)));
    EXPECT_EQ_STR("start 'start-1h' is relative to itself", errbuf);
    EXPECT_EQ_INT(-1, graph_parse_start_end("end-1h", "end+1h", true, &time, &other, errbuf,
                                            sizeof(errbuf)));
    EXPECT_EQ_STR("end 'end+1h' is relative to itself", errbuf);
    EXPECT_EQ_INT(-1, graph_parse_start_end("end-1h", "start+1h", true, &time, &other, errbuf,
                                            sizeof(errbuf)));
    OK(strstr(errbuf, "are relative to each other") != NULL);
    EXPECT_EQ_INT(-1, graph_parse_time("epoch", 0, 0, true, &time, errbuf, sizeof(errbuf)));
    OK(strstr(errbuf, "'epoch' has to be followed by an offset") != NULL);

    /* the flags of a stack: the ones that are true are the same stack */
    graph_def_t def;
    graph_def_init(&def);
    graph_elem_t *elem = graph_def_elem_append(&def, "line", "m", errbuf);
    CHECK_NOT_NULL(elem);
    EXPECT_EQ_INT(0, graph_def_elem_set(elem, "stack", "yes", errbuf));
    EXPECT_EQ_STR("true", elem->stack);
    EXPECT_EQ_INT(0, graph_def_elem_set(elem, "stack", "TRUE", errbuf));
    EXPECT_EQ_STR("true", elem->stack);
    EXPECT_EQ_INT(0, graph_def_elem_set(elem, "stack", "cpu", errbuf));
    EXPECT_EQ_STR("cpu", elem->stack);
    EXPECT_EQ_INT(0, graph_def_elem_set(elem, "stack", "No", errbuf));
    OK(elem->stack == NULL);
    /* a format of the values of the legend has no control codes */
    EXPECT_EQ_INT(-1, graph_def_elem_set(elem, "stats-format", "%f\\q", errbuf));
    EXPECT_EQ_INT(0, graph_def_elem_set(elem, "stats-format", "%6.2lf%s", errbuf));
    EXPECT_EQ_INT(-1, graph_def_set(&def, "stats-format", "%f \\", errbuf));
    graph_def_reset(&def);

    /* the values of the states are numbers as the others */
    graph_def_init(&def);
    EXPECT_EQ_INT(0, graph_def_set_state_timeline(&def, "m", NULL, errbuf));
    EXPECT_EQ_INT(0, graph_def_add_state_value(&def, "1", "UP", errbuf));
    EXPECT_EQ_INT(-1, graph_def_add_state_value(&def, "0x10", "X", errbuf));
    EXPECT_EQ_INT(-1, graph_def_add_state_value(&def, " 2", "Y", errbuf));
    graph_def_reset(&def);

    /* a template without name is not the file .yaml of the directory */
    char path[256];
    EXPECT_EQ_INT(-1, graph_template_find("", NULL, path, sizeof(path), errbuf));
    EXPECT_EQ_STR("the template has no name", errbuf);

    return 0;
}

/* The size of the texts has also what is after their last parameter: it was not counted
 * until the next text, and once over the limit there was none for the others. The texts
 * are taken if all of them are 4 MiB at most, and only then. */
DEF_TEST(params_size_tail)
{
    const size_t limit = 4 * 1024 * 1024;
    const size_t elems = 20;
    const size_t tail = 40000;

    strbuf_t text = STRBUF_CREATE;
    strbuf_putstr(&text, "params:\n  p: a\ntimeseries:\n  draw:\n");
    for (size_t i = 0; i < elems; i++) {
        strbuf_putstr(&text, "    - line: 'm{l=~${p:regex}} + ");
        for (size_t n = 0; n < tail; n++)
            strbuf_putchar(&text, '0');
        strbuf_putstr(&text, "'\n");
    }
    graph_template_t *tpl = graph_template_parse(text.ptr, errbuf);
    CHECK_NOT_NULL(tpl);
    strbuf_destroy(&text);

    char value[4096 + 1];
    graph_view_t view = GRAPH_VIEW_INIT;
    size_t taken = 0;
    for (size_t n = 1; n <= 52; n++) {
        snprintf(value, sizeof(value), "%04096zu", n);
        graph_pairs_add(&view.params, "p", value);
        if (n < 40)
            continue;
        /* m{l=~"VALUE|VALUE|..."} + 000... */
        size_t size = elems * (strlen("m{l=~\"\"} + ") + n * 4097 - 1 + tail);
        graph_t *graph = graph_new(tpl, &view, errbuf);
        if ((graph != NULL) != (size <= limit))
            printf("# %zu values, %zu bytes\n", n, size);
        EXPECT_EQ_INT(size <= limit, graph != NULL);
        if (graph != NULL) {
            EXPECT_EQ_INT((int)(size / elems), (int)strlen(graph->def.elems[0].value));
            taken++;
        } else {
            OK(strstr(errbuf, "have more than 4194304 bytes") != NULL);
        }
        graph_free(graph);
    }
    OK((taken > 0) && (taken < 13));    /* there are some of both */
    graph_pairs_reset(&view.params);
    graph_template_free(tpl);

    return 0;
}

/* Options that were taken, and that did nothing or something else without an error */
DEF_TEST(options_ignored)
{
    graph_def_t def;
    char text[256];

    /* the right axis is there with any of its options: a format or a formatter alone did
     * not show it */
    static const char *const right[] = {"format: \"%.0lf\"", "formatter: duration", "label: x",
                                        "shift: 1", "factor: 1"};
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(right); i++) {
        ssnprintf(text, sizeof(text), "timeseries:\n  axis:\n    right:\n      %s\n  draw:\n"
                                      "    - line: a\n", right[i]);
        EXPECT_EQ_INT_STR(0, parse(&def, text, NULL, NULL), errbuf);
        EXPECT_EQ_DOUBLE(1.0, def.im.second_axis_scale);
        graph_def_reset(&def);
    }
    /* but an empty format, as the one of a parameter without value, is no format */
    EXPECT_EQ_INT_STR(0, parse(&def, "timeseries:\n  axis:\n    right:\n      format: \"\"\n"
                                     "  draw:\n    - line: a\n", NULL, NULL), errbuf);
    EXPECT_EQ_DOUBLE(0.0, def.im.second_axis_scale);
    graph_def_reset(&def);

    /* the lines of the grid between two labels are a whole number: 2.5 was 2 */
    static const struct { const char *grid; bool valid; } grids[] = {
        {"10:2.5", false}, {"10:1.999", false}, {"10:2", true}, {"2.5:2.0", true},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(grids); i++) {
        ssnprintf(text, sizeof(text), "timeseries:\n  axis:\n    left:\n      grid: \"%s\"\n"
                                      "  draw:\n    - line: a\n", grids[i].grid);
        if (grids[i].valid)
            OK1(parses(text), grids[i].grid);
        else
            OK1(fails_with(text, "invalid value"), grids[i].grid);
    }

    /* the upper limit of a logarithmic axis: it was an error of the values, when the graph
     * was made, or of its lower limit */
    static const char *const log_axis = "  axis:\n    left:\n      scale: log\n      max: ";
    ssnprintf(text, sizeof(text), "heatmap:\n  query: m\n%s0\n", log_axis);
    OK(fails_with(text, "with a logarithmic axis the upper limit has to be more than zero"));
    ssnprintf(text, sizeof(text), "heatmap:\n  query: m\n%s-5\n", log_axis);
    OK(fails_with(text, "with a logarithmic axis the upper limit has to be more than zero"));
    ssnprintf(text, sizeof(text), "heatmap:\n  query: m\n%s5\n", log_axis);
    OK(parses(text));
    /* with names in the rows the limits are not used */
    ssnprintf(text, sizeof(text), "heatmap:\n  query: m\n  buckets:\n    label: le\n%s0\n",
              log_axis);
    OK(parses(text));

    /* the consolidation that was set is not the default one of the type */
    CHECK_ZERO(graph_def_init(&def));
    CHECK_ZERO(graph_def_set(&def, "consolidation", "max", errbuf));
    CHECK_ZERO(graph_def_set_state_timeline(&def, "a", NULL, errbuf));
    EXPECT_EQ_STR("max", def.consolidation);
    graph_def_reset(&def);
    CHECK_ZERO(graph_def_init(&def));
    OK(graph_def_set(&def, "consolidation", "rate", errbuf) != 0);
    CHECK_ZERO(graph_def_set_state_timeline(&def, "a", NULL, errbuf));
    EXPECT_EQ_STR("last", def.consolidation);
    graph_def_reset(&def);

    return 0;
}

/* The names of the values of a gauge are a thousand at most: every one is compared with
 * the ones before, and a template of a megabyte took seconds */
DEF_TEST(state_values_limit)
{
    static char text[32768];
    for (int num = 1000; num <= 1001; num++) {
        sstrncpy(text, "state-timeline:\n  query: up\n  state:\n    values:\n", sizeof(text));
        size_t len = strlen(text);
        for (int i = 0; i < num; i++)
            len += (size_t)ssnprintf(text + len, sizeof(text) - len, "      %d: %s\n", i,
                                     i == 0 ? "DOWN" : "UP");
        if (num == 1000)
            OK(parses(text));
        else
            OK(fails_with(text, "state-timeline.state.values: there are more than 1000 values"));
    }
    return 0;
}

int main(void)
{
    RUN_TEST(template);
    RUN_TEST(errors);
    RUN_TEST(check_again);
    RUN_TEST(load_checks);
    RUN_TEST(details);
    RUN_TEST(params);
    RUN_TEST(params_size);
    RUN_TEST(params_size_tail);
    RUN_TEST(review_medium);
    RUN_TEST(review_low);
    RUN_TEST(find);
    RUN_TEST(heatmap);
    RUN_TEST(state_timeline);
    RUN_TEST(formats);
    RUN_TEST(options);
    RUN_TEST(rrdtool_options);
    RUN_TEST(palette);
    RUN_TEST(times);
    RUN_TEST(review);
    RUN_TEST(values);
    RUN_TEST(numbers);
    RUN_TEST(options_ignored);
    RUN_TEST(state_values_limit);

    END_TEST;
}
