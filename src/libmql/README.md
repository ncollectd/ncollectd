NCOLLECTD-MQL(5) - File Formats Manual

# NAME

**ncollectd-mql** - the metric query language of ncollectd

# SYNOPSIS

	query         = expr ;
	
	expr          = number | duration | string
	              | selector
	              | call
	              | projection
	              | "(" expr ")"
	              | ( "+" | "-" ) expr
	              | expr operator [ modifiers ] expr
	              | expr ( "offset" | "at" ) shift
	              | expr "[" steps "]" ;
	
	operator      = "^" | "*" | "/" | "%" | "+" | "-"
	              | "==" | "!=" | "<" | "<=" | ">" | ">="
	              | "and" | "unless" | "or" ;
	
	modifiers     = [ "bool" ] [ matching [ "group_left" | "group_right" ] ] ;
	matching      = ( "on" | "ignoring" ) labels ;
	labels        = "(" [ label { "," label } [ "," ] ] ")" ;
	
	selector      = ( metric [ matchers ] | matchers )
	                [ "[" consolidation "]" ] ;
	matchers      = "{" [ matcher { "," matcher } [ "," ] ] "}" ;
	matcher       = label ( "=" | "!=" | "=~" | "!~" ) ( string | values ) ;
	values        = "(" string { "," string } [ "," ] ")" ;
	consolidation = constant
	              | function [ "(" constant ")" ] [ "(" constant ")" ] ;
	steps         = ( constant
	                | function [ "(" constant ")" ] "(" constant ")" )
	                ":" [ constant ] ;
	
	call          = function [ matching ] "(" [ expr { "," expr } ] ")" ;
	projection    = "labels" matching "(" expr ")" ;
	
	shift         = [ "+" | "-" ] term ;
	
	constant      = term
	              | ( "+" | "-" ) constant
	              | constant ( "^" | "*" | "/" | "%" | "+" | "-" ) constant ;
	
	term          = number | duration | constcall | "(" constant ")" ;
	constcall     = ( "start" | "end" | "step" | "range" | "pi" ) "(" ")"
	              | ( "max_of" | "min_of" ) "(" constant "," constant ")" ;
	
	metric        = identifier ;
	function      = identifier ;
	label         = ( letter | "_" ) { letter | digit | "_" } | reserved ;
	reserved      = "and" | "at" | "bool" | "group_left" | "group_right"
	              | "ignoring" | "offset" | "on" | "or" | "unless"
	              | "NaN" | "Inf" ;
	
	identifier    = ( letter | "_" ) { letter | digit | "_" | ":" } ;
	number        = decimal | hexadecimal | "NaN" | "Inf" ;
	decimal       = real [ ( "e" | "E" ) [ "+" | "-" ] digits ] ;
	hexadecimal   = "0" ( "x" | "X" ) hexdigit { hexdigit } ;
	duration      = real unit { real unit } ;
	unit          = "ms" | "s" | "m" | "h" | "d" | "w" | "y" ;
	real          = digits [ "." { digit } ] | "." digits ;
	digits        = digit { digit } ;
	string        = '"' { character } '"'
	              | "'" { character } "'"
	              | "`" { character } "`" ;
	
	letter        = ? a letter from A to Z or from a to z ? ;
	digit         = ? a digit from 0 to 9 ? ;
	hexdigit      = ? a digit, or a letter from A to F or from a to f ? ;
	character     = ? any character, see Lexical elements ? ;

# DESCRIPTION

**MQL**
is the language used to query the metrics stored by
ncollectd(1).
A query selects series of metrics, consolidates their samples in the steps
of the query, and combines them with operators and functions.

The section
*Introduction*
presents the language with examples and without the details, for the reader
who has never used a query language for metrics.
The sections after it are the reference: they have the exact rules, and they
can be read in any order.
The grammar of the
*SYNOPSIS*
is only needed to check how something is written.

## Introduction

ncollectd(1)
reads values from the system and from the applications every few seconds,
and stores every value with the time when it was read: a
*sample*.
The samples of the same thing along the time are a
*series*.
A series is identified by the name of a
*metric*,
that says what is measured, and by a set of
*labels*,
pairs of a name and a value that say where it is measured:

	system_load_1m{hostname="web1"}
	system_load_1m{hostname="db1"}
	system_cpu_usage_seconds_total{hostname="web1",cpu="0",state="user"}
	system_cpu_usage_seconds_total{hostname="web1",cpu="0",state="idle"}

A metric has one series for every combination of the values of its labels:
here the load of every host, and the time used by every CPU of every host in
every state.

The metrics are of several kinds.
The language does not know the kind of a metric, for it a series is only
numbers: it is the query that uses the functions that make sense for it.

gauge

> A level that goes up and down, like the load, the used memory or a
> temperature.
> Its value says something by itself, and so do its average, its minimum or
> its maximum in some time.

counter

> A total that only grows while the program that counts is running, like the
> bytes received by an interface or the seconds of CPU used.
> The name of a counter usually ends in
> '`\_total`'.
> Its value says little, it depends on when the program started: what matters
> is how much it grows, its
> **increase**
> in some time or its
> **rate**
> per second.
> When the program starts again the counter starts again from zero, a
> *reset*,
> and these functions take it into account.

histogram

	The distribution of some observations, like the durations of the requests of
	a server, stored as a group of counters: see
	*Histograms*.

info

	A series whose value is always 1 and whose labels are the information, like
	the version of the kernel in
	'`system_uname_info`'.
	Its labels are added to the series of other metrics with the function
	**label_copy**().

A query is an expression.
It is evaluated at one time or, to draw a graph, in a sequence of times from
a start to an end, the
*steps*
of the query: the result has, for every series, one value in every step.
The results of the examples of this section are the ones of a query at one
time.
The simplest query is the name of a metric, that returns all its series:

> system_load_1m
> 
> system_load_1m{hostname="db1"}    9
> system_load_1m{hostname="web1"}   1

The series are chosen by their labels with
*matchers*,
written between braces:
'`system_load_1m{hostname="web1"}`'
is only the series of that host, and
'`system_load_1m{hostname=~"web.*"}`'
the ones of the hosts whose name matches a regular expression.
The name with its matchers is a
*selector*,
see
*Selectors*.

The database can have many samples of a series between a step and the next
one, or none, and the query needs one value in every step.
The selector reduces the samples to that value, it
*consolidates*
them, and if nothing else is said the value is the last sample.
The brackets after a selector say how it is done, with a
*consolidation function*
and a
*range*,
the time before every step whose samples are used:

> samples    x   x   x   x   x   x   x   x   x   x   x
>                  (------ range ------]
> time     --------+-------------------+-------------->
>                step                 step

'`system_load_1m[max(5m)]`'
is, in every step, the maximum of the samples of the 5 minutes before it,
and
'`system_load_1m[avg(1h)]`'
the average of the last hour.
This is also how a counter is used:
'`system_interface_rx_bytes_total`'
is the number of bytes received since the system started, and with the
function
**rate**
it is the number of bytes received per second during the range.

> system_interface_rx_bytes_total[rate(5m)]
> 
> system_interface_rx_bytes_total{hostname="db1",interface="eth0"}   1000
> system_interface_rx_bytes_total{hostname="web1",interface="eth0"}   100
> system_interface_rx_bytes_total{hostname="web1",interface="eth1"}    10

The value of an expression is a set of series, a
*vector*,
that can be the argument of a function.
The
*aggregation functions*
reduce the series of a vector to fewer series: all of them to one, or with
**on**
one for every group of series that have the same values in some labels, see
*Aggregation functions*.
The result of the sum of the interfaces of every host has only the label of
the host, and it has no name: it is not that metric any more.

> sum on (hostname) (system_interface_rx_bytes_total[rate(5m)])
> 
> {hostname="db1"}    1000
> {hostname="web1"}    110

The operators do arithmetic with the vectors.
With a number the operation is done with every value:
'`system_memory_free_bytes / 1024 ^ 2`'
is the free memory in megabytes.
Between two vectors it is done between the series of both sides that have
the same labels, the ones that
*match*,
see
*Matching of series*:

> system_load_1m / system_cpu_count
> 
> {hostname="db1"}    1.125
> {hostname="web1"}   0.5

A comparison is not true or false, it is a filter: the result has only the
values for which the comparison is true.
This is how the condition of an alert is written, a query whose result is
empty when nothing is wrong:

> system_load_1m / system_cpu_count > 1
> 
> {hostname="db1"}    1.125

A series does not have a value in every step: there can be no samples in the
range, the comparison can be false, or the series of the other side of an
operator can be missing.
The language never gives a value to these steps, they are not a zero, see
*Steps without value*.

The section
*EXAMPLES*
has more queries, from the simple ones to the ones that use all the above.

## Data model

A
*series*
is a sequence of samples identified by the name of a metric and a set of
labels, for example
'`system_cpu_usage_seconds_total{hostname="web1",cpu="0",state="user"}`'.
The name of the metric is also a label, with the name
'`__name__`'.

A query is evaluated in a sequence of
*steps*:
the times from the start to the end of the query, one every step interval.
A query for only one time has one step.

A time is a timestamp: the time since the epoch, the start of the year 1970
in UTC, with a precision of milliseconds.
In the language it is written as a number of seconds, that can have a
fraction.
The times are positive: there is nothing before the epoch, and the elements
of an expression have no value when they are evaluated before it, for example
with a big
**offset**,
see
*Expressions in another time*.

The value of every expression is a
*vector*:
a set of series that have, for every step, one value or no value.
There is no other numeric type: a number is a vector with one series without
labels that has that number in all the steps.
The strings are only used as arguments of some functions, the result of a
query is always a vector.

A step without value is not a zero.
The operations do not have a result in the steps where one of their operands
has no value, and a series without values in any step is not part of a
vector.
See
*Steps without value*.

A series is its name and its labels: a vector cannot have two series with the
same ones.
An expression that changes the labels, like
**label_set**()
or a projection of labels, can leave two series with the same name and
labels:

*	If they do not have a value in the same step they are pieces of one series,
	and they are joined in it.
	It is the case of a label that changes its value with the time, like a
	version: without that label there is only one series, with the values of
	both.

*	If they have a value in the same step they are two series.
	They are valid as the argument of a function that groups them, like an
	aggregation, and an error in the result of the query: the message says the
	series and the time of the first step where both have a value.

Then this error depends on the data: the same query is valid for the times
where only one of the series has a value, and it fails for the ones where
both have it, for example the step where the old and the new version of a
program were running at the same time.
An aggregation that says what to do with both values, like
'`max on (hostname) (vector)`',
is always valid.

## Lexical elements

The spaces and the new lines between the elements of a query are ignored.
A comment starts with
'`#`'
and ends at the end of the line.

The language is case sensitive.
The reserved words, the names of the functions and the names of the
consolidation functions are written in lower case, except the numbers
**NaN**
(not a number, see
*The value NaN*)
and
**Inf**
(infinite).

An identifier is a letter or an underscore followed by letters, digits,
underscores and colons.
The reserved words are
**and**, **at**, **bool**, **group_left**, **group_right**, **ignoring**, **offset**, **on**, **or**,
**unless**, **NaN**
and
**Inf**.
They cannot be used as the name of a metric, a metric with one of these
names is selected with a matcher of the label
'`__name__`',
but they are valid names of labels.
The name of a label has no colons: they are only valid in the name of a
metric.
The words
**start**
and
**end**
are not reserved: the start and the end of the query are the functions
**start**()
and
**end**().

A number is a decimal number with an optional fraction and exponent
('`10, '`0.5, '`.5, '`2.5e3`'`'`'`'),
a hexadecimal integer
('`0x1f`'),
or one of the reserved words
**NaN**
and
**Inf**,
written only like this:
'`inf`'
and
'`nan`'
are names of metrics.
The negative infinite is
'`-Inf`'.

A duration is a sequence of numbers followed by a unit, from the biggest
unit to the smallest one and with every unit only once:
'`30s, '`5m, '`1h30m, '`1.5h, '`.5m`'`'`'`'`'.
The units are
'`ms`'
(milliseconds),
'`s`'
(seconds),
'`m`'
(minutes),
'`h`'
(hours),
'`d`'
(days),
'`w`'
(weeks of 7 days) and
'`y`'
(years of 365 days).
Used as an expression a duration is its number of seconds:
'`5m`'
is the number 300, and
'`0.4ms`'
the number 0.0004, the same as is written without the unit.
In the places where a duration is expected, a number is a duration in
seconds.
The times of the database have a precision of milliseconds: a range, an
**offset**,
the time of
**at**
and a resolution are rounded to them, after their constant is calculated.
'`metric[3 * 0.5ms]`'
has a range of 2 milliseconds, and a range of
'`0.4ms`'
is an error: it is zero.
A duration that is a number in an expression is not rounded:
'`seconds_metric < 0.4ms`'
compares with 0.0004.

A string is written between double quotes, single quotes or backticks.
Between double or single quotes the backslash is an escape character
(\n, \t, \\, \" ...),
between backticks there are no escape characters.
A backslash followed by another character is kept as it is:
'`"web\.example"`'
is a regular expression with an escaped dot.

## Parameters of a query

Besides its text, a query has the following parameters, that are not part of
the language.
They are given by the interface used to send the query.

time

	The time of a query for only one time, or the start, the end and the step of
	a query with several steps.

consolidation

	The consolidation function of the selectors that do not have one, see
	*Selectors*.
	The default is
	**last**.
	The functions with a parameter,
	**quantile**
	and
	**predict_linear**,
	cannot be used here.

lookback

	The consolidation functions that measure a change, like
	**increase**
	and
	**rate**,
	need the value that the series had when their range starts: the last sample
	before the range.
	The lookback is how old that sample can be, at the start of the range, to be
	used, see
	*Selectors*.
	The default is the one configured in the database, 5 minutes if it was not
	changed.

sort

	The order of the series of the result.
	The value of an expression is a set of series, without order, and the
	language has no functions to sort.
	The order is
	'`value`',
	the value of the series in the last step of the query with the series
	without value in that step at the end, or
	'`on(label, ...)`',
	the values of these labels.
	Both can be followed by
	'`:desc`'
	for the reverse order.

## Selectors

A selector reads from the database the series that match, and reduces the
samples of every series to one value per step.

> metric{label="value", ...}[function(range)]

The name of the metric, the matchers and the brackets are optional, but a
selector must have a name or at least one matcher:
'`metric{}`'
is the same as
'`metric`'.
A comma after the last matcher is valid, as in
'`metric{label="value",}`',
and after the last label of the lists of
**on**
and
**ignoring**.
The brackets are part of the selector and they are written right after it:
before
**offset**
and
**at**,
and inside the parentheses if the selector is between them.
'`metric[5m] offset 1h`'
is valid,
'`metric offset 1h [5m]`'
and
'`(metric)[5m]`'
are errors.

A matcher compares the value of a label with a string:

**=**

	the value is equal to the string.

**!=**

	the value is not equal to the string.

**=~**

	the value matches the regular expression.

**!~**

	the value does not match the regular expression.

The regular expressions are POSIX extended regular expressions that must
match all the value:
'`state=~"user|system"`'
matches
'`user`'
but not
'`superuser`'.
A label that a series does not have is the same as a label with an empty
value:
'`device=""`'
matches the series without the label
'`device`',
and
'`device!=""`'
the series that have it.

A matcher can have a list of values between parentheses instead of one:
'`state=("user","system")`'
matches the series whose label is any of them.
With
**=**
and
**=~**
the matcher is true when any of the values matches, and with
**!=**
and
**!~**
when none of them does, they are their negation:
'`state!=("idle","iowait")`'
is the same as
'`state!="idle",state!="iowait"`'.
The values of
**=**
and
**!=**
are not regular expressions: the characters that are special in them, like
the dot of the name of a host, are not escaped, and the series are found
with the index of the database, without comparing the label of every one.
A list with one value is the matcher of that value, a comma after the last
value is valid, and an empty list is an error.
An empty string in the list is the series without the label:
'`device=("","sda")`'
matches the ones that do not have it and the ones of that device.

The matchers of a selector must all be true, also the ones of the same label:
there is no other way to say that any of several matchers is enough than the
list of values of one label.

A selector must have at least one matcher that does not match the empty
string, to not select by mistake all the series of the database.
A list of values matches it like one value does: with
**=**
or
**=~**
if any of the values matches it, and with
**!=**
or
**!~**
if none of them does.
The name of the metric before the braces is a matcher of the label
'`__name__`':
a selector with the name cannot also have matchers of this label, the
selector without the name can have several ones, as in
'`{__name__=~"system_.*",__name__!~".*_total"}`',
or one with the names of several metrics:
'`{__name__=("system_load_1m","system_load_5m")}`'.

The brackets say how the samples of a series are consolidated in one value
for every step: the samples of the range
(time - range, time),
without the first limit and with the last one, are the arguments of the
consolidation function.
The range is a duration, like
'`5m`',
or a number of seconds.
It can also be calculated, for example from the step of the query: it is a
constant, see
*Constants*.

*	Without function the consolidation function is the one given as parameter
	of the query, that is
	**last**
	if it was not changed.

*	Without range the range is the time between two evaluations of the selector:
	the step of the query, or the resolution inside a range of steps that has
	one, see
	*Ranges of steps*.
	Then every sample is used once.
	If the interval with which the samples of the series are stored is bigger,
	the range is that interval, to have a value in all the steps: the ranges of
	two steps are not one after the other, and a sample is used in several steps,
	see below.

*	Only a name is a function:
	'`metric[max]`'
	is the function
	**max**
	without range.

*	The range of a function is written between parentheses after it, like the
	argument of a call:
	'`metric[max(5m)]`'.

*	The functions
	**quantile**
	and
	**predict_linear**
	have a parameter, that is part of the function and is always written, between
	parentheses after the name:
	'`metric[quantile(0.9)]`'
	is the quantile without range, and
	'`metric[quantile(0.9)(5m)]`'
	with a range of 5 minutes.
	The parentheses after the name of the other functions are their range.

Then, with the default parameters and a step of one minute,
'`system_load_1m`'
is the same as
'`system_load_1m[last(1m)]`':
the last sample of every step.
All the samples are used by a query, whatever its step is, and a series
that is stored every minute has a value in all the steps of a query with a
step of 10 seconds.
A series has no value in the steps where no sample was stored in the range:
to use an older sample the range must be given, like in
'`system_load_1m[5m]`'.

In that query with a step of 10 seconds the range of the selector is the
minute of the series, and every sample is in the range of six steps.
It is what the functions whose result is a level or a rate need, like
**last**, **avg**, **min**, **max**
or
**rate**:
the value of the series in every step.
The result of the functions that count or add what is in the range,
**count**, **sum**, **increase**, **delta**, **changes**
and
**resets**,
is the one of the interval of the series, a minute, in every step, not the
one of the step: the same samples are counted in several steps, and the sum
of the steps is bigger than the real one.
'`metric[increase]`'
with a step of 30 seconds is the increase of a minute every 30 seconds.
With the range written the selector uses it, whatever the interval of the
series is:
'`metric[increase(30s)]`'
is the increase of every step, with a value only in the steps that have a
sample.
The interval is of every series: the series of a vector that are stored with
different intervals have different ranges.

The consolidation functions are:

**last**

	The last sample.

**avg**, **min**, **max**, **sum**

	The average, the minimum, the maximum and the sum of the samples.
	The minimum and the maximum are the ones of the samples that are not
	'`NaN`',
	that is only their result if all the samples are.

**count**

	The number of samples.

**stddev**, **stdvar**

	The population standard deviation and variance of the samples.

**mad**

	The median absolute deviation of the samples.
	The samples that are
	'`NaN`'
	are not used, like in
	**quantile**.

**quantile**(*q*)

	The quantile
	*q*,
	a constant from 0 to 1, of the samples: the value that the fraction
	*q*
	of the samples does not exceed.
	The quantile 0.5 is the median, and 90% of the samples are less than or
	equal to the quantile 0.9.
	It is calculated with linear interpolation between the two nearest samples.
	The samples that are
	'`NaN`'
	are not used, like in
	**min**
	and
	**max**:
	the quantile 0 is the minimum and the quantile 1 the maximum, and the result
	is only
	'`NaN`'
	if all the samples are.

**present**

	The value 1 if there is some sample.

**changes**

	The number of times that the value changes.

**resets**

	The number of resets of a counter: the times that
	**increase**
	takes a decrease of the value as a start from zero.

**increase**

	The increase of a counter in the range.

**rate**

	The increase of a counter per second: the increase divided by the time
	between the samples where it was measured, not by the range.

**irate**

	The increase per second between the last two samples.

**delta**

	The difference between the last sample and the value at the start of the
	range.

**idelta**

	The difference between the last two samples.

**deriv**

	The slope per second of the samples, calculated with a linear regression.

**predict_linear**(*seconds*)

	The value expected
	*seconds*
	later, calculated with a linear regression.
	The parameter can be a duration.

**timestamp**

	The time of the last sample, in seconds.

The functions
**increase**, **rate**, **delta**, **irate**, **idelta**, **changes**
and
**resets**
compare the samples of the range with the value that the series had when the
range starts: the last sample before the range, if at the start of the range
it is less old than the lookback of the query.
It is the sample that a selector with a range of the lookback returns at that
time: like the first limit of a range, a sample that is exactly the lookback
old is not used.
The results are then exact: the increase of two consecutive ranges is the
increase of both, and a range with only one sample has a result.
After a gap in the series of the lookback or longer the first sample of the
range is used instead, and the change during the gap is not counted: a range
with only that sample has no value.
With a counter, a decrease of the value is a reset and the counter is
supposed to start again from zero.
A small decrease, of less than an eighth of the previous value, is a partial
reset: the counter lost a part of its value, like the sum of the counters of
several processes when one of them starts again, and it continues from the
new value.
The decrease is not counted, it is not a reset for
**resets**,
and the increase after it is counted from the lower value: the increase of
the samples 100, 99, 101 is 2.
The samples that are stored out of order are not the reason of a decrease:
a sample older than the last one of its series is not stored, and of two
samples with the same time the last one is kept.

The time of
**rate**
is the one from the sample used as the value at the start of the range to
the last sample of the range, the time where the increase happened: it is
the slope between samples that exist, nothing is extrapolated to the limits
of the range.
When the samples cover all the range it is the same as the increase
divided by the range, but
'`metric[rate(5m)]`'
is not
'`metric[increase(5m)] / 5m`'
in the other cases:

*	At the start of a series, or after a gap of the lookback or longer, the rate
	is the one of the time that has samples, and it is not reduced by the part of
	the range without them.

*	A series that stops keeps the rate between its last samples, without
	decreasing, until the last sample leaves the range: then it has no value.
	In the sum of the rates of several series, the ones that stopped count with
	all their rate during that time.

*	With only one sample in the range the rate is the one between that sample
	and the one before it, whatever the range is: the same as
	**irate**.

## Arithmetic operators

The arithmetic operators are
**+**
(addition),
**-**
(subtraction),
*****
(multiplication),
**/**
(division),
**%**
(modulo) and
**^**
(power).

The operators, from the highest to the lowest precedence, are:

1.	**offset**, **at**
2.	**^**
3.	*****, **/**, **%**
	and the unary
	**+**
	and
	**-**
4.	**+**, **-**
5.	**==**, **!=**, **<**, **<=**, **>**, **>=**
6.	**and**, **unless**
7.	**or**

The operators with the same precedence are evaluated from left to right,
except
**^**,
that is evaluated from right to left:
'`2 ^ 3 ^ 2`'
is 2 ^ 9.
The sign has less precedence than the power:
'`-2 ^ 2`'
is -4.

An operation between two vectors is done between the series of the left side
and the series of the right side that match, see
*Matching of series*,
in the steps where both have a value.

## Comparison operators

The comparison operators are
**==**, **!=**, **<**, **<=**, **>**
and
**>=**.

A comparison is a filter: its result is the samples for which the comparison
is true, there is no value in the steps where it is false.
The samples returned are always the ones of the left operand, with its name,
and the right operand is only the condition:
'`system_load_1m > 4`'
returns the loads that are greater than 4, and
'`4 < system_load_1m`'
returns a 4 for every one of these series.
The labels of the result are the ones of the series with more labels, see
*Matching of series*.

With the modifier
**bool**
after the operator, the result is instead 1 where the comparison is true and
0 where it is false, without the name of the metric.

## Set operators

The set operators combine the series of two vectors by the samples that they
have, without doing any operation with their values:

*a* **and** *b*

	The samples of
	*a*
	in the steps where a series of
	*b*
	that matches has a sample.

*a* **unless** *b*

	The samples of
	*a*
	in the steps where no series of
	*b*
	that matches has a sample.

*a* **or** *b*

	The samples of
	*a*,
	and the samples of
	*b*
	in the steps where no series of
	*a*
	that matches has a sample.

The series of the result are the ones of the operands, with their names and
labels.
A series of
*b*
with the name and the labels of a series of
*a*
is the same series: the result of
**or**
has only one, with the samples of both.

The series are matched like in the other operators, see
*Matching of series*:
without modifier a series without labels, like a number or an aggregation
without labels, matches all the series of the other side.
Then the order of the operands of
**or**
matters:

'`metric or 0`'

	The series of the metric, and 0 only in the steps where none of them has a
	sample.

'`0 or metric`'

	Only 0: it has a sample in all the steps and it matches all the series of
	the metric, that are never added.

'`sum(metric) or metric`'

	Only the sum, in the steps where it has a value.

To have the series of both sides, the one without labels needs a label that
the other ones do not have, or the labels of the matching are given with
**on**:
'`label_set(sum(metric), "hostname", "all") or metric`'
has the sum as one more series, and
'`total or on (hostname) metric`'
the series of two metrics when the ones of
*total*
do not have the label.

## Matching of series

The operators and the functions of two vectors combine the series of one
vector with the series of the other one that
*match*.

Without modifier, two series match when one of them has all the labels of the
other one, with the same values: one contains the other.

*	Two series with the same labels match.

*	A series without labels, like a number, the time or the result of an
	aggregation without labels, is contained in every series: it is applied to
	all the series of the other vector.

*	A series with less labels, like the result of an aggregation on some labels,
	matches all the series that have its labels.

*	Two series where each one has a label that the other one does not have do
	not match.

The result has the labels of the series that contains the other one.
Several series can contain the same series, but a series cannot contain more
than one series of the other vector: that is an error.
Two series with the same labels contain each other: any of the sides, but
not both, can have several series with the labels of one series of the
other side, that are series of different metrics.

The series with more labels gives them in any side: the result needs its
labels to have one series for every pair.
Then
'`system_load_1m * system_uname_info`'
and
'`system_uname_info * system_load_1m`'
have the same series, with the labels of
'`system_uname_info`'
and the values of the load.
The name of the result does not depend on the matching, see
*The name of the metric*.
To add the labels of another metric to a vector, without changing its name
or its values, there is the function
**label_copy**().

With a modifier after the operator, or after the name of the function, the
series match when they have the same values in some labels:

**on** (*labels*)

	in the labels of the list.

**ignoring** (*labels*)

	in all the labels but the ones of the list.

In this case every series of the left side, or of the first argument of the
function, is matched with the series of the right side with the same labels,
that must be only one.
Several series of the left side can be matched with the same one.
The result has the labels of the series of the left side.
With the modifier
**group_right**
after the list of labels, the sides are swapped: the right side is the one
that can have several series and the one that gives the labels to the result.
The modifier
**group_left**
says what is already done without it, that the left side is the one with
several series: it only makes it explicit.
Neither of them is followed by a list of labels: the labels of the series of
the other side are added to the result with the function
**label_copy**().

An expression that never has labels, like a number,
**time**()
or an aggregation without modifier, cannot be matched by them: it is an
error to use
**on**
with a list of labels, or
**ignoring**,
when only one of the two sides is an expression of this kind.
Without the modifier it is applied to all the series of the other side:
'`metric > 5`'
and
'`metric / sum(metric)`',
not
'`metric > on (host) 5`'.
With
**on**
and an empty list all the series match each other.

The name of the metric is never used to match two series, to be able to
combine different metrics, unless
'`__name__`'
is in the list of
**on**.
In the list of
**ignoring**
it would do nothing, and it is an error there:
'`a + ignoring (__name__) b`'
is not valid.
This is different in the aggregations and in the projections, where the name
is a label like the other ones also for
**ignoring**,
see
*Aggregation functions*
and
*Projection of labels*.

## Expressions in another time

An expression followed by
**offset**
and a duration is evaluated that duration before the time of every step.
The duration can be negative.
It is a number, a duration, a function of a constant or a constant between
parentheses, see
*Constants*,
with an optional sign:
'`metric offset -5m`',
'`metric offset range()`',
'`metric offset -(2 * 30m)`'.

An expression followed by
**at**
and a time is evaluated in that fixed time, the same for all the steps.
The time is written like the duration of
**offset**,
and it cannot be negative.
It is a number of seconds since the epoch, and a duration is its number of
seconds:
'`metric at 300`'
and
'`metric at 5m`'
are the same.
'`metric at start()`'
and
'`metric at end()`'
are the values at the start and at the end of the query, and
'`metric at (end() - 1h)`'
the value one hour before its end.

Both can be used after any expression, not only after a selector, and they
change the time for all the expression: its selectors and the function
**time**().
They have the highest precedence: in
'`a + b offset 1h`'
only
*b*
is moved, to move the addition it must be between parentheses.
The offsets are added, and an offset moves the fixed times of all the
**at**
in its expression, also the ones inside another
**at**:
the time of an
**at**
is its fixed time less all the offsets around it.
In
'`(a at 300 + b) at 600 offset 1m`'
the series of
*a*
are read at the time 240 and the ones of
*b*
at the time 540.

Every element of an expression, a selector, a number or a function without
arguments like
**time**(),
is evaluated in a time: the one of the step, or the fixed one of the nearest
**at**
around it, less all the offsets around it.
If that time is before the epoch the element has no value, whatever it is,
and the operations with it have no result:

*	'`5 offset 1h`'
	has no value in the steps of the first hour after the epoch.

*	The time of what is inside an
	**at**
	does not depend on the step:
	'`metric at 2h offset 1h`'
	is the metric at the time 3600 in all the steps, also in the ones of that
	first hour.

*	What is outside of the
	**at**
	is evaluated in the time of the step:
	'`(metric at 2h + 1) offset 1h`'
	has no value in the steps of the first hour, where the number does not have
	it, and
	'`(metric + 1) at 2h offset 1h`'
	has it in all of them.

*	An
	**at**
	whose time is before the epoch only removes the value of what is evaluated
	in its time: in
	'`(a at 600 + b) at 5 offset 1m`'
	the series of
	*a*
	are read at the time 540, but
	*b*
	has no value and the sum has no result.

## Aggregation functions

The aggregation functions reduce the series of a vector, for every step, to
one value for every group of series.

> function (vector)
> function on (label, ...) (vector)
> function ignoring (label, ...) (vector)

Without modifier all the series are one group, and the result is a series
without labels.
With
**on**
the groups are the series with the same values in the labels of the list,
and with
**ignoring**
the series with the same values in all the labels but the ones of the list.
The result has the labels of the groups.
Here the name of the metric is a label like the other ones: with
**ignoring**
the series of two metrics are in different groups, and the result has their
names, unless
'`__name__`'
is in the list.

**sum**(*v*), **avg**(*v*), **min**(*v*), **max**(*v*)

	The sum, the average, the minimum and the maximum of the values.
	The minimum and the maximum are the ones of the values that are not
	'`NaN`',
	that is only their result if all the values are.

**count**(*v*)

	The number of series with a value.

**group**(*v*)

	The value 1.

**stddev**(*v*), **stdvar**(*v*)

	The population standard deviation and variance of the values.

**quantile**(*v*, *q*)

	The quantile
	*q*,
	from 0 to 1, of the values: 0.5 is the median, see the consolidation
	function
	**quantile**
	in
	*Selectors*.
	The values that are
	'`NaN`'
	are not used, like in
	**min**()
	and
	**max**():
	the quantile 0 is the minimum and the quantile 1 the maximum, and the result
	is only
	'`NaN`'
	if all the values are.

**topk**(*v*, *k*), **bottomk**(*v*, *k*)

	The
	*k*
	series with the biggest, or the smallest, values of every group.
	The result are the series of the vector, with all their labels, and in a
	query with several steps the series selected can be different in every step.

**count_values**(*v*, *label*)

	The number of series that have every different value.
	The result has one series for every value, with the value in the label
	*label*,
	a string.
	It cannot be
	'`__name__`':
	a value is not the name of a metric.

The second argument of
**quantile**(),
**topk**()
and
**bottomk**()
must be a constant, see
*Constants*:
the quantile a number from 0 to 1, and
*k*
an integer greater than zero.
Another value is an error.

## Projection of labels

The function
**labels**()
with the modifier
**on**
or
**ignoring**
changes the labels of the series of a vector without changing their values:

**labels on** (*labels*) (*vector*)

	Only the labels of the list are kept.

**labels ignoring** (*labels*) (*vector*)

	The labels of the list are removed.

The name of the metric is the label
'`__name__`'.
The series are not grouped: the ones that have the same labels after it are
joined if they are pieces of one series, without a value in the same step, and
if not they are an error in the result of the query, but they can be the
argument of an aggregation function, see
*Data model*.

The modifiers
**on**
and
**ignoring**
are always the ones of the function or of the operator that is before them:
the groups of an aggregation, the matching of an operator or of a function of
two vectors, and the labels of
**labels**().
In
'`a + on (host) b`'
they match the series of
*a*
and
*b*
by the label, and in
'`a + labels on (host) (b)`'
they remove the other labels of
*b*.
The function needs its modifier, and
**labels**
is not a reserved word: without it and the parentheses it is the name of a
metric.

## Functions of a vector

These functions are applied to every value of the vector.

**abs**(*v*)

	The absolute value.

**ceil**(*v*), **floor**(*v*)

	The value rounded up or down to an integer.

**round**(*v*, *nearest*)

	The value rounded to the nearest multiple of
	*nearest*,
	a constant greater than zero that is 1 if it is not given.

**sgn**(*v*)

	The sign of the value: 1, 0 or -1.

**sqrt**(*v*), **exp**(*v*)

	The square root and the exponential.

**ln**(*v*), **log2**(*v*), **log10**(*v*)

	The natural, binary and decimal logarithms.

**sin**(*v*), **cos**(*v*), **tan**(*v*)

	The trigonometric functions, in radians.

**asin**(*v*), **acos**(*v*), **atan**(*v*)

	The inverse trigonometric functions.

**sinh**(*v*), **cosh**(*v*), **tanh**(*v*)

	The hyperbolic functions.

**asinh**(*v*), **acosh**(*v*), **atanh**(*v*)

	The inverse hyperbolic functions.

**deg**(*v*), **rad**(*v*)

	Radians converted to degrees, and degrees to radians.

The following functions take the value as a time in seconds since the epoch,
and return a part of its date in UTC.
The time of the steps is given by
**time**().
A time before the epoch is a negative number.
The result is
'`NaN`'
if the value is not a number or is farther than 2^53 milliseconds from the
epoch, the limit of the durations.

**year**(*v*), **month**(*v*)

	The year, and the month from 1 to 12.

**day_of_month**(*v*)

	The day of the month, from 1 to 31.

**day_of_week**(*v*)

	The day of the week, from 0, a Sunday, to 6.

**day_of_year**(*v*)

	The day of the year, from 1 to 366.

**days_in_month**(*v*)

	The number of days of the month, from 28 to 31.

**hour**(*v*), **minute**(*v*)

	The hour, from 0 to 23, and the minute, from 0 to 59.

The function
**absent**(*v*)
is not applied to every series: its result is only one series, with the
value 1 in the steps where the vector
*v*
has no series with a value, and no value in the other ones.
The vector can be any expression:
'`absent(metric{hostname="web1"})`'
is the steps where the selector has no samples,
'`absent(metric[5m])`'
the ones without samples in the last 5 minutes, and
'`absent(sum(metric))`'
the ones where the sum has no value.
The result does not have the name of a metric, its value is not a sample.
If the vector is a selector it has the labels of its
**=**
matchers with only one value, to know what is absent; with any other
expression it has no labels.
A selector followed by
**offset**,
**at**
or a range of steps is still a selector, they do not change its series:
'`absent(metric{hostname="web1"}[5m:])`'
has the label
'`hostname`'.
A function or an operator over a selector is another expression:
'`absent(metric{hostname="web1"} * 2)`'
has no labels.

Functions without arguments:

**time**()

	The time of every step, in seconds since the epoch.

**pi**()

	The number pi.

**start**(), **end**()

	The start and the end of the query, in seconds since the epoch: the same
	value in all the steps.
	They are the times of the first and of the last step of the query.
	The last step is the last one that is not after the end given to the query,
	that is later than
	**end**()
	if it is not a number of steps after the start, and the interface used to
	send the query can move the start and the end given to multiples of the step.
	In a query for only one time both are that time.

**range**()

	The length of the query in seconds, the same as
	'`end() - start()`':
	zero in a query for only one time.

**step**()

	The step of the query in seconds.
	Inside a range of steps it is still the step of the query, not its
	resolution.
	The range of a selector without range is the resolution there: inside
	'`[max(1h):30s]`'
	the selector
	'`metric[count]`'
	has a range of 30 seconds, and
	'`metric[count(step())]`'
	the step of the query.

**start**(),
**end**(),
**range**()
and
**step**()
are not changed by
**offset**
and
**at**.
With
**pi**()
they are also valid inside a constant, see
*Constants*.

Functions of two numbers:

**max_of**(*a*, *b*), **min_of**(*a*, *b*)

	The bigger and the smaller of the two numbers.
	A
	'`NaN`'
	is only the result if both are
	'`NaN`',
	like in the aggregations
	**max**()
	and
	**min**().

The arguments are numbers, not the series of a vector: expressions that
never have labels, like a constant,
**time**()
or an aggregation without labels, as in
'`max_of(sum(metric), 1)`'.
The result is a series without labels and without name, with a value in the
steps where both arguments have one.
To limit the values of the series of a vector there are
**clamp_min**()
and
**clamp_max**().
The two functions are also valid inside a constant, with two constants.

## Functions of two vectors

The series of the two arguments are matched like in an operator, see
*Matching of series*,
and the functions accept the modifiers
**on**
and
**ignoring**
after their name.

**clamp_max**(*v*, *max*)

	The value of
	*v*
	limited to the value of
	*max*:
	the smaller of both.

**clamp_min**(*v*, *min*)

	The value of
	*v*
	limited to the value of
	*min*:
	the bigger of both.

**clamp**(*v*, *min*, *max*)

	The same that
	**clamp_max**(*clamp_min(v, min)*, *max*).

**atan2**(*y*, *x*)

	The arc tangent of
	*y*/*x*,
	using the signs of both to find the quadrant.

**fill**(*v*, *w*)

	The series of
	*v*
	with the steps where they have no value filled with the value of the series
	of
	*w*
	that matches them.
	The series of
	*w*
	without a match are added to the result.
	See
	*Steps without value*.

**label_copy**(*v*, *w*)

	The series of
	*v*
	with the labels that they do not have of the series of
	*w*
	that matches them.
	The values and the name are not changed, and the series without a match are
	returned as they are.
	If the labels of the series of
	*w*
	change with the time, the result has one series for every set of labels.

The limits of the
**clamp**()
functions are vectors: they can be a number, that is applied to all the
series, or the series of another metric.
**clamp**()
has one modifier for its two limits: it is the one of the limit that has
labels, and a limit that never has them, like a number, is applied to all
the series without it.
'`clamp on (host) (v, min, 100)`'
is the same as
'`clamp_max(clamp_min on (host) (v, min), 100)`'.

A value that is
'`NaN`'
is not limited, it is still
'`NaN`',
and a limit that is
'`NaN`'
is not a limit: the result is
'`NaN`'
too.
This is different from
**max_of**()
and
**min_of**(),
that return the other number, see
*The value NaN*.

With a modifier the first argument of these functions is the one that can
have several series for one series of the other argument: there is no
**group_right**
in a function, the arguments are written in that order.
Their result is the first argument with its values limited: it has its name,
like the left operand of a comparison.
The name of the result of
**atan2**()
is the one of an arithmetic operator.

## Functions of labels

**label_set**(*v*, *label*, *value*)

	Set the label to the value in all the series.
	An empty value removes the label.

**label_replace**(*v*, *dst*, *replacement*, *src*, *regex*)

	Match the regular expression
	*regex*
	with the value of the label
	*src*,
	and if it matches set the label
	*dst*
	to
	*replacement*,
	where
	'`$1`',
	'`$2`',
	... are the groups of the regular expression and
	'`$0`'
	all the value.
	A group followed by a letter, a digit or an underscore is written
	'`${1}`',
	and a
	'`$`'
	is written
	'`$$`'.
	A reference to a group that the regular expression does not have is an
	error.

**label_join**(*v*, *dst*, *separator*, *src*, *...*)

	Set the label
	*dst*
	to the values of the labels
	*src*
	joined with the separator.
	At least one label
	*src*
	is needed.

The names of the labels and the values are strings.
The name of the metric is the label
'`__name__`':
these functions can change or remove it.
The new name must be a valid name of a metric, an identifier, or empty to
remove it: another value is an error, found when the query is checked in
**label_set**()
and when it is evaluated in
**label_replace**()
and
**label_join**(),
where it depends on the labels of every series.
To remove labels, or to keep only some of them, see
*Projection of labels*,
and to add the labels of another metric the function
**label_copy**().

## Ranges of steps

The brackets of a selector consolidate the samples of a series.
With a colon after what the brackets of a selector have, the function and
its range, they can follow any expression and they consolidate its values:

> expression[function(range):resolution]

The resolution is not an argument of the function: it is written after the
colon, outside of its parentheses.

The consolidation function is applied, for every step, to the values that
the expression has in the window
(time - range, time):
the same as a selector does with the samples of its range, but with the
result of an expression, that has no samples.

*	The expression is evaluated every
	*resolution*,
	in the times that are multiples of it: the result does not depend on the
	start or on the step of the query.
	'`sum(metric)[max(1h):1m]`'
	is the maximum of the sum in the last hour, with the sum calculated every
	minute.
	The selectors of the expression that have no range use the resolution as
	their range, not the step of the query: in
	'`sum(metric[rate])[max(1h):1m]`'
	the rate is the one of every minute.
	If the resolution is smaller than the interval of a series the range of its
	selector is that interval, and its samples are in several steps, see
	*Selectors*:
	with a series stored every minute
	'`metric[count(10m):30s]`'
	is 20, the steps with a value, and
	'`metric[increase][sum(10m):30s]`'
	is two times the increase of the 10 minutes.

*	Without resolution, with only the colon, the expression is evaluated in the
	steps of the query and in the ones before its start that are inside the
	window:
	'`sum(metric)[max(1h):]`'.
	The result depends then on the step of the query.

*	Without function the consolidation function is the default one of the query:
	'`sum(metric)[1h:]`'.

*	The functions with a parameter have it before the range, like in a selector:
	'`sum(metric)[quantile(0.9)(1h):1m]`'.

*	The range and the resolution are constants greater than zero, see
	*Constants*.
	The range can have
	**start**(),
	**end**(),
	**step**()
	and
	**range**(),
	like the one of a selector:
	'`sum(metric)[max(10 * step()):]`'
	is the maximum of the last ten steps of the query, whatever its step is.
	The resolution cannot have them: with a resolution the steps are its
	multiples, that do not depend on the query, and to use the steps of the query
	it is not written.

The colon is the difference between the samples and the steps, also after a
selector:
'`metric[count(5m)]`'
is the number of samples of the last 5 minutes, and
'`metric[count(5m):]`'
the number of steps of the query in that time where the metric has a value.
Brackets without colon are only valid right after a selector: after another
expression, or after a selector between parentheses or followed by
**offset**
or
**at**,
they are an error.

The brackets are of the expression that they follow, like
**offset**
and
**at**:
in
'`a + b[max(5m):]`'
they are the ones of
*b*,
for the sum they are written
'`(a + b)[max(5m):]`'.

## Constants

Some elements of the language are not data, they must have the same value in
all the steps: the range of a selector, an
**offset**,
the time of
**at**
and some arguments of functions, like the number of series of
**topk**().
They are
*constants*:
numbers and durations with the arithmetic operators, the signs and
parentheses.
A duration is its number of seconds,
'`2 * 1m`'
and
'`60 + 1m`'
are both 120.

A constant is written without parentheses where the syntax says where it
ends, and between parentheses where it would be taken as part of the
expression that follows:

range of a selector

	The constant until the end of the brackets,
	'`metric[2 * 1m]`',
	or between the parentheses after the consolidation function:
	'`metric[rate(2 * 1m)]`'.

parameter of a consolidation function

	Between parentheses after the name of the function, before the range:
	'`metric[quantile(1/2)(5m)]`'.

**offset** and **at**

	A number, a duration or a function of a constant, that say where they end,
	or a constant between parentheses:
	'`metric offset 1h`',
	'`metric offset range()`',
	'`metric at end()`',
	'`metric offset (2 * 30m)`',
	'`metric at (end() - 1h)`'.
	Without the parentheses
	'`metric offset 2 * 30m`'
	is the metric of 2 seconds before multiplied by 1800, and
	'`metric at end() - 1h`'
	the metric at the end of the query less 3600.
	The same is valid after both, with a sign before it.

argument of a function

	An expression with only numbers:
	'`topk(metric, 2 + 1)`'.

A constant can also have the functions without arguments whose value is the
same in all the steps:
**pi**(),
and the values of the query:

**start**(), **end**()

	the start and the end of the query, in seconds since the epoch: the times of
	its first and of its last step.

**range**()

	the length of the query in seconds, the same as
	'`end() - start()`'.

**step**()

	the step of the query in seconds.

'`metric[rate(range())]`'
is, in every step, the rate in a range of the length of the query that ends
in the step: in the last step it is the rate in all the time of the query,
and
'`metric[rate(range())] at end()`'
has that value in all the steps.
'`metric offset (range())`'
is the metric in the time of the same length before the query, and
'`metric[rate(4 * step())]`'
the rate in a range of four steps, whatever the step of the query is.

And the functions of two constants
**max_of**(*a*, *b*)
and
**min_of**(*a*, *b*),
the bigger and the smaller of them:
'`metric[rate(max_of(4 * step(), 1m))]`'
is the rate in four steps, but never in less than one minute.

In a query for only one time
**start**()
and
**end**()
are that time and
**range**()
is zero: it is a valid offset, the metric is not moved, but not a valid
range, and the query fails.
'`metric[rate(max_of(range(), 5m))]`'
is valid in both kinds of queries.
The function
**time**()
is not a constant, it has a different value in every step, and the other
functions are not constants either.

The value of a constant with
**start**(),
**end**(),
**step**()
or
**range**()
is only known when the query is evaluated: if it is not a valid range, offset
or time the query fails then, and not when it is checked.
They are valid in the range of a selector, in the range of a range of steps,
after
**offset**
and after
**at**:
'`sum(metric)[avg(4 * step()):]`'
is the average of the last four steps of the query.
They are not valid in the other constants, whose values are checked with the
query: the parameter of a consolidation function, the arguments of functions
that must be constants and the resolution of a range of steps, that says
which steps the range has and does not depend on the query.

## Histograms

A histogram is the distribution of some observations, like the durations of
the requests of a server.
It is stored as a metric with one series for every
*bucket*,
that has the label
'`le`'
(less or equal) with the upper limit of the bucket.
The value of the series is a counter of the observations that are less than
or equal to that limit: every bucket also counts the observations of the
buckets with a smaller limit, and the bucket
'`+Inf`'
counts all of them.
As the buckets are counters, they are consolidated with
**increase**
or
**rate**
to have the observations of a range, and not the ones since the program
started:

> http_request_duration_seconds_bucket[increase(5m)]
> 
> http_request_duration_seconds_bucket{le="0.1"}    4700
> http_request_duration_seconds_bucket{le="0.5"}    4950
> http_request_duration_seconds_bucket{le="1"}      4990
> http_request_duration_seconds_bucket{le="+Inf"}   5000

Of the 5000 requests of the last 5 minutes, 4700 took 0.1 seconds or less,
4950 took 0.5 seconds or less, and 10 took more than one second.
The function
**histogram_quantile**()
calculates from the buckets the value that a fraction of the observations
does not exceed, see the consolidation function
**quantile**
in
*Selectors*.
Here 99% of the requests took 0.5 seconds or less:

> histogram_quantile(http_request_duration_seconds_bucket[rate(5m)],
>                    0.99)
> 
> http_request_duration_seconds_bucket   0.5

The result is an estimate: the observations are not stored, only how many of
them are in every bucket.

**histogram_quantile**(*v*, *q*)

	The quantile
	*q*,
	a constant from 0 to 1, of the histograms of the vector.
	A histogram is the group of series with the same labels except
	'`le`',
	that has the upper limit of every bucket.
	The values are the cumulative counts of the buckets, and the quantile is
	calculated with a linear interpolation inside the bucket.
	The quantile 0 is the lower limit of the first bucket that has observations.

	The histograms are the groups of an aggregation with
	**ignoring (le)**,
	see
	*Aggregation functions*:
	the result has one series for every histogram, with its labels except
	'`le`'
	and with the name of the metric, that is a label like the other ones.
	Two metrics with the same labels are two histograms.

	The buckets of a histogram with the same limit are added, to be only one:
	the limit is a number that can be written in several ways, like
	'`1`'
	and
	'`1.0`'.
	Then the series of two histograms that have the same labels, for example
	after removing the label that makes them different with
	**labels**(),
	are one histogram with the sum of their buckets, the same as
	'`sum on (le) (vector)`'
	has.

## The name of the metric

The name of a metric is the label
'`__name__`'.
It is kept by the functions of a vector and by the operations with a number,
that change the values of a metric but not what it is: the result of
'`system_load_1m * 100`'
and of
'`100 * system_load_1m`'
has the name
'`system_load_1m`'.

The name of the result of an operation between two vectors does not depend
on the order of the operands, on their labels or on the modifiers
**on**, **ignoring**, **group_left**
and
**group_right**,
that only say how the series are matched and which labels the result has:

*	An arithmetic operator between two series with name, two metrics, is not any
	of them: the result has no name.
	'`system_load_1m / system_cpu_count`'
	and
	'`system_cpu_count / system_load_1m`'
	have the same series, without name.

*	When only one of the two series has a name the result keeps it.
	A number, the time, the result of an aggregation or of another operation
	between two metrics have no name, in any side.

*	A comparison is a filter and returns samples of its left operand, with its
	name, and with
	**bool**
	its result has no name.

*	**clamp_min**()
	and
	**clamp_max**()
	return their first argument, with its name.

Two metrics with the same labels are different series only by their name:
the result of an operation of both of them with a third metric has two
series with the same labels, that is an error in the result of a query but
not in the argument of a function that groups them, like
'`sum on (hostname) ({__name__=~"a|b"} * c)`'.
To do an operation with several metrics at the same time and to keep their
names, the name is removed from the other operand:
'`{__name__=~"a|b"} * labels ignoring (__name__) (c)`'.

An operation of several metrics with themselves, every series with the same
series of another time or of another expression, cannot be written like
this: the name is not used to match the series, a series of
*a*
matches the ones of
*a*
and of
*b*
with its labels, and the result of an arithmetic operator between two
metrics has no name.
The name is copied to a label in both operands with
**label_replace**():
it is then a label like the other ones, that matches the series and that is
in the result.

> label_replace({__name__=~"a|b"}, "metric", "$1", "__name__", "(.*)")
>   / label_replace({__name__=~"a|b"} offset 1d,
>                   "metric", "$1", "__name__", "(.*)")

The difference between the value of a series and an older one does not need
it: it is the consolidation function
**delta**,
that keeps the name, as in
'`{__name__=~"a|b"}[delta(1d)]`'.

**histogram_quantile**()
keeps the name of the metric of the buckets, like an aggregation with
**ignoring (le)**.

The name is removed like any other label: by an aggregation or a projection
that does not keep it, or with
**label_set**(),
that also sets it.

## Steps without value

A series has no value in the steps where there are no samples to
consolidate, or where an operation has no result.
This is different from a value of zero, and it is kept by the operations:
the sum of a value and no value is no value, and
'`count(vector)`'
has no value, not zero, when the vector has no series.

To give a value to these steps:

**fill**(*v*, *w*)

	Fill the steps without value of every series.
	With a number as
	*w*
	all the series are filled with it, and if there are no series the result is
	the number.
	A series without values in all the steps of the query is not in the vector,
	and it cannot be filled if
	*w*
	does not have a series for it.

*v* **or** *w*

	Add the series of
	*w*
	in the steps where
	*v*
	has no series that matches.
	The series of
	*v*
	are not changed: their steps without value are not filled.

*v***[last(***range***):]**

	Fill the steps without value with the last value of the series inside the
	range, see
	*Ranges of steps*.

**absent**(*v*)

	The value 1 in the steps where
	*v*
	has no series, see
	*Functions of a vector*.
	It is the same as
	'`1 unless *v*`',
	with the labels of the matchers of a selector, also when it is followed by
	**offset**,
	**at**
	or a range of steps.

## The value NaN

'`NaN`'
is the result of an operation that has no number as result, like
'`0 / 0`'
or the logarithm of a negative number, and it can also be the value of a
sample.
It is a value, not a step without value: the series has a sample in that
step.
**fill**()
does not replace it,
**absent**()
does not see the series as absent, and
**or**
does not add the series of its other side there.

What every operation does with it follows from what the operation is:

calculation

	The result of a calculation with a value that is not known is not known
	either: it is
	'`NaN`'.
	This is the case of the arithmetic operators, the functions of a vector, the
	aggregations
	**sum**(),
	**avg**(),
	**stddev**()
	and
	**stdvar**(),
	and the consolidation functions
	**sum**, **avg**, **stddev**, **stdvar**, **deriv**, **predict_linear**, **increase**
	and
	**rate**
	when one of the samples that they use is
	'`NaN`'.
	**clamp_min**(),
	**clamp_max**()
	and
	**clamp**()
	are here too: they limit a value, they do not choose one.

selection

	The operations that choose one of the values choose between the ones that
	are numbers, and their result is only
	'`NaN`'
	if all the values are.
	This is the case of
	**min**(),
	**max**()
	and
	**quantile**(),
	as aggregations and as consolidation functions, of
	**mad**,
	and of
	**max_of**()
	and
	**min_of**().
	**topk**()
	and
	**bottomk**()
	only return a series with
	'`NaN`'
	when the group has less than
	*k*
	series with a number.

comparison

	A comparison with
	'`NaN`'
	is false, also
	'`NaN == NaN`':
	only
	**!=**
	is true.
	Then a filter with another operator never returns the samples that are
	'`NaN`',
	and one with
	**!=**
	returns all of them:
	'`vector == vector`'
	removes them and
	'`vector != vector`'
	returns only them.

count

	It is a value to count:
	**count**()
	counts the series,
	**count**
	the samples and
	**count_values**()
	has a series with the value
	'`NaN`'
	in its label.
	For
	**changes**
	a
	'`NaN`'
	after a number, or a number after it, is a change, and a
	'`NaN`'
	after another one is not.

The functions that only use some samples of the range, like
**last**, **delta**
and
**idelta**,
are
'`NaN`'
when one of those samples is.

## Limits

A duration cannot be longer than 2^53 milliseconds, about 285000 years,
and the time of
**at**
cannot be later than that after the epoch.
A number that does not fit in a double precision floating point number is
an error, the infinite is written
'`Inf`'.
A query cannot have more than 4096 bytes, its expression more than 256
nested levels, a function more than 64 arguments, and its evaluation more
than 1000000 steps or more than 4000000
values, series by steps, in memory at the same time.
The evaluation of a query cannot take more than 30 seconds, if another time
was not configured in the database: the values in memory limit the memory of
a query, not its work, that is the steps by the samples or the steps of the
range of every one of them.
The memory that an operator needs to match the series of its operands, the
state of the groups of an aggregation and the points of a range of steps,
with the copy of them that quantile and mad sort, are
counted with the values, as the values that fit in them.
A level is an operand of an operator or an argument of a function: a chain
of left associative operators, like
'`a + b - c + d`',
is one level however long it is, while each operator of a chain of
'`^`',
that is right associative, and each unary operator adds one.

# EXAMPLES

The free memory of the hosts whose name starts with
'`web`':

> system_memory_free_bytes{hostname=~"web.*"}

The used space of the filesystems that are not temporary, in gigabytes:

> system_df_used_bytes{fstype!~"tmpfs|devtmpfs"} / 1024 ^ 3

The part of the time, from 0 to 1, that every CPU was not idle in the last 5
minutes:

> 1 - system_cpu_usage_seconds_total{state="idle"}[rate(5m)]

The bytes received per second by every host, in all its interfaces:

> sum on (hostname) (system_interface_rx_bytes_total[rate(5m)])

The maximum load of every host in every step of the query, instead of the
last value: the function is applied to the samples of every step.

> system_load_1m[max]

The part of the CPU time of every host in every state.
The total of every host has only the label
'`hostname`',
and it matches all the series of that host:

> system_cpu_usage_seconds_total[rate(5m)]
>   / sum on (hostname) (system_cpu_usage_seconds_total[rate(5m)])

The load of the hosts per CPU.
The two metrics have the same labels:

> system_load_1m / system_cpu_count

The filesystems with less than 10% of free space.
The sum of the two metrics has no name, and the result is the fraction of
free space with the name of the metric that is divided:

> system_df_free_bytes
>   / (system_df_free_bytes + system_df_used_bytes) < 0.1

The 3 filesystems with more used space of every host:

> topk on (hostname) (system_df_used_bytes, 3)

The hosts with a load higher than the number of their CPUs and less than 512
megabytes of available memory.
The second condition is only checked, its values are not in the result:

> system_load_5m > system_cpu_count
>   and system_memory_available_bytes < 512 * 1024 ^ 2

The increase of the used space of every filesystem since yesterday:

> system_df_used_bytes - system_df_used_bytes offset 1d

The used memory of all the hosts compared with the one of a week ago.
The offset is of all the expression between parentheses:

> sum(system_memory_used_bytes)
>   / (sum(system_memory_used_bytes) offset 1w)

The used and the free space of every filesystem divided by the ones of
yesterday, the two metrics in one query.
The name of a metric is not used to match the series: it is copied to the
label
'`metric`',
with the values
'`used`'
and
'`free`',
in both operands:

> label_replace({__name__=~"system_df_(used|free)_bytes"},
>               "metric", "$1", "__name__", "system_df_(.*)_bytes")
>   / label_replace({__name__=~"system_df_(used|free)_bytes"} offset 1d,
>                   "metric", "$1", "__name__", "system_df_(.*)_bytes")

The change of the used space of every filesystem since the start of the
query:

> system_df_used_bytes - system_df_used_bytes at start()

The days until every filesystem is full, if it continues to grow like in the
last 6 hours:

> system_df_free_bytes
>   / (system_df_used_bytes[deriv(6h)] > 0) / 86400

The average of the last 15 minutes of the received bytes per second of all
the interfaces.
The range of steps, with the colon, is applied to the result of an
expression, evaluated here every minute:

> sum(system_interface_rx_bytes_total[rate(1m)])[avg(15m):1m]

The received bytes per second of every interface, with 0 in the steps
without samples:

> fill(system_interface_rx_bytes_total[rate(1m)], 0)

The series of a metric that have no samples in the last 2 minutes, with the
seconds since their last sample:

> time() - system_uptime_seconds[timestamp(1h)] > 120

An alert when a host does not send a metric:

> absent(system_uptime_seconds{hostname="web1"}[5m])

The load of every host with the version of its kernel as a label.
The series of
'`system_uname_info`'
have the label
'`hostname`'
and the ones that describe the system:

> label_copy(system_load_1m,
>            labels on (hostname, release) (system_uname_info))

The used memory limited to a value for every host, taken from another
metric with the same labels, and to a fixed value:

> clamp_max(system_memory_used_bytes, system_memory_total_bytes)
> clamp_max(system_memory_used_bytes, 64 * 1024 ^ 3)

The used space of the filesystems without the name of the metric and the
label of the device:

> labels ignoring (__name__, device) (system_df_used_bytes)

The hour of the day, in UTC, of every step:

> hour(time())

# DIAGNOSTICS

A query is checked before it is evaluated: its syntax, the number and the
type of the arguments of the functions, the arguments that must be constants,
the names of the labels given as strings, the regular expressions and the
selectors.
A constant with a value that is not valid, like a quantile that is not
between 0 and 1, is also an error and not a result.
The error has a message and the position in the query, with the first and
the last line and column, of the element that is wrong.

Other errors are found when the query is evaluated, like two series with the
same name and labels in the result, a series that matches more than one
series in an operation, or a query that exceeds the limits.

# SEE ALSO

ncollectd(1),
ncollectd.conf(5),
regex(7)

