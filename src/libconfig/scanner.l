/* SPDX-License-Identifier: GPL-2.0-only OR MIT                  */
/* SPDX-FileCopyrightText: Copyright (C) 2007  Florian Forster   */
/* SPDX-FileCopyrightText: Copyright (C) 2008  Sebastian Harl    */
/* SPDX-FileContributor: Florian Forster <octo at collectd.org>  */
/* SPDX-FileContributor: Sebastian Harl <sh at tokkee.org>       */

%{
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wnull-dereference"

#include <stdlib.h>
#include <string.h>
#include "libconfig/config.h"
#include "libconfig/aux_types.h"
#include "libconfig/parser.h"
#include "libutils/common.h"
#include "libutils/duration.h"
#include "libutils/size.h"

static void ml_append (yyscan_t yyscanner, char *string);

#define YYSTYPE    CONFIG_YYSTYPE
#define YYLTYPE    CONFIG_YYLTYPE

#ifdef yyterminate
# undef yyterminate
#endif
#define yyterminate() \
    do { free (yyextra->ml_buffer); yyextra->ml_buffer = NULL; \
         yyextra->ml_pos = 0; yyextra->ml_len = 0; \
        return YY_NULL; } while (0)

#define YY_USER_ACTION yylloc->first_line = yylloc->last_line = yylineno;
%}

%option bison-bridge
%option bison-locations
%option noyywrap
%option noinput
%option nostdinit
%option never-interactive
%option reentrant
%option yylineno
%option extra-type="config_yy_extra_t *"
%option prefix="config_yy"

%x DQUOTED_ML
%x SQUOTED_ML
%x HEREDOC_ML

WHITE_SPACE [\ \t\b]
NON_WHITE_SPACE [^\ \t\b]
EOL (\r\n|\n)
REGEX ([^/\r\n]+|\\.)*
HEREDOC_STRING ([^']|'([^']|'[^']))*
DQUOTED_STRING ([^\\"]+|\\.)*
SQUOTED_STRING ([^']+|\\.)*
UNQUOTED_STRING [A-Za-z][0-9A-Za-z_-]*
HEX_NUMBER 0[xX][0-9a-fA-F]+
OCT_NUMBER 0[0-7]+
DEC_NUMBER [\+\-]?[0-9]+
FLOAT_NUMBER [\+\-]?([0-9]*\.[0-9]+([eE][\+\-]?[0-9]+)?|[0-9]+[eE][\+\-]?[0-9]+)
NUMBER ({FLOAT_NUMBER}|{HEX_NUMBER}|{DEC_NUMBER})
DURATION_UNIT (ms|s|m|h|d|w|y)
DURATION [\+\-]?(([0-9]+(\.[0-9]*)?|\.[0-9]+){DURATION_UNIT})+
SIZE_UNIT (?i:[kmgt]?b|[kmgt]ib)
SIZE [\+\-]?([0-9]+(\.[0-9]*)?|\.[0-9]+)([eE][\+\-]?[0-9]+)?{SIZE_UNIT}
BOOL_TRUE (true|yes|on)
BOOL_FALSE (false|no|off)
COMMENT #.*
PORT (6(5(5(3[0-5]|[0-2][0-9])|[0-4][0-9][0-9])|[0-4][0-9][0-9][0-9])|[1-5][0-9][0-9][0-9][0-9]|[1-9][0-9]?[0-9]?[0-9]?)

IP_BYTE (2(5[0-5]|[0-4][0-9])|1[0-9][0-9]|[1-9]?[0-9])
IPV4_ADDR {IP_BYTE}\.{IP_BYTE}\.{IP_BYTE}\.{IP_BYTE}(:{PORT})?

/* IPv6 address according to http://www.ietf.org/rfc/rfc2373.txt
 * This supports embedded IPv4 addresses as well but does not strictly check
 * for the right prefix (::0:<v4> or ::FFFF:<v4>) because there are too many
 * ways to correctly represent the zero bytes. It's up to the user to check
 * for valid addresses. */
HEX16 ([0-9A-Fa-f]{1,4})
V6_PART ({HEX16}:{HEX16}|{IPV4_ADDR})
IPV6_BASE ({HEX16}:){6}{V6_PART}|::({HEX16}:){5}{V6_PART}|({HEX16})?::({HEX16}:){4}{V6_PART}|(({HEX16}:){0,1}{HEX16})?::({HEX16}:){3}{V6_PART}|(({HEX16}:){0,2}{HEX16})?::({HEX16}:){2}{V6_PART}|(({HEX16}:){0,3}{HEX16})?::{HEX16}:{V6_PART}|(({HEX16}:){0,4}{HEX16})?::{V6_PART}|(({HEX16}:){0,5}{HEX16})?::{HEX16}|(({HEX16}:){0,6}{HEX16})?::
IPV6_ADDR ({IPV6_BASE})|(\[{IPV6_BASE}\](:{PORT})?)

/* Every value ends with a delimiter: a white space, the end of the line, a brace,
 * a comment or the backslash of a continued line. */
NO_DELIM [^\ \t\b\r\n\{\}#\\]
/* All the text up to the next delimiter. */
WORD [^\ \t\b\r\n\{\}#\\"']{NO_DELIM}*

%%
{WHITE_SPACE}       |
{COMMENT}           {/* ignore */ }

\\{EOL}             { /* continue line */ }

{EOL}               { return (EOL); }
<<EOF>>             {
    if (yyextra->eof == 0) {
        yyextra->eof = 1;
        return (EOL);
    } else {
        yyterminate();
    }
}

"{"                 {
    if (yyextra->openbrac == 0) {
        yyextra->openbrac = 1;
        unput('{');
        return (OPENBRAC);
    } else {
        yyextra->openbrac = 0;
        return (EOL);
    }
}

"}"                 {
    if (yyextra->closebrac == 0) {
        yyextra->closebrac = 1;
        unput('}');
        return (EOL);
    } else if (yyextra->closebrac == 1) {
        yyextra->closebrac = 2;
        unput('}');
        return (CLOSEBRAC);
    } else {
        yyextra->closebrac = 0;
        return (EOL);
    }
}

{BOOL_TRUE}         { yylval->boolean = 1; return (BTRUE); }
{BOOL_FALSE}        { yylval->boolean = 0; return (BFALSE); }

{IPV4_ADDR}         { yylval->string = yytext; return (UNQUOTED_STRING); }
{IPV6_ADDR}         { yylval->string = yytext; return (UNQUOTED_STRING); }

{DURATION}          {
    /* A duration like 5m or 1h30m, in seconds. */
    const char *str = yytext;
    double sign = 1.0;
    if ((*str == '+') || (*str == '-')) {
        if (*str == '-')
            sign = -1.0;
        str++;
    }
    double seconds = 0.0;
    if (duration_parse_seconds(str, &seconds) != 0)
        return (INVALID_DURATION);
    yylval->number = sign * seconds;
    return (DURATION);
}

{SIZE}              {
    /* A size like 10MiB, in bytes. */
    const char *str = yytext;
    double sign = 1.0;
    if ((*str == '+') || (*str == '-')) {
        if (*str == '-')
            sign = -1.0;
        str++;
    }
    double bytes = 0.0;
    if (size_parse_bytes(str, &bytes) != 0)
        return (INVALID_SIZE);
    yylval->number = sign * bytes;
    return (SIZE);
}

{OCT_NUMBER}        { yylval->number = (double)strtoll (yytext, NULL, 8); return (NUMBER); }
{NUMBER}            { yylval->number = strtod (yytext, NULL); return (NUMBER); }

"/"{REGEX}"/"       { yylval->string = yytext; return (REGEX); }
{UNQUOTED_STRING}   { yylval->string = yytext; return (UNQUOTED_STRING); }

    /* This must be after all the rules of the unquoted values. The longest match
     * wins, and the first rule if the length is the same: a valid value matches
     * its own rule and only what is not valid as a whole, like 3com, 1h30 or
     * /var/log, gets here instead of being split in several values. */
{WORD}              { return (INVALID_VALUE); }
"/"{REGEX}"/"{NO_DELIM}+ { return (TRAILING_TEXT); }

\"{DQUOTED_STRING}\" { yylval->string = yytext; return (DQUOTED_STRING); }
\"{DQUOTED_STRING}\"{NO_DELIM}+ { return (TRAILING_TEXT); }

\"{DQUOTED_STRING}\\{EOL} {
    size_t len = strlen (yytext);

    yyextra->ml_pos = 0;

    /* remove "\\<EOL>" */
    if (yytext[len - 2] == '\r')
        len -= 3;
    else
        len -= 2;
    yytext[len] = '\0';

    ml_append (yyscanner, yytext);
    BEGIN (DQUOTED_ML);
}

<DQUOTED_ML>^{WHITE_SPACE}+ { /* remove leading white-space */ }

<DQUOTED_ML>{NON_WHITE_SPACE}{DQUOTED_STRING}\\{EOL} {
    size_t len = strlen (yytext);

    /* remove "\\<EOL>" */
    if (yytext[len - 2] == '\r')
        len -= 3;
    else
        len -= 2;
    yytext[len] = '\0';

    ml_append(yyscanner, yytext);
}

<DQUOTED_ML>{NON_WHITE_SPACE}{DQUOTED_STRING}\"{NO_DELIM}+ {
    BEGIN (INITIAL);
    return (TRAILING_TEXT);
}

<DQUOTED_ML>{NON_WHITE_SPACE}{DQUOTED_STRING}\" {
    ml_append(yyscanner, yytext);
    yylval->string = yyextra->ml_buffer;

    BEGIN (INITIAL);
    return (DQUOTED_STRING);
}

"'"{SQUOTED_STRING}"'" {
    yylval->string = yytext;
    return (SQUOTED_STRING);
}

"'"{SQUOTED_STRING}\\{EOL} {
    size_t len = strlen (yytext);

    yyextra->ml_pos = 0;

    /* remove "\\<EOL>" */
    if (yytext[len - 2] == '\r')
        len -= 3;
    else
        len -= 2;
    yytext[len] = '\0';

    ml_append (yyscanner, yytext);
    BEGIN (SQUOTED_ML);
}

<SQUOTED_ML>^{WHITE_SPACE}+ { /* remove leading white-space */ }

<SQUOTED_ML>{NON_WHITE_SPACE}{SQUOTED_STRING}\\{EOL} {
    size_t len = strlen (yytext);

    /* remove "\\<EOL>" */
    if (yytext[len - 2] == '\r')
        len -= 3;
    else
        len -= 2;
    yytext[len] = '\0';

    ml_append(yyscanner, yytext);
}

<SQUOTED_ML>{NON_WHITE_SPACE}{SQUOTED_STRING}"'" {
    ml_append(yyscanner, yytext);
    yylval->string = yyextra->ml_buffer;

    BEGIN (INITIAL);
    return (SQUOTED_STRING);
}

"'''"{HEREDOC_STRING}"'''" {
    yylval->string = yytext;
    return (HEREDOC_STRING);
}

    /* After the here documents: they begin like an empty string. */
"'"{SQUOTED_STRING}"'"{NO_DELIM}+        { return (TRAILING_TEXT); }
"'''"{HEREDOC_STRING}"'''"{NO_DELIM}+    { return (TRAILING_TEXT); }

"'''"{HEREDOC_STRING}{EOL} {
    yyextra->ml_pos = 0;
    ml_append (yyscanner, yytext);
    BEGIN (HEREDOC_ML);
}

<HEREDOC_ML>{HEREDOC_STRING}{EOL} {
    ml_append(yyscanner, yytext);
}

<HEREDOC_ML>{HEREDOC_STRING}"'''" {
    ml_append(yyscanner, yytext);
    yylval->string = yyextra->ml_buffer;

    BEGIN (INITIAL);
    return (HEREDOC_STRING);
}

.  { return yytext[0]; }
%%
static void ml_append (yyscan_t yyscanner, char *string)
{
    config_yy_extra_t *extra = config_yyget_extra(yyscanner);
    size_t len = strlen (string);
    size_t ml_free = extra->ml_len - extra->ml_pos;

    if (ml_free <= len) {
        extra->ml_len += len - ml_free + 1;
        extra->ml_buffer = realloc (extra->ml_buffer, extra->ml_len);
        if (extra->ml_buffer == NULL)
            YY_FATAL_ERROR ("out of dynamic memory in ml_append");
        ml_free = extra->ml_len - extra->ml_pos;
    }

    int s = snprintf(extra->ml_buffer + extra->ml_pos, ml_free, "%s", string);
    if (s < 0 || (size_t)s >= ml_free)
        YY_FATAL_ERROR ("failed to write to multiline buffer");

    extra->ml_pos += s;
    return;
}

void config_scanner_ml_free(yyscan_t yyscanner)
{
    config_yy_extra_t *extra = config_yyget_extra(yyscanner);
    sfree(&extra->ml_buffer);
    extra->ml_pos = 0;
    extra->ml_len = 0;
}
