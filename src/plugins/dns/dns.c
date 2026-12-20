// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright 1998 by the Massachusetts Institute of Technology.
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

// Based on adig

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/strbuf.h"
#include "libexpr/expr.h"

#ifdef HAVE_NETINET_IN_H
#  include <netinet/in.h>
#endif
#ifdef HAVE_ARPA_INET_H
#  include <arpa/inet.h>
#endif
#ifdef HAVE_NETDB_H
#  include <netdb.h>
#endif

#include <poll.h>

#include <ares.h>
#include <ares_dns.h>

#define QFIXEDSZ  4
#define HFIXEDSZ  12  /* #/bytes of fixed data in header */
#define RRFIXEDSZ 10  /* #/bytes of fixed data in r record */

#ifndef MAX_IP6_RR
#define MAX_IP6_RR  (16*sizeof(".x.x") + sizeof(".IP6.ARPA") + 1)
#endif

enum {
    FAM_DNS_QUERY_TIME_SECONDS,
    FAM_DNS_QUERY_SUCCESS,
    FAM_DNS_QUERY_VALIDATION,
    FAM_DNS_MAX,
};

static metric_family_t fams[FAM_DNS_MAX] = {
    [FAM_DNS_QUERY_TIME_SECONDS] = {
        .name = "dns_query_time_seconds",
        .type = METRIC_TYPE_GAUGE,
        .help = "DNS lookup time in seconds.",
    },
    [FAM_DNS_QUERY_SUCCESS] = {
        .name = "dns_query_success",
        .type = METRIC_TYPE_GAUGE,
        .help = "Was this DNS query successful or not, 1 for success or 0 for failure.",
    },
    [FAM_DNS_QUERY_VALIDATION] = {
        .name = "dns_query_validation",
        .type = METRIC_TYPE_GAUGE,
        .help = "Was the validation for this DNS query successful or not, "
                "1 for success or 0 for failure.",
    },
};

struct dns_ctx_s;
typedef struct dns_ctx_s dns_ctx_t;

struct nv {
    char *name;
    int value;
};

typedef struct {
    char *host;
    uint32_t ttl;
    uint16_t class;
    uint16_t type;
    union {
        struct {
            char *name;
        } cname;
        struct {
            char *hardware;
            char *os;
        } hinfo;
        struct {
            char *mailbox;
            char *error_mailbox;
        } minfo;
        struct {
            uint16_t priority;
            char *mailserver;
        } mx;
        struct {
            char *master;
            char *responsible;
            uint32_t serial;
            uint32_t refresh_interval;
            uint32_t retry_interval;
            uint32_t expire_interval;
            uint32_t negative_caching_ttl;
        } soa;
        struct {
            char *data;
        } txt;
        struct {
            uint8_t flags;
            char *flag;
            char *value;
        } caa;
        struct {
            char address[46];
        } a;
        struct {
            uint16_t priority;
            uint16_t weight;
            uint16_t port;
            char *target;
        } srv;
        struct {
            uint16_t priority;
            uint16_t weight;
            char *target;
        } uri;
        struct {
            uint16_t order;
            uint16_t preference;
            char *flags;
            char *service;
            char *regex;
            char *replacement;
        } naptr;
    };
} dns_rr_t;

typedef struct {
    char *name;
    uint16_t class;
    uint16_t type;
} dns_qd_t;

typedef struct {
    cdtime_t query_time;
    bool has_message; /* false if only the result of the query is known */
    uint16_t id;
    uint16_t rcode;
    uint8_t opcode;
    struct {
        uint8_t qr;
        uint8_t aa;
        uint8_t tc;
        uint8_t rd;
        uint8_t ra;
        uint8_t ad;
        uint8_t cd;
    } flags;
    size_t question_qd_len;
    dns_qd_t *question_qd;
    size_t answer_rr_len;
    dns_rr_t *answer_rr;
    size_t authority_rr_len;
    dns_rr_t *authority_rr;
    size_t additional_rr_len;
    dns_rr_t *additional_rr;
} dns_response_t;

typedef struct {
    char *query;
    cdtime_t start;
    dns_ctx_t *ctx;
    int type;
    int class;
    label_set_t labels;

    dns_response_t response;
    expr_t *expr;
} dns_query_t;

struct dns_ctx_s {
    char *instance;

    dns_query_t **queries;
    size_t queries_num;

    strbuf_t servers;

    label_set_t labels;
    plugin_filter_t *filter;

    int optmask;
    struct ares_options options;

    metric_family_t fams[FAM_DNS_MAX];
};

enum {
    T_A        = 1,
    T_NS       = 2,
    T_MD       = 3,
    T_MF       = 4,
    T_CNAME    = 5,
    T_SOA      = 6,
    T_MB       = 7,
    T_MG       = 8,
    T_MR       = 9,
    T_NULL     = 10,
    T_WKS      = 11,
    T_PTR      = 12,
    T_HINFO    = 13,
    T_MINFO    = 14,
    T_MX       = 15,
    T_TXT      = 16,
    T_RP       = 17,
    T_AFSDB    = 18,
    T_X25      = 19,
    T_ISDN     = 20,
    T_RT       = 21,
    T_NSAP     = 22,
    T_NSAP_PTR = 23,
    T_SIG      = 24,
    T_KEY      = 25,
    T_PX       = 26,
    T_GPOS     = 27,
    T_AAAA     = 28,
    T_LOC      = 29,
    T_NXT      = 30,
    T_EID      = 31,
    T_NIMLOC   = 32,
    T_SRV      = 33,
    T_ATMA     = 34,
    T_NAPTR    = 35,
    T_KX       = 36,
    T_CERT     = 37,
    T_A6       = 38,
    T_DNAME    = 39,
    T_SINK     = 40,
    T_OPT      = 41,
    T_APL      = 42,
    T_DS       = 43,
    T_SSHFP    = 44,
    T_RRSIG    = 46,
    T_NSEC     = 47,
    T_DNSKEY   = 48,
    T_TKEY     = 249,
    T_TSIG     = 250,
    T_IXFR     = 251,
    T_AXFR     = 252,
    T_MAILB    = 253,
    T_MAILA    = 254,
    T_ANY      = 255,
    T_URI      = 256,
    T_CAA      = 257
};

enum {
    C_IN    = 1,
    C_CHAOS = 3,
    C_HS    = 4,
    C_NONE  = 254,
    C_ANY   = 255,
};

enum {
    RC_NOERROR  = 0,
    RC_SERVFAIL = 2,
    RC_NXDOMAIN = 3,
};

static const struct nv dns_types[] = {
    { "A",        T_A        },
    { "NS",       T_NS       },
    { "MD",       T_MD       },
    { "MF",       T_MF       },
    { "CNAME",    T_CNAME    },
    { "SOA",      T_SOA      },
    { "MB",       T_MB       },
    { "MG",       T_MG       },
    { "MR",       T_MR       },
    { "NULL",     T_NULL     },
    { "WKS",      T_WKS      },
    { "PTR",      T_PTR      },
    { "HINFO",    T_HINFO    },
    { "MINFO",    T_MINFO    },
    { "MX",       T_MX       },
    { "TXT",      T_TXT      },
    { "RP",       T_RP       },
    { "AFSDB",    T_AFSDB    },
    { "X25",      T_X25      },
    { "ISDN",     T_ISDN     },
    { "RT",       T_RT       },
    { "NSAP",     T_NSAP     },
    { "NSAP_PTR", T_NSAP_PTR },
    { "SIG",      T_SIG      },
    { "KEY",      T_KEY      },
    { "PX",       T_PX       },
    { "GPOS",     T_GPOS     },
    { "AAAA",     T_AAAA     },
    { "LOC",      T_LOC      },
    { "SRV",      T_SRV      },
    { "AXFR",     T_AXFR     },
    { "MAILB",    T_MAILB    },
    { "MAILA",    T_MAILA    },
    { "NAPTR",    T_NAPTR    },
    { "DS",       T_DS       },
    { "SSHFP",    T_SSHFP    },
    { "RRSIG",    T_RRSIG    },
    { "NSEC",     T_NSEC     },
    { "DNSKEY",   T_DNSKEY   },
    { "CAA",      T_CAA      },
    { "URI",      T_URI      },
    { "ANY",      T_ANY      }
};
static size_t dns_types_size = STATIC_ARRAY_SIZE(dns_types);

static const struct nv dns_classes[] = {
    { "IN",    C_IN    },
    { "CHAOS", C_CHAOS },
    { "HS",    C_HS    },
    { "ANY",   C_ANY   }
};
static size_t dns_classes_size = STATIC_ARRAY_SIZE(dns_classes);

static const struct nv dns_constants[] = {
    { "A",           T_A        },
    { "NS",          T_NS       },
    { "MD",          T_MD       },
    { "MF",          T_MF       },
    { "CNAME",       T_CNAME    },
    { "SOA",         T_SOA      },
    { "MB",          T_MB       },
    { "MG",          T_MG       },
    { "MR",          T_MR       },
    { "NULL",        T_NULL     },
    { "WKS",         T_WKS      },
    { "PTR",         T_PTR      },
    { "HINFO",       T_HINFO    },
    { "MINFO",       T_MINFO    },
    { "MX",          T_MX       },
    { "TXT",         T_TXT      },
    { "RP",          T_RP       },
    { "AFSDB",       T_AFSDB    },
    { "X25",         T_X25      },
    { "ISDN",        T_ISDN     },
    { "RT",          T_RT       },
    { "NSAP",        T_NSAP     },
    { "NSAP_PTR",    T_NSAP_PTR },
    { "SIG",         T_SIG      },
    { "KEY",         T_KEY      },
    { "PX",          T_PX       },
    { "GPOS",        T_GPOS     },
    { "AAAA",        T_AAAA     },
    { "LOC",         T_LOC      },
    { "NXT",         T_NXT      },
    { "EID",         T_EID      },
    { "NIMLOC",      T_NIMLOC   },
    { "SRV",         T_SRV      },
    { "ATMA",        T_ATMA     },
    { "AXFR",        T_AXFR     },
    { "MAILB",       T_MAILB    },
    { "MAILA",       T_MAILA    },
    { "NAPTR",       T_NAPTR    },
    { "KX",          T_KX       },
    { "CERT",        T_CERT     },
    { "A6",          T_A6       },
    { "DNAME",       T_DNAME    },
    { "SINK",        T_SINK     },
    { "OPT",         T_OPT      },
    { "APL",         T_APL      },
    { "DS",          T_DS       },
    { "SSHFP",       T_SSHFP    },
    { "RRSIG",       T_RRSIG    },
    { "NSEC",        T_NSEC     },
    { "DNSKEY",      T_DNSKEY   },
    { "TKEY",        T_TKEY     },
    { "TSIG",        T_TSIG     },
    { "IXFR",        T_IXFR     },
    { "CAA",         T_CAA      },
    { "URI",         T_URI      },
    { "ANY",         T_ANY      },
    { "IN",          C_IN       },
    { "CHAOS",       C_CHAOS    },
    { "HS",          C_HS       },
    { "NONE",        C_NONE     },
    { "QUERY",       0          },
    { "IQUERY",      1          },
    { "STATUS",      2          },
    { "NOTIFY",      4          },
    { "UPDATE",      5          },
    { "UPDATEA",     9          },
    { "UPDATED",    10          },
    { "UPDATEDA",   11          },
    { "UPDATEM",    12          },
    { "UPDATEMA",   13          },
    { "ZONEINIT",   14          },
    { "ZONEREF",    15          },
    { "NOERROR",     0          },
    { "FORMERR",     1          },
    { "SERVFAIL",    2          },
    { "NXDOMAIN",    3          },
    { "NOTIMP",      4          },
    { "REFUSED",     5          },
    { "YXDOMAIN",    6          },
    { "YXRRSET",     7          },
    { "NXRRSET",     8          },
    { "NOTAUTH",     9          },
    { "NOTZONE",    10          },
    { "DSOTYPENI",  11          },
    { "BADVERS",    16          },
    { "BADSIG",     16          },
    { "BADKEY",     17          },
    { "BADTIME",    18          },
    { "BADMODE",    19          },
    { "BADNAME",    20          },
    { "BADALG",     21          },
    { "BADTRUNC",   22          },
    { "BADCOOKIE",  23          },
};
static size_t dns_constants_size = STATIC_ARRAY_SIZE(dns_constants);

static void dns_rr_reset(dns_rr_t *rr)
{
    if (rr == NULL)
        return;

    if (rr->host)
        ares_free_string(rr->host);

    switch (rr->type) {
    case T_CNAME:
    case T_MB:
    case T_MD:
    case T_MF:
    case T_MG:
    case T_MR:
    case T_NS:
    case T_PTR:
        if (rr->cname.name !=NULL)
            ares_free_string(rr->cname.name);
        break;
    case T_HINFO:
        if (rr->hinfo.hardware != NULL)
            ares_free_string(rr->hinfo.hardware);
        if (rr->hinfo.os != NULL)
            ares_free_string(rr->hinfo.os);
        break;
    case T_MINFO:
        if (rr->minfo.mailbox != NULL)
            ares_free_string(rr->minfo.mailbox);
        if (rr->minfo.error_mailbox != NULL)
            ares_free_string(rr->minfo.error_mailbox);
        break;
    case T_MX:
        if (rr->mx.mailserver != NULL)
            ares_free_string(rr->mx.mailserver);
        break;
    case T_SOA:
        if (rr->soa.master != NULL)
            ares_free_string(rr->soa.master);
        if (rr->soa.responsible != NULL)
            ares_free_string(rr->soa.responsible);
        break;
    case T_TXT:
        if (rr->txt.data)
            free(rr->txt.data);
        break;
    case T_CAA:
        if (rr->caa.flag != NULL)
            ares_free_string(rr->caa.flag);
        if (rr->caa.value != NULL)
            free(rr->caa.value);
        break;
    case T_A:
    case T_AAAA:
        break;
    case T_WKS:
        /* Not implemented yet */
        break;
    case T_SRV:
        if (rr->srv.target != NULL)
            ares_free_string(rr->srv.target);
        break;
    case T_URI:
        if (rr->uri.target != NULL)
            free(rr->uri.target);
        break;
    case T_NAPTR:
        if (rr->naptr.flags != NULL)
            ares_free_string(rr->naptr.flags);
        if (rr->naptr.service != NULL)
            ares_free_string(rr->naptr.service);
        if (rr->naptr.regex != NULL)
            ares_free_string(rr->naptr.regex);
        if (rr->naptr.replacement != NULL)
            ares_free_string(rr->naptr.replacement);
        break;
    case T_DS:
    case T_SSHFP:
    case T_RRSIG:
    case T_NSEC:
        break;
    case T_DNSKEY:
        break;
    default:
        break;
    }
}

static void dns_response_reset(dns_response_t *response)
{
    if (response == NULL)
        return;

    if (response->question_qd != NULL) {
        for (size_t i = 0; i < response->question_qd_len; i++) {
            if (response->question_qd[i].name !=NULL)
                ares_free_string(response->question_qd[i].name);
        }
        free(response->question_qd);
    }

    if (response->answer_rr != NULL) {
        for (size_t i = 0; i < response->answer_rr_len; i++) {
            dns_rr_reset(&response->answer_rr[i]);
        }
        free(response->answer_rr);
    }

    if (response->authority_rr != NULL) {
        for (size_t i = 0; i < response->authority_rr_len; i++) {
            dns_rr_reset(&response->authority_rr[i]);
        }
        free(response->authority_rr);
    }

    if (response->additional_rr != NULL) {
        for (size_t i = 0; i < response->additional_rr_len; i++) {
            dns_rr_reset(&response->additional_rr[i]);
        }
        free(response->additional_rr);
    }

    memset(response, 0, sizeof(*response));
}

enum {
    DNS_RR_NAME,
    DNS_RR_TYPE,
    DNS_RR_CLASS,
    DNS_RR_TTL,
    DNS_NAME_NAME,
    DNS_HINFO_HARDWARE,
    DNS_HINFO_OS,
    DNS_MINFO_MAILBOX,
    DNS_MINFO_ERROR_MAILBOX,
    DNS_MX_PRIORITY,
    DNS_MX_MAILSERVER,
    DNS_SOA_MASTER,
    DNS_SOA_RESPONSIBLE,
    DNS_SOA_SERIAL,
    DNS_SOA_REFRESH_INTERVAL,
    DNS_SOA_RETRY_INTERVAL,
    DNS_SOA_EXPIRE,
    DNS_SOA_NEGATIVE_CACHING_TTL,
    DNS_TXT_DATA,
    DNS_CAA_FLAGS,
    DNS_CAA_TAG,
    DNS_CAA_VALUE,
    DNS_A_ADDRESS,
    DNS_SRV_PRIORITY,
    DNS_SRV_WEIGHT,
    DNS_SRV_PORT,
    DNS_SRV_TARGET,
    DNS_URI_PRIORITY,
    DNS_URI_WEIGHT,
    DNS_URI_TARGET,
    DNS_NAPTR_ORDER,
    DNS_NAPTR_PREFERENCE,
    DNS_NAPTR_FLAGS,
    DNS_NAPTR_SERVICE,
    DNS_NAPTR_REGEX,
    DNS_NAPTR_REPLACEMENT,
};

static expr_value_t dns_expr_rr_get(void *obj, int magic)
{
    dns_rr_t *rr = obj;

    switch (magic) {
    case DNS_RR_NAME:
        return expr_string(rr->host);
    case DNS_RR_TYPE:
        return expr_integer(rr->type);
    case DNS_RR_CLASS:
        return expr_integer(rr->class);
    case DNS_RR_TTL:
        return expr_integer(rr->ttl);
    case DNS_NAME_NAME:
        return expr_string(rr->cname.name);
    case DNS_HINFO_HARDWARE:
        return expr_string(rr->hinfo.hardware);
    case DNS_HINFO_OS:
        return expr_string(rr->hinfo.os);
    case DNS_MINFO_MAILBOX:
        return expr_string(rr->minfo.mailbox);
    case DNS_MINFO_ERROR_MAILBOX:
        return expr_string(rr->minfo.error_mailbox);
    case DNS_MX_PRIORITY:
        return expr_integer(rr->mx.priority);
    case DNS_MX_MAILSERVER:
        return expr_string(rr->mx.mailserver);
    case DNS_SOA_MASTER:
        return expr_string(rr->soa.master);
    case DNS_SOA_RESPONSIBLE:
        return expr_string(rr->soa.responsible);
    case DNS_SOA_SERIAL:
        return expr_integer(rr->soa.serial);
    case DNS_SOA_REFRESH_INTERVAL:
        return expr_integer(rr->soa.refresh_interval);
    case DNS_SOA_RETRY_INTERVAL:
        return expr_integer(rr->soa.retry_interval);
    case DNS_SOA_EXPIRE:
        return expr_integer(rr->soa.expire_interval);
    case DNS_SOA_NEGATIVE_CACHING_TTL:
        return expr_integer(rr->soa.negative_caching_ttl);
    case DNS_TXT_DATA:
        return expr_string(rr->txt.data);
    case DNS_CAA_FLAGS:
        return expr_integer(rr->caa.flags);
    case DNS_CAA_TAG:
        return expr_string(rr->caa.flag);
    case DNS_CAA_VALUE:
        return expr_string(rr->caa.value);
    case DNS_A_ADDRESS:
        return expr_string(rr->a.address);
    case DNS_SRV_PRIORITY:
        return expr_integer(rr->srv.priority);
    case DNS_SRV_WEIGHT:
        return expr_integer(rr->srv.weight);
    case DNS_SRV_PORT:
        return expr_integer(rr->srv.port);
    case DNS_SRV_TARGET:
        return expr_string(rr->srv.target);
    case DNS_URI_PRIORITY:
        return expr_integer(rr->uri.priority);
    case DNS_URI_WEIGHT:
        return expr_integer(rr->uri.weight);
    case DNS_URI_TARGET:
        return expr_string(rr->uri.target);
    case DNS_NAPTR_ORDER:
        return expr_integer(rr->naptr.order);
    case DNS_NAPTR_PREFERENCE:
        return expr_integer(rr->naptr.preference);
    case DNS_NAPTR_FLAGS:
        return expr_string(rr->naptr.flags);
    case DNS_NAPTR_SERVICE:
        return expr_string(rr->naptr.service);
    case DNS_NAPTR_REGEX:
        return expr_string(rr->naptr.regex);
    case DNS_NAPTR_REPLACEMENT:
        return expr_string(rr->naptr.replacement);
    default:
        break;
    }

    return expr_undefined();
}

/* Properties of the data of each type of record. */
static const expr_prop_t dns_expr_name_props[] = {
    EXPR_GETTER_STRING("name", dns_expr_rr_get, DNS_NAME_NAME),
};
static const expr_class_t dns_expr_name_class = EXPR_CLASS("name", dns_expr_name_props);

static const expr_prop_t dns_expr_hinfo_props[] = {
    EXPR_GETTER_STRING("hardware", dns_expr_rr_get, DNS_HINFO_HARDWARE),
    EXPR_GETTER_STRING("os",       dns_expr_rr_get, DNS_HINFO_OS),
};
static const expr_class_t dns_expr_hinfo_class = EXPR_CLASS("hinfo", dns_expr_hinfo_props);

static const expr_prop_t dns_expr_minfo_props[] = {
    EXPR_GETTER_STRING("mailbox",       dns_expr_rr_get, DNS_MINFO_MAILBOX),
    EXPR_GETTER_STRING("error_mailbox", dns_expr_rr_get, DNS_MINFO_ERROR_MAILBOX),
};
static const expr_class_t dns_expr_minfo_class = EXPR_CLASS("minfo", dns_expr_minfo_props);

static const expr_prop_t dns_expr_mx_props[] = {
    EXPR_GETTER_NUMBER("priority",   dns_expr_rr_get, DNS_MX_PRIORITY),
    EXPR_GETTER_STRING("mailserver", dns_expr_rr_get, DNS_MX_MAILSERVER),
};
static const expr_class_t dns_expr_mx_class = EXPR_CLASS("mx", dns_expr_mx_props);

static const expr_prop_t dns_expr_soa_props[] = {
    EXPR_GETTER_STRING("master",               dns_expr_rr_get, DNS_SOA_MASTER),
    EXPR_GETTER_STRING("responsible",          dns_expr_rr_get, DNS_SOA_RESPONSIBLE),
    EXPR_GETTER_NUMBER("serial",               dns_expr_rr_get, DNS_SOA_SERIAL),
    EXPR_GETTER_NUMBER("refresh_interval",     dns_expr_rr_get, DNS_SOA_REFRESH_INTERVAL),
    EXPR_GETTER_NUMBER("retry_interval",       dns_expr_rr_get, DNS_SOA_RETRY_INTERVAL),
    EXPR_GETTER_NUMBER("expire",               dns_expr_rr_get, DNS_SOA_EXPIRE),
    EXPR_GETTER_NUMBER("negative_caching_ttl", dns_expr_rr_get, DNS_SOA_NEGATIVE_CACHING_TTL),
};
static const expr_class_t dns_expr_soa_class = EXPR_CLASS("soa", dns_expr_soa_props);

static const expr_prop_t dns_expr_txt_props[] = {
    EXPR_GETTER_STRING("data", dns_expr_rr_get, DNS_TXT_DATA),
};
static const expr_class_t dns_expr_txt_class = EXPR_CLASS("txt", dns_expr_txt_props);

static const expr_prop_t dns_expr_caa_props[] = {
    EXPR_GETTER_NUMBER("flags", dns_expr_rr_get, DNS_CAA_FLAGS),
    EXPR_GETTER_STRING("tag",   dns_expr_rr_get, DNS_CAA_TAG),
    EXPR_GETTER_STRING("value", dns_expr_rr_get, DNS_CAA_VALUE),
};
static const expr_class_t dns_expr_caa_class = EXPR_CLASS("caa", dns_expr_caa_props);

static const expr_prop_t dns_expr_a_props[] = {
    EXPR_GETTER_STRING("address", dns_expr_rr_get, DNS_A_ADDRESS),
};
static const expr_class_t dns_expr_a_class = EXPR_CLASS("a", dns_expr_a_props);

static const expr_prop_t dns_expr_srv_props[] = {
    EXPR_GETTER_NUMBER("priority", dns_expr_rr_get, DNS_SRV_PRIORITY),
    EXPR_GETTER_NUMBER("weight",   dns_expr_rr_get, DNS_SRV_WEIGHT),
    EXPR_GETTER_NUMBER("port",     dns_expr_rr_get, DNS_SRV_PORT),
    EXPR_GETTER_STRING("target",   dns_expr_rr_get, DNS_SRV_TARGET),
};
static const expr_class_t dns_expr_srv_class = EXPR_CLASS("srv", dns_expr_srv_props);

static const expr_prop_t dns_expr_uri_props[] = {
    EXPR_GETTER_NUMBER("priority", dns_expr_rr_get, DNS_URI_PRIORITY),
    EXPR_GETTER_NUMBER("weight",   dns_expr_rr_get, DNS_URI_WEIGHT),
    EXPR_GETTER_STRING("target",   dns_expr_rr_get, DNS_URI_TARGET),
};
static const expr_class_t dns_expr_uri_class = EXPR_CLASS("uri", dns_expr_uri_props);

static const expr_prop_t dns_expr_naptr_props[] = {
    EXPR_GETTER_NUMBER("order",       dns_expr_rr_get, DNS_NAPTR_ORDER),
    EXPR_GETTER_NUMBER("preference",  dns_expr_rr_get, DNS_NAPTR_PREFERENCE),
    EXPR_GETTER_STRING("flags",       dns_expr_rr_get, DNS_NAPTR_FLAGS),
    EXPR_GETTER_STRING("service",     dns_expr_rr_get, DNS_NAPTR_SERVICE),
    EXPR_GETTER_STRING("regex",       dns_expr_rr_get, DNS_NAPTR_REGEX),
    EXPR_GETTER_STRING("replacement", dns_expr_rr_get, DNS_NAPTR_REPLACEMENT),
};
static const expr_class_t dns_expr_naptr_class = EXPR_CLASS("naptr", dns_expr_naptr_props);

/* The magic number is the type of the record. The data is undefined if
 * the record is of another type. */
static expr_value_t dns_expr_rr_get_data(void *obj, int magic)
{
    dns_rr_t *rr = obj;

    if (rr->type != magic)
        return expr_undefined();

    switch (magic) {
    case T_CNAME:
    case T_MB:
    case T_MD:
    case T_MF:
    case T_MG:
    case T_MR:
    case T_NS:
    case T_PTR:
        return expr_object(&dns_expr_name_class, rr);
    case T_HINFO:
        return expr_object(&dns_expr_hinfo_class, rr);
    case T_MINFO:
        return expr_object(&dns_expr_minfo_class, rr);
    case T_MX:
        return expr_object(&dns_expr_mx_class, rr);
    case T_SOA:
        return expr_object(&dns_expr_soa_class, rr);
    case T_TXT:
        return expr_object(&dns_expr_txt_class, rr);
    case T_CAA:
        return expr_object(&dns_expr_caa_class, rr);
    case T_A:
    case T_AAAA:
        return expr_object(&dns_expr_a_class, rr);
    case T_SRV:
        return expr_object(&dns_expr_srv_class, rr);
    case T_URI:
        return expr_object(&dns_expr_uri_class, rr);
    case T_NAPTR:
        return expr_object(&dns_expr_naptr_class, rr);
    default:
        break;
    }

    return expr_undefined();
}

static const expr_prop_t dns_expr_rr_props[] = {
    EXPR_GETTER_STRING("name",  dns_expr_rr_get, DNS_RR_NAME),
    EXPR_GETTER_NUMBER("type",  dns_expr_rr_get, DNS_RR_TYPE),
    EXPR_GETTER_NUMBER("class", dns_expr_rr_get, DNS_RR_CLASS),
    EXPR_GETTER_NUMBER("ttl",   dns_expr_rr_get, DNS_RR_TTL),
    EXPR_GETTER_OBJECT("cname", dns_expr_rr_get_data, T_CNAME, &dns_expr_name_class),
    EXPR_GETTER_OBJECT("mb",    dns_expr_rr_get_data, T_MB, &dns_expr_name_class),
    EXPR_GETTER_OBJECT("md",    dns_expr_rr_get_data, T_MD, &dns_expr_name_class),
    EXPR_GETTER_OBJECT("mf",    dns_expr_rr_get_data, T_MF, &dns_expr_name_class),
    EXPR_GETTER_OBJECT("mg",    dns_expr_rr_get_data, T_MG, &dns_expr_name_class),
    EXPR_GETTER_OBJECT("mr",    dns_expr_rr_get_data, T_MR, &dns_expr_name_class),
    EXPR_GETTER_OBJECT("ns",    dns_expr_rr_get_data, T_NS, &dns_expr_name_class),
    EXPR_GETTER_OBJECT("ptr",   dns_expr_rr_get_data, T_PTR, &dns_expr_name_class),
    EXPR_GETTER_OBJECT("hinfo", dns_expr_rr_get_data, T_HINFO, &dns_expr_hinfo_class),
    EXPR_GETTER_OBJECT("minfo", dns_expr_rr_get_data, T_MINFO, &dns_expr_minfo_class),
    EXPR_GETTER_OBJECT("mx",    dns_expr_rr_get_data, T_MX, &dns_expr_mx_class),
    EXPR_GETTER_OBJECT("soa",   dns_expr_rr_get_data, T_SOA, &dns_expr_soa_class),
    EXPR_GETTER_OBJECT("txt",   dns_expr_rr_get_data, T_TXT, &dns_expr_txt_class),
    EXPR_GETTER_OBJECT("caa",   dns_expr_rr_get_data, T_CAA, &dns_expr_caa_class),
    EXPR_GETTER_OBJECT("a",     dns_expr_rr_get_data, T_A, &dns_expr_a_class),
    EXPR_GETTER_OBJECT("aaaa",  dns_expr_rr_get_data, T_AAAA, &dns_expr_a_class),
    EXPR_GETTER_OBJECT("srv",   dns_expr_rr_get_data, T_SRV, &dns_expr_srv_class),
    EXPR_GETTER_OBJECT("uri",   dns_expr_rr_get_data, T_URI, &dns_expr_uri_class),
    EXPR_GETTER_OBJECT("naptr", dns_expr_rr_get_data, T_NAPTR, &dns_expr_naptr_class),
};
static const expr_class_t dns_expr_rr_class = EXPR_CLASS("rr", dns_expr_rr_props);

enum {
    DNS_QD_NAME,
    DNS_QD_TYPE,
    DNS_QD_CLASS,
};

static expr_value_t dns_expr_qd_get(void *obj, int magic)
{
    dns_qd_t *qd = obj;

    switch (magic) {
    case DNS_QD_NAME:
        return expr_string(qd->name);
    case DNS_QD_TYPE:
        return expr_integer(qd->type);
    case DNS_QD_CLASS:
        return expr_integer(qd->class);
    default:
        break;
    }

    return expr_undefined();
}

static const expr_prop_t dns_expr_qd_props[] = {
    EXPR_GETTER_STRING("name",  dns_expr_qd_get, DNS_QD_NAME),
    EXPR_GETTER_NUMBER("type",  dns_expr_qd_get, DNS_QD_TYPE),
    EXPR_GETTER_NUMBER("class", dns_expr_qd_get, DNS_QD_CLASS),
};
static const expr_class_t dns_expr_qd_class = EXPR_CLASS("qd", dns_expr_qd_props);

enum {
    DNS_FLAGS_QR,
    DNS_FLAGS_AA,
    DNS_FLAGS_TC,
    DNS_FLAGS_RD,
    DNS_FLAGS_RA,
    DNS_FLAGS_AD,
    DNS_FLAGS_CD,
};

static expr_value_t dns_expr_flags_get(void *obj, int magic)
{
    dns_response_t *response = obj;

    switch (magic) {
    case DNS_FLAGS_QR:
        return expr_boolean(response->flags.qr);
    case DNS_FLAGS_AA:
        return expr_boolean(response->flags.aa);
    case DNS_FLAGS_TC:
        return expr_boolean(response->flags.tc);
    case DNS_FLAGS_RD:
        return expr_boolean(response->flags.rd);
    case DNS_FLAGS_RA:
        return expr_boolean(response->flags.ra);
    case DNS_FLAGS_AD:
        return expr_boolean(response->flags.ad);
    case DNS_FLAGS_CD:
        return expr_boolean(response->flags.cd);
    default:
        break;
    }

    return expr_undefined();
}

static const expr_prop_t dns_expr_flags_props[] = {
    EXPR_GETTER_BOOLEAN("qr", dns_expr_flags_get, DNS_FLAGS_QR),
    EXPR_GETTER_BOOLEAN("aa", dns_expr_flags_get, DNS_FLAGS_AA),
    EXPR_GETTER_BOOLEAN("tc", dns_expr_flags_get, DNS_FLAGS_TC),
    EXPR_GETTER_BOOLEAN("rd", dns_expr_flags_get, DNS_FLAGS_RD),
    EXPR_GETTER_BOOLEAN("ra", dns_expr_flags_get, DNS_FLAGS_RA),
    EXPR_GETTER_BOOLEAN("ad", dns_expr_flags_get, DNS_FLAGS_AD),
    EXPR_GETTER_BOOLEAN("cd", dns_expr_flags_get, DNS_FLAGS_CD),
};
static const expr_class_t dns_expr_flags_class = EXPR_CLASS("flags", dns_expr_flags_props);

enum {
    DNS_RESPONSE_ID,
    DNS_RESPONSE_FLAGS,
    DNS_RESPONSE_RTIME,
    DNS_RESPONSE_RCODE,
    DNS_RESPONSE_OPCODE,
    DNS_RESPONSE_QUESTION,
    DNS_RESPONSE_ANSWER,
    DNS_RESPONSE_AUTHORITY,
    DNS_RESPONSE_ADDITIONAL,
};

static expr_value_t dns_expr_response_get(void *obj, int magic)
{
    dns_response_t *response = obj;

    if (!response->has_message) {
        /* There are no records in the answer, the rest of the message is unknown. */
        switch (magic) {
        case DNS_RESPONSE_RTIME:
        case DNS_RESPONSE_RCODE:
        case DNS_RESPONSE_ANSWER:
            break;
        default:
            return expr_undefined();
        }
    }

    switch (magic) {
    case DNS_RESPONSE_ID:
        return expr_integer(response->id);
    case DNS_RESPONSE_FLAGS:
        return expr_object(&dns_expr_flags_class, response);
    case DNS_RESPONSE_RTIME:
        return expr_number(CDTIME_T_TO_DOUBLE(response->query_time));
    case DNS_RESPONSE_RCODE:
        return expr_integer(response->rcode);
    case DNS_RESPONSE_OPCODE:
        return expr_integer(response->opcode);
    case DNS_RESPONSE_QUESTION:
        return expr_array(&dns_expr_qd_class, response->question_qd,
                          response->question_qd_len, sizeof(*response->question_qd));
    case DNS_RESPONSE_ANSWER:
        return expr_array(&dns_expr_rr_class, response->answer_rr,
                          response->answer_rr_len, sizeof(*response->answer_rr));
    case DNS_RESPONSE_AUTHORITY:
        return expr_array(&dns_expr_rr_class, response->authority_rr,
                          response->authority_rr_len, sizeof(*response->authority_rr));
    case DNS_RESPONSE_ADDITIONAL:
        return expr_array(&dns_expr_rr_class, response->additional_rr,
                          response->additional_rr_len, sizeof(*response->additional_rr));
    default:
        break;
    }

    return expr_undefined();
}

static const expr_prop_t dns_expr_response_props[] = {
    EXPR_GETTER_NUMBER("id",     dns_expr_response_get, DNS_RESPONSE_ID),
    EXPR_GETTER_OBJECT("flags",  dns_expr_response_get, DNS_RESPONSE_FLAGS, &dns_expr_flags_class),
    EXPR_GETTER_NUMBER("rtime",  dns_expr_response_get, DNS_RESPONSE_RTIME),
    EXPR_GETTER_NUMBER("rcode",  dns_expr_response_get, DNS_RESPONSE_RCODE),
    EXPR_GETTER_NUMBER("opcode", dns_expr_response_get, DNS_RESPONSE_OPCODE),
    EXPR_GETTER_ARRAY("question",   dns_expr_response_get, DNS_RESPONSE_QUESTION, &dns_expr_qd_class),
    EXPR_GETTER_ARRAY("answer",     dns_expr_response_get, DNS_RESPONSE_ANSWER, &dns_expr_rr_class),
    EXPR_GETTER_ARRAY("authority",  dns_expr_response_get, DNS_RESPONSE_AUTHORITY, &dns_expr_rr_class),
    EXPR_GETTER_ARRAY("additional", dns_expr_response_get, DNS_RESPONSE_ADDITIONAL, &dns_expr_rr_class),
};
static const expr_class_t dns_expr_response_class = EXPR_CLASS("response", dns_expr_response_props);

static const unsigned char *parse_qd(dns_qd_t *qd, const unsigned char *aptr,
                                                   const unsigned char *abuf, int alen)
{
    /* Parse the question name. */
    char *name;
    long len;
    int status = ares_expand_name(aptr, abuf, alen, &name, &len);
    if (status != ARES_SUCCESS)
        return NULL;
    aptr += len;

    /* Make sure there's enough data after the name for the fixed part of the question. */
    if (aptr + QFIXEDSZ > abuf + alen) {
        ares_free_string(name);
        return NULL;
    }

    qd->name = name;
    qd->type = DNS_QUESTION_TYPE(aptr);
    qd->class = DNS_QUESTION_CLASS(aptr);

    aptr += QFIXEDSZ;

    return aptr;
}

static const unsigned char *parse_rr(dns_rr_t *rr, const unsigned char *aptr,
                                                   const unsigned char *abuf, int alen)
{
    const unsigned char *p;

    union {
        unsigned char *as_uchar;
        char *as_char;
    } name;

    /* Parse the RR name. */
    long len;
    int status = ares_expand_name(aptr, abuf, alen, &name.as_char, &len);
    if (status != ARES_SUCCESS)
        return NULL;
    aptr += len;

    /* Make sure there is enough data after the RR name for the fixed part of the RR. */
    if (aptr + RRFIXEDSZ > abuf + alen) {
        ares_free_string(name.as_char);
        return NULL;
    }

    rr->host = name.as_char;
    rr->type = DNS_RR_TYPE(aptr);
    rr->class = DNS_RR_CLASS(aptr);
    rr->ttl = DNS_RR_TTL(aptr);

    int dlen = DNS_RR_LEN(aptr);

    aptr += RRFIXEDSZ;
    if (aptr + dlen > abuf + alen)
        return NULL;

    const unsigned char *end = aptr + dlen;

    /* Display the RR data.  Don't touch aptr. */
    switch (rr->type) {
    case T_CNAME:
    case T_MB:
    case T_MD:
    case T_MF:
    case T_MG:
    case T_MR:
    case T_NS:
    case T_PTR:
        /* For these types, the RR data is just a domain name. */
        status = ares_expand_name(aptr, abuf, alen, &name.as_char, &len);
        if (status != ARES_SUCCESS)
            return NULL;
        rr->cname.name = name.as_char;
        if (len > dlen)
            return NULL;
        break;
    case T_HINFO:
        /* The RR data is two length-counted character strings. */
        p = aptr;
        if ((p >= end) || (p + *p + 1 > end))
            return NULL;
        status = ares_expand_string(p, abuf, alen, &name.as_uchar, &len);
        if (status != ARES_SUCCESS)
            return NULL;
        rr->hinfo.hardware = name.as_char;
        p += len;
        if ((p >= end) || (p + *p + 1 > end))
            return NULL;
        status = ares_expand_string(p, abuf, alen, &name.as_uchar, &len);
        if (status != ARES_SUCCESS)
            return NULL;
        rr->hinfo.os = name.as_char;
        break;
    case T_MINFO:
        /* The RR data is two domain names. */
        p = aptr;
        status = ares_expand_name(p, abuf, alen, &name.as_char, &len);
        if (status != ARES_SUCCESS)
            return NULL;
        rr->minfo.mailbox = name.as_char;
        p += len;
        if (p >= end)
            return NULL;
        status = ares_expand_name(p, abuf, alen, &name.as_char, &len);
        if (status != ARES_SUCCESS)
            return NULL;
        rr->minfo.error_mailbox = name.as_char;
        if (p + len > end)
            return NULL;
        break;
    case T_MX:
        /* The RR data is two bytes giving a preference ordering, and then a domain name.  */
        if (dlen < 2)
            return NULL;
        rr->mx.priority = DNS__16BIT(aptr);
        status = ares_expand_name(aptr + 2, abuf, alen, &name.as_char, &len);
        if (status != ARES_SUCCESS)
            return NULL;
        rr->mx.mailserver = name.as_char;
        if (aptr + 2 + len > end)
            return NULL;
        break;

    case T_SOA:
        /* The RR data is two domain names and then five four-byte
         * numbers giving the serial number and some timeouts.
         */
        p = aptr;
        status = ares_expand_name(p, abuf, alen, &name.as_char, &len);
        if (status != ARES_SUCCESS)
            return NULL;
        rr->soa.master = name.as_char;
        p += len;
        status = ares_expand_name(p, abuf, alen, &name.as_char, &len);
        if (status != ARES_SUCCESS)
            return NULL;
        rr->soa.responsible = name.as_char;
        p += len;
        if (p + 20 > aptr + dlen)
            return NULL;

        rr->soa.serial = DNS__32BIT(p);
        rr->soa.refresh_interval = DNS__32BIT(p+4);
        rr->soa.retry_interval = DNS__32BIT(p+8);
        rr->soa.expire_interval = DNS__32BIT(p+12);
        rr->soa.negative_caching_ttl = DNS__32BIT(p+16);
        break;
    case T_TXT:
        /* The RR data is one or more length-counted character
         * strings, they are concatenated. */
        rr->txt.data = malloc(dlen + 1);
        if (rr->txt.data == NULL)
            return NULL;
        len = 0;
        p = aptr;
        while (p < end) {
            if (p + *p + 1 > end)
                return NULL;
            memcpy(rr->txt.data + len, p + 1, *p);
            len += *p;
            p += *p + 1;
        }
        rr->txt.data[len] = '\0';
        break;
    case T_CAA:
        if (dlen < 2)
            return NULL;
        p = aptr;
        rr->caa.flags = *p;
        p += 1;
        /* Remainder of record */
        int vlen = dlen - (int)*p - 2;
        if (vlen < 0)
            return NULL;
        /* The Property identifier, one of: - "issue", - "iodef", or - "issuewild" */
        status = ares_expand_string(p, abuf, alen, &name.as_uchar, &len);
        if (status != ARES_SUCCESS)
            return NULL;
        rr->caa.flag = name.as_char;
        p += len;

        if (p + vlen > end)
            return NULL;

        /* A sequence of octets representing the Property Value */
        rr->caa.value = sstrndup((const char *)p, vlen);
        if (rr->caa.value == NULL)
            return NULL;
        break;
    case T_A:
        /* The RR data is a four-byte Internet address. */
        if (dlen != 4)
            return NULL;
        ares_inet_ntop(AF_INET, aptr, rr->a.address, sizeof(rr->a.address));
        break;
    case T_AAAA:
        /* The RR data is a 16-byte IPv6 address. */
        if (dlen != 16)
            return NULL;
        ares_inet_ntop(AF_INET6, aptr, rr->a.address, sizeof(rr->a.address));
        break;
    case T_WKS:
        /* Not implemented yet */
        break;
    case T_SRV:
        /* The RR data is three two-byte numbers representing the
         * priority, weight, and port, followed by a domain name. */
        if (dlen < 6)
            return NULL;
        rr->srv.priority = DNS__16BIT(aptr);
        rr->srv.weight = DNS__16BIT(aptr + 2);
        rr->srv.port = DNS__16BIT(aptr + 4);

        status = ares_expand_name(aptr + 6, abuf, alen, &name.as_char, &len);
        if (status != ARES_SUCCESS)
            return NULL;
        rr->srv.target = name.as_char;
        if (aptr + 6 + len > end)
            return NULL;
        break;
    case T_URI:
        /* The RR data is two two-byte numbers representing the
         * priority and weight, followed by a target. */
        if (dlen < 4)
            return NULL;
        rr->uri.priority = DNS__16BIT(aptr);
        rr->uri.weight = DNS__16BIT(aptr+2);
        rr->uri.target = sstrndup((const char *)aptr + 4, dlen - 4);
        if (rr->uri.target == NULL)
            return NULL;
        break;

    case T_NAPTR:
        if (dlen < 4)
            return NULL;
        rr->naptr.order = DNS__16BIT(aptr);
        rr->naptr.preference = DNS__16BIT(aptr + 2);

        p = aptr + 4;
        if ((p >= end) || (p + *p + 1 > end))
            return NULL;
        status = ares_expand_string(p, abuf, alen, &name.as_uchar, &len);
        if (status != ARES_SUCCESS)
            return NULL;
        rr->naptr.flags = name.as_char;
        p += len;

        if ((p >= end) || (p + *p + 1 > end))
            return NULL;
        status = ares_expand_string(p, abuf, alen, &name.as_uchar, &len);
        if (status != ARES_SUCCESS)
            return NULL;
        rr->naptr.service = name.as_char;
        p += len;

        if ((p >= end) || (p + *p + 1 > end))
            return NULL;
        status = ares_expand_string(p, abuf, alen, &name.as_uchar, &len);
        if (status != ARES_SUCCESS)
            return NULL;
        rr->naptr.regex = name.as_char;
        p += len;

        if (p >= end)
            return NULL;
        status = ares_expand_name(p, abuf, alen, &name.as_char, &len);
        if (status != ARES_SUCCESS)
            return NULL;
        rr->naptr.replacement = name.as_char;
        if (p + len > end)
            return NULL;
        break;

    case T_DS:
    case T_SSHFP:
    case T_RRSIG:
    case T_NSEC:
    case T_DNSKEY:
        PLUGIN_DEBUG("Parsing for RR type %hu unavailable.", rr->type);
        break;

    default:
        PLUGIN_DEBUG("Unknown RR type %hu, parsing unavailable.", rr->type);
        break;
    }

    return aptr + dlen;
}

/* With EDNS the header only has the lower 4 bits of the response code, the
 * upper 8 bits are in the first byte of the TTL of the OPT record. */
static void dns_response_extended_rcode(dns_response_t *response)
{
    for (size_t i = 0; i < response->additional_rr_len; i++) {
        dns_rr_t *rr = &response->additional_rr[i];
        if (rr->type == T_OPT) {
            response->rcode |= (uint16_t)((rr->ttl >> 24) << 4);
            break;
        }
    }
}

/* ares_search() does not provide the response when it has no records or has
 * some of the errors, only the status. Returns -1 if there was no response. */
static int dns_status_to_rcode(int status)
{
    switch (status) {
    case ARES_ENODATA:
        return RC_NOERROR;
    case ARES_ESERVFAIL:
        return RC_SERVFAIL;
    case ARES_ENOTFOUND:
        return RC_NXDOMAIN;
    default:
        break;
    }

    return -1;
}

static void dns_submit_result(dns_query_t *query, bool success, bool validation)
{
    dns_ctx_t *ctx = query->ctx;

    metric_family_append(&ctx->fams[FAM_DNS_QUERY_SUCCESS], VALUE_GAUGE(success), &query->labels,
                         &LABEL_PAIR_CONST("query", query->query), NULL);
    if (query->expr != NULL)
        metric_family_append(&ctx->fams[FAM_DNS_QUERY_VALIDATION], VALUE_GAUGE(validation),
                             &query->labels, &LABEL_PAIR_CONST("query", query->query), NULL);
}

#if ARES_VERSION == 74247 /* 1.34.7 */
static void dns_callback(void *arg, int status, int timeouts, const unsigned char *abuf, int alen)
#else
static void dns_callback(void *arg, int status, int timeouts, unsigned char *abuf, int alen)
#endif
{
    dns_query_t *query = arg;

    if (query == NULL)
        return;

    dns_ctx_t *ctx = query->ctx;

    (void) timeouts;

    if (status != ARES_SUCCESS) {
        PLUGIN_DEBUG("Query '%s' failed: %s", query->query, ares_strerror(status));
    }

    bool has_message = (abuf != NULL) && (alen >= HFIXEDSZ);
    int status_rcode = dns_status_to_rcode(status);

    if (!has_message && (status_rcode < 0)) {
        dns_submit_result(query, false, false);
        return;
    }

    bool validation = false;
    /* The expression has a reference to this response. */
    dns_response_t *response = &query->response;

    response->query_time = cdtime() - query->start;

    metric_family_append(&ctx->fams[FAM_DNS_QUERY_TIME_SECONDS],
                         VALUE_GAUGE(CDTIME_T_TO_DOUBLE(response->query_time)), &query->labels,
                         &LABEL_PAIR_CONST("query", query->query), NULL);

    if (!has_message) {
        response->rcode = (uint16_t)status_rcode;
        if (query->expr != NULL)
            validation = expr_value_to_bool(expr_eval(query->expr));
        goto exit;
    }

    /* Parse the answer header. */
    response->has_message = true;
    response->id = DNS_HEADER_QID(abuf);
    response->flags.qr = DNS_HEADER_QR(abuf);
    response->flags.aa = DNS_HEADER_AA(abuf);
    response->flags.tc = DNS_HEADER_TC(abuf);
    response->flags.rd = DNS_HEADER_RD(abuf);
    response->flags.ra = DNS_HEADER_RA(abuf);
    response->flags.ad = (abuf[3] >> 5) & 0x1;
    response->flags.cd = (abuf[3] >> 4) & 0x1;
    response->opcode = DNS_HEADER_OPCODE(abuf);
    response->rcode = DNS_HEADER_RCODE(abuf);

    response->question_qd_len = DNS_HEADER_QDCOUNT(abuf);
    unsigned int qdcount = DNS_HEADER_QDCOUNT(abuf);
    response->answer_rr_len = DNS_HEADER_ANCOUNT(abuf);
    unsigned int ancount = DNS_HEADER_ANCOUNT(abuf);
    response->authority_rr_len = DNS_HEADER_NSCOUNT(abuf);
    unsigned int nscount = DNS_HEADER_NSCOUNT(abuf);
    response->additional_rr_len = DNS_HEADER_ARCOUNT(abuf);
    unsigned int arcount = DNS_HEADER_ARCOUNT(abuf);

    const unsigned char *aptr = abuf + HFIXEDSZ;

    if (qdcount > 0) {
        response->question_qd = calloc(qdcount, sizeof(*(response->question_qd)));
        if (response->question_qd == NULL) {
            PLUGIN_ERROR("calloc failed.");
            goto exit;
        }
        for (unsigned int i = 0; i < qdcount; i++) {
            aptr = parse_qd(&response->question_qd[i], aptr, abuf, alen);
            if (aptr == NULL) {
                PLUGIN_ERROR("Parsing question records failed.");
                goto exit;
            }
        }
    }

    if (ancount > 0) {
        response->answer_rr = calloc(ancount, sizeof(*(response->answer_rr)));
        if (response->answer_rr == NULL) {
            PLUGIN_ERROR("calloc failed.");
            goto exit;
        }
        for (unsigned int i = 0; i < ancount; i++) {
            aptr = parse_rr(&response->answer_rr[i], aptr, abuf, alen);
            if (aptr == NULL) {
                PLUGIN_ERROR("Parsing answers records failed.");
                goto exit;
            }
        }
    }

    if (nscount > 0) {
        response->authority_rr = calloc(nscount, sizeof(*(response->authority_rr)));
        if (response->authority_rr == NULL) {
            PLUGIN_ERROR("calloc failed.");
            goto exit;
        }
        for (unsigned int i = 0; i < nscount; i++) {
            aptr = parse_rr(&response->authority_rr[i], aptr, abuf, alen);
            if (aptr == NULL) {
                PLUGIN_ERROR("Parsing NS records failed.");
                goto exit;
            }
        }
    }

    if (arcount > 0) {
        response->additional_rr = calloc(arcount, sizeof(*(response->additional_rr)));
        if (response->additional_rr == NULL) {
            PLUGIN_ERROR("calloc failed.");
            goto exit;
        }
        for (unsigned int i = 0; i < arcount; i++) {
            aptr = parse_rr(&response->additional_rr[i], aptr, abuf, alen);
            if (aptr == NULL) {
                PLUGIN_ERROR("Parsing additional records failed.");
                goto exit;
            }
        }
        dns_response_extended_rcode(response);
    }

    if (query->expr != NULL)
        validation = expr_value_to_bool(expr_eval(query->expr));

exit:
    dns_submit_result(query, response->rcode == RC_NOERROR, validation);

    dns_response_reset(response);
}

static int dns_read(user_data_t *user_data)
{
    dns_ctx_t *ctx = user_data->data;

    ares_channel channel = {0};

    int status = ares_init_options(&channel, &ctx->options, ctx->optmask);
    if (status != ARES_SUCCESS) {
        PLUGIN_ERROR("ares_init_options: %s", ares_strerror(status));
        return -1;
    }

    if(strbuf_len(&ctx->servers) > 0) {
        status = ares_set_servers_csv(channel, ctx->servers.ptr);
        if (status != ARES_SUCCESS) {
            ares_destroy(channel);
            PLUGIN_ERROR("ares_init_options: %s", ares_strerror(status));
            return -1;
        }
    }

    for (size_t i = 0; i < ctx->queries_num; i++) {
        dns_query_t *query = ctx->queries[i];

        query->start = cdtime();

        if (ctx->options.flags & ARES_FLAG_NOSEARCH)
            ares_query(channel, query->query, query->class, query->type,
                                dns_callback, (void*)query);
        else
            ares_search(channel, query->query, query->class, query->type,
                                 dns_callback, (void*)query);
    }

    for (;;) {
        ares_socket_t socks[ARES_GETSOCK_MAXNUM];
        /* Not using ARES_GETSOCK_WRITABLE(): it shifts a signed 1 into the sign bit. */
        unsigned int bitmask = (unsigned int)ares_getsock(channel, socks, ARES_GETSOCK_MAXNUM);

        struct pollfd pfds[ARES_GETSOCK_MAXNUM];
        nfds_t nfds = 0;
        for (int i = 0; i < ARES_GETSOCK_MAXNUM; i++) {
            short events = 0;
            if (bitmask & (1U << i))
                events |= POLLIN;
            if (bitmask & (1U << (i + ARES_GETSOCK_MAXNUM)))
                events |= POLLOUT;
            if (events == 0)
                continue;
            pfds[nfds] = (struct pollfd){.fd = socks[i], .events = events};
            nfds++;
        }

        if (nfds == 0)
            break;

        struct timeval tv;
        struct timeval *tvp = ares_timeout(channel, NULL, &tv);
        int timeout = -1;
        if (tvp != NULL)
            timeout = (int)(tvp->tv_sec * 1000 + (tvp->tv_usec + 999) / 1000);

        int count = poll(pfds, nfds, timeout);
        if (count < 0) {
            if (errno == EINTR)
                continue;
            PLUGIN_ERROR("poll fail: %s", STRERRNO );
            ares_destroy(channel);
            for (size_t i = 0; i < FAM_DNS_MAX; i++)
                metric_family_metric_reset(&ctx->fams[i]);
            return 1;
        }

        if (count == 0) {
            ares_process_fd(channel, ARES_SOCKET_BAD, ARES_SOCKET_BAD);
            continue;
        }

        for (nfds_t i = 0; i < nfds; i++) {
            ares_socket_t rfd = ARES_SOCKET_BAD;
            ares_socket_t wfd = ARES_SOCKET_BAD;
            if (pfds[i].revents & (POLLIN | POLLERR | POLLHUP))
                rfd = pfds[i].fd;
            if (pfds[i].revents & POLLOUT)
                wfd = pfds[i].fd;
            if ((rfd != ARES_SOCKET_BAD) || (wfd != ARES_SOCKET_BAD))
                ares_process_fd(channel, rfd, wfd);
        }
    }

    ares_destroy(channel);

    plugin_dispatch_metric_family_array_filtered(ctx->fams, FAM_DNS_MAX, ctx->filter, 0);

    return 0;
}

static int dns_config_query_class(config_item_t *ci, dns_query_t *query)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    char *class = ci->values[0].value.string;
    int class_value = -1;

    for (size_t i = 0; i < dns_classes_size; i++) {
        if (strcasecmp(dns_classes[i].name, class) == 0) {
            class_value = dns_classes[i].value;
            break;
        }
    }

    if (class_value < 0) {
        PLUGIN_ERROR("Unknown dns class '%s' in %s:%d.", class, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    query->class = class_value;

    return 0;
}

static int dns_config_query_type(config_item_t *ci, dns_query_t *query)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    char *type = ci->values[0].value.string;
    int type_value = -1;

    for (size_t i = 0; i < dns_types_size; i++) {
        if (strcasecmp(dns_types[i].name, type) == 0) {
            type_value = dns_types[i].value;
            break;
        }
    }

    if (type_value < 0) {
        PLUGIN_ERROR("Unknown dns type '%s' in %s:%d.", type, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    query->type = type_value;

    return 0;
}

static int dns_convert_query (dns_query_t *query, int use_bitstring)
{
    static const char hex_chars[] = "0123456789ABCDEF";
    char new_name [MAX_IP6_RR];

    union {
        struct in_addr       addr4;
        struct ares_in6_addr addr6;
    } addr;

    if (ares_inet_pton (AF_INET, query->query, &addr.addr4) == 1) {
        unsigned long laddr = ntohl(addr.addr4.s_addr);
        unsigned long a1 = (laddr >> 24UL) & 0xFFUL;
        unsigned long a2 = (laddr >> 16UL) & 0xFFUL;
        unsigned long a3 = (laddr >>  8UL) & 0xFFUL;
        unsigned long a4 = laddr & 0xFFUL;

        snprintf(new_name, sizeof(new_name), "%lu.%lu.%lu.%lu.in-addr.arpa", a4, a3, a2, a1);
    } else if (ares_inet_pton(AF_INET6, query->query, &addr.addr6) == 1) {
        char *c = new_name;
        const unsigned char *ip = (const unsigned char*) &addr.addr6;
        int max_i = (int)sizeof(addr.addr6) - 1;
        int i, hi, lo;

        /* Use the more compact RFC-2673 notation?
           * Currently doesn't work or unsupported by the DNS-servers I've tested against.
           */
        if (use_bitstring) {
            *c++ = '\\';
            *c++ = '[';
            *c++ = 'x';
            for (i = max_i; i >= 0; i--) {
                hi = ip[i] >> 4;
                lo = ip[i] & 15;
                *c++ = hex_chars [lo];
                *c++ = hex_chars [hi];
            }
            strcpy (c, "].IP6.ARPA");
        } else {
            for (i = max_i; i >= 0; i--) {
                hi = ip[i] >> 4;
                lo = ip[i] & 15;
                *c++ = hex_chars [lo];
                *c++ = '.';
                *c++ = hex_chars [hi];
                *c++ = '.';
            }
            strcpy (c, "IP6.ARPA");
        }
    } else {
        return 0;
    }

    free(query->query);
    query->query = strdup(new_name);
    if (query->query == NULL) {
        PLUGIN_ERROR("strdup failed.");
        return -1;
    }

    return 0;
}

static int dns_config_query_expr(config_item_t *ci, dns_query_t *query)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    if (query->expr != NULL) {
        PLUGIN_ERROR("The '%s' option is already configured in %s:%d.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    expr_ctx_t *expr_ctx = expr_ctx_alloc();
    if (expr_ctx == NULL) {
        PLUGIN_ERROR("expr_ctx_alloc failed.");
        return -1;
    }

    for (size_t i = 0; i < dns_constants_size; i++) {
        int status = expr_set_integer(expr_ctx, dns_constants[i].name, dns_constants[i].value);
        if (status != 0) {
            PLUGIN_ERROR("Failed to define the variable '%s'.", dns_constants[i].name);
            expr_ctx_free(expr_ctx);
            return -1;
        }
    }

    int status = expr_set_object(expr_ctx, "response", &dns_expr_response_class, &query->response);
    if (status != 0) {
        PLUGIN_ERROR("Failed to define the variable 'response'.");
        expr_ctx_free(expr_ctx);
        return -1;
    }

    char errbuf[256];
    query->expr = expr_compile(expr_ctx, ci->values[0].value.string, errbuf, sizeof(errbuf));
    expr_ctx_free(expr_ctx);
    if (query->expr == NULL) {
        PLUGIN_ERROR("Invalid expression '%s' in %s:%d: %s.", ci->values[0].value.string,
                     cf_get_file(ci), cf_get_lineno(ci), errbuf);
        return -1;
    }

    return 0;
}

static int dns_config_query(config_item_t *ci, dns_ctx_t *ctx)
{
    dns_query_t **tmp = realloc(ctx->queries, sizeof(*ctx->queries) * (ctx->queries_num + 1));
    if (tmp == NULL) {
        PLUGIN_ERROR("realloc failed");
        return -1;
    }
    ctx->queries = tmp;

    dns_query_t *query = calloc(1, sizeof(*query));
    if (query == NULL) {
        PLUGIN_ERROR("calloc failed");
        return -1;
    }

    ctx->queries[ctx->queries_num] = query;
    ctx->queries_num++;

    int status = cf_util_get_string(ci, &query->query);
    if (status != 0) {
        PLUGIN_ERROR("Missing query argument in  %s:%d.", cf_get_file(ci), cf_get_lineno(ci));
        return status;
    }

    bool convert_ptr = true;
    bool convert_ptr_bit_string = false;

    query->ctx = ctx;
    query->class = C_IN;
    query->type = T_A;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("class", child->key) == 0) {
            status = dns_config_query_class(child, query);
        } else if (strcasecmp("type", child->key) == 0) {
            status = dns_config_query_type(child, query);
        } else if (strcasecmp("convert-ptr", child->key) == 0) {
            status = cf_util_get_boolean(child, &convert_ptr);
        } else if (strcasecmp("convert-ptr-bit-string", child->key) == 0) {
            status = cf_util_get_boolean(child, &convert_ptr_bit_string);
        } else if (strcasecmp("label", child->key) == 0) {
            status = cf_util_get_label(child, &query->labels);
        } else if (strcasecmp("validate", child->key) == 0) {
            status = dns_config_query_expr(child, query);
        } else {
            PLUGIN_ERROR("Option '%s' in %s:%d is not allowed.",
                          child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0)
        return -1;

    if ((query->type == T_PTR) && (query->class == C_IN) &&
        (convert_ptr || convert_ptr_bit_string)) {
        status = dns_convert_query(query, convert_ptr_bit_string);
        if (status != 0)
            return -1;
    }

    return 0;
}

static void dns_free(void *arg)
{
    dns_ctx_t *ctx = arg;

    if (ctx == NULL)
        return;

    strbuf_destroy(&ctx->servers);

    for (size_t i = 0; i < ctx->queries_num; i++) {
        dns_query_t *query = ctx->queries[i];
        label_set_reset(&query->labels);
        expr_free(query->expr);
        free(query->query);
        free(query);
    }
    free(ctx->queries);

    for (int i = 0; i < ctx->options.ndomains; i++)
        free(ctx->options.domains[i]);
    free(ctx->options.domains);
#ifdef ARES_OPT_RESOLVCONF
    free(ctx->options.resolvconf_path);
#endif
    free(ctx->instance);
    label_set_reset(&ctx->labels);
    plugin_filter_free(ctx->filter);

    free(ctx);
}

static int dns_config_server(config_item_t *ci, dns_ctx_t *ctx)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    char *server = ci->values[0].value.string;

    int status = 0;
    if (strbuf_len(&ctx->servers) > 0)
        status = strbuf_putchar(&ctx->servers, ',');

    status |= strbuf_putstr(&ctx->servers, server);
    if (status != 0) {
        PLUGIN_ERROR("Failed to add server '%s'.", server);
        return -1;
    }

    ctx->optmask |= ARES_OPT_SERVERS;

    return 0;
}

static int dns_config_option(config_item_t *ci, int *flags, int flag)
{
    bool value = false;
    int status = cf_util_get_boolean(ci, &value);
    if (status == 0) {
        if (value)
            *flags |= flag;
        else
            *flags &= ~flag;
    }
    return status;
}

static int dns_config_option_inverse(config_item_t *ci, int *flags, int flag)
{
    bool value= false;
    int status = cf_util_get_boolean(ci, &value);
    if (status == 0) {
        if (value)
            *flags &= ~flag;
        else
            *flags |= flag;
    }
    return status;
}

static int dns_config_domain(config_item_t *ci, dns_ctx_t *ctx)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    char **tmp = realloc(ctx->options.domains,
                         sizeof(*ctx->options.domains)*(ctx->options.ndomains + 1));
    if (tmp == NULL) {
        PLUGIN_ERROR("realloc failed");
        return -1;
    }

    ctx->options.domains = tmp;
    ctx->options.domains[ctx->options.ndomains] = strdup(ci->values[0].value.string);
    if (ctx->options.domains[ctx->options.ndomains] == NULL) {
        PLUGIN_ERROR("strdup failed");
        return -1;
    }
    ctx->options.ndomains++;

    ctx->optmask |= ARES_OPT_DOMAINS;

    return 0;
}

static int dns_config_instance(config_item_t *ci)
{
    dns_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (ctx == NULL) {
        PLUGIN_ERROR("calloc failed.");
        return -1;
    }

    ctx->optmask = ARES_OPT_FLAGS;
    ctx->options.flags = ARES_FLAG_NOCHECKRESP | ARES_FLAG_EDNS | ARES_FLAG_NOSEARCH;
    ctx->options.servers = NULL;
    ctx->options.nservers = 0;
    memcpy(ctx->fams, fams, sizeof(ctx->fams[0])*FAM_DNS_MAX);

    int status = cf_util_get_string(ci, &ctx->instance);
    if (status != 0) {
        dns_free(ctx);
        return status;
    }

    plugin_interval_t interval = {0};
    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("server", child->key) == 0) {
            status = dns_config_server(child, ctx);
        } else if (strcasecmp("domain", child->key) == 0) {
            status = dns_config_domain(child, ctx);
        } else if (strcasecmp("udp-port", child->key) == 0) {
            int port = 0;
            status = cf_util_get_port_number(child, &port);
            ctx->options.udp_port = port;
            ctx->optmask |= ARES_OPT_UDP_PORT;
        } else if (strcasecmp("tcp-port", child->key) == 0) {
            int port = 0;
            status = cf_util_get_port_number(child, &port);
            ctx->options.tcp_port = port;
            ctx->optmask |= ARES_OPT_TCP_PORT;
        } else if (strcasecmp("query", child->key) == 0) {
            status = dns_config_query(child, ctx);
        } else if (strcasecmp("use-vc", child->key) == 0) {
            status = dns_config_option(child, &ctx->options.flags, ARES_FLAG_USEVC);
        } else if (strcasecmp("use-tcp", child->key) == 0) {
            status = dns_config_option(child, &ctx->options.flags, ARES_FLAG_USEVC);
        } else if (strcasecmp("primary", child->key) == 0) {
            status = dns_config_option(child, &ctx->options.flags, ARES_FLAG_PRIMARY);
        } else if (strcasecmp("ignore-truncated", child->key) == 0) {
            status = dns_config_option(child, &ctx->options.flags, ARES_FLAG_IGNTC);
        } else if (strcasecmp("recurse", child->key) == 0) {
            status = dns_config_option_inverse(child, &ctx->options.flags, ARES_FLAG_NORECURSE);
        } else if (strcasecmp("search", child->key) == 0) {
            status = dns_config_option_inverse(child, &ctx->options.flags, ARES_FLAG_NOSEARCH);
        } else if (strcasecmp("aliases", child->key) == 0) {
            status = dns_config_option_inverse(child, &ctx->options.flags, ARES_FLAG_NOALIASES);
        } else if (strcasecmp("edns", child->key) == 0) {
            status = dns_config_option(child, &ctx->options.flags, ARES_FLAG_EDNS);
        } else if (strcasecmp("edns-size", child->key) == 0) {
            status = cf_util_get_int(child, &ctx->options.ednspsz);
            ctx->optmask |= ARES_OPT_EDNSPSZ;
            ctx->options.flags |= ARES_FLAG_EDNS;
        } else if (strcasecmp("resolvconf-path", child->key) == 0) {
#ifdef ARES_OPT_RESOLVCONF
            status = cf_util_get_string(child, &ctx->options.resolvconf_path);
            ctx->optmask |= ARES_OPT_RESOLVCONF;
#else
            PLUGIN_WARNING("Option 'resolvconf-path' is not supported in this version of c-ares");
#endif
        } else if (strcasecmp("timeout", child->key) == 0) {
            cdtime_t timeout = 0;
            status = cf_util_get_cdtime(child, &timeout);
            ctx->optmask |= ARES_OPT_TIMEOUTMS;
            ctx->options.timeout = CDTIME_T_TO_MS(timeout);
        } else if (strcasecmp("tries", child->key) == 0) {
            status = cf_util_get_int(child, &ctx->options.tries);
            ctx->optmask |= ARES_OPT_TRIES;
        } else if (strcasecmp("ndots", child->key) == 0) {
            status = cf_util_get_int(child, &ctx->options.ndots);
            ctx->optmask |= ARES_OPT_NDOTS;
        } else if (strcasecmp("rotate", child->key) == 0) {
            bool flag = false;
            status = cf_util_get_boolean(child, &flag);
#ifdef ARES_OPT_NOROTATE
            ctx->optmask &= ~(ARES_OPT_ROTATE | ARES_OPT_NOROTATE);
            ctx->optmask |= flag ? ARES_OPT_ROTATE : ARES_OPT_NOROTATE;
#else
            if (flag)
                ctx->optmask |= ARES_OPT_ROTATE;
            else
                ctx->optmask &= ~ARES_OPT_ROTATE;
#endif
        } else if (strcasecmp("label", child->key) == 0) {
            status = cf_util_get_label(child, &ctx->labels);
        } else if (strcasecmp("interval", child->key) == 0) {
            status = cf_util_get_interval(child, &interval);
        } else if (strcasecmp(child->key, "filter") == 0) {
            status = plugin_filter_configure(child, &ctx->filter);
        } else {
            PLUGIN_ERROR("Option '%s' in %s:%d is not allowed.",
                          child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0) {
        dns_free(ctx);
        return -1;
    }

    status = label_set_add(&ctx->labels, true, "instance", ctx->instance);
    if (status != 0) {
        PLUGIN_ERROR("Failed to add the 'instance' label.");
        dns_free(ctx);
        return -1;
    }

    if (ctx->labels.num > 0) {
        for (size_t i = 0; i < ctx->queries_num; i++) {
            status = label_set_add_set(&ctx->queries[i]->labels, false, ctx->labels);
            if (status != 0) {
                PLUGIN_ERROR("Failed to add the instance labels to query '%s'.",
                             ctx->queries[i]->query);
                dns_free(ctx);
                return -1;
            }
        }
    }

    return plugin_register_complex_read("dns", ctx->instance, dns_read, &interval,
                                        &(user_data_t){.data = ctx, .free_func = dns_free});
}

static int dns_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("instance", child->key) == 0) {
            status = dns_config_instance(child);
        } else {
            PLUGIN_ERROR("The configuration option '%s' in %s:%d is not allowed here.",
                         child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            return -1;
    }

    return 0;
}

static int dns_init(void)
{
    int status = ares_library_init(ARES_LIB_INIT_ALL);
    if (status != ARES_SUCCESS) {
        PLUGIN_ERROR("ares_library_init: %s", ares_strerror(status));
        return -1;
    }
    return 0;
}

static int dns_shutdown(void)
{
    ares_library_cleanup();
    return 0;
}

void module_register(void)
{
    plugin_register_config("dns", dns_config);
    plugin_register_init("dns", dns_init);
    plugin_register_shutdown("dns", dns_shutdown);
}
