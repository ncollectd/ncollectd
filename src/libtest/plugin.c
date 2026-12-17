// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (C) 2013-2015 Florian octo Forster
// SPDX-FileContributor: Florian octo Forster <octo at collectd.org>

#include "plugin.h"

#include "libutils/common.h"
#include "libmetric/metric.h"
#include "libmetric/label_set.h"

static int (*g_config_cb)(config_item_t *);
static plugin_init_cb g_init_cb;
static plugin_write_cb g_write_cb;
static plugin_flush_cb g_flush_cb;
static cdtime_t g_flush_interval;
static cdtime_t g_flush_timeout;
static user_data_t g_write_ud;

typedef struct {
    char *group;
    char *name;
    int (*simple_cb)(void);
    int (*complex_cb)(user_data_t *);
    user_data_t ud;
} test_read_cb_t;

static test_read_cb_t *g_read_cbs;
static size_t g_read_cbs_num;
static int (*g_shutdown_cb)(void);
static plugin_notification_cb g_notification_cb;
static user_data_t g_notification_ud;
static plugin_log_cb g_log_cb;
static user_data_t g_log_ud;

static char *g_procpath;
static char *g_syspath;

#define TEST_DEFAULT_CTX { .interval = { .interval = TIME_T_TO_CDTIME_T_STATIC(10) } }
extern plugin_ctx_t mock_context;

char *hostname_g = "localhost.localdomain";

void plugin_test_metrics_reset(void);
int plugin_test_metrics_cmp(const char *filename);

void plugin_set_dir(__attribute__((unused)) const char *dir)
{
    /* nop */
}

int plugin_load(__attribute__((unused)) const char *name, __attribute__((unused)) bool global)
{
    return 0;
}

bool plugin_is_loaded(__attribute__((unused)) const char *name)
{
    return false;
}

int plugin_register_config(__attribute__((unused)) const char *name,
                           int (*callback)(config_item_t *))
{
    g_config_cb = callback;
    return 0;
}

int plugin_unregister_config(__attribute__((unused)) char const *name)
{
    g_config_cb = NULL;
    return 0;
}

int plugin_register_init(__attribute__((unused)) const char *name,
                         plugin_init_cb callback)
{
    g_init_cb = callback;
    return 0;
}

int plugin_unregister_init(__attribute__((unused)) char const *name)
{
    g_init_cb = NULL;
    return 0;
}

static void test_read_cb_free_ud(user_data_t const *ud)
{
    if ((ud != NULL) && (ud->free_func != NULL))
        ud->free_func(ud->data);
}

static void test_read_cb_remove(size_t idx)
{
    test_read_cb_t *rcb = &g_read_cbs[idx];

    free(rcb->group);
    free(rcb->name);
    test_read_cb_free_ud(&rcb->ud);

    g_read_cbs_num--;
    memmove(&g_read_cbs[idx], &g_read_cbs[idx + 1],
            sizeof(*g_read_cbs) * (g_read_cbs_num - idx));

    if (g_read_cbs_num == 0) {
        free(g_read_cbs);
        g_read_cbs = NULL;
    }
}

static int test_read_cb_add(const char *group, const char *name, int (*simple_cb)(void),
                            int (*complex_cb)(user_data_t *), user_data_t const *ud)
{
    char *full_name = NULL;
    if ((group != NULL) && (name != NULL)) {
        size_t len = strlen(group) + strlen(name) + 2;
        full_name = malloc(len);
        if (full_name != NULL)
            ssnprintf(full_name, len, "%s/%s", group, name);
    } else if ((group != NULL) || (name != NULL)) {
        full_name = strdup(group != NULL ? group : name);
    } else {
        test_read_cb_free_ud(ud);
        return EINVAL;
    }

    if (full_name == NULL) {
        test_read_cb_free_ud(ud);
        return ENOMEM;
    }

    for (size_t i = 0; i < g_read_cbs_num; i++) {
        if (strcmp(g_read_cbs[i].name, full_name) == 0) {
            fprintf(stderr, "The read function '%s' is already registered.\n", full_name);
            free(full_name);
            test_read_cb_free_ud(ud);
            return EINVAL;
        }
    }

    char *group_copy = NULL;
    if (group != NULL) {
        group_copy = strdup(group);
        if (group_copy == NULL) {
            free(full_name);
            test_read_cb_free_ud(ud);
            return ENOMEM;
        }
    }

    test_read_cb_t *tmp = realloc(g_read_cbs, sizeof(*g_read_cbs) * (g_read_cbs_num + 1));
    if (tmp == NULL) {
        free(group_copy);
        free(full_name);
        test_read_cb_free_ud(ud);
        return ENOMEM;
    }
    g_read_cbs = tmp;

    test_read_cb_t *rcb = &g_read_cbs[g_read_cbs_num];
    memset(rcb, 0, sizeof(*rcb));
    rcb->group = group_copy;
    rcb->name = full_name;
    rcb->simple_cb = simple_cb;
    rcb->complex_cb = complex_cb;
    if (ud != NULL)
        rcb->ud = *ud;
    g_read_cbs_num++;

    return 0;
}

static void test_read_cb_reset(bool complex_only)
{
    size_t i = 0;
    while (i < g_read_cbs_num) {
        if (complex_only && (g_read_cbs[i].complex_cb == NULL)) {
            i++;
            continue;
        }
        test_read_cb_remove(i);
    }
}

int plugin_register_read(const char *name, int (*callback)(void))
{
    return test_read_cb_add(NULL, name, callback, NULL, NULL);
}

int plugin_unregister_read(char const *name)
{
    if (name == NULL)
        return -ENOENT;

    for (size_t i = 0; i < g_read_cbs_num; i++) {
        if (strcmp(g_read_cbs[i].name, name) == 0) {
            test_read_cb_remove(i);
            return 0;
        }
    }

    return -ENOENT;
}

int plugin_register_write(__attribute__((unused)) const char *group,
                          __attribute__((unused)) const char *name,
                          plugin_write_cb write_cb,
                          plugin_flush_cb flush_cb, cdtime_t flush_interval, cdtime_t flush_timeout,
                          user_data_t const *ud)
{
    g_write_cb = write_cb;
    g_flush_cb = flush_cb;
    g_flush_interval = flush_interval;
    g_flush_timeout = flush_timeout;
    if (ud == NULL)
        memset(&g_write_ud, 0, sizeof(g_write_ud));
    else
        memcpy(&g_write_ud, ud, sizeof(g_write_ud));
    return 0;
}

int plugin_unregister_write(__attribute__((unused)) char const *name)
{
    g_write_cb = NULL;
    g_flush_cb = NULL;
    g_flush_interval = 0;
    g_flush_timeout = 0;
    if (g_write_ud.free_func != NULL)
        g_write_ud.free_func(g_write_ud.data);
    memset(&g_write_ud, 0, sizeof(g_write_ud));
    return 0;
}

int plugin_register_complex_read(const char *group, const char *name,
                                 int (*callback)(user_data_t *),
                                 __attribute__((unused)) const plugin_interval_t *interval,
                                 user_data_t const *user_data)
{
    if (group == NULL) {
        test_read_cb_free_ud(user_data);
        return EINVAL;
    }

    return test_read_cb_add(group, name, NULL, callback, user_data);
}

int plugin_unregister_read_group(char const *group)
{
    if (group == NULL)
        return -ENOENT;

    bool found = false;
    size_t i = 0;
    while (i < g_read_cbs_num) {
        if ((g_read_cbs[i].group != NULL) && (strcmp(g_read_cbs[i].group, group) == 0)) {
            test_read_cb_remove(i);
            found = true;
            continue;
        }
        i++;
    }

    return found ? 0 : -ENOENT;
}

int plugin_register_shutdown(__attribute__((unused)) const char *name, int (*callback)(void))
{
    g_shutdown_cb = callback;
    return 0;
}

int plugin_unregister_shutdown(__attribute__((unused)) char const *name)
{
    g_shutdown_cb = NULL;
    return 0;
}

int plugin_register_notification(__attribute__((unused)) const char *group,
                                 __attribute__((unused)) const char *name,
                                 plugin_notification_cb callback, user_data_t const *user_data)
{
    g_notification_cb = callback;
    if (user_data == NULL)
        memset(&g_notification_ud, 0, sizeof(g_notification_ud));
    else
        memcpy(&g_notification_ud, user_data, sizeof(g_notification_ud));
    return 0;
}

int plugin_unregister_notification(__attribute__((unused)) char const *name)
{
    g_notification_cb = NULL;
    if (g_notification_ud.free_func != NULL)
        g_notification_ud.free_func(g_notification_ud.data);
    memset(&g_notification_ud, 0, sizeof(g_notification_ud));
    return 0;
}

int plugin_register_log(__attribute__((unused)) const char *name,
                        __attribute__((unused)) const char *group,
                        plugin_log_cb callback, user_data_t const *user_data)
{
    g_log_cb = callback;
    if (user_data == NULL)
        memset(&g_log_ud, 0, sizeof(g_log_ud));
    else
        memcpy(&g_log_ud, user_data, sizeof(g_log_ud));
    return 0;
}

int plugin_unregister_log(__attribute__((unused)) char const *name)
{
    g_log_cb = NULL;
    if (g_log_ud.free_func != NULL)
        g_log_ud.free_func(g_log_ud.data);
    memset(&g_log_ud, 0, sizeof(g_log_ud));
    return 0;
}

struct plugin_filter_s;
typedef struct plugin_filter_s plugin_filter_t;

int plugin_filter_configure(__attribute__((unused)) const config_item_t *ci,
                            __attribute__((unused)) plugin_filter_t **filter)
{
    return 0;
}

void plugin_filter_free(__attribute__((unused)) plugin_filter_t *filter)
{

}

int plugin_dispatch_notification(__attribute__((unused)) const notification_t *notif)
{
    return 0;
}

char *plugin_procpath(const char *path)
{
    const char *procpath = g_procpath != NULL ? g_procpath : "/proc";

    if (path == NULL)
        return strdup(procpath);

    size_t len = strlen(procpath) + strlen(path) + 2;
    char *rpath = malloc (len);
    if (rpath == NULL)
        return NULL;

    ssnprintf(rpath, len, "%s/%s", procpath, path);
    return rpath;
}

char *plugin_syspath(const char *path)
{
    const char *syspath = g_syspath != NULL ? g_syspath : "/sys";

    if (path == NULL)
        return strdup(syspath);

    size_t len = strlen(syspath) + strlen(path) + 2;
    char *rpath = malloc (len);
    if (rpath == NULL)
        return NULL;

    ssnprintf(rpath, len, "%s/%s", syspath, path);
    return rpath;
}

int plugin_test_set_procpath(const char *path)
{
    char *copy = NULL;
    if (path != NULL) {
        copy = strdup(path);
        if (copy == NULL)
            return ENOMEM;
    }
    free(g_procpath);
    g_procpath = copy;
    return 0;
}

int plugin_test_set_syspath(const char *path)
{
    char *copy = NULL;
    if (path != NULL) {
        copy = strdup(path);
        if (copy == NULL)
            return ENOMEM;
    }
    free(g_syspath);
    g_syspath = copy;
    return 0;
}

int plugin_test_config(config_item_t *ci)
{
    if (g_config_cb == NULL)
        return 0;
    return g_config_cb(ci);
}

int plugin_test_init(void)
{
    if (g_init_cb == NULL)
        return 0;
    return g_init_cb();
}

int plugin_test_read(void)
{
    int ret = 0;

    for (size_t i = 0; i < g_read_cbs_num; i++) {
        test_read_cb_t *rcb = &g_read_cbs[i];
        int status = 0;
        if (rcb->simple_cb != NULL)
            status = rcb->simple_cb();
        else if (rcb->complex_cb != NULL)
            status = rcb->complex_cb(&rcb->ud);
        if (status != 0) {
            fprintf(stderr, "read-function '%s' failed.\n", rcb->name);
            ret = -1;
        }
    }

    return ret;
}

int plugin_test_write(metric_family_t const *fam)
{
    if (g_write_cb == NULL)
        return 0;
    return g_write_cb(fam, &g_write_ud);
}

int plugin_test_notification(const notification_t *n)
{
    if (g_notification_cb == NULL)
        return 0;
    return g_notification_cb(n, &g_notification_ud);
}

int plugin_test_shutdown(void)
{
    test_read_cb_reset(true);

    if (g_shutdown_cb == NULL)
        return 0;
    return g_shutdown_cb();
}

void plugin_test_reset(void)
{
    g_config_cb = NULL;
    g_init_cb = NULL;

    g_write_cb = NULL;
    g_flush_cb = NULL;
    g_flush_interval = 0;
    g_flush_timeout = 0;
    if (g_write_ud.free_func != NULL)
        g_write_ud.free_func(g_write_ud.data);
    memset(&g_write_ud, 0, sizeof(g_write_ud));

    test_read_cb_reset(false);

    g_shutdown_cb = NULL;

    g_notification_cb = NULL;
    if (g_notification_ud.free_func != NULL)
        g_notification_ud.free_func(g_notification_ud.data);
    memset(&g_notification_ud, 0, sizeof(g_notification_ud));

    g_log_cb = NULL;
    if (g_log_ud.free_func != NULL)
        g_log_ud.free_func(g_log_ud.data);
    memset(&g_log_ud, 0, sizeof(g_log_ud));

    free(g_procpath);
    g_procpath = NULL;
    free(g_syspath);
    g_syspath = NULL;

    mock_context = (plugin_ctx_t)TEST_DEFAULT_CTX;

    plugin_test_metrics_reset();
}

void plugin_log(int level, const char *file, int line, const char *func, const char *format, ...)
{
    char buffer[1024];
    va_list ap;

    va_start(ap, format);
    vsnprintf(buffer, sizeof(buffer), format, ap);
    va_end(ap);

    printf("plugin_log (%i, %s(%s:%d), \"%s\");\n", level, func, file, line, buffer);
}

void plugin_complain_log (int level, complain_t *c, const char *file, int line, const char *func,
                          const char *format, ...)
{
    char buffer[1024];
    va_list ap;

    cdtime_t now = cdtime();
    if ((c->last + c->interval) > now)
        return;
    c->last = now;
    c->interval *= 2;
    if (c->interval > TIME_T_TO_CDTIME_T(86400))
        c->interval = TIME_T_TO_CDTIME_T(86400);
    c->complained_once = true;

    va_start(ap, format);
    vsnprintf(buffer, sizeof(buffer), format, ap);
    va_end(ap);

    printf("plugin_log (%i, %s(%s:%d), \"%s\");\n", level, func, file, line, buffer);
}

void plugin_once_log (int level, complain_t *c, const char *file, int line, const char *func,
                      const char *format, ...)
{
    char buffer[1024];
    va_list ap;

    if (c->complained_once)
        return;
    c->complained_once = true;

    va_start(ap, format);
    vsnprintf(buffer, sizeof(buffer), format, ap);
    va_end(ap);

    printf("plugin_log (%i, %s(%s:%d), \"%s\");\n", level, func, file, line, buffer);
}

void plugin_release_log (int level, complain_t *c, const char *file, int line, const char *func,
                         const char *format, ...)
{
    char buffer[1024];
    va_list ap;

    if (c->interval == 0)
        return;
    c->interval = 0;
    c->complained_once = false;

    va_start(ap, format);
    vsnprintf(buffer, sizeof(buffer), format, ap);
    va_end(ap);

    printf("plugin_log (%i, %s(%s:%d), \"%s\");\n", level, func, file, line, buffer);
}

void daemon_log(int level, const char *file, int line, const char *func, const char *format, ...)
{
    char buffer[1024];
    va_list ap;

    va_start(ap, format);
    vsnprintf(buffer, sizeof(buffer), format, ap);
    va_end(ap);

    printf("daemon_log (%i, %s(%s:%d), \"%s\");\n", level, func, file, line, buffer);
}

void daemon_complain_log (int level, complain_t *c, const char *file, int line, const char *func,
                          const char *format, ...)
{
    char buffer[1024];
    va_list ap;

    cdtime_t now = cdtime();
    if ((c->last + c->interval) > now)
        return;
    c->last = now;
    c->interval *= 2;
    if (c->interval > TIME_T_TO_CDTIME_T(86400))
        c->interval = TIME_T_TO_CDTIME_T(86400);
    c->complained_once = true;

    va_start(ap, format);
    vsnprintf(buffer, sizeof(buffer), format, ap);
    va_end(ap);

    printf("daemon_log (%i, %s(%s:%d), \"%s\");\n", level, func, file, line, buffer);
}

void daemon_once_log (int level, complain_t *c, const char *file, int line, const char *func,
                      const char *format, ...)
{
    char buffer[1024];
    va_list ap;

    if (c->complained_once)
        return;
    c->complained_once = true;

    va_start(ap, format);
    vsnprintf(buffer, sizeof(buffer), format, ap);
    va_end(ap);

    printf("daemon_log (%i, %s(%s:%d), \"%s\");\n", level, func, file, line, buffer);
}

void daemon_release_log (int level, complain_t *c, const char *file, int line, const char *func,
                         const char *format, ...)
{
    char buffer[1024];
    va_list ap;

    if (c->interval == 0)
        return;
    c->interval = 0;
    c->complained_once = false;

    va_start(ap, format);
    vsnprintf(buffer, sizeof(buffer), format, ap);
    va_end(ap);

    printf("daemon_log (%i, %s(%s:%d), \"%s\");\n", level, func, file, line, buffer);
}

void plugin_init_ctx(void)
{
    /* nop */
}

plugin_ctx_t mock_context = TEST_DEFAULT_CTX;

plugin_ctx_t plugin_get_ctx(void)
{
    return mock_context;
}

plugin_ctx_t plugin_set_ctx(plugin_ctx_t ctx)
{
    plugin_ctx_t prev = mock_context;
    mock_context = ctx;
    return prev;
}

cdtime_t plugin_get_interval(void)
{
    return mock_context.interval.interval;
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

int plugin_thread_create(pthread_t *thread, void *(*start_routine)(void *), void *arg,
                         __attribute__((unused)) char const *name)
{
    return pthread_create(thread, NULL, start_routine, arg);
}

int plugin_register_match(__attribute__((unused)) const char *name,
                          __attribute__((unused)) plugin_match_proc_t proc)
{
    return 0;
}

void plugin_free_register_match(void)
{
}

int plugin_match_config(__attribute__((unused)) const config_item_t *ci,
                        __attribute__((unused)) plugin_match_t **plugin_match_list)
{
    return 0;
}

int plugin_match(__attribute__((unused)) plugin_match_t *plugin_match_list,
                 __attribute__((unused)) char *str)
{
    return 0;
}

void plugin_match_shutdown(__attribute__((unused)) plugin_match_t *plugin_match_list)
{
}

int plugin_match_dispatch(__attribute__((unused)) plugin_match_t *plugin_match_list, 
                          __attribute__((unused)) plugin_filter_t *filter,
                          __attribute__((unused)) label_set_t *labels, 
                          __attribute__((unused)) bool reset)
{
    return 0;
}

int plugin_match_metric_family_set_add(__attribute__((unused)) match_metric_family_set_t *set, 
                                       __attribute__((unused)) char *name,
                                       __attribute__((unused)) char *help,
                                       __attribute__((unused)) char *unit,
                                       __attribute__((unused)) match_metric_type_t type,
                                       __attribute__((unused)) label_set_t *labels,
                                       __attribute__((unused)) char const *svalue,
                                       __attribute__((unused)) cdtime_t t)
{
    return 0;
}

int cf_util_get_match_metric_type(__attribute__((unused)) const config_item_t *ci,
                                  __attribute__((unused)) match_metric_type_t *type)
{
    return 0;
}

int plugin_test_do_read(char *proc_path, char *sys_path, config_item_t *ci, char *expect)
{
    int status = 0;
    bool do_shutdown = false;

    if (proc_path != NULL) {
        status = plugin_test_set_procpath(proc_path);
        if (status != 0) {
            fprintf(stderr, "plugin_test_set_procpath failed.\n");
            goto error;
        }
    }

    if (sys_path != NULL) {
        status = plugin_test_set_syspath(sys_path);
        if (status != 0) {
            fprintf(stderr, "plugin_test_set_syspath failed.\n");
            goto error;
        }
    }

    do_shutdown = true;

    if (ci != NULL) {
        status = plugin_test_config(ci);
        if (status != 0) {
            fprintf(stderr, "plugin_test_config  failed.\n");
            goto error;
        }
    }

    status = plugin_test_init();
    if (status != 0) {
        fprintf(stderr, "plugin_test_init failed.\n");
        goto error;
    }

    status = plugin_test_read();
    if (status != 0) {
        fprintf(stderr, "plugin_test_read failed.\n");
        goto error;
    }

    do_shutdown = false;

    status = plugin_test_shutdown();
    if (status != 0) {
        fprintf(stderr, "plugin_test_shutdown failed.\n");
        goto error;
    }

    if (expect != NULL) {
        status = plugin_test_metrics_cmp(expect);
        if (status != 0) {
            fprintf(stderr, "plugin_test_metrics_cmp failed.\n");
            goto error;
        }
    }

    plugin_test_metrics_reset();

    return 0;

error:
    if (do_shutdown)
        plugin_test_shutdown();
    plugin_test_metrics_reset();
    return -1;
}
