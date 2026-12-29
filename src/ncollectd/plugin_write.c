// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (C) 2005-2014 Florian octo Forster
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Florian octo Forster <octo at collectd.org>
// SPDX-FileContributor: Sebastian Harl <sh at tokkee.org>
// SPDX-FileContributor: Manoj Srivastava <srivasta at google.com>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

 #define _GNU_SOURCE

#include "ncollectd.h"
#include "globals.h"
#include "configfile.h"
#include "plugin_internal.h"
#include "plugin_stats.h"
#include "filter.h"
#include "libutils/avltree.h"
#include "libutils/common.h"
#include "libutils/time.h"
#include "libutils/complain.h"
#include "libmdb/mdb.h"
#include "queue.h"
#include "journal.h"

#include <stdatomic.h>
#include <sys/resource.h>

typedef struct {
    queue_elem_t super;
    metric_family_t *fam;
} write_queue_elem_t;

typedef struct {
    queue_thread_t super;
    plugin_stats_entry_t *stats;
    plugin_write_cb write_cb;
    plugin_flush_cb flush_cb;
    cdtime_t flush_interval;
    cdtime_t flush_timeout;
    user_data_t ud;
} write_queue_thread_t;

static queue_t *write_queue;

typedef struct {
    char *plugin;
    metric_family_t *fam;
} write_journal_elem_t;

typedef struct {
    journal_thread_t super;
    plugin_stats_entry_t *stats;
    plugin_write_cb write_cb;
    plugin_flush_cb flush_cb;
    cdtime_t flush_interval;
    cdtime_t flush_timeout;
    user_data_t ud;
    journal_ctx_t *journal;
} write_journal_thread_t;

static journal_t *write_journal;
static journal_ctx_t *write_journal_writer;

static atomic_ullong metrics_dispatched;

static plugin_stats_t write_stats = {
    .entries = NULL,
    .lock = PTHREAD_MUTEX_INITIALIZER
};

static plugin_filter_t *pre_cache_filter;
static plugin_filter_t *post_cache_filter;

static bool test_mode;

extern mdb_t *mdb;

enum {
    WRITE_METRIC_FAMILY_NAME_ID = 0x10,
    WRITE_PLUGIN_NAME_ID        = 0x20
};

static int plugin_write_pack(buf_t *buf, metric_family_t *fam, const char *plugin_name)
{
    size_t begin = 0;
    int status = pack_block_begin(buf, &begin);

    status |= pack_id(buf, WRITE_METRIC_FAMILY_NAME_ID);
    status |= metric_family_pack(buf, fam);

    if (plugin_name != NULL)
        status |= pack_string(buf, WRITE_PLUGIN_NAME_ID, plugin_name);

    status |= pack_block_end(buf, begin);
    return status;
}

static int plugin_write_unpack(rbuf_t *rbuf, write_journal_elem_t *elem)
{
    rbuf_t srbuf = {0};
    int status = unpack_block(rbuf, &srbuf);
    if (status != 0) {
        return -1;
    }

    while (true) {
        uint8_t id = 0;

        status |= unpack_id(&srbuf, &id);

        switch (id & 0xf0) {
        case WRITE_METRIC_FAMILY_NAME_ID:
            elem->fam = metric_family_unpack(&srbuf);
            break;
        case WRITE_PLUGIN_NAME_ID:
            status |= unpack_string(&srbuf, id, &elem->plugin);
            break;
        }

        if (status != 0)
            break;

        if (rbuf_remain(&srbuf) == 0)
            break;
    }

    if (status != 0) {
        free(elem->plugin);
        metric_family_free(elem->fam);
        return -1;
    }

    unpack_avance_block(rbuf, &srbuf);

    return 0;
}

static void write_queue_elem_free(void *arg)
{
    write_queue_elem_t *elem = arg;

    if (elem == NULL)
        return;

    metric_family_free(elem->fam);

    free(elem);
}

static void write_queue_thread_free(void *arg)
{
    write_queue_thread_t *writer = arg;
    if (writer == NULL)
        return;

    plugin_stats_remove(&write_stats, writer->stats);

    /* The thread releases the user data when it ends, but not if it was
     * never started. */
    free_userdata(&writer->ud);

    free(writer);
}

static void write_journal_thread_free(void *arg)
{
    write_journal_thread_t *writer = arg;
    if (writer == NULL)
        return;

    plugin_stats_remove(&write_stats, writer->stats);

    /* The thread releases the user data when it ends, but not if it was
     * never started. */
    free_userdata(&writer->ud);

    if (writer->journal != NULL)
        journal_ctx_close(writer->journal);

    free(writer);
}

static int plugin_write_fam(plugin_stats_entry_t *stats,
                            plugin_write_cb write_cb, user_data_t *ud, metric_family_t *fam)
{
    if (fam == NULL)
        return 0;

#ifdef HAVE_RUSAGE_THREAD
    struct rusage usage_start = {0};
    getrusage(RUSAGE_THREAD, &usage_start);
#endif

    cdtime_t start = cdtime();
    int status = write_cb(fam, ud);
    cdtime_t end = cdtime();

    cdtime_t diff = end - start;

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

    plugin_stats_add(stats, cpu_user_time, cpu_sys_time, diff, status);

    return status;
}

static size_t plugin_write_journal_read(write_journal_thread_t *writer)
{

    journal_id_t begin = {0};
    journal_id_t end = {0};

    size_t reads = 0;

    int count = journal_ctx_read_interval(writer->journal, &begin, &end);
    if (count > 0) {
        for (int i = 0; i < count; i++, JOURNAL_ID_ADVANCE(&begin)) {
            end = begin;
            journal_message_t m;
            if (journal_ctx_read_message(writer->journal, &begin, &m) == 0) {
                write_journal_elem_t elem = {0};
                rbuf_t rbuf = {0};
                rbuf_init(&rbuf, m.mess, m.mess_len);
                int status = plugin_write_unpack(&rbuf, &elem);
                if (status == 0) {
                    if ((elem.plugin == NULL) ||
                        (strcasecmp(elem.plugin, writer->super.name) == 0))
                    plugin_write_fam(writer->stats, writer->write_cb,
                                     &writer->ud, elem.fam);

                    free(elem.plugin);
                    metric_family_free(elem.fam);
                }
                reads++;
            }

        }

        journal_ctx_read_checkpoint(writer->journal, &end);
    }

    return reads;
}

static void *plugin_write_journal_thread(void *args)
{
    write_journal_thread_t *writer = args;

    DEBUG("start: '%s'", writer->super.name);
    cdtime_t next_flush = 0;

    plugin_ctx_t ctx = {
        .name = (char *)writer->super.name,
    };
    plugin_set_ctx(ctx);

    while (writer->super.loop) {
        if (writer->flush_cb != NULL)
            next_flush = cdtime() + writer->flush_interval;

        pthread_mutex_lock(&write_journal->lock);
        /* 'loop' is cleared under this lock by journal_thread_stop(). */
        if (writer->super.loop) {
            if (writer->flush_cb != NULL) {
                pthread_cond_timedwait(&write_journal->cond, &write_journal->lock,
                                       &CDTIME_T_TO_TIMESPEC(next_flush));
            } else {
                pthread_cond_wait(&write_journal->cond, &write_journal->lock);
            }
        }
        pthread_mutex_unlock(&write_journal->lock);

        int no_data = 0;
        do {
            int reads = plugin_write_journal_read(writer);
            no_data = reads == 0 ? no_data + 1 : 0;
        } while (no_data <= 1);

        if (writer->flush_cb != NULL) {
            cdtime_t now = cdtime();
            if (now >= next_flush) {
                writer->flush_cb(writer->flush_timeout, &writer->ud);
                next_flush = now + writer->flush_interval;
            }
        }
    }

    DEBUG("%s: teardown", writer->super.name);

    /* Cleanup before leaving */
    free_userdata(&writer->ud);
    writer->ud.data = NULL;
    writer->ud.free_func = NULL;

    pthread_exit(NULL);

    return NULL;
}

static void *plugin_write_queue_thread(void *args)
{
    write_queue_thread_t *writer = args;

    DEBUG("start '%s'", writer->super.name);
    cdtime_t next_flush = 0;

    while (writer->super.loop) {
        if (writer->flush_cb != NULL)
            next_flush = cdtime() + writer->flush_interval;

        write_queue_elem_t *elem = (write_queue_elem_t *)queue_dequeue(write_queue,
                                                                       (queue_thread_t*)writer,
                                                                       next_flush);
        if (elem != NULL) {
            DEBUG("%s: de-queue %p (remaining queue length: %ld)",
                  writer->super.name, (void *)elem, writer->super.queue_length);

            /* Should elem be written to all plugins or this plugin in particular? */
            if ((elem->super.plugin == NULL) ||
                (strcasecmp(elem->super.plugin, writer->super.name) == 0)) {

                plugin_ctx_t ctx = elem->super.ctx;
                ctx.name = (char *)writer->super.name;
                plugin_set_ctx(ctx);

                plugin_write_fam(writer->stats, writer->write_cb,
                                 &writer->ud, elem->fam);
            }

            /* Free the element if it is not referenced by another queue or thread. */
            queue_ref_single(write_queue, (queue_elem_t *)elem, -1);
        }

        if (writer->flush_cb != NULL) {
            cdtime_t now = cdtime();
            if (now >= next_flush) {
                writer->flush_cb(writer->flush_timeout, &writer->ud);
                next_flush = now + writer->flush_interval;
            }
        }
    }

    DEBUG("%s: teardown", writer->super.name);

    /* Cleanup before leaving */
    free_userdata(&writer->ud);
    writer->ud.data = NULL;
    writer->ud.free_func = NULL;

    pthread_exit(NULL);

    return NULL;
}

#define METRIC_FAMILY_LIST_STACK_SIZE 256

/* The families of a dispatch are inserted together in the database: with
 * its storage in disk they are one record of its WAL, and not one for every
 * family. They are added to the batch of the dispatch of this thread when
 * they have passed the filters, and inserted when the dispatch ends. */
static _Thread_local mdb_family_batch_t *dispatch_batch;

/* The lists of the read function that this thread is running, and the
 * number of dispatches that it has done in this read. */
static _Thread_local plugin_read_lists_t *read_lists;
static _Thread_local size_t read_lists_pos;

void plugin_read_lists_begin(plugin_read_lists_t *lists)
{
    read_lists = lists;
    read_lists_pos = 0;
}

void plugin_read_lists_end(void)
{
    read_lists = NULL;
    read_lists_pos = 0;
}

void plugin_read_lists_free(plugin_read_lists_t *lists)
{
    if (lists == NULL)
        return;

    for (size_t i = 0; i < lists->num; i++) {
        if (mdb != NULL)
            mdb_list_free(mdb, lists->lists[i]);
    }
    sfree(&lists->lists);
    lists->num = 0;
}

/* Where the list of this dispatch is kept: NULL if it is not one of a read
 * function, or if there is no memory. */
static mdb_list_t **plugin_dispatch_list(void)
{
    if (read_lists == NULL)
        return NULL;

    size_t pos = read_lists_pos++;
    if (pos >= read_lists->num) {
        mdb_list_t **lists = realloc(read_lists->lists, (pos + 1) * sizeof(*lists));
        if (lists == NULL)
            return NULL;
        for (size_t i = read_lists->num; i <= pos; i++)
            lists[i] = NULL;
        read_lists->lists = lists;
        read_lists->num = pos + 1;
    }

    return &read_lists->lists[pos];
}

static int plugin_dispatch_metric_internal_post(metric_family_t *fam)
{
    /* Update the value cache */
    if (dispatch_batch != NULL)
        mdb_family_batch_add(dispatch_batch, fam);
    else
        mdb_insert_metric_family(mdb, fam);

    if (post_cache_filter != NULL) {
        metric_family_t *fams[METRIC_FAMILY_LIST_STACK_SIZE];
        metric_family_list_t faml = METRIC_FAMILY_LIST_CREATE();

        size_t faml_size = fam->metric.num + 1;
        if (faml_size > METRIC_FAMILY_LIST_STACK_SIZE) {
            metric_family_list_alloc(&faml, faml_size);
        } else {
            faml = METRIC_FAMILY_LIST_CREATE_STATIC(fams, METRIC_FAMILY_LIST_STACK_SIZE);
        }

        if (metric_family_list_append(&faml, fam) == 0) {
            int status = filter_process(post_cache_filter, &faml);
            if (status < 0)
                WARNING("Running the post-cache chain failed with status %d.", status);
        } else {
            ERROR("Failed to add metric family to list.");
            metric_family_free(fam);
        }

        metric_family_list_reset(&faml);
    } else {
        plugin_write(NULL, fam, false);
    }

    return 0;
}

static int plugin_dispatch_metric_internal(metric_family_t *fam)
{
    if (fam == NULL)
        return EINVAL;

    if (pre_cache_filter != NULL) {
        metric_family_t *fams[METRIC_FAMILY_LIST_STACK_SIZE];
        metric_family_list_t faml = METRIC_FAMILY_LIST_CREATE();
        size_t faml_size = fam->metric.num + 1;
        if (faml_size > METRIC_FAMILY_LIST_STACK_SIZE) {
            metric_family_list_alloc(&faml, faml_size);
        } else {
            faml = METRIC_FAMILY_LIST_CREATE_STATIC(fams, METRIC_FAMILY_LIST_STACK_SIZE);
        }

        if (metric_family_list_append(&faml, fam) == 0) {
            int status = filter_process(pre_cache_filter, &faml);
            if (status < 0) {
                WARNING("Running the pre-cache chain failed with status %d.", status);
            } else if (status == FILTER_RESULT_STOP) {
                metric_family_list_reset(&faml);
                return 0;
            }

            for (size_t i = 0; i < faml.pos; i++) {
                plugin_dispatch_metric_internal_post(faml.ptr[i]);
                faml.ptr[i] = NULL;
            }
        } else {
            ERROR("Failed to add metric family to list.");
            metric_family_free(fam);
        }

        metric_family_list_reset(&faml);
    } else {
        plugin_dispatch_metric_internal_post(fam);
    }

    return 0;
}

static int plugin_dispatch_metric_internal_filtered(metric_family_t *fam, plugin_filter_t *filter)
{
    if (fam == NULL)
        return EINVAL;

    if (filter != NULL) {
        metric_family_t *fams[METRIC_FAMILY_LIST_STACK_SIZE];
        metric_family_list_t faml = METRIC_FAMILY_LIST_CREATE();
        size_t faml_size = fam->metric.num + 1;
        if (faml_size > METRIC_FAMILY_LIST_STACK_SIZE) {
            metric_family_list_alloc(&faml, faml_size);
        } else {
            faml = METRIC_FAMILY_LIST_CREATE_STATIC(fams, METRIC_FAMILY_LIST_STACK_SIZE);
        }

        if (metric_family_list_append(&faml, fam) == 0) {
            int status = filter_process(filter, &faml);
            if (status < 0) {
                WARNING("Running the filter chain failed with status %d.", status);
            } else if (status == FILTER_RESULT_STOP) {
                metric_family_list_reset(&faml);
                return 0;
            }

            for (size_t i = 0; i < faml.pos; i++) {
                plugin_dispatch_metric_internal(faml.ptr[i]);
                faml.ptr[i] = NULL;
            }
        } else {
            ERROR("Failed to add metric family to list.");
            metric_family_free(fam);
        }

        metric_family_list_reset(&faml);
    } else {
        plugin_dispatch_metric_internal(fam);
    }

    return 0;
}

int plugin_dispatch_metric_family_array_filtered(metric_family_t *fams, size_t size,
                                                 plugin_filter_t *filter, cdtime_t time)
{
    if ((fams == NULL) || (size == 0))
        return EINVAL;

    if (mdb == NULL) {
        for (size_t i=0; i < size; i++) {
            metric_family_metric_reset(&fams[i]);
        }
        ERROR("Metrics have been discarded because MDB has not yet been initialized.");
        return 0;
    }

    if (time == 0)
        time = cdtime();
    cdtime_t interval = plugin_get_interval();

    plugin_ctx_t ctx = plugin_get_ctx();
    time = plugin_align_timestamp(&ctx, time);

    /* a filter can dispatch more families: they are of another batch */
    mdb_family_batch_t batch;
    mdb_family_batch_t *outer = dispatch_batch;
    mdb_list_t **list = outer == NULL ? plugin_dispatch_list() : NULL;
    mdb_family_batch_init(mdb, &batch);
    dispatch_batch = &batch;

    for (size_t i=0; i < size; i++) {
        metric_family_t *fam = &fams[i];

        if (fam->metric.num == 0)
            continue;

        if (fam->name == NULL) {
            metric_family_metric_reset(fam);
            continue;
        }

        metric_list_t ml = fam->metric;
        fam->metric = (metric_list_t){0};
        metric_family_t *fam_copy = metric_family_clone(fam);
        if (fam_copy == NULL) {
            int status = errno;
            ERROR("metric_family_clone failed: %s", STRERROR(status));
            fam->metric = ml;
            metric_family_metric_reset(fam);
            continue;
        }

        fam_copy->metric = ml;

        for (size_t j = 0; j < fam_copy->metric.num; j++) {
            if (fam_copy->metric.ptr[j].time == 0)
                fam_copy->metric.ptr[j].time = time;
            if (fam_copy->metric.ptr[j].interval == 0)
                fam_copy->metric.ptr[j].interval = interval;

            label_set_add_set(&fam_copy->metric.ptr[j].label, false, labels_g);
        }

        int status = 0;
        if (filter != NULL)
            status = plugin_dispatch_metric_internal_filtered(fam_copy, filter);
        else
            status = plugin_dispatch_metric_internal(fam_copy);

        if (status != 0) {
            ERROR("plugin_dispatch_metric_internal failed with status %i (%s).",
                   status, STRERROR(status));
        }
    }

    dispatch_batch = outer;
    mdb_family_batch_insert(&batch, list, NULL);

    return 0;
}

int plugin_register_write_journal(char *full_name, plugin_stats_entry_t *stats,
                                  plugin_write_cb write_cb, plugin_flush_cb flush_cb,
                                  cdtime_t flush_interval, cdtime_t flush_timeout,
                                  user_data_t const *ud)
{
    write_journal_thread_t *writer = calloc(1, sizeof(*writer));
    if (writer == NULL) {
        ERROR("calloc failed.");
        return -1;
    }

    writer->stats = stats;

    writer->write_cb = write_cb;
    writer->flush_cb = flush_cb;
    if (flush_interval == 0)
        writer->flush_interval = plugin_get_interval();
    else
        writer->flush_interval = flush_interval;
    writer->flush_timeout = flush_timeout;

    if (ud == NULL) {
        writer->ud = (user_data_t){ .data = NULL, .free_func = NULL };
    } else {
        writer->ud = *ud;
    }

    journal_ctx_add_subscriber(write_journal_writer, full_name, JOURNAL_END);

    writer->journal = journal_get_reader(write_journal, full_name);
    if (writer->journal == NULL) {
        ERROR("cannot create new journal context.");
        free(writer);
        return -1;
    }

    /* The subscriber and its reader exist from now on, so what is written to
     * the journal before the thread is started is not lost. */
    int status = journal_thread_append(write_journal, (journal_thread_t *)writer,
                                       full_name, plugin_write_journal_thread, (void *)writer);
    if (status != 0) {
        journal_ctx_close(writer->journal);
        free(writer);
        return -1;
    }

    return 0;
}

int plugin_register_write_queue(char *full_name, plugin_stats_entry_t *stats,
                                plugin_write_cb write_cb, plugin_flush_cb flush_cb,
                                cdtime_t flush_interval, cdtime_t flush_timeout,
                                user_data_t const *ud)
{
    write_queue_thread_t *writer = calloc(1, sizeof(*writer));
    if (writer == NULL) {
        ERROR("calloc failed.");
        return -1;
    }

    writer->stats = stats;

    writer->write_cb = write_cb;
    writer->flush_cb = flush_cb;
    if (flush_interval == 0)
        writer->flush_interval = plugin_get_interval();
    else
        writer->flush_interval = flush_interval;
    writer->flush_timeout = flush_timeout;

    if (ud == NULL) {
        writer->ud = (user_data_t){ .data = NULL, .free_func = NULL };
    } else {
        writer->ud = *ud;
    }

    int status = queue_thread_append(write_queue, (queue_thread_t *)writer,
                                     full_name, plugin_write_queue_thread, (void *)writer);
    if (status != 0) {
        free(writer);
        return -1;
    }

    return 0;
}

int plugin_register_write(const char *group, const char *name, plugin_write_cb write_cb,
                          plugin_flush_cb flush_cb, cdtime_t flush_interval, cdtime_t flush_timeout,
                          user_data_t const *ud)
{
    if (group == NULL) {
        ERROR("group name is NULL.");
        free_userdata(ud);
        return EINVAL;
    }

    char *full_name = plugin_full_name(group, name);
    if (full_name == NULL) {
        free_userdata(ud);
        return ENOMEM;
    }

    plugin_stats_entry_t *stats = plugin_stats_register(&write_stats, full_name);
    if (stats == NULL) {
        ERROR("calloc failed.");
        free_userdata(ud);
        free(full_name);
        return ENOMEM;
    }

    int status = 0;

    if (write_queue != NULL) {
        status = plugin_register_write_queue(full_name, stats, write_cb, flush_cb,
                                             flush_interval, flush_timeout, ud);
    } else if (write_journal != NULL) {
        status = plugin_register_write_journal(full_name, stats, write_cb, flush_cb,
                                               flush_interval, flush_timeout, ud);
    }

    if (status != 0) {
        plugin_stats_remove(&write_stats, stats);
        free_userdata(ud);
        free(full_name);
        return -1;
    }

    return 0;
}

strlist_t *plugin_get_writers(void)
{
    if (write_queue != NULL)
        return queue_get_threads(write_queue);
    if (write_journal != NULL)
        return journal_get_threads(write_journal);
    /* No plugin has been registered: the list is empty. */
    return strlist_alloc(0);
}

int plugin_unregister_write(const char *name)
{
    if (write_queue != NULL)
        return queue_thread_stop(write_queue, name);
    if (write_journal != NULL)
        return journal_thread_stop(write_journal, name);
    return 0;
}

int plugin_write(const char *plugin, metric_family_t *fam, bool clone)
{
    if (fam == NULL)
        return EINVAL;

    if (write_queue != NULL) {
        metric_family_t *fam_copy = fam;
        if (clone) {
            fam_copy = metric_family_clone(fam);
            if (fam_copy == NULL) {
              int status = errno;
              ERROR("metric_family_clone failed: %s", STRERROR(status));
              return status;
            }
        }

        write_queue_elem_t *elem = calloc(1, sizeof(*elem));
        if (elem == NULL) {
            metric_family_free(fam_copy);
            return ENOMEM;
        }

        elem->fam = fam_copy;

        atomic_fetch_add(&metrics_dispatched, (unsigned long long)fam_copy->metric.num);

        return queue_enqueue(write_queue, plugin, (queue_elem_t *)elem);
    } else if (write_journal != NULL) {
        if (write_journal_writer != NULL) {
            buf_t buf = BUF_CREATE;
            buf_resize(&buf, 4096);
            int status = plugin_write_pack(&buf, fam, plugin);
            if (status != 0) {
                ERROR("cannot serialize metric family '%s'", fam->name);
                buf_destroy(&buf);
                if (!clone)
                    metric_family_free(fam);
                return status;
            }

            if (journal_ctx_write(write_journal_writer, buf.ptr, buf_len(&buf)) == 0) {
                atomic_fetch_add(&metrics_dispatched, (unsigned long long)fam->metric.num);
            } else {
                ERROR("cannot write metric family '%s' to the journal.", fam->name);
            }

            pthread_mutex_lock(&write_journal->lock);
            pthread_cond_broadcast(&write_journal->cond);
            pthread_mutex_unlock(&write_journal->lock);

            buf_destroy(&buf);

            if (!clone)
                metric_family_free(fam);
        } else if (!clone) {
            metric_family_free(fam);
        }
    } else if (!clone) {
        /* No queue nor journal (e.g. test mode): nothing to write to. */
        metric_family_free(fam);
    }

    return 0;
}

/* periodic maps to JOURNAL_ALMOST_SAFE, which for now does not sync either. */
static journal_safety_t cf_queue_sync_to_safety(cf_queue_sync_t sync)
{
    switch (sync) {
    case CF_QUEUE_SYNC_NONE:
        return JOURNAL_UNSAFE;
    case CF_QUEUE_SYNC_ALWAYS:
        return JOURNAL_SAFE;
    case CF_QUEUE_SYNC_PERIODIC:
    default:
        return JOURNAL_ALMOST_SAFE;
    }
}

int plugin_config_write(void)
{
    char const *filter_name = global_option_get("pre-cache-filter");
    pre_cache_filter = filter_global_get_by_name(filter_name);

    filter_name = global_option_get("post-cache-filter");
    post_cache_filter = filter_global_get_by_name(filter_name);

    cf_queue_t *metric_queue = global_option_get_metric_queue();

    if (metric_queue->type == CF_QUEUE_MEMORY) {
        write_queue = queue_new("metrics");
        if (write_queue == NULL) {
            ERROR("cannot alloc queue");
            return -1;
        }
        write_queue->limit_high = metric_queue->memory.limit_high;
        write_queue->limit_low = metric_queue->memory.limit_low;
        write_queue->free_elem_cb = write_queue_elem_free;
        write_queue->free_thread_cb = write_queue_thread_free; //FIXME ->
    } else {
        if (!test_mode) {
            write_journal = journal_new(metric_queue->journal.path);
            if (write_journal == NULL) {
                ERROR("cannot open journal '%s'.", metric_queue->journal.path);
                return -1;
            }

            journal_config_compress(write_journal,
                                    metric_queue->journal.compress == CF_QUEUE_COMPRESS_LZ4
                                    ? JOURNAL_COMPRESSION_LZ4 : JOURNAL_COMPRESSION_NULL);
            journal_config_safety(write_journal, cf_queue_sync_to_safety(metric_queue->journal.sync));
            journal_config_max_size(write_journal, metric_queue->journal.max_size);
            journal_config_max_age(write_journal, metric_queue->journal.max_age);
            journal_config_segment_size(write_journal, metric_queue->journal.segment_size);

            write_journal->free_thread_cb = write_journal_thread_free;

            if ((journal_init(write_journal) != 0) &&
                (write_journal->last_error != JOURNAL_ERR_CREATE_EXISTS)) {
                ERROR("cannot initialize journal '%s'.", metric_queue->journal.path);
                return -1;
            }

            write_journal_writer = journal_get_writer(write_journal);
            if (write_journal_writer == NULL) {
                ERROR("cannot open journal '%s' for writting.", metric_queue->journal.path);
                return -1;
            }

            buf_t buf = BUF_CREATE;
            buf_resize(&buf, 4096);
            int status = plugin_write_pack(&buf, NULL, NULL);
            if (status != 0) {
                ERROR("cannot serialize NULL metric family.");
                buf_destroy(&buf);
                return -1;
            }

            journal_ctx_write(write_journal_writer, buf.ptr, buf_len(&buf));

            buf_destroy(&buf);
        }
    }


    return 0;
}

/* The threads of the write callbacks registered while the configuration was
 * read are started here, after the daemon has forked. */
int plugin_init_write(void)
{
    if (write_queue != NULL)
        return queue_thread_start_all(write_queue);

    if (write_journal != NULL)
        return journal_thread_start_all(write_journal);

    return 0;
}

void plugin_shutdown_write(void)
{
    pre_cache_filter = NULL;
    post_cache_filter = NULL;

    filter_global_free();

    plugin_unregister_write(NULL);

    if (write_journal != NULL) {
        if (write_journal_writer != NULL) {
            journal_ctx_close(write_journal_writer);
            write_journal_writer = NULL;
        }

        journal_close(write_journal);
        write_journal = NULL;
    }
}

void plugin_write_stats(metric_family_t *fams)
{
    if (write_queue != NULL) {
        long length = queue_length(write_queue);
        metric_family_append(&fams[FAM_NCOLLECTD_WRITE_QUEUE_LENGTH],
                             VALUE_GAUGE(length), NULL, NULL);
        uint64_t dropped = queue_dropped(write_queue);
        metric_family_append(&fams[FAM_NCOLLECTD_WRITE_QUEUE_DROPPED],
                             VALUE_COUNTER(dropped), NULL, NULL);
    }

    unsigned long long dispatched = atomic_load(&metrics_dispatched);
    metric_family_append(&fams[FAM_NCOLLECTD_METRICS_DISPATCHED],
                         VALUE_COUNTER(dispatched), NULL, NULL);


    plugin_stats_read(&write_stats, &fams[FAM_NCOLLECTD_PLUGIN_WRITE_CPU_USER],
                                    &fams[FAM_NCOLLECTD_PLUGIN_WRITE_CPU_SYSTEM],
                                    &fams[FAM_NCOLLECTD_PLUGIN_WRITE_TIME_SECONDS],
                                    &fams[FAM_NCOLLECTD_PLUGIN_WRITE_CALLS],
                                    &fams[FAM_NCOLLECTD_PLUGIN_WRITE_FAILURES]);
}

void plugin_write_test_mode(bool mode)
{
    test_mode = mode;
}
