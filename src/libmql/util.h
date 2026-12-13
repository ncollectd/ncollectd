/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <regex.h>

#include "libmetric/metric_match.h"

/* Longest duration, in milliseconds: the biggest one that is an exact number
 * of seconds as the value of an expression (2^53 ms, about 285000 years). */
#define MQL_DURATION_MAX (INT64_C(1) << 53)

/* Time of a clock that never goes back, in milliseconds: it only measures
 * the time between two calls. */
uint64_t mql_clock_ms(void);

/* The deadline, a time of mql_clock_ms, has passed. A deadline of 0 is no
 * deadline: it never passes. */
bool mql_deadline_passed(uint64_t deadline);

/* The evaluation looks at the clock after this number of points processed,
 * not in every step: reading the time has a cost. */
#define MQL_DEADLINE_WORK 65536

/* Parse a duration like 5m, 1h30m or 1.5h to milliseconds: the units go from
 * the biggest to the smallest, every one only once.
 * Returns 0, EINVAL if it is not a duration or ERANGE if it is longer than
 * MQL_DURATION_MAX. */
int mql_parse_duration(const char *str, int64_t *duration);

/* The same with the value of the duration as a number of seconds, that is not
 * rounded: a duration used as a number in an expression is its seconds, and
 * only the time of a range, an offset or an at has the precision of the
 * milliseconds. seconds can be NULL. */
int mql_parse_duration_seconds(const char *str, int64_t *duration, double *seconds);

char *mql_unquote(char *str);

/* The regular expressions of the language match all the value. They are
 * compiled as they are written, without anchors added to their text, that a
 * parenthesis of the regular expression could close: it is the match that
 * must be all the string, see mql_regex_match.
 * Returns 0 or the error of regcomp: the reason is left in errbuf (if it is
 * not NULL). The regular expression is only valid if it returns 0. */
int mql_regex_compile(const char *str, regex_t *regex, char *errbuf, size_t errbuf_size);

/* The regular expression, compiled with mql_regex_compile, matches all the
 * string. The match of a POSIX regular expression is the longest of the ones
 * that start first: if all the string matches, that is the match found.
 * pmatch, if it is not NULL, has room for nmatch groups: pmatch[0] is all
 * the match and pmatch[N] the group N.
 * A regular expression compiled with REG_NOSUB never matches: its match is
 * not known. */
bool mql_regex_match(const regex_t *regex, const char *str, size_t nmatch, regmatch_t *pmatch);

/* The matcher is true for the value of a label, NULL if the series does not
 * have the label: a label that does not exist is the same as an empty label.
 * With a list of values the operators = and =~ are true when any of them
 * matches, and != and !~ when none of them does: they are their negation. */
bool mql_match_value(const metric_match_pair_t *pair, const char *value);

/* A piece of the replacement of label_replace: a literal text, or a reference
 * to a group of the regular expression ($N, ${N}). "$$" is a literal '$', and
 * a '$' that is not followed by a name is a literal too. A reference with a
 * name that is not a number is not valid: numeric is false. */
typedef struct {
    bool reference;
    bool numeric;
    size_t group;
    const char *start; /* the literal text, or the text of the reference */
    size_t len;
} mql_group_ref_t;

/* Read the next piece of the replacement and move str after it, returns false
 * at the end of the string. */
bool mql_group_ref_next(const char **str, mql_group_ref_t *ref);

bool mql_islabel(const char *str);

/* The string is a valid name of a metric: an identifier of the language, a
 * letter or an underscore followed by letters, digits, underscores and
 * colons. It is the name that can be written in a selector. */
bool mql_ismetric(const char *str);

/* What a name of a metric is, to say it in the errors. */
#define MQL_METRIC_NAME_RULE "the name of a metric starts with a letter or an underscore " \
                             "and has letters, digits, underscores and colons"
