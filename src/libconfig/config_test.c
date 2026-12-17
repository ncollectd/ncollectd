// SPDX-License-Identifier: GPL-2.0-only

#define DBL_PRECISION 1e-9

#include "ncollectd.h"
#include "plugin.h"
#include "libconfig/config.h"
#include "libutils/config.h"
#include "libutils/exec.h"
#include "libtest/testing.h"

static config_item_t *parse(const char *str)
{
    char buffer[1024];
    size_t len = strlen(str);
    if (len >= sizeof(buffer))
        return NULL;
    memcpy(buffer, str, len + 1);
    return config_parse_buffer(buffer, len);
}

DEF_TEST(numbers)
{
    config_item_t *ci = parse("a 10\n"
                              "b 1.5\n"
                              "c 0x10\n"
                              "d 010\n"
                              "e -3\n"
                              "f 1e3\n");
    CHECK_NOT_NULL(ci);
    EXPECT_EQ_INT(6, ci->children_num);

    double want[] = { 10.0, 1.5, 16.0, 8.0, -3.0, 1000.0 };
    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;
        EXPECT_EQ_INT(1, child->values_num);
        EXPECT_EQ_INT(CONFIG_TYPE_NUMBER, child->values[0].type);
        EXPECT_EQ_DOUBLE_STR(want[i], child->values[0].value.number, child->key);
    }

    config_free(ci);
    return 0;
}

DEF_TEST(durations)
{
    config_item_t *ci = parse("interval 10s\n"
                              "timeout 5m\n"
                              "expire 1h30m\n"
                              "jitter 250ms\n"
                              "delay 1.5h\n"
                              "half .5s\n"
                              "offset -2s\n"
                              "plus +1m\n"
                              "retention 2w1d\n"
                              "year 1y\n");
    CHECK_NOT_NULL(ci);
    EXPECT_EQ_INT(10, ci->children_num);

    double want[] = { 10.0, 300.0, 5400.0, 0.25, 5400.0, 0.5, -2.0, 60.0,
                      15 * 86400.0, 365 * 86400.0 };
    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;
        EXPECT_EQ_INT(1, child->values_num);
        EXPECT_EQ_INT(CONFIG_TYPE_DURATION, child->values[0].type);
        EXPECT_EQ_DOUBLE_STR(want[i], child->values[0].value.number, child->key);
    }

    config_free(ci);
    return 0;
}

DEF_TEST(mixed)
{
    /* Durations mixed with other values, as in "interval 10s jitter 1s" */
    config_item_t *ci = parse("interval 10s offset 2s jitter 300ms\n"
                              "interval jitter 100ms\n"
                              "quoted \"5m\"\n"
                              "address 192.168.1.1:8080\n"
                              "block 1m {\n"
                              "    inner 2s\n"
                              "}\n");
    CHECK_NOT_NULL(ci);
    EXPECT_EQ_INT(5, ci->children_num);

    config_item_t *child = ci->children;
    EXPECT_EQ_INT(5, child->values_num);
    EXPECT_EQ_INT(CONFIG_TYPE_DURATION, child->values[0].type);
    EXPECT_EQ_DOUBLE(10.0, child->values[0].value.number);
    EXPECT_EQ_INT(CONFIG_TYPE_STRING, child->values[1].type);
    EXPECT_EQ_STR("offset", child->values[1].value.string);
    EXPECT_EQ_DOUBLE(2.0, child->values[2].value.number);
    EXPECT_EQ_STR("jitter", child->values[3].value.string);
    EXPECT_EQ_DOUBLE(0.3, child->values[4].value.number);

    child = ci->children + 1;
    EXPECT_EQ_INT(2, child->values_num);
    EXPECT_EQ_STR("jitter", child->values[0].value.string);
    EXPECT_EQ_DOUBLE(0.1, child->values[1].value.number);

    /* A quoted duration is still a string */
    child = ci->children + 2;
    EXPECT_EQ_INT(1, child->values_num);
    EXPECT_EQ_INT(CONFIG_TYPE_STRING, child->values[0].type);
    EXPECT_EQ_STR("5m", child->values[0].value.string);

    child = ci->children + 3;
    EXPECT_EQ_INT(CONFIG_TYPE_STRING, child->values[0].type);
    EXPECT_EQ_STR("192.168.1.1:8080", child->values[0].value.string);

    child = ci->children + 4;
    EXPECT_EQ_INT(1, child->values_num);
    EXPECT_EQ_DOUBLE(60.0, child->values[0].value.number);
    EXPECT_EQ_INT(1, child->children_num);
    EXPECT_EQ_DOUBLE(2.0, child->children[0].values[0].value.number);

    config_free(ci);
    return 0;
}

DEF_TEST(sizes)
{
    struct {
        const char *str;
        double bytes;
    } cases[] = {
        { "10MiB",  10485760.0      },
        { "1GiB",   1073741824.0    },
        { "1.5TB",  1500000000000.0 },
        { "10kB",   10000.0         },
        { "512B",   512.0           },
        { "1e3B",   1000.0          },
        { "10mb",   10000000.0      },
        { "10mib",  10485760.0      },
        { "-1kB",   -1000.0         },
    };

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        char buffer[256];
        snprintf(buffer, sizeof(buffer), "a %s\n", cases[i].str);
        config_item_t *ci = parse(buffer);
        CHECK_NOT_NULL(ci);
        EXPECT_EQ_INT(1, ci->children[0].values_num);
        EXPECT_EQ_INT(CONFIG_TYPE_SIZE, ci->children[0].values[0].type);
        EXPECT_EQ_DOUBLE_STR(cases[i].bytes, ci->children[0].values[0].value.number,
                             cases[i].str);
        config_free(ci);
    }

    /* With a space they are a number and a string, quoted they are a string */
    config_item_t *ci = parse("a 10 MiB\nb \"10MiB\"\n");
    CHECK_NOT_NULL(ci);
    EXPECT_EQ_INT(2, ci->children[0].values_num);
    EXPECT_EQ_DOUBLE(10.0, ci->children[0].values[0].value.number);
    EXPECT_EQ_STR("MiB", ci->children[0].values[1].value.string);
    EXPECT_EQ_INT(1, ci->children[1].values_num);
    EXPECT_EQ_STR("10MiB", ci->children[1].values[0].value.string);
    config_free(ci);

    return 0;
}

DEF_TEST(unquoted_strings)
{
    const char *cases[] = {
        "foo", "foo-bar_1", "ms", "online", "e10", "On",
        "10.0.0.1", "10.0.0.1:80", "10.0.0.1:65535", "::", "::1", "fe80::1",
        "::ffff:10.0.0.1", "[::1]", "[::1]:8080", "1:2:3:4:5:6:7:8",
    };

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        char buffer[256];
        snprintf(buffer, sizeof(buffer), "a %s\n", cases[i]);
        config_item_t *ci = parse(buffer);
        CHECK_NOT_NULL(ci);
        EXPECT_EQ_INT(1, ci->children[0].values_num);
        EXPECT_EQ_INT(CONFIG_TYPE_STRING, ci->children[0].values[0].type);
        EXPECT_EQ_STR(cases[i], ci->children[0].values[0].value.string);
        config_free(ci);
    }

    return 0;
}

DEF_TEST(regex)
{
    config_item_t *ci = parse("a /foo/\n"
                              "b /^eth[0-9]+$/ /a b/\n"
                              "c /var\\/log/\n"
                              "d /foo/# comment\n"
                              "e /foo/{\n"
                              "}\n"
                              "f /foo/\\\n"
                              " bar\n"
                              "g \"/var/log\"\n"
                              "h '/var/log'\n");
    CHECK_NOT_NULL(ci);
    EXPECT_EQ_INT(8, ci->children_num);

    const char *want[] = { "foo", "^eth[0-9]+$", "var/log", "foo", "foo", "foo" };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(want); i++) {
        EXPECT_EQ_INT(CONFIG_TYPE_REGEX, ci->children[i].values[0].type);
        EXPECT_EQ_STR(want[i], ci->children[i].values[0].value.string);
    }
    EXPECT_EQ_INT(2, ci->children[1].values_num);
    EXPECT_EQ_STR("a b", ci->children[1].values[1].value.string);
    EXPECT_EQ_INT(2, ci->children[5].values_num);

    for (size_t i = 6; i < 8; i++) {
        EXPECT_EQ_INT(CONFIG_TYPE_STRING, ci->children[i].values[0].type);
        EXPECT_EQ_STR("/var/log", ci->children[i].values[0].value.string);
    }

    config_free(ci);
    return 0;
}

DEF_TEST(delimiters)
{
    /* The braces, the comments and the continued lines end a value */
    config_item_t *ci = parse("plugin load{\n"
                              "    a 10s}\n"
                              "b \"x\"{\n"
                              "}\n"
                              "c 'x'{\n"
                              "}\n"
                              "d{\n"
                              "    e foo#comment\n"
                              "}\n"
                              "f 1\\\n"
                              " 2\n"
                              "g 1\t2 \n"
                              "h '''it's\n"
                              "x'''\n"
                              "i '' \"\"\n"
                              "j 'it\\'s'\n"
                              "k 1");
    CHECK_NOT_NULL(ci);
    EXPECT_EQ_INT(10, ci->children_num);
    EXPECT_EQ_STR("load", ci->children[0].values[0].value.string);
    EXPECT_EQ_INT(1, ci->children[0].children_num);
    EXPECT_EQ_DOUBLE(10.0, ci->children[0].children[0].values[0].value.number);
    EXPECT_EQ_STR("x", ci->children[1].values[0].value.string);
    EXPECT_EQ_STR("x", ci->children[2].values[0].value.string);
    EXPECT_EQ_STR("foo", ci->children[3].children[0].values[0].value.string);
    EXPECT_EQ_INT(2, ci->children[4].values_num);
    EXPECT_EQ_INT(2, ci->children[5].values_num);
    EXPECT_EQ_STR("it's\nx", ci->children[6].values[0].value.string);
    EXPECT_EQ_INT(2, ci->children[7].values_num);
    EXPECT_EQ_STR("", ci->children[7].values[0].value.string);
    EXPECT_EQ_STR("it's", ci->children[8].values[0].value.string);
    EXPECT_EQ_DOUBLE(1.0, ci->children[9].values[0].value.number);
    config_free(ci);
    return 0;
}

DEF_TEST(getters)
{
    struct {
        const char *str;
        int time;    /* status of cf_util_get_cdtime */
        int size;    /* status of cf_util_get_size */
        int number;  /* status of cf_util_get_int and cf_util_get_double */
        double value;
    } cases[] = {
        { "a 10\n",       0,  0,  0, 10.0    },
        { "a 10m\n",      0, -1, -1, 600.0   },
        { "a 10kB\n",    -1,  0, -1, 10000.0 },
        { "a 0x1B\n",     0,  0,  0, 27.0    }, /* hexadecimal, not a size */
        { "a 10 kB\n",   -1, -1, -1, 0.0     },
        { "a \"10kB\"\n",-1, -1, -1, 0.0     },
        { "a -10\n",     -1, -1,  0, -10.0   },
        { "a -10s\n",    -1, -1, -1, 0.0     },
        { "a -10kB\n",   -1, -1, -1, 0.0     },
    };

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        config_item_t *ci = parse(cases[i].str);
        CHECK_NOT_NULL(ci);

        cdtime_t time = 0;
        EXPECT_EQ_INT_STR(cases[i].time, cf_util_get_cdtime(ci->children, &time), cases[i].str);
        if (cases[i].time == 0)
            EXPECT_EQ_DOUBLE(cases[i].value, CDTIME_T_TO_DOUBLE(time));

        uint64_t size = 0;
        EXPECT_EQ_INT_STR(cases[i].size, cf_util_get_size(ci->children, &size), cases[i].str);
        if (cases[i].size == 0)
            EXPECT_EQ_UINT64((uint64_t)cases[i].value, size);

        int num = 0;
        EXPECT_EQ_INT_STR(cases[i].number, cf_util_get_int(ci->children, &num), cases[i].str);
        double dnum = 0.0;
        EXPECT_EQ_INT_STR(cases[i].number, cf_util_get_double(ci->children, &dnum), cases[i].str);
        if (cases[i].number == 0)
            EXPECT_EQ_DOUBLE(cases[i].value, dnum);

        config_free(ci);
    }

    return 0;
}

DEF_TEST(intervals)
{
    struct {
        const char *str;
        int status;
        double interval;
        double delay;
        double offset;
        double jitter;
        bool normalize;
        unsigned int set;
    } cases[] = {
        { "interval 10\n",                 0, 10,  0, 0, 0,   false, 0 },
        { "interval 1m30s\n",              0, 90,  0, 0, 0,   false, 0 },
        { "interval 10 offset 2 jitter 300ms\n", 0, 10, 0, 2, 0.3, false,
          PLUGIN_INTERVAL_OFFSET | PLUGIN_INTERVAL_JITTER },
        { "interval jitter 0.1\n",         0, 0,   0, 0, 0.1, false, PLUGIN_INTERVAL_JITTER },
        { "interval jitter 0\n",           0, 0,   0, 0, 0,   false, PLUGIN_INTERVAL_JITTER },
        { "interval delay 1m normalize true\n", 0, 0, 60, 0, 0, true,
          PLUGIN_INTERVAL_DELAY | PLUGIN_INTERVAL_NORMALIZE },
        { "interval 10 align-timestamp true\n", 0, 10, 0, 0, 0, false,
          PLUGIN_INTERVAL_ALIGN_TIMESTAMP },
        { "interval align-timestamp false normalize true\n", 0, 0, 0, 0, 0, true,
          PLUGIN_INTERVAL_ALIGN_TIMESTAMP | PLUGIN_INTERVAL_NORMALIZE },
        { "interval 10 align-timestamp 1\n", -1, 0, 0, 0, 0, false, 0 },
        { "interval 10 align-timestamp\n", -1, 0, 0, 0, 0, false, 0 },
        { "interval normalize false 10\n", -1, 0, 0, 0, 0, false, 0 },
        { "interval 0\n",                  -1, 0, 0, 0, 0, false, 0 },
        { "interval -10\n",                -1, 0, 0, 0, 0, false, 0 },
        { "interval 10 20\n",              -1, 0, 0, 0, 0, false, 0 },
        { "interval 10kB\n",               -1, 0, 0, 0, 0, false, 0 },
        { "interval true\n",               -1, 0, 0, 0, 0, false, 0 },
        { "interval \"10\"\n",             -1, 0, 0, 0, 0, false, 0 },
        { "interval 10 jiter 1\n",         -1, 0, 0, 0, 0, false, 0 },
        { "interval 10 jitter\n",          -1, 0, 0, 0, 0, false, 0 },
        { "interval 10 jitter -1\n",       -1, 0, 0, 0, 0, false, 0 },
        { "interval 10 jitter 1kB\n",      -1, 0, 0, 0, 0, false, 0 },
        { "interval 10 jitter offset 1\n", -1, 0, 0, 0, 0, false, 0 },
        { "interval 10 jitter 1 jitter 2\n", -1, 0, 0, 0, 0, false, 0 },
        { "interval 10 normalize 1\n",     -1, 0, 0, 0, 0, false, 0 },
        { "interval 10 {\n jitter 1\n}\n", -1, 0, 0, 0, 0, false, 0 },
    };

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        config_item_t *ci = parse(cases[i].str);
        CHECK_NOT_NULL(ci);

        plugin_interval_t pi = {0};
        EXPECT_EQ_INT_STR(cases[i].status, cf_util_get_interval(ci->children, &pi), cases[i].str);
        /* nothing is changed on error */
        EXPECT_EQ_DOUBLE(cases[i].interval, CDTIME_T_TO_DOUBLE(pi.interval));
        EXPECT_EQ_DOUBLE(cases[i].delay, CDTIME_T_TO_DOUBLE(pi.delay));
        EXPECT_EQ_DOUBLE(cases[i].offset, CDTIME_T_TO_DOUBLE(pi.offset));
        EXPECT_EQ_DOUBLE(cases[i].jitter, CDTIME_T_TO_DOUBLE(pi.jitter));
        EXPECT_EQ_INT(cases[i].normalize, pi.normalize);
        EXPECT_EQ_INT(cases[i].set, pi.set);
        EXPECT_EQ_INT(strstr(cases[i].str, "align-timestamp true") != NULL, pi.align_timestamp);

        config_free(ci);
    }

    return 0;
}

DEF_TEST(exec_args)
{
    config_item_t *ci = parse("cmd \"/bin/foo\" 10 1.5 -3 1234567 0.0000001 0x10 "
                              "true no bar 10.0.0.1 \"10s\" '/re/' \"0x10\"\n");
    CHECK_NOT_NULL(ci);

    const char *want[] = { "foo", "10", "1.5", "-3", "1234567", "1e-07", "16",
                           "true", "false", "bar", "10.0.0.1", "10s", "/re/", "0x10" };
    cexec_t exec = {0};
    EXPECT_EQ_INT(0, cf_util_exec_cmd(ci->children, &exec));
    EXPECT_EQ_STR("/bin/foo", exec.exec);
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(want); i++) {
        EXPECT_EQ_STR(want[i], exec.argv[i]);
    }
    EXPECT_EQ_PTR(NULL, exec.argv[STATIC_ARRAY_SIZE(want)]);
    exec_reset(&exec);
    config_free(ci);

    const char *cases[] = {
        "cmd \"/bin/foo\" 10s\n", "cmd \"/bin/foo\" 10MiB\n", "cmd \"/bin/foo\" a /re/\n",
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        ci = parse(cases[i]);
        CHECK_NOT_NULL(ci);
        EXPECT_EQ_INT(-1, cf_util_exec_cmd(ci->children, &exec));
        exec_reset(&exec);
        config_free(ci);
    }

    return 0;
}

/* The key of every option is "l" and the line where it is. */
static int check_lines(const config_item_t *ci)
{
    int num = 0;
    for (int i = 0; i < ci->children_num; i++) {
        const config_item_t *child = ci->children + i;
        if (atoi(child->key + 1) != cf_get_lineno(child)) {
            printf("# '%s' is in the line %d\n", child->key, cf_get_lineno(child));
            return -1;
        }
        int status = check_lines(child);
        if (status < 0)
            return -1;
        num += status + 1;
    }
    return num;
}

DEF_TEST(lines)
{
    config_item_t *ci = parse("l1 1\n"
                              "# comment\n"
                              "\n"
                              "l4 \"a\n"
                              "b\" 2\n"
                              "l6 {\n"
                              "    l7\n"
                              "    l8 \"x\" {\n"
                              "        l9 '''a\n"
                              "b'''\n"
                              "    }\n"
                              "}\n"
                              "l13 1 \\\n"
                              "    2\n"
                              "l15\n"
                              "{\n"
                              "    l17 5}\n"
                              "l18{\n"
                              "    l19 \"abc\\\n"
                              "        def\"\n"
                              "}\n"
                              "l22 7");
    CHECK_NOT_NULL(ci);
    EXPECT_EQ_INT(12, check_lines(ci));
    config_free(ci);
    return 0;
}

DEF_TEST(dump)
{
    /* The dump can be read again and the types are kept */
    config_item_t *ci = parse("a 10 1h30m 250ms 0.5ms 0.001ms -2s 544y 10MiB 1.5kB 8TiB 8388607TiB\n");
    CHECK_NOT_NULL(ci);

    char *buffer = NULL;
    size_t size = 0;
    FILE *fh = open_memstream(&buffer, &size);
    CHECK_NOT_NULL(fh);
    config_dump(fh, ci);
    fclose(fh);

    config_item_t *copy = config_parse_buffer(buffer, size);
    CHECK_NOT_NULL(copy);
    config_item_t *clone = config_clone(ci->children);
    CHECK_NOT_NULL(clone);

    config_value_t *want = ci->children[0].values;
    int num = ci->children[0].values_num;
    EXPECT_EQ_INT(11, num);
    EXPECT_EQ_INT(num, copy->children[0].values_num);
    for (int i = 0; i < num; i++) {
        EXPECT_EQ_INT(want[i].type, copy->children[0].values[i].type);
        EXPECT_EQ_DOUBLE(want[i].value.number, copy->children[0].values[i].value.number);
        EXPECT_EQ_INT(want[i].type, clone->values[i].type);
        EXPECT_EQ_DOUBLE(want[i].value.number, clone->values[i].value.number);
    }

    config_free(clone);
    config_free(copy);
    config_free(ci);
    free(buffer);
    return 0;
}

DEF_TEST(not_durations)
{
    /* Values that begin like a duration */
    config_item_t *ci = parse("a 1d::1\n"
                              "b 1d:2:3:4:5:6:7:8\n"
                              "c 0x1d\n"
                              "d 5m# comment\n"
                              "e 5 m\n"
                              "f 5m{\n"
                              "}\n");
    CHECK_NOT_NULL(ci);
    EXPECT_EQ_INT(6, ci->children_num);
    EXPECT_EQ_STR("1d::1", ci->children[0].values[0].value.string);
    EXPECT_EQ_STR("1d:2:3:4:5:6:7:8", ci->children[1].values[0].value.string);
    EXPECT_EQ_DOUBLE(29.0, ci->children[2].values[0].value.number);
    EXPECT_EQ_DOUBLE(300.0, ci->children[3].values[0].value.number);
    EXPECT_EQ_INT(2, ci->children[4].values_num);
    EXPECT_EQ_DOUBLE(300.0, ci->children[5].values[0].value.number);

    config_free(ci);
    return 0;
}

DEF_TEST(invalid_values)
{
    const char *cases[] = {
        "interval 1s1m\n",   /* units in the wrong order */
        "interval 1m1m\n",   /* repeated unit */
        "interval 545y\n",   /* too long */
        /* They must not be split in several values */
        "interval 1h30\n",
        "interval 5minutes\n",
        "interval 10mbx\n",
        "a 8388608TiB\n",     /* too big */
        "a 10MiBs\n",
        "a 10MiB5\n",
        "interval 1day\n",
        "interval 5m_x\n",
        "interval 5m-3m\n",
        "interval 1.2.3d\n",
        "interval 1..5s\n",
        "interval 1e3s\n",
        "interval -1h30\n",
        "interval 10s jitter 1h30\n",
        "a 3com\n",
        "a 1us\n",
        "a 10k\n",
        "a 0x1ds\n",
        "a 0xzz\n",
        "a 1.2.3\n",
        "a 5-3\n",
        "a 300.1.1.1\n",
        "a 10.0.0.1x\n",
        "a 10.0.0.1:99999\n",
        "a [::1]:99999\n",
        "a fe80::1zz\n",
        "a ::1zz\n",
        "a foo.5\n",
        "a foo.bar\n",
        "a foo:80\n",
        "a /var/log\n",
        "a /var/log/x\n",
        "a /var/log/\n",
        "a //foo\n",
        "a foo/bar\n",
        "a foo,bar\n",
        "a foo=1\n",
        "a foo\"b\"\n",
        "a 10\"b\"\n",
        "a \"foo\"bar\n",
        "a \"foo\"\"bar\"\n",
        "a 'foo'bar\n",
        "a 'foo''bar'\n",
        "a '''foo'''bar\n",
        "a \"foo\\\nbar\"x\n",
        "a /foo/\"b\"\n",
        "a /fo{2} /x\n",
        "a /foo\nbar/\n",     /* the regex must be in one line */
        "a /tmp\nb /\n",
        "a foo/bar/\n",
        "a 10.0.0.0/8\n",
        "a 10.0.0.0/8/\n",
        "a /var\nb \"c\"\n",
        "include /etc/ncollectd {\n}\n",
    };

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        config_item_t *ci = parse(cases[i]);
        EXPECT_EQ_PTR(NULL, ci);
        config_free(ci);
    }

    return 0;
}

int main(void)
{
    RUN_TEST(numbers);
    RUN_TEST(durations);
    RUN_TEST(mixed);
    RUN_TEST(sizes);
    RUN_TEST(unquoted_strings);
    RUN_TEST(regex);
    RUN_TEST(delimiters);
    RUN_TEST(getters);
    RUN_TEST(intervals);
    RUN_TEST(exec_args);
    RUN_TEST(lines);
    RUN_TEST(dump);
    RUN_TEST(not_durations);
    RUN_TEST(invalid_values);

    END_TEST;
}
