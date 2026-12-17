NCOLLECTD-PDNS(5) - File Formats Manual

# NAME

**ncollectd-pdns** - Documentation of ncollectd's pdns plugin

# SYNOPSIS

	load-plugin pdns
	plugin pdns {
	    instance name {
	        socket "path-to-socket"
	        timeout seconds
	        label "key" "value"
	        interval [duration] [delay duration] [offset duration] [jitter duration] [normalize true|false] [align-timestamp true|false]
	        filter {
	            ...
	        }
	    }
	}

# DESCRIPTION

The **pdns** plugin queries statistics from an authoritative PowerDNS
nameserver.

The configuration of the **pdns** plugin consists of one or more
**instance** blocks.
Each block requires one string argument as the instance name.

The **instance** block defines one authoritative server to query,
the following options are accepted within each block:

**socket** *path-to-socket*

> Configures the path to the UNIX domain socket to be used when connecting to the
> daemon.
> By default /run/pdns/pdns.controlsocket will be used.

**timeout** *seconds*

> The **timeout** option sets the timeout for each receive operation
> on the control socket.

**label** *key* *value*

>  Append the label *key*=*value* to the submitting metrics.

**interval** [*duration*] [**delay** *duration*] [**offset** *duration*] [**jitter** *duration*] [**normalize** *true|false*] [**align-timestamp** *true|false*]

> Sets the interval in which the values will be collected.
> What is not set is inherited, see the description of **interval** in
> ncollectd.conf(5).

**filter**

> Configure a filter to modify or drop the metrics.
> See **FILTER CONFIGURATION** in
> ncollectd.conf(5).

# SEE ALSO

ncollectd(1),
ncollectd.conf(5)

