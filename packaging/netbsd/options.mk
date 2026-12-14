# $NetBSD$

PKG_OPTIONS_VAR=	PKG_OPTIONS.ncollectd
PKG_SUPPORTED_OPTIONS=	curl ldap lua mysql pcap pgsql python redis snmp xml
PKG_SUGGESTED_OPTIONS=	curl xml

.include "../../mk/bsd.options.mk"

PLIST_VARS+=		curl ldap lua mysql pcap pgsql python redis snmp xml bind

###
### curl
###
.if !empty(PKG_OPTIONS:Mcurl)
.include "../../www/curl/buildlink3.mk"
NCOLLECTD_PLUGINS+=	apache ats haproxy http jolokia nginx nginx_vts redfish \
			scraper squid write_http
PLIST.curl=		yes
.endif

###
### ldap
###
.if !empty(PKG_OPTIONS:Mldap)
.include "../../databases/openldap-client/buildlink3.mk"
NCOLLECTD_PLUGINS+=	ds389 ldap openldap
PLIST.ldap=		yes
.endif

###
### lua
###
.if !empty(PKG_OPTIONS:Mlua)
.include "../../lang/lua/buildlink3.mk"
NCOLLECTD_PLUGINS+=	lua
PLIST.lua=		yes
.endif

###
### mysql
###
.if !empty(PKG_OPTIONS:Mmysql)
.include "../../mk/mysql.buildlink3.mk"
NCOLLECTD_PLUGINS+=	mysql proxysql
PLIST.mysql=		yes
.endif

###
### pcap
###
.if !empty(PKG_OPTIONS:Mpcap)
.include "../../net/libpcap/buildlink3.mk"
NCOLLECTD_PLUGINS+=	pcap
PLIST.pcap=		yes
.endif

###
### pgsql
###
.if !empty(PKG_OPTIONS:Mpgsql)
.include "../../mk/pgsql.buildlink3.mk"
NCOLLECTD_PLUGINS+=	pgbouncer pgpool postgresql write_postgresql
PLIST.pgsql=		yes
.endif

###
### python
###
.if !empty(PKG_OPTIONS:Mpython)
.include "../../lang/python/pyversion.mk"
.include "${PYPKGSRCDIR}/buildlink3.mk"
CMAKE_ARGS+=		-DPYTHON_CONFIG:STRING=${PREFIX}/bin/python${PYVERSSUFFIX}-config
NCOLLECTD_PLUGINS+=	python
PLIST.python=		yes
.endif

###
### redis
###
.if !empty(PKG_OPTIONS:Mredis)
.include "../../databases/hiredis/buildlink3.mk"
NCOLLECTD_PLUGINS+=	redis write_redis
PLIST.redis=		yes
.endif

###
### snmp
###
.if !empty(PKG_OPTIONS:Msnmp)
.include "../../net/net-snmp/buildlink3.mk"
NCOLLECTD_PLUGINS+=	notify_snmp snmp
PLIST.snmp=		yes
.endif

###
### xml
###
.if !empty(PKG_OPTIONS:Mxml)
.include "../../textproc/libxml2/buildlink3.mk"
NCOLLECTD_PLUGINS+=	match_xpath
PLIST.xml=		yes
.endif

###
### bind needs both libcurl and libxml2
###
.if !empty(PKG_OPTIONS:Mcurl) && !empty(PKG_OPTIONS:Mxml)
NCOLLECTD_PLUGINS+=	bind
PLIST.bind=		yes
.endif
