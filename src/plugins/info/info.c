// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"

static metric_family_t **info_fams;
static size_t info_fams_num;

static int info_read(void)
{
    if (info_fams == NULL)
        return 0;

    for (size_t i = 0; i < info_fams_num; i++) {
        metric_family_t fam = {
            .name = info_fams[i]->name,
            .help = info_fams[i]->help,
            .type = METRIC_TYPE_INFO,
        };

        int status = metric_list_clone(&fam.metric, info_fams[i]->metric, fam.type);
        if (status != 0) {
            PLUGIN_ERROR("metric_list_clone failed.");
            continue;
        }

        plugin_dispatch_metric_family(&fam, 0);
    }

    return 0;
}

static int info_metric_append(char *name, char *help, metric_t *m)
{
    for (size_t i = 0; i < info_fams_num; i++) {
        metric_family_t *cur_fam = info_fams[i];
        if (strcmp(cur_fam->name, name) == 0) {
            if ((cur_fam->help == NULL) && (help != NULL)) {
                cur_fam->help = strdup(help);
                if (cur_fam->help == NULL) {
                    PLUGIN_ERROR("strdup failed.");
                    return -1;
                }
            }
            if (metric_family_metric_append(cur_fam, *m) != 0) {
                PLUGIN_ERROR("metric_family_metric_append failed.");
                return -1;
            }
            return 0;
        }
    }

    metric_family_t fam = {
        .name = name,
        .help = help,
        .type = METRIC_TYPE_INFO,
    };

    metric_family_t *new_fam = metric_family_clone(&fam);
    if (new_fam == NULL) {
        PLUGIN_ERROR("metric_family_clone failed.");
        return -1;
    }
    if (metric_family_metric_append(new_fam, *m) != 0) {
        PLUGIN_ERROR("metric_family_metric_append failed.");
        metric_family_free(new_fam);
        return -1;
    }

    metric_family_t **tmp = realloc(info_fams, sizeof(*tmp) * (info_fams_num + 1));
    if (tmp == NULL) {
        PLUGIN_ERROR("realloc failed.");
        metric_family_free(new_fam);
        return -1;
    }
    info_fams = tmp;
    info_fams[info_fams_num] = new_fam;
    info_fams_num++;

    return 0;
}

static int info_config_metric(config_item_t *ci)
{
    char *name = NULL;
    char *help = NULL;
    metric_t m = {0};

    int status = cf_util_get_string(ci, &name);
    if (status != 0)
        return status;

    size_t name_len = strlen(name);
    if ((name_len > strlen("_info")) &&
        (strcmp(name + name_len - strlen("_info"), "_info") == 0)) {
        name[name_len - strlen("_info")] = '\0';
        PLUGIN_WARNING("Metric '%s_info' has trailing '_info' suffix which is automatically "
                       "appended for info metrics; stripped to '%s'.", name, name);
    } else if ((name_len == 0) || (strcmp(name, "_info") == 0)) {
        PLUGIN_ERROR("Invalid metric name '%s'.", name);
        free(name);
        return -1;
    }

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *item = ci->children + i;

        if (!strcasecmp(item->key, "label")) {
            status = cf_util_get_label(item, &m.label);
        } else if (!strcasecmp(item->key, "help")) {
            status = cf_util_get_string(item, &help);
        } else if (!strcasecmp(item->key, "info")) {
            status = cf_util_get_label(item, &m.value.info);
        } else {
            PLUGIN_ERROR("Unknown configuration option: %s", item->key);
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status == 0)
        status = info_metric_append(name, help, &m);

    free(name);
    free(help);
    metric_reset(&m, METRIC_TYPE_INFO);
    return status;
}

static int info_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("metric", child->key) == 0) {
            status = info_config_metric(child);
        } else {
            PLUGIN_ERROR("Unknown configuration option: %s", child->key);
            status = -1;
        }

        if (status != 0)
            return -1;
    }

    return 0;
}

static int info_shutdown(void)
{
    if (info_fams == NULL)
        return 0;

    for (size_t i = 0; i < info_fams_num; i++) {
        metric_family_free(info_fams[i]);
    }

    free(info_fams);
    info_fams = NULL;
    info_fams_num = 0;
    return 0;
}

static int info_init(void)
{
    metric_t m = {0};

    int status = label_set_add(&m.value.info, true, "version", PACKAGE_VERSION);
    if (status == 0)
        status = info_metric_append("ncollectd", NULL, &m);
    metric_reset(&m, METRIC_TYPE_INFO);

    return status;
}

void module_register(void)
{
    plugin_register_init("info", info_init);
    plugin_register_config("info", info_config);
    plugin_register_read("info", info_read);
    plugin_register_shutdown("info", info_shutdown);
}
