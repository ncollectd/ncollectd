// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2019 Asaf Kahlon
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Asaf Kahlon <asafka7 at gmail.com>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/exclist.h"

#ifndef KERNEL_LINUX
#error "No applicable input method."
#endif

#include <unistd.h>

/* The number of orders depends on the architecture and the kernel configuration */
#define MAX_ORDER 24
#define BUDDYINFO_FIELDS (MAX_ORDER + 4) // "Node" + node_num + "zone" + Name + (orders entries)

static char *path_proc_buddyinfo;
static int pagesize;
static exclist_t excl_zone;

static metric_family_t fam = {
    .name = "system_buddyinfo_freepages",
    .type = METRIC_TYPE_GAUGE,
    .help = "Number of pages of a certain order (a certain size) "
            "that are available at any given time."
};

static int buddyinfo_read(void)
{
    FILE *fh = fopen(path_proc_buddyinfo, "r");
    if (fh == NULL) {
        PLUGIN_ERROR("Cannot open '%s': %s", path_proc_buddyinfo, STRERRNO);
        return -1;
    }

    cdtime_t submit = cdtime();

    char buffer[1024];
    while (fgets(buffer, sizeof(buffer), fh) != NULL) {
        char *dummy = strstr(buffer, "Node");
        if (dummy == NULL)
            continue;

        char *fields[BUDDYINFO_FIELDS];
        int numfields = strsplit(dummy, fields, BUDDYINFO_FIELDS);
        if (numfields < 5) {
            PLUGIN_WARNING("Line doesn't contain any order, skipping...");
            continue;
        }
        int orders = numfields - 4;

        int node_num = atoi(fields[1]);
        char *zone = fields[3];

        if (!exclist_match(&excl_zone, zone))
            continue;

        char node_name[16];
        ssnprintf(node_name, sizeof(node_name), "%d", node_num);

        for (int i = 1; i <= orders; i++) {
            uint64_t freepages = 0;
            if (strtouint(fields[i + 3], &freepages) != 0)
                continue;
            char pagesize_kb[24];
            ssnprintf(pagesize_kb, sizeof(pagesize_kb), "%" PRIu64,
                      ((uint64_t)pagesize / 1024) << (i - 1));
            metric_family_append(&fam, VALUE_GAUGE(freepages), NULL,
                                 &LABEL_PAIR_CONST("node", node_name),
                                 &LABEL_PAIR_CONST("zone", zone),
                                 &LABEL_PAIR_CONST("pagesize_kb", pagesize_kb),
                                 NULL);
        }
    }

    fclose(fh);

    plugin_dispatch_metric_family(&fam, submit);

    return 0;
}

static int buddyinfo_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;
        if (strcasecmp(child->key, "zone") == 0) {
            status = cf_util_exclist(child, &excl_zone);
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


static int buddyinfo_init(void)
{
    pagesize = getpagesize();

    path_proc_buddyinfo = plugin_procpath("buddyinfo");
    if (path_proc_buddyinfo == NULL) {
        PLUGIN_ERROR("Cannot get proc path.");
        return -1;
    }

    return 0;
}

static int buddyinfo_shutdown(void)
{
    free(path_proc_buddyinfo);
    path_proc_buddyinfo = NULL;
    exclist_reset(&excl_zone);
    return 0;
}

void module_register(void)
{
    plugin_register_init("buddyinfo", buddyinfo_init);
    plugin_register_config("buddyinfo", buddyinfo_config);
    plugin_register_read("buddyinfo", buddyinfo_read);
    plugin_register_shutdown("buddyinfo", buddyinfo_shutdown);
}
