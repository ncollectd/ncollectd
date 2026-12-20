/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

%{
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <inttypes.h>
#include <math.h>

#include "libexpr/node.h"

#pragma GCC diagnostic ignored "-Wnull-dereference"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
/* yy_fatal_error is not used. */
#pragma GCC diagnostic ignored "-Wunused-function"

#include "libexpr/parser.h"

#define YYSTYPE EXPR_YYSTYPE
#define YYLTYPE EXPR_YYLTYPE

void expr_yyerror(EXPR_YYLTYPE *loc, void *scanner, expr_parse_result_t *result,
                  const char *message);

static char *expr_unquote(char *str);
static double expr_strtod(char *str, size_t suffix);
static double expr_duration(const char *str);
static expr_value_t expr_strtoi(const char *str, int base);

/* By default the process is finished when there is no memory. It can only happen
 * in expr_yy_scan_string, as no more memory is needed to scan a string. */
#define YY_FATAL_ERROR(msg)                                  \
    do {                                                     \
        jmp_buf *env = expr_yyget_extra(yyscanner);          \
        if (env != NULL)                                     \
            longjmp(*env, 1);                                \
        abort();                                             \
    } while (0)

#define YY_USER_ACTION                                    \
    yylloc->first_line = yylloc->last_line;               \
    yylloc->first_column = yylloc->last_column;           \
    for (int i = 0; yytext[i] != '\0'; i++) {             \
        if (yytext[i] == '\n') {                          \
            yylloc->last_line++;                          \
            yylloc->last_column = 1;                      \
        } else {                                          \
            yylloc->last_column++;                        \
        }                                                 \
    }

%}

%option bison-bridge
%option bison-locations
%option noyywrap
%option nodefault
%option noinput
%option nounput
%option nostdinit
%option never-interactive
%option reentrant
%option extra-type="jmp_buf *"
%option prefix="expr_yy"

integer    (0|[1-9][0-9]*)
number     ((0|[1-9][0-9]*)|(0|[1-9][0-9]*)\.[0-9]*|\.[0-9]+)([Ee][+\-]?[0-9]+)?
identifier [_a-zA-Z][_a-zA-Z0-9]*
duration   ([0-9]+(\.[0-9]*)?(ms|s|m|h|d|w|y))+
%%

"true"              { return T_TRUE;  }
"false"             { return T_FALSE; }
"in"                { return T_IN;    }
"1_pi"              { yylval->value = expr_number(M_1_PI);     return T_NUMBER; }
"2_pi"              { yylval->value = expr_number(M_2_PI);     return T_NUMBER; }
"2_sqrtpi"          { yylval->value = expr_number(M_2_SQRTPI); return T_NUMBER; }

\|\|                { return T_OR;          }
\&\&                { return T_AND;         }
\=\=                { return T_EQL;         }
\!\=                { return T_NQL;         }
\=\>                { return T_ARROW;       }
\=\~                { return T_MATCH;       }
\!\~                { return T_NMATCH;      }
\>\=                { return T_GTE;         }
\>                  { return T_GT;          }
\<\=                { return T_LTE;         }
\<                  { return T_LT;          }
\!                  { return T_NOT;         }
\+                  { return T_PLUS;        }
\-                  { return T_MINUS;       }
\*                  { return T_MUL;         }
\/                  { return T_DIV;         }
\%                  { return T_MOD;         }

\&                  { return T_BIT_AND;     }
\|                  { return T_BIT_OR;      }
\^                  { return T_BIT_XOR;     }
\<\<                { return T_BIT_LSHIFT;  }
\>\>                { return T_BIT_RSHIFT;  }
\~                  { return T_BIT_NOT;     }

\?\?                { return T_DEFAULT;     }
\?                  { return T_QMARK;       }
\:                  { return T_COLON;       }

\[                  { return T_LBRACK;      }
\]                  { return T_RBRACK;      }
\(                  { return T_LPAREN;      }
\)                  { return T_RPAREN;      }
\,                  { return T_COMMA;       }
\.                  { return T_DOT;         }

[ \t\n\r\f]+        { /* ignore */          }

0[xX][a-fA-F0-9]+   { yylval->value = expr_strtoi(yytext + 2, 16); return T_NUMBER; }
0[bB][0-1]+         { yylval->value = expr_strtoi(yytext + 2, 2);  return T_NUMBER; }
0[0-7]*             { yylval->value = expr_strtoi(yytext, 8);      return T_NUMBER; }
{integer}           { yylval->value = expr_strtoi(yytext, 10);     return T_NUMBER; }

{number}"Ki"        { yylval->value = expr_number(expr_strtod(yytext, 2) * 0x1p10); return T_NUMBER; }
{number}"Mi"        { yylval->value = expr_number(expr_strtod(yytext, 2) * 0x1p20); return T_NUMBER; }
{number}"Gi"        { yylval->value = expr_number(expr_strtod(yytext, 2) * 0x1p30); return T_NUMBER; }
{number}"Ti"        { yylval->value = expr_number(expr_strtod(yytext, 2) * 0x1p40); return T_NUMBER; }
{number}"k"         { yylval->value = expr_number(expr_strtod(yytext, 1) * 1e3); return T_NUMBER; }
{number}"M"         { yylval->value = expr_number(expr_strtod(yytext, 1) * 1e6); return T_NUMBER; }
{number}"G"         { yylval->value = expr_number(expr_strtod(yytext, 1) * 1e9); return T_NUMBER; }
{number}"T"         { yylval->value = expr_number(expr_strtod(yytext, 1) * 1e12); return T_NUMBER; }

{number}            { yylval->value = expr_number(strtod(yytext, NULL));   return T_NUMBER; }
{duration}          { yylval->value = expr_number(expr_duration(yytext)); return T_NUMBER; }

{identifier}        { yylval->string = strdup(yytext);       return T_IDENTIFIER; }
\"([^\"\\\n]|\\.)*\" { yylval->string = expr_unquote(yytext); return T_STRING;     }
\'([^\'\\\n]|\\.)*\' { yylval->string = expr_unquote(yytext); return T_STRING;     }

[\"\']              { return T_UNTERMINATED; }
.                   { return T_INVALID;      }

%%
static double expr_strtod(char *str, size_t suffix)
{
    size_t len = strlen(str);
    if (len <= suffix)
        return 0.0;
    char c = str[len-suffix];
    str[len-suffix] = '\0';
    double number = strtod(str, NULL);
    str[len-suffix] = c;
    return number;
}

static char *expr_unquote(char *str)
{
    size_t len = strlen(str);
    if (len < 2) {
        return NULL;
    }

    char quote = *str;
    if (quote == '\'') {
        if (str[len-1] == quote) {
            /* Only the quote can be escaped, any other backslash is literal. */
            str[len-1] = '\0';
            str++;
            char *sstr = strdup(str);
            if (sstr == NULL)
                return NULL;
            char *s = sstr;
            while (*str != '\0') {
                if (*str == '\\') {
                    if (str[1] != quote)
                        *(s++) = *str;
                    str++;
                }
                *(s++) = *(str++);
            }
            *s = '\0';
            return sstr;
        } else {
            return NULL;
        }
    }

    if (quote != '"')
        return NULL;
    if (str[len-1] != quote)
        return NULL;

    str[len-1] = '\0';
    str++;

    char *dstr = malloc(sizeof(char)*(len-1));
    if (dstr == NULL) {
        return NULL;
    }

    char *c = str;
    char *d = dstr;

    while (*c != '\0') {
        if (*c == '\\') {
            c++;
            if (*c == '\0')
                break;
            switch (*c) {
                case 'a':
                        *d = '\a';
                        break;
                case 'b':
                        *d = '\b';
                        break;
                case 'f':
                        *d = '\f';
                        break;
                case 'n':
                        *d = '\n';
                        break;
                case 'r':
                        *d = '\r';
                        break;
                case 't':
                        *d = '\t';
                        break;
                case 'v':
                        *d = '\v';
                        break;
                case '\\':
                        *d = '\\';
                        break;
                case '"':
                        *d = '"';
                        break;
                default:
                        *d = *c;
                        break;
            }
        } else {
            *d = *c;
        }
        c++;
        d++;
    }
    *d = '\0';

    return dstr;
}

/* If the number does not fit in an integer it is converted to double. */
static expr_value_t expr_strtoi(const char *str, int base)
{
    errno = 0;
    uintmax_t number = strtoumax(str, NULL, base);
    if (errno == 0)
        return expr_unsigned(number);

    if (base == 10)
        return expr_number(strtod(str, NULL));

    double real = 0.0;
    for (; *str != '\0'; str++) {
        int digit = *str <= '9' ? *str - '0' : (*str | 0x20) - 'a' + 10;
        real = real * base + digit;
    }
    return expr_number(real);
}

/* The format has been checked by the scanner: numbers followed by its unit. */
static double expr_duration(const char *str)
{
    double duration = 0.0;

    while (*str != '\0') {
        char *unit = NULL;
        double number = strtod(str, &unit);
        if (unit == str)
            break;

        str = unit + 1;
        switch (*unit) {
        case 'y':
            number *= 365 * 24 * 3600;
            break;
        case 'w':
            number *= 7 * 24 * 3600;
            break;
        case 'd':
            number *= 24 * 3600;
            break;
        case 'h':
            number *= 3600;
            break;
        case 'm':
            if (*str == 's') {
                number /= 1000;
                str++;
            } else {
                number *= 60;
            }
            break;
        default:
            break;
        }

        duration += number;
    }

    return duration;
}
