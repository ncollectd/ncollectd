NCOLLECTD-ETHSTAT(5) - File Formats Manual

# NAME

**ncollectd-ethstat** - Documentation of ncollectd's ethstat plugin

# SYNOPSIS

	load-plugin ethstat
	plugin ethstat {
	    interface name {
	        mapped-only true|false
	        map stat-name {
	            metric metric-name
	            type gauge|counter
	            help help
	            units units
	            label key value
	        }
	        filter {
	            ...
	        }
	    }
	}

# DESCRIPTION

The **ethstat** plugin collects information about network interface cards
(NICs) by talking directly with the underlying kernel driver using
ioctl(2).

The plugin supports the following options:

**interface** *name*

> Collect statistical information about interface *name*.
> All the statistics are reported as counters unless configure with the
> **map** option and **type** *gauge*.

> **mapped-only** *true|false*

> > When set to true, only metrics in the map list will be collected,
> > all other metrics will be ignored. Defaults to *false*.

> **map** *stat-name*

> > Map the ethtool stat name to a metric.
> > By default will submit values as counter and the name of the metric
> > as reported by the driver prefixed by system\_ethstat\_.

> > **metric** *metric-name*

> > > Set the metric name

> > **type** *gauge|counter*

> > > The **type** that's used for this stat value.

> > **help** *help*

> > > Set the help text for the metric.

> > **units** *units*

> > > Set the units text for the metric.

> > **label** *key* *value*

> > > Append the label *key*=*value* to the submitting metrics.
> > > Can appear multiple times in the map block.

> **filter**

> > Configure a filter to modify or drop the metrics.
> > See **FILTER CONFIGURATION** in
> > ncollectd.conf(5).

# SEE ALSO

ncollectd(1),
ncollectd.conf(5)

