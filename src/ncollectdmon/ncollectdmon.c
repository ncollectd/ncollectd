// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (C) 2007  Sebastian Harl
// SPDX-FileContributor: Sebastian Harl <sh at tokkee.org>

#define _GNU_SOURCE

#include "config.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <syslog.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef PREFIX
#define PREFIX "/opt/" PACKAGE_NAME
#endif

#ifndef LOCALSTATEDIR
#define LOCALSTATEDIR PREFIX "/var"
#endif

#ifndef NCOLLECTDMON_PIDFILE
#define NCOLLECTDMON_PIDFILE LOCALSTATEDIR "/run/ncollectdmon.pid"
#endif

#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif

#ifndef NCOLLECTDMON_STOP_TIMEOUT
#define NCOLLECTDMON_STOP_TIMEOUT 60
#endif

#ifndef WCOREDUMP
#define WCOREDUMP(s) 0
#endif

static volatile sig_atomic_t loop;
static volatile sig_atomic_t restart;
static volatile sig_atomic_t stop_timeout;

static const char *pidfile;
static volatile sig_atomic_t ncollectd_pid;

__attribute__((noreturn)) static void exit_usage(const char *name, int status)
{
    fprintf((status == EXIT_SUCCESS) ? stdout : stderr,
            "Usage: %s <options> [-- <ncollectd options>]\n"
            "\nAvailable options:\n"
            "  -h         Display this help and exit.\n"
            "  -c <path>  Path to the ncollectd binary.\n"
            "  -P <file>  PID-file.\n"
            "\nFor <ncollectd options> see ncollectd.conf(5).\n"
            "\n" PACKAGE_NAME " " PACKAGE_VERSION "\n",
            name);
    exit(status);
}

static int pidfile_open(void)
{
    if (pidfile == NULL)
        pidfile = NCOLLECTDMON_PIDFILE;

    int fd = open(pidfile, O_WRONLY | O_CREAT | O_NOFOLLOW, 0644);
    if (fd < 0) {
        syslog(LOG_ERR, "Error: couldn't open PID-file (%s) for writing: %s",
                         pidfile, strerror(errno));
        return -1;
    }

    struct flock lock = {
        .l_type = F_WRLCK,
        .l_whence = SEEK_SET,
        .l_start = 0,
        .l_len = 0,
    };
    if (fcntl(fd, F_SETLK, &lock) != 0) {
        syslog(LOG_ERR, "Error: couldn't lock PID-file (%s), "
                        "is another instance running?: %s", pidfile, strerror(errno));
        close(fd);
        return -1;
    }

    /* Do not leak the descriptor (and the lock) to ncollectd. */
    fcntl(fd, F_SETFD, FD_CLOEXEC);

    return fd;
}

static int pidfile_write(int fd)
{
    if (ftruncate(fd, 0) != 0) {
        syslog(LOG_ERR, "Error: couldn't truncate PID-file (%s): %s", pidfile, strerror(errno));
        close(fd);
        return -1;
    }

    char buf[32];
    int len = snprintf(buf, sizeof(buf), "%d\n", (int)getpid());

    if (write(fd, buf, len) != len) {
        syslog(LOG_ERR, "Error: couldn't write PID-file (%s): %s", pidfile, strerror(errno));
        close(fd);
        return -1;
    }

    return 0;
}

static int pidfile_delete(void)
{
    if (pidfile == NULL)
        return 0;

    if (unlink(pidfile) != 0) {
        syslog(LOG_ERR, "Error: couldn't delete PID-file (%s): %s", pidfile, strerror(errno));
        return -1;
    }
    return 0;
}


static void close_all(void)
{
#if defined(HAVE_CLOSE_RANGE)
    /* May fail at runtime (e.g. ENOSYS on kernels < 5.9 or under seccomp). */
#ifdef CLOSE_RANGE_UNSHARE
    if (close_range(0, ~0U, CLOSE_RANGE_UNSHARE) == 0)
        return;
#endif
    if (close_range(0, ~0U, 0) == 0)
        return;
#elif defined(HAVE_CLOSEFROM)
    closefrom(0);
    return;
#elif defined(HAVE_FCNTL_CLOSEM)
    if (fcntl(0, F_CLOSEM, 0) != -1)
        return;
#endif
    long fd_num = sysconf(_SC_OPEN_MAX);
    if (fd_num < 0)
        fd_num = 1024;
    for (long fd = 0; fd < fd_num; fd++) {
        close(fd);
    }
}

static int daemonize(void)
{
    if (chdir("/") != 0) {
        fprintf(stderr, "Error: chdir() failed: %s\n", strerror(errno));
        return -1;
    }

    int pid_fd = pidfile_open();
    if (pid_fd < 0)
        return -1;

    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "Error: fork() failed: %s\n", strerror(errno));
        close(pid_fd);
        unlink(pidfile);
        return -1;
    } else if (pid != 0) {
        exit(0);
    }

    if (pidfile_write(pid_fd) != 0) {
        pidfile_delete();
        return -1;
    }

    if (setsid() == -1) {
        syslog(LOG_ERR, "Error: setsid() failed: %s", strerror(errno));
        pidfile_delete();
        return -1;
    }

    closelog();
    close_all();

    int dev_null = open("/dev/null", O_RDWR);
    if (dev_null == -1) {
        syslog(LOG_ERR, "Error: couldn't open /dev/null: %s", strerror(errno));
        pidfile_delete();
        return -1;
    }

    if (dup2(dev_null, STDIN_FILENO) == -1) {
        close(dev_null);
        syslog(LOG_ERR, "Error: couldn't connect STDIN to /dev/null: %s", strerror(errno));
        pidfile_delete();
        return -1;
    }

    if (dup2(dev_null, STDOUT_FILENO) == -1) {
        close(dev_null);
        syslog(LOG_ERR, "Error: couldn't connect STDOUT to /dev/null: %s", strerror(errno));
        pidfile_delete();
        return -1;
    }

    if (dup2(dev_null, STDERR_FILENO) == -1) {
        close(dev_null);
        syslog(LOG_ERR, "Error: couldn't connect STDERR to /dev/null: %s", strerror(errno));
        pidfile_delete();
        return -1;
    }

    if ((dev_null != STDIN_FILENO) && (dev_null != STDOUT_FILENO) &&
        (dev_null != STDERR_FILENO))
        close(dev_null);

    openlog("ncollectdmon", LOG_CONS | LOG_PID, LOG_DAEMON);

    return 0;
}

static int ncollectd_start(char **argv)
{
    pid_t pid = fork();

    if (pid < 0) {
        syslog(LOG_ERR, "Error: fork() failed: %s", strerror(errno));
        return -1;
    } else if (pid != 0) {
        ncollectd_pid = pid;
        return 0;
    }

    execvp(argv[0], argv);
    int err = errno;
    syslog(LOG_ERR, "Error: execvp(%s) failed: %s", argv[0], strerror(err));
    /* Use the shell conventions: 127 not found, 126 not executable. */
    _exit(err == ENOENT ? 127 : 126);
}

static int ncollectd_stop(void)
{
    if (ncollectd_pid == 0)
        return 0;

    if (kill(ncollectd_pid, SIGTERM) != 0) {
        syslog(LOG_ERR, "Error: kill() failed: %s", strerror(errno));
        return -1;
    }
    return 0;
}

static void sig_int_term_handler(int __attribute__((unused)) signo)
{
    int saved_errno = errno;

    loop = 1;
    if (ncollectd_pid > 0)
        kill(ncollectd_pid, SIGTERM);

    errno = saved_errno;

    return;
}

static void sig_hup_handler(int __attribute__((unused)) signo)
{
    int saved_errno = errno;

    restart = 1;
    if (ncollectd_pid > 0)
        kill(ncollectd_pid, SIGTERM);

    errno = saved_errno;

    return;
}

static void sig_alrm_handler(int __attribute__((unused)) signo)
{
    stop_timeout = 1;
}

static void log_status(int status)
{
    if (WIFEXITED(status)) {
        if (WEXITSTATUS(status) == 0)
            syslog(LOG_INFO, "Info: ncollectd terminated with exit status %i",
                              WEXITSTATUS(status));
        else
            syslog(LOG_WARNING, "Warning: ncollectd terminated with exit status %i",
                                WEXITSTATUS(status));
    } else if (WIFSIGNALED(status)) {
        syslog(LOG_WARNING, "Warning: ncollectd was terminated by signal %i%s",
                             WTERMSIG(status), WCOREDUMP(status) ? " (core dumped)" : "");
    }
    return;
}

static void check_respawn(void)
{
    time_t t = time(NULL);

    static time_t timestamp;
    static int counter;

    if (timestamp >= t - 120)
        ++counter;
    else {
        timestamp = t;
        counter = 0;
    }

    if (counter >= 10) {
        unsigned int time_left = 300;
        syslog(LOG_ERR, "Error: ncollectd is respawning too fast - "
                        "disabled for %u seconds", time_left);

        while (((time_left = sleep(time_left)) > 0) && loop == 0)
            ;
    }
    return;
}

int main(int argc, char **argv)
{
    int ncollectd_argc = 0;
    char *ncollectd = NULL;
    char **ncollectd_argv = NULL;

    int i = 0;

    /* parse command line options */
    while (true) {
        int c = getopt(argc, argv, "hc:P:");

        if (c == -1)
            break;

        switch (c) {
        case 'c':
            ncollectd = optarg;
            break;
        case 'P':
            pidfile = optarg;
            break;
        case 'h':
            exit_usage(argv[0], EXIT_SUCCESS);
        default:
            exit_usage(argv[0], EXIT_FAILURE);
        }
    }

    for (i = optind; i < argc; ++i)
        if (strcmp(argv[i], "-f") == 0)
            break;

    /* i < argc => -f already present */
    ncollectd_argc = 1 + argc - optind + ((i < argc) ? 0 : 1);
    ncollectd_argv = calloc(ncollectd_argc + 1, sizeof(*ncollectd_argv));

    if (ncollectd_argv == NULL) {
        fprintf(stderr, "Out of memory.");
        return 3;
    }

    ncollectd_argv[0] = (ncollectd == NULL) ? "ncollectd" : ncollectd;

    if (i == argc)
        ncollectd_argv[ncollectd_argc - 1] = "-f";

    for (i = optind; i < argc; ++i)
        ncollectd_argv[i - optind + 1] = argv[i];

    ncollectd_argv[ncollectd_argc] = NULL;

    openlog("ncollectdmon", LOG_CONS | LOG_PID, LOG_DAEMON);

    struct sigaction sa = {
        .sa_handler = sig_int_term_handler,
        .sa_flags = 0,
    };
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGINT, &sa, NULL) != 0) {
        fprintf(stderr, "Error: sigaction() failed: %s\n", strerror(errno));
        free(ncollectd_argv);
        return 1;
    }
    if (sigaction(SIGTERM, &sa, NULL) != 0) {
        fprintf(stderr, "Error: sigaction() failed: %s\n", strerror(errno));
        free(ncollectd_argv);
        return 1;
    }

    sa.sa_handler = sig_hup_handler;
    if (sigaction(SIGHUP, &sa, NULL) != 0) {
        fprintf(stderr, "Error: sigaction() failed: %s\n", strerror(errno));
        free(ncollectd_argv);
        return 1;
    }

    if (daemonize() == -1) {
        free(ncollectd_argv);
        return 1;
    }

    sa.sa_handler = sig_alrm_handler;
    if (sigaction(SIGALRM, &sa, NULL) != 0) {
        syslog(LOG_ERR, "Error: sigaction() failed: %s", strerror(errno));
        free(ncollectd_argv);
        return 1;
    }

    int ret = 0;
    bool first_start = true;
    while (loop == 0) {
        int status = 0;

        if (ncollectd_start(ncollectd_argv) != 0) {
            syslog(LOG_ERR, "Error: failed to start ncollectd.");
            ret = 1;
            break;
        }

        assert(ncollectd_pid >= 0);

        /* A signal received before ncollectd_pid was set was not forwarded. */
        if (loop != 0 || restart != 0)
            ncollectd_stop();

        /* Signals received while waiting are forwarded by the handlers. */
        bool waited = true;
        bool stopping = false;
        while (ncollectd_pid != waitpid(ncollectd_pid, &status, 0)) {
            if (errno != EINTR) {
                syslog(LOG_ERR, "Error: waitpid() failed: %s", strerror(errno));
                waited = false;
                break;
            }

            if (stop_timeout != 0) {
                stop_timeout = 0;
                syslog(LOG_WARNING, "Warning: ncollectd did not terminate within %d "
                                    "seconds, sending SIGKILL", NCOLLECTDMON_STOP_TIMEOUT);
                kill(ncollectd_pid, SIGKILL);
            } else if (loop != 0 || restart != 0) {
                /* Escalate to SIGKILL if ncollectd hangs while shutting down. */
                if (!stopping) {
                    stopping = true;
                    alarm(NCOLLECTDMON_STOP_TIMEOUT);
                }
            }
        }

        alarm(0);
        stop_timeout = 0;

        ncollectd_pid = 0;

        if (waited)
            log_status(status);

        /* If ncollectd could not even be executed the first time, retrying
         * forever will not help: give up. */
        if (first_start &&
            WIFEXITED(status) && (WEXITSTATUS(status) == 126 || WEXITSTATUS(status) == 127)) {
            syslog(LOG_ERR, "Error: could not execute %s, giving up.", ncollectd_argv[0]);
            ret = 1;
            break;
        }
        first_start = false;

        /* Restarts requested with SIGHUP do not count as respawns. */
        if (restart == 0)
            check_respawn();

        if (restart != 0) {
            syslog(LOG_INFO, "Info: restarting ncollectd");
            restart = 0;
        } else if (loop == 0) {
            syslog(LOG_WARNING, "Warning: restarting ncollectd");
        }
    }

    syslog(LOG_INFO, "Info: shutting down ncollectdmon");

    pidfile_delete();
    closelog();

    free(ncollectd_argv);
    return ret;
}
