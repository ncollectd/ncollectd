NCOLLECTD-DNS(5) - File Formats Manual

# NAME

**ncollectd-dns** - Documentation of ncollectd's dns plugin

# SYNOPSIS

	load-plugin dns
	plugin dns {
	    instance instance {
	        server server
	        domain domain
	        udp-port port
	        tcp-port port
	        use-vc true|false
	        use-tcp true|false
	        primary true|false
	        ignore-truncated true|false
	        recurse true|false
	        search true|false
	        aliases true|false
	        edns true|false
	        edns-size size
	        resolvconf-path path-to-resolv.conf
	        timeout seconds
	        tries tries
	        ndots ndots
	        rotate true|false
	        label key value
	        interval [duration] [delay duration] [offset duration] [jitter duration] [normalize true|false] [align-timestamp true|false]
	        query query {
	            class IN|CHAOS|HS|ANY
	            type A|AAAA|NS|MX|...
	            convert-ptr true|false
	            convert-ptr-bit-string true|false
	            label key value
	            validate expression
	        }
	        filter {
	            ...
	        }
	    }
	}

# DESCRIPTION

The **dns** plugin generate metrics with dns queries.

The following options are accepted within each **instance** block:

**server** *server*

> The servers to contact, instead of the servers specified in resolv.conf
> or the local named.

**domain** *domain*

> The domains to search, instead of the domains specified in resolv.conf
> or the domain derived from the kernel hostname variable.
> Only used when **search** is true.

**udp-port** *port*

> The port to use for queries over UDP.
> The default value is 53, the standard name service port.

**tcp-port** *port*

> The port to use for queries over TCP.
> The default value is 53, the standard name service port.

**use-vc** *true|false*

**use-tcp** *true|false*

> Always use TCP queries (the "virtual circuit") instead of UDP queries.
> Normally, TCP is only used if a UDP query yields a truncated result.

**primary** *true|false*

> Only query the first server in the list of servers to query.

**ignore-truncated** *true|false*

> If a truncated response to a UDP query is received, do not fall back to TCP;
> simply continue on with the truncated response.

**recurse** *true|false*

> If false do not set the "recursion desired" bit on outgoing queries,
> so that the name server being contacted will not try to fetch the answer
> from other servers if it doesn't know the answer locally.
> Default is true.

**search** *true|false*

> If true resolve the query names like the system resolver does, using the
> search domains (see **domain** and **ndots**) and the HOSTALIASES environment
> variable (see **aliases**).
> If false the query names are sent as they are.
> Default is false.

**aliases** *true|false*

> If false do not honor the HOSTALIASES environment variable, which normally
> specifies a file of hostname translations.
> Only used when **search** is true.
> Default is true.

**edns** *true|false*

> Include an EDNS pseudo-resource record (RFC 2671) in generated requests.
> Default is true.

**edns-size** *size*

> The message size to be advertised in EDNS.

**resolvconf-path** *path-to-resolv.conf*

> The path to use for reading the resolv.conf file.
> The default is /etc/resolv.conf

**timeout** *seconds*

> The number of seconds (with a resolution of milliseconds) each name server is
> given to respond to a query on the first try.
> (After the first try, the timeout algorithm becomes more complicated,
> but scales linearly with the value of timeout.)
> The default is five seconds.

**tries** *tries*

> The number of tries the resolver will try contacting each name server before
> giving up.
> The default is four tries.

**ndots** *ndots*

> The number of dots which must be present in a domain name for it to be
> queried for "as is" prior to querying for it with the default domain
> extensions appended.
> The default value is 1 unless set otherwise by resolv.conf or the RES\_OPTIONS
> environment variable.
> Only used when **search** is true.

**rotate** *true|false*

> If true perform round-robin selection of the nameservers configured for
> each resolution, if false always use the list of nameservers in the same order.

**label** *key* *value*

> Append the label *key*=*value* to the submitting metrics.
> Can appear multiple time in the **instance** block.

**interval** [*duration*] [**delay** *duration*] [**offset** *duration*] [**jitter** *duration*] [**normalize** *true|false*] [**align-timestamp** *true|false*]

> Sets the interval in which the values will be collected from this
> instance.
> By default the global **interval** setting will be used.
> What is not set is inherited, see the description of **interval** in
> ncollectd.conf(5).

**query** *query*

> **class** *IN|CHAOS|HS|ANY*

> > IN CHAOS HS ANY

> **type** *A|AAAA|NS|MX|...*

> > A NS MD MF CNAME SOA MB MG MR NULL WKS PTR HINFO MINFO MX TXT RP AFSDB X25
> > ISDN RT NSAP NSAP\_PTR SIG KEY PX GPOS AAAA LOC SRV AXFR MAILB MAILA NAPTR
> > DS SSHFP RRSIG NSEC DNSKEY CAA URI ANY

> **convert-ptr** *true|false*

> > For PTR queries of class IN, convert an IPv4 or IPv6 address into the
> > reverse lookup name (in-addr.arpa or ip6.arpa).
> > Other names are queried as is.
> > Default is true.

> **convert-ptr-bit-string** *true|false*

> > Like **convert-ptr** but use the RFC 2673 bit-string notation for IPv6
> > addresses.
> > Default is false.

> **label** *key* *value*

> **validate** *expression*

> > Validate the response of the query with an expression, the result is in the
> > metric **dns\_query\_validation**: 1 if the expression is true, otherwise 0.
> > The syntax is described in
> > ncollectd-expr(5).

> > For example, to check that one of the addresses is the expected one:

> > > validate "any(response.answer, r =&gt; r.a.address == '192.0.2.1')"

> > The expression is evaluated when there is a response, even if its code is an
> > error like **NXDOMAIN**.
> > Without a response, or if it can not be parsed, the result is 0.
> > If **search** is true and the response has no records, or its code is
> > **NXDOMAIN** or **SERVFAIL**, only
> > **response.rcode**, **response.rtime** and **response.answer**, that is
> > empty, are known: the rest of the response is undefined.
> > In this case the codes greater than 15, like **BADVERS**, can not be detected.

> > The data of the response is in the object **response**:

> > **response.id**

> > > Number.
> > > Identifier of the query.

> > **response.flags**

> > > Object with the flags of the header:

> > > **qr**

> > > > Boolean.
> > > > It is a response.

> > > **aa**

> > > > Boolean.
> > > > The answer is authoritative.

> > > **tc**

> > > > Boolean.
> > > > The response is truncated.

> > > **rd**

> > > > Boolean.
> > > > Recursion was requested.

> > > **ra**

> > > > Boolean.
> > > > The server supports recursion.

> > > **ad**

> > > > Boolean.
> > > > The server has verified the data with DNSSEC.
> > > > Many servers only set it if the query asks for it, and this plugin does not.

> > > **cd**

> > > > Boolean.
> > > > The verification with DNSSEC is disabled.

> > **response.rtime**

> > > Number.
> > > Time elapsed until the response was received, in seconds.

> > **response.rcode**

> > > Number.
> > > Response code, like **NOERROR** or **NXDOMAIN**.

> > **response.opcode**

> > > Number.
> > > Operation code, like **QUERY**.

> > **response.question**

> > > Array of objects with the questions:

> > > **name**

> > > > String.
> > > > Domain name.

> > > **type**

> > > > Number.
> > > > Type of the record, like **A** or **MX**.

> > > **class**

> > > > Number.
> > > > Class of the record, like **IN**.

> > **response.answer**

> > **response.authority**

> > **response.additional**

> > > Arrays of objects with the records of each section, see below.
> > > With EDNS there is an **OPT** record in **response.additional**, whose
> > > **ttl** is not a time.
> > > To ignore it use **filter(response.additional, r =&gt; r.type != OPT)**.

> > All the records have these properties:

> > **name**

> > > String.
> > > Domain name of the record.

> > **type**

> > > Number.
> > > Type of the record, like **A** or **MX**.

> > **class**

> > > Number.
> > > Class of the record, like **IN**.

> > **ttl**

> > > Number.
> > > Time to live, in seconds.

> > The data of the record is in an object with the name of the type in lower case.
> > It is undefined in the records of any other type: **r.mx.priority** is
> > undefined if **r** is not an **MX** record.
> > There is no data for the types that are not in this list:

> > **a**, **aaaa**

> > > Address:

> > > **address**

> > > > String.
> > > > IPv4 or IPv6 address, can be used with **incidr**.

> > **cname**, **mb**, **md**, **mf**, **mg**, **mr**, **ns**, **ptr**

> > > Domain name:

> > > **name**

> > > > String.
> > > > Domain name that the record points to.

> > **caa**

> > > Certification authority authorization:

> > > **flags**

> > > > Number.
> > > > Flags, 128 is critical.

> > > **tag**

> > > > String.
> > > > Name of the property, like **issue**.

> > > **value**

> > > > String.
> > > > Value of the property.

> > **hinfo**

> > > Host information:

> > > **hardware**

> > > > String.
> > > > Type of the hardware.

> > > **os**

> > > > String.
> > > > Operating system.

> > **minfo**

> > > Mailbox information:

> > > **mailbox**

> > > > String.
> > > > Mailbox of the responsible.

> > > **error\_mailbox**

> > > > String.
> > > > Mailbox that receives the errors.

> > **mx**

> > > Mail server:

> > > **priority**

> > > > Number.
> > > > The lowest is the preferred one.

> > > **mailserver**

> > > > String.
> > > > Domain name of the server.

> > **naptr**

> > > Naming authority pointer:

> > > **order**

> > > > Number.
> > > > Order in which the records are processed.

> > > **preference**

> > > > Number.
> > > > Preference between the records with the same order.

> > > **flags**

> > > > String.
> > > > Flags, like **S** or **U**.

> > > **service**

> > > > String.
> > > > Service parameters.

> > > **regex**

> > > > String.
> > > > Substitution expression.

> > > **replacement**

> > > > String.
> > > > Next domain name to query.

> > **soa**

> > > Start of authority:

> > > **master**

> > > > String.
> > > > Domain name of the primary server.

> > > **responsible**

> > > > String.
> > > > Mailbox of the responsible, as a domain name.

> > > **serial**

> > > > Number.
> > > > Serial number of the zone.

> > > **refresh\_interval**

> > > > Number.
> > > > Refresh interval, in seconds.

> > > **retry\_interval**

> > > > Number.
> > > > Retry interval, in seconds.

> > > **expire**

> > > > Number.
> > > > Expiration time, in seconds.

> > > **negative\_caching\_ttl**

> > > > Number.
> > > > Time to live of the negative responses, in seconds.

> > **srv**

> > > Location of a service:

> > > **priority**

> > > > Number.
> > > > The lowest is the preferred one.

> > > **weight**

> > > > Number.
> > > > Weight between the records with the same priority.

> > > **port**

> > > > Number.
> > > > Port of the service.

> > > **target**

> > > > String.
> > > > Domain name of the server.

> > **txt**

> > > Text:

> > > **data**

> > > > String.
> > > > Text of the record.
> > > > If it has several strings, they are concatenated.

> > **uri**

> > > Uniform resource identifier:

> > > **priority**

> > > > Number.
> > > > The lowest is the preferred one.

> > > **weight**

> > > > Number.
> > > > Weight between the records with the same priority.

> > > **target**

> > > > String.
> > > > The URI.

> > The domain names do not have a dot at the end.
> > The comparisons are case sensitive, use **iequals** to ignore the case.

> > The types, the classes and the codes are numbers, and these variables have their
> > values.
> > They are written without quotes: **r.type == MX**.

> > **Types**

> > > A, NS, MD, MF, CNAME, SOA, MB, MG, MR, NULL, WKS, PTR, HINFO, MINFO, MX, TXT,
> > > RP, AFSDB, X25, ISDN, RT, NSAP, NSAP\_PTR, SIG, KEY, PX, GPOS, AAAA, LOC, NXT,
> > > EID, NIMLOC, SRV, ATMA, AXFR, MAILB, MAILA, NAPTR, KX, CERT, A6, DNAME, SINK,
> > > OPT, APL, DS, SSHFP, RRSIG, NSEC, DNSKEY, TKEY, TSIG, IXFR, CAA, URI, ANY.

> > **Classes**

> > > IN, CHAOS, HS, NONE, ANY.

> > **Operation codes**

> > > QUERY, IQUERY, STATUS, NOTIFY, UPDATE, UPDATEA, UPDATED, UPDATEDA, UPDATEM,
> > > UPDATEMA, ZONEINIT, ZONEREF.

> > **Response codes**

> > > NOERROR, FORMERR, SERVFAIL, NXDOMAIN, NOTIMP, REFUSED, YXDOMAIN, YXRRSET,
> > > NXRRSET, NOTAUTH, NOTZONE, DSOTYPENI, BADVERS, BADSIG, BADKEY, BADTIME,
> > > BADMODE, BADNAME, BADALG, BADTRUNC, BADCOOKIE.

> > Any other type can be compared with its number, like **r.type == 65**.

> > More examples:

> > > \# All the addresses are in a network.
> > > validate "all(response.answer, r =&gt; incidr(r.a.address, '192.0.2.0/24'))"
> > > \# There are at least two mail servers.
> > > validate "count(response.answer, r =&gt; r.type == MX) &gt;= 2"
> > > \# The name does not exist.
> > > validate "response.rcode == NXDOMAIN"
> > > \# There is an SPF record.
> > > validate "any(response.answer, r =&gt; startswith(r.txt.data, 'v=spf1 '))"
> > > \# An authoritative answer in less than 100 milliseconds.
> > > validate "response.flags.aa && response.rtime &lt; 100ms"

**filter**

> Configure a filter to modify or drop the metrics.
> See **FILTER CONFIGURATION** in
> ncollectd.conf(5).

# SEE ALSO

ncollectd(1),
ncollectd-expr(5),
ncollectd.conf(5)
