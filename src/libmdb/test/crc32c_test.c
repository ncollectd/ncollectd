// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "libmdb/crc32c.h"
#include "libtest/testing.h"

#include <stdlib.h>
#include <string.h>

static uint64_t rnd_state = 0x9e3779b97f4a7c15ULL;

static uint64_t rnd(void)
{
    rnd_state ^= rnd_state << 13;
    rnd_state ^= rnd_state >> 7;
    rnd_state ^= rnd_state << 17;
    return rnd_state;
}

typedef uint32_t (*update_t)(uint32_t crc, const void *data, size_t size);

/* The CRC of the standard: the test vectors of iSCSI (RFC 3720, B.4) */
static int check_vectors(update_t update)
{
    uint8_t data[32];

    EXPECT_EQ_UINT64(0xE3069283, update(0, "123456789", 9));
    EXPECT_EQ_UINT64(0, update(0, "", 0));
    EXPECT_EQ_UINT64(0, update(0, NULL, 0));
    EXPECT_EQ_UINT64(0xC1D04330, update(0, "a", 1));

    memset(data, 0, sizeof(data));
    EXPECT_EQ_UINT64(0x8A9136AA, update(0, data, sizeof(data)));

    memset(data, 0xff, sizeof(data));
    EXPECT_EQ_UINT64(0x62A8AB43, update(0, data, sizeof(data)));

    for (size_t i = 0; i < sizeof(data); i++)
        data[i] = (uint8_t)i;
    EXPECT_EQ_UINT64(0x46DD794E, update(0, data, sizeof(data)));

    for (size_t i = 0; i < sizeof(data); i++)
        data[i] = (uint8_t)(31 - i);
    EXPECT_EQ_UINT64(0x113FDB5C, update(0, data, sizeof(data)));

    /* in parts */
    EXPECT_EQ_UINT64(0xE3069283, update(update(0, "1234", 4), "56789", 5));
    EXPECT_EQ_UINT64(0xE3069283, update(update(update(0, "1", 1), "", 0), "23456789", 8));

    return 0;
}

DEF_TEST(table)
{
    return check_vectors(mdb_crc32c_update_table);
}

/* The implementation that is used: the one of the processor if it has it */
DEF_TEST(update)
{
    printf("crc32c: %s\n", mdb_crc32c_hardware() ? "instruction of the processor" : "table");

    if (check_vectors(mdb_crc32c_update) != 0)
        return -1;

    EXPECT_EQ_UINT64(0xE3069283, mdb_crc32c("123456789", 9));
    EXPECT_EQ_UINT64(0, mdb_crc32c("", 0));

    return 0;
}

/* Both implementations, with every size, every alignment and every way to
 * split the data in two parts */
DEF_TEST(parts)
{
    enum { SIZE = 300 };
    uint8_t *buf = malloc(SIZE + 8);
    OK(buf != NULL);

    int fails = 0;

    for (size_t align = 0; align < 8; align++) {
        uint8_t *data = buf + align;
        for (size_t i = 0; i < SIZE; i++)
            data[i] = (uint8_t)rnd();

        for (size_t size = 0; size <= SIZE; size++) {
            uint32_t crc = mdb_crc32c_update_table(0, data, size);
            if (mdb_crc32c(data, size) != crc)
                fails++;
            if (mdb_crc32c_update(0, data, size) != crc)
                fails++;

            size_t step = size < 40 ? 1 : 7;
            for (size_t part = 0; part <= size; part += step) {
                uint32_t first = mdb_crc32c_update(0, data, part);
                if (mdb_crc32c_update(first, data + part, size - part) != crc)
                    fails++;
                if (mdb_crc32c_update_table(first, data + part, size - part) != crc)
                    fails++;
                first = mdb_crc32c_update_table(0, data, part);
                if (mdb_crc32c_update(first, data + part, size - part) != crc)
                    fails++;
            }
        }
    }

    free(buf);

    EXPECT_EQ_INT(0, fails);

    /* a change of one bit changes the CRC */
    uint8_t block[4096];
    for (size_t i = 0; i < sizeof(block); i++)
        block[i] = (uint8_t)rnd();
    uint32_t crc = mdb_crc32c(block, sizeof(block));
    for (size_t i = 0; i < 2000; i++) {
        size_t pos = rnd() % sizeof(block);
        uint8_t bit = (uint8_t)(1U << (rnd() % 8));
        block[pos] ^= bit;
        if (mdb_crc32c(block, sizeof(block)) == crc)
            fails++;
        block[pos] ^= bit;
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_UINT64(crc, mdb_crc32c(block, sizeof(block)));

    return 0;
}

int main(void)
{
    RUN_TEST(table);
    RUN_TEST(update);
    RUN_TEST(parts);

    END_TEST;
}
