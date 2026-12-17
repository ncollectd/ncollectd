NCOLLECTD-JOURNAL(5) - File Formats Manual

# NAME

**ncollectd-journal** - Documentation of ncollectd's journal plugin

# SYNOPSIS

	load-plugin journal
	plugin journal {
	    instance name {
	        namespace namespace
	        path path
	        unit name
	        interval [duration] [delay duration] [offset duration] [jitter duration] [normalize true|false] [align-timestamp true|false]
	        label key value
	        match match {
	            ...
	        }
	        filter {
	            ...
	        }
	    }
	}

# DESCRIPTION

The **journal** plugin reads logs from the systemd journal and process
the lines using a match plugin.

The configuration consists of one or more **instance** blocks that define a
systemd journal reader and a match plugin to process the log lines.

The journal is read from its end when the plugin starts, the entries written
while ncollectd is not running are not processed.
If the journal can not be read it is reopened and the reading continues after
the last processed entry.
To read the system journal the user running ncollectd must be a member of
the *systemd-journal* group.

The **instance** block has the following options:

**namespace** *namespace*

> Set the journal namespace from which to read journal messages.

**path** *path*

> Set the directory from which to read journal files.

**unit** *name*

> Get messages for the specified systemd unit.

**interval** [*duration*] [**delay** *duration*] [**offset** *duration*] [**jitter** *duration*] [**normalize** *true|false*] [**align-timestamp** *true|false*]

> Configures the interval in which to read log lines.
> Defaults to the plugin's default interval.
> What is not set is inherited, see the description of **interval** in
> ncollectd.conf(5).

**label** *key* *value*

> Append the label *key*=*value* to the submitting metrics.
> Can appear multiple times.

**match** *match*

> Configure the *match* plugin to process the log lines.

**filter**

> Configure a filter to modify or drop the metrics.
> See **FILTER CONFIGURATION** in
> ncollectd.conf(5).

# SEE ALSO

ncollectd(1),
ncollectd.conf(5)

