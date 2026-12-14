#!@RCD_SCRIPTS_SHELL@
#
# $NetBSD$
#
# PROVIDE: ncollectd
# REQUIRE: DAEMON
# KEYWORD: shutdown
#
# Add the following lines to /etc/rc.conf to enable this service:
#
# ncollectd=YES
# ncollectd_flags=""	# additional flags, see ncollectd(1)

$_rc_subr_loaded . /etc/rc.subr

name="ncollectd"
rcvar=$name
command="@PREFIX@/sbin/${name}"
pidfile="@VARBASE@/run/${name}.pid"
required_files="@PKG_SYSCONFDIR@/${name}.conf"
command_args="-C ${required_files} -P ${pidfile}"

load_rc_config $name
run_rc_command "$1"
