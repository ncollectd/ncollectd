// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "log.h"
#include "libutils/common.h"
#include "libutils/config.h"
#include "libutils/time.h"
#include "libmdb/mdb_config.h"

/* A duration that is not zero, in milliseconds: 0 is the default of the
 * option, and it is not written in the file. */
static int mdb_config_duration(const config_item_t *ci, uint64_t *ret_value)
{
    cdtime_t value = 0;

    int status = cf_util_get_cdtime(ci, &value);
    if (status != 0)
        return -1;

    uint64_t ms = CDTIME_T_TO_MS(value);
    if (ms == 0) {
        ERROR("The '%s' option in %s:%d must be a duration of one millisecond or more.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    *ret_value = ms;

    return 0;
}

/* A size that is not zero, in bytes: 0 is the default of the option. */
static int mdb_config_size(const config_item_t *ci, uint64_t *ret_value)
{
    uint64_t value = 0;

    int status = cf_util_get_size(ci, &value);
    if (status != 0)
        return -1;

    if (value == 0) {
        ERROR("The '%s' option in %s:%d must be a size of one byte or more.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    *ret_value = value;

    return 0;
}

static int mdb_config_storage_type(const config_item_t *ci, mdb_storage_t *ret_value)
{
    char *name = NULL;

    int status = cf_util_get_string(ci, &name);
    if (status != 0)
        return -1;

    status = mdb_storage_parse(name, ret_value);
    if (status != 0) {
        ERROR("The '%s' option in %s:%d must be '%s' or '%s', not '%s'.", ci->key,
              cf_get_file(ci), cf_get_lineno(ci), mdb_storage_name(MDB_STORAGE_MEMORY),
              mdb_storage_name(MDB_STORAGE_DISK), name);
        status = -1;
    }

    free(name);

    return status;
}

static int mdb_config_path(const config_item_t *ci, char **ret_value)
{
    char *path = NULL;

    int status = cf_util_get_string(ci, &path);
    if (status != 0)
        return -1;

    if (path[0] == '\0') {
        ERROR("The '%s' option in %s:%d must be the path of a directory.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        free(path);
        return -1;
    }

    free(*ret_value);
    *ret_value = path;

    return 0;
}

static int mdb_config_index(const config_item_t *ci, mdb_index_type_t *ret_value)
{
    char *name = NULL;

    int status = cf_util_get_string(ci, &name);
    if (status != 0)
        return -1;

    status = mdb_index_type_parse(name, ret_value);
    if (status != 0) {
        ERROR("The '%s' option in %s:%d must be '%s' or '%s', not '%s'.", ci->key,
              cf_get_file(ci), cf_get_lineno(ci), mdb_index_type_name(MDB_INDEX_METRIC),
              mdb_index_type_name(MDB_INDEX_GLOBAL), name);
        status = -1;
    }

    free(name);

    return status;
}

int mdb_config_block(const config_item_t *ci, mdb_config_t *config)
{
    if ((ci == NULL) || (config == NULL))
        return -1;

    for (int i = 0; i < ci->children_num; i++) {
        const config_item_t *child = ci->children + i;
        int status = 0;

        if (strcasecmp("storage", child->key) == 0) {
            status = mdb_config_storage_type(child, &config->storage);
        } else if (strcasecmp("path", child->key) == 0) {
            status = mdb_config_path(child, &config->path);
        } else if (strcasecmp("memory-duration", child->key) == 0) {
            status = mdb_config_duration(child, &config->memory_duration);
        } else if (strcasecmp("memory-points", child->key) == 0) {
            unsigned int points = 0;
            status = cf_util_get_unsigned_int(child, &points);
            if ((status == 0) && (points == 0)) {
                ERROR("The '%s' option in %s:%d must be 1 or more.",
                      child->key, cf_get_file(child), cf_get_lineno(child));
                status = -1;
            }
            if (status == 0)
                config->memory_points = points;
        } else if (strcasecmp("wal-sync", child->key) == 0) {
            status = mdb_config_duration(child, &config->wal_sync);
        } else if (strcasecmp("wal-size", child->key) == 0) {
            status = mdb_config_size(child, &config->wal_size);
        } else if (strcasecmp("flush-interval", child->key) == 0) {
            status = mdb_config_duration(child, &config->flush_interval);
        } else if (strcasecmp("query-max-read", child->key) == 0) {
            status = mdb_config_size(child, &config->query_read);
        } else if (strcasecmp("retention-time", child->key) == 0) {
            status = mdb_config_duration(child, &config->retention_time);
        } else if (strcasecmp("retention-size", child->key) == 0) {
            status = mdb_config_size(child, &config->retention_size);
        } else if (strcasecmp("min-free-space", child->key) == 0) {
            status = mdb_config_size(child, &config->min_free_space);
        } else if (strcasecmp("future-tolerance", child->key) == 0) {
            status = mdb_config_duration(child, &config->future_tolerance);
        } else if (strcasecmp("merge-io-limit", child->key) == 0) {
            status = mdb_config_size(child, &config->merge_io_limit);
        } else if ((strcasecmp("max-series", child->key) == 0) ||
                   (strcasecmp("max-label-length", child->key) == 0)) {
            unsigned int limit = 0;
            status = cf_util_get_unsigned_int(child, &limit);
            if ((status == 0) && (limit == 0)) {
                ERROR("The '%s' option in %s:%d must be 1 or more.",
                      child->key, cf_get_file(child), cf_get_lineno(child));
                status = -1;
            }
            if ((status == 0) && (strcasecmp("max-series", child->key) == 0))
                config->max_series = limit;
            else if (status == 0)
                config->max_label_length = limit;
        } else if (strcasecmp("lookback", child->key) == 0) {
            status = mdb_config_duration(child, &config->lookback);
        } else if (strcasecmp("query-timeout", child->key) == 0) {
            status = mdb_config_duration(child, &config->query_timeout);
        } else if (strcasecmp("index", child->key) == 0) {
            status = mdb_config_index(child, &config->index);
        } else {
            ERROR("Unknown option '%s' in the '%s' block in %s:%d.",
                  child->key, ci->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            return -1;
    }

    if ((config->storage == MDB_STORAGE_DISK) && (config->path == NULL)) {
        ERROR("The '%s' block in %s:%d has 'storage disk' without the 'path' of its "
              "directory.", ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    return 0;
}

void mdb_config_reset(mdb_config_t *config)
{
    if (config == NULL)
        return;

    free(config->path);
    *config = (mdb_config_t){0};
}
