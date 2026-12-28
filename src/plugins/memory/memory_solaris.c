// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2005-2020 Florian octo Forster
// SPDX-FileCopyrightText: Copyright (C) 2009 Simon Kuhnle
// SPDX-FileCopyrightText: Copyright (C) 2009-2024 Manuel Sanmartín
// SPDX-FileContributor: Florian octo Forster <octo at collectd.org>
// SPDX-FileContributor: Simon Kuhnle <simon at blarzwurst.de>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/kstat.h"

#include "memory.h"

extern metric_family_t memory_fams[];

static int pagesize;

static kstat_ctl_t *kc;
static kstat_t *ksp;
static kstat_t *ksz;

int memory_read(void)
{
    /* Most of the additions here were taken as-is from the k9toolkit from
     * Brendan Gregg and are subject to change I guess */

    if (kc == NULL)
        return -1;

    kid_t kid = kstat_chain_update(kc);
    if (kid < 0) {
        PLUGIN_ERROR("kstat_chain_update failed.");
        return -1;
    }

    if ((kid > 0) || (ksp == NULL)) {
        if (get_kstat(kc, &ksp, "unix", 0, "system_pages") != 0) {
            ksp = NULL;
            ksz = NULL;
            return -1;
        }
        if (get_kstat(kc, &ksz, "zfs", 0, "arcstats") != 0)
            ksz = NULL;
    } else {
        if (kstat_read(kc, ksp, NULL) == -1) {
            PLUGIN_ERROR("kstat_read(unix:0:system_pages) failed.");
            return -1;
        }
        if ((ksz != NULL) && (kstat_read(kc, ksz, NULL) == -1)) {
            PLUGIN_WARNING("kstat_read(zfs:0:arcstats) failed.");
            ksz = NULL;
        }
    }

    long long mem_used = get_kstat_value(ksp, "pagestotal");
    long long mem_free = get_kstat_value(ksp, "pagesfree");
    long long mem_lock = get_kstat_value(ksp, "pageslocked");
    long long pp_kernel = get_kstat_value(ksp, "pp_kernel");
    long long physmem = get_kstat_value(ksp, "physmem");
    long long availrmem = get_kstat_value(ksp, "availrmem");

    if ((mem_used < 0LL) || (mem_free < 0LL) || (mem_lock < 0LL) ||
        (pp_kernel < 0LL) || (physmem < 0LL) || (availrmem < 0LL)) {
        PLUGIN_ERROR("Failed to read system_pages kstat values.");
        return -1;
    }

    long long arcsize = 0;
    bool has_arc = false;
    if (ksz != NULL) {
        arcsize = get_kstat_value(ksz, "size");
        if (arcsize >= 0LL)
            has_arc = true;
        else
            arcsize = 0;
    }

    long long mem_unus = (physmem > mem_used) ? (physmem - mem_used) : 0;

    if (mem_used < (mem_free + mem_lock)) {
        /* source: http://wesunsolve.net/bugid/id/4909199
         * this seems to happen when swap space is small, e.g. 2G on a 32G system
         * we will make some assumptions here
         * educated solaris internals help welcome here */
        PLUGIN_DEBUG("pages total is smaller than \"free\" "
                     "+ \"locked\". This is probably due to small swap space");
        mem_free = availrmem;
        mem_used = 0;
    } else {
        mem_used -= mem_free + mem_lock;
    }

    /* mem_kern is accounted for in mem_lock */
    long long mem_kern = 0;
    if (pp_kernel < mem_lock) {
        mem_kern = pp_kernel;
        mem_lock -= pp_kernel;
    } else {
        mem_kern = mem_lock;
        mem_lock = 0;
    }

    double mem_kern_bytes = ((double)mem_kern * (double)pagesize) - (double)arcsize;
    if (mem_kern_bytes < 0.0)
        mem_kern_bytes = 0.0;

    metric_family_append(&memory_fams[FAM_MEMORY_USED_BYTES],
                         VALUE_GAUGE((double)mem_used * (double)pagesize), NULL, NULL);
    metric_family_append(&memory_fams[FAM_MEMORY_FREE_BYTES],
                         VALUE_GAUGE((double)mem_free * (double)pagesize), NULL, NULL);
    metric_family_append(&memory_fams[FAM_MEMORY_LOCKED_BYTES],
                         VALUE_GAUGE((double)mem_lock * (double)pagesize), NULL, NULL);
    metric_family_append(&memory_fams[FAM_MEMORY_KERNEL_BYTES],
                         VALUE_GAUGE(mem_kern_bytes), NULL, NULL);
    metric_family_append(&memory_fams[FAM_MEMORY_UNUSED_BYTES],
                         VALUE_GAUGE((double)mem_unus * (double)pagesize), NULL, NULL);
    if (has_arc)
        metric_family_append(&memory_fams[FAM_MEMORY_ARC_BYTES],
                             VALUE_GAUGE((double)arcsize), NULL, NULL);

    plugin_dispatch_metric_family_array(memory_fams, FAM_MEMORY_MAX, 0);

    return 0;
}

int memory_init(void)
{
    /* getpagesize(3C) tells me this does not fail.. */
    pagesize = getpagesize();
    if (pagesize <= 0) {
        PLUGIN_ERROR("Invalid pagesize: %i", pagesize);
        return -1;
    }

    if (kc == NULL)
        kc = kstat_open();

    if (kc == NULL) {
        PLUGIN_ERROR("kstat_open failed.");
        return -1;
    }

    if (get_kstat(kc, &ksp, "unix", 0, "system_pages") != 0) {
        ksp = NULL;
        kstat_close(kc);
        kc = NULL;
        return -1;
    }

    if (get_kstat(kc, &ksz, "zfs", 0, "arcstats") != 0)
        ksz = NULL;

    return 0;
}

int memory_shutdown(void)
{
    if (kc != NULL) {
        kstat_close(kc);
        kc = NULL;
    }
    ksp = NULL;
    ksz = NULL;

    return 0;
}
