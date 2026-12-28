// SPDX-License-Identifier: GPL-2.0-only

/* Without memory the functions of the library say it, with their result or with the state of
 * the path or of the canvas, and what they had is released (the leaks and the wrong accesses
 * are found with the address sanitizer). Every allocation fails once, alone and with all the
 * ones after it. */

#include "ncollectd.h"
#include "libutils/common.h"
#include "libxvg/xvg.h"
#include "libtest/alloc.h"
#include "libtest/font.h"
#include "libtest/testing.h"

#include <math.h>
#include <sys/stat.h>

/* What is tried. It adds what it did to the hash, or it returns false if it knows that there
 * was no memory for a part of it. */
typedef bool (*try_t)(uint64_t *hash);

/* A result of a try that is always wrong */
static bool wrong;

#define CHECK(cond)                           \
    do {                                      \
        if (!(cond)) {                        \
            printf("wrong: %s\n", #cond);     \
            wrong = true;                     \
        }                                     \
    } while (0)

#define HASH_INIT 1469598103934665603u

static void add_hash(uint64_t *hash, const void *data, size_t size)
{
    for (size_t i = 0; i < size; i++)
        *hash = (*hash ^ ((const unsigned char *)data)[i]) * 1099511628211u;
}

/* Some allocations are only to be faster, as the ones of a cache: a try without them has no
 * error, but its result has to be the same as with memory. Returns the number of tries with an
 * error, or -1 if one was wrong. */
static long try_all(try_t func, bool more)
{
    wrong = false;
    uint64_t expected = HASH_INIT;
    if (!func(&expected)) {
        printf("with memory: it failed\n");
        return -1;
    }

    long errors = 0;
    for (long n = 1; !wrong; n++) {
        uint64_t hash = HASH_INIT;
        test_alloc_fail(n, more);
        bool done = func(&hash);
        bool failed = test_alloc_restore();
        if ((!done && !failed) || (done && (hash != expected)) || wrong) {
            printf("allocation %ld: %s\n", n, !done ? "it failed" : "the result is not the same");
            return -1;
        }
        if (!failed)
            return errors;
        if (!done)
            errors++;
    }
    return -1;
}

#define TRY_ALL(func)                    \
    do {                                 \
        OK(try_all(func, false) > 0);    \
        OK(try_all(func, true) > 0);     \
    } while (0)

static unsigned char font[TEST_FONT_SIZE];
static size_t font_size;

static char font_dir[] = "/tmp/ncollectd-xvg-test-XXXXXX";
static char font_subdir[sizeof(font_dir) + 8];
static char font_files[3][sizeof(font_dir) + 16];

/* The files: the font two times, one of them in another directory, and one that is not a font */
static int font_files_make(void)
{
    if (mkdtemp(font_dir) == NULL)
        return -1;
    ssnprintf(font_subdir, sizeof(font_subdir), "%s/sub", font_dir);
    ssnprintf(font_files[0], sizeof(font_files[0]), "%s/test.ttf", font_dir);
    ssnprintf(font_files[1], sizeof(font_files[1]), "%s/test.ttf", font_subdir);
    ssnprintf(font_files[2], sizeof(font_files[2]), "%s/other.ttf", font_subdir);
    if ((mkdir(font_subdir, 0700) != 0) || (test_font_write(font_files[0], "Test") != 0) ||
        (test_font_write(font_files[1], "Test") != 0))
        return -1;

    FILE *file = fopen(font_files[2], "wb");
    if (file == NULL)
        return -1;
    int status = fputs("this is not a font..", file) >= 0 ? 0 : -1;
    return fclose(file) == 0 ? status : -1;
}

static void font_files_remove(void)
{
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(font_files); i++)
        unlink(font_files[i]);
    rmdir(font_subdir);
    rmdir(font_dir);
}

static void font_release(void *closure)
{
    (*(int *)closure)++;
}

static xvg_font_face_t *font_load(void)
{
    static int released;
    return xvg_font_face_load_from_data(font, (unsigned int)font_size, 0, font_release, &released);
}

/* More characters than the ones that the first table of the glyphs has place for */
#define TEXT_LENGTH 150

static const unsigned int *long_text(void)
{
    static unsigned int text[TEXT_LENGTH];
    for (unsigned int i = 0; i < TEXT_LENGTH; i++)
        text[i] = ' ' + i;
    return text;
}

static void add_path(uint64_t *hash, const xvg_path_t *path)
{
    const xvg_path_element_t *elements = NULL;
    int num = xvg_path_get_elements(path, &elements);
    add_hash(hash, elements, sizeof(*elements) * (size_t)num);
}

/* A path with all the ways to add something to it */
static void draw_path(xvg_path_t *path)
{
    xvg_path_move_to(path, 5, 5);
    xvg_path_line_to(path, 60, 10);
    xvg_path_quad_to(path, 70, 30, 50, 40);
    xvg_path_cubic_to(path, 40, 50, 30, 20, 10, 40);
    xvg_path_arc_to(path, 10, 8, 0.5f, true, false, 20, 30);
    xvg_path_close(path);
    xvg_path_line_to(path, 30, 30);
    xvg_path_reserve(path, 100);
    xvg_path_add_rect(path, 10, 10, 20, 15);
    xvg_path_add_round_rect(path, 35, 12, 20, 15, 4, 3);
    xvg_path_add_ellipse(path, 40, 30, 15, 8);
    xvg_path_add_circle(path, 20, 30, 9);
    xvg_path_add_arc(path, 50, 20, 10, 0, 4, false);
    CHECK(xvg_path_parse(path, "M10 10 h20 v20 q5 5 10 0 t10 0 c1 2 3 4 5 6 s7 8 9 10 "
                               "a5 5 0 0 1 10 10 L3 3 z", -1) == !xvg_path_failed(path));
}

static bool try_path(uint64_t *hash)
{
    xvg_path_t *path = xvg_path_create();
    xvg_path_t *other = xvg_path_create();
    bool done = false;
    if ((path != NULL) && (other != NULL)) {
        xvg_matrix_t matrix;
        xvg_matrix_init_rotate(&matrix, 0.3f);
        draw_path(path);
        xvg_path_add_path(other, path, NULL);
        xvg_path_add_path(other, path, &matrix);
        xvg_path_transform(other, &matrix);
        done = !xvg_path_failed(other);

        /* what was added to a path that is not complete is not complete either */
        CHECK(!xvg_path_failed(path) || xvg_path_failed(other));
        /* a path without all its commands can be used, and it takes no more */
        int num = xvg_path_get_elements(path, NULL);
        xvg_rect_t extents;
        CHECK(isfinite(xvg_path_length(path)) && isfinite(xvg_path_extents(path, &extents, true)));
        xvg_path_line_to(path, 1, 1);
        CHECK((xvg_path_get_elements(path, NULL) == num) == xvg_path_failed(path));
        if (done) {
            add_path(hash, path);
            add_path(hash, other);
        }

        /* until it is reset */
        xvg_path_reset(path);
        CHECK(!xvg_path_failed(path) && (xvg_path_get_elements(path, NULL) == 0));
    }
    xvg_path_destroy(path);
    xvg_path_destroy(other);
    return done;
}

static bool try_clones(uint64_t *hash)
{
    static const float dashes[] = { 4, 2, 1, 2 };

    xvg_path_t *path = xvg_path_create();
    if (path == NULL)
        return false;
    draw_path(path);

    xvg_path_t *clones[] = {
        xvg_path_clone(path),
        xvg_path_clone_flatten(path),
        xvg_path_clone_dashed(path, 1, dashes, STATIC_ARRAY_SIZE(dashes)),
    };
    bool done = !xvg_path_failed(path);
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(clones); i++) {
        if (clones[i] == NULL) {
            done = false;
            continue;
        }
        CHECK(!xvg_path_failed(path) && !xvg_path_failed(clones[i]));
        add_path(hash, clones[i]);
        xvg_path_destroy(clones[i]);
    }
    xvg_path_destroy(path);
    return done;
}

DEF_TEST(path)
{
    TRY_ALL(try_path);
    TRY_ALL(try_clones);

    return 0;
}

static bool try_font(uint64_t *hash)
{
    int released = 0;
    errno = 0;
    xvg_font_face_t *face = xvg_font_face_load_from_data(font, (unsigned int)font_size, 0,
                                                         font_release, &released);
    CHECK((face != NULL) || ((errno == ENOMEM) && (released == 1)));
    if (face == NULL)
        return false;

    /* the outlines of all the characters, two times: the second one from the cache */
    const unsigned int *text = long_text();
    xvg_path_t *path = xvg_path_create();
    bool done = path != NULL;
    for (int i = 0; done && (i < 2 * TEXT_LENGTH); i++) {
        float width = xvg_font_face_get_glyph_path(face, 20, (float)i, 30, text[i % TEXT_LENGTH],
                                                   path);
        done = !xvg_path_failed(path);
        add_hash(hash, &width, sizeof(width));
    }
    if (done)
        add_path(hash, path);
    xvg_path_destroy(path);

    CHECK(released == 0);
    xvg_font_face_destroy(face);
    CHECK(released == 1);
    return done;
}

/* A text can be measured without memory */
static bool try_font_metrics(uint64_t *hash)
{
    xvg_font_face_t *face = font_load();
    if (face == NULL)
        return false;

    xvg_rect_t extents;
    float width = xvg_font_face_text_extents(face, 20, long_text(), TEXT_LENGTH,
                                             XVG_TEXT_ENCODING_UTF32, &extents);
    CHECK((width > 0) && (extents.w > 0) && (extents.h > 0));
    add_hash(hash, &width, sizeof(width));
    add_hash(hash, &extents, sizeof(extents));
    xvg_font_face_destroy(face);
    return true;
}

static bool try_font_file(uint64_t *hash)
{
    errno = 0;
    xvg_font_face_t *face = xvg_font_face_load_from_file(font_files[0], 0);
    CHECK((face != NULL) || (errno == ENOMEM));
    if (face == NULL)
        return false;
    add_hash(hash, "face", 4);
    xvg_font_face_destroy(face);
    return true;
}

/* There is no memory, or it has the font */
static bool cache_has(xvg_font_face_cache_t *cache, const char *family, uint64_t *hash)
{
    errno = 0;
    xvg_font_face_t *face = xvg_font_face_cache_get(cache, family, false, false);
    CHECK((face != NULL) || (errno == ENOMEM));
    add_hash(hash, family, strlen(family));
    return face != NULL;
}

static bool cache_loaded(int expected, int loaded, uint64_t *hash)
{
    CHECK((loaded == expected) || ((loaded == -1) && (errno == ENOMEM)));
    add_hash(hash, &loaded, sizeof(loaded));
    return loaded >= 0;
}

static bool try_font_cache(uint64_t *hash)
{
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    if (cache == NULL)
        return false;

    /* more fonts than the ones that the first table has place for */
    xvg_font_face_t *face = font_load();
    bool done = face != NULL;
    for (char name = 'a'; (face != NULL) && (name <= 'l'); name++) {
        if (!xvg_font_face_cache_add(cache, (char[]){name, '\0'}, false, false, face))
            done = false;
    }
    xvg_font_face_destroy(face);
    if (!xvg_font_face_cache_add_file(cache, "file", false, false, font_files[0], 0))
        done = false;
    if (done) {
        add_hash(hash, "added", 5);
        done = cache_has(cache, "a", hash) && cache_has(cache, "l", hash) &&
               cache_has(cache, "file", hash);
    }

    /* its files are loaded when they are asked for */
    if (!cache_loaded(1, xvg_font_face_cache_load_file(cache, font_files[0]), hash) ||
        !cache_loaded(0, xvg_font_face_cache_load_file(cache, font_files[2]), hash) ||
        !cache_loaded(0, xvg_font_face_cache_load_file(cache, "/nonexistent.ttf"), hash) ||
        !cache_loaded(2, xvg_font_face_cache_load_dir(cache, font_dir), hash) ||
        !cache_loaded(0, xvg_font_face_cache_load_dir(cache, "/nonexistent"), hash) ||
        !cache_has(cache, "Test", hash))
        done = false;

    /* that is not as a font that it has not */
    errno = 0;
    CHECK(xvg_font_face_cache_get(cache, "none", false, false) == NULL);
    CHECK(errno == ENOENT);

    xvg_font_face_cache_destroy(cache);
    return done;
}

DEF_TEST(font)
{
    TRY_ALL(try_font);
    TRY_ALL(try_font_metrics);
    TRY_ALL(try_font_file);
    TRY_ALL(try_font_cache);

    /* the ones of the system, that can have none */
    xvg_font_face_cache_t *cache = xvg_font_face_cache_create();
    OK(cache != NULL);
    test_alloc_fail(1, true);
    int loaded = xvg_font_face_cache_load_sys(cache);
    int error = errno;
    if (test_alloc_restore()) {
        EXPECT_EQ_INT(-1, loaded);
        EXPECT_EQ_INT(ENOMEM, error);
    } else {
        EXPECT_EQ_INT(0, loaded);
    }
    xvg_font_face_cache_destroy(cache);

    return 0;
}

#define WIDTH 80
#define HEIGHT 60

static void write_hash(void *closure, void *data, int size)
{
    add_hash(closure, data, (size_t)size);
}

static bool add_surface(uint64_t *hash, const xvg_surface_t *surface)
{
    const unsigned char *data = xvg_surface_get_data(surface);
    if (data == NULL)
        return xvg_surface_write_to_svg_stream(surface, write_hash, hash);
    add_hash(hash, data, (size_t)xvg_surface_get_stride(surface) * HEIGHT);
    return true;
}

static const xvg_gradient_stop_t stops[] = {
    { 0.0f, { 1, 0, 0, 1 } },
    { 0.4f, { 0, 1, 0, 0.5f } },
    { 1.0f, { 0, 0, 1, 1 } },
};

/* An image to be a texture, or NULL */
static xvg_surface_t *draw_texture(void)
{
    xvg_surface_t *image = xvg_surface_image_create(8, 8);
    xvg_canvas_t *canvas = xvg_canvas_create(image);
    bool failed = true;
    if (canvas != NULL) {
        xvg_canvas_set_rgba(canvas, 0, 0.5f, 0, 0.7f);
        xvg_canvas_fill_rect(canvas, 0, 0, 5, 5);
        failed = xvg_canvas_failed(canvas);
    }
    xvg_canvas_destroy(canvas);
    if (failed) {
        xvg_surface_destroy(image);
        return NULL;
    }
    return image;
}

/* Some of everything that a canvas can draw. It returns false without the image or the font
 * for it: the canvas only knows what it has no memory for. */
static bool draw_canvas(xvg_canvas_t *canvas)
{
    static const float dashes[] = { 6, 2, 1, 2 };

    xvg_canvas_set_rgb(canvas, 1, 1, 0.9f);
    xvg_canvas_paint(canvas);

    /* paints */
    xvg_canvas_set_linear_gradient(canvas, 0, 0, WIDTH, HEIGHT, XVG_SPREAD_METHOD_REFLECT, stops,
                                   STATIC_ARRAY_SIZE(stops), NULL);
    xvg_canvas_fill_rect(canvas, 5, 5, 30, 20);
    xvg_canvas_set_radial_gradient(canvas, 50, 20, 18, 45, 15, 2, XVG_SPREAD_METHOD_PAD, stops,
                                   STATIC_ARRAY_SIZE(stops), NULL);
    xvg_canvas_circle(canvas, 50, 20, 15);
    xvg_canvas_fill(canvas);

    xvg_surface_t *texture = draw_texture();
    xvg_canvas_set_texture(canvas, texture, XVG_TEXTURE_TYPE_TILED, 0.8f, NULL);
    xvg_surface_destroy(texture);
    xvg_canvas_fill_rect(canvas, 10, 30, 40, 25);

    /* lines, with the state that is saved and restored */
    xvg_canvas_save(canvas);
    xvg_canvas_translate(canvas, 3, 2);
    xvg_canvas_rotate(canvas, 0.1f);
    xvg_canvas_set_rgba(canvas, 0.2f, 0, 0.6f, 0.9f);
    xvg_canvas_set_line_width(canvas, 3);
    xvg_canvas_set_dash(canvas, 1, dashes, STATIC_ARRAY_SIZE(dashes));
    xvg_canvas_save(canvas);
    xvg_canvas_set_line_join(canvas, XVG_LINE_JOIN_ROUND);
    xvg_canvas_set_line_cap(canvas, XVG_LINE_CAP_ROUND);
    xvg_canvas_move_to(canvas, 5, 50);
    xvg_canvas_cubic_to(canvas, 20, 0, 40, 60, 70, 10);
    xvg_canvas_line_to(canvas, 60, 40);
    xvg_canvas_stroke_preserve(canvas);
    xvg_canvas_restore(canvas);
    xvg_canvas_scale(canvas, 0.8f, 0.8f);
    xvg_canvas_stroke(canvas);
    xvg_canvas_restore(canvas);
    xvg_canvas_stroke_rect(canvas, 2, 2, WIDTH - 4, HEIGHT - 4);

    /* a clip, and another in it */
    xvg_canvas_save(canvas);
    xvg_canvas_ellipse(canvas, 40, 30, 30, 20);
    xvg_canvas_clip(canvas);
    xvg_canvas_set_opacity(canvas, 0.5f);
    xvg_canvas_paint(canvas);
    xvg_canvas_save(canvas);
    xvg_canvas_clip_rect(canvas, 20, 10, 30, 30);
    xvg_canvas_set_rgb(canvas, 0, 0.3f, 0.3f);
    xvg_canvas_paint(canvas);
    xvg_canvas_restore(canvas);
    xvg_canvas_set_antialias(canvas, false);
    xvg_canvas_round_rect(canvas, 15, 15, 50, 30, 6, 6);
    xvg_canvas_stroke(canvas);
    xvg_canvas_restore(canvas);

    /* texts */
    xvg_font_face_t *face = font_load();
    if (face != NULL)
        xvg_canvas_add_font_face(canvas, "Test", false, false, face);
    xvg_font_face_destroy(face);
    if (!xvg_canvas_add_font_file(canvas, "file", false, false, font_files[0], 0) ||
        !xvg_canvas_select_font_face(canvas, "Test", false, false))
        return false;
    xvg_canvas_set_font_size(canvas, 18);
    xvg_canvas_set_rgb(canvas, 0, 0, 0);
    xvg_canvas_fill_text(canvas, "A text A", -1, XVG_TEXT_ENCODING_UTF8, 4, 25);
    xvg_canvas_stroke_text(canvas, "BAB", -1, XVG_TEXT_ENCODING_UTF8, 4, 50);
    xvg_canvas_save(canvas);
    xvg_canvas_clip_text(canvas, "AAA", -1, XVG_TEXT_ENCODING_UTF8, 30, 55);
    xvg_canvas_set_rgb(canvas, 1, 0, 0);
    xvg_canvas_paint(canvas);
    xvg_canvas_restore(canvas);
    return texture != NULL;
}

static bool try_canvas(xvg_surface_t *surface, uint64_t *hash)
{
    xvg_canvas_t *canvas = xvg_canvas_create(surface);
    CHECK((canvas == NULL) || (surface != NULL));
    if (canvas == NULL)
        return false;

    bool done = draw_canvas(canvas);
    bool failed = xvg_canvas_failed(canvas);
    if (failed || (done && !add_surface(hash, surface)))
        done = false;

    /* it is remembered, also with another path */
    xvg_canvas_new_path(canvas);
    CHECK(xvg_canvas_failed(canvas) == failed);
    xvg_canvas_destroy(canvas);
    return done;
}

static bool try_image(uint64_t *hash)
{
    xvg_surface_t *surface = xvg_surface_image_create(WIDTH, HEIGHT);
    bool done = try_canvas(surface, hash);
    xvg_surface_destroy(surface);
    return done;
}

static bool try_svg(uint64_t *hash)
{
    xvg_surface_t *surface = xvg_surface_svg_create(WIDTH, HEIGHT);
    bool done = try_canvas(surface, hash);
    xvg_surface_destroy(surface);
    return done;
}

/* What is asked to a canvas also needs memory: the answer is not good if it had none */
static bool try_queries(uint64_t *hash)
{
    static const float dashes[] = { 5, 3 };

    unsigned char data[4 * 16 * 16] = { 0 };
    xvg_surface_t *surface = xvg_surface_image_create_for_data(data, 16, 16, 4 * 16);
    xvg_canvas_t *canvas = xvg_canvas_create(surface);
    xvg_surface_destroy(surface);
    if (canvas == NULL)
        return false;

    xvg_canvas_circle(canvas, 8, 8, 6);
    xvg_canvas_set_line_width(canvas, 2);
    xvg_canvas_set_dash(canvas, 0, dashes, STATIC_ARRAY_SIZE(dashes));
    bool answers[] = {
        xvg_canvas_fill_contains(canvas, 8, 8),   xvg_canvas_fill_contains(canvas, 1, 1),
        xvg_canvas_stroke_contains(canvas, 8, 8), xvg_canvas_clip_contains(canvas, 8, 8),
    };
    xvg_rect_t extents[4];
    xvg_canvas_fill_extents(canvas, &extents[0]);
    xvg_canvas_stroke_extents(canvas, &extents[1]);
    xvg_canvas_clip_extents(canvas, &extents[2]);
    xvg_canvas_clip(canvas);
    xvg_canvas_clip_extents(canvas, &extents[3]);

    bool done = !xvg_canvas_failed(canvas);
    add_hash(hash, answers, sizeof(answers));
    add_hash(hash, extents, sizeof(extents));
    xvg_canvas_destroy(canvas);
    return done;
}

DEF_TEST(canvas)
{
    TRY_ALL(try_image);
    TRY_ALL(try_svg);
    TRY_ALL(try_queries);

    return 0;
}

/* An image with more colors than the ones that a sixel image can have */
static bool try_output(bool (*write)(const xvg_surface_t *, xvg_write_func_t, void *),
                       uint64_t *hash)
{
    static unsigned char data[4 * WIDTH * HEIGHT];
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(data); i++)
        data[i] = i % 4 == 3 ? 0xff : (unsigned char)(i * (1 + i % 4) / 7);

    xvg_surface_t *surface = xvg_surface_image_create_for_data(data, WIDTH, HEIGHT, 4 * WIDTH);
    if (surface == NULL)
        return false;
    bool done = write(surface, write_hash, hash);
    xvg_surface_destroy(surface);
    return done;
}

static bool try_png(uint64_t *hash)
{
    return try_output(xvg_surface_write_to_png_stream, hash);
}

static bool try_sixel(uint64_t *hash)
{
    return try_output(xvg_surface_write_to_sixel_stream, hash);
}

DEF_TEST(output)
{
    TRY_ALL(try_png);
    TRY_ALL(try_sixel);

    return 0;
}

int main(void)
{
    font_size = test_font_make(font, "Test");
    if (font_files_make() != 0) {
        printf("cannot write the fonts of the tests in %s: %s\n", font_dir, STRERRNO);
        font_files_remove();
        return 1;
    }

    RUN_TEST(path);
    RUN_TEST(font);
    RUN_TEST(canvas);
    RUN_TEST(output);

    font_files_remove();

    END_TEST;
}
