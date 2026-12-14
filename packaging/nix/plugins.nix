{
  lib,
  stdenv,
  btrfs-progs,
  c-ares,
  cups,
  curl,
  freetds,
  glib,
  gpsd,
  hiredis,
  iptables,
  jdk_headless,
  libatasmart,
  libesmtp,
  libmicrohttpd,
  libmnl,
  libmodbus,
  libnftnl,
  libpcap,
  libpq,
  libsigrok,
  libvirt,
  libxml2,
  lm_sensors,
  lua5_4,
  mariadb-connector-c,
  mongoc,
  mosquitto,
  net-snmp,
  nut,
  openipmi,
  openldap,
  openssl,
  perl,
  python3,
  rabbitmq-c,
  rdkafka,
  systemd,
  unixodbc,

  # Defaults to `null` for all supported plugins, otherwise a list of plugin
  # names for a custom build
  enabledPlugins ? null,
}:

let
  inherit (stdenv.hostPlatform) isLinux;

  # Only the plugins that need a library are listed here, the other ones
  # have no build inputs.
  plugins = {
    apache.buildInputs = [ curl ];
    ats.buildInputs = [ curl ];
    bind.buildInputs = [
      curl
      libxml2
    ];
    btrfs.buildInputs = lib.optionals isLinux [ btrfs-progs ];
    cert.buildInputs = [ openssl ];
    certmonger.buildInputs = lib.optionals isLinux [ systemd ];
    cups.buildInputs = [ cups ];
    disk.buildInputs = lib.optionals isLinux [ systemd ];
    dns.buildInputs = [ c-ares ];
    docker.buildInputs = [ curl ];
    ds389.buildInputs = [ openldap ];
    gps.buildInputs = [ gpsd ];
    haproxy.buildInputs = [ curl ];
    http.buildInputs = [ curl ];
    interface.buildInputs = lib.optionals isLinux [ libmnl ];
    ipmi.buildInputs = [ openipmi ];
    iptables.buildInputs = lib.optionals isLinux [ iptables ];
    # java.so embeds the JVM: the JDK stays in the closure of the package.
    java.buildInputs = [ jdk_headless ];
    jolokia.buildInputs = [ curl ];
    journal.buildInputs = lib.optionals isLinux [ systemd ];
    kafka.buildInputs = [ rdkafka ];
    ldap.buildInputs = [ openldap ];
    log_systemd.buildInputs = lib.optionals isLinux [ systemd ];
    logind.buildInputs = lib.optionals isLinux [ systemd ];
    lua.buildInputs = [ lua5_4 ];
    match_xpath.buildInputs = [ libxml2 ];
    mmc.buildInputs = lib.optionals isLinux [ systemd ];
    modbus.buildInputs = [ libmodbus ];
    mongodb.buildInputs = [ mongoc ];
    mosquitto.buildInputs = [ mosquitto ];
    mssql.buildInputs = [ freetds ];
    mysql.buildInputs = [ mariadb-connector-c ];
    nfacct.buildInputs = lib.optionals isLinux [ libmnl ];
    nftables.buildInputs = lib.optionals isLinux [
      libmnl
      libnftnl
    ];
    nginx.buildInputs = [ curl ];
    nginx_vts.buildInputs = [ curl ];
    notify_email.buildInputs = [ libesmtp ];
    notify_snmp.buildInputs = [ net-snmp ];
    nsd.buildInputs = [ openssl ];
    nut.buildInputs = [ nut ];
    odbc.buildInputs = [ unixodbc ];
    openldap.buildInputs = [ openldap ];
    pcap.buildInputs = [ libpcap ];
    perl.buildInputs = [ perl ];
    pgbouncer.buildInputs = [ libpq ];
    pgpool.buildInputs = [ libpq ];
    podman.buildInputs = [ curl ];
    postfix.buildInputs = lib.optionals isLinux [ systemd ];
    postgresql.buildInputs = [ libpq ];
    processes.buildInputs = lib.optionals isLinux [ libmnl ];
    proxysql.buildInputs = [ mariadb-connector-c ];
    python.buildInputs = [ python3 ];
    redfish.buildInputs = [ curl ];
    redis.buildInputs = [ hiredis ];
    routeros.buildInputs = [ openssl ];
    scraper.buildInputs = [ curl ];
    sensors.buildInputs = lib.optionals isLinux [ lm_sensors ];
    sigrok.buildInputs = [
      glib
      libsigrok
    ];
    smart.buildInputs = lib.optionals isLinux [
      libatasmart
      systemd
    ];
    snmp.buildInputs = [ net-snmp ];
    squid.buildInputs = [ curl ];
    sssd.buildInputs = lib.optionals isLinux [ systemd ];
    systemd.buildInputs = lib.optionals isLinux [ systemd ];
    tc.buildInputs = lib.optionals isLinux [ libmnl ];
    unbound.buildInputs = [ openssl ];
    virt.buildInputs = [
      libvirt
      libxml2
    ];
    wireguard.buildInputs = lib.optionals isLinux [ libmnl ];
    wireless.buildInputs = lib.optionals isLinux [ libmnl ];
    write_amqp.buildInputs = [ rabbitmq-c ];
    write_exporter.buildInputs = [ libmicrohttpd ];
    write_http.buildInputs = [ curl ];
    write_kafka.buildInputs = [ rdkafka ];
    write_mongodb.buildInputs = [ mongoc ];
    write_mqtt.buildInputs = [ mosquitto ];
    write_postgresql.buildInputs = [ libpq ];
    write_redis.buildInputs = [ hiredis ];
  };

  # Proprietary or unpackaged libraries and other operating
  # systems. They are always disabled. varnish: the versions in nixpkgs are
  # either end of life or the renamed vinyl-cache, not tested yet.
  unsupported = [
    "db2"
    "dcpmm"
    "epics"
    "gpu_intel"
    "gpu_nvidia"
    "hba"
    "intel_rdt"
    "ipstats"
    "lpar"
    "mq"
    "netstat_udp"
    "oracle"
    "slurm"
    "varnish"
    "wlm"
    "wpar"
    "write_amqp1"
    "xencpu"
    "zone"
  ];

  has = plugin: enabledPlugins == null || lib.elem plugin enabledPlugins;

  requested = if enabledPlugins == null then [ ] else enabledPlugins;
  rejected = lib.intersectLists requested unsupported;

  pluginBuildInputs = plugin: plugins.${plugin}.buildInputs or [ ];
  pluginFlag = value: plugin: lib.cmakeBool "PLUGIN_${lib.toUpper plugin}" value;

  buildInputs = lib.unique (
    lib.concatMap pluginBuildInputs (
      if enabledPlugins == null then builtins.attrNames plugins else enabledPlugins
    )
  );

  cmakeFlags =
    if enabledPlugins == null then
      [ (lib.cmakeFeature "ENABLE_ALL_PLUGINS" "AUTO") ] ++ map (pluginFlag false) unsupported
    else
      [ (lib.cmakeFeature "ENABLE_ALL_PLUGINS" "OFF") ] ++ map (pluginFlag true) enabledPlugins;
in
assert lib.assertMsg (rejected == [ ])
  "ncollectd: the following plugins are not supported by this package: ${toString rejected}";
{
  inherit buildInputs cmakeFlags;

  # Interpreters that are also needed at build time to find out how to
  # embed them.
  # The java plugin also compiles its jars with javac.
  nativeBuildInputs = lib.optionals (has "perl") [ perl ] ++ lib.optionals (has "java") [ jdk_headless ];

  inherit has;
}
