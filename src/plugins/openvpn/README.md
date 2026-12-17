NCOLLECTD-OPENVPN(5) - File Formats Manual

# NAME

**ncollectd-openvpn** - Documentation of ncollectd's openvpn plugin

# SYNOPSIS

	load-plugin openvpn
	plugin openvpn {
	    instance name {
	        status-file /path/to/status
	        collect-users true|false
	        label key value
	        interval [duration] [delay duration] [offset duration] [jitter duration] [normalize true|false] [align-timestamp true|false]
	        filter {
	            ...
	        }
	    }
	}

# DESCRIPTION

The **openvpn** plugin reads a status file maintained by OpenVPN and gathers
traffic statistics about connected clients.

To set up OpenVPN to write to the status file periodically, use the
--status option of OpenVPN.
So, in a nutshell you need:

	  $ openvpn $OTHER_OPTIONS --status "/var/run/openvpn-status" 10

The **instance** block has the following options:

**status-file** */path/to/status*

> Specifies the location of the status file.

**collect-users** *true|false*

> When enabled, the per client metrics (with the *common_name* label) are
> collected.
> Each connected client generates its own set of metrics, disable this option
> on servers with many clients to limit the number of series.
> The default is **true**.

**label** *key* *value*

> Append the label *key*=*value* to the submitting metrics.

**interval** [*duration*] [**delay** *duration*] [**offset** *duration*] [**jitter** *duration*] [**normalize** *true|false*] [**align-timestamp** *true|false*]

> Sets the interval in which the values will be collected
> from this instance.
> What is not set is inherited, see the description of **interval** in
> ncollectd.conf(5).

**filter**

> Configure a filter to modify or drop the metrics.
> See **FILTER CONFIGURATION** in
> ncollectd.conf(5).

# SEE ALSO

ncollectd(1),
ncollectd.conf(5)

