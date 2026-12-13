/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2025 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <stdlib.h>

typedef struct strpool_s strpool_t;

typedef struct {
    size_t count;
    char str[];
} strpool_ref_t;

strpool_t *strpool_alloc(size_t size);

void strpool_free(strpool_t *strpool);

strpool_ref_t *strpool_ref(strpool_t *strpool, const char *str);

void strpool_unref(strpool_t *strpool, strpool_ref_t *ref);

static inline char *strpool_uncast(strpool_ref_t *ref)
{
    return ref->str;
}

static inline strpool_ref_t *strpool_cast(char *str)
{
    return (strpool_ref_t *)(str - sizeof(size_t));
}

