// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <math.h>
#include <time.h>

#include "libmql/util.h"

uint64_t mql_clock_ms(void)
{
    struct timespec ts = {0};

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;

    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

bool mql_deadline_passed(uint64_t deadline)
{
    return (deadline != 0) && (mql_clock_ms() >= deadline);
}

/* Units of a duration, from the biggest to the smallest, in milliseconds. */
static const struct {
    const char *name;
    int64_t scale;
} mql_duration_units[] = {
    { "y",  365 * 24 * 3600 * INT64_C(1000) },
    { "w",  7 * 24 * 3600 * INT64_C(1000)   },
    { "d",  24 * 3600 * INT64_C(1000)       },
    { "h",  3600 * INT64_C(1000)            },
    { "ms", 1                               },
    { "m",  60 * INT64_C(1000)              },
    { "s",  1000                            },
};

/* Parse a duration: (([0-9]+(\.[0-9]*)?|\.[0-9]+)(ms|s|m|h|d|w|y))+
 * The units go from the biggest to the smallest and every unit is used only
 * once, the result is rounded to milliseconds.
 * Returns 0, EINVAL if it is not a duration or ERANGE if it is longer than
 * MQL_DURATION_MAX. */
int mql_parse_duration(const char *str, int64_t *duration)
{
    return mql_parse_duration_seconds(str, duration, NULL);
}

int mql_parse_duration_seconds(const char *str, int64_t *duration, double *seconds)
{
    if ((str == NULL) || (duration == NULL))
        return EINVAL;

    const char *ptr = str;
    int64_t last_scale = INT64_MAX;
    int64_t total = 0;
    double total_seconds = 0.0;

    if (*ptr == '\0')
        return EINVAL;

    while (*ptr != '\0') {
        /* strtod accepts more than digits: signs, exponents, hexadecimal ... */
        const char *number = ptr;
        while ((*ptr >= '0') && (*ptr <= '9'))
            ptr++;
        size_t digits = (size_t)(ptr - number);
        if (*ptr == '.') {
            ptr++;
            const char *fraction = ptr;
            while ((*ptr >= '0') && (*ptr <= '9'))
                ptr++;
            digits += (size_t)(ptr - fraction);
        }
        if (digits == 0)
            return EINVAL;

        size_t len = (size_t)(ptr - number);
        char buffer[64];
        if (len >= sizeof(buffer))
            return ERANGE;
        memcpy(buffer, number, len);
        buffer[len] = '\0';
        double value = strtod(buffer, NULL);

        int64_t scale = 0;
        for (size_t i = 0; i < sizeof(mql_duration_units) / sizeof(mql_duration_units[0]); i++) {
            size_t ulen = strlen(mql_duration_units[i].name);
            if (strncmp(ptr, mql_duration_units[i].name, ulen) == 0) {
                scale = mql_duration_units[i].scale;
                ptr += ulen;
                break;
            }
        }
        if (scale == 0)
            return EINVAL;

        if (scale >= last_scale)
            return EINVAL;
        last_scale = scale;

        double ms = value * (double)scale;
        if (!(ms <= (double)MQL_DURATION_MAX))
            return ERANGE;

        total += llround(ms);
        if (total > MQL_DURATION_MAX)
            return ERANGE;

        /* The seconds are not rounded. All the units but the milliseconds
           are a whole number of seconds: the product is the nearest number
           to the one that is written, like the one of a number. */
        if (scale >= 1000)
            total_seconds += value * (double)(scale / 1000);
        else
            total_seconds += value / 1000.0;
    }

    *duration = total;
    if (seconds != NULL)
        *seconds = total_seconds;

    return 0;
}

char *mql_unquote(char *str)
{
    size_t len = strlen(str);
    if (len < 2) {
        return NULL;
    }

    char quote = *str;
    if (quote == '`') { /* raw string */
        if (str[len-1] == quote) {
            str[len-1] = '\0';
            str++;
            return strdup(str);
        } else {
            return NULL;
        }
    }

    if ((quote != '"') && (quote != '\''))
        return NULL;
    if (str[len-1] != quote)
        return NULL;

    str[len-1] = '\0';
    str++;

    char *dstr = malloc(sizeof(char)*(len-1));
    if (dstr == NULL) {
        return NULL;
    }

    char *c = str;
    char *d = dstr;

    while (*c != '\0') {
        if (*c == '\\') {
            c++;
            if (*c == '\0')
                break;
            switch (*c) {
                case 'a':
                        *d = '\a';
                        break;
                case 'b':
                        *d = '\b';
                        break;
                case 'f':
                        *d = '\f';
                        break;
                case 'n':
                        *d = '\n';
                        break;
                case 'r':
                        *d = '\r';
                        break;
                case 't':
                        *d = '\t';
                        break;
                case 'v':
                        *d = '\v';
                        break;
                case '\\':
                        *d = '\\';
                        break;
                case '"':
                        *d = '"';
                        break;
                case '\'':
                        *d = '\'';
                        break;
                default:
                        /* An unknown escape keeps the backslash: "\." in a
                           regular expression is still an escaped dot. */
                        *d++ = '\\';
                        *d = *c;
                        break;
            }
        } else {
            *d = *c;
        }
        c++;
        d++;
    }
    *d = '\0';

    return dstr;
}

int mql_regex_compile(const char *str, regex_t *regex, char *errbuf, size_t errbuf_size)
{
    /* without REG_NOSUB: mql_regex_match needs where the match starts and ends */
    int status = regcomp(regex, str, REG_EXTENDED);

    if (status != 0) {
        if ((errbuf != NULL) && (errbuf_size > 0))
            regerror(status, regex, errbuf, errbuf_size);
        /* nothing to free: the content of the regex is not defined */
    }

    return status;
}

bool mql_regex_match(const regex_t *regex, const char *str, size_t nmatch, regmatch_t *pmatch)
{
    regmatch_t whole = { .rm_so = -1, .rm_eo = -1 };

    if ((pmatch == NULL) || (nmatch == 0)) {
        pmatch = &whole;
        nmatch = 1;
    } else {
        /* regexec does not write it if the regular expression has REG_NOSUB */
        pmatch[0] = whole;
    }

    if (regexec(regex, str, nmatch, pmatch, 0) != 0)
        return false;

    return (pmatch[0].rm_so == 0) && ((size_t)pmatch[0].rm_eo == strlen(str));
}

bool mql_match_value(const metric_match_pair_t *pair, const char *value)
{
    if (value == NULL)
        value = "";

    switch (pair->op) {
    case METRIC_MATCH_OP_NONE:
        return true;
    case METRIC_MATCH_OP_EQL:
    case METRIC_MATCH_OP_NEQ: {
        bool found = (pair->value.string != NULL) && (strcmp(value, pair->value.string) == 0);
        for (size_t i = 0; !found && (i < pair->list_num); i++)
            found = (pair->list[i].string != NULL) && (strcmp(value, pair->list[i].string) == 0);
        return (pair->op == METRIC_MATCH_OP_EQL) ? found : !found;
    }
    case METRIC_MATCH_OP_EQL_REGEX:
    case METRIC_MATCH_OP_NEQ_REGEX: {
        bool found = (pair->value.regex != NULL) &&
                     mql_regex_match(pair->value.regex, value, 0, NULL);
        for (size_t i = 0; !found && (i < pair->list_num); i++)
            found = (pair->list[i].regex != NULL) &&
                    mql_regex_match(pair->list[i].regex, value, 0, NULL);
        return (pair->op == METRIC_MATCH_OP_EQL_REGEX) ? found : !found;
    }
    case METRIC_MATCH_OP_EXISTS:
        return value[0] != '\0';
    case METRIC_MATCH_OP_NEXISTS:
        return value[0] == '\0';
    }

    return false;
}

bool mql_group_ref_next(const char **str, mql_group_ref_t *ref)
{
    const char *c = *str;

    memset(ref, 0, sizeof(*ref));

    if (*c == '\0')
        return false;

    ref->start = c;
    ref->len = 1;

    if (*c != '$') {
        *str = c + 1;
        return true;
    }

    if (c[1] == '$') {
        *str = c + 2;
        return true;
    }

    const char *name = c + 1;
    bool braces = *name == '{';
    if (braces)
        name++;

    const char *end = name;
    while (((*end >= '0') && (*end <= '9')) || ((*end >= 'a') && (*end <= 'z')) ||
           ((*end >= 'A') && (*end <= 'Z')) || (*end == '_'))
        end++;

    /* a '$' alone */
    if ((end == name) || (braces && (*end != '}'))) {
        *str = c + 1;
        return true;
    }

    ref->reference = true;
    ref->numeric = true;
    for (const char *d = name; d < end; d++) {
        if ((*d < '0') || (*d > '9')) {
            ref->numeric = false;
            break;
        }
        if (ref->group < 1000000)
            ref->group = ref->group * 10 + (size_t)(*d - '0');
    }

    if (braces)
        end++;

    ref->len = (size_t)(end - c);
    *str = end;

    return true;
}

static const char mql_chars[256] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 2, 0, 0, 0, 0, 0,
    0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 4,
    0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

#define MQL_LABEL_ALPHA            (1|4)
#define MQL_LABEL_ALPHANUM     (1|4|8)
#define MQL_METRIC_ALPHA           (1|4)
#define MQL_METRIC_ALPHANUM    (1|4|2|8)

/* Label names must match the regex `[a-zA-Z_][a-zA-Z0-9_]*`.
 * Label names beginning with __ are reserved for internal use. */
bool mql_islabel(const char *str)
{
    if (str == NULL)
        return false;

    if (str[0] == '\0')
        return  false;

    if (!(mql_chars[(unsigned char)str[0]] & MQL_LABEL_ALPHA))
        return false;

    size_t i=1;
    while(str[i] != '\0') {
        if (!(mql_chars[(unsigned char)str[i]] & MQL_LABEL_ALPHANUM))
            return false;
        i++;
    }

    return true;
}

/* The name of a metric is an identifier of the language, the same that the
 * scanner reads: it must match the regex `[a-zA-Z_][a-zA-Z0-9_:]*`. */
bool mql_ismetric(const char *str)
{
    if (str == NULL)
        return false;

    if (str[0] == '\0')
        return  false;

    if (!(mql_chars[(unsigned char)str[0]] & MQL_METRIC_ALPHA))
        return false;

    size_t i=1;
    while(str[i] != '\0') {
        if (!(mql_chars[(unsigned char)str[i]] & MQL_METRIC_ALPHANUM))
            return false;
        i++;
    }

    return true;
}
