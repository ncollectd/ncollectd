// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: Copyright (C) 2005-2007  Peter Holik
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Peter Holik <peter at holik.at>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"

#ifdef KERNEL_FREEBSD
#include <sys/sysctl.h>
#include <sys/types.h>
#endif

enum {
    FAM_CPU_FREQUENCY_HZ,
    FAM_CPU_FREQUENCY_STATE_RATIO,
    FAM_CPU_FREQUENCY_TRANSITIONS,
    FAM_CPU_FREQUENCY_MAX,
};

static metric_family_t fams[FAM_CPU_FREQUENCY_MAX] = {
    [FAM_CPU_FREQUENCY_HZ] = {
        .name = "system_cpu_frequency_hz",
        .type = METRIC_TYPE_GAUGE,
        .help = "Current frequency of this CPU.",
    },
    [FAM_CPU_FREQUENCY_STATE_RATIO] = {
        .name = "system_cpu_frequency_state_ratio",
        .type = METRIC_TYPE_GAUGE,
        .help = "The amount of time spent in each of the frequencies supported by this CPU.",
    },
    [FAM_CPU_FREQUENCY_TRANSITIONS] = {
        .name = "system_cpu_frequency_transitions",
        .type = METRIC_TYPE_COUNTER,
        .help = "The total number of frequency transitions on this CPU.",
    },
};

#ifdef KERNEL_LINUX

typedef struct {
    unsigned int frequency;
    counter_to_rate_state_t rate;
} freq_state_t;

typedef struct {
    int cpu_id;
    freq_state_t *time_state;
    size_t time_state_num;
    size_t time_state_alloc;
} cpu_data_t;

static char *path_sys_cpu;
static cpu_data_t *cpu_data;
static size_t cpu_data_num;
static size_t cpu_data_alloc;
static double clock_ticks = 100.0;

/* Flags denoting capability of reporting CPU frequency statistics. */
static bool report_p_stats = false;

static bool parse_cpu_dir_name(const char *name, int *ret_cpu)
{
    if (strncmp(name, "cpu", 3) != 0)
        return false;

    const char *p = name + 3;
    if (!isdigit((unsigned char)*p))
        return false;

    uint64_t val = 0;
    if ((strtouint(p, &val) != 0) || (val > 65536))
        return false;

    *ret_cpu = (int)val;
    return true;
}

static int cmp_int(const void *a, const void *b)
{
    int ia = *(const int *)a;
    int ib = *(const int *)b;
    return (ia > ib) - (ia < ib);
}

static cpu_data_t *get_cpu_data(int cpu_id)
{
    for (size_t i = 0; i < cpu_data_num; i++) {
        if (cpu_data[i].cpu_id == cpu_id)
            return &cpu_data[i];
    }

    if (cpu_data_num >= cpu_data_alloc) {
        size_t new_alloc = (cpu_data_alloc == 0) ? 16 : (cpu_data_alloc * 2);
        cpu_data_t *tmp = realloc(cpu_data, new_alloc * sizeof(*cpu_data));
        if (tmp == NULL) {
            PLUGIN_ERROR("realloc failed.");
            return NULL;
        }
        cpu_data = tmp;
        cpu_data_alloc = new_alloc;
    }

    cpu_data_t *cd = &cpu_data[cpu_data_num++];
    memset(cd, 0, sizeof(*cd));
    cd->cpu_id = cpu_id;
    return cd;
}

static counter_to_rate_state_t *get_freq_rate_state(cpu_data_t *cd, unsigned int frequency)
{
    for (size_t i = 0; i < cd->time_state_num; i++) {
        if (cd->time_state[i].frequency == frequency)
            return &cd->time_state[i].rate;
    }

    if (cd->time_state_num >= cd->time_state_alloc) {
        size_t new_alloc = (cd->time_state_alloc == 0) ? 32 : (cd->time_state_alloc * 2);
        freq_state_t *tmp = realloc(cd->time_state, new_alloc * sizeof(*cd->time_state));
        if (tmp == NULL) {
            PLUGIN_ERROR("realloc failed.");
            return NULL;
        }
        cd->time_state = tmp;
        cd->time_state_alloc = new_alloc;
    }

    freq_state_t *fs = &cd->time_state[cd->time_state_num++];
    memset(fs, 0, sizeof(*fs));
    fs->frequency = frequency;
    return &fs->rate;
}

static void cpufreq_read_stats(int cpu, const char *cpunum)
{
    char filename[PATH_MAX];
    /* Read total transitions for cpu frequency */
    snprintf(filename, sizeof(filename), "%s/cpu%d/cpufreq/stats/total_trans", path_sys_cpu, cpu);

    uint64_t v;
    if (filetouint(filename, &v) != 0) {
        if ((errno != ENOENT) && (errno != ENODEV))
            PLUGIN_ERROR("Reading '%s' failed: %s", filename, STRERRNO);
        return;
    }

    metric_family_append(&fams[FAM_CPU_FREQUENCY_TRANSITIONS], VALUE_COUNTER(v), NULL,
                         &LABEL_PAIR_CONST("cpu", cpunum), NULL);

    cpu_data_t *cd = get_cpu_data(cpu);
    if (cd == NULL)
        return;

    /* Determine ratio of time in each state for cpu during previous interval. */
    snprintf(filename, sizeof(filename), "%s/cpu%d/cpufreq/stats/time_in_state", path_sys_cpu, cpu);

    FILE *fh = fopen(filename, "r");
    if (fh == NULL) {
        if ((errno != ENOENT) && (errno != ENODEV))
            PLUGIN_ERROR("Reading '%s' failed: %s", filename, STRERRNO);
        return;
    }

    cdtime_t now = cdtime();
    char buffer[DATA_MAX_NAME_LEN];

    while (fgets(buffer, sizeof(buffer), fh) != NULL) {
        unsigned int frequency;
        unsigned long long time;

        /*
         * State time units is USER_HZ (_SC_CLK_TCK). To get the rate of
         * seconds per second (the ratio of time spent in the state), the rate
         * is divided by clock_ticks.
         */
        if (sscanf(buffer, "%u%llu", &frequency, &time) != 2) {
            PLUGIN_ERROR("Reading \"%s\" failed.", filename);
            break;
        }

        counter_to_rate_state_t *rate_state = get_freq_rate_state(cd, frequency);
        if (rate_state == NULL)
            break;

        char state[DATA_MAX_NAME_LEN];
        snprintf(state, sizeof(state), "%u", frequency);

        double g;
        if (counter_to_rate(&g, time, now, rate_state) == 0) {
            g /= clock_ticks;
            /*
             * Due to some inaccuracy the reported value can be a bit
             * greater than 1. That produces gaps on charts.
             */
            if (g > 1.0)
                g = 1.0;

            metric_family_append(&fams[FAM_CPU_FREQUENCY_STATE_RATIO], VALUE_GAUGE(g), NULL,
                                 &LABEL_PAIR_CONST("cpu", cpunum),
                                 &LABEL_PAIR_CONST("state", state), NULL);
        }
    }
    fclose(fh);
}
#endif

static int cpufreq_read(void)
{
#ifdef KERNEL_LINUX
    DIR *dir = opendir(path_sys_cpu);
    if (dir == NULL) {
        PLUGIN_ERROR("Cannot open '%s': %s", path_sys_cpu, STRERRNO);
        return -1;
    }

    int *cpus = NULL;
    size_t cpus_num = 0;
    size_t cpus_alloc = 0;

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        int cpu = 0;
        if (!parse_cpu_dir_name(entry->d_name, &cpu))
            continue;

        if (cpus_num >= cpus_alloc) {
            size_t new_alloc = (cpus_alloc == 0) ? 16 : (cpus_alloc * 2);
            int *tmp = realloc(cpus, new_alloc * sizeof(*cpus));
            if (tmp == NULL) {
                PLUGIN_ERROR("realloc failed.");
                free(cpus);
                closedir(dir);
                return -1;
            }
            cpus = tmp;
            cpus_alloc = new_alloc;
        }
        cpus[cpus_num++] = cpu;
    }
    closedir(dir);

    if (cpus_num > 1)
        qsort(cpus, cpus_num, sizeof(*cpus), cmp_int);

    for (size_t i = 0; i < cpus_num; i++) {
        int cpu = cpus[i];
        char filename[PATH_MAX];
        /* Read cpu frequency */
        snprintf(filename, sizeof(filename), "%s/cpu%d/cpufreq/scaling_cur_freq",
                           path_sys_cpu, cpu);

        double v;
        if (filetodouble(filename, &v) != 0) {
            if ((errno != ENOENT) && (errno != ENODEV))
                PLUGIN_WARNING("Reading '%s' failed: %s", filename, STRERRNO);
            continue;
        }

        /* convert kHz to Hz */
        v *= 1000.0;

        char cpunum[64];
        snprintf(cpunum, sizeof(cpunum), "%d", cpu);
        metric_family_append(&fams[FAM_CPU_FREQUENCY_HZ], VALUE_GAUGE(v), NULL,
                             &LABEL_PAIR_CONST("cpu", cpunum), NULL);

        if (report_p_stats)
            cpufreq_read_stats(cpu, cpunum);
    }

    free(cpus);
#elif defined(KERNEL_FREEBSD)
    /* FreeBSD currently only has 1 freq setting.  See BUGS in cpufreq(4) */
    char mib[] = "dev.cpu.0.freq";
    int cpufreq;
    size_t cf_len = sizeof(cpufreq);

    if (sysctlbyname(mib, &cpufreq, &cf_len, NULL, 0) != 0) {
        PLUGIN_WARNING("sysctl \"%s\" failed.", mib);
        return 0;
    }

    /* convert Mhz to Hz */
    metric_family_append(&fams[FAM_CPU_FREQUENCY_HZ], VALUE_GAUGE(cpufreq * 1000000.0), NULL,
                         &LABEL_PAIR_CONST("cpu", "0"), NULL);
#endif


    plugin_dispatch_metric_family_array(fams, FAM_CPU_FREQUENCY_MAX, 0);

    return 0;
}

static int cpufreq_init(void)
{
#ifdef KERNEL_LINUX
    long ticks = sysconf(_SC_CLK_TCK);
    if (ticks > 0)
        clock_ticks = (double)ticks;

    path_sys_cpu = plugin_syspath("devices/system/cpu");
    if (path_sys_cpu == NULL) {
        PLUGIN_ERROR("Cannot get sys path.");
        return -1;
    }

    DIR *dir = opendir(path_sys_cpu);
    if (dir == NULL) {
        PLUGIN_ERROR("Cannot open '%s': %s", path_sys_cpu, STRERRNO);
        free(path_sys_cpu);
        path_sys_cpu = NULL;
        return -1;
    }

    size_t num_cpu = 0;
    bool has_p_stats = false;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        int cpu = 0;
        if (!parse_cpu_dir_name(entry->d_name, &cpu))
            continue;

        char filename[PATH_MAX];
        int status = snprintf(filename, sizeof(filename), "%s/%s/cpufreq/scaling_cur_freq",
                              path_sys_cpu, entry->d_name);
        if ((status < 1) || ((size_t)status >= sizeof(filename)))
            continue;

        if (access(filename, R_OK) != 0)
            continue;

        num_cpu++;

        if (!has_p_stats) {
            char stats_time[PATH_MAX];
            char stats_trans[PATH_MAX];
            snprintf(stats_time, sizeof(stats_time), "%s/%s/cpufreq/stats/time_in_state",
                     path_sys_cpu, entry->d_name);
            snprintf(stats_trans, sizeof(stats_trans), "%s/%s/cpufreq/stats/total_trans",
                     path_sys_cpu, entry->d_name);
            if ((access(stats_time, R_OK) == 0) && (access(stats_trans, R_OK) == 0))
                has_p_stats = true;
        }
    }
    closedir(dir);

    PLUGIN_INFO("Found %zu CPU%s", num_cpu, (num_cpu == 1) ? "" : "s");
    report_p_stats = has_p_stats;

    if (num_cpu == 0) {
        plugin_unregister_read("cpufreq");
    } else if (!report_p_stats) {
        PLUGIN_NOTICE("cpufreq stats not available. P-State statistics will not be reported. "
                      "Check if 'cpufreq-stats' kernel module is loaded.");
    }
#elif defined(KERNEL_FREEBSD)
    char mib[] = "dev.cpu.0.freq";
    int cpufreq;
    size_t cf_len = sizeof(cpufreq);

    if (sysctlbyname(mib, &cpufreq, &cf_len, NULL, 0) != 0) {
        PLUGIN_WARNING("sysctl \"%s\" failed.", mib);
        plugin_unregister_read("cpufreq");
    }
#endif

    return 0;
}

#ifdef KERNEL_LINUX
static int cpufreq_shutdown(void)
{
    free(path_sys_cpu);
    path_sys_cpu = NULL;

    for (size_t i = 0; i < cpu_data_num; i++) {
        free(cpu_data[i].time_state);
    }
    free(cpu_data);
    cpu_data = NULL;
    cpu_data_num = 0;
    cpu_data_alloc = 0;
    report_p_stats = false;

    return 0;
}
#endif

void module_register(void)
{
    plugin_register_init("cpufreq", cpufreq_init);
    plugin_register_read("cpufreq", cpufreq_read);
#ifdef KERNEL_LINUX
    plugin_register_shutdown("cpufreq", cpufreq_shutdown);
#endif
}
