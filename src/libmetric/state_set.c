// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/common.h"
#include "libutils/pack.h"
#include "libmetric/state_set.h"

static int state_compare(void const *a, void const *b)
{
    return strcmp(((state_t const *)a)->name, ((state_t const *)b)->name);
}

state_t *state_set_read(state_set_t set, const char *name)
{
    if (name == NULL) {
        errno = EINVAL;
        return NULL;
    }

    /* there is no list yet */
    if (set.num == 0) {
        errno = ENOENT;
        return NULL;
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdiscarded-qualifiers"
    state_t state = (state_t) {.name = name };
#pragma GCC diagnostic pop

    state_t *ret = bsearch(&state, set.ptr, set.num, sizeof(*set.ptr), state_compare);
    if (ret == NULL) {
        errno = ENOENT;
        return NULL;
    }

    return ret;
}

int state_set_create(state_set_t *set, char const *name, bool enabled)
{
    if ((set == NULL) || (name == NULL))
        return EINVAL;

    /* The states are sorted by name: the place of the new one */
    size_t lower = 0;
    size_t upper = set->num;
    while (lower < upper) {
        size_t idx = lower + (upper - lower) / 2;
        int cmp = strcmp(name, set->ptr[idx].name);
        if (cmp == 0)
            return EEXIST;
        if (cmp < 0)
            upper = idx;
        else
            lower = idx + 1;
    }

    errno = 0;

    state_t *tmp = realloc(set->ptr, sizeof(*set->ptr) * (set->num + 1));
    if (tmp == NULL)
        return errno;

    set->ptr = tmp;

    char *alloc_name = strdup(name);
    if (alloc_name == NULL)
        return ENOMEM;

    if (lower < set->num)
        memmove(set->ptr + lower + 1, set->ptr + lower, sizeof(*set->ptr) * (set->num - lower));

    set->ptr[lower].name = alloc_name;
    set->ptr[lower].enabled = enabled;
    set->num++;

    return 0;
}

int state_set_add(state_set_t *set, char const *name, bool enabled)
{
    if ((set == NULL) || (name == NULL))
        return EINVAL;

    state_t *state = state_set_read(*set, name);
    if ((state == NULL) && (errno != ENOENT))
        return errno;
    errno = 0;

    if (state == NULL)
        return state_set_create(set, name, enabled);

    state->enabled = enabled;
    return 0;
}

void state_set_reset(state_set_t *set)
{
    if (set == NULL)
        return;

    for (size_t i = 0; i < set->num; i++) {
        free(set->ptr[i].name);
    }
    sfree(&set->ptr);
    set->num = 0;
}

int state_set_clone(state_set_t *dest, state_set_t src)
{
    if (src.num == 0)
        return 0;

    state_set_t ret = {
        .ptr = calloc(src.num, sizeof(*ret.ptr)),
        .num = src.num,
    };

    if (ret.ptr == NULL)
        return ENOMEM;

    for (size_t i = 0; i < src.num; i++) {
        ret.ptr[i].name = strdup(src.ptr[i].name);
        ret.ptr[i].enabled = src.ptr[i].enabled;
        if (ret.ptr[i].name == NULL) {
            state_set_reset(&ret);
            return ENOMEM;
        }
    }

    *dest = ret;
    return 0;
}


enum {
    STATE_NAME_ID   = 0x10,
    STATE_ENABLE_ID = 0x20
};

int state_set_pack(buf_t *buf, uint8_t id, state_set_t *set)
{
    if (set->num == 0)
        return 0;

    int status = pack_size(buf, id, set->num);

    for (size_t i = 0; i < set->num; i++) {
        state_t *state = &set->ptr[i];

        size_t begin = 0;
        status |= pack_block_begin(buf, &begin);
        status |= pack_string(buf, STATE_NAME_ID, state->name);
        status |= pack_uint8(buf, STATE_ENABLE_ID, state->enabled ? 1 : 0);
        status |= pack_block_end(buf, begin);
    }

    return status;
}

int state_set_unpack(rbuf_t *rbuf, uint8_t id, state_set_t *set)
{
    size_t len = 0;
    int status = unpack_size(rbuf, id, &len);
    if (status != 0)
        return status;

    for (size_t i = 0; i < len; i++) {
        rbuf_t srbuf = {0};
        status = unpack_block(rbuf, &srbuf);
        if (status != 0)
            return -1;

        char *name = NULL;
        status = unpack_id_refstring(&srbuf, STATE_NAME_ID, &name);
        if (status != 0)
            return -1;

        uint8_t enable = 0;
        status = unpack_id_uint8(&srbuf, STATE_ENABLE_ID, &enable);
        if (status != 0)
            return -1;

        status = state_set_add(set, name, enable ? true : false);
        if (status != 0)
            return -1;

        unpack_avance_block(rbuf, &srbuf);
    }

    return status;
}
