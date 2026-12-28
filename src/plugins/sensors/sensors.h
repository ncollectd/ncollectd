/* SPDX-License-Identifier: GPL-2.0-only   */

#pragma once

enum {
    FAM_SENSOR_VOLTAGE_VOLTS,
    FAM_SENSOR_FAN_SPEED_RPM,
    FAM_SENSOR_TEMPERATURE_CELSIUS,
    FAM_SENSOR_POWER_WATTS,
    FAM_SENSOR_POWER_AVERAGE_WATTS,
    FAM_SENSOR_CURRENT_AMPERES,
    FAM_SENSOR_HUMIDITY_RATIO,
    FAM_SENSOR_INTRUSION_ALARM,
    FAM_SENSOR_MAX,
};

extern char *sensors_conffile;
extern bool sensors_use_labels;
extern plugin_filter_t *sensors_filter;
extern metric_family_t sensors_fams[FAM_SENSOR_MAX];
