/* SPDX-License-Identifier: GPL-2.0-only OR MIT                         */
/* SPDX-FileCopyrightText: Copyright (C) 2005-2011 Florian octo Forster */
/* SPDX-FileContributor: Florian octo Forster <octo at collectd.org>    */

#pragma once

#include "ncollectd.h"

#include "libmetric/metric.h"
#include "libconfig/config.h"
#include "libutils/time.h"
#include "libmdb/mdb.h"

typedef struct {
    char *path;
    char *group;
    int perms;
    bool delete;
    unsigned int threads;
} cf_control_socket_t;

/* Maximum number of threads of the control socket server. */
#define CONTROL_SOCKET_THREADS_MAX 64

typedef enum {
    CF_QUEUE_MEMORY,
    CF_QUEUE_JOURNAL
} cf_queue_type_t;

typedef enum {
    CF_QUEUE_SYNC_NONE,
    CF_QUEUE_SYNC_PERIODIC,
    CF_QUEUE_SYNC_ALWAYS
} cf_queue_sync_t;

typedef enum {
    CF_QUEUE_COMPRESS_NONE,
    CF_QUEUE_COMPRESS_LZ4
} cf_queue_compress_t;

typedef struct {
    cf_queue_type_t type;
    bool defined;
    struct {
        long limit_high;
        long limit_low;
    } memory;
    struct {
        char *path;
        uint64_t max_size;
        cdtime_t max_age;
        uint64_t segment_size;
        cf_queue_sync_t sync;
        cf_queue_compress_t compress;
    } journal;
} cf_queue_t;

void cf_unregister_all(void);
/*
 * DESCRIPTION
 *  Remove a registered plugin from the internal data structures.
 *
 * PARAMETERS
 *  `type'      Name of the plugin (must be the same as passed to
 *              `plugin_register'
 */
void cf_unregister(const char *type);

/*
 * DESCRIPTION
 *  `cf_register' is called by plugins that wish to receive config keys. The
 *  plugin will then receive all keys it registered for if they're found in a
 *  `<Plugin $type>' section.
 *
 * PARAMETERS
 *  `type'      Name of the plugin (must be the same as passed to
 *              `plugin_register'
 *  `callback'  Pointer to the callback function. The callback must return zero
 *              upon success, a value smaller than zero if it doesn't know how
 *              to handle the `key' passed to it (the first argument) or a
 *              value greater than zero if it knows how to handle the key but
 *              failed.
 *  `keys'      Array of key values this plugin wished to receive. The last
 *              element must be a NULL-pointer.
 *  `keys_num'  Number of elements in the array (not counting the last NULL-
 *              pointer.
 *
 * NOTES
 *  Registering the same `type' more than once does not replace the previous
 *  record: only the first registered callback for `type' will be called.
 */

int cf_register(const char *type, int (*callback)(config_item_t *));

/*
 * DESCRIPTION
 *  `cf_read' reads the config file `filename' and dispatches the read
 *  information to functions/variables. Most important: Is calls `plugin_load'
 *  to load specific plugins, depending on the current mode of operation.
 *
 * PARAMETERS
 *  `filename'  An additional filename to look for. This function calls
 *              `lc_process' which already searches many standard locations..
 *              If set to NULL will use the `CONFIGFILE' define.
 *
 * RETURN VALUE
 *  Returns zero upon success and non-zero otherwise. A error-message will have
 *  been printed in this case.
 */
config_item_t * cf_read(const char *filename);

int cf_config_globals(config_item_t *conf);

int cf_config_plugins(config_item_t *conf);

int global_option_set(const char *option, const char *value, bool from_cli);
const char *global_option_get(const char *option);
long global_option_get_long(const char *option, long default_value);

cdtime_t global_option_get_time(char const *option, cdtime_t default_value);

cdtime_t cf_get_default_interval(void);

/* The global interval with its options. */
struct plugin_interval_s cf_get_default_plugin_interval(void);

int global_option_get_cpumap(const char *name);

cf_control_socket_t *global_option_get_control_socket(void);

cf_queue_t *global_option_get_metric_queue(void);

cf_queue_t *global_option_get_notification_queue(void);

/* The options of the database of the daemon, the ones of the "database"
 * block: they are given to mdb_config before mdb_init. */
mdb_config_t *global_option_get_database(void);

void global_options_init (void);

void global_options_free (void);
