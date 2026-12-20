NCOLLECTD-EXPR(5) - File Formats Manual

# NAME

**ncollectd-expr** - expression syntax of ncollectd

# SYNOPSIS

	expr        = number | string | "true" | "false"
	            | reference
	            | list
	            | "(" expr ")"
	            | ( "!" | "-" | "~" ) expr
	            | expr operator expr
	            | expr ( "=~" | "!~" ) string
	            | expr "?" expr ":" expr ;
	
	operator    = "||" | "&&" | "??"
	            | "==" | "!=" | "<" | "<=" | ">" | ">=" | "in"
	            | "+" | "-" | "*" | "/" | "%"
	            | "&" | "|" | "^" | "<<" | ">>" ;
	
	reference   = ( variable | call ) { "[" expr "]" | "." property } ;
	
	list        = "[" [ expr { "," expr } ] "]" ;
	
	call        = function0 "(" ")"
	            | function1 "(" expr ")"
	            | function2 "(" expr "," expr ")"
	            | aggregate "(" expr [ "," variable "=>" expr ] ")"
	            | ( "max" | "min" ) "(" expr "," expr { "," expr } ")" ;
	
	function0   = "random" | "time" ;
	function1   = "abs" | "ceil" | "floor" | "round" | "trunc"
	            | "exp" | "expm1" | "log" | "log2" | "log10" | "log1p"
	            | "sqrt" | "cbrt"
	            | "sin" | "cos" | "tan" | "asin" | "acos" | "atan"
	            | "sinh" | "cosh" | "tanh" | "asinh" | "acosh" | "atanh"
	            | "isnan" | "isinf" | "isnormal" | "defined" ;
	function2   = "pow" | "hypot" | "atan2"
	            | "contains" | "startswith" | "endswith" | "iequals" | "incidr" ;
	aggregate   = "any" | "all" | "count" | "sum" | "avg" | "max" | "min"
	            | "filter" ;
	
	variable    = ? an identifier that is not true, false or in ? ;
	property    = identifier ;
	identifier  = ( letter | "_" ) { letter | digit | "_" } ;
	
	number      = decimal [ multiplier ] | hexadecimal | octal | binary
	            | duration | constant ;
	decimal     = ( integer [ "." { digit } ] | "." digits )
	              [ ( "e" | "E" ) [ "+" | "-" ] digits ] ;
	integer     = "0" | nonzero { digit } ;
	multiplier  = "k" | "M" | "G" | "T" | "Ki" | "Mi" | "Gi" | "Ti" ;
	hexadecimal = "0" ( "x" | "X" ) hexdigit { hexdigit } ;
	octal       = "0" { octdigit } ;
	binary      = "0" ( "b" | "B" ) ( "0" | "1" ) { "0" | "1" } ;
	duration    = digits [ "." { digit } ] unit { digits [ "." { digit } ] unit } ;
	unit        = "ms" | "s" | "m" | "h" | "d" | "w" | "y" ;
	digits      = digit { digit } ;
	constant    = "1_pi" | "2_pi" | "2_sqrtpi" ;
	
	string      = "'" { character } "'" | '"' { character } '"' ;
	
	letter      = ? a letter from A to Z or from a to z ? ;
	digit       = ? a digit from 0 to 9 ? ;
	nonzero     = ? a digit from 1 to 9 ? ;
	octdigit    = ? a digit from 0 to 7 ? ;
	hexdigit    = ? a digit, or a letter from A to F or from a to f ? ;
	character   = ? any character except a new line, see Strings ? ;

# DESCRIPTION

Some plugins have options whose value is an expression, that is evaluated with
the data that the plugin has read.
The expression is used to decide, for example, if a file is counted or if a
response is valid.

This page describes the syntax, which is common to all of them.
The variables that can be used in the expression depend on the option, and are
described in the page of each plugin.

The grammar of the
*SYNOPSIS*
does not include the precedence of the operators, see
*Operators*.
There can be blanks and new lines between the elements of an expression, but not
inside a number or an identifier.

An expression is checked when the configuration is read: a syntax error, an
invalid regular expression, the name of an unknown variable, function or
property, or a wrong type, are configuration errors.

In the configuration file the expression is a string, so it has to be quoted.
It is easier to write the strings of the expression with single quotes:

	validate "response.answer[0].name == 'example.com'"

The escape sequences of the configuration strings are replaced before the
expression is read, see
ncollectd.conf(5):
**&#92;&#92;** is a single backslash, and **&#92;"** a double quote.
In a regular expression **\[.]** is a simple way to match a dot without using
backslashes.

## Types

**number**

> An integer of 64 bits with sign, or a double-precision floating point number.
> The result of an operation with integers is also an integer if it can be
> represented, otherwise it is a floating point number: **6 / 2** is **3** and
> **7 / 2** is **3.5**.

**string**

> A sequence of characters.

**boolean**

> **true** or **false**.

**object**

> A group of values, each one is a *property* of the object.

**array**

> A list of values of any type.

**undefined**

> Data that does not exist.

The objects are always provided by the plugin.
The arrays can also be written in the expression, see
*Variables, objects and arrays*.

## Numbers

**Decimal**

> **10**, **1.5**, **.5** or **1e3**.

**Hexadecimal, octal and binary**

> **0x1f**, **0755** and **0b101**.
> Note that a number that begins with zero is octal.

**Sizes**

> A decimal number followed by a multiplier, like **64Ki** or **1.5G**:
> **k**, **M**, **G** and **T** are powers of 1000;
> **Ki**, **Mi**, **Gi** and **Ti** are powers of 1024.

**Durations**

> One or more numbers with a unit, like **90s** or **1h30m**.
> The value is the number of seconds.
> The units are **ms** (millisecond), **s** (second), **m** (minute),
> **h** (hour), **d** (day), **w** (week) and **y** (year of 365 days).

**Constants**

> **1\_pi** is 1/pi, **2\_pi** is 2/pi and **2\_sqrtpi** is 2/sqrt(pi).
> The other ones are variables that are always defined:

> > **NAN**   not a number  
> > **e**     e  
> > **log2e** log2(e)  
> > **log10e** log10(e)  
> > **ln2**   log(2)  
> > **ln10**  log(10)  
> > **pi**    pi  
> > **pi\_2**  pi/2  
> > **pi\_4**  pi/4  
> > **sqrt2** sqrt(2)  
> > **sqrt1\_2** sqrt(1/2)

## Strings

A string is enclosed in single or double quotes, and can not contain a new line.

With **single quotes** the backslash is an ordinary character, except in
**&#92;'**, that is a single quote.
This is the best option for the regular expressions.

With **double quotes** the following sequences are replaced:
**&#92;a**, **&#92;b**, **&#92;f**, **&#92;n**, **&#92;r**, **&#92;t** and **&#92;v**
have the same meaning as in C, and a backslash followed by any other character
is that character.

## Variables, objects and arrays

The name of a variable is a sequence of letters, digits and underscores that
does not begin with a digit.
Only **true**, **false** and **in** are reserved.
A variable can have the name of a function, and one with the name of a constant
hides it.

*object*.*property*

> The value of a property of the object.

*array*\[*index*]

> An element of the array.
> The *index* is any expression whose result is a number, and the first
> element is **0**.
> The result is undefined if *index* is not an integer or the array does not
> have that element.

*array*.**length**

> The number of elements of the array.

*string*.**length**

> The length of the string, in bytes.

**\[**&zwnj;*expr*, ...**]**

> An array with the values of the expressions, like **\['a', 'b']**.

They can be combined: this is the **ttl** of the last element of an array:

	response.answer[response.answer.length - 1].ttl

## Operators

From the highest to the lowest precedence, the operators in the same line have
the same one:

	! - ~                       logical not, change of sign, bitwise not  
	<< >>                       bitwise shift  
	& | ^                       bitwise and, or, exclusive or  
	* / %                       multiplication, division, remainder  
	+ -                         addition, subtraction  
	??                          default value  
	== != < <= > >= in =~ !~    comparison, regular expression match  
	&&                          logical and  
	||                          logical or  
	? :                         conditional

Note that, unlike in C, the **bitwise operators with two operands have more**
precedence than the arithmetic and comparison operators:
**mode & 0111 != 0** is **(mode & 0111) != 0**, and **1 + 2 &lt;&lt; 3** is
**1 + (2 &lt;&lt; 3)**.
The parentheses can be used to change the order.

**Arithmetic operators**

> The operands are converted to numbers.
> There is no string concatenation.
> The result of a division by zero is **NAN**.

**Bitwise operators**

> The operands are converted to integers of 64 bits with sign.
> The result is **NAN** if a number does not fit, or if the number of bits of a
> shift is negative.
> The shift to the right keeps the sign.

**Logical operators**

> The operands are converted to booleans, and the result is a boolean.
> The second operand is only evaluated if it is needed.

**Comparison operators**

> Two strings are compared byte by byte.
> A number and a string are compared as numbers.
> If one of the operands is a boolean, the other one is converted to boolean;
> in this case the only valid strings are **'true'** and **'false'**.
> When a string can not be converted, it is different from the other operand and
> any other comparison is false.

> A literal string that can not be converted is a configuration error, because the
> result would be always the same: **type == 'MX'** is an error if **type** is a
> number.

> The comparisons can not be chained: **1 &lt; x &lt; 5** is a syntax error, and has to
> be written as **1 &lt; x && x &lt; 5**.

*expr* **in** *array*

> True if one of the elements of the array is equal to *expr*:

> > type in \['f', 'l']

*expr* **=&#126;** *string*

> True if *expr*, converted to string, matches the POSIX extended regular
> expression, see
> regex(7).
> The regular expression has to be a literal string, and can match any part of
> *expr*: use **^** and **$** to match all of it.

*expr* **!&#126;** *string*

> True if *expr* does not match the regular expression.

*expr1* **??** *expr2*

> *expr1* if it is not undefined, otherwise *expr2*.

*condition* **?** *expr1* **:** *expr2*

> *expr1* if the condition is true, otherwise *expr2*.

## Conversions

A value is converted to **boolean** with these rules:

*	A number is true if it is not **0** nor **NAN**.
*	A string is true if it is not empty.

When it is converted to **number**, **true** is **1** and **false** is
**0**, and a string that is not a number is **NAN**.
If it is a literal string, it is a configuration error.

An object or an array can not be converted: it is a configuration error to use
them as a condition, as an operand, or as the result of the expression.
To check if an array has elements use its **length**.

## Undefined values

The value of data that does not exist is undefined: an element after the end of
an array, or a property that this object does not have.
It is similar to **NULL** in SQL: the result of an operation with an undefined
value is also undefined, because it can not be known.

*	This includes all the comparisons, **!=** and **!&#126;** too, and the logical
	not.
*	**false && undefined** is **false** and **true || undefined** is
	**true**, as the result does not depend on the undefined value.
*	In the conditional operator, and as the result of the whole expression, an
	undefined condition is not fulfilled.

So a condition is never fulfilled because the data does not exist: with an empty
array, neither **answer\[0].ttl == 60** nor **!(answer\[0].ttl == 60)** are
fulfilled.

To check if a value exists use **defined**(*expr*), and to use another
value instead, the operator **??**:

	!defined(answer[0]) || answer[0].ttl > 60
	(answer[0].ttl ?? 0) > 60

## Functions of arrays

These functions evaluate an expression for each element of an array:

	function(array, name => expr)

*name* is a variable with the value of the element, that can only be used
in *expr*.
All the other variables can also be used, except one with the same name.

With only one argument, *function*(*array*), the value used is the
element itself.
The elements for which the value is undefined are ignored.

**any**(*array*, *name* =&gt; *expr*)

> True if *expr* is true for at least one of the elements, otherwise false.
> With an empty array it is **false**.

**all**(*array*, *name* =&gt; *expr*)

> True if *expr* is true for all the elements, false if it is false for one of
> them.
> With an empty array, or if there are no defined values, it is undefined, so the
> condition is not fulfilled when there is no data.
> If the array can be empty, check also the length:

> > response.answer.length == 0 || all(response.answer, r =&gt; r.ttl &gt; 60)

**count**(*array*, *name* =&gt; *expr*)

> The number of elements for which *expr* is true.

**sum**(*array*, *name* =&gt; *expr*)

> The sum of the values of *expr*.
> With an empty array it is **0**.

**avg**(*array*, *name* =&gt; *expr*)

> The average of the values of *expr*, undefined if there are none.

**max**(*array*, *name* =&gt; *expr*), **min**(*array*, *name* =&gt; *expr*)

> The greatest and the lowest of the values of *expr*, undefined if there are
> none.

**max**(*x*, *y*, ...), **min**(*x*, *y*, ...)

> The greatest and the lowest of the arguments.
> In this case the result is undefined if one of them is undefined.

**filter**(*array*, *name* =&gt; *expr*)

> An array with the elements for which *expr* is true, in the same order.
> It can be used like any other array:

> > avg(filter(response.answer, r =&gt; r.type == A), r =&gt; r.ttl)
> > filter(response.answer, r =&gt; r.type == A)\[0].a.address
> > filter(response.answer, r =&gt; r.ttl &lt; 60).length == 0

> An array is not a condition: to check if there is one of these elements use
> **any**.

**any** and **all** stop at the first element that decides the result.
If the array is undefined the result is also undefined.
The result of **max** and **min** is **NAN** if one of the values is
**NAN**.

The functions can be nested:

	all(response.question, q => any(response.answer, r => r.name == q.name))

## String functions

The arguments are converted to strings.

**contains**(*string*, *substring*)

> True if *substring* is in any part of *string*.

**startswith**(*string*, *prefix*), **endswith**(*string*, *suffix*)

> True if *string* begins, or ends, with the other string.

**iequals**(*string1*, *string2*)

> True if the strings are equal, ignoring the case of the letters.

## Network functions

**incidr**(*address*, *network*)

> True if the IPv4 or IPv6 *address* belongs to the *network*, that is an
> address followed by the length of the prefix, like **'192.0.2.0/24'** or
> **'2001:db8::/32'**.
> Without the length it is only that address.

> It is false if one is an IPv4 address and the other an IPv6 one, and undefined if
> they are not valid.
> A literal *network* that is not valid is a configuration error.

> To check several networks:

> > any(\['10.0.0.0/8', '192.168.0.0/16'], n =&gt; incidr(address, n))

## Mathematical functions

The arguments are converted to numbers.
The functions with the same name as one of the C library are described in its
manual page.

**abs**(*x*)

> Absolute value.

**ceil**(*x*), **floor**(*x*), **round**(*x*), **trunc**(*x*)

> Round to an integer: up, down, to the nearest and towards zero.

**exp**(*x*), **expm1**(*x*)

> Exponential, and exponential minus 1.

**log**(*x*), **log2**(*x*), **log10**(*x*), **log1p**(*x*)

> Natural, base 2 and base 10 logarithm, and natural logarithm of 1 +
> *x*.

**pow**(*x*, *y*)

> *x* raised to the power of *y*.

**sqrt**(*x*), **cbrt**(*x*)

> Square and cube root.

**hypot**(*x*, *y*)

> Square root of *x*\*&zwnj;*x* + *y*\*&zwnj;*y*.

**sin**(*x*), **cos**(*x*), **tan**(*x*), **asin**(*x*), **acos**(*x*), **atan**(*x*), **atan2**(*y*, *x*)

> Trigonometric functions, in radians.

**sinh**(*x*), **cosh**(*x*), **tanh**(*x*), **asinh**(*x*), **acosh**(*x*), **atanh**(*x*)

> Hyperbolic functions.

**isnan**(*x*)

> True if *x* is **NAN** or a string that can not be converted to a number.

**isinf**(*x*)

> True if *x* is infinite.

**isnormal**(*x*)

> True if *x* is not zero, subnormal, infinite nor **NAN**.

## Other functions

**defined**(*expr*)

> False if *expr* is undefined, otherwise true.

**random**()

> A random integer between 0 and 2^31 - 1.

**time**()

> The current time, in seconds since the Epoch.

# EXAMPLES

Count the files bigger than 10 megabytes that have not been modified in a week,
with the **filecount** plugin:

	expr "size > 10M && now - mtime > 1w"

Files that can be executed by anybody, or whose name ends in **.sh** or
**.py**:

	expr "mode & 0111 != 0 || name =~ '[.](sh|py)$'"

Check that one of the addresses of a DNS response is the expected one, with the
**dns** plugin:

	validate "any(response.answer, r => r.a.address == '192.0.2.1')"

The order of the records does not matter.
In the records of other types **r.a** is undefined, so they are ignored.

Check that there are addresses and all of them are in a network, or in a list:

	validate "all(response.answer, r => incidr(r.a.address, '192.0.2.0/24'))"
	validate "all(response.answer, r => r.a.address in ['192.0.2.1', '192.0.2.2'])"

Check that the name of the first mail server is the expected one, without regard
to the case:

	validate "iequals(response.answer[0].mx.mailserver, 'mail.example.com')"

At least two mail servers, and the average **ttl** greater than 5 minutes:

	validate "count(response.answer, r => r.type == MX) >= 2 &&
	          avg(response.answer, r => r.ttl) > 5m"

# SEE ALSO

ncollectd(1),
ncollectd-dns(5),
ncollectd-filecount(5),
ncollectd.conf(5),
regex(7)

