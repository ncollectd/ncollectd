/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libutils/htable.h"
#include "libmetric/metric.h"
#include "libmdb/strpool.h"
#include "libmdb/fam_list.h"

typedef struct {
    mdb_strpool_ref_t *name;
    mdb_strpool_ref_t *help;
    mdb_strpool_ref_t *unit;
    metric_type_t type;
    uint32_t metric_name_len;
} mdb_family_entry_t;

typedef struct {
    mdb_strpool_t *strpool;
    htable_t family_table; /* mdb_family_entry_t */
} mdb_family_t;

int mdb_family_init(mdb_family_t *mdbfam, mdb_strpool_t *strpool);

void mdb_family_destroy(mdb_family_t *mdbfam);

int mdb_family_getsert(mdb_family_t *mdbfam, metric_family_t *mfam);

/* The family with this name, NULL if there is none. */
mdb_family_entry_t *mdb_family_find(mdb_family_t *mdbfam, const char *name);

/* Set the type, the unit and the help of a family, that is added if it is
 * new: unit and help can be NULL or empty. Returns 0, or -1 if there is no
 * memory. */
int mdb_family_set(mdb_family_t *mdbfam, const char *name, metric_type_t type, const char *unit,
                   const char *help);

mdb_family_metric_list_t *mdb_family_get_list(mdb_family_t *mdbfam);
