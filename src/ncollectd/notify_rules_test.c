// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libutils/common.h"
#include "libutils/time.h"
#include "libutils/strbuf.h"
#include "libconfig/config.h"
#include "libmetric/notification.h"
#include "libmdb/mdb.h"
#include "libxson/tree.h"
#include "libmql/mql.h"
#include "libtest/testing.h"

#include "notify_rules.h"

#include <errno.h>
#include <pthread.h>
#include <time.h>

/* The globals of the daemon used by notify_rules.c */
mdb_t *mdb;

cdtime_t cf_get_default_interval(void);

cdtime_t cf_get_default_interval(void)
{
    return TIME_T_TO_CDTIME_T(10);
}

static long threads_option = 1;

long global_option_get_long(const char *option, long default_value);

long global_option_get_long(const char *option, long default_value)
{
    if (strcmp(option, "notification-rules-threads") == 0)
        return threads_option;
    return default_value;
}

#define SENT_MAX 64

static notification_t *sent[SENT_MAX];
static size_t sent_num;

static int test_dispatch(const notification_t *n)
{
    if (sent_num < SENT_MAX)
        sent[sent_num++] = notification_clone(n);
    return 0;
}

static void sent_reset(void)
{
    for (size_t i = 0; i < sent_num; i++)
        notification_free(sent[i]);
    sent_num = 0;
}

/* The notification of the series with this value of the label, or with any
 * if the label is NULL */
static notification_t *sent_find(const char *label, const char *value)
{
    for (size_t i = 0; i < sent_num; i++) {
        if (label == NULL)
            return sent[i];
        const char *str = notification_label_get(sent[i], label);
        if ((str != NULL) && (strcmp(str, value) == 0))
            return sent[i];
    }
    return NULL;
}

static int setup(const char *config)
{
    sent_reset();
    notify_rules_free();
    notify_rules_set_dispatch(test_dispatch);

    if (mdb != NULL) {
        mdb_shutdown(mdb);
        mdb_free(mdb);
    }
    mdb = mdb_alloc();
    if ((mdb == NULL) || (mdb_init(mdb) != 0))
        return -1;

    char *buffer = strdup(config);
    if (buffer == NULL)
        return -1;
    config_item_t *root = config_parse_buffer(buffer, strlen(buffer));
    free(buffer);
    if (root == NULL)
        return -1;

    int status = 0;
    for (int i = 0; i < root->children_num; i++) {
        status = notify_rules_config(root->children + i);
        if (status != 0)
            break;
    }
    config_free(root);
    if (status != 0)
        return status;

    return notify_rules_finalize(TIME_T_TO_CDTIME_T(10));
}

static int put2(const char *metric, const char *label1, const char *value1,
                const char *label2, const char *value2, uint64_t t, double value)
{
    union { const char *cptr; char *ptr; } name = { .cptr = metric };
    label_set_t labels = {0};
    if (label1 != NULL)
        label_set_add(&labels, true, label1, value1);
    if (label2 != NULL)
        label_set_add(&labels, true, label2, value2);
    int status = mdb_insert_metric(mdb, name.ptr, &labels, t * 1000, 10000,
                                   MDB_VALUE_GAUGE_FLOAT64(value));
    label_set_reset(&labels);
    return status;
}

static int put(const char *metric, const char *label, const char *lvalue, uint64_t t,
               double value)
{
    return put2(metric, label, lvalue, NULL, NULL, t, value);
}

static void eval(uint64_t t)
{
    sent_reset();
    notify_rules_eval(mdb_source(mdb), TIME_T_TO_CDTIME_T(t));
}

DEF_TEST(levels)
{
    OK(setup("notification-rules system {\n"
             "    interval 10\n"
             "    label team ops\n"
             "    rule disk_used_high {\n"
             "        expr 'disk_used'\n"
             "        warning {\n"
             "            above 85\n"
             "            for 20\n"
             "        }\n"
             "        failure {\n"
             "            above 90\n"
             "        }\n"
             "        annotation summary \"{{mountpoint}} at {{value}}% over {{threshold}} ({{severity}})\"\n"
             "    }\n"
             "}\n") == 0);

    put("disk_used", "mountpoint", "/", 1000, 80);
    eval(1000);
    EXPECT_EQ_INT(0, sent_num);

    put("disk_used", "mountpoint", "/", 1010, 86);
    eval(1010);
    EXPECT_EQ_INT(0, sent_num);

    put("disk_used", "mountpoint", "/", 1020, 86);
    eval(1020);
    EXPECT_EQ_INT(0, sent_num);

    put("disk_used", "mountpoint", "/", 1030, 86);
    eval(1030);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_INT(NOTIF_WARNING, sent[0]->severity);
    EXPECT_EQ_STR("disk_used_high", sent[0]->name);
    EXPECT_EQ_STR("/", notification_label_get(sent[0], "mountpoint"));
    EXPECT_EQ_STR("ops", notification_label_get(sent[0], "team"));
    EXPECT_EQ_STR("86", notification_annotation_get(sent[0], "value"));
    EXPECT_EQ_STR("/ at 86% over 85 (warning)", notification_annotation_get(sent[0], "summary"));

    /* the same state is not notified again */
    put("disk_used", "mountpoint", "/", 1040, 87);
    eval(1040);
    EXPECT_EQ_INT(0, sent_num);

    put("disk_used", "mountpoint", "/", 1050, 95);
    eval(1050);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_INT(NOTIF_FAILURE, sent[0]->severity);
    EXPECT_EQ_STR("/ at 95% over 90 (failure)", notification_annotation_get(sent[0], "summary"));

    strbuf_t buf = STRBUF_CREATE;
    OK(notify_rules_to_json(&buf, false) == 0);
    OK(strstr(buf.ptr, "\"rule\":\"disk_used_high\"") != NULL);
    OK(strstr(buf.ptr, "\"group\":\"system\"") != NULL);
    OK(strstr(buf.ptr, "\"labels\":{\"mountpoint\":\"/\"}") != NULL);
    OK(strstr(buf.ptr, "\"severity\":\"failure\"") != NULL);
    OK(strstr(buf.ptr, "\"match\":null") != NULL);
    OK(strstr(buf.ptr, "\"disabled\":false") != NULL);
    OK(strstr(buf.ptr, "\"warning\":{\"state\":\"firing\",\"above\":85,\"for\":20}") != NULL);
    OK(strstr(buf.ptr, "\"failure\":{\"state\":\"firing\",\"above\":90,\"for\":0}") != NULL);
    OK(strstr(buf.ptr, "\"value\":95") != NULL);
    OK(strstr(buf.ptr, "\"missing\":false") != NULL);
    OK(strstr(buf.ptr, "\"error\":null") != NULL);
    strbuf_destroy(&buf);

    /* from failure to warning, that is still firing */
    put("disk_used", "mountpoint", "/", 1060, 88);
    eval(1060);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_INT(NOTIF_WARNING, sent[0]->severity);

    put("disk_used", "mountpoint", "/", 1070, 50);
    eval(1070);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_INT(NOTIF_OKAY, sent[0]->severity);
    EXPECT_EQ_STR("/ at 50% over  (ok)", notification_annotation_get(sent[0], "summary"));

    return 0;
}

DEF_TEST(cases)
{
    OK(setup("notification-rules site {\n"
             "    override disk_used_high {\n"
             "        match '{mountpoint=\"/srv\"}' {\n"
             "            failure {\n"
             "                above 98\n"
             "            }\n"
             "        }\n"
             "        match '{mountpoint=\"/data\"}' {\n"
             "            warning {\n"
             "                disable true\n"
             "            }\n"
             "        }\n"
             "    }\n"
             "}\n"
             "notification-rules system {\n"
             "    rule disk_used_high {\n"
             "        expr 'disk_used'\n"
             "        warning {\n"
             "            above 85\n"
             "        }\n"
             "        failure {\n"
             "            above 90\n"
             "        }\n"
             "        label case default\n"
             "        match '{mountpoint=\"/home\"}' {\n"
             "            failure {\n"
             "                above 95\n"
             "            }\n"
             "            label case home\n"
             "        }\n"
             "        match '{mountpoint=~\"/mnt/.*\"}' {\n"
             "            disable true\n"
             "        }\n"
             "        match '{mountpoint=\"/var\"}' {\n"
             "            label case var\n"
             "        }\n"
             "    }\n"
             "}\n"
             "notification-rules local {\n"
             "    override disk_used_high {\n"
             "        match '{mountpoint=\"/var\"}' {\n"
             "            failure {\n"
             "                above 91\n"
             "            }\n"
             "            label case local\n"
             "        }\n"
             "    }\n"
             "}\n") == 0);

    put("disk_used", "mountpoint", "/", 1000, 92);
    put("disk_used", "mountpoint", "/home", 1000, 92);
    put("disk_used", "mountpoint", "/mnt/usb", 1000, 99);
    put("disk_used", "mountpoint", "/srv", 1000, 97);
    put("disk_used", "mountpoint", "/data", 1000, 88);
    put("disk_used", "mountpoint", "/var", 1000, 92);
    put("disk_used", "mountpoint", "/tmp", 1000, 10);
    eval(1000);
    EXPECT_EQ_INT(4, sent_num);

    notification_t *n = sent_find("mountpoint", "/");
    OK(n != NULL);
    EXPECT_EQ_INT(NOTIF_FAILURE, n->severity);
    EXPECT_EQ_STR("default", notification_label_get(n, "case"));

    /* the level that the case does not set is the one of the rule */
    n = sent_find("mountpoint", "/home");
    OK(n != NULL);
    EXPECT_EQ_INT(NOTIF_WARNING, n->severity);
    EXPECT_EQ_STR("home", notification_label_get(n, "case"));

    n = sent_find("mountpoint", "/srv");
    OK(n != NULL);
    EXPECT_EQ_INT(NOTIF_WARNING, n->severity);

    /* the cases of an override go before the ones of the rule */
    n = sent_find("mountpoint", "/var");
    OK(n != NULL);
    EXPECT_EQ_INT(NOTIF_FAILURE, n->severity);
    EXPECT_EQ_STR("local", notification_label_get(n, "case"));

    OK(sent_find("mountpoint", "/mnt/usb") == NULL);
    OK(sent_find("mountpoint", "/data") == NULL);
    OK(sent_find("mountpoint", "/tmp") == NULL);

    /* the case of every series and the disabled ones are reported */
    strbuf_t buf = STRBUF_CREATE;
    OK(notify_rules_to_json(&buf, false) == 0);
    OK(strstr(buf.ptr, "{\"labels\":{\"mountpoint\":\"/\"},\"match\":null,"
                       "\"disabled\":false,\"severity\":\"failure\"") != NULL);
    OK(strstr(buf.ptr, "{\"labels\":{\"mountpoint\":\"/home\"},"
                       "\"match\":{\"selector\":\"{mountpoint=\\\"/home\\\"}\","
                       "\"source\":\"rule\",") != NULL);
    OK(strstr(buf.ptr, "{\"labels\":{\"mountpoint\":\"/var\"},"
                       "\"match\":{\"selector\":\"{mountpoint=\\\"/var\\\"}\","
                       "\"source\":\"override\",") != NULL);
    OK(strstr(buf.ptr, "\"disabled\":true,\"severity\":null,\"warning\":null,"
                       "\"failure\":null,\"value\":99,") != NULL);
    OK(strstr(buf.ptr, "\"warning\":null,\"failure\":{\"state\":\"inactive\",\"above\":90,"
                       "\"for\":0},\"value\":88,") != NULL);
    strbuf_destroy(&buf);

    /* a disabled series that is not returned anymore is forgotten */
    put("disk_used", "mountpoint", "/", 1030, 92);
    eval(1030);
    EXPECT_EQ_INT(3, sent_num);
    buf = STRBUF_CREATE;
    OK(notify_rules_to_json(&buf, false) == 0);
    OK(strstr(buf.ptr, "/mnt/usb") == NULL);
    OK(strstr(buf.ptr, "\"mountpoint\":\"/\"") != NULL);
    strbuf_destroy(&buf);

    return 0;
}

DEF_TEST(hysteresis)
{
    OK(setup("notification-rules system {\n"
             "    rule low {\n"
             "        expr 'free'\n"
             "        warning {\n"
             "            below 10\n"
             "            hysteresis 5\n"
             "        }\n"
             "    }\n"
             "}\n") == 0);

    put("free", NULL, NULL, 1000, 12);
    eval(1000);
    EXPECT_EQ_INT(0, sent_num);

    put("free", NULL, NULL, 1010, 9);
    eval(1010);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_INT(NOTIF_WARNING, sent[0]->severity);

    put("free", NULL, NULL, 1020, 14);
    eval(1020);
    EXPECT_EQ_INT(0, sent_num);

    put("free", NULL, NULL, 1030, 9);
    eval(1030);
    EXPECT_EQ_INT(0, sent_num);

    put("free", NULL, NULL, 1040, 16);
    eval(1040);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_INT(NOTIF_OKAY, sent[0]->severity);

    /* without firing there is no margin */
    put("free", NULL, NULL, 1050, 12);
    eval(1050);
    EXPECT_EQ_INT(0, sent_num);

    return 0;
}

DEF_TEST(keep_firing_and_refresh)
{
    OK(setup("notification-rules system {\n"
             "    rule high {\n"
             "        expr 'load'\n"
             "        failure {\n"
             "            above 10\n"
             "        }\n"
             "        keep-firing-for 20\n"
             "        refresh 30s\n"
             "    }\n"
             "}\n") == 0);

    put("load", NULL, NULL, 1000, 11);
    eval(1000);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_INT(NOTIF_FAILURE, sent[0]->severity);

    put("load", NULL, NULL, 1010, 11);
    eval(1010);
    EXPECT_EQ_INT(0, sent_num);

    put("load", NULL, NULL, 1020, 11);
    eval(1020);
    EXPECT_EQ_INT(0, sent_num);

    /* refresh */
    put("load", NULL, NULL, 1030, 11);
    eval(1030);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_INT(NOTIF_FAILURE, sent[0]->severity);

    put("load", NULL, NULL, 1040, 1);
    eval(1040);
    EXPECT_EQ_INT(0, sent_num);

    put("load", NULL, NULL, 1050, 1);
    eval(1050);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_INT(NOTIF_OKAY, sent[0]->severity);

    return 0;
}

DEF_TEST(missing)
{
    OK(setup("notification-rules system {\n"
             "    rule disk {\n"
             "        expr 'disk_used'\n"
             "        warning {\n"
             "            above 85\n"
             "        }\n"
             "        on-missing failure\n"
             "        missing-expire 60\n"
             "        match '{mountpoint=\"/tmp\"}' {\n"
             "            on-missing ok\n"
             "        }\n"
             "        match '{mountpoint=\"/keep\"}' {\n"
             "            on-missing keep\n"
             "        }\n"
             "    }\n"
             "}\n") == 0);

    put("disk_used", "mountpoint", "/", 1000, 50);
    put("disk_used", "mountpoint", "/tmp", 1000, 90);
    put("disk_used", "mountpoint", "/keep", 1000, 90);
    eval(1000);
    EXPECT_EQ_INT(2, sent_num);
    OK(sent_find("mountpoint", "/") == NULL);

    /* the last sample is still in the step of the query */
    eval(1010);
    EXPECT_EQ_INT(0, sent_num);

    eval(1020);
    EXPECT_EQ_INT(2, sent_num);
    notification_t *n = sent_find("mountpoint", "/");
    OK(n != NULL);
    EXPECT_EQ_INT(NOTIF_FAILURE, n->severity);
    EXPECT_EQ_STR("missing", notification_annotation_get(n, "reason"));
    n = sent_find("mountpoint", "/tmp");
    OK(n != NULL);
    EXPECT_EQ_INT(NOTIF_OKAY, n->severity);

    /* the series is back */
    put("disk_used", "mountpoint", "/", 1030, 50);
    eval(1030);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_INT(NOTIF_OKAY, sent[0]->severity);
    EXPECT_EQ_STR("/", notification_label_get(sent[0], "mountpoint"));

    eval(1040);
    EXPECT_EQ_INT(0, sent_num);

    eval(1050);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_INT(NOTIF_FAILURE, sent[0]->severity);
    EXPECT_EQ_STR("/", notification_label_get(sent[0], "mountpoint"));

    /* the instances are forgotten */
    eval(1060);
    EXPECT_EQ_INT(0, sent_num);

    eval(1070);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_INT(NOTIF_OKAY, sent[0]->severity);
    EXPECT_EQ_STR("/keep", notification_label_get(sent[0], "mountpoint"));
    EXPECT_EQ_STR("expired", notification_annotation_get(sent[0], "reason"));

    eval(1090);
    EXPECT_EQ_INT(0, sent_num);

    eval(1100);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_INT(NOTIF_OKAY, sent[0]->severity);
    EXPECT_EQ_STR("/", notification_label_get(sent[0], "mountpoint"));

    eval(1110);
    EXPECT_EQ_INT(0, sent_num);

    return 0;
}

/* The string of a key of a JSON object, or NULL. */
static const char *json_get(const xson_value_t *json, const char *key)
{
    if ((json == NULL) || (json->type != XSON_TYPE_OBJECT))
        return NULL;
    for (size_t i = 0; i < json->object.len; i++) {
        const xson_keyval_t *kv = &json->object.keyval[i];
        if ((strcmp(kv->key, key) == 0) && (kv->value.type == XSON_TYPE_STRING))
            return kv->value.string;
    }
    return NULL;
}

/* In an annotation {{x}} is escaped for a JSON string and {{{x}}} is not. In a
 * label nothing is escaped. */
DEF_TEST(template_escape)
{
    static const char *values[] = {
        "plain text/with ñ & <tags>",
        "said \"no\"",
        "dev-disk\\x2dhome",
        "C:\\",
        "one\ntwo\tthree\r\x01",
        "x\",\"state\":\"ok",
    };

    OK(setup("notification-rules system {\n"
             "    label group_copy \"{{msg}}\"\n"
             "    rule r {\n"
             "        expr 'load > 1'\n"
             "        label copy \"{{msg}}\"\n"
             "        label raw \"{{{msg}}}\"\n"
             "        annotation text \"{{{msg}}}\"\n"
             "        annotation ampersand \"{{&msg}}\"\n"
             "        annotation json '{\"m\":\"{{msg}}\",\"l\":{\"m\":\"{{labels.msg}}\"},"
                                     "\"s\":\"{{#msg}}<{{msg}}>{{/msg}}\",\"v\":\"{{value}}\"}'\n"
             "    }\n"
             "}\n") == 0);

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(values); i++) {
        put("load", "msg", values[i], 1000, 9);
    }
    eval(1000);
    EXPECT_EQ_INT(STATIC_ARRAY_SIZE(values), sent_num);

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(values); i++) {
        notification_t *n = sent_find("msg", values[i]);
        OK(n != NULL);
        EXPECT_EQ_STR(values[i], notification_label_get(n, "group_copy"));
        EXPECT_EQ_STR(values[i], notification_label_get(n, "copy"));
        EXPECT_EQ_STR(values[i], notification_label_get(n, "raw"));
        EXPECT_EQ_STR(values[i], notification_annotation_get(n, "text"));
        EXPECT_EQ_STR(values[i], notification_annotation_get(n, "ampersand"));

        /* The JSON is valid and has the same value. */
        char error[256];
        xson_value_t *json = xson_tree_parser(notification_annotation_get(n, "json"),
                                              error, sizeof(error));
        OK(json != NULL);
        EXPECT_EQ_INT(4, json->object.len);
        EXPECT_EQ_STR(values[i], json_get(json, "m"));
        char section[64];
        snprintf(section, sizeof(section), "<%s>", values[i]);
        EXPECT_EQ_STR(section, json_get(json, "s"));
        EXPECT_EQ_STR("9", json_get(json, "v"));
        xson_value_free(json);
    }

    return 0;
}

DEF_TEST(condition)
{
    OK(setup("notification-rules system {\n"
             "    label team \"{{group}}-ops\"\n"
             "    rule load_high {\n"
             "        expr 'load > cpus'\n"
             "        severity warning\n"
             "        for 10s\n"
             "        label kind \"{{#hostname}}host{{/hostname}}{{^hostname}}global{{/hostname}}\"\n"
             "        label empty \"{{nothing}}\"\n"
             "        annotation summary \"{{rule}} on {{labels.hostname}}: {{value}}"
                                         "{{#zone}} in {{zone}}{{/zone}}{{^zone}} nowhere{{/zone}}\"\n"
             "        match '{hostname=\"db1\"}' {\n"
             "            severity failure\n"
             "            for 0\n"
             "        }\n"
             "    }\n"
             "    rule silent {\n"
             "        expr 'absent(up{hostname=\"web9\"})'\n"
             "    }\n"
             "}\n") == 0);

    put("up", "hostname", "web9", 1000, 1);
    put("load", "hostname", "web1", 1000, 9);
    put("cpus", "hostname", "web1", 1000, 4);
    put2("load", "hostname", "db1", "zone", "a", 1000, 9);
    put2("cpus", "hostname", "db1", "zone", "a", 1000, 4);
    put("load", "hostname", "web2", 1000, 1);
    put("cpus", "hostname", "web2", 1000, 4);
    eval(1000);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_INT(NOTIF_FAILURE, sent[0]->severity);
    EXPECT_EQ_STR("load_high", sent[0]->name);
    EXPECT_EQ_STR("db1", notification_label_get(sent[0], "hostname"));
    EXPECT_EQ_STR("system-ops", notification_label_get(sent[0], "team"));
    EXPECT_EQ_STR("host", notification_label_get(sent[0], "kind"));
    OK(notification_label_get(sent[0], "empty") == NULL);
    EXPECT_EQ_STR("load_high on db1: 9 in a", notification_annotation_get(sent[0], "summary"));

    put("up", "hostname", "web9", 1010, 1);
    put("load", "hostname", "web1", 1010, 9);
    put("cpus", "hostname", "web1", 1010, 4);
    eval(1010);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_INT(NOTIF_WARNING, sent[0]->severity);
    EXPECT_EQ_STR("load_high on web1: 9 nowhere",
                  notification_annotation_get(sent[0], "summary"));

    /* web1 does not fulfill the condition and db1 and web9 are gone */
    put("load", "hostname", "web1", 1030, 1);
    put("cpus", "hostname", "web1", 1030, 4);
    eval(1030);
    EXPECT_EQ_INT(3, sent_num);
    notification_t *n = sent_find("hostname", "web1");
    OK(n != NULL);
    EXPECT_EQ_INT(NOTIF_OKAY, n->severity);
    n = sent_find("hostname", "db1");
    OK(n != NULL);
    EXPECT_EQ_INT(NOTIF_OKAY, n->severity);
    n = sent_find("hostname", "web9");
    OK(n != NULL);
    EXPECT_EQ_INT(NOTIF_FAILURE, n->severity);
    EXPECT_EQ_STR("silent", n->name);

    return 0;
}

static mql_timeseries_set_t *error_fetch(__attribute__((unused)) void *data,
                                         __attribute__((unused)) mql_budget_t *budget,
                                         __attribute__((unused)) const mql_fetch_t *fetch,
                                         int *error)
{
    if (error != NULL)
        *error = EIO;
    return NULL;
}

DEF_TEST(error)
{
    OK(setup("notification-rules system {\n"
             "    rule high {\n"
             "        expr 'load'\n"
             "        failure {\n"
             "            above 10\n"
             "        }\n"
             "        on-error warning\n"
             "    }\n"
             "    rule other {\n"
             "        expr 'load > 10'\n"
             "    }\n"
             "}\n") == 0);

    mql_source_t error_source = { .fetch = error_fetch };

    put("load", "hostname", "web1", 1000, 11);
    eval(1000);
    EXPECT_EQ_INT(2, sent_num);

    /* the state is kept: only the error of the rule is notified */
    sent_reset();
    notify_rules_eval(&error_source, TIME_T_TO_CDTIME_T(1010));
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_INT(NOTIF_WARNING, sent[0]->severity);
    EXPECT_EQ_STR("high", sent[0]->name);
    EXPECT_EQ_STR("error", notification_annotation_get(sent[0], "reason"));
    OK(notification_annotation_get(sent[0], "message") != NULL);

    strbuf_t buf = STRBUF_CREATE;
    OK(notify_rules_to_json(&buf, false) == 0);
    OK(strstr(buf.ptr, "\"error\":\"") != NULL);
    OK(strstr(buf.ptr, "\"failures\":1") != NULL);
    OK(strstr(buf.ptr, "\"severity\":\"failure\"") != NULL);
    strbuf_destroy(&buf);

    sent_reset();
    notify_rules_eval(&error_source, TIME_T_TO_CDTIME_T(1020));
    EXPECT_EQ_INT(0, sent_num);

    put("load", "hostname", "web1", 1030, 11);
    eval(1030);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_INT(NOTIF_OKAY, sent[0]->severity);
    EXPECT_EQ_STR("high", sent[0]->name);
    OK(notification_label_get(sent[0], "hostname") == NULL);

    return 0;
}

DEF_TEST(interval)
{
    OK(setup("notification-rules slow {\n"
             "    interval 1m\n"
             "    rule high {\n"
             "        expr 'load'\n"
             "        failure {\n"
             "            above 10\n"
             "        }\n"
             "    }\n"
             "}\n") == 0);

    put("load", NULL, NULL, 1000, 1);
    cdtime_t next = notify_rules_eval(mdb_source(mdb), TIME_T_TO_CDTIME_T(1000));
    OK(next == TIME_T_TO_CDTIME_T(1060));

    /* it is not the time of the group */
    put("load", NULL, NULL, 1010, 11);
    eval(1010);
    EXPECT_EQ_INT(0, sent_num);

    eval(1060);
    EXPECT_EQ_INT(1, sent_num);

    return 0;
}

DEF_TEST(rule_interval)
{
    OK(setup("notification-rules system {\n"
             "    interval 10\n"
             "    delay 30\n"
             "    rule fast {\n"
             "        expr 'load'\n"
             "        failure {\n"
             "            above 10\n"
             "        }\n"
             "        refresh 10\n"
             "    }\n"
             "    rule slow {\n"
             "        expr 'load'\n"
             "        interval 30\n"
             "        failure {\n"
             "            above 10\n"
             "        }\n"
             "        refresh 10\n"
             "    }\n"
             "    rule late {\n"
             "        expr 'load'\n"
             "        delay 1m\n"
             "        failure {\n"
             "            above 10\n"
             "        }\n"
             "    }\n"
             "    rule now {\n"
             "        expr 'load'\n"
             "        delay 0\n"
             "        failure {\n"
             "            above 10\n"
             "        }\n"
             "    }\n"
             "}\n") == 0);

    cdtime_t next = notify_rules_start(TIME_T_TO_CDTIME_T(1000));
    OK(next == TIME_T_TO_CDTIME_T(1000));

    /* only the rule without delay */
    put("load", NULL, NULL, 1000, 11);
    eval(1000);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_STR("now", sent[0]->name);

    put("load", NULL, NULL, 1010, 11);
    put("load", NULL, NULL, 1020, 11);
    eval(1020);
    EXPECT_EQ_INT(0, sent_num);

    /* the delay of the group */
    put("load", NULL, NULL, 1030, 11);
    eval(1030);
    EXPECT_EQ_INT(2, sent_num);
    OK(sent_find(NULL, NULL) != NULL);
    OK(strcmp(sent[0]->name, "late") != 0);
    OK(strcmp(sent[1]->name, "late") != 0);

    /* the rule with its own interval is not evaluated, the other one
       repeats its notification */
    put("load", NULL, NULL, 1040, 11);
    eval(1040);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_STR("fast", sent[0]->name);

    put("load", NULL, NULL, 1050, 11);
    eval(1050);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_STR("fast", sent[0]->name);

    /* the interval of the rule, and the delay of the last rule */
    put("load", NULL, NULL, 1060, 11);
    eval(1060);
    EXPECT_EQ_INT(3, sent_num);

    return 0;
}

/* The time of the evaluations does not drift when they are late, the ones that
 * were lost are not recovered and the order is the one of the configuration */
DEF_TEST(schedule)
{
    OK(setup("notification-rules system {\n"
             "    interval 10\n"
             "    rule c {\n"
             "        expr 'load > 10'\n"
             "        refresh 10\n"
             "    }\n"
             "    rule a {\n"
             "        expr 'load > 10'\n"
             "        refresh 10\n"
             "    }\n"
             "    rule b {\n"
             "        expr 'load > 10'\n"
             "        refresh 10\n"
             "    }\n"
             "}\n") == 0);

    OK(notify_rules_start(TIME_T_TO_CDTIME_T(1000)) == TIME_T_TO_CDTIME_T(1010));

    static const uint64_t times[][2] = { {1010, 1020}, {1023, 1030}, {1030, 1040}, {1065, 1070} };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(times); i++) {
        put("load", NULL, NULL, times[i][0] - (times[i][0] % 10), 11);
        sent_reset();
        cdtime_t next = notify_rules_eval(mdb_source(mdb), TIME_T_TO_CDTIME_T(times[i][0]));
        OK(next == TIME_T_TO_CDTIME_T(times[i][1]));
        EXPECT_EQ_INT(3, sent_num);
        EXPECT_EQ_STR("c", sent[0]->name);
        EXPECT_EQ_STR("a", sent[1]->name);
        EXPECT_EQ_STR("b", sent[2]->name);
        OK(sent[0]->time == TIME_T_TO_CDTIME_T(times[i][1] - 10));
    }

    return 0;
}

static pthread_mutex_t block_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t block_cond = PTHREAD_COND_INITIALIZER;
static int block_fast;       /* notifications of the rule "fast" */
static int block_slow;       /* evaluations of the rule "slow" at the same time */
static bool block_overlap;
static bool block_timeout;
static bool block_done;

/* The rule "slow" does not finish until the rule "fast" has been evaluated
 * three times */
static int block_dispatch(const notification_t *n)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 20;

    pthread_mutex_lock(&block_lock);
    if (strcmp(n->name, "fast") == 0) {
        block_fast++;
        pthread_cond_broadcast(&block_cond);
    } else {
        if (++block_slow > 1)
            block_overlap = true;
        while ((block_fast < 3) && !block_timeout) {
            if (pthread_cond_timedwait(&block_cond, &block_lock, &ts) != 0)
                block_timeout = true;
        }
        block_slow--;
        block_done = true;
        pthread_cond_broadcast(&block_cond);
    }
    pthread_mutex_unlock(&block_lock);

    return 0;
}

DEF_TEST(threads)
{
    OK(setup("notification-rules system {\n"
             "    interval 1\n"
             "    step 1m\n"
             "    delay 0\n"
             "    rule slow {\n"
             "        expr 'load > 10'\n"
             "        refresh 1\n"
             "    }\n"
             "    rule fast {\n"
             "        expr 'load > 10'\n"
             "        refresh 1\n"
             "    }\n"
             "}\n") == 0);
    notify_rules_set_dispatch(block_dispatch);
    put("load", NULL, NULL, (uint64_t)time(NULL), 11);

    /* it is limited to the number of rules */
    threads_option = 8;
    OK(notify_rules_init() == 0);

    pthread_mutex_lock(&block_lock);
    while (!block_done)
        pthread_cond_wait(&block_cond, &block_lock);
    pthread_mutex_unlock(&block_lock);

    strbuf_t buf = STRBUF_CREATE;
    OK(notify_rules_to_json(&buf, false) == 0);
    OK(strstr(buf.ptr, "\"rule\":\"slow\"") != NULL);
    strbuf_destroy(&buf);

    notify_rules_shutdown();

    OK(!block_timeout);
    OK(!block_overlap);
    OK(block_fast >= 3);

    /* it can start again, and an invalid number of threads is one thread */
    OK(setup("notification-rules system {\n"
             "    rule high {\n"
             "        expr 'load > 10'\n"
             "    }\n"
             "}\n") == 0);
    threads_option = 0;
    OK(notify_rules_init() == 0);
    notify_rules_shutdown();
    threads_option = 1;

    return 0;
}

DEF_TEST(rule_step)
{
    OK(setup("notification-rules system {\n"
             "    interval 10\n"
             "    rule narrow {\n"
             "        expr 'load'\n"
             "        failure {\n"
             "            above 10\n"
             "        }\n"
             "    }\n"
             "    rule wide {\n"
             "        expr 'load'\n"
             "        step 1m\n"
             "        failure {\n"
             "            above 10\n"
             "        }\n"
             "    }\n"
             "}\n") == 0);

    put("load", NULL, NULL, 1000, 11);
    eval(1000);
    EXPECT_EQ_INT(2, sent_num);

    /* the sample is out of the step of the first rule, two intervals */
    eval(1030);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_STR("narrow", sent[0]->name);
    EXPECT_EQ_INT(NOTIF_OKAY, sent[0]->severity);

    eval(1060);
    EXPECT_EQ_INT(1, sent_num);
    EXPECT_EQ_STR("wide", sent[0]->name);
    EXPECT_EQ_INT(NOTIF_OKAY, sent[0]->severity);

    return 0;
}

DEF_TEST(config_errors)
{
    OK1(setup("notification-rules a {\n"
              "    rule r {\n"
              "        expr 'load > 1'\n"
              "        interval 0\n"
              "    }\n"
              "}\n") != 0, "interval 0 in a rule");

    OK1(setup("notification-rules a {\n"
              "    interval 0\n"
              "}\n") != 0, "interval 0 in a group");

    OK1(setup("notification-rules a {\n"
              "    rule r {\n"
              "        expr 'load > 1'\n"
              "        match '{a=\"b\"}' {\n"
              "            interval 30\n"
              "        }\n"
              "    }\n"
              "}\n") != 0, "interval in a match");

    OK1(setup("notification-rules a {\n"
              "    rule r {\n"
              "        expr 'load >'\n"
              "    }\n"
              "}\n") != 0, "invalid expr");

    OK1(setup("notification-rules a {\n"
              "    rule r {\n"
              "        for 10\n"
              "    }\n"
              "}\n") != 0, "rule without expr");

    OK1(setup("notification-rules a {\n"
              "    override r {\n"
              "        match '{a=\"b\"}' {\n"
              "            disable true\n"
              "        }\n"
              "    }\n"
              "}\n") != 0, "override of a rule that does not exist");

    OK1(setup("notification-rules a {\n"
              "    rule r {\n"
              "        expr 'load'\n"
              "        warning {\n"
              "            above 1\n"
              "        }\n"
              "        severity warning\n"
              "    }\n"
              "}\n") != 0, "severity with levels");

    OK1(setup("notification-rules a {\n"
              "    rule r {\n"
              "        expr 'load'\n"
              "        warning {\n"
              "            for 10\n"
              "        }\n"
              "    }\n"
              "}\n") != 0, "level without threshold");

    OK1(setup("notification-rules a {\n"
              "    rule r {\n"
              "        expr 'load > 1'\n"
              "        on-missing failure\n"
              "    }\n"
              "}\n") != 0, "on-missing without levels");

    OK1(setup("notification-rules a {\n"
              "    rule r {\n"
              "        expr 'load > 1'\n"
              "        match '{a=\"b\"}' {\n"
              "            severity warning\n"
              "        }\n"
              "    }\n"
              "}\n"
              "notification-rules b {\n"
              "    override r {\n"
              "        match '{a=\"c\"}' {\n"
              "            failure {\n"
              "                above 1\n"
              "            }\n"
              "        }\n"
              "    }\n"
              "}\n") != 0, "levels in a case of a rule without them");

    OK1(setup("notification-rules a {\n"
              "    rule r {\n"
              "        expr 'load > 1'\n"
              "        annotation summary \"{{#a}}unclosed\"\n"
              "    }\n"
              "}\n") != 0, "invalid template");

    /* The same rule with a valid template, and with a partial: there are no
     * partials to include, so it is an error and not an empty text. */
    OK1(setup("notification-rules a {\n"
              "    rule r {\n"
              "        expr 'load > 1'\n"
              "        annotation summary \"{{#a}}closed{{/a}}\"\n"
              "        failure {\n"
              "            above 1\n"
              "        }\n"
              "    }\n"
              "}\n") == 0, "valid template");

    OK1(setup("notification-rules a {\n"
              "    rule r {\n"
              "        expr 'load > 1'\n"
              "        annotation summary \"{{#a}}{{>part}}{{/a}}\"\n"
              "        failure {\n"
              "            above 1\n"
              "        }\n"
              "    }\n"
              "}\n") != 0, "template with a partial");

    OK1(setup("notification-rules a {\n"
              "    rule r {\n"
              "        expr 'load > 1'\n"
              "        for 5x\n"
              "    }\n"
              "}\n") != 0, "invalid duration");
    OK1(setup("notification-rules a {\n"
              "    rule r {\n"
              "        expr 'load > 1'\n"
              "        for \"5m\"\n"
              "    }\n"
              "}\n") != 0, "quoted duration");
    OK1(setup("notification-rules a {\n"
              "    rule r {\n"
              "        expr 'load > 1'\n"
              "        for 5 m\n"
              "    }\n"
              "}\n") != 0, "duration with a space");
    OK1(setup("notification-rules a {\n"
              "    rule r {\n"
              "        expr 'load > 1'\n"
              "        for 5kB\n"
              "    }\n"
              "}\n") != 0, "size as duration");

    OK1(setup("notification-rules a {\n"
              "    rule r {\n"
              "        expr 'load > 1'\n"
              "    }\n"
              "}\n"
              "notification-rules b {\n"
              "    rule r {\n"
              "        expr 'load > 2'\n"
              "    }\n"
              "}\n") != 0, "duplicated rule");

    OK1(setup("notification-rules a {\n"
              "    rule r {\n"
              "        expr 'load > 1'\n"
              "        match 'load{' {\n"
              "            disable true\n"
              "        }\n"
              "    }\n"
              "}\n") != 0, "invalid match");

    OK1(setup("notification-rules a {\n"
              "    interval 30\n"
              "    step 2m\n"
              "    rule r {\n"
              "        expr 'load > 1'\n"
              "        for 5m\n"
              "        keep-firing-for 1h30m\n"
              "        refresh 3600\n"
              "    }\n"
              "}\n") == 0, "durations");

    return 0;
}

int main(void)
{
    RUN_TEST(levels);
    RUN_TEST(cases);
    RUN_TEST(hysteresis);
    RUN_TEST(keep_firing_and_refresh);
    RUN_TEST(missing);
    RUN_TEST(template_escape);
    RUN_TEST(condition);
    RUN_TEST(error);
    RUN_TEST(interval);
    RUN_TEST(rule_interval);
    RUN_TEST(schedule);
    RUN_TEST(threads);
    RUN_TEST(rule_step);
    RUN_TEST(config_errors);

    sent_reset();
    notify_rules_free();
    if (mdb != NULL) {
        mdb_shutdown(mdb);
        mdb_free(mdb);
        mdb = NULL;
    }

    END_TEST;
}
