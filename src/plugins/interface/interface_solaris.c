// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2005-2020  Florian octo Forster
// SPDX-FileCopyrightText: Copyright (C) 2009-2024 Manuel Sanmartín
// SPDX-FileContributor: Florian octo Forster <octo at collectd.org>
// SPDX-FileContributor: Sune Marcher <sm at flork.dk>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/kstat.h"
#include "libutils/exclist.h"
#include "interface.h"

#ifdef HAVE_SYS_TYPES_H
#    include <sys/types.h>
#endif

/* One cannot include both. This sucks. */
#ifdef HAVE_LINUX_IF_H
#    include <linux/if.h>
#elif defined(HAVE_NET_IF_H)
#    include <net/if.h>
#endif

#ifdef HAVE_LINUX_NETDEVICE_H
#    include <linux/netdevice.h>
#endif

#ifdef HAVE_IFADDRS_H
#    include <ifaddrs.h>
#endif


extern exclist_t excl_interface;
extern bool report_inactive;
extern bool unique_name;
extern metric_family_t fams[FAM_INTERFACE_MAX];

#define MAX_NUMIF 256
static kstat_ctl_t *kc;
static kstat_t *ksp[MAX_NUMIF];
static size_t numif;

static void interface_scan_kstat(void)
{
    kstat_t *ksp_chain;

    for (numif = 0, ksp_chain = kc->kc_chain; ksp_chain != NULL; ksp_chain = ksp_chain->ks_next) {
        if (strcmp(ksp_chain->ks_class, "net") != 0)
            continue;
        if (ksp_chain->ks_type != KSTAT_TYPE_NAMED)
            continue;
        if (kstat_read(kc, ksp_chain, NULL) == -1)
            continue;
        if (get_kstat_value(ksp_chain, "obytes") == -1LL)
            continue;

        if (numif >= MAX_NUMIF) {
            PLUGIN_WARNING("More than %d network interfaces found, ignoring the rest.", MAX_NUMIF);
            break;
        }

        ksp[numif++] = ksp_chain;
    }
}

static long long interface_kstat_value(kstat_t *ks, const char *name, const char *fallback_name)
{
    long long value = get_kstat_value(ks, name);
    if ((value == -1) && (fallback_name != NULL))
        value = get_kstat_value(ks, fallback_name);

    return value;
}

int interface_read(void)
{
    if (kc == NULL)
        return -1;

    kid_t kid = kstat_chain_update(kc);
    if (kid < 0) {
        PLUGIN_ERROR("kstat_chain_update failed.");
        return -1;
    }

    if (kid > 0)
        interface_scan_kstat();

    for (size_t i = 0; i < numif; i++) {
        if (kstat_read(kc, ksp[i], NULL) == -1)
            continue;

        char iname[128];
        if (unique_name) {
            ssnprintf(iname, sizeof(iname), "%s_%d_%s",
                             ksp[i]->ks_module, ksp[i]->ks_instance, ksp[i]->ks_name);
        } else {
            sstrncpy(iname, ksp[i]->ks_name, sizeof(iname));
        }

        if (!exclist_match(&excl_interface, iname))
            continue;

        if (!report_inactive) {
            long long rx_pkts = interface_kstat_value(ksp[i], "ipackets64", "ipackets");
            long long tx_pkts = interface_kstat_value(ksp[i], "opackets64", "opackets");
            if (((rx_pkts == 0) || (rx_pkts == -1)) &&
                ((tx_pkts == 0) || (tx_pkts == -1)))
                continue;
        }

        struct {
            int fam;
            char const *name;
            char const *fallback_name;
        } metrics[] = {
            {FAM_INTERFACE_RX_BYTES,   "rbytes64",   "rbytes"  },
            {FAM_INTERFACE_RX_PACKETS, "ipackets64", "ipackets"},
            {FAM_INTERFACE_RX_ERRORS,  "ierrors",    NULL      },
            {FAM_INTERFACE_TX_BYTES,   "obytes64",   "obytes"  },
            {FAM_INTERFACE_TX_PACKETS, "opackets64", "opackets"},
            {FAM_INTERFACE_TX_ERRORS,  "oerrors",    NULL      },
        };

        for (size_t j = 0; j < STATIC_ARRAY_SIZE(metrics); j++) {
            long long value = interface_kstat_value(ksp[i], metrics[j].name,
                                                    metrics[j].fallback_name);
            if (value == -1)
                continue;

            metric_family_append(&fams[metrics[j].fam], VALUE_COUNTER((uint64_t)value), NULL,
                                 &LABEL_PAIR_CONST("interface", iname), NULL);
        }
    }

    plugin_dispatch_metric_family_array(fams, FAM_INTERFACE_MAX, 0);

    return 0;
}

int interface_init(void)
{
    numif = 0;

    if (kc == NULL)
        kc = kstat_open();

    if (kc == NULL) {
        PLUGIN_ERROR("kstat_open failed.");
        return -1;
    }

    interface_scan_kstat();

    return 0;
}

int interface_shutdown(void)
{
    exclist_reset(&excl_interface);

    numif = 0;
    if (kc != NULL) {
        kstat_close(kc);
        kc = NULL;
    }

    return 0;
}
