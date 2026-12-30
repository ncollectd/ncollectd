/* SPDX-License-Identifier: GPL-2.0-only                             */
/* SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín       */
/* SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com> */

#pragma once

/* The fuzzer of the programs that read what comes from outside, as a file or
 * a text, for the compilers that do not have one, as gcc: with libFuzzer or
 * AFL++ only the function LLVMFuzzerTestOneInput of the program is used, and
 * not this. The programs are added with add_fuzzed_library and
 * add_input_fuzzer (see the CMakeLists.txt of the first directory).
 *
 * It starts with inputs that are right, the ones that the program adds with
 * fuzz_corpus_add, changes them at random and keeps the ones that run code
 * that was not run before, if the compiler says what is run: the code that
 * is read is built with -fsanitize-coverage=trace-pc, and this file is not.
 * That code is also built with FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION,
 * to read the inputs without looking at their CRC, if they have one: nearly
 * no change would pass it. The fuzzer is run with the sanitizers, that are the ones that
 * see what is wrong.
 *
 * The program has, before it includes this file:
 *
 *   int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
 *   static size_t fuzz_place(const uint8_t *data, size_t size);
 *
 * that reads an input, and that says which byte of an input is changed (see
 * fuzz_place_any). If the inputs have pages it also defines their size,
 * FUZZ_PAGE: some of the changes move, delete and add them. Its main function calls fuzz_options, adds its inputs,
 * that are made with the seed, and calls fuzz_loop:
 *
 *   program [-t seconds] [-s seed] [-o file] [-c directory] [input...]
 *
 * The input that fails is written in the file of -o. The seed is another one
 * every time, and it is printed: -s runs the program with the same one. The
 * inputs that are kept are written in the directory of -c, and the next time
 * the program starts with them too. With the files of some inputs the program
 * only reads them, one after another: it is how an input that failed is run
 * again.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FUZZ_MAP_SIZE (1 << 16)
#define FUZZ_INPUT_MAX (1 << 20)
#define FUZZ_CORPUS_MAX 4096
#define FUZZ_CORPUS_BYTES (128 << 20)

/* What was run in this input, and in all of them */
static uint8_t fuzz_map[FUZZ_MAP_SIZE];
static uint8_t fuzz_seen[FUZZ_MAP_SIZE];
static uintptr_t fuzz_prev;
static bool fuzz_coverage;

/* The function that the compiler calls in every block of the code that is
 * built with -fsanitize-coverage=trace-pc: the reader, and not this file.
 * It counts the jumps from a block to another one. */
void __sanitizer_cov_trace_pc(void);

void __sanitizer_cov_trace_pc(void)
{
    uintptr_t pc = (uintptr_t)__builtin_return_address(0);
    uintptr_t at = (pc >> 4) ^ (pc << 8);

    fuzz_map[(at ^ fuzz_prev) & (FUZZ_MAP_SIZE - 1)] = 1;
    fuzz_prev = at >> 1;
    fuzz_coverage = true;
}

typedef struct {
    uint8_t *data;
    size_t size;
} fuzz_input_t;

static fuzz_input_t fuzz_corpus[FUZZ_CORPUS_MAX];
static size_t fuzz_corpus_num;
static size_t fuzz_corpus_bytes;

/* The input that is being read, to write it if it fails */
static const uint8_t *fuzz_current;
static size_t fuzz_current_size;
static const char *fuzz_crash_path = "crash.bin";

/* The directory of the inputs that are kept, or NULL */
static const char *fuzz_corpus_path;

/* The files of the inputs that are only read */
static char **fuzz_inputs;
static size_t fuzz_inputs_num;

static uint64_t fuzz_state;

static uint64_t fuzz_rnd(void)
{
    fuzz_state ^= fuzz_state << 13;
    fuzz_state ^= fuzz_state >> 7;
    fuzz_state ^= fuzz_state << 17;
    return fuzz_state;
}

/* Only functions that can be called in a signal. */
static void fuzz_save(void)
{
    static const char message[] = "fuzz: the input that failed is in the file of -o\n";

    if ((fuzz_current == NULL) || (fuzz_crash_path == NULL))
        return;

    int fd = open(fuzz_crash_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return;

    size_t done = 0;
    while (done < fuzz_current_size) {
        ssize_t num = write(fd, fuzz_current + done, fuzz_current_size - done);
        if (num <= 0)
            break;
        done += (size_t)num;
    }
    close(fd);

    if (write(STDERR_FILENO, message, sizeof(message) - 1) < 0)
        return;
}

static void fuzz_signal(int sig)
{
    fuzz_save();
    signal(sig, SIG_DFL);
    raise(sig);
}

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
/* The sanitizers end the process without a signal */
void __sanitizer_set_death_callback(void (*callback)(void));
#define FUZZ_DEATH_CALLBACK 1
#endif

/* The undefined behaviour is a failure as the other ones: without this it is
 * only printed, and the program goes on. It ends with SIGABRT, and not with
 * the callback, that is of the other sanitizers. */
const char *__ubsan_default_options(void);

const char *__ubsan_default_options(void)
{
    return "halt_on_error=1:abort_on_error=1:print_stacktrace=1";
}

static bool fuzz_corpus_add(const uint8_t *data, size_t size)
{
    if ((fuzz_corpus_num == FUZZ_CORPUS_MAX) || ((fuzz_corpus_bytes + size) > FUZZ_CORPUS_BYTES))
        return false;

    uint8_t *copy = malloc(size > 0 ? size : 1);
    if (copy == NULL)
        return false;
    memcpy(copy, data, size);

    fuzz_corpus[fuzz_corpus_num].data = copy;
    fuzz_corpus[fuzz_corpus_num].size = size;
    fuzz_corpus_num++;
    fuzz_corpus_bytes += size;

    return true;
}

/* Read the file of an input. Returns NULL with errno if it cannot be read, or
 * if it is too big. */
static uint8_t *fuzz_input_read(const char *path, size_t *size)
{
    struct stat st;

    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return NULL;

    int error = 0;
    if (fstat(fd, &st) != 0)
        error = errno;
    else if (!S_ISREG(st.st_mode))
        error = EINVAL;
    else if (st.st_size > FUZZ_INPUT_MAX)
        error = EFBIG;

    uint8_t *data = NULL;
    size_t done = 0;
    if (error == 0) {
        data = malloc(st.st_size > 0 ? (size_t)st.st_size : 1);
        if (data == NULL)
            error = ENOMEM;
    }

    while ((error == 0) && (done < (size_t)st.st_size)) {
        ssize_t num = read(fd, data + done, (size_t)st.st_size - done);
        if (num < 0)
            error = errno;
        else if (num == 0)
            break;
        else
            done += (size_t)num;
    }
    close(fd);

    if (error != 0) {
        free(data);
        errno = error;
        return NULL;
    }

    *size = done;

    return data;
}

/* Write an input that is kept in the directory of -c. Its name is a hash of
 * what it has: one that is there is not written again. */
static void fuzz_corpus_write(const uint8_t *data, size_t size)
{
    char path[4096];
    uint64_t hash = 0xcbf29ce484222325ULL;

    if (fuzz_corpus_path == NULL)
        return;

    for (size_t i = 0; i < size; i++) {
        hash ^= data[i];
        hash *= 0x100000001b3ULL;
    }

    int len = snprintf(path, sizeof(path), "%s/%016" PRIx64, fuzz_corpus_path, hash);
    if ((len < 0) || ((size_t)len >= sizeof(path)))
        return;

    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) {
        if (errno != EEXIST)
            fprintf(stderr, "fuzz: %s cannot be written: %s\n", path, strerror(errno));
        return;
    }

    size_t done = 0;
    while (done < size) {
        ssize_t num = write(fd, data + done, size - done);
        if (num <= 0)
            break;
        done += (size_t)num;
    }
    close(fd);

    /* a part of an input is not one that was kept */
    if (done < size) {
        fprintf(stderr, "fuzz: %s cannot be written\n", path);
        unlink(path);
    }
}

/* Add the inputs that other runs left in the directory of -c, that is created
 * if it does not exist. */
static bool fuzz_corpus_load(void)
{
    if (fuzz_corpus_path == NULL)
        return true;

    if ((mkdir(fuzz_corpus_path, 0755) != 0) && (errno != EEXIST)) {
        fprintf(stderr, "fuzz: %s cannot be created: %s\n", fuzz_corpus_path, strerror(errno));
        return false;
    }

    DIR *dir = opendir(fuzz_corpus_path);
    if (dir == NULL) {
        fprintf(stderr, "fuzz: %s cannot be read: %s\n", fuzz_corpus_path, strerror(errno));
        return false;
    }

    size_t loaded = 0;
    const struct dirent *entry = NULL;
    while ((entry = readdir(dir)) != NULL) {
        char path[4096];
        size_t size = 0;

        if (entry->d_name[0] == '.')
            continue;

        int len = snprintf(path, sizeof(path), "%s/%s", fuzz_corpus_path, entry->d_name);
        if ((len < 0) || ((size_t)len >= sizeof(path)))
            continue;

        uint8_t *data = fuzz_input_read(path, &size);
        if (data == NULL) {
            fprintf(stderr, "fuzz: %s is not read: %s\n", path, strerror(errno));
            continue;
        }

        bool added = fuzz_corpus_add(data, size);
        free(data);
        if (!added) {
            fprintf(stderr, "fuzz: there is no room for all the inputs of %s\n", fuzz_corpus_path);
            break;
        }
        loaded++;
    }
    closedir(dir);

    printf("%zu inputs of %s\n", loaded, fuzz_corpus_path);

    return true;
}

/* Run an input. Returns true if it ran code that no input ran before. */
static bool fuzz_run(const uint8_t *data, size_t size)
{
    /* In memory of its size: the sanitizer sees what is read after its end,
     * and it does not in the buffer where the inputs are changed. */
    uint8_t *copy = malloc(size);
    if ((copy == NULL) && (size > 0)) {
        fprintf(stderr, "fuzz: there is no memory for an input\n");
        exit(1);
    }
    if (size > 0)
        memcpy(copy, data, size);

    memset(fuzz_map, 0, sizeof(fuzz_map));
    fuzz_prev = 0;
    fuzz_current = copy;
    fuzz_current_size = size;

    alarm(20);
    LLVMFuzzerTestOneInput(copy, size);
    alarm(0);

    fuzz_current = NULL;
    free(copy);

    bool found = false;
    for (size_t i = 0; i < FUZZ_MAP_SIZE; i++) {
        if (fuzz_map[i] && !fuzz_seen[i]) {
            fuzz_seen[i] = 1;
            found = true;
        }
    }

    return found;
}

static size_t fuzz_covered(void)
{
    size_t num = 0;

    for (size_t i = 0; i < FUZZ_MAP_SIZE; i++)
        num += fuzz_seen[i];

    return num;
}

/* Any byte of the input. */
static inline size_t fuzz_place_any(size_t size)
{
    return (size_t)(fuzz_rnd() % size);
}

static uint64_t fuzz_interesting(size_t size)
{
    static const uint64_t values[] = {0, 1, 2, 0x7f, 0x80, 0xff, 0x100, 0xfff, 0x1000, 0x1001,
                                      0x7fff, 0x8000, 0xffff, 0x10000, 0x7fffffff, 0x80000000,
                                      0xffffffff, 0x100000000, 0x7fffffffffffffff,
                                      0x8000000000000000, 0xffffffffffffffff};
    size_t num = sizeof(values) / sizeof(values[0]);

#ifdef FUZZ_PAGE
    uint64_t pick = fuzz_rnd() % (num + 4);
#else
    uint64_t pick = fuzz_rnd() % (num + 1);
#endif
    if (pick < num)
        return values[pick];

    /* around the size of the input, and its pages */
#ifdef FUZZ_PAGE
    switch (pick - num) {
    case 0:
        return size;
    case 1:
        return size - FUZZ_PAGE;
    case 2:
        return (fuzz_rnd() % (size / FUZZ_PAGE + 2)) * FUZZ_PAGE;
    default:
        return size / FUZZ_PAGE;
    }
#else
    return size;
#endif
}

/* The changes that fuzz_mutate knows: the last ones are of the pages */
#ifdef FUZZ_PAGE
#define FUZZ_CHANGES 14
#else
#define FUZZ_CHANGES 11
#endif

/* Change the input, that has room for FUZZ_INPUT_MAX bytes. Returns its new
 * size. */
static size_t fuzz_mutate(uint8_t *data, size_t size)
{
    if (size == 0)
        return 0;

    size_t place = fuzz_place(data, size);

    switch (fuzz_rnd() % FUZZ_CHANGES) {
    case 0:
    case 1:
        data[place] ^= (uint8_t)(1U << (fuzz_rnd() % 8));
        break;
    case 2:
        data[place] = (uint8_t)fuzz_rnd();
        break;
    case 3:
        data[place] += (uint8_t)(1 + fuzz_rnd() % 4);
        break;
    case 4:
        data[place] -= (uint8_t)(1 + fuzz_rnd() % 4);
        break;
    case 5: {
        /* an integer of the format */
        uint64_t value = fuzz_interesting(size);
        size_t len = (size_t)1 << (fuzz_rnd() % 4);
        for (size_t i = 0; (i < len) && ((place + i) < size); i++)
            data[place + i] = (uint8_t)(value >> (8 * i));
        break;
    }
    case 6:
        /* an integer of variable length that goes on, or that ends */
        data[place] ^= 0x80;
        break;
    case 7: {
        /* some bytes at random */
        size_t len = 1 + (size_t)(fuzz_rnd() % 16);
        for (size_t i = 0; (i < len) && ((place + i) < size); i++)
            data[place + i] = (uint8_t)fuzz_rnd();
        break;
    }
    case 8: {
        /* bytes of another place of the input */
        size_t len = 1 + (size_t)(fuzz_rnd() % 64);
        size_t from = (size_t)(fuzz_rnd() % size);
        for (size_t i = 0; (i < len) && ((place + i) < size) && ((from + i) < size); i++)
            data[place + i] = data[from + i];
        break;
    }
    case 9:
        /* zeros */
        memset(data + place, 0, (size - place) < 32 ? size - place : 32);
        break;
#ifdef FUZZ_PAGE
    case 10: {
        /* a page that is another one */
        size_t pages = size / FUZZ_PAGE;
        if (pages >= 2) {
            size_t to = (size_t)(fuzz_rnd() % pages) * FUZZ_PAGE;
            size_t from = (size_t)(fuzz_rnd() % pages) * FUZZ_PAGE;
            memmove(data + to, data + from, FUZZ_PAGE);
        }
        break;
    }
    case 11: {
        /* less pages, from the end or from the middle */
        size_t pages = size / FUZZ_PAGE;
        if (pages >= 2) {
            size_t page = (size_t)(fuzz_rnd() % pages);
            if ((fuzz_rnd() % 2) == 0)
                page = pages - 1;
            memmove(data + page * FUZZ_PAGE, data + (page + 1) * FUZZ_PAGE,
                    size - (page + 1) * FUZZ_PAGE);
            size -= FUZZ_PAGE;
        }
        break;
    }
    case 12: {
        /* a page more: a copy of one of them */
        if ((size + FUZZ_PAGE) <= FUZZ_INPUT_MAX) {
            size_t pages = size / FUZZ_PAGE;
            size_t page = pages > 0 ? (size_t)(fuzz_rnd() % pages) : 0;
            size_t at = page * FUZZ_PAGE;
            if ((at + FUZZ_PAGE) <= size) {
                memmove(data + at + FUZZ_PAGE, data + at, size - at);
                size += FUZZ_PAGE;
            }
        }
        break;
    }
#endif
    default: {
        /* some bytes less or more: all that is after them moves */
        size_t len = 1 + (size_t)(fuzz_rnd() % 8);
        if (((fuzz_rnd() % 2) == 0) && ((place + len) < size)) {
            memmove(data + place, data + place + len, size - place - len);
            size -= len;
        } else if ((size + len) <= FUZZ_INPUT_MAX) {
            memmove(data + place + len, data + place, size - place);
            size += len;
        }
        break;
    }
    }

    return size;
}

static long fuzz_seconds = 60;

/* Read the options of the program. crash_path is the file of the input
 * that fails, if there is no -o. Returns 0, or the exit status. */
static int fuzz_options(int argc, char **argv, const char *crash_path)
{
    fuzz_crash_path = crash_path;
    fuzz_inputs = argv + 1;

    /* another one every time, or it would always try the same changes */
    fuzz_state = (((uint64_t)time(NULL) << 22) ^ (uint64_t)getpid()) * 0x9e3779b97f4a7c15ULL;

    for (int i = 1; i < argc; i++) {
        if ((strcmp(argv[i], "-t") == 0) && ((i + 1) < argc)) {
            fuzz_seconds = atol(argv[++i]);
        } else if ((strcmp(argv[i], "-s") == 0) && ((i + 1) < argc)) {
            fuzz_state = strtoull(argv[++i], NULL, 0);
        } else if ((strcmp(argv[i], "-o") == 0) && ((i + 1) < argc)) {
            fuzz_crash_path = argv[++i];
        } else if ((strcmp(argv[i], "-c") == 0) && ((i + 1) < argc)) {
            fuzz_corpus_path = argv[++i];
        } else if (argv[i][0] != '-') {
            /* the files are left together at the start of the arguments */
            fuzz_inputs[fuzz_inputs_num++] = argv[i];
        } else {
            fprintf(stderr, "Usage: %s [-t seconds] [-s seed] [-o file] [-c directory] [input...]\n",
                    argv[0]);
            return 2;
        }
    }

    if (fuzz_state == 0)
        fuzz_state = 1;

    /* An input that is not read in 20 seconds is a failure too */
    signal(SIGALRM, fuzz_signal);
#ifdef FUZZ_DEATH_CALLBACK
    /* the sanitizer has its handlers, that say what happened */
    __sanitizer_set_death_callback(fuzz_save);
#else
    signal(SIGSEGV, fuzz_signal);
    signal(SIGBUS, fuzz_signal);
    signal(SIGFPE, fuzz_signal);
    signal(SIGILL, fuzz_signal);
#endif
    /* What the program checks ends with abort, and the undefined behaviour
     * too: the sanitizers do not look at this signal. */
    signal(SIGABRT, fuzz_signal);

    /* the seed is needed if the program fails */
    printf("seed 0x%016" PRIx64 ", %ld seconds\n", fuzz_state, fuzz_seconds);
    fflush(stdout);

    return 0;
}

static void fuzz_corpus_free(void)
{
    for (size_t i = 0; i < fuzz_corpus_num; i++)
        free(fuzz_corpus[i].data);
    fuzz_corpus_num = 0;
}

/* Only read the files of the arguments. Returns the exit status. */
static int fuzz_replay(void)
{
    int status = 0;

    /* the input that fails has its file */
    fuzz_crash_path = NULL;

    for (size_t i = 0; i < fuzz_inputs_num; i++) {
        size_t size = 0;
        uint8_t *data = fuzz_input_read(fuzz_inputs[i], &size);
        if (data == NULL) {
            fprintf(stderr, "fuzz: %s is not read: %s\n", fuzz_inputs[i], strerror(errno));
            status = 1;
            continue;
        }

        printf("%s: %zu bytes\n", fuzz_inputs[i], size);
        fflush(stdout);
        fuzz_run(data, size);
        free(data);
    }

    if (status == 0)
        printf("%zu inputs: no failures\n", fuzz_inputs_num);

    return status;
}

/* Run the fuzzer with the inputs that were added, or only the ones of the
 * arguments. Returns the exit status. */
static int fuzz_loop(void)
{
    long seconds = fuzz_seconds;

    if (fuzz_inputs_num > 0) {
        int status = fuzz_replay();
        fuzz_corpus_free();
        return status;
    }

    if (!fuzz_corpus_load()) {
        fuzz_corpus_free();
        return 1;
    }

    if (fuzz_corpus_num == 0) {
        fprintf(stderr, "there are no inputs to start with\n");
        return 1;
    }

    for (size_t i = 0; i < fuzz_corpus_num; i++)
        fuzz_run(fuzz_corpus[i].data, fuzz_corpus[i].size);
    size_t seeds_num = fuzz_corpus_num;
    printf("%zu inputs to start with, that run %zu jumps%s\n", seeds_num, fuzz_covered(),
           fuzz_coverage ? "" : ": the compiler does not say what is run");

    uint8_t *input = malloc(FUZZ_INPUT_MAX);
    if (input == NULL)
        return 1;

    time_t start = time(NULL);
    time_t last = start;
    uint64_t runs = 0;

    while (true) {
        time_t now = time(NULL);
        if ((now - start) >= seconds)
            break;

        if ((now - last) >= 30) {
            last = now;
            printf("%5ld s: %" PRIu64 " inputs, %zu kept, %zu jumps\n", (long)(now - start), runs,
                   fuzz_corpus_num - seeds_num, fuzz_covered());
            fflush(stdout);
        }

        /* one of the inputs that are kept: more times the last ones, that
         * are the ones that went further */
        size_t pick = (size_t)(fuzz_rnd() % fuzz_corpus_num);
        if (((fuzz_rnd() % 3) == 0) && (fuzz_corpus_num > seeds_num))
            pick = fuzz_corpus_num - 1 - (size_t)(fuzz_rnd() % (fuzz_corpus_num - seeds_num));

        size_t size = fuzz_corpus[pick].size;
        memcpy(input, fuzz_corpus[pick].data, size);

        size_t changes = 1 + (size_t)(fuzz_rnd() % 4);
        for (size_t i = 0; i < changes; i++)
            size = fuzz_mutate(input, size);

        runs++;
        if (fuzz_run(input, size) && fuzz_coverage && fuzz_corpus_add(input, size))
            fuzz_corpus_write(input, size);
    }

    printf("%" PRIu64 " inputs in %ld seconds, %zu kept, %zu jumps: no failures\n", runs,
           (long)(time(NULL) - start), fuzz_corpus_num - seeds_num, fuzz_covered());

    free(input);
    fuzz_corpus_free();

    return 0;
}
