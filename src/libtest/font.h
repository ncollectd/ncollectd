/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

/* A small TrueType font, for the tests that draw texts not to need the ones of the system.
 * All the characters from '!' have the same width and the same outline, with a curve, except
 * 'A', whose outline is made of two of the others. The space has none. */

#include <stdio.h>
#include <string.h>

/* It has place for a family of 64 characters, that are of ASCII */
#define TEST_FONT_SIZE 1024

/* The tables are of numbers of 16 bits, also the halves of the ones of 32 */

static const int test_font_cmap[] = {
    0, 1, 3, 10, 0, 12,
    /* format 13: ranges of characters with the same glyph */
    13, 0, 0, 52, 0, 0, 0, 3,
    0, '!', 0, '@', 0, 1,
    0, 'A', 0, 'A', 0, 2,
    0, 'B', 0, 0xffff, 0, 1,
};
static const int test_font_glyf[] = {
    /* 1: a contour with three points and the control point of a curve */
    1, 50, 0, 550, 700, 3, 0, 0x0101, 0x0001, 50, 500, 0, -500, 0, 0, 700, 0,
    /* 2: the first one two times, at half of its size */
    -1, 0, 0, 550, 700, 0x2b, 1, 0, 0, 0x2000, 0x0b, 1, 250, 300, 0x2000,
};
static const int test_font_head[] = {
    1, 0, 0, 0, 0, 0, 0x5f0f, 0x3cf5, 0, 1000, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 550, 700, 0, 8, 2, 0, 0,
};
static const int test_font_hhea[] = {
    1, 0, 800, -200, 90, 600, 0, 0, 550, 1, 0, 0, 0, 0, 0, 0, 0, 3,
};
static const int test_font_hmtx[] = { 600, 0, 600, 50, 600, 0 };
static const int test_font_loca[] = { 0, 0, 17, 32 };
static const int test_font_maxp[] = { 1, 0, 3 };
/* the length of the name is the number 7, and the name comes after them */
static const int test_font_name[] = { 0, 1, 18, 3, 1, 0x409, 1, 0, 0 };

#define TEST_FONT_TABLE(name) \
    { #name, test_font_##name, sizeof(test_font_##name) / sizeof(test_font_##name[0]) }

static const struct {
    const char *tag;
    const int *data;
    size_t num;
} test_font_tables[] = {
    TEST_FONT_TABLE(cmap), TEST_FONT_TABLE(glyf), TEST_FONT_TABLE(head), TEST_FONT_TABLE(hhea),
    TEST_FONT_TABLE(hmtx), TEST_FONT_TABLE(loca), TEST_FONT_TABLE(maxp), TEST_FONT_TABLE(name),
};

static inline void test_font_put(unsigned char *place, size_t number)
{
    place[0] = (unsigned char)((number >> 8) & 0xff);
    place[1] = (unsigned char)(number & 0xff);
}

/* Returns the size of the font of that family */
static inline size_t test_font_make(unsigned char font[TEST_FONT_SIZE], const char *family)
{
    size_t tables = sizeof(test_font_tables) / sizeof(test_font_tables[0]);
    size_t size = 12 + 16 * tables;
    memset(font, 0, TEST_FONT_SIZE);
    test_font_put(font, 1);
    test_font_put(font + 4, tables);

    for (size_t i = 0; i < tables; i++) {
        size_t start = size;
        for (size_t j = 0; j < test_font_tables[i].num; j++, size += 2)
            test_font_put(font + size, (size_t)test_font_tables[i].data[j]);
        /* the name is the last table */
        if (i == tables - 1) {
            test_font_put(font + start + 14, 2 * strlen(family));
            for (const char *c = family; *c != '\0'; c++, size += 2)
                test_font_put(font + size, (unsigned char)*c);
        }
        /* the checksum is not read by libxvg */
        unsigned char *entry = font + 12 + 16 * i;
        memcpy(entry, test_font_tables[i].tag, 4);
        test_font_put(entry + 10, start);
        test_font_put(entry + 14, size - start);
    }
    return size;
}

static inline int test_font_write(const char *path, const char *family)
{
    unsigned char font[TEST_FONT_SIZE];
    size_t size = test_font_make(font, family);
    FILE *file = fopen(path, "wb");
    if (file == NULL)
        return -1;
    size_t written = fwrite(font, 1, size, file);
    return (fclose(file) == 0) && (written == size) ? 0 : -1;
}
