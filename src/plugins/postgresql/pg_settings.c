// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2025 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/strbuf.h"

#include <libpq-fe.h>

static void normalize (const char *unit, double *value, char **suffix)
{
    double mul = 1.0;
    double div = 1.0;

    switch (unit[0]) {
    case 'u':
        if ((unit[1] == 's') && (unit[2] == '\0')) {
            div = 1000000.0;
            *suffix = "_seconds";
        }
        break;
    case 's':
        if (unit[1] == '\0')
            *suffix = "_seconds";
        break;
    case 'm':
        if ((unit[1] == 's') && (unit[2] == '\0')) {
            div = 1000.0;
            *suffix = "_seconds";
        } else if ((unit[1] == 'i') && (unit[2] == 'n') && (unit[3] == '\0')) {
            mul = 60.0;
            *suffix = "_seconds";
        }
        break;
    case 'h':
        if (unit[1] == '\0') {
            mul = 3600.0;
            *suffix = "_seconds";
        }
        break;
    case 'd':
        if (unit[1] == '\0') {
            mul = 86400.0;
            *suffix = "_seconds";
        }
        break;
    case 'B':
        if (unit[1] == '\0')
            *suffix = "_bytes";
        break;
    case 'k':
        if ((unit[1] == 'B') && (unit[2] == '\0')) {
            mul = 1024.0;
            *suffix = "_bytes";
        }
        break;
    case 'M':
        if ((unit[1] == 'B') && (unit[2] == '\0')) {
            mul = 1048576.0;
            *suffix = "_bytes";
        }
        break;
    case 'G':
        if ((unit[1] == 'B') && (unit[2] == '\0')) {
            mul = 1073741824.0;
            *suffix = "_bytes";
        }
        break;
    case 'T':
        if ((unit[1] == 'B') && (unit[2] == '\0')) {
            mul = 1099511627776.0;
            *suffix = "_bytes";
        }
        break;
    case '1':
        if ((unit[1] == 'k') && (unit[2] == 'B') && (unit[3] == '\0')) {
            mul = 1024.0;
            *suffix = "_bytes";
        } else if ((unit[1] == '6') && (unit[2] == 'k') && (unit[3] == 'B') && (unit[4] == '\0')) {
            mul = 16384.0;
            *suffix = "_bytes";
        } else if ((unit[1] == '6') && (unit[2] == 'M') && (unit[3] == 'B') && (unit[4] == '\0')) {
            mul = 16777216.0;
            *suffix = "_bytes";
        }
        break;
    case '2':
        if ((unit[1] == 'k') && (unit[2] == 'B') && (unit[3] == '\0')) {
            mul = 2048.0;
            *suffix = "_bytes";
        }
        break;
    case '3':
        if ((unit[1] == '2') && (unit[2] == 'k') && (unit[3] == 'B') && (unit[4] == '\0')) {
            mul = 32768.0;
            *suffix = "_bytes";
        } else if ((unit[1] == '2') && (unit[2] == 'M') && (unit[3] == 'B') && (unit[4] == '\0')) {
            mul = 33554432.0;
            *suffix = "_bytes";
        }
        break;
    case '4':
        if ((unit[1] == 'k') && (unit[2] == 'B') && (unit[3] == '\0')) {
            mul = 4096.0;
            *suffix = "_bytes";
        }
        break;
    case '6':
        if ((unit[1] == '4') && (unit[2] == 'k') && (unit[3] == 'B') && (unit[4] == '\0')) {
            mul = 65536.0;
            *suffix = "_bytes";
        } else if ((unit[1] == '4') && (unit[2] == 'M') && (unit[3] == 'B') && (unit[4] == '\0')) {
            mul = 67108864.0;
            *suffix = "_bytes";
        }
        break;
    case '8':
        if ((unit[1] == 'k') && (unit[2] == 'B') && (unit[3] == '\0')) {
            mul = 8192.0;
            *suffix = "_bytes";
        }
        break;
    }

    /* PostgreSQL uses -1 as a sentinel for disabled/unset parameters; do not scale it. */
    if (*value != -1.0) {
        if (div != 1.0)
            *value /= div;
        else if (mul != 1.0)
            *value *= mul;
    }
}

int pg_settings(PGconn *conn, int version, plugin_filter_t *filter, label_set_t *labels,
                              cdtime_t submit)
{
    if (version < 70300)
        return 0;

    char *stmt = "SELECT name, setting, unit, short_desc, vartype "
                 "  FROM pg_settings "
                 " WHERE vartype IN ('bool', 'integer', 'real')";

    PGresult *res = PQprepare(conn, "", stmt, 0, NULL);
    if (PQresultStatus(res) != PGRES_COMMAND_OK) {
        PLUGIN_ERROR("PQprepare failed: %s", PQerrorMessage(conn));
        PQclear(res);
        return -1;
    }

    PQclear(res);

    res = PQexecPrepared(conn, "", 0, NULL, NULL, NULL, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        PLUGIN_ERROR("PQexecPrepared failed: %s", PQerrorMessage(conn));
        PQclear(res);
        return -1;
    }

    int fields = PQnfields(res);
    if (fields < 5) {
        PQclear(res);
        return 0;
    }

    for (int i = 0; i < PQntuples(res); i++) {
        if (PQgetisnull(res, i, 0))
            continue;
        char *pg_name = PQgetvalue(res, i, 0);

        if (PQgetisnull(res, i, 1))
            continue;
        char *pg_setting = PQgetvalue(res, i, 1);

        char *pg_unit = NULL;
        if (!PQgetisnull(res, i, 2))
            pg_unit = PQgetvalue(res, i, 2);

        char *pg_help = NULL;
        if (!PQgetisnull(res, i, 3))
            pg_help = PQgetvalue(res, i, 3);

        if (PQgetisnull(res, i, 4))
            continue;
        char *pg_vartype = PQgetvalue(res, i, 4);

        char *suffix = NULL;
        value_t value = {0};

        if (strcmp(pg_vartype, "bool") == 0) {
            value = VALUE_GAUGE(strcmp(pg_setting, "on") == 0 ? 1 : 0);
        } else if ((strcmp(pg_vartype, "integer") == 0) || (strcmp(pg_vartype, "real") == 0)) {
            char *endptr = NULL;
            double number = (double)strtod(pg_setting, &endptr);
            if (pg_setting == endptr) {
                PLUGIN_DEBUG("Failed to parse string as double: \"%s\".", pg_setting);
                continue;
            } else if ((NULL != endptr) && ('\0' != *endptr)) {
                PLUGIN_DEBUG("Ignoring trailing garbage \"%s\" after double value. "
                             "Input string was \"%s\".", endptr, pg_setting);
            }

            if ((pg_unit != NULL) && (pg_unit[0] != '\0'))
                normalize(pg_unit, &number, &suffix);

            value = VALUE_GAUGE(number);
        } else {
            continue;
        }

        char name[512];
        sstrncpy(name, pg_name, sizeof(name));
        char *c = name;
        while (*c != '\0') {
            if ((*c == '.') || (*c == '-'))
                *c = '_';
            else
                *c = (char)tolower((unsigned char)*c);
            c++;
        }

        char full_name[1024];
        strbuf_t full_buf = STRBUF_CREATE_STATIC(full_name);
        strbuf_putstr(&full_buf, "pg_settings_");
        strbuf_putstr(&full_buf, name);
        if (suffix != NULL)
            strbuf_putstr(&full_buf, suffix);

        metric_family_t fam = {
            .name = full_buf.ptr,
            .type = METRIC_TYPE_GAUGE,
            .help = pg_help
        };

        metric_family_append(&fam, value, labels, NULL);
        plugin_dispatch_metric_family_filtered(&fam, filter, submit);
    }

    PQclear(res);

    return 0;
}
