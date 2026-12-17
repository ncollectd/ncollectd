// SPDX-License-Identifier: GPL-2.0-only

#include <stdlib.h>
#include <strings.h>
#include <errno.h>

#include "libutils/size.h"

static const struct {
    const char *name;
    double factor;
} size_units[] = {
    { "B",   1.0                                },
    { "kB",  1000.0                             },
    { "MB",  1000.0 * 1000.0                    },
    { "GB",  1000.0 * 1000.0 * 1000.0           },
    { "TB",  1000.0 * 1000.0 * 1000.0 * 1000.0  },
    { "KiB", 1024.0                             },
    { "MiB", 1024.0 * 1024.0                    },
    { "GiB", 1024.0 * 1024.0 * 1024.0           },
    { "TiB", 1024.0 * 1024.0 * 1024.0 * 1024.0  },
};

static int size_parse_unit(const char *unit, double *factor)
{
    for (size_t i = 0; i < sizeof(size_units) / sizeof(size_units[0]); i++) {
        if (strcasecmp(unit, size_units[i].name) == 0) {
            *factor = size_units[i].factor;
            return 0;
        }
    }

    return EINVAL;
}

int size_parse_bytes(const char *str, double *bytes)
{
    if ((str == NULL) || (bytes == NULL))
        return EINVAL;

    /* strtod also accepts spaces, signs, inf, nan and hexadecimal numbers. */
    if (((*str < '0') || (*str > '9')) && (*str != '.'))
        return EINVAL;
    if ((str[0] == '0') && ((str[1] == 'x') || (str[1] == 'X')))
        return EINVAL;

    char *unit = NULL;
    double value = strtod(str, &unit);
    if (unit == str)
        return EINVAL;

    double factor = 0.0;
    int status = size_parse_unit(unit, &factor);
    if (status != 0)
        return status;

    value *= factor;
    if (!(value < SIZE_MAX_BYTES))
        return ERANGE;

    *bytes = value;

    return 0;
}
