// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#define _GNU_SOURCE

#include "ncollectd.h"
#include "globals.h"
#include "configfile.h"
#include "plugin_internal.h"
#include "notify_rules.h"
#include "libutils/common.h"
#include "libutils/time.h"
#include "libutils/strbuf.h"
#include "libutils/avltree.h"
#include "libutils/heap.h"
#include "libutils/config.h"
#include "libmetric/metric_match.h"
#include "libmql/mql.h"
#include "libmql/util.h"
#include "libmdb/mdb.h"
#include "libmustache/mustache.h"
#include "libxson/render.h"

#include <math.h>
#include <pthread.h>
#include <stdint.h>

extern mdb_t *mdb;

enum {
    NR_WARNING = 0,
    NR_FAILURE = 1,
    NR_LEVELS  = 2
};

typedef enum {
    NR_MISSING_OK,
    NR_MISSING_KEEP,
    NR_MISSING_WARNING,
    NR_MISSING_FAILURE
} nr_missing_t;

typedef enum {
    NR_ERROR_KEEP,
    NR_ERROR_WARNING,
    NR_ERROR_FAILURE
} nr_error_t;

typedef enum {
    NR_INACTIVE,
    NR_PENDING,
    NR_FIRING
} nr_state_t;

#define NR_THREADS_DEFAULT 1

#define NR_MISSING_EXPIRE_DEFAULT TIME_T_TO_CDTIME_T_STATIC(86400)

/* A level of a rule: the thresholds of the severity "warning" or "failure".
 * In the configuration "set" means that the block is present, in the
 * effective parameters that the level is enabled. */
typedef struct {
    bool set;
    bool disable;
    bool always;     /* rule without thresholds: every series returned fulfills it */
    bool has_above;
    bool has_below;
    bool has_for;
    double above;
    double below;
    double hysteresis;
    cdtime_t for_time;
} nr_level_t;

/* The value of a label or annotation: a mustache template, or only the text
 * if it has no tags. */
typedef struct {
    char *name;
    char *text;
    mustache_template_t *tmpl;
} nr_template_t;

/* The options as they are written in a rule (the defaults) or in a "match"
 * block (a case). */
typedef struct {
    nr_level_t level[NR_LEVELS];
    bool has_for;
    bool has_keep_firing_for;
    bool has_refresh;
    bool has_severity;
    bool has_disable;
    bool has_on_missing;
    bool has_missing_after;
    bool has_missing_expire;
    cdtime_t for_time;
    cdtime_t keep_firing_for;
    cdtime_t refresh;
    cdtime_t missing_after;
    cdtime_t missing_expire;
    severity_t severity;
    bool disable;
    nr_missing_t on_missing;
    nr_template_t *labels;
    size_t labels_num;
    nr_template_t *annotations;
    size_t annotations_num;
} nr_params_t;

/* The options that apply to an instance: the ones of its case over the
 * defaults of the rule. */
typedef struct {
    bool disable;
    nr_level_t level[NR_LEVELS];
    cdtime_t keep_firing_for;
    cdtime_t refresh;
    cdtime_t missing_after;
    cdtime_t missing_expire;
    nr_missing_t on_missing;
    const nr_template_t **labels;
    size_t labels_num;
    const nr_template_t **annotations;
    size_t annotations_num;
} nr_effective_t;

typedef struct {
    char *file;
    int lineno;
    char *selector;     /* the text of the match */
    bool override;      /* it is in an "override" block, not in the rule */
    metric_match_t match;
    nr_params_t params;
    nr_effective_t eff;
} nr_case_t;

typedef struct nr_override_s {
    char *rule;
    char *file;
    int lineno;
    nr_case_t **cases;
    size_t cases_num;
    struct nr_override_s *next;
} nr_override_t;

typedef struct {
    nr_state_t state;
    cdtime_t since;      /* when it started to be pending */
    cdtime_t last_true;  /* last evaluation where the condition was true */
    double threshold;    /* the threshold that was crossed */
} nr_level_state_t;

typedef struct {
    char *key;
    label_set_t labels;
    const nr_case_t *match;   /* the case of the series, NULL for the defaults of the rule */
    const nr_effective_t *eff;
    nr_level_state_t level[NR_LEVELS];
    severity_t notified;
    cdtime_t last_notify;
    cdtime_t last_seen;
    uint64_t gen;
    double value;
} nr_instance_t;

struct nr_group_s;

typedef struct nr_rule_s {
    /* The state of the rule (instances, times and stats) is written by the
     * thread that evaluates it and read by the ones that report it. */
    pthread_mutex_t lock;
    char *name;
    char *expr;
    mql_node_t *root;
    bool has_levels;
    /* as they are configured: 0 or not set to use the ones of the group */
    cdtime_t cf_interval;
    cdtime_t cf_step;
    cdtime_t cf_start_delay;
    bool has_start_delay;
    /* the ones that are used */
    cdtime_t interval;
    cdtime_t step;
    cdtime_t start_delay;
    cdtime_t next_eval;     /* it is the key of the heap: only changes out of it */
    size_t order;           /* the position in the configuration */
    nr_params_t params;
    nr_effective_t eff;
    nr_error_t on_error;
    nr_case_t **cases;      /* the "match" blocks of the rule */
    size_t cases_num;
    nr_case_t **search;     /* all the cases in the order they are tried */
    size_t search_num;
    c_avl_tree_t *instances;
    uint64_t gen;
    severity_t error_notified;
    cdtime_t last_eval;
    char last_error[256];   /* the error of the last evaluation, empty if it had none */
    /* stats */
    uint64_t stat_evaluations;
    uint64_t stat_failures;
    cdtime_t stat_time;
    uint64_t stat_state[NR_LEVELS];
    struct nr_group_s *group;
    struct nr_rule_s *next;
} nr_rule_t;

typedef struct nr_group_s {
    char *name;
    /* the defaults of the rules of the group */
    cdtime_t interval;
    cdtime_t step;
    cdtime_t start_delay;
    bool has_start_delay;
    nr_template_t *labels;
    size_t labels_num;
    nr_rule_t *rules;
    nr_rule_t *rules_tail;
    struct nr_group_s *next;
} nr_group_t;

static nr_group_t *nr_groups;
static nr_group_t *nr_groups_tail;
static nr_override_t *nr_overrides;
static nr_override_t *nr_overrides_tail;
static bool nr_finalized;

static notify_rules_dispatch_cb nr_dispatch_cb;

/* The list of groups and rules, for the threads that report their state while
 * the daemon stops. It is taken before the lock of a rule. The threads that
 * evaluate the rules do not need it: they finish before the rules are freed. */
static pthread_mutex_t nr_rules_lock = PTHREAD_MUTEX_INITIALIZER;

/* The rules of all the groups ordered by the time of their next evaluation,
 * except the ones that are being evaluated. The rules belong to their group. */
static c_heap_t *nr_heap;

/* The threads look at the heap with this lock */
static pthread_mutex_t nr_thread_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t nr_thread_cond = PTHREAD_COND_INITIALIZER;
static pthread_t *nr_threads;
static size_t nr_threads_num;
static bool nr_thread_loop;

typedef struct {
    const char *name;
    const char *value;
} nr_var_t;

enum {
    NR_VAR_VALUE,
    NR_VAR_THRESHOLD,
    NR_VAR_SEVERITY,
    NR_VAR_RULE,
    NR_VAR_GROUP,
    NR_VAR_REASON,
    NR_VAR_MAX
};

/* The data of a template. The nodes that mustache sees are: the context
 * itself (the root), labels_node (the labels of the series, "labels.name"),
 * a variable or a label of the series. */
typedef struct {
    char root_node;   /* the first member: the address of the context is the root */
    char labels_node;
    label_set_t *labels;
    nr_var_t vars[NR_VAR_MAX];
} nr_tmpl_ctx_t;

static bool nr_tmpl_is_var(nr_tmpl_ctx_t *ctx, void *node)
{
    uintptr_t ptr = (uintptr_t)node;
    return (ptr >= (uintptr_t)&ctx->vars[0]) && (ptr < (uintptr_t)&ctx->vars[NR_VAR_MAX]);
}

static bool nr_tmpl_is_container(nr_tmpl_ctx_t *ctx, void *node)
{
    return (node == (void *)ctx) || (node == (void *)&ctx->labels_node);
}

static const char *nr_tmpl_node_value(nr_tmpl_ctx_t *ctx, void *node)
{
    if (nr_tmpl_is_container(ctx, node))
        return NULL;
    if (nr_tmpl_is_var(ctx, node))
        return ((nr_var_t *)node)->value;
    return ((label_pair_t *)node)->value;
}

static void *nr_tmpl_label(nr_tmpl_ctx_t *ctx, const char *name, size_t size)
{
    if (ctx->labels == NULL)
        return NULL;

    for (size_t i = 0; i < ctx->labels->num; i++) {
        label_pair_t *pair = &ctx->labels->ptr[i];
        if ((strlen(pair->name) == size) && (strncmp(pair->name, name, size) == 0))
            return pair;
    }

    return NULL;
}

static int nr_tmpl_dump(void *node, int (*out_fn)(const char *, size_t, void *),
                        void *renderer_data, void *provider_data)
{
    const char *value = nr_tmpl_node_value(provider_data, node);
    if (value == NULL)
        return 0;
    return out_fn(value, strlen(value), renderer_data);
}

static void *nr_tmpl_get_root(void *provider_data)
{
    return provider_data;
}

static void *nr_tmpl_get_child_by_name(void *node, const char *name, size_t size,
                                       void *provider_data)
{
    nr_tmpl_ctx_t *ctx = provider_data;

    if (node == (void *)&ctx->labels_node)
        return nr_tmpl_label(ctx, name, size);

    if (node != (void *)ctx)
        return NULL;

    for (size_t i = 0; i < NR_VAR_MAX; i++) {
        if ((ctx->vars[i].value != NULL) && (strlen(ctx->vars[i].name) == size) &&
            (strncmp(ctx->vars[i].name, name, size) == 0))
            return &ctx->vars[i];
    }

    if ((size == strlen("labels")) && (strncmp(name, "labels", size) == 0))
        return &ctx->labels_node;

    return nr_tmpl_label(ctx, name, size);
}

static void *nr_tmpl_get_child_by_index(void *node, unsigned index, void *provider_data)
{
    nr_tmpl_ctx_t *ctx = provider_data;

    if (index != 0)
        return NULL;

    if (nr_tmpl_is_container(ctx, node))
        return node;

    /* an empty value is false in a section */
    const char *value = nr_tmpl_node_value(ctx, node);
    if ((value == NULL) || (value[0] == '\0'))
        return NULL;

    return node;
}

static mustache_template_t *nr_tmpl_get_partial(__attribute__((unused)) const char *name,
                                                __attribute__((unused)) size_t size,
                                                __attribute__((unused)) void *provider_data)
{
    return NULL;
}

static int nr_tmpl_out(const char *output, size_t size, void *renderer_data)
{
    return strbuf_putstrn(renderer_data, output, size);
}

static const mustache_dataprovider_t nr_tmpl_provider = {
    .dump = nr_tmpl_dump,
    .get_root = nr_tmpl_get_root,
    .get_child_by_name = nr_tmpl_get_child_by_name,
    .get_child_by_index = nr_tmpl_get_child_by_index,
    .get_partial = nr_tmpl_get_partial,
};

static const mustache_renderer_t nr_tmpl_renderer = {
    .out_verbatim = nr_tmpl_out,
    .out_escaped = nr_tmpl_out,
};

/* Returns the value of the template: the text itself or the buffer. */
static const char *nr_template_render(const nr_template_t *tmpl, nr_tmpl_ctx_t *ctx,
                                      strbuf_t *buf)
{
    if (tmpl->tmpl == NULL)
        return tmpl->text;

    strbuf_reset(buf);

    int status = mustache_process(tmpl->tmpl, &nr_tmpl_renderer, buf, &nr_tmpl_provider, ctx);
    if (status != 0) {
        ERROR("Failed to render the template of '%s'.", tmpl->name);
        return NULL;
    }

    return buf->ptr != NULL ? buf->ptr : "";
}

static void nr_template_parse_error(__attribute__((unused)) int err_code, const char *msg,
                                    __attribute__((unused)) unsigned line, unsigned column,
                                    void *parser_data)
{
    const config_item_t *ci = parser_data;
    ERROR("Invalid template in the '%s' option in %s:%d: %s (column %u).",
          ci->key, cf_get_file(ci), cf_get_lineno(ci), msg, column);
}

static void nr_template_reset(nr_template_t *tmpl)
{
    free(tmpl->name);
    free(tmpl->text);

    if (tmpl->tmpl != NULL)
        mustache_release(tmpl->tmpl);

    memset(tmpl, 0, sizeof(*tmpl));
}

static void nr_templates_free(nr_template_t *list, size_t num)
{
    for (size_t i = 0; i < num; i++) {
        nr_template_reset(&list[i]);
    }

    free(list);
}

/* "label name value" or "annotation name value" */
static int nr_config_template(const config_item_t *ci, nr_template_t **list, size_t *num)
{
    if ((ci->values_num != 2) || (ci->values[0].type != CONFIG_TYPE_STRING) ||
                                 (ci->values[1].type != CONFIG_TYPE_STRING)) {
        ERROR("The '%s' option in %s:%d requires exactly two string arguments.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    const char *name = ci->values[0].value.string;
    const char *text = ci->values[1].value.string;

    nr_template_t tmpl = {0};

    if (strstr(text, "{{") != NULL) {
        mustache_parser_t parser = { .parse_error = nr_template_parse_error };
        union { const config_item_t *cptr; void *ptr; } data = { .cptr = ci };
        tmpl.tmpl = mustache_compile(text, strlen(text), &parser, data.ptr, 0);
        if (tmpl.tmpl == NULL)
            return -1;
    }

    tmpl.name = strdup(name);
    tmpl.text = strdup(text);
    if ((tmpl.name == NULL) || (tmpl.text == NULL)) {
        ERROR("strdup failed.");
        nr_template_reset(&tmpl);
        return -1;
    }

    for (size_t i = 0; i < *num; i++) {
        if (strcmp((*list)[i].name, name) == 0) {
            nr_template_reset(&(*list)[i]);
            (*list)[i] = tmpl;
            return 0;
        }
    }

    nr_template_t *tmp = realloc(*list, sizeof(**list) * (*num + 1));
    if (tmp == NULL) {
        ERROR("realloc failed.");
        nr_template_reset(&tmpl);
        return -1;
    }

    *list = tmp;
    (*list)[*num] = tmpl;
    (*num)++;

    return 0;
}

static void nr_params_reset(nr_params_t *params)
{
    nr_templates_free(params->labels, params->labels_num);
    nr_templates_free(params->annotations, params->annotations_num);
    memset(params, 0, sizeof(*params));
}

static void nr_effective_reset(nr_effective_t *eff)
{
    free(eff->labels);
    free(eff->annotations);
    memset(eff, 0, sizeof(*eff));
}

static void nr_case_free(nr_case_t *c)
{
    if (c == NULL)
        return;

    free(c->file);
    free(c->selector);
    metric_match_reset(&c->match);
    nr_params_reset(&c->params);
    nr_effective_reset(&c->eff);
    free(c);
}

static void nr_cases_free(nr_case_t **cases, size_t num)
{
    for (size_t i = 0; i < num; i++) {
        nr_case_free(cases[i]);
    }

    free(cases);
}

static void nr_override_free(nr_override_t *override)
{
    if (override == NULL)
        return;

    free(override->rule);
    free(override->file);
    nr_cases_free(override->cases, override->cases_num);
    free(override);
}

static void nr_instance_free(nr_instance_t *inst)
{
    if (inst == NULL)
        return;

    free(inst->key);
    label_set_reset(&inst->labels);
    free(inst);
}

static void nr_rule_free(nr_rule_t *rule)
{
    if (rule == NULL)
        return;

    if (rule->instances != NULL) {
        void *key = NULL;
        void *value = NULL;
        while (c_avl_pick(rule->instances, &key, &value) == 0) {
            nr_instance_free(value);
        }
        c_avl_destroy(rule->instances);
    }

    free(rule->name);
    free(rule->expr);
    if (rule->root != NULL)
        mql_node_free(rule->root);
    nr_params_reset(&rule->params);
    nr_effective_reset(&rule->eff);
    nr_cases_free(rule->cases, rule->cases_num);
    free(rule->search);
    pthread_mutex_destroy(&rule->lock);
    free(rule);
}

static nr_rule_t *nr_rule_find(const char *name)
{
    for (nr_group_t *group = nr_groups; group != NULL; group = group->next) {
        for (nr_rule_t *rule = group->rules; rule != NULL; rule = rule->next) {
            if (strcmp(rule->name, name) == 0)
                return rule;
        }
    }

    return NULL;
}

void notify_rules_free(void)
{
    c_heap_destroy(nr_heap);
    nr_heap = NULL;

    nr_group_t *group = nr_groups;
    while (group != NULL) {
        nr_group_t *next_group = group->next;

        nr_rule_t *rule = group->rules;
        while (rule != NULL) {
            nr_rule_t *next_rule = rule->next;
            nr_rule_free(rule);
            rule = next_rule;
        }

        free(group->name);
        nr_templates_free(group->labels, group->labels_num);
        free(group);

        group = next_group;
    }
    nr_groups = NULL;
    nr_groups_tail = NULL;

    nr_override_t *override = nr_overrides;
    while (override != NULL) {
        nr_override_t *next = override->next;
        nr_override_free(override);
        override = next;
    }
    nr_overrides = NULL;
    nr_overrides_tail = NULL;

    nr_finalized = false;
}

/* Append the templates to the list: one with the same name replaces the
 * previous one. */
static int nr_effective_templates(const nr_template_t ***list, size_t *num,
                                  const nr_template_t *templates, size_t templates_num)
{
    for (size_t i = 0; i < templates_num; i++) {
        bool found = false;
        for (size_t j = 0; j < *num; j++) {
            if (strcmp((*list)[j]->name, templates[i].name) == 0) {
                (*list)[j] = &templates[i];
                found = true;
                break;
            }
        }
        if (found)
            continue;

        const nr_template_t **tmp = realloc(*list, sizeof(**list) * (*num + 1));
        if (tmp == NULL) {
            ERROR("realloc failed.");
            return -1;
        }
        *list = tmp;
        (*list)[*num] = &templates[i];
        (*num)++;
    }

    return 0;
}

/* The effective options of a case of the rule, or of the rule itself
 * (its defaults) if the parameters of the case are NULL. */
static int nr_effective_build(nr_effective_t *eff, const nr_rule_t *rule,
                              const nr_params_t *cp)
{
    const nr_params_t *rp = &rule->params;

    nr_effective_reset(eff);

#define NR_PARAM(has, field, def) \
    (((cp != NULL) && cp->has) ? cp->field : (rp->has ? rp->field : (def)))

    eff->disable = NR_PARAM(has_disable, disable, false);
    eff->keep_firing_for = NR_PARAM(has_keep_firing_for, keep_firing_for, (cdtime_t)0);
    eff->refresh = NR_PARAM(has_refresh, refresh, (cdtime_t)0);
    eff->on_missing = NR_PARAM(has_on_missing, on_missing, NR_MISSING_OK);
    eff->missing_after = NR_PARAM(has_missing_after, missing_after, (cdtime_t)0);
    eff->missing_expire = NR_PARAM(has_missing_expire, missing_expire,
                                   NR_MISSING_EXPIRE_DEFAULT);
    cdtime_t for_time = NR_PARAM(has_for, for_time, (cdtime_t)0);
    severity_t severity = NR_PARAM(has_severity, severity, NOTIF_FAILURE);

#undef NR_PARAM

    if (rule->has_levels) {
        for (size_t i = 0; i < NR_LEVELS; i++) {
            const nr_level_t *level = &rp->level[i];
            if ((cp != NULL) && cp->level[i].set)
                level = &cp->level[i];

            eff->level[i] = *level;
            eff->level[i].set = level->set && !level->disable;
            if (!level->has_for)
                eff->level[i].for_time = for_time;
        }
    } else {
        size_t n = severity == NOTIF_WARNING ? NR_WARNING : NR_FAILURE;
        eff->level[n].set = true;
        eff->level[n].always = true;
        eff->level[n].for_time = for_time;
    }

    int status = nr_effective_templates(&eff->labels, &eff->labels_num,
                                        rule->group->labels, rule->group->labels_num);
    status |= nr_effective_templates(&eff->labels, &eff->labels_num,
                                     rp->labels, rp->labels_num);
    status |= nr_effective_templates(&eff->annotations, &eff->annotations_num,
                                     rp->annotations, rp->annotations_num);
    if (cp != NULL) {
        status |= nr_effective_templates(&eff->labels, &eff->labels_num,
                                         cp->labels, cp->labels_num);
        status |= nr_effective_templates(&eff->annotations, &eff->annotations_num,
                                         cp->annotations, cp->annotations_num);
    }

    return status != 0 ? -1 : 0;
}

static int nr_case_check(const nr_rule_t *rule, const nr_case_t *c)
{
    const nr_params_t *cp = &c->params;

    if (rule->has_levels) {
        if (cp->has_severity) {
            ERROR("The 'match' block in %s:%d cannot set 'severity': "
                  "the rule '%s' has 'warning' or 'failure' blocks.",
                  c->file, c->lineno, rule->name);
            return -1;
        }
    } else {
        if (cp->level[NR_WARNING].set || cp->level[NR_FAILURE].set) {
            ERROR("The 'match' block in %s:%d cannot have 'warning' or 'failure' blocks: "
                  "the rule '%s' has its condition in the 'expr'.",
                  c->file, c->lineno, rule->name);
            return -1;
        }
        if (cp->has_on_missing || cp->has_missing_after || cp->has_missing_expire) {
            ERROR("The 'match' block in %s:%d cannot set 'on-missing', 'missing-after' "
                  "or 'missing-expire': the rule '%s' has its condition in the 'expr'.",
                  c->file, c->lineno, rule->name);
            return -1;
        }
    }

    return 0;
}

/* The rules are evaluated in the order of their time, and the ones with the same
 * time in the order of the configuration. */
static int nr_rule_compare(const void *arg0, const void *arg1)
{
    const nr_rule_t *rule0 = arg0;
    const nr_rule_t *rule1 = arg1;

    if (rule0->next_eval != rule1->next_eval)
        return rule0->next_eval < rule1->next_eval ? -1 : 1;
    if (rule0->order != rule1->order)
        return rule0->order < rule1->order ? -1 : 1;
    return 0;
}

int notify_rules_finalize(cdtime_t default_interval)
{
    if (nr_finalized)
        return 0;

    for (nr_override_t *override = nr_overrides; override != NULL; override = override->next) {
        if (nr_rule_find(override->rule) == NULL) {
            ERROR("The 'override' block in %s:%d is for the rule '%s', that does not exist.",
                  override->file, override->lineno, override->rule);
            return -1;
        }
    }

    for (nr_group_t *group = nr_groups; group != NULL; group = group->next) {
        for (nr_rule_t *rule = group->rules; rule != NULL; rule = rule->next) {
            /* The options that the rule does not set are the ones of its group */
            rule->interval = rule->cf_interval;
            if (rule->interval == 0)
                rule->interval = group->interval;
            if (rule->interval == 0)
                rule->interval = default_interval;
            if (rule->interval == 0)
                rule->interval = TIME_T_TO_CDTIME_T(10);

            /* The selectors without range read the samples of the last step:
               with two intervals a sample that arrives a bit late is not lost.
               The step of the group is only for the rules with its interval. */
            rule->step = rule->cf_step;
            if ((rule->step == 0) && (rule->cf_interval == 0))
                rule->step = group->step;
            if (rule->step == 0)
                rule->step = 2 * rule->interval;

            /* The first evaluation is after one interval, when the metrics
               have been read, if there is no delay configured. */
            if (rule->has_start_delay)
                rule->start_delay = rule->cf_start_delay;
            else if (group->has_start_delay)
                rule->start_delay = group->start_delay;
            else
                rule->start_delay = rule->interval;

            free(rule->search);
            rule->search = NULL;
            rule->search_num = 0;

            /* The cases are tried in this order: the ones of the overrides,
               the last override first, and then the ones of the rule. */
            size_t num = rule->cases_num;
            for (nr_override_t *o = nr_overrides; o != NULL; o = o->next) {
                if (strcmp(o->rule, rule->name) == 0)
                    num += o->cases_num;
            }

            if (num > 0) {
                rule->search = calloc(num, sizeof(*rule->search));
                if (rule->search == NULL) {
                    ERROR("calloc failed.");
                    return -1;
                }
            }

            size_t pos = num - rule->cases_num;
            for (size_t i = 0; i < rule->cases_num; i++) {
                rule->search[pos + i] = rule->cases[i];
            }

            for (nr_override_t *o = nr_overrides; o != NULL; o = o->next) {
                if (strcmp(o->rule, rule->name) != 0)
                    continue;
                pos -= o->cases_num;
                for (size_t i = 0; i < o->cases_num; i++) {
                    rule->search[pos + i] = o->cases[i];
                }
            }
            rule->search_num = num;

            if (nr_effective_build(&rule->eff, rule, NULL) != 0)
                return -1;

            for (size_t i = 0; i < rule->search_num; i++) {
                nr_case_t *c = rule->search[i];
                if (nr_case_check(rule, c) != 0)
                    return -1;
                if (nr_effective_build(&c->eff, rule, &c->params) != 0)
                    return -1;
            }
        }
    }

    c_heap_destroy(nr_heap);
    nr_heap = c_heap_create(nr_rule_compare);
    if (nr_heap == NULL) {
        ERROR("c_heap_create failed.");
        return -1;
    }

    size_t order = 0;
    for (nr_group_t *group = nr_groups; group != NULL; group = group->next) {
        for (nr_rule_t *rule = group->rules; rule != NULL; rule = rule->next) {
            rule->order = order++;
            if (c_heap_insert(nr_heap, rule) != 0) {
                ERROR("c_heap_insert failed.");
                return -1;
            }
        }
    }

    nr_finalized = true;

    return 0;
}

static int nr_severity_rank(severity_t severity)
{
    switch (severity) {
    case NOTIF_FAILURE:
        return 2;
    case NOTIF_WARNING:
        return 1;
    default:
        return 0;
    }
}

static const char *nr_severity_name(severity_t severity)
{
    switch (severity) {
    case NOTIF_FAILURE:
        return "failure";
    case NOTIF_WARNING:
        return "warning";
    default:
        return "ok";
    }
}

/* Send the notification of an instance of the rule, or of the rule itself
 * (an error of its evaluation) if the instance is NULL. */
static void nr_notify(nr_rule_t *rule, nr_instance_t *inst, const nr_effective_t *eff,
                      severity_t severity, cdtime_t now, const char *reason,
                      const char *message)
{
    notification_t n = {
        .severity = severity,
        .time = now,
    };

    n.name = strdup(rule->name);
    if (n.name == NULL) {
        ERROR("strdup failed.");
        return;
    }

    char value[64] = "";
    char threshold[64] = "";

    nr_tmpl_ctx_t ctx = {
        .vars = {
            [NR_VAR_VALUE]     = { .name = "value"     },
            [NR_VAR_THRESHOLD] = { .name = "threshold" },
            [NR_VAR_SEVERITY]  = { .name = "severity", .value = nr_severity_name(severity) },
            [NR_VAR_RULE]      = { .name = "rule",     .value = rule->name                 },
            [NR_VAR_GROUP]     = { .name = "group",    .value = rule->group->name          },
            [NR_VAR_REASON]    = { .name = "reason",   .value = reason                     },
        },
    };

    if (inst != NULL) {
        ctx.labels = &inst->labels;
        label_set_clone(&n.label, inst->labels);

        ssnprintf(value, sizeof(value), "%.6g", inst->value);
        ctx.vars[NR_VAR_VALUE].value = value;

        double thr = NAN;
        if (inst->level[NR_FAILURE].state == NR_FIRING)
            thr = inst->level[NR_FAILURE].threshold;
        else if (inst->level[NR_WARNING].state == NR_FIRING)
            thr = inst->level[NR_WARNING].threshold;

        if (!isnan(thr)) {
            ssnprintf(threshold, sizeof(threshold), "%.6g", thr);
            ctx.vars[NR_VAR_THRESHOLD].value = threshold;
        }
    }

    strbuf_t buf = STRBUF_CREATE;

    for (size_t i = 0; i < eff->labels_num; i++) {
        const char *str = nr_template_render(eff->labels[i], &ctx, &buf);
        if (str != NULL)
            notification_label_set(&n, eff->labels[i]->name, str);
    }

    if (inst != NULL)
        notification_annotation_set(&n, "value", value);
    if (reason != NULL)
        notification_annotation_set(&n, "reason", reason);
    if (message != NULL)
        notification_annotation_set(&n, "message", message);

    for (size_t i = 0; i < eff->annotations_num; i++) {
        const char *str = nr_template_render(eff->annotations[i], &ctx, &buf);
        if (str != NULL)
            notification_annotation_set(&n, eff->annotations[i]->name, str);
    }

    strbuf_destroy(&buf);

    if (nr_dispatch_cb != NULL)
        nr_dispatch_cb(&n);
    else
        plugin_dispatch_notification(&n);

    notification_reset(&n);
}

/* The level is fulfilled by the value. A level that is firing has the margin
 * of its hysteresis to stop being fulfilled. */
static bool nr_level_cond(const nr_level_t *level, double value, bool firing,
                          double *threshold)
{
    if (level->always) {
        *threshold = NAN;
        return true;
    }

    double hysteresis = firing ? level->hysteresis : 0.0;

    if (level->has_above && (value > (level->above - hysteresis))) {
        *threshold = level->above;
        return true;
    }

    if (level->has_below && (value < (level->below + hysteresis))) {
        *threshold = level->below;
        return true;
    }

    return false;
}

static void nr_level_update(nr_level_state_t *state, const nr_level_t *level, bool cond,
                            double threshold, cdtime_t now, cdtime_t keep_firing_for)
{
    if (!level->set) {
        state->state = NR_INACTIVE;
        return;
    }

    if (cond) {
        state->last_true = now;
        state->threshold = threshold;
        if (state->state == NR_INACTIVE) {
            state->state = NR_PENDING;
            state->since = now;
        }
        if ((state->state == NR_PENDING) && ((now - state->since) >= level->for_time))
            state->state = NR_FIRING;
    } else {
        if (state->state == NR_PENDING) {
            state->state = NR_INACTIVE;
        } else if ((state->state == NR_FIRING) && ((now - state->last_true) >= keep_firing_for)) {
            state->state = NR_INACTIVE;
        }
    }
}

static severity_t nr_instance_severity(const nr_instance_t *inst)
{
    if (inst->level[NR_FAILURE].state == NR_FIRING)
        return NOTIF_FAILURE;
    if (inst->level[NR_WARNING].state == NR_FIRING)
        return NOTIF_WARNING;
    return NOTIF_OKAY;
}

static bool nr_instance_inactive(const nr_instance_t *inst)
{
    return (inst->level[NR_FAILURE].state == NR_INACTIVE) &&
           (inst->level[NR_WARNING].state == NR_INACTIVE);
}

/* Notify the severity of the instance if it has changed, or if it is time to
 * repeat it. */
static void nr_instance_notify(nr_rule_t *rule, nr_instance_t *inst, severity_t severity,
                               cdtime_t now, const char *reason)
{
    bool notify = false;

    if (severity != inst->notified) {
        notify = true;
    } else if ((severity != NOTIF_OKAY) && (inst->eff->refresh > 0) &&
               ((now - inst->last_notify) >= inst->eff->refresh)) {
        notify = true;
    }

    if (!notify)
        return;

    nr_notify(rule, inst, inst->eff, severity, now, reason, NULL);
    inst->notified = severity;
    inst->last_notify = now;
}

/* The first case that matches the series, NULL if none does */
static const nr_case_t *nr_rule_case(nr_rule_t *rule, const char *name,
                                     const label_set_t *labels)
{
    for (size_t i = 0; i < rule->search_num; i++) {
        if (metric_match_cmp(&rule->search[i]->match, name, labels))
            return rule->search[i];
    }

    return NULL;
}

static nr_instance_t *nr_rule_instance(nr_rule_t *rule, const mql_timeseries_t *ts,
                                       strbuf_t *key)
{
    strbuf_reset(key);

    if (ts->name != NULL)
        strbuf_putstr(key, ts->name);

    for (size_t i = 0; i < ts->labels.num; i++) {
        strbuf_putchar(key, '\x1f');
        strbuf_putstr(key, ts->labels.ptr[i].name);
        strbuf_putchar(key, '=');
        strbuf_putstr(key, ts->labels.ptr[i].value);
    }

    const char *skey = key->ptr != NULL ? key->ptr : "";

    void *value = NULL;
    if (c_avl_get(rule->instances, skey, &value) == 0)
        return value;

    nr_instance_t *inst = calloc(1, sizeof(*inst));
    if (inst == NULL) {
        ERROR("calloc failed.");
        return NULL;
    }

    /* The disabled series have an instance too, without state, to report them */
    inst->match = nr_rule_case(rule, ts->name, &ts->labels);
    inst->eff = inst->match != NULL ? &inst->match->eff : &rule->eff;
    inst->notified = NOTIF_OKAY;
    inst->key = strdup(skey);
    if ((inst->key == NULL) || (label_set_clone(&inst->labels, ts->labels) != 0) ||
        (c_avl_insert(rule->instances, inst->key, inst) != 0)) {
        ERROR("Failed to alloc an instance of the rule '%s'.", rule->name);
        nr_instance_free(inst);
        return NULL;
    }

    return inst;
}

/* The series of the instance is not in the result.
 * Returns true if the instance must be removed. */
static bool nr_instance_missing(nr_rule_t *rule, nr_instance_t *inst, cdtime_t now)
{
    const nr_effective_t *eff = inst->eff;

    if (eff->disable)
        return true;

    if (eff->on_missing == NR_MISSING_OK) {
        /* The condition is not fulfilled anymore */
        for (size_t i = 0; i < NR_LEVELS; i++) {
            nr_level_update(&inst->level[i], &eff->level[i], false, NAN, now,
                            eff->keep_firing_for);
        }

        nr_instance_notify(rule, inst, nr_instance_severity(inst), now, NULL);

        return nr_instance_inactive(inst);
    }

    cdtime_t age = now - inst->last_seen;

    if (age >= eff->missing_expire) {
        if (inst->notified != NOTIF_OKAY) {
            for (size_t i = 0; i < NR_LEVELS; i++) {
                inst->level[i].state = NR_INACTIVE;
            }
            nr_instance_notify(rule, inst, NOTIF_OKAY, now, "expired");
        }
        return true;
    }

    /* The state of the levels is kept as it was */
    severity_t severity = nr_instance_severity(inst);
    const char *reason = NULL;

    if ((eff->on_missing != NR_MISSING_KEEP) && (age >= eff->missing_after)) {
        severity_t missing = eff->on_missing == NR_MISSING_WARNING ? NOTIF_WARNING
                                                                   : NOTIF_FAILURE;
        if (nr_severity_rank(missing) > nr_severity_rank(severity))
            severity = missing;
        reason = "missing";
    }

    nr_instance_notify(rule, inst, severity, now, reason);

    return false;
}

static void nr_rule_error(nr_rule_t *rule, cdtime_t now, const char *message)
{
    ERROR("Failed to evaluate the rule '%s': %s", rule->name, message);

    if (rule->on_error == NR_ERROR_KEEP)
        return;

    severity_t severity = rule->on_error == NR_ERROR_WARNING ? NOTIF_WARNING : NOTIF_FAILURE;
    if (rule->error_notified == severity)
        return;

    nr_notify(rule, NULL, &rule->eff, severity, now, "error", message);
    rule->error_notified = severity;
}

static void nr_rule_eval(nr_rule_t *rule, const mql_source_t *source, cdtime_t now)
{
    cdtime_t start = cdtime();

    char errbuf[256] = "";
    mql_value_t *value = mql_eval(source, rule->root, now, rule->step, MQL_CF_LAST, 0,
                                  NULL, errbuf, sizeof(errbuf));
    if ((value != NULL) && (value->kind != MQL_VALUE_SERIES)) {
        mql_value_free(value);
        value = NULL;
        sstrncpy(errbuf, "the result of the expression is not a set of series", sizeof(errbuf));
    }

    /* The query is evaluated without the lock: it can take a long time */
    pthread_mutex_lock(&rule->lock);

    rule->last_eval = now;

    if (value == NULL) {
        /* The state of the instances is kept */
        nr_rule_error(rule, now, errbuf);
        sstrncpy(rule->last_error, errbuf, sizeof(rule->last_error));

        rule->stat_evaluations++;
        rule->stat_failures++;
        rule->stat_time += cdtime() - start;
        pthread_mutex_unlock(&rule->lock);
        return;
    }

    rule->last_error[0] = '\0';

    if (rule->error_notified != NOTIF_OKAY) {
        nr_notify(rule, NULL, &rule->eff, NOTIF_OKAY, now, NULL, NULL);
        rule->error_notified = NOTIF_OKAY;
    }

    rule->gen++;

    strbuf_t key = STRBUF_CREATE;

    for (size_t i = 0; i < value->series.num; i++) {
        const mql_timeseries_t *ts = value->series.ptr[i];
        if ((ts == NULL) || (ts->num == 0) || !mql_timeseries_has(ts, ts->num - 1))
            continue;

        nr_instance_t *inst = nr_rule_instance(rule, ts, &key);
        if (inst == NULL)
            continue;

        /* Two series of the result with the same name and labels */
        if (inst->gen == rule->gen)
            continue;

        const nr_effective_t *eff = inst->eff;

        inst->gen = rule->gen;
        inst->last_seen = now;
        inst->value = ts->value[ts->num - 1];

        if (eff->disable)
            continue;

        for (size_t j = 0; j < NR_LEVELS; j++) {
            double threshold = NAN;
            bool cond = false;
            if (eff->level[j].set)
                cond = nr_level_cond(&eff->level[j], inst->value,
                                     inst->level[j].state == NR_FIRING, &threshold);
            nr_level_update(&inst->level[j], &eff->level[j], cond, threshold, now,
                            eff->keep_firing_for);
        }

        nr_instance_notify(rule, inst, nr_instance_severity(inst), now, NULL);
    }

    strbuf_destroy(&key);
    mql_value_free(value);

    /* The instances whose series is not in the result */
    uint64_t stat_state[NR_LEVELS] = {0};
    nr_instance_t **remove = NULL;
    size_t remove_num = 0;

    c_avl_iterator_t *iter = c_avl_get_iterator(rule->instances);
    if (iter != NULL) {
        void *ikey = NULL;
        void *ivalue = NULL;
        while (c_avl_iterator_next(iter, &ikey, &ivalue) == 0) {
            nr_instance_t *inst = ivalue;

            if ((inst->gen != rule->gen) && nr_instance_missing(rule, inst, now)) {
                nr_instance_t **tmp = realloc(remove, sizeof(*remove) * (remove_num + 1));
                if (tmp != NULL) {
                    remove = tmp;
                    remove[remove_num++] = inst;
                }
                continue;
            }

            if (inst->notified == NOTIF_FAILURE)
                stat_state[NR_FAILURE]++;
            else if (inst->notified == NOTIF_WARNING)
                stat_state[NR_WARNING]++;
        }
        c_avl_iterator_destroy(iter);
    }

    for (size_t i = 0; i < remove_num; i++) {
        c_avl_remove(rule->instances, remove[i]->key, NULL, NULL);
        nr_instance_free(remove[i]);
    }
    free(remove);

    rule->stat_evaluations++;
    rule->stat_time += cdtime() - start;
    for (size_t i = 0; i < NR_LEVELS; i++)
        rule->stat_state[i] = stat_state[i];
    pthread_mutex_unlock(&rule->lock);
}

static void nr_rule_schedule(nr_rule_t *rule)
{
    if (c_heap_insert(nr_heap, rule) != 0)
        ERROR("Failed to schedule the rule '%s': it will not be evaluated anymore.", rule->name);
}

/* Evaluate a rule whose time has come. The rule is not in the heap, so no
 * other thread can evaluate it or look at its time to order the heap.
 *
 * The time of the evaluation is the scheduled one, not the current one: the
 * time between evaluations is always a multiple of the interval, and neither
 * the rule drifts nor a "for" needs one more evaluation because a thread woke
 * up a bit earlier than the previous time. The evaluations that were lost are
 * not recovered, only the last one is done. */
static void nr_rule_run(nr_rule_t *rule, const mql_source_t *source, cdtime_t now)
{
    cdtime_t when = now;
    if (rule->next_eval != 0)
        when = now - ((now - rule->next_eval) % rule->interval);

    nr_rule_eval(rule, source, when);

    pthread_mutex_lock(&rule->lock);
    rule->next_eval = when + rule->interval;
    pthread_mutex_unlock(&rule->lock);
}

static cdtime_t nr_next_eval(void)
{
    const nr_rule_t *rule = c_heap_peek_root(nr_heap);
    return rule == NULL ? 0 : rule->next_eval;
}

cdtime_t notify_rules_eval(const mql_source_t *source, cdtime_t now)
{
    nr_rule_t *rule = NULL;

    while (((rule = c_heap_peek_root(nr_heap)) != NULL) && (now >= rule->next_eval)) {
        rule = c_heap_get_root(nr_heap);
        nr_rule_run(rule, source, now);
        nr_rule_schedule(rule);
    }

    return nr_next_eval();
}

cdtime_t notify_rules_start(cdtime_t now)
{
    /* The time of a rule cannot change while it is in the heap */
    while (c_heap_get_root(nr_heap) != NULL);

    for (nr_group_t *group = nr_groups; group != NULL; group = group->next) {
        for (nr_rule_t *rule = group->rules; rule != NULL; rule = rule->next) {
            pthread_mutex_lock(&rule->lock);
            rule->next_eval = now + rule->start_delay;
            pthread_mutex_unlock(&rule->lock);
            nr_rule_schedule(rule);
        }
    }

    return nr_next_eval();
}

void notify_rules_set_dispatch(notify_rules_dispatch_cb cb)
{
    nr_dispatch_cb = cb;
}

static void *nr_thread(__attribute__((unused)) void *arg)
{
    pthread_mutex_lock(&nr_thread_lock);

    while (nr_thread_loop) {
        /* The rule stays in the heap until its time comes: a thread that
         * sleeps can take any other rule that has to be evaluated before. */
        nr_rule_t *rule = c_heap_peek_root(nr_heap);
        if (rule == NULL) {
            /* The other threads are evaluating all the rules */
            pthread_cond_wait(&nr_thread_cond, &nr_thread_lock);
            continue;
        }

        cdtime_t now = cdtime();
        if (rule->next_eval > now) {
            struct timespec ts = CDTIME_T_TO_TIMESPEC(rule->next_eval);
            pthread_cond_timedwait(&nr_thread_cond, &nr_thread_lock, &ts);
            continue;
        }

        rule = c_heap_get_root(nr_heap);
        pthread_mutex_unlock(&nr_thread_lock);

        nr_rule_run(rule, mdb_source(mdb), now);

        pthread_mutex_lock(&nr_thread_lock);
        nr_rule_schedule(rule);
        /* It can be before the rule that the other threads are waiting for */
        pthread_cond_broadcast(&nr_thread_cond);
    }

    pthread_mutex_unlock(&nr_thread_lock);

    return NULL;
}

int notify_rules_init(void)
{
    if (notify_rules_finalize(cf_get_default_interval()) != 0)
        return -1;

    size_t rules_num = 0;
    for (nr_group_t *group = nr_groups; group != NULL; group = group->next) {
        for (nr_rule_t *rule = group->rules; rule != NULL; rule = rule->next)
            rules_num++;
    }

    if (rules_num == 0)
        return 0;

    if (mdb == NULL) {
        ERROR("The notification rules need the metric database.");
        return -1;
    }

    long num = global_option_get_long("notification-rules-threads", NR_THREADS_DEFAULT);
    if (num < 1) {
        WARNING("The option 'notification-rules-threads' must be at least 1, using %d.",
                NR_THREADS_DEFAULT);
        num = NR_THREADS_DEFAULT;
    }
    /* A rule is never evaluated by two threads at the same time */
    size_t threads_num = (size_t)num < rules_num ? (size_t)num : rules_num;

    nr_threads = calloc(threads_num, sizeof(*nr_threads));
    if (nr_threads == NULL) {
        ERROR("calloc failed.");
        return -1;
    }

    notify_rules_start(cdtime());

    pthread_mutex_lock(&nr_thread_lock);
    nr_thread_loop = true;
    pthread_mutex_unlock(&nr_thread_lock);

    for (nr_threads_num = 0; nr_threads_num < threads_num; nr_threads_num++) {
        char name[THREAD_NAME_MAX];
        ssnprintf(name, sizeof(name), "notify-rules#%" PRIsz, nr_threads_num);

        int status = plugin_thread_create(&nr_threads[nr_threads_num], nr_thread, NULL, name);
        if (status != 0) {
            ERROR("Failed to start the thread %" PRIsz " of %" PRIsz
                  " of the notification rules: %s.",
                  nr_threads_num + 1, threads_num, STRERROR(status));
            break;
        }
    }

    /* With fewer threads the rules are evaluated anyway */
    if (nr_threads_num == 0) {
        free(nr_threads);
        nr_threads = NULL;
        return -1;
    }

    return 0;
}

/* A duration is a number of seconds, a string with units ("5m", "1h30m") or
 * a number followed by the units without quotes (5m), that the parser of the
 * configuration reads as two values. */
static int nr_config_duration(const config_item_t *ci, cdtime_t *ret_value)
{
    char buf[128];
    const char *str = NULL;

    if ((ci->values_num == 1) && (ci->values[0].type == CONFIG_TYPE_NUMBER)) {
        return cf_util_get_cdtime(ci, ret_value);
    } else if ((ci->values_num == 1) && (ci->values[0].type == CONFIG_TYPE_STRING)) {
        str = ci->values[0].value.string;
    } else if ((ci->values_num == 2) && (ci->values[0].type == CONFIG_TYPE_NUMBER) &&
                                        (ci->values[1].type == CONFIG_TYPE_STRING)) {
        ssnprintf(buf, sizeof(buf), "%.15g%s", ci->values[0].value.number,
                                               ci->values[1].value.string);
        str = buf;
    } else {
        ERROR("The '%s' option in %s:%d requires a duration: a number of seconds "
              "or a string like \"5m\".", ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    int64_t ms = 0;
    if ((mql_parse_duration(str, &ms) != 0) || (ms < 0)) {
        ERROR("The '%s' option in %s:%d has an invalid duration: '%s'.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci), str);
        return -1;
    }

    *ret_value = MS_TO_CDTIME_T((uint64_t)ms);

    return 0;
}

static int nr_config_interval(const config_item_t *ci, cdtime_t *ret_value)
{
    int status = nr_config_duration(ci, ret_value);
    if ((status == 0) && (*ret_value == 0)) {
        ERROR("The '%s' option in %s:%d must be greater than 0.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }
    return status;
}

static int nr_config_on_missing(const config_item_t *ci, nr_missing_t *on_missing)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        ERROR("The '%s' option in %s:%d requires exactly one string argument.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    const char *str = ci->values[0].value.string;
    if (strcasecmp(str, "ok") == 0) {
        *on_missing = NR_MISSING_OK;
    } else if (strcasecmp(str, "keep") == 0) {
        *on_missing = NR_MISSING_KEEP;
    } else if ((strcasecmp(str, "warning") == 0) || (strcasecmp(str, "warn") == 0)) {
        *on_missing = NR_MISSING_WARNING;
    } else if (strcasecmp(str, "failure") == 0) {
        *on_missing = NR_MISSING_FAILURE;
    } else {
        ERROR("The '%s' option in %s:%d must be: 'ok', 'keep', 'warning' or 'failure'.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    return 0;
}

static int nr_config_on_error(const config_item_t *ci, nr_error_t *on_error)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        ERROR("The '%s' option in %s:%d requires exactly one string argument.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    const char *str = ci->values[0].value.string;
    if (strcasecmp(str, "keep") == 0) {
        *on_error = NR_ERROR_KEEP;
    } else if ((strcasecmp(str, "warning") == 0) || (strcasecmp(str, "warn") == 0)) {
        *on_error = NR_ERROR_WARNING;
    } else if (strcasecmp(str, "failure") == 0) {
        *on_error = NR_ERROR_FAILURE;
    } else {
        ERROR("The '%s' option in %s:%d must be: 'keep', 'warning' or 'failure'.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    return 0;
}

static int nr_config_no_args(const config_item_t *ci)
{
    if (ci->values_num != 0) {
        ERROR("The '%s' block in %s:%d does not accept arguments.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }
    return 0;
}

/* warning { ... } or failure { ... } */
static int nr_config_level(const config_item_t *ci, nr_level_t *level)
{
    if (nr_config_no_args(ci) != 0)
        return -1;

    memset(level, 0, sizeof(*level));
    level->set = true;

    for (int i = 0; i < ci->children_num; i++) {
        const config_item_t *child = ci->children + i;
        int status = 0;

        if (strcasecmp(child->key, "above") == 0) {
            status = cf_util_get_double(child, &level->above);
            level->has_above = true;
        } else if (strcasecmp(child->key, "below") == 0) {
            status = cf_util_get_double(child, &level->below);
            level->has_below = true;
        } else if (strcasecmp(child->key, "hysteresis") == 0) {
            status = cf_util_get_double(child, &level->hysteresis);
            if ((status == 0) && !(level->hysteresis >= 0.0)) {
                ERROR("The '%s' option in %s:%d must not be negative.",
                      child->key, cf_get_file(child), cf_get_lineno(child));
                status = -1;
            }
        } else if (strcasecmp(child->key, "for") == 0) {
            status = nr_config_duration(child, &level->for_time);
            level->has_for = true;
        } else if (strcasecmp(child->key, "disable") == 0) {
            status = cf_util_get_boolean(child, &level->disable);
        } else {
            ERROR("Option '%s' in %s:%d is not allowed in a '%s' block.",
                  child->key, cf_get_file(child), cf_get_lineno(child), ci->key);
            status = -1;
        }

        if (status != 0)
            return -1;
    }

    if (!level->disable && !level->has_above && !level->has_below) {
        ERROR("The '%s' block in %s:%d needs 'above' or 'below'.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    return 0;
}

/* The options shared by a rule and a "match" block.
 * Returns 1 if the option is not one of them. */
static int nr_config_params(const config_item_t *ci, nr_params_t *params)
{
    int status = 0;

    if (strcasecmp(ci->key, "warning") == 0) {
        status = nr_config_level(ci, &params->level[NR_WARNING]);
    } else if (strcasecmp(ci->key, "failure") == 0) {
        status = nr_config_level(ci, &params->level[NR_FAILURE]);
    } else if (strcasecmp(ci->key, "for") == 0) {
        status = nr_config_duration(ci, &params->for_time);
        params->has_for = true;
    } else if (strcasecmp(ci->key, "keep-firing-for") == 0) {
        status = nr_config_duration(ci, &params->keep_firing_for);
        params->has_keep_firing_for = true;
    } else if (strcasecmp(ci->key, "refresh") == 0) {
        status = nr_config_duration(ci, &params->refresh);
        params->has_refresh = true;
    } else if (strcasecmp(ci->key, "severity") == 0) {
        status = cf_util_get_severity(ci, &params->severity);
        if ((status == 0) && (params->severity == NOTIF_OKAY)) {
            ERROR("The '%s' option in %s:%d must be: 'warning' or 'failure'.",
                  ci->key, cf_get_file(ci), cf_get_lineno(ci));
            status = -1;
        }
        params->has_severity = true;
    } else if (strcasecmp(ci->key, "disable") == 0) {
        status = cf_util_get_boolean(ci, &params->disable);
        params->has_disable = true;
    } else if (strcasecmp(ci->key, "on-missing") == 0) {
        status = nr_config_on_missing(ci, &params->on_missing);
        params->has_on_missing = true;
    } else if (strcasecmp(ci->key, "missing-after") == 0) {
        status = nr_config_duration(ci, &params->missing_after);
        params->has_missing_after = true;
    } else if (strcasecmp(ci->key, "missing-expire") == 0) {
        status = nr_config_duration(ci, &params->missing_expire);
        params->has_missing_expire = true;
    } else if (strcasecmp(ci->key, "label") == 0) {
        status = nr_config_template(ci, &params->labels, &params->labels_num);
    } else if (strcasecmp(ci->key, "annotation") == 0) {
        status = nr_config_template(ci, &params->annotations, &params->annotations_num);
    } else {
        return 1;
    }

    return status != 0 ? -1 : 0;
}

/* match 'selector' { ... } */
static nr_case_t *nr_config_case(const config_item_t *ci, bool override)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        ERROR("The '%s' block in %s:%d requires exactly one string argument.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return NULL;
    }

    nr_case_t *c = calloc(1, sizeof(*c));
    if (c == NULL) {
        ERROR("calloc failed.");
        return NULL;
    }

    c->override = override;
    c->lineno = cf_get_lineno(ci);
    c->file = strdup(cf_get_file(ci));
    c->selector = strdup(ci->values[0].value.string);
    if ((c->file == NULL) || (c->selector == NULL)) {
        ERROR("strdup failed.");
        nr_case_free(c);
        return NULL;
    }

    if (metric_match_unmarshal(&c->match, ci->values[0].value.string) != 0) {
        ERROR("Invalid match '%s' in %s:%d.", ci->values[0].value.string,
              cf_get_file(ci), cf_get_lineno(ci));
        nr_case_free(c);
        return NULL;
    }

    for (int i = 0; i < ci->children_num; i++) {
        const config_item_t *child = ci->children + i;

        int status = nr_config_params(child, &c->params);
        if (status > 0) {
            ERROR("Option '%s' in %s:%d is not allowed in a '%s' block.",
                  child->key, cf_get_file(child), cf_get_lineno(child), ci->key);
        }
        if (status != 0) {
            nr_case_free(c);
            return NULL;
        }
    }

    return c;
}

static int nr_cases_append(nr_case_t ***cases, size_t *num, nr_case_t *c)
{
    nr_case_t **tmp = realloc(*cases, sizeof(**cases) * (*num + 1));
    if (tmp == NULL) {
        ERROR("realloc failed.");
        return -1;
    }

    *cases = tmp;
    (*cases)[*num] = c;
    (*num)++;

    return 0;
}

/* rule name { ... } */
static int nr_config_rule(const config_item_t *ci, nr_group_t *group)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        ERROR("The '%s' block in %s:%d requires exactly one string argument.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    const char *name = ci->values[0].value.string;

    if (nr_rule_find(name) != NULL) {
        ERROR("The rule '%s' in %s:%d is already defined.",
              name, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    nr_rule_t *rule = calloc(1, sizeof(*rule));
    if (rule == NULL) {
        ERROR("calloc failed.");
        return -1;
    }

    pthread_mutex_init(&rule->lock, NULL);
    rule->group = group;
    rule->error_notified = NOTIF_OKAY;
    rule->name = strdup(name);
    rule->instances = c_avl_create((int (*)(const void *, const void *))strcmp);
    if ((rule->name == NULL) || (rule->instances == NULL)) {
        ERROR("Failed to alloc the rule '%s'.", name);
        nr_rule_free(rule);
        return -1;
    }

    for (int i = 0; i < ci->children_num; i++) {
        const config_item_t *child = ci->children + i;
        int status = 0;

        if (strcasecmp(child->key, "expr") == 0) {
            status = cf_util_get_string(child, &rule->expr);
        } else if (strcasecmp(child->key, "interval") == 0) {
            status = nr_config_interval(child, &rule->cf_interval);
        } else if (strcasecmp(child->key, "step") == 0) {
            status = nr_config_duration(child, &rule->cf_step);
        } else if (strcasecmp(child->key, "start-delay") == 0) {
            status = nr_config_duration(child, &rule->cf_start_delay);
            rule->has_start_delay = true;
        } else if (strcasecmp(child->key, "on-error") == 0) {
            status = nr_config_on_error(child, &rule->on_error);
        } else if (strcasecmp(child->key, "match") == 0) {
            nr_case_t *c = nr_config_case(child, false);
            if (c == NULL) {
                status = -1;
            } else {
                status = nr_cases_append(&rule->cases, &rule->cases_num, c);
                if (status != 0)
                    nr_case_free(c);
            }
        } else {
            status = nr_config_params(child, &rule->params);
            if (status > 0) {
                ERROR("Option '%s' in %s:%d is not allowed in a '%s' block.",
                      child->key, cf_get_file(child), cf_get_lineno(child), ci->key);
            }
        }

        if (status != 0) {
            nr_rule_free(rule);
            return -1;
        }
    }

    if (rule->expr == NULL) {
        ERROR("The rule '%s' in %s:%d has no 'expr'.",
              name, cf_get_file(ci), cf_get_lineno(ci));
        nr_rule_free(rule);
        return -1;
    }

    mql_status_t mql_status = {0};
    if (mql_parser(rule->expr, &mql_status) != 0) {
        ERROR("The 'expr' of the rule '%s' in %s:%d is not valid: %s (line %d column %d).",
              name, cf_get_file(ci), cf_get_lineno(ci), mql_status.errmsg,
              mql_status.first_line, mql_status.first_column);
        nr_rule_free(rule);
        return -1;
    }
    rule->root = mql_status.root;

    rule->has_levels = rule->params.level[NR_WARNING].set || rule->params.level[NR_FAILURE].set;
    for (size_t i = 0; i < rule->cases_num; i++) {
        if (rule->cases[i]->params.level[NR_WARNING].set ||
            rule->cases[i]->params.level[NR_FAILURE].set)
            rule->has_levels = true;
    }

    if (rule->has_levels && rule->params.has_severity) {
        ERROR("The rule '%s' in %s:%d has 'warning' or 'failure' blocks: "
              "the option 'severity' is only for the rules without them.",
              name, cf_get_file(ci), cf_get_lineno(ci));
        nr_rule_free(rule);
        return -1;
    }

    if (!rule->has_levels && (rule->params.has_on_missing || rule->params.has_missing_after ||
                              rule->params.has_missing_expire)) {
        ERROR("The rule '%s' in %s:%d has no 'warning' or 'failure' blocks: "
              "the options 'on-missing', 'missing-after' and 'missing-expire' "
              "are only for the rules with them.",
              name, cf_get_file(ci), cf_get_lineno(ci));
        nr_rule_free(rule);
        return -1;
    }

    if (group->rules_tail == NULL)
        group->rules = rule;
    else
        group->rules_tail->next = rule;
    group->rules_tail = rule;

    return 0;
}

/* override rule-name { match 'selector' { ... } ... } */
static int nr_config_override(const config_item_t *ci)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        ERROR("The '%s' block in %s:%d requires exactly one string argument.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    nr_override_t *override = calloc(1, sizeof(*override));
    if (override == NULL) {
        ERROR("calloc failed.");
        return -1;
    }

    override->lineno = cf_get_lineno(ci);
    override->rule = strdup(ci->values[0].value.string);
    override->file = strdup(cf_get_file(ci));
    if ((override->rule == NULL) || (override->file == NULL)) {
        ERROR("strdup failed.");
        nr_override_free(override);
        return -1;
    }

    for (int i = 0; i < ci->children_num; i++) {
        const config_item_t *child = ci->children + i;

        if (strcasecmp(child->key, "match") != 0) {
            ERROR("Option '%s' in %s:%d is not allowed in a '%s' block.",
                  child->key, cf_get_file(child), cf_get_lineno(child), ci->key);
            nr_override_free(override);
            return -1;
        }

        nr_case_t *c = nr_config_case(child, true);
        if (c == NULL) {
            nr_override_free(override);
            return -1;
        }

        if (nr_cases_append(&override->cases, &override->cases_num, c) != 0) {
            nr_case_free(c);
            nr_override_free(override);
            return -1;
        }
    }

    if (nr_overrides_tail == NULL)
        nr_overrides = override;
    else
        nr_overrides_tail->next = override;
    nr_overrides_tail = override;

    return 0;
}

/* notification-rules name { ... } */
int notify_rules_config(const config_item_t *ci)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        ERROR("The '%s' block in %s:%d requires exactly one string argument.",
              ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    const char *name = ci->values[0].value.string;

    /* The blocks with the same name are the same group */
    nr_group_t *group = nr_groups;
    while (group != NULL) {
        if (strcmp(group->name, name) == 0)
            break;
        group = group->next;
    }

    if (group == NULL) {
        group = calloc(1, sizeof(*group));
        if (group == NULL) {
            ERROR("calloc failed.");
            return -1;
        }

        group->name = strdup(name);
        if (group->name == NULL) {
            ERROR("strdup failed.");
            free(group);
            return -1;
        }

        if (nr_groups_tail == NULL)
            nr_groups = group;
        else
            nr_groups_tail->next = group;
        nr_groups_tail = group;
    }

    nr_finalized = false;

    for (int i = 0; i < ci->children_num; i++) {
        const config_item_t *child = ci->children + i;
        int status = 0;

        if (strcasecmp(child->key, "interval") == 0) {
            status = nr_config_interval(child, &group->interval);
        } else if (strcasecmp(child->key, "step") == 0) {
            status = nr_config_duration(child, &group->step);
        } else if (strcasecmp(child->key, "start-delay") == 0) {
            status = nr_config_duration(child, &group->start_delay);
            group->has_start_delay = true;
        } else if (strcasecmp(child->key, "label") == 0) {
            status = nr_config_template(child, &group->labels, &group->labels_num);
        } else if (strcasecmp(child->key, "rule") == 0) {
            status = nr_config_rule(child, group);
        } else if (strcasecmp(child->key, "override") == 0) {
            status = nr_config_override(child);
        } else {
            ERROR("Option '%s' in %s:%d is not allowed in a '%s' block.",
                  child->key, cf_get_file(child), cf_get_lineno(child), ci->key);
            status = -1;
        }

        if (status != 0)
            return -1;
    }

    return 0;
}

void notify_rules_shutdown(void)
{
    pthread_mutex_lock(&nr_thread_lock);
    nr_thread_loop = false;
    pthread_cond_broadcast(&nr_thread_cond);
    pthread_mutex_unlock(&nr_thread_lock);

    /* Only the rules that are being evaluated are waited for */
    for (size_t i = 0; i < nr_threads_num; i++)
        pthread_join(nr_threads[i], NULL);
    free(nr_threads);
    nr_threads = NULL;
    nr_threads_num = 0;

    pthread_mutex_lock(&nr_rules_lock);
    notify_rules_free();
    pthread_mutex_unlock(&nr_rules_lock);
}

void notify_rules_stats(metric_family_t *fams)
{
    pthread_mutex_lock(&nr_rules_lock);

    for (nr_group_t *group = nr_groups; group != NULL; group = group->next) {
        for (nr_rule_t *rule = group->rules; rule != NULL; rule = rule->next) {
            pthread_mutex_lock(&rule->lock);
            metric_family_append(&fams[FAM_NCOLLECTD_NOTIFICATION_RULE_STATE],
                                 VALUE_GAUGE(rule->stat_state[NR_WARNING]), NULL,
                                 &LABEL_PAIR_CONST("group", group->name),
                                 &LABEL_PAIR_CONST("rule", rule->name),
                                 &LABEL_PAIR_CONST("severity", "warning"), NULL);
            metric_family_append(&fams[FAM_NCOLLECTD_NOTIFICATION_RULE_STATE],
                                 VALUE_GAUGE(rule->stat_state[NR_FAILURE]), NULL,
                                 &LABEL_PAIR_CONST("group", group->name),
                                 &LABEL_PAIR_CONST("rule", rule->name),
                                 &LABEL_PAIR_CONST("severity", "failure"), NULL);
            metric_family_append(&fams[FAM_NCOLLECTD_NOTIFICATION_RULE_EVALUATIONS],
                                 VALUE_COUNTER(rule->stat_evaluations), NULL,
                                 &LABEL_PAIR_CONST("group", group->name),
                                 &LABEL_PAIR_CONST("rule", rule->name), NULL);
            metric_family_append(&fams[FAM_NCOLLECTD_NOTIFICATION_RULE_EVALUATION_FAILURES],
                                 VALUE_COUNTER(rule->stat_failures), NULL,
                                 &LABEL_PAIR_CONST("group", group->name),
                                 &LABEL_PAIR_CONST("rule", rule->name), NULL);
            metric_family_append(&fams[FAM_NCOLLECTD_NOTIFICATION_RULE_EVALUATION_TIME_SECONDS],
                                 VALUE_COUNTER_FLOAT64(CDTIME_T_TO_DOUBLE(rule->stat_time)), NULL,
                                 &LABEL_PAIR_CONST("group", group->name),
                                 &LABEL_PAIR_CONST("rule", rule->name), NULL);
            pthread_mutex_unlock(&rule->lock);
        }
    }

    pthread_mutex_unlock(&nr_rules_lock);
}

static const char *nr_state_name(nr_state_t state)
{
    switch (state) {
    case NR_PENDING:
        return "pending";
    case NR_FIRING:
        return "firing";
    default:
        return "inactive";
    }
}

static xson_render_status_t nr_render_time(xson_render_t *r, const char *key, cdtime_t t)
{
    xson_render_status_t rstatus = xson_render_key_string(r, key);
    if (t == 0)
        rstatus |= xson_render_null(r);
    else
        rstatus |= xson_render_double(r, CDTIME_T_TO_DOUBLE(t));
    return rstatus;
}

/* The state of a level of the instance with its thresholds, null if the
 * instance does not have the level. */
static xson_render_status_t nr_render_level(xson_render_t *r, const char *key,
                                            const nr_instance_t *inst, size_t n)
{
    const nr_level_t *level = &inst->eff->level[n];

    xson_render_status_t rstatus = xson_render_key_string(r, key);

    if (inst->eff->disable || !level->set)
        return rstatus | xson_render_null(r);

    rstatus |= xson_render_map_open(r);
    rstatus |= xson_render_key_string(r, "state");
    rstatus |= xson_render_string(r, nr_state_name(inst->level[n].state));
    if (level->has_above) {
        rstatus |= xson_render_key_string(r, "above");
        rstatus |= xson_render_double(r, level->above);
    }
    if (level->has_below) {
        rstatus |= xson_render_key_string(r, "below");
        rstatus |= xson_render_double(r, level->below);
    }
    if (level->hysteresis > 0) {
        rstatus |= xson_render_key_string(r, "hysteresis");
        rstatus |= xson_render_double(r, level->hysteresis);
    }
    rstatus |= xson_render_key_string(r, "for");
    rstatus |= xson_render_double(r, CDTIME_T_TO_DOUBLE(level->for_time));
    rstatus |= xson_render_map_close(r);

    return rstatus;
}

static xson_render_status_t nr_render_instance(xson_render_t *r, const nr_rule_t *rule,
                                               const nr_instance_t *inst)
{
    xson_render_status_t rstatus = xson_render_map_open(r);

    rstatus |= xson_render_key_string(r, "labels");
    rstatus |= xson_render_map_open(r);
    for (size_t i = 0; i < inst->labels.num; i++) {
        rstatus |= xson_render_key_string(r, inst->labels.ptr[i].name);
        rstatus |= xson_render_string(r, inst->labels.ptr[i].value);
    }
    rstatus |= xson_render_map_close(r);

    rstatus |= xson_render_key_string(r, "match");
    if (inst->match != NULL) {
        rstatus |= xson_render_map_open(r);
        rstatus |= xson_render_key_string(r, "selector");
        rstatus |= xson_render_string(r, inst->match->selector);
        rstatus |= xson_render_key_string(r, "source");
        rstatus |= xson_render_string(r, inst->match->override ? "override" : "rule");
        rstatus |= xson_render_key_string(r, "file");
        rstatus |= xson_render_string(r, inst->match->file);
        rstatus |= xson_render_key_string(r, "line");
        rstatus |= xson_render_integer(r, inst->match->lineno);
        rstatus |= xson_render_map_close(r);
    } else {
        rstatus |= xson_render_null(r);
    }

    rstatus |= xson_render_key_string(r, "disabled");
    rstatus |= xson_render_bool(r, inst->eff->disable);

    rstatus |= xson_render_key_string(r, "severity");
    if (inst->eff->disable)
        rstatus |= xson_render_null(r);
    else
        rstatus |= xson_render_string(r, nr_severity_name(inst->notified));

    rstatus |= nr_render_level(r, "warning", inst, NR_WARNING);
    rstatus |= nr_render_level(r, "failure", inst, NR_FAILURE);

    rstatus |= xson_render_key_string(r, "value");
    if (isfinite(inst->value))
        rstatus |= xson_render_double(r, inst->value);
    else
        rstatus |= xson_render_null(r);

    /* the series was not in the result of the last evaluation */
    rstatus |= xson_render_key_string(r, "missing");
    rstatus |= xson_render_bool(r, inst->gen != rule->gen);

    rstatus |= nr_render_time(r, "last_seen", inst->last_seen);
    rstatus |= nr_render_time(r, "last_notification", inst->last_notify);

    rstatus |= xson_render_map_close(r);

    return rstatus;
}

static xson_render_status_t nr_render_rule(xson_render_t *r, const nr_rule_t *rule)
{
    xson_render_status_t rstatus = xson_render_map_open(r);

    rstatus |= xson_render_key_string(r, "group");
    rstatus |= xson_render_string(r, rule->group->name);
    rstatus |= xson_render_key_string(r, "rule");
    rstatus |= xson_render_string(r, rule->name);
    rstatus |= xson_render_key_string(r, "expr");
    rstatus |= xson_render_string(r, rule->expr);
    rstatus |= xson_render_key_string(r, "interval");
    rstatus |= xson_render_double(r, CDTIME_T_TO_DOUBLE(rule->interval));
    rstatus |= xson_render_key_string(r, "step");
    rstatus |= xson_render_double(r, CDTIME_T_TO_DOUBLE(rule->step));
    rstatus |= xson_render_key_string(r, "evaluations");
    rstatus |= xson_render_uinteger(r, rule->stat_evaluations);
    rstatus |= xson_render_key_string(r, "failures");
    rstatus |= xson_render_uinteger(r, rule->stat_failures);
    rstatus |= nr_render_time(r, "last_evaluation", rule->last_eval);
    rstatus |= nr_render_time(r, "next_evaluation", rule->next_eval);

    rstatus |= xson_render_key_string(r, "error");
    if (rule->last_error[0] != '\0')
        rstatus |= xson_render_string(r, rule->last_error);
    else
        rstatus |= xson_render_null(r);

    rstatus |= xson_render_key_string(r, "instances");
    rstatus |= xson_render_array_open(r);
    c_avl_iterator_t *iter = c_avl_get_iterator(rule->instances);
    if (iter != NULL) {
        void *key = NULL;
        void *value = NULL;
        while (c_avl_iterator_next(iter, &key, &value) == 0)
            rstatus |= nr_render_instance(r, rule, value);
        c_avl_iterator_destroy(iter);
    }
    rstatus |= xson_render_array_close(r);

    rstatus |= xson_render_map_close(r);

    return rstatus;
}

int notify_rules_to_json(strbuf_t *buf, bool pretty)
{
    xson_render_t r = {0};

    xson_render_init(&r, buf, XSON_RENDER_TYPE_JSON,
                     pretty ? XSON_RENDER_OPTION_JSON_BEAUTIFY : 0);

    pthread_mutex_lock(&nr_rules_lock);

    xson_render_status_t rstatus = xson_render_array_open(&r);
    for (nr_group_t *group = nr_groups; group != NULL; group = group->next) {
        for (nr_rule_t *rule = group->rules; rule != NULL; rule = rule->next) {
            pthread_mutex_lock(&rule->lock);
            rstatus |= nr_render_rule(&r, rule);
            pthread_mutex_unlock(&rule->lock);
        }
    }
    rstatus |= xson_render_array_close(&r);

    pthread_mutex_unlock(&nr_rules_lock);

    return rstatus != XSON_RENDER_STATUS_OK ? -1 : 0;
}
