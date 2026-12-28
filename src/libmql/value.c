// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#include "log.h"
#include "libutils/common.h"
#include "libutils/table.h"
#include "libmetric/label_set.h"
#include "libmql/node.h"
#include "libmql/value.h"
#include "libmql/util.h"
#include "libutils/strbuf.h"
#include "libxson/json_parse.h"
#include "libxson/render.h"
#include "libxson/tree.h"

static inline mql_value_t *mql_value (mql_value_e kind)
{
    mql_value_t *value = calloc(1, sizeof(*value));
    if (value == NULL) {
        // FIXME
        return NULL;
    }

    value->ref_cnt++;

    value->kind = kind;
    return value;
}

static size_t mql_max_samples_limit = MQL_MAX_SAMPLES_DEFAULT;

size_t mql_max_samples(void)
{
    return __atomic_load_n(&mql_max_samples_limit, __ATOMIC_RELAXED);
}

void mql_max_samples_set(size_t samples)
{
    if (samples == 0)
        samples = MQL_MAX_SAMPLES_DEFAULT;
    __atomic_store_n(&mql_max_samples_limit, samples, __ATOMIC_RELAXED);
}

void mql_budget_init(mql_budget_t *budget)
{
    budget->limit = mql_max_samples();
    budget->used = 0;
    budget->exhausted = false;
    budget->timeout = 0;
    budget->deadline = 0;
    budget->read = 0;
}

void mql_budget_set_timeout(mql_budget_t *budget, uint64_t timeout)
{
    if (budget == NULL)
        return;

    budget->timeout = timeout;
    budget->deadline = timeout > 0 ? mql_clock_ms() + timeout : 0;
}

bool mql_budget_expired(const mql_budget_t *budget)
{
    return (budget != NULL) && mql_deadline_passed(budget->deadline);
}

bool mql_budget_charge(mql_budget_t *budget, size_t samples)
{
    /* Outside of an evaluation only the size of a single series is limited. */
    if (budget == NULL)
        return samples <= mql_max_samples();

    size_t used = __atomic_load_n(&budget->used, __ATOMIC_RELAXED);
    do {
        if ((used > budget->limit) || (samples > (budget->limit - used))) {
            __atomic_store_n(&budget->exhausted, true, __ATOMIC_RELAXED);
            return false;
        }
    } while (!__atomic_compare_exchange_n(&budget->used, &used, used + samples, true,
                                          __ATOMIC_RELAXED, __ATOMIC_RELAXED));

    return true;
}

void mql_budget_release(mql_budget_t *budget, size_t samples)
{
    if ((budget == NULL) || (samples == 0))
        return;

    __atomic_fetch_sub(&budget->used, samples, __ATOMIC_RELAXED);
}

bool mql_budget_exhausted(mql_budget_t *budget)
{
    return (budget != NULL) && __atomic_load_n(&budget->exhausted, __ATOMIC_RELAXED);
}

void *mql_budget_calloc(mql_budget_t *budget, size_t num, size_t size, size_t *charged)
{
    *charged = 0;

    if ((size > 0) && (num > (SIZE_MAX / size)))
        return NULL;

    size_t samples = (num * size + sizeof(double) - 1) / sizeof(double);
    if (!mql_budget_charge(budget, samples))
        return NULL;

    void *ptr = calloc(num > 0 ? num : 1, size > 0 ? size : 1);
    if (ptr == NULL) {
        mql_budget_release(budget, samples);
        return NULL;
    }

    *charged = samples;

    return ptr;
}

void mql_budget_free(mql_budget_t *budget, void *ptr, size_t charged)
{
    if (ptr == NULL)
        return;

    free(ptr);
    mql_budget_release(budget, charged);
}

void mql_value_budget_detach(mql_value_t *value)
{
    if ((value == NULL) || (value->kind != MQL_VALUE_SERIES))
        return;

    for (size_t i = 0; i < value->series.num; i++) {
        mql_timeseries_t *ts = value->series.ptr[i];
        if (ts == NULL)
            continue;
        mql_budget_release(ts->budget, ts->charged);
        ts->budget = NULL;
        ts->charged = 0;
    }
}

int mql_timeseries_resize(mql_timeseries_t *ts, size_t rows, double *value, uint8_t *valid)
{
    if (rows > ts->charged) {
        if (!mql_budget_charge(ts->budget, rows - ts->charged))
            return -1;
    } else {
        mql_budget_release(ts->budget, ts->charged - rows);
    }

    ts->charged = rows;

    free(ts->value);
    free(ts->valid);
    ts->value = value;
    ts->valid = valid;
    ts->num = rows;

    return 0;
}

void mql_timeseries_free(mql_timeseries_t *ts)
{
    if (ts == NULL)
        return;
    mql_budget_release(ts->budget, ts->charged);
    free(ts->name);
    label_set_reset(&ts->labels);
    free(ts->value);
    free(ts->valid);
    free(ts);
}

mql_timeseries_t *mql_timeseries_alloc(mql_budget_t *budget, char *name, label_set_t *labels,
                                       size_t rows)
{
    if (!mql_budget_charge(budget, rows))
        return NULL;

    mql_timeseries_t *ts = calloc(1, sizeof(*ts));
    if (ts == NULL) {
        mql_budget_release(budget, rows);
        return NULL;
    }

    ts->budget = budget;
    ts->charged = rows;

    if (name != NULL) {
        ts->name = strdup(name);
        if (ts->name == NULL) {
            mql_timeseries_free(ts);
            return NULL;
        }
    }

    if ((labels != NULL) && (label_set_clone(&ts->labels, *labels) != 0)) {
        mql_timeseries_free(ts);
        return NULL;
    }

    ts->num = rows;

    double *value = malloc((rows > 0 ? rows : 1) * sizeof(*value));
    if (value == NULL) {
        mql_timeseries_free(ts);
        // FIXME
        return NULL;
    }

    for (size_t i = 0; i < rows; i++) {
        value[i] = NAN;
    }

    ts->value =  value;

    ts->valid = mql_bitmap_alloc(rows);
    if (ts->valid == NULL) {
        mql_timeseries_free(ts);
        return NULL;
    }

    return ts;
}

void mql_timeseries_set_reset(mql_timeseries_set_t *set)
{
    if (set == NULL)
        return;

    for (size_t i = 0; i < set->num; i++) {
        mql_timeseries_free(set->ptr[i]);
    }

    free(set->ptr);
    set->num = 0;
    set->alloc = 0;
    set->ptr = NULL;
}

void mql_timeseries_set_free(mql_timeseries_set_t *set)
{
    if (set == NULL)
        return;

    mql_timeseries_set_reset(set);

    free(set);
}

mql_timeseries_set_t *mql_timeseries_set_alloc(size_t num)
{
    mql_timeseries_set_t *set = calloc(1, sizeof(*set));
    if (set == NULL)
        return NULL;

    if (num == 0)
        return set;

    set->ptr = calloc(num, sizeof(*set->ptr));
    if (set->ptr == NULL) {
        free(set);
        return NULL;
    }
    set->num = num;
    set->alloc = num;

    for (size_t i = 0; i < num; i++) {
        set->ptr[i] = calloc(1, sizeof(mql_timeseries_t));
        if (set->ptr[i] == NULL) {
            mql_timeseries_set_reset(set);
            free(set);
            return NULL;
        }
    }

    return set;
}

void mql_value_free(mql_value_t *value)
{
    if (value == NULL)
        return;

    value->ref_cnt--;

    if (value->ref_cnt > 0)
        return;

    switch (value->kind) {
        case MQL_VALUE_NONE:
            break;
        case MQL_VALUE_SERIES:
            mql_timeseries_set_reset(&value->series);
            break;
        case MQL_VALUE_STRING:
            free(value->string);
            break;
    }

    free(value);
}

void mql_value_free_args(size_t argc, mql_value_t **argv)
{
    for (size_t i = 0; i < argc; i++) {
        mql_value_free(argv[i]);
    }
}

mql_value_t *mql_value_series(void)
{
   return mql_value(MQL_VALUE_SERIES);
}

int mql_timeseries_set_append(mql_timeseries_set_t *set, mql_timeseries_t *ts)
{
    if (set->num >= set->alloc) {
        /* the double while the set is small, a fixed number after it */
        size_t alloc = set->alloc;
        if (alloc == 0)
            alloc = MQL_TIMESERIES_SET_ALLOC_MIN;
        else if (alloc < MQL_TIMESERIES_SET_GROW_MAX)
            alloc *= 2;
        else if (alloc <= (SIZE_MAX - MQL_TIMESERIES_SET_GROW_MAX))
            alloc += MQL_TIMESERIES_SET_GROW_MAX;
        else
            return -1;

        /* a set filled by hand without alloc */
        if (alloc <= set->num)
            alloc = set->num + 1;

        if (alloc > (SIZE_MAX / sizeof(*set->ptr)))
            return -1;

        mql_timeseries_t **tmp = realloc(set->ptr, alloc * sizeof(*set->ptr));
        if (tmp == NULL)
            return -1;

        set->ptr = tmp;
        set->alloc = alloc;
    }

    set->ptr[set->num] = ts;
    set->num++;

    return 0;
}

mql_timeseries_t *mql_timeseries_set_add(mql_budget_t *budget, mql_timeseries_set_t *set,
                                         char *name, label_set_t *labels, size_t rows)
{
    mql_timeseries_t *ts = mql_timeseries_alloc(budget, name, labels, rows);
    if (ts == NULL)
        return NULL;

    if (mql_timeseries_set_append(set, ts) != 0) {
        mql_timeseries_free(ts);
        return NULL;
    }

    return ts;
}

void mql_timeseries_set_compact(mql_timeseries_set_t *set)
{
    size_t n = 0;

    for (size_t i = 0; i < set->num; i++) {
        mql_timeseries_t *ts = set->ptr[i];
        if ((ts == NULL) || (ts->value == NULL) || (ts->valid == NULL) ||
            mql_timeseries_is_empty(ts)) {
            mql_timeseries_free(ts);
            continue;
        }
        set->ptr[n++] = ts;
    }

    set->num = n;
}

/* Value used to sort a series: its value in the last step */
static bool mql_timeseries_sort_value(const mql_timeseries_t *ts, double *value)
{
    if ((ts->num == 0) || !mql_timeseries_has(ts, ts->num - 1))
        return false;

    *value = ts->value[ts->num - 1];

    return true;
}

/* The series without value and the NAN are always the last ones */
static int mql_timeseries_cmp_sort_value(const mql_timeseries_t *tsa, const mql_timeseries_t *tsb,
                                         bool desc)
{
    double va = NAN;
    double vb = NAN;
    bool hasa = mql_timeseries_sort_value(tsa, &va);
    bool hasb = mql_timeseries_sort_value(tsb, &vb);

    if (!hasa || !hasb)
        return hasa == hasb ? 0 : (hasa ? -1 : 1);
    if (isnan(va))
        return isnan(vb) ? 0 : 1;
    if (isnan(vb))
        return -1;
    if (va < vb)
        return desc ? 1 : -1;
    if (va > vb)
        return desc ? -1 : 1;
    return 0;
}

static int mql_timeseries_cmp_asc(const void *a, const void *b)
{
    return mql_timeseries_cmp_sort_value(*(mql_timeseries_t * const *)a,
                                         *(mql_timeseries_t * const *)b, false);
}

static int mql_timeseries_cmp_desc(const void *a, const void *b)
{
    return mql_timeseries_cmp_sort_value(*(mql_timeseries_t * const *)a,
                                         *(mql_timeseries_t * const *)b, true);
}

/* Stable sort of the series of a set */
int mql_timeseries_set_sort(mql_timeseries_set_t *set,
                                   int (*cmp)(const void *, const void *, void *), void *arg)
{
    if (set->num < 2)
        return 0;

    mql_timeseries_t **tmp = malloc(set->num * sizeof(*tmp));
    if (tmp == NULL)
        return -1;

    /* merge sort bottom-up */
    mql_timeseries_t **src = set->ptr;
    mql_timeseries_t **dst = tmp;
    for (size_t width = 1; width < set->num; width *= 2) {
        for (size_t lo = 0; lo < set->num; lo += 2 * width) {
            size_t mid = lo + width < set->num ? lo + width : set->num;
            size_t hi = lo + 2 * width < set->num ? lo + 2 * width : set->num;
            size_t i = lo, j = mid, k = lo;
            while ((i < mid) && (j < hi)) {
                if (cmp(&src[j], &src[i], arg) < 0)
                    dst[k++] = src[j++];
                else
                    dst[k++] = src[i++];
            }
            while (i < mid)
                dst[k++] = src[i++];
            while (j < hi)
                dst[k++] = src[j++];
        }
        mql_timeseries_t **swap = src;
        src = dst;
        dst = swap;
    }

    if (src != set->ptr)
        memcpy(set->ptr, src, set->num * sizeof(*tmp));

    free(tmp);

    return 0;
}

static int mql_timeseries_cmp_value(const void *a, const void *b, void *arg)
{
    bool desc = *(bool *)arg;
    return desc ? mql_timeseries_cmp_desc(a, b) : mql_timeseries_cmp_asc(a, b);
}

int mql_timeseries_set_sort_by_value(mql_timeseries_set_t *set, bool desc)
{
    return mql_timeseries_set_sort(set, mql_timeseries_cmp_value, &desc);
}

/* Compare strings with the numbers inside them in numeric order */
static int mql_natural_cmp(const char *a, const char *b)
{
    while ((*a != '\0') && (*b != '\0')) {
        bool da = (*a >= '0') && (*a <= '9');
        bool db = (*b >= '0') && (*b <= '9');

        if (da && db) {
            while (*a == '0')
                a++;
            while (*b == '0')
                b++;
            const char *ea = a;
            const char *eb = b;
            while ((*ea >= '0') && (*ea <= '9'))
                ea++;
            while ((*eb >= '0') && (*eb <= '9'))
                eb++;
            if ((ea - a) != (eb - b))
                return (ea - a) < (eb - b) ? -1 : 1;
            int cmp = strncmp(a, b, (size_t)(ea - a));
            if (cmp != 0)
                return cmp;
            a = ea;
            b = eb;
            continue;
        }

        if (*a != *b)
            return (unsigned char)*a < (unsigned char)*b ? -1 : 1;

        a++;
        b++;
    }

    if (*a != '\0')
        return 1;
    if (*b != '\0')
        return -1;
    return 0;
}

typedef struct {
    bool desc;
    const mql_labels_t *labels;
} mql_sort_labels_t;

static const char *mql_timeseries_sort_label(const mql_timeseries_t *ts, const char *name)
{
    if (strcmp(name, "__name__") == 0)
        return ts->name != NULL ? ts->name : "";

    label_pair_t *pair = label_set_read(ts->labels, name);

    return pair != NULL ? pair->value : "";
}

static int mql_timeseries_cmp_labels(const void *a, const void *b, void *arg)
{
    const mql_timeseries_t *tsa = *(mql_timeseries_t * const *)a;
    const mql_timeseries_t *tsb = *(mql_timeseries_t * const *)b;
    mql_sort_labels_t *sort = arg;

    for (int i = 0; (sort->labels != NULL) && (i < sort->labels->num); i++) {
        const char *label = sort->labels->labels[i];
        int cmp = mql_natural_cmp(mql_timeseries_sort_label(tsa, label),
                                  mql_timeseries_sort_label(tsb, label));
        if (cmp != 0)
            return sort->desc ? -cmp : cmp;
    }

    /* Use all the labels to have a deterministic order */
    size_t num = tsa->labels.num < tsb->labels.num ? tsa->labels.num : tsb->labels.num;
    for (size_t i = 0; i < num; i++) {
        int cmp = strcmp(tsa->labels.ptr[i].name, tsb->labels.ptr[i].name);
        if (cmp == 0)
            cmp = mql_natural_cmp(tsa->labels.ptr[i].value, tsb->labels.ptr[i].value);
        if (cmp != 0)
            return sort->desc ? -cmp : cmp;
    }

    if (tsa->labels.num != tsb->labels.num) {
        int cmp = tsa->labels.num < tsb->labels.num ? -1 : 1;
        return sort->desc ? -cmp : cmp;
    }

    return 0;
}

int mql_timeseries_set_sort_by_labels(mql_timeseries_set_t *set, const mql_labels_t *labels,
                                      bool desc)
{
    mql_sort_labels_t sort = { .desc = desc, .labels = labels };

    return mql_timeseries_set_sort(set, mql_timeseries_cmp_labels, &sort);
}

bool mql_labels_has(const mql_labels_t *labels, const char *str)
{
    if (labels == NULL)
        return false;

    for (int i = 0; i < labels->num ; i++) {
        if (strcmp(labels->labels[i], str) == 0)
            return true;
    }

    return false;
}

/* The signature is a sequence of strings, every one written with its length
 * before it, a uint32_t: a string can have any byte and two different
 * sequences never produce the same signature. It is not a C string, it is
 * used with its length as the key of a mql_strmap_t.
 *
 * The first string is the name of the metric, empty if the signature does
 * not have it, and then the name and the value of every label. */
static inline int mql_signature_putstr(strbuf_t *buf, const char *str)
{
    size_t len = strlen(str);
    if (len > UINT32_MAX)
        return -1;

    uint32_t len32 = (uint32_t)len;
    int status = strbuf_putstrn(buf, (const char *)&len32, sizeof(len32));
    status |= strbuf_putstrn(buf, str, len);

    return status;
}

int mql_timeseries_signature(strbuf_t *buf, const mql_timeseries_t *ts,
                             mql_signature_e mode, const mql_labels_t *labels)
{
    int status = 0;

    strbuf_reset(buf);

    /* The name of the metric is the label __name__. To match the series of
       two vectors it is only used on demand, with on (__name__): two metrics
       with different names can be matched. To group series (aggregations) it
       is a label like the other ones. */
    bool named = mql_labels_has(labels, "__name__");
    if ((ts->name != NULL) && (((mode == MQL_SIGNATURE_ON) && named) ||
                               ((mode == MQL_SIGNATURE_WITHOUT) && !named)))
        status |= mql_signature_putstr(buf, ts->name);
    else
        status |= mql_signature_putstr(buf, "");

    for (size_t i = 0; i < ts->labels.num; i++) {
        label_pair_t *pair = &ts->labels.ptr[i];

        if (mode != MQL_SIGNATURE_ALL) {
            bool found = mql_labels_has(labels, pair->name);
            if ((mode == MQL_SIGNATURE_ON) && !found)
                continue;
            if ((mode != MQL_SIGNATURE_ON) && found)
                continue;
        }

        status |= mql_signature_putstr(buf, pair->name);
        status |= mql_signature_putstr(buf, pair->value);
    }

    return status;
}

size_t *mql_timeseries_set_groups(const mql_timeseries_set_t *set, mql_strmap_t *map,
                                  mql_signature_e mode, const mql_labels_t *labels)
{
    size_t *group = malloc((set->num > 0 ? set->num : 1) * sizeof(*group));
    if (group == NULL)
        return NULL;

    strbuf_t buf = STRBUF_CREATE;

    for (size_t i = 0; i < set->num; i++) {
        int status = mql_timeseries_signature(&buf, set->ptr[i], mode, labels);
        if (status == 0) {
            group[i] = mql_strmap_getsert(map, buf.ptr, strbuf_len(&buf), NULL);
            if (group[i] == SIZE_MAX)
                status = -1;
        }
        if (status != 0) {
            strbuf_destroy(&buf);
            free(group);
            return NULL;
        }
    }

    strbuf_destroy(&buf);

    return group;
}

static size_t mql_strmap_hash(const char *key, size_t len)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < len; i++) {
        hash ^= (unsigned char)key[i];
        hash *= UINT64_C(1099511628211);
    }
    return (size_t)hash;
}

static int mql_strmap_resize(mql_strmap_t *map, size_t size)
{
    struct mql_strmap_entry *tbl = calloc(size, sizeof(*tbl));
    if (tbl == NULL)
        return -1;

    for (size_t i = 0; i < map->size; i++) {
        if (map->tbl[i].key == NULL)
            continue;
        size_t pos = map->tbl[i].hash & (size - 1);
        while (tbl[pos].key != NULL)
            pos = (pos + 1) & (size - 1);
        tbl[pos] = map->tbl[i];
    }

    free(map->tbl);
    map->tbl = tbl;
    map->size = size;

    return 0;
}

static ssize_t mql_strmap_find(const mql_strmap_t *map, const char *key, size_t len, size_t hash)
{
    if (map->size == 0)
        return -1;

    size_t pos = hash & (map->size - 1);
    while (map->tbl[pos].key != NULL) {
        const struct mql_strmap_entry *entry = &map->tbl[pos];
        if ((entry->hash == hash) && (entry->len == len) &&
            ((len == 0) || (memcmp(entry->key, key, len) == 0)))
            return (ssize_t)entry->idx;
        pos = (pos + 1) & (map->size - 1);
    }

    return -1;
}

ssize_t mql_strmap_get(mql_strmap_t *map, const char *key, size_t len)
{
    return mql_strmap_find(map, key, len, mql_strmap_hash(key, len));
}

/* Returns the index of the key, inserting it if is not found.
 * On failure returns SIZE_MAX. */
size_t mql_strmap_getsert(mql_strmap_t *map, const char *key, size_t len, bool *isnew)
{
    if (isnew != NULL)
        *isnew = false;

    size_t hash = mql_strmap_hash(key, len);

    ssize_t idx = mql_strmap_find(map, key, len, hash);
    if (idx >= 0)
        return (size_t)idx;

    if ((map->used + 1) * 2 > map->size) {
        if (mql_strmap_resize(map, map->size == 0 ? 16 : map->size * 2) != 0)
            return SIZE_MAX;
    }

    /* an entry is used if it has a key: also the empty one */
    char *dkey = malloc(len > 0 ? len : 1);
    if (dkey == NULL)
        return SIZE_MAX;
    if (len > 0)
        memcpy(dkey, key, len);

    size_t pos = hash & (map->size - 1);
    while (map->tbl[pos].key != NULL)
        pos = (pos + 1) & (map->size - 1);

    map->tbl[pos].key = dkey;
    map->tbl[pos].len = len;
    map->tbl[pos].hash = hash;
    map->tbl[pos].idx = map->used;
    map->used++;

    if (isnew != NULL)
        *isnew = true;

    return map->tbl[pos].idx;
}

void mql_strmap_destroy(mql_strmap_t *map)
{
    if (map == NULL)
        return;

    for (size_t i = 0; i < map->size; i++)
        free(map->tbl[i].key);

    free(map->tbl);
    map->tbl = NULL;
    map->size = 0;
    map->used = 0;
}

int mql_timeseries_set_merge(mql_timeseries_set_t *set, bool *duplicates)
{
    if (duplicates != NULL)
        *duplicates = false;

    if (set->num < 2)
        return 0;

    mql_strmap_t map = {0};
    strbuf_t buf = STRBUF_CREATE;
    size_t *first = calloc(set->num, sizeof(*first));
    bool merged = false;
    int ret = 0;

    if (first == NULL)
        return -1;

    for (size_t i = 0; i < set->num; i++) {
        mql_timeseries_t *ts = set->ptr[i];
        if (ts == NULL)
            continue;

        /* the name and all the labels */
        int status = mql_timeseries_signature(&buf, ts, MQL_SIGNATURE_WITHOUT, NULL);
        if (status != 0) {
            ret = -1;
            break;
        }

        bool isnew = false;
        size_t idx = mql_strmap_getsert(&map, buf.ptr, strbuf_len(&buf), &isnew);
        if (idx == SIZE_MAX) {
            ret = -1;
            break;
        }

        if (isnew) {
            first[idx] = i;
            continue;
        }

        mql_timeseries_t *dst = set->ptr[first[idx]];

        bool overlap = false;
        for (size_t j = 0; (j < ts->num) && (j < dst->num); j++) {
            if (mql_timeseries_has(ts, j) && mql_timeseries_has(dst, j)) {
                overlap = true;
                break;
            }
        }

        if (overlap || (ts->num > dst->num)) {
            if (duplicates != NULL)
                *duplicates = true;
            continue;
        }

        for (size_t j = 0; j < ts->num; j++) {
            if (mql_timeseries_has(ts, j))
                mql_timeseries_set(dst, j, ts->value[j]);
        }

        mql_timeseries_free(ts);
        set->ptr[i] = NULL;
        merged = true;
    }

    strbuf_destroy(&buf);
    mql_strmap_destroy(&map);
    free(first);

    if (merged) {
        size_t n = 0;
        for (size_t i = 0; i < set->num; i++) {
            if (set->ptr[i] != NULL)
                set->ptr[n++] = set->ptr[i];
        }
        set->num = n;
    }

    return ret;
}

bool mql_timeseries_set_overlap(const mql_timeseries_set_t *set, size_t *first, size_t *second,
                                size_t *row)
{
    if (set->num < 2)
        return false;

    mql_strmap_t map = {0};
    strbuf_t buf = STRBUF_CREATE;
    /* the series with the same name and labels are linked from the first one */
    size_t *head = malloc(set->num * sizeof(*head));
    size_t *next = malloc(set->num * sizeof(*next));
    bool found = false;

    for (size_t i = 0; (head != NULL) && (next != NULL) && !found && (i < set->num); i++) {
        const mql_timeseries_t *ts = set->ptr[i];
        next[i] = SIZE_MAX;
        if (ts == NULL)
            continue;

        /* the name and all the labels */
        if (mql_timeseries_signature(&buf, ts, MQL_SIGNATURE_WITHOUT, NULL) != 0)
            break;

        bool isnew = false;
        size_t idx = mql_strmap_getsert(&map, buf.ptr, strbuf_len(&buf), &isnew);
        if (idx == SIZE_MAX)
            break;

        if (isnew) {
            head[idx] = i;
            continue;
        }

        size_t last = head[idx];
        for (size_t k = head[idx]; (k != SIZE_MAX) && !found; k = next[k]) {
            const mql_timeseries_t *other = set->ptr[k];
            last = k;
            for (size_t j = 0; (j < ts->num) && (j < other->num); j++) {
                if (mql_timeseries_has(ts, j) && mql_timeseries_has(other, j)) {
                    *first = k;
                    *second = i;
                    *row = j;
                    found = true;
                    break;
                }
            }
        }
        next[last] = i;
    }

    strbuf_destroy(&buf);
    mql_strmap_destroy(&map);
    free(head);
    free(next);

    return found;
}

mql_value_t *mql_value_number(mql_budget_t *budget, double number, size_t rows)
{
    mql_value_t *value = mql_value(MQL_VALUE_SERIES);
    if (value == NULL)
        return NULL;

    mql_timeseries_t *ts = mql_timeseries_set_add(budget, &value->series, NULL, NULL, rows);
    if (ts == NULL) {
        mql_value_free(value);
        return NULL;
    }

    for (size_t i = 0; i < rows; i++)
        mql_timeseries_set(ts, i, number);

    return value;
}

mql_value_t *mql_value_string(const char *str)
{
    mql_value_t *value = mql_value(MQL_VALUE_STRING);
    if (value == NULL)
        return NULL;

    value->string = strdup(str);
    if (value->string == NULL) {
        mql_value_free(value);
        return NULL;
    }

    return value;
}

/* The labels are an object with the value of every label, a string, as
 * mql_value_render writes them. Returns -1 if they are not that. */
int mql_value_parse_labels(xson_value_t *xlabels, label_set_t *labels)
{
    for (size_t i = 0; i < xson_value_object_size(xlabels); i++) {
        xson_keyval_t *kv = xson_value_object_at(xlabels, i);
        if (kv == NULL)
            return -1;
        char *key = xson_keyval_key(kv);

        xson_value_t *value = xson_keyval_value(kv);
        if ((key == NULL) || !xson_value_is_string(value))
            return -1;

        char *str = xson_value_get_string(value);

        if (label_set_add(labels, true, key, str) != 0)
            return -1;
    }

    return 0;
}

mql_timeseries_t *mql_value_parse_serie(xson_value_t *serie)
{
    char *name = NULL;
    xson_value_t *labels = NULL;
    xson_value_t *values = NULL;

    for (size_t i = 0; i < xson_value_object_size(serie); i++) {
        xson_keyval_t *kv = xson_value_object_at(serie, i);
        if (kv == NULL)
            break;
        char *key = xson_keyval_key(kv);

        if (strcmp(key, "name") == 0) {
            if (!xson_value_is_string(xson_keyval_value(kv)))
                return NULL;
            name = xson_value_get_string(xson_keyval_value(kv));
        } else if (strcmp(key, "labels") == 0) {
            labels = xson_keyval_value(kv);
        } else if (strcmp(key, "values") == 0) {
            values = xson_keyval_value(kv);
        }
    }

    if (values == NULL)
        return NULL;

    if (!xson_value_is_array(values))
        return NULL;

    if (xson_value_array_size(values) == 0)
        return NULL;

    /* an object, as mql_value_render writes them */
    if (labels != NULL) {
        if (!xson_value_is_object(labels))
            return NULL;
    }

    mql_timeseries_t *ts = calloc(1, sizeof(*ts));
    if (ts == NULL)
        return NULL;

    if (name != NULL) {
        ts->name = strdup(name);
        if (ts->name == NULL) {
            ERROR("strdup failed.");
            mql_timeseries_free(ts);
            return NULL;
        }
    }

    if ((labels != NULL) && (mql_value_parse_labels(labels, &ts->labels) != 0)) {
        mql_timeseries_free(ts);
        return NULL;
    }

    ts->num = xson_value_array_size(values);
    ts->value = malloc(ts->num * sizeof(double));
    ts->valid = mql_bitmap_alloc(ts->num);
    if ((ts->value == NULL) || (ts->valid == NULL)) {
        ERROR("malloc failed.");
        mql_timeseries_free(ts);
        return NULL;
    }

    for (size_t i = 0; i < ts->num; i++)
        ts->value[i] = NAN;

    /* Every value is an array with the number, or a null for a step without
       sample, that can be followed by its time: [number] or [number, time].
       Another thing is not a series: it is not kept with a part of its values. */
    bool ok = true;
    for (size_t i = 0; ok && (i < ts->num); i++) {
        xson_value_t *value = xson_value_array_at(values, i);
        if ((value == NULL) || !xson_value_is_array(value)) {
            ok = false;
            break;
        }

        size_t size = xson_value_array_size(value);
        if ((size != 1) && (size != 2)) {
            ok = false;
            break;
        }

        xson_value_t *number = xson_value_array_at(value, 0);
        if (number == NULL) {
            ok = false;
            break;
        }

        if (size == 2) {
            xson_value_t *timestamp = xson_value_array_at(value, 1);
            if ((timestamp == NULL) || !xson_value_is_number(timestamp)) {
                ok = false;
                break;
            }
            // FIXME
        }

        /* A null is a step without sample */
        if (xson_value_is_null(number))
            continue;

        if (!xson_value_is_number(number)) {
            ok = false;
            break;
        }

        mql_timeseries_set(ts, i, xson_value_get_number(number));
    }

    if (!ok) {
        mql_timeseries_free(ts);
        return NULL;
    }

    return ts;
}

/* Parse a value written by mql_value_to_json: an array of series, a string
 * or a number. Returns NULL if it is not that or if there is no memory: a
 * value is never returned with a part of its series. */
mql_value_t *mql_value_parse(const char *data, size_t len)
{
    char error_buffer[256];
    error_buffer[0] = '\0';
    xson_tree_parser_t *parser = xson_tree_parser_init(error_buffer, sizeof(error_buffer));
    if (parser == NULL)
        return NULL;

    int status = xson_tree_parser_chunk(parser, (const unsigned char *)data, len);
    if (status != 0) {
        ERROR("Failed to parse value.");
        xson_tree_parser_free(parser);
        return NULL;
    }

    xson_value_t *tree = xson_tree_parser_complete(parser);
    if (tree == NULL) {
        xson_tree_parser_free(parser);
        return NULL;
    }

    xson_tree_parser_free(parser);

    mql_value_t *value = NULL;

    if (xson_value_is_array(tree)) {
        /* with its reference, to free it with mql_value_free */
        value = mql_value(MQL_VALUE_SERIES);
        if (value == NULL) {
            ERROR("calloc failed.");
            xson_value_free(tree);
            return NULL;
        }

        size_t size = xson_value_array_size(tree);

        /* the set has the series that were parsed: on error they are freed */
        for (size_t i = 0; i < size; i++) {
            xson_value_t *serie = xson_value_array_at(tree, i);
            mql_timeseries_t *ts = xson_value_is_object(serie) ? mql_value_parse_serie(serie)
                                                               : NULL;
            if ((ts == NULL) || (mql_timeseries_set_append(&value->series, ts) != 0)) {
                mql_timeseries_free(ts);
                mql_value_free(value);
                xson_value_free(tree);
                return NULL;
            }
        }
    } else if (xson_value_is_string(tree)) {
        char *str = xson_value_get_string(tree);
        value = mql_value_string(str != NULL ? str : "");
    } else if (xson_value_is_number(tree)) {
        /* a number is a vector with one series without labels */
        value = mql_value_number(NULL, xson_value_get_number(tree), 1);
    }

    /* the value has its own copies */
    xson_value_free(tree);

    return value;
}

int mql_value_render(mql_timeseries_set_t *list, strbuf_t *buf,
                     xson_render_type_t type, xson_render_option_t options)
{
    xson_render_t r = {0};

    xson_render_init(&r, buf, type, options);

    xson_render_status_t rstatus = xson_render_array_open(&r);
    for (size_t i = 0; i < list->num; i++) {
        mql_timeseries_t *serie = list->ptr[i];
        if (serie == NULL)
            continue;
        rstatus |= xson_render_map_open(&r);
        if (serie->name != NULL) {
            rstatus |= xson_render_key_string(&r, "name");
            rstatus |= xson_render_string(&r, serie->name);
        }
        if (serie->labels.num > 0) {
            rstatus |= xson_render_key_string(&r, "labels");
            rstatus |= xson_render_map_open(&r);
            for (size_t j = 0; j < serie->labels.num ; j++) {
                rstatus |= xson_render_key_string(&r, serie->labels.ptr[j].name);
                rstatus |= xson_render_string(&r, serie->labels.ptr[j].value);
            }
            rstatus |= xson_render_map_close(&r);
        }
        if (serie->num > 0) {
            rstatus |= xson_render_key_string(&r, "values");
            rstatus |= xson_render_array_open(&r);

            for (size_t j = 0; j < serie->num; j++) {
                rstatus |= xson_render_array_open(&r);
                if (mql_timeseries_has(serie, j))
                    rstatus |= xson_render_double(&r, serie->value[j]);
                else
                    rstatus |= xson_render_null(&r);
               //  rstatus |= xson_render_integer(&r, serie->points[j].timestamp); // FIXME
                rstatus |= xson_render_array_close(&r);
            }
            rstatus |= xson_render_array_close(&r);
        }
        rstatus |= xson_render_map_close(&r);
    }
    rstatus |= xson_render_array_close(&r);

    return rstatus;
}

int mql_value_to_json(mql_value_t *value, strbuf_t *buf, bool pretty)
{
    if (value->kind != MQL_VALUE_SERIES)
        return 0;

    mql_timeseries_set_t *list = &value->series;

    return mql_value_render(list, buf, XSON_RENDER_TYPE_JSON,
                                       pretty ? XSON_RENDER_OPTION_JSON_BEAUTIFY : 0);
}

int mql_value_to_yaml(mql_value_t *value, strbuf_t *buf)
{
    if (value->kind != MQL_VALUE_SERIES)
        return 0;

    mql_timeseries_set_t *list = &value->series;

    return mql_value_render(list, buf, XSON_RENDER_TYPE_SYAML, 0);
}

int mql_value_to_text(mql_value_t *value, strbuf_t *buf)
{
    if (value->kind != MQL_VALUE_SERIES)
        return 0;

    mql_timeseries_set_t *list = &value->series;

    for (size_t i = 0; i < list->num; i++) {
        mql_timeseries_t *serie = list->ptr[i];
        if (serie == NULL)
            continue;
        size_t len = strbuf_len(buf);
        if (serie->name != NULL)
            strbuf_print(buf, serie->name);
        if (serie->labels.num > 0) {
           strbuf_putchar(buf, '{');
           for (size_t j = 0; j < serie->labels.num ; j++) {
               if (j != 0)
                   strbuf_putchar(buf, ',');
               strbuf_putstr(buf, serie->labels.ptr[j].name);
               strbuf_putstr(buf, "=\"");
               strbuf_putescape_label(buf, serie->labels.ptr[j].value);
               strbuf_putchar(buf, '"');
           }
           strbuf_putchar(buf, '}');
        }
        len = strbuf_len(buf) - len;

        if (serie->num > 0) {
            for (size_t j = 0; j < serie->num; j++) {
                if (j != 0)
                    strbuf_putxchar(buf, ' ', len);
                strbuf_putchar(buf, ' ');
                strbuf_putdouble(buf, serie->value[j]);
                strbuf_putchar(buf, ' ');
                // strbuf_putuint(buf, serie->points[j].timestamp); // FIXME
                strbuf_putchar(buf, '\n');
            }
        } else {
            strbuf_putchar(buf, '\n');
        }
    }


    return 0;
}

int mql_value_to_table(mql_value_t *value, table_style_type_t style, strbuf_t *buf)
{
    if (value->kind != MQL_VALUE_SERIES)
        return 0;

    mql_timeseries_set_t *list = &value->series;

    size_t max_len[3];
    max_len[0] = strlen("METRIC");
    max_len[1] = strlen("VALUE");
    max_len[2] = strlen("TIMESTAMP");

    /* the width of the first column is the one of the longest series: its
       name and its labels between braces */
    for (size_t i = 0; i < list->num; i++) {
        if (list->ptr[i] == NULL)
            continue;
        size_t len = 0;
        if (list->ptr[i]->name != NULL)
            len = strlen(list->ptr[i]->name);
        if (list->ptr[i]->labels.num > 0)
            len += label_set_strlen(&list->ptr[i]->labels) + 2;
        if (len > max_len[0])
            max_len[0] = len;
    }

    if (max_len[1] < 24)
        max_len[1] = 24;
    if (max_len[2] < 24)
        max_len[2] = 24;

    int status = 0;

    table_t tbl = {0};
    table_init(&tbl, buf, style, max_len, 3, 1);

    status |= table_begin(&tbl);
    status |= table_header_begin(&tbl);
    status |= table_header_cell(&tbl, "METRIC");
    status |= table_header_cell(&tbl, "VALUE");
    status |= table_header_cell(&tbl, "TIMESTAMP");
    status |= table_header_end(&tbl);

    char buffer[4096];
    strbuf_t lbuf = STRBUF_CREATE_STATIC(buffer);

    for (size_t i = 0; i < list->num; i++) {
        mql_timeseries_t *serie = list->ptr[i];
        if (serie == NULL)
            continue;

        status |= table_row_begin(&tbl);

        /* the name and the labels are the text of the cell, not of the table */
        strbuf_reset(&lbuf);
        if (serie->name != NULL)
            strbuf_print(&lbuf, serie->name);
        if (serie->labels.num > 0) {
            strbuf_putchar(&lbuf, '{');
            for (size_t j = 0; j < serie->labels.num ; j++) {
                if (j != 0)
                    strbuf_putchar(&lbuf, ',');
                strbuf_putstr(&lbuf, serie->labels.ptr[j].name);
                strbuf_putstr(&lbuf, "=\"");
                strbuf_putescape_label(&lbuf, serie->labels.ptr[j].value);
                strbuf_putchar(&lbuf, '"');
            }
            strbuf_putchar(&lbuf, '}');
        }
        status |= table_row_cell(&tbl, lbuf.ptr);

        if (serie->num > 0) {
            for (size_t j = 0; j < serie->num; j++) {
                if (j != 0) {
                    status |= table_row_begin(&tbl);
                    status |= table_row_cell(&tbl, "");
                }

                strbuf_reset(&lbuf);
                strbuf_putdouble(&lbuf, serie->value[j]);
                status |= table_row_cell(&tbl, lbuf.ptr);

                strbuf_reset(&lbuf);
                // strbuf_putuint(&lbuf, serie->points[j].timestamp); // FIXME
                status |= table_row_cell(&tbl, lbuf.ptr);

                status |= table_row_end(&tbl);
            }
        } else {
            status |= table_row_cell(&tbl, "");
            status |= table_row_cell(&tbl, "");
            status |= table_row_end(&tbl);
        }

    }

    status |= table_table_end(&tbl);

    return status;
}
