/* SPDX-License-Identifier: GPL-2.0-only OR MIT                         */
/* SPDX-FileCopyrightText: Copyright (C) 2005-2014 Florian octo Forster */
/* SPDX-FileContributor: Florian octo Forster <octo at collectd.org>    */
/* SPDX-FileContributor: Sebastian Harl <sh at tokkee.org>              */
/* SPDX-FileContributor: Manoj Srivastava <srivasta at google.com>      */

#pragma once

#include "ncollectd.h"
#include "configfile.h"
#include "libmetric/metric.h"
#include "libmetric/notification.h"
#include "libutils/time.h"
#include "libutils/heap.h"
#include "libutils/llist.h"
#include "libutils/strlist.h"

#include "filter.h"

#include <inttypes.h>
#include <pthread.h>

#ifndef LOG_ERR
#define LOG_ERR 3
#endif
#ifndef LOG_WARNING
#define LOG_WARNING 4
#endif
#ifndef LOG_NOTICE
#define LOG_NOTICE 5
#endif
#ifndef LOG_INFO
#define LOG_INFO 6
#endif
#ifndef LOG_DEBUG
#define LOG_DEBUG 7
#endif

enum {
    FAM_NCOLLECTD_UPTIME,
    FAM_NCOLLECTD_METRICS_DISPATCHED,
    FAM_NCOLLECTD_WRITE_QUEUE_LENGTH,
    FAM_NCOLLECTD_WRITE_QUEUE_DROPPED,
    FAM_NCOLLECTD_PLUGIN_WRITE_TIME_SECONDS,
    FAM_NCOLLECTD_PLUGIN_WRITE_CALLS,
    FAM_NCOLLECTD_PLUGIN_WRITE_FAILURES,
    FAM_NCOLLECTD_PLUGIN_WRITE_CPU_USER,
    FAM_NCOLLECTD_PLUGIN_WRITE_CPU_SYSTEM,
    FAM_NCOLLECTD_NOTIFICATIONS_DISPATCHED,
    FAM_NCOLLECTD_NOTIFY_QUEUE_LENGTH,
    FAM_NCOLLECTD_NOTIFY_QUEUE_DROPPED,
    FAM_NCOLLECTD_PLUGIN_NOTIFY_TIME_SECONDS,
    FAM_NCOLLECTD_PLUGIN_NOTIFY_CALLS,
    FAM_NCOLLECTD_PLUGIN_NOTIFY_FAILURES,
    FAM_NCOLLECTD_PLUGIN_NOTIFY_CPU_USER,
    FAM_NCOLLECTD_PLUGIN_NOTIFY_CPU_SYSTEM,
    FAM_NCOLLECTD_PLUGIN_READ_TIME_SECONDS,
    FAM_NCOLLECTD_PLUGIN_READ_CALLS,
    FAM_NCOLLECTD_PLUGIN_READ_FAILURES,
    FAM_NCOLLECTD_PLUGIN_READ_CPU_USER,
    FAM_NCOLLECTD_PLUGIN_READ_CPU_SYSTEM,
    FAM_NCOLLECTD_CACHE_SIZE,
    FAM_NCOLLECTD_DATABASE_POINTS_INSERTED,
    FAM_NCOLLECTD_DATABASE_POINTS_REJECTED,
    FAM_NCOLLECTD_DATABASE_DATA_FILES,
    FAM_NCOLLECTD_DATABASE_DATA_BYTES,
    FAM_NCOLLECTD_DATABASE_WAL_BYTES,
    FAM_NCOLLECTD_DATABASE_WAL_SYNCS,
    FAM_NCOLLECTD_DATABASE_WAL_FAILURES,
    FAM_NCOLLECTD_DATABASE_FLUSHES,
    FAM_NCOLLECTD_DATABASE_FLUSH_FAILURES,
    FAM_NCOLLECTD_DATABASE_FLUSH_TIME_SECONDS,
    FAM_NCOLLECTD_DATABASE_FLUSH_POINTS,
    FAM_NCOLLECTD_DATABASE_FLUSH_BYTES,
    FAM_NCOLLECTD_DATABASE_QUERY_READ_BYTES,
    FAM_NCOLLECTD_DATABASE_QUERY_DAMAGED_STRIPS,
    FAM_NCOLLECTD_DATABASE_SERIES_REMOVED,
    FAM_NCOLLECTD_DATABASE_SERIES_REJECTED,
    FAM_NCOLLECTD_DATABASE_MERGES,
    FAM_NCOLLECTD_DATABASE_MERGE_FAILURES,
    FAM_NCOLLECTD_DATABASE_MERGE_TIME_SECONDS,
    FAM_NCOLLECTD_DATABASE_MERGE_READ_BYTES,
    FAM_NCOLLECTD_DATABASE_MERGE_WRITTEN_BYTES,
    FAM_NCOLLECTD_DATABASE_DAMAGED_FILES,
    FAM_NCOLLECTD_DATABASE_PARTITIONS_DELETED,
    FAM_NCOLLECTD_DATABASE_OLDEST_DATA_TIMESTAMP_SECONDS,
    FAM_NCOLLECTD_NOTIFICATION_RULE_STATE,
    FAM_NCOLLECTD_NOTIFICATION_RULE_EVALUATIONS,
    FAM_NCOLLECTD_NOTIFICATION_RULE_EVALUATION_FAILURES,
    FAM_NCOLLECTD_NOTIFICATION_RULE_EVALUATION_TIME_SECONDS,
    FAM_NCOLLECTD_MAX,
};

typedef struct {
    void *data;
    void (*free_func)(void *);
} user_data_t;

/* Options of plugin_interval_t that have been set. An option set to zero
 * (jitter 0) is not the same as an option not set, which is inherited. */
#define PLUGIN_INTERVAL_DELAY       (1 << 0)
#define PLUGIN_INTERVAL_OFFSET      (1 << 1)
#define PLUGIN_INTERVAL_JITTER      (1 << 2)
#define PLUGIN_INTERVAL_NORMALIZE   (1 << 3)
#define PLUGIN_INTERVAL_ALIGN_TIMESTAMP (1 << 4)

/* When a read function is called. A zeroed struct has nothing set. */
typedef struct plugin_interval_s {
    cdtime_t interval;     /* time between reads, zero if it is not set */
    cdtime_t delay;        /* delay of the first read */
    cdtime_t offset;       /* fixed displacement of all the reads */
    cdtime_t jitter;       /* maximum random delay added to each read */
    bool normalize;        /* align the reads to multiples of the interval */
    bool align_timestamp;  /* align the time of the metrics to multiples of the interval */
    unsigned int set;      /* mask of PLUGIN_INTERVAL_* */
} plugin_interval_t;

typedef struct {
    char *name;
    plugin_interval_t interval;
    cdtime_t read_time;    /* scheduled time of the current read, zero outside of a read */
} plugin_ctx_t;

typedef struct {
    int severity;
    cdtime_t time;
    char const *plugin;
    char const *file;
    int line;
    char const *func;
    char const *msg;
} log_msg_t;

typedef struct {
    cdtime_t last;
    cdtime_t interval;
    bool complained_once;
} complain_t;

#define COMPLAIN_INIT(i) ((complain_t){.last = 0, .interval = (i), .complained_once = false})
#define COMPLAIN_WOULD_RELEASE(c) ((c)->interval != 0)

typedef int (*plugin_init_cb)(void);
typedef int (*plugin_read_cb)(user_data_t *);
typedef int (*plugin_write_cb)(metric_family_t const *, user_data_t *);
typedef int (*plugin_flush_cb)(cdtime_t timeout, user_data_t *);
typedef void (*plugin_log_cb)(const log_msg_t *msg, user_data_t *);
typedef int (*plugin_shutdown_cb)(void);
typedef int (*plugin_notification_cb)(const notification_t *, user_data_t *);

typedef struct {
    union {
        plugin_init_cb cf_init;
        plugin_read_cb cf_read;
        struct {
            plugin_write_cb cf_write;
            plugin_flush_cb cf_flush;
            cdtime_t flush_interval;
        };
        plugin_log_cb cf_log;
        plugin_shutdown_cb cf_shutdown;
        plugin_notification_cb cf_notification;
    };
    user_data_t cf_udata;
    plugin_ctx_t cf_ctx;
} callback_func_t;

void free_userdata(const user_data_t *ud);

#ifdef PTHREAD_MAX_NAMELEN_NP
#define THREAD_NAME_MAX PTHREAD_MAX_NAMELEN_NP
#else
#define THREAD_NAME_MAX 16
#endif

void set_thread_name(pthread_t tid, char const *name);

void set_thread_setaffinity(pthread_attr_t *attr, char const *name);

strlist_t *list_callbacks(llist_t **list);

int create_register_callback(llist_t **list, const char *name, callback_func_t *icf);

int plugin_unregister(llist_t *list, const char *name);

int plugin_register_read(const char *name, int (*callback)(void));
int plugin_register_complex_read(const char *group, const char *name,
                                 plugin_read_cb callback,
                                 const plugin_interval_t *interval,
                                 user_data_t const *user_data);
int plugin_unregister_read(const char *name);
void plugin_read_stats(metric_family_t *fams);

void stop_read_threads(void);
int plugin_init_read(void);

int plugin_init_write(void);
int plugin_config_write(void);
void plugin_shutdown_write(void);
void plugin_write_stats(metric_family_t *fams);
void plugin_write_test_mode(bool mode);

int plugin_init_notify(void);
int plugin_config_notify(void);
void plugin_shutdown_notify(void);
void plugin_notify_stats(metric_family_t *fams);
void plugin_notify_test_mode(bool mode);

void plugin_set_dir(const char *dir);
void plugin_log_syslog_fallback(bool enable);
int plugin_load(const char *name, bool global);
bool plugin_is_loaded(char const *name);
int plugin_init_all(void);
int plugin_read_all_once(void);
int plugin_shutdown_all(void);

int plugin_write(const char *plugin, metric_family_t *fam, bool clone);

/* The lists of the database of a read function: the series of every one of
 * its dispatches, that are the same ones in every read. With the storage in
 * disk the points of a dispatch are then a sample of its list in the WAL of
 * the database, that is what needs less bytes (see
 * mdb_insert_metric_family_array). The struct starts with zeros. */
struct mdb_list_s;

typedef struct {
    size_t num;
    struct mdb_list_s **lists;
} plugin_read_lists_t;

/* The dispatches of this thread, until plugin_read_lists_end, are the ones
 * of a read function: the first one uses its first list, the second one
 * the second, and so on. Outside of them a dispatch has no list. */
void plugin_read_lists_begin(plugin_read_lists_t *lists);

void plugin_read_lists_end(void);

/* Free the lists: before the database is. */
void plugin_read_lists_free(plugin_read_lists_t *lists);

strlist_t *plugin_get_writers(void);
strlist_t *plugin_get_readers(void);
strlist_t *plugin_get_loggers(void);
strlist_t *plugin_get_notificators(void);

void plugin_init_ctx(void);
plugin_ctx_t plugin_get_ctx(void);
plugin_ctx_t plugin_set_ctx(plugin_ctx_t ctx);

int plugin_dispatch_metric_family_array_filtered(metric_family_t *fams, size_t size,
                                                 plugin_filter_t *filter, cdtime_t time);

static inline int plugin_dispatch_metric_family_array(metric_family_t *fams, size_t size,
                                                      cdtime_t time)
{
    return plugin_dispatch_metric_family_array_filtered(fams, size, NULL, time);
}

static inline int plugin_dispatch_metric_family_filtered(metric_family_t *fam,
                                                         plugin_filter_t *filter, cdtime_t time)
{
    return plugin_dispatch_metric_family_array_filtered(fam, 1, filter, time);
}

static inline int plugin_dispatch_metric_family(metric_family_t *fam, cdtime_t time)
{
    return plugin_dispatch_metric_family_array_filtered(fam, 1, NULL, time);
}

int plugin_dispatch_notification(const notification_t *notif);

cdtime_t plugin_get_interval(void);

void plugin_interval_merge(plugin_interval_t *dst, const plugin_interval_t *src);

cdtime_t plugin_align_timestamp(const plugin_ctx_t *ctx, cdtime_t time);

int plugin_thread_create(pthread_t *thread, void *(*start_routine)(void *),
                         void *arg, char const *name);

char *plugin_full_name(const char *group, const char *name);

void daemon_log(int level, const char *file, int line, const char *func, const char *format, ...)
    __attribute__((format(printf, 5, 6)));

void daemon_complain_log (int level, complain_t *c, const char *file, int line, const char *func,
                          const char *format, ...) __attribute__((format(printf, 6, 7)));

void daemon_once_log (int level, complain_t *c, const char *file, int line, const char *func,
                      const char *format, ...) __attribute__((format(printf, 6, 7)));

void daemon_release_log (int level, complain_t *c, const char *file, int line, const char *func,
                         const char *format, ...) __attribute__((format(printf, 6, 7)));

#define ERROR(...) daemon_log(LOG_ERR, __FILE__, __LINE__, __func__, __VA_ARGS__)
#define WARNING(...) daemon_log(LOG_WARNING, __FILE__, __LINE__, __func__, __VA_ARGS__)
#define NOTICE(...) daemon_log(LOG_NOTICE, __FILE__, __LINE__, __func__, __VA_ARGS__)
#define INFO(...) daemon_log(LOG_INFO, __FILE__, __LINE__, __func__, __VA_ARGS__)
#ifdef NCOLLECTD_DEBUG
#define DEBUG(...) daemon_log(LOG_DEBUG, __FILE__, __LINE__, __func__, __VA_ARGS__)
#else
#define DEBUG(...) /* noop */
#endif

#define COMPLAIN_ERROR(c, ...) daemon_complain_log(LOG_ERR, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define COMPLAIN_WARNING(c, ...) daemon_complain_log(LOG_WARNING, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define COMPLAIN_NOTICE(c, ...) daemon_complain_log(LOG_NOTICE, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define COMPLAIN_INFO(c, ...) daemon_complain_log(LOG_INFO, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#ifdef NCOLLECTD_DEBUG
#define COMPLAIN_DEBUG(c, ...) daemon_complain_log(LOG_DEBUG, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#else
#define COMPLAIN_DEBUG(c, ...) /* noop */
#endif

#define ONCE_ERROR(c, ...) daemon_once_log(LOG_ERR, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define ONCE_WARNING(c, ...) dasemon_once_log(LOG_WARNING, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define ONCE_NOTICE(c, ...) daemon_once_log(LOG_NOTICE, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define ONCE_INFO(c, ...) daemon_once_log(LOG_INFO, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#ifdef NCOLLECTD_DEBUG
#define ONCE_DEBUG(c, ...) daemon_once_log(LOG_DEBUG, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#else
#define ONCE_DEBUG(c, ...) /* noop */
#endif

#define RELEASE_ERROR(c, ...) daemon_release_log(LOG_ERR, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define RELEASE_WARNING(c, ...) daemon_release_log(LOG_WARNING, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define RELEASE_NOTICE(c, ...) daemon_release_log(LOG_NOTICE, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define RELEASE_INFO(c, ...) daemon_release_log(LOG_INFO, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#ifdef NCOLLECTD_DEBUG
#define RELEASE_DEBUG(c, ...) daemon_release_log(LOG_DEBUG, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#else
#define RELEASE_DEBUG(c, ...) /* noop */
#endif

void plugin_log(int level, const char *file, int line, const char *func, const char *format, ...)
    __attribute__((format(printf, 5, 6)));

void plugin_complain_log (int level, complain_t *c, const char *file, int line, const char *func,
                          const char *format, ...) __attribute__((format(printf, 6, 7)));

void plugin_once_log (int level, complain_t *c, const char *file, int line, const char *func,
                      const char *format, ...) __attribute__((format(printf, 6, 7)));

void plugin_release_log (int level, complain_t *c, const char *file, int line, const char *func,
                         const char *format, ...) __attribute__((format(printf, 6, 7)));

#define PLUGIN_ERROR(...) plugin_log(LOG_ERR, __FILE__, __LINE__, __func__, __VA_ARGS__)
#define PLUGIN_WARNING(...) plugin_log(LOG_WARNING, __FILE__, __LINE__, __func__, __VA_ARGS__)
#define PLUGIN_NOTICE(...) plugin_log(LOG_NOTICE, __FILE__, __LINE__, __func__, __VA_ARGS__)
#define PLUGIN_INFO(...) plugin_log(LOG_INFO, __FILE__, __LINE__, __func__, __VA_ARGS__)
#ifdef NCOLLECTD_DEBUG
#define PLUGIN_DEBUG(...) plugin_log(LOG_DEBUG, __FILE__, __LINE__, __func__, __VA_ARGS__)
#else
#define PLUGIN_DEBUG(...) /* noop */
#endif

#define PLUGIN_COMPLAIN_ERROR(c, ...) plugin_complain_log(LOG_ERR, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define PLUGIN_COMPLAIN_WARNING(c, ...) plugin_complain_log(LOG_WARNING, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define PLUGIN_COMPLAIN_NOTICE(c, ...) plugin_complain_log(LOG_NOTICE, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define PLUGIN_COMPLAIN_INFO(c, ...) plugin_complain_log(LOG_INFO, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#ifdef NCOLLECTD_DEBUG
#define PLUGIN_COMPLAIN_DEBUG(c, ...) plugin_complain_log(LOG_DEBUG, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#else
#define PLUGIN_COMPLAIN_DEBUG(c, ...) /* noop */
#endif

#define PLUGIN_ONCE_ERROR(c, ...) plugin_once_log(LOG_ERR, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define PLUGIN_ONCE_WARNING(c, ...) plugin_once_log(LOG_WARNING, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define PLUGIN_ONCE_NOTICE(c, ...) plugin_once_log(LOG_NOTICE, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define PLUGIN_ONCE_INFO(c, ...) plugin_once_log(LOG_INFO, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#ifdef NCOLLECTD_DEBUG
#define PLUGIN_ONCE_DEBUG(c, ...) plugin_once_log(LOG_DEBUG, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#else
#define PLUGIN_ONCE_DEBUG(c, ...) /* noop */
#endif

#define PLUGIN_RELEASE_ERROR(c, ...) plugin_release_log(LOG_ERR, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define PLUGIN_RELEASE_WARNING(c, ...) plugin_release_log(LOG_WARNING, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define PLUGIN_RELEASE_NOTICE(c, ...) plugin_release_log(LOG_NOTICE, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#define PLUGIN_RELEASE_INFO(c, ...) plugin_release_log(LOG_INFO, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#ifdef NCOLLECTD_DEBUG
#define PLUGIN_RELEASE_DEBUG(c, ...) plugin_release_log(LOG_DEBUG, (c), __FILE__, __LINE__, __func__, __VA_ARGS__)
#else
#define PLUGIN_RELEASE_DEBUG(c, ...) /* noop */
#endif
