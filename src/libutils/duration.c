// SPDX-License-Identifier: GPL-2.0-or-later

#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>

#include "libutils/duration.h"

/* The longest duration: 2^34 seconds (about 544 years), the biggest value                          
 * that a cdtime_t can hold. */
#define DURATION_MAX_SECONDS 0x1p34

/* Units of a duration, from the biggest to the smallest, in milliseconds.
 * "ms" goes before "m" so that it is not read as minutes. */
static const struct {
    const char *name;
    size_t len;
    int64_t scale;
} duration_units[] = {
    { "y",  1, 365 * 24 * 3600 * INT64_C(1000) },
    { "w",  1, 7 * 24 * 3600 * INT64_C(1000)   },
    { "d",  1, 24 * 3600 * INT64_C(1000)       },
    { "h",  1, 3600 * INT64_C(1000)            },
    { "ms", 2, 1                               },
    { "m",  1, 60 * INT64_C(1000)              },
    { "s",  1, 1000                            },
};

int duration_parse_seconds(const char *str, double *seconds)
{
    if ((str == NULL) || (seconds == NULL))
        return EINVAL;

    const char *ptr = str;
    int64_t last_scale = INT64_MAX;
    double total = 0.0;

    if (*ptr == '\0')
        return EINVAL;

    while (*ptr != '\0') {
        /* Only digits and a dot: strtod accepts more, like signs, exponents,
           hexadecimal numbers, inf or nan. */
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
        for (size_t i = 0; i < sizeof(duration_units) / sizeof(duration_units[0]); i++) {
            if (strncmp(ptr, duration_units[i].name, duration_units[i].len) == 0) {
                scale = duration_units[i].scale;
                ptr += duration_units[i].len;
                break;
            }
        }
        if (scale == 0)
            return EINVAL;

        if (scale >= last_scale)
            return EINVAL;
        last_scale = scale;

        /* All the units but the milliseconds are a whole number of seconds:
           the product is the nearest double to the written value. */
        if (scale >= 1000)
            total += value * (double)(scale / 1000);
        else
            total += value / 1000.0;

        if (!(total < DURATION_MAX_SECONDS))
            return ERANGE;
    }

    *seconds = total;

    return 0;
}

int duration_parse(const char *str, cdtime_t *duration)
{
    if (duration == NULL)
        return EINVAL;

    double seconds = 0.0;
    int status = duration_parse_seconds(str, &seconds);
    if (status != 0)
        return status;

    *duration = DOUBLE_TO_CDTIME_T(seconds);

    return 0;
}
