#
# This is free software, licensed under the GNU General Public License v2.
# See /LICENSE for more information.
#

include $(TOPDIR)/rules.mk

PKG_NAME:=ncollectd
PKG_VERSION:=0.0.0
PKG_RELEASE:=1

PKG_SOURCE:=$(PKG_NAME)-$(PKG_VERSION).tar.xz
PKG_SOURCE_URL:=https://ncollectd.org/files/
# Set the hash of the release tarball.
PKG_HASH:=skip

PKG_MAINTAINER:=ncollectd <info@ncollectd.org>
PKG_LICENSE:=GPL-2.0-only
PKG_LICENSE_FILES:=COPYING

PKG_BUILD_PARALLEL:=1
PKG_BUILD_FLAGS:=no-mips16
# bison and flex come with the OpenWrt tools
PKG_BUILD_DEPENDS:=gperf/host

CMAKE_INSTALL:=1

# Plugins that are not offered: other operating systems, systemd,
# proprietary libraries and libraries that are not in the feeds.
NCOLLECTD_PLUGINS_DISABLED:= \
	btrfs \
	certmonger \
	cups \
	db2 \
	dcpmm \
	ebpf \
	epics \
	gpu_intel \
	gpu_nvidia \
	hba \
	intel_rdt \
	ipmi \
	ipstats \
	java \
	journal \
	log_systemd \
	logind \
	lpar \
	mongodb \
	mq \
	netstat_udp \
	oracle \
	perl \
	pf \
	sigrok \
	slurm \
	sssd \
	systemd \
	systemd_resolved \
	varnish \
	virt \
	wlm \
	wpar \
	write_amqp1 \
	write_mongodb \
	xencpu \
	zone

NCOLLECTD_PLUGINS_SELECTED:= \
	apache \
	apcups \
	arp \
	arpcache \
	ats \
	avccache \
	battery \
	bcache \
	beanstalkd \
	bind \
	bonding \
	buddyinfo \
	ceph \
	cert \
	cgroups \
	chrony \
	cifs \
	conntrack \
	contextswitch \
	coretemp \
	cpu \
	cpufreq \
	cpusleep \
	df \
	disk \
	dmi \
	dns \
	dnsmasq \
	docker \
	drbd \
	ds389 \
	edac \
	entropy \
	ethstat \
	exec \
	fcgi \
	fchost \
	fhcount \
	filecount \
	freeradius \
	fscache \
	gps \
	haproxy \
	http \
	hugepages \
	infiniband \
	info \
	interface \
	ipc \
	iptables \
	ipvs \
	irq \
	iscsi \
	javascript \
	jolokia \
	kafka \
	kea \
	keepalived \
	ksm \
	ldap \
	load \
	locks \
	log_file \
	log_gelf \
	log_syslog \
	lua \
	lvm \
	match_csv \
	match_jsonpath \
	match_regex \
	match_table \
	match_xpath \
	md \
	memcached \
	meminfo \
	memory \
	mmc \
	modbus \
	mosquitto \
	mssql \
	multipathd \
	mysql \
	nagios_check \
	nfacct \
	nfconntrack \
	nfs \
	nfsd \
	nftables \
	nginx \
	nginx_vts \
	notify_email \
	notify_exec \
	notify_nagios \
	notify_snmp \
	nsd \
	ntpd \
	numa \
	nut \
	odbc \
	olsrd \
	openldap \
	openntpd \
	openvpn \
	pcap \
	pdns \
	pgbouncer \
	pgpool \
	ping \
	podman \
	postfix \
	postgresql \
	pressure \
	processes \
	protocols \
	proxysql \
	python \
	quota \
	rapl \
	recursor \
	redfish \
	redis \
	resctrl \
	routeros \
	rtcache \
	schedstat \
	scraper \
	sendmail \
	sensors \
	serial \
	slabinfo \
	smart \
	snmp \
	sockstat \
	softirq \
	softnet \
	squid \
	statsd \
	swap \
	synproxy \
	table \
	tail \
	tape \
	tc \
	tcpconns \
	thermal \
	thermal_throttle \
	timex \
	turbostat \
	ubi \
	uname \
	unbound \
	uptime \
	users \
	uuid \
	vmem \
	wireguard \
	wireless \
	write_amqp \
	write_exporter \
	write_file \
	write_http \
	write_kafka \
	write_log \
	write_mqtt \
	write_postgresql \
	write_redis \
	write_tcp \
	write_udp \
	xfrm \
	xfs \
	zfs \
	zoneinfo \
	zookeeper \
	zram \
	zswap

PKG_CONFIG_DEPENDS:= \
	$(patsubst %,CONFIG_PACKAGE_ncollectd-mod-%,$(subst _,-,$(NCOLLECTD_PLUGINS_SELECTED)))

include $(INCLUDE_DIR)/package.mk
include $(INCLUDE_DIR)/cmake.mk

define Package/ncollectd/Default
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=Statistics collection and monitoring daemon
  URL:=https://ncollectd.org/
endef

define Package/ncollectd
$(call Package/ncollectd/Default)
  DEPENDS:= +libpthread +libatomic
  MENU:=1
endef

define Package/ncollectd/description
 ncollectd is a small daemon which collects system information periodically
 and provides mechanisms to monitor and store the values in a variety of
 ways. The plugins are in the ncollectd-mod-* packages.
endef

# The version is read from the VERSION file of the tarball: git must not be
# used, 'git describe' would return the version of the OpenWrt tree.
# -Werror and LTO are left to the OpenWrt build system. libcap is only used
# to warn about missing capabilities, it is not worth a dependency.
CMAKE_OPTIONS+= \
	-DCMAKE_DISABLE_FIND_PACKAGE_Git:BOOL=ON \
	-DCMAKE_DISABLE_FIND_PACKAGE_LibCap:BOOL=ON \
	-DENABLE_WERROR:BOOL=OFF \
	-DENABLE_LTO:BOOL=OFF \
	-DENABLE_ALL_PLUGINS:STRING=OFF \
	-DCMAKE_INSTALL_SYSCONFDIR:PATH=/etc \
	-DCMAKE_INSTALL_LOCALSTATEDIR:PATH=/var

# Checks that have to run a program cannot be done when cross-compiling,
# give their results (collectd: --with-nan-emulation, --with-fp-layout).
CMAKE_OPTIONS+= \
	-DNAN_STATIC_DEFAULT:BOOL=ON \
	-DHAVE_STRERROR_R_CHAR_P:BOOL=$(if $(CONFIG_USE_GLIBC),ON,OFF)

ifneq ($(CONFIG_BIG_ENDIAN),)
  CMAKE_OPTIONS+= \
	-DFP_LAYOUT_NEED_NOTHING:BOOL=OFF \
	-DFP_LAYOUT_NEED_ENDIANFLIP:BOOL=ON
else
  CMAKE_OPTIONS+= \
	-DFP_LAYOUT_NEED_NOTHING:BOOL=ON
endif

# libudev is optional in the disk plugin: only look for it when a plugin
# that depends on it is selected, to keep the dependencies exact.
ifeq ($(CONFIG_PACKAGE_ncollectd-mod-smart)$(CONFIG_PACKAGE_ncollectd-mod-mmc),)
  CMAKE_OPTIONS+= -DCMAKE_DISABLE_FIND_PACKAGE_LibUdev:BOOL=ON
endif

ncollectd_upper=$(shell echo $(1) | tr 'a-z' 'A-Z')

CMAKE_PLUGIN= \
	$(foreach m, $(1), \
		-DPLUGIN_$(call ncollectd_upper,$(m)):BOOL=$(if $(CONFIG_PACKAGE_ncollectd-mod-$(subst _,-,$(m))),ON,OFF) \
	)

CMAKE_OPTIONS+= \
	$(call CMAKE_PLUGIN,$(NCOLLECTD_PLUGINS_SELECTED)) \
	$(foreach m,$(NCOLLECTD_PLUGINS_DISABLED),-DPLUGIN_$(call ncollectd_upper,$(m)):BOOL=OFF)

define Package/ncollectd/conffiles
/etc/ncollectd.conf
/etc/config/ncollectd
endef

# ncollectdmon is not installed: procd supervises the daemon.
define Package/ncollectd/install
	$(INSTALL_DIR) $(1)/usr/sbin
	$(INSTALL_BIN) $(PKG_INSTALL_DIR)/usr/sbin/ncollectd $(1)/usr/sbin/

	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_INSTALL_DIR)/usr/bin/ncollectdctl $(1)/usr/bin/

	$(INSTALL_DIR) $(1)/usr/lib/ncollectd

	$(INSTALL_DIR) $(1)/etc/init.d
	$(INSTALL_BIN) ./files/ncollectd.init $(1)/etc/init.d/ncollectd

	$(INSTALL_DIR) $(1)/etc/config
	$(INSTALL_CONF) ./files/ncollectd.uci $(1)/etc/config/ncollectd
endef

# 1: plugin name
# 2: plugin title/description
# 3: files
# 4: extra dependency
define BuildPlugin

  define Package/ncollectd-mod-$(1)
  $$(call Package/ncollectd/Default)
    TITLE:=$(2) plugin
    DEPENDS:= ncollectd $(4)
  endef

  define Package/ncollectd-mod-$(1)/install
	$(INSTALL_DIR) $$(1)/usr/lib/ncollectd
	for m in $(3); do \
		$(CP) \
			$(PKG_INSTALL_DIR)/usr/lib/ncollectd/$$$$$$$${m}.so \
			$$(1)/usr/lib/ncollectd/ ; \
	done
  endef

  $$(eval $$(call BuildPackage,ncollectd-mod-$(1)))

endef

$(eval $(call BuildPackage,ncollectd))

#$(eval $(call BuildPlugin,NAME,DESCRIPTION,FILES,DEPENDENCIES))
$(eval $(call BuildPlugin,apache,apache,apache,+PACKAGE_ncollectd-mod-apache:libcurl))
$(eval $(call BuildPlugin,apcups,apcups,apcups,))
$(eval $(call BuildPlugin,arp,arp,arp,))
$(eval $(call BuildPlugin,arpcache,arpcache,arpcache,))
$(eval $(call BuildPlugin,ats,ats,ats,+PACKAGE_ncollectd-mod-ats:libcurl))
$(eval $(call BuildPlugin,avccache,avccache,avccache,))
$(eval $(call BuildPlugin,battery,battery,battery,))
$(eval $(call BuildPlugin,bcache,bcache,bcache,))
$(eval $(call BuildPlugin,beanstalkd,beanstalkd,beanstalkd,))
$(eval $(call BuildPlugin,bind,bind,bind,+PACKAGE_ncollectd-mod-bind:libcurl +PACKAGE_ncollectd-mod-bind:libxml2))
$(eval $(call BuildPlugin,bonding,bonding,bonding,))
$(eval $(call BuildPlugin,buddyinfo,buddyinfo,buddyinfo,))
$(eval $(call BuildPlugin,ceph,ceph,ceph,))
$(eval $(call BuildPlugin,cert,cert,cert,+PACKAGE_ncollectd-mod-cert:libopenssl))
$(eval $(call BuildPlugin,cgroups,cgroups,cgroups,))
$(eval $(call BuildPlugin,chrony,chrony,chrony,))
$(eval $(call BuildPlugin,cifs,cifs,cifs,))
$(eval $(call BuildPlugin,conntrack,conntrack,conntrack,))
$(eval $(call BuildPlugin,contextswitch,contextswitch,contextswitch,))
$(eval $(call BuildPlugin,coretemp,coretemp,coretemp,))
$(eval $(call BuildPlugin,cpu,cpu,cpu,))
$(eval $(call BuildPlugin,cpufreq,cpufreq,cpufreq,))
$(eval $(call BuildPlugin,cpusleep,cpusleep,cpusleep,))
$(eval $(call BuildPlugin,df,df,df,))
$(eval $(call BuildPlugin,disk,disk,disk,+PACKAGE_ncollectd-mod-smart:libudev +PACKAGE_ncollectd-mod-mmc:libudev))
$(eval $(call BuildPlugin,dmi,dmi,dmi,))
$(eval $(call BuildPlugin,dns,dns,dns,+PACKAGE_ncollectd-mod-dns:libcares))
$(eval $(call BuildPlugin,dnsmasq,dnsmasq,dnsmasq,))
$(eval $(call BuildPlugin,docker,docker,docker,+PACKAGE_ncollectd-mod-docker:libcurl))
$(eval $(call BuildPlugin,drbd,drbd,drbd,))
$(eval $(call BuildPlugin,ds389,ds389,ds389,+PACKAGE_ncollectd-mod-ds389:libopenldap))
$(eval $(call BuildPlugin,edac,edac,edac,))
$(eval $(call BuildPlugin,entropy,entropy,entropy,))
$(eval $(call BuildPlugin,ethstat,ethstat,ethstat,))
$(eval $(call BuildPlugin,exec,exec,exec,))
$(eval $(call BuildPlugin,fcgi,fcgi,fcgi,))
$(eval $(call BuildPlugin,fchost,fchost,fchost,))
$(eval $(call BuildPlugin,fhcount,fhcount,fhcount,))
$(eval $(call BuildPlugin,filecount,filecount,filecount,))
$(eval $(call BuildPlugin,freeradius,freeradius,freeradius,))
$(eval $(call BuildPlugin,fscache,fscache,fscache,))
$(eval $(call BuildPlugin,gps,gps,gps,+PACKAGE_ncollectd-mod-gps:libgps))
$(eval $(call BuildPlugin,haproxy,haproxy,haproxy,+PACKAGE_ncollectd-mod-haproxy:libcurl))
$(eval $(call BuildPlugin,http,http,http,+PACKAGE_ncollectd-mod-http:libcurl))
$(eval $(call BuildPlugin,hugepages,hugepages,hugepages,))
$(eval $(call BuildPlugin,infiniband,infiniband,infiniband,))
$(eval $(call BuildPlugin,info,info,info,))
$(eval $(call BuildPlugin,interface,interface,interface,+PACKAGE_ncollectd-mod-interface:libmnl))
$(eval $(call BuildPlugin,ipc,ipc,ipc,))
$(eval $(call BuildPlugin,iptables,iptables,iptables,+PACKAGE_ncollectd-mod-iptables:iptables +PACKAGE_ncollectd-mod-iptables:libip4tc +PACKAGE_ncollectd-mod-iptables:libip6tc))
$(eval $(call BuildPlugin,ipvs,ipvs,ipvs,))
$(eval $(call BuildPlugin,irq,irq,irq,))
$(eval $(call BuildPlugin,iscsi,iscsi,iscsi,))
$(eval $(call BuildPlugin,javascript,javascript,javascript,))
$(eval $(call BuildPlugin,jolokia,jolokia,jolokia,+PACKAGE_ncollectd-mod-jolokia:libcurl))
$(eval $(call BuildPlugin,kafka,kafka,kafka,+PACKAGE_ncollectd-mod-kafka:librdkafka))
$(eval $(call BuildPlugin,kea,kea,kea,))
$(eval $(call BuildPlugin,keepalived,keepalived,keepalived,))
$(eval $(call BuildPlugin,ksm,ksm,ksm,))
$(eval $(call BuildPlugin,ldap,ldap,ldap,+PACKAGE_ncollectd-mod-ldap:libopenldap))
$(eval $(call BuildPlugin,load,load,load,))
$(eval $(call BuildPlugin,locks,locks,locks,))
$(eval $(call BuildPlugin,log-file,log file,log_file,))
$(eval $(call BuildPlugin,log-gelf,log gelf,log_gelf,))
$(eval $(call BuildPlugin,log-syslog,log syslog,log_syslog,))
$(eval $(call BuildPlugin,lua,lua,lua,+PACKAGE_ncollectd-mod-lua:liblua5.4))
$(eval $(call BuildPlugin,lvm,lvm,lvm,))
$(eval $(call BuildPlugin,match-csv,match csv,match_csv,))
$(eval $(call BuildPlugin,match-jsonpath,match jsonpath,match_jsonpath,))
$(eval $(call BuildPlugin,match-regex,match regex,match_regex,))
$(eval $(call BuildPlugin,match-table,match table,match_table,))
$(eval $(call BuildPlugin,match-xpath,match xpath,match_xpath,+PACKAGE_ncollectd-mod-match-xpath:libxml2))
$(eval $(call BuildPlugin,md,md,md,))
$(eval $(call BuildPlugin,memcached,memcached,memcached,))
$(eval $(call BuildPlugin,meminfo,meminfo,meminfo,))
$(eval $(call BuildPlugin,memory,memory,memory,))
$(eval $(call BuildPlugin,mmc,mmc,mmc,+PACKAGE_ncollectd-mod-mmc:libudev))
$(eval $(call BuildPlugin,modbus,modbus,modbus,+PACKAGE_ncollectd-mod-modbus:libmodbus))
$(eval $(call BuildPlugin,mosquitto,mosquitto,mosquitto,+PACKAGE_ncollectd-mod-mosquitto:libmosquitto))
$(eval $(call BuildPlugin,mssql,mssql,mssql,+PACKAGE_ncollectd-mod-mssql:freetds))
$(eval $(call BuildPlugin,multipathd,multipathd,multipathd,))
$(eval $(call BuildPlugin,mysql,mysql,mysql,+PACKAGE_ncollectd-mod-mysql:libmariadb))
$(eval $(call BuildPlugin,nagios-check,nagios check,nagios_check,))
$(eval $(call BuildPlugin,nfacct,nfacct,nfacct,+PACKAGE_ncollectd-mod-nfacct:libmnl))
$(eval $(call BuildPlugin,nfconntrack,nfconntrack,nfconntrack,))
$(eval $(call BuildPlugin,nfs,nfs,nfs,))
$(eval $(call BuildPlugin,nfsd,nfsd,nfsd,))
$(eval $(call BuildPlugin,nftables,nftables,nftables,+PACKAGE_ncollectd-mod-nftables:libnftnl +PACKAGE_ncollectd-mod-nftables:libmnl))
$(eval $(call BuildPlugin,nginx,nginx,nginx,+PACKAGE_ncollectd-mod-nginx:libcurl))
$(eval $(call BuildPlugin,nginx-vts,nginx vts,nginx_vts,+PACKAGE_ncollectd-mod-nginx-vts:libcurl))
$(eval $(call BuildPlugin,notify-email,notify email,notify_email,+PACKAGE_ncollectd-mod-notify-email:libesmtp))
$(eval $(call BuildPlugin,notify-exec,notify exec,notify_exec,))
$(eval $(call BuildPlugin,notify-nagios,notify nagios,notify_nagios,))
$(eval $(call BuildPlugin,notify-snmp,notify snmp,notify_snmp,+PACKAGE_ncollectd-mod-notify-snmp:libnetsnmp))
$(eval $(call BuildPlugin,nsd,nsd,nsd,+PACKAGE_ncollectd-mod-nsd:libopenssl))
$(eval $(call BuildPlugin,ntpd,ntpd,ntpd,))
$(eval $(call BuildPlugin,numa,numa,numa,))
$(eval $(call BuildPlugin,nut,nut,nut,+PACKAGE_ncollectd-mod-nut:nut-common))
$(eval $(call BuildPlugin,odbc,odbc,odbc,+PACKAGE_ncollectd-mod-odbc:unixodbc))
$(eval $(call BuildPlugin,olsrd,olsrd,olsrd,))
$(eval $(call BuildPlugin,openldap,openldap,openldap,+PACKAGE_ncollectd-mod-openldap:libopenldap))
$(eval $(call BuildPlugin,openntpd,openntpd,openntpd,))
$(eval $(call BuildPlugin,openvpn,openvpn,openvpn,))
$(eval $(call BuildPlugin,pcap,pcap,pcap,+PACKAGE_ncollectd-mod-pcap:libpcap))
$(eval $(call BuildPlugin,pdns,pdns,pdns,))
$(eval $(call BuildPlugin,pgbouncer,pgbouncer,pgbouncer,+PACKAGE_ncollectd-mod-pgbouncer:libpq))
$(eval $(call BuildPlugin,pgpool,pgpool,pgpool,+PACKAGE_ncollectd-mod-pgpool:libpq))
$(eval $(call BuildPlugin,ping,ping,ping,))
$(eval $(call BuildPlugin,podman,podman,podman,+PACKAGE_ncollectd-mod-podman:libcurl))
$(eval $(call BuildPlugin,postfix,postfix,postfix,))
$(eval $(call BuildPlugin,postgresql,postgresql,postgresql,+PACKAGE_ncollectd-mod-postgresql:libpq))
$(eval $(call BuildPlugin,pressure,pressure,pressure,))
$(eval $(call BuildPlugin,processes,processes,processes,+PACKAGE_ncollectd-mod-processes:libmnl))
$(eval $(call BuildPlugin,protocols,protocols,protocols,))
$(eval $(call BuildPlugin,proxysql,proxysql,proxysql,+PACKAGE_ncollectd-mod-proxysql:libmariadb))
$(eval $(call BuildPlugin,python,python,python,+PACKAGE_ncollectd-mod-python:python3-light))
$(eval $(call BuildPlugin,quota,quota,quota,))
$(eval $(call BuildPlugin,rapl,rapl,rapl,))
$(eval $(call BuildPlugin,recursor,recursor,recursor,))
$(eval $(call BuildPlugin,redfish,redfish,redfish,+PACKAGE_ncollectd-mod-redfish:libcurl))
$(eval $(call BuildPlugin,redis,redis,redis,+PACKAGE_ncollectd-mod-redis:libhiredis))
$(eval $(call BuildPlugin,resctrl,resctrl,resctrl,))
$(eval $(call BuildPlugin,routeros,routeros,routeros,+PACKAGE_ncollectd-mod-routeros:libopenssl))
$(eval $(call BuildPlugin,rtcache,rtcache,rtcache,))
$(eval $(call BuildPlugin,schedstat,schedstat,schedstat,))
$(eval $(call BuildPlugin,scraper,scraper,scraper,+PACKAGE_ncollectd-mod-scraper:libcurl))
$(eval $(call BuildPlugin,sendmail,sendmail,sendmail,))
$(eval $(call BuildPlugin,sensors,sensors,sensors,+PACKAGE_ncollectd-mod-sensors:lm-sensors))
$(eval $(call BuildPlugin,serial,serial,serial,))
$(eval $(call BuildPlugin,slabinfo,slabinfo,slabinfo,))
$(eval $(call BuildPlugin,smart,smart,smart,+PACKAGE_ncollectd-mod-smart:libatasmart +PACKAGE_ncollectd-mod-smart:libudev))
$(eval $(call BuildPlugin,snmp,snmp,snmp,+PACKAGE_ncollectd-mod-snmp:libnetsnmp))
$(eval $(call BuildPlugin,sockstat,sockstat,sockstat,))
$(eval $(call BuildPlugin,softirq,softirq,softirq,))
$(eval $(call BuildPlugin,softnet,softnet,softnet,))
$(eval $(call BuildPlugin,squid,squid,squid,+PACKAGE_ncollectd-mod-squid:libcurl))
$(eval $(call BuildPlugin,statsd,statsd,statsd,))
$(eval $(call BuildPlugin,swap,swap,swap,))
$(eval $(call BuildPlugin,synproxy,synproxy,synproxy,))
$(eval $(call BuildPlugin,table,table,table,))
$(eval $(call BuildPlugin,tail,tail,tail,))
$(eval $(call BuildPlugin,tape,tape,tape,))
$(eval $(call BuildPlugin,tc,tc,tc,+PACKAGE_ncollectd-mod-tc:libmnl))
$(eval $(call BuildPlugin,tcpconns,tcpconns,tcpconns,))
$(eval $(call BuildPlugin,thermal,thermal,thermal,))
$(eval $(call BuildPlugin,thermal-throttle,thermal throttle,thermal_throttle,))
$(eval $(call BuildPlugin,timex,timex,timex,))
$(eval $(call BuildPlugin,turbostat,turbostat,turbostat,@TARGET_x86))
$(eval $(call BuildPlugin,ubi,ubi,ubi,@NAND_SUPPORT))
$(eval $(call BuildPlugin,uname,uname,uname,))
$(eval $(call BuildPlugin,unbound,unbound,unbound,+PACKAGE_ncollectd-mod-unbound:libopenssl))
$(eval $(call BuildPlugin,uptime,uptime,uptime,))
$(eval $(call BuildPlugin,users,users,users,))
$(eval $(call BuildPlugin,uuid,uuid,uuid,))
$(eval $(call BuildPlugin,vmem,vmem,vmem,))
$(eval $(call BuildPlugin,wireguard,wireguard,wireguard,+PACKAGE_ncollectd-mod-wireguard:libmnl))
$(eval $(call BuildPlugin,wireless,wireless,wireless,+PACKAGE_ncollectd-mod-wireless:libmnl))
$(eval $(call BuildPlugin,write-amqp,write amqp,write_amqp,+PACKAGE_ncollectd-mod-write-amqp:librabbitmq))
$(eval $(call BuildPlugin,write-exporter,write exporter,write_exporter,+PACKAGE_ncollectd-mod-write-exporter:libmicrohttpd))
$(eval $(call BuildPlugin,write-file,write file,write_file,))
$(eval $(call BuildPlugin,write-http,write http,write_http,+PACKAGE_ncollectd-mod-write-http:libcurl))
$(eval $(call BuildPlugin,write-kafka,write kafka,write_kafka,+PACKAGE_ncollectd-mod-write-kafka:librdkafka))
$(eval $(call BuildPlugin,write-log,write log,write_log,))
$(eval $(call BuildPlugin,write-mqtt,write mqtt,write_mqtt,+PACKAGE_ncollectd-mod-write-mqtt:libmosquitto))
$(eval $(call BuildPlugin,write-postgresql,write postgresql,write_postgresql,+PACKAGE_ncollectd-mod-write-postgresql:libpq))
$(eval $(call BuildPlugin,write-redis,write redis,write_redis,+PACKAGE_ncollectd-mod-write-redis:libhiredis))
$(eval $(call BuildPlugin,write-tcp,write tcp,write_tcp,))
$(eval $(call BuildPlugin,write-udp,write udp,write_udp,))
$(eval $(call BuildPlugin,xfrm,xfrm,xfrm,))
$(eval $(call BuildPlugin,xfs,xfs,xfs,))
$(eval $(call BuildPlugin,zfs,zfs,zfs,))
$(eval $(call BuildPlugin,zoneinfo,zoneinfo,zoneinfo,))
$(eval $(call BuildPlugin,zookeeper,zookeeper,zookeeper,))
$(eval $(call BuildPlugin,zram,zram,zram,))
$(eval $(call BuildPlugin,zswap,zswap,zswap,))
