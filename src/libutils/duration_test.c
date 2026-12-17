// SPDX-License-Identifier: GPL-2.0-only

#define DBL_PRECISION 1e-9

#include "ncollectd.h"
#include "libutils/duration.h"
#include "libtest/testing.h"

DEF_TEST(parse_seconds)
{
    struct {
        const char *str;
        int status;
        double seconds;
    } cases[] = {
        { "1s",          0, 1.0                     },
        { "0s",          0, 0.0                     },
        { "10s",         0, 10.0                    },
        { "250ms",       0, 0.25                    },
        { "1ms",         0, 0.001                   },
        { "0.5ms",       0, 0.0005                  },
        { "5m",          0, 300.0                   },
        { "2h",          0, 7200.0                  },
        { "1d",          0, 86400.0                 },
        { "1w",          0, 604800.0                },
        { "1y",          0, 31536000.0              },
        { "1.5h",        0, 5400.0                  },
        { "1.s",         0, 1.0                     },
        { ".5s",         0, 0.5                     },
        { "1h30m",       0, 5400.0                  },
        { "1m30s",       0, 90.0                    },
        { "1s500ms",     0, 1.5                     },
        { "1y1w1d1h1m1s1ms", 0, 31536000.0 + 604800.0 + 86400.0 + 3600.0 + 60.0 + 1.0 + 0.001 },
        { "90m",         0, 5400.0                  },
        /* Not durations */
        { "",            EINVAL, 0.0 },
        { "s",           EINVAL, 0.0 },
        { "10",          EINVAL, 0.0 },
        { ".s",          EINVAL, 0.0 },
        { "1x",          EINVAL, 0.0 },
        { "1M",          EINVAL, 0.0 },
        { "1S",          EINVAL, 0.0 },
        { "1h ",         EINVAL, 0.0 },
        { " 1h",         EINVAL, 0.0 },
        { "1h30",        EINVAL, 0.0 },
        { "5minutes",    EINVAL, 0.0 },
        { "10mb",        EINVAL, 0.0 },
        { "1day",        EINVAL, 0.0 },
        { "5m_x",        EINVAL, 0.0 },
        { "5m-3m",       EINVAL, 0.0 },
        { "1.2.3d",      EINVAL, 0.0 },
        { "-1s",         EINVAL, 0.0 },
        { "+1s",         EINVAL, 0.0 },
        { "1e3s",        EINVAL, 0.0 },
        { "0x10s",       EINVAL, 0.0 },
        { "1..5s",       EINVAL, 0.0 },
        { "infs",        EINVAL, 0.0 },
        /* Units in the wrong order or repeated */
        { "1s1m",        EINVAL, 0.0 },
        { "1m1h",        EINVAL, 0.0 },
        { "1ms1s",       EINVAL, 0.0 },
        { "1s1s",        EINVAL, 0.0 },
        { "1m1m",        EINVAL, 0.0 },
        /* Too long */
        { "545y",        ERANGE, 0.0 },
        { "544y40w",     0, 544.0 * 31536000.0 + 40.0 * 604800.0 },
        { "544y41w",     ERANGE, 0.0 },
        { "99999999999999999999999999999999999999999999999999999999999999999s", ERANGE, 0.0 },
    };

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        double seconds = -1.0;
        int status = duration_parse_seconds(cases[i].str, &seconds);
        EXPECT_EQ_INT_STR(cases[i].status, status, cases[i].str);
        if (cases[i].status == 0)
            EXPECT_EQ_DOUBLE_STR(cases[i].seconds, seconds, cases[i].str);
        else
            EXPECT_EQ_DOUBLE_STR(-1.0, seconds, cases[i].str);
    }

    double seconds = 0.0;
    EXPECT_EQ_INT(EINVAL, duration_parse_seconds(NULL, &seconds));
    EXPECT_EQ_INT(EINVAL, duration_parse_seconds("1s", NULL));

    return 0;
}

DEF_TEST(parse_cdtime)
{
    struct {
        const char *str;
        int status;
        cdtime_t duration;
    } cases[] = {
        { "10s",    0, TIME_T_TO_CDTIME_T_STATIC(10)  },
        { "5m",     0, TIME_T_TO_CDTIME_T_STATIC(300) },
        { "500ms",  0, TIME_T_TO_CDTIME_T_STATIC(1) / 2 },
        { "0s",     0, 0 },
        { "1x",     EINVAL, 0 },
        { "545y",   ERANGE, 0 },
    };

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        cdtime_t duration = 0;
        int status = duration_parse(cases[i].str, &duration);
        EXPECT_EQ_INT_STR(cases[i].status, status, cases[i].str);
        EXPECT_EQ_UINT64(cases[i].duration, duration);
    }

    EXPECT_EQ_INT(EINVAL, duration_parse("1s", NULL));

    return 0;
}

int main(void)
{
    RUN_TEST(parse_seconds);
    RUN_TEST(parse_cdtime);

    END_TEST;
}
