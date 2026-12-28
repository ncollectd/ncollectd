// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/retention.h"

#include <errno.h>

uint64_t mdb_retention_keep(uint64_t time, uint64_t partition)
{
    if ((time == 0) || (partition == 0))
        return 0;

    /* a part of a day is a day */
    return (time + partition - 1) / partition + 1;
}

int mdb_retention_plan(const mdb_retention_params_t *params, const mdb_retention_part_t *parts,
                       size_t num, mdb_retention_plan_t *plan)
{
    if ((params == NULL) || (plan == NULL) || ((parts == NULL) && (num > 0)) ||
        (params->partition == 0))
        return EINVAL;

    for (size_t i = 1; i < num; i++) {
        if (parts[i].start <= parts[i - 1].start)
            return EINVAL;
    }

    *plan = (mdb_retention_plan_t){0};

    /* The partitions of the future are the last ones: now is before all the
     * times that they have. They are not counted, and they are not deleted. */
    uint64_t limit = params->now + params->tolerance;
    if (limit < params->now)
        limit = UINT64_MAX;

    size_t past = num;
    while ((past > 0) && (parts[past - 1].start > limit))
        past--;
    plan->future = num - past;

    /* The one of now is not deleted: the ones before it can be */
    size_t old = past;
    while ((old > 0) && ((parts[old - 1].start + params->partition) > params->now))
        old--;

    uint64_t total = params->other_bytes;
    for (size_t i = 0; i < num; i++)
        total += parts[i].bytes;

    /* By time: the most recent ones that have data are kept */
    size_t expired = 0;
    if ((params->keep > 0) && (past > params->keep))
        expired = MIN(past - (size_t)params->keep, old);
    plan->by_time = expired;

    uint64_t freed = 0;
    for (size_t i = 0; i < expired; i++)
        freed += parts[i].bytes;

    /* By size: the oldest one until the directory has no more bytes than
     * its limit */
    if (params->max_bytes > 0) {
        while ((expired < old) && ((total - freed) > params->max_bytes)) {
            freed += parts[expired++].bytes;
            plan->by_size++;
        }
        plan->over = (total - freed) > params->max_bytes;
    }

    /* By the free space: what is deleted is what the file system gets */
    if (params->min_free > 0) {
        while ((expired < old) && ((params->free_bytes + freed) < params->min_free)) {
            freed += parts[expired++].bytes;
            plan->by_free++;
        }
        plan->low = (params->free_bytes + freed) < params->min_free;
    }

    plan->expired = expired;
    plan->bytes = freed;

    if (expired < num)
        plan->oldest = parts[expired].start;

    /* A point of a partition that was deleted would bring it back, and one
     * of a partition before the ones that are kept by time would be the
     * next one to be deleted. */
    if (expired > 0)
        plan->floor = (expired < past) ? parts[expired].start
                                       : parts[expired - 1].start + params->partition;
    else if ((params->keep > 0) && (past >= params->keep) && (past > 0))
        plan->floor = parts[past - (size_t)params->keep].start;

    return 0;
}
