/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

#include "libgraph/graph.h"

/* Parse the time range of a graph, with the times as in rrdtool: "end-1h",
 * "now", "yesterday", "10:00", a unix time, also with milliseconds as 1700000000.250,
 * and offsets of milliseconds as "end-500ms" ... The times are in milliseconds.
 * With utc the hours and the days are the ones of UTC, not of the local time zone.
 * On error returns -1 and leaves a message in errbuf (if it is not NULL). A time has at
 * most GRAPH_TIME_TEXT_MAX characters. */
#define GRAPH_TIME_TEXT_MAX 256
int graph_parse_start_end(const char *start_str, const char *end_str, bool utc,
                          graph_ms_t *start, graph_ms_t *end, char *errbuf, size_t errbuf_size);

/* The date of a time, in UTC or in the local time zone, and the time of a date that
 * can have fields out of their range (-1 if it can not be). They are the ones of
 * libgraph, that does not use timegm, that is not in POSIX. */
struct tm *graph_break_time(const time_t *time, struct tm *tm, bool utc);
time_t graph_make_time(struct tm *tm, bool utc);
/* graph_make_time that returns 0, or -1 if the date can not be a time: the second
 * before 1970 is also -1 */
int graph_make_time_status(struct tm *tm, bool utc, time_t *time);

/* A text is a time, that can be relative to the start or to the end of the graph: only
 * how it is written, not its range. name is what it is in the message of the error, as
 * "start" or "end". */
int graph_time_check(const char *str, const char *name, bool utc, char *errbuf,
                     size_t errbuf_size);

/* Parse a time that can be relative to the start or the end of the graph. */
int graph_parse_time(const char *str, graph_ms_t start, graph_ms_t end, bool utc,
                     graph_ms_t *time, char *errbuf, size_t errbuf_size);
