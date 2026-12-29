NCOLLECTD.CONF(5) - File Formats Manual

# NAME

**ncollectd.conf** - Configuration for the system statistics collection daemon

# SYNOPSIS

	base-dir /path/to/base
	pid-file /path/to/pid
	hostname hostname.domain
	fqdn-lookup true|false
	interval [duration] [delay duration] [offset duration] [jitter duration] [normalize true|false] [align-timestamp true|false]
	read-threads threads
	notification-rules-threads threads
	auto-load-plugin true|false
	collect-internal-stats true|false
	pre-cache-filter pre-cache
	post-cache-filter post-cache
	max-read-interval seconds
	proc-path /path/to/proc
	sys-path /path/to/sys
	label key value
	plugin-dir /path/to/plugins
	include /path/to/config
	include /path/to/config {
	    filter pattern
	}
	cpu-map {
	    bind thread-name|/thread-regex/ cpu
	}
	metric-queue | notification-queue memory {
	    limit-high high
	    limit-low low
	}
	metric-queue | notification-queue journal {
	    path /path/to/journal
	    max-size size
	    max-age seconds
	    segment-size size
	    sync none|periodic|always
	    compress none|lz4
	}
	control-socket {
	    path /path/to/socket
	    group group-name
	    perms perms-octal
	    delete true|false
	    threads number
	}
	notification-rules group-name {
	    interval duration
	    step duration
	    delay duration
	    label name template
	    rule rule-name {
	        expr query
	        interval duration
	        step duration
	        delay duration
	        warning | failure {
	            above value
	            below value
	            hysteresis value
	            for duration
	            disable true|false
	        }
	        severity warning|failure
	        for duration
	        keep-firing-for duration
	        refresh duration
	        on-missing ok|keep|warning|failure
	        missing-after duration
	        missing-expire duration
	        on-error keep|warning|failure
	        disable true|false
	        label name template
	        annotation name template
	        match match {
	            ...
	        }
	    }
	    override rule-name {
	        match match {
	            ...
	        }
	    }
	}
	filter filter-name {
	    if match {
	        ...
	    }
	    unless match {
	        ...
	    }
	    elif match {
	        ...
	    }
	    else {
	        ...
	    }
	    drop
	    stop
	    return
	    call filter-name
	    write [plugin] ...
	    scale factor
	    shift offset
	    metric-rename name
	    label-set label value
	    label-unset label
	    label-rename label-from label-to
	    label-allow [label|/regex/] ...
	    label-ignore [label|/regex/]  ...
	    metric-sub /regex/ replace
	    metric-gsub /regex/ replace
	    label-sub /regex/ replace
	    label-gsub /regex/ replace
	    label-value-sub label /regex/ replace
	    label-value-gsub label /regex/ replace
	    metric-match /regex/ {
	        metric-rename name
	        label-set label value
	        label-unset label
	        label-rename label-from label-to
	    }
	    label-value-match label /regex/ {
	        metric-rename name
	        label-set label value
	        label-unset label
	        label-rename label-from label-to
	    }
	}
	load-plugin plugin-name {
	    interval [duration] [delay duration] [offset duration] [jitter duration] [normalize true|false] [align-timestamp true|false]
	    globals true|false
	}
	plugin plugin-name {
	    ...
	}

# DESCRIPTION

This config file controls how the system statistics collection daemon
**ncollectd** behaves.
The most significant option is **load-plugin**, which controls which
plugins to load.
These plugins ultimately define ncollectd's behavior.
If the **auto-load-plugin** option has been enabled, the explicit
**load-plugin** lines may be omitted for all plugins with a **plugin**
statement or block.

Each line of the config file contains either an option (a key and a list of
zero or more values) or the begin of a block: a key, a list of zero or more
values and an opening brace ({).
A block ends with a closing brace (}) and contains options and
other blocks.
The opening brace may also be placed in the line that follows the key.
Empty lines and everything after a non-quoted hash-symbol (#) are
ignored.

**Keys**

> are unquoted strings that begin with a letter and consist only of
> alphanumeric characters, the underscore character (\_) and the minus
> character (-).
> Keys are handled case insensitive by *ncollectd* itself and all
> plugins included with it.

**Values**

> can either be an *unquoted string*, a *single-quoted string*,
> a *double-quoted string*, a *here document*, an *IP and port*,
> a *number*, a *regular expression* or a *boolean* expression.
> A value must be followed by a white space, the end of the line,
> a brace ({ or }) or a comment.

> **Unquoted strings**

> > begin with a letter and consist of only alphanumeric characters,
> > underscores (\_) and minus characters (-) and do not need to be
> > quoted.
> > Any other string, for example a path, and the strings that would otherwise
> > be read as a boolean must be quoted.
> > Unquoted text that is not a valid value as a whole, like 3com,
> > 10k, foo.bar or /var/log, is a syntax error.

> **Single-quoted strings**

> > are enclosed in single quotes (').
> > You can use the backslash character (&#92;) to include single quotes
> > as part of the string, no other escape sequence is interpreted.

> **Double-quoted strings**

> > are enclosed in double quotes (").
> > The following escape sequences for special characters are allowed:

> > *	&#92;" double-quote

> > *	&#92;&#92; backslash

> > *	&#92;a bell

> > *	&#92;b backspace

> > *	&#92;f form feed

> > *	&#92;v vertical tab

> > *	&#92;n linefeed

> > *	&#92;r carriage return

> > *	&#92;t horizontal tab

> > *	&#92;\[0-7]{1,3} a character in octal notation

> > *	&#92;x\[0-9A-Fa-f]{1,2} a character in hexadecimal notation

> > A backslash followed by any other character is kept as it is.

> **Here documents**

> > are enclosed with three single quotes (''').
> > Is a text block that preserve the line breaks, indents, and other whitespace
> > within the text.
> > No escape sequence is interpreted.

> **Regular expressions**

> > are enclosed with slash (/) and must be in a single line.
> > You can use the backslash character (&#92;) to include a slash
> > as part of the regex.
> > The regular expressions are POSIX extended regular expressions, see
> > regex(7).

> **IP and port**

> > IPv4 or IPv6 address optionally followed by a colon (:) and
> > a port number.
> > To add a port to an IPv6 address the address must be enclosed in brackets,
> > for example \[::1]:8080.
> > The plugins receive these values as strings.

> **Numbers**

> > can be specified in decimal, floating point format
> > (using a dot (.) as decimal separator and an optional exponent),
> > hexadecimal when using the 0x prefix and octal with a leading zero
> > (0).

> **Durations**

> > are decimal numbers, with an optional fraction, followed by a unit
> > without spaces, for example 10s or 1.5h.
> > The units are:
> > y (365 days), w (weeks), d (days), h (hours),
> > m (minutes), s (seconds) or ms (milliseconds).
> > Several units can be combined from the biggest to the smallest,
> > using every unit only once, for example 1h30m.
> > An invalid duration, like 1h30 or 5minutes, is a syntax error.
> > They are only accepted by the options that take a time, where 5m is
> > the same as 300; a quoted duration ("5m") is a string.
> > The plugins for scripting languages receive them as a number of seconds.

> **Sizes**

> > are decimal numbers, with an optional fraction, followed by a unit
> > without spaces, for example 10MiB or 1.5GB.
> > The units are: B, kB, MB, GB, TB
> > (powers of 1000) or KiB, MiB, GiB, TiB
> > (powers of 1024), in upper or lower case.
> > They are only accepted by the options that take a size, where 1KiB is
> > the same as 1024; a quoted size ("1KiB") is a string.
> > The plugins for scripting languages receive them as a number of bytes.

> **Boolean**

> > values are either **true**, **yes** or **on** for true and
> > **false**, **no** or **off** for false.

Lines may be wrapped by using &#92; as the last character before
the newline.
This allows long lines to be split into multiple lines.
Quoted strings may be wrapped as well.
However, those are treated special in that whitespace at the beginning of
the following lines will be ignored, which allows for nicely
indenting the wrapped lines.

The configuration is processed in two steps.
First all the global options and the **filter**, **control-socket**,
**cpu-map**, **metric-queue**, **notification-queue** and
**notification-rules** blocks are
read, so their position relative to the plugins does not matter.
An unknown global option is an error and the daemon will not start.
Then the **load-plugin** and **plugin** statements are processed in
order, i. e. from top to bottom, so the plugins are loaded in the order listed
in this config file.
It is a good idea to load any logging plugins first in order to catch messages
from plugins during configuration.
Also, unless **auto-load-plugin** is enabled, the **load-plugin** option
*must* occur *before* the appropriate **plugin** block.

The configuration can be checked with the **&#45;t** option of
ncollectd(1).

## GLOBAL OPTIONS

The global options take exactly one argument, with the exception of
**label**.
If a global option is set more than once the last value is used.

**base-dir** */path/to/base*

> Sets the base directory.
> This is also the working directory for the daemon.
> The directory is created if it does not exist, unless the **-B**
> command-line option is used.
> The default is set at build time and is shown by ncollectd -h.

**pid-file** */path/to/pid*

> Sets where to write the PID file to.
> This file is overwritten when it exists and deleted when the program is stopped.
> The file is locked while the daemon is running, so a second daemon using
> the same PID file will refuse to start.
> The PID file is only written when the daemon forks to the background.
> Some init-scripts might override this setting using the **-P** command-line
> option.

**hostname** *hostname.domain*

> Sets the hostname that identifies a host.
> If you omit this setting, the hostname will be determined using the
> gethostname(2)
> system call.
> The hostname is added to all metrics as the label **hostname**.

**fqdn-lookup** *true|false*

> If **hostname** is determined automatically this setting controls whether
> or not the daemon should try to figure out the "fully qualified domain name",
> FQDN.
> This is done using a lookup of the name returned by gethostname.
> If the lookup fails the daemon will not start.
> This option is enabled by default.

**interval** [*duration*] [**delay** *duration*] [**offset** *duration*] [**jitter** *duration*] [**normalize** *true|false*] [**align-timestamp** *true|false*]

> Configures the interval in which to query the read plugins.
> Obviously smaller values lead to a higher system load produced by ncollectd,
> while higher values lead to more coarse statistics.
> A *duration* is a number of seconds, that may have decimals, or a number
> with units like `10s`, `1m30s` or `500ms`.
>
> All the parts are optional and can be used in any combination, but at least one
> is required.
> The time of the interval, if it is set, goes first:

> *duration*

> > The time between two reads of a plugin.
> > It must be greater than zero.
> > The default value is **10** seconds.

> **delay** *duration*

> > Delay of the first read of the plugin.
> > It is useful for services that are not ready when the daemon starts: a failed
> > read doubles the interval, see **max-read-interval**.
> > The default value is **0**.

> **offset** *duration*

> > Moves all the reads a fixed time, so that the reads of several plugins do
> > not happen at once.
> > With **normalize** the reads are done at the multiples of the interval plus the
> > offset: with **interval 10 offset 2 normalize true** at the seconds 2, 12, 22,
> > etc. of each minute.
> > Without **normalize** it is added to the time of the first read.
> > If it is not less than the interval the remainder of the division by the
> > interval is used.
> > The default value is **0**.

> **jitter** *duration*

> > Maximum random delay of each read, so that the reads of many hosts do not
> > happen at once.
> > The delay is different in each read and it is not accumulated, so two
> > consecutive reads can be separated by more or less than the interval.
> > If it is not less than the interval, half of the interval is used.
> > The default value is **0**.

> **normalize** *true|false*

> > When set to **true** the reads are aligned to a multiple of the interval, for
> > example with an interval of 10 seconds the plugins are read at the seconds
> > 0, 10, 20, etc. of each minute.
> > The default value is **false**.

> **align-timestamp** *true|false*

> > When set to **true** the time of the metrics is a multiple of the interval.
> > It does not change when the plugins are read, only the time of their metrics:
> > it is the time at which the read was scheduled, without the **jitter**, rounded
> > down to a multiple of the interval.
> > All the metrics of a read have the same time, and it is never in the future.
> > For example, with **interval 10 offset 2 align-timestamp true normalize true**
> > the metrics of the read done at the second 12 have the time of the second 10.

> > The metrics that a plugin dispatches outside of a read, like the ones of the
> > **exec** plugin, use the time at which they are dispatched instead of the
> > scheduled one.
> > The metrics that have their own time are not changed.
> > The default value is **false**.

> The parts that are not set are inherited: the **interval** of an instance takes
> them from the **interval** of its **load-plugin** block, and this one from the global
> **interval**.
> For example:
>
>         interval 10 offset 2 jitter 0.3
>         load-plugin snmp {
>             interval jitter 1s
>         }
>         load-plugin mysql {
>             interval 1m delay 30s
>         }

**read-threads** *threads*

> Number of threads to start for reading plugins.
> The default value is **5**, but you may want to increase this if you have
> more than five plugins that take a long time to read.
> Mostly those are plugins that do network-IO.
> Setting this to a value higher than the number of registered read callbacks
> is not recommended.

**notification-rules-threads** *threads*

> Number of threads to start for evaluating the rules of the
> **notification-rules** blocks.
> The default value is **1**: the rules are evaluated one after another.
> With more threads a rule with a slow query does not delay the other ones, but
> the order of the notifications of different rules is not defined.
> No more threads than rules are started.

**auto-load-plugin** *true|false*

> When set to **false** (the default), each plugin needs to be loaded
> explicitly, using the **load-plugin** statement documented below.
> If a **plugin** statement or block is encountered and the plugin has not
> been loaded an error is logged and the daemon will not start.

> When set to **true**, explicit **load-plugin** statements are not required.
> Each **plugin** statement or block acts as if it was immediately preceded
> by a **load-plugin** statement.
> For the plugins that don't need any configuration, e.g. the *load plugin*,
> a **plugin** statement without a block is enough:

> >     plugin load

> **load-plugin** statements are still required to set the **load-plugin**
> options of a plugin.

**collect-internal-stats** *true|false*

> When set to *true*, various statistics about the **ncollectd** daemon
> will be collected as metrics with the ncollectd\_ prefix: the uptime of
> the daemon, the number of metrics and notifications dispatched, the length of
> the queues and the number of dropped elements, the size of the cache, and for
> each read, write and notification plugin the number of calls, the failures
> and the time and CPU used.
> Defaults to *false*.

**pre-cache-filter** *pre-cache*

**post-cache-filter** *post-cache*

> Configure the name of the **pre-cache-filter** and the
> **post-cache-filter**.
> The argument is the name of a *filter* that should be executed before
> and/or after the values have been added to the cache.
> The default names are **pre-cache** and **post-cache**: if a global filter
> with one of these names is defined it is used without the need to set
> these options.
> Please see **FILTER CONFIGURATION** below on information on filters and
> how these setting change the daemon's behavior.

**max-read-interval** *seconds*

> A read plugin doubles the interval between queries after each failed attempt
> to get data, and restores it after the first successful read.
> This options limits the maximum value of the interval.
> The interval is never less than the interval configured for the plugin.
> The default value is **86400**.

**proc-path** */path/to/proc*

> Only for Linux.
> Set the path to the **proc** filesystem to */path/to/proc*.
> Useful if you run ncollectd inside a container and you want to access
> to the host **proc** filesystem.
> The default value is /proc.

**sys-path** */path/to/sys*

> Only for Linux.
> Set the path to the **sys** filesystem to */path/to/sys*.
> Useful if you run ncollectd inside a container and you want to access
> to the host **sys** filesystem.
> The default value is /sys.

**label** *key* *value*

> Append the label *key*=*value* to all metrics.
> The option can be repeated to set several labels.
> If a metric already has a label with the same *key*, the label of the
> metric is kept.

**plugin-dir** */path/to/plugins*

> Path to the plugins (shared objects) of ncollectd.
> The default is set at build time and is shown by ncollectd -h.

**cpu-map**

> Binds threads of the daemon to a CPU.
> This is only available in the systems that support setting the CPU affinity
> of a thread.

> **bind** *thread-name*|/*thread-regex*/ *cpu*

> > Bind the threads whose name is *thread-name* or matches the regular
> > expression *thread-regex* to the cpu number *cpu*.
> > The first **bind** that matches the thread name is used.
> > The read threads are named reader#N, where *N* is the number of
> > the thread starting from 0, the threads that evaluate the notification rules
> > notify-rules#N, and the threads of the write and notification
> > plugins have the name of the plugin instance.

> > >     cpu-map {
> > >         bind /^reader#/ 0
> > >         bind "write\_http/influx" 1
> > >     }

**include** */path/to/config*

> If */path/to/config* points to a file, includes that file.
> If */path/to/config* points to a directory, recursively includes all files
> within that directory and its subdirectories.
> If the wordexp function is available on your system,
> shell-like wildcards are expanded before files are included.
> This means you can use statements like the following:

> >     include "/etc/ncollectd.d/\*.conf"

> This may also be a block in which further options affecting the behavior
> of **include** may be specified.

> >     include "/etc/ncollectd.d" {
> >         filter "\*.conf"
> >     }

> **filter** *pattern*

> > If the fnmatch function is available on your system, a shell-like
> > wildcard *pattern* may be specified to filter which files to include.
> > This may be used in combination with recursively including a directory to
> > easily be able to arbitrarily mix configuration files and other documents
> > (e.g. README files).
> > The given example is similar to the first example above but includes all files
> > matching \*.conf in any subdirectory of /etc/ncollectd.d.

> If more than one file is included by a single **include** option, the files
> will be included in lexicographical order (as defined by the strcmp
> function).
> Thus, you can e. g. use numbered prefixes to specify the order in which the
> files are loaded.

> The files and directories whose name starts with a dot (.) are
> skipped when a directory is included.

> To prevent loops the nesting is limited to a depth of 8 levels, counting
> both the nested **include** statements and the subdirectories, which should
> be sufficient for most uses.
> If a file cannot be read or parsed the daemon will not start.

> It is no problem to have a block like plugin foo in more than one
> file, but you cannot include files from within blocks: **include** is only
> allowed at the top level of a config file.

## CONTROL SOCKET

The **control-socket** block creates a UNIX domain socket that serves a
small HTTP API (*/api/v1/...*), which is used by
ncollectdctl(1)
to query and control the daemon.
If there is no **control-socket** block in the configuration the socket
is not created.
If the socket cannot be created a warning is logged and the daemon continues
without it.

The API has no authentication of its own: access control relies only on the
file system permissions of the socket.
Any process that can connect to the socket can list the known series and
plugins, query the last values of the metrics, and can inject metrics
(*/api/v1/write*) and notifications
(*/api/v1/notification*), which are dispatched to all write and
notification plugins (including plugins that execute programs).
Restrict **group** and **perms** to trusted users only.
Query strings in the request path are not supported.

**path** */path/to/socket*

> Sets the path to the socket file which is to be created.
> The default is set at build time, usually
> */var/run/ncollectd-unixsock*.

**group** *group-name*

> If running as root change the group of the UNIX-socket after it has been
> created.
> Defaults to **ncollectd**.

**perms** *perms-octal*

> Change the file permissions of the UNIX-socket after it has been created.
> The permissions must be given as a numeric, octal value as you would pass to
> chmod(1).
> Defaults to **0770**.

**delete** *true|false*

> If set to *true*, delete the socket file before calling
> bind(2),
> if a file with the given name already exists.
> If *ncollectd* crashes, a socket file may be left over,
> preventing the daemon from opening a new socket when restarted.
> The file is only deleted if it is a socket and no other process is
> listening on it: otherwise the daemon fails to start.
> Since this is potentially dangerous, this defaults to *false*.

**threads** *number*

> Number of threads that serve the requests of the socket, between 1 and 64.
> A thread serves its requests one at a time, so with a single thread a
> request that takes a long time (e.g. a query) delays all the other requests
> until it ends.
> With several threads the new connections are taken by the threads that are
> not busy.
> Defaults to **1**.

## QUEUES

Metrics are read by the *read threads*, pass through the filters and are
then put into the metric queue.
Each instance of a *write plugin* has its own thread, that takes the
metrics from the queue and hands them to the plugin.

This is the same for notifications; once they are generated, they are put
into the notification queue to be handled by the thread of each instance
of a *notification plugin*.

The queue is shared by all the plugins and each plugin has its own position
in it, an element is removed from the queue when all the plugins have
processed it.
If one of the *write plugins* is slow (e.g. network timeouts, I/O
saturation of the disk) the queue will grow.
In order to avoid running into memory issues in such a case, the size
of the queue is limited.

The metrics queue is configured with **metric-queue** and the
notification queue is configured with **notification-queue**.
Both take as argument the kind of queue, **memory** or **journal**,
followed by an optional block with the options of that kind of queue.
Each of them can only be set once; if it is not set the queue is kept in
memory with the default limits.

	    metric-queue memory {
	        limit-high 100000
	        limit-low 80000
	    }
	
	    notification-queue journal {
	        path "/var/lib/ncollectd/notifications"
	        max-size 1GiB
	        segment-size 10MiB
	    }

To use the default values the block can be omitted:

	    metric-queue journal

**metric-queue** | **notification-queue** **memory**

> The queue is kept in memory, its content is lost when the daemon stops.

> **limit-high** *high*

> **limit-low** *low*

> > You can set the limits using **limit-high** and **limit-low**.
> > Each of them takes a numerical argument which is a number of elements in
> > the queue: an element of the metric queue is a group of metrics of the same
> > metric family dispatched together by a plugin, and an element of the
> > notification queue is a notification.

> > The limits are applied to the plugin with more pending elements, i. e. the
> > slowest one.
> > When this plugin has more than *high* pending elements, elements chosen
> > at random among its pending ones are dropped until the limit is met.
> > The newest *low* elements of the queue are never dropped, so the plugins
> > that never have more than *low* pending elements do not lose data,
> > regardless of what the other plugins do.
> > The dropped elements are lost for all the plugins that have not processed
> > them yet.

> > If **limit-high** is set to zero the size of the queue is not limited.
> > If **limit-low** is not set, it will default to half of **limit-high**.
> > **limit-low** cannot be greater than **limit-high**.

> > The default values for the metric queue are **50000** for **limit-high**
> > and **25000** for **limit-low**.
> > For the notification queue the defaults are **1000** and **500**.

> > Enabling the **collect-internal-stats** option is of great help to figure
> > out the values to set **limit-high** and **limit-low** to: the metrics
> > ncollectd\_write\_queue\_length and ncollectd\_notify\_queue\_length
> > report the length of the queues and ncollectd\_write\_queue\_dropped and
> > ncollectd\_notify\_queue\_dropped the number of dropped elements.

**metric-queue** | **notification-queue** **journal**

> The queue is stored on disk as a journal of segment files, so the elements
> that have not been processed by a plugin are kept if the daemon is restarted.
> The support for the journal is experimental.

> The options that take a *size* accept a number of bytes optionally
> followed by a unit: **B**, **kB**, **MB**, **GB**, **TB**
> (powers of 1000) or **KiB**, **MiB**, **GiB**, **TiB** (powers of
> 1024\), without spaces or quotes, for example **10MiB**.

> **path** */path/to/journal*

> > Directory where the journal is stored.
> > The default is the directory *metrics* for the metric queue and the
> > directory *notifications* for the notification queue, inside the default
> > base directory.

> **max-size** *size*

> > Maximum size on disk of the journal: of the elements pending to be processed
> > by the plugins.
> > A plugin that does not process its elements, or that is slower than the
> > elements arrive, keeps all the segments from the one that it is processing.
> > When a segment is started and the journal, counting that segment with
> > **segment-size**, is bigger than this size, the oldest segments are removed
> > until it is not, also if there are plugins that have not processed their
> > elements.
> > Those elements are discarded for those plugins, which continue with the
> > oldest segment that is left, and a warning is logged.
> > The segment that is being written and the previous one are never removed by
> > this limit, so that a plugin that is not behind does not lose elements: it
> > should be several times **segment-size**.
> > If it is set to zero the size of the journal is not limited.
> > The default is **100MiB**.

> **max-age** *seconds*

> > Maximum age of the elements pending to be processed by the plugins.
> > A segment whose last element is older than this is removed, also if there
> > are plugins that have not processed its elements, which are discarded for
> > those plugins as with **max-size**.
> > The segment that is being written is never removed.
> > The age is checked when the daemon starts and when elements are written to
> > the journal.

> > It is also the time that a plugin has to register after the daemon is started.
> > The position of every plugin in the journal is kept when the daemon stops, and
> > a plugin can register when the daemon is already running, so the journal also
> > keeps, within its limits, the elements pending for a plugin that is not
> > registered: it may be one that is not configured anymore.
> > A plugin that has not registered when the daemon has been running for this
> > time is forgotten: its position is removed, with the segments that only it had
> > to process, and if it registers later it only receives the elements written
> > from then on.
> > The time is counted again every time that the daemon is started, and a plugin
> > that has been registered since then is not forgotten if it unregisters.

> > If it is set to zero the age of the elements is not limited and the plugins
> > are not forgotten.
> > The default is **86400** seconds.

> **segment-size** *size*

> > Size of a segment file of the journal, when a segment reaches this
> > size a new one is started.
> > A segment is removed when all the plugins have processed its elements, or
> > before that by **max-size** and **max-age**.
> > It must be greater than zero and less than **4GiB**,
> > the default is **10MiB**.

> **sync** *none|periodic|always*

> > How the journal is synchronized to disk.
> > With **always** the position of each plugin in the journal and the metadata
> > of the journal are synchronized to disk every time they are written,
> > which is slower.
> > With **none** they are not synchronized explicitly and it is left to the
> > operating system.
> > **periodic** is the default, it currently behaves as **none**.
> > In all the cases the elements are only synchronized to disk when their
> > segment file is closed, so the most recent elements can be lost or processed again after
> > a system crash or a power loss.

> **compress** *none|lz4*

> > Compress the elements written to the journal.
> > The default is **none**.
> > The compression is set when the journal is created, to change it in an
> > existing journal the directory of the journal must be removed.

## LOAD PLUGIN

**load-plugin** *plugin-name*

> Loads the plugin *plugin-name* from the file *plugin-name*.so
> in the directory set with **plugin-dir**.
> This is required to load plugins, unless the **auto-load-plugin** option
> is enabled (see above).
> If the plugin cannot be loaded the daemon will not start.

> Only the first **load-plugin** statement or block for a given plugin name has
> any effect.
> This is useful when you want to split up the configuration into smaller files
> and want each file to be "self contained", i. e. it contains a **plugin**
> block *and* the appropriate **load-plugin** statement.
> The downside is that if you have multiple conflicting **load-plugin** blocks,
> e.g. when they specify different intervals, only one of them (the first one
> encountered) will take effect and all others will be silently ignored.

> **load-plugin** may either be a simple configuration *statement* or
> a *block* with additional options, affecting the behavior of
> **load-plugin**.
> A simple statement looks like this:

> >     load-plugin cpu

> Options inside a **load-plugin** block can override default settings and
> influence the way plugins are loaded, e.g.:

> >     load-plugin perl {
> >         interval 60
> >     }

> The following options are valid inside **load-plugin** blocks:

> **interval** [*duration*] [**delay** *duration*] [**offset** *duration*] [**jitter** *duration*] [**normalize** *true|false*] [**align-timestamp** *true|false*]

> > Sets a plugin-specific interval for collecting metrics.
> > It has the same syntax as the global **interval** and overrides only what is
> > set here.
> > If a plugin provides its own support for specifying an interval, usually an
> > **interval** option inside its **instance** blocks, that setting
> > will take precedence.

> **globals** *true|false*

> > If enabled, ncollectd will export all global symbols of the plugin (and of all
> > libraries loaded as dependencies of the plugin) and, thus, makes those symbols
> > available for resolving unresolved symbols in subsequently loaded plugins if
> > that is supported by your system.

> > This is useful (or possibly even required), e.g., when loading a plugin that
> > embeds some scripting language into the daemon (e.g. the *Perl* and
> > *Python plugins*) or a library that loads its own plugins.
> > Scripting languages usually provide means to load extensions written in C.
> > Those extensions require symbols provided by the interpreter, which is loaded
> > as a dependency of the respective ncollectd plugin.
> > See the documentation of those plugins (e.g.,
> > ncollectd-perl(5)
> > or
> > ncollectd-python(5)
> > ) for details.

> > By default, this is disabled.
> > As a special exception, if the plugin name is perl,
> > python, lua or javascript, it is always enabled in
> > order to keep the average user from ever having to deal with this low level
> > linking stuff.

## PLUGIN OPTIONS

Some plugins may register own options.
These options must be enclosed in a **plugin** block:

	    plugin plugin-name {
	        ...
	    }

Which options exist depends on the plugin used.
The **plugin** block of a plugin can appear more than once, each block is
handed to the plugin in order.
A **plugin** block with options for a plugin that does not accept any
configuration is an error.

Many plugins are configured with one or more **instance** blocks, one
for each thing to monitor (a server, a database, etc.) or destination to
write to.
The name of the plugin and the name of the instance, joined by a slash
(plugin/instance), identify the instance in the daemon: it is the name
to use in the **write** statement of a filter or in the **cpu-map** block.
These blocks usually accept the options **interval**, to set the interval
of the instance, **label**, to add a label to the metrics of the instance,
and **filter**, to set a local filter (see **FILTER CONFIGURATION**
below).

Some plugins require external configuration, too.
The **apache plugin**, for example, required mod\_status to be
configured in the webserver you're going to collect data from.

A list of all plugins and a short summary for each plugin can be found in
ncollectd-plugins(5)
man page.
Each plugin has a man page with the description of the configuration
options and examples, the name of the man page of each plugin follows
the schema: *ncollectd-PLUGIN\_NAME*(5).

## FILTER CONFIGURATION

Filters allow to modify, drop or route the metrics after they have been
dispatched by a read plugin and before they are handed to the write plugins.
A filter is a list of statements that are executed in order for each metric.

There are two type of filters **global** and **local**:

**global**

> The global filters are defined outside the plugin configuration and
> must have a name.
> If there are several **filter** blocks with the same name, their statements
> are appended in the order in which they are read.
> These filters are used for the pre-cache and post-cache filters, and
> can be called from other global filters with the **call** statement.

> After the values are passed from the "read" plugins to the dispatch functions,
> the pre-cache filter is run first.
> The values are added to the internal cache afterwards.
> The post-cache filter is run after the values have been added to the cache.
> So why is it such a huge deal if filters are run before or after the
> values have been added to this cache?

> Filters that change the metric should be executed before the metrics are added
> to the cache, so that the name in the cache matches the name that is used in
> the "write" plugins.
> If you change the metric name or labels after it has been added to the cache,
> this may easily lead to confusion, but it's not forbidden of course.

> The post-cache filter decides to which write plugins the metrics are sent.
> If there is no post-cache filter the metrics are sent to all the write
> plugins.
> If a post-cache filter is defined the metrics are *only* sent to the write
> plugins with the **write** statement: a metric that reaches the end of the
> post-cache filter without being written is discarded.

**local**

> The local filters are defined inside the plugin configuration, when
> the **filter** option is supported in the plugin configuration, and
> does not have a name.
> A local filter is only applied to the metrics dispatched by the plugin, or
> the plugin instance, where it is defined, and it is run before the pre-cache
> filter.
> The **call** and **write** statements are forbidden inside this filters.

For example, the following configuration removes a label from all the
metrics, does not store the metrics of the loop devices and sends the
metrics of the **cpu** plugin only to one of the write plugins:

	    filter pre-cache {
	        label-unset "instance"
	        if '{__name__=~"^system_disk_",device=~"^loop"}' {
	            drop
	        }
	    }
	    filter post-cache {
	        if '{__name__=~"^system_cpu_"}' {
	            write "write_http/local"
	            stop
	        }
	        write
	    }

In the *name* of **metric-rename**, the *value* of **label-set**,
the *label-to* of **label-rename** and the *replace* string of the
substitution statements the strings can include references to the label values
with ${*label-key*}, or to the metric name
with ${\_\_name\_\_}.
If the label does not exist the reference is replaced by an empty string.
Inside a substitution or a match statement the sub-expressions of the regular
expression can be referenced with $1 to $9, or
${1} to ${9}.
Use $$ to include a dollar sign.

The *match* argument of the conditional statements is a string with a
metric selector: an optional metric name followed by an optional list of
label matchers enclosed in braces and separated by commas.
A label matcher is a label name, an operator and a double-quoted value.
The operators are = (equal), != (not equal), =~ (matches
the regular expression) and !~ (does not match the regular expression).
An empty value matches the metrics that do not have the label, i. e.
label="" is true if the label does not exist and label!="" is
true if the label exists.
The metric name given before the braces must be equal to the name of the
metric, to match the name with a regular expression use the special label
\_\_name\_\_ inside the braces.
As the selector contains double quotes it is easier to write it as a
single-quoted string:

	    if 'system_cpu_usage_seconds{cpu="0",state!="idle"}' {
	        ...
	    }

The statements allowed inside a filter block are:

**drop**

> The drop statement causes the metric to be dropped and all processing to be
> stopped immediately.

**stop**

> The stop statement causes the processing of the filter to be stopped
> immediately, including the filters that called this filter.
> The metric is not dropped: it continues to the next step of the processing.

**return**

> Causes processing in the current filter to be aborted, but processing of the
> value generally will continue.
> This means that if the *filter* was called via **call**, the next filter
> statement after the **call** will be executed.
> If the filter was not called by another filter, control will be returned to the
> daemon.

**call** *filter-name*

> Only for **global** filter.
> The **call** statement can be used to "call" another filter, i. e.
> process the metric with another filter.
> When the called filter finishes, usually the next statement after the call
> is executed.
> The called filter must be defined before the filter that calls it.
> The calls can be nested up to 16 levels.

**write** \[*plugin*] ...

> Only for **global** filter.
> Sends the metric to "write" plugins.
> Without arguments the metric is sent to all the write plugins.
> Can be specified the name of the write plugin to which the data should be sent.
> The name of the write plugin may be given multiple times to send the data to
> more than one write plugin.
> If the plugin supports multiple instances, the plugin's instance(s) must also
> be specified, as *plugin*/*instance*.
> The processing of the filter continues after the **write** statement.

**scale** *factor*

> Multiply the value of the metric by the number *factor*.
> Only applies to metrics of type gauge, counter or unknown.

**shift** *offset*

> Add the number *offset* to the value of the metric.
> Only applies to metrics of type gauge or unknown.

**metric-rename** *name*

> Change the metric name to *name*.
> The renamed metric is moved to a metric family with the new name and the
> same type.

**label-set** *label* *value*

> Set the label *label*=*value* in the metric.
> If the label key exists it will be overwritten.

**label-unset** *label*

> Remove the label with the key *label* in the metric if it exists.

**label-rename** *label-from* *label-to*

> If the label key *label-from* exists in the metric it will be
> renamed to *label-to*.

**label-allow** \[*label*|*/regex/*] ...

> Only allow labels in the metric that match the list of labels or regex,
> the other labels will be removed.

**label-ignore** \[*label*|*/regex/*] ...

> Remove labels in the metric that match the list of labels or regex.

**metric-sub** */regex/* *replace*

> The first matching substring of the regular expression */regex/* in the
> metric name will be replaced for string *replace*.

**metric-gsub** */regex/* *replace*

> For each substring matching of the regular expression */regex/* in the
> metric name will be replaced for string *replace*.

**label-sub** */regex/* *replace*

> For each label key of the metric, the first matching substring of */regex/*
> will be replaced for string *replace*.

**label-gsub** */regex/* *replace*

> For each label key of the metric, all matching substrings of */regex/*
> will be replaced for string *replace*.

**label-value-sub** *label* */regex/* *replace*

> If label with key *label* exists in the metric the first matching substring
> of the regular expression */regex/* in the label value will be replaced
> for string *replace*.

**label-value-gsub** *label* */regex/* *replace*

> If label with key *label* exists in the metric, all matching substrings
> of the regular expression */regex/* in the label value will be replaced
> for string *replace*.

**if** *match*

> If the metric matches the metric selector *match* the following block
> will be executed.

**unless** *match*

> If the metric does not match the metric selector *match* the following
> block will be executed.

**elif** *match*

> Requires that the previous statement be **if** or **unless**.
> If none of the previous conditions was true and the metric matches the metric
> selector *match* the following block will be executed.

**else**

> Requires that the previous statement be **if**, **unless** or **elif**.
> If none of the previous **if**, **unless** or **elif** conditions was
> true the following block will be executed.

**metric-match** */regex/*

> If the metric name matches the */regex/*, the following block will
> be executed.
> Each matching sub-expressions in the */regex/* may be referenced
> by its position: $1, $2, and so on.

> The statements allowed in this block are:

> **metric-rename** *name*

> **label-set** *label* *value*

> **label-unset** *label*

> **label-rename** *label-from* *label-to*

**label-value-match** *label* */regex/*

> If the metric has a label with the key *label* and the value matches the
> */regex/*, the following block will be executed.
> Each matching sub-expressions in the */regex/* may be referenced
> by its position: $1, $2, and so on.

> The statements allowed in this block are:

> **metric-rename** *name*

> **label-set** *label* *value*

> **label-unset** *label*

> **label-rename** *label-from* *label-to*

## NOTIFICATION RULES

The **notification-rules** blocks define rules that generate notifications
from the metrics collected by the daemon.
A rule has a query, written in the language described in
ncollectd-mql(5),
that is evaluated periodically over the metrics kept by the daemon.
Every series of the result of the query is an *instance* of the rule,
identified by its labels, with its own state: a rule over the used space of
the filesystems has one instance per filesystem.
A notification is sent when the severity of an instance changes:
**warning** or **failure** when it fulfills the condition of the rule and
**ok** when it does not fulfill it anymore.
The notifications are processed by the plugins that receive notifications,
like any other one.

There are two kinds of rules.
In a rule with **warning** or **failure** blocks the query returns a
value and the blocks have the thresholds that it is compared with:

	    notification-rules system {
	        interval 30
	        label team "ops"
	
	        rule disk_used_high {
	            expr 'system_df_used_bytes / (system_df_used_bytes + system_df_free_bytes) * 100'
	            warning {
	                above 85
	                for 10m
	            }
	            failure {
	                above 90
	                for 2m
	            }
	            annotation summary "{{{mountpoint}}} of {{{hostname}}} is {{{value}}}% full"
	
	            match '{mountpoint="/home"}' {
	                failure {
	                    above 95
	                }
	            }
	            match '{mountpoint=~"/mnt/.*"}' {
	                disable true
	            }
	        }
	    }

In a rule without those blocks the query is the whole condition: every
series that it returns fulfills it, with the severity of the option
**severity**.

	    notification-rules system {
	        rule load_high {
	            expr 'system_load_5m > system_cpu_count and system_memory_available_bytes < 512 * 1024 ^ 2'
	            severity warning
	            for 5m
	        }
	        rule host_silent {
	            expr 'absent(system_uptime_seconds{hostname="web1"}[5m])'
	        }
	    }

The argument of the block is the name of the group.
A group has the labels and the default values of **interval**, **step**
and **delay** of its rules.
Several blocks with the same name are the same group.
Every rule is evaluated with its own interval, by one of the threads set with
the global option **notification-rules-threads**.

A *duration* is a number of seconds or a number with units, like
30s, 5m or 1h30m, without spaces or quotes.

The options of a group are:

**interval** *duration*

> How often the rules of the group are evaluated, if they do not set their own
> **interval**.
> The default is the global **interval**.

**step** *duration*

> The step of the queries of the rules of the group that do not set their own
> **step** or **interval**.

**delay** *duration*

> The delay of the first evaluation of the rules of the group that do not set
> their own **delay**.

**label** *name* *template*

> Adds a label to the notifications of all the rules of the group.

**rule** *rule-name*

> Defines a rule.
> The name of the rule is the name of its notifications and must be unique
> among all the groups.

**override** *rule-name*

> Adds **match** blocks to a rule defined in another place, see below.

The options of a rule are:

**expr** *query*

> The query of the rule.
> It is mandatory and it is checked when the configuration is read.
> Use single quotes to not have to escape the double quotes of the query.

**interval** *duration*

> How often the rule is evaluated.
> The default is the **interval** of the group.

**step** *duration*

> The step of the query: a selector without range reads the samples of the
> last step, or of the interval of the metric if it is bigger.
> The default is the **step** of the group, if the rule does not set its own
> **interval**, or two times the **interval** of the rule, so a sample
> that arrives a bit late is not taken as missing.

**delay** *duration*

> How long after the start of the daemon the rule is evaluated for the first
> time.
> A rule whose query reads a range of time, like the rate of the last 5
> minutes, should wait until the daemon has collected the samples of that
> range: before that the query has only a part of them, or none.
> The default is the **delay** of the group or, without it, the
> **interval** of the rule.

**warning** | **failure**

> The thresholds of a severity.
> When both are fulfilled the severity of the instance is **failure**.

> **above** *value*

> > The level is fulfilled when the value is greater than *value*.

> **below** *value*

> > The level is fulfilled when the value is less than *value*.
> > With both **above** and **below** it is fulfilled when the value is
> > out of the range.
> > One of them is mandatory.

> **hysteresis** *value*

> > Once the level is firing, it only stops being fulfilled when the value
> > is less than **above** minus *value*, or greater than **below**
> > plus *value*.
> > It avoids a notification every time that a value moves around the threshold.

> **for** *duration*

> > The **for** of this level, instead of the one of the rule.

> **disable** *true|false*

> > Removes the level: it is useful in a **match** block.

**severity** *warning|failure*

> The severity of a rule without **warning** or **failure** blocks.
> The default is **failure**.

**for** *duration*

> How long the condition must be fulfilled, in consecutive evaluations, before
> the notification is sent.
> The default is 0: it is sent in the first evaluation that fulfills it.

**keep-firing-for** *duration*

> How long the instance keeps its severity after the condition is not fulfilled
> anymore.
> The default is 0.

**refresh** *duration*

> Sends again the notification of an instance that is not **ok** when this
> time has passed since the last one.
> By default a notification is only sent when the severity changes.

**on-missing** *ok|keep|warning|failure*

> What to do when the series of an instance is not in the result of the query
> anymore, for example because the metric is not collected.
> With **ok**, the default, the condition is not fulfilled: an instance that
> was firing sends the notification **ok**.
> With **keep** the instance keeps the severity that it had.
> With **warning** or **failure** a notification with that severity and
> the annotation reason with the value missing is sent, unless
> the instance already had a higher severity.
> When the series is back the instance is evaluated as usual.
> Only for the rules with **warning** or **failure** blocks: in the other
> ones a series that is not returned is how the condition ends.
> The instances are not kept when the daemon is restarted.

**missing-after** *duration*

> How long the series must be missing before **on-missing** is applied.
> The default is 0.

**missing-expire** *duration*

> An instance whose series has been missing this time is forgotten, with a
> notification **ok** if it was not.
> The default is one day.

**on-error** *keep|warning|failure*

> What to do when the query fails, for example because it takes too long.
> The error is always logged and the instances keep their state.
> With **warning** or **failure** a notification of the rule, without the
> labels of a series and with the annotations reason (with the value
> error) and message, is also sent, and a notification **ok**
> when the query works again.
> The default is **keep**.

**disable** *true|false*

> The series are ignored.

**label** *name* *template*

**annotation** *name* *template*

> Adds a label or an annotation to the notifications of the rule.
> A notification has the labels of its series, the ones of the group and the
> ones of the rule, and the annotation value with the value of the
> series.
> A label whose value is empty is not added.

> The value is a mustache template with these variables: the labels of the
> series by their names, value, threshold (the threshold that
> was crossed), severity, rule, group and
> reason.
> A label of the series with the name of one of the variables is
> {{labels.*name*}}.
> The sections are conditions on a label or a variable:
> {{#zone}}in {{{zone}}}{{/zone}} is only written when the series has
> the label and {{^zone}}...{{/zone}} when it does not.
> There are no partials: {{>name}} is an error.

> In an annotation {{name}} is the value escaped to be inside of a
> JSON string, and {{{name}}} is the value as it is.
> Use the first one when the annotation is a JSON document and the second one
> when it is only text:

>	    annotation summary "{{{mountpoint}}} is {{{value}}}% full"
>	    annotation payload '{ "mount": "{{mountpoint}}", "used": "{{value}}" }'

> In a JSON document write a space between a { and the tag that follows
> it, because {{{ is the beginning of a tag.
> In a label both are the value as it is.

**match** *match*

> The options for the series that match, instead of the ones of the rule.
> *match* is a selector of labels like the ones of the filters:
> '{mountpoint="/home", hostname=~"db.\*"}'.
> The block accepts the options of a rule except **expr**, **interval**,
> **step**, **delay**, **on-error** and **match**, and the
> options that it does not set are the ones of the rule.
> A **warning** or **failure** block replaces the whole block of the rule.

> Only the first block that matches a series is applied.

An **override** block adds **match** blocks to a rule from another group,
that can be in another file: the general rules can be shared and every host
only sets what is different.

	    notification-rules site {
	        override disk_used_high {
	            match '{mountpoint="/srv/backup"}' {
	                failure {
	                    above 98
	                }
	            }
	        }
	    }

The **match** blocks of the overrides are tried before the ones of the
rule, the ones of the last override first.
The rule must exist, but it can be defined after the override.

The rules and the state of their instances are listed by the command
**notification-rules** of
ncollectdctl(1),
that reads them from /api/v1/notification\_rules in the control
socket.

With the **collect-internal-stats** option the daemon reports, for every
rule, the number of instances with every severity in
ncollectd\_notification\_rule\_state and the evaluations, the ones that
failed and their time in ncollectd\_notification\_rule\_evaluations,
ncollectd\_notification\_rule\_evaluation\_failures and
ncollectd\_notification\_rule\_evaluation\_time\_seconds.

## INCLUDE AND EXCLUDE LISTS

**Include/Exclude lists** are a generic framework to either ignore some
values or report specific values only.
They are used by many plugins to select, for example, the devices,
interfaces or mount points to collect.

**select** \[*incl|include|excl|exclude*] *string*

**select** \[*incl|include|excl|exclude*] */regex/*

> The **select** is a configuration key supported by the plugin, like:
> **device**, **mount-point** or **fs-type**.
> If *incl|include|excl|exclude* is not specified it will be *include*.
> The selector can appear multiple times for the same key.
> A *string* must be equal to the whole value, while a */regex/* can
> match any part of the value unless it is anchored.

> *incl|include*

> > Include the value that match the *string* or */regex/*.
> > The short form *inc* is also accepted.

> *excl|exclude*

> > Exclude the value that match the *string* or */regex/*.
> > The short form *ex* is also accepted.

If there are no rules all the values are selected.

If there are only include rules and no exclude rules the selector will match
if at least one of the includes match.

If there are only exclude rules and no include rules the selector will fail
if any of the exclude rules match.

If there are include and exclude rules the selector will match if at least one
of the include rules match and none of the exclude rules match.

For example, to collect all the disks whose name starts with sd,
except sda:

	    plugin disk {
	        disk include /^sd/
	        disk exclude "sda"
	    }

# SEE ALSO

ncollectd(1),
ncollectdctl(1),
ncollectd-plugins(5),
regex(7)

