/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

#include "libconfig/config.h"
#include "libmetric/metric.h"
#include "libmetric/notification.h"
#include "libmql/source.h"
#include "libutils/time.h"
#include "libutils/strbuf.h"

/* Rules that generate notifications from the result of a query.
 *
 * A "notification-rules" block is a group of rules, with the defaults of
 * their options. Every series of the result of the query of a rule is an
 * instance of the rule, with its own state. */

typedef int (*notify_rules_dispatch_cb)(const notification_t *n);

/* Callback of the "notification-rules" block of the configuration. */
int notify_rules_config(const config_item_t *ci);

/* Link the "override" blocks with their rules and check the rules, when all
 * the configuration has been read. The rules without interval, in them or in
 * their group, use default_interval. */
int notify_rules_finalize(cdtime_t default_interval);

/* The rules start now: the first evaluation of every rule is after its
 * start delay. Returns the time of the first evaluation, 0 if there are no
 * rules. Without it the rules are evaluated in the first notify_rules_eval. */
cdtime_t notify_rules_start(cdtime_t now);

/* Evaluate the rules whose time has come, with the series of the source, one
 * after another in the calling thread: it is not for when the threads of
 * notify_rules_init are running. Returns the time of the next evaluation, 0 if there are no rules. */
cdtime_t notify_rules_eval(const mql_source_t *source, cdtime_t now);

/* Where the notifications are sent, plugin_dispatch_notification if it is
 * not set. */
void notify_rules_set_dispatch(notify_rules_dispatch_cb cb);

/* Finalize the configuration and start the threads that evaluate the rules, as
 * many as the global option "notification-rules-threads". */
int notify_rules_init(void);

/* Stop the threads and free the rules. */
void notify_rules_shutdown(void);

/* Free the rules and their state. */
void notify_rules_free(void);

/* Append the metrics of the rules to the internal families. */
void notify_rules_stats(metric_family_t *fams);

/* The rules with their state and the one of their instances, as a JSON
 * array with an object per rule. */
int notify_rules_to_json(strbuf_t *buf, bool pretty);
