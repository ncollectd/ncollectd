// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/retention.h"
#include "libtest/testing.h"

#include <errno.h>

#define DAY UINT64_C(86400000)
#define HOUR UINT64_C(3600000)

/* The partitions of the days first, first + 1 ... with these bytes. */
static void days(mdb_retention_part_t *parts, size_t num, uint64_t first, uint64_t bytes)
{
    for (size_t i = 0; i < num; i++)
        parts[i] = (mdb_retention_part_t){.start = (first + i) * DAY, .bytes = bytes};
}

DEF_TEST(keep)
{
    EXPECT_EQ_UINT64(0, mdb_retention_keep(0, DAY));
    EXPECT_EQ_UINT64(0, mdb_retention_keep(DAY, 0));
    EXPECT_EQ_UINT64(2, mdb_retention_keep(1, DAY));
    EXPECT_EQ_UINT64(2, mdb_retention_keep(DAY, DAY));
    EXPECT_EQ_UINT64(3, mdb_retention_keep(DAY + 1, DAY));
    EXPECT_EQ_UINT64(8, mdb_retention_keep(7 * DAY, DAY));
    EXPECT_EQ_UINT64(31, mdb_retention_keep(30 * DAY, DAY));

    return 0;
}

DEF_TEST(arguments)
{
    mdb_retention_params_t params = {.partition = DAY, .now = 100 * DAY};
    mdb_retention_part_t parts[4];
    mdb_retention_plan_t plan;

    days(parts, 4, 90, 10);
    EXPECT_EQ_INT(EINVAL, mdb_retention_plan(NULL, parts, 4, &plan));
    EXPECT_EQ_INT(EINVAL, mdb_retention_plan(&params, parts, 4, NULL));
    EXPECT_EQ_INT(EINVAL, mdb_retention_plan(&params, NULL, 4, &plan));

    params.partition = 0;
    EXPECT_EQ_INT(EINVAL, mdb_retention_plan(&params, parts, 4, &plan));
    params.partition = DAY;

    /* not sorted, and one twice */
    parts[2].start = parts[1].start;
    EXPECT_EQ_INT(EINVAL, mdb_retention_plan(&params, parts, 4, &plan));
    parts[2].start = parts[0].start - DAY;
    EXPECT_EQ_INT(EINVAL, mdb_retention_plan(&params, parts, 4, &plan));

    /* nothing to look at, and nothing to do */
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, NULL, 0, &plan));
    EXPECT_EQ_INT(0, plan.expired);
    EXPECT_EQ_UINT64(0, plan.floor);
    EXPECT_EQ_UINT64(0, plan.oldest);

    days(parts, 4, 97, 10);
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 4, &plan));
    EXPECT_EQ_INT(0, plan.expired);
    EXPECT_EQ_INT(0, plan.future);
    EXPECT_EQ_UINT64(0, plan.bytes);
    EXPECT_EQ_UINT64(0, plan.floor);
    EXPECT_EQ_UINT64(97 * DAY, plan.oldest);
    OK(!plan.over);
    OK(!plan.low);

    return 0;
}

DEF_TEST(time)
{
    mdb_retention_part_t parts[16];
    mdb_retention_plan_t plan;
    /* seven days: the eight most recent partitions */
    mdb_retention_params_t params = {.partition = DAY, .now = 100 * DAY + 5 * HOUR,
                                     .tolerance = 10 * 60000,
                                     .keep = mdb_retention_keep(7 * DAY, DAY)};

    /* less than the ones that are kept: all of them, and any point */
    days(parts, 5, 96, 10);
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 5, &plan));
    EXPECT_EQ_INT(0, plan.expired);
    EXPECT_EQ_UINT64(0, plan.floor);

    /* the ones that are kept: a point before them would be the next one
     * that is deleted */
    days(parts, 8, 93, 10);
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 8, &plan));
    EXPECT_EQ_INT(0, plan.expired);
    EXPECT_EQ_UINT64(93 * DAY, plan.floor);
    EXPECT_EQ_UINT64(93 * DAY, plan.oldest);

    /* three more */
    days(parts, 11, 90, 10);
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 11, &plan));
    EXPECT_EQ_INT(3, plan.expired);
    EXPECT_EQ_INT(3, plan.by_time);
    EXPECT_EQ_INT(0, plan.by_size);
    EXPECT_EQ_UINT64(30, plan.bytes);
    EXPECT_EQ_UINT64(93 * DAY, plan.floor);
    EXPECT_EQ_UINT64(93 * DAY, plan.oldest);

    /* Days without data are not counted: a database that was stopped keeps
     * what it has, also if it is older than the retention */
    days(parts, 8, 10, 10);
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 8, &plan));
    EXPECT_EQ_INT(0, plan.expired);
    EXPECT_EQ_UINT64(10 * DAY, plan.floor);

    /* and the new days push it out, one by one */
    parts[8] = (mdb_retention_part_t){.start = 100 * DAY, .bytes = 10};
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 9, &plan));
    EXPECT_EQ_INT(1, plan.expired);
    EXPECT_EQ_UINT64(11 * DAY, plan.floor);

    /* A clock that is years ahead: the partitions that were of the future
     * are now old ones, and only the ones that are too many are deleted,
     * not all the history */
    days(parts, 9, 93, 10);
    params.now = 5000 * DAY;
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 9, &plan));
    EXPECT_EQ_INT(1, plan.expired);
    EXPECT_EQ_UINT64(94 * DAY, plan.floor);

    /* A clock that is behind: the partitions after it are not counted nor
     * deleted, and the other ones are the ones that are looked at */
    days(parts, 12, 90, 10);
    params.now = 97 * DAY + HOUR;
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 12, &plan));
    EXPECT_EQ_INT(4, plan.future);
    EXPECT_EQ_INT(0, plan.expired);
    EXPECT_EQ_UINT64(90 * DAY, plan.floor);

    /* the one that starts in the tolerance is not of the future */
    params.now = 98 * DAY - 60000;
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 12, &plan));
    EXPECT_EQ_INT(3, plan.future);
    EXPECT_EQ_INT(1, plan.expired);

    /* no retention by time */
    params.keep = 0;
    params.now = 100 * DAY;
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 12, &plan));
    EXPECT_EQ_INT(0, plan.expired);
    EXPECT_EQ_UINT64(0, plan.floor);

    return 0;
}

DEF_TEST(size)
{
    mdb_retention_part_t parts[16];
    mdb_retention_plan_t plan;
    mdb_retention_params_t params = {.partition = DAY, .now = 100 * DAY + 5 * HOUR,
                                     .max_bytes = 1000, .other_bytes = 100};

    /* 10 partitions of 100 bytes and 100 more: two of them are too many */
    days(parts, 10, 91, 100);
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 10, &plan));
    EXPECT_EQ_INT(1, plan.expired);
    EXPECT_EQ_INT(1, plan.by_size);
    EXPECT_EQ_UINT64(100, plan.bytes);
    /* a point of the partition that was deleted is not accepted */
    EXPECT_EQ_UINT64(92 * DAY, plan.floor);
    EXPECT_EQ_UINT64(92 * DAY, plan.oldest);
    OK(!plan.over);

    params.other_bytes = 101;
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 10, &plan));
    EXPECT_EQ_INT(2, plan.expired);
    EXPECT_EQ_UINT64(93 * DAY, plan.floor);

    /* in the limit nothing is deleted */
    params.other_bytes = 0;
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 10, &plan));
    EXPECT_EQ_INT(0, plan.expired);
    EXPECT_EQ_UINT64(0, plan.floor);

    /* The partition of now is never deleted: what is left has more bytes
     * than the limit, and it is said */
    params.max_bytes = 50;
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 10, &plan));
    EXPECT_EQ_INT(9, plan.expired);
    EXPECT_EQ_UINT64(900, plan.bytes);
    EXPECT_EQ_UINT64(100 * DAY, plan.floor);
    EXPECT_EQ_UINT64(100 * DAY, plan.oldest);
    OK(plan.over);

    /* without a partition of now all of them can be deleted, and the points
     * of all their days are not accepted */
    days(parts, 3, 91, 100);
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 3, &plan));
    EXPECT_EQ_INT(3, plan.expired);
    EXPECT_EQ_UINT64(94 * DAY, plan.floor);
    EXPECT_EQ_UINT64(0, plan.oldest);
    OK(!plan.over);

    /* the ones of the future have bytes, and they are not deleted */
    params.max_bytes = 250;
    params.now = 92 * DAY + HOUR;
    days(parts, 5, 91, 100);
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 5, &plan));
    EXPECT_EQ_INT(3, plan.future);
    EXPECT_EQ_INT(1, plan.expired);
    EXPECT_EQ_UINT64(92 * DAY, plan.floor);
    OK(plan.over);

    /* time and size: the one that deletes more */
    params = (mdb_retention_params_t){.partition = DAY, .now = 100 * DAY + HOUR, .keep = 8,
                                      .max_bytes = 500};
    days(parts, 10, 91, 100);
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 10, &plan));
    EXPECT_EQ_INT(5, plan.expired);
    EXPECT_EQ_INT(2, plan.by_time);
    EXPECT_EQ_INT(3, plan.by_size);
    EXPECT_EQ_UINT64(96 * DAY, plan.floor);

    params.max_bytes = 5000;
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 10, &plan));
    EXPECT_EQ_INT(2, plan.expired);
    EXPECT_EQ_INT(0, plan.by_size);
    EXPECT_EQ_UINT64(93 * DAY, plan.floor);

    return 0;
}

DEF_TEST(free)
{
    mdb_retention_part_t parts[16];
    mdb_retention_plan_t plan;
    mdb_retention_params_t params = {.partition = DAY, .now = 100 * DAY + 5 * HOUR,
                                     .min_free = 1000, .free_bytes = 1000};

    days(parts, 10, 91, 100);
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 10, &plan));
    EXPECT_EQ_INT(0, plan.expired);
    OK(!plan.low);

    /* what is deleted is what the file system gets */
    params.free_bytes = 850;
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 10, &plan));
    EXPECT_EQ_INT(2, plan.expired);
    EXPECT_EQ_INT(2, plan.by_free);
    EXPECT_EQ_UINT64(93 * DAY, plan.floor);
    OK(!plan.low);

    /* not enough with all that can be deleted */
    params.free_bytes = 50;
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 10, &plan));
    EXPECT_EQ_INT(9, plan.expired);
    OK(plan.low);

    /* with a retention by time too: what it deletes counts */
    params = (mdb_retention_params_t){.partition = DAY, .now = 100 * DAY + HOUR, .keep = 8,
                                      .min_free = 1000, .free_bytes = 850};
    EXPECT_EQ_INT(0, mdb_retention_plan(&params, parts, 10, &plan));
    EXPECT_EQ_INT(2, plan.expired);
    EXPECT_EQ_INT(2, plan.by_time);
    EXPECT_EQ_INT(0, plan.by_free);

    return 0;
}

/* Any partitions and any limits: what the plan says is what its rules say. */
DEF_TEST(random)
{
    uint64_t state = 0x9e3779b97f4a7c15ULL;
    int fails = 0;

    for (int round = 0; round < 20000; round++) {
        mdb_retention_part_t parts[24];
        size_t num = 0;
        uint64_t day = 50;
        uint64_t total = 0;

        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        uint64_t r = state;

        size_t want = (size_t)(r % 24);
        r >>= 5;
        for (size_t i = 0; i < want; i++) {
            day += 1 + ((r >> i) & 1) * (i % 3);
            parts[num++] = (mdb_retention_part_t){.start = day * DAY, .bytes = 50 + (i * 37) % 200};
            total += parts[num - 1].bytes;
        }

        mdb_retention_params_t params = {.partition = DAY,
                                         .now = (40 + (r >> 24) % 50) * DAY + (r >> 32) % DAY,
                                         .tolerance = 600000,
                                         .keep = (r >> 40) % 12,
                                         .max_bytes = ((r >> 44) % 4 == 0) ? 0 : (r >> 46) % 3000,
                                         .other_bytes = (r >> 58) % 4 * 40,
                                         .min_free = ((r >> 60) % 3 == 0) ? (r >> 50) % 2000 : 0,
                                         .free_bytes = (r >> 52) % 1500};
        total += params.other_bytes;

        mdb_retention_plan_t plan;
        if (mdb_retention_plan(&params, parts, num, &plan) != 0) {
            fails++;
            continue;
        }

        size_t future = 0;
        size_t deletable = 0;
        for (size_t i = 0; i < num; i++) {
            if (parts[i].start > (params.now + params.tolerance))
                future++;
            else if ((parts[i].start + DAY) <= params.now)
                deletable++;
        }
        size_t past = num - future;

        uint64_t bytes = 0;
        for (size_t i = 0; i < plan.expired; i++)
            bytes += parts[i].bytes;

        bool bad = false;
        /* only old partitions are deleted, and the reasons are all of them */
        bad |= plan.future != future;
        bad |= plan.expired > deletable;
        bad |= plan.bytes != bytes;
        bad |= (plan.by_time + plan.by_size + plan.by_free) != plan.expired;
        /* no more than keep are left, if they can be deleted */
        if ((params.keep > 0) && (past > params.keep))
            bad |= (plan.expired < MIN(past - params.keep, deletable));
        /* the limits are met, or nothing more can be deleted */
        bool over = (params.max_bytes > 0) && ((total - bytes) > params.max_bytes);
        bool low = (params.min_free > 0) && ((params.free_bytes + bytes) < params.min_free);
        bad |= plan.over != over;
        bad |= plan.low != low;
        if (over || low)
            bad |= plan.expired != deletable;
        /* nothing is deleted without a reason: with one less, some limit is
         * not met */
        if (plan.expired > 0) {
            uint64_t less = bytes - parts[plan.expired - 1].bytes;
            bool need = (params.keep > 0) && (past > params.keep) &&
                        (plan.expired <= (past - params.keep));
            need |= (params.max_bytes > 0) && ((total - less) > params.max_bytes);
            need |= (params.min_free > 0) && ((params.free_bytes + less) < params.min_free);
            bad |= !need;
        }
        /* the floor is not after the oldest partition that is left, and no
         * partition that is deleted is after it */
        if (plan.expired > 0)
            bad |= plan.floor < (parts[plan.expired - 1].start + DAY);
        if ((plan.expired < past) && (plan.floor != 0))
            bad |= plan.floor > parts[plan.expired].start;
        bad |= plan.oldest != (plan.expired < num ? parts[plan.expired].start : 0);

        if (bad)
            fails++;
    }
    EXPECT_EQ_INT(0, fails);

    return 0;
}

int main(void)
{
    RUN_TEST(keep);
    RUN_TEST(arguments);
    RUN_TEST(time);
    RUN_TEST(size);
    RUN_TEST(free);
    RUN_TEST(random);

    END_TEST;
}
