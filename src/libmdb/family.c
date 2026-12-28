// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/fam_list.h"
#include "libmdb/family.h"

#define METRIC_FAMILY_TABLE_SIZE 256

static void family_free(void *arg, void *data)
{
    mdb_family_entry_t *fam = arg;
    if (fam == NULL)
        return;

    mdb_family_t *mdbfam = data;
    if (mdbfam == NULL)
        return;

    mdb_strpool_unref(mdbfam->strpool, fam->name);
    mdb_strpool_unref(mdbfam->strpool, fam->help);
    mdb_strpool_unref(mdbfam->strpool, fam->unit);

    free(fam);
}

int mdb_family_init(mdb_family_t *mdbfam, mdb_strpool_t *strpool)
{
    mdbfam->strpool = strpool;
    htable_init(&mdbfam->family_table, METRIC_FAMILY_TABLE_SIZE);
    return 0;
}

void mdb_family_destroy(mdb_family_t *mdbfam)
{
     htable_destroy(&mdbfam->family_table, family_free, mdbfam);
}

static int family_find_cmp(const void *a, const void *b)
{
    const char *str = (const char *)a;
    const mdb_family_entry_t *fam = (const mdb_family_entry_t *)b;
    return strcmp(str, fam->name->str);
}

static int family_insert_cmp(const void *a, const void *b)
{
    const mdb_family_entry_t *fama = (const mdb_family_entry_t *)a;
    const mdb_family_entry_t *famb = (const mdb_family_entry_t *)b;
    return strcmp(fama->name->str, famb->name->str);
}

mdb_family_entry_t *mdb_family_find(mdb_family_t *mdbfam, const char *name)
{
    if ((mdbfam == NULL) || (name == NULL))
        return NULL;

    return htable_find(&mdbfam->family_table, htable_hash(name, HTABLE_HASH_INIT), name,
                       family_find_cmp);
}

int mdb_family_set(mdb_family_t *mdbfam, const char *name, metric_type_t type, const char *unit,
                   const char *help)
{
    if ((mdbfam == NULL) || (name == NULL))
        return -1;

    /* a string that is empty is not a string */
    mdb_strpool_ref_t *new_unit = NULL;
    mdb_strpool_ref_t *new_help = NULL;
    if ((unit != NULL) && (unit[0] != '\0')) {
        new_unit = mdb_strpool_ref(mdbfam->strpool, unit);
        if (new_unit == NULL)
            return -1;
    }
    if ((help != NULL) && (help[0] != '\0')) {
        new_help = mdb_strpool_ref(mdbfam->strpool, help);
        if (new_help == NULL) {
            mdb_strpool_unref(mdbfam->strpool, new_unit);
            return -1;
        }
    }

    mdb_family_entry_t *fam = mdb_family_find(mdbfam, name);
    if (fam == NULL) {
        fam = calloc(1, sizeof(*fam));
        if (fam != NULL)
            fam->name = mdb_strpool_ref(mdbfam->strpool, name);
        if ((fam == NULL) || (fam->name == NULL) ||
            (htable_add(&mdbfam->family_table, htable_hash(name, HTABLE_HASH_INIT), fam,
                        family_insert_cmp) != 0)) {
            if (fam != NULL)
                mdb_strpool_unref(mdbfam->strpool, fam->name);
            free(fam);
            mdb_strpool_unref(mdbfam->strpool, new_unit);
            mdb_strpool_unref(mdbfam->strpool, new_help);
            return -1;
        }
    }

    mdb_strpool_unref(mdbfam->strpool, fam->unit);
    mdb_strpool_unref(mdbfam->strpool, fam->help);
    fam->unit = new_unit;
    fam->help = new_help;
    fam->type = type;

    return 0;
}

int mdb_family_getsert(mdb_family_t *mdbfam, metric_family_t *mfam)
{
    htable_hash_t hash = htable_hash(mfam->name, HTABLE_HASH_INIT);
    mdb_family_entry_t *fam = htable_find(&mdbfam->family_table, hash, mfam->name, family_find_cmp);

    if (fam == NULL) {
        fam = calloc(1, sizeof(*fam));
        if (fam == NULL) {
//            ERROR("calloc failed");
            return -1;
        }
        /* coverity[REVERSE_INULL] */
        if (mfam->name != NULL) {
            fam->name = mdb_strpool_ref(mdbfam->strpool, mfam->name);
            if (fam->name == NULL) {
//                ERROR("strdup failed");
                free(fam);
                return -1;
            }
        }
        if (mfam->help != NULL) {
            fam->help = mdb_strpool_ref(mdbfam->strpool, mfam->help);
            if (fam->help == NULL) {
//                ERROR("strdup failed");
                mdb_strpool_unref(mdbfam->strpool, fam->name);
                free(fam);
                return -1;
            }
        }
        if (mfam->unit != NULL) {
            fam->unit = mdb_strpool_ref(mdbfam->strpool, mfam->unit);
            if (fam->unit == NULL) {
//                ERROR("strdup failed");
                mdb_strpool_unref(mdbfam->strpool, fam->name);
                mdb_strpool_unref(mdbfam->strpool, fam->help);
                free(fam);
                return -1;
            }
        }
        fam->type = mfam->type;

        int status = htable_add(&mdbfam->family_table, hash, fam, family_insert_cmp);
        if (status != 0) {
            // ERROR FIXME
            return -1;
        }
    }

    return 0;
}

mdb_family_metric_list_t *mdb_family_get_list(mdb_family_t *mdbfam)
{
    mdb_family_metric_list_t *faml = calloc(1, sizeof(*faml));
    if (faml == NULL)
        return NULL;

    faml->num = mdbfam->family_table.used;
    faml->ptr = NULL;

    if (faml->num == 0)
        return faml;

    mdb_family_metric_t *fams = calloc(faml->num, sizeof(*fams));
    if (fams == NULL) {
        free(faml);
        return NULL;
    }

    faml->ptr = fams;

    for (size_t i=0, n=0;  i < mdbfam->family_table.size; i++) {
        if (mdbfam->family_table.tbl[i].data != NULL) {
            mdb_family_entry_t *f  = mdbfam->family_table.tbl[i].data;

            fams[n].name = f->name != NULL ? strdup(f->name->str) : NULL;
            fams[n].help = f->help != NULL ? strdup(f->help->str) : NULL;
            fams[n].unit = f->unit != NULL ? strdup(f->unit->str) : NULL;
            fams[n].type = f->type;

            n++;

            if (n == faml->num)
                break;
        }
    }

    return faml;
}
