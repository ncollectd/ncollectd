NCOLLECTD-ODBC(5) - File Formats Manual

# NAME

**ncollectd-odbc** - Documentation of ncollectd's odbc plugin

# SYNOPSIS

	load-plugin odbc
	plugin odbc {
	    query query-name {
	        statement sql
	        min-version version
	        max-version version
	        metric-prefix prefix
	        label key value
	        label-from key column-name
	        result {
	            type gauge|counter|info|unknown
	            type-from column-name
	            help help
	            help-from column-name
	            metric metric-name
	            metric-prefix  prefix
	            metric-from column-name
	            label key value
	            label-from key column-name
	            value-from column-name
	        }
	    }
	    instance database {
	        dsn database-dsn
	        user user
	        user-env env-name
	        password password
	        password-env env-name
	        connection connection-string
	        label key value
	        metric-prefix prefix
	        interval [duration] [delay duration] [offset duration] [jitter duration] [normalize true|false] [align-timestamp true|false]
	        timeout seconds
	        ping-query query
	        query query-name
	        filter {
	            ...
	        }
	    }
	}

# DESCRIPTION

The **odbc** plugin uses the *unixodbc* library
[http://www.unixodbc.org](http://www.unixodbc.org)
to connect to various databases, execute *SQL* statements and read back the
results.
You can configure how each column is to be interpreted and the
plugin will generate one or more data sets from each row returned according
to these rules.

**instance** *database*

> Instance blocks define a connection to a database and which queries should be
> sent to that database.
> Since the used "unixODBC" library can handle a wide variety
> of databases, the configuration is very generic.
> If in doubt, refer to unixODBC's documentation.

> Each instance needs a *instance-name* as string argument.

> **dsn** *database-dsn*

> > Specifies the  *dsn* (Data Source Name) that you configure in unixODBC.

> **user** *user*

> > User to connect to database

> **user-env** *env-name*

> > Get the user to connect to database from the environment variable
> > *env-name*.

> **password** *password*

> > User password to connect to database

> **password-env** *env-name*

> > Get the user password to connect to database from the environment
> > variable *env-name*.

> **connection** *connection-string*

> > Specifies the connection string to use to connect to the database.
> > A connection string consists of a series of keyword value pairs separated
> > by semicolons (;).
> > The equal sign (=) connects each keyword and its value.

> **label** *key* *value*

> > Append the label *key*=*value* to the submitting metrics.
> > Can appear multiple time in the **database** block.

> **metric-prefix** *prefix*

> > Prepends *prefix* to the metrics name.

> **interval** [*duration*] [**delay** *duration*] [**offset** *duration*] [**jitter** *duration*] [**normalize** *true|false*] [**align-timestamp** *true|false*]

> > Sets the interval in which the values will be collected from this
> > database.
> > By default the global **interval** setting will be used.
> > What is not set is inherited, see the description of **interval** in
> > ncollectd.conf(5).

> **timeout** *seconds*

> > Sets the timeout (in seconds) for the login to the database and for each query.
> > By default the **interval** of the instance will be used.

> **ping-query** *query*

> > Specifies a query to test the connection to the database.

> **query** *query-name*

> > Associates the query named *query-name* with this database connection.
> > The query needs to be defined *before* this statement, i. e. all query
> > blocks you want to refer to must be placed above the database block you want to
> > refer to them from.

> **filter**

> > Configure a filter to modify or drop the metrics.
> > See **FILTER CONFIGURATION** in
> > ncollectd.conf(5).

**query** *query-name*

> Query blocks define *SQL* statements and how the returned data should be
> interpreted.
> They are identified by the name that is given in the opening line of the block.
> Thus the name needs to be unique.
> Other than that, the name is not used in ncollectd.

> In each **query** block, there is one or more **result** blocks.
> **result** blocks define which column holds which value or instance
> information.
> You can use multiple **result** blocks to create multiple values from one
> returned row.
> This is especially useful, when queries take a long time and sending almost
> the same query again and again is not desirable.

> **statement** *sql*

> > Sets the statement that should be executed on the server.
> > This is **not** interpreted by ncollectd, but simply passed to the database
> > server.
> > Therefore, the SQL dialect that's used depends on the server collectd is
> > connected to.

> **min-version** *version*

> **max-version** *version*

> > Only use this query for the specified database version.
> > You can use these options to provide multiple queries with the same name but
> > with a slightly different syntax.
> > The plugin will use only those queries, where the specified minimum and
> > maximum versions fit the version of the database in use.

> **metric-prefix** *prefix*

> > Prepends *prefix* to the metrics name.

> **label** *key* *value*

> > Append the label *key*=*value* to the submitting metrics.
> > Can appear multiple time in the **query** block.

> **label-from** *key* *column-name*

> > Specifies the columns whose values will be used to create the labels.

> **result**

> > **type** *gauge|counter|info|unknown*

> > > The **type** that's used for each line returned.
> > > Must be *gauge*, *counter*, *info* or *unknown*.
> > > If not set is unknown.
> > > There must be exactly one **type** option inside each **Result** block.

> > **type-from** *column-name*

> > > Read the type from *column*.
> > > The column value must be *gauge*, *counter*,
> > > *info* or *unknown*.

> > **help** *help*

> > > Set the **help** text for the metric.

> > **help-from** *column-name*

> > > Read the **help** text for the the metric from the named column.

> > **metric** *metric-name*

> > > Set the metric name.

> > **metric-prefix** * prefix*

> > > Prepends *prefix* to the metric name in the **result**.

> > **metric-from** *column-name*

> > > Read the metric name from the named column.
> > > There must be at least one **metric** or **metric-from** option inside
> > > each **result** block.

> > **label** *key* *value*

> > > Append the label *key*=*value* to the submitting metrics.
> > > Can appear multiple times in the **result** block.

> > **label-from** *key* *column-name*

> > > Specifies the columns whose values will be used to create the labels.

> > **value-from** *column-name*

> > > Name of the column whose content is used as the actual data for the metric
> > > that are dispatched to the daemon.
> > > There must be only one **value-from** option inside each **result** block.

# SEE ALSO

ncollectd(1),
ncollectd.conf(5)

