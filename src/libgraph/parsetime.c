// SPDX-License-Identifier: GPL-2.0-only OR BSD-3-Clause
// SPDX-FileCopyrightText: Copyright (C) 1993, 1994 Thomas Koenig
// SPDX-FileCopyrightText: Copyright (C) 1993 David Parsons
// SPDX-FileCopyrightText: Copyright (C) 1999 Oleg Cherevko (aka Olwi Deer)
// SPDX-FileCopyrightText: Copyright (C) 1999 Tobi Oetiker
// SPDX-FileContributor: Thomas Koenig
// SPDX-FileContributor: David Parsons
// SPDX-FileContributor: Oleg Cherevko (aka Olwi Deer)
// SPDX-FileContributor: Tobi Oetiker

/*
 * The BNF-like specification of the time syntax parsed is below:
 *
 * As usual, [ X ] means that X is optional, { X } means that X may
 * be either omitted or specified as many times as needed,
 * alternatives are separated by |, brackets are used for grouping.
 * (# marks the beginning of comment that extends to the end of line)
 *
 * TIME-SPECIFICATION ::= TIME-REFERENCE [ OFFSET-SPEC ] |
 *                        OFFSET-SPEC   |
 *                        ( START | END ) OFFSET-SPEC
 *
 * TIME-REFERENCE ::= NOW | TIME-OF-DAY-SPEC [ DAY-SPEC-1 ] |
 *                        [ TIME-OF-DAY-SPEC ] DAY-SPEC-2
 *
 * TIME-OF-DAY-SPEC ::= NUMBER (':') NUMBER [am|pm] | # HH:MM
 *                     'noon' | 'midnight' | 'teatime'
 *
 * DAY-SPEC-1 ::= NUMBER '/' NUMBER '/' NUMBER |  # MM/DD/[YY]YY
 *                NUMBER '.' NUMBER '.' NUMBER |  # DD.MM.[YY]YY
 *                NUMBER                          # Seconds since 1970
 *                NUMBER                          # YYYYMMDD
 *
 * DAY-SPEC-2 ::= MONTH-NAME NUMBER [NUMBER] |    # Month DD [YY]YY
 *                'yesterday' | 'today' | 'tomorrow' |
 *                DAY-OF-WEEK
 *
 * OFFSET-SPEC ::= '+'|'-' NUMBER TIME-UNIT { ['+'|'-'] NUMBER TIME-UNIT }
 *
 * TIME-UNIT ::= SECONDS | MINUTES | HOURS |
 *               DAYS | WEEKS | MONTHS | YEARS
 *
 * NOW ::= 'now' | 'n'
 *
 * START ::= 'start' | 's'
 * END   ::= 'end' | 'e'
 *
 * SECONDS ::= 'seconds' | 'second' | 'sec' | 's'
 * MINUTES ::= 'minutes' | 'minute' | 'min' | 'm'
 * HOURS   ::= 'hours' | 'hour' | 'hr' | 'h'
 * DAYS    ::= 'days' | 'day' | 'd'
 * WEEKS   ::= 'weeks' | 'week' | 'wk' | 'w'
 * MONTHS  ::= 'months' | 'month' | 'mon'
 * YEARS   ::= 'years' | 'year' | 'yr' | 'y'
 *
 * MONTH-NAME ::= 'jan' | 'january' | 'feb' | 'february' | 'mar' | 'march' |
 *                'apr' | 'april' | 'may' | 'jun' | 'june' | 'jul' | 'july' |
 *                'aug' | 'august' | 'sep' | 'september' | 'oct' | 'october' |
 *                'nov' | 'november' | 'dec' | 'december'
 *
 * DAY-OF-WEEK ::= 'sunday' | 'sun' | 'monday' | 'mon' | 'tuesday' | 'tue' |
 *                 'wednesday' | 'wed' | 'thursday' | 'thu' | 'friday' | 'fri' |
 *                 'saturday' | 'sat'
 *
 *
 * In rrdtool the 'm' time unit can mean either minutes or months, guessed
 * from the context.  Here it is always minutes, as in the durations of MQL:
 * the months are 'mon'.
 *
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stdlib.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "libgraph/parsetime.h"
#include "libutils/common.h"

#define TIME_OK NULL

typedef enum {
    ABSOLUTE_TIME,
    RELATIVE_TO_START_TIME,
    RELATIVE_TO_END_TIME,
    RELATIVE_TO_EPOCH
} graph_timetype_t;

typedef struct graph_time_value {
    graph_timetype_t type;
    long long offset;   /* milliseconds, seconds, minutes and hours, in milliseconds */
    long ms;            /* the milliseconds of the time of an absolute one, 0 to 999 */
    /* the months (and years) and the days of the offsets, that are added to the date in
     * that order: a month from the 31th of a month is the last day of the other one */
    long months;
    long days;
    struct tm tm;
} graph_time_value_t;

enum { /* symbols */
    MIDNIGHT,
    NOON,
    TEATIME,
    PM,
    AM,
    YESTERDAY,
    TODAY,
    TOMORROW,
    NOW,
    START,
    END,
    EPOCH,
    MILLISECONDS,
    SECONDS,
    MINUTES,
    HOURS,
    DAYS,
    WEEKS,
    MONTHS,
    YEARS,
    NUMBER,
    PLUS,
    MINUS,
    DOT,
    COLON,
    SLASH,
    ID,
    JUNK,
    JAN,
    FEB,
    MAR,
    APR,
    MAY,
    JUN,
    JUL,
    AUG,
    SEP,
    OCT,
    NOV,
    DEC,
    SUN,
    MON,
    TUE,
    WED,
    THU,
    FRI,
    SAT
};

/* the below is for plus_minus() */
#define PREVIOUS_OP    (-1)

/* The biggest numbers of an offset: the ones of milliseconds, seconds, minutes and hours
 * are added as milliseconds, and the others to the fields of a date. */
#define OFFSET_SECONDS_MAX  100000000000LL
#define OFFSET_DATE_MAX     1000000L
/* The days or months (with the years) added in all the offsets: the ones of the time
 * that is the base are added after them, and they have to fit in an int */
#define OFFSET_DATE_SUM_MAX (INT_MAX / 4)
/* The last year of a time */
#define TIME_YEAR_MAX       9999

/* parse translation table - table driven parsers can be your FRIEND!
 */
typedef struct {
    char     *name;  /* token name */
    int       value; /* token id */
} special_token_t;

static const special_token_t various_words[] = {
    { "midnight",  MIDNIGHT  }, /* 00:00:00 of today or tomorrow */
    { "noon",      NOON      }, /* 12:00:00 of today or tomorrow */
    { "teatime",   TEATIME   }, /* 16:00:00 of today or tomorrow */
    { "am",        AM        }, /* morning times for 0-12 clock */
    { "pm",        PM        }, /* evening times for 0-12 clock */
    { "tomorrow",  TOMORROW  },
    { "yesterday", YESTERDAY },
    { "today",     TODAY     },
    { "now",       NOW       },
    { "n",         NOW       },
    { "start",     START     },
    { "s",         START     },
    { "end",       END       },
    { "e",         END       },
    { "epoch",     EPOCH     },
    { "jan",       JAN       },
    { "feb",       FEB       },
    { "mar",       MAR       },
    { "apr",       APR       },
    { "may",       MAY       },
    { "jun",       JUN       },
    { "jul",       JUL       },
    { "aug",       AUG       },
    { "sep",       SEP       },
    { "oct",       OCT       },
    { "nov",       NOV       },
    { "dec",       DEC       },
    { "january",   JAN       },
    { "february",  FEB       },
    { "march",     MAR       },
    { "april",     APR       },
    { "may",       MAY       },
    { "june",      JUN       },
    { "july",      JUL       },
    { "august",    AUG       },
    { "september", SEP       },
    { "october",   OCT       },
    { "november",  NOV       },
    { "december",  DEC       },
    { "sunday",    SUN       },
    { "sun",       SUN       },
    { "monday",    MON       },
    { "mon",       MON       },
    { "tuesday",   TUE       },
    { "tue",       TUE       },
    { "wednesday", WED       },
    { "wed",       WED       },
    { "thursday",  THU       },
    { "thu",       THU       },
    { "friday",    FRI       },
    { "fri",       FRI       },
    { "saturday",  SAT       },
    { "sat",       SAT       },
    { NULL,        0         } /*** SENTINEL ***/
};

static const special_token_t time_multipliers[] = {
    { "ms",      MILLISECONDS   }, /* milliseconds */
    { "msec",    MILLISECONDS   },
    { "millisecond", MILLISECONDS },
    { "milliseconds", MILLISECONDS },
    { "second",  SECONDS        }, /* seconds multiplier */
    { "seconds", SECONDS        }, /* (pluralized) */
    { "sec",     SECONDS        }, /* (generic) */
    { "s",       SECONDS        }, /* (short generic) */
    { "minute",  MINUTES        }, /* minutes multiplier */
    { "minutes", MINUTES        }, /* (pluralized) */
    { "min",     MINUTES        }, /* (generic) */
    { "m",       MINUTES        }, /* (short generic) as in the durations of MQL */
    { "hour",    HOURS          }, /* hours ... */
    { "hours",   HOURS          }, /* (pluralized) */
    { "hr",      HOURS          }, /* (generic) */
    { "h",       HOURS          }, /* (short generic) */
    { "day",     DAYS           }, /* days ... */
    { "days",    DAYS           }, /* (pluralized) */
    { "d",       DAYS           }, /* (short generic) */
    { "week",    WEEKS          }, /* week ... */
    { "weeks",   WEEKS          }, /* (pluralized) */
    { "wk",      WEEKS          }, /* (generic) */
    { "w",       WEEKS          }, /* (short generic) */
    { "month",   MONTHS         }, /* week ... */
    { "months",  MONTHS         }, /* (pluralized) */
    { "mon",     MONTHS         }, /* (generic) */
    { "year",    YEARS          }, /* year ... */
    { "years",   YEARS          }, /* (pluralized) */
    { "yr",      YEARS          }, /* (generic) */
    { "y",       YEARS          }, /* (short generic) */
    { NULL,      0              }  /*** SENTINEL ***/
};

#define MAX_ERR_MSG_LEN    256
typedef struct {
    /* context dependent list of specials for parser to recognize,
       required for us to be able distinguish between 'mon' as 'month'
       and 'mon' as 'monday' */
    const special_token_t *specials;
    const char **scp; /* scanner - pointer at arglist */
    char scc;         /* scanner - count of remaining arguments */
    const char *sct;  /* scanner - next char pointer in current argument */
    int need;         /* scanner - need to advance to next argument */
    char *sc_token;   /* scanner - token buffer */
    size_t sc_len;    /* scanner - length of token buffer */
    int sc_tokid;     /* scanner - token id */
    int op;              /* plus_minus - last operation */
    bool utc;            /* the times are in UTC, not in the local time zone */
    graph_ms_t now;      /* the same one for the start and the end */
    bool date;           /* a date was given */
    bool time_of_day;    /* a time of day was given */
    bool calendar;       /* a date of the calendar was given, not the seconds since 1970 */
    char errmsg[MAX_ERR_MSG_LEN];
} pase_time_ctx_t;

/* Days from 1970-01-01 to the first day of a month, that can be out of 0-11 */
static long long days_to_month(long long year, long long mon)
{
    year += mon / 12;
    mon %= 12;
    if (mon < 0) {
        mon += 12;
        year--;
    }
    /* the year starts in March: the day of February that some years have is the last */
    long long y = mon < 2 ? year - 1 : year;
    long long m = mon < 2 ? mon + 10 : mon - 2;
    long long era = (y >= 0 ? y : y - 399) / 400;
    long long yoe = y - era * 400;
    long long doy = (153 * m + 2) / 5;
    long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

/* The quotient that is rounded down, also for the times before 1970 */
static long long ms_floor_div(long long value, long long divisor)
{
    long long quotient = value / divisor;
    return (value % divisor) < 0 ? quotient - 1 : quotient;
}

/* The date of a time, in UTC or in the local time zone */
struct tm *graph_break_time(const time_t *time, struct tm *tm, bool utc)
{
    return utc ? gmtime_r(time, tm) : localtime_r(time, tm);
}

/* The time of a date, that can have fields out of their range. A second before 1970 is
 * -1, that is not an error: it returns -1 if the date can not be a time. */
static int make_time(struct tm *tm, bool utc, time_t *time)
{
    if (!utc) {
        /* mktime sets the day of the week of the date that it makes */
        tm->tm_wday = -1;
        *time = mktime(tm);
        return (*time == (time_t)-1) && (tm->tm_wday == -1) ? -1 : 0;
    }

    long long days = days_to_month(1900 + (long long)tm->tm_year, tm->tm_mon) + tm->tm_mday - 1;
    *time = (time_t)(days * 86400 + (long long)tm->tm_hour * 3600 + (long long)tm->tm_min * 60 +
                     tm->tm_sec);
    return 0;
}

/* The time of a date, that can have fields out of their range, or -1 */
time_t graph_make_time(struct tm *tm, bool utc)
{
    time_t time;
    return make_time(tm, utc, &time) == 0 ? time : (time_t)-1;
}

int graph_make_time_status(struct tm *tm, bool utc, time_t *time)
{
    return make_time(tm, utc, time);
}

/* The time of a date that has the tm_isdst of a time near it. In the hour that is
 * repeated when the daylight saving time ends it is the one of that time, and not the
 * one that mktime would choose. If the date does not have that daylight saving time,
 * mktime moves its hour: then mktime has to find it. It returns -1 if the date can not
 * be a time. */
static int make_time_near(struct tm *tm, bool utc, time_t *time)
{
    if (utc || (tm->tm_isdst < 0))
        return make_time(tm, utc, time);

    struct tm want = *tm;
    if ((make_time(tm, utc, time) == 0) && (tm->tm_hour == want.tm_hour) &&
        (tm->tm_min == want.tm_min))
        return 0;

    *tm = want;
    tm->tm_isdst = -1;
    return make_time(tm, utc, time);
}

/* Days of a month, that can be out of 0-11 */
static long long month_days(long long year, long long mon)
{
    return days_to_month(year, mon + 1) - days_to_month(year, mon);
}

/* Add the months and then the days of the offsets to a date: the day of the month is
 * the last one of the month that is reached if it does not have it, as from the 31th
 * of March a month before is the 29th or the 28th of February. It returns -1 if the
 * year is out of range. */
static int add_calendar(struct tm *tm, const struct graph_time_value *tv)
{
    long long year = 1900 + (long long)tm->tm_year;
    long long mon = tm->tm_mon;
    long long mday = tm->tm_mday;

    if (tv->months != 0) {
        /* a day out of its month, as yesterday from the first one, is in its own month
         * before the months are added */
        while (mday < 1) {
            mon--;
            mday += month_days(year, mon);
        }
        while (mday > month_days(year, mon)) {
            mday -= month_days(year, mon);
            mon++;
        }
        mon += tv->months;
    }
    year += mon / 12;
    mon %= 12;
    if (mon < 0) {
        mon += 12;
        year--;
    }
    /* the days can take it back to the first year, or to the last */
    if ((year < 0) || (year > TIME_YEAR_MAX + 1))
        return -1;
    if ((tv->months != 0) && (mday > month_days(year, mon)))
        mday = month_days(year, mon);

    tm->tm_year = (int)(year - 1900);
    tm->tm_mon = (int)mon;
    tm->tm_mday = (int)(mday + tv->days);
    return 0;
}

/* Local functions */
static void ensure_mem_free(pase_time_ctx_t *ctx)
{
    if (ctx->sc_token) {
        sfree(&ctx->sc_token);
    }
}

/*
 * A hack to compensate for the lack of the C++ exceptions
 *
 * Every function func that might generate parsing "exception"
 * should return TIME_OK (aka NULL) or pointer to the error message,
 * and should be called like this: try(func(args));
 *
 * if the try is not successful it will reset the token pointer ...
 *
 * [NOTE: when try(...) is used as the only statement in the "if-true"
 *  part of the if statement that also has an "else" part it should be
 *  either enclosed in the curly braces (despite the fact that it looks
 *  like a single statement) or NOT followed by the ";"]
 */
#define try(c, b)    { \
        char *_e; \
        if((_e=(b))) { \
            ensure_mem_free((c)); \
            return _e; \
        } \
    }

/*
 * The panic() function was used in the original code to die, we redefine
 * it as macro to start the chain of ascending returns that in conjunction
 * with the try(b) above will simulate a sort of "exception handling"
 */

#define panic(e)    { return (e); }

/*
 * ve() and e() are used to set the return error,
 * the most appropriate use for these is inside panic(...)
 */

static char *ve(pase_time_ctx_t *ctx, char *fmt, va_list ap)
{
    vsnprintf(ctx->errmsg, MAX_ERR_MSG_LEN, fmt, ap);
    ensure_mem_free(ctx);
    return (ctx->errmsg);
}

static char *e(pase_time_ctx_t *ctx, char *fmt, ...)
{
    va_list   ap;
    va_start(ap, fmt);
    char *err = ve(ctx, fmt, ap);
    va_end(ap);
    return (err);
}

/* parse a token, checking if it's something special to us */
static int parse_token(pase_time_ctx_t *ctx, char *arg)
{
    for (int i = 0; ctx->specials[i].name != NULL; i++) {
        if (strcasecmp(ctx->specials[i].name, arg) == 0)
            return ctx->sc_tokid = ctx->specials[i].value;
    }

    /* not special - must be some random id */
    return ctx->sc_tokid = ID;
}

/* init_scanner() sets up the scanner to eat arguments */
static char *init_scanner(pase_time_ctx_t *ctx, int argc, const char **argv)
{
    ctx->scp = argv;
    ctx->scc = argc;
    ctx->need = 1;
    ctx->sc_len = 1;

    while (argc-- > 0)
        ctx->sc_len += strlen(*argv++);

    ctx->sc_token = (char *) malloc(ctx->sc_len * sizeof(char));
    if (ctx->sc_token == NULL)
        return "Failed to allocate memory";
    return TIME_OK;
}

/* token() fetches a token from the input stream */
static int token(pase_time_ctx_t *ctx)
{
    while (1) {
        /* every token ends with its '\0': cleaning the whole buffer here made the scan of
         * a long text quadratic */
        ctx->sc_token[0] = '\0';
        ctx->sc_tokid = EOF;
        int idx = 0;

        /* if we need to read another argument, walk along the argument list;
         * when we fall off the arglist, we'll just return EOF forever
         */
        if (ctx->need) {
            if (ctx->scc < 1)
                return ctx->sc_tokid;
            ctx->sct = *ctx->scp;
            ctx->scp++;
            ctx->scc--;
            ctx->need = 0;
        }
        /* eat whitespace now - if we walk off the end of the argument,
         * we'll continue, which puts us up at the top of the while loop
         * to fetch the next argument in
         */
        while (isspace((unsigned char) *ctx->sct) || *ctx->sct == '_' || *ctx->sct == ',')
            ++ctx->sct;
        if (!*ctx->sct) {
            ctx->need = 1;
            continue;
        }

        /* preserve the first character of the new token */
        ctx->sc_token[0] = *ctx->sct++;
        ctx->sc_token[1] = '\0';   /* a token of a character, as ':' */

        /* then see what it is */
        if (isdigit((unsigned char) (ctx->sc_token[0]))) {
            while (isdigit((unsigned char) (*ctx->sct)))
                ctx->sc_token[++idx] = *ctx->sct++;
            ctx->sc_token[++idx] = '\0';
            return ctx->sc_tokid = NUMBER;
        } else if (isalpha((unsigned char) (ctx->sc_token[0]))) {
            while (isalpha((unsigned char) (*ctx->sct)))
                ctx->sc_token[++idx] = *ctx->sct++;
            ctx->sc_token[++idx] = '\0';
            return parse_token(ctx, ctx->sc_token);
        } else {
            switch (ctx->sc_token[0]) {
            case ':':
                return ctx->sc_tokid = COLON;
            case '.':
                return ctx->sc_tokid = DOT;
            case '+':
                return ctx->sc_tokid = PLUS;
            case '-':
                return ctx->sc_tokid = MINUS;
            case '/':
                return ctx->sc_tokid = SLASH;
            default:
                /* a character that is not of a time: it is not the end of the text */
                return ctx->sc_tokid = JUNK;
            }
        }
    }
}

/* expect2() gets a token and complains if it's not the token we want */
static char *expect2(pase_time_ctx_t *ctx, int desired, char *complain_fmt, ...)
{
    va_list   ap;
    va_start(ap, complain_fmt);
    if (token(ctx) != desired) {
        char *msg = ve(ctx, complain_fmt, ap);
        va_end(ap);
        panic(msg);
    }
    va_end(ap);
    return TIME_OK;
}

/* plus_minus() is used to parse a single NUMBER TIME-UNIT pair
 *              for the OFFSET-SPEC.
 *              It leaves prefetched the token after the pair. */
static char *plus_minus(pase_time_ctx_t *ctx, graph_time_value_t * ptv, int doop)
{
    if (doop >= 0) {
        ctx->op = doop;
        try(ctx, expect2 (ctx, NUMBER, "There should be number after '%c'", ctx->op == PLUS ? '+' : '-'));
    }
    /* if doop is < 0 then we repeat the previous op
     * with the prefetched number */

    errno = 0;
    long long number = strtoll(ctx->sc_token, NULL, 10);
    if ((errno != 0) || (number > OFFSET_SECONDS_MAX)) {
        panic(e(ctx, "the number %s of the offset is too big", ctx->sc_token));
    }
    long long delta = number;
    long long sign = (ctx->op == PLUS) ? 1 : -1;
    long *field = NULL;
    long unit = 1;  /* of the field */

    switch (token(ctx)) {
    case YEARS:
        field = &ptv->months;
        unit = 12;
        break;
    case MONTHS:
        field = &ptv->months;
        break;
    case WEEKS:
        field = &ptv->days;
        unit = 7;
        break;
    case DAYS:
        field = &ptv->days;
        break;
    case HOURS:
        delta *= 60 * 60 * 1000;
        break;
    case MINUTES:
        delta *= 60 * 1000;
        break;
    case SECONDS:
        delta *= 1000;
        break;
    case MILLISECONDS:
        break;
    case ID:
        panic(e(ctx, "unknown time unit '%s' after %lld", ctx->sc_token, delta));
        break;
    default:
        /* without unit they are seconds: the token is of what comes after */
        if (__builtin_add_overflow(ptv->offset, sign * delta * 1000, &ptv->offset))
            panic(e(ctx, "the offsets are too big"));
        return TIME_OK;
    }

    if (field != NULL) {
        if (delta > OFFSET_DATE_MAX) {
            panic(e(ctx, "the number %lld of the offset is too big", delta));
        }
        long sum = *field + (long)(sign * delta) * unit;
        if ((sum > OFFSET_DATE_SUM_MAX) || (sum < -OFFSET_DATE_SUM_MAX))
            panic(e(ctx, "the offsets are too big"));
        *field = sum;
    } else if (__builtin_add_overflow(ptv->offset, sign * delta, &ptv->offset)) {
        panic(e(ctx, "the offsets are too big"));
    }

    token(ctx);
    return TIME_OK;
}

/* tod() computes the time of day (TIME-OF-DAY-SPEC) */
static char *tod(pase_time_ctx_t *ctx, graph_time_value_t * ptv)
{
    int hour, minute = 0;
    int tlen;

    /* save token status in  case we must abort */
    int scc_sv = ctx->scc;
    int need_sv = ctx->need;
    const char *sct_sv = ctx->sct;
    int sc_tokid_sv = ctx->sc_tokid;

    tlen = strlen(ctx->sc_token);

    /* first pick out the time of day - we assume a HH (COLON|DOT) MM time */
    if (tlen > 2)
        return TIME_OK;

    hour = atoi(ctx->sc_token);

    token(ctx);
    if (ctx->sc_tokid == SLASH || ctx->sc_tokid == DOT) {
        /* guess we are looking at a date */
        ctx->scc = scc_sv;
        ctx->need = need_sv;
        ctx->sct = sct_sv;
        ctx->sc_tokid = sc_tokid_sv;
        snprintf(ctx->sc_token, ctx->sc_len, "%d", hour);
        return TIME_OK;
    }
    if (ctx->sc_tokid == COLON) {
        try(ctx, expect2(ctx, NUMBER, "Parsing HH:MM syntax, expecting MM as number, got none"));
        if (strlen(ctx->sc_token) > 2) {
            panic(e(ctx, "parsing HH:MM syntax, got MM = %s (>59!)", ctx->sc_token));
        }
        minute = atoi(ctx->sc_token);
        if (minute > 59) {
            panic(e(ctx, "parsing HH:MM syntax, got MM = %d (>59!)", minute));
        }
        token(ctx);
    }

    /* check if an AM or PM specifier was given */
    if (ctx->sc_tokid == AM || ctx->sc_tokid == PM) {
        if (hour > 12) {
            panic(e(ctx, "there cannot be more than 12 AM or PM hours"));
        }
        if (ctx->sc_tokid == PM) {
            if (hour != 12) /* 12:xx PM is 12:xx, not 24:xx */
                hour += 12;
        } else {
            if (hour == 12) /* 12:xx AM is 00:xx, not 12:xx */
                hour = 0;
        }
        token(ctx);
    } else if (hour > 23) {
        /* guess it was not a time then ... */
        ctx->scc = scc_sv;
        ctx->need = need_sv;
        ctx->sct = sct_sv;
        ctx->sc_tokid = sc_tokid_sv;
        snprintf(ctx->sc_token, ctx->sc_len, "%d", hour);
        return TIME_OK;
    }
    ptv->tm.tm_hour = hour;
    ptv->tm.tm_min = minute;
    ptv->tm.tm_sec = 0;
    ptv->ms = 0;
    ctx->time_of_day = true;
    return TIME_OK;
}


/* assign_date() assigns a date, adjusting year as appropriate */
static char *assign_date(pase_time_ctx_t *ctx, graph_time_value_t *ptv, long mday, long mon, long year)
{
    /* a year of two digits is from 1970 to 2069, one of four from 1970 */
    if ((year > TIME_YEAR_MAX) || ((year >= 100) && (year < 1970)) || (year < 0)) {
        panic(e(ctx, "invalid year %ld (should be either 00-99 or 1970-%d)", year, TIME_YEAR_MAX));
    }
    if (year >= 1970)
        year -= 1900;
    else if (year < 70)
        year += 100;

    /* mktime would move a day that the month does not have to the next month */
    long days = days_to_month(1900LL + year, mon + 1) - days_to_month(1900LL + year, mon);
    if ((mday < 1) || (mday > days)) {
        panic(e(ctx, "the month %ld of %ld has no day %ld", mon + 1, 1900 + year, mday));
    }

    ptv->tm.tm_mday = mday;
    ptv->tm.tm_mon = mon;
    ptv->tm.tm_year = year;
    ctx->date = true;
    ctx->calendar = true;
    ptv->ms = 0;    /* a date has no milliseconds, also with the time of day of now */

    return TIME_OK;
}

/* The number of the token, that has these digits at most: a bigger one is not a part
 * of a date, and strtol would make it LONG_MAX */
static char *small_number(pase_time_ctx_t *ctx, size_t digits, const char *what, long *value)
{
    if (strlen(ctx->sc_token) > digits)
        panic(e(ctx, "invalid %s %.40s%s", what, ctx->sc_token,
                strlen(ctx->sc_token) > 40 ? "..." : ""));
    *value = strtol(ctx->sc_token, NULL, 10);
    return TIME_OK;
}

/* day() picks apart DAY-SPEC-[12] */
static char *day(pase_time_ctx_t *ctx, graph_time_value_t * ptv)
{
    /* without a year it is the one of now, with its four digits */
    long mday = 0, wday, mon, year = 1900 + (long)ptv->tm.tm_year;
    switch (ctx->sc_tokid) {
    case YESTERDAY:
        ptv->tm.  tm_mday--;
        /* FALLTHRU */
    case TODAY:  /* force ourselves to stay in today - no further processing */
        token(ctx);
        break;
    case TOMORROW:
        ptv->tm.tm_mday++;
        token(ctx);
        break;
    case JAN:
    case FEB:
    case MAR:
    case APR:
    case MAY:
    case JUN:
    case JUL:
    case AUG:
    case SEP:
    case OCT:
    case NOV:
    case DEC:
        /* do month mday [year] */
        mon = (ctx->sc_tokid - JAN);
        try(ctx, expect2(ctx, NUMBER, "the day of the month should follow month name"));
        try(ctx, small_number(ctx, 2, "day of the month", &mday));
        if (token(ctx) == NUMBER) {
            /* a number followed by ':', am or pm is the time of day, not the year */
            int scc_sv = ctx->scc;
            int need_sv = ctx->need;
            const char *sct_sv = ctx->sct;
            long number = 0;
            bool time_of_day = strlen(ctx->sc_token) <= 2;
            try(ctx, small_number(ctx, 4, "year", &number));
            int next = token(ctx);
            if (time_of_day && ((next == COLON) || (next == AM) || (next == PM))) {
                ctx->scc = scc_sv;
                ctx->need = need_sv;
                ctx->sct = sct_sv;
                ctx->sc_tokid = NUMBER;
                snprintf(ctx->sc_token, ctx->sc_len, "%ld", number);
            } else {
                year = number;
            }
        }
        try(ctx, assign_date(ctx, ptv, mday, mon, year));
        break;

    case SUN:
    case MON:
    case TUE:
    case WED:
    case THU:
    case FRI:
    case SAT:
        /* do a particular day of the week */
        wday = (ctx->sc_tokid - SUN);
        ptv->tm.tm_mday += ( wday - ptv->tm.tm_wday);
        token(ctx);
        break;
        /* mday = ptv->tm.tm_mday;
           mday += (wday - ptv->tm.tm_wday);
           ptv->tm.tm_wday = wday;

           try(assign_date(ptv, mday, ptv->tm.tm_mon, ptv->tm.tm_year));
           break;
         */
    case NUMBER:
        /* get numeric <sec since 1970>, MM/DD/[YY]YY, or DD.MM.[YY]YY */
        errno = 0;
        mon = strtol(ctx->sc_token, NULL, 10);
        if (errno != 0) {
            panic(e(ctx, "the number %s is too big", ctx->sc_token));
        }
        if (mon > 10 * 365 * 24 * 60 * 60) {
            /* the date and the time of day are the ones of the seconds */
            if (ctx->time_of_day) {
                panic(e(ctx, "the time of day can not be with the seconds since 1970 %s",
                        ctx->sc_token));
            }
            time_t seconds = (time_t)mon;
            if ((sizeof(time_t) < sizeof(long)) && ((long)seconds != mon)) {
                panic(e(ctx, "the time %s is out of range", ctx->sc_token));
            }
            if (graph_break_time(&seconds, &(ptv->tm), ctx->utc) == NULL) {
                panic(e(ctx, "the time %s is out of range", ctx->sc_token));
            }
            ctx->date = true;
            ptv->ms = 0;
            /* the milliseconds after a point, as in 1700000000.250 */
            if (token(ctx) == DOT) {
                try(ctx, expect2(ctx, NUMBER, "there should be milliseconds after '.'"));
                size_t digits = strlen(ctx->sc_token);
                if (digits > 3) {
                    panic(e(ctx, "the milliseconds %.40s have three digits at most",
                            ctx->sc_token));
                }
                long fraction = strtol(ctx->sc_token, NULL, 10);
                for (size_t i = digits; i < 3; i++)
                    fraction *= 10;
                ptv->ms = fraction;
                token(ctx);
            }
            break;
        }

        /* YYYYMMDD, from 1970 to 9999: with other number of digits it is not one, and the
         * seconds since 1970 of a time after 1980 have more */
        if ((strlen(ctx->sc_token) == 8) && (mon >= 19700101) && (mon <= 99991231)) {
            char cmon[3], cmday[3], cyear[5];
            strncpy(cyear, ctx->sc_token, 4);
            cyear[4] = '\0';
            year = strtol(cyear, NULL, 10);
            strncpy(cmon, &(ctx->sc_token[4]), 2);
            cmon[2] = '\0';
            mon = strtol(cmon, NULL, 10);
            strncpy(cmday, &(ctx->sc_token[6]), 2);
            cmday[2] = '\0';
            mday = strtol(cmday, NULL, 10);
            token(ctx);
        } else {
            char number[32];
            snprintf(number, sizeof(number), "%s", ctx->sc_token);
            token(ctx);
            if (ctx->sc_tokid != SLASH && ctx->sc_tokid != DOT) {
                panic(e(ctx, "the number %s is not a date (YYYYMMDD, MM/DD/[YY]YY or "
                        "DD.MM.[YY]YY), a time of day or the seconds since 1970 of a time "
                        "after 1980", number));
            }
            if (mon <= 31) {
                int sep;
                sep = ctx->sc_tokid;
                try(ctx, expect2(ctx, NUMBER, "there should be %s number after '%c'",
                            sep == DOT ? "month" : "day",
                            sep == DOT ? '.' : '/'));
                try(ctx, small_number(ctx, 2, sep == DOT ? "month" : "day of the month",
                                      &mday));
                if (token(ctx) == sep) {
                    try(ctx, expect2(ctx, NUMBER, "there should be year number after '%c'",
                         sep == DOT ? '.' : '/'));
                    try(ctx, small_number(ctx, 4, "year", &year));
                    token(ctx);
                }

                /* flip months and days for European timing
                 */
                if (sep == DOT) {
                    long x = mday;
                    mday = mon;
                    mon = x;
                }
            }
        }

        mon--;
        if (mon < 0 || mon > 11) {
            panic(e(ctx, "did you really mean month %d?", (int)(mon + 1)));
        }
        if (mday < 1 || mday > 31) {
            panic(e(ctx, "I'm afraid that %d is not a valid day of the month", (int)mday));
        }
        try(ctx, assign_date(ctx, ptv, mday, mon, year));
        break;
    }
    return TIME_OK;
}

static char *graph_parse_timespec(pase_time_ctx_t *ctx, const char *tspec, graph_time_value_t * ptv)
{
    /* the seconds of now for its date, and its milliseconds, that a time of day or a
     * unix time replace */
    time_t now = (time_t)ms_floor_div(ctx->now, GRAPH_MS_PER_S);
    int hr = 0;

    /* this MUST be initialized to zero for midnight/noon/teatime */

    ctx->specials = various_words;    /* initialize special words context */

    try(ctx, init_scanner(ctx, 1, &tspec));

    /* establish the default time reference */
    ptv->type = ABSOLUTE_TIME;
    ptv->offset = 0;
    ptv->months = 0;
    ptv->days = 0;
    ptv->ms = (long)(ctx->now - (graph_ms_t)now * GRAPH_MS_PER_S);
    /* the daylight saving time of now is kept: in the hour that is repeated, now-1h is
     * an hour before now */
    graph_break_time(&now, &(ptv->tm), ctx->utc);

    token(ctx);
    switch (ctx->sc_tokid) {
    case PLUS:
    case MINUS:
        break;  /* jump to OFFSET-SPEC part */
    case EPOCH:
        ptv->type = RELATIVE_TO_EPOCH;
        goto KeepItRelative;
    case START:
        ptv->type = RELATIVE_TO_START_TIME;
        goto KeepItRelative;
    case END:
        ptv->type = RELATIVE_TO_END_TIME;
      KeepItRelative:
        ptv->tm.tm_sec = 0;
        ptv->tm.tm_min = 0;
        ptv->tm.tm_hour = 0;
        ptv->tm.tm_mday = 0;
        ptv->tm.tm_mon = 0;
        ptv->tm.tm_year = 0;
        ptv->ms = 0;
        /* FALLTHRU */
    case NOW: {
        int time_reference = ctx->sc_tokid;
        token(ctx);
        if (ctx->sc_tokid == PLUS || ctx->sc_tokid == MINUS)
            break;
        if (time_reference != NOW) {
            panic(e(ctx, "'%s' has to be followed by an offset with + or -",
                    time_reference == EPOCH ? "epoch" : time_reference == START ? "start" : "end"));
        } else if (ctx->sc_tokid != EOF) {
            panic(e(ctx, "if 'now' is followed by a token it must be +|- offset"));
        }
    }   break;
        /* Only absolute time specifications below */
    case NUMBER: {
        /* the time of day can be before or after the date */
        long hour_sv = ptv->tm.tm_hour;

        ptv->tm.tm_hour = 30;
        ctx->date = false;

        try(ctx, tod(ctx, ptv))
        try(ctx, day(ctx, ptv))
        if (ptv->tm.tm_hour == 30 && ctx->date && ctx->sc_tokid == NUMBER) {
            try(ctx, tod(ctx, ptv))
        }
        if (ptv->tm.tm_hour == 30) {
            ptv->tm.tm_hour = hour_sv;
        }
    }   break;
        /* fix month parsing */
    case JAN:
    case FEB:
    case MAR:
    case APR:
    case MAY:
    case JUN:
    case JUL:
    case AUG:
    case SEP:
    case OCT:
    case NOV:
    case DEC:
        try(ctx, day(ctx, ptv));
        if (ctx->sc_tokid != NUMBER)
            break;
        try(ctx, tod(ctx, ptv))
            break;

        /* a day without the time of day: it is the one of now */
    case YESTERDAY:
    case TODAY:
    case TOMORROW:
    case SUN:
    case MON:
    case TUE:
    case WED:
    case THU:
    case FRI:
    case SAT:
        try(ctx, day(ctx, ptv));
        if (ctx->sc_tokid != NUMBER)
            break;
        try(ctx, tod(ctx, ptv))
            break;

        /* evil coding for TEATIME|NOON|MIDNIGHT - we've initialized
         * hr to zero up above, then fall into this case in such a
         * way so we add +12 +4 hours to it for teatime, +12 hours
         * to it for noon, and nothing at all for midnight, then
         * set our rettime to that hour before leaping into the
         * month scanner
         */
    case TEATIME:
        hr += 4;
        /* FALLTHRU */
    case NOON:
        hr += 12;
        /* FALLTHRU */
    case MIDNIGHT:
        /* if (ptv->tm.tm_hour >= hr) {
           ptv->tm.tm_mday++;
           ptv->tm.tm_wday++;
           } *//* shifting does not makes sense here ... noon is noon */
        ptv->tm.tm_hour = hr;
        ptv->tm.tm_min = 0;
        ptv->tm.tm_sec = 0;
        ptv->ms = 0;
        ctx->time_of_day = true;

        token(ctx);
        try(ctx, day(ctx, ptv));
        break;
    default:
        panic(e(ctx, "unparsable time: %.40s%.40s", ctx->sc_token, ctx->sct));
        break;
    }

    /* the OFFSET-SPEC part
       (NOTE, the sc_tokid was prefetched for us by the previous code) */
    if (ctx->sc_tokid == PLUS || ctx->sc_tokid == MINUS) {
        ctx->specials = time_multipliers; /* switch special words context */
        /* plus_minus() prefetches the token after every pair: we will get EOF
           eventually, token() returns as many EOFs as needed */
        while (ctx->sc_tokid == PLUS || ctx->sc_tokid == MINUS || ctx->sc_tokid == NUMBER) {
            if (ctx->sc_tokid == NUMBER) {
                try(ctx, plus_minus(ctx, ptv, PREVIOUS_OP));
            } else
                try(ctx, plus_minus(ctx, ptv, ctx->sc_tokid));
        }
    }

    /* now we should be at EOF */
    if (ctx->sc_tokid != EOF) {
        panic(e(ctx, "unparsable trailing text: '...%.40s%.40s'", ctx->sc_token, ctx->sct));
    }

    /* The daylight saving time of now is for the times that are made from now. A date or
     * a time of day that are written have their own: in the hour that is repeated when
     * it ends, the same text was a time or another by the season of now. */
    if (ctx->calendar || ctx->time_of_day)
        ptv->tm.tm_isdst = -1;

    if (ptv->type == ABSOLUTE_TIME) {
        /* the date has the offsets of the calendar: it is made once */
        if (((ptv->months != 0) || (ptv->days != 0)) && (add_calendar(&ptv->tm, ptv) != 0))
            panic(e(ctx, "the specified time is out of range"));
        ptv->months = 0;
        ptv->days = 0;
        time_t made;
        if (make_time_near(&ptv->tm, ctx->utc, &made) != 0) {   /* normalize & check */
            /* can happen for "nonexistent" times, e.g. around 3am */
            /* when winter -> summer time correction eats a hour */
            panic(e(ctx, "the specified time is incorrect (out of range?)"));
        }
    }
    ensure_mem_free(ctx);

    return TIME_OK;
}

/* A time plus an offset, that has to be a date from the year 1 to TIME_YEAR_MAX: the
 * dates of the axis are made from it. It returns -1 if it is not. */
static int add_offset(graph_ms_t base, long long offset, bool utc, graph_ms_t *time)
{
    graph_ms_t sum;
    if (__builtin_add_overflow(base, offset, &sum))
        return -1;
    time_t seconds = (time_t)ms_floor_div(sum, GRAPH_MS_PER_S);
    struct tm tm;
    if (graph_break_time(&seconds, &tm, utc) == NULL)
        return -1;
    long long year = 1900 + (long long)tm.tm_year;
    if ((year < 1) || (year > TIME_YEAR_MAX))
        return -1;
    *time = sum;
    return 0;
}

/* The milliseconds of a time of a date, that is made with its milliseconds */
static int date_ms(struct tm *tm, long ms, bool utc, graph_ms_t *time)
{
    time_t made;
    if (make_time_near(tm, utc, &made) != 0)
        return -1;
    graph_ms_t seconds = (graph_ms_t)made;
    if ((seconds > INT64_MAX / GRAPH_MS_PER_S - 1) || (seconds < INT64_MIN / GRAPH_MS_PER_S + 1))
        return -1;
    *time = seconds * GRAPH_MS_PER_S + ms;
    return 0;
}

/* The time of a value that is not relative to the start or to the end. It returns -1
 * if the time is out of range. */
static int absolute_time(graph_time_value_t *tv, bool utc, graph_ms_t *time)
{
    if (tv->type == RELATIVE_TO_EPOCH) {
        /* the fields of the date are the offset from the first day of 1970 in UTC */
        long long days = days_to_month(1970, tv->months) + tv->days;
        if ((days > INT64_MAX / (86400LL * GRAPH_MS_PER_S) / 2) ||
            (days < INT64_MIN / (86400LL * GRAPH_MS_PER_S) / 2))
            return -1;
        return add_offset(days * 86400 * GRAPH_MS_PER_S, tv->offset, utc, time);
    }

    graph_ms_t base;
    if (date_ms(&tv->tm, tv->ms, utc, &base) != 0)
        return -1;
    return add_offset(base, tv->offset, utc, time);
}

/* The time of a value that is relative to another time */
static int relative_time(const graph_time_value_t *tv, graph_ms_t base, bool utc,
                         graph_ms_t *time)
{
    struct tm tm;

    /* the date is of the seconds of the base: its milliseconds are kept */
    time_t seconds = (time_t)ms_floor_div(base, GRAPH_MS_PER_S);
    long ms = (long)(base - (graph_ms_t)seconds * GRAPH_MS_PER_S);
    if (graph_break_time(&seconds, &tm, utc) == NULL)
        return -1;
    /* The days and the months keep the hour of the clock: the day that is reached can
     * be at the other side of a change of the daylight saving time. The hours are added
     * as milliseconds, after it: without days the base is kept, also in the hour that
     * is repeated. */
    if (add_calendar(&tm, tv) != 0)
        return -1;

    graph_ms_t made;
    if (date_ms(&tm, ms, utc, &made) != 0)
        return -1;
    return add_offset(made, tv->offset, utc, time);
}

/* It returns -1 if the times are relative to each other, -3 or -4 if the start or the
 * end are relative to themselves, and -2 if
 * one of them is out of range. */
static int graph_proc_start_end(graph_time_value_t *start_tv, graph_time_value_t *end_tv, bool utc,
                                graph_ms_t *start, graph_ms_t *end)
{
    if (start_tv->type == RELATIVE_TO_START_TIME)
        return -3;
    if (end_tv->type == RELATIVE_TO_END_TIME)
        return -4;
    if ((start_tv->type == RELATIVE_TO_END_TIME) && (end_tv->type == RELATIVE_TO_START_TIME))
        return -1;

    if (start_tv->type == RELATIVE_TO_END_TIME) {
        if ((absolute_time(end_tv, utc, end) != 0) || (relative_time(start_tv, *end, utc, start) != 0))
            return -2;
    } else if (end_tv->type == RELATIVE_TO_START_TIME) {
        if ((absolute_time(start_tv, utc, start) != 0) || (relative_time(end_tv, *start, utc, end) != 0))
            return -2;
    } else if ((absolute_time(start_tv, utc, start) != 0) || (absolute_time(end_tv, utc, end) != 0)) {
        return -2;
    }

    return 0;
}

/* Now, with its milliseconds */
static graph_ms_t time_now(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
        return (graph_ms_t)time(NULL) * GRAPH_MS_PER_S;
    return (graph_ms_t)ts.tv_sec * GRAPH_MS_PER_S + ts.tv_nsec / 1000000;
}

static int parse_time(const char *str, const char *name, bool utc, graph_ms_t now,
                      graph_time_value_t *tv, char *errbuf, size_t errbuf_size)
{
    pase_time_ctx_t ctx = {.op = PLUS, .utc = utc, .now = now};

    if (strlen(str) > GRAPH_TIME_TEXT_MAX) {
        if (errbuf != NULL)
            snprintf(errbuf, errbuf_size, "invalid %s '%.100s...': it is longer than %d "
                     "characters", name, str, GRAPH_TIME_TEXT_MAX);
        return -1;
    }

    char *error = graph_parse_timespec(&ctx, str, tv);
    if (error == NULL)
        return 0;

    /* a long text does not leave out why it is not valid */
    if (errbuf != NULL)
        snprintf(errbuf, errbuf_size, "invalid %s '%.100s%s': %s", name, str,
                 strlen(str) > 100 ? "..." : "", error);
    return -1;
}

int graph_parse_start_end(const char *start_str, const char *end_str, bool utc,
                          graph_ms_t *start, graph_ms_t *end, char *errbuf, size_t errbuf_size)
{
    graph_time_value_t start_tv = {0};
    graph_time_value_t end_tv = {0};

    /* now is the same one in both */
    graph_ms_t now = time_now();
    if (parse_time(start_str, "start", utc, now, &start_tv, errbuf, errbuf_size) != 0)
        return -1;
    if (parse_time(end_str, "end", utc, now, &end_tv, errbuf, errbuf_size) != 0)
        return -1;

    int status = graph_proc_start_end(&start_tv, &end_tv, utc, start, end);
    if (status != 0) {
        if ((errbuf != NULL) && (status <= -3))
            snprintf(errbuf, errbuf_size, "%s '%.100s' is relative to itself",
                     status == -3 ? "start" : "end", status == -3 ? start_str : end_str);
        else if (errbuf != NULL)
            snprintf(errbuf, errbuf_size, status == -1
                     ? "start '%.100s' and end '%.100s' are relative to each other"
                     : "start '%.100s' or end '%.100s' is out of range", start_str, end_str);
        return -1;
    }

    if (*start >= *end) {
        if (errbuf != NULL)
            snprintf(errbuf, errbuf_size, "start '%.100s' is not before end '%.100s'", start_str,
                     end_str);
        return -1;
    }

    return 0;
}

int graph_time_check(const char *str, const char *name, bool utc, char *errbuf,
                     size_t errbuf_size)
{
    graph_time_value_t tv = {0};
    return parse_time(str, name, utc, time_now(), &tv, errbuf, errbuf_size);
}

int graph_parse_time(const char *str, graph_ms_t start, graph_ms_t end, bool utc,
                     graph_ms_t *time, char *errbuf, size_t errbuf_size)
{
    graph_time_value_t tv = {0};

    if (parse_time(str, "time", utc, time_now(), &tv, errbuf, errbuf_size) != 0)
        return -1;

    int status = 0;
    if ((tv.type == RELATIVE_TO_START_TIME) || (tv.type == RELATIVE_TO_END_TIME))
        status = relative_time(&tv, tv.type == RELATIVE_TO_START_TIME ? start : end, utc, time);
    else
        status = absolute_time(&tv, utc, time);
    if (status != 0) {
        if (errbuf != NULL)
            snprintf(errbuf, errbuf_size, "the time '%.100s' is out of range", str);
        return -1;
    }

    return 0;
}
