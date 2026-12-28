// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2007-2010 Florian octo Forster
// SPDX-FileCopyrightText: Copyright (C) 2007-2009 Sebastian Harl
// SPDX-FileCopyrightText: Copyright (C) 2008 Peter Holik
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Florian octo Forster <octo at collectd.org>
// SPDX-FileContributor: Sebastian Harl <sh at tokkee.org>
// SPDX-FileContributor: Peter Holik <peter at holik.at>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#define _DEFAULT_SOURCE
#define _BSD_SOURCE /* For setgroups */

/* _GNU_SOURCE is needed in Linux to use execvpe */
#define _GNU_SOURCE

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/dtoa.h"
#include "libutils/exec.h"
#include "libmetric/parser.h"

#include <poll.h>

#ifdef HAVE_SYS_CAPABILITY_H
#include <sys/capability.h>
#endif

typedef struct {
    char *instance;
    cexec_t exec;
    plugin_interval_t interval;
    char *metric_prefix;
    label_set_t labels;
    plugin_filter_t *filter;
    metric_parser_t *mp;
    pid_t pid;
    bool running;
    bool shutting_down;
    bool env_initialized;
    bool thread_started;
    pthread_t thread;
    pthread_mutex_t lock;
} program_t;

static void *exec_read_one(void *arg)
{
    program_t *pm = (program_t *)arg;

    char buffer[4096];
    char buffer_err[4096];
    char *pbuffer = buffer;
    char *pbuffer_err = buffer_err;
    bool discard = false;

    int fd, fd_err;
    int status = exec_fork_child(&pm->exec, false, NULL, &fd, &fd_err);
    if (status < 0) {
        /* Reset the "running" flag */
        pthread_mutex_lock(&pm->lock);
        pm->running = false;
        pthread_mutex_unlock(&pm->lock);
        pthread_exit((void *)1);
    }
    if (status == 0) {
        PLUGIN_ERROR("exec_fork_child returned an invalid pid.");
        close(fd);
        if (fd_err >= 0)
            close(fd_err);
        pthread_mutex_lock(&pm->lock);
        pm->running = false;
        pthread_mutex_unlock(&pm->lock);
        pthread_exit((void *)1);
    }

    pid_t pid = status;

    pthread_mutex_lock(&pm->lock);
    pm->pid = pid;
    if (pm->shutting_down) {
        kill(pm->pid, SIGTERM);
        PLUGIN_INFO("Sent SIGTERM to %d", (int)pm->pid);
    }
    pthread_mutex_unlock(&pm->lock);

    struct pollfd fds[2] = {{0}};
    fds[0].fd = fd;
    fds[0].events = POLLIN;
    fds[1].fd = fd_err;
    fds[1].events = POLLIN;

    cdtime_t last_dispatch = cdtime();
    cdtime_t last_read = cdtime();
    cdtime_t timeout = pm->interval.interval/2;
    int poll_timeout = (CDTIME_T_TO_MS(timeout) > INT_MAX) ? INT_MAX
                                                            : (int)CDTIME_T_TO_MS(timeout);

    while (true) {
        status = poll(fds, STATIC_ARRAY_SIZE(fds), poll_timeout);
        if (status < 0) {
            if ((errno == EINTR) || (errno == EAGAIN))
                continue;
            break;
        }

        cdtime_t now = cdtime();

        if (status == 0) { /* timeout */
            if ((now - last_dispatch) > pm->interval.interval) {
                if (metric_parser_size(pm->mp) > 0) {
                    PLUGIN_WARNING("There are metrics pending to be dispatched. Missing '#EOF'?");
                    metric_parser_dispatch(pm->mp, plugin_dispatch_metric_family_filtered,
                                                   pm->filter, 0);
                    metric_parser_reset(pm->mp);
                    last_dispatch = now;
                }
            }
            continue;
        }

        if (((now - last_dispatch) > pm->interval.interval) && ((now - last_read) > pm->interval.interval/2)) {
            if (metric_parser_size(pm->mp) > 0) {
                PLUGIN_WARNING("There are metrics pending to be dispatched. Missing '#EOF'?");
                metric_parser_dispatch(pm->mp, plugin_dispatch_metric_family_filtered,
                                               pm->filter, 0);
                metric_parser_reset(pm->mp);
                last_dispatch = now;
            }
        }

        if (fds[0].revents & (POLLIN | POLLHUP)) {
            if ((size_t)(pbuffer - buffer) >= (sizeof(buffer) - 1)) {
                /* The buffer is full without a newline: discard the line. */
                PLUGIN_WARNING("Line too long from '%s', discarding it.", pm->exec.exec);
                pbuffer = buffer;
                discard = true;
            }

            int len = read(fd, pbuffer, sizeof(buffer) - 1 - (pbuffer - buffer));
            if (len < 0) {
                if (errno == EAGAIN || errno == EINTR)
                    continue;
                break;
            } else if (len == 0) {
                break; /* We've reached EOF */
            }

            last_read = now;

            pbuffer[len] = '\0';

            len += pbuffer - buffer;
            pbuffer = buffer;

            char *pnl;
            while ((pnl = strchr(pbuffer, '\n'))) {
                *pnl = '\0';
                if (discard) {
                    /* Skip the remainder of the discarded line. */
                    discard = false;
                    pbuffer = ++pnl;
                    continue;
                }

                if ((pnl > pbuffer) && (*(pnl - 1) == '\r'))
                    *(pnl - 1) = '\0';

                status = metric_parse_line(pm->mp, pbuffer);
                if (status < 0) {
                    PLUGIN_WARNING("Cannot parse line: '%s'.", pbuffer);
                } else if (status == 1) { // #EOF FIXME
                    metric_parser_dispatch(pm->mp, plugin_dispatch_metric_family_filtered,
                                                   pm->filter, 0);
                    metric_parser_reset(pm->mp);
                    last_dispatch = now;
                }

                pbuffer = ++pnl;
            }

            /* not completely read ? */
            if (discard) {
                pbuffer = buffer;
            } else if (pbuffer - buffer < len) {
                len -= pbuffer - buffer;
                memmove(buffer, pbuffer, len);
                pbuffer = buffer + len;
            } else {
                pbuffer = buffer;
            }
        } else if (fds[0].revents & (POLLERR | POLLNVAL)) {
            PLUGIN_ERROR("Failed to read pipe from '%s'.", pm->exec.exec);
            break;
        } else if (fds[1].revents & (POLLIN | POLLHUP)) {
            if ((size_t)(pbuffer_err - buffer_err) >= (sizeof(buffer_err) - 1)) {
                /* The buffer is full without a newline: log what we have. */
                *pbuffer_err = '\0';
                PLUGIN_ERROR("exec_read_one: error = %s", buffer_err);
                pbuffer_err = buffer_err;
            }

            int len = read(fd_err, pbuffer_err,
                                   sizeof(buffer_err) - 1 - (pbuffer_err - buffer_err));

            if (len < 0) {
                if (errno == EAGAIN || errno == EINTR)
                    continue;
                break;
            } else if (len == 0) {
                /* We've reached EOF */
                if (pbuffer_err > buffer_err) {
                    *pbuffer_err = '\0';
                    if (*(pbuffer_err - 1) == '\r')
                        *(pbuffer_err - 1) = '\0';
                    PLUGIN_ERROR("exec_read_one: error = %s", buffer_err);
                    pbuffer_err = buffer_err;
                }
                PLUGIN_DEBUG("Program '%s' has closed STDERR.", pm->exec.exec);

                /* Clean up file descriptor */
                if (fd_err >= 0)
                    close(fd_err);
                fd_err = -1;
                fds[1].fd = -1;
                fds[1].events = 0;
                continue;
            }

            pbuffer_err[len] = '\0';

            len += pbuffer_err - buffer_err;
            pbuffer_err = buffer_err;

            char *pnl;
            while ((pnl = strchr(pbuffer_err, '\n'))) {
                *pnl = '\0';
                if ((pnl > pbuffer_err) && (*(pnl - 1) == '\r'))
                    *(pnl - 1) = '\0';

                PLUGIN_ERROR("exec_read_one: error = %s", pbuffer_err);

                pbuffer_err = ++pnl;
            }
            /* not completely read ? */
            if (pbuffer_err - buffer_err < len) {
                len -= pbuffer_err - buffer_err;
                memmove(buffer_err, pbuffer_err, len);
                pbuffer_err = buffer_err + len;
            } else {
                pbuffer_err = buffer_err;
            }
        } else if (fds[1].revents & (POLLERR | POLLNVAL)) {
            PLUGIN_WARNING("Ignoring STDERR for program '%s'.", pm->exec.exec);
            /* Clean up file descriptor */
            if ((fds[1].revents & POLLNVAL) == 0) {
                if (fd_err >= 0)
                    close(fd_err);
                fd_err = -1;
            }
            fds[1].fd = -1;
            fds[1].events = 0;
        }
    }

    /* Parse the last line if it does not end with a newline. */
    if (!discard && (pbuffer > buffer)) {
        *pbuffer = '\0';
        if (*(pbuffer - 1) == '\r')
            *(pbuffer - 1) = '\0';
        if (metric_parse_line(pm->mp, buffer) < 0)
            PLUGIN_WARNING("Cannot parse line: '%s'.", buffer);
    }

    if (pbuffer_err > buffer_err) {
        *pbuffer_err = '\0';
        if (*(pbuffer_err - 1) == '\r')
            *(pbuffer_err - 1) = '\0';
        PLUGIN_ERROR("exec_read_one: error = %s", buffer_err);
        pbuffer_err = buffer_err;
    }

    metric_parser_dispatch(pm->mp, plugin_dispatch_metric_family_filtered, pm->filter, 0);
    metric_parser_reset(pm->mp);

    /* Close the pipes before waiting for the child: if it is still running
       and writing it must not block forever on a pipe that nobody reads. */
    close(fd);
    if (fd_err >= 0)
        close(fd_err);

    PLUGIN_DEBUG("exec_read_one: Waiting for '%s' to exit.", pm->exec.exec);
    /* Wait for the child without reaping it, so the pid can not be reused
       while exec_free may still send a signal to it. */
    siginfo_t info;
    while (waitid(P_PID, pid, &info, WEXITED | WNOWAIT) < 0) {
        if (errno != EINTR) {
            PLUGIN_DEBUG("waitid failed: %s", STRERRNO);
            break;
        }
    }

    pthread_mutex_lock(&pm->lock);
    if (waitpid(pid, &status, 0) < 0) {
        PLUGIN_DEBUG("waitpid failed: %s", STRERRNO);
    }
    PLUGIN_DEBUG("Child %i exited with status %i.", (int)pid, status);
    pm->pid = 0;
    pm->running = false;
    pthread_mutex_unlock(&pm->lock);

    pthread_exit((void *)0);
    return NULL;
}

static int exec_read(user_data_t *user_data)
{
    program_t *pm = user_data->data;

    pthread_mutex_lock(&pm->lock);

    if (pm->running || pm->shutting_down) {
        pthread_mutex_unlock(&pm->lock);
        return 0;
    }

    if (!pm->env_initialized) {
        if (pm->interval.interval == 0)
            pm->interval.interval = plugin_get_interval();
        char interval[DTOA_MAX];
        dtoa(CDTIME_T_TO_DOUBLE(pm->interval.interval), interval, DTOA_MAX);
        if (cexec_append_env(&pm->exec, "NCOLLECTD_INTERVAL", interval) != 0) {
            pthread_mutex_unlock(&pm->lock);
            return -1;
        }
        pm->env_initialized = true;
    }

    /* Join the previous thread, it has already finished. */
    if (pm->thread_started) {
        pthread_join(pm->thread, NULL);
        pm->thread_started = false;
    }

    pm->running = true;
    pthread_mutex_unlock(&pm->lock);

    int status = plugin_thread_create(&pm->thread, exec_read_one, (void *)pm, "exec read");
    if (status == 0) {
        pm->thread_started = true;
    } else {
        PLUGIN_ERROR("plugin_thread_create failed.");
        pthread_mutex_lock(&pm->lock);
        pm->running = false;
        pthread_mutex_unlock(&pm->lock);
        return -1;
    }

    return 0;
}

static void exec_free(void *arg)
{
    program_t *pm = arg;

    if (pm == NULL)
        return;

    pthread_mutex_lock(&pm->lock);
    pm->shutting_down = true;
    if (pm->pid > 0) {
        kill(pm->pid, SIGTERM);
        PLUGIN_INFO("Sent SIGTERM to %d", (int)pm->pid);
    }
    pthread_mutex_unlock(&pm->lock);

    /* The reader thread reaps the child and uses pm, wait for it. */
    if (pm->thread_started) {
        pthread_join(pm->thread, NULL);
        pm->thread_started = false;
    }

    pthread_mutex_destroy(&pm->lock);

    free(pm->instance);

    exec_reset(&pm->exec);

    label_set_reset(&pm->labels);
    plugin_filter_free(pm->filter);

    free(pm->metric_prefix);

    metric_parser_free(pm->mp);

    free(pm);
}

static int exec_config_exec(config_item_t *ci)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        PLUGIN_ERROR("The 'instance' block in %s:%d needs exactly one string argument.",
                     cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    program_t *pm = calloc(1, sizeof(*pm));
    if (pm == NULL) {
        PLUGIN_ERROR("calloc failed.");
        return -1;
    }
    pthread_mutex_init(&pm->lock, NULL);

    int status = cf_util_get_string(ci, &pm->instance);
    if (status != 0) {
        PLUGIN_ERROR("Invalid instance name.");
        exec_free(pm);
        return -1;
    }

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("cmd", child->key) == 0) {
            free(pm->exec.exec);
            pm->exec.exec = NULL;
            if (pm->exec.argv != NULL) {
                for (size_t j = 0; pm->exec.argv[j] != NULL; j++)
                    free(pm->exec.argv[j]);
                free(pm->exec.argv);
                pm->exec.argv = NULL;
            }
            status = cf_util_exec_cmd(child, &pm->exec);
        } else if (strcasecmp("user", child->key) == 0) {
            status = cf_util_get_string(child, &pm->exec.user);
        } else if (strcasecmp("group", child->key) == 0) {
            status = cf_util_get_string(child, &pm->exec.group);
        } else if (strcasecmp("env", child->key) == 0) {
            status = cf_util_exec_append_env(child, &pm->exec);
        } else if (strcasecmp("interval", child->key) == 0) {
            status = cf_util_get_interval(child, &pm->interval);
        } else if (strcasecmp("label", child->key) == 0) {
            status = cf_util_get_label(child, &pm->labels);
        } else if (strcasecmp("metric-prefix", child->key) == 0) {
            status = cf_util_get_string(child, &pm->metric_prefix);
        } else if (strcasecmp("filter", child->key) == 0) {
            status = plugin_filter_configure(child, &pm->filter);
        } else {
            PLUGIN_ERROR("Option '%s' in %s:%d is not allowed.",
                          child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            break;
    }

    if ((status == 0) && (pm->exec.exec == NULL)) {
        PLUGIN_ERROR("Missing 'cmd' option in 'instance' block in %s:%d.",
                     cf_get_file(ci), cf_get_lineno(ci));
        status = -1;
    }

    if (status != 0) {
        exec_free(pm);
        return -1;
    }

    pm->mp = metric_parser_alloc(pm->metric_prefix, pm->labels.num > 0 ? &pm->labels : NULL);
    if (pm->mp == NULL) {
        PLUGIN_ERROR("Cannot alloc metric parser.");
        exec_free(pm);
        return -1;
    }

    if (pm->interval.interval != 0) {
        char interval[DTOA_MAX];
        dtoa(CDTIME_T_TO_DOUBLE(pm->interval.interval), interval, DTOA_MAX);
        if (cexec_append_env(&pm->exec, "NCOLLECTD_INTERVAL", interval) != 0) {
            exec_free(pm);
            return -1;
        }
        pm->env_initialized = true;
    }

    return plugin_register_complex_read("exec", pm->instance, exec_read, &pm->interval,
                                        &(user_data_t){.data = pm, .free_func = exec_free});
}

static int exec_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("instance", child->key) == 0) {
            status = exec_config_exec(child);
        } else {
            PLUGIN_ERROR("Option '%s' in %s:%d is not allowed.",
                          child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            return -1;
    }

    return 0;
}

static int exec_init(void)
{
#if defined(HAVE_SYS_CAPABILITY_H) && defined(CAP_SETUID) && defined(CAP_SETGID)
    if ((plugin_check_capability(CAP_SETUID) != 0) || (plugin_check_capability(CAP_SETGID) != 0)) {
        if (getuid() == 0)
            PLUGIN_WARNING("Running ncollectd as root, but the CAP_SETUID "
                           "or CAP_SETGID capabilities are missing. The plugin's read function "
                           "will probably fail. Is your init system dropping capabilities?");
        else
            PLUGIN_WARNING("ncollectd doesn't have the CAP_SETUID or "
                           "CAP_SETGID capabilities. If you don't want to run ncollectd as root, "
                           "try running \"setcap 'cap_setuid=ep cap_setgid=ep'\" on the "
                           "ncollectd binary.");
    }
#endif
    return 0;
}

void module_register(void)
{
    plugin_register_config("exec", exec_config);
    plugin_register_init("exec", exec_init);
}
