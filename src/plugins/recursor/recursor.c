// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2007-2008 C-Ware, Inc.
// SPDX-FileCopyrightText: Copyright (C) 2008 Florian Forster
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Luke Heberling <lukeh at c-ware.com>
// SPDX-FileContributor: Florian Forster <octo at collectd.org>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/socket.h"

#include <sys/stat.h>

#define RECURSOR_SOCKET "/var/run/pdns-recursor/pdns_recursor.controlsocket"
#define LOCAL_SOCKPATH "/var/run/" PACKAGE_NAME "-recursor"

enum {
    FAM_RECURSOR_UP,
    FAM_RECURSOR_ALL_OUTQUERIES,
    FAM_RECURSOR_ANSWERS,
    FAM_RECURSOR_AUTH4_ANSWERS,
    FAM_RECURSOR_AUTH6_ANSWERS,
    FAM_RECURSOR_AUTH_ANSWERS,
    FAM_RECURSOR_AUTH_ZONE_QUERIES,
    FAM_RECURSOR_CACHE_BYTES,
    FAM_RECURSOR_CACHE_ENTRIES,
    FAM_RECURSOR_CACHE_HITS,
    FAM_RECURSOR_CACHE_MISSES,
    FAM_RECURSOR_CASE_MISMATCHES,
    FAM_RECURSOR_CHAIN_RESENDS,
    FAM_RECURSOR_CLIENT_PARSE_ERRORS,
    FAM_RECURSOR_CONCURRENT_QUERIES,
    FAM_RECURSOR_THREAD_CPU_SECONDS,
    FAM_RECURSOR_ZONE_DISALLOWED_NOTIFY,
    FAM_RECURSOR_DNSSEC_AUTHENTIC_DATA_QUERIES,
    FAM_RECURSOR_DNSSEC_CHECK_DISABLED_QUERIES,
    FAM_RECURSOR_DNSSEC_QUERIES,
    FAM_RECURSOR_DNSSEC_RESULT_BOGUS,
    FAM_RECURSOR_DNSSEC_RESULT_BOGUS_REASON,
    FAM_RECURSOR_DNSSEC_RESULT_INDETERMINATE,
    FAM_RECURSOR_DNSSEC_RESULT_INSECURE,
    FAM_RECURSOR_DNSSEC_RESULT_NTA,
    FAM_RECURSOR_DNSSEC_RESULT_SECURE,
    FAM_RECURSOR_X_DNSSEC_RESULT_BOGUS,
    FAM_RECURSOR_X_DNSSEC_RESULT_BOGUS_REASON,
    FAM_RECURSOR_X_DNSSEC_RESULT_INDETERMINATE,
    FAM_RECURSOR_X_DNSSEC_RESULT_INSECURE,
    FAM_RECURSOR_X_DNSSEC_RESULT_NTA,
    FAM_RECURSOR_X_DNSSEC_RESULT_SECURE,
    FAM_RECURSOR_DNSSEC_VALIDATIONS,
    FAM_RECURSOR_DONT_OUTQUERIES,
    FAM_RECURSOR_QNAME_MIN_FALLBACK_SUCCESS,
    FAM_RECURSOR_ECS_QUERIES,
    FAM_RECURSOR_ECS_RESPONSES,
    FAM_RECURSOR_EDNS_PING_MATCHES,
    FAM_RECURSOR_EDNS_PING_MISMATCHES,
    FAM_RECURSOR_FAILED_HOST_ENTRIES,
    FAM_RECURSOR_NON_RESOLVING_NAMESERVER_ENTRIES,
    FAM_RECURSOR_IGNORED_PACKETS,
    FAM_RECURSOR_IPV6_OUTQUERIES,
    FAM_RECURSOR_IPV6_QUESTIONS,
    FAM_RECURSOR_MAX_CACHE_ENTRIES,
    FAM_RECURSOR_MAX_PACKETCACHE_ENTRIES,
    FAM_RECURSOR_MAX_MTHREAD_STACK_BYTES,
    FAM_RECURSOR_NEGCACHE_ENTRIES,
    FAM_RECURSOR_NO_PACKET_ERROR,
    FAM_RECURSOR_NOD_LOOKUPS_DROPPED_OVERSIZE,
    FAM_RECURSOR_NOEDNS_OUTQUERIES,
    FAM_RECURSOR_NOERROR_ANSWERS,
    FAM_RECURSOR_NOPING_OUTQUERIES,
    FAM_RECURSOR_NSSET_INVALIDATIONS,
    FAM_RECURSOR_NSSPEEDS_ENTRIES,
    FAM_RECURSOR_NXDOMAIN_ANSWERS,
    FAM_RECURSOR_OUTGOING_TIMEOUTS,
    FAM_RECURSOR_OUTGOING4_TIMEOUTS,
    FAM_RECURSOR_OUTGOING6_TIMEOUTS,
    FAM_RECURSOR_OVER_CAPACITY_DROPS,
    FAM_RECURSOR_PACKETCACHE_BYTES,
    FAM_RECURSOR_PACKETCACHE_ENTRIES,
    FAM_RECURSOR_PACKETCACHE_HITS,
    FAM_RECURSOR_PACKETCACHE_MISSES,
    FAM_RECURSOR_POLICY_DROPS,
    FAM_RECURSOR_POLICY_RESULT,
    FAM_RECURSOR_QA_LATENCY_SECONDS,
    FAM_RECURSOR_QUERY_PIPE_FULL_DROPS,
    FAM_RECURSOR_QUESTIONS,
    FAM_RECURSOR_REBALANCED_QUERIES,
    FAM_RECURSOR_RESOURCE_LIMITS,
    FAM_RECURSOR_SECURITY_STATUS,
    FAM_RECURSOR_SERVER_PARSE_ERRORS,
    FAM_RECURSOR_SERVFAIL_ANSWERS,
    FAM_RECURSOR_SPOOF_PREVENTS,
    FAM_RECURSOR_CPU_SYS_SECONDS,
    FAM_RECURSOR_TCP_CLIENT_OVERFLOW,
    FAM_RECURSOR_TCP_CLIENTS,
    FAM_RECURSOR_TCP_OUTQUERIES,
    FAM_RECURSOR_TCP_QUESTIONS,
    FAM_RECURSOR_THROTTLE_ENTRIES,
    FAM_RECURSOR_THROTTLED_OUT,
    FAM_RECURSOR_THROTTLED_OUTQUERIES,
    FAM_RECURSOR_TOO_OLD_DROPS,
    FAM_RECURSOR_TRUNCATED_DROPS,
    FAM_RECURSOR_EMPTY_QUERIES,
    FAM_RECURSOR_UNAUTHORIZED_TCP,
    FAM_RECURSOR_UNAUTHORIZED_UDP,
    FAM_RECURSOR_SOURCE_DISALLOWED_NOTIFY,
    FAM_RECURSOR_UNEXPECTED_PACKETS,
    FAM_RECURSOR_UNREACHABLES,
    FAM_RECURSOR_UPTIME_SECONDS,
    FAM_RECURSOR_CPU_USER_SECONDS,
    FAM_RECURSOR_VARIABLE_RESPONSES,
    FAM_RECURSOR_X_OUR_LATENCY_SECONDS,
    FAM_RECURSOR_X_OUR_TIME,
    FAM_RECURSOR_FD_USAGE,
    FAM_RECURSOR_REAL_MEMORY_USAGE_BYTES,
    FAM_RECURSOR_UDP_IN_ERRORS,
    FAM_RECURSOR_UDP_NOPORT_ERRORS,
    FAM_RECURSOR_UDP_RECVBUF_ERRORS,
    FAM_RECURSOR_UDP_SNDBUF_ERRORS,
    FAM_RECURSOR_UDP_IN_CSUM_ERRORS,
    FAM_RECURSOR_UDP6_IN_ERRORS,
    FAM_RECURSOR_UDP6_NOPORT_ERRORS,
    FAM_RECURSOR_UDP6_RECVBUF_ERRORS,
    FAM_RECURSOR_UDP6_SNDBUF_ERRORS,
    FAM_RECURSOR_UDP6_IN_CSUM_ERRORS,
    FAM_RECURSOR_CPU_IOWAIT_SECONDS,
    FAM_RECURSOR_CPU_STEAL_SECONDS,
    FAM_RECURSOR_PROXY_PROTOCOL_INVALID,
    FAM_RECURSOR_RECORD_CACHE_ACQUIRED,
    FAM_RECURSOR_RECORD_CACHE_CONTENDED,
    FAM_RECURSOR_PACKETCACHE_ACQUIRED,
    FAM_RECURSOR_PACKETCACHE_CONTENDED,
    FAM_RECURSOR_TASKQUEUE_EXPIRED,
    FAM_RECURSOR_TASKQUEUE_PUSHED,
    FAM_RECURSOR_TASKQUEUE_SIZE,
    FAM_RECURSOR_DOT_OUTQUERIES,
    FAM_RECURSOR_DNS64_PREFIX_ANSWERS,
    FAM_RECURSOR_AGGRESSIVE_NSEC_CACHE_ENTRIES,
    FAM_RECURSOR_AGGRESSIVE_NSEC_CACHE_NSEC_HITS,
    FAM_RECURSOR_AGGRESSIVE_NSEC_CACHE_NSEC_WC_HITS,
    FAM_RECURSOR_AGGRESSIVE_NSEC_CACHE_NSEC3_HITS,
    FAM_RECURSOR_AGGRESSIVE_NSEC_CACHE_NSEC3_WC_HITS,
    FAM_RECURSOR_ALMOST_EXPIRED_PUSHED,
    FAM_RECURSOR_ALMOST_EXPIRED_RUN,
    FAM_RECURSOR_ALMOST_EXPIRED_EXCEPTIONS,
    FAM_RECURSOR_IDLE_TCPOUT_CONNECTIONS,
    FAM_RECURSOR_MAINTENANCE_SECONDS,
    FAM_RECURSOR_MAINTENANCE_CALLS,
    FAM_RECURSOR_NOD_EVENTS,
    FAM_RECURSOR_UDR_EVENTS,
    FAM_RECURSOR_MAX_CHAIN_LENGTH,
    FAM_RECURSOR_MAX_CHAIN_WEIGHT,
    FAM_RECURSOR_TCP_OVERFLOW,
    FAM_RECURSOR_MAX,
};

static metric_family_t fams_recursor[FAM_RECURSOR_MAX] = {
    [FAM_RECURSOR_UP] = {
        .name = "recursor_up",
        .type = METRIC_TYPE_GAUGE,
        .help = "Could the recursor server be reached.",
    },
    [FAM_RECURSOR_ALL_OUTQUERIES] = {
        .name = "recursor_all_outqueries",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of outgoing UDP queries since starting.",
    },
    [FAM_RECURSOR_ANSWERS] = {
        .name = "recursor_answers",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of queries answered by response time.",
    },
    [FAM_RECURSOR_AUTH4_ANSWERS] = {
        .name = "recursor_auth4_answers",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of queries answered by authoritatives over IPv4 by response time.",
    },
    [FAM_RECURSOR_AUTH6_ANSWERS] = {
        .name = "recursor_auth6_answers",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of queries answered by authoritatives over IPv6 by response time.",
    },
    [FAM_RECURSOR_AUTH_ANSWERS] = {
        .name = "recursor_auth_answers",
        .type = METRIC_TYPE_COUNTER,
        .help = "Count of RCodes returned by authoritative servers",
    },
    [FAM_RECURSOR_AUTH_ZONE_QUERIES] = {
        .name = "recursor_auth_zone_queries",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of queries to locally hosted authoritative zones "
                "('setting-auth-zones') since starting.",
    },
    [FAM_RECURSOR_CACHE_BYTES] = {
        .name = "recursor_cache_bytes",
        .type = METRIC_TYPE_GAUGE,
        .help = "Size of the cache in bytes.",
    },
    [FAM_RECURSOR_CACHE_ENTRIES] = {
        .name = "recursor_cache_entries",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of entries in the cache.",
    },
    [FAM_RECURSOR_CACHE_HITS] = {
        .name = "recursor_cache_hits",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of cache hits since starting, "
                "this does **not** include hits that got answered from the packet-cache.",
    },
    [FAM_RECURSOR_CACHE_MISSES] = {
        .name = "recursor_cache_misses",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of cache misses since starting.",
    },
    [FAM_RECURSOR_CASE_MISMATCHES] = {
        .name = "recursor_case_mismatches",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of mismatches in character case since starting.",
    },
    [FAM_RECURSOR_CHAIN_RESENDS] = {
        .name = "recursor_chain_resends",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of queries chained to existing outstanding.",
    },
    [FAM_RECURSOR_CLIENT_PARSE_ERRORS] = {
        .name = "recursor_client_parse_errors",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of client packets that could not be parsed.",
    },
    [FAM_RECURSOR_CONCURRENT_QUERIES] = {
        .name = "recursor_concurrent_queries",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of MThreads currently running.",
    },
    [FAM_RECURSOR_THREAD_CPU_SECONDS] = {
        .name = "recursor_thread_cpu_seconds",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of seconds spent in this thread.",
    },
    [FAM_RECURSOR_ZONE_DISALLOWED_NOTIFY] = {
        .name = "recursor_zone_disallowed_notify",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of NOTIFY operations denied because of allow-notify-for restrictions.",
    },
    [FAM_RECURSOR_DNSSEC_AUTHENTIC_DATA_QUERIES] = {
        .name = "recursor_dnssec_authentic_data_queries",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of queries received with the AD bit set.",
    },
    [FAM_RECURSOR_DNSSEC_CHECK_DISABLED_QUERIES] = {
        .name = "recursor_dnssec_check_disabled_queries",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of queries received with the CD bit set.",
    },
    [FAM_RECURSOR_DNSSEC_QUERIES] = {
        .name = "recursor_dnssec_queries",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of queries received with the DO bit set.",
    },
    [FAM_RECURSOR_DNSSEC_RESULT_BOGUS] = {
        .name = "recursor_dnssec_result_bogus",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of responses sent, packet-cache hits excluded, "
                "that were in the Bogus state.",
    },
    [FAM_RECURSOR_DNSSEC_RESULT_BOGUS_REASON] = {
        .name = "recursor_dnssec_result_bogus_reason",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of responses sent, packet-cache hits excluded, "
                "that were in the Bogus state by reason.",
    },
    [FAM_RECURSOR_DNSSEC_RESULT_INDETERMINATE] = {
        .name = "recursor_dnssec_result_indeterminate",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of responses sent, packet-cache hits excluded, "
                "that were in the Indeterminate state.",
    },
    [FAM_RECURSOR_DNSSEC_RESULT_INSECURE] = {
        .name = "recursor_dnssec_result_insecure",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of responses sent, packet-cache hits excluded, "
                "that were in the Insecure state.",
    },
    [FAM_RECURSOR_DNSSEC_RESULT_NTA] = {
        .name = "recursor_dnssec_result_nta",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of responses sent, packet-cache hits excluded, "
                "that were in the (negative trust anchor) state.",
    },
    [FAM_RECURSOR_DNSSEC_RESULT_SECURE] = {
        .name = "recursor_dnssec_result_secure",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of responses sent, packet-cache hits excluded, "
                "that were in the Secure state.",
    },
    [FAM_RECURSOR_X_DNSSEC_RESULT_BOGUS] = {
        .name = "recursor_x_dnssec_result_bogus",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of responses sent, packet-cache hits excluded, "
                "that were in the Bogus state.",
    },
    [FAM_RECURSOR_X_DNSSEC_RESULT_BOGUS_REASON] = {
        .name = "recursor_x_dnssec_result_bogus_reason",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of responses sent, packet-cache hits excluded, "
                "that were in the Bogus state by reason.",
    },
    [FAM_RECURSOR_X_DNSSEC_RESULT_INDETERMINATE] = {
        .name = "recursor_x_dnssec_result_indeterminate",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of responses sent, packet-cache hits excluded, "
                "that were in the Indeterminate state.",
    },
    [FAM_RECURSOR_X_DNSSEC_RESULT_INSECURE] = {
        .name = "recursor_x_dnssec_result_insecure",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of responses sent, packet-cache hits excluded, "
                "that were in the Insecure state.",
    },
    [FAM_RECURSOR_X_DNSSEC_RESULT_NTA] = {
        .name = "recursor_x_dnssec_result_nta",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of responses sent, packet-cache hits excluded, "
                "that were in the (negative trust anchor) state.",
    },
    [FAM_RECURSOR_X_DNSSEC_RESULT_SECURE] = {
        .name = "recursor_x_dnssec_result_secure",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of responses sent, packet-cache hits excluded, "
                "that were in the Secure state.",
    },
    [FAM_RECURSOR_DNSSEC_VALIDATIONS] = {
        .name = "recursor_dnssec_validations",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of responses sent, packet-cache hits excluded, "
                "for which a DNSSEC validation was requested by "
                "either the client or the configuration.",
    },
    [FAM_RECURSOR_DONT_OUTQUERIES] = {
        .name = "recursor_dont_outqueries",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of outgoing queries dropped because of 'setting-dont-query' setting.",
    },
    [FAM_RECURSOR_QNAME_MIN_FALLBACK_SUCCESS] = {
        .name = "recursor_qname_min_fallback_success",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of successful queries due to fallback mechanism "
                "within 'qname-minimization' setting.",
    },
    [FAM_RECURSOR_ECS_QUERIES] = {
        .name = "recursor_ecs_queries",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of outgoing queries adorned with an EDNS Client Subnet option.",
    },
    [FAM_RECURSOR_ECS_RESPONSES] = {
        .name = "recursor_ecs_responses",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of responses received from authoritative servers "
                "with an EDNS Client Subnet option we used.",
    },
    [FAM_RECURSOR_EDNS_PING_MATCHES] = {
        .name = "recursor_edns_ping_matches",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of servers that sent a valid EDNS PING response.",
    },
    [FAM_RECURSOR_EDNS_PING_MISMATCHES] = {
        .name = "recursor_edns_ping_mismatches",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of servers that sent an invalid EDNS PING response.",
    },
    [FAM_RECURSOR_FAILED_HOST_ENTRIES] = {
        .name = "recursor_failed_host_entries",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of entries in the failed NS cache.",
    },
    [FAM_RECURSOR_NON_RESOLVING_NAMESERVER_ENTRIES] = {
        .name = "recursor_non_resolving_nameserver_entries",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of entries in the non-resolving NS name cache.",
    },
    [FAM_RECURSOR_IGNORED_PACKETS] = {
        .name = "recursor_ignored_packets",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of non-query packets received on server sockets "
                "that should only get query packets.",
    },
    [FAM_RECURSOR_IPV6_OUTQUERIES] = {
        .name = "recursor_ipv6_outqueries",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of outgoing queries over IPv6.",
    },
    [FAM_RECURSOR_IPV6_QUESTIONS] = {
        .name = "recursor_ipv6_questions",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of end-user initiated queries with the RD bit set, "
                "received over IPv6 UDP.",
    },
    [FAM_RECURSOR_MAX_CACHE_ENTRIES] = {
        .name = "recursor_max_cache_entries",
        .type = METRIC_TYPE_GAUGE,
        .help = "Currently configured maximum number of cache entries.",
    },
    [FAM_RECURSOR_MAX_PACKETCACHE_ENTRIES] = {
        .name = "recursor_max_packetcache_entries",
        .type = METRIC_TYPE_GAUGE,
        .help = "Currently configured maximum number of packet cache entries.",
    },
    [FAM_RECURSOR_MAX_MTHREAD_STACK_BYTES] = {
        .name = "recursor_max_mthread_stack_bytes",
        .type = METRIC_TYPE_GAUGE,
        .help = "Maximum amount of thread stack ever used in bytes.",
    },
    [FAM_RECURSOR_NEGCACHE_ENTRIES] = {
        .name = "recursor_negcache_entries",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of entries in the negative answer cache.",
    },
    [FAM_RECURSOR_NO_PACKET_ERROR] = {
        .name = "recursor_no_packet_error",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of erroneous received packets.",
    },
    [FAM_RECURSOR_NOD_LOOKUPS_DROPPED_OVERSIZE] = {
        .name = "recursor_nod_lookups_dropped_oversize",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of NOD lookups dropped because they would exceed the maximum name length.",
    },
    [FAM_RECURSOR_NOEDNS_OUTQUERIES] = {
        .name = "recursor_noedns_outqueries",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of queries sent out without EDNS.",
    },
    [FAM_RECURSOR_NOERROR_ANSWERS] = {
        .name = "recursor_noerror_answers",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of NOERROR answers since starting.",
    },
    [FAM_RECURSOR_NOPING_OUTQUERIES] = {
        .name = "recursor_noping_outqueries",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of queries sent out without EDNS PING.",
    },
    [FAM_RECURSOR_NSSET_INVALIDATIONS] = {
        .name = "recursor_nsset_invalidations",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of times an nsset was dropped because it no longer worked.",
    },
    [FAM_RECURSOR_NSSPEEDS_ENTRIES] = {
        .name = "recursor_nsspeeds_entries",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of entries in the NS speeds map.",
    },
    [FAM_RECURSOR_NXDOMAIN_ANSWERS] = {
        .name = "recursor_nxdomain_answers",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of NXDOMAIN answers since starting.",
    },
    [FAM_RECURSOR_OUTGOING_TIMEOUTS] = {
        .name = "recursor_outgoing_timeouts",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of timeouts on outgoing UDP queries since starting.",
    },
    [FAM_RECURSOR_OUTGOING4_TIMEOUTS] = {
        .name = "recursor_outgoing4_timeouts",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of timeouts on outgoing UDP IPv4 queries since starting.",
    },
    [FAM_RECURSOR_OUTGOING6_TIMEOUTS] = {
        .name = "recursor_outgoing6_timeouts",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of timeouts on outgoing UDP IPv6 queries since starting.",
    },
    [FAM_RECURSOR_OVER_CAPACITY_DROPS] = {
        .name = "recursor_over_capacity_drops",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of questions dropped because over maximum concurrent query limit.",
    },
    [FAM_RECURSOR_PACKETCACHE_BYTES] = {
        .name = "recursor_packetcache_bytes",
        .type = METRIC_TYPE_GAUGE,
        .help = "Size of the packet cache in bytes.",
    },
    [FAM_RECURSOR_PACKETCACHE_ENTRIES] = {
        .name = "recursor_packetcache_entries",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of packet cache entries.",
    },
    [FAM_RECURSOR_PACKETCACHE_HITS] = {
        .name = "recursor_packetcache_hits",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of packet cache hits.",
    },
    [FAM_RECURSOR_PACKETCACHE_MISSES] = {
        .name = "recursor_packetcache_misses",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of packet cache misses.",
    },
    [FAM_RECURSOR_POLICY_DROPS] = {
        .name = "recursor_policy_drops",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of packets dropped because of (Lua) policy decision.",
    },
    [FAM_RECURSOR_POLICY_RESULT] = {
        .name = "recursor_policy_result",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of packets by the result of the RPZ/filter engine.",
    },
    [FAM_RECURSOR_QA_LATENCY_SECONDS] = {
        .name = "recursor_qa_latency_seconds",
        .type = METRIC_TYPE_GAUGE,
        .help = "Shows the current latency average, in seconds, "
                "exponentially weighted over past 'latency-statistic-size' packets.",
    },
    [FAM_RECURSOR_QUERY_PIPE_FULL_DROPS] = {
        .name = "recursor_query_pipe_full_drops",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of questions dropped because the query distribution pipe was full.",
    },
    [FAM_RECURSOR_QUESTIONS] = {
        .name = "recursor_questions",
        .type = METRIC_TYPE_COUNTER,
        .help = "Counts all end-user initiated queries with the RD bit set.",
    },
    [FAM_RECURSOR_REBALANCED_QUERIES] = {
        .name = "recursor_rebalanced_queries",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of queries balanced to a different worker thread because "
                "the first selected one was above the target load configured "
                "with 'distribution-load-factor'.",
    },
    [FAM_RECURSOR_RESOURCE_LIMITS] = {
        .name = "recursor_resource_limits",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of queries that could not be performed because of resource limits.",
    },
    [FAM_RECURSOR_SECURITY_STATUS] = {
        .name = "recursor_security_status",
        .type = METRIC_TYPE_GAUGE,
        .help = "security status based on 'securitypolling'.",
    },
    [FAM_RECURSOR_SERVER_PARSE_ERRORS] = {
        .name = "recursor_server_parse_errors",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of server replied packets that could not be parsed.",
    },
    [FAM_RECURSOR_SERVFAIL_ANSWERS] = {
        .name = "recursor_servfail_answers",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of SERVFAIL answers since starting.",
    },
    [FAM_RECURSOR_SPOOF_PREVENTS] = {
        .name = "recursor_spoof_prevents",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of times PowerDNS considered itself spoofed, and dropped the data.",
    },
    [FAM_RECURSOR_CPU_SYS_SECONDS] = {
        .name = "recursor_cpu_sys_seconds",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total CPU seconds spent in 'system' mode.",
    },
    [FAM_RECURSOR_TCP_CLIENT_OVERFLOW] = {
        .name = "recursor_tcp_client_overflow",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of times an IP address was denied TCP access because "
                "it already had too many connections.",
    },
    [FAM_RECURSOR_TCP_CLIENTS] = {
        .name = "recursor_tcp_clients",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of currently active TCP/IP clients.",
    },
    [FAM_RECURSOR_TCP_OUTQUERIES] = {
        .name = "recursor_tcp_outqueries",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of outgoing TCP queries since starting.",
    },
    [FAM_RECURSOR_TCP_QUESTIONS] = {
        .name = "recursor_tcp_questions",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of all incoming TCP queries since starting.",
    },
    [FAM_RECURSOR_THROTTLE_ENTRIES] = {
        .name = "recursor_throttle_entries",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of entries in the throttle map.",
    },
    [FAM_RECURSOR_THROTTLED_OUT] = {
        .name = "recursor_throttled_out",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of throttled outgoing UDP queries since starting.",
    },
    [FAM_RECURSOR_THROTTLED_OUTQUERIES] = {
        .name = "recursor_throttled_outqueries",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of throttled outgoing UDP queries since starting.",
    },
    [FAM_RECURSOR_TOO_OLD_DROPS] = {
        .name = "recursor_too_old_drops",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of questions dropped that were too old.",
    },
    [FAM_RECURSOR_TRUNCATED_DROPS] = {
        .name = "recursor_truncated_drops",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of questions dropped because they were larger than 512 bytes.",
    },
    [FAM_RECURSOR_EMPTY_QUERIES] = {
        .name = "recursor_empty_queries",
        .type = METRIC_TYPE_COUNTER,
        .help = "Questions dropped because they had a QD count of 0.",
    },
    [FAM_RECURSOR_UNAUTHORIZED_TCP] = {
        .name = "recursor_unauthorized_tcp",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of TCP questions denied because of allow-from restrictions.",
    },
    [FAM_RECURSOR_UNAUTHORIZED_UDP] = {
        .name = "recursor_unauthorized_udp",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of UDP questions denied because of allow-from restrictions.",
    },
    [FAM_RECURSOR_SOURCE_DISALLOWED_NOTIFY] = {
        .name = "recursor_source_disallowed_notify",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of NOTIFY operations denied because of allow-notify-from restrictions.",
    },
    [FAM_RECURSOR_UNEXPECTED_PACKETS] = {
        .name = "recursor_unexpected_packets",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of answers from remote servers that were unexpected.",
    },
    [FAM_RECURSOR_UNREACHABLES] = {
        .name = "recursor_unreachables",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of times nameservers were unreachable since starting.",
    },
    [FAM_RECURSOR_UPTIME_SECONDS] = {
        .name = "recursor_uptime_seconds",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of seconds process has been running.",
    },
    [FAM_RECURSOR_CPU_USER_SECONDS] = {
        .name = "recursor_cpu_user_seconds",
        .type = METRIC_TYPE_COUNTER,
        .help = "Total CPU seconds spent in 'user' mode.",
    },
    [FAM_RECURSOR_VARIABLE_RESPONSES] = {
        .name = "recursor_variable_responses",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of responses that were marked as 'variable'.",
    },
    [FAM_RECURSOR_X_OUR_LATENCY_SECONDS] = {
        .name = "recursor_x_our_latency_seconds",
        .type = METRIC_TYPE_GAUGE,
        .help = "Shows the averaged time spent within PowerDNS, in seconds, "
                "exponentially weighted over past 'latency-statistic-size' packets.",
    },
    [FAM_RECURSOR_X_OUR_TIME] = {
        .name = "recursor_x_our_time",
        .type = METRIC_TYPE_COUNTER,
        .help = "Counts responses by the response time spent within the Recursor.",
    },
    [FAM_RECURSOR_FD_USAGE] = {
        .name = "recursor_fd_usage",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of open file descriptors.",
    },
    [FAM_RECURSOR_REAL_MEMORY_USAGE_BYTES] = {
        .name = "recursor_real_memory_usage_bytes",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of bytes real process memory usage.",
    },
    [FAM_RECURSOR_UDP_IN_ERRORS] = {
        .name = "recursor_udp_in_errors",
        .type = METRIC_TYPE_COUNTER,
        .help = "From /proc/net/snmp InErrors.",
    },
    [FAM_RECURSOR_UDP_NOPORT_ERRORS] = {
        .name = "recursor_udp_noport_errors",
        .type = METRIC_TYPE_COUNTER,
        .help = "From /proc/net/snmp NoPorts.",
    },
    [FAM_RECURSOR_UDP_RECVBUF_ERRORS] = {
        .name = "recursor_udp_recvbuf_errors",
        .type = METRIC_TYPE_COUNTER,
        .help = "From /proc/net/snmp RcvbufErrors.",
    },
    [FAM_RECURSOR_UDP_SNDBUF_ERRORS] = {
        .name = "recursor_udp_sndbuf_errors",
        .type = METRIC_TYPE_COUNTER,
        .help = "From /proc/net/snmp SndbufErrors.",
    },
    [FAM_RECURSOR_UDP_IN_CSUM_ERRORS] = {
        .name = "recursor_udp_in_csum_errors",
        .type = METRIC_TYPE_COUNTER,
        .help = "From /proc/net/snmp InCsumErrors.",
    },
    [FAM_RECURSOR_UDP6_IN_ERRORS] = {
        .name = "recursor_udp6_in_errors",
        .type = METRIC_TYPE_COUNTER,
        .help = "From /proc/net/snmp6 InErrors.",
    },
    [FAM_RECURSOR_UDP6_NOPORT_ERRORS] = {
        .name = "recursor_udp6_noport_errors",
        .type = METRIC_TYPE_COUNTER,
        .help = "From /proc/net/snmp6 NoPorts.",
    },
    [FAM_RECURSOR_UDP6_RECVBUF_ERRORS] = {
        .name = "recursor_udp6_recvbuf_errors",
        .type = METRIC_TYPE_COUNTER,
        .help = "From /proc/net/snmp6 RcvbufErrors.",
    },
    [FAM_RECURSOR_UDP6_SNDBUF_ERRORS] = {
        .name = "recursor_udp6_sndbuf_errors",
        .type = METRIC_TYPE_COUNTER,
        .help = "From /proc/net/snmp6 SndbufErrors.",
    },
    [FAM_RECURSOR_UDP6_IN_CSUM_ERRORS] = {
        .name = "recursor_udp6_in_csum_errors",
        .type = METRIC_TYPE_COUNTER,
        .help = "From /proc/net/snmp6 InCsumErrors.",
    },
    [FAM_RECURSOR_CPU_IOWAIT_SECONDS] = {
        .name = "recursor_cpu_iowait_seconds",
        .type = METRIC_TYPE_COUNTER,
        .help = "Time spent waiting for I/O to complete by the whole system, in seconds.",
    },
    [FAM_RECURSOR_CPU_STEAL_SECONDS] = {
        .name = "recursor_cpu_steal_seconds",
        .type = METRIC_TYPE_COUNTER,
        .help = "Stolen time, which is the time spent by the whole system "
                "in other operating systems when running in a virtualized environment, "
                "in seconds.",
    },
    [FAM_RECURSOR_PROXY_PROTOCOL_INVALID] = {
        .name = "recursor_proxy_protocol_invalid",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of invalid proxy-protocol headers received.",
    },
    [FAM_RECURSOR_RECORD_CACHE_ACQUIRED] = {
        .name = "recursor_record_cache_acquired",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of record cache lock acquisitions.",
    },
    [FAM_RECURSOR_RECORD_CACHE_CONTENDED] = {
        .name = "recursor_record_cache_contended",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of contended record cache lock acquisitions.",
    },
    [FAM_RECURSOR_PACKETCACHE_ACQUIRED] = {
        .name = "recursor_packetcache_acquired",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of packet cache lock acquisitions.",
    },
    [FAM_RECURSOR_PACKETCACHE_CONTENDED] = {
        .name = "recursor_packetcache_contended",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of contended packet cache lock acquisitions.",
    },
    [FAM_RECURSOR_TASKQUEUE_EXPIRED] = {
        .name = "recursor_taskqueue_expired",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of tasks expired before they could be run.",
    },
    [FAM_RECURSOR_TASKQUEUE_PUSHED] = {
        .name = "recursor_taskqueue_pushed",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of tasks pushed to the taskqueues.",
    },
    [FAM_RECURSOR_TASKQUEUE_SIZE] = {
        .name = "recursor_taskqueue_size",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of tasks currently in the taskqueue.",
    },
    [FAM_RECURSOR_DOT_OUTQUERIES] = {
        .name = "recursor_dot_outqueries",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of outgoing DoT queries since starting.",
    },
    [FAM_RECURSOR_DNS64_PREFIX_ANSWERS] = {
        .name = "recursor_dns64_prefix_answers",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of AAAA and PTR generated by a matching dns64-prefix.",
    },
    [FAM_RECURSOR_AGGRESSIVE_NSEC_CACHE_ENTRIES] = {
        .name = "recursor_aggressive_nsec_cache_entries",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of entries in the aggressive NSEC cache.",
    },
    [FAM_RECURSOR_AGGRESSIVE_NSEC_CACHE_NSEC_HITS] = {
        .name = "recursor_aggressive_nsec_cache_nsec_hits",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of NSEC-related hits from the aggressive NSEC cache.",
    },
    [FAM_RECURSOR_AGGRESSIVE_NSEC_CACHE_NSEC_WC_HITS] = {
        .name = "recursor_aggressive_nsec_cache_nsec_wc_hits",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of answers synthesized from the NSEC aggressive cache.",
    },
    [FAM_RECURSOR_AGGRESSIVE_NSEC_CACHE_NSEC3_HITS] = {
        .name = "recursor_aggressive_nsec_cache_nsec3_hits",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of NSEC3-related hits from the aggressive NSEC cache.",
    },
    [FAM_RECURSOR_AGGRESSIVE_NSEC_CACHE_NSEC3_WC_HITS] = {
        .name = "recursor_aggressive_nsec_cache_nsec3_wc_hits",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of answers synthesized from the NSEC3 aggressive cache.",
    },
    [FAM_RECURSOR_ALMOST_EXPIRED_PUSHED] = {
        .name = "recursor_almost_expired_pushed",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of almost-expired tasks pushed.",
    },
    [FAM_RECURSOR_ALMOST_EXPIRED_RUN] = {
        .name = "recursor_almost_expired_run",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of almost-expired tasks run to completion.",
    },
    [FAM_RECURSOR_ALMOST_EXPIRED_EXCEPTIONS] = {
        .name = "recursor_almost_expired_exceptions",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of almost-expired tasks that caused an exception.",
    },
    [FAM_RECURSOR_IDLE_TCPOUT_CONNECTIONS] = {
        .name = "recursor_idle_tcpout_connections",
        .type = METRIC_TYPE_GAUGE,
        .help = "Number of connections in the TCP idle outgoing connections pool.",
    },
    [FAM_RECURSOR_MAINTENANCE_SECONDS] = {
        .name = "recursor_maintenance_seconds",
        .type = METRIC_TYPE_COUNTER,
        .help = "Time spent doing internal maintenance, including Lua maintenance, in seconds.",
    },
    [FAM_RECURSOR_MAINTENANCE_CALLS] = {
        .name = "recursor_maintenance_calls",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of times internal maintenance has been called, including Lua maintenance.",
    },
    [FAM_RECURSOR_NOD_EVENTS] = {
        .name = "recursor_nod_events",
        .type = METRIC_TYPE_COUNTER,
        .help = "Count of NOD events.",
    },
    [FAM_RECURSOR_UDR_EVENTS] = {
        .name = "recursor_udr_events",
        .type = METRIC_TYPE_COUNTER,
        .help = "Count of UDR events.",
    },
    [FAM_RECURSOR_MAX_CHAIN_LENGTH] = {
        .name = "recursor_max_chain_length",
        .type = METRIC_TYPE_GAUGE,
        .help = "Maximum chain length.",
    },
    [FAM_RECURSOR_MAX_CHAIN_WEIGHT] = {
        .name = "recursor_max_chain_weight",
        .type = METRIC_TYPE_GAUGE,
        .help = "Maximum chain weight.",
    },
    [FAM_RECURSOR_TCP_OVERFLOW] = {
        .name = "recursor_tcp_overflow",
        .type = METRIC_TYPE_COUNTER,
        .help = "Number of times max number of TCP connections limit reached.",
    }
};

#include "plugins/recursor/recursor.h"

typedef enum {
    RECURSOR_PROTOCOL_V1,
    RECURSOR_PROTOCOL_V2,
    RECURSOR_PROTOCOL_V3,
} recursor_protocol_t;

typedef struct {
    char *name;
    recursor_protocol_t version;
    label_set_t labels;
    plugin_filter_t *filter;
    cdtime_t timeout;
    char command[24];
    size_t command_size;
    char *local_sockpath;
    char *sockpath;
    metric_family_t fams[FAM_RECURSOR_MAX];
} recursor_t;

static void recursor_free(void *arg)
{
    recursor_t *recursor = arg;
    if (recursor == NULL)
        return;

    free(recursor->name);
    label_set_reset(&recursor->labels);
    plugin_filter_free(recursor->filter);
    free(recursor->local_sockpath);
    free(recursor->sockpath);

    free(recursor);
}

/* Reads exactly count bytes from a stream socket. Unlike sread, EAGAIN is not
 * retried as it is returned when the SO_RCVTIMEO timeout expires. */
static int recursor_recv_full(int sd, void *buf, size_t count)
{
    char *ptr = buf;
    size_t nleft = count;

    while (nleft > 0) {
        ssize_t status = recv(sd, ptr, nleft, /* flags = */ 0);
        if ((status < 0) && (errno == EINTR))
            continue;
        if (status < 0)
            return -1;
        if (status == 0) {
            errno = ECONNRESET;
            return -1;
        }
        nleft -= (size_t)status;
        ptr += (size_t)status;
    }

    return 0;
}

static char *recursor_cmd(recursor_t *recursor, char *buffer, size_t size)
{
    int sd = -1;

    switch (recursor->version) {
    case RECURSOR_PROTOCOL_V1:
    case RECURSOR_PROTOCOL_V2:
        /* Remove a stale local socket (e.g. left after a crash), otherwise
         * bind fails with EADDRINUSE. */
        if (recursor->local_sockpath[0] != '@') {
            struct stat sb;
            if ((lstat(recursor->local_sockpath, &sb) == 0) && S_ISSOCK(sb.st_mode))
                unlink(recursor->local_sockpath);
        }
        sd = socket_connect_unix_dgram(recursor->local_sockpath, recursor->sockpath,
                                       recursor->timeout);
        break;
    case RECURSOR_PROTOCOL_V3:
        sd = socket_connect_unix_stream(recursor->sockpath, recursor->timeout);
        break;
    }

    if (sd < 0)
        return NULL;

    if (recursor->version == RECURSOR_PROTOCOL_V2) {
        uint32_t zero = 0;
        int status = send(sd, &zero, sizeof(zero), 0);
        if (status < 0) {
           PLUGIN_ERROR("Socket '%s' send failed: %s", recursor->sockpath, STRERRNO);
            close(sd);
            return NULL;
        }
    }

    int status = send(sd, recursor->command, recursor->command_size, 0);
    if (status < 0) {
        PLUGIN_ERROR("Socket '%s' send failed: %s", recursor->sockpath, STRERRNO);
        close(sd);
        return NULL;
    }

    if (recursor->version == RECURSOR_PROTOCOL_V3) {
        /* The response is a 4 bytes return code, the size of the data as
         * size_t and the data. In a stream socket it can arrive in pieces. */
        char header[sizeof(uint32_t) + sizeof(size_t)];
        if (recursor_recv_full(sd, header, sizeof(header)) != 0) {
            PLUGIN_ERROR("Socket '%s' recv failed: %s", recursor->sockpath, STRERRNO);
            close(sd);
            return NULL;
        }

        uint32_t retcode = 0;
        memcpy(&retcode, header, sizeof(uint32_t));
        size_t response_size = 0;
        memcpy(&response_size, header + sizeof(uint32_t), sizeof(size_t));
        if (response_size > (size - 1)) {
            PLUGIN_ERROR("Response too large: %zu bytes.", response_size);
            close(sd);
            return NULL;
        }

        if (recursor_recv_full(sd, buffer, response_size) != 0) {
            PLUGIN_ERROR("Socket '%s' recv failed: %s", recursor->sockpath, STRERRNO);
            close(sd);
            return NULL;
        }

        close(sd);
        buffer[response_size] = '\0';

        if (retcode != 0) {
            PLUGIN_ERROR("Socket '%s' returned status %" PRIu32 ": %s",
                         recursor->sockpath, retcode, buffer);
            return NULL;
        }

        return buffer;
    }

    status = recv(sd, buffer, size - 1, /* flags = */ 0);
    if (status < 0) {
        PLUGIN_ERROR("Socket '%s' recv failed: %s", recursor->sockpath, STRERRNO);
        close(sd);
        return NULL;
    }
    if (status == 0) {
        PLUGIN_ERROR("Socket '%s': empty response.", recursor->sockpath);
        close(sd);
        return NULL;
    }

    if (recursor->version == RECURSOR_PROTOCOL_V2) {
        uint32_t retcode = 0;
        if ((size_t)status == sizeof(retcode)) {
            memcpy(&retcode, buffer, sizeof(retcode));
            status = recv(sd, buffer, size - 1, /* flags = */ 0);
            if (status < 0) {
                PLUGIN_ERROR("Socket '%s' recv failed: %s", recursor->sockpath, STRERRNO);
                close(sd);
                return NULL;
            }
            close(sd);
            buffer[status] = '\0';
            if (retcode != 0) {
                PLUGIN_ERROR("Socket '%s' returned status %" PRIu32 ": %s",
                             recursor->sockpath, retcode, buffer);
                return NULL;
            }
            if (status == 0) {
                PLUGIN_ERROR("Socket '%s': empty response.", recursor->sockpath);
                return NULL;
            }
            return buffer;
        }
    }

    size_t buffer_size = status;
    buffer[buffer_size] = '\0';

    close(sd);

    switch (recursor->version) {
    case RECURSOR_PROTOCOL_V1:
        return buffer;
        break;
    case RECURSOR_PROTOCOL_V2: {
        uint32_t retcode = 0;
        if (buffer_size < sizeof(retcode)) {
            PLUGIN_ERROR("Response too small.");
            return NULL;
        }
        memcpy(&retcode, buffer, sizeof(retcode));
        if (retcode != 0) {
            PLUGIN_ERROR("Socket '%s' returned status %" PRIu32 ": %s",
                         recursor->sockpath, retcode, buffer + sizeof(retcode));
            return NULL;
        }
        if (buffer_size == sizeof(retcode)) {
            PLUGIN_ERROR("Response too small.");
            return NULL;
        }
        return buffer + sizeof(retcode);
    }   break;
    case RECURSOR_PROTOCOL_V3:
        /* Already handled. */
        break;
    }

    return NULL;
}

static int recursor_read(user_data_t *user_data)
{
    if ((user_data == NULL) || (user_data->data == NULL))
        return -1;

    recursor_t *recursor = user_data->data;

    char buffer[65536];
    char *response = recursor_cmd(recursor, buffer, sizeof(buffer));
    if (((recursor->version == RECURSOR_PROTOCOL_V1) ||
         (recursor->version == RECURSOR_PROTOCOL_V2)) &&
        (recursor->local_sockpath[0] != '@'))
        unlink(recursor->local_sockpath);
    if (response == NULL) {
        metric_family_append(&recursor->fams[FAM_RECURSOR_UP], VALUE_GAUGE(0),
                             &recursor->labels, NULL);
        plugin_dispatch_metric_family_filtered(&recursor->fams[FAM_RECURSOR_UP],
                                               recursor->filter, 0);
        return 0;
    }

    metric_family_append(&recursor->fams[FAM_RECURSOR_UP], VALUE_GAUGE(1), &recursor->labels, NULL);

    long ticks = sysconf(_SC_CLK_TCK);
    double clk_tck_scale = (ticks > 0) ? (1.0 / (double)ticks) : 0.01;

    char *saveptr = NULL;
    char *line;
    while ((line = strtok_r(response, "\n", &saveptr)) != NULL) {
        response = NULL;

        /* Each line is "key<TAB>value": split by the first tab or space. */
        char *key = line + strspn(line, " \t");
        size_t klen = strcspn(key, " \t\r");
        if (key[klen] == '\0')
            continue;
        key[klen] = '\0';

        char *value = key + klen + 1;
        value += strspn(value, " \t");
        size_t value_len = strlen(value);
        while ((value_len > 0) && isspace((unsigned char)value[value_len - 1]))
            value[--value_len] = '\0';
        if (value_len == 0)
            continue;

        const struct recursor_metric *m = recursor_get_key(key, strlen(key));
        if (m == NULL) {
            switch (key[0]) {
            case 'a': {
                if (strncmp(key, "auth-", strlen("auth-")) != 0)
                    continue;
                key += strlen("auth-");
                size_t key_len = strlen(key);
                if (key_len <= strlen("-answers"))
                    continue;
                key_len -= strlen("-answers");
                if (strncmp(key + key_len, "-answers", strlen("-answers")) != 0)
                    continue;
                key[key_len] = '\0';

                uint64_t num = 0;
                if (parse_uinteger(value, &num) != 0) {
                    PLUGIN_DEBUG("Failed to parse number for '%s': '%s'.", key, value);
                    continue;
                }

                metric_family_append(&recursor->fams[FAM_RECURSOR_AUTH_ANSWERS],
                                     VALUE_COUNTER(num), &recursor->labels,
                                     &LABEL_PAIR_CONST("rcode", key), NULL);
                continue;
            }   break;
            case 'c': {
                if (strncmp(key, "cpu-msec-thread-", strlen("cpu-msec-thread-")) != 0)
                    continue;
                key += strlen("cpu-msec-thread-");

                uint64_t num = 0;
                if (parse_uinteger(value, &num) != 0) {
                    PLUGIN_DEBUG("Failed to parse number for '%s': '%s'.", key, value);
                    continue;
                }

                metric_family_append(&recursor->fams[FAM_RECURSOR_THREAD_CPU_SECONDS],
                                     VALUE_COUNTER_FLOAT64((double)num * 0.001),
                                     &recursor->labels,
                                     &LABEL_PAIR_CONST("thread", key), NULL);

                continue;
            }   break;
            }

            continue;
        }

        metric_family_t *fam = &recursor->fams[m->fam];

        double scale = m->scale;
        if ((m->fam == FAM_RECURSOR_CPU_IOWAIT_SECONDS) ||
            (m->fam == FAM_RECURSOR_CPU_STEAL_SECONDS))
            scale = clk_tck_scale;

        value_t mvalue = {0};

        if (fam->type == METRIC_TYPE_COUNTER) {
            uint64_t num = 0;
            if (parse_uinteger(value, &num) != 0) {
                PLUGIN_DEBUG("Failed to parse number for '%s': '%s'.", key, value);
                continue;
            }
            if (scale == 0) {
                mvalue = VALUE_COUNTER(num);
            } else {
                mvalue = VALUE_COUNTER_FLOAT64((double)num * scale);
            }
        } else if (fam->type == METRIC_TYPE_GAUGE) {
            double num = 0;
            if (parse_double(value, &num) != 0) {
                PLUGIN_DEBUG("Failed to parse number for '%s': '%s'.", key, value);
                continue;
            }
            if (scale == 0) {
                mvalue = VALUE_GAUGE(num);
            } else {
                mvalue = VALUE_GAUGE(num * scale);
            }
        } else {
            continue;
        }

        if ((m->lkey != NULL) && (m->lvalue != NULL))
            metric_family_append(fam, mvalue, &recursor->labels,
                                 &LABEL_PAIR_CONST(m->lkey, m->lvalue), NULL);
        else
            metric_family_append(fam, mvalue, &recursor->labels, NULL);
    }

    plugin_dispatch_metric_family_array_filtered(recursor->fams, FAM_RECURSOR_MAX,
                                                 recursor->filter, 0);

    return 0;
}

static int recursor_config_instance(config_item_t *ci)
{
    recursor_t *recursor = calloc(1, sizeof(*recursor));
    if (recursor == NULL) {
        PLUGIN_ERROR("calloc failed.");
        return -1;
    }

    memcpy(recursor->fams, fams_recursor, sizeof(recursor->fams[0])*FAM_RECURSOR_MAX);

    int status = cf_util_get_string(ci, &recursor->name);
    if (status != 0) {
        PLUGIN_ERROR("Missing recursor name.");
        free(recursor);
        return status;
    }

    recursor->version = RECURSOR_PROTOCOL_V3;

    plugin_interval_t interval = {0};
    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("label", child->key) == 0) {
            status = cf_util_get_label(child, &recursor->labels);
        } else if (strcasecmp("interval", child->key) == 0) {
            status = cf_util_get_interval(child, &interval);
        } else if (strcasecmp("timeout", child->key) == 0) {
            status = cf_util_get_cdtime(child, &recursor->timeout);
        } else if (strcasecmp("local-socket", child->key) == 0) {
            status = cf_util_get_string(child, &recursor->local_sockpath);
        } else if (strcasecmp("socket", child->key) == 0) {
            status = cf_util_get_string(child, &recursor->sockpath);
        } else if (strcasecmp("protocol", child->key) == 0) {
            int version = 0;
            status = cf_util_get_int(child, &version);
            if (status == 0) {
                if ((version > 0) && (version < 4)) {
                    recursor->version = version - 1;
                } else {
                    PLUGIN_ERROR("Invalid protocol number '%d' in %s:%d,"
                                 " must be 1, 2 or 3.",
                                 version, cf_get_file(child), cf_get_lineno(child));
                    status = -1;
                }
            }
        } else if (strcasecmp("filter", child->key) == 0) {
            status = plugin_filter_configure(child, &recursor->filter);
        } else {
            PLUGIN_ERROR("Option '%s' in %s:%d is not allowed.",
                          child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0) {
        recursor_free(recursor);
        return -1;
    }

    uint32_t zero = 0;

    switch (recursor->version) {
    case RECURSOR_PROTOCOL_V1:
        sstrncpy(recursor->command, "get-all\n", sizeof(recursor->command));
        recursor->command_size = strlen(recursor->command);
        break;
    case RECURSOR_PROTOCOL_V2:
        sstrncpy(recursor->command, "get-all", sizeof(recursor->command));
        recursor->command_size = strlen(recursor->command);
        break;
    case RECURSOR_PROTOCOL_V3:
        memcpy(recursor->command, &zero, sizeof(uint32_t));
        recursor->command_size = strlen("get-all");
        memcpy(recursor->command + sizeof(uint32_t), &recursor->command_size, sizeof(size_t));
        sstrncpy(recursor->command + sizeof(uint32_t) + sizeof(size_t), "get-all",
                    sizeof(recursor->command) - sizeof(uint32_t) - sizeof(size_t));
        recursor->command_size += sizeof(uint32_t) + sizeof(size_t);
        break;
    }

    if (recursor->sockpath == NULL) {
        recursor->sockpath = strdup(RECURSOR_SOCKET);
        if (recursor->sockpath == NULL) {
           PLUGIN_ERROR("strdup failed.");
           recursor_free(recursor);
           return -1;
        }
    }

    if (recursor->local_sockpath == NULL) {
        size_t len = strlen(LOCAL_SOCKPATH) + strlen(recursor->name) + 2;
        recursor->local_sockpath = malloc(len);
        if (recursor->local_sockpath == NULL) {
           PLUGIN_ERROR("malloc failed.");
           recursor_free(recursor);
           return -1;
        }
        ssnprintf(recursor->local_sockpath, len, "%s-%s", LOCAL_SOCKPATH, recursor->name);
    }

    if (recursor->timeout == 0) {
        if (interval.interval == 0) {
            recursor->timeout = plugin_get_interval() * 3 / 4;
        } else {
            recursor->timeout = interval.interval * 3 / 4;
        }
    }

    status = label_set_add(&recursor->labels, true, "instance", recursor->name);
    if (status != 0) {
        PLUGIN_ERROR("Failed to add the 'instance' label.");
        recursor_free(recursor);
        return -1;
    }

    return plugin_register_complex_read("recursor", recursor->name,
                                        recursor_read, &interval,
                                        &(user_data_t){ .data = recursor,
                                                        .free_func = recursor_free});
}

static int recursor_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("instance", child->key) == 0) {
            status = recursor_config_instance(child);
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

void module_register(void)
{
    plugin_register_config("recursor", recursor_config);
}
