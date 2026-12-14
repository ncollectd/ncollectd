# $NetBSD$

DISTNAME=	ncollectd-0.0.0
CATEGORIES=	sysutils
MASTER_SITES=	https://ncollectd.org/files/
EXTRACT_SUFX=	.tar.xz

MAINTAINER=	info@ncollectd.org
HOMEPAGE=	https://ncollectd.org/
COMMENT=	Statistics collection and monitoring daemon
LICENSE=	gnu-gpl-v2

USE_LANGUAGES=	c
USE_CMAKE=	yes
USE_TOOLS+=	bison flex pkg-config
TOOL_DEPENDS+=	gperf>=3.1:../../devel/gperf

EGDIR=		${PREFIX}/share/examples/ncollectd
NCOLLECTD_DB=	${VARBASE}/db/ncollectd

CONF_FILES=	${EGDIR}/ncollectd.conf ${PKG_SYSCONFDIR}/ncollectd.conf
OWN_DIRS=	${NCOLLECTD_DB}
RCD_SCRIPTS=	ncollectd

INSTALLATION_DIRS+=	${EGDIR}

# Only the plugins listed here (and the ones added by options.mk) are built,
# so that the PLIST does not depend on what is installed on the build host.
NCOLLECTD_PLUGINS=	apcups beanstalkd ceph cert chrony contextswitch cpu df \
			disk dnsmasq entropy exec fcgi filecount freeradius \
			info interface irq javascript kea keepalived load \
			log_file log_gelf log_syslog match_csv match_jsonpath \
			match_regex match_table memcached memory nagios_check \
			netstat_udp notify_exec notify_nagios nsd ntpd olsrd \
			openntpd openvpn pdns ping postfix processes recursor \
			routeros sendmail statsd swap table tail tcpconns uname \
			unbound uptime uuid write_file write_log write_tcp \
			write_udp zookeeper

CMAKE_ARGS+=	-DCMAKE_INSTALL_SYSCONFDIR:PATH=${PKG_SYSCONFDIR}
CMAKE_ARGS+=	-DCMAKE_INSTALL_LOCALSTATEDIR:PATH=${VARBASE}
CMAKE_ARGS+=	-DCMAKE_INSTALL_MANDIR:PATH=${PREFIX}/${PKGMANDIR}
CMAKE_ARGS+=	-DENABLE_WERROR:BOOL=OFF
CMAKE_ARGS+=	-DENABLE_ALL_PLUGINS:STRING=OFF

.include "options.mk"

.for plugin in ${NCOLLECTD_PLUGINS}
CMAKE_ARGS+=	-DPLUGIN_${plugin:tu}:BOOL=ON
.endfor

# The configuration file is installed as an example and handled by
# CONF_FILES. The data directory is ${NCOLLECTD_DB} (OWN_DIRS) and the PID
# file is written in ${VARBASE}/run, neither belongs to the package.
post-install:
	${SED} -e 's|${VARBASE}/lib/ncollectd|${NCOLLECTD_DB}|' \
		${WRKSRC}/src/ncollectd/ncollectd.conf \
		> ${DESTDIR}${EGDIR}/ncollectd.conf
	${RM} -f ${DESTDIR}${PKG_SYSCONFDIR}/ncollectd.conf
	${RM} -rf ${DESTDIR}${VARBASE}/lib/ncollectd ${DESTDIR}${VARBASE}/run
	${RMDIR} ${DESTDIR}${PREFIX}/share/ncollectd 2>/dev/null || ${TRUE}

# cert, nsd, routeros and unbound
.include "../../security/openssl/buildlink3.mk"
.include "../../mk/pthread.buildlink3.mk"
.include "../../mk/bsd.pkg.mk"
