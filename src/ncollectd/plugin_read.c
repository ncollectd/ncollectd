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
#include "configfile.h"
#include "plugin_internal.h"
#include "plugin_stats.h"
#include "libutils/avltree.h"
#include "libutils/common.h"
#include "libutils/heap.h"
#include "libutils/complain.h"
#include "libutils/llist.h"
#include "libutils/random.h"
#include "libutils/time.h"

#include <stdatomic.h>
#include <sys/resource.h>

#define RF_SIMPLE 0
#define RF_COMPLEX 1
#define RF_REMOVE 65535

struct read_func_s {
/* 'read_func_t' "inherits" from 'callback_func_t'.
 * The 'rf_super' member MUST be the first one in this structure! */
#define rf_init_cb rf_super.cf_init
#define rf_read_cb rf_super.cf_read
#define rf_write_cb rf_super.cf_write
#define rf_flush_cb rf_super.cf_flush
#define rf_log_cb rf_super.cf_log
#define rf_shutdown_cb rf_super.cf_shutdown_
#define rf_plugin_notification_cb rf_super.cf_notification
#define rf_udata rf_super.cf_udata
#define rf_ctx rf_super.cf_ctx

    callback_func_t rf_super;
    char *rf_name;
    int rf_type;
    plugin_interval_t rf_interval;
    cdtime_t rf_effective_interval;
    cdtime_t rf_schedule;  /* when the next read is scheduled */
    cdtime_t rf_next_read; /* rf_schedule plus the jitter of this read */
    plugin_stats_entry_t *stats;
    plugin_read_lists_t rf_lists; /* the lists of the database of its dispatches */
};
typedef struct read_func_s read_func_t;

#ifndef DEFAULT_MAX_READ_INTERVAL
#define DEFAULT_MAX_READ_INTERVAL TIME_T_TO_CDTIME_T_STATIC(86400)
#endif

#define DEFAULT_READ_THREADS 5

static c_heap_t *read_heap;
static llist_t *read_list;
static atomic_int read_loop = 1;
static pthread_mutex_t read_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t read_cond = PTHREAD_COND_INITIALIZER;
static pthread_t *read_threads;
static size_t read_threads_num;
static cdtime_t max_read_interval = DEFAULT_MAX_READ_INTERVAL;

static plugin_stats_t read_stats = {
    .entries = NULL,
    .lock = PTHREAD_MUTEX_INITIALIZER
};

static void destroy_callback(callback_func_t *cf)
{
    if (cf == NULL)
        return;
    free_userdata(&cf->cf_udata);
    free(cf);
}

void plugin_interval_merge(plugin_interval_t *dst, const plugin_interval_t *src)
{
    if (src->interval != 0)
        dst->interval = src->interval;
    if (src->set & PLUGIN_INTERVAL_DELAY)
        dst->delay = src->delay;
    if (src->set & PLUGIN_INTERVAL_OFFSET)
        dst->offset = src->offset;
    if (src->set & PLUGIN_INTERVAL_JITTER)
        dst->jitter = src->jitter;
    if (src->set & PLUGIN_INTERVAL_NORMALIZE)
        dst->normalize = src->normalize;
    if (src->set & PLUGIN_INTERVAL_ALIGN_TIMESTAMP)
        dst->align_timestamp = src->align_timestamp;

    dst->set |= src->set;
}

/* Limits the options to values that make sense with the interval: they may have
 * been inherited from another one. The offset is reduced modulo the interval. A
 * jitter that is not less than the interval could swap two reads, half of the
 * interval is used instead. Returns true if some option was changed. */
static bool plugin_interval_limit(plugin_interval_t *pi)
{
    bool changed = false;

    if (pi->interval == 0)
        return false;

    if (pi->offset >= pi->interval) {
        pi->offset %= pi->interval;
        changed = true;
    }

    if (pi->jitter >= pi->interval) {
        pi->jitter = pi->interval / 2;
        changed = true;
    }

    return changed;
}

/* First time not before "t" that is a multiple of "interval" plus "offset". */
static cdtime_t plugin_interval_align(cdtime_t t, cdtime_t interval, cdtime_t offset)
{
    if ((interval == 0) || (t <= offset))
        return offset;

    cdtime_t rest = (t - offset) % interval;
    if (rest == 0)
        return t;

    return t - rest + interval;
}

/* Scheduled time of the first read, without the jitter. */
static cdtime_t plugin_interval_first(const plugin_interval_t *pi, cdtime_t now)
{
    cdtime_t first = now + pi->delay;

    if (pi->normalize)
        return plugin_interval_align(first, pi->interval, pi->offset);

    return first + pi->offset;
}

/* Scheduled time of the read that follows the one scheduled at "last", without
 * the jitter. "effective" is the current interval, that is greater than the
 * configured one after a failed read. */
static cdtime_t plugin_interval_next(const plugin_interval_t *pi, cdtime_t last,
                                     cdtime_t effective, cdtime_t now)
{
    cdtime_t next = last + effective;

    /* Do not accumulate the delay if the read function can't keep up. */
    if (next < now)
        next = pi->normalize ? plugin_interval_align(now, effective, pi->offset) : now;

    /* The effective interval may not be a multiple of the configured one
     * (max-read-interval), do not lose the alignment. */
    if (pi->normalize)
        next = plugin_interval_align(next, pi->interval, pi->offset);

    return next;
}

/* Random delay of a read, in the range [0, jitter). It must not be accumulated
 * in the scheduled time. */
static cdtime_t plugin_interval_jitter(const plugin_interval_t *pi)
{
    if (pi->jitter == 0)
        return 0;

    return (cdtime_t)(cdrand_d() * (double)pi->jitter);
}

/* Time of the metrics dispatched at "time" by the plugin with the context "ctx".
 * All the metrics of a read have the same time, that is the scheduled time of
 * the read rounded down to a multiple of the interval: it is never in the future
 * and it does not depend on the jitter or the duration of the read. Outside of a
 * read (threads of the plugin) there is no scheduled time and "time" is used. */
cdtime_t plugin_align_timestamp(const plugin_ctx_t *ctx, cdtime_t time)
{
    if (!ctx->interval.align_timestamp || (ctx->interval.interval == 0))
        return time;

    if (ctx->read_time != 0)
        time = ctx->read_time;

    return time - (time % ctx->interval.interval);
}

/* Options of the read function: the ones set by the plugin when it registers the
 * function and, for the rest, the ones of the plugin or the global ones. */
static plugin_interval_t plugin_resolve_interval(const char *name,
                                                 const plugin_interval_t *interval)
{
    plugin_interval_t pi = plugin_get_ctx().interval;

    /* Not called from a plugin. */
    if (pi.interval == 0)
        pi = cf_get_default_plugin_interval();

    if (interval != NULL)
        plugin_interval_merge(&pi, interval);

    if (plugin_interval_limit(&pi))
        INFO("The offset or the jitter of '%s' is not less than its interval (%.3f seconds), "
             "using offset %.3f and jitter %.3f.", name, CDTIME_T_TO_DOUBLE(pi.interval),
             CDTIME_T_TO_DOUBLE(pi.offset), CDTIME_T_TO_DOUBLE(pi.jitter));

    return pi;
}

static void *plugin_read_thread(void __attribute__((unused)) * args)
{
    /* coverity[MISSING_LOCK] */
    while (read_loop != 0) {
        /* Get the read function that needs to be read next.
         * We don't need to hold "read_lock" for the heap, but we need
         * to call c_heap_get_root() and pthread_cond_wait() in the
         * same protected block. */
        pthread_mutex_lock(&read_lock);
        read_func_t *rf = c_heap_get_root(read_heap);
        if (rf == NULL) {
            /* coverity[BAD_CHECK_OF_WAIT_COND] */
            pthread_cond_wait(&read_cond, &read_lock);
            pthread_mutex_unlock(&read_lock);
            continue;
        }
        pthread_mutex_unlock(&read_lock);

        /* sleep until this entry is due,
         * using pthread_cond_timedwait */
        pthread_mutex_lock(&read_lock);
        if ((read_loop != 0) && (cdtime() < rf->rf_next_read)) {
            int rc = pthread_cond_timedwait(&read_cond, &read_lock,
                                            &CDTIME_T_TO_TIMESPEC(rf->rf_next_read));
            /* Woken up before time: a new read function has been registered,
             * and it may have to be called before this one, or it is a spurious
             * wakeup. Put this one back and get the first one again. */
            if ((rc == 0) && (read_loop != 0) && (cdtime() < rf->rf_next_read)) {
                c_heap_insert(read_heap, rf);
                pthread_mutex_unlock(&read_lock);
                continue;
            }
        }

        /* Must hold 'read_lock' when accessing 'rf->rf_type'. */
        int rf_type = rf->rf_type;
        pthread_mutex_unlock(&read_lock);

        /* Check if we're supposed to stop.. This may have interrupted
         * the sleep, too. */
        if (read_loop == 0) {
            /* Insert 'rf' again, so it can be free'd correctly */
            c_heap_insert(read_heap, rf);
            break;
        }

        /* The entry has been marked for deletion. The linked list
         * entry has already been removed by 'plugin_unregister_read'.
         * All we have to do here is free the 'read_func_t' and
         * continue. */
        if (rf_type == RF_REMOVE) {
            DEBUG("Destroying the '%s' callback.", rf->rf_name);
            plugin_stats_remove(&read_stats, rf->stats);
            rf->stats = NULL;
            plugin_read_lists_free(&rf->rf_lists);
            free(rf->rf_name);
            destroy_callback((callback_func_t *)rf);
            rf = NULL;
            continue;
        }

        DEBUG("Handling '%s'.", rf->rf_name);


#ifdef HAVE_RUSAGE_THREAD
        struct rusage usage_start = {0};
        getrusage(RUSAGE_THREAD, &usage_start);
#endif
        cdtime_t start = cdtime();

        plugin_ctx_t ctx = rf->rf_ctx;
        ctx.read_time = rf->rf_schedule;
        plugin_ctx_t old_ctx = plugin_set_ctx(ctx);
        plugin_read_lists_begin(&rf->rf_lists);
        int status = 0;
        if (rf_type == RF_SIMPLE) {
            plugin_init_cb callback = rf->rf_init_cb;

            status = (*callback)();
        } else {
            assert(rf_type == RF_COMPLEX);

            plugin_read_cb callback = rf->rf_read_cb;
            status = (*callback)(&rf->rf_udata);
        }

        plugin_read_lists_end();
        plugin_set_ctx(old_ctx);

        /* update the ''next read due'' field */
        cdtime_t now = cdtime();

        cdtime_t cpu_user_time = 0;
        cdtime_t cpu_sys_time = 0;
#ifdef HAVE_RUSAGE_THREAD
        struct rusage usage_finish = {0};
        getrusage(RUSAGE_THREAD, &usage_finish);
        cpu_user_time = TIMEVAL_TO_CDTIME_T(&usage_finish.ru_utime) -
                        TIMEVAL_TO_CDTIME_T(&usage_start.ru_utime);
        cpu_sys_time = TIMEVAL_TO_CDTIME_T(&usage_finish.ru_stime) -
                       TIMEVAL_TO_CDTIME_T(&usage_start.ru_stime);
#endif

        /* If the function signals failure, we will increase the
         * intervals in which it will be called. */
        if (status != 0) {
            rf->rf_effective_interval *= 2;
            /* Never back off to an interval shorter than the plugin's one. */
            if (rf->rf_effective_interval > max_read_interval)
                rf->rf_effective_interval = max_read_interval > rf->rf_interval.interval ?
                                            max_read_interval : rf->rf_interval.interval;

            NOTICE("read-function of plugin '%s' failed. Will suspend it for %.3f seconds.",
                   rf->rf_name, CDTIME_T_TO_DOUBLE(rf->rf_effective_interval));
        } else {
            /* Success: Restore the interval, if it was changed. */
            rf->rf_effective_interval = rf->rf_interval.interval;
        }

        /* calculate the time spent in the read function */
        cdtime_t elapsed = (now - start);

        plugin_stats_add(rf->stats, cpu_user_time, cpu_sys_time, elapsed, status);

        if (elapsed > rf->rf_effective_interval)
            WARNING("read-function of the '%s' plugin took %.3f "
                    "seconds, which is above its read interval (%.3f seconds). You might "
                    "want to adjust the 'Interval' or 'ReadThreads' settings.",
                    rf->rf_name, CDTIME_T_TO_DOUBLE(elapsed),
                    CDTIME_T_TO_DOUBLE(rf->rf_effective_interval));

        DEBUG("read-function of the '%s' plugin took %.6f seconds.",
               rf->rf_name, CDTIME_T_TO_DOUBLE(elapsed));

        DEBUG("Effective interval of the '%s' plugin is %.3f seconds.",
               rf->rf_name, CDTIME_T_TO_DOUBLE(rf->rf_effective_interval));

        /* Calculate the next (absolute) time at which this function
         * should be called. */
        rf->rf_schedule = plugin_interval_next(&rf->rf_interval, rf->rf_schedule,
                                               rf->rf_effective_interval, now);
        rf->rf_next_read = rf->rf_schedule + plugin_interval_jitter(&rf->rf_interval);

        DEBUG("plugin_read_thread: Next read of the '%s' plugin at %.3f.",
              rf->rf_name, CDTIME_T_TO_DOUBLE(rf->rf_next_read));

        /* Re-insert this read function into the heap again. */
        c_heap_insert(read_heap, rf);
    }

    pthread_exit(NULL);
    return (void *)0;
}


static int plugin_compare_read_func(const void *arg0, const void *arg1)
{

    const read_func_t *rf0 = arg0;
    const read_func_t *rf1 = arg1;

    if (rf0->rf_next_read < rf1->rf_next_read)
        return -1;
    else if (rf0->rf_next_read > rf1->rf_next_read)
        return 1;
    else
        return 0;
}

/* Add a read function to both, the heap and a linked list. The linked list if
 * used to look-up read functions, especially for the remove function. The heap
 * is used to determine which plugin to read next. */
static int plugin_insert_read(read_func_t *rf)
{
    rf->rf_schedule = plugin_interval_first(&rf->rf_interval, cdtime());
    rf->rf_next_read = rf->rf_schedule + plugin_interval_jitter(&rf->rf_interval);
    rf->rf_effective_interval = rf->rf_interval.interval;

    pthread_mutex_lock(&read_lock);

    if (read_list == NULL) {
        read_list = llist_create();
        if (read_list == NULL) {
            pthread_mutex_unlock(&read_lock);
            ERROR("read_list failed.");
            return -1;
        }
    }

    if (read_heap == NULL) {
        read_heap = c_heap_create(plugin_compare_read_func);
        if (read_heap == NULL) {
            pthread_mutex_unlock(&read_lock);
            ERROR("c_heap_create failed.");
            return -1;
        }
    }

    llentry_t *le = llist_search(read_list, rf->rf_name);
    if (le != NULL) {
        pthread_mutex_unlock(&read_lock);
        PLUGIN_WARNING("The read function '%s' is already registered. "
                       "Check for duplicates in your configuration!", rf->rf_name);
        return EINVAL;
    }

    le = llentry_create(rf->rf_name, rf);
    if (le == NULL) {
        pthread_mutex_unlock(&read_lock);
        ERROR("llentry_create failed.");
        return -1;
    }

    int status = c_heap_insert(read_heap, rf);
    if (status != 0) {
        pthread_mutex_unlock(&read_lock);
        ERROR("c_heap_insert failed.");
        llentry_destroy(le);
        return -1;
    }

    /* This does not fail. */
    llist_append(read_list, le);

    /* Wake up all the read threads. */
    pthread_cond_broadcast(&read_cond);
    pthread_mutex_unlock(&read_lock);
    return 0;
}

static void destroy_read_heap(void)
{
    if (read_heap == NULL)
        return;

    while (true) {
        read_func_t *rf;

        rf = c_heap_get_root(read_heap);
        if (rf == NULL)
            break;
        plugin_stats_remove(&read_stats, rf->stats);
        rf->stats = NULL;
        plugin_read_lists_free(&rf->rf_lists);
        free(rf->rf_name);
        destroy_callback((callback_func_t *)rf);
    }

    c_heap_destroy(read_heap);
    read_heap = NULL;
}

static void start_read_threads(size_t num)
{
    if (read_threads != NULL)
        return;

    read_threads = calloc(num, sizeof(*read_threads));
    if (read_threads == NULL) {
        ERROR("plugin: start_read_threads: calloc failed.");
        return;
    }

    read_threads_num = 0;
    for (size_t i = 0; i < num; i++) {
        char name[THREAD_NAME_MAX];

        ssnprintf(name, sizeof(name), "reader#%" PRIu64, (uint64_t)read_threads_num);

        pthread_attr_t attr;
        pthread_attr_init(&attr);
        set_thread_setaffinity(&attr, name);

        int status = pthread_create(read_threads + read_threads_num, &attr, plugin_read_thread,
                                    /* arg = */ NULL);
        pthread_attr_destroy(&attr);
        if (status != 0) {
            ERROR("plugin: start_read_threads: pthread_create failed with status %i " "(%s).",
                   status, STRERROR(status));
            return;
        }

        set_thread_name(read_threads[read_threads_num], name);

        read_threads_num++;
    }
}

void stop_read_threads(void)
{
    if (read_threads == NULL)
        return;

    INFO("collectd: Stopping %" PRIsz " read threads.", read_threads_num);

    pthread_mutex_lock(&read_lock);
    read_loop = 0;
    DEBUG("plugin: stop_read_threads: Signalling 'read_cond'");
    pthread_cond_broadcast(&read_cond);
    pthread_mutex_unlock(&read_lock);

    for (size_t i = 0; i < read_threads_num; i++) {
        if (pthread_join(read_threads[i], NULL) != 0) {
            ERROR("plugin: stop_read_threads: pthread_join failed.");
        }
        read_threads[i] = (pthread_t)0;
    }
    sfree(&read_threads);
    read_threads_num = 0;

    pthread_mutex_lock(&read_lock);
    llist_destroy(read_list);
    read_list = NULL;
    pthread_mutex_unlock(&read_lock);

    destroy_read_heap();
}

int plugin_register_read(const char *name, int (*callback)(void))
{
    read_func_t *rf = calloc(1, sizeof(*rf));
    if (rf == NULL) {
        ERROR("calloc failed.");
        return ENOMEM;
    }

    rf->rf_init_cb = callback;
    rf->rf_udata.data = NULL;
    rf->rf_udata.free_func = NULL;
    rf->rf_ctx = plugin_get_ctx();

    rf->rf_name = strdup(name);
    if (rf->rf_name == NULL) {
        ERROR("strdup failed.");
        free(rf);
        return ENOMEM;
    }

    rf->rf_type = RF_SIMPLE;
    rf->rf_interval = plugin_resolve_interval(rf->rf_name, NULL);
    rf->rf_ctx.interval = rf->rf_interval;

    rf->stats = plugin_stats_register(&read_stats, rf->rf_name);
    if (rf->stats == NULL) {
        free(rf->rf_name);
        free(rf);
        return -1;
    }

    int status = plugin_insert_read(rf);
    if (status != 0) {
        plugin_stats_remove(&read_stats, rf->stats);
        free(rf->rf_name);
        free(rf);
        return -1;
    }

    return status;
}

int plugin_register_complex_read(const char *group, const char *name, plugin_read_cb callback,
                                 const plugin_interval_t *interval,
                                 user_data_t const *user_data)
{
    if (group == NULL) {
        ERROR("group name is NULL.");
        return EINVAL;
    }

    char *full_name = plugin_full_name(group, name);
    if (full_name == NULL) {
        free_userdata(user_data);
        return ENOMEM;
    }

    read_func_t *rf = calloc(1, sizeof(*rf));
    if (rf == NULL) {
        free(full_name);
        free_userdata(user_data);
        ERROR("calloc failed.");
        return ENOMEM;
    }

    rf->rf_read_cb = callback;
    rf->rf_name = full_name;
    rf->rf_type = RF_COMPLEX;
    rf->rf_interval = plugin_resolve_interval(rf->rf_name, interval);

    /* Set user data */
    if (user_data == NULL) {
        rf->rf_udata.data = NULL;
        rf->rf_udata.free_func = NULL;
    } else {
        rf->rf_udata = *user_data;
    }

    rf->rf_ctx = plugin_get_ctx();
    rf->rf_ctx.interval = rf->rf_interval;

    rf->stats = plugin_stats_register(&read_stats, rf->rf_name);
    if (rf->stats == NULL) {
        free_userdata(&rf->rf_udata);
        free(rf->rf_name);
        free(rf->stats);
        free(rf);
        return -1;
    }

    int status = plugin_insert_read(rf);
    if (status != 0) {
        plugin_stats_remove(&read_stats, rf->stats);
        free_userdata(&rf->rf_udata);
        free(rf->rf_name);
        free(rf->stats);
        free(rf);
        return status;
    }

    return status;
}

int plugin_unregister_read(const char *name)
{
    if (name == NULL)
        return -ENOENT;

    pthread_mutex_lock(&read_lock);

    if (read_list == NULL) {
        pthread_mutex_unlock(&read_lock);
        return -ENOENT;
    }

    llentry_t *le = llist_search(read_list, name);
    if (le == NULL) {
        pthread_mutex_unlock(&read_lock);
        WARNING("plugin_unregister_read: No such read function: %s", name);
        return -ENOENT;
    }

    llist_remove(read_list, le);

    read_func_t *rf = le->value;
    assert(rf != NULL);
    rf->rf_type = RF_REMOVE;

    pthread_mutex_unlock(&read_lock);

    llentry_destroy(le);

    DEBUG("plugin_unregister_read: Marked '%s' for removal.", name);

    return 0;
}

/* Read function called when the '-T' command line argument is given. */
int plugin_read_all_once(void)
{
    if (read_heap == NULL) {
        NOTICE("No read-functions are registered.");
        return 0;
    }

    int return_status = 0;
    while (true) {
        read_func_t *rf = c_heap_get_root(read_heap);
        if (rf == NULL)
            break;

        if (rf->rf_type == RF_REMOVE) {
            plugin_stats_remove(&read_stats, rf->stats);
            rf->stats = NULL;
            free(rf->rf_name);
            destroy_callback((void *)rf);
            continue;
        }

        plugin_ctx_t old_ctx = plugin_set_ctx(rf->rf_ctx);

        int status = 0;
        if (rf->rf_type == RF_SIMPLE) {
            plugin_init_cb callback = rf->rf_init_cb;
            status = (*callback)();
        } else {
            plugin_read_cb callback = rf->rf_read_cb;
            status = (*callback)(&rf->rf_udata);
        }

        plugin_set_ctx(old_ctx);

        if (status != 0) {
            NOTICE("read-function of plugin '%s' failed.", rf->rf_name);
            return_status = -1;
        }

        plugin_stats_remove(&read_stats, rf->stats);
        rf->stats = NULL;
        free(rf->rf_name);
        destroy_callback((void *)rf);
    }

    return return_status;
}

strlist_t *plugin_get_readers(void)
{
    pthread_mutex_lock(&read_lock);
    strlist_t *sl = list_callbacks(&read_list);
    pthread_mutex_unlock(&read_lock);
    return sl;
}

int plugin_init_read(void)
{
    max_read_interval = global_option_get_time("max-read-interval", DEFAULT_MAX_READ_INTERVAL);

    /* Start read-threads */
    if (read_heap != NULL) {
        long num = global_option_get_long("read-threads", DEFAULT_READ_THREADS);
        if (num != -1)
            start_read_threads((size_t)num);
    }

    return 0;
}

void plugin_read_stats(metric_family_t *fams)
{
    plugin_stats_read(&read_stats,
                      &fams[FAM_NCOLLECTD_PLUGIN_READ_CPU_USER],
                      &fams[FAM_NCOLLECTD_PLUGIN_READ_CPU_SYSTEM],
                      &fams[FAM_NCOLLECTD_PLUGIN_READ_TIME_SECONDS],
                      &fams[FAM_NCOLLECTD_PLUGIN_READ_CALLS],
                      &fams[FAM_NCOLLECTD_PLUGIN_READ_FAILURES]);
}
