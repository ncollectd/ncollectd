// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libexpr/expr.h"
#include "libtest/testing.h"

typedef struct {
    char *expr;
    expr_value_t *result;
} expr_test_t;

expr_test_t expr_test[] = {
    {"1",                   &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=1}},
    {"1+1",                 &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=2}},
    {"(1)",                 &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=1}},
    {"pi",                  &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3.141592653589793116}},
    {"atan(1)*4 - pi",      &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0}},
    {"e",                   &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=2.7182818284590450908}},
    {"2+1",                 &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=2+1}},
    {"(((2+(1))))",         &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=2+1}},
    {"3+2",                 &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3+2}},
    {"3+2+4",               &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3+2+4}},
    {"(3+2)+4",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3+2+4}},
    {"3+(2+4)",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3+2+4}},
    {"(3+2+4)",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3+2+4}},
    {"3*2*4",               &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3*2*4}},
    {"(3*2)*4",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3*2*4}},
    {"3*(2*4)",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3*2*4}},
    {"(3*2*4)",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3*2*4}},
    {"3-2-4",               &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3-2-4}},
    {"(3-2)-4",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=(3-2)-4}},
    {"3-(2-4)",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3-(2-4)}},
    {"(3-2-4)",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3-2-4}},
    {"3/2/4",               &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3.0/2.0/4.0}},
    {"(3/2)/4",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=(3.0/2.0)/4.0}},
    {"3/(2/4)",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3.0/(2.0/4.0)}},
    {"(3/2/4)",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3.0/2.0/4.0}},
    {"(3*2/4)",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3.0*2.0/4.0}},
    {"(3/2*4)",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3.0/2.0*4.0}},
    {"3*(2/4)",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3.0*(2.0/4.0)}},
    {"asin(sin(.5))",       &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0.5}},
    {"sin(asin(.5))",       &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0.5}},
    {"log(exp(.5))",        &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0.5}},
    {"exp(log(.5))",        &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0.5}},
    {"asin(sin(-.5))",      &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=-0.5}},
    {"asin(sin(-0.5))",     &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=-0.5}},
    {"(asin(sin(-0.5)))",   &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=-0.5}},
    {"log10(1000)",         &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3}},
    {"log10(1e3)",          &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3}},
    {"log10(1.0e3)",        &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3}},
    {"pow(10,5)*5e-5",      &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=5}},
    {"log(1000)",           &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=6.9077552789821368151}},
    {"log(e)",              &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=1}},
    {"log(pow(e,10))",      &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=10}},
    {"pow(100,.5)+1",       &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=11}},
    {"pow(100,--.5)+1",     &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=11}},
    {"sqrt(100) + 7",       &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=17}},
    {"sqrt(100) * 7",       &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=70}},
    {"sqrt(100 * 100)",     &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=100}},
    {"pow(2,2)",            &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=4}},
    {"atan2(1,1)",          &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0.785398163397448279}},
    {"atan2(1,2)",          &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0.46364760900080609352}},
    {"atan2(2,1)",          &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=1.10714871779409040897}},
    {"atan2(3,4)",          &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0.64350110879328437097}},
    {"atan2(3+3,4*2)",      &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0.64350110879328437097}},
    {"atan2(3+3,(4*2))",    &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0.64350110879328437097}},
    {"atan2((3+3),4*2)",    &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0.64350110879328437097}},
    {"atan2((3+3),(4*2))",  &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0.64350110879328437097}},
    {"0/0",                 &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=NAN}},
    {"1%0",                 &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=NAN}},
    {"7%3",                 &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=1}},
    {"-7%3",                &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=-1}},
    {"5%0.5",               &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0}},
//    {"1%(1%0)",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=NAN}},
//    {"(1%0)%1",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=NAN}},
//    {"1/0",                 &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=INFINITY}},
    {"log(0)",              &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=-INFINITY}},
    {"pow(2,10000000)",     &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=INFINITY}},
    {".5",                  &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0.5}},
    {"0xaf",                &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0xaf}},
    {"0022",                &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0022}},
    {"0755 | 0001 != 0",    &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"1 << 70",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0}},
    {"1 << 3",              &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=8}},
    {"~-1",                 &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0}},
    {"~NAN",                &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=NAN}},
    {"NAN & 1",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=NAN}},
    {"5>4",                 &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"true",                &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"false",               &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"true && true",        &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"true && false",       &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"false && true",       &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"false && false",      &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"true || true",        &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"false || true",       &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"true || false",       &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"false || false",      &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"(2-1) && true",       &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"(1-1) || false",      &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"!(1+1)",              &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"isnan(NAN) && true",  &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"(1+1) ? 3 : 4",       &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3}},
    {"\"foo\" == \"foo\"",  &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"\"foo\" == 'foo'",    &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"\"foo\" == 'bar'",    &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"\"foo\" != 'bar'",    &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"\"a\" < \"b\"",       &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"\"b\" < \"a\"",       &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"'b' >= 'a'",          &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"2.5 == 5/2",          &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"\"Word\" =~ \"[Ww]o.*\"", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"'Word' =~ '[Ww]o.*'", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"'Word' =~ 'Word'",    &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"'Word' !~ 'Word'",    &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"64Ki",                &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=65536}},
    {"64Mi",                &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=67108864}},
    {"64Gi",                &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=68719476736}},
    {"64Ti",                &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=70368744177664}},
    {"64k",                 &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=64000}},
    {"64M",                 &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=64000000}},
    {"64G",                 &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=64000000000}},
    {"64T",                 &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=64000000000000}},
    {"6.4Ki",               &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=6553.6}},
    {"6.4k",                &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=6400}},
    {"\"5\" == 5",          &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"\"true\" == true",    &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"\"false\" == true",   &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"true == \"true\"",    &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"false == \"true\"",   &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"\"1\"+1",             &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=2}},
    {"-\"5\"",              &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=-5}},
    {"~\"5\" == ~5",        &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    /* The escaped quotes and backslashes do not extend the string. */
    {"\"a\\\\\" == \"a\\\\\"", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"\"a\\\"b\" == 'a\"b'", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"'it\\'s' == \"it's\"", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"'a\\.b' == \"a\\\\.b\"", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    /* The regular expressions are extended. */
    {"'b' =~ '^(a|b)$'", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"'aaa' =~ '^a+$'", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"5 =~ '^5$'", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"5 !~ '5'", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    /* A number and a string are compared as numbers. */
    {"'10' < 9", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"9 > '10'", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"'10' > 9", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"'10' < '9'", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"pow(2,10000000) == pow(2,10000000)", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    /* NaN is false. */
    {"NAN ? true : false", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"!NAN", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"NAN && true", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"2 + 1 << 3 == 10", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"'' ? true : false", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"'0' && true", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"2.5 =~ '^2[.]5$'", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"true =~ 'true'", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"-1 & 3", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3}},
    {"!1 & 2", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0}},
    {"~0 & 255", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=255}},
    {"-2 * 3", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=-6}},
    {"!true == false", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"0755 & ~0111", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0644}},
    {"~0", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=-1}},
    {"-8 >> 1", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=-4}},
    {"-8 >> 70", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=-1}},
    {"1 << 63 < 0", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"1 << -1", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=NAN}},
    {"0xffffffffffffffff", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0x1p64}},
    {"9007199254740993 - 9007199254740992", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=1}},
    {"9007199254740993 == 9007199254740992", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"9007199254740993 > 9007199254740992.0", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"9007199254740992.0 < 9007199254740993", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"3 < 3.5", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"3.5 > 3", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"-3 > -3.5", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"9223372036854775807 + 1", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0x1p63}},
    {"9223372036854775807 * 2", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0x1p64}},
    {"9223372036854775807 < 1e30", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"9223372036854775807 > -1e30", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"(-9223372036854775807 - 1) / -1", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0x1p63}},
    {"(-9223372036854775807 - 1) % -1", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0}},
    {"-(-9223372036854775807 - 1)", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0x1p63}},
    {"abs(-9223372036854775807 - 1)", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0x1p63}},
    {"99999999999999999999 == 1e20", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"7/2", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3.5}},
    {"6/2", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3}},
    {"7 % 0", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=NAN}},
    {"1.2345s", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=1.2345}},
    {"1.5ms", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=0.0015}},
    {"1h30m", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=5400}},
    {"1.25m", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=75}},
    {"1y2w3d4h5m6s7ms", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=(365+14+3)*86400.0+4*3600+5*60+6.007}},
    {"1.33333333333333333333333333333333333333333333333333333333333333333333333333333333s", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=4.0/3.0}},
    {"max(NAN, 1)", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=NAN}},
    {"max(1, NAN)", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=NAN}},
    {"min(1, NAN)", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=NAN}},
    {"max(1, 3, 2)", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3}},
    {"min(3, 1.5, 2)", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=1.5}},
    {"max('10', 9)", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=10}},
    {"max([1, 5, 2])", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=5}},
    {"sum([1, 2, 3], x => x * x)", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=14}},
    {"2 in [1, 2, 3]", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"5 in [1, 2, 3]", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"5 in []", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"'b' in ['a', 'b']", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"!(5 in [1])", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"2 in [1 + 1]", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"1 in [0, 1] && true", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"any([1, 2], x => x in [x + 1, 2])", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"all([[1, 2], [1, 3]], l => 1 in l)", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"sum([[1, 2], [3]], l => sum(l))", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=6}},
    {"sum([[1, 2], [3]], l => l.length)", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3}},
    {"sum([1, 2], x => sum([[x, 10]], l => l[0] + l[1]))", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=23}},
    {"contains('foobar', 'oba')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"contains('foobar', 'x')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"startswith('foobar', 'foo')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"startswith('fo', 'foo')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"endswith('foobar', 'bar')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"endswith('ar', 'bar')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"iequals('Example.COM', 'example.com')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"iequals('a', 'ab')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"startswith(404, 4)", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"defined(1)", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"1 ?? 2", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=1}},
    {"1 ?? 2 == 1", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"sum([1, 2], e => e)", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3}},
    {"e > 2", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"sum([1, 2], sum => sum)", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3}},
    {"sum([4], count => count + count([1]))", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=5}},
    {"filter([1, 2, 3, 4], x => x > 2).length", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=2}},
    {"filter([1, 2, 3, 4], x => x > 2)[0]", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3}},
    {"filter([1, 2, 3, 4], x => x > 2)[1]", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=4}},
    {"filter([0, 5, '', 'a']).length", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=2}},
    {"sum(filter([1, 2, 3, 4], x => x % 2 == 0), x => x * x)", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=20}},
    {"sum(filter(filter([1, 2, 3, 4, 5], x => x > 1), x => x < 5))", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=9}},
    {"sum([1, 2], x => filter([1, 2, 3], y => y > x)[0])", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=5}},
    {"sum([1, 2], x => sum(filter([1, 2, 3], y => y > x), y => y * x))", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=11}},
    {"sum(filter([[1, 2], [3], [4, 5]], l => l.length == 2), l => l[0])", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=5}},
    {"filter(filter([[1, 2], [3]], l => 3 in l)[0])[0]", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=3}},
    {"max(filter([3, 9, 5], x => x < 9))", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=5}},
    {"count(filter([1, 2, 3], x => x > 1), x => x > 2)", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=1}},
    {"3 in filter([1, 3], x => x > 1) && !(1 in filter([1, 3], x => x > 1))", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"!any(filter([1], x => x > 1))", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"incidr('192.0.2.1', '192.0.2.0/24')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"incidr('192.0.3.1', '192.0.2.0/24')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"incidr('192.0.3.1', '192.0.2.0/23')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"incidr('192.0.4.1', '192.0.2.0/23')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"incidr('192.0.2.1', '192.0.2.1')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"incidr('192.0.2.2', '192.0.2.1')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"incidr('10.1.2.3', '0.0.0.0/0')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"incidr('10.1.2.3', '10.1.2.3/32')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"incidr('10.1.2.129', '10.1.2.200/25')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"incidr('2001:db8::1', '2001:db8::/32')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"incidr('2001:DB8:0:0::1', '2001:db8::1')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"incidr('2001:db9::1', '2001:db8::/31')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"incidr('2001:dba::1', '2001:db8::/31')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"incidr('::1', '0.0.0.0/0')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"incidr('1.2.3.4', '::/0')", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"defined(incidr('1.2.3', '1.2.3.0/24'))", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"defined(incidr('', '1.2.3.0/24'))", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
    {"any(['10.0.0.0/8', '192.168.0.0/16'], n => incidr('192.168.1.1', n))", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"sum(['a', 'bcd', ''], x => x.length)", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=4}},
    {"'5' == 5 && 5 in ['5']", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"true in ['true']", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"'x' in ['x', 5]", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"floor(2.5)", &(expr_value_t){.type=EXPR_VALUE_NUMBER, .number=2}},
    {"floor(9007199254740993) == 9007199254740993", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    {"'foo' ? true : false", &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=true}},
    { NULL,                 &(expr_value_t){.type=EXPR_VALUE_BOOLEAN, .boolean=false}},
};

/* Structures of the test with the same layout of the ones of a plugin. */
typedef struct {
    int type;
    double ttl;
    const char *address;
} test_rr_t;

typedef struct {
    size_t answer_len;
    test_rr_t *answer;
    size_t names_len;
    const char **names;
    size_t numbers_len;
    double *numbers;
} test_response_t;

enum { TEST_TYPE_A = 1, TEST_TYPE_MX = 15 };

enum { TEST_RR_TYPE, TEST_RR_TTL, TEST_RR_A, TEST_RR_ADDRESS };

static expr_value_t test_rr_get(void *obj, int magic);

static const expr_prop_t test_a_props[] = {
    EXPR_GETTER_STRING("address", test_rr_get, TEST_RR_ADDRESS),
};
static const expr_class_t test_a_class = EXPR_CLASS("a", test_a_props);

static const expr_prop_t test_bad_props[] = {
    EXPR_GETTER_NUMBER("ttl", test_rr_get, TEST_RR_TTL),
};
static const expr_class_t test_bad_class = EXPR_CLASS("bad", test_bad_props);

static expr_value_t test_rr_get(void *obj, int magic)
{
    test_rr_t *rr = obj;

    switch (magic) {
    case TEST_RR_TYPE:
        return expr_number(rr->type);
    case TEST_RR_TTL:
        return expr_number(rr->ttl);
    case TEST_RR_A:
        return rr->type == TEST_TYPE_A ? expr_object(&test_a_class, rr) : expr_undefined();
    case TEST_RR_ADDRESS:
        return expr_string(rr->address);
    }

    return expr_undefined();
}

static const expr_prop_t test_rr_props[] = {
    EXPR_GETTER_NUMBER("type", test_rr_get, TEST_RR_TYPE),
    EXPR_GETTER_NUMBER("ttl", test_rr_get, TEST_RR_TTL),
    EXPR_GETTER_NUMBER("time", test_rr_get, TEST_RR_TTL),
    EXPR_GETTER_OBJECT("a", test_rr_get, TEST_RR_A, &test_a_class),
    /* Declared as an object of other class. */
    EXPR_GETTER_OBJECT("bad", test_rr_get, TEST_RR_A, &test_bad_class),
};
static const expr_class_t test_rr_class = EXPR_CLASS("rr", test_rr_props);

enum { TEST_RESPONSE_ANSWER, TEST_RESPONSE_NAMES, TEST_RESPONSE_NUMBERS, TEST_RESPONSE_EMPTY };

static expr_value_t test_names_index(void *data, size_t idx)
{
    return expr_string(((const char **)data)[idx]);
}

static expr_value_t test_numbers_index(void *data, size_t idx)
{
    return expr_number(((double *)data)[idx]);
}

static expr_value_t test_response_get(void *obj, int magic)
{
    test_response_t *response = obj;

    switch (magic) {
    case TEST_RESPONSE_ANSWER:
        return expr_array(&test_rr_class, response->answer, response->answer_len,
                          sizeof(*response->answer));
    case TEST_RESPONSE_NAMES:
        return expr_array_index(NULL, test_names_index, response->names, response->names_len);
    case TEST_RESPONSE_NUMBERS:
        return expr_array_index(NULL, test_numbers_index, response->numbers, response->numbers_len);
    case TEST_RESPONSE_EMPTY:
        return expr_array(&test_rr_class, NULL, 0, sizeof(test_rr_t));
    }

    return expr_undefined();
}

static const expr_prop_t test_response_props[] = {
    EXPR_GETTER_ARRAY("answer", test_response_get, TEST_RESPONSE_ANSWER, &test_rr_class),
    EXPR_GETTER_ARRAY("names", test_response_get, TEST_RESPONSE_NAMES, NULL),
    EXPR_GETTER_ARRAY("numbers", test_response_get, TEST_RESPONSE_NUMBERS, NULL),
    EXPR_GETTER_ARRAY("empty", test_response_get, TEST_RESPONSE_EMPTY, &test_rr_class),
};
static const expr_class_t test_response_class = EXPR_CLASS("response", test_response_props);

static expr_value_t eval_ctx(const expr_ctx_t *ctx, const char *str)
{
    char errbuf[256];
    expr_t *expr = expr_compile(ctx, str, errbuf, sizeof(errbuf));
    if (expr == NULL) {
        printf("# '%s': %s\n", str, errbuf);
        /* No test expects an array as result. */
        return expr_array(NULL, NULL, 0, 0);
    }

    expr_value_t value = expr_eval(expr);
    /* The string may be in the expression. */
    if (value.type == EXPR_VALUE_STRING)
        value = expr_undefined();

    expr_free(expr);
    return value;
}

static bool is_number(expr_value_t value)
{
    return (value.type == EXPR_VALUE_INTEGER) || (value.type == EXPR_VALUE_NUMBER);
}

static int eval_boolean(char *str)
{
    expr_value_t value = eval_ctx(NULL, str);
    return value.type == EXPR_VALUE_BOOLEAN ? value.boolean : -1;
}

static double eval_double(char *str)
{
    expr_value_t value = eval_ctx(NULL, str);
    /* Not NaN, that is a valid result. */
    return is_number(value) ? expr_value_to_number(value) : -12345.0;
}

static double eval_double_arg2(char *str, char *name1, double value1, char *name2, double value2)
{
    expr_ctx_t *ctx = expr_ctx_alloc();
    expr_set_number(ctx, name1, value1);
    if (name2 != NULL)
        expr_set_number(ctx, name2, value2);

    expr_value_t value = eval_ctx(ctx, str);
    expr_ctx_free(ctx);
    return is_number(value) ? expr_value_to_number(value) : -12345.0;
}

static double eval_double_arg1(char *str, char *name, double value)
{
    return eval_double_arg2(str, name, value, NULL, 0);
}

DEF_TEST(expr_eval_functions)
{
    char buffer[256];
    for (double x = -5; x < 5; x += .5) {
        snprintf(buffer, sizeof(buffer), "abs(%g)", x);
        EXPECT_EQ_DOUBLE_STR(fabs(x), eval_double_arg1("abs(x)", "x", x), buffer);
        snprintf(buffer, sizeof(buffer), "acos(%g)", x);
        EXPECT_EQ_DOUBLE_STR(acos(x), eval_double_arg1("acos(x)", "x", x), buffer);
        snprintf(buffer, sizeof(buffer), "asin(%g)", x);
        EXPECT_EQ_DOUBLE_STR(asin(x), eval_double_arg1("asin(x)", "x", x), buffer);
        snprintf(buffer, sizeof(buffer), "atan(%g)", x);
        EXPECT_EQ_DOUBLE_STR(atan(x), eval_double_arg1("atan(x)", "x", x), buffer);
        snprintf(buffer, sizeof(buffer), "ceil(%g)", x);
        EXPECT_EQ_DOUBLE_STR(ceil(x), eval_double_arg1("ceil(x)", "x", x), buffer);
        snprintf(buffer, sizeof(buffer), "cos(%g)", x);
        EXPECT_EQ_DOUBLE_STR(cos(x), eval_double_arg1("cos(x)", "x", x), buffer);
        snprintf(buffer, sizeof(buffer), "cosh(%g)", x);
        EXPECT_EQ_DOUBLE_STR(cosh(x), eval_double_arg1("cosh(x)", "x", x), buffer);
        snprintf(buffer, sizeof(buffer), "exp(%g)", x);
        EXPECT_EQ_DOUBLE_STR(exp(x), eval_double_arg1("exp(x)", "x", x), buffer);
        snprintf(buffer, sizeof(buffer), "floor(%g)", x);
        EXPECT_EQ_DOUBLE_STR(floor(x), eval_double_arg1("floor(x)", "x", x), buffer);
        snprintf(buffer, sizeof(buffer), "log(%g)", x);
        EXPECT_EQ_DOUBLE_STR(log(x), eval_double_arg1("log(x)", "x", x), buffer);
        snprintf(buffer, sizeof(buffer), "log10(%g)", x);
        EXPECT_EQ_DOUBLE_STR(log10(x), eval_double_arg1("log10(x)", "x", x), buffer);
        snprintf(buffer, sizeof(buffer), "sin(%g)", x);
        EXPECT_EQ_DOUBLE_STR(sin(x), eval_double_arg1("sin(x)", "x", x), buffer);
        snprintf(buffer, sizeof(buffer), "sinh(%g)", x);
        EXPECT_EQ_DOUBLE_STR(sinh(x), eval_double_arg1("sinh(x)", "x", x), buffer);
        snprintf(buffer, sizeof(buffer), "sqrt(%g)", x);
        EXPECT_EQ_DOUBLE_STR(sqrt(x), eval_double_arg1("sqrt(x)", "x", x), buffer);
        snprintf(buffer, sizeof(buffer), "tan(%g)", x);
        EXPECT_EQ_DOUBLE_STR(tan(x), eval_double_arg1("tan(x)", "x", x), buffer);
        snprintf(buffer, sizeof(buffer), "tanh(%g)", x);
        EXPECT_EQ_DOUBLE_STR(tanh(x), eval_double_arg1("tanh(x)", "x", x), buffer);

        for (double y = -2; y < 2; y += .5) {
            if (fabs(x) < 0.01) break;
            snprintf(buffer, sizeof(buffer), "atan2(%g, %g)", x, y);
            EXPECT_EQ_DOUBLE_STR(atan2(x, y), eval_double_arg2("atan2(x,y)", "x", x, "y", y), buffer);
            snprintf(buffer, sizeof(buffer), "pow(%g, %g)", x, y);
            EXPECT_EQ_DOUBLE_STR(pow(x, y), eval_double_arg2("pow(x,y)", "x", x, "y", y), buffer);
        }
    }

    return 0;
}

DEF_TEST(expr_eval)
{
    for (size_t i = 0; expr_test[i].expr != NULL; i++) {
        switch(expr_test[i].result->type) {
        case EXPR_VALUE_NUMBER:
            EXPECT_EQ_DOUBLE_STR(expr_test[i].result->number,
                                 eval_double(expr_test[i].expr), expr_test[i].expr);
            break;
        case EXPR_VALUE_BOOLEAN:
            EXPECT_EQ_INT_STR(expr_test[i].result->boolean,
                              eval_boolean(expr_test[i].expr), expr_test[i].expr);
            break;
        default:
            break;
        }
    }

    return 0;
}

static int check_invalid(const expr_ctx_t *ctx, const char *str, const char *msg)
{
    char errbuf[256];
    expr_t *expr = expr_compile(ctx, str, errbuf, sizeof(errbuf));
    EXPECT_EQ_PTR(NULL, expr);
    OK1(strstr(errbuf, msg) != NULL, errbuf);
    return 0;
}

DEF_TEST(expr_parse_error)
{
    struct {
        char *expr;
        char *msg;
    } tests[] = {
        {"", "line 1 column 1: syntax error, unexpected end of expression"},
        {"1 2", "line 1 column 3: syntax error, unexpected number"},
        {"1 +\n  )", "line 2 column 3: syntax error, unexpected )"},
        {"(1", "syntax error"},
        {"1 + 2 )", "syntax error"},
        {"true true", "syntax error"},
        {"foo bar", "unexpected name"},
        {"'foo' + 'bar' * (foo.bar", "syntax error"},
        {"@1", "line 1 column 1: syntax error, unexpected invalid character"},
        {"1 + $ 2", "line 1 column 5: syntax error, unexpected invalid character"},
        {"\"foo", "line 1 column 1: syntax error, unexpected unterminated string"},
        {"'foo\\'", "unexpected unterminated string"},
        {"1 = 1", "syntax error"},
        {"1 < 2 < 3", "syntax error"},
        {"1 in [1] in [1]", "syntax error"},
        {"any(x, y =>)", "syntax error"},
        {"any(x, 1 => 1)", "syntax error"},
        {"any(x, y => y", "syntax error"},
        {"any(x, y => y, z)", "syntax error"},
        {"any(x => x)", "syntax error"},
        {"x => x", "syntax error"},
        {"a.", "syntax error"},
        {"a.1", "syntax error"},
        {"a..b", "syntax error"},
        {"a[", "syntax error"},
        {"a[]", "syntax error"},
        {"[1,]", "syntax error"},
        {"[1", "syntax error"},
        {"any()", "line 1 column 1: wrong number of arguments of the function 'any'"},
        {"any([1], [2])", "wrong number of arguments of the function 'any'"},
        {"1 + sin(1, 2)", "line 1 column 5: wrong number of arguments of the function 'sin'"},
        {"time(1)", "wrong number of arguments of the function 'time'"},
        {"sin(1, x => x)", "wrong use of '=>' in the arguments of the function 'sin'"},
        {"max(1, 2, x => x)", "wrong use of '=>' in the arguments of the function 'max'"},
        {"nosuch(1)", "line 1 column 1: unknown function 'nosuch'"},
        {"'foo' =~ '('", "line 1 column 10: invalid regex '('"},
        {NULL, "missing expression"},
    };

    for (size_t i = 0; i < sizeof(tests)/sizeof(tests[0]); i++)
        CHECK_ZERO(check_invalid(NULL, tests[i].expr, tests[i].msg));

    return 0;
}

DEF_TEST(expr_check)
{
    struct {
        char *expr;
        char *msg;
    } tests[] = {
        {"1 + nosuch", "line 1 column 5: unknown variable 'nosuch'"},
        {"any(nosuch, r => r)", "unknown variable 'nosuch'"},
        {"any(response.answer, r => s)", "unknown variable 's'"},
        /* The variable of the function only exists inside the function. */
        {"any(r, r => r)", "unknown variable 'r'"},
        {"any([1], r => r) && r", "column 21: unknown variable 'r'"},
        {"response.anwser", "line 1 column 10: unknown property 'anwser' of 'response'"},
        {"response.answer[0].tll", "column 20: unknown property 'tll' of 'rr'"},
        {"response.answer[0].a.adress", "unknown property 'adress' of 'a'"},
        {"any(response.answer, r => r.tll > 1)", "unknown property 'tll' of 'rr'"},
        {"any(response.answer, r => any(response.answer, s => s.tll == r.ttl))",
         "unknown property 'tll' of 'rr'"},
        {"(num ? response.answer : response.empty).length", "syntax error"},
        {"any(num ? response.answer : response.empty, r => r.tll)",
         "unknown property 'tll' of 'rr'"},
        {"any([response.answer[0]], r => r.tll)", "unknown property 'tll' of 'rr'"},
        {"response.answer.ttl", "unknown property 'ttl' of an array"},
        {"filter(response.answer, r => r.tll > 1)", "unknown property 'tll' of 'rr'"},
        {"filter(response.answer, r => true)[0].tll", "unknown property 'tll' of 'rr'"},
        {"filter(response.answer, r => true).ttl", "unknown property 'ttl' of an array"},
        {"filter(response.answer, r => true) == 1", "an array can not be used as a value"},
        {"filter(num)", "it is not an array"},
        {"max(response.names)[0]", "it is not an array"},
        {"time().foo", "'foo': it is not the property of an object"},
        {"num.foo", "'foo': it is not the property of an object"},
        {"num[0]", "it is not an array"},
        {"any(num)", "line 1 column 5: it is not an array"},
        {"any(response, r => r)", "it is not an array"},
        {"1 in num", "it is not an array"},
        /* Comparisons that are never true. */
        {"num == 'MX'", "line 1 column 8: the string 'MX' can not be compared with a number"},
        {"'MX' != num", "line 1 column 1: the string 'MX' can not be compared with a number"},
        {"num == ''", "the string '' can not be compared with a number"},
        {"response.answer[0].ttl > 'x'", "the string 'x' can not be compared with a number"},
        {"any(response.answer, r => r.type in [1, 'MX'])",
         "column 41: the string 'MX' can not be compared with a number"},
        {"'MX' in [1, 2]", "the string 'MX' can not be compared with a number"},
        {"(1 == 1) == 'yes'", "the string 'yes' can not be compared with a boolean"},
        {"defined(num) in ['yes']", "the string 'yes' can not be compared with a boolean"},
        {"count([1], x => x.length)", "'length': it is not the property of an object"},
        {"str.size", "unknown property 'size' of a string"},
        {"num.length", "'length': it is not the property of an object"},
        {"'a' + 'b'", "the string 'a' is not a number"},
        {"1 + '1x'", "line 1 column 5: the string '1x' is not a number"},
        {"-'a'", "the string 'a' is not a number"},
        {"sin('a')", "the string 'a' is not a number"},
        {"max(1, 'a')", "the string 'a' is not a number"},
        {"sum([1], x => 'a')", "the string 'a' is not a number"},
        {"response.answer['0']", "the index of an array has to be a number"},
        {"incidr(str, '10.0.0.0/33')", "line 1 column 13: invalid network '10.0.0.0/33'"},
        {"incidr(str, '::/129')", "invalid network"},
        {"incidr(str, '10.0.0/8')", "invalid network"},
        {"incidr(str, '10.0.0.0/')", "invalid network"},
        {"incidr(str, '10.0.0.0/+8')", "invalid network"},
        {"incidr(str, '10.0.0.0/8 ')", "invalid network"},
        {"incidr(str, '')", "invalid network"},
        /* An object or an array is not a condition. */
        {"response", "line 1 column 1: an object can not be used as a result"},
        {"response.answer", "an array can not be used as a result"},
        {"filter(response.answer, r => r.ttl > 1)", "an array can not be used as a result"},
        {"[1]", "an array can not be used as a result"},
        {"!response.answer", "an array can not be used as a condition"},
        {"num && response.answer", "line 1 column 17: an array can not be used as a condition"},
        {"response || num", "an object can not be used as a condition"},
        {"response ? 1 : 2", "an object can not be used as a condition"},
        {"any(response.answer)", "an object can not be used as a condition"},
        {"all(response.answer, r => r)", "line 1 column 27: an object can not be used as a condition"},
        {"count([[1]], l => [l])", "an array can not be used as a condition"},
        {"sum(response.answer)", "an object can not be used as a value"},
        {"num in response.answer", "an object can not be used as a value in the array"},
        {"response == 1", "line 1 column 1: an object can not be used as a value"},
        {"1 + response.answer", "an array can not be used as a value"},
        {"response.answer =~ 'a'", "an array can not be used as a value"},
        {"sin(response)", "an object can not be used as a value"},
        {"max(1, response.answer)", "an array can not be used as a value"},
        {"response.names[response]", "an object can not be used as a value"},
    };

    test_response_t response = {0};
    expr_ctx_t *ctx = expr_ctx_alloc();
    CHECK_NOT_NULL(ctx);
    CHECK_ZERO(expr_set_number(ctx, "num", 5));
    CHECK_ZERO(expr_set_string(ctx, "str", "abc"));
    CHECK_ZERO(expr_set_object(ctx, "response", &test_response_class, &response));
    for (size_t i = 0; i < sizeof(tests)/sizeof(tests[0]); i++)
        CHECK_ZERO(check_invalid(ctx, tests[i].expr, tests[i].msg));
    expr_ctx_free(ctx);

    /* The message is truncated to the size of the buffer. */
    char errbuf[8];
    EXPECT_EQ_PTR(NULL, expr_compile(NULL, "nosuch", errbuf, sizeof(errbuf)));
    EXPECT_EQ_STR("line 1 ", errbuf);
    EXPECT_EQ_PTR(NULL, expr_compile(NULL, "nosuch", NULL, 0));

    return 0;
}

DEF_TEST(expr_depth)
{
    enum { TERMS = 100000 };

    char *str = malloc(TERMS * 2 + 2);
    CHECK_NOT_NULL(str);

    /* Left and right recursion, and a long list that is not deep. */
    for (size_t i = 0; i < TERMS; i++)
        memcpy(str + i * 2, "1+", 2);
    memcpy(str + TERMS * 2, "1", 2);
    CHECK_ZERO(check_invalid(NULL, str, "the expression is too complex"));

    memset(str, '!', TERMS);
    memcpy(str + TERMS, "1", 2);
    EXPECT_EQ_PTR(NULL, expr_compile(NULL, str, NULL, 0));

    memcpy(str, "1 in [", 6);
    for (size_t i = 0; i < 10000; i++)
        memcpy(str + 6 + i * 2, "0,", 2);
    memcpy(str + 20006, "1]", 3);
    expr_t *expr = expr_compile(NULL, str, NULL, 0);
    CHECK_NOT_NULL(expr);
    EXPECT_EQ_INT(true, expr_value_to_bool(expr_eval(expr)));
    expr_free(expr);

    /* Nested filters. */
    size_t len = 0;
    for (size_t i = 0; i < 450; i++)
        len += (size_t)snprintf(str + len, TERMS * 2 - len, "filter(");
    len += (size_t)snprintf(str + len, TERMS * 2 - len, "[1, 0]");
    for (size_t i = 0; i < 450; i++)
        len += (size_t)snprintf(str + len, TERMS * 2 - len, ", x => x)");
    snprintf(str + len, TERMS * 2 - len, "[0] == 1");
    expr = expr_compile(NULL, str, NULL, 0);
    CHECK_NOT_NULL(expr);
    EXPECT_EQ_INT(true, expr_value_to_bool(expr_eval(expr)));
    expr_free(expr);

    free(str);

    return 0;
}

DEF_TEST(expr_ctx_values)
{
    expr_ctx_t *ctx = expr_ctx_alloc();
    CHECK_NOT_NULL(ctx);

    CHECK_ZERO(expr_set_number(ctx, "num", 5));
    CHECK_ZERO(expr_set_boolean(ctx, "flag", true));
    CHECK_ZERO(expr_set_string(ctx, "str", "abc"));
    EXPECT_EQ_INT(-1, expr_set_number(ctx, "num", 6));

    char *exprs[] = { "num == 5", "flag == true", "str == 'abc'", "str && true", "num ?? 0",
                      "str.length == 3", "str != 5", "!(str == 5)", "str in ['abc']" };
    for (size_t i = 0; i < sizeof(exprs)/sizeof(exprs[0]); i++)
        EXPECT_EQ_INT_STR(true, expr_value_to_bool(eval_ctx(ctx, exprs[i])), exprs[i]);

    expr_ctx_free(ctx);

    return 0;
}

DEF_TEST(expr_objects)
{
    test_rr_t answer[] = {
        {TEST_TYPE_A,  60,  "10.0.0.1"},
        {TEST_TYPE_A,  300, "10.0.0.2"},
        {TEST_TYPE_MX, 900, NULL},
    };
    const char *names[] = {"foo", "bar", "foobar"};
    double numbers[] = {1, 2, 3, 4};
    test_response_t response = {
        .answer_len = 3, .answer = answer, .names_len = 3, .names = names,
        .numbers_len = 4, .numbers = numbers,
    };

    expr_ctx_t *ctx = expr_ctx_alloc();
    CHECK_NOT_NULL(ctx);
    CHECK_ZERO(expr_set_number(ctx, "A", TEST_TYPE_A));
    CHECK_ZERO(expr_set_number(ctx, "MX", TEST_TYPE_MX));
    CHECK_ZERO(expr_set_number(ctx, "r", 1000));
    CHECK_ZERO(expr_set_value(ctx, "nothing", expr_undefined()));
    CHECK_ZERO(expr_set_object(ctx, "response", &test_response_class, &response));
    /* The same properties, but as global variables. */
    CHECK_ZERO(expr_set_global(ctx, &test_response_class, &response));
    EXPECT_EQ_INT(-1, expr_set_global(ctx, &test_response_class, NULL));

    struct {
        char *expr;
        double want;
    } tests[] = {
        {"response.answer.length", 3},
        {"answer.length", 3},
        {"response.answer[0].ttl", 60},
        {"response . answer [ 1 ] .\n ttl", 300},
        {"response.answer[response.answer.length - 1].ttl", 900},
        /* The functions are not reserved words after a dot. */
        {"response.answer[1].time", 300},
        {"numbers[numbers[0]]", 2},
        {"count(response.answer, r => r.type == A)", 2},
        {"count(response.answer, r => true)", 3},
        {"count(response.empty, r => true)", 0},
        {"sum(names, n => n.length)", 12},
        {"names[2].length", 6},
        {"sum(response.answer, r => r.ttl)", 1260},
        {"avg(response.answer, r => r.ttl)", 420},
        {"sum(numbers)", 10},
        {"avg(numbers)", 2.5},
        {"sum(empty, r => r.ttl)", 0},
        {"sum(numbers, x => x * x)", 30},
        {"sum(numbers, x => x > 2 ? x : 0)", 7},
        /* The undefined elements are ignored. */
        {"sum(answer, x => nothing)", 0},
        {"sum(answer, x => x.ttl > 60 ? x.ttl : nothing)", 1200},
        {"avg(answer, x => x.ttl > 60 ? x.ttl : nothing)", 600},
        {"max(answer, r => r.ttl)", 900},
        {"min(answer, r => r.ttl)", 60},
        {"max(numbers)", 4},
        {"avg(filter(answer, r => r.type == A), r => r.ttl)", 180},
        {"filter(answer, r => r.type == MX)[0].ttl", 900},
        /* An undefined condition is not fulfilled. */
        {"filter(answer, r => r.a.address != 'x').length", 2},
        {"filter(answer, r => nothing).length", 0},
        {"count(names, n => n =~ '^foo')", 2},
        /* Nested functions, the inner variable hides the outer one. */
        {"sum(numbers, x => sum(numbers, y => x * y))", 100},
        {"sum(numbers, x => sum(numbers, x => x))", 40},
        {"sum(numbers, x => sum(numbers, y => sum(numbers, z => x)))", 160},
        /* A variable of a function hides a global one. */
        {"sum(numbers, r => r) + r", 1010},
    };
    for (size_t i = 0; i < sizeof(tests)/sizeof(tests[0]); i++) {
        expr_value_t value = eval_ctx(ctx, tests[i].expr);
        EXPECT_EQ_INT(true, is_number(value));
        EXPECT_EQ_DOUBLE_STR(tests[i].want, expr_value_to_number(value), tests[i].expr);
    }

    struct {
        char *expr;
        bool want;
    } btests[] = {
        {"any(response.answer, r => r.type == A && r.a.address == '10.0.0.2')", true},
        {"any(response.answer, r => r.type == A && r.a.address == '10.0.0.3')", false},
        {"any(response.answer, r => r.a.address == '10.0.0.2')", true},
        {"all(response.answer, r => r.ttl >= 60)", true},
        {"all(response.answer, r => r.ttl >= 300)", false},
        {"all(response.answer, r => r.type != A || r.a.address =~ '^10[.]')", true},
        {"any(names, x => x == 'bar')", true},
        {"all(numbers, x => any(numbers, y => x == y))", true},
        {"all(numbers)", true},
        {"any(numbers, x => x > 3) && !any(numbers, x => x > 4)", true},
        /* Empty array. */
        {"any(response.empty, r => true)", false},
        {"response.empty.length == 0 || all(response.empty, r => r.ttl > 0)", true},
    };
    for (size_t i = 0; i < sizeof(btests)/sizeof(btests[0]); i++) {
        expr_value_t value = eval_ctx(ctx, btests[i].expr);
        EXPECT_EQ_INT(EXPR_VALUE_BOOLEAN, value.type);
        EXPECT_EQ_INT_STR(btests[i].want, value.boolean, btests[i].expr);
    }

    /* Any operation with an undefined value is undefined. */
    char *undefined[] = {
        "answer[3].ttl", "answer[-1].ttl", "answer[0.5].ttl", "answer[NAN].ttl",
        "answer[1e30].ttl", "answer[2].a.address", "nothing", "nothing.foo",
        "nothing[0]", "avg(empty, r => r.ttl)", "max(empty, r => r.ttl)", "min(empty, r => r.ttl)",
        "all(empty, r => true)", "all(answer, r => nothing)", "any(nothing)",
        "count(nothing)", "answer[3].ttl + 1", "1 - answer[3].ttl", "-answer[3].ttl",
        "~answer[3].ttl", "abs(answer[3].ttl)", "max(1, answer[3].ttl)", "answer[3].ttl & 1",
        "isnan(answer[3].ttl)", "contains(answer[2].a.address, 'x')", "nothing ?? nothing",
        "filter(nothing)", "filter(nothing, r => true)[0]", "filter(answer, r => r.ttl > 60)[2].ttl",
        "filter(empty, r => true)[0].ttl", "filter([1])[-1]", "all(filter(answer, r => false), r => true)",
        "max(filter(answer, r => r.ttl > 900), r => r.ttl)",
        "1 in [2, nothing]", "nothing in [1]", "nothing in []",
    };
    char *ops[] = { "== 1", "!= 1", "< 1", "<= 1", "> 1", ">= 1", "!= 2", "== false",
                    "!= true", "=~ '.*'", "!~ 'x'", "&& true", "|| false", "in [1]" };
    for (size_t i = 0; i < sizeof(undefined)/sizeof(undefined[0]); i++) {
        EXPECT_EQ_INT_STR(EXPR_VALUE_UNDEFINED, eval_ctx(ctx, undefined[i]).type, undefined[i]);
        for (size_t j = 0; j < sizeof(ops)/sizeof(ops[0]); j++) {
            char buffer[256];
            snprintf(buffer, sizeof(buffer), "(%s) %s", undefined[i], ops[j]);
            EXPECT_EQ_INT_STR(EXPR_VALUE_UNDEFINED, eval_ctx(ctx, buffer).type, buffer);
            snprintf(buffer, sizeof(buffer), "!((%s) %s)", undefined[i], ops[j]);
            EXPECT_EQ_INT_STR(EXPR_VALUE_UNDEFINED, eval_ctx(ctx, buffer).type, buffer);
            EXPECT_EQ_INT_STR(false, expr_value_to_bool(eval_ctx(ctx, buffer)), buffer);
        }
    }

    struct {
        char *expr;
        bool want;
    } utests[] = {
        {"nothing && false", false},
        {"false && nothing", false},
        {"nothing || true", true},
        {"true || nothing", true},
        {"nothing ? false : true", true},
        {"defined(nothing)", false},
        {"!defined(nothing)", true},
        {"defined(answer[2].a)", false},
        {"defined(answer[1].a.address)", true},
        {"defined(answer)", true},
        /* The type is not known when the expression is compiled. */
        {"(nothing ?? answer) ? false : true", true},
        {"defined(!(nothing ?? answer))", false},
        {"nothing ?? true", true},
        {"nothing ?? nothing ?? true", true},
        {"answer[9].ttl ?? 0 == 0", true},
        {"2 in [nothing, 2]", true},
        /* any is always defined, the undefined elements are not true. */
        {"any(answer, r => r.a.address == '10.0.0.3')", false},
        {"!any(answer, r => r.a.address == '10.0.0.3')", true},
        {"!any(empty, r => true)", true},
        /* all ignores the undefined elements. */
        {"all(answer, r => r.a.address =~ '^10[.]')", true},
        {"all(answer, r => r.a.address =~ '1$')", false},
        /* The class of the value is not the declared one. */
        {"defined(answer[0].bad.ttl)", false},
        {"1 in (nothing ?? [1])", true},
    };
    for (size_t i = 0; i < sizeof(utests)/sizeof(utests[0]); i++) {
        expr_value_t value = eval_ctx(ctx, utests[i].expr);
        EXPECT_EQ_INT(EXPR_VALUE_BOOLEAN, value.type);
        EXPECT_EQ_INT_STR(utests[i].want, value.boolean, utests[i].expr);
    }

    /* The expression does not need the context, and it sees the new data. */
    char errbuf[256];
    expr_t *expr = expr_compile(ctx, "all(response.answer, r => r.ttl >= 300)",
                                errbuf, sizeof(errbuf));
    expr_ctx_free(ctx);
    CHECK_NOT_NULL(expr);
    EXPECT_EQ_INT(false, expr_value_to_bool(expr_eval(expr)));
    answer[0].ttl = 300;
    EXPECT_EQ_INT(true, expr_value_to_bool(expr_eval(expr)));
    response.answer_len = 0;
    response.answer = NULL;
    EXPECT_EQ_INT(false, expr_value_to_bool(expr_eval(expr)));
    expr_free(expr);

    return 0;
}

int main(void)
{
    RUN_TEST(expr_eval);
    RUN_TEST(expr_parse_error);
    RUN_TEST(expr_check);
    RUN_TEST(expr_depth);
    RUN_TEST(expr_eval_functions);
    RUN_TEST(expr_ctx_values);
    RUN_TEST(expr_objects);

    END_TEST;
}
