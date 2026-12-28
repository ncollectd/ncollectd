// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2012-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/exclist.h"

#include <sys/scsi.h>
#include <sys/scsi_buf.h>
#include <odmi.h>
#include <sys/cfgodm.h>

struct hba_device {
    char *adapter;
    char *device;
};

static cdtime_t refresh_interval = TIME_T_TO_CDTIME_T(300);
static cdtime_t last_refresh;
static struct hba_device *hba_list;

static exclist_t excl_hba = {0};

enum {
    FAM_HBA_RX_FRAMES,
    FAM_HBA_TX_FRAMES,
    FAM_HBA_INPUT_REQUESTS,
    FAM_HBA_OUTPUT_REQUESTS,
    FAM_HBA_CONTROL_REQUESTS,
    FAM_HBA_INPUT_BYTES,
    FAM_HBA_OUTPUT_BYTES,
    FAM_HBA_LIPS,
    FAM_HBA_NOS_EVENTS,
    FAM_HBA_ERROR_FRAMES,
    FAM_HBA_DUMPED_FRAMES,
    FAM_HBA_LINK_FAILURES,
    FAM_HBA_LOSS_OF_SYNC,
    FAM_HBA_LOSS_OF_SIGNAL,
    FAM_HBA_INVALID_TX_WORDS,
    FAM_HBA_INVALID_CRCS,
    FAM_HBA_MAX
};

static metric_family_t fams[FAM_HBA_MAX] = {
    [FAM_HBA_RX_FRAMES] = {
        .name = "system_hba_rx_frames",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of frames received.",
    },
    [FAM_HBA_TX_FRAMES] = {
        .name = "system_hba_tx_frames",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of frames transmitted.",
    },
    [FAM_HBA_INPUT_REQUESTS] = {
        .name = "system_hba_input_requests",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of input requests.",
    },
    [FAM_HBA_OUTPUT_REQUESTS] = {
        .name = "system_hba_output_requests",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of output requests.",
    },
    [FAM_HBA_CONTROL_REQUESTS] = {
        .name = "system_hba_control_requests",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of control requests.",
    },
    [FAM_HBA_INPUT_BYTES] = {
        .name = "system_hba_input_bytes",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of input bytes.",
    },
    [FAM_HBA_OUTPUT_BYTES] = {
        .name = "system_hba_output_bytes",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of output bytes.",
    },
    [FAM_HBA_LIPS] = {
        .name = "system_hba_lips",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of LIP events on FC-AL.",
    },
    [FAM_HBA_NOS_EVENTS] = {
        .name = "system_hba_nos_events",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of NOS events.",
    },
    [FAM_HBA_ERROR_FRAMES] = {
        .name = "system_hba_error_frames",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of frames received with the CRC error.",
    },
    [FAM_HBA_DUMPED_FRAMES] = {
        .name = "system_hba_dumped_frames",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of lost frames.",
    },
    [FAM_HBA_LINK_FAILURES] = {
        .name = "system_hba_link_failures",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of link failures.",
    },
    [FAM_HBA_LOSS_OF_SYNC] = {
        .name = "system_hba_loss_of_sync",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of loss of sync events.",
    },
    [FAM_HBA_LOSS_OF_SIGNAL] = {
        .name = "system_hba_loss_of_signal",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of loss of signal events.",
    },
    [FAM_HBA_INVALID_TX_WORDS] = {
        .name = "system_hba_invalid_tx_words",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of invalid transmission words received.",
    },
    [FAM_HBA_INVALID_CRCS] = {
        .name = "system_hba_invalid_crcs",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total number of CRC errors in received frames.",
    },
};

static void hba_list_free(void)
{
    if (hba_list == NULL)
        return;

    for (size_t i = 0; (hba_list[i].adapter != NULL) || (hba_list[i].device != NULL); i++) {
        free(hba_list[i].adapter);
        free(hba_list[i].device);
    }
    free(hba_list);

    hba_list = NULL;
}

static void hba_odm_list(char *criteria)
{
    hba_list_free();

    int status = odm_initialize();
    if (status < 0) {
        char *errmsg = NULL;
        status = odm_err_msg(odmerrno, &errmsg);
        if (status < 0) {
            PLUGIN_ERROR("Could not initialize the ODM database: %d", odmerrno);
        } else {
            PLUGIN_ERROR("Could not initialize the ODM database: %s", errmsg);
        }

        return;
    }

    struct Class *cudv_class = odm_open_class_rdonly(CuDv_CLASS);
    if ((cudv_class == NULL) || (cudv_class == (struct Class *)-1)) {
        PLUGIN_ERROR("odm_open_class(CuDv_CLASS) failed");
        odm_terminate();
        return;
    }

    size_t hba_list_size = 0;

    int first_next = ODM_FIRST;
    do {
       struct CuDv cudv;
       /* odm_get_obj returns NULL if no more objects match and -1 on error. */
       void *ret = odm_get_obj(cudv_class, criteria, &cudv, first_next);
       if (ret == NULL)
           break;
       if (ret == (void *)-1) {
            char *errmsg = NULL;
            status = odm_err_msg(odmerrno, &errmsg);
            if (status < 0) {
                PLUGIN_ERROR("Could not get object: %d", odmerrno);
            } else {
                PLUGIN_ERROR("Could not get object: %s", errmsg);
            }

           break;
       }

       struct hba_device *tmp = realloc(hba_list, (hba_list_size + 2) * sizeof(struct hba_device));
       if (tmp == NULL) {
           hba_list_free();
           PLUGIN_ERROR("realloc failed.");
           break;
       }

       hba_list = tmp;
       hba_list[hba_list_size + 1].adapter = NULL;
       hba_list[hba_list_size + 1].device = NULL;

       hba_list[hba_list_size].adapter = sstrdup(cudv.parent);
       hba_list[hba_list_size].device = sstrdup(cudv.name);
       if ((hba_list[hba_list_size].adapter == NULL) || (hba_list[hba_list_size].device == NULL)) {
           PLUGIN_ERROR("strdup failed");
           hba_list_free();
           break;
       }

       hba_list_size++;

       first_next = ODM_NEXT;
    } while (true);

    odm_close_class(cudv_class);

    if (odm_terminate() < 0) {
        char *errmsg = NULL;

        if (odm_err_msg(odmerrno, &errmsg) < 0) {
            PLUGIN_WARNING("Could not terminate using the ODM database: %d", odmerrno);
        } else {
            PLUGIN_WARNING("Could not terminate using the ODM database: %s", errmsg);
        }
    }

    return;
}

static int hba_get_stats (char *adapter, char *device)
{
    struct scsi_chba scsi_chba;

    int fd = open(device, O_RDONLY);
    if (fd < 0) {
        PLUGIN_ERROR("open %s failed: %s", device, STRERRNO);
        return -1;
    }

    memset(&scsi_chba, 0, sizeof(struct scsi_chba));
    scsi_chba.version = SCSI_VERSION_1;
    scsi_chba.flags = 0;
    scsi_chba.cmd = FC_SCSI_ADAP_STAT;

    int status = ioctl(fd, SCIOLCHBA, &scsi_chba);
    if (status < 0) {
        PLUGIN_ERROR("hba_get_stats ioctl %s failed: %s", device, STRERRNO);
        close(fd);
        return -1;
    }

    metric_family_append(&fams[FAM_HBA_RX_FRAMES],
                         VALUE_COUNTER(scsi_chba.un.adap_stat.RxFrames), NULL,
                         &LABEL_PAIR_CONST("adapter", adapter), NULL);
    metric_family_append(&fams[FAM_HBA_TX_FRAMES],
                         VALUE_COUNTER(scsi_chba.un.adap_stat.TxFrames), NULL,
                         &LABEL_PAIR_CONST("adapter", adapter), NULL);
    metric_family_append(&fams[FAM_HBA_LIPS],
                         VALUE_COUNTER(scsi_chba.un.adap_stat.LIPCount), NULL,
                         &LABEL_PAIR_CONST("adapter", adapter), NULL);
    metric_family_append(&fams[FAM_HBA_NOS_EVENTS],
                         VALUE_COUNTER(scsi_chba.un.adap_stat.NOSCount), NULL,
                         &LABEL_PAIR_CONST("adapter", adapter), NULL);
    metric_family_append(&fams[FAM_HBA_ERROR_FRAMES],
                         VALUE_COUNTER(scsi_chba.un.adap_stat.ErrorFrames), NULL,
                         &LABEL_PAIR_CONST("adapter", adapter), NULL);
    metric_family_append(&fams[FAM_HBA_DUMPED_FRAMES],
                         VALUE_COUNTER(scsi_chba.un.adap_stat.DumpedFrames), NULL,
                         &LABEL_PAIR_CONST("adapter", adapter), NULL);
    metric_family_append(&fams[FAM_HBA_LINK_FAILURES],
                         VALUE_COUNTER(scsi_chba.un.adap_stat.LinkFailureCount), NULL,
                         &LABEL_PAIR_CONST("adapter", adapter), NULL);
    metric_family_append(&fams[FAM_HBA_LOSS_OF_SYNC],
                         VALUE_COUNTER(scsi_chba.un.adap_stat.LossOfSyncCount), NULL,
                         &LABEL_PAIR_CONST("adapter", adapter), NULL);
    metric_family_append(&fams[FAM_HBA_LOSS_OF_SIGNAL],
                         VALUE_COUNTER(scsi_chba.un.adap_stat.LossOfSignalCount), NULL,
                         &LABEL_PAIR_CONST("adapter", adapter), NULL);
    metric_family_append(&fams[FAM_HBA_INVALID_TX_WORDS],
                         VALUE_COUNTER(scsi_chba.un.adap_stat.InvalidTxWordCount), NULL,
                         &LABEL_PAIR_CONST("adapter", adapter), NULL);
    metric_family_append(&fams[FAM_HBA_INVALID_CRCS],
                         VALUE_COUNTER(scsi_chba.un.adap_stat.InvalidCRCCount), NULL,
                         &LABEL_PAIR_CONST("adapter", adapter), NULL);

    memset(&scsi_chba, 0, sizeof(struct scsi_chba));
    scsi_chba.version = SCSI_VERSION_1;
    scsi_chba.flags = 0;
    scsi_chba.cmd = FC_TRAFFIC_STAT;
    scsi_chba.un.traffic_info.trans_type = FC_SCSI_FCP_TYPE;

    status = ioctl(fd, SCIOLCHBA, &scsi_chba);
    if (status < 0) {
        PLUGIN_ERROR("hba_get_stats ioctl %s failed: %s", device, STRERRNO);
        close(fd);
        return -1;
    }

    metric_family_append(&fams[FAM_HBA_INPUT_REQUESTS],
                         VALUE_COUNTER(scsi_chba.un.traffic_info.traffic_stat.inp_reqs), NULL,
                         &LABEL_PAIR_CONST("adapter", adapter), NULL);
    metric_family_append(&fams[FAM_HBA_OUTPUT_REQUESTS],
                         VALUE_COUNTER(scsi_chba.un.traffic_info.traffic_stat.out_reqs), NULL,
                         &LABEL_PAIR_CONST("adapter", adapter), NULL);
    metric_family_append(&fams[FAM_HBA_CONTROL_REQUESTS],
                         VALUE_COUNTER(scsi_chba.un.traffic_info.traffic_stat.ctrl_reqs), NULL,
                         &LABEL_PAIR_CONST("adapter", adapter), NULL);
    metric_family_append(&fams[FAM_HBA_INPUT_BYTES],
                         VALUE_COUNTER(scsi_chba.un.traffic_info.traffic_stat.inp_bytes), NULL,
                         &LABEL_PAIR_CONST("adapter", adapter), NULL);
    metric_family_append(&fams[FAM_HBA_OUTPUT_BYTES],
                         VALUE_COUNTER(scsi_chba.un.traffic_info.traffic_stat.out_bytes), NULL,
                         &LABEL_PAIR_CONST("adapter", adapter), NULL);

    close(fd);

    return 0;
}

static int hba_read (void)
{
    cdtime_t now = cdtime();
    if ((hba_list == NULL) ||
        ((refresh_interval != 0) && ((now - last_refresh) >= refresh_interval))) {
        /* Only the fscsi devices (FCP protocol) support SCIOLCHBA, the other
         * children of the fcs adapters (fcnet, sfwcomm) do not. */
        hba_odm_list("name LIKE fscsi* AND status=1");
        last_refresh = now;
    }

    if (hba_list == NULL)
        return 0;

    for (int i=0; hba_list[i].adapter!=NULL; i++) {
        if (!exclist_match(&excl_hba, hba_list[i].adapter))
            continue;

        char device[256];
        ssnprintf(device, sizeof(device),"/dev/%s", hba_list[i].device);

        hba_get_stats (hba_list[i].adapter, device);
    }

    plugin_dispatch_metric_family_array(fams, FAM_HBA_MAX, 0);

    return 0;
}

static int hba_config (config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp ("refresh-interval", child->key) == 0) {
            status = cf_util_get_cdtime(child, &refresh_interval);
        } else if (strcasecmp ("hba", child->key) == 0) {
            status = cf_util_exclist(child, &excl_hba);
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

static int hba_shutdown (void)
{
    exclist_reset(&excl_hba);
    hba_list_free();
    return 0;
}

void module_register (void)
{
    plugin_register_config ("hba", hba_config);
    plugin_register_shutdown ("hba", hba_shutdown);
    plugin_register_read ("hba", hba_read);
}
