// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (C) 2014 Vincent Bernat
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Vincent Bernat <vbe at exoscale.ch>
// SPDX-FileContributor: Maciej Fijalkowski <maciej.fijalkowski at intel.com>
// SPDX-FileContributor: Bartlomiej Kotlowski <bartlomiej.kotlowski at intel.com>
// SPDX-FileContributor: Slawomir Strehlau <slawomir.strehlau at intel.com>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/exclist.h"

#include <atasmart.h>
#include <libudev.h>
#include <sys/ioctl.h>

#include "intel-nvme.h"
#include "nvme.h"

#ifdef HAVE_SYS_CAPABILITY_H
#include <sys/capability.h>
#endif

#include "smart_fams.h"

#define NVME_SMART_CDW10(numdl) (((((numdl) >> 2) - 1) << 16) | 0x00000002)
/* NVMe SMART log: data units are reported in thousands of 512 byte blocks. */
#define NVME_DATA_UNIT_BYTES 512000.0
/* Intel additional SMART log: NAND and host bytes written are reported
 * in units of 65536 sectors (1 count = 32 MiB). */
#define INTEL_BYTES_WRITTEN_UNIT 33554432.0
struct nvme_admin_cmd {
    __u8 opcode;
    __u8 rsvd1[3];
    __u32 nsid;
    __u8 rsvd2[16];
    __u64 addr;
    __u8 rsvd3[4];
    __u32 data_len;
    __u32 cdw10;
    __u32 cdw11;
    __u8 rsvd4[24];
};

#define NVME_IOCTL_ADMIN_CMD _IOWR('N', 0x41, struct nvme_admin_cmd)

typedef struct {
    char const *device;
    metric_family_t *fams;
    label_set_t *labels;
} smart_user_data_t;

static exclist_t excl_disk;
static exclist_t excl_serial;
static bool ignore_sleep_mode;
static int pagesize;
static plugin_filter_t *filter;

static void *smart_alloc(size_t len)
{
    len = ((len + 0x1000 - 1) / 0x1000) * 0x1000;

    void *p = NULL;
    int status = posix_memalign((void *)&p, pagesize, len);
    if (status != 0)
        return NULL;

    memset(p, 0, len);
    return p;
}

static void handle_attribute(__attribute__((unused)) SkDisk *d,
                             const SkSmartAttributeParsedData *a, void *userdata)
{
    smart_user_data_t *ud = userdata;

    if (!a->current_value_valid || !a->worst_value_valid)
        return;

    char id[24];
    ssnprintf(id, sizeof(id), "%u", (unsigned int) a->id);

    metric_family_append(&ud->fams[FAM_SMART_ATTRIBUTE_CURRENT],
                         VALUE_GAUGE(a->current_value), ud->labels,
                         &LABEL_PAIR_CONST("attribute", a->name),
                         &LABEL_PAIR_CONST("attribute_id", id),
                         NULL);
    metric_family_append(&ud->fams[FAM_SMART_ATTRIBUTE_PRETTY],
                         VALUE_GAUGE(a->pretty_value), ud->labels,
                         &LABEL_PAIR_CONST("attribute", a->name),
                         &LABEL_PAIR_CONST("attribute_unit",
                                           sk_smart_attribute_unit_to_string(a->pretty_unit)),
                         &LABEL_PAIR_CONST("attribute_id", id),
                         NULL);
    metric_family_append(&ud->fams[FAM_SMART_ATTRIBUTE_THRESHOLD],
                         VALUE_GAUGE(a->threshold_valid ? a->threshold : 0),
                         ud->labels,
                         &LABEL_PAIR_CONST("attribute", a->name),
                         &LABEL_PAIR_CONST("attribute_id", id),
                         NULL);
    metric_family_append(&ud->fams[FAM_SMART_ATTRIBUTE_WORST],
                         VALUE_GAUGE(a->worst_value), ud->labels,
                         &LABEL_PAIR_CONST("attribute", a->name),
                         &LABEL_PAIR_CONST("attribute_id", id),
                         NULL);

    if (a->threshold_valid && a->current_value <= a->threshold) {
        notification_t n = {
            .severity = NOTIF_WARNING,
            .time = cdtime(),
            .name = "smart_attribute",
        };

        notification_label_set(&n, "device", ud->device);
        notification_label_set(&n, "attribute", a->name);

        char message[1024];
        ssnprintf(message, sizeof(message), "attribute %s is at or below the threshold (%d <= %d)",
                                            a->name, a->current_value, a->threshold);
        notification_annotation_set(&n, "summary", message);

        ssnprintf(message, sizeof(message), "%d", a->current_value);
        notification_annotation_set(&n, "current_value", message);

        ssnprintf(message, sizeof(message), "%d", a->threshold);
        notification_annotation_set(&n, "threshold", message);

        plugin_dispatch_notification(&n);

        label_set_reset(&n.label);
        label_set_reset(&n.annotation);
    }
}

static inline uint16_t le16_to_cpu(__le16 x)
{
    return le16toh((__force __u16)x);
}

/* Convert an unsigned little endian integer of len bytes to double. */
static inline double le_bytes_to_double(const __u8 *data, size_t len)
{
    double value = 0;
    for (size_t i = len; i > 0; i--)
        value = value * 256.0 + data[i - 1];
    return value;
}

static inline double uint128_to_double(const __u8 *data)
{
    return le_bytes_to_double(data, 16);
}

static inline double uint48_to_double(const __u8 *data)
{
    return le_bytes_to_double(data, 6);
}

/* Returns 0 on success, -1 if the ioctl failed (already logged) or the
 * NVMe status code (> 0) if the controller rejected the command. */
static int smart_nvme_admin_cmd(int fd, const char *dev, struct nvme_admin_cmd *cmd)
{
    int status = ioctl(fd, NVME_IOCTL_ADMIN_CMD, cmd);
    if (unlikely(status < 0)) {
        PLUGIN_ERROR("ioctl(NVME_IOCTL_ADMIN_CMD) on '%s' failed: %s.", dev, STRERRNO);
        return -1;
    }

    return status;
}

static int smart_nvme_vendor_id(int fd, const char *dev)
{
    __u8 *id = smart_alloc(NVME_IDENTIFY_DATA_SIZE);
    if (id == NULL) {
        PLUGIN_ERROR("Failed to alloc NVMe identify buffer.");
        return -1;
    }

    /* The controller always transfers the whole Identify Controller data
     * structure, so the buffer and data_len must cover all of it. */
    int status = smart_nvme_admin_cmd(fd, dev,
                     &(struct nvme_admin_cmd){.opcode = NVME_ADMIN_IDENTIFY,
                                              .nsid = 0,
                                              .addr = (unsigned long)id,
                                              .data_len = NVME_IDENTIFY_DATA_SIZE,
                                              .cdw10 = NVME_IDENTIFY_CNS_CTRL,
                                              .cdw11 = 0});
    if (status != 0) {
        if (status > 0)
            PLUGIN_ERROR("NVMe identify controller on '%s' failed with status 0x%x.",
                         dev, (unsigned int)status);
        free(id);
        return -1;
    }

    /* PCI Vendor ID (VID): bytes 01:00, little endian. */
    int vendor_id = ((int)id[1] << 8) | id[0];
    free(id);

    return vendor_id;
}

static int smart_read_nvme_disk(int fd, const char *dev,
                                metric_family_t *fams, label_set_t *labels)
{
    union nvme_smart_log *smart_log = smart_alloc(sizeof(*smart_log));
    if (smart_log == NULL) {
        PLUGIN_ERROR("Failed to alloc union nvme_smart_log.");
        return -1;
    }

    /**
     * Prepare Get Log Page command
     * Fill following fields (see NVMe 2.1 spec, section 5.1.12)
     * - Number of DWORDS (bits 31:16) - 0's based value.
     *   This means that the value will be 0x7F for a 512 byte structure (0x80 DWORD)
     * - Log Page Identifier (bits 7:0) - for SMART the id is 0x02
     */

    int status = smart_nvme_admin_cmd(fd, dev,
                     &(struct nvme_admin_cmd){.opcode = NVME_ADMIN_GET_LOG_PAGE,
                                              .nsid = NVME_NSID_ALL,
                                              .addr = (unsigned long)smart_log,
                                              .data_len = sizeof(*smart_log),
                                              .cdw10 = NVME_SMART_CDW10(sizeof(*smart_log))});
    if (status != 0) {
        if (status > 0)
            PLUGIN_ERROR("NVMe get SMART log page on '%s' failed with status 0x%x.",
                         dev, (unsigned int)status);
        free(smart_log);
        return -1;
    }

    value_t value = {0};

    value = VALUE_GAUGE(smart_log->data.critical_warning);
    metric_family_append(&fams[FAM_SMART_NVME_CRITICAL_WARNING], value, labels, NULL);

    /* Temperatures are reported in Kelvin as an integer: the device adds 273 to
     * its reading in Celsius, so subtract 273 (and not 273.15) to get it back,
     * as nvme-cli and smartctl do. A value of 0 means not reported. */
    uint16_t temp = ((uint16_t)smart_log->data.temperature[1] << 8) |
                    smart_log->data.temperature[0];
    if (temp > 0) {
        value = VALUE_GAUGE((double)temp - 273.0);
        metric_family_append(&fams[FAM_SMART_NVME_TEMPERATURE_CELSIUS], value, labels, NULL);
    }

    value = VALUE_GAUGE(smart_log->data.avail_spare);
    metric_family_append(&fams[FAM_SMART_NVME_AVAIL_SPARE], value, labels, NULL);

    value = VALUE_GAUGE(smart_log->data.spare_thresh);
    metric_family_append(&fams[FAM_SMART_NVME_AVAIL_SPARE_THRESH], value, labels, NULL);

    value = VALUE_GAUGE(smart_log->data.percent_used);
    metric_family_append(&fams[FAM_SMART_NVME_PERCENT_USED], value, labels, NULL);

    value = VALUE_GAUGE(smart_log->data.endu_grp_crit_warn_sumry);
    metric_family_append(&fams[FAM_SMART_NVME_ENDU_GRP_CRIT_WARN_SUMRY], value, labels, NULL);

    value = VALUE_COUNTER_FLOAT64(uint128_to_double(smart_log->data.data_units_read) *
                                  NVME_DATA_UNIT_BYTES);
    metric_family_append(&fams[FAM_SMART_NVME_DATA_READ_BYTES], value, labels, NULL);

    value = VALUE_COUNTER_FLOAT64(uint128_to_double(smart_log->data.data_units_written) *
                                  NVME_DATA_UNIT_BYTES);
    metric_family_append(&fams[FAM_SMART_NVME_DATA_WRITTEN_BYTES], value, labels, NULL);

    value = VALUE_COUNTER_FLOAT64(uint128_to_double(smart_log->data.host_commands_read));
    metric_family_append(&fams[FAM_SMART_NVME_HOST_COMMANDS_READ], value, labels, NULL);

    value = VALUE_COUNTER_FLOAT64(uint128_to_double(smart_log->data.host_commands_written));
    metric_family_append(&fams[FAM_SMART_NVME_HOST_COMMANDS_WRITTEN], value, labels, NULL);

    /* Controller busy time is reported in minutes. */
    value = VALUE_COUNTER_FLOAT64(uint128_to_double(smart_log->data.ctrl_busy_time) * 60.0);
    metric_family_append(&fams[FAM_SMART_NVME_CTRL_BUSY_TIME_SECONDS], value, labels, NULL);

    value = VALUE_COUNTER_FLOAT64(uint128_to_double(smart_log->data.power_cycles));
    metric_family_append(&fams[FAM_SMART_NVME_POWER_CYCLES], value, labels, NULL);

    /* Power on time is reported in hours. */
    value = VALUE_COUNTER_FLOAT64(uint128_to_double(smart_log->data.power_on_hours) * 3600.0);
    metric_family_append(&fams[FAM_SMART_NVME_POWER_ON_SECONDS], value, labels, NULL);

    value = VALUE_COUNTER_FLOAT64(uint128_to_double(smart_log->data.unsafe_shutdowns));
    metric_family_append(&fams[FAM_SMART_NVME_UNSAFE_SHUTDOWNS], value, labels, NULL);

    value = VALUE_COUNTER_FLOAT64(uint128_to_double(smart_log->data.media_errors));
    metric_family_append(&fams[FAM_SMART_NVME_MEDIA_ERRORS], value, labels, NULL);

    value = VALUE_COUNTER_FLOAT64(uint128_to_double(smart_log->data.num_err_log_entries));
    metric_family_append(&fams[FAM_SMART_NVME_NUM_ERR_LOG_ENTRIES], value, labels, NULL);

    /* Warning and critical composite temperature times are reported in minutes. */
    value = VALUE_COUNTER((uint64_t)le32toh(smart_log->data.warning_temp_time) * 60);
    metric_family_append(&fams[FAM_SMART_NVME_WARNING_TEMP_TIME_SECONDS], value, labels, NULL);

    value = VALUE_COUNTER((uint64_t)le32toh(smart_log->data.critical_comp_time) * 60);
    metric_family_append(&fams[FAM_SMART_NVME_CRITICAL_COMP_TIME_SECONDS], value, labels, NULL);

    const char *temp_sensor[] = { "1", "2", "3", "4", "5", "6", "7", "8" };
    for (size_t i = 0; i < 8; i++) {
        /* A value of 0 means that the sensor is not implemented. */
        uint16_t sensor_temp = le16toh(smart_log->data.temp_sensor[i]);
        if (sensor_temp > 0) {
            value = VALUE_GAUGE((double)sensor_temp - 273.0);
            metric_family_append(&fams[FAM_SMART_NVME_TEMP_SENSOR_CELSIUS], value, labels,
                                 &LABEL_PAIR_CONST("sensor", temp_sensor[i]),
                                 NULL);
        }
    }

    value = VALUE_COUNTER(le32toh(smart_log->data.thm_temp1_trans_count));
    metric_family_append(&fams[FAM_SMART_NVME_THERMAL_MGMT_TEMP1_TRANSITION_COUNT],
                         value, labels, NULL);

    /* Thermal management total times are already reported in seconds. */
    value = VALUE_COUNTER(le32toh(smart_log->data.thm_temp1_total_time));
    metric_family_append(&fams[FAM_SMART_NVME_THERMAL_MGMT_TEMP1_TOTAL_TIME_SECONDS],
                         value, labels, NULL);

    value = VALUE_COUNTER(le32toh(smart_log->data.thm_temp2_trans_count));
    metric_family_append(&fams[FAM_SMART_NVME_THERMAL_MGMT_TEMP2_TRANSITION_COUNT],
                         value, labels, NULL);

    value = VALUE_COUNTER(le32toh(smart_log->data.thm_temp2_total_time));
    metric_family_append(&fams[FAM_SMART_NVME_THERMAL_MGMT_TEMP2_TOTAL_TIME_SECONDS],
                         value, labels, NULL);

    free(smart_log);
    return 0;
}

static int smart_read_nvme_intel_disk(int fd, const char *dev,
                                      metric_family_t *fams, label_set_t *labels)
{
    struct nvme_additional_smart_log *intel_smart_log = smart_alloc(sizeof(*intel_smart_log));
    if (intel_smart_log == NULL) {
        PLUGIN_ERROR("Failed to alloc struct nvme_additional_smart_log.");
        return -1;
    }

    /**
     * Prepare Get Log Page command
     * - Additional SMART Attributes (Log Identfiter CAh)
     */
    int status = smart_nvme_admin_cmd(fd, dev,
                     &(struct nvme_admin_cmd){.opcode = NVME_ADMIN_GET_LOG_PAGE,
                                              .nsid = NVME_NSID_ALL,
                                              .addr = (unsigned long)intel_smart_log,
                                              .data_len = sizeof(*intel_smart_log),
                                              .cdw10 = NVME_SMART_INTEL_CDW10});
    if (status != 0) {
        free(intel_smart_log);
        if (status > 0) {
            /* Not all the devices with the Intel vendor id implement this
             * vendor specific log page: there is nothing to collect. */
            PLUGIN_DEBUG("NVMe get log page 0xca on '%s' failed with status 0x%x.",
                         dev, (unsigned int)status);
            return 0;
        }
        return -1;
    }

    value_t value = {0};

    value = VALUE_GAUGE(intel_smart_log->program_fail_cnt.norm);
    metric_family_append(&fams[FAM_SMART_NVME_PROGRAM_FAIL_COUNT_NORM], value, labels, NULL);

    value = VALUE_COUNTER_FLOAT64(uint48_to_double(intel_smart_log->program_fail_cnt.raw));
    metric_family_append(&fams[FAM_SMART_NVME_PROGRAM_FAIL_COUNT_RAW], value, labels, NULL);

    value = VALUE_GAUGE(intel_smart_log->erase_fail_cnt.norm);
    metric_family_append(&fams[FAM_SMART_NVME_ERASE_FAIL_COUNT_NORM], value, labels, NULL);

    value = VALUE_COUNTER_FLOAT64(uint48_to_double(intel_smart_log->erase_fail_cnt.raw));
    metric_family_append(&fams[FAM_SMART_NVME_ERASE_FAIL_COUNT_RAW], value, labels, NULL);

    value = VALUE_GAUGE(intel_smart_log->wear_leveling_cnt.norm);
    metric_family_append(&fams[FAM_SMART_NVME_WEAR_LEVELING_NORM], value, labels, NULL);

    value = VALUE_GAUGE(le16_to_cpu(intel_smart_log->wear_leveling_cnt.wear_level.min));
    metric_family_append(&fams[FAM_SMART_NVME_WEAR_LEVELING_MIN], value, labels, NULL);

    value = VALUE_GAUGE(le16_to_cpu(intel_smart_log->wear_leveling_cnt.wear_level.max));
    metric_family_append(&fams[FAM_SMART_NVME_WEAR_LEVELING_MAX], value, labels, NULL);

    value = VALUE_GAUGE(le16_to_cpu(intel_smart_log->wear_leveling_cnt.wear_level.avg));
    metric_family_append(&fams[FAM_SMART_NVME_WEAR_LEVELING_AVG], value, labels, NULL);

    value = VALUE_GAUGE(intel_smart_log->e2e_err_cnt.norm);
    metric_family_append(&fams[FAM_SMART_NVME_END_TO_END_ERROR_DETECTION_COUNT_NORM],
                         value, labels, NULL);

    value = VALUE_COUNTER_FLOAT64(uint48_to_double(intel_smart_log->e2e_err_cnt.raw));
    metric_family_append(&fams[FAM_SMART_NVME_END_TO_END_ERROR_DETECTION_COUNT_RAW],
                         value, labels, NULL);

    value = VALUE_GAUGE(intel_smart_log->crc_err_cnt.norm);
    metric_family_append(&fams[FAM_SMART_NVME_CRC_ERROR_COUNT_NORM], value, labels, NULL);

    value = VALUE_COUNTER_FLOAT64(uint48_to_double(intel_smart_log->crc_err_cnt.raw));
    metric_family_append(&fams[FAM_SMART_NVME_CRC_ERROR_COUNT_RAW], value, labels, NULL);

    /* The timed workload values are reset with the workload timer: they are gauges. */
    value = VALUE_GAUGE(intel_smart_log->timed_workload_media_wear.norm);
    metric_family_append(&fams[FAM_SMART_NVME_TIMED_WORKLOAD_MEDIA_WEAR_NORM], value, labels, NULL);

    /* The raw value is the percentage of the maximum rated cycles multiplied by 1024. */
    value = VALUE_GAUGE(uint48_to_double(intel_smart_log->timed_workload_media_wear.raw) /
                        1024.0);
    metric_family_append(&fams[FAM_SMART_NVME_TIMED_WORKLOAD_MEDIA_WEAR_PERCENT],
                         value, labels, NULL);

    value = VALUE_GAUGE(intel_smart_log->timed_workload_host_reads.norm);
    metric_family_append(&fams[FAM_SMART_NVME_TIMED_WORKLOAD_HOST_READS_NORM], value, labels, NULL);

    /* The raw value is already an integer percentage from 0 to 100. */
    value = VALUE_GAUGE(uint48_to_double(intel_smart_log->timed_workload_host_reads.raw));
    metric_family_append(&fams[FAM_SMART_NVME_TIMED_WORKLOAD_HOST_READS_PERCENT],
                         value, labels, NULL);

    value = VALUE_GAUGE(intel_smart_log->timed_workload_timer.norm);
    metric_family_append(&fams[FAM_SMART_NVME_TIMED_WORKLOAD_TIMER_NORM], value, labels, NULL);

    /* The raw value is the number of minutes since the workload timer was started. */
    value = VALUE_GAUGE(uint48_to_double(intel_smart_log->timed_workload_timer.raw) * 60.0);
    metric_family_append(&fams[FAM_SMART_NVME_TIMED_WORKLOAD_TIMER_SECONDS], value, labels, NULL);

    value = VALUE_GAUGE(intel_smart_log->thermal_throttle_status.norm);
    metric_family_append(&fams[FAM_SMART_NVME_THERMAL_THROTTLE_STATUS_NORM], value, labels, NULL);

    value = VALUE_GAUGE(intel_smart_log->thermal_throttle_status.thermal_throttle.pct);
    metric_family_append(&fams[FAM_SMART_NVME_THERMAL_THROTTLE_STATUS_PCT], value, labels, NULL);

    value = VALUE_COUNTER(le32toh(intel_smart_log->thermal_throttle_status.thermal_throttle.count));
    metric_family_append(&fams[FAM_SMART_NVME_THERMAL_THROTTLE_STATUS_COUNT], value, labels, NULL);

    value = VALUE_GAUGE(intel_smart_log->retry_buffer_overflow_cnt.norm);
    metric_family_append(&fams[FAM_SMART_NVME_RETRY_BUFFER_OVERFLOW_COUNT_NORM],
                         value, labels, NULL);

    value = VALUE_COUNTER_FLOAT64(uint48_to_double(intel_smart_log->retry_buffer_overflow_cnt.raw));
    metric_family_append(&fams[FAM_SMART_NVME_RETRY_BUFFER_OVERFLOW_COUNT_RAW],
                         value, labels, NULL);

    value = VALUE_GAUGE(intel_smart_log->pll_lock_loss_cnt.norm);
    metric_family_append(&fams[FAM_SMART_NVME_PLL_LOCK_LOSS_COUNT_NORM], value, labels, NULL);

    value = VALUE_COUNTER_FLOAT64(uint48_to_double(intel_smart_log->pll_lock_loss_cnt.raw));
    metric_family_append(&fams[FAM_SMART_NVME_PLL_LOCK_LOSS_COUNT_RAW], value, labels, NULL);

    value = VALUE_GAUGE(intel_smart_log->nand_bytes_written.norm);
    metric_family_append(&fams[FAM_SMART_NVME_NAND_BYTES_WRITTEN_NORM], value, labels, NULL);

    value = VALUE_COUNTER_FLOAT64(uint48_to_double(intel_smart_log->nand_bytes_written.raw) *
                                  INTEL_BYTES_WRITTEN_UNIT);
    metric_family_append(&fams[FAM_SMART_NVME_NAND_WRITTEN_BYTES], value, labels, NULL);

    value = VALUE_GAUGE(intel_smart_log->host_bytes_written.norm);
    metric_family_append(&fams[FAM_SMART_NVME_HOST_BYTES_WRITTEN_NORM], value, labels, NULL);

    value = VALUE_COUNTER_FLOAT64(uint48_to_double(intel_smart_log->host_bytes_written.raw) *
                                  INTEL_BYTES_WRITTEN_UNIT);
    metric_family_append(&fams[FAM_SMART_NVME_HOST_WRITTEN_BYTES], value, labels, NULL);

    free(intel_smart_log);

    return 0;
}

static void smart_read_nvme(const char *dev, metric_family_t *fams, label_set_t *labels)
{
    int fd = open(dev, O_RDONLY);
    if (unlikely(fd < 0)) {
        PLUGIN_ERROR("open(%s) failed: %s.", dev, STRERRNO);
        return;
    }

    if (smart_read_nvme_disk(fd, dev, fams, labels) == 0) {
        /* Vendor specific attributes */
        if (smart_nvme_vendor_id(fd, dev) == INTEL_VENDOR_ID)
            smart_read_nvme_intel_disk(fd, dev, fams, labels);
    }

    close(fd);
}

static void smart_read_sata_disk(SkDisk *d, char const *name,
                                 metric_family_t *fams, label_set_t *labels)
{
    SkBool available = FALSE;
    if (sk_disk_identify_is_available(d, &available) < 0 || !available) {
        PLUGIN_DEBUG("Disk '%s' cannot be identified.", name);
        return;
    }
    if (sk_disk_smart_is_available(d, &available) < 0 || !available) {
        PLUGIN_DEBUG("Disk '%s' has no SMART support.", name);
        return;
    }
    if (!ignore_sleep_mode) {
        SkBool awake = FALSE;
        if (sk_disk_check_sleep_mode(d, &awake) < 0 || !awake) {
            PLUGIN_DEBUG("Disk '%s' is sleeping.", name);
            return;
        }
    }
    if (sk_disk_smart_read_data(d) < 0) {
        PLUGIN_ERROR("Unable to get SMART data for disk '%s'.", name);
        return;
    }

    if (sk_disk_smart_parse(d, &(SkSmartParsedData const *){NULL}) < 0) {
        PLUGIN_ERROR("Unable to parse SMART data for disk '%s'.", name);
        return;
    }

    /* Get some specific values */
    uint64_t value;
    if (sk_disk_smart_get_power_on(d, &value) >= 0) {
        metric_family_append(&fams[FAM_SMART_POWER_ON_SECONDS],
                             VALUE_COUNTER_FLOAT64(((double)value) / 1000.0), labels, NULL);
    } else {
        PLUGIN_DEBUG("Unable to get milliseconds since power on for '%s'.", name);
    }

    if (sk_disk_smart_get_power_cycle(d, &value) >= 0) {
        metric_family_append(&fams[FAM_SMART_POWER_CYCLES], VALUE_COUNTER(value), labels, NULL);
    } else {
        PLUGIN_DEBUG("Unable to get number of power cycles for '%s'.", name);
    }

    if (sk_disk_smart_get_bad(d, &value) >= 0) {
        metric_family_append(&fams[FAM_SMART_BAD_SECTORS],
                             VALUE_GAUGE((double)value), labels, NULL);
    } else {
        PLUGIN_DEBUG("Unable to get number of bad sectors for '%s'.", name);
    }

    if (sk_disk_smart_get_temperature(d, &value) >= 0) {
        metric_family_append(&fams[FAM_SMART_TEMPERATURE_CELSIUS],
                             VALUE_GAUGE(((double)value) / 1000. - 273.15),
                             labels, NULL);
    } else {
        PLUGIN_DEBUG("Unable to get temperature for '%s'.", name);
    }

    /* Grab all attributes */
    smart_user_data_t ud = {
        .fams = fams,
        .labels = labels,
        .device = name,
    };
    if (sk_disk_smart_parse_attributes(d, handle_attribute, (void *)&ud) < 0)
        PLUGIN_ERROR("Unable to handle SMART attributes for '%s'.", name);
}

static void smart_handle_disk(const char *dev, const char *serial, metric_family_t *fams)
{
    if (dev == NULL)
        return;
    const char *dev_name = strrchr(dev, '/');
    if (dev_name == NULL)
        return;
    dev_name++;

    if (!exclist_match(&excl_disk, dev_name)) {
        PLUGIN_DEBUG("Ignoring '%s'. name = %s", dev, dev_name);
        return;
    }

    /* A disk without serial number is matched as an empty string, so it is
     * ignored if there is an include list for the serial numbers. */
    if (!exclist_match(&excl_serial, serial != NULL ? serial : "")) {
        PLUGIN_DEBUG("Ignoring '%s'. serial= %s", dev, serial != NULL ? serial : "");
        return;
    }

    PLUGIN_DEBUG("Checking SMART status of %s.", dev);

    label_set_t labels = {0};
    label_set_add(&labels, true, "disk", dev_name);
    if (serial != NULL)
        label_set_add(&labels, true, "serial", serial);

    if (strstr(dev, "nvme")) {
        smart_read_nvme(dev, fams, &labels);
    } else {
        SkDisk *d = NULL;
        if (sk_disk_open(dev, &d) < 0) {
            PLUGIN_ERROR("Unable to open '%s'.", dev);
        } else {
            smart_read_sata_disk(d, dev_name, fams, &labels);
            sk_disk_free(d);
        }
    }

    label_set_reset(&labels);
}

// __attribute__((stack_protect))
static int smart_read(void)
{
    /* Use udev to get a list of disks */
    struct udev *handle_udev = udev_new();
    if (handle_udev == NULL) {
        PLUGIN_ERROR("Unable to initialize udev.");
        return -1;
    }

    struct udev_enumerate *enumerate = udev_enumerate_new(handle_udev);
    if (enumerate == NULL) {
        udev_unref(handle_udev);
        PLUGIN_ERROR("udev_enumerate_new failed.");
        return -1;
    }

    udev_enumerate_add_match_subsystem(enumerate, "block");
    udev_enumerate_add_match_property(enumerate, "DEVTYPE", "disk");
    int status = udev_enumerate_scan_devices(enumerate);
    if (status < 0) {
        udev_enumerate_unref(enumerate);
        udev_unref(handle_udev);
        PLUGIN_ERROR("udev_enumerate_scan_devices failed.");
        return -1;
    }

    /* An empty list is not an error: there are no disks to collect. */
    struct udev_list_entry *devices = udev_enumerate_get_list_entry(enumerate);

    struct udev_list_entry *dev_list_entry;
    udev_list_entry_foreach(dev_list_entry, devices) {
        const char *path = udev_list_entry_get_name(dev_list_entry);
        if (path == NULL)
            continue;
        struct udev_device *dev = udev_device_new_from_syspath(handle_udev, path);
        if (dev == NULL)
            continue;
        const char *devpath = udev_device_get_devnode(dev);
        const char *serial = udev_device_get_property_value(dev, "ID_SERIAL_SHORT");

        /* Query status with libatasmart */
        smart_handle_disk(devpath, serial, fams_smart);

        udev_device_unref(dev);
    }

    udev_enumerate_unref(enumerate);
    udev_unref(handle_udev);

    plugin_dispatch_metric_family_array_filtered(fams_smart, FAM_SMART_MAX, filter, 0);
    return 0;
}

static int smart_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;
        if (strcasecmp(child->key, "disk") == 0) {
            status = cf_util_exclist(child, &excl_disk);
        } else if (strcasecmp(child->key, "serial") == 0) {
            status = cf_util_exclist(child, &excl_serial);
        } else if (strcasecmp(child->key, "ignore-sleep-mode") == 0) {
            status = cf_util_get_boolean(child, &ignore_sleep_mode);
        } else if (strcasecmp(child->key, "filter") == 0) {
            status = plugin_filter_configure(child, &filter);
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

static int smart_init(void)
{
    pagesize = getpagesize();

#if defined(HAVE_SYS_CAPABILITY_H) && defined(CAP_SYS_RAWIO)
    if ((plugin_check_capability(CAP_SYS_RAWIO) != 0) ||
        (plugin_check_capability(CAP_SYS_ADMIN) != 0)) {
        if (getuid() == 0)
            PLUGIN_WARNING("Running ncollectd as root, but the CAP_SYS_RAWIO or CAP_SYS_ADMIN "
                           "capability are missing. "
                           "The plugin's read function will probably fail. "
                           "Is your init system dropping capabilities?");
        else
            PLUGIN_WARNING("ncollectd doesn't have the CAP_SYS_RAWIO or CAP_SYS_ADMIN capability. "
                           "If you don't want to run ncollectd as root, try "
                           "running 'setcap cap_sys_rawio=ep' on the ncollectd binary.");
    }
#endif
    return 0;
}

static int smart_shutdown(void)
{
    exclist_reset(&excl_disk);
    exclist_reset(&excl_serial);
    plugin_filter_sfree(&filter);
    return 0;
}

void module_register(void)
{
    plugin_register_config("smart", smart_config);
    plugin_register_init("smart", smart_init);
    plugin_register_read("smart", smart_read);
    plugin_register_shutdown("smart", smart_shutdown);
}
