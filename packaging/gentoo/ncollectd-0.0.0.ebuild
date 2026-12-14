# Distributed under the terms of the GNU General Public License v2

EAPI=8

LUA_COMPAT=( lua5-{3..4} )
PYTHON_COMPAT=( python3_{11..14} )

inherit cmake lua-single python-single-r1 systemd

DESCRIPTION="Statistics collection and monitoring daemon"
HOMEPAGE="https://ncollectd.org/"
SRC_URI="https://ncollectd.org/files/${P}.tar.xz"

LICENSE="GPL-2"
SLOT="0"
KEYWORDS="~amd64 ~arm64"

# One USE flag per external library, each one enables all the plugins that
# need it. The plugins without external dependencies are always built.
IUSE="amqp btrfs cups curl dns gps ipmi iptables kafka ldap lm-sensors lua
	modbus mongodb mqtt mssql mysql nftables nut odbc pcap perl postgres
	exporter python redis sigrok smart smtp snmp systemd udev varnish virt xml"

REQUIRED_USE="
	lua? ( ${LUA_REQUIRED_USE} )
	python? ( ${PYTHON_REQUIRED_USE} )
	smart? ( udev )
	virt? ( xml )
"

RDEPEND="
	dev-libs/openssl:=
	net-libs/libmnl:=
	sys-libs/libcap
	amqp? ( net-libs/rabbitmq-c:= )
	cups? ( net-print/cups )
	curl? ( net-misc/curl )
	dns? ( net-dns/c-ares:= )
	gps? ( sci-geosciences/gpsd:= )
	ipmi? ( sys-libs/openipmi )
	iptables? ( net-firewall/iptables:= )
	kafka? ( dev-libs/librdkafka:= )
	ldap? ( net-nds/openldap:= )
	lm-sensors? ( sys-apps/lm-sensors:= )
	lua? ( ${LUA_DEPS} )
	modbus? ( dev-libs/libmodbus:= )
	mongodb? ( dev-libs/mongo-c-driver:= )
	mqtt? ( app-misc/mosquitto )
	mssql? ( dev-db/freetds )
	mysql? ( dev-db/mariadb-connector-c:= )
	nftables? ( net-libs/libnftnl:= )
	nut? ( sys-power/nut )
	odbc? ( dev-db/unixODBC )
	pcap? ( net-libs/libpcap )
	perl? ( dev-lang/perl:= )
	postgres? ( dev-db/postgresql:= )
	exporter? ( net-libs/libmicrohttpd:= )
	python? ( ${PYTHON_DEPS} )
	redis? ( dev-libs/hiredis:= )
	sigrok? (
		dev-libs/glib:2
		sci-libs/libsigrok:=
	)
	smart? ( dev-libs/libatasmart )
	smtp? ( net-libs/libesmtp )
	snmp? ( net-analyzer/net-snmp:= )
	systemd? ( sys-apps/systemd:= )
	udev? ( virtual/libudev:= )
	varnish? ( www-servers/varnish:= )
	virt? ( app-emulation/libvirt:= )
	xml? ( dev-libs/libxml2:= )
"
DEPEND="
	${RDEPEND}
	sys-kernel/linux-headers
	btrfs? ( sys-fs/btrfs-progs )
"
BDEPEND="
	>=sys-devel/bison-3.0.4
	>=sys-devel/flex-2.5.35
	>=dev-util/gperf-3.1
	virtual/pkgconfig
"

pkg_setup() {
	use lua && lua-single_pkg_setup
	use python && python-single-r1_pkg_setup
}

# ncollectd_plugins <use flag> <plugin>...
ncollectd_plugins() {
	local flag=${1} plugin
	shift
	for plugin; do
		mycmakeargs+=( -DPLUGIN_${plugin^^}=$(usex "${flag}") )
	done
}

# ncollectd_plugins_off <plugin>...
ncollectd_plugins_off() {
	local plugin
	for plugin; do
		mycmakeargs+=( -DPLUGIN_${plugin^^}=OFF )
	done
}

src_configure() {
	local mycmakeargs=(
		-DENABLE_ALL_PLUGINS=AUTO
		# LTO and -Werror are the choice of the user, not of the build system.
		-DENABLE_LTO=OFF
		-DENABLE_WERROR=OFF
	)

	# Other operating systems, proprietary or unpackaged libraries.
	ncollectd_plugins_off db2 dcpmm epics gpu_intel gpu_nvidia hba intel_rdt \
		ipstats java lpar mq netstat_udp oracle pf slurm wlm wpar \
		write_amqp1 xencpu zone

	ncollectd_plugins amqp write_amqp
	ncollectd_plugins btrfs btrfs
	ncollectd_plugins cups cups
	ncollectd_plugins curl apache ats docker haproxy http jolokia nginx \
		nginx_vts podman redfish scraper squid write_http
	ncollectd_plugins dns dns
	ncollectd_plugins gps gps
	ncollectd_plugins ipmi ipmi
	ncollectd_plugins iptables iptables
	ncollectd_plugins kafka kafka write_kafka
	ncollectd_plugins ldap ds389 ldap openldap
	ncollectd_plugins lm-sensors sensors
	ncollectd_plugins lua lua
	ncollectd_plugins modbus modbus
	ncollectd_plugins mongodb mongodb write_mongodb
	ncollectd_plugins mqtt mosquitto write_mqtt
	ncollectd_plugins mssql mssql
	ncollectd_plugins mysql mysql proxysql
	ncollectd_plugins nftables nftables
	ncollectd_plugins nut nut
	ncollectd_plugins odbc odbc
	ncollectd_plugins pcap pcap
	ncollectd_plugins perl perl
	ncollectd_plugins postgres pgbouncer pgpool postgresql write_postgresql
	ncollectd_plugins exporter write_exporter
	ncollectd_plugins python python
	ncollectd_plugins redis redis write_redis
	ncollectd_plugins sigrok sigrok
	ncollectd_plugins smart smart
	ncollectd_plugins smtp notify_email
	ncollectd_plugins snmp notify_snmp snmp
	ncollectd_plugins systemd certmonger journal log_systemd logind sssd systemd
	ncollectd_plugins udev mmc
	ncollectd_plugins varnish varnish
	ncollectd_plugins virt virt
	ncollectd_plugins xml match_xpath

	# bind needs libcurl and libxml2
	if use curl && use xml; then
		mycmakeargs+=( -DPLUGIN_BIND=ON )
	else
		mycmakeargs+=( -DPLUGIN_BIND=OFF )
	fi

	use python && mycmakeargs+=( -DPYTHON_CONFIG="${EPYTHON}-config" )

	cmake_src_configure
}

src_install() {
	cmake_src_install

	# /var/run is a symlink to /run and is not kept between reboots.
	rm -r "${ED}/var/run" || die
	keepdir /var/lib/ncollectd

	newinitd "${FILESDIR}/ncollectd.initd" ncollectd
	newconfd "${FILESDIR}/ncollectd.confd" ncollectd
	systemd_dounit "${FILESDIR}/ncollectd.service"
}
