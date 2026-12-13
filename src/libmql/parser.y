%{
// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

#include "libmetric/metric_match.h"
#include "libmql/mql.h"
#include "libmql/node.h"
#include "libmql/util.h"
#include "libmql/parser.h"
#include "libmql/scanner.h"

#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
/* yystpcpy is only used by the yytnamerr of bison, that is replaced */
#pragma GCC diagnostic ignored "-Wunused-function"

void mql_yyerror (YYLTYPE *yylloc, void *scanner, mql_status_t *status, const char *msg)
{
    /* Keep the first error: is the most specific one. */
    if (status->errmsg[0] != '\0')
        return;

    /* The scanner knows why a token is not valid */
    mql_scanner_pos_t *pos = scanner != NULL ? mql_yyget_extra(scanner) : NULL;
    if ((pos != NULL) && (pos->error != NULL) && (strncmp(msg, "syntax error", 12) == 0))
        msg = pos->error;
    else if ((pos != NULL) && pos->group_list && (strncmp(msg, "syntax error", 12) == 0))
        /* a list of labels after group_left or group_right, like in PromQL */
        msg = pos->group_right
            ? "'group_right' has no list of labels: it only says that the right side is the "
              "one with several series. The labels of the other side are added with the "
              "function label_copy"
            : "'group_left' has no list of labels: it only says that the left side is the "
              "one with several series. The labels of the other side are added with the "
              "function label_copy";

    if (yylloc != NULL) {
        status->first_line = yylloc->first_line;
        status->first_column = yylloc->first_column;
        status->last_line = yylloc->last_line;
        status->last_column = yylloc->last_column;
    }

    snprintf(status->errmsg, sizeof(status->errmsg), "%s", msg);
}

/* Read a token and follow what comes after group_left and group_right. They
 * have no list of labels: "group_left (a) b" is the operand (a) followed by
 * a name, and "group_left (a, b) c" an operand with a comma, syntax errors
 * that do not say what is wrong. The token where the error is found is
 * marked to explain it in mql_yyerror:
 *   - a comma inside the parentheses, after only names
 *   - the end of some empty parentheses
 *   - the start of an expression right after the parentheses with one name */
static int mql_lex(YYSTYPE *lval, YYLTYPE *lloc, void *scanner)
{
    int token = mql_yylex(lval, lloc, scanner);

    mql_scanner_pos_t *pos = mql_yyget_extra(scanner);
    if (pos == NULL)
        return token;

    pos->group_list = false;

    if ((token == GROUP_LEFT) || (token == GROUP_RIGHT)) {
        pos->group = 1;
        pos->group_right = token == GROUP_RIGHT;
        pos->group_labels = 0;
        return token;
    }

    switch (pos->group) {
    case 1:
        pos->group = token == LEFT_PAREN ? 2 : 0;
        break;
    case 2:
        switch (token) {
        case IDENTIFIER:
            pos->group_labels++;
            break;
        case COMMA:
            pos->group_list = pos->group_labels > 0;
            pos->group = 0;
            break;
        case RIGHT_PAREN:
            pos->group_list = pos->group_labels == 0;
            pos->group = pos->group_labels == 1 ? 3 : 0;
            break;
        default:
            pos->group = 0;
            break;
        }
        break;
    case 3:
        /* what starts another expression, not what continues the operand */
        switch (token) {
        case IDENTIFIER:
        case NUMBER:
        case NUM_NAN:
        case NUM_INF:
        case DURATION:
        case STRING:
        case LEFT_PAREN:
        case LEFT_BRACE:
            pos->group_list = true;
            break;
        default:
            break;
        }
        pos->group = 0;
        break;
    default:
        break;
    }

    return token;
}

#undef yylex
#define yylex mql_lex

/* The name of a token in an error is its alias as it is written: bison only
 * removes the quotes of the aliases without quotes or commas. */
static int mql_token_name(char *res, const char *str)
{
    int n = 0;

    if (*str != '"') {
        for (; str[n] != '\0'; n++) {
            if (res != NULL)
                res[n] = str[n];
        }
    } else {
        for (str++; (*str != '\0') && !((str[0] == '"') && (str[1] == '\0')); str++) {
            if ((*str == '\\') && (str[1] != '\0'))
                str++;
            if (res != NULL)
                res[n] = *str;
            n++;
        }
    }

    if (res != NULL)
        res[n] = '\0';

    return n;
}

#define yytnamerr mql_token_name

/* Set the position of the expression in the query. */
static mql_node_t *mql_node_loc(mql_node_t *node, const YYLTYPE *loc)
{
    if (node != NULL) {
        node->loc.first_line = loc->first_line;
        node->loc.first_column = loc->first_column;
        node->loc.last_line = loc->last_line;
        node->loc.last_column = loc->last_column;
    }
    return node;
}

/* The brackets after an expression: the range of the samples of a selector,
   or with a colon the range of the steps of any expression. Takes the
   ownership of all its arguments. */
#define BRACKETS(result, node, func, param, range, steps, resolution, loc, rloc)      \
    do {                                                                              \
        char errbuf_[256] = "invalid range";                                          \
        (result) = mql_node_range((node), (func), (param), (range), (steps),          \
                                  (resolution), errbuf_, sizeof(errbuf_));            \
        free(func);                                                                   \
        CHECK_NODE((result), (rloc), errbuf_);                                        \
        mql_node_loc((result), &(loc));                                               \
    } while (0)

/* Fail the parser if the node could not be built. */
#define CHECK_NODE(node, loc, msg)                               \
    do {                                                         \
        if ((node) == NULL) {                                    \
            mql_yyerror(&(loc), scanner, status, (msg));         \
            YYERROR;                                             \
        }                                                        \
    } while (0)

%}

%define api.pure full
%define api.prefix {mql_yy}
%define parse.error verbose

%lex-param   { void *scanner }
%parse-param { void *scanner }{ mql_status_t *status }
%locations

%union {
    double number;
    mql_duration_t duration;
    uint64_t msec;
    char *string;
    mql_node_t *node;
    mql_node_list_t *list;
    mql_labels_t *labels;
    metric_match_pair_t *label_match;
    metric_match_set_t *labels_match;
    mql_node_group_mod_t *group_mod;
    mql_const_t *cexpr;
}

%destructor { free($$); } <string>
%destructor { mql_node_free($$); } <node>
%destructor { mql_node_list_free($$); } <list>
%destructor { mql_labels_free($$); } <labels>
%destructor { metric_match_pair_free($$); } <label_match>
%destructor { metric_match_set_free($$); } <labels_match>
%destructor { mql_node_group_mod_free($$); } <group_mod>
%destructor { mql_const_free($$); } <cexpr>

%token END 0 "end of the query"
%token <number> NUMBER "number"
%token NUM_NAN "'NaN'"
%token NUM_INF "'Inf'"

%token AND "'and'"
%token BOOL "'bool'"
%token GROUP_RIGHT "'group_right'"
%token GROUP_LEFT "'group_left'"
%token <string> IDENTIFIER "name"
%token IGNORING "'ignoring'"
%token OFFSET "'offset'"
%token ON "'on'"
%token OR "'or'"
%token UNLESS "'unless'"

%token <string> STRING "string"

%token <duration> DURATION "duration"

%token SUB "'-'"
%token ADD "'+'"
%token MUL "'*'"
%token MOD "'%'"
%token DIV "'/'"
%token EQLC "'=='"
%token NEQ "'!='"
%token LTE "'<='"
%token LSS "'<'"
%token GTE "'>='"
%token GTR "'>'"
%token EQL_REGEX "'=~'"
%token NEQ_REGEX "'!~'"
%token POW "'^'"
%token AT "'at'"
%token LEFT_PAREN "'('"
%token RIGHT_PAREN "')'"
%token LEFT_BRACE "'{'"
%token RIGHT_BRACE "'}'"
%token LEFT_BRACKET "'['"
%token RIGHT_BRACKET "']'"
%token COMMA "','"
%token COLON "':'"
%token EQL "'='"
%token INVALID "invalid character"

%type <string> keyword
%type <string> grouping_label
%type <string> metric_identifier
%type <string> label_identifier

%type <number> match_op
%type <number> number

%type <msec> duration

%type <node> expr
%type <node> binary_expr
%type <node> vector_expr
%type <node> vector_selector

%type <list> function_call_body
%type <list> function_call_args

%type <group_mod> bool_modifier
%type <group_mod> on_or_ignoring
%type <group_mod> group_modifiers
%type <number>    timestamp
%type <cexpr>     const_expr
%type <cexpr>     const_call
%type <cexpr>     shift_const

%type <labels_match> label_matchers
%type <labels_match> label_match_list

%type <label_match> label_matcher

%type <labels> match_value_list
%type <labels> grouping_label_list
%type <labels> grouping_labels

%left OR
%left AND UNLESS
%left EQLC GTE GTR LSS LTE NEQ
%left ADD SUB
%left MUL DIV MOD
%right POW

%precedence OFFSET AT

/* In the brackets a name followed by a constant between parentheses and the
   end of the brackets, or the colon of the steps, is a consolidation function
   with its range or its parameter, x[avg(5m)] and x[avg(5m):1m], not a
   function inside a constant. */
%precedence CONST_CALL
%precedence RIGHT_BRACKET COLON

/* The brackets are of the expression that they follow, like offset and at:
   in a + b[5m:] they are the brackets of b. */
%precedence LEFT_BRACKET

%start start_expr

%%

start_expr
    : expr
        { status->root = $1; }
    ;

expr
    : binary_expr
        { $$ = mql_node_loc($1, &@$); }
    | IDENTIFIER function_call_body
        {
          char errbuf[256] = "invalid function call";
          $$ = mql_node_call($1, MQL_INCLEXCL_NONE, NULL, $2, errbuf, sizeof(errbuf));
          free($1);
          CHECK_NODE($$, @1, errbuf);
          mql_node_loc($$, &@$);
        }
    | IDENTIFIER ON grouping_labels function_call_body
        {
          char errbuf[256] = "invalid function call";
          $$ = mql_node_call($1, MQL_INCLEXCL_ON, $3, $4, errbuf, sizeof(errbuf));
          free($1);
          CHECK_NODE($$, @1, errbuf);
          mql_node_loc($$, &@$);
        }
    | IDENTIFIER IGNORING grouping_labels function_call_body
        {
          char errbuf[256] = "invalid function call";
          $$ = mql_node_call($1, MQL_INCLEXCL_IGNORING, $3, $4, errbuf, sizeof(errbuf));
          free($1);
          CHECK_NODE($$, @1, errbuf);
          mql_node_loc($$, &@$);
        }
    | number
        {
          $$ = mql_node_number($1);
          CHECK_NODE($$, @1, "out of memory");
          mql_node_loc($$, &@$);
        }
    | DURATION
        {
          /* A duration is a number of seconds, that is not rounded to
             milliseconds: it is not the time of anything here */
          $$ = mql_node_number($1.seconds);
          CHECK_NODE($$, @1, "out of memory");
          mql_node_loc($$, &@$);
        }
    | LEFT_PAREN expr RIGHT_PAREN
        { $$ = mql_node_paren($2); }
    | STRING
        {
          $$ = mql_node_string($1);
          free($1);
          CHECK_NODE($$, @1, "out of memory");
          mql_node_loc($$, &@$);
        }
    | ADD expr %prec MUL
        {
          $$ = mql_node_unary(MQL_UNARY_OP_ADD, $2);
          CHECK_NODE($$, @1, "out of memory");
          mql_node_loc($$, &@$);
        }
    | SUB expr %prec MUL
        {
          $$ = mql_node_unary(MQL_UNARY_OP_SUB, $2);
          CHECK_NODE($$, @1, "out of memory");
          mql_node_loc($$, &@$);
        }
    | vector_expr
        { $$ = mql_node_loc($1, &@$); }
    | expr LEFT_BRACKET const_expr RIGHT_BRACKET
        {
          /* [<range>], or [<function>] if it is only a name */
          char *func = NULL;
          BRACKETS($$, $1, func, NULL, $3, false, NULL, @$, @3);
        }
    | expr LEFT_BRACKET const_expr COLON RIGHT_BRACKET
        {
          /* [<range>:] */
          char *func = NULL;
          BRACKETS($$, $1, func, NULL, $3, true, NULL, @$, @3);
        }
    | expr LEFT_BRACKET const_expr COLON const_expr RIGHT_BRACKET
        {
          /* [<range>:<resolution>] */
          char *func = NULL;
          BRACKETS($$, $1, func, NULL, $3, true, $5, @$, @3);
        }
    | expr LEFT_BRACKET IDENTIFIER LEFT_PAREN const_expr RIGHT_PAREN RIGHT_BRACKET
        {
          /* [<function>(<range>)], or [<function>(<parameter>)] if the
             function has a parameter */
          BRACKETS($$, $1, $3, NULL, $5, false, NULL, @$, @3);
        }
    | expr LEFT_BRACKET IDENTIFIER LEFT_PAREN const_expr RIGHT_PAREN COLON RIGHT_BRACKET
        {
          /* [<function>(<range>):] */
          BRACKETS($$, $1, $3, NULL, $5, true, NULL, @$, @3);
        }
    | expr LEFT_BRACKET IDENTIFIER LEFT_PAREN const_expr RIGHT_PAREN COLON const_expr
           RIGHT_BRACKET
        {
          /* [<function>(<range>):<resolution>] */
          BRACKETS($$, $1, $3, NULL, $5, true, $8, @$, @3);
        }
    | expr LEFT_BRACKET IDENTIFIER LEFT_PAREN const_expr RIGHT_PAREN
           LEFT_PAREN const_expr RIGHT_PAREN RIGHT_BRACKET
        {
          /* [<function>(<parameter>)(<range>)] */
          BRACKETS($$, $1, $3, $5, $8, false, NULL, @$, @3);
        }
    | expr LEFT_BRACKET IDENTIFIER LEFT_PAREN const_expr RIGHT_PAREN
           LEFT_PAREN const_expr RIGHT_PAREN COLON RIGHT_BRACKET
        {
          /* [<function>(<parameter>)(<range>):] */
          BRACKETS($$, $1, $3, $5, $8, true, NULL, @$, @3);
        }
    | expr LEFT_BRACKET IDENTIFIER LEFT_PAREN const_expr RIGHT_PAREN
           LEFT_PAREN const_expr RIGHT_PAREN COLON const_expr RIGHT_BRACKET
        {
          /* [<function>(<parameter>)(<range>):<resolution>] */
          BRACKETS($$, $1, $3, $5, $8, true, $11, @$, @3);
        }
    | expr LEFT_BRACKET const_expr error RIGHT_BRACKET
        {
          /* [<function> <range>]: the range goes between parentheses */
          char errbuf[256] = "";
          $$ = NULL;
          bool func = mql_node_brackets_hint($3, errbuf, sizeof(errbuf));
          mql_node_free($1);
          mql_const_free($3);
          if (func) {
              status->errmsg[0] = '\0';
              mql_yyerror(&@3, scanner, status, errbuf);
          }
          YYERROR;
        }
    | expr OFFSET duration
        {
          $$ = mql_node_offset($1, (int64_t)$3);
          CHECK_NODE($$, @2, "invalid offset");
          mql_node_loc($$, &@$);
        }
    | expr OFFSET SUB duration
        {
          $$ = mql_node_offset($1, -(int64_t)$4);
          CHECK_NODE($$, @2, "invalid offset");
          mql_node_loc($$, &@$);
        }
    | expr OFFSET ADD duration
        {
          $$ = mql_node_offset($1, (int64_t)$4);
          CHECK_NODE($$, @2, "invalid offset");
          mql_node_loc($$, &@$);
        }
    | expr OFFSET shift_const
        {
          char errbuf[256] = "invalid offset";
          $$ = mql_node_offset_expr($1, $3, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @3, errbuf);
          mql_node_loc($$, &@$);
        }
    | expr OFFSET ADD shift_const
        {
          char errbuf[256] = "invalid offset";
          $$ = mql_node_offset_expr($1, $4, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @4, errbuf);
          mql_node_loc($$, &@$);
        }
    | expr OFFSET SUB shift_const
        {
          /* the sign is of all the constant */
          char errbuf[256] = "invalid offset";
          mql_const_t *neg = mql_const_unary(MQL_UNARY_OP_SUB, $4);
          if (neg == NULL) {
              mql_node_free($1);
              $$ = NULL;
          } else {
              $$ = mql_node_offset_expr($1, neg, errbuf, sizeof(errbuf));
          }
          CHECK_NODE($$, @4, errbuf);
          mql_node_loc($$, &@$);
        }
    | expr AT shift_const
        {
          char errbuf[256] = "invalid time for at";
          $$ = mql_node_at_expr($1, $3, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @3, errbuf);
          mql_node_loc($$, &@$);
        }
    | expr AT ADD shift_const
        {
          char errbuf[256] = "invalid time for at";
          $$ = mql_node_at_expr($1, $4, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @4, errbuf);
          mql_node_loc($$, &@$);
        }
    | expr AT SUB shift_const
        {
          /* the sign is of all the constant: its value cannot be negative */
          char errbuf[256] = "invalid time for at";
          mql_const_t *neg = mql_const_unary(MQL_UNARY_OP_SUB, $4);
          if (neg == NULL) {
              mql_node_free($1);
              $$ = NULL;
          } else {
              $$ = mql_node_at_expr($1, neg, errbuf, sizeof(errbuf));
          }
          CHECK_NODE($$, @4, errbuf);
          mql_node_loc($$, &@$);
        }
    | expr AT timestamp
        {
          if (isfinite($3) && ((fabs($3) * 1000.0) > (double)MQL_DURATION_MAX)) {
              mql_node_free($1);
              mql_yyerror(&@3, scanner, status, "invalid time for at: it is out of range");
              YYERROR;
          }
          $$ = mql_node_at($1, $3);
          CHECK_NODE($$, @3, "invalid time for at");
          mql_node_loc($$, &@$);
        }
    ;

/* NaN and Inf are reserved words, written only like this */
number
    : NUMBER
        { $$ = $1; }
    | NUM_NAN
        { $$ = NAN; }
    | NUM_INF
        { $$ = INFINITY; }
    ;

/* A number is a duration in seconds */
duration
    : DURATION
        { $$ = $1.ms; }
    | number
        {
          if (!isfinite($1) || ($1 < 0)) {
              mql_yyerror(&@1, scanner, status, "invalid duration");
              YYERROR;
          }
          if (($1 * 1000.0) > (double)MQL_DURATION_MAX) {
              mql_yyerror(&@1, scanner, status, "invalid duration: it is too long");
              YYERROR;
          }
          $$ = (uint64_t)llround($1 * 1000.0);
        }
    ;

bool_modifier
    : %empty
        { $$ = mql_node_group_mod(false); CHECK_NODE($$, @$, "out of memory"); }
    | BOOL
        { $$ = mql_node_group_mod(true); CHECK_NODE($$, @1, "out of memory"); }
    ;

on_or_ignoring
    : bool_modifier IGNORING grouping_labels
        { $$ = mql_node_group_mod_inclexcl($1, MQL_INCLEXCL_IGNORING, $3); }
    | bool_modifier ON grouping_labels
        { $$ = mql_node_group_mod_inclexcl($1, MQL_INCLEXCL_ON, $3); }
    ;

group_modifiers
    : bool_modifier
        { $$ = $1; }
    | on_or_ignoring
        { $$ = $1; }
    | on_or_ignoring GROUP_RIGHT
        { $$ = mql_node_group_mod_group($1, MQL_GROUP_RIGHT); }
    | on_or_ignoring GROUP_LEFT
        { $$ = mql_node_group_mod_group($1, MQL_GROUP_LEFT); }
    ;

/* A time in seconds since the epoch, a duration is its number of seconds:
   there is nothing before it */
timestamp
    : number
        { $$ = $1; }
    | DURATION
        { $$ = (double)$1.ms / 1000.0; }
    | SUB number
        {
          mql_yyerror(&@$, scanner, status, "invalid time for at: it cannot be negative");
          YYERROR;
        }
    | SUB DURATION
        {
          mql_yyerror(&@$, scanner, status, "invalid time for at: it cannot be negative");
          YYERROR;
        }
    | ADD number
        { $$ = $2; }
    | ADD DURATION
        { $$ = (double)$2.ms / 1000.0; }
    ;

/* A constant: numbers and durations, that are numbers of seconds, with the
   arithmetic operators, and the functions start(), end(), step(), range()
   and pi(), without arguments, and max_of() and min_of() of two constants.
   The names and the other functions are checked when the constant is used. */
const_expr
    : number
        { $$ = mql_const_number($1); CHECK_NODE($$, @1, "out of memory"); }
    | DURATION
        { $$ = mql_const_number($1.seconds); CHECK_NODE($$, @1, "out of memory"); }
    | IDENTIFIER
        {
          $$ = mql_const_name($1);
          free($1);
          CHECK_NODE($$, @1, "out of memory");
        }
    | const_call
        { $$ = $1; }
    | LEFT_PAREN const_expr RIGHT_PAREN
        { $$ = $2; }
    | ADD const_expr %prec MUL
        { $$ = mql_const_unary(MQL_UNARY_OP_ADD, $2); CHECK_NODE($$, @1, "out of memory"); }
    | SUB const_expr %prec MUL
        { $$ = mql_const_unary(MQL_UNARY_OP_SUB, $2); CHECK_NODE($$, @1, "out of memory"); }
    | const_expr ADD const_expr
        { $$ = mql_const_binary(MQL_BINARY_OP_ADD, $1, $3); CHECK_NODE($$, @2, "out of memory"); }
    | const_expr SUB const_expr
        { $$ = mql_const_binary(MQL_BINARY_OP_SUB, $1, $3); CHECK_NODE($$, @2, "out of memory"); }
    | const_expr MUL const_expr
        { $$ = mql_const_binary(MQL_BINARY_OP_MUL, $1, $3); CHECK_NODE($$, @2, "out of memory"); }
    | const_expr DIV const_expr
        { $$ = mql_const_binary(MQL_BINARY_OP_DIV, $1, $3); CHECK_NODE($$, @2, "out of memory"); }
    | const_expr MOD const_expr
        { $$ = mql_const_binary(MQL_BINARY_OP_MOD, $1, $3); CHECK_NODE($$, @2, "out of memory"); }
    | const_expr POW const_expr
        { $$ = mql_const_binary(MQL_BINARY_OP_POW, $1, $3); CHECK_NODE($$, @2, "out of memory"); }
    ;

/* A function in a constant: start(), end(), step(), range() and pi(), without
   arguments, and max_of() and min_of() of two constants. */
const_call
    : IDENTIFIER LEFT_PAREN RIGHT_PAREN
        {
          $$ = mql_const_call($1, false);
          free($1);
          CHECK_NODE($$, @1, "out of memory");
        }
    | IDENTIFIER LEFT_PAREN const_expr RIGHT_PAREN %prec CONST_CALL
        {
          /* a function with one argument is not a constant: kept to say it */
          mql_const_free($3);
          $$ = mql_const_call($1, true);
          free($1);
          CHECK_NODE($$, @1, "out of memory");
        }
    | IDENTIFIER LEFT_PAREN const_expr COMMA const_expr RIGHT_PAREN
        {
          $$ = mql_const_call2($1, $3, $5);
          free($1);
          CHECK_NODE($$, @1, "out of memory");
        }
    ;

/* The constant after offset and at, that can have a sign before it: what
   says where it ends without parentheses, a function, or a constant between
   them. A number and a duration are the other rules of offset and at. */
shift_const
    : const_call
        { $$ = $1; }
    | LEFT_PAREN const_expr RIGHT_PAREN
        { $$ = $2; }
    | IDENTIFIER
        {
          /* a name alone is not a constant: kept to say it, with its
             position, when the constant is checked */
          $$ = mql_const_name($1);
          free($1);
          CHECK_NODE($$, @1, "out of memory");
        }
    ;

binary_expr
    : expr ADD    group_modifiers expr
        {
          char errbuf[256] = "invalid binary expression";
          $$ = mql_node_binary($1, MQL_BINARY_OP_ADD, $3, $4, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @2, errbuf);
        }
    | expr DIV    group_modifiers expr
        {
          char errbuf[256] = "invalid binary expression";
          $$ = mql_node_binary($1, MQL_BINARY_OP_DIV, $3, $4, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @2, errbuf);
        }
    | expr EQLC   group_modifiers expr
        {
          char errbuf[256] = "invalid binary expression";
          $$ = mql_node_binary($1, MQL_BINARY_OP_EQLC, $3, $4, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @2, errbuf);
        }
    | expr GTE    group_modifiers expr
        {
          char errbuf[256] = "invalid binary expression";
          $$ = mql_node_binary($1, MQL_BINARY_OP_GTE , $3, $4, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @2, errbuf);
        }
    | expr GTR    group_modifiers expr
        {
          char errbuf[256] = "invalid binary expression";
          $$ = mql_node_binary($1, MQL_BINARY_OP_GTR, $3, $4, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @2, errbuf);
        }
    | expr AND    group_modifiers expr
        {
          char errbuf[256] = "invalid binary expression";
          $$ = mql_node_binary($1, MQL_BINARY_OP_AND, $3, $4, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @2, errbuf);
        }
    | expr OR     group_modifiers expr
        {
          char errbuf[256] = "invalid binary expression";
          $$ = mql_node_binary($1, MQL_BINARY_OP_OR , $3, $4, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @2, errbuf);
        }
    | expr LSS    group_modifiers expr
        {
          char errbuf[256] = "invalid binary expression";
          $$ = mql_node_binary($1, MQL_BINARY_OP_LSS, $3, $4, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @2, errbuf);
        }
    | expr LTE    group_modifiers expr
        {
          char errbuf[256] = "invalid binary expression";
          $$ = mql_node_binary($1, MQL_BINARY_OP_LTE, $3, $4, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @2, errbuf);
        }
    | expr UNLESS group_modifiers expr
        {
          char errbuf[256] = "invalid binary expression";
          $$ = mql_node_binary($1, MQL_BINARY_OP_UNLESS, $3, $4, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @2, errbuf);
        }
    | expr MOD    group_modifiers expr
        {
          char errbuf[256] = "invalid binary expression";
          $$ = mql_node_binary($1, MQL_BINARY_OP_MOD, $3, $4, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @2, errbuf);
        }
    | expr MUL    group_modifiers expr
        {
          char errbuf[256] = "invalid binary expression";
          $$ = mql_node_binary($1, MQL_BINARY_OP_MUL, $3, $4, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @2, errbuf);
        }
    | expr NEQ    group_modifiers expr
        {
          char errbuf[256] = "invalid binary expression";
          $$ = mql_node_binary($1, MQL_BINARY_OP_NEQ, $3, $4, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @2, errbuf);
        }
    | expr POW    group_modifiers expr
        {
          char errbuf[256] = "invalid binary expression";
          $$ = mql_node_binary($1, MQL_BINARY_OP_POW, $3, $4, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @2, errbuf);
        }
    | expr SUB    group_modifiers expr
        {
          char errbuf[256] = "invalid binary expression";
          $$ = mql_node_binary($1, MQL_BINARY_OP_SUB, $3, $4, errbuf, sizeof(errbuf));
          CHECK_NODE($$, @2, errbuf);
        }
    ;

function_call_body
    : LEFT_PAREN function_call_args RIGHT_PAREN
        { $$ = $2; }
    | LEFT_PAREN RIGHT_PAREN
        { $$ = NULL; }
    ;

function_call_args
    : function_call_args COMMA expr
        { $$ = mql_node_list_append($1, $3); CHECK_NODE($$, @3, "out of memory"); }
    | expr
        { $$ = mql_node_list_append(NULL, $1); CHECK_NODE($$, @1, "out of memory"); }
    ;

vector_expr
    : vector_selector
        { $$ = $1; }
    ;

/* The reserved words are valid names of labels: there they are not ambiguous */
keyword
    : AND
        { $$ = strdup("and"); }
    | AT
        { $$ = strdup("at"); }
    | OFFSET
        { $$ = strdup("offset"); }
    | OR
        { $$ = strdup("or"); }
    | UNLESS
        { $$ = strdup("unless"); }
    ;

/* The reserved words are not names of metrics: a metric with one of these
   names is selected with {__name__="..."}. */
metric_identifier
    : IDENTIFIER
        { $$ = $1; }
    ;

vector_selector
    : metric_identifier label_matchers
        {
          $$ = mql_node_vector($1, $2);
          free($1);
          CHECK_NODE($$, @1, "invalid vector selector");
        }
    | metric_identifier
        {
          $$ = mql_node_vector($1, NULL);
          free($1);
          CHECK_NODE($$, @1, "invalid vector selector");
        }
    | label_matchers
        {
          if ($1 == NULL) {
              $$ = NULL;
          } else {
              $$ = mql_node_vector(NULL, $1);
          }
          CHECK_NODE($$, @1, "vector selector must contain at least one matcher");
        }
    ;

/* A comma after the last matcher is valid: the queries that are generated
   add the matchers with their comma. */
label_matchers
    : LEFT_BRACE label_match_list RIGHT_BRACE
        { $$ = $2; }
    | LEFT_BRACE label_match_list COMMA RIGHT_BRACE
        { $$ = $2; }
    | LEFT_BRACE RIGHT_BRACE
        { $$ = NULL; }
    ;

label_match_list
    : label_match_list COMMA label_matcher
        {
          if (metric_match_set_append($1, $3) != 0) {
              metric_match_pair_free($3);
              metric_match_set_free($1);
              $$ = NULL;
          } else {
              $$ = $1;
          }
          CHECK_NODE($$, @3, "out of memory");
        }
    | label_matcher
        {
          metric_match_set_t *set = metric_match_set_alloc();
          if ((set != NULL) && (metric_match_set_append(set, $1) != 0)) {
              metric_match_set_free(set);
              set = NULL;
          }
          if (set == NULL)
              metric_match_pair_free($1);
          $$ = set;
          CHECK_NODE($$, @1, "out of memory");
        }
    ;

label_matcher
    : label_identifier match_op STRING
        {
          char errbuf[256] = "invalid label matcher";
          $$ = mql_label_matcher($1, $2, $3, errbuf, sizeof(errbuf));
          free($1);
          free($3);
          CHECK_NODE($$, @3, errbuf);
        }
    | label_identifier match_op LEFT_PAREN match_value_list RIGHT_PAREN
        {
          /* label=("a", "b"): any of the values, and none of them with != */
          char errbuf[256] = "invalid label matcher";
          $$ = mql_label_matcher_list($1, $2, $4, errbuf, sizeof(errbuf));
          free($1);
          mql_labels_free($4);
          CHECK_NODE($$, @4, errbuf);
        }
    | label_identifier match_op LEFT_PAREN match_value_list COMMA RIGHT_PAREN
        {
          char errbuf[256] = "invalid label matcher";
          $$ = mql_label_matcher_list($1, $2, $4, errbuf, sizeof(errbuf));
          free($1);
          mql_labels_free($4);
          CHECK_NODE($$, @4, errbuf);
        }
    | label_identifier match_op LEFT_PAREN RIGHT_PAREN
        {
          char errbuf[256] = "invalid label matcher";
          $$ = mql_label_matcher_list($1, $2, NULL, errbuf, sizeof(errbuf));
          free($1);
          CHECK_NODE($$, @$, errbuf);
        }
    ;

/* The values of a matcher with a list of them */
match_value_list
    : match_value_list COMMA STRING
        {
          $$ = mql_labels_append($1, $3);
          free($3);
          CHECK_NODE($$, @3, "out of memory");
        }
    | STRING
        {
          $$ = mql_labels_append(NULL, $1);
          free($1);
          CHECK_NODE($$, @1, "out of memory");
        }
    ;

match_op
    : EQL
        { $$ = METRIC_MATCH_OP_EQL; }
    | NEQ
        { $$ = METRIC_MATCH_OP_NEQ; }
    | EQL_REGEX
        { $$ = METRIC_MATCH_OP_EQL_REGEX; }
    | NEQ_REGEX
        { $$ = METRIC_MATCH_OP_NEQ_REGEX; }
    ;

/* The name of a label has no colons, that are only valid in the name of a
   metric: no series has a label with them. */
label_identifier
    : IDENTIFIER
        {
          if (!mql_islabel($1)) {
              char errbuf[256];
              snprintf(errbuf, sizeof(errbuf), "invalid label name '%.128s': the name of a "
                       "label has letters, digits and underscores", $1);
              free($1);
              mql_yyerror(&@1, scanner, status, errbuf);
              YYERROR;
          }
          $$ = $1;
        }
    | keyword
        { $$ = $1; CHECK_NODE($$, @1, "out of memory"); }
    | BOOL
        { $$ = strdup("bool"); CHECK_NODE($$, @1, "out of memory"); }
    | GROUP_RIGHT
        { $$ = strdup("group_right"); CHECK_NODE($$, @1, "out of memory"); }
    | GROUP_LEFT
        { $$ = strdup("group_left"); CHECK_NODE($$, @1, "out of memory"); }
    | IGNORING
        { $$ = strdup("ignoring"); CHECK_NODE($$, @1, "out of memory"); }
    | ON
        { $$ = strdup("on"); CHECK_NODE($$, @1, "out of memory"); }
    | NUM_NAN
        { $$ = strdup("NaN"); CHECK_NODE($$, @1, "out of memory"); }
    | NUM_INF
        { $$ = strdup("Inf"); CHECK_NODE($$, @1, "out of memory"); }
    ;

grouping_label
    : label_identifier
        { $$ = $1; }
    ;

grouping_label_list
    : grouping_label_list COMMA grouping_label
        {
          $$ = mql_labels_append($1, $3);
          free($3);
          CHECK_NODE($$, @3, "out of memory");
        }
    | grouping_label
        {
          $$ = mql_labels_append(NULL, $1);
          free($1);
          CHECK_NODE($$, @1, "out of memory");
        }
    ;

/* A comma after the last label is valid, like in the matchers */
grouping_labels
    : LEFT_PAREN grouping_label_list RIGHT_PAREN
        { $$ = $2; }
    | LEFT_PAREN grouping_label_list COMMA RIGHT_PAREN
        { $$ = $2; }
    | LEFT_PAREN RIGHT_PAREN
        { $$ = mql_labels_append(NULL, NULL); CHECK_NODE($$, @1, "out of memory"); }
    ;
