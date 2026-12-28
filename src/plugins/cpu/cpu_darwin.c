// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2005-2014 Florian octo Forster
// SPDX-FileCopyrightText: Copyright (C) 2008 Oleg King
// SPDX-FileCopyrightText: Copyright (C) 2009 Simon Kuhnle
// SPDX-FileCopyrightText: Copyright (C) 2009 Manuel Sanmartin
// SPDX-FileCopyrightText: Copyright (C) 2009-2024 Manuel Sanmartín
// SPDX-FileCopyrightText: Copyright (C) 2013-2014 Pierre-Yves Ritschard
// SPDX-FileContributor: Florian octo Forster <octo at collectd.org>
// SPDX-FileContributor: Oleg King <king2 at kaluga.ru>
// SPDX-FileContributor: Simon Kuhnle <simon at blarzwurst.de>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>
// SPDX-FileContributor: Pierre-Yves Ritschard <pyr at spootnik.org>


#include "plugin.h"
#include "libutils/common.h"
#include "libutils/itoa.h"

#ifdef HAVE_MACH_KERN_RETURN_H
#    include <mach/kern_return.h>
#endif
#ifdef HAVE_MACH_MACH_INIT_H
#    include <mach/mach_init.h>
#endif
#ifdef HAVE_MACH_HOST_PRIV_H
#    include <mach/host_priv.h>
#endif
#ifdef HAVE_MACH_MACH_ERROR_H
#    include <mach/mach_error.h>
#endif
#ifdef HAVE_MACH_MACH_PORT_H
#    include <mach/mach_port.h>
#endif
#ifdef HAVE_MACH_PROCESSOR_INFO_H
#    include <mach/processor_info.h>
#endif
#ifdef HAVE_MACH_PROCESSOR_H
#    include <mach/processor.h>
#endif
#ifdef HAVE_MACH_VM_MAP_H
#    include <mach/vm_map.h>
#endif

#include "cpu.h"

static mach_port_t port_host;
static processor_port_array_t cpu_list;
static mach_msg_type_number_t cpu_list_len;
static double tick_hz = 100.0;

extern metric_family_t fams[];

int cpu_read(void)
{
    processor_cpu_load_info_data_t cpu_info;
    mach_msg_type_number_t cpu_info_len;

    host_t cpu_host;

    uint64_t cpu_all_user = 0;
    uint64_t cpu_all_nice = 0;
    uint64_t cpu_all_system = 0;
    uint64_t cpu_all_idle = 0;

    cdtime_t now = cdtime();
    size_t valid_cpus = 0;

    for (mach_msg_type_number_t cpu = 0; cpu < cpu_list_len; cpu++) {
        cpu_host = 0;
        cpu_info_len = PROCESSOR_CPU_LOAD_INFO_COUNT;

        int status = processor_info(cpu_list[cpu], PROCESSOR_CPU_LOAD_INFO, &cpu_host,
                                    (processor_info_t)&cpu_info, &cpu_info_len);
        if (status != KERN_SUCCESS) {
            PLUGIN_ERROR("processor_info (PROCESSOR_CPU_LOAD_INFO) failed: %s",
                         mach_error_string(status));
            continue;
        }

        if (cpu_info_len < CPU_STATE_MAX) {
            PLUGIN_ERROR("processor_info returned only %i elements..", cpu_info_len);
            continue;
        }

        valid_cpus++;

        char buffer_cpu[ITOA_MAX];
        itoa(cpu, buffer_cpu);

        cpu_all_user += cpu_info.cpu_ticks[CPU_STATE_USER];
        metric_family_append(&fams[FAM_CPU_USAGE],
                             VALUE_COUNTER_FLOAT64((double)cpu_info.cpu_ticks[CPU_STATE_USER]/tick_hz),
                             NULL,
                             &LABEL_PAIR_CONST("state", "user"),
                             &LABEL_PAIR_CONST("cpu", buffer_cpu), NULL);
        cpu_all_nice += cpu_info.cpu_ticks[CPU_STATE_NICE];
        metric_family_append(&fams[FAM_CPU_USAGE],
                             VALUE_COUNTER_FLOAT64((double)cpu_info.cpu_ticks[CPU_STATE_NICE]/tick_hz),
                             NULL,
                             &LABEL_PAIR_CONST("state", "nice"),
                             &LABEL_PAIR_CONST("cpu", buffer_cpu), NULL);
        cpu_all_system += cpu_info.cpu_ticks[CPU_STATE_SYSTEM];
        metric_family_append(&fams[FAM_CPU_USAGE],
                             VALUE_COUNTER_FLOAT64((double)cpu_info.cpu_ticks[CPU_STATE_SYSTEM]/tick_hz),
                             NULL,
                             &LABEL_PAIR_CONST("state", "system"),
                             &LABEL_PAIR_CONST("cpu", buffer_cpu), NULL);
        cpu_all_idle += cpu_info.cpu_ticks[CPU_STATE_IDLE];
        metric_family_append(&fams[FAM_CPU_USAGE],
                             VALUE_COUNTER_FLOAT64((double)cpu_info.cpu_ticks[CPU_STATE_IDLE]/tick_hz),
                             NULL,
                             &LABEL_PAIR_CONST("state", "idle"),
                             &LABEL_PAIR_CONST("cpu", buffer_cpu), NULL);
    }

    if (valid_cpus == 0)
        return -1;

    metric_family_append(&fams[FAM_CPU_ALL_USAGE],
                         VALUE_COUNTER_FLOAT64((double)cpu_all_user/tick_hz), NULL,
                         &LABEL_PAIR_CONST("state", "user"), NULL);
    metric_family_append(&fams[FAM_CPU_ALL_USAGE],
                         VALUE_COUNTER_FLOAT64((double)cpu_all_nice/tick_hz), NULL,
                         &LABEL_PAIR_CONST("state", "nice"), NULL);
    metric_family_append(&fams[FAM_CPU_ALL_USAGE],
                         VALUE_COUNTER_FLOAT64((double)cpu_all_system/tick_hz), NULL,
                         &LABEL_PAIR_CONST("state", "system"), NULL);
    metric_family_append(&fams[FAM_CPU_ALL_USAGE],
                         VALUE_COUNTER_FLOAT64((double)cpu_all_idle/tick_hz), NULL,
                         &LABEL_PAIR_CONST("state", "idle"), NULL);

    metric_family_append(&fams[FAM_CPU_COUNT], VALUE_GAUGE(valid_cpus), NULL, NULL);

    plugin_dispatch_metric_family_array(fams, FAM_CPU_MAX, now);

    return 0;
}

int cpu_init(void)
{
    long ticks = sysconf(_SC_CLK_TCK);
    if (ticks <= 0) {
        PLUGIN_ERROR("sysconf(_SC_CLK_TCK) failed: %s.", STRERRNO);
        return -1;
    }
    tick_hz = ticks;

    port_host = mach_host_self();

    kern_return_t status = host_processors(port_host, &cpu_list, &cpu_list_len);
    if (status == KERN_INVALID_ARGUMENT) {
        PLUGIN_ERROR("Don't have a privileged host control port. "
                     "The most common cause for this problem is "
                     "that ncollectd is running without root "
                     "privileges, which are required to read CPU "
                     "load information.");
        mach_port_deallocate(mach_task_self(), port_host);
        port_host = 0;
        cpu_list_len = 0;
        return -1;
    }
    if (status != KERN_SUCCESS) {
        PLUGIN_ERROR("host_processors() failed with status %d.", (int)status);
        mach_port_deallocate(mach_task_self(), port_host);
        port_host = 0;
        cpu_list_len = 0;
        return -1;
    }

    PLUGIN_INFO("Found %i processor%s.", (int)cpu_list_len, cpu_list_len == 1 ? "" : "s");

    return 0;
}

int cpu_shutdown(void)
{
    if (cpu_list != NULL) {
        for (mach_msg_type_number_t cpu = 0; cpu < cpu_list_len; cpu++) {
            mach_port_deallocate(mach_task_self(), cpu_list[cpu]);
        }
        vm_deallocate(mach_task_self(), (vm_address_t)cpu_list, cpu_list_len * sizeof(*cpu_list));
        cpu_list = NULL;
    }
    cpu_list_len = 0;

    if (port_host != 0) {
        mach_port_deallocate(mach_task_self(), port_host);
        port_host = 0;
    }

    return 0;
}
