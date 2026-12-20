/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín  */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

%{
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libexpr/node.h"
#include "libexpr/parser.h"
#include "libexpr/scanner.h"

/* The make_* functions take the ownership of their arguments, that are released
 * on error. */
static expr_node_t *make_literal(expr_value_t value);
static expr_node_t *make_string(char *str);
static expr_node_t *make_list(expr_node_t *item);
static expr_node_t *list_append(expr_node_t *list, expr_node_t *item);
static expr_node_t *make_identifier(char *name);
static expr_node_t *make_member(expr_node_t *obj, char *name);
static expr_node_t *make_match(expr_node_type_t type, expr_node_t *expr, char *pattern,
                               const EXPR_YYLTYPE *loc, expr_parse_result_t *result);
static expr_node_t *make_unary(expr_node_type_t type, expr_node_t *arg);
static expr_node_t *make_binary(expr_node_type_t type, expr_node_t *left, expr_node_t *right);
static expr_node_t *make_if(expr_node_t *cond, expr_node_t *cond_then, expr_node_t *cond_else);
static expr_node_t *make_call(char *name, expr_node_t *args, char *var, expr_node_t *body,
                              const EXPR_YYLTYPE *loc, expr_parse_result_t *result);

void expr_yyerror(EXPR_YYLTYPE *loc, void *scanner, expr_parse_result_t *result,
                  const char *message);

static bool check_node(expr_node_t *node, const EXPR_YYLTYPE *loc, expr_parse_result_t *result);

/* Abort the parser if the node could not be created. */
#define SET_NODE(lhs, loc, node)                \
    do {                                        \
        (lhs) = (node);                         \
        if (!check_node((lhs), &(loc), result)) \
            YYABORT;                            \
    } while (0)

%}

%define api.pure full
%define api.prefix {expr_yy}
%define parse.error verbose

%lex-param   {void *scanner}
%parse-param {void *scanner}{expr_parse_result_t *result}
%locations

%union {
    expr_node_t *node;
    expr_value_t value;
    char *string;
}

%token END 0 "end of expression"
%token T_INVALID      "invalid character"
%token T_UNTERMINATED "unterminated string"
%token <string> T_STRING     "string"
%token <value>  T_NUMBER     "number"
%token <string> T_IDENTIFIER "name"
%token T_TRUE       "true"
%token T_FALSE      "false"
%token T_IN         "in"
%token T_COMMA      ","
%token T_DOT        "."
%token T_LPAREN     "("
%token T_RPAREN     ")"
%token T_LBRACK     "["
%token T_RBRACK     "]"
%token T_ARROW      "=>"
%token T_QMARK      "?"
%token T_COLON      ":"
%token T_OR         "||"
%token T_AND        "&&"
%token T_EQL        "=="
%token T_NQL        "!="
%token T_LT         "<"
%token T_GT         ">"
%token T_LTE        "<="
%token T_GTE        ">="
%token T_MATCH      "=~"
%token T_NMATCH     "!~"
%token T_DEFAULT    "??"
%token T_PLUS       "+"
%token T_MINUS      "-"
%token T_MUL        "*"
%token T_DIV        "/"
%token T_MOD        "%"
%token T_BIT_AND    "&"
%token T_BIT_OR     "|"
%token T_BIT_XOR    "^"
%token T_BIT_LSHIFT "<<"
%token T_BIT_RSHIFT ">>"
%token T_NOT        "!"
%token T_BIT_NOT    "~"

%type <node> expr reference list
%type <string> property

%destructor { expr_node_free($$); } <node>
%destructor { free($$); } <string>

%right    T_QMARK T_COLON
%left     T_OR
%left     T_AND
%nonassoc T_EQL T_NQL T_LT T_GT T_LTE T_GTE T_MATCH T_NMATCH T_IN
%right    T_DEFAULT
%left     T_PLUS T_MINUS
%left     T_MUL T_DIV T_MOD
%left     T_BIT_AND T_BIT_OR T_BIT_XOR
%left     T_BIT_LSHIFT T_BIT_RSHIFT
%precedence UNARY

%start input
%%

input
    : expr {
        result->root = $1;
        (void) yynerrs;
      }
    ;

property
    : T_IDENTIFIER { $$ = $1; }
    | T_TRUE       { $$ = strdup("true");  }
    | T_FALSE      { $$ = strdup("false"); }
    | T_IN         { $$ = strdup("in");    }
    ;

reference
    : T_IDENTIFIER                     { SET_NODE($$, @1, make_identifier($1));             }
    | reference T_LBRACK expr T_RBRACK { SET_NODE($$, @2, make_binary(EXPR_INDEX, $1, $3)); }
    | reference T_DOT property         { SET_NODE($$, @3, make_member($1, $3));             }
    | T_IDENTIFIER T_LPAREN T_RPAREN {
        SET_NODE($$, @1, make_call($1, make_list(NULL), NULL, NULL, &@1, result));
      }
    | T_IDENTIFIER T_LPAREN list T_RPAREN {
        SET_NODE($$, @1, make_call($1, $3, NULL, NULL, &@1, result));
      }
    | T_IDENTIFIER T_LPAREN list T_COMMA T_IDENTIFIER T_ARROW expr T_RPAREN {
        SET_NODE($$, @1, make_call($1, $3, $5, $7, &@1, result));
      }
    ;

list
    : expr              { SET_NODE($$, @1, make_list($1));       }
    | list T_COMMA expr { SET_NODE($$, @1, list_append($1, $3)); }
    ;

expr
    : T_LPAREN expr T_RPAREN { $$ = $2; }
    | expr T_OR         expr { SET_NODE($$, @1, make_binary(EXPR_OR, $1, $3));               }
    | expr T_AND        expr { SET_NODE($$, @1, make_binary(EXPR_AND, $1, $3));              }
    | expr T_EQL        expr { SET_NODE($$, @1, make_binary(EXPR_EQL, $1, $3));              }
    | expr T_NQL        expr { SET_NODE($$, @1, make_binary(EXPR_NQL, $1, $3));              }
    | expr T_LT         expr { SET_NODE($$, @1, make_binary(EXPR_LT, $1, $3));               }
    | expr T_LTE        expr { SET_NODE($$, @1, make_binary(EXPR_LTE, $1, $3));              }
    | expr T_GT         expr { SET_NODE($$, @1, make_binary(EXPR_GT, $1, $3));               }
    | expr T_GTE        expr { SET_NODE($$, @1, make_binary(EXPR_GTE, $1, $3));              }
    | expr T_IN         expr { SET_NODE($$, @1, make_binary(EXPR_IN, $1, $3));               }
    | expr T_DEFAULT    expr { SET_NODE($$, @1, make_binary(EXPR_DEFAULT, $1, $3));          }
    | expr T_PLUS       expr { SET_NODE($$, @1, make_binary(EXPR_ADD, $1, $3));              }
    | expr T_MINUS      expr { SET_NODE($$, @1, make_binary(EXPR_SUB, $1, $3));              }
    | expr T_MUL        expr { SET_NODE($$, @1, make_binary(EXPR_MUL, $1, $3));              }
    | expr T_DIV        expr { SET_NODE($$, @1, make_binary(EXPR_DIV, $1, $3));              }
    | expr T_MOD        expr { SET_NODE($$, @1, make_binary(EXPR_MOD, $1, $3));              }
    | expr T_BIT_AND    expr { SET_NODE($$, @1, make_binary(EXPR_BIT_AND, $1, $3));          }
    | expr T_BIT_OR     expr { SET_NODE($$, @1, make_binary(EXPR_BIT_OR, $1, $3));           }
    | expr T_BIT_XOR    expr { SET_NODE($$, @1, make_binary(EXPR_BIT_XOR, $1, $3));          }
    | expr T_BIT_LSHIFT expr { SET_NODE($$, @1, make_binary(EXPR_BIT_LSHIFT, $1, $3));       }
    | expr T_BIT_RSHIFT expr { SET_NODE($$, @1, make_binary(EXPR_BIT_RSHIFT, $1, $3));       }
    | expr T_MATCH  T_STRING {
        SET_NODE($$, @1, make_match(EXPR_MATCH, $1, $3, &@3, result));
      }
    | expr T_NMATCH T_STRING {
        SET_NODE($$, @1, make_match(EXPR_NMATCH, $1, $3, &@3, result));
      }
    | T_NOT expr     %prec UNARY { SET_NODE($$, @1, make_unary(EXPR_NOT, $2));     }
    | T_MINUS expr   %prec UNARY { SET_NODE($$, @1, make_unary(EXPR_MINUS, $2));   }
    | T_BIT_NOT expr %prec UNARY { SET_NODE($$, @1, make_unary(EXPR_BIT_NOT, $2)); }
    | expr T_QMARK expr T_COLON expr %prec T_QMARK { SET_NODE($$, @1, make_if($1, $3, $5)); }
    | T_LBRACK T_RBRACK      { SET_NODE($$, @1, make_list(NULL)); }
    | T_LBRACK list T_RBRACK { $$ = $2; }
    | reference    { $$ = $1; }
    | T_TRUE       { SET_NODE($$, @1, make_literal(expr_boolean(true)));  }
    | T_FALSE      { SET_NODE($$, @1, make_literal(expr_boolean(false))); }
    | T_NUMBER     { SET_NODE($$, @1, make_literal($1));                  }
    | T_STRING     { SET_NODE($$, @1, make_string($1));                   }
    ;

%%

void expr_yyerror(EXPR_YYLTYPE *loc, __attribute__((unused)) void *scanner,
                  expr_parse_result_t *result, const char *message)
{
    expr_error(result, loc->first_line, loc->first_column, "%s", message);
}

/* Set the position of a new node and check its depth. */
static bool check_node(expr_node_t *node, const EXPR_YYLTYPE *loc, expr_parse_result_t *result)
{
    if (node == NULL)
        return false;

    node->line = loc->first_line;
    node->column = loc->first_column;

    if (node->depth > EXPR_MAX_DEPTH) {
        expr_error(result, node->line, node->column, "the expression is too complex");
        expr_node_free(node);
        return false;
    }

    return true;
}

static expr_node_t *make_node(expr_node_type_t type)
{
    expr_node_t *node = calloc(1, sizeof(*node));
    if (node == NULL)
        return NULL;

    node->type = type;
    node->depth = 1;
    return node;
}

static void set_depth(expr_node_t *node, const expr_node_t *child)
{
    if ((child != NULL) && (child->depth >= node->depth))
        node->depth = child->depth + 1;
}

static expr_node_t *make_literal(expr_value_t value)
{
    expr_node_t *node = make_node(EXPR_LITERAL);
    if (node == NULL)
        return NULL;

    node->literal.value = value;
    return node;
}

static expr_node_t *make_string(char *str)
{
    expr_node_t *node = str == NULL ? NULL : make_literal(expr_string(str));
    if (node == NULL) {
        free(str);
        return NULL;
    }

    node->literal.string = str;
    return node;
}

static expr_node_t *list_append(expr_node_t *list, expr_node_t *item)
{
    expr_node_t **tmp = realloc(list->list.ptr, sizeof(*tmp) * (list->list.num + 1));
    if (tmp == NULL) {
        expr_node_free(list);
        expr_node_free(item);
        return NULL;
    }

    list->list.ptr = tmp;
    list->list.ptr[list->list.num] = item;
    list->list.num++;
    set_depth(list, item);
    return list;
}

/* Without an item it is an empty list. */
static expr_node_t *make_list(expr_node_t *item)
{
    expr_node_t *node = make_node(EXPR_LIST);
    if (node == NULL) {
        expr_node_free(item);
        return NULL;
    }

    return item == NULL ? node : list_append(node, item);
}

static expr_node_t *make_identifier(char *name)
{
    expr_node_t *node = name == NULL ? NULL : make_node(EXPR_IDENTIFIER);
    if (node == NULL) {
        free(name);
        return NULL;
    }

    node->name = name;
    return node;
}

static expr_node_t *make_member(expr_node_t *obj, char *name)
{
    expr_node_t *node = name == NULL ? NULL : make_node(EXPR_MEMBER);
    if (node == NULL) {
        expr_node_free(obj);
        free(name);
        return NULL;
    }

    node->member.obj = obj;
    node->member.name = name;
    set_depth(node, obj);
    return node;
}

static expr_node_t *make_unary(expr_node_type_t type, expr_node_t *arg)
{
    expr_node_t *node = make_node(type);
    if (node == NULL) {
        expr_node_free(arg);
        return NULL;
    }

    node->arg = arg;
    set_depth(node, arg);
    return node;
}

static expr_node_t *make_binary(expr_node_type_t type, expr_node_t *left, expr_node_t *right)
{
    expr_node_t *node = make_node(type);
    if (node == NULL) {
        expr_node_free(left);
        expr_node_free(right);
        return NULL;
    }

    node->left = left;
    node->right = right;
    set_depth(node, left);
    set_depth(node, right);
    return node;
}

static expr_node_t *make_if(expr_node_t *cond, expr_node_t *cond_then, expr_node_t *cond_else)
{
    expr_node_t *node = make_node(EXPR_IF);
    if (node == NULL) {
        expr_node_free(cond);
        expr_node_free(cond_then);
        expr_node_free(cond_else);
        return NULL;
    }

    node->cond = cond;
    node->cond_then = cond_then;
    node->cond_else = cond_else;
    set_depth(node, cond);
    set_depth(node, cond_then);
    set_depth(node, cond_else);
    return node;
}

static const expr_func_t *check_call(const char *name, const expr_node_t *args, bool has_body,
                                     const EXPR_YYLTYPE *loc, expr_parse_result_t *result)
{
    const expr_func_t *func = expr_func_lookup(name);
    if (func == NULL) {
        expr_error(result, loc->first_line, loc->first_column, "unknown function '%s'", name);
        return NULL;
    }

    if (has_body && (!expr_func_is_aggregate(func) || (args->list.num != 1))) {
        expr_error(result, loc->first_line, loc->first_column,
                   "wrong use of '=>' in the arguments of the function '%s'", name);
        return NULL;
    }

    if ((args->list.num < func->min_args) || (args->list.num > func->max_args)) {
        expr_error(result, loc->first_line, loc->first_column,
                   "wrong number of arguments of the function '%s'", name);
        return NULL;
    }

    return func;
}

static expr_node_t *make_call(char *name, expr_node_t *args, char *var, expr_node_t *body,
                              const EXPR_YYLTYPE *loc, expr_parse_result_t *result)
{
    expr_node_t *node = NULL;

    if ((name != NULL) && (args != NULL) && ((var != NULL) == (body != NULL))) {
        const expr_func_t *func = check_call(name, args, body != NULL, loc, result);
        if (func != NULL)
            node = make_node(EXPR_CALL);
        if (node != NULL)
            node->call.func = func;
    }

    free(name);

    if (node == NULL) {
        expr_node_free(args);
        free(var);
        expr_node_free(body);
        return NULL;
    }

    node->call.args = args;
    node->call.var = var;
    node->call.body = body;
    set_depth(node, args);
    set_depth(node, body);
    return node;
}

static expr_node_t *make_match(expr_node_type_t type, expr_node_t *expr, char *pattern,
                               const EXPR_YYLTYPE *loc, expr_parse_result_t *result)
{
    expr_node_t *node = pattern == NULL ? NULL : make_node(type);
    if (node == NULL) {
        expr_node_free(expr);
        free(pattern);
        return NULL;
    }

    int status = regcomp(&node->regex, pattern, REG_EXTENDED | REG_NOSUB);
    if (status != 0) {
        char errbuf[128];
        regerror(status, &node->regex, errbuf, sizeof(errbuf));
        expr_error(result, loc->first_line, loc->first_column,
                   "invalid regex '%s': %s", pattern, errbuf);
        free(node);
        expr_node_free(expr);
        free(pattern);
        return NULL;
    }

    free(pattern);
    node->regex_expr = expr;
    set_depth(node, expr);
    return node;
}
