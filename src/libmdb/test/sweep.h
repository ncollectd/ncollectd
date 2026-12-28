/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

/* Some tests try all the cases of something: every bit of a file changed,
 * the power cut after every operation of the files, every one of those
 * operations failing. All of them take minutes, and a functional test has
 * to end soon: the file of the test is built twice.
 *
 * - The functional test, name_test, tries some of the cases: enough to run
 *   all the code of the test and to find what is plainly wrong.
 * - The fuzzer, fuzz_libmdb_name_sweep, is the same file built again with
 *   TEST_SWEEP defined (see CMakeLists.txt): it tries all of them. It is
 *   run with "make fuzz".
 *
 * So a case that only the fuzzer finds is fixed and stays tried.
 */
#ifdef TEST_SWEEP
#define SWEEP 1
#else
#define SWEEP 0
#endif

/* A number of cases, or a size: all of them in the fuzzer, some in the
 * test. */
#define SWEEP_NUM(all, some) (SWEEP ? (all) : (some))

/* Says if the case number i is tried: all of them in the fuzzer, one of
 * every n in the test. */
#define SWEEP_PICK(i, n) (SWEEP || (((i) % (n)) == 0))
