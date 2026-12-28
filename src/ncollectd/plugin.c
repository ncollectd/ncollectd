// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (C) 2005-2014 Florian octo Forster
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Florian octo Forster <octo at collectd.org>
// SPDX-FileContributor: Sebastian Harl <sh at tokkee.org>
// SPDX-FileContributor: Manoj Srivastava <srivasta at google.com>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* _GNU_SOURCE is needed in Linux to use pthread_setname_np */
#define _GNU_SOURCE

#include "ncollectd.h"
#include "globals.h"
#include "configfile.h"
#include "plugin_internal.h"
#include "plugin_match.h"
#include "notify_rules.h"
#include "libutils/avltree.h"
#include "libutils/common.h"
#include "libutils/heap.h"
#include "libutils/complain.h"
#include "libutils/llist.h"
#include "libutils/random.h"
#include "libutils/time.h"
#include "libmdb/mdb.h"

#include <time.h>
#include <syslog.h>

#ifdef HAVE_PTHREAD_NP_H
#include <pthread_np.h> /* for pthread_set_name_np(3) */
#endif

#ifdef HAVE_CAPABILITY
#include <sys/capability.h>
#endif

#include <dlfcn.h>

static c_avl_tree_t *plugins_loaded;

static llist_t *list_init;
static llist_t *list_shutdown;
static llist_t *list_log;

static char *plugindir;

static pthread_key_t plugin_ctx_key;
static bool plugin_ctx_key_initialized;

static bool log_syslog_fallback;

mdb_t *mdb = NULL;

static metric_family_t internal_fams[FAM_NCOLLECTD_MAX] = {
    [FAM_NCOLLECTD_UPTIME] = {
        .name = "ncollectd_uptime_seconds",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_METRICS_DISPATCHED] = {
        .name = "ncollectd_metrics_dispatched",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_WRITE_QUEUE_LENGTH] = {
        .name = "ncollectd_write_queue_length",
        .type = METRIC_TYPE_GAUGE,
    },
    [FAM_NCOLLECTD_WRITE_QUEUE_DROPPED] = {
        .name = "ncollectd_write_queue_dropped",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_PLUGIN_WRITE_TIME_SECONDS] = {
        .name = "ncollectd_plugin_write_time_seconds",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_PLUGIN_WRITE_CALLS] = {
        .name = "ncollectd_plugin_write_calls",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_PLUGIN_WRITE_FAILURES] = {
        .name = "ncollectd_plugin_write_failures",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_PLUGIN_WRITE_CPU_USER] = {
        .name = "ncollectd_plugin_write_cpu_user_seconds",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_PLUGIN_WRITE_CPU_SYSTEM] = {
        .name = "ncollectd_plugin_write_cpu_system_seconds",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_NOTIFICATIONS_DISPATCHED] = {
        .name = "ncollectd_notifications_dispatched",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_NOTIFY_QUEUE_LENGTH] = {
        .name = "ncollectd_notify_queue_length",
        .type = METRIC_TYPE_GAUGE,
    },
    [FAM_NCOLLECTD_NOTIFY_QUEUE_DROPPED] = {
        .name = "ncollectd_notify_queue_dropped",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_PLUGIN_NOTIFY_TIME_SECONDS] = {
        .name = "ncollectd_plugin_notify_time_seconds",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_PLUGIN_NOTIFY_CALLS] = {
        .name = "ncollectd_plugin_notify_calls",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_PLUGIN_NOTIFY_FAILURES] = {
        .name = "ncollectd_plugin_notify_failures",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_PLUGIN_NOTIFY_CPU_USER] = {
        .name = "ncollectd_plugin_notify_cpu_user_seconds",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_PLUGIN_NOTIFY_CPU_SYSTEM] = {
        .name = "ncollectd_plugin_notify_cpu_system_seconds",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_PLUGIN_READ_TIME_SECONDS] = {
        .name = "ncollectd_plugin_read_time_seconds",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_PLUGIN_READ_CALLS] = {
        .name = "ncollectd_plugin_read_calls",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_PLUGIN_READ_FAILURES] = {
        .name = "ncollectd_plugin_read_failures",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_PLUGIN_READ_CPU_USER] = {
        .name = "ncollectd_plugin_read_cpu_user_seconds",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_PLUGIN_READ_CPU_SYSTEM] = {
        .name = "ncollectd_plugin_read_cpu_system_seconds",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_CACHE_SIZE] = {
        .name = "ncollectd_cache_size",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of series of the local database.",
    },
    [FAM_NCOLLECTD_DATABASE_POINTS_INSERTED] = {
        .name = "ncollectd_database_points_inserted",
        .type = METRIC_TYPE_COUNTER,
        .help = "Points that the local database has stored.",
    },
    [FAM_NCOLLECTD_DATABASE_POINTS_REJECTED] = {
        .name = "ncollectd_database_points_rejected",
        .type = METRIC_TYPE_COUNTER,
        .help = "Points that the local database has not stored, by their reason.",
    },
    [FAM_NCOLLECTD_DATABASE_DATA_FILES] = {
        .name = "ncollectd_database_data_files",
        .type = METRIC_TYPE_GAUGE,
        .help = "Data files of the local database in disk.",
    },
    [FAM_NCOLLECTD_DATABASE_DATA_BYTES] = {
        .name = "ncollectd_database_data_bytes",
        .type = METRIC_TYPE_GAUGE,
        .help = "Size of the data files of the local database in disk.",
    },
    [FAM_NCOLLECTD_DATABASE_WAL_BYTES] = {
        .name = "ncollectd_database_wal_bytes",
        .type = METRIC_TYPE_GAUGE,
        .help = "Size of the segment of the journal of the local database that is written.",
    },
    [FAM_NCOLLECTD_DATABASE_WAL_SYNCS] = {
        .name = "ncollectd_database_wal_syncs",
        .type = METRIC_TYPE_COUNTER,
        .help = "Synchronizations of the journal of the local database.",
    },
    [FAM_NCOLLECTD_DATABASE_WAL_FAILURES] = {
        .name = "ncollectd_database_wal_failures",
        .type = METRIC_TYPE_COUNTER,
        .help = "Writes and synchronizations of the journal of the local database that failed.",
    },
    [FAM_NCOLLECTD_DATABASE_FLUSHES] = {
        .name = "ncollectd_database_flushes",
        .type = METRIC_TYPE_COUNTER,
        .help = "Flushes of the points in memory of the local database to data files.",
    },
    [FAM_NCOLLECTD_DATABASE_FLUSH_FAILURES] = {
        .name = "ncollectd_database_flush_failures",
        .type = METRIC_TYPE_COUNTER,
        .help = "Flushes of the local database that failed.",
    },
    [FAM_NCOLLECTD_DATABASE_FLUSH_TIME_SECONDS] = {
        .name = "ncollectd_database_flush_time_seconds",
        .type = METRIC_TYPE_COUNTER,
        .help = "Time spent in the flushes of the local database.",
    },
    [FAM_NCOLLECTD_DATABASE_FLUSH_POINTS] = {
        .name = "ncollectd_database_flush_points",
        .type = METRIC_TYPE_COUNTER,
        .help = "Points written to data files by the flushes of the local database.",
    },
    [FAM_NCOLLECTD_DATABASE_FLUSH_BYTES] = {
        .name = "ncollectd_database_flush_bytes",
        .type = METRIC_TYPE_COUNTER,
        .help = "Size of the data files written by the flushes of the local database.",
    },
    [FAM_NCOLLECTD_DATABASE_QUERY_READ_BYTES] = {
        .name = "ncollectd_database_query_read_bytes",
        .type = METRIC_TYPE_COUNTER,
        .help = "Bytes of the data files of the local database read by the queries.",
    },
    [FAM_NCOLLECTD_DATABASE_QUERY_DAMAGED_STRIPS] = {
        .name = "ncollectd_database_query_damaged_strips",
        .type = METRIC_TYPE_COUNTER,
        .help = "Parts of the data files of the local database that a query could not "
                "read because they are damaged.",
    },
    [FAM_NCOLLECTD_DATABASE_SERIES_REMOVED] = {
        .name = "ncollectd_database_series_removed",
        .type = METRIC_TYPE_COUNTER,
        .help = "Series that the local database has removed: the ones that were deleted "
                "and the ones whose points the retention deleted.",
    },
    [FAM_NCOLLECTD_DATABASE_SERIES_REJECTED] = {
        .name = "ncollectd_database_series_rejected",
        .type = METRIC_TYPE_COUNTER,
        .help = "Series that the local database has not added: they were over its limits.",
    },
    [FAM_NCOLLECTD_DATABASE_MERGES] = {
        .name = "ncollectd_database_merges",
        .type = METRIC_TYPE_COUNTER,
        .help = "Merges of the data files of the local database.",
    },
    [FAM_NCOLLECTD_DATABASE_MERGE_FAILURES] = {
        .name = "ncollectd_database_merge_failures",
        .type = METRIC_TYPE_COUNTER,
        .help = "Merges of the data files of the local database that failed.",
    },
    [FAM_NCOLLECTD_DATABASE_MERGE_TIME_SECONDS] = {
        .name = "ncollectd_database_merge_time_seconds",
        .type = METRIC_TYPE_COUNTER,
        .help = "Time spent in the merges of the data files of the local database.",
    },
    [FAM_NCOLLECTD_DATABASE_MERGE_READ_BYTES] = {
        .name = "ncollectd_database_merge_read_bytes",
        .type = METRIC_TYPE_COUNTER,
        .help = "Bytes of the data files of the local database read by its merges.",
    },
    [FAM_NCOLLECTD_DATABASE_MERGE_WRITTEN_BYTES] = {
        .name = "ncollectd_database_merge_written_bytes",
        .type = METRIC_TYPE_COUNTER,
        .help = "Size of the data files written by the merges of the local database.",
    },
    [FAM_NCOLLECTD_DATABASE_DAMAGED_FILES] = {
        .name = "ncollectd_database_damaged_files",
        .type = METRIC_TYPE_COUNTER,
        .help = "Data files of the local database that were damaged and were set aside.",
    },
    [FAM_NCOLLECTD_DATABASE_PARTITIONS_DELETED] = {
        .name = "ncollectd_database_partitions_deleted",
        .type = METRIC_TYPE_COUNTER,
        .help = "Days of data that the retention of the local database has deleted.",
    },
    [FAM_NCOLLECTD_DATABASE_OLDEST_DATA_TIMESTAMP_SECONDS] = {
        .name = "ncollectd_database_oldest_data_timestamp_seconds",
        .type = METRIC_TYPE_GAUGE,
        .help = "Start of the oldest day that the local database has in disk: the time "
                "that it covers is from it to now.",
    },
    [FAM_NCOLLECTD_NOTIFICATION_RULE_STATE] = {
        .name = "ncollectd_notification_rule_state",
        .type = METRIC_TYPE_GAUGE,
    },
    [FAM_NCOLLECTD_NOTIFICATION_RULE_EVALUATIONS] = {
        .name = "ncollectd_notification_rule_evaluations",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_NOTIFICATION_RULE_EVALUATION_FAILURES] = {
        .name = "ncollectd_notification_rule_evaluation_failures",
        .type = METRIC_TYPE_COUNTER,
    },
    [FAM_NCOLLECTD_NOTIFICATION_RULE_EVALUATION_TIME_SECONDS] = {
        .name = "ncollectd_notification_rule_evaluation_time_seconds",
        .type = METRIC_TYPE_COUNTER,
    },
};

static const char *plugin_get_dir(void)
{
    if (plugindir == NULL)
        return PLUGINDIR;
    else
        return plugindir;
}

/* What the local database has and has done. */
static void plugin_database_stats(metric_family_t *fams)
{
    static const char *const reasons[MDB_INSERT_RESULTS] = {
        [MDB_INSERT_FUTURE] = "future",
        [MDB_INSERT_EXPIRED] = "expired",
        [MDB_INSERT_LATE] = "late",
        [MDB_INSERT_UNKNOWN_ID] = "unknown_id",
        [MDB_INSERT_ERROR] = "error",
        [MDB_INSERT_RETRY] = "retry",
    };
    mdb_stats_t stats;

    if ((mdb == NULL) || (mdb_stats(mdb, &stats) != 0))
        return;

    metric_family_append(&fams[FAM_NCOLLECTD_CACHE_SIZE],
                         VALUE_GAUGE((double)stats.series), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_POINTS_INSERTED],
                         VALUE_COUNTER(stats.points_inserted), NULL, NULL);
    for (int i = 0; i < MDB_INSERT_RESULTS; i++) {
        if (reasons[i] != NULL)
            metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_POINTS_REJECTED],
                                 VALUE_COUNTER(stats.points_rejected[i]), NULL,
                                 &LABEL_PAIR_CONST("reason", reasons[i]),
                                 NULL);
    }

    /* the ones of the storage in disk */
    if (mdb_config_storage(global_option_get_database()) != MDB_STORAGE_DISK)
        return;

    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_DATA_FILES],
                         VALUE_GAUGE((double)stats.data_files), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_DATA_BYTES],
                         VALUE_GAUGE((double)stats.data_bytes), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_WAL_BYTES],
                         VALUE_GAUGE((double)stats.wal_bytes), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_WAL_SYNCS],
                         VALUE_COUNTER(stats.wal_syncs), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_WAL_FAILURES],
                         VALUE_COUNTER(stats.wal_failures), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_FLUSHES],
                         VALUE_COUNTER(stats.flushes), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_FLUSH_FAILURES],
                         VALUE_COUNTER(stats.flush_failures), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_FLUSH_TIME_SECONDS],
                         VALUE_COUNTER_FLOAT64((double)stats.flush_time / 1000.0), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_FLUSH_POINTS],
                         VALUE_COUNTER(stats.flush_points), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_FLUSH_BYTES],
                         VALUE_COUNTER(stats.flush_bytes), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_QUERY_READ_BYTES],
                         VALUE_COUNTER(stats.query_bytes), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_QUERY_DAMAGED_STRIPS],
                         VALUE_COUNTER(stats.query_damaged), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_SERIES_REMOVED],
                         VALUE_COUNTER(stats.series_removed), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_SERIES_REJECTED],
                         VALUE_COUNTER(stats.series_rejected), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_MERGES],
                         VALUE_COUNTER(stats.merges), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_MERGE_FAILURES],
                         VALUE_COUNTER(stats.merge_failures), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_MERGE_TIME_SECONDS],
                         VALUE_COUNTER_FLOAT64((double)stats.merge_time / 1000.0), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_MERGE_READ_BYTES],
                         VALUE_COUNTER(stats.merge_bytes_read), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_MERGE_WRITTEN_BYTES],
                         VALUE_COUNTER(stats.merge_bytes_written), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_DAMAGED_FILES],
                         VALUE_COUNTER(stats.files_set_aside), NULL, NULL);
    metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_PARTITIONS_DELETED],
                         VALUE_COUNTER(stats.partitions_deleted), NULL, NULL);
    /* without data files there is no day */
    if (stats.data_oldest > 0)
        metric_family_append(&fams[FAM_NCOLLECTD_DATABASE_OLDEST_DATA_TIMESTAMP_SECONDS],
                             VALUE_GAUGE((double)stats.data_oldest / 1000.0), NULL, NULL);
}

static int plugin_update_internal_statistics(__attribute__((unused)) user_data_t *user_data)
{
    static time_t ncollectd_uptime = 0;

    if (ncollectd_uptime == 0)
        ncollectd_uptime = time(NULL);

    metric_family_append(&internal_fams[FAM_NCOLLECTD_UPTIME],
                         VALUE_COUNTER(time(NULL) - ncollectd_uptime), NULL, NULL);

    plugin_write_stats(internal_fams);
    plugin_notify_stats(internal_fams);
    plugin_read_stats(internal_fams);
    notify_rules_stats(internal_fams);

    plugin_database_stats(internal_fams);

    plugin_dispatch_metric_family_array(internal_fams, FAM_NCOLLECTD_MAX, 0);

    return 0;
}

void free_userdata(const user_data_t *ud)
{
    if (ud == NULL)
        return;

    if ((ud->data != NULL) && (ud->free_func != NULL)) {
        ud->free_func(ud->data);
    }
}

static void destroy_callback(callback_func_t *cf)
{
    if (cf == NULL)
        return;

    free_userdata(&cf->cf_udata);
    free(cf);
}

static void destroy_all_callbacks(llist_t **list)
{
    if (*list == NULL)
        return;

    llentry_t *le = llist_head(*list);
    while (le != NULL) {
        llentry_t *le_next;

        le_next = le->next;

        free(le->key);
        destroy_callback(le->value);
        le->value = NULL;

        le = le_next;
    }

    llist_destroy(*list);
    *list = NULL;
}

static int register_callback(llist_t **list, const char *name, callback_func_t *cf)
{
    if (*list == NULL) {
        *list = llist_create();
        if (*list == NULL) {
            ERROR("llist_create failed.");
            destroy_callback(cf);
            return -1;
        }
    }

    char *key = strdup(name);
    if (key == NULL) {
        ERROR("strdup failed.");
        destroy_callback(cf);
        return -1;
    }

    llentry_t *le = llist_search(*list, name);
    if (le == NULL) {
        le = llentry_create(key, cf);
        if (le == NULL) {
            ERROR("llentry_create failed.");
            free(key);
            destroy_callback(cf);
            return -1;
        }

        llist_append(*list, le);
    } else {
        callback_func_t *old_cf = le->value;
        le->value = cf;

        PLUGIN_WARNING("A callback named '%s' already exists - overwriting the old entry!", name);

        destroy_callback(old_cf);
        free(key);
    }

    return 0;
}

strlist_t *list_callbacks(llist_t **list)
{
    int n = llist_size(*list);

    strlist_t *sl = strlist_alloc(n);
    if (sl == NULL)
        return NULL;

    if (n == 0)
        return sl;

    for (llentry_t *le = llist_head(*list); le != NULL; le = le->next) {
        if (le->key!= NULL)
            strlist_append(sl, le->key);
    }

    return sl;
}

int create_register_callback(llist_t **list, const char *name, callback_func_t *icf)
{
    if (name == NULL || icf == NULL)
        return EINVAL;

    callback_func_t *cf = calloc(1, sizeof(*cf));
    if (cf == NULL) {
        free_userdata(&icf->cf_udata);
        ERROR("Calloc failed.");
        return ENOMEM;
    }

    memcpy(cf, icf, sizeof(*cf));

    cf->cf_ctx = plugin_get_ctx();
    cf->cf_ctx.read_time = 0;

    return register_callback(list, name, cf);
}

int plugin_unregister(llist_t *list, const char *name)
{
    if (list == NULL)
        return -1;

    llentry_t *e = llist_search(list, name);
    if (e == NULL)
        return -1;

    llist_remove(list, e);

    free(e->key);
    destroy_callback(e->value);

    llentry_destroy(e);

    return 0;
}

/* plugin_load_file loads the shared object "file" and calls its
 * "module_register" function. Returns zero on success, non-zero otherwise. */
static int plugin_load_file(char const *file, bool global, void **dlh)
{
    int flags = RTLD_NOW;
    if (global)
        flags |= RTLD_GLOBAL;

    *dlh = dlopen(file, flags);
    if (*dlh == NULL) {
        char errbuf[1024] = "";
        const char *dlerr = dlerror();

        snprintf(errbuf, sizeof(errbuf),
                         "dlopen(\"%s\") failed: %s. "
                         "The most common cause for this problem is missing dependencies. "
                         "Use ldd(1) to check the dependencies of the plugin / shared "
                         "object.", file, dlerr != NULL ? dlerr : "unknown error");

        /* This error is printed to STDERR unconditionally. If list_log is NULL,
         * plugin_log() will also print to STDERR. We avoid duplicate output by
         * checking that the list of log handlers, list_log, is not NULL. */
        fprintf(stderr, "ERROR: %s\n", errbuf);
        if (list_log != NULL) {
            ERROR("%s", errbuf);
        }

        return ENOENT;
    }
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
    void (*reg_handle)(void) = (void (*)(void))dlsym(*dlh, "module_register");
#pragma GCC diagnostic pop
    if (reg_handle == NULL) {
        const char *dlerr = dlerror();
        ERROR("Couldn't find symbol \"module_register\" in \"%s\": %s\n",
              file, dlerr != NULL ? dlerr : "unknown error");
        dlclose(*dlh);
        *dlh = NULL;
        return ENOENT;
    }

    (*reg_handle)();
    return 0;
}

void set_thread_name(pthread_t tid, char const *name)
{
#if defined(HAVE_PTHREAD_SETNAME_NP) || defined(HAVE_PTHREAD_SET_NAME_NP)

    /* glibc limits the length of the name and fails if the passed string
     * is too long, so we truncate it here. */
    char tname[THREAD_NAME_MAX];
    if (strlen(name) >= THREAD_NAME_MAX)
        WARNING("set_thread_name(\"%s\"): name too long", name);
    sstrncpy(tname, name, sizeof(tname));

#if defined(HAVE_PTHREAD_SETNAME_NP)
    #if defined(HAVE_PTHREAD_SETNAME_NP_THREE_ARGS)
        int status = pthread_setname_np(tid, tname, NULL);
    #else
        int status = pthread_setname_np(tid, tname);
    #endif
    if (status != 0)
        ERROR("set_thread_name(\"%s\"): %s", tname, STRERROR(status));
#else /* if defined(HAVE_PTHREAD_SET_NAME_NP) */
    pthread_set_name_np(tid, tname);
#endif
#else
    (void)tid;
    (void)name;
#endif
}

void set_thread_setaffinity(pthread_attr_t *attr, char const *name)
{
#ifdef HAVE_PTHREAD_ATTR_SETAFFINITY_NP
    int ncpu = global_option_get_cpumap(name);
    if (ncpu < 0)
      return;

    if (ncpu >= CPU_SETSIZE) {
        ERROR("cpu number '%d' is greater than CPU_SETSIZE(%d).", ncpu, CPU_SETSIZE);
        return;
    }

    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(ncpu, &cpuset);
    int status = pthread_attr_setaffinity_np(attr, sizeof(cpu_set_t), &cpuset);
    if (status != 0)
        ERROR("pthread_attr_setaffinity_np(\"%s\"): %s", name, STRERROR(status));
#else
    (void)attr;
    (void)name;
#endif
}

void plugin_set_dir(const char *dir)
{
    free(plugindir);

    if (dir == NULL) {
        plugindir = NULL;
        return;
    }

    plugindir = strdup(dir);
    if (plugindir == NULL)
        ERROR("strdup(\"%s\") failed", dir);
}

bool plugin_is_loaded(char const *name)
{
    if (plugins_loaded == NULL)
        plugins_loaded = c_avl_create((int (*)(const void *, const void *))strcasecmp);
    assert(plugins_loaded != NULL);

    int status = c_avl_get(plugins_loaded, name, /* ret_value = */ NULL);
    return status == 0;
}

static int plugin_mark_loaded(char const *name, void *dlh)
{
    char *name_copy = strdup(name);
    if (name_copy == NULL)
        return ENOMEM;

    int status = c_avl_insert(plugins_loaded, name_copy, dlh);
    if (status != 0)
        free(name_copy);

    return status;
}

static void plugin_free_loaded(void)
{
    if (plugins_loaded == NULL)
        return;

    void *name, *dlh;
    while (c_avl_pick(plugins_loaded, &name, &dlh) == 0) {
        free(name);
        if (dlh != NULL)
            dlclose(dlh);
    }

    c_avl_destroy(plugins_loaded);
    plugins_loaded = NULL;
}

#define BUFSIZE 512
#define SHLIB_SUFFIX ".so"

int plugin_load(char const *plugin_name, bool global)
{
    if (plugin_name == NULL)
        return EINVAL;

    /* Check if plugin is already loaded and don't do anything in this
     * case. */
    if (plugin_is_loaded(plugin_name))
        return 0;

    const char *dir = plugin_get_dir();
    int ret = 1;

    /*
     * XXX: Magic at work:
     *
     * Some of the language bindings, for example the Python and Perl
     * plugins, need to be able to export symbols to the scripts they run.
     * For this to happen, the "Globals" flag needs to be set.
     * Unfortunately, this technical detail is hard to explain to the
     * average user and she shouldn't have to worry about this, ideally.
     * So in order to save everyone's sanity use a different default for a
     * handful of special plugins. --octo
     */
    if ((strcasecmp("perl", plugin_name) == 0) ||
        (strcasecmp("lua", plugin_name) == 0) ||
        (strcasecmp("javascript", plugin_name) == 0) ||
        (strcasecmp("python", plugin_name) == 0))
        global = true;

    /* 'cpu' should not match 'cpufreq'. To solve this we add SHLIB_SUFFIX to the
     * type when matching the filename */
    char typename[BUFSIZE];
    int status = snprintf(typename, sizeof(typename), "%s" SHLIB_SUFFIX, plugin_name);
    if ((status < 0) || ((size_t)status >= sizeof(typename))) {
        WARNING("Filename too long: \"%s" SHLIB_SUFFIX "\"", plugin_name);
        return -1;
    }

    DIR *dh = opendir(dir);
    if (dh == NULL) {
        ERROR("opendir (%s) failed: %s", dir, STRERRNO);
        return -1;
    }

    char filename[BUFSIZE] = "";
    struct dirent *de;
    while ((de = readdir(dh)) != NULL) {
        if (strcasecmp(de->d_name, typename))
            continue;

        status = snprintf(filename, sizeof(filename), "%s/%s", dir, de->d_name);
        if ((status < 0) || ((size_t)status >= sizeof(filename))) {
            WARNING("Filename too long: \"%s/%s\"", dir, de->d_name);
            continue;
        }

        struct stat statbuf;
        if (lstat(filename, &statbuf) == -1) {
            WARNING("stat (\"%s\") failed: %s", filename, STRERRNO);
            continue;
        } else if (!S_ISREG(statbuf.st_mode)) {
            /* don't follow symlinks */
            WARNING("%s is not a regular file.", filename);
            continue;
        }

        void *dlh = NULL;
        status = plugin_load_file(filename, global, &dlh);
        if (status == 0) {
            /* The plugin has already registered its callbacks, so 'dlh' must
             * not be closed even if it cannot be recorded as loaded. */
            if (plugin_mark_loaded(plugin_name, dlh) != 0)
                ERROR("Cannot mark plugin \"%s\" as loaded.", plugin_name);
            ret = 0;
            INFO("plugin \"%s\" successfully loaded.", plugin_name);
            break;
        } else {
            ERROR("Load plugin \"%s\" failed with status %i.", plugin_name, status);
        }
    }

    closedir(dh);

    if (filename[0] == 0)
        ERROR("Could not find plugin \"%s\" in %s", plugin_name, dir);

    return ret;
}

/*
 * The 'register_*' functions follow
 */
int plugin_register_config(const char *type, int (*callback)(config_item_t *))
{
    return cf_register(type, callback);
}

int plugin_register_init(const char *name, plugin_init_cb callback)
{
    callback_func_t cf = { .cf_init = callback };
    return create_register_callback(&list_init, name, &cf);
}

int plugin_register_shutdown(const char *name, plugin_shutdown_cb callback)
{
    callback_func_t cf = { .cf_shutdown = callback };
    return create_register_callback(&list_shutdown, name, &cf);
}

int plugin_register_log(const char *group, const char *name,
                        plugin_log_cb callback, user_data_t const *ud)
{
    if (group == NULL) {
        ERROR("group name is NULL.");
        return EINVAL;
    }

    char *full_name = plugin_full_name(group, name);
    if (full_name == NULL)
        return -1;

    callback_func_t cf = {0};
    cf.cf_log = callback;
    if (ud == NULL) {
        cf.cf_udata = (user_data_t){ .data = NULL, .free_func = NULL };
    } else {
        cf.cf_udata = *ud;
    }

    int status = create_register_callback(&list_log, full_name, &cf);
    free(full_name);
    return status;
}

int plugin_unregister_config(const char *name)
{
    cf_unregister(name);
    return 0;
}

int plugin_unregister_init(const char *name)
{
    return plugin_unregister(list_init, name);
}

strlist_t *plugin_get_loggers(void)
{
    return list_callbacks(&list_log);
}

int plugin_unregister_shutdown(const char *name)
{
    return plugin_unregister(list_shutdown, name);
}

int plugin_unregister_log(const char *name)
{
    return plugin_unregister(list_log, name);
}

/* The value cache, with the options of the "database" block. */
static mdb_t *plugin_mdb_open(mdb_config_t *config)
{
    mdb_t *db = mdb_alloc();
    if (db == NULL) {
        ERROR("Failed to alloc mdb structures.");
        return NULL;
    }

    if (mdb_config(db, config) != 0) {
        ERROR("Failed to configure mdb.");
        mdb_free(db);
        return NULL;
    }

    if (mdb_init(db) != 0) {
        mdb_free(db);
        return NULL;
    }

    /* With the storage in disk: its series, its data files and its WAL.
     * With the storage in memory they do nothing. */
    if ((mdb_load_index(db) != 0) || (mdb_load_data(db) != 0) || (mdb_replay_journal(db) != 0)) {
        mdb_free(db);
        return NULL;
    }

    return db;
}

int plugin_init_all(void)
{
    int ret = 0;

    mdb_config_t *config = global_option_get_database();

    mdb = plugin_mdb_open(config);
    if ((mdb == NULL) && (mdb_config_storage(config) == MDB_STORAGE_DISK)) {
        /* The local database must not prevent the daemon from collecting
         * and sending the metrics: if it cannot be opened they are kept in
         * memory, and nothing of its directory is touched. */
        ERROR("The database in '%s' cannot be opened: the metrics are only kept in memory.",
              config->path != NULL ? config->path : "");

        mdb_config_t memory = *config;
        memory.storage = MDB_STORAGE_MEMORY;
        mdb = plugin_mdb_open(&memory);
    }

    if (mdb == NULL) {
        ERROR("Failed to init mdb structures.");
        return -1;
    }

    int status = plugin_init_notify();
    if (status != 0)
        return -1;

    status = plugin_init_write();
    if (status != 0)
        return -1;

    status = notify_rules_init();
    if (status != 0)
        return -1;

    if (IS_TRUE(global_option_get("collect-internal-stats")))
        plugin_register_complex_read("ncollectd", NULL, plugin_update_internal_statistics,
                                     NULL, NULL);

    /* Calling all init callbacks before checking if read callbacks
     * are available allows the init callbacks to register the read
     * callback. */
    llentry_t *le = llist_head(list_init);
    while (le != NULL) {
        callback_func_t *cf = le->value;
        llentry_t *next = le->next;
        char *key = strdup(le->key);
        plugin_ctx_t old_ctx = plugin_set_ctx(cf->cf_ctx);
        plugin_init_cb callback = cf->cf_init;
        status = (*callback)();
        plugin_set_ctx(old_ctx);

        if (status != 0) {
            ERROR("Initialization of plugin '%s' failed with status %i. "
                  "Plugin will be unloaded.", key != NULL ? key : "(null)", status);
            /* Plugins that register read callbacks from the init
             * callback should take care of appropriate error
             * handling themselves. */
            /* FIXME: Unload _all_ functions */
            if (key != NULL)
                plugin_unregister_read(key);
            ret = -1;
        }

        free(key);
        le = next;
    }

    status = plugin_init_read();
    if (status != 0)
        return -1;

    return ret;
}

int plugin_shutdown_all(void)
{
    destroy_all_callbacks(&list_init);

    cf_unregister_all();

    stop_read_threads();

    notify_rules_shutdown();

    /* ask all plugins to write out the state they kept. */
    /* blocks until all write threads have shut down. */
    plugin_shutdown_write();
    plugin_shutdown_notify();

    llentry_t *le = NULL;
    if (list_shutdown != NULL)
        le = llist_head(list_shutdown);

    int ret = 0; // Assume success.
    while (le != NULL) {
        callback_func_t *cf = le->value;
        plugin_ctx_t old_ctx = plugin_set_ctx(cf->cf_ctx);
        plugin_shutdown_cb callback = cf->cf_shutdown;

        /* Advance the pointer before calling the callback allows
         * shutdown functions to unregister themselves. If done the
         * other way around the memory 'le' points to will be freed
         * after callback returns. */
        le = le->next;

        if ((*callback)() != 0)
            ret = -1;

        plugin_set_ctx(old_ctx);
    }

    destroy_all_callbacks(&list_shutdown);
    destroy_all_callbacks(&list_log);

    plugin_free_loaded();
    plugin_free_register_match();

    if (mdb != NULL) {
        mdb_shutdown(mdb);
        mdb_free(mdb);
        mdb = NULL;
    }

    free(plugindir);

    global_options_free();

    return ret;
}

void plugin_log_syslog_fallback(bool enable)
{
    log_syslog_fallback = enable;
}

static int plugin_dispatch_log(const log_msg_t *msg)
{

    if (msg == NULL)
        return EINVAL;

    if (list_log == NULL) {
        /* stderr is redirected to /dev/null once daemonized. */
        if (log_syslog_fallback) {
            if (msg->plugin != NULL) {
                syslog(msg->severity, "plugin %s %s(%s:%d): %s",
                       msg->plugin, msg->func, msg->file, msg->line, msg->msg);
            } else {
                syslog(msg->severity, "%s(%s:%d): %s",
                       msg->func, msg->file, msg->line, msg->msg);
            }
        } else if (msg->plugin != NULL) {
            fprintf(stderr, "plugin %s %s(%s:%d): %s\n",
                            msg->plugin, msg->func, msg->file, msg->line, msg->msg);
        }  else {
            fprintf(stderr, "%s(%s:%d): %s\n",
                            msg->func, msg->file, msg->line, msg->msg);
        }

        return 0;
    }

    llentry_t *le = llist_head(list_log);
    while (le != NULL) {
        callback_func_t *cf = le->value;
        plugin_log_cb callback = cf->cf_log;

        /* do not switch plugin context; rather keep the context
         * (interval) information of the calling plugin */

        (*callback)(msg, &cf->cf_udata);

        le = le->next;
    }

    return 0;
}

static void plugin_vlog(int level, const char *file, int line, const char *func,
                        const char *format, va_list ap)
{
#ifndef NCOLLECTD_DEBUG
    if (level >= LOG_DEBUG)
        return;
#endif

    char const *name = plugin_get_ctx().name;
    if (name == NULL)
        name = "UNKNOWN";

    char msg[1024];
    vsnprintf(msg, sizeof(msg), format, ap);
    msg[sizeof(msg) - 1] = '\0';

    log_msg_t log = {
        .severity = level,
        .time = cdtime(),
        .plugin = name,
        .file = file,
        .line = line,
        .func = func,
        .msg = msg,
    };

    plugin_dispatch_log(&log);
}

void plugin_log(int level, const char *file, int line, const char *func, const char *format, ...)
{
    va_list ap;

    va_start(ap, format);
    plugin_vlog(level, file, line, func, format, ap);
    va_end(ap);
}

void plugin_complain_log (int level, complain_t *c, const char *file, int line, const char *func,
                          const char *format, ...)
{
    va_list ap;

    cdtime_t now = cdtime();
    if ((c->last + c->interval) > now)
        return;

    c->last = now;

    if (c->interval == 0)
        c->interval = plugin_get_interval();
    else
        c->interval *= 2;

    if (c->interval > TIME_T_TO_CDTIME_T(86400))
        c->interval = TIME_T_TO_CDTIME_T(86400);

    c->complained_once = true;

    va_start(ap, format);
    plugin_vlog(level, file, line, func, format, ap);
    va_end(ap);
}

void plugin_once_log (int level, complain_t *c, const char *file, int line, const char *func,
                      const char *format, ...)
{
    va_list ap;

    if (c->complained_once)
        return;

    c->complained_once = true;

    va_start(ap, format);
    plugin_vlog(level, file, line, func, format, ap);
    va_end(ap);
}

void plugin_release_log (int level, complain_t *c, const char *file, int line, const char *func,
                         const char *format, ...)
{
    va_list ap;

    if (!c->complained_once)
        return;

    c->interval = 0;
    c->complained_once = false;

    va_start(ap, format);
    plugin_vlog(level, file, line, func, format, ap);
    va_end(ap);
}

static void daemon_vlog(int level, const char *file, int line, const char *func,
                        const char *format, va_list ap)
{
#ifndef NCOLLECTD_DEBUG
    if (level >= LOG_DEBUG)
        return;
#endif

    char msg[1024];
    vsnprintf(msg, sizeof(msg), format, ap);
    msg[sizeof(msg) - 1] = '\0';

    log_msg_t log = {
        .severity = level,
        .time = cdtime(),
        .plugin = NULL,
        .file = file,
        .line = line,
        .func = func,
        .msg = msg,
    };

    plugin_dispatch_log(&log);
}

void daemon_log(int level, const char *file, int line, const char *func, const char *format, ...)
{
    va_list ap;

    va_start(ap, format);
    daemon_vlog(level, file, line, func, format, ap);
    va_end(ap);
}

void daemon_complain_log (int level, complain_t *c, const char *file, int line, const char *func,
                          const char *format, ...)
{
    va_list ap;

    cdtime_t now = cdtime();
    if ((c->last + c->interval) > now)
        return;

    c->last = now;

    if (c->interval == 0)
        c->interval = 60;
    else
        c->interval *= 2;

    if (c->interval > TIME_T_TO_CDTIME_T(86400))
        c->interval = TIME_T_TO_CDTIME_T(86400);

    c->complained_once = true;

    va_start(ap, format);
    daemon_vlog(level, file, line, func, format, ap);
    va_end(ap);
}

void daemon_once_log (int level, complain_t *c, const char *file, int line, const char *func,
                      const char *format, ...)
{
    va_list ap;

    if (c->complained_once)
        return;

    c->complained_once = true;

    va_start(ap, format);
    daemon_vlog(level, file, line, func, format, ap);
    va_end(ap);
}

void daemon_release_log (int level, complain_t *c, const char *file, int line, const char *func,
                         const char *format, ...)
{
    va_list ap;

    if (!c->complained_once)
        return;

    c->interval = 0;
    c->complained_once = false;

    va_start(ap, format);
    daemon_vlog(level, file, line, func, format, ap);
    va_end(ap);
}

int parse_log_severity(const char *severity)
{
    int log_level = -1;

    if ((strcasecmp(severity, "emerg") == 0) ||
        (strcasecmp(severity, "alert") == 0) ||
        (strcasecmp(severity, "crit") == 0) ||
        (strcasecmp(severity, "err") == 0)) {
        log_level = LOG_ERR;
    } else if (strcasecmp(severity, "warning") == 0) {
        log_level = LOG_WARNING;
    } else if (strcasecmp(severity, "notice") == 0) {
        log_level = LOG_NOTICE;
    } else if (strcasecmp(severity, "info") == 0) {
        log_level = LOG_INFO;
#ifdef NCOLLECTD_DEBUG
    } else if (strcasecmp(severity, "debug") == 0) {
        log_level = LOG_DEBUG;
#endif
    }

    return log_level;
}

static void plugin_ctx_destructor(void *ctx)
{
    free(ctx);
}

static plugin_ctx_t ctx_init = {0};

static plugin_ctx_t *plugin_ctx_create(void)
{
    plugin_ctx_t *ctx = malloc(sizeof(*ctx));
    if (ctx == NULL) {
        ERROR("Failed to allocate plugin context: %s", STRERRNO);
        return NULL;
    }

    *ctx = ctx_init;
    assert(plugin_ctx_key_initialized);
    pthread_setspecific(plugin_ctx_key, ctx);
    DEBUG("Created new plugin context.");
    return ctx;
}

void plugin_init_ctx(void)
{
    pthread_key_create(&plugin_ctx_key, plugin_ctx_destructor);
    plugin_ctx_key_initialized = true;
}

plugin_ctx_t plugin_get_ctx(void)
{
    assert(plugin_ctx_key_initialized);
    plugin_ctx_t *ctx = pthread_getspecific(plugin_ctx_key);

    if (ctx == NULL) {
        ctx = plugin_ctx_create();
        /* this must no happen -- exit() instead? */
        if (ctx == NULL)
            return ctx_init;
    }

    return *ctx;
}

plugin_ctx_t plugin_set_ctx(plugin_ctx_t ctx)
{
    assert(plugin_ctx_key_initialized);
    plugin_ctx_t *c = pthread_getspecific(plugin_ctx_key);

    if (c == NULL) {
        c = plugin_ctx_create();
        /* this must no happen -- exit() instead? */
        if (c == NULL)
            return ctx_init;
    }

    plugin_ctx_t old = *c;
    *c = ctx;

    return old;
}

cdtime_t plugin_get_interval(void)
{
    cdtime_t interval = plugin_get_ctx().interval.interval;
    if (interval > 0)
        return interval;

    PLUGIN_ERROR("Unable to determine interval from context.");

    return cf_get_default_interval();
}

typedef struct {
    plugin_ctx_t ctx;
    void *(*start_routine)(void *);
    void *arg;
} plugin_thread_t;

static void *plugin_thread_start(void *arg)
{
    plugin_thread_t *plugin_thread = arg;

    void *(*start_routine)(void *) = plugin_thread->start_routine;
    void *plugin_arg = plugin_thread->arg;

    plugin_set_ctx(plugin_thread->ctx);

    free(plugin_thread);

    return start_routine(plugin_arg);
}

int plugin_thread_create(pthread_t *thread, void *(*start_routine)(void *),
                                            void *arg, char const *name)
{
    plugin_thread_t *plugin_thread = malloc(sizeof(*plugin_thread));
    if (plugin_thread == NULL)
        return ENOMEM;

    plugin_thread->ctx = plugin_get_ctx();
    /* The thread can outlive the read that creates it. */
    plugin_thread->ctx.read_time = 0;
    plugin_thread->start_routine = start_routine;
    plugin_thread->arg = arg;

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    if (name != NULL)
        set_thread_setaffinity(&attr, name);

    int ret = pthread_create(thread, &attr, plugin_thread_start, plugin_thread);
    pthread_attr_destroy(&attr);
    if (ret != 0) {
        free(plugin_thread);
        return ret;
    }

    if (name != NULL)
        set_thread_name(*thread, name);

    return 0;
}

char *plugin_procpath(const char *path)
{
    static const char *proc_path = NULL;
    if (proc_path == NULL)
        proc_path = global_option_get("proc-path");

    if (path == NULL)
        return strdup(proc_path);

    size_t len = strlen(proc_path) + strlen(path) + 2;
    char *rpath = malloc(len);
    if (rpath == NULL)
        return NULL;

    ssnprintf(rpath, len, "%s/%s", proc_path, path);
    return rpath;
}

char *plugin_syspath(const char *path)
{
    static const char *sys_path = NULL;
    if (sys_path == NULL)
        sys_path = global_option_get("sys-path");

    if (path == NULL)
        return strdup(sys_path);

    size_t len = strlen(sys_path) + strlen(path) + 2;
    char *rpath = malloc (len);
    if (rpath == NULL)
        return NULL;

    ssnprintf(rpath, len, "%s/%s", sys_path, path);
    return rpath;
}

void plugin_set_hostname(char const *hostname)
{
    hostname_set(hostname);
}

const char *plugin_get_hostname(void)
{
    return hostname_g;
}

#ifdef HAVE_CAPABILITY
int plugin_check_capability(int arg)
{
    cap_value_t cap_value = (cap_value_t)arg;
    cap_t cap;
    cap_flag_value_t cap_flag_value;

    if (!CAP_IS_SUPPORTED(cap_value))
        return -1;

    if (!(cap = cap_get_proc())) {
        ERROR("check_capability: cap_get_proc failed.");
        return -1;
    }

    if (cap_get_flag(cap, cap_value, CAP_EFFECTIVE, &cap_flag_value) < 0) {
        ERROR("check_capability: cap_get_flag failed.");
        cap_free(cap);
        return -1;
    }

    cap_free(cap);

    return cap_flag_value != CAP_SET;
}
#else
int plugin_check_capability(__attribute__((unused)) int arg)
{
    WARNING("check_capability: unsupported capability implementation. "
            "Some plugin(s) may require elevated privileges to work properly.");
    return 0;
}
#endif

char *plugin_full_name(const char *group, const char *name)
{
    if (group == NULL)
        return NULL;

    char *full_name = NULL;
    if (name != NULL) {
        size_t full_name_size = strlen(group) + strlen(name) + 2;
        full_name = malloc(full_name_size);
        if (full_name == NULL) {
            ERROR("malloc failed.");
            return NULL;
        }
        ssnprintf(full_name, full_name_size, "%s/%s", group, name);
    } else {
        full_name = strdup(group);
        if (full_name == NULL) {
            ERROR("strdup failed.");
            return NULL;
        }
    }

    return full_name;
}
