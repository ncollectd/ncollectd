NCOLLECTD-OPENNTPD(5) - File Formats Manual

# NAME

**ncollectd-openntpd** - Documentation of ncollectd's openntpd plugin

# SYNOPSIS

	load-plugin openntpd
	plugin openntpd {
	    instance instance {
	        socket-path path
	        timeout seconds
	        label key value
	        interval [duration] [delay duration] [offset duration] [jitter duration] [normalize true|false] [align-timestamp true|false]
	        filter {
	            ...
	        }
	    }
	}

# DESCRIPTION

The **openntpd** plugin collects per-peer ntp data such as time offset and time
dispersion.

For talking to **openntpd**, it mimics what the **ntpdctl** control program does.
The control protocol is version dependent, OpenNTPD 6.2 or later is required.

The configuration of the **openntpd** plugin consists of one or more
**instance** blocks.
Each block requires one string argument as the instance name.

The following options are accepted within each **instance** block:

**socket-path** *path*

> Path to the ntpd.sock file. The default value is /var/run/ntpd.sock.

**timeout** *seconds*

> Sets the timeout waiting for the response of **openntpd**.
> Defaults to half of the **interval**.

**label** *key* *value*

> Append the label *key*=*value* to the submitting metrics.

**interval** [*duration*] [**delay** *duration*] [**offset** *duration*] [**jitter** *duration*] [**normalize** *true|false*] [**align-timestamp** *true|false*]

> Sets the interval in which the values will be collected from
> this instance.
> What is not set is inherited, see the description of **interval** in
> ncollectd.conf(5).

**filter**

> Configure a filter to modify or drop the metrics.
> See **FILTER CONFIGURATION** in
> ncollectd.conf(5).

# SEE ALSO

ncollectd(1),
ncollectd.conf(5)

