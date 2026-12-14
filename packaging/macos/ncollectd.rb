# Homebrew formula of ncollectd, meant to live in a tap:
#
#   brew tap ncollectd/tap
#   brew install ncollectd
#   sudo brew services start ncollectd
#
# Update url and sha256 for every release ("brew bump-formula-pr" does it).
class Ncollectd < Formula
  desc "Statistics collection and monitoring daemon"
  homepage "https://ncollectd.org/"
  url "https://ncollectd.org/files/ncollectd-0.0.0.tar.xz"
  sha256 "0000000000000000000000000000000000000000000000000000000000000000"
  license "GPL-2.0-only"
  head "https://github.com/ncollectd/ncollectd.git", branch: "master"

  # The tools shipped with Xcode are older than what the build requires
  # (bison >= 3.0.4, gperf >= 3.1).
  depends_on "bison" => :build
  depends_on "cmake" => :build
  depends_on "flex" => :build
  depends_on "gperf" => :build
  depends_on "pkgconf" => :build

  depends_on "c-ares"                # dns
  depends_on "hiredis"               # redis, write_redis
  depends_on "libmicrohttpd"         # write_exporter
  depends_on "libpq"                 # pgbouncer, pgpool, postgresql, write_postgresql
  depends_on "librdkafka"            # kafka, write_kafka
  depends_on "lua"                   # lua
  depends_on :macos
  depends_on "mariadb-connector-c"   # mysql, proxysql
  depends_on "net-snmp"              # snmp, notify_snmp
  depends_on "openssl@3"             # cert, nsd, routeros, unbound

  # apache, ats, bind, haproxy, http, jolokia, nginx, nginx_vts, redfish,
  # scraper, squid and write_http
  uses_from_macos "curl"
  # bind and match_xpath
  uses_from_macos "libxml2"

  def install
    # Plugins whose library is not a dependency of the formula. They are
    # disabled explicitly: the build must not pick up whatever happens to be
    # installed on the machine. The plugins for other operating systems
    # disable themselves.
    disabled = %w[
      certmonger cups db2 dcpmm docker ds389 epics gps gpu_intel gpu_nvidia
      intel_rdt ipmi iptables java journal ldap log_systemd logind modbus
      mongodb mosquitto mq mssql notify_email nut odbc openldap oracle pcap
      perl podman python sigrok slurm smart varnish virt write_amqp
      write_amqp1 write_mongodb write_mqtt xencpu
    ]

    args = %W[
      -DCMAKE_INSTALL_SYSCONFDIR=#{etc}
      -DCMAKE_INSTALL_LOCALSTATEDIR=#{var}
      -DENABLE_WERROR=OFF
      -DENABLE_ALL_PLUGINS=AUTO
      -DBISON_EXECUTABLE=#{Formula["bison"].opt_bin}/bison
      -DFLEX_EXECUTABLE=#{Formula["flex"].opt_bin}/flex
    ]
    args += disabled.map { |plugin| "-DPLUGIN_#{plugin.upcase}=OFF" }

    system "cmake", "-S", ".", "-B", "build", *args, *std_cmake_args
    system "cmake", "--build", "build"
    # An existing #{etc}/ncollectd.conf is kept by the install rule.
    system "cmake", "--install", "build"
  end

  def post_install
    (var/"lib/ncollectd").mkpath
    (var/"run").mkpath
    (var/"log").mkpath
  end

  # launchd supervises the process: it runs in the foreground and is
  # restarted if it dies, ncollectdmon is not needed.
  service do
    run [opt_sbin/"ncollectd", "-f", "-C", etc/"ncollectd.conf"]
    keep_alive true
    require_root true
    working_dir var/"lib/ncollectd"
    log_path var/"log/ncollectd.log"
    error_log_path var/"log/ncollectd.log"
  end

  def caveats
    <<~EOS
      The configuration file is #{etc}/ncollectd.conf.
      Several plugins need privileges, run the service as root:
        sudo brew services start ncollectd
    EOS
  end

  test do
    assert_match "Plugin directory    #{HOMEBREW_PREFIX}/lib/ncollectd",
                 shell_output("#{sbin}/ncollectd -h")
    system sbin/"ncollectd", "-t", "-C", etc/"ncollectd.conf"
  end
end
