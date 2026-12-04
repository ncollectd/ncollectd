/* SPDX-License-Identifier: GPL-2.0-only                              */
/* SPDX-FileCopyrightText: Copyright (C) Tobias Waldekranz            */
/* SPDX-FileContributor: Tobias Waldekranz <tobias at waldekranz.com> */

/* From https://github.com/wkz/ply */

/* Don't allow any ambiguity in the grammar */
%expect 0

%defines
%locations
%define api.pure
%define parse.error verbose

%lex-param   { void *scanner }
%parse-param { void *scanner }
%parse-param { struct ply *ply }

%code requires {

#pragma GCC diagnostic ignored "-Wunused-but-set-variable"

#include "plugins/ebpf/node.h"

#define YYLTYPE struct nloc

struct ply;
} 

%{
#include <stdio.h>
#include <stdint.h>

#include "plugin.h"
#include "plugins/ebpf/grammar.h"
#include "plugins/ebpf/lexer.h"

void yyerror(struct nloc *loc, __attribute__((unused)) yyscan_t scanner,
             __attribute__((unused)) struct ply *ply, const char *s)
{
    PLUGIN_ERROR("<input>:%d: %s.", loc->first_line, s);
}

extern int __ply_probe_alloc(struct ply *ply, struct node *pspec, struct node *ast);

%}

%initial-action {
    @$.last_line = 1;
};

%define api.value.type { struct node * }

/* free the nodes left on the stack when the parser aborts */
%destructor { node_free($$); } PSPEC IDENT AGG STRING NUMBER
%destructor { node_free($$); } predicate stmts stmt block branch jump delete expr_stmt
%destructor { node_free($$); } assign aggregate opt_exprs exprs expr logor logxor logand
%destructor { node_free($$); } or xor and eq rel shift term fact unary basic func map
%destructor { node_free($$); } aggregation key

%token ENDPRED IF ELSE RETURN DELETE EQ NE LE GE LSH RSH AND XOR OR DEREF PSPEC IDENT AGG STRING NUMBER

/* C if-else associativity */
%right ')' ELSE

%start probes

%%

probes
: probe
| probe probes
;

probe
: PSPEC stmt      { if (__ply_probe_alloc(ply, $1, $2)) YYABORT; }
| PSPEC predicate { if (__ply_probe_alloc(ply, $1, $2)) YYABORT; }
;

/* Support dtrace-style predicates as well as normal if guards. I.e.
 * `provider:probe if (pid == 42) @ = count();` is equivalent to
 * `provider:probe / pid == 42 / { @ = count(); }`. */
predicate
: '/' expr ENDPRED stmts '}' {
    $$ = node_expr(&@$, "if", $2, node_expr(&@$, "{}", $4, NULL), NULL);
 }

stmts
: stmt
| stmt stmts { $$ = node_append($1, $2); }
;

stmt
: block
| branch
| jump
| delete
| expr_stmt
| assign
| aggregate
;

block
: '{' '}'    { $$ = node_expr(&@$, "{}", NULL); }
| '{' stmts '}' { $$ = node_expr(&@$, "{}", $2, NULL); }
;

branch
: IF '(' expr ')' stmt            { $$ = node_expr(&@$, "if", $3, $5, NULL); }
| IF '(' expr ')' stmt ELSE stmt    { $$ = node_expr(&@$, "if", $3, $5, $7, NULL); }
;

jump
: RETURN ';' { $$ = node_expr(&@$, "return", NULL); }
;

delete
: DELETE map ';' { $$ = node_expr(&@$, "delete", $2, NULL); }
;

expr_stmt
: expr ';'
;

assign
: map '=' expr ';' { $$ = node_expr(&@$, "=", $1, $3, NULL); }
;

aggregate
: aggregation '=' expr ';' { $$ = node_expr(&@$, "@=", $1, $3, NULL); }
;

opt_exprs
: exprs
| %empty { $$ = NULL; }
;


exprs
: expr
| expr ',' exprs { $$ = node_append($1, $3); }
;

expr
: logor
;

logor
: logxor
| logor OR logxor { $$ = node_expr(&@$, "||", $1, $3, NULL); }
;

logxor
: logand
| logxor XOR logand { $$ = node_expr(&@$, "^^", $1, $3, NULL); }
;

logand
: or
| logand AND or { $$ = node_expr(&@$, "&&", $1, $3, NULL); }
;

or
: xor
| or '|' xor { $$ = node_expr(&@$, "|", $1, $3, NULL); }
;

xor
: and
| xor '^' and { $$ = node_expr(&@$, "^", $1, $3, NULL); }
;

and
: eq
| and '&' eq { $$ = node_expr(&@$, "&", $1, $3, NULL); }
;

eq
: rel
| eq EQ rel { $$ = node_expr(&@$, "==", $1, $3, NULL); }
| eq NE rel { $$ = node_expr(&@$, "!=", $1, $3, NULL); }
;

rel
: shift
| rel '<' shift { $$ = node_expr(&@$,  "<", $1, $3, NULL); }
| rel '>' shift { $$ = node_expr(&@$,  ">", $1, $3, NULL); }
| rel LE  shift { $$ = node_expr(&@$, "<=", $1, $3, NULL); }
| rel GE  shift { $$ = node_expr(&@$, ">=", $1, $3, NULL); }
;

shift
: term
| shift LSH term { $$ = node_expr(&@$, "<<", $1, $3, NULL); }
| shift RSH term { $$ = node_expr(&@$, ">>", $1, $3, NULL); }
;

term
: fact
| term '+' fact { $$ = node_expr(&@$, "+", $1, $3, NULL); }
| term '-' fact { $$ = node_expr(&@$, "-", $1, $3, NULL); }
;

fact
: unary
| fact '*' unary { $$ = node_expr(&@$, "*", $1, $3, NULL); }
| fact '/' unary { $$ = node_expr(&@$, "/", $1, $3, NULL); }
| fact '%' unary { $$ = node_expr(&@$, "%", $1, $3, NULL); }
;

unary
: basic
| func
| map
| basic '.'   IDENT {
    /* node_string() takes the ownership of the name, release the node */
    char *member = $3->expr.func;
    $3->expr.func = NULL;
    node_free($3);
    $$ = node_expr(&@$,  ".", $1, node_string(&@3, member), NULL);
 }
| basic DEREF IDENT {
    char *member = $3->expr.func;
    $3->expr.func = NULL;
    node_free($3);
    $$ = node_expr(&@$, "->", $1, node_string(&@3, member), NULL);
 }
/* | '&' unary { $$ = node_expr(&@$, "u&", $2, NULL); } */
| '*' unary { $$ = node_expr(&@$, "u*", $2, NULL); }
| '-' unary { $$ = node_expr(&@$, "u-", $2, NULL); }
| '~' unary { $$ = node_expr(&@$, "u~", $2, NULL); }
| '!' unary { $$ = node_expr(&@$, "u!", $2, NULL); }
;

basic
: NUMBER
| STRING
| IDENT
| AGG
| '(' expr ')'    { $$ = $2; }
;

func
: IDENT '(' opt_exprs ')' { $$ = $3 ? node_expr_append(&@$, $1, $3) : $1; }
;

map
: IDENT key { $$ = node_expr(&@$, "[]", $1, $2, NULL); }
;

aggregation
: AGG key { $$ = node_expr(&@$, "[]", $1, $2, NULL); }
;

key
: '[' exprs ']' { $$ = node_expr(&@$, ":struct", $2, NULL); }
;

%%

