// SPDX-License-Identifier: GPL-2.0-only

#include "ncollectd.h"
#include "libutils/size.h"
#include "libtest/testing.h"

DEF_TEST(parse_bytes)
{
    struct {
        const char *str;
        int status;
        double bytes;
    } cases[] = {
        { "0B",          0, 0.0              },
        { "512B",        0, 512.0            },
        { "10kB",        0, 10000.0          },
        { "10MB",        0, 10000000.0       },
        { "1GB",         0, 1000000000.0     },
        { "1TB",         0, 1000000000000.0  },
        { "10KiB",       0, 10240.0          },
        { "10MiB",       0, 10485760.0       },
        { "1GiB",        0, 1073741824.0     },
        { "1TiB",        0, 1099511627776.0  },
        { "1.5KiB",      0, 1536.0           },
        { ".5KiB",       0, 512.0            },
        { "1.KiB",       0, 1024.0           },
        { "1e3B",        0, 1000.0           },
        { "10mb",        0, 10000000.0       },
        { "10mib",       0, 10485760.0       },
        { "8388607TiB",  0, 8388607.0 * 1099511627776.0 },
        /* Not sizes */
        { "",            EINVAL, 0.0 },
        { "B",           EINVAL, 0.0 },
        { "10",          EINVAL, 0.0 },
        { ".B",          EINVAL, 0.0 },
        { "10k",         EINVAL, 0.0 },
        { "10Mi",        EINVAL, 0.0 },
        { "10PB",        EINVAL, 0.0 },
        { "10MiBs",      EINVAL, 0.0 },
        { "10 MiB",      EINVAL, 0.0 },
        { " 10MiB",      EINVAL, 0.0 },
        { "10MiB ",      EINVAL, 0.0 },
        { "1GiB10MiB",   EINVAL, 0.0 },
        { "-1B",         EINVAL, 0.0 },
        { "+1B",         EINVAL, 0.0 },
        { "0x10kB",      EINVAL, 0.0 },
        { "infB",        EINVAL, 0.0 },
        /* Too big */
        { "8388608TiB",  ERANGE, 0.0 },
        { "1e400B",      ERANGE, 0.0 },
    };

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
        double bytes = -1.0;
        int status = size_parse_bytes(cases[i].str, &bytes);
        EXPECT_EQ_INT_STR(cases[i].status, status, cases[i].str);
        EXPECT_EQ_DOUBLE_STR(cases[i].status == 0 ? cases[i].bytes : -1.0, bytes, cases[i].str);
    }

    double bytes = 0.0;
    EXPECT_EQ_INT(EINVAL, size_parse_bytes(NULL, &bytes));
    EXPECT_EQ_INT(EINVAL, size_parse_bytes("1B", NULL));

    return 0;
}

int main(void)
{
    RUN_TEST(parse_bytes);

    END_TEST;
}
