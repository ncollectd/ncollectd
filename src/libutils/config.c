// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (C) 2005-2011 Florian octo Forster
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Florian octo Forster <octo at collectd.org>
// SPDX-FileContributor: Sebastian tokkee Harl <sh at tokkee.org>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "plugin.h"
#include "log.h"
#include "libutils/config.h"
#include "libutils/common.h"
#include "libutils/size.h"
#include "libmetric/notification.h"

/* Assures the config option is a string, duplicates it and returns the copy in
 * "ret_string". If necessary "*ret_string" is freed first. Returns zero upon
 * success. */
int cf_util_get_string(const config_item_t *ci, char **ret_string)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    char *string = strdup(ci->values[0].value.string);
    if (string == NULL) {
        PLUGIN_ERROR("strdup failed.");
        return -1;
    }

    if (*ret_string != NULL)
        free(*ret_string);
    *ret_string = string;

    return 0;
}

int cf_util_get_string_env(const config_item_t *ci, char **ret_string)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    char *string_env = getenv(ci->values[0].value.string);
    if (string_env == NULL) {
        PLUGIN_ERROR("The environment variable '%s' in '%s' option at %s:%d was not found.",
                     ci->values[0].value.string, ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    char *string = strdup(string_env);
    if (string == NULL) {
        PLUGIN_ERROR("strdup failed.");
        return -1;
    }

    if (*ret_string != NULL)
        free(*ret_string);
    *ret_string = string;

    return 0;
}

int cf_util_get_string_file(const config_item_t *ci, char **ret_string)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }
    int fd = open(ci->values[0].value.string, O_RDONLY);
    if (fd < 0) {
        PLUGIN_ERROR("Cannot open file '%s' from '%s' option in %s:%d: %s",
                     ci->values[0].value.string, ci->key, cf_get_file(ci), cf_get_lineno(ci),
                     STRERRNO);
        return -1;
    }

    struct stat statbuf;
    int status = fstat(fd, &statbuf);
    if (status < 0) {
        PLUGIN_ERROR("Cannot stat file '%s' from '%s' option in %s:%d: %s",
                     ci->values[0].value.string, ci->key, cf_get_file(ci), cf_get_lineno(ci),
                     STRERRNO);
        close(fd);
        return -1;
    }

    char *buf = malloc(statbuf.st_size + 1);
    if (buf == NULL) {
        PLUGIN_ERROR("malloc failed");
        close(fd);
        return -1;
    }

    ssize_t size = read(fd, buf, statbuf.st_size);
    if ((size <= 0) || (size != statbuf.st_size)) {
        PLUGIN_ERROR("Cannot read file '%s' from '%s' option in %s:%d: %s",
                     ci->values[0].value.string, ci->key, cf_get_file(ci), cf_get_lineno(ci),
                     STRERRNO);
        free(buf);
        close(fd);
        return -1;
    }
    close(fd);

    buf[statbuf.st_size] = '\0';

    if (*ret_string != NULL)
        free(*ret_string);
   *ret_string = buf;

    return 0;
}

/* Assures the config option is a string and copies it to the provided buffer.
 * Assures NUL-termination. */
int cf_util_get_string_buffer(const config_item_t *ci, char *buffer, size_t buffer_size)
{
    if ((ci == NULL) || (buffer == NULL) || (buffer_size < 1))
        return EINVAL;

    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    strncpy(buffer, ci->values[0].value.string, buffer_size);
    buffer[buffer_size - 1] = '\0';

    return 0;
}

/* Assures the config option is a number and returns it as an int. */
int cf_util_get_int(const config_item_t *ci, int *ret_value)
{
    if ((ci == NULL) || (ret_value == NULL))
        return EINVAL;

    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_NUMBER)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one numeric argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    double number = ci->values[0].value.number;
    if (!isfinite(number) || (number < (double)INT_MIN) || (number > (double)INT_MAX)) {
        PLUGIN_ERROR("The numeric argument of the '%s' option in %s:%d is out of range.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    *ret_value = (int)number;

    return 0;
}

int cf_util_get_unsigned_int(const config_item_t *ci, unsigned int *ret_value)
{
    if ((ci == NULL) || (ret_value == NULL))
        return EINVAL;

    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_NUMBER)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one numeric argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    double number = ci->values[0].value.number;
    if (!isfinite(number) || (number < 0.0) || (number > (double)UINT_MAX)) {
        PLUGIN_ERROR("The numeric argument of the '%s' option in %s:%d is out of range.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    *ret_value = (unsigned int)number;

    return 0;
}

int cf_util_get_double(const config_item_t *ci, double *ret_value)
{
    if ((ci == NULL) || (ret_value == NULL))
        return EINVAL;

    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_NUMBER)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one numeric argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    *ret_value = ci->values[0].value.number;

    return 0;
}

int cf_util_get_double_array(const config_item_t *ci, size_t *ret_size, double **ret_values)
{
    if ((ci == NULL) || (ret_size == NULL) || (ret_values == NULL))
        return EINVAL;

    if (ci->values_num <= 0) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires a list of numbers.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    for (int i=0 ; i < ci->values_num; i++) {
        if (ci->values[i].type != CONFIG_TYPE_NUMBER) {
            PLUGIN_ERROR("The argument %d in option '%s' at %s:%d must be a number.",
                         i+1, ci->key, cf_get_file(ci), cf_get_lineno(ci));
            return -1;
        }
    }

    double *values = malloc(sizeof(double) * ci->values_num);
    if (values == NULL) {
        PLUGIN_ERROR("malloc failed: %s.", STRERRNO);
        return -1;
    }

    for (int i=0 ; i < ci->values_num; i++) {
        values[i] = ci->values[i].value.number;
    }

    if (*ret_values != NULL)
        free(*ret_values);

    *ret_values = values;
    *ret_size = ci->values_num;

    return 0;
}

int cf_util_get_boolean(const config_item_t *ci, bool *ret_bool)
{
    if ((ci == NULL) || (ret_bool == NULL))
        return EINVAL;

    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_BOOLEAN)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one boolean argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    *ret_bool = ci->values[0].value.boolean ? true : false;

    return 0;
}

int cf_util_get_flag(const config_item_t *ci, unsigned int *ret_value, unsigned int flag)
{
    if (ret_value == NULL)
        return EINVAL;

    bool b = false;
    int status = cf_util_get_boolean(ci, &b);
    if (status != 0)
        return status;

    if (b) {
        *ret_value |= flag;
    } else {
        *ret_value &= ~flag;
    }

    return 0;
}

/* Assures that the config option is a string or a number if the correct range
 * of 1-65535. The string is then converted to a port number using
 * 'service_name_to_port_number' and returned.
 * Returns the port number in the range [1-65535] or less than zero upon
 * failure. */
int cf_util_get_port_number(const config_item_t *ci, int *ret_port)
{
    if ((ci->values_num != 1) || ((ci->values[0].type != CONFIG_TYPE_STRING) &&
                                  (ci->values[0].type != CONFIG_TYPE_NUMBER))) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string argument.",
                      ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    if (ci->values[0].type == CONFIG_TYPE_STRING) {
        int tmp = service_name_to_port_number(ci->values[0].value.string);
        if (tmp < 0)
            return -1;
        *ret_port = tmp;
        return 0;
    }

    assert(ci->values[0].type == CONFIG_TYPE_NUMBER);
    int tmp = (int)(ci->values[0].value.number + 0.5);
    if ((tmp < 1) || (tmp > 65535)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires a service name or a port number. The "
                     "number you specified, %i, is not in the valid range of 1-65535.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci), tmp);
        return -1;
    }

    *ret_port = tmp;

    return 0;
}

int cf_util_get_service(const config_item_t *ci, char **ret_string)
{
    if (ci->values_num != 1) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    if (ci->values[0].type == CONFIG_TYPE_STRING)
        return cf_util_get_string(ci, ret_string);

    if (ci->values[0].type != CONFIG_TYPE_NUMBER) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string or numeric argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    int port = 0;
    int status = cf_util_get_int(ci, &port);
    if (status != 0) {
        return status;
    } else if ((port < 1) || (port > 65535)) {
        PLUGIN_ERROR("The port number given for the '%s' option in %s:%d is out of range (%i).",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci), port);
        return -1;
    }

    char *service = malloc(6);
    if (service == NULL) {
        PLUGIN_ERROR("cf_util_get_service: Out of memory.");
        return -1;
    }
    ssnprintf(service, 6, "%i", port);

    free(*ret_string);
    *ret_string = service;

    return 0;
}

/* "name" is the option or the part of the option that has the value. */
static int cf_value_get_cdtime(const config_item_t *ci, const config_value_t *value,
                               const char *name, cdtime_t *ret_value)
{
    if (value->value.number < 0.0) {
        PLUGIN_ERROR("The numeric argument of the '%s' option in %s:%d must not be negative.",
                      name, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    /* cdtime_t has 34 bits for the seconds. */
    if (!isfinite(value->value.number) || (value->value.number >= (double)(1ULL << 34))) {
        PLUGIN_ERROR("The numeric argument of the '%s' option in %s:%d is out of range.",
                      name, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    *ret_value = DOUBLE_TO_CDTIME_T(value->value.number);

    return 0;
}

static bool cf_value_is_time(const config_value_t *value)
{
    return (value->type == CONFIG_TYPE_NUMBER) || (value->type == CONFIG_TYPE_DURATION);
}

int cf_util_get_cdtime(const config_item_t *ci, cdtime_t *ret_value)
{
    if ((ci == NULL) || (ret_value == NULL))
        return EINVAL;

    if ((ci->values_num != 1) || !cf_value_is_time(&ci->values[0])) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one argument: "
                     "a number of seconds or a duration.",
                      ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    return cf_value_get_cdtime(ci, &ci->values[0], ci->key, ret_value);
}

int cf_util_get_interval(const config_item_t *ci, plugin_interval_t *ret_value)
{
    if ((ci == NULL) || (ret_value == NULL))
        return EINVAL;

    if (ci->children_num != 0) {
        PLUGIN_ERROR("The '%s' option in %s:%d is not a block, the options go in the same line.",
                      ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    if (ci->values_num == 0) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires a number of seconds or a duration, "
                     "or any of: delay, offset, jitter, normalize, align-timestamp.",
                      ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    plugin_interval_t pi = {0};
    int i = 0;

    if (cf_value_is_time(&ci->values[0])) {
        if (cf_value_get_cdtime(ci, &ci->values[0], ci->key, &pi.interval) != 0)
            return -1;
        if (pi.interval == 0) {
            PLUGIN_ERROR("The '%s' option in %s:%d must be greater than zero.",
                          ci->key, cf_get_file(ci), cf_get_lineno(ci));
            return -1;
        }
        i++;
    }

    while (i < ci->values_num) {
        if (ci->values[i].type != CONFIG_TYPE_STRING) {
            PLUGIN_ERROR("The argument %d of the '%s' option in %s:%d must be one of: "
                         "delay, offset, jitter, normalize, align-timestamp.",
                         i + 1, ci->key, cf_get_file(ci), cf_get_lineno(ci));
            return -1;
        }

        const char *name = ci->values[i].value.string;
        unsigned int flag = 0;
        cdtime_t *time = NULL;
        bool *boolean = NULL;

        if (strcasecmp(name, "delay") == 0) {
            flag = PLUGIN_INTERVAL_DELAY;
            time = &pi.delay;
        } else if (strcasecmp(name, "offset") == 0) {
            flag = PLUGIN_INTERVAL_OFFSET;
            time = &pi.offset;
        } else if (strcasecmp(name, "jitter") == 0) {
            flag = PLUGIN_INTERVAL_JITTER;
            time = &pi.jitter;
        } else if (strcasecmp(name, "normalize") == 0) {
            flag = PLUGIN_INTERVAL_NORMALIZE;
            boolean = &pi.normalize;
        } else if (strcasecmp(name, "align-timestamp") == 0) {
            flag = PLUGIN_INTERVAL_ALIGN_TIMESTAMP;
            boolean = &pi.align_timestamp;
        } else {
            PLUGIN_ERROR("Unknown argument '%s' of the '%s' option in %s:%d, it must be one of: "
                         "delay, offset, jitter, normalize, align-timestamp.",
                         name, ci->key, cf_get_file(ci), cf_get_lineno(ci));
            return -1;
        }

        if (pi.set & flag) {
            PLUGIN_ERROR("'%s' is repeated in the '%s' option in %s:%d.",
                         name, ci->key, cf_get_file(ci), cf_get_lineno(ci));
            return -1;
        }

        const config_value_t *value = (i + 1 < ci->values_num) ? &ci->values[i + 1] : NULL;

        if (time != NULL) {
            if ((value == NULL) || !cf_value_is_time(value)) {
                PLUGIN_ERROR("'%s' in the '%s' option in %s:%d requires "
                             "a number of seconds or a duration.",
                             name, ci->key, cf_get_file(ci), cf_get_lineno(ci));
                return -1;
            }
            if (cf_value_get_cdtime(ci, value, name, time) != 0)
                return -1;
        } else {
            if ((value == NULL) || (value->type != CONFIG_TYPE_BOOLEAN)) {
                PLUGIN_ERROR("'%s' in the '%s' option in %s:%d requires true or false.",
                             name, ci->key, cf_get_file(ci), cf_get_lineno(ci));
                return -1;
            }
            *boolean = value->value.boolean;
        }

        pi.set |= flag;
        i += 2;
    }

    plugin_interval_merge(ret_value, &pi);

    return 0;
}

int cf_util_get_size(const config_item_t *ci, uint64_t *ret_value)
{
    if ((ci == NULL) || (ret_value == NULL))
        return EINVAL;

    if ((ci->values_num != 1) || ((ci->values[0].type != CONFIG_TYPE_NUMBER) &&
                                  (ci->values[0].type != CONFIG_TYPE_SIZE))) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one argument: "
                     "a number of bytes or a size.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    double number = ci->values[0].value.number;

    if (number < 0.0) {
        PLUGIN_ERROR("The size of the '%s' option in %s:%d must not be negative.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    if (!isfinite(number) || (number >= SIZE_MAX_BYTES)) {
        PLUGIN_ERROR("The size of the '%s' option in %s:%d is out of range.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    *ret_value = (uint64_t)number;

    return 0;
}

int cf_util_get_label(const config_item_t *ci, label_set_t *labels)
{
    if ((ci->values_num != 2) ||
        ((ci->values_num == 2) && ((ci->values[0].type != CONFIG_TYPE_STRING) ||
                                   (ci->values[1].type != CONFIG_TYPE_STRING)))) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly two string arguments.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    return label_set_add(labels, true, ci->values[0].value.string, ci->values[1].value.string);
}

int cf_util_get_metric_type(const config_item_t *ci, int allow, metric_type_t *ret_metric)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    char *metric_name[] = {
        [METRIC_TYPE_UNKNOWN] = "unknow",
        [METRIC_TYPE_GAUGE] = "gauge",
        [METRIC_TYPE_COUNTER] = "counter",
        [METRIC_TYPE_STATE_SET] = "stateset",
        [METRIC_TYPE_INFO] = "info",
        [METRIC_TYPE_SUMMARY] = "summary",
        [METRIC_TYPE_HISTOGRAM] = "histogram",
        [METRIC_TYPE_GAUGE_HISTOGRAM] = "gaugehistogram"
    };

    for (size_t i = 0; i < (METRIC_TYPE_GAUGE_HISTOGRAM + 1); i++) {
        if (allow & (1 << i)) {
            if (strcasecmp(metric_name[i], ci->values[0].value.string) == 0) {
                *ret_metric = i;
                return 0;
            }
        }
    }

    int nallows = 0;
    for (size_t i = 0; i < (METRIC_TYPE_GAUGE_HISTOGRAM + 1); i++) {
        if (allow & (1 << i))
            nallows++;
    }

    char buffer[256] = {0};
    strbuf_t buf = STRBUF_CREATE_FIXED(buffer, sizeof(buffer));

    strbuf_printf(&buf, "The '%s' option in %s:%d must be: ",
                        ci->key, cf_get_file(ci), cf_get_lineno(ci));

    int cnt_allows = 0;
    for (size_t i = 0; i < (METRIC_TYPE_GAUGE_HISTOGRAM + 1); i++) {
        if (allow & (1 << i)) {
            cnt_allows++;
            if (cnt_allows != 1) {
                if (cnt_allows == nallows)
                     strbuf_putstr(&buf, " or ");
                else
                     strbuf_putstr(&buf, ", ");
            }
            strbuf_putchar(&buf, '\'');
            strbuf_putstr(&buf, metric_name[i]);
            strbuf_putchar(&buf, '\'');
        }
    }
    strbuf_putchar(&buf, '.');

    PLUGIN_ERROR("%s", buf.ptr);

    return -1;
}

int cf_util_get_log_level(const config_item_t *ci, int *ret_log_level)
{
    if ((ci == NULL) || (ret_log_level == NULL))
        return EINVAL;

    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    if (strcasecmp(ci->values[0].value.string, "emerg") == 0)  {
        *ret_log_level = LOG_ERR;
    } else if (strcasecmp(ci->values[0].value.string, "alert") == 0) {
        *ret_log_level = LOG_ERR;
    } else if (strcasecmp(ci->values[0].value.string, "crit") == 0) {
        *ret_log_level = LOG_ERR;
    } else if (strcasecmp(ci->values[0].value.string, "err") == 0) {
        *ret_log_level = LOG_ERR;
    } else if (strcasecmp(ci->values[0].value.string, "warning") == 0) {
        *ret_log_level = LOG_WARNING;
    } else if (strcasecmp(ci->values[0].value.string, "notice") == 0) {
        *ret_log_level = LOG_NOTICE;
    } else if (strcasecmp(ci->values[0].value.string, "info") == 0) {
        *ret_log_level = LOG_INFO;
#ifdef NCOLLECTD_DEBUG
    } else if (strcasecmp(ci->values[0].value.string, "debug") == 0) {
        *ret_log_level = LOG_DEBUG;
#else
    } else if (strcasecmp(ci->values[0].value.string, "debug") == 0) {
        *ret_log_level = LOG_INFO;
#endif
    } else {
        PLUGIN_ERROR("The '%s' option in %s:%d must be: "
                     "'emerg', 'alert', 'crit', 'err', 'warning', 'notice', 'info' or 'debug'.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    return 0;
}

int cf_util_get_severity(const config_item_t *ci, severity_t *ret_severity)
{
    if ((ci == NULL) || (ret_severity == NULL))
        return EINVAL;

    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    if (strcasecmp("OK", ci->values[0].value.string) == 0) {
        *ret_severity = NOTIF_OKAY;
    } else if (strcasecmp("WARNING", ci->values[0].value.string) == 0) {
        *ret_severity = NOTIF_WARNING;
    } else if (strcasecmp("WARN", ci->values[0].value.string) == 0) {
        *ret_severity = NOTIF_WARNING;
    } else if (strcasecmp("FAILURE", ci->values[0].value.string) == 0) {
        *ret_severity = NOTIF_FAILURE;
    } else {
        PLUGIN_ERROR("The '%s' option in %s:%d must be: 'ok', 'warning' or 'failure' ",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    return 0;
}

int cf_util_get_flags(const config_item_t *ci, cf_flags_t *flags_set, size_t flags_set_size,
                                                uint64_t *flags)
{
    if (ci->values_num == 0) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires one or more arguments.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    for (int i = 0; i < ci->values_num; i++) {
        if (ci->values[i].type != CONFIG_TYPE_STRING) {
            PLUGIN_ERROR("The %d argument of '%s' option in %s:%d must be a string.",
                         i+1, ci->key, cf_get_file(ci), cf_get_lineno(ci));
            return -1;
        }

        char *option = ci->values[i].value.string;

        bool negate = false;
        if (option[0] == '!') {
            negate = true;
            option++;
        }

        if (!strcasecmp("ALL", option)) {
            if (negate) {
                *flags = 0ULL;
            } else {
                *flags = ~0ULL;
            }
            continue;
        }

        bool found = false;
        for (size_t j = 0; j < flags_set_size; j++)  {
            if (!strcasecmp(flags_set[j].option, option)) {
                found = true;
                if (negate) {
                    *flags &= ~flags_set[j].flag;
                } else {
                    *flags |= flags_set[j].flag;
                }
            }
        }

        if (!found) {
            PLUGIN_ERROR("Unknown flag '%s' in option '%s' in %s:%d.",
                         option, ci->key, cf_get_file(ci), cf_get_lineno(ci));
            return -1;
        }
    }

    return 0;
}

int cf_uti_get_send(const config_item_t *ci, cf_send_t *send)
{
    if ((ci == NULL) || (send == NULL))
        return EINVAL;

    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    if (strcasecmp("metric", ci->values[0].value.string) == 0) {
        *send = SEND_METRICS;
    } else if (strcasecmp("metrics", ci->values[0].value.string) == 0) {
        *send = SEND_METRICS;
    } else if (strcasecmp("notif", ci->values[0].value.string) == 0) {
        *send = SEND_NOTIFICATIONS;
    } else if (strcasecmp("notification", ci->values[0].value.string) == 0) {
        *send = SEND_NOTIFICATIONS;
    } else if (strcasecmp("notifications", ci->values[0].value.string) == 0) {
        *send = SEND_NOTIFICATIONS;
    } else {
        PLUGIN_ERROR("The '%s' option in %s:%d must be: 'metrics' or 'notifications' ",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    return 0;
}
