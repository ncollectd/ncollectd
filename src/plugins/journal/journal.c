// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"

#include <stdatomic.h>

#include <systemd/sd-journal.h>

typedef struct {
    char *name;
    char *unit;
    char *namespace;
    char *path;
    char *cursor;
    label_set_t labels;
    sd_journal *journal;
    plugin_filter_t *filter;
    plugin_match_t *matches;
    pthread_t thread_id;
    pthread_mutex_t lock;
    bool thread_created;
    atomic_bool thread_running;
} journal_t;

#define JOURNAL_REOPEN_DELAY 10

static size_t journal_get_data(sd_journal *j, char *label,
                                              char *prefix, size_t prefix_len,
                                              char *buffer, size_t buffer_len)
{
    const char *data = NULL;
    size_t data_len = 0;

    int status = sd_journal_get_data(j, label, (const void **)&data, &data_len);
    if (status != 0)
        return 0;

    if ((buffer_len == 0) || (data_len < prefix_len) || (memcmp(prefix, data, prefix_len) != 0))
        return 0;
    data += prefix_len;
    data_len -= prefix_len;

    if (data_len > (buffer_len - 1))
        data_len = buffer_len - 1;
    memcpy(buffer, data, data_len);
    buffer[data_len] = '\0';

    return data_len;
}

static int journal_open(journal_t *ctx)
{
    int status = 0;

    if (ctx->namespace != NULL) {
#ifdef HAVE_SD_JOURNAL_OPEN_NAMESPACE
        status = sd_journal_open_namespace(&ctx->journal, ctx->namespace, 0);
#else
        status = -1;
#endif
    } else if (ctx->path != NULL) {
        status = sd_journal_open_directory(&ctx->journal, ctx->path, 0);
    } else {
        status = sd_journal_open(&ctx->journal, SD_JOURNAL_LOCAL_ONLY);
    }

    if (status != 0) {
        PLUGIN_ERROR("Failed to open journal: %s.", STRERROR(-status));
        ctx->journal = NULL;
        return -1;
    }

    if (ctx->unit != NULL) {
        char filter[256];
        ssnprintf(filter, sizeof(filter), "_SYSTEMD_UNIT=%s", ctx->unit);
        sd_journal_add_match(ctx->journal, filter, 0);
    }

    /* After a reopen continue after the last read entry. */
    if (ctx->cursor != NULL) {
        status = sd_journal_seek_cursor(ctx->journal, ctx->cursor);
        if (status >= 0) {
            sd_journal_next(ctx->journal);
            return 0;
        }
        PLUGIN_WARNING("Failed to seek to the last read entry of the journal.");
    }

    status = sd_journal_seek_tail(ctx->journal);
    if (status != 0)
        PLUGIN_WARNING("Failed to seek to the tail of the journal.");

    sd_journal_previous(ctx->journal);

    return 0;
}

static void *journal_thread_read(void *data)
{
    journal_t *ctx = data;

    while (ctx->thread_running) {
        if (ctx->journal == NULL) {
            if (journal_open(ctx) != 0) {
                /* Retry later. */
                for (int i = 0; (i < JOURNAL_REOPEN_DELAY) && ctx->thread_running; i++)
                    sleep(1);
                continue;
            }
        }

        int status = sd_journal_next(ctx->journal);
        if (status == 0) {
            status = sd_journal_wait(ctx->journal, (uint64_t) 1000000);
            if (status < 0) {
                PLUGIN_ERROR("Failed to wait for changes: %s, reopening the journal.",
                             STRERROR(-status));
                sd_journal_close(ctx->journal);
                ctx->journal = NULL;
                for (int i = 0; (i < JOURNAL_REOPEN_DELAY) && ctx->thread_running; i++)
                    sleep(1);
            }
            continue;
        }

        if (status < 0) {
            PLUGIN_ERROR("Failed to read the next message in the journal: %s, reopening it.",
                         STRERROR(-status));
            sd_journal_close(ctx->journal);
            ctx->journal = NULL;
            for (int i = 0; (i < JOURNAL_REOPEN_DELAY) && ctx->thread_running; i++)
                sleep(1);
            continue;
        }

        char *cursor = NULL;
        if (sd_journal_get_cursor(ctx->journal, &cursor) >= 0) {
            free(ctx->cursor);
            ctx->cursor = cursor;
        }

        char message[1024];
        size_t message_len = journal_get_data(ctx->journal, "MESSAGE",
                                                      "MESSAGE=", strlen("MESSAGE="),
                                                       message, sizeof(message));
        if (message_len == 0)
            continue;

        pthread_mutex_lock(&ctx->lock);
        status = plugin_match(ctx->matches, message);
        pthread_mutex_unlock(&ctx->lock);
        if (status != 0)
            PLUGIN_WARNING("plugin_match failed.");
    }

    pthread_exit(NULL);
}

static int journal_read(user_data_t *ud)
{
    journal_t *ctx = ud->data;

    /* The thread is created here and not in the config callback because
     * the threads do not survive the fork() when the daemon is daemonized. */
    if (!ctx->thread_created) {
        /* Set the flag before starting the thread, otherwise a shutdown
         * racing with the thread startup would be overwritten by it. */
        ctx->thread_running = true;
        int status = plugin_thread_create(&ctx->thread_id, journal_thread_read, ctx, "journal");
        if (status != 0) {
            ctx->thread_running = false;
            PLUGIN_ERROR("pthread_create() failed: %s", STRERROR(status));
            return -1;
        }
        ctx->thread_created = true;
    }

    pthread_mutex_lock(&ctx->lock);

    plugin_match_dispatch(ctx->matches, ctx->filter, &ctx->labels, true);

    pthread_mutex_unlock(&ctx->lock);

    return 0;
}

static void journal_free(void *arg)
{
    journal_t *journal  = arg;

    if (journal == NULL)
        return;

    if (journal->thread_created) {
        atomic_store(&journal->thread_running, false);
        int status = pthread_join(journal->thread_id, NULL);
        if (status != 0)
            PLUGIN_ERROR("pthread_join failed: %s", STRERROR(status));
        journal->thread_created = false;
    }

    pthread_mutex_destroy(&journal->lock);

    free(journal->name);
    free(journal->unit);
    free(journal->namespace);
    free(journal->path);
    free(journal->cursor);

    label_set_reset(&journal->labels);

    if (journal->journal != NULL)
        sd_journal_close(journal->journal);

    if (journal->matches != NULL)
        plugin_match_shutdown(journal->matches);

    plugin_filter_free(journal->filter);

    free(journal);
}

static int journal_config_instance(config_item_t *ci)
{
    plugin_interval_t interval = {0};

    char *name= NULL;
    int status = cf_util_get_string(ci, &name);
    if (status != 0)
        return status;

    journal_t *journal  = calloc(1, sizeof(*journal));
    if (journal == NULL) {
        PLUGIN_ERROR("calloc failed.");
        free(name);
        return -1;
    }
    journal->name = name;

    pthread_mutex_init(&journal->lock, NULL);

    for (int i = 0; i < ci->children_num; ++i) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("unit", child->key) == 0) {
            status = cf_util_get_string(child, &journal->unit);
        } else if (strcasecmp("namespace", child->key) == 0) {
#ifdef HAVE_SD_JOURNAL_OPEN_NAMESPACE
            status = cf_util_get_string(child, &journal->namespace);
#else
	    PLUGIN_ERROR("The option namespace is not supported in this version of systemd.");
	    status = -1;
#endif
        } else if (strcasecmp("path", child->key) == 0) {
            status = cf_util_get_string(child, &journal->path);
        } else if (strcasecmp("interval", child->key) == 0) {
            status = cf_util_get_interval(child, &interval);
        } else if (strcasecmp("label", child->key) == 0) {
            status = cf_util_get_label(child, &journal->labels);
        } else if (strcasecmp("match", child->key) == 0) {
            status = plugin_match_config(child, &journal->matches);
        } else if (strcasecmp(child->key, "filter") == 0) {
            status = plugin_filter_configure(child, &journal->filter);
        } else {
            PLUGIN_ERROR("Option '%s' in %s:%d is not allowed.",
                          child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status == 0) {
        if (journal->matches == NULL) {
            PLUGIN_ERROR("No (valid) 'match' block ");
            status = -1;
        }
    }

    if (status != 0) {
        journal_free(journal);
        return -1;
    }

    label_set_add(&journal->labels, true, "instance", journal->name);

    return plugin_register_complex_read("journal", name, journal_read, &interval,
                                        &(user_data_t){.data=journal, .free_func=journal_free});
}

static int journal_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; ++i) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("instance", child->key) == 0) {
            status = journal_config_instance(child);
        } else {
            PLUGIN_ERROR("The configuration option '%s' in %s:%d is not allowed here.",
                         child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            return -1;
    }

    return 0;
}

void module_register(void)
{
    plugin_register_config("journal", journal_config);
}
