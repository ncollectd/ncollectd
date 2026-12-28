// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/avltree.h"

enum {
    FAM_RAPL_ENERGY,
    FAM_RAPL_MAX,
};

static metric_family_t fams[FAM_RAPL_MAX] = {
    [FAM_RAPL_ENERGY] = {
        .name = "system_rapl_energy_joules",
        .type = METRIC_TYPE_COUNTER,
        .help = "Current energy counter in joules",
    },
};

typedef struct {
    uint64_t prev_energy_uj;
    uint64_t total_energy_uj;
} rapl_zone_state_t;

static char *path_sys_rapl;
static c_avl_tree_t *rapl_states;

static uint64_t rapl_update_energy(const char *zone, const char *domain,
                                   uint64_t energy, uint64_t max_energy_range)
{
    if (rapl_states == NULL) {
        rapl_states = c_avl_create((int (*)(const void *, const void *))strcmp);
        if (rapl_states == NULL)
            return energy;
    }

    char key[512];
    ssnprintf(key, sizeof(key), "%s/%s", zone, domain);

    rapl_zone_state_t *state = NULL;
    if (c_avl_get(rapl_states, key, (void **)&state) == 0) {
        uint64_t delta;
        if (energy >= state->prev_energy_uj) {
            delta = energy - state->prev_energy_uj;
        } else if ((max_energy_range > 0) && (max_energy_range >= state->prev_energy_uj)) {
            delta = (max_energy_range - state->prev_energy_uj) + energy;
        } else {
            delta = energy;
        }

        state->total_energy_uj += delta;
        state->prev_energy_uj = energy;
        return state->total_energy_uj;
    }

    char *key_copy = strdup(key);
    state = calloc(1, sizeof(*state));
    if ((key_copy == NULL) || (state == NULL)) {
        free(key_copy);
        free(state);
        return energy;
    }

    state->prev_energy_uj = energy;
    state->total_energy_uj = energy;

    if (c_avl_insert(rapl_states, key_copy, state) != 0) {
        free(key_copy);
        free(state);
    }

    return energy;
}

static int rapl_read_dir(int dir_fd, __attribute__((unused)) const char *path,
                         const char *entry, __attribute__((unused)) void *ud)
{
    if (strncmp(entry, "intel-rapl:", strlen("intel-rapl:")) != 0)
        return 0;

    int dir_rapl_fd = openat(dir_fd, entry, O_RDONLY | O_DIRECTORY);
    if (unlikely(dir_rapl_fd < 0))
        return 0;

    if (faccessat(dir_rapl_fd, "name", R_OK, 0) != 0) {
        close(dir_rapl_fd);
        return 0;
    }

    char domain[256];
    ssize_t status = read_file_at(dir_rapl_fd, "name", domain, sizeof(domain));
    if (status < 0) {
        close(dir_rapl_fd);
        return 0;
    }
    strstripnewline(domain);

    uint64_t energy = 0;
    status = filetouint_at(dir_rapl_fd, "energy_uj", &energy);
    if (status != 0) {
        close(dir_rapl_fd);
        return 0;
    }

    uint64_t max_energy_range = 0;
    if (filetouint_at(dir_rapl_fd, "max_energy_range_uj", &max_energy_range) != 0)
        max_energy_range = 0;

    close(dir_rapl_fd);

    const char *zone = entry + strlen("intel-rapl:");
    uint64_t total_energy = rapl_update_energy(zone, domain, energy, max_energy_range);

    metric_family_append(&fams[FAM_RAPL_ENERGY],
                         VALUE_COUNTER_FLOAT64(((double)total_energy) / 1000000.0), NULL,
                         &LABEL_PAIR_CONST("domain", domain),
                         &LABEL_PAIR_CONST("zone", zone),
                         NULL);

    return 0;
}

static int rapl_read(void)
{
    walk_directory(path_sys_rapl, rapl_read_dir, NULL, 0);

    plugin_dispatch_metric_family_array(fams, FAM_RAPL_MAX, 0);

    return 0;
}

static int rapl_init(void)
{
    path_sys_rapl = plugin_syspath("class/powercap");
    if (path_sys_rapl == NULL) {
        PLUGIN_ERROR("Cannot get sys path.");
        return -1;
    }

    rapl_states = c_avl_create((int (*)(const void *, const void *))strcmp);
    if (rapl_states == NULL) {
        PLUGIN_ERROR("Cannot create state tree.");
        free(path_sys_rapl);
        path_sys_rapl = NULL;
        return -1;
    }

    return 0;
}

static int rapl_shutdown(void)
{
    free(path_sys_rapl);
    path_sys_rapl = NULL;

    if (rapl_states != NULL) {
        void *key = NULL;
        void *value = NULL;
        while (c_avl_pick(rapl_states, &key, &value) == 0) {
            free(key);
            free(value);
        }
        c_avl_destroy(rapl_states);
        rapl_states = NULL;
    }

    return 0;
}

void module_register(void)
{
    plugin_register_init("rapl", rapl_init);
    plugin_register_shutdown("rapl", rapl_shutdown);
    plugin_register_read("rapl", rapl_read);
}
