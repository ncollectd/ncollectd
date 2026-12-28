// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (C) 2015  Florian octo Forster
// SPDX-FileContributor: Florian octo Forster <octo at collectd.org>

#include "plugin.h"
#include "libutils/common.h"

#include <limits.h>
#include <poll.h>

#define NAGIOS_OK       0
#define NAGIOS_WARNING  1
#define NAGIOS_CRITICAL 2
#define NAGIOS_UNKNOWN  3

#ifndef NAGIOS_COMMAND_FILE
#define NAGIOS_COMMAND_FILE "/usr/local/nagios/var/rw/nagios.cmd"
#endif

static char replace_svc[256] = {
    [';'] = 1,
    ['\n'] = 1,
    ['\r'] = 1,
};

static char escape_message[256] = {
    ['\\'] = '\\',
    ['\n'] = 'n',
    ['\r'] = 'r',
};

static char *nagios_command_file;
static complain_t nagios_complaint;

static int nagios_print(char const *buffer)
{
    char const *file = NAGIOS_COMMAND_FILE;
    if (nagios_command_file != NULL)
        file = nagios_command_file;

    int fd = open(file, O_WRONLY | O_APPEND | O_NONBLOCK);
    if (fd < 0) {
        if (errno == ENXIO) {
            PLUGIN_COMPLAIN_WARNING(&nagios_complaint,
                       "Nagios is not reading from \"%s\", discarding notification.", file);
        } else {
            PLUGIN_ERROR("Opening \"%s\" failed: %s", file, STRERRNO);
        }
        return -1;
    }

    PLUGIN_RELEASE_INFO(&nagios_complaint, "Nagios is reading again from \"%s\".", file);

    /* Keep O_NONBLOCK and use poll() with a bounded timeout so a full FIFO
     * does not block the notification thread indefinitely. */
    cdtime_t deadline = cdtime() + TIME_T_TO_CDTIME_T(5);
    size_t len = strlen(buffer);
    size_t off = 0;

    while (off < len) {
        ssize_t written = write(fd, buffer + off, len - off);
        if (written < 0) {
            if (errno == EINTR)
                continue;
#if defined(EWOULDBLOCK) && (EWOULDBLOCK != EAGAIN)
            if ((errno != EAGAIN) && (errno != EWOULDBLOCK)) {
#else
            if (errno != EAGAIN) {
#endif
                PLUGIN_ERROR("Writing to \"%s\" failed: %s", file, STRERRNO);
                close(fd);
                return -1;
            }

            cdtime_t now = cdtime();
            if (now >= deadline) {
                PLUGIN_ERROR("Writing to \"%s\" timed out.", file);
                close(fd);
                return -1;
            }

            uint64_t remaining_ms = CDTIME_T_TO_MS(deadline - now);
            int timeout = (remaining_ms >= (uint64_t)INT_MAX) ? INT_MAX : (int)remaining_ms + 1;

            struct pollfd pfd = {.fd = fd, .events = POLLOUT};
            int status = poll(&pfd, 1, timeout);
            if (status < 0) {
                if (errno == EINTR)
                    continue;
                PLUGIN_ERROR("poll on \"%s\" failed: %s", file, STRERRNO);
                close(fd);
                return -1;
            } else if (status == 0) {
                PLUGIN_ERROR("Writing to \"%s\" timed out.", file);
                close(fd);
                return -1;
            } else if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
                PLUGIN_ERROR("Writing to \"%s\" failed: FIFO closed or error.", file);
                close(fd);
                return -1;
            }
            continue;
        }
        off += (size_t)written;
    }

    close(fd);

    return 0;
}

static int nagios_put_label_value(strbuf_t *buf, const char *str)
{
    int status = 0;
    for (const char *p = str; *p != '\0'; p++) {
        switch (*p) {
        case ';':
        case '\n':
        case '\r':
            status |= strbuf_putchar(buf, ' ');
            break;
        case '\\':
            status |= strbuf_putstr(buf, "\\\\");
            break;
        case '"':
            status |= strbuf_putstr(buf, "\\\"");
            break;
        default:
            status |= strbuf_putchar(buf, *p);
            break;
        }
    }
    return status;
}

// [<timestamp>] PROCESS_SERVICE_CHECK_RESULT;<host_name>;<svc_description>;<return_code>;<plugin_output>
static int nagios_notify(const notification_t *n, __attribute__((unused)) user_data_t *user_data)
{
    int status = 0;

    strbuf_t buf = STRBUF_CREATE;

    status |= strbuf_putchar(&buf, '[');
    status |= strbuf_putuint(&buf, CDTIME_T_TO_TIME_T(n->time));
    status |= strbuf_putstr(&buf, "] PROCESS_SERVICE_CHECK_RESULT;");
    label_pair_t *hostname_pair = label_set_read(n->label, "hostname");
    if (hostname_pair != NULL)
        status |= strbuf_putreplace_set(&buf, hostname_pair->value, replace_svc, ' ');
    status |= strbuf_putchar(&buf, ';');
    status |= strbuf_putreplace_set(&buf, n->name, replace_svc, ' ');
    if (((hostname_pair == NULL) && (n->label.num > 0)) ||
        ((hostname_pair != NULL) && (n->label.num > 1)) ) {
        status |= strbuf_putchar(&buf, '{');
        size_t nlabels = 0;
        for (size_t i = 0; i < n->label.num; i++) {
            if (strcmp(n->label.ptr[i].name, "hostname") != 0) {
                if (nlabels++ != 0)
                    status |= strbuf_putchar(&buf, ',');
                status |= strbuf_putreplace_set(&buf, n->label.ptr[i].name, replace_svc, ' ');
                status |= strbuf_putstr(&buf, "=\"");
                status |= nagios_put_label_value(&buf, n->label.ptr[i].value);
                status |= strbuf_putchar(&buf, '"');
            }
        }
        status |= strbuf_putchar(&buf, '}');
    }
    status |= strbuf_putchar(&buf, ';');
    int code;
    switch (n->severity) {
    case NOTIF_OKAY:
        code = NAGIOS_OK;
        break;
    case NOTIF_WARNING:
        code = NAGIOS_WARNING;
        break;
    case NOTIF_FAILURE:
        code = NAGIOS_CRITICAL;
        break;
    default:
        code = NAGIOS_UNKNOWN;
        break;
    }
    status |= strbuf_putint(&buf, code);
    status |= strbuf_putchar(&buf, ';');
    label_pair_t *pair = label_set_read(n->annotation, "message");
    if (pair != NULL)
        status |= strbuf_putescape_set(&buf, pair->value, escape_message, '\\');
    status |= strbuf_putchar(&buf, '\n');

    if (status != 0) {
        strbuf_destroy(&buf);
        return status;
    }

    /* Writes larger than PIPE_BUF to a FIFO are not atomic and can be
     * interleaved with other writers: truncate the command, avoiding cutting
     * in the middle of a backslash escape sequence. */
    if (strbuf_len(&buf) > PIPE_BUF) {
        PLUGIN_WARNING("Command too long, truncating to %d bytes.", PIPE_BUF);
        size_t end = PIPE_BUF - 1;
        size_t backslashes = 0;
        while ((backslashes < end) && (buf.ptr[end - 1 - backslashes] == '\\'))
            backslashes++;
        if ((backslashes % 2) != 0)
            end--;
        buf.ptr[end] = '\n';
        buf.ptr[end + 1] = '\0';
    }

    status = nagios_print(buf.ptr);

    strbuf_destroy(&buf);

    return status;
}

static int nagios_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("command-file", child->key) == 0) {
            status = cf_util_get_string(child, &nagios_command_file);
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

static int nagios_shutdown(void)
{
    free(nagios_command_file);
    nagios_command_file = NULL;
    return 0;
}

void module_register(void)
{
    plugin_register_config("notify_nagios", nagios_config);
    plugin_register_shutdown("notify_nagios", nagios_shutdown);
    plugin_register_notification("notify_nagios", NULL, nagios_notify, NULL);
}
