NCOLLECTD-HAPROXY(5) - File Formats Manual

# NAME

**ncollectd-haproxy** - Documentation of ncollectd's haproxy plugin

# SYNOPSIS

	load-plugin haproxy
	plugin haproxy {
	    instance instance {
	        url url
	        socket-path path
	        user username
	        user-env env-name
	        password password
	        password-env env-name
	        digest true|false
	        verify-peer true|false
	        verify-host true|false
	        ca-cert /path/to/cert
	        header Header
	        timeout seconds
	        label key value
	        interval [duration] [delay duration] [offset duration] [jitter duration] [normalize true|false] [align-timestamp true|false]
	        filter {
	            ...
	        }
	    }
	}

# DESCRIPTION

The **haproxy** plugin plugin uses the **libcurl** to read HAProxy
metrics over http.
Also can retrieve HAProxy metrics from an unix socket.

In the **plugin** block, there may be one or more **instance** blocks.
The following options are valid within **instance** blocks:

**url** *url*

> URL of the HAProxy csv stats.

**socket-path** *path*

> Path to HAProxy stats socket.
> If **url** is also set, the socket is used and **url** is ignored.

**user** *username*

> Username to use if authorization is required to read the url.

**user-env** *env-name*

> Get the username to use if authorization is required to read the url from
> the environment variable *env-name*.

**password** *password*

> Password to use if authorization is required to read the url.

**password-env** *env-name*

> Get the password to use if authorization is required to read the url from
> the environment variable *env-name*.

**digest** *true|false*

> Enable HTTP digest authentication.

**verify-peer** *true|false*

> Enable or disable peer SSL certificate verification.
> See
> [http://curl.haxx.se/docs/sslcerts.html](http://curl.haxx.se/docs/sslcerts.html)
> for details.
> Enabled by default.

**verify-host** *true|false*

> Enable or disable peer host name verification.
> If enabled, the plugin checks if the Common Name or a
> Subject Alternate Name field of the SSL certificate matches the
> host name provided by the **url** option.
> If this identity check fails, the connection is aborted.
> Obviously, only works when connecting to a SSL enabled server.
> Enabled by default.

**ca-cert** */path/to/cert*

> File that holds one or more SSL certificates.
> If you want to use HTTPS you will possibly need this option.
> What CA certificates come bundled with *libcurl* and are checked by
> default depends on the distribution you use.

**header** *Header*

> A HTTP header to add to the request.
> Multiple headers are added if this option
> is specified more than once.

**timeout** *seconds*

> The **timeout** option sets the overall timeout for HTTP requests to
> **url** and the timeout for each operation on the **socket-path** socket,
> in seconds.
> By default, the configured **interval** is used to set the timeout.

**label** *key* *value*

> Append the label *key*=*value&gt;* to the submitting metrics.
> Can appear multiple time in the **instance** block.

**interval** [*duration*] [**delay** *duration*] [**offset** *duration*] [**jitter** *duration*] [**normalize** *true|false*] [**align-timestamp** *true|false*]

> Sets the interval in which the values will be collected from this
> instance.
> By default the global **interval** setting will be used.
> What is not set is inherited, see the description of **interval** in
> ncollectd.conf(5).

**filter**

> Configure a filter to modify or drop the metrics.
> See **FILTER CONFIGURATION** in
> ncollectd.conf(5).

# SEE ALSO

ncollectd(1),
ncollectd.conf(5)

