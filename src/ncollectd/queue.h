/* SPDX-License-Identifier: GPL-2.0-only OR MIT                         */
/* SPDX-FileCopyrightText: Copyright (C) 2005-2014 Florian octo Forster */
/* SPDX-FileContributor: Florian octo Forster <octo at collectd.org>    */
/* SPDX-FileContributor: Sebastian Harl <sh at tokkee.org>              */
/* SPDX-FileContributor: Manoj Srivastava <srivasta at google.com>      */

#pragma once

#include <stdatomic.h>

struct queue_elem_s;
typedef struct queue_elem_s queue_elem_t;
struct queue_elem_s {
    char *plugin;
    plugin_ctx_t ctx;
    long ref_count;
    queue_elem_t *next;
};

struct queue_thread_s;
typedef struct queue_thread_s queue_thread_t;
struct queue_thread_s {
    char *name;
    atomic_bool loop;
    /* The thread has been created and it has to be joined. */
    bool started;
    void *(*start_routine)(void *);
    void *arg;
    pthread_t thread;
    queue_elem_t *head;
    long queue_length;
    queue_thread_t *next;
};

typedef struct {
    char *kind;
    long limit_high;
    long limit_low;
    uint64_t dropped;
    queue_elem_t *tail;
    void (*free_elem_cb)(void *);
    void (*free_thread_cb)(void *);
    c_complain_t complaint;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    /* queue_thread_start_all() has been called: the threads appended from
     * now on are started when they are appended. */
    bool started;
    queue_thread_t *threads;
} queue_t;

queue_t *queue_new(char *kind);

void queue_free(queue_t *queue);

int queue_ref_single(queue_t *queue, queue_elem_t *elem, long dir);

int queue_enqueue(queue_t *queue, const char *plugin, queue_elem_t *ins_head);

queue_elem_t *queue_dequeue(queue_t *queue, queue_thread_t *writer, cdtime_t abstime);

long queue_length(queue_t *queue);

uint64_t queue_dropped(queue_t *queue);

strlist_t *queue_get_threads(queue_t *queue);

/* The threads are not created when they are appended while the configuration
 * is read: the daemon can fork() after it, and the child of a fork() only has
 * the thread that called it. They are created by queue_thread_start_all(),
 * which must be called after the fork(). A thread appended after that call
 * is created by queue_thread_append() itself. */
int queue_thread_append(queue_t *queue, queue_thread_t *thread, char *name,
                                        void *(*start_routine)(void *), void *arg);

/* Creates the threads that have been appended and not started. The ones that
 * cannot be created are removed from the queue and freed, and the status of
 * the last failure is returned. */
int queue_thread_start_all(queue_t *queue);

int queue_thread_stop(queue_t *queue, const char *name);
