/* SPDX-License-Identifier: GPL-2.0-only */

#pragma once

#include "libutils/time.h"

/* The longest duration: 2^34 seconds (about 544 years), the biggest value
 * that a cdtime_t can hold. */
#define DURATION_MAX_SECONDS 17179869184.0

/* Parse a duration like "5m", "1h30m", "1.5h" or "250ms" to a number of
 * seconds: (([0-9]+(\.[0-9]*)?|\.[0-9]+)(y|w|d|h|m|s|ms))+
 * The units go from the biggest to the smallest and every unit is used only
 * once. The seconds are not rounded.
 * Returns 0, EINVAL if it is not a duration or ERANGE if it is longer than
 * DURATION_MAX_SECONDS. */
int duration_parse_seconds(const char *str, double *seconds);

/* The same, converted to a cdtime_t. */
int duration_parse(const char *str, cdtime_t *duration);
