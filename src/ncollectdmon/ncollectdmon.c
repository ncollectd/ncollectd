// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (C) 2007  Sebastian Harl
// SPDX-FileContributor: Sebastian Harl <sh at tokkee.org>

#define _GNU_SOURCE

#include "config.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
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

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

/* Set by SIGINT and SIGTERM: stop ncollectd and exit. */
static volatile sig_atomic_t shutdown_requested;
static volatile sig_atomic_t restart;
static volatile sig_atomic_t alarm_expired;

static const char *pidfile;
static pid_t ncollectd_pid;

/* SIGINT, SIGTERM, SIGHUP, SIGALRM and SIGCHLD are kept blocked and are only
 * delivered inside sigsuspend(wait_mask), so the handlers just set a flag and
 * the main loop acts on it without races. */
static sigset_t wait_mask;

__attribute__((noreturn)) static void exit_usage(const char *name, int status)
{
    fprintf((status == EXIT_SUCCESS) ? stdout : stderr,
            "Usage: %s <options> [-- <ncollectd options>]\n"
            "\nAvailable options:\n"
            "  -h         Display this help and exit.\n"
            "  -c <path>  Path to the ncollectd binary.\n"
            "  -P <file>  PID-file.\n"
            "\nFor <ncollectd options> see ncollectd(1).\n"
            "\n" PACKAGE_NAME " " PACKAGE_VERSION "\n",
            name);
    exit(status);
}

/* Report an error that happens while starting: until the daemon detaches
 * stderr is still the one of the caller, which otherwise sees nothing. */
__attribute__((format(printf, 1, 2))) static void start_error(const char *format, ...)
{
    char msg[1024];

    va_list ap;
    va_start(ap, format);
    vsnprintf(msg, sizeof(msg), format, ap);
    va_end(ap);

    fprintf(stderr, "Error: %s\n", msg);
    syslog(LOG_ERR, "Error: %s", msg);
}

/* Make a path absolute, the daemon changes its working directory to "/". */
static const char *path_absolute(const char *path, char *buf, size_t size)
{
    if (path[0] == '/')
        return path;

    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd)) == NULL) {
        fprintf(stderr, "Error: getcwd() failed: %s\n", strerror(errno));
        return NULL;
    }

    int len = snprintf(buf, size, "%s/%s", cwd, path);
    if ((len < 0) || ((size_t)len >= size)) {
        fprintf(stderr, "Error: path too long: %s\n", path);
        return NULL;
    }

    return buf;
}

/* Move a descriptor out of the stdio range: it has to stay open while 0-2
 * are redirected. Returns the new descriptor, the old one is closed. */
static int fd_above_stdio(int fd)
{
    if (fd > STDERR_FILENO)
        return fd;

    int nfd = fcntl(fd, F_DUPFD, STDERR_FILENO + 1);
    if (nfd < 0)
        start_error("couldn't duplicate a descriptor: %s", strerror(errno));

    close(fd);

    return nfd;
}

/* Tell the process that started the daemon how the start went: nothing is
 * sent on success, the descriptor is just closed. */
static void start_status(int *fd, int status)
{
    if (*fd < 0)
        return;

    if (status != 0) {
        if (write(*fd, &status, sizeof(status)) != (ssize_t)sizeof(status))
            syslog(LOG_WARNING, "Warning: couldn't report the start status: %s",
                                strerror(errno));
    }

    close(*fd);
    *fd = -1;
}

static int pidfile_open(void)
{
    if (pidfile == NULL)
        pidfile = NCOLLECTDMON_PIDFILE;

    int fd = open(pidfile, O_WRONLY | O_CREAT | O_NOFOLLOW, 0644);
    if (fd < 0) {
        start_error("couldn't open PID-file (%s) for writing: %s", pidfile, strerror(errno));
        return -1;
    }

    /* The descriptor has to be moved before taking the lock, since closing
     * any descriptor of the file would release it. */
    fd = fd_above_stdio(fd);
    if (fd < 0)
        return -1;

    struct flock lock = {
        .l_type = F_WRLCK,
        .l_whence = SEEK_SET,
        .l_start = 0,
        .l_len = 0,
    };
    if (fcntl(fd, F_SETLK, &lock) != 0) {
        start_error("couldn't lock PID-file (%s), is another instance running?: %s",
                    pidfile, strerror(errno));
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
        start_error("couldn't truncate PID-file (%s): %s", pidfile, strerror(errno));
        close(fd);
        return -1;
    }

    char buf[32];
    int len = snprintf(buf, sizeof(buf), "%d\n", (int)getpid());

    if (write(fd, buf, len) != len) {
        start_error("couldn't write PID-file (%s): %s", pidfile, strerror(errno));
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


static void close_fds(int first, int last)
{
    if (first > last)
        return;
#if defined(HAVE_CLOSE_RANGE)
    /* May fail at runtime (e.g. ENOSYS on kernels < 5.9 or under seccomp). */
    if (close_range(first, last, 0) == 0)
        return;
#endif
    for (int fd = first; fd <= last; fd++) {
        close(fd);
    }
}

static void close_from(int first)
{
#if defined(HAVE_CLOSE_RANGE)
    /* May fail at runtime (e.g. ENOSYS on kernels < 5.9 or under seccomp). */
#ifdef CLOSE_RANGE_UNSHARE
    if (close_range(first, ~0U, CLOSE_RANGE_UNSHARE) == 0)
        return;
#endif
    if (close_range(first, ~0U, 0) == 0)
        return;
#elif defined(HAVE_CLOSEFROM)
    closefrom(first);
    return;
#elif defined(HAVE_FCNTL_CLOSEM)
    if (fcntl(first, F_CLOSEM, 0) != -1)
        return;
#endif
    long fd_num = sysconf(_SC_OPEN_MAX);
    if (fd_num < 0)
        fd_num = 1024;
    for (long fd = first; fd < fd_num; fd++) {
        close(fd);
    }
}

/* Close every descriptor but the two given ones. */
static void close_all(int keep_fd1, int keep_fd2)
{
    int lo = (keep_fd1 < keep_fd2) ? keep_fd1 : keep_fd2;
    int hi = (keep_fd1 < keep_fd2) ? keep_fd2 : keep_fd1;

    close_fds(0, lo - 1);
    close_fds(lo + 1, hi - 1);
    close_from(hi + 1);
}

/* On success *status_fd is the descriptor to report the result of the first
 * start of ncollectd to the process that started the daemon. */
static int daemonize(int *status_fd)
{
    if (chdir("/") != 0) {
        fprintf(stderr, "Error: chdir() failed: %s\n", strerror(errno));
        return -1;
    }

    int status_pipe[2];
    if (pipe(status_pipe) != 0) {
        fprintf(stderr, "Error: pipe() failed: %s\n", strerror(errno));
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "Error: fork() failed: %s\n", strerror(errno));
        close(status_pipe[0]);
        close(status_pipe[1]);
        return -1;
    } else if (pid != 0) {
        /* Do not return until the daemon holds the PID-file and ncollectd
         * has been executed, so the exit status tells whether it could be
         * started. The daemon sends an error code if something fails, and
         * the pipe is just closed when exec() succeeds. */
        close(status_pipe[1]);

        int status = 0;
        ssize_t n;
        do {
            n = read(status_pipe[0], &status, sizeof(status));
        } while ((n < 0) && (errno == EINTR));

        if (n == 0)
            exit(0);

        /* A positive status is the errno of the failed fork() or exec(),
         * other errors have already been reported by the daemon. */
        if ((n == (ssize_t)sizeof(status)) && (status > 0))
            fprintf(stderr, "Error: failed to start ncollectd: %s\n", strerror(status));
        exit(1);
    }

    close(status_pipe[0]);

    int fd = fd_above_stdio(status_pipe[1]);
    if (fd < 0)
        return -1;
    /* Closed by a successful exec() of ncollectd. */
    fcntl(fd, F_SETFD, FD_CLOEXEC);

    /* The lock has to be taken by the daemon itself: fcntl() locks are not
     * inherited by the child of a fork() and are released when the process
     * that took them exits. */
    int pid_fd = pidfile_open();
    if (pid_fd < 0) {
        start_status(&fd, -1);
        return -1;
    }

    if (pidfile_write(pid_fd) != 0) {
        pidfile_delete();
        start_status(&fd, -1);
        return -1;
    }

    if (setsid() == -1) {
        start_error("setsid() failed: %s", strerror(errno));
        pidfile_delete();
        start_status(&fd, -1);
        return -1;
    }

    closelog();
    /* The PID-file stays open (and locked) for the whole life of the daemon. */
    close_all(pid_fd, fd);

    int dev_null = open("/dev/null", O_RDWR);
    if (dev_null == -1) {
        syslog(LOG_ERR, "Error: couldn't open /dev/null: %s", strerror(errno));
        pidfile_delete();
        start_status(&fd, -1);
        return -1;
    }

    if (dup2(dev_null, STDIN_FILENO) == -1) {
        close(dev_null);
        syslog(LOG_ERR, "Error: couldn't connect STDIN to /dev/null: %s", strerror(errno));
        pidfile_delete();
        start_status(&fd, -1);
        return -1;
    }

    if (dup2(dev_null, STDOUT_FILENO) == -1) {
        close(dev_null);
        syslog(LOG_ERR, "Error: couldn't connect STDOUT to /dev/null: %s", strerror(errno));
        pidfile_delete();
        start_status(&fd, -1);
        return -1;
    }

    if (dup2(dev_null, STDERR_FILENO) == -1) {
        close(dev_null);
        syslog(LOG_ERR, "Error: couldn't connect STDERR to /dev/null: %s", strerror(errno));
        pidfile_delete();
        start_status(&fd, -1);
        return -1;
    }

    if ((dev_null != STDIN_FILENO) &&
        (dev_null != STDOUT_FILENO) &&
        (dev_null != STDERR_FILENO))
        close(dev_null);

    openlog("ncollectdmon", LOG_CONS | LOG_PID, LOG_DAEMON);

    *status_fd = fd;
    return 0;
}

/* status_fd is only valid (>= 0) for the first start. */
static int ncollectd_start(char **argv, int *status_fd)
{
    pid_t pid = fork();

    if (pid < 0) {
        int err = errno;
        syslog(LOG_ERR, "Error: fork() failed: %s", strerror(err));
        start_status(status_fd, err);
        return -1;
    } else if (pid != 0) {
        /* The copy of the child is closed by exec(), or used to send the
         * error if it fails. */
        start_status(status_fd, 0);
        ncollectd_pid = pid;
        return 0;
    }

    /* The handlers of ncollectdmon must not run in the child: a signal
     * forwarded before exec() would be swallowed by them. */
    struct sigaction sa = {
        .sa_handler = SIG_DFL,
        .sa_flags = 0,
    };
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGALRM, &sa, NULL);
    sigaction(SIGCHLD, &sa, NULL);
    /* Not the inherited mask: ncollectd could not be stopped if it was
     * started with SIGTERM blocked. */
    sigprocmask(SIG_SETMASK, &wait_mask, NULL);

    execvp(argv[0], argv);
    int err = errno;
    syslog(LOG_ERR, "Error: execvp(%s) failed: %s", argv[0], strerror(err));
    start_status(status_fd, err);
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
    shutdown_requested = 1;
}

static void sig_hup_handler(int __attribute__((unused)) signo)
{
    restart = 1;
}

static void sig_alrm_handler(int __attribute__((unused)) signo)
{
    alarm_expired = 1;
}

static void sig_chld_handler(int __attribute__((unused)) signo)
{
    /* Nothing to do, it only has to wake up sigsuspend(). */
}

/* Cancel the alarm and discard a SIGALRM that may have been left pending,
 * so it is not taken later for the expiration of another alarm. */
static void alarm_cancel(void)
{
    alarm(0);

    sigset_t pending;
    if ((sigpending(&pending) == 0) && (sigismember(&pending, SIGALRM) == 1)) {
        sigset_t set;
        sigemptyset(&set);
        sigaddset(&set, SIGALRM);
        int signo = 0;
        sigwait(&set, &signo);
    }

    alarm_expired = 0;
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

/* The wall clock can be stepped (NTP, manual changes): a jump backwards
 * would keep the respawn window open and disable ncollectd for no reason. */
static time_t time_monotonic(void)
{
#ifdef CLOCK_MONOTONIC
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        return ts.tv_sec;
#endif
    return time(NULL);
}

static void check_respawn(void)
{
    time_t t = time_monotonic();

    static bool started;
    static time_t timestamp;
    static int counter;

    /* The monotonic clock starts at an arbitrary point, possibly near 0,
     * so the first call cannot be detected by comparing with timestamp. */
    if (started && ((t - timestamp) <= 120)) {
        ++counter;
    } else {
        started = true;
        timestamp = t;
        counter = 0;
    }

    if (counter >= 10) {
        unsigned int time_left = 300;
        syslog(LOG_ERR, "Error: ncollectd is respawning too fast - "
                        "disabled for %u seconds", time_left);

        /* Signals are blocked: a shutdown request can only arrive inside
         * sigsuspend(), never between the check and the wait. */
        alarm(time_left);
        while ((shutdown_requested == 0) && (alarm_expired == 0))
            sigsuspend(&wait_mask);
        alarm_cancel();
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

    /* The daemon runs in "/": relative paths have to be resolved now.
     * A name without a slash is searched in PATH by execvp(). */
    static char pidfile_buf[PATH_MAX];
    if (pidfile != NULL) {
        pidfile = path_absolute(pidfile, pidfile_buf, sizeof(pidfile_buf));
        if (pidfile == NULL)
            return 1;
    }

    static char ncollectd_buf[PATH_MAX];
    if ((ncollectd != NULL) && (strchr(ncollectd, '/') != NULL)) {
        const char *path = path_absolute(ncollectd, ncollectd_buf, sizeof(ncollectd_buf));
        if (path == NULL)
            return 1;
        if (path != ncollectd)
            ncollectd = ncollectd_buf;
    }

    for (i = optind; i < argc; ++i)
        if (strcmp(argv[i], "-f") == 0)
            break;

    /* i < argc => -f already present */
    ncollectd_argc = 1 + argc - optind + ((i < argc) ? 0 : 1);
    ncollectd_argv = calloc(ncollectd_argc + 1, sizeof(*ncollectd_argv));

    if (ncollectd_argv == NULL) {
        fprintf(stderr, "Out of memory.\n");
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

    /* An ignored SIGCHLD is inherited through exec(), and with it waitpid()
     * fails with ECHILD and the exit status of ncollectd is lost.
     * The handler is needed to wake up sigsuspend() when ncollectd exits. */
    sa.sa_handler = sig_chld_handler;
    if (sigaction(SIGCHLD, &sa, NULL) != 0) {
        fprintf(stderr, "Error: sigaction() failed: %s\n", strerror(errno));
        free(ncollectd_argv);
        return 1;
    }

    int status_fd = -1;
    if (daemonize(&status_fd) == -1) {
        free(ncollectd_argv);
        return 1;
    }

    sa.sa_handler = sig_alrm_handler;
    if (sigaction(SIGALRM, &sa, NULL) != 0) {
        syslog(LOG_ERR, "Error: sigaction() failed: %s", strerror(errno));
        pidfile_delete();
        start_status(&status_fd, -1);
        free(ncollectd_argv);
        return 1;
    }

    /* From here on the signals are only delivered inside sigsuspend().
     * The ones received until now have just set their flag. */
    sigset_t block_mask;
    sigemptyset(&block_mask);
    sigaddset(&block_mask, SIGINT);
    sigaddset(&block_mask, SIGTERM);
    sigaddset(&block_mask, SIGHUP);
    sigaddset(&block_mask, SIGALRM);
    sigaddset(&block_mask, SIGCHLD);
    if (sigprocmask(SIG_BLOCK, &block_mask, &wait_mask) != 0) {
        syslog(LOG_ERR, "Error: sigprocmask() failed: %s", strerror(errno));
        pidfile_delete();
        start_status(&status_fd, -1);
        free(ncollectd_argv);
        return 1;
    }
    sigdelset(&wait_mask, SIGINT);
    sigdelset(&wait_mask, SIGTERM);
    sigdelset(&wait_mask, SIGHUP);
    sigdelset(&wait_mask, SIGALRM);
    sigdelset(&wait_mask, SIGCHLD);

    int ret = 0;
    bool first_start = true;
    while (shutdown_requested == 0) {
        int status = 0;

        if (ncollectd_start(ncollectd_argv, &status_fd) != 0) {
            syslog(LOG_ERR, "Error: failed to start ncollectd.");
            ret = 1;
            break;
        }

        assert(ncollectd_pid > 0);

        bool waited = true;
        bool stopping = false;
        while (true) {
            /* Escalate to SIGKILL if ncollectd hangs while shutting down. */
            if (alarm_expired != 0) {
                alarm_expired = 0;
                syslog(LOG_WARNING, "Warning: ncollectd did not terminate within %d "
                                    "seconds, sending SIGKILL", NCOLLECTDMON_STOP_TIMEOUT);
                kill(ncollectd_pid, SIGKILL);
            }

            /* This also covers a request received before ncollectd was started. */
            if (!stopping && ((shutdown_requested != 0) || (restart != 0))) {
                stopping = true;
                ncollectd_stop();
                alarm(NCOLLECTDMON_STOP_TIMEOUT);
            }

            pid_t pid = waitpid(ncollectd_pid, &status, WNOHANG);
            if (pid == ncollectd_pid)
                break;
            if ((pid < 0) && (errno != EINTR)) {
                syslog(LOG_ERR, "Error: waitpid() failed: %s", strerror(errno));
                waited = false;
                break;
            }

            /* Wait for SIGCHLD or for any of the other handled signals. */
            sigsuspend(&wait_mask);
        }

        alarm_cancel();

        /* ncollectd has been reaped with the signals blocked, so its PID can
         * never be signaled after it was released. */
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

        /* Restarts requested with SIGHUP do not count as respawns, and
         * neither does the termination requested by a shutdown. */
        if ((restart == 0) && (shutdown_requested == 0))
            check_respawn();

        if (restart != 0) {
            syslog(LOG_INFO, "Info: restarting ncollectd");
            restart = 0;
        } else if (shutdown_requested == 0) {
            syslog(LOG_WARNING, "Warning: restarting ncollectd");
        }
    }

    /* Only still open if ncollectd was never started. */
    start_status(&status_fd, 0);

    syslog(LOG_INFO, "Info: shutting down ncollectdmon");

    pidfile_delete();
    closelog();

    free(ncollectd_argv);
    return ret;
}
