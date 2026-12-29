/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <math.h>
#include <sys/types.h>

#include "libmetric/label_set.h"
#include "libutils/common.h"
#include "libutils/strbuf.h"
#include "libutils/table.h"

struct mql_eval_ctx;
typedef struct mql_eval_ctx mql_eval_ctx_t;

struct mql_labels;
typedef struct mql_labels mql_labels_t;
//  uint64_t start;
//  uint64_t end;
//  uint64_t step;

/* A time series has one value per step of the query. The steps where the
 * series has a sample are marked in the bitmap "valid", one bit per step:
 * the sample of the step i exists if the bit (i % 8) of valid[i / 8] is set.
 * A NAN is a value like any other, the value of a step without sample is
 * not defined (the functions here leave a NAN). */
typedef struct {
    void *sid;
    char *name;
    label_set_t labels;
    size_t num;
    double *value;
    uint8_t *valid;
    size_t charged; /* samples taken from the budget of the query */
    struct mql_budget *budget; /* where they are charged, or NULL */
} mql_timeseries_t;

#define MQL_MAX_SAMPLES_DEFAULT ((size_t)4000000)

/* Maximum number of samples (series by steps) that a query can have in memory
 * at the same time, 0 sets the default. A change applies to the queries that
 * start after it. */
size_t mql_max_samples(void);

void mql_max_samples_set(size_t samples);

/* Limits of the evaluation of a query.
 *
 * Its memory is a budget of samples: the series take their steps from the
 * budget when they are allocated and return them when they are freed, it
 * limits the peak of memory of the query, not its work.
 * Its work is limited by a deadline, the time when the evaluation must have
 * ended: the steps by the points of the range of every one of them do not
 * need memory.
 * Every evaluation has its own budget, in its context, and every series
 * knows the budget where its samples are charged: there is no state of the
 * thread. The counters are atomic, the budget can be shared by the threads
 * that evaluate parts of the same query.
 * Without budget (NULL) only the size of a single series is limited. */
typedef struct mql_budget {
    size_t limit;    /* samples of the query */
    size_t used;     /* samples in memory now (atomic) */
    bool exhausted;  /* a charge was refused (atomic) */
    uint64_t timeout;  /* maximum time of the evaluation in milliseconds, 0 if
                          it has no limit */
    uint64_t deadline; /* time of mql_clock_ms when the timeout ends, 0 if it
                          has no limit: it does not change during the query */
    uint64_t read;     /* bytes that the source of the series has read from
                          its files for the query (atomic): the source has
                          the limit, and counts them here */
} mql_budget_t;

/* Start a budget with the limit of mql_max_samples() and without deadline. */
void mql_budget_init(mql_budget_t *budget);

/* The evaluation starts now and cannot take more than timeout milliseconds,
 * 0 for no limit. */
void mql_budget_set_timeout(mql_budget_t *budget, uint64_t timeout);

/* The deadline of the budget has passed. It reads the clock: the loops call
 * it after MQL_DEADLINE_WORK points processed, not in every step. Without
 * budget (NULL) there is no deadline. */
bool mql_budget_expired(const mql_budget_t *budget);

/* The deadline, for the code that does not know the budget: a time of
 * mql_clock_ms, 0 if there is none. */
static inline uint64_t mql_budget_deadline(const struct mql_budget *budget)
{
    return budget != NULL ? budget->deadline : 0;
}

/* Take samples from the budget, returns false if there are not enough. */
bool mql_budget_charge(mql_budget_t *budget, size_t samples);

void mql_budget_release(mql_budget_t *budget, size_t samples);

/* Some allocation asked for more samples than the budget had. */
bool mql_budget_exhausted(mql_budget_t *budget);

/* Array of num elements of size bytes set to zero, for the memory of an
 * evaluation that is not a series: it is charged as the samples that fit in
 * its bytes, returned in charged to free it with mql_budget_free. */
void *mql_budget_calloc(mql_budget_t *budget, size_t num, size_t size, size_t *charged);

void mql_budget_free(mql_budget_t *budget, void *ptr, size_t charged);

/* Change the number of steps of the series, with its values and bitmap. */
int mql_timeseries_resize(mql_timeseries_t *ts, size_t rows, double *value, uint8_t *valid);

/* Number of bytes of a bitmap with num bits */
static inline size_t mql_bitmap_size(size_t num)
{
    return (num + 7) / 8;
}

static inline bool mql_bitmap_get(const uint8_t *bitmap, size_t n)
{
    return (bitmap[n >> 3] >> (n & 7)) & 1;
}

static inline void mql_bitmap_set(uint8_t *bitmap, size_t n)
{
    bitmap[n >> 3] |= (uint8_t)(1U << (n & 7));
}

static inline void mql_bitmap_clear(uint8_t *bitmap, size_t n)
{
    bitmap[n >> 3] &= (uint8_t)~(1U << (n & 7));
}

/* Alloc a bitmap with all the bits cleared */
static inline uint8_t *mql_bitmap_alloc(size_t num)
{
    size_t size = mql_bitmap_size(num);
    return calloc(size > 0 ? size : 1, sizeof(uint8_t));
}

/* The series has a sample in the step n */
static inline bool mql_timeseries_has(const mql_timeseries_t *ts, size_t n)
{
    return (n < ts->num) && mql_bitmap_get(ts->valid, n);
}

/* Set the sample of the step n */
static inline void mql_timeseries_set(mql_timeseries_t *ts, size_t n, double value)
{
    ts->value[n] = value;
    mql_bitmap_set(ts->valid, n);
}

/* Remove the sample of the step n */
static inline void mql_timeseries_unset(mql_timeseries_t *ts, size_t n)
{
    ts->value[n] = NAN;
    mql_bitmap_clear(ts->valid, n);
}

/* A set of series. The array of pointers has room for alloc series, num of
 * them are used: it grows in mql_timeseries_set_append, the code that fills
 * the fields by hand must set alloc too (see mql_timeseries_set_alloc). */
typedef struct {
    size_t num;
    size_t alloc;
    mql_timeseries_t **ptr;
} mql_timeseries_set_t;

/* Growth of the array of a set: its size is doubled, from
 * MQL_TIMESERIES_SET_ALLOC_MIN, while it is smaller than
 * MQL_TIMESERIES_SET_GROW_MAX, and from there it grows that number of series
 * every time, to not reserve the double of a big set. */
#define MQL_TIMESERIES_SET_ALLOC_MIN 4
#define MQL_TIMESERIES_SET_GROW_MAX  1024

/* The value of an expression is a vector: a set of series with one value per
 * step. A number is a vector with one series without labels that has the
 * number in all the steps. The strings are only arguments of functions. */
typedef enum {
    MQL_VALUE_NONE,
    MQL_VALUE_SERIES,
    MQL_VALUE_STRING,
} mql_value_e;

typedef struct mql_value {
    size_t ref_cnt;
    mql_value_e kind;
    union {
        mql_timeseries_set_t series;
        char *string;
    };
} mql_value_t;

typedef enum {
    MQL_SIGNATURE_ALL,      /* all the labels */
    MQL_SIGNATURE_ON,       /* only the listed labels */
    MQL_SIGNATURE_IGNORING, /* all the labels but the listed ones */
    MQL_SIGNATURE_WITHOUT,  /* all the labels and the name but the listed ones:
                               without a list it is the identity of the series */
} mql_signature_e;

/* Map of keys to consecutive indexes (0, 1, 2 ...) in insertion order. A key
 * is a sequence of bytes with its length: it can have any byte. */
typedef struct {
    size_t size;
    size_t used;
    struct mql_strmap_entry {
        char *key;
        size_t len;
        size_t hash;
        size_t idx;
    } *tbl;
} mql_strmap_t;

size_t mql_strmap_getsert(mql_strmap_t *map, const char *key, size_t len, bool *isnew);

ssize_t mql_strmap_get(mql_strmap_t *map, const char *key, size_t len);

void mql_strmap_destroy(mql_strmap_t *map);

bool mql_labels_has(const mql_labels_t *labels, const char *str);

/* Build in buf the key that identifies the group of the time series: it is
 * not a C string, it is used with the length of the buffer. */
int mql_timeseries_signature(strbuf_t *buf, const mql_timeseries_t *ts,
                             mql_signature_e mode, const mql_labels_t *labels);

/* Assign a group to every time series of the set, the series with the same
 * signature have the same group. The groups are indexes in the map, that can
 * be shared between sets. The array of groups must be freed by the caller. */
size_t *mql_timeseries_set_groups(const mql_timeseries_set_t *set, mql_strmap_t *map,
                                  mql_signature_e mode, const mql_labels_t *labels);

void mql_value_free(mql_value_t *value);

void mql_value_free_args(size_t argc, mql_value_t **argv);

mql_value_t *mql_value_series(void);

void mql_timeseries_set_reset(mql_timeseries_set_t *set);

void mql_timeseries_set_free(mql_timeseries_set_t *set);

mql_timeseries_set_t *mql_timeseries_set_alloc(size_t num);

mql_timeseries_t *mql_timeseries_set_add(mql_budget_t *budget, mql_timeseries_set_t *set,
                                         char *name, label_set_t *labels, size_t rows);
// mql_serie_t *mql_value_series_append(mql_value_t *value, char *name, label_set_t *labels);

// int mql_value_series_append(mql_value_t *value, char *name, label_set_t *labels, double *values);

void mql_timeseries_free(mql_timeseries_t *ts);

/* Alloc a time series with rows steps without samples, charged to the budget. */
mql_timeseries_t *mql_timeseries_alloc(mql_budget_t *budget, char *name, label_set_t *labels,
                                       size_t rows);

/* The series of the value outlive the evaluation: their samples are returned
 * to their budgets and they do not have one anymore. */
void mql_value_budget_detach(mql_value_t *value);

/* Add a series at the end of the set, that takes its ownership. Returns -1
 * if there is no memory: the set is not changed and the series is not freed. */
int mql_timeseries_set_append(mql_timeseries_set_t *set, mql_timeseries_t *ts);

/* Stable sort of the series of a set. */
int mql_timeseries_set_sort(mql_timeseries_set_t *set,
                            int (*cmp)(const void *, const void *, void *), void *arg);

/* Sort the series by their value in the last step. The series without value
 * in the last step are the last ones, after the NAN. */
int mql_timeseries_set_sort_by_value(mql_timeseries_set_t *set, bool desc);

/* Sort the series by the values of the labels, in the order of the list, and
 * then by the rest of their labels. The name of the metric is the label
 * __name__. The numbers inside the values are compared as numbers. */
int mql_timeseries_set_sort_by_labels(mql_timeseries_set_t *set, const mql_labels_t *labels,
                                      bool desc);

/* Remove the time series without any value. */
void mql_timeseries_set_compact(mql_timeseries_set_t *set);

/* A series is identified by its name and labels: merge the series of the set
 * with the same name and labels that do not have samples in the same step,
 * they are pieces of the same series (the result of "or", for example).
 * The series that have samples in the same step are left as they are, and
 * duplicates is set to true (if it is not NULL): they are only valid as the
 * argument of a function that groups them.
 * Returns -1 if there is no memory. */
int mql_timeseries_set_merge(mql_timeseries_set_t *set, bool *duplicates);

/* The first two series of the set with the same name and labels that have a
 * sample in the same step, to say them in an error: first and second are
 * their positions in the set and row the first step where both have a sample.
 * Returns false if there are none, or if there is no memory to look for them. */
bool mql_timeseries_set_overlap(const mql_timeseries_set_t *set, size_t *first, size_t *second,
                                size_t *row);

/* The series has no samples: the bits after the last step are never set. */
static inline bool mql_timeseries_is_empty(const mql_timeseries_t *ts)
{
    size_t size = mql_bitmap_size(ts->num);
    for (size_t i = 0; i < size; i++) {
        if (ts->valid[i] != 0)
            return false;
    }
    return true;
}

static inline void mql_timeseries_drop_name(mql_timeseries_t *ts)
{
    if (ts->name != NULL) {
        sfree(&ts->name);
    }
}

/* Vector with one series without labels that has the number in all the steps. */
mql_value_t *mql_value_number(mql_budget_t *budget, double number, size_t rows);

/* The series of the vector without labels, like a number, a time or the result
 * of an aggregation without labels: in an operation with another vector it is
 * applied to all its series. NULL if the vector is not only that series. */
static inline mql_timeseries_t *mql_value_single(const mql_value_t *value)
{
    if ((value->kind == MQL_VALUE_SERIES) && (value->series.num == 1) &&
        (value->series.ptr[0] != NULL) && (value->series.ptr[0]->labels.num == 0))
        return value->series.ptr[0];
    return NULL;
}

/* A parameter of a function (the k of topk, the limits of clamp ...) is a
 * constant, checked when the query is parsed: it is evaluated as a vector with
 * one series without labels that has the number in all the steps.
 * Value of a parameter in a step, false if it is not that. */
static inline bool mql_value_param_at(const mql_value_t *value, size_t row, double *number)
{
    if ((value->kind != MQL_VALUE_SERIES) || (value->series.num != 1))
        return false;
    const mql_timeseries_t *ts = value->series.ptr[0];
    if ((ts == NULL) || !mql_timeseries_has(ts, row))
        return false;
    *number = ts->value[row];
    return true;
}

mql_value_t *mql_value_string(const char *str);


mql_value_t *mql_value_parse(const char *data, size_t len);

int mql_value_to_json(mql_value_t *value, strbuf_t *buf, bool pretty);

int mql_value_to_yaml(mql_value_t *value, strbuf_t *buf);

int mql_value_to_text(mql_value_t *value, strbuf_t *buf);

int mql_value_to_table(mql_value_t *value, table_style_type_t style, strbuf_t *buf);

static inline void mql_value_inc_ref(mql_value_t *value)
{
    value->ref_cnt++;
}
