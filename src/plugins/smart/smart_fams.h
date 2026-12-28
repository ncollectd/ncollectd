/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

enum {
    FAM_SMART_ATTRIBUTE_CURRENT,
    FAM_SMART_ATTRIBUTE_PRETTY,
    FAM_SMART_ATTRIBUTE_THRESHOLD,
    FAM_SMART_ATTRIBUTE_WORST,
    FAM_SMART_BAD_SECTORS,
    FAM_SMART_POWER_CYCLES,
    FAM_SMART_POWER_ON_SECONDS,
    FAM_SMART_TEMPERATURE_CELSIUS,

    FAM_SMART_NVME_CRITICAL_WARNING,
    FAM_SMART_NVME_TEMPERATURE_CELSIUS,
    FAM_SMART_NVME_AVAIL_SPARE,
    FAM_SMART_NVME_AVAIL_SPARE_THRESH,
    FAM_SMART_NVME_PERCENT_USED,
    FAM_SMART_NVME_ENDU_GRP_CRIT_WARN_SUMRY,
    FAM_SMART_NVME_DATA_READ_BYTES,
    FAM_SMART_NVME_DATA_WRITTEN_BYTES,
    FAM_SMART_NVME_HOST_COMMANDS_READ,
    FAM_SMART_NVME_HOST_COMMANDS_WRITTEN,
    FAM_SMART_NVME_CTRL_BUSY_TIME_SECONDS,
    FAM_SMART_NVME_POWER_CYCLES,
    FAM_SMART_NVME_POWER_ON_SECONDS,
    FAM_SMART_NVME_UNSAFE_SHUTDOWNS,
    FAM_SMART_NVME_MEDIA_ERRORS,
    FAM_SMART_NVME_NUM_ERR_LOG_ENTRIES,
    FAM_SMART_NVME_WARNING_TEMP_TIME_SECONDS,
    FAM_SMART_NVME_CRITICAL_COMP_TIME_SECONDS,
    FAM_SMART_NVME_TEMP_SENSOR_CELSIUS,
    FAM_SMART_NVME_THERMAL_MGMT_TEMP1_TRANSITION_COUNT,
    FAM_SMART_NVME_THERMAL_MGMT_TEMP1_TOTAL_TIME_SECONDS,
    FAM_SMART_NVME_THERMAL_MGMT_TEMP2_TRANSITION_COUNT,
    FAM_SMART_NVME_THERMAL_MGMT_TEMP2_TOTAL_TIME_SECONDS,

    FAM_SMART_NVME_PROGRAM_FAIL_COUNT_NORM,
    FAM_SMART_NVME_PROGRAM_FAIL_COUNT_RAW,
    FAM_SMART_NVME_ERASE_FAIL_COUNT_NORM,
    FAM_SMART_NVME_ERASE_FAIL_COUNT_RAW,
    FAM_SMART_NVME_WEAR_LEVELING_NORM,
    FAM_SMART_NVME_WEAR_LEVELING_MIN,
    FAM_SMART_NVME_WEAR_LEVELING_MAX,
    FAM_SMART_NVME_WEAR_LEVELING_AVG,
    FAM_SMART_NVME_END_TO_END_ERROR_DETECTION_COUNT_NORM,
    FAM_SMART_NVME_END_TO_END_ERROR_DETECTION_COUNT_RAW,
    FAM_SMART_NVME_CRC_ERROR_COUNT_NORM,
    FAM_SMART_NVME_CRC_ERROR_COUNT_RAW,
    FAM_SMART_NVME_TIMED_WORKLOAD_MEDIA_WEAR_NORM,
    FAM_SMART_NVME_TIMED_WORKLOAD_MEDIA_WEAR_PERCENT,
    FAM_SMART_NVME_TIMED_WORKLOAD_HOST_READS_NORM,
    FAM_SMART_NVME_TIMED_WORKLOAD_HOST_READS_PERCENT,
    FAM_SMART_NVME_TIMED_WORKLOAD_TIMER_NORM,
    FAM_SMART_NVME_TIMED_WORKLOAD_TIMER_SECONDS,
    FAM_SMART_NVME_THERMAL_THROTTLE_STATUS_NORM,
    FAM_SMART_NVME_THERMAL_THROTTLE_STATUS_PCT,
    FAM_SMART_NVME_THERMAL_THROTTLE_STATUS_COUNT,
    FAM_SMART_NVME_RETRY_BUFFER_OVERFLOW_COUNT_NORM,
    FAM_SMART_NVME_RETRY_BUFFER_OVERFLOW_COUNT_RAW,
    FAM_SMART_NVME_PLL_LOCK_LOSS_COUNT_NORM,
    FAM_SMART_NVME_PLL_LOCK_LOSS_COUNT_RAW,
    FAM_SMART_NVME_NAND_BYTES_WRITTEN_NORM,
    FAM_SMART_NVME_NAND_WRITTEN_BYTES,
    FAM_SMART_NVME_HOST_BYTES_WRITTEN_NORM,
    FAM_SMART_NVME_HOST_WRITTEN_BYTES,

    FAM_SMART_MAX,
};

static metric_family_t fams_smart[FAM_SMART_MAX] = {
    [FAM_SMART_ATTRIBUTE_CURRENT] = {
        .name = "smart_attribute_current",
        .type = METRIC_TYPE_GAUGE,
        .help = "Current normalized value of the SMART attribute.",
    },
    [FAM_SMART_ATTRIBUTE_PRETTY] = {
        .name = "smart_attribute_pretty",
        .type = METRIC_TYPE_GAUGE,
        .help = "Raw value of the SMART attribute converted to the unit shown in the "
                "attribute_unit label.",
    },
    [FAM_SMART_ATTRIBUTE_THRESHOLD] = {
        .name = "smart_attribute_threshold",
        .type = METRIC_TYPE_GAUGE,
        .help = "Threshold of the SMART attribute, 0 if the attribute has no threshold.",
    },
    [FAM_SMART_ATTRIBUTE_WORST] = {
        .name = "smart_attribute_worst",
        .type = METRIC_TYPE_GAUGE,
        .help = "Worst normalized value of the SMART attribute.",
    },
    [FAM_SMART_BAD_SECTORS] = {
        .name = "smart_bad_sectors",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of bad sectors.",
    },
    [FAM_SMART_POWER_CYCLES] = {
        .name = "smart_power_cycles",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of power cycles.",
    },
    [FAM_SMART_POWER_ON_SECONDS] = {
        .name = "smart_power_on_seconds",
        .type = METRIC_TYPE_COUNTER,
        .help = "Time that the disk has been powered on, in seconds.",
    },
    [FAM_SMART_TEMPERATURE_CELSIUS] = {
        .name = "smart_temperature_celsius",
        .type = METRIC_TYPE_GAUGE,
        .help = "Temperature of the disk in degrees Celsius.",
    },
    [FAM_SMART_NVME_CRITICAL_WARNING] = {
        .name = "smart_nvme_critical_warning",
        .type = METRIC_TYPE_GAUGE,
        .help = "Critical warning bit field for the state of the controller.",
    },
    [FAM_SMART_NVME_TEMPERATURE_CELSIUS] = {
        .name = "smart_nvme_temperature_celsius",
        .type = METRIC_TYPE_GAUGE,
        .help = "Composite temperature of the controller in degrees Celsius.",
    },
    [FAM_SMART_NVME_AVAIL_SPARE] = {
        .name = "smart_nvme_avail_spare",
        .type = METRIC_TYPE_GAUGE,
        .help = "Remaining spare capacity available as a normalized percentage (0 to 100).",
    },
    [FAM_SMART_NVME_AVAIL_SPARE_THRESH] = {
        .name = "smart_nvme_avail_spare_thresh",
        .type = METRIC_TYPE_GAUGE,
        .help = "Threshold of the available spare capacity as a normalized percentage (0 to "
                "100).",
    },
    [FAM_SMART_NVME_PERCENT_USED] = {
        .name = "smart_nvme_percent_used",
        .type = METRIC_TYPE_GAUGE,
        .help = "Vendor specific estimate of the percentage of the device life used, it can be "
                "greater than 100.",
    },
    [FAM_SMART_NVME_ENDU_GRP_CRIT_WARN_SUMRY] = {
        .name = "smart_nvme_endu_grp_crit_warn_sumry",
        .type = METRIC_TYPE_GAUGE,
        .help = "Endurance group critical warning summary bit field.",
    },
    [FAM_SMART_NVME_DATA_READ_BYTES] = {
        .name = "smart_nvme_data_read_bytes",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of bytes that the host has read from the controller, with a resolution "
                "of 512000 bytes.",
    },
    [FAM_SMART_NVME_DATA_WRITTEN_BYTES] = {
        .name = "smart_nvme_data_written_bytes",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of bytes that the host has written to the controller, with a resolution "
                "of 512000 bytes.",
    },
    [FAM_SMART_NVME_HOST_COMMANDS_READ] = {
        .name = "smart_nvme_host_commands_read",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of read commands completed by the controller.",
    },
    [FAM_SMART_NVME_HOST_COMMANDS_WRITTEN] = {
        .name = "smart_nvme_host_commands_written",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of write commands completed by the controller.",
    },
    [FAM_SMART_NVME_CTRL_BUSY_TIME_SECONDS] = {
        .name = "smart_nvme_ctrl_busy_time_seconds",
        .type = METRIC_TYPE_COUNTER,
        .help = "Time that the controller has been busy with I/O commands in seconds, with a "
                "resolution of one minute.",
    },
    [FAM_SMART_NVME_POWER_CYCLES] = {
        .name = "smart_nvme_power_cycles",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of power cycles.",
    },
    [FAM_SMART_NVME_POWER_ON_SECONDS] = {
        .name = "smart_nvme_power_on_seconds",
        .type = METRIC_TYPE_COUNTER,
        .help = "Time that the controller has been powered on in seconds, with a resolution of "
                "one hour.",
    },
    [FAM_SMART_NVME_UNSAFE_SHUTDOWNS] = {
        .name = "smart_nvme_unsafe_shutdowns",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of unsafe shutdowns.",
    },
    [FAM_SMART_NVME_MEDIA_ERRORS] = {
        .name = "smart_nvme_media_errors",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of occurrences where the controller detected an unrecovered data "
                "integrity error.",
    },
    [FAM_SMART_NVME_NUM_ERR_LOG_ENTRIES] = {
        .name = "smart_nvme_num_err_log_entries",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of error information log entries over the life of the controller.",
    },
    [FAM_SMART_NVME_WARNING_TEMP_TIME_SECONDS] = {
        .name = "smart_nvme_warning_temp_time_seconds",
        .type = METRIC_TYPE_COUNTER,
        .help = "Time that the composite temperature has been over the warning threshold in "
                "seconds, with a resolution of one minute.",
    },
    [FAM_SMART_NVME_CRITICAL_COMP_TIME_SECONDS] = {
        .name = "smart_nvme_critical_comp_time_seconds",
        .type = METRIC_TYPE_COUNTER,
        .help = "Time that the composite temperature has been over the critical threshold in "
                "seconds, with a resolution of one minute.",
    },
    [FAM_SMART_NVME_TEMP_SENSOR_CELSIUS] = {
        .name = "smart_nvme_temp_sensor_celsius",
        .type = METRIC_TYPE_GAUGE,
        .help = "Temperature reported by the temperature sensor in degrees Celsius.",
    },
    [FAM_SMART_NVME_THERMAL_MGMT_TEMP1_TRANSITION_COUNT] = {
        .name = "smart_nvme_thermal_mgmt_temp1_transition_count",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of times that the controller transitioned to lower power states to "
                "reduce the temperature (thermal management temperature 1).",
    },
    [FAM_SMART_NVME_THERMAL_MGMT_TEMP1_TOTAL_TIME_SECONDS] = {
        .name = "smart_nvme_thermal_mgmt_temp1_total_time_seconds",
        .type = METRIC_TYPE_COUNTER,
        .help = "Time in seconds that the controller has been in lower power states to reduce "
                "the temperature (thermal management temperature 1).",
    },
    [FAM_SMART_NVME_THERMAL_MGMT_TEMP2_TRANSITION_COUNT] = {
        .name = "smart_nvme_thermal_mgmt_temp2_transition_count",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of times that the controller transitioned to lower power states to "
                "reduce the temperature (thermal management temperature 2).",
    },
    [FAM_SMART_NVME_THERMAL_MGMT_TEMP2_TOTAL_TIME_SECONDS] = {
        .name = "smart_nvme_thermal_mgmt_temp2_total_time_seconds",
        .type = METRIC_TYPE_COUNTER,
        .help = "Time in seconds that the controller has been in lower power states to reduce "
                "the temperature (thermal management temperature 2).",
    },
    [FAM_SMART_NVME_PROGRAM_FAIL_COUNT_NORM] = {
        .name = "smart_nvme_program_fail_count_norm",
        .type = METRIC_TYPE_GAUGE,
        .help = "Normalized value of the program fail count: percentage of remaining allowable "
                "program fails.",
    },
    [FAM_SMART_NVME_PROGRAM_FAIL_COUNT_RAW] = {
        .name = "smart_nvme_program_fail_count_raw",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of program fail events.",
    },
    [FAM_SMART_NVME_ERASE_FAIL_COUNT_NORM] = {
        .name = "smart_nvme_erase_fail_count_norm",
        .type = METRIC_TYPE_GAUGE,
        .help = "Normalized value of the erase fail count: percentage of remaining allowable "
                "erase fails.",
    },
    [FAM_SMART_NVME_ERASE_FAIL_COUNT_RAW] = {
        .name = "smart_nvme_erase_fail_count_raw",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of erase fail events.",
    },
    [FAM_SMART_NVME_WEAR_LEVELING_NORM] = {
        .name = "smart_nvme_wear_leveling_norm",
        .type = METRIC_TYPE_GAUGE,
        .help = "Normalized value of the wear leveling: decrements from 100 to 0.",
    },
    [FAM_SMART_NVME_WEAR_LEVELING_MIN] = {
        .name = "smart_nvme_wear_leveling_min",
        .type = METRIC_TYPE_GAUGE,
        .help = "Minimum erase cycles of the blocks.",
    },
    [FAM_SMART_NVME_WEAR_LEVELING_MAX] = {
        .name = "smart_nvme_wear_leveling_max",
        .type = METRIC_TYPE_GAUGE,
        .help = "Maximum erase cycles of the blocks.",
    },
    [FAM_SMART_NVME_WEAR_LEVELING_AVG] = {
        .name = "smart_nvme_wear_leveling_avg",
        .type = METRIC_TYPE_GAUGE,
        .help = "Average erase cycles of the blocks.",
    },
    [FAM_SMART_NVME_END_TO_END_ERROR_DETECTION_COUNT_NORM] = {
        .name = "smart_nvme_end_to_end_error_detection_count_norm",
        .type = METRIC_TYPE_GAUGE,
        .help = "Normalized value of the end-to-end error detection count.",
    },
    [FAM_SMART_NVME_END_TO_END_ERROR_DETECTION_COUNT_RAW] = {
        .name = "smart_nvme_end_to_end_error_detection_count_raw",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of end-to-end detected and corrected errors.",
    },
    [FAM_SMART_NVME_CRC_ERROR_COUNT_NORM] = {
        .name = "smart_nvme_crc_error_count_norm",
        .type = METRIC_TYPE_GAUGE,
        .help = "Normalized value of the CRC error count.",
    },
    [FAM_SMART_NVME_CRC_ERROR_COUNT_RAW] = {
        .name = "smart_nvme_crc_error_count_raw",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of PCIe interface CRC errors.",
    },
    [FAM_SMART_NVME_TIMED_WORKLOAD_MEDIA_WEAR_NORM] = {
        .name = "smart_nvme_timed_workload_media_wear_norm",
        .type = METRIC_TYPE_GAUGE,
        .help = "Normalized value of the timed workload media wear.",
    },
    [FAM_SMART_NVME_TIMED_WORKLOAD_MEDIA_WEAR_PERCENT] = {
        .name = "smart_nvme_timed_workload_media_wear_percent",
        .type = METRIC_TYPE_GAUGE,
        .help = "Wear seen by the device since the reset of the workload timer, as a percentage "
                "of the maximum rated cycles.",
    },
    [FAM_SMART_NVME_TIMED_WORKLOAD_HOST_READS_NORM] = {
        .name = "smart_nvme_timed_workload_host_reads_norm",
        .type = METRIC_TYPE_GAUGE,
        .help = "Normalized value of the timed workload host reads.",
    },
    [FAM_SMART_NVME_TIMED_WORKLOAD_HOST_READS_PERCENT] = {
        .name = "smart_nvme_timed_workload_host_reads_percent",
        .type = METRIC_TYPE_GAUGE,
        .help = "Percentage of I/O operations that are read operations since the reset of the "
                "workload timer.",
    },
    [FAM_SMART_NVME_TIMED_WORKLOAD_TIMER_NORM] = {
        .name = "smart_nvme_timed_workload_timer_norm",
        .type = METRIC_TYPE_GAUGE,
        .help = "Normalized value of the timed workload timer.",
    },
    [FAM_SMART_NVME_TIMED_WORKLOAD_TIMER_SECONDS] = {
        .name = "smart_nvme_timed_workload_timer_seconds",
        .type = METRIC_TYPE_GAUGE,
        .help = "Time elapsed since the start of the workload timer in seconds, with a "
                "resolution of one minute.",
    },
    [FAM_SMART_NVME_THERMAL_THROTTLE_STATUS_NORM] = {
        .name = "smart_nvme_thermal_throttle_status_norm",
        .type = METRIC_TYPE_GAUGE,
        .help = "Normalized value of the thermal throttle status.",
    },
    [FAM_SMART_NVME_THERMAL_THROTTLE_STATUS_PCT] = {
        .name = "smart_nvme_thermal_throttle_status_pct",
        .type = METRIC_TYPE_GAUGE,
        .help = "Thermal throttle status as a percentage.",
    },
    [FAM_SMART_NVME_THERMAL_THROTTLE_STATUS_COUNT] = {
        .name = "smart_nvme_thermal_throttle_status_count",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of times that the thermal throttle has activated.",
    },
    [FAM_SMART_NVME_RETRY_BUFFER_OVERFLOW_COUNT_NORM] = {
        .name = "smart_nvme_retry_buffer_overflow_count_norm",
        .type = METRIC_TYPE_GAUGE,
        .help = "Normalized value of the retry buffer overflow count.",
    },
    [FAM_SMART_NVME_RETRY_BUFFER_OVERFLOW_COUNT_RAW] = {
        .name = "smart_nvme_retry_buffer_overflow_count_raw",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of retry buffer overflows.",
    },
    [FAM_SMART_NVME_PLL_LOCK_LOSS_COUNT_NORM] = {
        .name = "smart_nvme_pll_lock_loss_count_norm",
        .type = METRIC_TYPE_GAUGE,
        .help = "Normalized value of the PLL lock loss count.",
    },
    [FAM_SMART_NVME_PLL_LOCK_LOSS_COUNT_RAW] = {
        .name = "smart_nvme_pll_lock_loss_count_raw",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of PCIe PLL lock losses.",
    },
    [FAM_SMART_NVME_NAND_BYTES_WRITTEN_NORM] = {
        .name = "smart_nvme_nand_bytes_written_norm",
        .type = METRIC_TYPE_GAUGE,
        .help = "Normalized value of the NAND bytes written.",
    },
    [FAM_SMART_NVME_NAND_WRITTEN_BYTES] = {
        .name = "smart_nvme_nand_written_bytes",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of bytes written to the NAND, with a resolution of 32 MiB.",
    },
    [FAM_SMART_NVME_HOST_BYTES_WRITTEN_NORM] = {
        .name = "smart_nvme_host_bytes_written_norm",
        .type = METRIC_TYPE_GAUGE,
        .help = "Normalized value of the host bytes written.",
    },
    [FAM_SMART_NVME_HOST_WRITTEN_BYTES] = {
        .name = "smart_nvme_host_written_bytes",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of bytes written by the host, with a resolution of 32 MiB.",
    },
};
