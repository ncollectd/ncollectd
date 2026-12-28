/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

/* Make the allocations of a test fail, one by one:
 *
 *     long n = 0;
 *     do {
 *         test_alloc_fail(++n, false);
 *         thing = thing_create();
 *     } while (test_alloc_restore());
 *
 * In the last turn there are less than n allocations, and none of them fails.
 *
 * The program has to be linked with TEST_ALLOC_OPTIONS (see cmake/CheckLinkerWrap.cmake):
 * the linker replaces the functions of the C library with the ones of this file, also in
 * the libraries of the project that the program uses. */

#include <stdbool.h>
#include <stddef.h>

/* The compiler knows that malloc does not write in the variables of the program, and it
 * would not read them again after a call: they are volatile */
static volatile long test_alloc_count;
static volatile long test_alloc_fail_at;
static volatile bool test_alloc_fail_more;

/* The allocation number n from now fails, and with more also all the ones after it */
static inline void test_alloc_fail(long n, bool more)
{
    test_alloc_count = 0;
    test_alloc_fail_more = more;
    test_alloc_fail_at = n;
}

/* The allocations do not fail any more. It returns true if there was one that failed. */
static inline bool test_alloc_restore(void)
{
    bool failed = (test_alloc_fail_at > 0) && (test_alloc_count >= test_alloc_fail_at);
    test_alloc_fail_at = 0;
    return failed;
}

/* What is between these two does not fail and is not counted: it is of the test itself */
static inline long test_alloc_pause(void)
{
    long n = test_alloc_fail_at;
    test_alloc_fail_at = 0;
    return n;
}

static inline void test_alloc_resume(long n)
{
    test_alloc_fail_at = n;
}

static inline bool test_alloc_fails(void)
{
    if (test_alloc_fail_at == 0)
        return false;
    test_alloc_count = test_alloc_count + 1;
    return test_alloc_fail_more ? test_alloc_count >= test_alloc_fail_at
                                : test_alloc_count == test_alloc_fail_at;
}

void *__real_malloc(size_t size);
void *__real_calloc(size_t num, size_t size);
void *__real_realloc(void *ptr, size_t size);
char *__real_strdup(const char *str);
char *__real_strndup(const char *str, size_t size);

/* used: only the linker knows who calls them, and with LTO they would be removed */

__attribute__((used)) void *__wrap_malloc(size_t size)
{
    return test_alloc_fails() ? NULL : __real_malloc(size);
}

__attribute__((used)) void *__wrap_calloc(size_t num, size_t size)
{
    return test_alloc_fails() ? NULL : __real_calloc(num, size);
}

__attribute__((used)) void *__wrap_realloc(void *ptr, size_t size)
{
    return test_alloc_fails() ? NULL : __real_realloc(ptr, size);
}

__attribute__((used)) char *__wrap_strdup(const char *str)
{
    return test_alloc_fails() ? NULL : __real_strdup(str);
}

__attribute__((used)) char *__wrap_strndup(const char *str, size_t size)
{
    return test_alloc_fails() ? NULL : __real_strndup(str, size);
}
