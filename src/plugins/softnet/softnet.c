// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/itoa.h"

static char *path_proc_softnet;

enum {
    FAM_SOFTNET_PROCESSED,
    FAM_SOFTNET_DROPPED,
    FAM_SOFTNET_TIMES_SQUEEZED,
    FAM_SOFTNET_RECEIVED_RPS,
    FAM_SOFTNET_FLOW_LIMIT,
    FAM_SOFTNET_BACKLOG_LENGTH,
    FAM_SOFTNET_INPUT_QUEUE_LENGTH,
    FAM_SOFTNET_PROCESS_QUEUE_LENGTH,
    FAM_SOFTNET_MAX,
};

static metric_family_t fams[FAM_SOFTNET_MAX]= {
    [FAM_SOFTNET_PROCESSED] = {
        .name = "system_softnet_processed",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of processed packets.",
    },
    [FAM_SOFTNET_DROPPED] = {
        .name = "system_softnet_dropped",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of dropped packets.",
    },
    [FAM_SOFTNET_TIMES_SQUEEZED] = {
        .name = "system_softnet_times_squeezed",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of times processing packets ran out of quota.",
    },
    [FAM_SOFTNET_RECEIVED_RPS] = {
        .name = "system_softnet_received_rps",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of steering packets received.",
    },
    [FAM_SOFTNET_FLOW_LIMIT] = {
        .name = "system_softnet_flow_limit",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of times processing packets hit flow limit.",
    },
    [FAM_SOFTNET_BACKLOG_LENGTH] = {
        .name = "system_softnet_backlog_length",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of packets in backlog queue, sum of input queue and process queue.",
    },
    [FAM_SOFTNET_INPUT_QUEUE_LENGTH] = {
        .name = "system_softnet_input_queue_length",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of packets in the input queue.",
    },
    [FAM_SOFTNET_PROCESS_QUEUE_LENGTH] = {
        .name = "system_softnet_process_queue_length",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of packets in the process queue.",
    },
};

typedef struct {
    int field;
    int fam;
} field_fam_t;

static field_fam_t field_fam[] = {
    {  0, FAM_SOFTNET_PROCESSED            },
    {  1, FAM_SOFTNET_DROPPED              },
    {  2, FAM_SOFTNET_TIMES_SQUEEZED       },
    {  9, FAM_SOFTNET_RECEIVED_RPS         },
    { 10, FAM_SOFTNET_FLOW_LIMIT           },
    { 11, FAM_SOFTNET_BACKLOG_LENGTH       },
    { 13, FAM_SOFTNET_INPUT_QUEUE_LENGTH   },
    { 14, FAM_SOFTNET_PROCESS_QUEUE_LENGTH }
};
static size_t field_fam_size = STATIC_ARRAY_SIZE(field_fam);

static int parse_hex_uint64(const char *str, uint64_t *out)
{
    if ((str == NULL) || (*str == '\0') || (*str == '-') || (*str == '+'))
        return -1;

    errno = 0;
    char *endptr = NULL;
    unsigned long long val = strtoull(str, &endptr, 16);
    if ((errno != 0) || (endptr == str) || (*endptr != '\0'))
        return -1;

    *out = (uint64_t)val;
    return 0;
}

static int softnet_read(void)
{
    FILE *fh = fopen(path_proc_softnet, "r");
    if (fh == NULL) {
        PLUGIN_WARNING("Unable to open '%s': %s", path_proc_softnet, STRERRNO);
        return -1;
    }

    char buffer[256];
    char *fields[16];
    uint64_t ncpu = 0;
    while (fgets(buffer, sizeof(buffer), fh) != NULL) {
        int fields_num = strsplit(buffer, fields, STATIC_ARRAY_SIZE(fields));

        if (fields_num < 6)
            continue;

        char cpu[ITOA_MAX];

        if (fields_num >= 13) {
            uint64_t fcpu = 0;
            if (parse_hex_uint64(fields[12], &fcpu) != 0)
                continue;
            uitoa(fcpu, cpu);
        } else {
            uitoa(ncpu, cpu);
        }
        ncpu++;

        for (size_t i = 0; i < field_fam_size; i++) {
            int field = field_fam[i].field;
            if (fields_num <= field)
                continue;

            uint64_t val = 0;
            if (parse_hex_uint64(fields[field], &val) != 0)
                continue;

            metric_family_t *fam = &fams[field_fam[i].fam];

            if (fam->type == METRIC_TYPE_GAUGE) {
                metric_family_append(fam, VALUE_GAUGE(val), NULL,
                                     &LABEL_PAIR_CONST("cpu", cpu), NULL);
            } else if (fam->type == METRIC_TYPE_COUNTER) {
                metric_family_append(fam, VALUE_COUNTER(val), NULL,
                                     &LABEL_PAIR_CONST("cpu", cpu), NULL);
            }
        }
    }

    fclose(fh);

    plugin_dispatch_metric_family_array(fams, FAM_SOFTNET_MAX, 0);

    return 0;
}

static int softnet_init(void)
{
    path_proc_softnet = plugin_procpath("net/softnet_stat");
    if (path_proc_softnet == NULL) {
        PLUGIN_ERROR("Cannot get proc path.");
        return -1;
    }

    return 0;
}

static int softnet_shutdown(void)
{
    sfree(&path_proc_softnet);
    return 0;
}

void module_register(void)
{
    plugin_register_init("softnet", softnet_init);
    plugin_register_read("softnet", softnet_read);
    plugin_register_shutdown("softnet", softnet_shutdown);
}
