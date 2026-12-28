// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2010 Håko J Dugstad Johnsen
// SPDX-FileCopyrightText: Copyright (C) 2010 Sebastian Harl
// SPDX-FileContributor: Håko J Dugstad Johnsen <hakon-dugstad.johnsen at telenor.com>n
// SPDX-FileContributor: Sebastian "tokkee" Harl <sh at tokkee.org>

#include "ncollectdctl.h"


#include "libmetric/notification.h"
#include "libmdb/mdb.h"
#include "ncollectdctl/client.h"
#include "libgraph/graph.h"

extern int cmd_readers(int argc, char **argv);
extern int cmd_writers(int argc, char **argv);
extern int cmd_loggers(int argc, char **argv);
extern int cmd_notifiers(int argc, char **argv);
extern int cmd_write(int argc, char **argv);
extern int cmd_notification(int argc, char **argv);
extern int cmd_notification_rules(int argc, char **argv);
extern int cmd_query(int argc, char **argv);
extern int cmd_query_range(int argc, char **argv);
extern int cmd_series(int argc, char **argv);
extern int cmd_families(int argc, char **argv);
extern int cmd_metrics(int argc, char **argv);
extern int cmd_labels(int argc, char **argv);
extern int cmd_label_values(int argc, char **argv);
extern int cmd_graph(int argc, char **argv);
extern int cmd_graph_line(int argc, char **argv);
extern int cmd_graph_area(int argc, char **argv);
extern int cmd_graph_heatmap(int argc, char **argv);
extern int cmd_graph_state(int argc, char **argv);

__attribute__((noreturn)) static void exit_usage(const char *name, int status);

#if 0
/* _ssnprintf returns result from vsnprintf (consistent with snprintf) */
static int _ssnprintf(char *str, size_t sz, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);

    int ret = vsnprintf(str, sz, format, ap);

    va_end(ap);

    return ret;
}
#endif

#if 0
            if (strcasecmp(key, "interval") == 0) {
                char *endptr;

                vl.interval = (double)strtol(value, &endptr, 0);

                if (endptr == value) {
                    fprintf(stderr, "ERROR: Failed to parse interval as number: %s.\n",
                                    value);
                    return -1;
                } else if ((endptr != NULL) && (*endptr != '\0')) {
                    fprintf(stderr,
                                    "WARNING: Ignoring trailing garbage after "
                                    "interval: %s.\n",
                                    endptr);
                }
#endif

#define DEFAULT_OUTPUT "table"
static output_format_t default_output_format = {.output_format = OUTPUT_FORMAT_TXT,
                                                .table_style = TABLE_STYLE_SIMPLE};
static char default_unix_socket[UNIX_PATH_MAX];

char *program_name;

extern char *optarg;
extern int optind;


#ifndef LOG_ERR
#define LOG_ERR 3
#endif
#ifndef LOG_WARNING
#define LOG_WARNING 4
#endif
#ifndef LOG_NOTICE
#define LOG_NOTICE 5
#endif
#ifndef LOG_INFO
#define LOG_INFO 6
#endif
#ifndef LOG_DEBUG
#define LOG_DEBUG 7
#endif

cdtime_t plugin_get_interval(void)
{
    return 0;
}

void daemon_log(int level, const char *file, int line, const char *func, const char *format, ...)
{
    char msg[1024];

    va_list ap;
    va_start(ap, format);
    vsnprintf(msg, sizeof(msg), format, ap);
    msg[sizeof(msg) - 1] = '\0';
    va_end(ap);

    char *slevel="";
    if (level == LOG_ERR) {
        slevel = "ERROR: ";
    } else if (level == LOG_WARNING) {
        slevel = "WARNING: ";
    } else if (level == LOG_NOTICE) {
        slevel = "NOTICE: ";
    } else if (level == LOG_INFO) {
        slevel = "INFO: ";
    } else if (level == LOG_DEBUG) {
        slevel = "DEBUG: ";
    }

    fprintf(stderr, "%s%s(%s:%d): %s\n", slevel, func, file, line, msg);
}

void plugin_log(int level, const char *file, int line, const char *func, const char *format, ...)
{
    char msg[1024];

    va_list ap;
    va_start(ap, format);
    vsnprintf(msg, sizeof(msg), format, ap);
    msg[sizeof(msg) - 1] = '\0';
    va_end(ap);

    char *slevel="";
    if (level == LOG_ERR) {
        slevel = "ERROR: ";
    } else if (level == LOG_WARNING) {
        slevel = "WARNING: ";
    } else if (level == LOG_NOTICE) {
        slevel = "NOTICE: ";
    } else if (level == LOG_INFO) {
        slevel = "INFO: ";
    } else if (level == LOG_DEBUG) {
        slevel = "DEBUG: ";
    }

    fprintf(stderr, "%s%s(%s:%d): %s\n", slevel, func, file, line, msg);
}

int set_output_format( output_format_t *fmt, char *format)
{
    if (strcasecmp("json", format) == 0) {
        fmt->output_format = OUTPUT_FORMAT_JSON;
    } else if (strcasecmp("json-pretty", format) == 0) {
        fmt->output_format = OUTPUT_FORMAT_JSON_PRETTY;
    } else if (strcasecmp("yaml", format) == 0) {
        fmt->output_format = OUTPUT_FORMAT_YAML;
    } else if (strcasecmp("text", format) == 0) {
        fmt->output_format = OUTPUT_FORMAT_TXT;
    } else if (strcasecmp("tbl", format) == 0) {
        fmt->output_format = OUTPUT_FORMAT_TABLE;
        fmt->table_style = TABLE_STYLE_TBL;
    } else if (strcasecmp("tbl-block", format) == 0) {
        fmt->output_format = OUTPUT_FORMAT_TABLE;
        fmt->table_style = TABLE_STYLE_TBL_BLOCK;
    } else if (strcasecmp("table", format) == 0) {
        fmt->output_format = OUTPUT_FORMAT_TABLE;
        fmt->table_style = TABLE_STYLE_SIMPLE;
    } else if (strcasecmp("table-bold", format) == 0) {
        fmt->output_format = OUTPUT_FORMAT_TABLE;
        fmt->table_style = TABLE_STYLE_BOLD;
    } else if (strcasecmp("table-border-bold", format) == 0) {
        fmt->output_format = OUTPUT_FORMAT_TABLE;
        fmt->table_style = TABLE_STYLE_BORDER_BOLD;
    } else if (strcasecmp("table-double", format) == 0) {
        fmt->output_format = OUTPUT_FORMAT_TABLE;
        fmt->table_style = TABLE_STYLE_DOUBLE;
    } else if (strcasecmp("table-border-double", format) == 0) {
        fmt->output_format = OUTPUT_FORMAT_TABLE;
        fmt->table_style = TABLE_STYLE_BORDER_DOUBLE;
    } else if (strcasecmp("table-round", format) == 0) {
        fmt->output_format = OUTPUT_FORMAT_TABLE;
        fmt->table_style = TABLE_STYLE_ROUND;
    } else if (strcasecmp("table-ascii", format) == 0) {
        fmt->output_format = OUTPUT_FORMAT_TABLE;
        fmt->table_style = TABLE_STYLE_ASCII;
    } else {
        fprintf(stderr, "Unknown output format: '%s'\n"
                        "Must be one of:\n"
                        "    json\n    json-pretty\n    yaml\n    text\n    tbl\n    tbl-block\n"
                        "    table\n    table-bold\n    table-border-bold\n    table-double\n"
                        "    table-border-double\n    table-round\n    table-ascii\n", format);
        return -1;
    }
    return 0;
}

int get_default_output_format(output_format_t *fmt)
{
    fmt->output_format = default_output_format.output_format;
    fmt->table_style = default_output_format.table_style;

    return 0;
}

int set_unix_socket(char *unix_socket, char *path)
{
    sstrncpy(unix_socket, path, UNIX_PATH_MAX);
    return 0;
}

int get_default_unix_socket(char *unix_socket)
{
    if (default_unix_socket[0] == '\0')
        return set_unix_socket(unix_socket, DEFAULT_SOCK);
    return set_unix_socket(unix_socket, default_unix_socket);
}

static int cmd_help(__attribute__((unused)) int argc, __attribute__((unused)) char **argv)
{
    exit_usage(program_name, 0);
}

typedef struct {
    char *name;
    int (*cmd)(int, char **);
    char *help;
} cmd_t;

static cmd_t cmds[] = {
    { "readers",            cmd_readers,            "List plugins with the read callback."         },
    { "writers",            cmd_writers,            "List plugins with the write callback."        },
    { "loggers",            cmd_loggers,            "List plugins with the log callback."          },
    { "notifiers",          cmd_notifiers,          "List plugins with the notify callback."       },
    { "write",              cmd_write,              "Send metrics to the daemon."                  },
    { "notification",       cmd_notification,       "Send notification to the daemon."             },
    { "notification-rules", cmd_notification_rules, "List the notification rules and their state." },
    { "query",              cmd_query,              "Evaluate query."                              },
    { "query-range",        cmd_query_range,        "Evaluate query in a time range."              },
    { "series",             cmd_series,             "List series."                                 },
    { "families",           cmd_families,           "List family metrics."                         },
    { "metrics",            cmd_metrics,            "List metrics."                                },
    { "labels",             cmd_labels,             "List the labels of a metric."                 },
    { "label-values",       cmd_label_values,       "List the values of a label in a metric."      },
    { "graph",              cmd_graph,              "Draw the graph of a template."                },
    { "graph-line",         cmd_graph_line,         "Draw the series of queries as lines."         },
    { "graph-area",         cmd_graph_area,         "Draw the series of queries as areas."         },
    { "graph-heatmap",      cmd_graph_heatmap,      "Draw the series of a query as a heatmap."     },
    { "graph-state",        cmd_graph_state,        "Draw the states of a query in the time."      },
    { "help",               cmd_help,               ""                                             }
};
size_t cmds_size = STATIC_ARRAY_SIZE(cmds);

__attribute__((noreturn)) static void exit_usage(const char *name, int status)
{
    fprintf((status == 0) ? stdout : stderr, "Usage: %s <command> [cmd options]\n\n"
                                             "Available commands:\n\n", name);

    for (size_t i = 0; i < cmds_size; i++) {
        fprintf((status == 0) ? stdout : stderr, "  %-18s %s\n", cmds[i].name, cmds[i].help);
    }

    fprintf((status == 0) ? stdout : stderr, "\nEnviroment variables:\n\n"
                                             "  NCOLLECTDCTL_UNIX_SOCKET   "
                                             "Sets the unix socket to connect to.\n"
                                             "                             "
                                             "Default to: "DEFAULT_SOCK".\n"
                                             "  NCOLLECTDCTL_OUTPUT_FORMAT "
                                             "Sets the output format.\n"
                                             "                             "
                                             "Default to: "DEFAULT_OUTPUT".\n"
                                             "  NCOLLECTD_GRAPH_BASE_PATH  "
                                             "Directory with templates of graphs.\n");

    fprintf((status == 0) ? stdout : stderr, "\nFor help on a command, use:\n"
                                             "\n  %s <command> --help\n"
                                             "\n" PACKAGE_NAME " " PACKAGE_VERSION "\n", name);
    exit(status);
}

int main(int argc, char **argv)
{
    char *env_unix_socket = getenv("NCOLLECTDCTL_UNIX_SOCKET");
    if (env_unix_socket != NULL) {
        int status = set_unix_socket(default_unix_socket, env_unix_socket);
        if (status != 0)
            fprintf(stderr, "Failed to set NCOLLECTDCTL_UNIX_SOCKET to '%s'.\n", env_unix_socket);
    }

    char *env_format = getenv("NCOLLECTDCTL_OUTPUT_FORMAT");
    if (env_format != NULL) {
        int status = set_output_format(&default_output_format, env_format);
        if (status != 0)
            fprintf(stderr, "Failed to set NCOLLECTDCTL_OUTPUT_FORMAT to '%s'.\n", env_format);
    }

    program_name = argv[0];
    if (argc < 2) {
        fprintf(stderr, "%s: missing command\n\n", argv[0]);
        exit_usage(program_name, 1);
    }

    int status = 0;
    size_t i;
    for (i = 0; i < cmds_size; i++) {
        if (strcmp(argv[1], cmds[i].name) == 0) {
            status = cmds[i].cmd(argc - 1, argv + 1);
            if (status < 0)
                status = -status;
            break;
        }
    }

    if (i == cmds_size) {
        if (strcmp(argv[1], "-h") == 0)
            exit_usage(program_name, 0);
        if (strcmp(argv[1], "--help") == 0)
            exit_usage(program_name, 0);
        fprintf(stderr, "%s: invalid command: %s\n\n", argv[0], argv[1]);
        exit_usage(program_name, 1);
    }

    return status;
}
