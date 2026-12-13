// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Tests for the sets of series: how their array grows. */

#include "ncollectd.h"
#include "libmql/mql.h"
#include "libmql/value.h"
#include "libtest/testing.h"

/* A series with one step that has the number as value, to know which one it is. */
static mql_timeseries_t *test_series(double number)
{
    mql_timeseries_t *ts = mql_timeseries_alloc(NULL, NULL, NULL, 1);
    if (ts != NULL)
        mql_timeseries_set(ts, 0, number);
    return ts;
}

static int test_append(mql_timeseries_set_t *set, double number)
{
    mql_timeseries_t *ts = test_series(number);
    if (ts == NULL)
        return -1;

    if (mql_timeseries_set_append(set, ts) != 0) {
        mql_timeseries_free(ts);
        return -1;
    }

    return 0;
}

/* Size that the array must have with num series added one by one to an
 * empty set: the double from the minimum until the limit, and then the limit
 * more every time. */
static size_t expected_alloc(size_t num)
{
    size_t alloc = 0;

    while (alloc < num) {
        if (alloc == 0)
            alloc = MQL_TIMESERIES_SET_ALLOC_MIN;
        else if (alloc < MQL_TIMESERIES_SET_GROW_MAX)
            alloc *= 2;
        else
            alloc += MQL_TIMESERIES_SET_GROW_MAX;
    }

    return alloc;
}

/* The array grows to the double until the limit and by the limit after it. */
DEF_TEST(append_growth)
{
    mql_timeseries_set_t set = {0};
    size_t grown = 0;

    for (size_t i = 0; i < 5000; i++) {
        size_t before = set.alloc;
        OK(test_append(&set, (double)i) == 0);
        if (set.alloc != before)
            grown++;
        if ((set.num != i + 1) || (set.alloc != expected_alloc(i + 1))) {
            EXPECT_EQ_UINT64(i + 1, set.num);
            EXPECT_EQ_UINT64(expected_alloc(i + 1), set.alloc);
            break;
        }
    }

    EXPECT_EQ_UINT64(5000, set.num);

    /* 4, 8 ... 1024: the double */
    EXPECT_EQ_UINT64(4, expected_alloc(1));
    EXPECT_EQ_UINT64(4, expected_alloc(4));
    EXPECT_EQ_UINT64(8, expected_alloc(5));
    EXPECT_EQ_UINT64(512, expected_alloc(512));
    EXPECT_EQ_UINT64(1024, expected_alloc(513));
    EXPECT_EQ_UINT64(1024, expected_alloc(1024));
    /* from 1024 it is not the double: 1024 more */
    EXPECT_EQ_UINT64(2048, expected_alloc(1025));
    EXPECT_EQ_UINT64(3072, expected_alloc(2049));
    EXPECT_EQ_UINT64(4096, expected_alloc(3073));
    EXPECT_EQ_UINT64(5120, expected_alloc(4097));
    EXPECT_EQ_UINT64(5120, set.alloc);

    /* 9 times to the double (4 ... 1024) and 4 times by the limit: not one
       time for every series */
    EXPECT_EQ_UINT64(13, grown);

    /* the series are in the order in which they were added */
    bool ordered = true;
    for (size_t i = 0; i < set.num; i++) {
        if ((set.ptr[i] == NULL) || (set.ptr[i]->value[0] != (double)i))
            ordered = false;
    }
    OK(ordered);

    mql_timeseries_set_reset(&set);
    EXPECT_EQ_UINT64(0, set.num);
    EXPECT_EQ_UINT64(0, set.alloc);
    OK(set.ptr == NULL);

    /* a set that was reset starts again */
    OK(test_append(&set, 1) == 0);
    EXPECT_EQ_UINT64(1, set.num);
    EXPECT_EQ_UINT64(MQL_TIMESERIES_SET_ALLOC_MIN, set.alloc);

    mql_timeseries_set_reset(&set);

    return 0;
}

/* A set allocated with its size, like the result of a selector, is full:
 * the first series added makes it grow from that size. */
DEF_TEST(append_after_alloc)
{
    mql_timeseries_set_t *set = mql_timeseries_set_alloc(3);
    OK(set != NULL);
    EXPECT_EQ_UINT64(3, set->num);
    EXPECT_EQ_UINT64(3, set->alloc);

    OK(test_append(set, 3) == 0);
    EXPECT_EQ_UINT64(4, set->num);
    EXPECT_EQ_UINT64(6, set->alloc);
    OK(set->ptr[3]->value[0] == 3);

    OK(test_append(set, 4) == 0);
    OK(test_append(set, 5) == 0);
    EXPECT_EQ_UINT64(6, set->num);
    EXPECT_EQ_UINT64(6, set->alloc);

    OK(test_append(set, 6) == 0);
    EXPECT_EQ_UINT64(12, set->alloc);

    mql_timeseries_set_free(set);

    /* smaller than the limit: the double, that can be more than the limit */
    set = mql_timeseries_set_alloc(1000);
    OK(set != NULL);
    OK(test_append(set, 0) == 0);
    EXPECT_EQ_UINT64(1001, set->num);
    EXPECT_EQ_UINT64(2000, set->alloc);
    mql_timeseries_set_free(set);

    /* the limit or more: the limit is added */
    set = mql_timeseries_set_alloc(MQL_TIMESERIES_SET_GROW_MAX);
    OK(set != NULL);
    OK(test_append(set, 0) == 0);
    EXPECT_EQ_UINT64(2 * MQL_TIMESERIES_SET_GROW_MAX, set->alloc);
    mql_timeseries_set_free(set);

    set = mql_timeseries_set_alloc(1500);
    OK(set != NULL);
    OK(test_append(set, 0) == 0);
    EXPECT_EQ_UINT64(1501, set->num);
    EXPECT_EQ_UINT64(1500 + MQL_TIMESERIES_SET_GROW_MAX, set->alloc);
    mql_timeseries_set_free(set);

    /* an empty set */
    set = mql_timeseries_set_alloc(0);
    OK(set != NULL);
    EXPECT_EQ_UINT64(0, set->alloc);
    OK(test_append(set, 0) == 0);
    EXPECT_EQ_UINT64(MQL_TIMESERIES_SET_ALLOC_MIN, set->alloc);
    mql_timeseries_set_free(set);

    return 0;
}

/* The copy of the struct of a set, like the one of the result of a selector
 * to its value, keeps the size of the array. */
DEF_TEST(append_after_copy)
{
    mql_timeseries_set_t *set = mql_timeseries_set_alloc(2);
    OK(set != NULL);

    /* what the evaluation of a selector does with the set of the database */
    mql_timeseries_set_t series = *set;
    free(set);

    EXPECT_EQ_UINT64(2, series.num);
    EXPECT_EQ_UINT64(2, series.alloc);

    OK(test_append(&series, 2) == 0);
    EXPECT_EQ_UINT64(3, series.num);
    EXPECT_EQ_UINT64(4, series.alloc);
    OK(series.ptr[2]->value[0] == 2);

    mql_timeseries_set_reset(&series);

    return 0;
}

/* The functions that remove series keep the array: the series added after
 * them use its free room. */
DEF_TEST(append_after_compact)
{
    mql_timeseries_set_t set = {0};

    for (size_t i = 0; i < 8; i++)
        OK(test_append(&set, (double)i) == 0);
    EXPECT_EQ_UINT64(8, set.alloc);

    /* the series without samples are removed */
    for (size_t i = 0; i < 8; i += 2)
        mql_timeseries_unset(set.ptr[i], 0);
    mql_timeseries_set_compact(&set);
    EXPECT_EQ_UINT64(4, set.num);
    EXPECT_EQ_UINT64(8, set.alloc);
    OK(set.ptr[0]->value[0] == 1);
    OK(set.ptr[3]->value[0] == 7);

    mql_timeseries_t **ptr = set.ptr;
    for (size_t i = 0; i < 4; i++)
        OK(test_append(&set, 10 + (double)i) == 0);
    EXPECT_EQ_UINT64(8, set.num);
    EXPECT_EQ_UINT64(8, set.alloc);
    OK(set.ptr == ptr);
    OK(set.ptr[4]->value[0] == 10);

    OK(test_append(&set, 20) == 0);
    EXPECT_EQ_UINT64(9, set.num);
    EXPECT_EQ_UINT64(16, set.alloc);

    /* the series with the same name and labels are merged: all of them are
       the same one, with samples in the same step, so that none is removed */
    bool duplicates = false;
    OK(mql_timeseries_set_merge(&set, &duplicates) == 0);
    OK(duplicates);
    EXPECT_EQ_UINT64(9, set.num);
    EXPECT_EQ_UINT64(16, set.alloc);

    mql_timeseries_set_reset(&set);

    return 0;
}

/* mql_timeseries_set_add grows the set the same way. */
DEF_TEST(set_add)
{
    mql_timeseries_set_t set = {0};

    for (size_t i = 0; i < 2000; i++) {
        mql_timeseries_t *ts = mql_timeseries_set_add(NULL, &set, NULL, NULL, 1);
        OK(ts != NULL);
        if (ts == NULL)
            break;
        OK(set.ptr[i] == ts);
    }

    EXPECT_EQ_UINT64(2000, set.num);
    EXPECT_EQ_UINT64(2048, set.alloc);

    mql_timeseries_set_reset(&set);

    return 0;
}

/* A vector with two series: one with name and labels and a step without
 * sample, and one without labels. */
static mql_value_t *test_vector(void)
{
    mql_value_t *value = mql_value_series();
    if (value == NULL)
        return NULL;

    label_set_t labels = {0};
    label_set_add(&labels, true, "host", "a");
    label_set_add(&labels, true, "cpu", "0");
    mql_timeseries_t *ts = mql_timeseries_set_add(NULL, &value->series, "m", &labels, 3);
    label_set_reset(&labels);
    if (ts != NULL) {
        mql_timeseries_set(ts, 0, 1.5);
        mql_timeseries_set(ts, 2, 3);
    }

    ts = mql_timeseries_set_add(NULL, &value->series, NULL, NULL, 3);
    if (ts != NULL) {
        mql_timeseries_set(ts, 0, 10);
        mql_timeseries_set(ts, 1, 20);
        mql_timeseries_set(ts, 2, 30);
    }

    if (value->series.num != 2) {
        mql_value_free(value);
        return NULL;
    }

    return value;
}

/* What mql_value_to_json writes is what mql_value_parse reads. */
DEF_TEST(json_parse)
{
    mql_value_t *value = test_vector();
    OK(value != NULL);

    strbuf_t buf = STRBUF_CREATE;
    OK(mql_value_to_json(value, &buf, false) == 0);

    mql_value_t *parsed = mql_value_parse(buf.ptr, strbuf_len(&buf));
    OK(parsed != NULL);
    if (parsed != NULL) {
        /* it is freed with mql_value_free: it has its reference */
        EXPECT_EQ_UINT64(1, parsed->ref_cnt);
        OK(parsed->kind == MQL_VALUE_SERIES);
        EXPECT_EQ_UINT64(2, parsed->series.num);
    }

    if ((parsed != NULL) && (parsed->series.num == 2)) {
        mql_timeseries_t *ts = parsed->series.ptr[0];
        OK(ts->name != NULL);
        EXPECT_EQ_STR("m", ts->name);
        EXPECT_EQ_UINT64(2, ts->labels.num);
        label_pair_t *pair = label_set_read(ts->labels, "host");
        OK(pair != NULL);
        if (pair != NULL)
            EXPECT_EQ_STR("a", pair->value);
        pair = label_set_read(ts->labels, "cpu");
        OK(pair != NULL);
        if (pair != NULL)
            EXPECT_EQ_STR("0", pair->value);
        EXPECT_EQ_UINT64(3, ts->num);
        OK(mql_timeseries_has(ts, 0) && (ts->value[0] == 1.5));
        OK(!mql_timeseries_has(ts, 1));
        OK(mql_timeseries_has(ts, 2) && (ts->value[2] == 3));

        ts = parsed->series.ptr[1];
        OK(ts->name == NULL);
        EXPECT_EQ_UINT64(0, ts->labels.num);
        EXPECT_EQ_UINT64(3, ts->num);
        OK(mql_timeseries_has(ts, 1) && (ts->value[1] == 20));
    }

    mql_value_free(parsed);
    mql_value_free(value);
    strbuf_destroy(&buf);

    return 0;
}

/* A value that is not valid is not parsed, also with a part of its series. */
DEF_TEST(json_parse_invalid)
{
    const char *invalid[] = {
        "[",                                                   /* not JSON */
        "{}",                                                  /* not a value */
        "[5]",                                                 /* not a series */
        "[{\"name\":\"m\"}]",                                  /* without values */
        "[{\"name\":\"m\",\"values\":[]}]",
        "[{\"name\":5,\"values\":[[1]]}]",
        "[{\"name\":\"m\",\"labels\":[\"a\"],\"values\":[[1]]}]",  /* labels not an object */
        "[{\"name\":\"m\",\"labels\":{\"a\":1},\"values\":[[1]]}]",
        "[{\"name\":\"m\",\"values\":[[1],5]}]",               /* a value not valid */
        "[{\"name\":\"m\",\"values\":[[1],[\"x\"]]}]",
        "[{\"name\":\"m\",\"values\":[[1],[]]}]",
        "[{\"name\":\"m\",\"values\":[[1]]},{\"name\":\"n\"}]",  /* the second series */
        "[{\"name\":\"m\",\"values\":[[1]]},5]",
    };

    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        mql_value_t *value = mql_value_parse(invalid[i], strlen(invalid[i]));
        OK1(value == NULL, invalid[i]);
        mql_value_free(value);
    }

    /* a number is a vector with one series, and a null a step without sample */
    mql_value_t *value = mql_value_parse("5", 1);
    OK(value != NULL);
    if (value != NULL) {
        EXPECT_EQ_UINT64(1, value->series.num);
        OK(value->series.ptr[0]->value[0] == 5);
    }
    mql_value_free(value);

    const char *series = "[{\"values\":[[null],[2,1000]]}]";
    value = mql_value_parse(series, strlen(series));
    OK(value != NULL);
    if (value != NULL) {
        EXPECT_EQ_UINT64(1, value->series.num);
        OK(!mql_timeseries_has(value->series.ptr[0], 0));
        OK(mql_timeseries_has(value->series.ptr[0], 1));
        OK(value->series.ptr[0]->value[1] == 2);
    }
    mql_value_free(value);

    const char *string = "\"text\"";
    value = mql_value_parse(string, strlen(string));
    OK(value != NULL);
    if (value != NULL) {
        OK(value->kind == MQL_VALUE_STRING);
        EXPECT_EQ_STR("text", value->string);
    }
    mql_value_free(value);

    return 0;
}

/* The name and the labels of a series are the text of its cell. */
DEF_TEST(table)
{
    mql_value_t *value = test_vector();
    OK(value != NULL);

    strbuf_t buf = STRBUF_CREATE;
    OK(mql_value_to_table(value, TABLE_STYLE_SIMPLE, &buf) == 0);
    OK(buf.ptr != NULL);

    if (buf.ptr != NULL) {
        /* the series is written once, complete and inside the table */
        const char *series = "m{cpu=\"0\",host=\"a\"}";
        const char *found = strstr(buf.ptr, series);
        OK(found != NULL);
        if (found != NULL)
            OK(strstr(found + 1, series) == NULL);
        const char *header = strstr(buf.ptr, "METRIC");
        OK(header != NULL);
        if ((header != NULL) && (found != NULL))
            OK(header < found);
    }

    mql_value_free(value);
    strbuf_destroy(&buf);

    return 0;
}

int main(void)
{
    RUN_TEST(append_growth);

    RUN_TEST(append_after_alloc);

    RUN_TEST(append_after_copy);

    RUN_TEST(append_after_compact);

    RUN_TEST(set_add);

    RUN_TEST(json_parse);

    RUN_TEST(json_parse_invalid);

    RUN_TEST(table);

    END_TEST;
}
