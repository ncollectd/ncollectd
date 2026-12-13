%{
// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <stdio.h>
#include <math.h>
#include <errno.h>
#include <stdint.h>

#pragma GCC diagnostic ignored "-Wnull-dereference"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"

#include "libmql/mql.h"
#include "libmql/node.h"
#include "libmql/util.h"
#include "libmql/parser.h"

#define YYSTYPE         MQL_YYSTYPE
#define YYLTYPE         MQL_YYLTYPE

/* The location of a token goes from its first character to its last one,
 * yyextra has the line and the column of the next character to read. */
#define YY_USER_ACTION                                    \
    do {                                                  \
        yylloc->first_line = yyextra->line;               \
        yylloc->first_column = yyextra->column;           \
        yylloc->last_line = yyextra->line;                \
        yylloc->last_column = yyextra->column;            \
        for (int i = 0; i < yyleng; i++) {                \
            yylloc->last_line = yyextra->line;            \
            yylloc->last_column = yyextra->column;        \
            if (yytext[i] == '\n') {                      \
                yyextra->line++;                          \
                yyextra->column = 1;                      \
            } else {                                      \
                yyextra->column++;                        \
            }                                             \
        }                                                 \
    } while (0);
%}

%option bison-bridge
%option bison-locations
%option noyywrap
%option noinput
%option nounput
%option nostdinit
%option never-interactive
%option reentrant
%option extra-type="mql_scanner_pos_t *"

%option prefix="mql_yy"

NUMBER       ([0-9]+\.?[0-9]*|\.[0-9]+)([eE][-+]?[0-9]+)?
HEX_NUMBER   0[xX][0-9a-fA-F]+
IDENTIFIER   [a-zA-Z_][a-zA-Z0-9_:]*
CONST_NAME   [a-zA-Z_][a-zA-Z0-9_]*
DURATION     (([0-9]+(\.[0-9]*)?|\.[0-9]+)(ms|s|m|h|d|w|y))+

/* Between brackets there are only constants and names of consolidation
   functions, never the name of a metric: there a colon is not part of a
   name, it is the one of the steps, [max(5m):1m]. */
%s BRACKETS
%%


offset            return OFFSET;
at                return AT;
on                return ON;
ignoring          return IGNORING;
group_right       return GROUP_RIGHT;
group_left        return GROUP_LEFT;
bool              return BOOL;

and               return AND;
or                return OR;
unless            return UNLESS;

NaN               return NUM_NAN;
Inf               return NUM_INF;

-            return SUB;
\+           return ADD;
\*           return MUL;
%            return MOD;
\/           return DIV;
==           return EQLC;
!=           return NEQ;
\<=          return LTE;
\<           return LSS;
\>=          return GTE;
\>           return GTR;
=~           return EQL_REGEX;
!~           return NEQ_REGEX;
\^           return POW;

\(           return LEFT_PAREN;
\)           return RIGHT_PAREN;
\{           return LEFT_BRACE;
\}           return RIGHT_BRACE;
\[           { BEGIN(BRACKETS); return LEFT_BRACKET; }
\]           { BEGIN(INITIAL); return RIGHT_BRACKET; }
,            return COMMA;
:            return COLON;
=            return EQL;

[ \t\r\n]+    { /* skip spaces */ }

#[^\n]*       { /* skip comments */ }

{DURATION}    {
                  int64_t duration = 0;
                  double seconds = 0.0;
                  int status = mql_parse_duration_seconds(yytext, &duration, &seconds);
                  if (status != 0) {
                      yyextra->error = status == ERANGE
                                     ? "invalid duration: it is too long"
                                     : "invalid duration: the units must go from the biggest "
                                       "to the smallest (y, w, d, h, m, s, ms), every one "
                                       "only once";
                      return INVALID;
                  }
                  yylval->duration.ms = (uint64_t)duration;
                  yylval->duration.seconds = seconds;
                  return DURATION;
              }

{HEX_NUMBER}  {
                  errno = 0;
                  unsigned long long number = strtoull(yytext, NULL, 16);
                  if (errno == ERANGE) {
                      yyextra->error = "invalid number: it is out of range";
                      return INVALID;
                  }
                  yylval->number = (double)number;
                  return NUMBER;
              }

{NUMBER}      {
                  /* An overflow is not an infinite, that is written Inf */
                  errno = 0;
                  yylval->number = strtod(yytext, NULL);
                  if ((errno == ERANGE) && isinf(yylval->number)) {
                      yyextra->error = "invalid number: it is out of range";
                      return INVALID;
                  }
                  return NUMBER;
              }

<INITIAL>{IDENTIFIER} |
<BRACKETS>{CONST_NAME} {
                  yylval->string = strdup(yytext);
                  if (yylval->string == NULL) {
                      yyextra->error = "out of memory";
                      return INVALID;
                  }
                  return IDENTIFIER;
              }

\"([^\"\\\n]|\\.)*\" |
\'([^\'\\\n]|\\.)*\' |
`[^`]*`       {
                  yylval->string = mql_unquote(yytext);
                  if (yylval->string == NULL) {
                      yyextra->error = "invalid string";
                      return INVALID;
                  }
                  return STRING;
              }

\"([^\"\\\n]|\\.)*\\? |
\'([^\'\\\n]|\\.)*\\? |
`[^`]*        {
                  /* The same strings without the quote that closes them */
                  yyextra->error = yytext[0] == '`'
                                 ? "the string is not closed: it has no final `"
                                 : "the string is not closed in its line";
                  return INVALID;
              }

[\xC2-\xF4][\x80-\xBF]{1,3} {
                  /* A character of several bytes in UTF-8 */
                  snprintf(yyextra->errbuf, sizeof(yyextra->errbuf),
                           "unexpected character '%s'", yytext);
                  yyextra->error = yyextra->errbuf;
                  return INVALID;
              }

.             {
                  unsigned char c = (unsigned char)yytext[0];
                  if ((c > 0x20) && (c < 0x7f))
                      snprintf(yyextra->errbuf, sizeof(yyextra->errbuf),
                               "unexpected character '%c'", c);
                  else
                      snprintf(yyextra->errbuf, sizeof(yyextra->errbuf),
                               "unexpected character with the code 0x%02x", (unsigned int)c);
                  yyextra->error = yyextra->errbuf;
                  return INVALID;
              }

<<EOF>>       {
                  /* The end of the query is after its last character */
                  yylloc->first_line = yylloc->last_line = yyextra->line;
                  yylloc->first_column = yylloc->last_column = yyextra->column;
                  yyterminate();
              }
