// SPDX-License-Identifier: GPL-2.0-only

#include "ncollectd.h"
#include "libutils/strbuf.h"
#include "libutils/common.h"
#include "libxson/struct.h"
#include "libtest/testing.h"

typedef struct {
    char *name;
    int64_t port;
} endpoint_t;

typedef struct {
    char *key;
    char *value;
} tag_t;

typedef struct {
    char *key;
    uint64_t value;
} hits_t;

typedef struct {
    char *id;
    char *name;
    int64_t port;
} named_endpoint_t;

typedef struct {
    char *name;
    bool enabled;
    int64_t retries;
    uint64_t size;
    double ratio;
    endpoint_t *primary;
    endpoint_t *endpoints;
    size_t endpoints_num;
    bool *flags;
    size_t flags_num;
    int64_t *offsets;
    size_t offsets_num;
    uint64_t *sizes;
    size_t sizes_num;
    double *weights;
    size_t weights_num;
    char **tags;
    size_t tags_num;
    tag_t *labels;
    size_t labels_num;
    hits_t *counters;
    size_t counters_num;
    named_endpoint_t *backends;
    size_t backends_num;
} service_t;

static const xson_struct_attr_t endpoint_attrs[] = {
    XSON_STRUCT_STRING("name", endpoint_t, name, NULL),
    XSON_STRUCT_INT64("port", endpoint_t, port, 80),
    XSON_STRUCT_END
};

static const xson_struct_attr_t named_endpoint_attrs[] = {
    XSON_STRUCT_STRING("name", named_endpoint_t, name, "unnamed"),
    XSON_STRUCT_INT64("port", named_endpoint_t, port, 80),
    XSON_STRUCT_END
};

static const xson_struct_attr_t service_attrs[] = {
    XSON_STRUCT_STRING("name", service_t, name, "default"),
    XSON_STRUCT_BOOLEAN("enabled", service_t, enabled, true),
    XSON_STRUCT_INT64("retries", service_t, retries, -3),
    XSON_STRUCT_UINT64("size", service_t, size, 1024),
    XSON_STRUCT_DOUBLE("ratio", service_t, ratio, 0.5),
    XSON_STRUCT_OBJECT("primary", service_t, primary, endpoint_t, endpoint_attrs),
    XSON_STRUCT_ARRAY_OBJECT("endpoints", service_t, endpoints, endpoints_num,
                             endpoint_t, endpoint_attrs),
    XSON_STRUCT_ARRAY_BOOLEAN("flags", service_t, flags, flags_num),
    XSON_STRUCT_ARRAY_INT64("offsets", service_t, offsets, offsets_num),
    XSON_STRUCT_ARRAY_UINT64("sizes", service_t, sizes, sizes_num),
    XSON_STRUCT_ARRAY_DOUBLE("weights", service_t, weights, weights_num),
    XSON_STRUCT_ARRAY_STRING("tags", service_t, tags, tags_num),
    XSON_STRUCT_MAP_STRING("labels", service_t, labels, labels_num, tag_t, key, value),
    XSON_STRUCT_MAP_UINT64("counters", service_t, counters, counters_num, hits_t, key, value),
    XSON_STRUCT_MAP_OBJECT("backends", service_t, backends, backends_num,
                           named_endpoint_t, id, named_endpoint_attrs),
    XSON_STRUCT_END
};

/* a struct that contains itself */
typedef struct node_s {
    int64_t value;
    struct node_s *next;
    struct node_s *children;
    size_t children_num;
} node_t;

static const xson_struct_attr_t node_attrs[] = {
    XSON_STRUCT_INT64("value", node_t, value, 0),
    XSON_STRUCT_OBJECT("next", node_t, next, node_t, node_attrs),
    XSON_STRUCT_ARRAY_OBJECT("children", node_t, children, children_num, node_t, node_attrs),
    XSON_STRUCT_END
};

static const char *service_json =
    "{\"name\":\"web\",\"enabled\":false,\"retries\":5,\"size\":18446744073709551615,"
    "\"ratio\":0.25,\"primary\":{\"name\":\"a\",\"port\":8080},"
    "\"endpoints\":[{\"name\":\"b\",\"port\":1},{\"name\":null,\"port\":80},{\"name\":\"d\",\"port\":3}],"
    "\"flags\":[true,false,true],\"offsets\":[-1,0,9223372036854775807],"
    "\"sizes\":[0,1,2,3,4],\"weights\":[1.5,-2],\"tags\":[\"x\",\"\",\"z\"],"
    "\"labels\":{\"env\":\"prod\",\"dc\":\"eu\"},\"counters\":{\"hits\":10,\"miss\":2},"
    "\"backends\":{\"b1\":{\"name\":\"one\",\"port\":81},\"b2\":{\"name\":\"unnamed\",\"port\":80}}}";

static int check_service(service_t *s)
{
    OK(s != NULL);
    EXPECT_EQ_STR("web", s->name);
    EXPECT_EQ_INT(0, s->enabled);
    EXPECT_EQ_INT(5, s->retries);
    EXPECT_EQ_UINT64(UINT64_MAX, s->size);
    EXPECT_EQ_DOUBLE(0.25, s->ratio);
    OK(s->primary != NULL);
    EXPECT_EQ_STR("a", s->primary->name);
    EXPECT_EQ_INT(8080, s->primary->port);
    EXPECT_EQ_INT(3, s->endpoints_num);
    EXPECT_EQ_STR("b", s->endpoints[0].name);
    EXPECT_EQ_INT(1, s->endpoints[0].port);
    OK(s->endpoints[1].name == NULL);
    EXPECT_EQ_INT(80, s->endpoints[1].port);
    EXPECT_EQ_STR("d", s->endpoints[2].name);
    EXPECT_EQ_INT(3, s->endpoints[2].port);
    EXPECT_EQ_INT(3, s->flags_num);
    OK(s->flags[0] && !s->flags[1] && s->flags[2]);
    EXPECT_EQ_INT(3, s->offsets_num);
    OK((s->offsets[0] == -1) && (s->offsets[1] == 0) && (s->offsets[2] == INT64_MAX));
    EXPECT_EQ_INT(5, s->sizes_num);
    OK((s->sizes[0] == 0) && (s->sizes[4] == 4));
    EXPECT_EQ_INT(2, s->weights_num);
    EXPECT_EQ_DOUBLE(1.5, s->weights[0]);
    EXPECT_EQ_DOUBLE(-2, s->weights[1]);
    EXPECT_EQ_INT(3, s->tags_num);
    EXPECT_EQ_STR("x", s->tags[0]);
    EXPECT_EQ_STR("", s->tags[1]);
    EXPECT_EQ_STR("z", s->tags[2]);
    EXPECT_EQ_INT(2, s->labels_num);
    EXPECT_EQ_STR("env", s->labels[0].key);
    EXPECT_EQ_STR("prod", s->labels[0].value);
    EXPECT_EQ_STR("dc", s->labels[1].key);
    EXPECT_EQ_STR("eu", s->labels[1].value);
    EXPECT_EQ_INT(2, s->counters_num);
    EXPECT_EQ_STR("hits", s->counters[0].key);
    EXPECT_EQ_UINT64(10, s->counters[0].value);
    EXPECT_EQ_STR("miss", s->counters[1].key);
    EXPECT_EQ_UINT64(2, s->counters[1].value);
    EXPECT_EQ_INT(2, s->backends_num);
    EXPECT_EQ_STR("b1", s->backends[0].id);
    EXPECT_EQ_STR("one", s->backends[0].name);
    EXPECT_EQ_INT(81, s->backends[0].port);
    EXPECT_EQ_STR("b2", s->backends[1].id);
    EXPECT_EQ_STR("unnamed", s->backends[1].name);
    EXPECT_EQ_INT(80, s->backends[1].port);
    return 0;
}

static service_t *parse_json(const char *input, char *errbuf, size_t errbuf_size)
{
    return xson_struct_parse_object(sizeof(service_t), service_attrs, input, errbuf, errbuf_size);
}

DEF_TEST(json)
{
    char errbuf[256];
    service_t *s = parse_json(service_json, errbuf, sizeof(errbuf));
    EXPECT_EQ_STR("", errbuf);
    if (check_service(s) != 0)
        return -1;

    /* the struct is rendered as it was parsed */
    strbuf_t buf = STRBUF_CREATE;
    EXPECT_EQ_INT(0, xson_struct_render(s, service_attrs, &buf, XSON_RENDER_TYPE_JSON, 0));
    EXPECT_EQ_STR(service_json, buf.ptr);
    strbuf_destroy(&buf);

    xson_struct_free(s, service_attrs);
    return 0;
}

DEF_TEST(defaults)
{
    char errbuf[256];
    service_t *s = parse_json("{}", errbuf, sizeof(errbuf));
    OK(s != NULL);
    EXPECT_EQ_STR("default", s->name);
    EXPECT_EQ_INT(1, s->enabled);
    EXPECT_EQ_INT(-3, s->retries);
    EXPECT_EQ_UINT64(1024, s->size);
    EXPECT_EQ_DOUBLE(0.5, s->ratio);
    OK(s->primary == NULL);
    OK((s->endpoints == NULL) && (s->endpoints_num == 0));
    OK((s->tags == NULL) && (s->tags_num == 0));
    OK((s->labels == NULL) && (s->labels_num == 0));

    strbuf_t buf = STRBUF_CREATE;
    EXPECT_EQ_INT(0, xson_struct_render(s, service_attrs, &buf, XSON_RENDER_TYPE_JSON, 0));
    EXPECT_EQ_STR("{\"name\":\"default\",\"enabled\":true,\"retries\":-3,\"size\":1024,"
                  "\"ratio\":0.5,\"primary\":null,\"endpoints\":[],\"flags\":[],\"offsets\":[],"
                  "\"sizes\":[],\"weights\":[],\"tags\":[],\"labels\":{},\"counters\":{},"
                  "\"backends\":{}}", buf.ptr);
    strbuf_destroy(&buf);
    xson_struct_free(s, service_attrs);

    /* the objects have their own defaults */
    s = parse_json("{\"primary\":{},\"endpoints\":[{},null],\"backends\":{\"a\":{},\"b\":null}}",
                   errbuf, sizeof(errbuf));
    OK(s != NULL);
    OK(s->primary->name == NULL);
    EXPECT_EQ_INT(80, s->primary->port);
    EXPECT_EQ_INT(2, s->endpoints_num);
    EXPECT_EQ_INT(80, s->endpoints[0].port);
    EXPECT_EQ_INT(80, s->endpoints[1].port);
    EXPECT_EQ_INT(2, s->backends_num);
    EXPECT_EQ_STR("unnamed", s->backends[0].name);
    EXPECT_EQ_STR("b", s->backends[1].id);
    EXPECT_EQ_STR("unnamed", s->backends[1].name);
    xson_struct_free(s, service_attrs);

    /* the struct can be on the stack */
    service_t st;
    EXPECT_EQ_INT(0, xson_struct_init(&st, service_attrs));
    EXPECT_EQ_STR("default", st.name);
    EXPECT_EQ_INT(-3, st.retries);
    xson_struct_reset(&st, service_attrs);
    OK(st.name == NULL);
    EXPECT_EQ_INT(0, st.retries);

    return 0;
}

DEF_TEST(values)
{
    char errbuf[256];

    /* the unknown keys are ignored */
    service_t *s = parse_json("{\"x\":1,\"y\":{\"name\":[1,{\"a\":null}],\"z\":\"\"},\"retries\":7,"
                              "\"w\":[[],{}],\"primary\":{\"q\":{\"port\":1},\"port\":2}}",
                              errbuf, sizeof(errbuf));
    OK(s != NULL);
    EXPECT_EQ_STR("default", s->name);
    EXPECT_EQ_INT(7, s->retries);
    EXPECT_EQ_INT(2, s->primary->port);
    xson_struct_free(s, service_attrs);

    /* a null removes the strings, the objects and the arrays */
    s = parse_json("{\"name\":null,\"enabled\":null,\"retries\":null,\"primary\":null,"
                   "\"tags\":null,\"labels\":null,\"counters\":{\"a\":null}}",
                   errbuf, sizeof(errbuf));
    OK(s != NULL);
    OK(s->name == NULL);
    EXPECT_EQ_INT(1, s->enabled);
    EXPECT_EQ_INT(-3, s->retries);
    OK(s->primary == NULL);
    EXPECT_EQ_INT(0, s->tags_num);
    EXPECT_EQ_INT(0, s->labels_num);
    EXPECT_EQ_INT(1, s->counters_num);
    EXPECT_EQ_UINT64(0, s->counters[0].value);
    xson_struct_free(s, service_attrs);

    /* the last value of a repeated key is used */
    s = parse_json("{\"name\":\"a\",\"primary\":{\"name\":\"a\"},\"tags\":[\"a\",\"b\"],"
                   "\"labels\":{\"a\":\"b\"},\"endpoints\":[{\"name\":\"a\"}],"
                   "\"name\":\"b\",\"primary\":{\"port\":1},\"tags\":[\"c\"],"
                   "\"labels\":{\"c\":\"d\",\"c\":\"e\"},\"endpoints\":[]}",
                   errbuf, sizeof(errbuf));
    OK(s != NULL);
    EXPECT_EQ_STR("b", s->name);
    OK(s->primary->name == NULL);
    EXPECT_EQ_INT(1, s->primary->port);
    EXPECT_EQ_INT(1, s->tags_num);
    EXPECT_EQ_STR("c", s->tags[0]);
    EXPECT_EQ_INT(2, s->labels_num);
    EXPECT_EQ_STR("e", s->labels[1].value);
    EXPECT_EQ_INT(0, s->endpoints_num);
    xson_struct_free(s, service_attrs);

    /* the limits of the numbers */
    s = parse_json("{\"retries\":-9223372036854775808,\"size\":0,\"ratio\":1e300,"
                   "\"weights\":[1,-0.5e-3]}", errbuf, sizeof(errbuf));
    OK(s != NULL);
    OK(s->retries == INT64_MIN);
    EXPECT_EQ_UINT64(0, s->size);
    EXPECT_EQ_DOUBLE(1e300, s->ratio);
    EXPECT_EQ_DOUBLE(-0.5e-3, s->weights[1]);
    xson_struct_free(s, service_attrs);

    /* large arrays */
    strbuf_t buf = STRBUF_CREATE;
    strbuf_putstr(&buf, "{\"offsets\":[");
    for (int i = 0; i < 1000; i++)
        strbuf_printf(&buf, "%s%d", i > 0 ? "," : "", i);
    strbuf_putstr(&buf, "]}");
    s = parse_json(buf.ptr, errbuf, sizeof(errbuf));
    strbuf_destroy(&buf);
    OK(s != NULL);
    EXPECT_EQ_INT(1000, s->offsets_num);
    EXPECT_EQ_INT(999, s->offsets[999]);
    xson_struct_free(s, service_attrs);

    /* a struct that contains itself */
    node_t *n = xson_struct_parse_object(sizeof(node_t), node_attrs,
        "{\"value\":1,\"next\":{\"value\":2,\"next\":{\"value\":3}},"
        "\"children\":[{\"value\":4,\"children\":[{\"value\":5},{\"value\":6}]}]}",
        errbuf, sizeof(errbuf));
    OK(n != NULL);
    EXPECT_EQ_INT(3, n->next->next->value);
    OK(n->next->next->next == NULL);
    EXPECT_EQ_INT(6, n->children[0].children[1].value);
    xson_struct_free(n, node_attrs);

    return 0;
}

static char *parse_error(const char *input)
{
    static char errbuf[512];
    service_t *s = parse_json(input, errbuf, sizeof(errbuf));
    if (s != NULL) {
        xson_struct_free(s, service_attrs);
        return "no error";
    }
    errbuf[strcspn(errbuf, "\n")] = '\0';
    return errbuf;
}

DEF_TEST(errors)
{
    EXPECT_EQ_STR("expected an object, found an array at line 1", parse_error("[]"));
    EXPECT_EQ_STR("expected an object, found a string at line 1", parse_error("\"a\""));
    EXPECT_EQ_STR("expected an object, found a null at line 1", parse_error("null"));
    EXPECT_EQ_STR("parse error: premature EOF", parse_error(""));
    EXPECT_EQ_STR("parse error: premature EOF", parse_error("{\"name\":\"a\""));
    EXPECT_EQ_STR("parse error: invalid object key (must be a string)", parse_error("{1:2}"));
    EXPECT_EQ_STR("expected a string for 'name', found a number at line 2",
                  parse_error("{\n\"name\":1}"));
    EXPECT_EQ_STR("expected a string for 'name', found a boolean at line 1",
                  parse_error("{\"name\":true}"));
    EXPECT_EQ_STR("expected a string for 'name', found an object at line 1",
                  parse_error("{\"name\":{}}"));
    EXPECT_EQ_STR("expected a boolean for 'enabled', found a string at line 1",
                  parse_error("{\"enabled\":\"true\"}"));
    EXPECT_EQ_STR("expected an integer for 'retries', found a string at line 1",
                  parse_error("{\"retries\":\"1\"}"));
    EXPECT_EQ_STR("expected an integer for 'retries', found a number that is not an integer "
                  "at line 1", parse_error("{\"retries\":1.5}"));
    EXPECT_EQ_STR("expected an integer for 'retries', found a number that is not an integer "
                  "at line 1", parse_error("{\"retries\":1e3}"));
    EXPECT_EQ_STR("the number for 'retries' is out of range at line 1",
                  parse_error("{\"retries\":9223372036854775808}"));
    EXPECT_EQ_STR("the number for 'size' is out of range at line 1",
                  parse_error("{\"size\":-1}"));
    EXPECT_EQ_STR("the number for 'size' is out of range at line 1",
                  parse_error("{\"size\":18446744073709551616}"));
    EXPECT_EQ_STR("expected an unsigned integer for 'size', found a number that is not "
                  "an unsigned integer at line 1", parse_error("{\"size\":1.0}"));
    EXPECT_EQ_STR("the number for 'ratio' is out of range at line 1",
                  parse_error("{\"ratio\":1e999}"));
    EXPECT_EQ_STR("expected an object for 'primary', found an array at line 1",
                  parse_error("{\"primary\":[]}"));
    EXPECT_EQ_STR("expected an object for 'primary', found a number at line 1",
                  parse_error("{\"primary\":1}"));
    EXPECT_EQ_STR("expected an integer for 'port', found a string at line 3",
                  parse_error("{\"primary\":{\"name\":\"a\",\n\"x\":1,\n\"port\":\"b\"}}"));
    EXPECT_EQ_STR("expected an array for 'endpoints', found an object at line 1",
                  parse_error("{\"endpoints\":{}}"));
    EXPECT_EQ_STR("expected an object for 'endpoints', found a number at line 1",
                  parse_error("{\"endpoints\":[{},1]}"));
    EXPECT_EQ_STR("expected an integer for 'offsets', found an array at line 1",
                  parse_error("{\"offsets\":[1,[2]]}"));
    EXPECT_EQ_STR("expected a string for 'tags', found a number at line 1",
                  parse_error("{\"tags\":[\"a\",\"b\",3]}"));
    EXPECT_EQ_STR("expected an object for 'labels', found an array at line 1",
                  parse_error("{\"labels\":[]}"));
    EXPECT_EQ_STR("expected a string for 'labels', found a number at line 1",
                  parse_error("{\"labels\":{\"a\":\"b\",\"c\":1}}"));
    EXPECT_EQ_STR("expected an object for 'backends', found a string at line 1",
                  parse_error("{\"backends\":{\"a\":{},\"b\":\"c\"}}"));

    /* without error buffer */
    OK(xson_struct_parse_object(sizeof(service_t), service_attrs, "{\"name\":1}", NULL, 0) == NULL);

    return 0;
}

DEF_TEST(syaml)
{
    const char *input =
        "name: web\n"
        "enabled: false\n"
        "retries: 5\n"
        "size: 18446744073709551615\n"
        "ratio: 0.25\n"
        "unknown:\n"
        "  - a: b\n"
        "primary:\n"
        "  name: a\n"
        "  port: 8080\n"
        "endpoints:\n"
        "  - name: b\n"
        "    port: 1\n"
        "  - name:\n"
        "    port: 80\n"
        "  - name: d\n"
        "    port: 3\n"
        "flags:\n"
        "  - true\n"
        "  - false\n"
        "  - true\n"
        "offsets:\n"
        "  - -1\n"
        "  - 0\n"
        "  - 9223372036854775807\n"
        "sizes:\n"
        "  - 0\n  - 1\n  - 2\n  - 3\n  - 4\n"
        "weights:\n"
        "  - 1.5\n"
        "  - -2\n"
        "tags:\n"
        "  - x\n"
        "  - ''\n"
        "  - z\n"
        "labels:\n"
        "  env: prod\n"
        "  dc: eu\n"
        "counters:\n"
        "  hits: 10\n"
        "  miss: 2\n"
        "backends:\n"
        "  b1:\n"
        "    name: one\n"
        "    port: 81\n"
        "  b2:\n";
    char errbuf[256];
    service_t *s = xson_struct_parse(XSON_RENDER_TYPE_SYAML, sizeof(*s), service_attrs,
                                     input, strlen(input), errbuf, sizeof(errbuf));
    EXPECT_EQ_STR("", errbuf);
    OK(s != NULL);
    /* an empty value is an empty string for a string */
    EXPECT_EQ_STR("", s->endpoints[1].name);
    free(s->endpoints[1].name);
    s->endpoints[1].name = NULL;
    if (check_service(s) != 0)
        return -1;
    xson_struct_free(s, service_attrs);

    /* the type of a scalar is the type of the field */
    input = "name: 123\nlabels:\n  a: true\n  b: 1.5\ntags:\n  - null\n  - 1\nprimary:\nflags:\n";
    s = xson_struct_parse(XSON_RENDER_TYPE_SYAML, sizeof(*s), service_attrs,
                          input, strlen(input), errbuf, sizeof(errbuf));
    OK(s != NULL);
    EXPECT_EQ_STR("123", s->name);
    EXPECT_EQ_STR("true", s->labels[0].value);
    EXPECT_EQ_STR("1.5", s->labels[1].value);
    EXPECT_EQ_STR("null", s->tags[0]);
    EXPECT_EQ_STR("1", s->tags[1]);
    OK(s->primary == NULL);
    EXPECT_EQ_INT(0, s->flags_num);
    xson_struct_free(s, service_attrs);

    input = "name: web\nprimary:\n  port: abc\n";
    OK(xson_struct_parse(XSON_RENDER_TYPE_SYAML, sizeof(*s), service_attrs,
                         input, strlen(input), errbuf, sizeof(errbuf)) == NULL);
    EXPECT_EQ_STR("expected an integer for 'port', found a string at line 3", errbuf);

    input = "enabled: yes\n";
    OK(xson_struct_parse(XSON_RENDER_TYPE_SYAML, sizeof(*s), service_attrs,
                         input, strlen(input), errbuf, sizeof(errbuf)) == NULL);
    EXPECT_EQ_STR("expected a boolean for 'enabled', found a string at line 1", errbuf);

    input = "ratio: 0x10\n";
    OK(xson_struct_parse(XSON_RENDER_TYPE_SYAML, sizeof(*s), service_attrs,
                         input, strlen(input), errbuf, sizeof(errbuf)) == NULL);
    EXPECT_EQ_STR("invalid number for 'ratio' at line 1", errbuf);

    input = "primary: abc\n";
    OK(xson_struct_parse(XSON_RENDER_TYPE_SYAML, sizeof(*s), service_attrs,
                         input, strlen(input), errbuf, sizeof(errbuf)) == NULL);
    EXPECT_EQ_STR("expected an object for 'primary', found a string at line 1", errbuf);

    input = "name: web\n  bad: [\n";
    OK(xson_struct_parse(XSON_RENDER_TYPE_SYAML, sizeof(*s), service_attrs,
                         input, strlen(input), errbuf, sizeof(errbuf)) == NULL);
    errbuf[strcspn(errbuf, "\n")] = '\0';
    EXPECT_EQ_STR("lexical error: mapping values are not allowed here at line 2, column 6", errbuf);

    return 0;
}

DEF_TEST(bson)
{
    char errbuf[256];
    service_t *s = parse_json(service_json, errbuf, sizeof(errbuf));
    OK(s != NULL);

    /* render as bson and parse it back */
    strbuf_t buf = STRBUF_CREATE;
    EXPECT_EQ_INT(0, xson_struct_render(s, service_attrs, &buf, XSON_RENDER_TYPE_BSON, 0));
    xson_struct_free(s, service_attrs);

    s = xson_struct_parse(XSON_RENDER_TYPE_BSON, sizeof(*s), service_attrs,
                          buf.ptr, strbuf_len(&buf), errbuf, sizeof(errbuf));
    EXPECT_EQ_STR("", errbuf);
    if (check_service(s) != 0)
        return -1;
    xson_struct_free(s, service_attrs);

    /* truncated */
    OK(xson_struct_parse(XSON_RENDER_TYPE_BSON, sizeof(*s), service_attrs,
                         buf.ptr, strbuf_len(&buf) - 1, errbuf, sizeof(errbuf)) == NULL);
    char expect[64];
    ssnprintf(expect, sizeof(expect), "parse error: premature EOF at byte %zu",
              strbuf_len(&buf) - 1);
    errbuf[strcspn(errbuf, "\n")] = '\0';
    const char *expect_str = expect;
    EXPECT_EQ_STR(expect_str, errbuf);

    /* if it does not fit in a fixed buffer the render fails */
    char fixed[32];
    strbuf_t fbuf = STRBUF_CREATE_STATIC(fixed);
    s = parse_json(service_json, errbuf, sizeof(errbuf));
    OK(s != NULL);
    EXPECT_EQ_INT(-1, xson_struct_render(s, service_attrs, &fbuf, XSON_RENDER_TYPE_BSON, 0));
    OK(strbuf_len(&fbuf) < sizeof(fixed));
    EXPECT_EQ_INT(0, memcmp(fixed, buf.ptr, strbuf_len(&fbuf)));
    EXPECT_EQ_INT(0, fixed[strbuf_len(&fbuf)]);
    xson_struct_free(s, service_attrs);
    strbuf_destroy(&buf);

    /* a string for a number, and a not finite number */
    const char input[] = "\xb0\x84\x00\x00\x00\x07" "retries" "\x71\x01" "1" "\xc0";
    OK(xson_struct_parse(XSON_RENDER_TYPE_BSON, sizeof(*s), service_attrs,
                         input, sizeof(input) - 1, errbuf, sizeof(errbuf)) == NULL);
    EXPECT_EQ_STR("expected an integer for 'retries', found a string at byte 16", errbuf);

    const char inf[] = "\xb0\x81\x05" "ratio" "\x64\x7f\x80\x00\x00\xc0";
    s = xson_struct_parse(XSON_RENDER_TYPE_BSON, sizeof(*s), service_attrs,
                          inf, sizeof(inf) - 1, errbuf, sizeof(errbuf));
    OK(s != NULL);
    OK(s->ratio > 1e308);
    xson_struct_free(s, service_attrs);

    return 0;
}

int main(void)
{
    RUN_TEST(json);
    RUN_TEST(defaults);
    RUN_TEST(values);
    RUN_TEST(errors);
    RUN_TEST(syaml);
    RUN_TEST(bson);

    END_TEST;
}
