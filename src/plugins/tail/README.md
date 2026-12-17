NCOLLECTD-TAIL(5) - File Formats Manual

# NAME

**ncollectd-tail** - Documentation of ncollectd's tail plugin

# SYNOPSIS

	load-plugin tail
	plugin tail {
	    file filename {
	        whole true|false
	        reopen true|false
	        max-lines lines
	        label key value
	        interval [duration] [delay duration] [offset duration] [jitter duration] [normalize true|false] [align-timestamp true|false]
	        match match {
	            ...
	        }
	        filter {
	            ...
	        }
	    }
	}

# DESCRIPTION

The **tail** plugin reads files and process the lines using a match plugin.

The configuration consists of one or more **file** blocks that define a
**filename** to read and a match plugin to process the lines.
The **file** block has the following options:

**whole** *true|false*

> Read the whole file in each interval.

**reopen** *true|false*

> Reopen the file on each interval.

**max-lines** *lines*

> Maximum number of lines to read from the file in each interval, the
> remaining lines are read in the next intervals.
> It is ignored if **whole** is *true*.
> Defaults to 0, which means no limit.

**label** *key* *value*

> Append the label *key*=*value* to the submitting metrics.

**interval** [*duration*] [**delay** *duration*] [**offset** *duration*] [**jitter** *duration*] [**normalize** *true|false*] [**align-timestamp** *true|false*]

> Configures the interval in which to read lines from this file.
> Defaults to the plugin's default interval.
> What is not set is inherited, see the description of **interval** in
> ncollectd.conf(5).

**match** *match*

> Configure the *match* plugin to process the lines of the file.

**filter**

> Configure a filter to modify or drop the metrics.
> See **FILTER CONFIGURATION** in
> ncollectd.conf(5).

# SEE ALSO

ncollectd(1),
ncollectd.conf(5)

