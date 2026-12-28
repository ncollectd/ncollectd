// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright by Tobi Oetiker, 1997-2019
// SPDX-FileContributor: Tobi Oetiker

/* Axis of time */

#include "libgraph/internal.h"

/* minsec is the seconds of a pixel, and length and precis are in seconds. The labels
 * of milliseconds are about 90 pixels wide: the rows of milliseconds have one every
 * 100 pixels at least. */
static const xlab_t xlab[] = {
    {      0.0,       0, TMT_MILLISECOND,   1, TMT_MILLISECOND,   5, TMT_MILLISECOND,  10, 0, "%H:%M:%S.%L"},
    {      0.0001,    0, TMT_MILLISECOND,   5, TMT_MILLISECOND,  10, TMT_MILLISECOND,  50, 0, "%H:%M:%S.%L"},
    {      0.0005,    0, TMT_MILLISECOND,  10, TMT_MILLISECOND,  50, TMT_MILLISECOND, 100, 0, "%H:%M:%S.%L"},
    {      0.001,     0, TMT_MILLISECOND,  50, TMT_MILLISECOND, 100, TMT_MILLISECOND, 200, 0, "%H:%M:%S.%L"},
    {      0.002,     0, TMT_MILLISECOND, 100, TMT_MILLISECOND, 500, TMT_MILLISECOND, 500, 0, "%H:%M:%S.%L"},
    {      0.005,     0, TMT_SECOND,  1, TMT_SECOND,  5, TMT_SECOND,  1,           0, "%H:%M:%S"},
    {      0.015,     0, TMT_SECOND,  1, TMT_SECOND,  5, TMT_SECOND,  5,           0, "%H:%M:%S"},
    {      0.08,      0, TMT_SECOND,  1, TMT_SECOND,  5, TMT_SECOND, 10,           0, "%H:%M:%S"},
    {      0.15,      0, TMT_SECOND,  5, TMT_SECOND, 15, TMT_SECOND, 30,           0, "%H:%M:%S"},
    {      0.4,       0, TMT_SECOND, 10, TMT_MINUTE,  1, TMT_MINUTE,  1,           0, "%H:%M"   },
    {      0.7,       0, TMT_SECOND, 20, TMT_MINUTE,  1, TMT_MINUTE,  1,           0, "%H:%M"   },
    {      1.0,       0, TMT_SECOND, 30, TMT_MINUTE,  1, TMT_MINUTE,  2,           0, "%H:%M"   },
    {      2.0,       0, TMT_MINUTE,  1, TMT_MINUTE,  5, TMT_MINUTE,  5,           0, "%H:%M"   },
    {      5.0,       0, TMT_MINUTE,  2, TMT_MINUTE, 10, TMT_MINUTE, 10,           0, "%H:%M"   },
    {     10.0,       0, TMT_MINUTE,  5, TMT_MINUTE, 20, TMT_MINUTE, 20,           0, "%H:%M"   },
    {     30.0,       0, TMT_MINUTE, 10, TMT_MINUTE, 30, TMT_HOUR,    1,           0, "%H:%M"   },
    {     60.0,       0, TMT_MINUTE, 30, TMT_HOUR,    1, TMT_HOUR,    2,           0, "%H:%M"   },
    {     60.0, 24*3600, TMT_MINUTE, 30, TMT_HOUR,    1, TMT_HOUR,    3,           0, "%a %H:%M"},
    {    140.0,       0, TMT_HOUR,    1, TMT_HOUR,    2, TMT_HOUR,    4,           0, "%a %H:%M"},
    {    180.0,       0, TMT_HOUR,    1, TMT_HOUR,    3, TMT_HOUR,    6,           0, "%a %H:%M"},
    {    300.0,       0, TMT_HOUR,    2, TMT_HOUR,    6, TMT_HOUR,   12,           0, "%a %H:%M"},
    {    600.0,       0, TMT_HOUR,    6, TMT_DAY,     1, TMT_DAY,     1,     24*3600, "%a %d %b"},
    {   1200.0,       0, TMT_HOUR,    6, TMT_DAY,     1, TMT_DAY,     1,     24*3600, "%d %b"   },
    {   1800.0,       0, TMT_HOUR,   12, TMT_DAY,     1, TMT_DAY,     2,     24*3600, "%a %d %b"},
    {   2400.0,       0, TMT_HOUR,   12, TMT_DAY,     1, TMT_DAY,     2,     24*3600, "%d %b"   },
    {   3600.0,       0, TMT_DAY,     1, TMT_WEEK,    1, TMT_WEEK,    1,   7*24*3600, "Week %V" },
    {  12000.0,       0, TMT_DAY,     1, TMT_MONTH,   1, TMT_MONTH,   1,  30*24*3600, "%B %Y"   },
    {  18000.0,       0, TMT_DAY,     2, TMT_MONTH,   1, TMT_MONTH,   1,  30*24*3600, "%B %Y"   },
    {  23000.0,       0, TMT_WEEK,    1, TMT_MONTH,   1, TMT_MONTH,   1,  30*24*3600, "%b %Y"   },
    {  32000.0,       0, TMT_WEEK,    1, TMT_MONTH,   1, TMT_MONTH,   1,  30*24*3600, "%b '%g"  },
    {  42000.0,       0, TMT_WEEK,    1, TMT_MONTH,   1, TMT_MONTH,   2,  30*24*3600, "%B %Y"   },
    {  52000.0,       0, TMT_WEEK,    1, TMT_MONTH,   1, TMT_MONTH,   2,  30*24*3600, "%b %Y"   },
    {  78000.0,       0, TMT_WEEK,    1, TMT_MONTH,   1, TMT_MONTH,   2,  30*24*3600, "%b '%g"  },
    {  84000.0,       0, TMT_WEEK,    2, TMT_MONTH,   1, TMT_MONTH,   3,  30*24*3600, "%B %Y"   },
    {  94000.0,       0, TMT_WEEK,    2, TMT_MONTH,   1, TMT_MONTH,   3,  30*24*3600, "%b %Y"   },
    { 120000.0,       0, TMT_WEEK,    2, TMT_MONTH,   1, TMT_MONTH,   3,  30*24*3600, "%b '%g"  },
    { 130000.0,       0, TMT_MONTH,   1, TMT_MONTH,   2, TMT_MONTH,   4,           0, "%Y-%m-%d"},
    { 142000.0,       0, TMT_MONTH,   1, TMT_MONTH,   3, TMT_MONTH,   6,           0, "%Y-%m-%d"},
    { 220000.0,       0, TMT_MONTH,   1, TMT_MONTH,   6, TMT_MONTH,  12,           0, "%Y-%m-%d"},
    { 400000.0,       0, TMT_MONTH,   2, TMT_MONTH,  12, TMT_MONTH,  12, 365*24*3600, "%Y"      },
    { 800000.0,       0, TMT_MONTH,   4, TMT_MONTH,  12, TMT_MONTH,  24, 365*24*3600, "%Y"      },
    {2000000.0,       0, TMT_MONTH,   6, TMT_MONTH,  12, TMT_MONTH,  24, 365*24*3600, "'%g"     },
    {     -1.0,       0, TMT_MONTH,   0, TMT_MONTH,   0, TMT_MONTH,   0,           0, ""        }
};

/* A grid of time set by hand: its units and steps are valid, it has a format, and it
 * has no more lines than the pixels of width between start and end: with steps of a
 * second in years it took forever, and with a step 0 it did not end */
int graph_time_grid_check(const graph_image_t *im, graph_ms_t start, graph_ms_t end,
                          long width, char *errbuf)
{
    static const struct { const char *name; double seconds; } units[] = {
        [TMT_MILLISECOND] = {"milliseconds", 0.001},
        [TMT_SECOND] = {"seconds", 1},       [TMT_MINUTE] = {"minutes", 60},
        [TMT_HOUR]   = {"hours", 3600},      [TMT_DAY]    = {"days", 86400},
        [TMT_WEEK]   = {"weeks", 7 * 86400}, [TMT_MONTH]  = {"months", 28 * 86400},
        [TMT_YEAR]   = {"years", 365 * 86400},
    };
    const struct { const char *name; tmt_t unit; long num; } parts[] = {
        {"grid", im->xlab_user.gridtm, im->xlab_user.gridst},
        {"major grid", im->xlab_user.mgridtm, im->xlab_user.mgridst},
        {"labels", im->xlab_user.labtm, im->xlab_user.labst},
    };

    if (!im->draw_x_grid || (im->xlab_user.minsec == -1.0))
        return 0;   /* there is none, or it is chosen for the range */

    if ((im->xlab_user.stst == NULL) || (im->xlab_user.precis < 0)) {
        graph_error(errbuf, "the grid of the bottom axis has no format of its labels");
        return -1;
    }
    double range = ((double)end - (double)start) / GRAPH_MS_PER_S;
    for (size_t i = 0; i < DIM(parts); i++) {
        if (((unsigned int)parts[i].unit >= DIM(units)) || (parts[i].num < 1)) {
            graph_error(errbuf, "invalid %s of the bottom axis: it has no unit or no step",
                        parts[i].name);
            return -1;
        }
        double lines = range / (units[parts[i].unit].seconds * (double)parts[i].num);
        if (lines > (double)width) {
            graph_error(errbuf, "the %s of the bottom axis, every %ld %s, has more lines than "
                                "the %ld pixels of the graph", parts[i].name, parts[i].num,
                                units[parts[i].unit].name, width);
            return -1;
        }
    }
    return 0;
}

/* The weeks start on Monday, as the number of the week of the labels (%V) */
#define FIRST_WEEKDAY 1

/* identify the point where the first gridline, label ... gets placed, in a unit of a
 * second or more: 0, or -1 if it can not be */
/* utc: not 0, as the flag GRAPH_FORCE_UTC_TIME, forces the UTC timezone */
static int grid_first_seconds(time_t start, tmt_t baseint, long basestep, int utc,
                              time_t *first)
{
    struct tm tm;

    if (graph_break_time(&start, &tm, utc) == NULL)
        return -1;
    /* The hour of the result can be at the other side of a change of the daylight saving
     * time: mktime has to find if it has it. With seconds and minutes it does not change
     * and, in the hour that is repeated, it says which of the two it is. */
    if (baseint >= TMT_HOUR)
        tm.tm_isdst = -1;
    switch (baseint) {
        case TMT_SECOND:
            tm.tm_sec -= tm.tm_sec % basestep;
            break;
        case TMT_MINUTE:
            tm.tm_sec = 0;
            tm.tm_min -= tm.tm_min % basestep;
            break;
        case TMT_HOUR:
            tm.tm_sec = 0;
            tm.tm_min = 0;
            tm.tm_hour -= tm.tm_hour % basestep;
            break;
        case TMT_DAY:
            /* we do NOT look at the basestep for this ... */
            tm.tm_sec = 0;
            tm.tm_min = 0;
            tm.tm_hour = 0;
            break;
        case TMT_WEEK:
            /* we do NOT look at the basestep for this ... */
            tm.tm_sec = 0;
            tm.tm_min = 0;
            tm.tm_hour = 0;
            tm.tm_mday -= tm.tm_wday - FIRST_WEEKDAY;
            if (tm.tm_wday == 0)
                tm.tm_mday -= 7; /* we want the *previous* week */
            break;
        case TMT_MONTH:
            tm.tm_sec = 0;
            tm.tm_min = 0;
            tm.tm_hour = 0;
            tm.tm_mday = 1;
            tm.tm_mon -= tm.tm_mon % basestep;
            break;
        case TMT_YEAR:
            tm.tm_sec = 0;
            tm.tm_min = 0;
            tm.tm_hour = 0;
            tm.tm_mday = 1;
            tm.tm_mon = 0;
            tm.tm_year -= (tm.tm_year + 1900) %basestep;
            break;
        case TMT_MILLISECOND:
            return -1;  /* it is not of seconds */
    }
    return graph_make_time_status(&tm, utc, first);
}

#define DAY_HOURS 24

/* The hours of the clock where a grid of hours can have a line are the multiples of this.
 * They are the ones of a step shorter than a day, that is counted again from every
 * midnight: with 5 they are 0, 5, 10, 15 and 20. A longer one goes on from a day to
 * another, and they are the hours that it goes through: with 36 they are 0 and 12. */
static long grid_hours(long basestep)
{
    if (basestep < DAY_HOURS)
        return basestep;
    long hours = DAY_HOURS;
    long rest = basestep % DAY_HOURS;
    while (rest != 0) {
        long next = hours % rest;
        hours = rest;
        rest = next;
    }
    return hours;
}

/* identify the point where the next gridline, label ... gets placed, in a unit of a
 * second or more: 0, or -1 if it can not be */
static int grid_next_seconds(time_t current, tmt_t baseint, long basestep, int utc,
                             time_t *next)
{
    struct tm tm;
    time_t    madetime = 0;
    int       made = -1;
    long      hours_step = baseint == TMT_HOUR ? grid_hours(basestep) : 1;

    /* The hours after the current one, if they are an hour of the clock of the grid. In
     * the hour that is repeated when the daylight saving time ends, the two have a line.
     * With a step that does not divide the day they can be after a midnight, that also
     * has a line: it is made below. */
    if ((baseint == TMT_HOUR) && ((basestep >= DAY_HOURS) || (DAY_HOURS % basestep == 0))) {
        long long hours = 0;
        time_t after = current;
        if (!__builtin_mul_overflow((long long)basestep, 3600LL, &hours) &&
            !__builtin_add_overflow((long long)current, hours, &hours) &&
            ((long long)(time_t)hours == hours))
            after = (time_t)hours;
        if ((after > current) && (graph_break_time(&after, &tm, utc) != NULL) &&
            (tm.tm_min == 0) && (tm.tm_sec == 0) && (tm.tm_hour % hours_step == 0)) {
            *next = after;
            return 0;
        }
    }

    /* The seconds are added to the time: a step of the template can be more than the
     * int of tm_sec has, and it went back in time for millions of lines */
    if (baseint == TMT_SECOND) {
        long long after = 0;
        if (__builtin_add_overflow((long long)current, (long long)basestep, &after) ||
            ((long long)(time_t)after != after))
            return -1;
        *next = (time_t)after;
        return 0;
    }

    if (graph_break_time(&current, &tm, utc) == NULL)
        return -1;

    /* let mktime figure this dst on its own: the lines stay at the same hours of the
     * clock after a change of the daylight saving time */
    if (baseint >= TMT_HOUR)
        tm.tm_isdst = -1;
    /* the lines of the days are at their start: if a day starts at 01:00, because its
     * midnight does not exist, the next one is at 00:00 */
    if (baseint >= TMT_DAY) {
        tm.tm_hour = 0;
        tm.tm_min = 0;
        tm.tm_sec = 0;
    }

    int       limit = 2;

    switch (baseint) {
        case TMT_MINUTE:
            limit = 120;
            break;
        case TMT_HOUR:
            limit = 2;
            break;
        default:
            limit = 2;
            break;
    }

    do {
        /* the fields of the date are int: a step that does not fit in them is not made */
        int *field = NULL;
        long add = basestep;
        switch (baseint) {
            case TMT_MINUTE:
                field = &tm.tm_min;
                break;
            case TMT_HOUR:
                /* from an hour that is not of the grid, to the next one that is. The
                 * midnight always is: without it the lines of a step of 5 hours went
                 * from the 20 to the 5 of the next day. */
                field = &tm.tm_hour;
                tm.tm_min = 0;
                tm.tm_sec = 0;
                add = basestep - tm.tm_hour % hours_step;
                if ((basestep < DAY_HOURS) && (tm.tm_hour + add > DAY_HOURS))
                    add = DAY_HOURS - tm.tm_hour;
                break;
            case TMT_DAY:
                field = &tm.tm_mday;
                break;
            case TMT_WEEK:
                field = &tm.tm_mday;
                if (__builtin_mul_overflow(basestep, 7L, &add))
                    return -1;
                break;
            case TMT_MONTH:
                field = &tm.tm_mon;
                break;
            case TMT_YEAR:
                field = &tm.tm_year;
                break;
            case TMT_SECOND:
            case TMT_MILLISECOND:
                return -1;  /* the seconds are above, the others are not of seconds */
        }
        long sum = 0;
        if ((field == NULL) || __builtin_add_overflow((long)*field, add, &sum) ||
            (sum > INT_MAX) || (sum < INT_MIN))
            return -1;
        *field = (int)sum;
        made = graph_make_time_status(&tm, utc, &madetime);
    /* this is necessary to skip impossible times like the daylight saving time skips */
    } while ((made != 0) && (limit-- >= 0));
    if (made != 0)
        return -1;

    /* An hour that does not exist, when the daylight saving time starts, is made the one
     * after it, that is not an hour of the grid: the lines were at these hours until the
     * next change. The line is at the next hour of the grid. With a step of a day or more
     * it is at the hour after it, as the ones of the days, and the next one at its hour. */
    for (int tries = 0; (baseint == TMT_HOUR) && (basestep < DAY_HOURS) && (tries < 2); tries++) {
        struct tm made_tm;
        if ((graph_break_time(&madetime, &made_tm, utc) == NULL) ||
            ((made_tm.tm_min == 0) && (made_tm.tm_sec == 0) &&
             (made_tm.tm_hour % basestep == 0)))
            break;
        made_tm.tm_hour = (int)(made_tm.tm_hour - made_tm.tm_hour % basestep + basestep);
        if (made_tm.tm_hour > DAY_HOURS)
            made_tm.tm_hour = DAY_HOURS;
        made_tm.tm_min = 0;
        made_tm.tm_sec = 0;
        made_tm.tm_isdst = -1;
        time_t aligned = 0;
        if ((graph_make_time_status(&made_tm, utc, &aligned) != 0) || (aligned <= current))
            break;
        madetime = aligned;
    }

    /* an hour that does not exist, or the one that is repeated, can be made a time that
     * is not after the current one: the grid has to go on */
    if ((baseint == TMT_HOUR) && (madetime <= current))
        madetime = current + basestep * 3600;
    /* a line that is not after the current one: the grid would not end */
    if (madetime <= current)
        return -1;

    *next = madetime;
    return 0;
}

/* The remainder of the division that is not negative, also before 1970 */
static graph_ms_t ms_floor_mod(graph_ms_t value, graph_ms_t divisor)
{
    graph_ms_t mod = value % divisor;
    return mod < 0 ? mod + divisor : mod;
}

/* The seconds of a time of milliseconds, rounded down also before 1970 */
static time_t ms_seconds(graph_ms_t time)
{
    graph_ms_t seconds = time / GRAPH_MS_PER_S;
    return (time_t)((time % GRAPH_MS_PER_S) < 0 ? seconds - 1 : seconds);
}

/* The seconds are a time of milliseconds */
static bool ms_fits(time_t seconds)
{
    return ((graph_ms_t)seconds < INT64_MAX / GRAPH_MS_PER_S) &&
           ((graph_ms_t)seconds > INT64_MIN / GRAPH_MS_PER_S);
}

/* The lines of milliseconds are at the multiples of the step since 1970, that are the
 * ones of every second with the steps that divide it. The others are in the clock of
 * the graph, at whole seconds. */
graph_ms_t graph_time_grid_first(graph_ms_t start, tmt_t baseint, long basestep, int utc)
{
    if (basestep < 1)
        return GRAPH_MS_NONE;
    if (baseint == TMT_MILLISECOND) {
        graph_ms_t mod = ms_floor_mod(start, basestep);
        return start >= INT64_MIN + mod ? start - mod : GRAPH_MS_NONE;
    }

    time_t seconds = ms_seconds(start);
    time_t first = 0;
    if ((grid_first_seconds(seconds, baseint, basestep, utc, &first) != 0) ||
        !ms_fits(first))
        return GRAPH_MS_NONE;
    return (graph_ms_t)first * GRAPH_MS_PER_S;
}

graph_ms_t graph_time_grid_next(graph_ms_t current, tmt_t baseint, long basestep, int utc)
{
    if ((basestep < 1) || (current == GRAPH_MS_NONE))
        return GRAPH_MS_NONE;
    if (baseint == TMT_MILLISECOND)
        return current <= INT64_MAX - basestep ? current + basestep : GRAPH_MS_NONE;

    time_t seconds = ms_seconds(current);
    time_t next = 0;
    if ((grid_next_seconds(seconds, baseint, basestep, utc, &next) != 0) || !ms_fits(next))
        return GRAPH_MS_NONE;
    return (graph_ms_t)next * GRAPH_MS_PER_S;
}

/* strftime with %L, the milliseconds of the time with three digits, that strftime does
 * not have. It returns what strftime returns: 0 if it does not fit. */
size_t graph_strftime(char *dst, size_t size, const char *format, const struct tm *tm, long ms)
{
    char with_ms[GRAPH_STRFTIME_FORMAT_MAX];
    size_t len = 0;
    const char *f = format;
    for (; (*f != '\0') && (len + 4 < sizeof(with_ms)); f++) {
        if ((f[0] == '%') && (f[1] == '%')) {
            with_ms[len++] = *f++;
            with_ms[len++] = *f;
        } else if ((f[0] == '%') && (f[1] == 'L')) {
            len += (size_t)snprintf(with_ms + len, sizeof(with_ms) - len, "%03ld", ms);
            f++;
        } else {
            with_ms[len++] = *f;
        }
    }
    if (*f != '\0')
        return 0;   /* the format does not fit */
    with_ms[len] = '\0';
    /* a format of the table or of the template, of strftime that takes any text */
    GRAPH_FORMAT_CHECKED_BEGIN
    size_t written = strftime(dst, size, with_ms, tm);
    GRAPH_FORMAT_CHECKED_END
    return written;
}

/* The milliseconds of each unit of a duration */
#define DURATION_SECOND 1000.0
#define DURATION_MINUTE (60 * DURATION_SECOND)
#define DURATION_HOUR   (60 * DURATION_MINUTE)
#define DURATION_DAY    (24 * DURATION_HOUR)
#define DURATION_WEEK   (7 * DURATION_DAY)

/* A duration that is calculated, as the ones of the lines of a grid, can have a rounding
 * error: one that is just under a number of up to six decimals is that number. If not, all
 * its parts would be cut to the ones of a bit less, as 0:59:59 for an hour. */
static double duration_total(double duration)
{
    double scale = 1;
    for (int decimals = 0; decimals <= 6; decimals++) {
        double digits = duration * scale;
        double nearest = round(digits);
        if (fabs(digits - nearest) <= 4 * DBL_EPSILON * digits)
            return nearest / scale;
        scale *= 10;
    }
    return duration;
}

/* A part of a duration of total milliseconds, in a unit, cut after its decimals. The
 * rounding error of the double is not cut: 1001 ms were 1.000 seconds, because 1.001 by
 * 1000 is a bit less than 1001. It is less than the one of duration_total: a part is
 * never 60 seconds. */
static double duration_part(double total, double part, double unit, int precision)
{
    double scale = pow(10.0, precision);
    double digits = part * scale / unit;
    if (!isfinite(digits))
        return part / unit;
    /* the part has the error of the total */
    double error = 2 * DBL_EPSILON * total * scale / unit;
    double nearest = round(digits);
    return (fabs(digits - nearest) <= error ? nearest : trunc(digits)) / scale;
}

int graph_strfduration(char *const dest, const size_t destlen,
                       const char *const fmt, const double duration)
{
    char     *d = dest, *const dbound = dest + destlen;
    const char *f;
    int       wlen = 0;
    const double total = duration_total(fabs(duration));

#define STORC(chr) do {             \
    if (wlen == INT_MAX)            \
        return -1;                  \
    wlen++;                         \
    if (d < dbound)                 \
        *d++ = (chr);               \
} while(0);

#define STORPF(part, unit) do {                                                     \
    double pval = duration_part(total, (part), (unit), precision);                  \
    ptrdiff_t avail = dbound - d;                                                   \
    if (avail < 0 || avail > INT_MAX)                                               \
        return -1;                                                                  \
    int r = snprintf(d, avail, zpad ? "%0*.*f" : "%*.*f", width, precision, pval);   \
    if (r < 0)                                                                      \
        return -1;                                                                  \
    d += r < avail ? r : avail;                                                     \
    if (INT_MAX-r < wlen)                                                           \
        return -1;                                                                  \
    wlen += r;                                                                      \
} while(0);

    if (duration < 0)
        STORC('-')
            for (f = fmt; *f; f++) {
            if (*f != '%') {
                STORC(*f)
            } else {
                int       zpad, width = 0, precision = 0;

                f++;

                if ((zpad = *f == '0'))
                    f++;

                /* a width and a precision that can be of a label */
                for (; isdigit((unsigned char)*f); f++) {
                    width = width * 10 + (*f - '0');
                    if (width > 40)
                        return -1;
                }

                if (*f == '.') {
                    f++;
                    for (; isdigit((unsigned char)*f); f++) {
                        precision = precision * 10 + (*f - '0');
                        if (precision > 15)
                            return -1;
                    }
                }

                switch (*f) {
                case '%':
                    STORC('%')
                    break;
                case 'W':
                    STORPF(total, DURATION_WEEK)
                    break;
                case 'd':
                    STORPF(fmod(total, DURATION_WEEK), DURATION_DAY)
                    break;
                case 'D':
                    STORPF(total, DURATION_DAY)
                    break;
                case 'h':
                    STORPF(fmod(total, DURATION_DAY), DURATION_HOUR)
                    break;
                case 'H':
                    STORPF(total, DURATION_HOUR)
                    break;
                case 'm':
                    STORPF(fmod(total, DURATION_HOUR), DURATION_MINUTE)
                    break;
                case 'M':
                    STORPF(total, DURATION_MINUTE)
                    break;
                case 's':
                    STORPF(fmod(total, DURATION_MINUTE), DURATION_SECOND)
                    break;
                case 'S':
                    STORPF(total, DURATION_SECOND)
                    break;
                case 'f':
                    STORPF(fmod(total, DURATION_SECOND), 1.0)
                    break;
                default:
                    return -1;
                }
            }
        }

    STORC('\0')
        if (destlen > 0)
        *(dbound - 1) = '\0';

    return wlen - 1;

#undef STORC
#undef STORPF
}

/* The date of a value, in UTC or in the local time zone as the ones of the axis of time.
 * It is false if the value is not a time that has a date. */
bool graph_timestamp_to_tm(struct tm *tm, long *ms, double timestamp, int utc)
{
    /* not a NAN, and in the range of the integers */
    if (!(fabs(timestamp) < 1e15))
        return false;

    /* the second of the time, also before 1970, and its milliseconds */
    double seconds = floor(timestamp);
    long fraction = lround((timestamp - seconds) * GRAPH_MS_PER_S);
    if (fraction >= GRAPH_MS_PER_S) {
        seconds += 1;
        fraction = 0;
    }
    time_t ts = (time_t) seconds;
    if (ms != NULL)
        *ms = fraction;
    return graph_break_time(&ts, tm, utc) != NULL;
}

/* The grid of the ranges that are longer than the ones of the table: lines of years, with
 * a label of four digits every GRID_YEARS_LABEL_PIXELS at least. The steps are 1, 2 or 5
 * by a power of 10 years, and the lines are at their multiples. */
#define GRID_YEARS_MINSEC       3000000.0
#define GRID_YEARS_LABEL_PIXELS 50.0
#define GRID_YEAR_SECONDS       (365.2425 * 86400)

static void grid_years(xlab_t *grid, double seconds_per_pixel)
{
    double years = GRID_YEARS_LABEL_PIXELS * seconds_per_pixel / GRID_YEAR_SECONDS;
    long step = 1;
    long minor = 1;
    /* up to 1e9 years: more than the times of milliseconds have */
    for (long power = 1; power <= 100000000; power *= 10) {
        static const struct { long step, minor; } steps[] = {{1, 1}, {2, 1}, {5, 1}};
        bool found = false;
        for (size_t i = 0; !found && (i < DIM(steps)); i++) {
            step = steps[i].step * power;
            /* a line every year between the labels of 1, 2 and 5 years; in the others
             * one between the labels of 1 and of 2, and four between the ones of 5 */
            minor = power == 1 ? 1 : (steps[i].step == 1 ? power / 2 : power);
            found = (double)step >= years;
        }
        if (found)
            break;
    }
    grid->gridtm = TMT_YEAR;
    grid->gridst = minor;
    grid->mgridtm = TMT_YEAR;
    grid->mgridst = step;
    grid->labtm = TMT_YEAR;
    grid->labst = step;
    /* the label is at the line of its year, not in the middle of it as the ones of the
     * table, where the lines of the years are far */
    grid->precis = 0;
    grid->stst = "%Y";
}

/* The lines of a grid are not more than the pixels: the ones of the table by its
 * seconds of a pixel, and the ones of the template by graph_time_grid_check. With
 * more than these ones the grid is left as it is, for the drawing to end. */
static bool grid_lines_left(long *lines)
{
    if (*lines <= 0)
        return false;
    (*lines)--;
    return true;
}

void graph_vertical_grid(graph_image_t *im, xvg_canvas_t *canvas)
{
    int       xlab_sel; /* which sort of label and grid ? */
    graph_ms_t ti, tilab, timajor;
    double    factor;
    char      graph_label[100];
    struct tm tm;

    /* the type of time grid is determined by finding
       the number of seconds per pixel in the graph */
    if (im->xlab_user.minsec == -1.0) {
        factor = (double) (im->end - im->start) / GRAPH_MS_PER_S / (double) im->xsize;
        xlab_sel = 0;
        while (xlab[xlab_sel + 1].minsec != -1.0 && xlab[xlab_sel + 1].minsec <= factor) {
            xlab_sel++;
        }               /* pick the last one */
        while ((xlab_sel > 0 && xlab[xlab_sel - 1].minsec == xlab[xlab_sel].minsec) &&
               ((graph_ms_t)xlab[xlab_sel].length * GRAPH_MS_PER_S > (im->end - im->start))) {
            xlab_sel--;
        } /* go back to the smallest size */
        im->xlab_user.gridtm = xlab[xlab_sel].gridtm;
        im->xlab_user.gridst = xlab[xlab_sel].gridst;
        im->xlab_user.mgridtm = xlab[xlab_sel].mgridtm;
        im->xlab_user.mgridst = xlab[xlab_sel].mgridst;
        im->xlab_user.labtm = xlab[xlab_sel].labtm;
        im->xlab_user.labst = xlab[xlab_sel].labst;
        im->xlab_user.precis = xlab[xlab_sel].precis;
        im->xlab_user.stst = xlab[xlab_sel].stst;
        if ((im->week_format != NULL) && (xlab[xlab_sel].labtm == TMT_WEEK))
            im->xlab_user.stst = im->week_format;
        /* the last row of the table has lines every 6 months: in a range of centuries
         * they were thousands of lines, and the labels were over each other */
        if (factor >= GRID_YEARS_MINSEC)
            grid_years(&im->xlab_user, factor);
    }

    /* the lines before the start are not drawn, and neither the ones over others */
    long lines = 8 * (im->xsize > 0 ? im->xsize : 1) + 64;

    /* y coords are the same for every line ... */
    double y0 = im->yorigin;
    double y1 = im->yorigin - im->ysize;
    /* paint the minor grid */
    if (!(im->extra_flags & GRAPH_NOMINOR)) {
        for (ti = graph_time_grid_first(im->start,
                                  im->xlab_user.gridtm,
                                  im->xlab_user.gridst,
                                  im->extra_flags & GRAPH_FORCE_UTC_TIME),
             timajor = graph_time_grid_first(im->start,
                             im->xlab_user.mgridtm,
                             im->xlab_user.mgridst,
                             im->extra_flags & GRAPH_FORCE_UTC_TIME);
             ti < im->end && ti != GRAPH_MS_NONE && grid_lines_left(&lines);
             ti = graph_time_grid_next(ti,
                            im->xlab_user.gridtm,
                            im->xlab_user.gridst,
                            im->extra_flags & GRAPH_FORCE_UTC_TIME)
            ) {
            /* are we inside the graph ? */
            if (ti < im->start || ti > im->end)
                continue;
            while (timajor < ti && timajor != GRAPH_MS_NONE && grid_lines_left(&lines)) {
                timajor = graph_time_grid_next(timajor,
                                         im->xlab_user.mgridtm,
                                         im->xlab_user.mgridst,
                                         im->extra_flags & GRAPH_FORCE_UTC_TIME);
            }
            if ((timajor == GRAPH_MS_NONE) || (timajor < ti))
                break;  /* fail in case of problems with time increments */
            if (ti == timajor)
                continue;   /* skip as falls on major grid line */
            double x0 = graph_xtr(im, ti);
            graph_line(canvas, x0, y1 - 2, x0, y1, GRAPH_GRIDWIDTH, &im->graph_col[GRC_GRID]);
            graph_line(canvas, x0, y0, x0, y0 + 2, GRAPH_GRIDWIDTH, &im->graph_col[GRC_GRID]);
            graph_dashed_line(canvas, x0, y0 + 1, x0, y1 - 1, GRAPH_GRIDWIDTH,
                              &im->graph_col[GRC_GRID], im->grid_dash, 2, 0);
        }
    }

    /* paint the major grid */
    lines = 8 * (im->xsize > 0 ? im->xsize : 1) + 64;
    for (ti = graph_time_grid_first(im->start,
                              im->xlab_user.mgridtm,
                              im->xlab_user.mgridst,
                              im->extra_flags & GRAPH_FORCE_UTC_TIME);
         ti < im->end && ti != GRAPH_MS_NONE && grid_lines_left(&lines);
         ti = graph_time_grid_next(ti,
                             im->xlab_user.mgridtm,
                             im->xlab_user.mgridst,
                             im->extra_flags & GRAPH_FORCE_UTC_TIME)
        ) {
        /* are we inside the graph ? */
        if (ti < im->start || ti > im->end)
            continue;
        double x0 = graph_xtr(im, ti);
        graph_line(canvas, x0, y1 - 2, x0, y1, GRAPH_MGRIDWIDTH, &im->graph_col[GRC_MGRID]);
        graph_line(canvas, x0, y0, x0, y0 + 3, GRAPH_MGRIDWIDTH, &im->graph_col[GRC_MGRID]);
        graph_dashed_line(canvas, x0, y0 + 3, x0, y1 - 2, GRAPH_MGRIDWIDTH,
                          &im->graph_col[GRC_MGRID], im->grid_dash, 2 , 0);
    }
    /* paint the labels below the graph: the precision is in seconds */
    graph_ms_t half = (graph_ms_t)im->xlab_user.precis * GRAPH_MS_PER_S / 2;
    if ((half < 0) || (im->start < INT64_MIN + half))
        return; /* a start that has no time before it */
    lines = 8 * (im->xsize > 0 ? im->xsize : 1) + 64;
    for (ti = graph_time_grid_first(im->start - half,
                         im->xlab_user.labtm,
                         im->xlab_user.labst,
                         im->extra_flags & GRAPH_FORCE_UTC_TIME);
         (ti != GRAPH_MS_NONE) && (ti <= (im->end - half)) && grid_lines_left(&lines);
         ti = graph_time_grid_next(ti,
                             im->xlab_user.labtm,
                             im->xlab_user.labst,
                             im->extra_flags & GRAPH_FORCE_UTC_TIME)
        ) {
        tilab = ti + half;  /* correct time for the label */
        /* are we inside the graph ? */
        if (tilab < im->start || tilab > im->end)
            continue;

        long ms = (long)ms_floor_mod(tilab, GRAPH_MS_PER_S);
        time_t seconds = ms_seconds(tilab);
        if (graph_break_time(&seconds, &tm, im->extra_flags & GRAPH_FORCE_UTC_TIME) == NULL)
            continue;
        if (graph_strftime(graph_label, sizeof(graph_label), im->xlab_user.stst, &tm, ms) == 0)
            graph_label[0] = '\0';

        graph_text(im, canvas, graph_xtr(im, tilab), y0 + 3,
                 &im->graph_col[GRC_FONT],
                 im->text_prop[TEXT_PROP_AXIS].font,
                 im->text_prop[TEXT_PROP_AXIS].size, 0.0, GRAPH_GFX_H_CENTER, GRAPH_GFX_V_TOP, graph_label);
    }

}
