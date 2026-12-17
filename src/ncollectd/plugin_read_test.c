// SPDX-License-Identifier: GPL-2.0-only OR MIT

/* The functions to test are static. */
#include "plugin_read.c"
#include "libtest/testing.h"

/* The functions of the daemon used by plugin_read.c, they are not called. The
 * mocks of libtest can't be used: they also define the functions of this file. */

void plugin_log(__attribute__((unused)) int level, __attribute__((unused)) const char *file,
                __attribute__((unused)) int line, __attribute__((unused)) const char *func,
                __attribute__((unused)) const char *format, ...)
{
}

void daemon_log(__attribute__((unused)) int level, __attribute__((unused)) const char *file,
                __attribute__((unused)) int line, __attribute__((unused)) const char *func,
                __attribute__((unused)) const char *format, ...)
{
}

void free_userdata(__attribute__((unused)) const user_data_t *ud)
{
}

plugin_ctx_t plugin_get_ctx(void)
{
    return (plugin_ctx_t){0};
}

plugin_ctx_t plugin_set_ctx(plugin_ctx_t ctx)
{
    return ctx;
}

char *plugin_full_name(__attribute__((unused)) const char *group,
                       __attribute__((unused)) const char *name)
{
    return NULL;
}

strlist_t *list_callbacks(__attribute__((unused)) llist_t **list)
{
    return NULL;
}

void set_thread_name(__attribute__((unused)) pthread_t tid,
                     __attribute__((unused)) char const *name)
{
}

void set_thread_setaffinity(__attribute__((unused)) pthread_attr_t *attr,
                            __attribute__((unused)) char const *name)
{
}

plugin_interval_t cf_get_default_plugin_interval(void)
{
    return (plugin_interval_t){0};
}

cdtime_t global_option_get_time(__attribute__((unused)) char const *option, cdtime_t default_value)
{
    return default_value;
}

long global_option_get_long(__attribute__((unused)) const char *option, long default_value)
{
    return default_value;
}

#define S(t) DOUBLE_TO_CDTIME_T(t)

DEF_TEST(merge)
{
    plugin_interval_t pi = {
        .interval = S(10),
        .jitter = S(2),
        .normalize = true,
        .set = PLUGIN_INTERVAL_JITTER | PLUGIN_INTERVAL_NORMALIZE,
    };

    /* nothing set, everything is inherited */
    plugin_interval_merge(&pi, &(plugin_interval_t){0});
    EXPECT_EQ_UINT64(S(10), pi.interval);
    EXPECT_EQ_UINT64(S(2), pi.jitter);
    EXPECT_EQ_INT(1, pi.normalize);

    /* only the interval */
    plugin_interval_merge(&pi, &(plugin_interval_t){.interval = S(30)});
    EXPECT_EQ_UINT64(S(30), pi.interval);
    EXPECT_EQ_UINT64(S(2), pi.jitter);

    /* only an option */
    plugin_interval_merge(&pi, &(plugin_interval_t){.offset = S(3),
                                                    .set = PLUGIN_INTERVAL_OFFSET});
    EXPECT_EQ_UINT64(S(30), pi.interval);
    EXPECT_EQ_UINT64(S(3), pi.offset);
    EXPECT_EQ_UINT64(S(2), pi.jitter);

    /* zero and false are values too */
    plugin_interval_merge(&pi, &(plugin_interval_t){.set = PLUGIN_INTERVAL_JITTER |
                                                           PLUGIN_INTERVAL_NORMALIZE});
    EXPECT_EQ_UINT64(S(30), pi.interval);
    EXPECT_EQ_UINT64(S(3), pi.offset);
    EXPECT_EQ_UINT64(0, pi.jitter);
    EXPECT_EQ_INT(0, pi.normalize);

    /* normalize and align_timestamp are independent */
    plugin_interval_merge(&pi, &(plugin_interval_t){.align_timestamp = true,
                                                    .set = PLUGIN_INTERVAL_ALIGN_TIMESTAMP});
    EXPECT_EQ_INT(0, pi.normalize);
    EXPECT_EQ_INT(1, pi.align_timestamp);
    plugin_interval_merge(&pi, &(plugin_interval_t){.interval = S(10)});
    EXPECT_EQ_INT(1, pi.align_timestamp);
    plugin_interval_merge(&pi, &(plugin_interval_t){.set = PLUGIN_INTERVAL_ALIGN_TIMESTAMP});
    EXPECT_EQ_INT(0, pi.align_timestamp);

    return 0;
}

DEF_TEST(limit)
{
    struct {
        double interval, offset, jitter;
        double want_offset, want_jitter;
        int changed;
    } cases[] = {
        { 10,  0,  0, 0, 0, 0 },
        { 10,  9,  9, 9, 9, 0 },
        { 10, 10,  0, 0, 0, 1 },
        { 10, 23,  0, 3, 0, 1 },
        { 10,  0, 10, 0, 5, 1 },
        { 10,  0, 60, 0, 5, 1 },
    };

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        plugin_interval_t pi = {
            .interval = S(cases[i].interval),
            .offset = S(cases[i].offset),
            .jitter = S(cases[i].jitter),
        };
        EXPECT_EQ_INT(cases[i].changed, plugin_interval_limit(&pi));
        EXPECT_EQ_UINT64(S(cases[i].want_offset), pi.offset);
        EXPECT_EQ_UINT64(S(cases[i].want_jitter), pi.jitter);
    }

    return 0;
}

DEF_TEST(first)
{
    struct {
        double delay, offset;
        bool normalize;
        double now, want;
    } cases[] = {
        {  0, 0, false, 1003, 1003 },
        { 30, 0, false, 1003, 1033 },
        {  0, 2, false, 1003, 1005 },
        { 30, 2, false, 1003, 1035 },
        {  0, 0, true,  1003, 1010 },
        {  0, 0, true,  1010, 1010 },
        /* the next slot, not a slot after the next multiple */
        {  0, 5, true,  1003, 1005 },
        {  0, 2, true,  1003, 1012 },
        { 30, 2, true,  1003, 1042 },
    };

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        plugin_interval_t pi = {
            .interval = S(10),
            .delay = S(cases[i].delay),
            .offset = S(cases[i].offset),
            .normalize = cases[i].normalize,
        };
        EXPECT_EQ_UINT64(S(cases[i].want), plugin_interval_first(&pi, S(cases[i].now)));
    }

    return 0;
}

DEF_TEST(next)
{
    struct {
        double offset;
        bool normalize;
        double last, effective, now, want;
    } cases[] = {
        /* the start delay and the offset are applied only once */
        { 2, false, 1005, 10, 1006, 1015 },
        { 2, true,  1012, 10, 1013, 1022 },
        /* after a failure */
        { 2, true,  1012, 20, 1013, 1032 },
        { 0, false, 1003, 20, 1004, 1023 },
        /* limited by max-read-interval: keeps the alignment */
        { 2, true,  1012, 25, 1013, 1042 },
        /* the read takes more than the interval */
        { 2, false, 1005, 10, 1028, 1028 },
        { 0, true,  1010, 10, 1033, 1040 },
        { 2, true,  1012, 10, 1031, 1032 },
    };

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        plugin_interval_t pi = {
            .interval = S(10),
            .delay = S(300),
            .offset = S(cases[i].offset),
            .normalize = cases[i].normalize,
        };
        EXPECT_EQ_UINT64(S(cases[i].want),
                         plugin_interval_next(&pi, S(cases[i].last), S(cases[i].effective),
                                              S(cases[i].now)));
    }

    return 0;
}

DEF_TEST(jitter)
{
    plugin_interval_t pi = { .interval = S(10) };
    EXPECT_EQ_UINT64(0, plugin_interval_jitter(&pi));

    pi.jitter = S(0.3);
    cdtime_t max = 0;
    for (int i = 0; i < 1000; i++) {
        cdtime_t jitter = plugin_interval_jitter(&pi);
        if (jitter > max)
            max = jitter;
    }
    OK(max < pi.jitter);
    OK(max > 0);

    return 0;
}

DEF_TEST(align_timestamp)
{
    struct {
        bool align_timestamp;
        double interval, read_time, time, want;
    } cases[] = {
        { false, 10, 1012,    1013, 1013 },
        { true,  10, 1010, 1010.01, 1010 },
        { true,  10, 1012, 1012.01, 1010 },
        { true,  10, 1018,    1019, 1010 },
        /* the jitter or the duration of the read cross the next multiple */
        { true,  10, 1018,    1021, 1010 },
        /* outside of a read */
        { true,  10,    0,    1019, 1010 },
        { true,  10,    0,    1021, 1020 },
        { true,   0, 1012,    1013, 1013 },
    };

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        plugin_ctx_t ctx = {
            .interval = {
                .interval = S(cases[i].interval),
                .align_timestamp = cases[i].align_timestamp,
            },
            .read_time = S(cases[i].read_time),
        };
        EXPECT_EQ_UINT64(S(cases[i].want), plugin_align_timestamp(&ctx, S(cases[i].time)));
    }

    return 0;
}

int main(void)
{
    RUN_TEST(merge);
    RUN_TEST(limit);
    RUN_TEST(first);
    RUN_TEST(next);
    RUN_TEST(jitter);
    RUN_TEST(align_timestamp);

    END_TEST;
}
