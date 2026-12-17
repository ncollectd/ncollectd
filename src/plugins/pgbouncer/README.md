NCOLLECTD-PGBOUNCER(5) - File Formats Manual

# NAME

**ncollectd-pgbouncer** - Documentation of ncollectd's pgbouncer plugin

# SYNOPSIS

	load-plugin pgbouncer
	plugin pgbouncer {
	    instance instance {
	        host host
	        port port
	        database database
	        user user
	        user-env env-name
	        password password
	        password-env env-name
	        ssl-mode disable|allow|prefer|require|verify-ca|verify-full
	        ssl-root-cert file
	        ssl-cert file
	        ssl-key file
	        interval [duration] [delay duration] [offset duration] [jitter duration] [normalize true|false] [align-timestamp true|false]
	        timeout seconds
	        label key value
	        filter {
	            ...
	        }
	    }
	}

# DESCRIPTION

The **pgbouncer** plugin queries statistics from Pgbouncer server.
It keeps a persistent connection to all configured databases and tries to
reconnect if the connection has been interrupted.
A connection is configured by specifying a **instance** block as
described below.

**instance** *instance*

> The **instance** block defines one Pgbouncer server for which to collect
> statistics.

> **host** *host*

> > Specify the hostname or IP of the Pgbouncer server to connect to.
> > If the value begins with a slash, it is interpreted as the directory name
> > in which to look for the UNIX domain socket.

> **port** *port*

> > Specify the TCP port or the local UNIX domain socket file extension of the
> > server.

> **database** *database*

> > The database to connect.
> > The default value is *pgbouncer*.

> **user** *user*

> > Specify the username to be used when connecting to the server.

> **user-env** *env-name*

> > Get the username to be used when connecting to the server from the
> > environment variable *env-name*.

> **password** *password*

> > Specify the password to be used when connecting to the server.

> **password-env** *env-name*

> > Get the password to be used when connecting to the server from the
> > environment variable *env-name*.

> **ssl-mode** *disable|allow|prefer|require|verify-ca|verify-full*

> > Specify whether to use an SSL connection when contacting the server.
> > The following modes are supported:

> > **disable**

> > > Do not use SSL at all.

> > **allow**

> > > First, try to connect without using SSL.
> > > If that fails, try using SSL.

> > **prefer** *(default)*

> > > First, try to connect using SSL.
> > > If that fails, try without using SSL.

> > **require**

> > > Use SSL only.

> > **verify-ca**

> > > Use SSL only and verify that the server certificate is issued by a trusted
> > > certificate authority.

> > **verify-full**

> > > Use SSL only, verify that the server certificate is issued by a trusted
> > > certificate authority and that the server host name matches the certificate.

> > Only **verify-ca** and **verify-full** authenticate the server.

> **ssl-root-cert** *file*

> > File with the SSL certificate authorities used to verify the server certificate.

> **ssl-cert** *file*

> > File with the client SSL certificate.

> **ssl-key** *file*

> > File with the secret key used for the client certificate.

> **interval** [*duration*] [**delay** *duration*] [**offset** *duration*] [**jitter** *duration*] [**normalize** *true|false*] [**align-timestamp** *true|false*]

> > Specify the interval with which the database should be queried.
> > The default is to use the global **interval** setting.
> > What is not set is inherited, see the description of **interval** in
> > ncollectd.conf(5).

> **timeout** *seconds*

> > Maximum time to wait while connecting to the server.
> > The default is to use the **interval** of the instance.

> **label** *key* *value*

> > Append the label *key*=*value* to the submitting metrics.
> > Can appear multiple time in the **database** block.

> **filter**

> > Configure a filter to modify or drop the metrics.
> > See **FILTER CONFIGURATION** in
> > ncollectd.conf(5).

# SEE ALSO

ncollectd(1),
ncollectd.conf(5)

