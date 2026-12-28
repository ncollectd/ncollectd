// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/exclist.h"

#ifndef KERNEL_LINUX
#error "No applicable input method."
#endif

enum {
    FAM_FCHOST_PORT_ONLINE,
    FAM_FCHOST_TX_FRAMES,
    FAM_FCHOST_TX_BYTES,
    FAM_FCHOST_RX_FRAMES,
    FAM_FCHOST_RX_BYTES,
    FAM_FCHOST_LIPS,
    FAM_FCHOST_NOS_EVENTS,
    FAM_FCHOST_ERROR_FRAMES,
    FAM_FCHOST_DUMPED_FRAMES,
    FAM_FCHOST_LINK_FAILURES,
    FAM_FCHOST_LOSS_OF_SYNC,
    FAM_FCHOST_LOSS_OF_SIGNAL,
    FAM_FCHOST_PRIMITIVE_SEQUENCE_PROTOCOL_ERRORS,
    FAM_FCHOST_INVALID_TX_WORDS,
    FAM_FCHOST_INVALID_CRCS,
    FAM_FCHOST_FCP_INPUT_REQUESTS,
    FAM_FCHOST_FCP_OUTPUT_REQUESTS,
    FAM_FCHOST_FCP_CONTROL_REQUESTS,
    FAM_FCHOST_FCP_INPUT_BYTES,
    FAM_FCHOST_FCP_OUTPUT_BYTES,
    FAM_FCHOST_MAX,
};

static metric_family_t fams[FAM_FCHOST_MAX] = {
    [FAM_FCHOST_PORT_ONLINE] = {
        .name = "system_fchost_port_online",
        .type = METRIC_TYPE_GAUGE,
        .help = "If the port status is online.",
    },
    [FAM_FCHOST_TX_FRAMES] = {
        .name = "system_fchost_tx_frames",
        .type = METRIC_TYPE_COUNTER,
        .help = "Transmitted FC frames.",
    },
    [FAM_FCHOST_TX_BYTES] = {
        .name = "system_fchost_tx_bytes",
        .type = METRIC_TYPE_COUNTER,
        .help = "Transmitted FC bytes.",
    },
    [FAM_FCHOST_RX_FRAMES] = {
        .name = "system_fchost_rx_frames",
        .type = METRIC_TYPE_COUNTER,
        .help = "Received FC frames."
    },
    [FAM_FCHOST_RX_BYTES] = {
        .name = "system_fchost_rx_bytes",
        .type = METRIC_TYPE_COUNTER,
        .help = "Received FC bytes.",
    },
    [FAM_FCHOST_LIPS] = {
        .name = "system_fchost_lips",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of LIP sequences.",
    },
    [FAM_FCHOST_NOS_EVENTS] = {
        .name = "system_fchost_nos_events",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of NOS sequences.",
    },
    [FAM_FCHOST_ERROR_FRAMES] = {
        .name = "system_fchost_error_frames",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of frames that are received in error.",
    },
    [FAM_FCHOST_DUMPED_FRAMES] = {
        .name = "system_fchost_dumped_frames",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of frames that are lost because of lack of host resources.",
    },
    [FAM_FCHOST_LINK_FAILURES] = {
        .name = "system_fchost_link_failures",
        .type = METRIC_TYPE_COUNTER,
        .help = "Link failure count.",
    },
    [FAM_FCHOST_LOSS_OF_SYNC] = {
        .name = "system_fchost_loss_of_sync",
        .type = METRIC_TYPE_COUNTER,
        .help = "Loss of synchronization count.",
    },
    [FAM_FCHOST_LOSS_OF_SIGNAL] = {
        .name = "system_fchost_loss_of_signal",
        .type = METRIC_TYPE_COUNTER,
        .help = "Loss of signal count.",
    },
    [FAM_FCHOST_PRIMITIVE_SEQUENCE_PROTOCOL_ERRORS] = {
        .name = "system_fchost_primitive_sequence_protocol_errors",
        .type = METRIC_TYPE_COUNTER,
        .help = "Primitive sequence protocol error count.",
    },
    [FAM_FCHOST_INVALID_TX_WORDS] = {
        .name = "system_fchost_invalid_tx_words",
        .type = METRIC_TYPE_COUNTER,
        .help = "Invalid transmission word count.",
    },
    [FAM_FCHOST_INVALID_CRCS] = {
        .name = "system_fchost_invalid_crcs",
        .type = METRIC_TYPE_COUNTER,
        .help = "Invalid CRC count.",
    },
    [FAM_FCHOST_FCP_INPUT_REQUESTS] = {
        .name = "system_fchost_fcp_input_requests",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of FCP operations with data input.",
    },
    [FAM_FCHOST_FCP_OUTPUT_REQUESTS] = {
        .name = "system_fchost_fcp_output_requests",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of FCP operations with data output.",
    },
    [FAM_FCHOST_FCP_CONTROL_REQUESTS] = {
        .name = "system_fchost_fcp_control_requests",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of FCP operations without data movement.",
    },
    [FAM_FCHOST_FCP_INPUT_BYTES] = {
        .name = "system_fchost_fcp_input_bytes",
        .type = METRIC_TYPE_COUNTER,
        .help = "Bytes of FCP data input.",
    },
    [FAM_FCHOST_FCP_OUTPUT_BYTES] = {
        .name = "system_fchost_fcp_output_bytes",
        .type = METRIC_TYPE_COUNTER,
        .help = "Bytes of FCP data output.",
    }
};

typedef struct {
    char *file;
    int shift;
    int fam;
} fchost_stats_t;

static fchost_stats_t fchost_stats[] = {
    { "statistics/tx_frames",                    0, FAM_FCHOST_TX_FRAMES                          },
    { "statistics/tx_words",                     2, FAM_FCHOST_TX_BYTES                           },
    { "statistics/rx_frames",                    0, FAM_FCHOST_RX_FRAMES                          },
    { "statistics/rx_words",                     2, FAM_FCHOST_RX_BYTES                           },
    { "statistics/lip_count",                    0, FAM_FCHOST_LIPS                               },
    { "statistics/nos_count",                    0, FAM_FCHOST_NOS_EVENTS                         },
    { "statistics/error_frames",                 0, FAM_FCHOST_ERROR_FRAMES                       },
    { "statistics/dumped_frames",                0, FAM_FCHOST_DUMPED_FRAMES                      },
    { "statistics/link_failure_count",           0, FAM_FCHOST_LINK_FAILURES                      },
    { "statistics/loss_of_sync_count",           0, FAM_FCHOST_LOSS_OF_SYNC                       },
    { "statistics/loss_of_signal_count",         0, FAM_FCHOST_LOSS_OF_SIGNAL                     },
    { "statistics/prim_seq_protocol_err_count",  0, FAM_FCHOST_PRIMITIVE_SEQUENCE_PROTOCOL_ERRORS },
    { "statistics/invalid_tx_word_count",        0, FAM_FCHOST_INVALID_TX_WORDS                   },
    { "statistics/invalid_crc_count",            0, FAM_FCHOST_INVALID_CRCS                       },
    { "statistics/fcp_input_requests",           0, FAM_FCHOST_FCP_INPUT_REQUESTS                 },
    { "statistics/fcp_output_requests",          0, FAM_FCHOST_FCP_OUTPUT_REQUESTS                },
    { "statistics/fcp_control_requests",         0, FAM_FCHOST_FCP_CONTROL_REQUESTS               },
    { "statistics/fcp_input_megabytes",         20, FAM_FCHOST_FCP_INPUT_BYTES                    },
    { "statistics/fcp_output_megabytes",        20, FAM_FCHOST_FCP_OUTPUT_BYTES                   },
};

static size_t fchost_stats_size = STATIC_ARRAY_SIZE(fchost_stats);

static char *path_sys_fchost = NULL;
static exclist_t excl_host;
static complain_t fchost_complaint = {0};

static int fchost_read_hosts(int dir_fd, const char *path, const char *filename,
                             __attribute__((unused)) void *ud)
{
    struct stat statbuf;
    int status = fstatat(dir_fd, filename, &statbuf, 0);
    if (status != 0) {
        if (errno != ENOENT)
            PLUGIN_ERROR("stat (%s) in %s failed: %s.", filename, path, STRERRNO);
        return 0;
    }

    if (S_ISDIR(statbuf.st_mode)) {
        if (!exclist_match(&excl_host, filename))
            return 0;

        int dir_host_fd = openat(dir_fd, filename, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dir_host_fd < 0) {
            if (errno != ENOENT)
                PLUGIN_ERROR("open (%s) in %s failed: %s.", filename, path, STRERRNO);
            return 0;
        }

        char port_name[256];
        ssize_t len = read_file_at(dir_host_fd, "port_name", port_name, sizeof(port_name));
        if (len <= 0) {
            PLUGIN_ERROR("read 'port_name' in %s/%s failed: %s.", path, filename, STRERRNO);
            close(dir_host_fd);
            return 0;
        }
        strstripnewline(port_name);

        double fchost_port_state = 0;
        char port_state[64];
        len = read_file_at(dir_host_fd, "port_state", port_state, sizeof(port_state));
        if (len <= 0) {
            PLUGIN_ERROR("read 'port_state' in %s/%s failed: %s.", path, filename, STRERRNO);
        } else {
            strstripnewline(port_state);
            if (strcasecmp(port_state, "Online") == 0)
                fchost_port_state = 1;
        }

        metric_family_append(&fams[FAM_FCHOST_PORT_ONLINE], VALUE_GAUGE(fchost_port_state), NULL,
                             &LABEL_PAIR_CONST("host", filename),
                             &LABEL_PAIR_CONST("port_name", port_name),
                             NULL);

        for (size_t i = 0; i < fchost_stats_size; i++) {
            fchost_stats_t *fcs = &fchost_stats[i];
            uint64_t value = 0;
            ssize_t fstatus = filetouint_at(dir_host_fd, fcs->file, &value);
            if ((fstatus == 0) && (value != UINT64_MAX)) {
                if (fcs->shift > 0)
                    value <<= fcs->shift;

                metric_family_append(&fams[fcs->fam], VALUE_COUNTER(value), NULL,
                                     &LABEL_PAIR_CONST("host", filename),
                                     &LABEL_PAIR_CONST("port_name", port_name),
                                     NULL);
            }
        }

        close(dir_host_fd);
    }

    return 0;
}

static int fchost_read(void)
{
    if (access(path_sys_fchost, F_OK) != 0) {
        PLUGIN_ONCE_WARNING(&fchost_complaint, "Cannot access '%s': %s",
                            path_sys_fchost, STRERRNO);
        return 0;
    }

    PLUGIN_RELEASE_INFO(&fchost_complaint, "Directory '%s' is accessible again.",
                        path_sys_fchost);

    int status = walk_directory(path_sys_fchost, fchost_read_hosts, NULL, 0);

    plugin_dispatch_metric_family_array(fams, FAM_FCHOST_MAX, 0);

    if (status != 0)
        return -1;

    return 0;
}

static int fchost_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp(child->key, "host") == 0) {
            status = cf_util_exclist(child, &excl_host);
        } else {
            PLUGIN_ERROR("Option '%s' in %s:%d is not allowed.",
                          child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            return -1;
    }

    return 0;
}

static int fchost_init(void)
{
    path_sys_fchost = plugin_syspath("class/fc_host");
    if (path_sys_fchost == NULL) {
        PLUGIN_ERROR("Cannot get sys path.");
        return -1;
    }

    return 0;
}

static int fchost_shutdown(void)
{
    free(path_sys_fchost);
    path_sys_fchost = NULL;
    exclist_reset(&excl_host);
    return 0;
}

void module_register(void)
{
    plugin_register_config("fchost", fchost_config);
    plugin_register_init("fchost", fchost_init);
    plugin_register_read("fchost", fchost_read);
    plugin_register_shutdown("fchost", fchost_shutdown);
}
