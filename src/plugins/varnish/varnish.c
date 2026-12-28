// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2010 Jérôme Renard
// SPDX-FileCopyrightText: Copyright (C) 2010 Marc Fournier
// SPDX-FileCopyrightText: Copyright (C) 2010-2012 Florian Forster
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Jérôme Renard <jerome.renard at gmail.com>
// SPDX-FileContributor: Marc Fournier <marc.fournier at camptocamp.com>
// SPDX-FileContributor: Florian octo Forster <octo at collectd.org>
// SPDX-FileContributor: Denes Matetelki <dmatetelki at varnish-software.com>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"

#if defined(HAVE_VARNISH_V4) || defined(HAVE_VARNISH_V5) || defined(HAVE_VARNISH_V6)
#include <vapi/vsc.h>
#include <vapi/vsm.h>
typedef struct VSC_C_main c_varnish_stats_t;
#endif

#ifdef HAVE_VARNISH_V3
#include <varnishapi.h>
#include <vsc.h>
typedef struct VSC_C_main c_varnish_stats_t;
#endif

#include "plugins/varnish/varnish_flags.h"
#include "plugins/varnish/varnish_fam.h"
#include "plugins/varnish/varnish_stats.h"

extern metric_family_t fams[FAM_VARNISH_MAX];

static cf_flags_t cvarnish_flags[] = {
    { "backend",     COLLECT_BACKEND     },
    { "cache",       COLLECT_CACHE       },
    { "connections", COLLECT_CONNECTIONS },
    { "esi",         COLLECT_ESI         },
    { "fetch",       COLLECT_FETCH       },
    { "hcb",         COLLECT_HCB         },
    { "objects",     COLLECT_OBJECTS     },
    { "ban",         COLLECT_BANS        },
    { "session",     COLLECT_SESSION     },
    { "shm",         COLLECT_SHM         },
    { "sma",         COLLECT_SMA         },
    { "totals",      COLLECT_TOTALS      },
    { "uptime",      COLLECT_UPTIME      },
    { "vcl",         COLLECT_VCL         },
    { "workers",     COLLECT_WORKERS     },
    { "lck",         COLLECT_LCK         },
    { "mempool",     COLLECT_MEMPOOL     },
    { "mgt",         COLLECT_MGT         },
    { "smf",         COLLECT_SMF         },
    { "vbe",         COLLECT_VBE         },
    { "mse",         COLLECT_MSE         },
    { "goto",        COLLECT_GOTO        },
    { "smu",         COLLECT_SMU         },
    { "brotli",      COLLECT_BROTLI      },
    { "accg_diag",   COLLECT_ACCG_DIAG   },
    { "accg",        COLLECT_ACCG        },
    { "workspace",   COLLECT_WORKSPACE   },
};
static size_t cvarnish_flags_size = STATIC_ARRAY_SIZE(cvarnish_flags);

typedef struct {
    char *instance;
    char *vsh_instance;
    label_set_t labels;
    plugin_filter_t *filter;
    uint64_t flags;
    metric_family_t fams[FAM_VARNISH_MAX];
    uint8_t fams_warned[FAM_VARNISH_MAX];
} varnish_instance_t;

#if defined(HAVE_VARNISH_V6) || defined(HAVE_VARNISH_V5)
/* Only warn once per metric family to avoid flooding the log on every read. */
static bool varnish_warn_once(varnish_instance_t *conf, int nfam)
{
    if (conf->fams_warned[nfam])
        return false;
    conf->fams_warned[nfam] = 1;
    return true;
}

static bool varnish_check_fmt(varnish_instance_t *conf, const struct VSC_point *const pt,
                              int nfam, metric_family_t *fam)
{
    if (pt->format == 'i')
        return true;
    if (pt->format == 'B')
        return true;
    if (pt->format == 'd')
        return true;
    if (pt->format == 'b') {
        if (nfam == FAM_VARNISH_VBE_UP)
            return true;
    }

    if (varnish_warn_once(conf, nfam))
        PLUGIN_WARNING("For varnish metric '%s' associated to metric family '%s' found "
                       "unexpected format '%c'.", pt->name, fam->name, pt->format);
    return false;
}
static bool varnish_check_sem(varnish_instance_t *conf, const struct VSC_point *const pt,
                              int nfam, metric_family_t *fam)
{
    if (fam->type == METRIC_TYPE_COUNTER) {
        if (pt->semantics == 'c')
            return true;

        if (varnish_warn_once(conf, nfam))
            PLUGIN_WARNING("For varnish metric '%s' associated to metric family '%s' "
                           "expected 'c' (COUNTER) but got '%c'.",
                           pt->name, fam->name, pt->semantics);
        return false;
    }

    if (fam->type == METRIC_TYPE_GAUGE) {
        if (pt->semantics == 'g')
            return true;
        if ((pt->semantics == 'c') &&
            ((nfam == FAM_VARNISH_MGT_UPTIME_SECONDS) || (nfam == FAM_VARNISH_UPTIME_SECONDS)))
            return true;
        if ((pt->semantics == 'b') && (nfam == FAM_VARNISH_VBE_UP))
            return true;

        if (varnish_warn_once(conf, nfam))
            PLUGIN_WARNING("For varnish metric '%s' associated to metric family '%s' "
                           "expected 'g' (GAUGE) but got '%c'.",
                           pt->name, fam->name, pt->semantics);
        return false;
    }

    if (varnish_warn_once(conf, nfam))
        PLUGIN_WARNING("Unsupported metric type from metric family '%s'.", fam->name);
    return false;
}
#endif

static int varnish_tokenize(char *str, const char **tokens, size_t tokens_size, size_t *tokens_num)
{
    char *ptr = str;

    while (*ptr != '\0') {
        if (*ptr == '(') {
            ptr++;
            char *end = strchr(ptr, ')');
            if (end == NULL)
                return -1;
            *end = '\0';
            if (*tokens_num >= tokens_size)
                return -1;
            tokens[(*tokens_num)++] = ptr;
            ptr = end + 1;
            if (*ptr == '.')
                ptr++;
            continue;
        }

        char *end = ptr + strcspn(ptr, ".(");
        char sep = *end;
        *end = '\0';
        if (*tokens_num >= tokens_size)
            return -1;
        tokens[(*tokens_num)++] = ptr;

        if (sep == '.') {
            ptr = end + 1;
        } else if (sep == '(') {
            ptr = end + 1;
            char *close = strchr(ptr, ')');
            if (close == NULL)
                return -1;
            *close = '\0';
            if (*tokens_num >= tokens_size)
                return -1;
            tokens[(*tokens_num)++] = ptr;
            ptr = close + 1;
            if (*ptr == '.')
                ptr++;
        } else {
            break;
        }
    }

    return 0;
}

static int varnish_monitor(void *priv, const struct VSC_point *const pt)
{
    varnish_instance_t *conf = priv;

    const char *tokens[12] = {NULL};
    size_t tokens_num = 0;
    char buffer[1024];

    if (unlikely(pt == NULL))
        return 0;

#if defined(HAVE_VARNISH_V6) || defined(HAVE_VARNISH_V5)
    sstrncpy(buffer, pt->name, sizeof(buffer));

    if ((varnish_tokenize(buffer, tokens, STATIC_ARRAY_SIZE(tokens), &tokens_num) != 0) ||
        (tokens_num < 2)) {
        PLUGIN_DEBUG("Cannot parse '%s'", pt->name);
        return 0;
    }

#elif defined(HAVE_VARNISH_V4)
    if (pt->section->fantom->type[0] == 0)
        return 0;

    tokens[tokens_num++] = pt->section->fantom->type;

    if (pt->section->fantom->ident[0] != 0) {
        sstrncpy(buffer, pt->section->fantom->ident, sizeof(buffer));
        if (varnish_tokenize(buffer, tokens, STATIC_ARRAY_SIZE(tokens) - 1, &tokens_num) != 0) {
            PLUGIN_DEBUG("Cannot parse '%s'", pt->section->fantom->ident);
            return 0;
        }
    }

    tokens[tokens_num++] = pt->desc->name;
#elif defined(HAVE_VARNISH_V3)
    if (pt->class[0] == 0)
        return 0;

    tokens[tokens_num++] = pt->class;

    if (pt->ident[0] != 0) {
        sstrncpy(buffer, pt->ident, sizeof(buffer));
        if (varnish_tokenize(buffer, tokens, STATIC_ARRAY_SIZE(tokens) - 1, &tokens_num) != 0) {
            PLUGIN_DEBUG("Cannot parse '%s'", pt->ident);
            return 0;
        }
    }

    tokens[tokens_num++] = pt->name;
#endif

    char mname[256];
    int size = ssnprintf(mname, sizeof(mname), "%s.%s", tokens[0], tokens[tokens_num-1]);
    if (size >= (int)sizeof(mname)) {
        PLUGIN_ERROR("overflow in the concatenation \"%s.%s\"", tokens[0], tokens[tokens_num-1]);
        /* Ignore only this counter, a non zero return value stops the iteration. */
        return 0;
    }

    const struct varnish_stats_metric *vsh_metric = varnish_stats_get_key (mname, strlen(mname));
    if (unlikely(vsh_metric == NULL))
        return 0;

    if (!(conf->flags & vsh_metric->flag))
        return 0;

    metric_family_t *fam = &(conf->fams[vsh_metric->fam]);

#if defined(HAVE_VARNISH_V6) || defined(HAVE_VARNISH_V5)
    if (!varnish_check_fmt(conf, pt, vsh_metric->fam, fam))
        return 0;
    if (!varnish_check_sem(conf, pt, vsh_metric->fam, fam))
        return 0;
#endif

    /* special cases */
    if ((tokens_num >= 7) && (strcmp(tokens[0], "VBE") == 0) && (strcmp(tokens[2], "goto") == 0)) {
        tokens[2] = tokens[4];
        tokens[3] = tokens[5];
    } else if ((tokens_num >= 4) && (strcmp(tokens[0], "LCK") == 0)) {
        const char *swap = tokens[1];
        tokens[1] = tokens[2];
        tokens[2] = swap;
    }

    uint64_t val = *(const volatile uint64_t *)pt->ptr;

    metric_t m = {0};

    if (vsh_metric->fam == FAM_VARNISH_VBE_UP) {
        m.value = VALUE_GAUGE(val & 1);
    } else {
        if (fam->type == METRIC_TYPE_GAUGE) {
            m.value = VALUE_GAUGE(val);
        } else if (fam->type == METRIC_TYPE_COUNTER) {
            m.value = VALUE_COUNTER(val);
        } else {
            return 0;
        }
    }

    int status = label_set_clone(&m.label, conf->labels);
    if (status != 0) {
        metric_reset(&m, fam->type);
        return 0;
    }

    if (vsh_metric->lkey != NULL)
        status |= metric_label_set(&m, vsh_metric->lkey, vsh_metric->lvalue);
    if ((vsh_metric->tag1 != NULL) && (tokens_num > 2))
        status |= metric_label_set(&m, vsh_metric->tag1, tokens[1]);
    if ((vsh_metric->tag2 != NULL) && (tokens_num > 3))
        status |= metric_label_set(&m, vsh_metric->tag2, tokens[2]);
    if ((vsh_metric->tag3 != NULL) && (tokens_num > 4))
        status |= metric_label_set(&m, vsh_metric->tag3, tokens[3]);

    if (status == 0)
        metric_family_metric_append(fam, m);

    metric_reset(&m, fam->type);

    return 0;
}

static int varnish_read_instance(varnish_instance_t *conf)
{
#if defined(HAVE_VARNISH_V3) || defined(HAVE_VARNISH_V4)
    struct VSM_data *vd;
    bool ok;
    const c_varnish_stats_t *stats;
#elif defined(HAVE_VARNISH_V5) || defined(HAVE_VARNISH_V6)
    struct vsm *vd;
    struct vsc *vsc;
    int vsm_status;
#endif

    vd = VSM_New();
    if (vd == NULL) {
        PLUGIN_ERROR("VSM_New() failed.");
        return -1;
    }
#if defined(HAVE_VARNISH_V5) || defined(HAVE_VARNISH_V6)
    vsc = VSC_New();
    if (vsc == NULL) {
        PLUGIN_ERROR("VSC_New() failed.");
        VSM_Destroy(&vd);
        return -1;
    }
#endif
#ifdef HAVE_VARNISH_V3
    VSC_Setup(vd);
#endif

    if (conf->vsh_instance != NULL) {
        int status;

#if defined(HAVE_VARNISH_V3) || defined(HAVE_VARNISH_V4)
        status = VSM_n_Arg(vd, conf->vsh_instance);
#elif defined(HAVE_VARNISH_V5) || defined(HAVE_VARNISH_V6)
        status = VSM_Arg(vd, 'n', conf->vsh_instance);
#endif

        if (unlikely(status < 0)) {
#if defined(HAVE_VARNISH_V3) || defined(HAVE_VARNISH_V4)
            VSM_Delete(vd);
#elif defined(HAVE_VARNISH_V5) || defined(HAVE_VARNISH_V6)
            VSC_Destroy(&vsc, vd);
            VSM_Destroy(&vd);
#endif
            PLUGIN_ERROR("VSM_Arg (\"%s\") failed with status %i.", conf->vsh_instance, status);
            return -1;
        }
    }

#ifdef HAVE_VARNISH_V3
    ok = (VSC_Open(vd, /* diag = */ 1) == 0);
#elif defined(HAVE_VARNISH_V4)
    ok = (VSM_Open(vd) == 0);
#endif
#if defined(HAVE_VARNISH_V3) || defined(HAVE_VARNISH_V4)
    if (unlikely(!ok)) {
        VSM_Delete(vd);
        PLUGIN_ERROR("Unable to open connection.");
        return -1;
    }
#endif

#ifdef HAVE_VARNISH_V3
    stats = VSC_Main(vd);
#elif defined(HAVE_VARNISH_V4)
    stats = VSC_Main(vd, NULL);
#endif
#if defined(HAVE_VARNISH_V3) || defined(HAVE_VARNISH_V4)
    if (unlikely(!stats)) {
        VSM_Delete(vd);
        PLUGIN_ERROR("Unable to get statistics.");
        return -1;
    }
#endif

#if defined(HAVE_VARNISH_V5) || defined(HAVE_VARNISH_V6)
    VSM_Arg(vd, 't', "0");

    if (unlikely(VSM_Attach(vd, -1))) {
        PLUGIN_ERROR("Cannot attach to varnish. %s", VSM_Error(vd));
        VSC_Destroy(&vsc, vd);
        VSM_Destroy(&vd);
        return -1;
    }

    vsm_status = VSM_Status(vd);
    if (unlikely(!(vsm_status & VSM_MGT_RUNNING))) {
        PLUGIN_ERROR("Unable to get statistics.");
        VSC_Destroy(&vsc, vd);
        VSM_Destroy(&vd);
        return -1;
    }
#endif

#ifdef HAVE_VARNISH_V3
    VSC_Iter(vd, varnish_monitor, conf);
#elif defined(HAVE_VARNISH_V4)
    VSC_Iter(vd, NULL, varnish_monitor, conf);
#elif defined(HAVE_VARNISH_V5) || defined(HAVE_VARNISH_V6)
    VSC_Iter(vsc, vd, varnish_monitor, conf);
#endif

#if defined(HAVE_VARNISH_V3) || defined(HAVE_VARNISH_V4)
    VSM_Delete(vd);
#elif defined(HAVE_VARNISH_V5) || defined(HAVE_VARNISH_V6)
    VSC_Destroy(&vsc, vd);
    VSM_Destroy(&vd);
#endif

    return 0;
}

static int varnish_read(user_data_t *ud)
{
    if (unlikely((ud == NULL) || (ud->data == NULL)))
        return EINVAL;

    varnish_instance_t *conf = ud->data;

    int status = varnish_read_instance(conf);

    metric_family_append(&conf->fams[FAM_VARNISH_UP],
                         VALUE_GAUGE(status == 0 ? 1 : 0), &conf->labels, NULL);

    plugin_dispatch_metric_family_array_filtered(conf->fams, FAM_VARNISH_MAX, conf->filter, 0);
    return 0;
}

static void varnish_config_free(void *ptr)
{
    varnish_instance_t *conf = ptr;

    if (conf == NULL)
        return;

    if (conf->instance != NULL)
        free(conf->instance);
    if (conf->vsh_instance != NULL)
        free(conf->vsh_instance);

    label_set_reset(&conf->labels);
    plugin_filter_free(conf->filter);

    free(conf);
}

static int varnish_config_instance(const config_item_t *ci)
{
    varnish_instance_t *conf = calloc(1, sizeof(*conf));
    if (conf == NULL) {
        PLUGIN_ERROR("calloc failed: %s.", STRERRNO);
        return -1;
    }
    conf->instance = NULL;

    memcpy(conf->fams, fams, FAM_VARNISH_MAX * sizeof(conf->fams[0]));

    int status = cf_util_get_string(ci, &conf->instance);
    if (status != 0) {
        PLUGIN_ERROR("Missing instance name.");
        free(conf);
        return -1;
    }

    conf->flags = COLLECT_BACKEND | COLLECT_CACHE | COLLECT_CONNECTIONS | COLLECT_SHM;

    plugin_interval_t interval = {0};
    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("vsh-instance", child->key) == 0) {
            status = cf_util_get_string(child, &conf->vsh_instance);
        } else if (strcasecmp("interval", child->key) == 0) {
            status = cf_util_get_interval(child, &interval);
        } else if (strcasecmp("label", child->key) == 0) {
            status = cf_util_get_label(child, &conf->labels);
        } else if (strcasecmp("collect", child->key) == 0) {
            status = cf_util_get_flags(child, cvarnish_flags, cvarnish_flags_size, &conf->flags);
        } else if (strcasecmp("filter", child->key) == 0) {
            status = plugin_filter_configure(child, &conf->filter);
        } else {
            PLUGIN_ERROR("Option '%s' in %s:%d is not allowed.",
                          child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0) {
        varnish_config_free(conf);
        return status;
    }

    if (conf->vsh_instance != NULL) {
        if (strcmp("localhost", conf->vsh_instance) == 0) {
            free(conf->vsh_instance);
            conf->vsh_instance = NULL;
        }
    }

    status = label_set_add(&conf->labels, true, "instance", conf->instance);
    if (status != 0) {
        varnish_config_free(conf);
        return -1;
    }

    return plugin_register_complex_read("varnish", conf->instance, varnish_read, &interval,
                                        &(user_data_t){.data=conf, .free_func=varnish_config_free});
}

static int varnish_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("instance", child->key) == 0) {
            status = varnish_config_instance(child);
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

void module_register(void)
{
    plugin_register_config("varnish", varnish_config);
}
