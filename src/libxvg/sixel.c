/*
 * this file is derived from "sixel" original version (2014-3-2)
 * http://nanno.dip.jp/softlib/man/rlogin/sixel.tar.gz
 *
 * Initial developer of this file is kmiya@culti.
 *
 * He distributes it under very permissive license which permits
 * useing, copying, modification, redistribution, and all other
 * public activities without any restrictions.
 *
 * He declares this is compatible with MIT/BSD/GPL.
 *
 * Hayaki Saito (saitoha@me.com) modified this and re-licensed
 * it under the MIT license.
 *
 * Araki Ken added high-color encoding mode(sixel_encode_highcolor)
 * extension.
 *
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <inttypes.h>

#define DCS_START_7BIT             "\033P"
#define DCS_START_7BIT_SIZE        (sizeof(DCS_START_7BIT) - 1)
#define DCS_START_8BIT             "\220"
#define DCS_START_8BIT_SIZE        (sizeof(DCS_START_8BIT) - 1)
#define DCS_END_7BIT               "\033\\"
#define DCS_END_7BIT_SIZE          (sizeof(DCS_END_7BIT) - 1)
#define DCS_END_8BIT               "\234"
#define DCS_END_8BIT_SIZE          (sizeof(DCS_END_8BIT) - 1)
#define DCS_7BIT(x)                DCS_START_7BIT x DCS_END_7BIT
#define DCS_8BIT(x)                DCS_START_8BIT x DCS_END_8BIT
#define SCREEN_PACKET_SIZE         256
#define SIXEL_OUTPUT_PACKET_SIZE   16384

#define SIXEL_PALETTE_MAX          256

#define SIXEL_OK                   0x0000
#define SIXEL_FALSE                0x1000
#define SIXEL_RUNTIME_ERROR        (SIXEL_FALSE         | 0x0100)
#define SIXEL_BAD_ALLOCATION       (SIXEL_RUNTIME_ERROR | 0x0001)
#define SIXEL_BAD_ARGUMENT         (SIXEL_RUNTIME_ERROR | 0x0002)
#define SIXEL_BAD_INTEGER_OVERFLOW (SIXEL_RUNTIME_ERROR | 0x0004)
#define SIXEL_BAD_INPUT            (SIXEL_RUNTIME_ERROR | 0x0003)

#define SIXEL_ENCODEPOLICY_AUTO    0   /* choose encoding policy automatically */
#define SIXEL_ENCODEPOLICY_FAST    1   /* encode as fast as possible */
#define SIXEL_ENCODEPOLICY_SIZE    2   /* encode to as small sixel sequence as possible */

#define SIXEL_FAILED(status)       (((status) & 0x1000) != 0)

#define HAVE_LDIV 0

enum {
    PALETTE_HIT    = 1,
    PALETTE_CHANGE = 2
};

typedef struct sixel_node {
    struct sixel_node *next;
    int pal;
    int sx;
    int mx;
    char *map;
} sixel_node_t;

typedef unsigned char sixel_index_t;

typedef int (* sixel_write_function)(char *data, int size, void *priv);

typedef struct {
    unsigned char *palette;         /* palette definition */
    int ncolors;                    /* active colors */
    int bodyonly;                   /* do not output palette section if true */
    int method_for_diffuse;         /* method for diffusing */
} sixel_dither_t;

typedef struct {
    /* compatiblity flags */

    /* 0: 7bit terminal,
     * 1: 8bit terminal */
    unsigned char has_8bit_control;

    /* 0: the terminal has sixel scrolling
     * 1: the terminal does not have sixel scrolling */
    unsigned char has_sixel_scrolling;

    /* 1: the argument of repeat introducer(DECGRI) is not limitted
       0: the argument of repeat introducer(DECGRI) is limitted 255 */
    unsigned char has_gri_arg_limit;

    /* 0: DECSDM set (CSI ? 80 h) enables sixel scrolling
       1: DECSDM set (CSI ? 80 h) disables sixel scrolling */
    unsigned char has_sdm_glitch;

    /* 0: do not skip DCS envelope
     * 1: skip DCS envelope */
    unsigned char skip_dcs_envelope;

    /* PALETTETYPE_AUTO: select palette type automatically
     * PALETTETYPE_HLS : HLS color space
     * PALETTETYPE_RGB : RGB color space */
    unsigned char palette_type;

    sixel_write_function fn_write;

    int save_pixel;
    int save_count;
    int active_palette;

    sixel_node_t *node_top;
    sixel_node_t *node_free;

    int penetrate_multiplexer;
    int encode_policy;

    void *priv;
    int pos;
    unsigned char buffer[1];
} sixel_output_t;

/*
 * A pixel in 32-bit ARGB format (0xAARRGGBB), premultiplied by alpha, as it
 * is stored in the image surfaces. Sixel has no alpha channel: the
 * premultiplied components are the color composited over black.
 */
typedef struct {
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    uint8_t a;
    uint8_t r;
    uint8_t g;
    uint8_t b;
#else
    uint8_t b;
    uint8_t g;
    uint8_t r;
    uint8_t a;
#endif
} argb_t;

typedef struct {
    size_t width;
    size_t height;
    argb_t **image;
} image_t;

typedef enum {
    SIXEL_DIFFUSE_AUTO     = 0x0,  /* choose diffusion type automatically */
    SIXEL_DIFFUSE_NONE     = 0x1,  /* don't diffuse */
    SIXEL_DIFFUSE_ATKINSON = 0x2,  /* diffuse with Bill Atkinson's method */
    SIXEL_DIFFUSE_FS       = 0x3,  /* diffuse with Floyd-Steinberg method */
    SIXEL_DIFFUSE_JAJUNI   = 0x4,  /* diffuse with Jarvis, Judice & Ninke method */
    SIXEL_DIFFUSE_STUCKI   = 0x5,  /* diffuse with Stucki's method */
    SIXEL_DIFFUSE_BURKES   = 0x6,  /* diffuse with Burkes' method */
    SIXEL_DIFFUSE_A_DITHER = 0x7,  /* positionally stable arithmetic dither */
    SIXEL_DIFFUSE_X_DITHER = 0x8   /* positionally stable arithmetic xor based dither */
} sixel_diffuse_t;

typedef enum {
    SIXEL_PALETTETYPE_AUTO = 0,   /* choose palette type automatically */
    SIXEL_PALETTETYPE_HLS  = 1,   /* HLS colorspace */
    SIXEL_PALETTETYPE_RGB  = 2    /* RGB colorspace */
} sixel_palette_type_t;

/* GNU Screen penetration */
static void sixel_penetrate(sixel_output_t *output, int nwrite, char *dcs_start,
                            char *dcs_end, int const dcs_start_size, int const dcs_end_size)
{
    int const splitsize = SCREEN_PACKET_SIZE - dcs_start_size - dcs_end_size;

    for (int pos = 0; pos < nwrite; pos += splitsize) {
        output->fn_write(dcs_start, dcs_start_size, output->priv);
        output->fn_write(((char *)output->buffer) + pos,
                          nwrite - pos < splitsize ? nwrite - pos: splitsize,
                          output->priv);
        output->fn_write(dcs_end, dcs_end_size, output->priv);
    }
}

static void sixel_advance(sixel_output_t *output, int nwrite)
{
    if ((output->pos += nwrite) >= SIXEL_OUTPUT_PACKET_SIZE) {
        if (output->penetrate_multiplexer) {
            sixel_penetrate(output, SIXEL_OUTPUT_PACKET_SIZE, DCS_START_7BIT,
                                    DCS_END_7BIT, DCS_START_7BIT_SIZE, DCS_END_7BIT_SIZE);
        } else {
            output->fn_write((char *)output->buffer, SIXEL_OUTPUT_PACKET_SIZE, output->priv);
        }
        memcpy(output->buffer, output->buffer + SIXEL_OUTPUT_PACKET_SIZE,
                               (size_t)(output->pos -= SIXEL_OUTPUT_PACKET_SIZE));
    }
}

static void sixel_putc(unsigned char *buffer, unsigned char value)
{
    *buffer = value;
}

static void sixel_puts(unsigned char *buffer, char *value, int size)
{
    memcpy(buffer, (void *)value, (size_t)size);
}

#if HAVE_LDIV
static int sixel_putnum_impl(char *buffer, long value, int pos)
{
    ldiv_t r = ldiv(value, 10);
    if (r.quot > 0) {
        pos = sixel_putnum_impl(buffer, r.quot, pos);
    }
    *(buffer + pos) = '0' + r.rem;
    return pos + 1;
}
#endif

static int sixel_putnum(char *buffer, int value)
{
#if HAVE_LDIV
    int pos = sixel_putnum_impl(buffer, value, 0);
#else
    int pos = sprintf(buffer, "%d", value);
#endif

    return pos;
}

static int sixel_put_flash(sixel_output_t *const output)
{
    if (output->has_gri_arg_limit) {  /* VT240 Max 255 ? */
        while (output->save_count > 255) {
            /* argument of DECGRI('!') is limitted to 255 in real VT */
            sixel_puts(output->buffer + output->pos, "!255", 4);
            sixel_advance(output, 4);
            sixel_putc(output->buffer + output->pos, output->save_pixel);
            sixel_advance(output, 1);
            output->save_count -= 255;
        }
    }

    if (output->save_count > 3) {
        /* DECGRI Graphics Repeat Introducer ! Pn Ch */
        sixel_putc(output->buffer + output->pos, '!');
        sixel_advance(output, 1);
        int nwrite = sixel_putnum((char *)output->buffer + output->pos, output->save_count);
        sixel_advance(output, nwrite);
        sixel_putc(output->buffer + output->pos, output->save_pixel);
        sixel_advance(output, 1);
    } else {
        for (int n = 0; n < output->save_count; n++) {
            output->buffer[output->pos] = output->save_pixel;
            sixel_advance(output, 1);
        }
    }

    output->save_pixel = 0;
    output->save_count = 0;

    return 0;
}

static int sixel_put_pixel(sixel_output_t *const output, int pix)
{
    int status = SIXEL_FALSE;

    if (pix < 0 || pix > '?')
        pix = 0;

    pix += '?';

    if (pix == output->save_pixel) {
        output->save_count++;
    } else {
        status = sixel_put_flash(output);
        if (SIXEL_FAILED(status))
            goto end;
        output->save_pixel = pix;
        output->save_count = 1;
    }

    status = SIXEL_OK;

end:
    return status;
}

static int sixel_node_new(sixel_node_t **np)
{
    int status = SIXEL_FALSE;

    *np = (sixel_node_t *)malloc(sizeof(sixel_node_t));
    if (np == NULL) {
        printf("sixel_node_new: malloc() failed.");
        status = SIXEL_BAD_ALLOCATION;
        goto end;
    }

    status = SIXEL_OK;

end:
    return status;
}

static void sixel_node_del(sixel_output_t *output, sixel_node_t *np)
{
    sixel_node_t *tp;

    if ((tp = output->node_top) == np) {
        output->node_top = np->next;
    } else {
        while (tp->next != NULL) {
            if (tp->next == np) {
                tp->next = np->next;
                break;
            }
            tp = tp->next;
        }
    }

    np->next = output->node_free;
    output->node_free = np;
}

static int sixel_put_node(sixel_output_t *output, int *x, sixel_node_t *np, int ncolors,
                          int keycolor)
{
    int status = SIXEL_FALSE;

    if (ncolors != 2 || keycolor == (-1)) {
        /* designate palette index */
        if (output->active_palette != np->pal) {
            sixel_putc(output->buffer + output->pos, '#');
            sixel_advance(output, 1);
            int nwrite = sixel_putnum((char *)output->buffer + output->pos, np->pal);
            sixel_advance(output, nwrite);
            output->active_palette = np->pal;
        }
    }

    /* Every column must be written: the pixels of the key color are already
     * left out of the map, and 'x' is a position, not a color index. */
    for (; *x < np->sx; ++*x) {
        status = sixel_put_pixel(output, 0);
        if (SIXEL_FAILED(status)) {
            goto end;
        }
    }

    for (; *x < np->mx; ++*x) {
        status = sixel_put_pixel(output, np->map[*x]);
        if (SIXEL_FAILED(status)) {
            goto end;
        }
    }

    status = sixel_put_flash(output);
    if (SIXEL_FAILED(status))
        goto end;

end:
    return status;
}

static int sixel_encode_header(int width, int height, sixel_output_t *output)
{
    int status = SIXEL_FALSE;
    int nwrite;
    int p[3] = {0, 0, 0};
    int pcount = 3;
    int use_raster_attributes = 1;

    output->pos = 0;

    if (!output->skip_dcs_envelope) {
        if (output->has_8bit_control) {
            sixel_puts(output->buffer + output->pos, DCS_START_8BIT, DCS_START_8BIT_SIZE);
            sixel_advance(output, DCS_START_8BIT_SIZE);
        } else {
            sixel_puts(output->buffer + output->pos, DCS_START_7BIT, DCS_START_7BIT_SIZE);
            sixel_advance(output, DCS_START_7BIT_SIZE);
        }
    }

    if (p[2] == 0) {
        pcount--;
        if (p[1] == 0) {
            pcount--;
            if (p[0] == 0) {
                pcount--;
            }
        }
    }

    if (pcount > 0) {
        nwrite = sixel_putnum((char *)output->buffer + output->pos, p[0]);
        sixel_advance(output, nwrite);
        if (pcount > 1) {
            sixel_putc(output->buffer + output->pos, ';');
            sixel_advance(output, 1);
            nwrite = sixel_putnum((char *)output->buffer + output->pos, p[1]);
            sixel_advance(output, nwrite);
            if (pcount > 2) {
                sixel_putc(output->buffer + output->pos, ';');
                sixel_advance(output, 1);
                nwrite = sixel_putnum((char *)output->buffer + output->pos, p[2]);
                sixel_advance(output, nwrite);
            }
        }
    }

    sixel_putc(output->buffer + output->pos, 'q');
    sixel_advance(output, 1);

    if (use_raster_attributes) {
        sixel_puts(output->buffer + output->pos, "\"1;1;", 5);
        sixel_advance(output, 5);
        nwrite = sixel_putnum((char *)output->buffer + output->pos, width);
        sixel_advance(output, nwrite);
        sixel_putc(output->buffer + output->pos, ';');
        sixel_advance(output, 1);
        nwrite = sixel_putnum((char *)output->buffer + output->pos, height);
        sixel_advance(output, nwrite);
    }

    status = SIXEL_OK;

    return status;
}

static int output_rgb_palette_definition(sixel_output_t *output, unsigned char *palette, int n,
                                         int keycolor)
{
    int status = SIXEL_FALSE;

    if (n != keycolor) {
        /* DECGCI Graphics Color Introducer  # Pc ; Pu; Px; Py; Pz */
        sixel_putc(output->buffer + output->pos, '#');
        sixel_advance(output, 1);
        int nwrite = sixel_putnum((char *)output->buffer + output->pos, n);
        sixel_advance(output, nwrite);
        sixel_puts(output->buffer + output->pos, ";2;", 3);
        sixel_advance(output, 3);
        nwrite = sixel_putnum((char *)output->buffer + output->pos,
                              (palette[n * 3 + 0] * 100 + 127) / 255);
        sixel_advance(output, nwrite);
        sixel_putc(output->buffer + output->pos, ';');
        sixel_advance(output, 1);
        nwrite = sixel_putnum((char *)output->buffer + output->pos,
                              (palette[n * 3 + 1] * 100 + 127) / 255);
        sixel_advance(output, nwrite);
        sixel_putc(output->buffer + output->pos, ';');
        sixel_advance(output, 1);
        nwrite = sixel_putnum((char *)output->buffer + output->pos,
                              (palette[n * 3 + 2] * 100 + 127) / 255);
        sixel_advance(output, nwrite);
    }

    status = SIXEL_OK;

    return status;
}

static int output_hls_palette_definition(sixel_output_t *output, unsigned char *palette, int n,
                                         int keycolor)
{
    int status = SIXEL_FALSE;
    int h;
    int s;

    if (n != keycolor) {
        int r = palette[n * 3 + 0];
        int g = palette[n * 3 + 1];
        int b = palette[n * 3 + 2];
        int max = r > g ? (r > b ? r: b): (g > b ? g: b);
        int min = r < g ? (r < b ? r: b): (g < b ? g: b);
        int l = ((max + min) * 100 + 255) / 510;

        if (max == min) {
            h = s = 0;
        } else {
            if (l < 50) {
                s = ((max - min) * 100) / (max + min);
            } else {
                s = ((max - min) * 100) / ((255 - max) + (255 - min));
            }
            if (r == max) {
                h = 120 + (g - b) * 60 / (max - min);
            } else if (g == max) {
                h = 240 + (b - r) * 60 / (max - min);
            } else if (r < g) /* if (b == max) */ {
                h = 360 + (r - g) * 60 / (max - min);
            } else {
                h = 0 + (r - g) * 60 / (max - min);
            }
        }
        /* DECGCI Graphics Color Introducer  # Pc ; Pu; Px; Py; Pz */
        sixel_putc(output->buffer + output->pos, '#');
        sixel_advance(output, 1);
        int nwrite = sixel_putnum((char *)output->buffer + output->pos, n);
        sixel_advance(output, nwrite);
        sixel_puts(output->buffer + output->pos, ";1;", 3);
        sixel_advance(output, 3);
        nwrite = sixel_putnum((char *)output->buffer + output->pos, h);
        sixel_advance(output, nwrite);
        sixel_putc(output->buffer + output->pos, ';');
        sixel_advance(output, 1);
        nwrite = sixel_putnum((char *)output->buffer + output->pos, l);
        sixel_advance(output, nwrite);
        sixel_putc(output->buffer + output->pos, ';');
        sixel_advance(output, 1);
        nwrite = sixel_putnum((char *)output->buffer + output->pos, s);
        sixel_advance(output, nwrite);
    }

    status = SIXEL_OK;
    return status;
}

static int sixel_encode_body(sixel_index_t *pixels, int width, int height, unsigned char *palette,
                             int ncolors, int keycolor, int bodyonly, sixel_output_t *output,
                             unsigned char *palstate)
{
    int status = SIXEL_FALSE;
    int mx;
    int pix;
    sixel_node_t *np, *tp, top;
    int fillable;

    if (ncolors < 1) {
        status = SIXEL_BAD_ARGUMENT;
        goto end;
    }
    int len = ncolors * width;
    output->active_palette = (-1);

    char *map = (char *)calloc((size_t)len, sizeof(char));
    if (map == NULL) {
        printf("sixel_encode_body: calloc() failed.");
        status = SIXEL_BAD_ALLOCATION;
        goto end;
    }

    if (!bodyonly && (ncolors != 2 || keycolor == (-1))) {
        if (output->palette_type == SIXEL_PALETTETYPE_HLS) {
            for (int n = 0; n < ncolors; n++) {
                status = output_hls_palette_definition(output, palette, n, keycolor);
                if (SIXEL_FAILED(status))
                    goto end;
            }
        } else {
            for (int n = 0; n < ncolors; n++) {
                status = output_rgb_palette_definition(output, palette, n, keycolor);
                if (SIXEL_FAILED(status))
                    goto end;
            }
        }
    }

    int y, i;
    for (y = i = 0; y < height; y++) {
        if (output->encode_policy != SIXEL_ENCODEPOLICY_SIZE) {
            fillable = 0;
        } else if (palstate) {
            /* high color sixel */
            pix = pixels[(y - i) * width];
            if (pix >= ncolors) {
                fillable = 0;
            } else {
                fillable = 1;
            }
        } else {
            /* normal sixel */
            fillable = 1;
        }
        for (int x = 0; x < width; x++) {
            if (y > INT_MAX / width) {
                /* integer overflow */
                printf("sixel_encode_body: integer overflow detected. (y > INT_MAX)");
                status = SIXEL_BAD_INTEGER_OVERFLOW;
                goto end;
            }
            int check_integer_overflow = y * width;
            if (check_integer_overflow > INT_MAX - x) {
                /* integer overflow */
                printf("sixel_encode_body: integer overflow detected. (y * width > INT_MAX - x)");
                status = SIXEL_BAD_INTEGER_OVERFLOW;
                goto end;
            }
            pix = pixels[check_integer_overflow + x];  /* color index */
            if (pix >= 0 && pix < ncolors && pix != keycolor) {
                if (pix > INT_MAX / width) {
                    /* integer overflow */
                    printf("sixel_encode_body: integer overflow detected."
                           " (pix > INT_MAX / width)");
                    status = SIXEL_BAD_INTEGER_OVERFLOW;
                    goto end;
                }
                check_integer_overflow = pix * width;
                if (check_integer_overflow > INT_MAX - x) {
                    /* integer overflow */
                    printf("sixel_encode_body: integer overflow detected."
                           " (pix * width > INT_MAX - x)");
                    status = SIXEL_BAD_INTEGER_OVERFLOW;
                    goto end;
                }
                map[pix * width + x] |= (1 << i);
            }
            else if (!palstate) {
                fillable = 0;
            }
        }

        if (++i < 6 && (y + 1) < height) {
            continue;
        }

        for (int c = 0; c < ncolors; c++) {
            for (int sx = 0; sx < width; sx++) {
                if (*(map + c * width + sx) == 0)
                    continue;

                for (mx = sx + 1; mx < width; mx++) {
                    if (*(map + c * width + mx) != 0)
                        continue;

                    int n;
                    for (n = 1; (mx + n) < width; n++) {
                        if (*(map + c * width + mx + n) != 0)
                            break;
                    }

                    if (n >= 10 || (mx + n) >= width)
                        break;
                    mx = mx + n - 1;
                }

                if ((np = output->node_free) != NULL) {
                    output->node_free = np->next;
                } else {
                    status = sixel_node_new(&np);
                    if (SIXEL_FAILED(status))
                        goto end;
                }

                np->pal = c;
                np->sx = sx;
                np->mx = mx;
                np->map = map + c * width;

                top.next = output->node_top;
                tp = &top;

                while (tp->next != NULL) {
                    if (np->sx < tp->next->sx) {
                        break;
                    } else if ((np->sx == tp->next->sx) && (np->mx > tp->next->mx)) {
                        break;
                    }
                    tp = tp->next;
                }

                np->next = tp->next;
                tp->next = np;
                output->node_top = top.next;

                sx = mx - 1;
            }

        }

        if (y >= 6) {
            /* DECGNL Graphics Next Line, only between bands: an image with
             * less than 6 rows ends its first band with y < 5. */
            output->buffer[output->pos] = '-';
            sixel_advance(output, 1);
        }

        for (int x = 0; (np = output->node_top) != NULL;) {
            if (x > np->sx) {
                /* DECGCR Graphics Carriage Return */
                output->buffer[output->pos] = '$';
                sixel_advance(output, 1);
                x = 0;
            }

            if (fillable) {
                memset(np->map + np->sx, (1 << i) - 1, (size_t)(np->mx - np->sx));
            }
            status = sixel_put_node(output, &x, np, ncolors, keycolor);
            if (SIXEL_FAILED(status)) {
                goto end;
            }
            sixel_node_t *next = np->next;
            sixel_node_del(output, np);
            np = next;

            while (np != NULL) {
                if (np->sx < x) {
                    np = np->next;
                    continue;
                }

                if (fillable) {
                    memset(np->map + np->sx, (1 << i) - 1, (size_t)(np->mx - np->sx));
                }
                status = sixel_put_node(output, &x, np, ncolors, keycolor);
                if (SIXEL_FAILED(status))
                    goto end;
                next = np->next;
                sixel_node_del(output, np);
                np = next;
            }

            fillable = 0;
        }

        i = 0;
        memset(map, 0, (size_t)len);
    }

    if (palstate) {
        output->buffer[output->pos] = '$';
        sixel_advance(output, 1);
    }

    status = SIXEL_OK;

end:
    /* free nodes */
    while ((np = output->node_free) != NULL) {
        output->node_free = np->next;
        free(np);
    }
    output->node_top = NULL;

    free(map);

    return status;
}

static int sixel_encode_footer(sixel_output_t *output)
{
    int status = SIXEL_FALSE;

    if (!output->skip_dcs_envelope && !output->penetrate_multiplexer) {
        if (output->has_8bit_control) {
            sixel_puts(output->buffer + output->pos, DCS_END_8BIT, DCS_END_8BIT_SIZE);
            sixel_advance(output, DCS_END_8BIT_SIZE);
        } else {
            sixel_puts(output->buffer + output->pos, DCS_END_7BIT, DCS_END_7BIT_SIZE);
            sixel_advance(output, DCS_END_7BIT_SIZE);
        }
    }

    /* flush buffer */
    if (output->pos > 0) {
        if (output->penetrate_multiplexer) {
            sixel_penetrate(output, output->pos, DCS_START_7BIT, DCS_END_7BIT,
                                                 DCS_START_7BIT_SIZE, DCS_END_7BIT_SIZE);
            output->fn_write((char *)DCS_7BIT("\033") DCS_7BIT("\\"),
                             (DCS_START_7BIT_SIZE + 1 + DCS_END_7BIT_SIZE) * 2,
                             output->priv);
        } else {
            output->fn_write((char *)output->buffer, output->pos, output->priv);
        }
    }

    status = SIXEL_OK;

    return status;
}

static inline void pixel_add(argb_t *pixels, int n, int er, int eg, int eb)
{
    argb_t pixel = pixels[n];
    int r = pixel.r + er;
    int g = pixel.g + eg;
    int b = pixel.b + eb;
    pixel.r = r > 0xff ? 0xff : r;
    pixel.g = g > 0xff ? 0xff : g;
    pixel.b = b > 0xff ? 0xff : b;
    pixels[n] = pixel;
}

static void dither_func_fs(argb_t *pixels, int width)
{
    int error_r = pixels[0].r & 0x7;
    int error_g = pixels[0].g & 0x7;
    int error_b = pixels[0].b & 0x7;

    /* Floyd Steinberg Method
     *          curr    7/16
     *  3/16    5/48    1/16
     */

    pixel_add(pixels, width * 0 + 1, error_r * 5 >> 4, error_g * 5 >> 4, error_b * 5 >> 4);
    pixel_add(pixels, width * 1 - 1, error_r * 3 >> 4, error_g * 3 >> 4, error_b * 3 >> 4);
    pixel_add(pixels, width * 1 + 0, error_r * 5 >> 4, error_g * 5 >> 4, error_b * 5 >> 4);
}

static void dither_func_atkinson(argb_t *pixels, int width)
{
    int error_r = (pixels[0].r & 0x7) + 4;
    int error_g = (pixels[0].g & 0x7) + 4;
    int error_b = (pixels[0].b & 0x7) + 4;

    /* Atkinson's Method
     *          curr    1/8    1/8
     *   1/8     1/8    1/8
     *           1/8
     */

    pixel_add(pixels, width * 0 + 1, error_r >> 3, error_g >> 3, error_b >> 3);
    pixel_add(pixels, width * 0 + 2, error_r >> 3, error_g >> 3, error_b >> 3);
    pixel_add(pixels, width * 1 - 1, error_r >> 3, error_g >> 3, error_b >> 3);
    pixel_add(pixels, width * 1 + 0, error_r >> 3, error_g >> 3, error_b >> 3);
    pixel_add(pixels, width * 1 + 1, error_r >> 3, error_g >> 3, error_b >> 3);
    pixel_add(pixels, width * 2 + 0, error_r >> 3, error_g >> 3, error_b >> 3);
}

static void dither_func_jajuni(argb_t *pixels, int width)
{
    int error_r = (pixels[0].r & 0x7) + 4;
    int error_g = (pixels[0].g & 0x7) + 4;
    int error_b = (pixels[0].b & 0x7) + 4;

    /* Jarvis, Judice & Ninke Method
     *                  curr    7/48    5/48
     *  3/48    5/48    7/48    5/48    3/48
     *  1/48    3/48    5/48    3/48    1/48
     */

    pixel_add(pixels, width * 0 + 1, error_r * 7 / 48, error_g * 7 / 48,  error_b * 7 / 48);
    pixel_add(pixels, width * 0 + 2, error_r * 5 / 48, error_g * 5 / 48,  error_b * 5 / 48);
    pixel_add(pixels, width * 1 - 2, error_r * 3 / 48, error_g * 3 / 48,  error_b * 3 / 48);
    pixel_add(pixels, width * 1 - 1, error_r * 5 / 48, error_g * 5 / 48,  error_b * 5 / 48);
    pixel_add(pixels, width * 1 + 0, error_r * 7 / 48, error_g * 7 / 48,  error_b * 7 / 48);
    pixel_add(pixels, width * 1 + 1, error_r * 5 / 48, error_g * 5 / 48,  error_b * 5 / 48);
    pixel_add(pixels, width * 1 + 2, error_r * 3 / 48, error_g * 3 / 48,  error_b * 3 / 48);
    pixel_add(pixels, width * 2 - 2, error_r * 1 / 48, error_g * 1 / 48,  error_b * 1 / 48);
    pixel_add(pixels, width * 2 - 1, error_r * 3 / 48, error_g * 3 / 48,  error_b * 3 / 48);
    pixel_add(pixels, width * 2 + 0, error_r * 5 / 48, error_g * 5 / 48,  error_b * 5 / 48);
    pixel_add(pixels, width * 2 + 1, error_r * 3 / 48, error_g * 3 / 48,  error_b * 3 / 48);
    pixel_add(pixels, width * 2 + 2, error_r * 1 / 48, error_g * 1 / 48,  error_b * 1 / 48);
}

static void dither_func_stucki(argb_t *pixels, int width)
{
    int error_r = (pixels[0].r & 0x7) + 4;
    int error_g = (pixels[0].g & 0x7) + 4;
    int error_b = (pixels[0].b & 0x7) + 4;

    /* Stucki's Method
     *                  curr    8/48    4/48
     *  2/48    4/48    8/48    4/48    2/48
     *  1/48    2/48    4/48    2/48    1/48
     */

    pixel_add(pixels, width * 0 + 1, error_r * 8 / 48, error_g * 8 / 48, error_b * 8 / 48);
    pixel_add(pixels, width * 0 + 2, error_r * 4 / 48, error_g * 4 / 48, error_b * 4 / 48);
    pixel_add(pixels, width * 1 - 2, error_r * 2 / 48, error_g * 2 / 48, error_b * 2 / 48);
    pixel_add(pixels, width * 1 - 1, error_r * 4 / 48, error_g * 4 / 48, error_b * 4 / 48);
    pixel_add(pixels, width * 1 + 0, error_r * 8 / 48, error_g * 8 / 48, error_b * 8 / 48);
    pixel_add(pixels, width * 1 + 1, error_r * 4 / 48, error_g * 4 / 48, error_b * 4 / 48);
    pixel_add(pixels, width * 1 + 2, error_r * 2 / 48, error_g * 2 / 48, error_b * 2 / 48);
    pixel_add(pixels, width * 2 - 2, error_r * 1 / 48, error_g * 1 / 48, error_b * 1 / 48);
    pixel_add(pixels, width * 2 - 1, error_r * 2 / 48, error_g * 2 / 48, error_b * 2 / 48);
    pixel_add(pixels, width * 2 + 0, error_r * 4 / 48, error_g * 4 / 48, error_b * 4 / 48);
    pixel_add(pixels, width * 2 + 1, error_r * 2 / 48, error_g * 2 / 48, error_b * 2 / 48);
    pixel_add(pixels, width * 2 + 2, error_r * 1 / 48, error_g * 1 / 48, error_b * 1 / 48);
}

static void dither_func_burkes(argb_t *pixels, int width)
{
    int error_r = (pixels[0].r & 0x7) + 2;
    int error_g = (pixels[0].g & 0x7) + 2;
    int error_b = (pixels[0].b & 0x7) + 2;

    /* Burkes' Method
     *                  curr    4/16    2/16
     *  1/16    2/16    4/16    2/16    1/16
     */

    pixel_add(pixels, width * 0 + 1, error_r * 4 / 16, error_g * 4 / 16, error_b * 4 / 16);
    pixel_add(pixels, width * 0 + 2, error_r * 2 / 16, error_g * 2 / 16, error_b * 2 / 16);
    pixel_add(pixels, width * 1 - 2, error_r * 1 / 16, error_g * 1 / 16, error_b * 1 / 16);
    pixel_add(pixels, width * 1 - 1, error_r * 2 / 16, error_g * 2 / 16, error_b * 2 / 16);
    pixel_add(pixels, width * 1 + 0, error_r * 4 / 16, error_g * 4 / 16, error_b * 4 / 16);
    pixel_add(pixels, width * 1 + 1, error_r * 2 / 16, error_g * 2 / 16, error_b * 2 / 16);
    pixel_add(pixels, width * 1 + 2, error_r * 1 / 16, error_g * 1 / 16, error_b * 1 / 16);
}

static uint8_t pixel_a_dither(uint8_t data, int c, int x, int y)
{
    float mask = (((x + c * 17) + y * 236) * 119) & 255;
    mask = ((mask - 128) / 256.0f) ;
    float value = data + mask;
    if (value < 0)
        value = 0;
    value = value > 255 ? 255 : value;
    return value;
}

static void dither_func_a_dither(argb_t *pixels, int width, int x, int y)
{
    (void) width; /* unused */

    argb_t pixel = pixels[0];
    pixel.r = pixel_a_dither(pixel.r, 0, x, y);
    pixel.g = pixel_a_dither(pixel.g, 1, x, y);
    pixel.b = pixel_a_dither(pixel.b, 2, x, y);
    pixels[0] = pixel;
}

static uint8_t pixel_x_dither(uint8_t data, int c, int x, int y)
{
    float mask = (((x + c * 17) ^ y * 236) * 1234) & 511;
    mask = ((mask - 128) / 512.0f) ;
    float value = data + mask;
    if (value < 0)
        value = 0;
    value = value > 255 ? 255 : value;
    return value;
}

static void dither_func_x_dither(argb_t *pixels, int width, int x, int y)
{
    (void) width; /* unused */

    argb_t pixel = pixels[0];
    pixel.r = pixel_x_dither(pixel.r, 0, x, y);
    pixel.g = pixel_x_dither(pixel.g, 1, x, y);
    pixel.b = pixel_x_dither(pixel.b, 2, x, y);
    pixels[0] = pixel;
}

static void sixel_apply_15bpp_dither(argb_t *pixels, int x, int y, int width, int height,
                                                     int method_for_diffuse)
{
    /* apply floyd steinberg dithering */
    switch (method_for_diffuse) {
    case SIXEL_DIFFUSE_FS:
        if (x < width - 1 && y < height - 1)
            dither_func_fs(pixels, width);
        break;
    case SIXEL_DIFFUSE_ATKINSON:
        if (x < width - 2 && y < height - 2)
            dither_func_atkinson(pixels, width);
        break;
    case SIXEL_DIFFUSE_JAJUNI:
        if (x < width - 2 && y < height - 2)
            dither_func_jajuni(pixels, width);
        break;
    case SIXEL_DIFFUSE_STUCKI:
        if (x < width - 2 && y < height - 2)
            dither_func_stucki(pixels, width);
        break;
    case SIXEL_DIFFUSE_BURKES:
        if (x < width - 2 && y < height - 1)
            dither_func_burkes(pixels, width);
        break;
    case SIXEL_DIFFUSE_A_DITHER:
        dither_func_a_dither(pixels, width, x, y);
        break;
    case SIXEL_DIFFUSE_X_DITHER:
        dither_func_x_dither(pixels, width, x, y);
        break;
    case SIXEL_DIFFUSE_NONE:
    default:
        break;
    }
}

static int sixel_encode_highcolor(argb_t *pixels, int width, int height,
                                                  sixel_dither_t *dither, sixel_output_t *output)
{
    int status = SIXEL_FALSE;
    unsigned char *normalized_pixels = NULL;
    unsigned char palhitcount[SIXEL_PALETTE_MAX] = {0};
    unsigned char palstate[SIXEL_PALETTE_MAX];
    int const maxcolors = 1 << 15;
    int whole_size = width * height  /* for paletted_pixels */
                   + maxcolors       /* for rgbhit */
                   + maxcolors       /* for rgb2pal */
                   + width * 6;      /* for marks */
    int x;
    int pix;
    int orig_height;
    unsigned char *pal;

    sixel_index_t *paletted_pixels = malloc((size_t)whole_size);
    if (paletted_pixels == NULL) {
        goto error;
    }
    unsigned char *rgbhit = paletted_pixels + width * height;
    memset(rgbhit, 0, (size_t)(maxcolors * 2 + width * 6));
    unsigned char *rgb2pal = rgbhit + maxcolors;
    /* Mark sixel line pixels which have been already drawn. */
    unsigned char *marks = rgb2pal + maxcolors;
    int output_count = 0;

next:
    {
        unsigned char *dst = paletted_pixels;
        int nextpal = 0;
        int threshold = 1;
        int dirty = 0;
        unsigned char *mptr = marks;
        memset(palstate, 0, sizeof(palstate));
        int y = 0;
        int mod_y = 0;

        while (1) {
            for (x = 0; x < width; x++, mptr++, dst++, pixels++) {
                if (*mptr) {
                    *dst = 255;
                } else {
                    sixel_apply_15bpp_dither(pixels, x, y, width, height,
                                             dither->method_for_diffuse);

                    pix = ((pixels[0].r & 0xf8) << 7) |
                          ((pixels[0].g & 0xf8) << 2) |
                          ((pixels[0].b >> 3) & 0x1f);

                    if (!rgbhit[pix]) {
                        while (1) {
                            if (nextpal >= 255) {
                                if (threshold >= 255) {
                                    break;
                                } else {
                                    threshold = (threshold == 1) ? 9: 255;
                                    nextpal = 0;
                                }
                            } else if (palstate[nextpal] || palhitcount[nextpal] > threshold) {
                                nextpal++;
                            } else {
                                break;
                            }
                        }

                        if (nextpal >= 255) {
                            dirty = 1;
                            *dst = 255;
                        } else {
                            pal = dither->palette + (nextpal * 3);

                            rgbhit[pix] = 1;
                            if (output_count > 0) {
                                rgbhit[((pal[0] & 0xf8) << 7) |
                                       ((pal[1] & 0xf8) << 2) |
                                       ((pal[2] >> 3) & 0x1f)] = 0;
                            }
                            *dst = rgb2pal[pix] = nextpal++;
                            *mptr = 1;
                            palstate[*dst] = PALETTE_CHANGE;
                            palhitcount[*dst] = 1;
                            *(pal++) = pixels[0].r;
                            *(pal++) = pixels[0].g;
                            *(pal++) = pixels[0].b;
                        }
                    } else {
                        *dst = rgb2pal[pix];
                        *mptr = 1;
                        if (!palstate[*dst]) {
                            palstate[*dst] = PALETTE_HIT;
                        }
                        if (palhitcount[*dst] < 255) {
                            palhitcount[*dst]++;
                        }
                    }
                }
            }

            if (++y >= height) {
                if (dirty) {
                    mod_y = 5;
                } else {
                    goto end;
                }
            }
            if (dirty && (mod_y == 5 || y >= height)) {
                orig_height = height;

                if (output_count++ == 0) {
                    status = sixel_encode_header(width, height, output);
                    if (SIXEL_FAILED(status))
                        goto error;
                }
                height = y;
                status = sixel_encode_body(paletted_pixels, width, height,
                                           dither->palette, 255, 255,
                                           dither->bodyonly,
                                           output, palstate);
                if (SIXEL_FAILED(status))
                    goto error;
                if (y >= orig_height) {
                  goto end;
                }
                pixels -= (6 * width);
                height = orig_height - height + 6;
                goto next;
            }

            if (++mod_y == 6) {
                mptr = (unsigned char *)memset(marks, 0, (size_t)(width * 6));
                mod_y = 0;
            }
        }

        goto next;
    }

end:
    if (output_count == 0) {
        status = sixel_encode_header(width, height, output);
        if (SIXEL_FAILED(status))
            goto error;
    }
    status = sixel_encode_body(paletted_pixels, width, height,
                               dither->palette, 255, 255,
                               dither->bodyonly, output, palstate);
    if (SIXEL_FAILED(status))
        goto error;

    status = sixel_encode_footer(output);
    if (SIXEL_FAILED(status))
        goto error;

error:
    free(paletted_pixels);
    free(normalized_pixels);

    return status;
}

/* The pixels are 32-bit premultiplied ARGB, they are modified by the dithering. */
int sixel_encode(void *data, int width, int height,
                 sixel_dither_t *dither, sixel_output_t *output)
{
    argb_t *pixels = data;

    if (width < 1) {
        printf("sixel_encode: bad width parameter. (width < 1)");
        return -1;
    }

    if (height < 1) {
        printf("sixel_encode: bad height parameter. (height < 1)");
        return -1;
    }

    return sixel_encode_highcolor(pixels, width, height, dither, output);
}

void sixel_output_free(sixel_output_t *output)
{
    if (output == NULL)
        return;

    free(output);
}

sixel_output_t *sixel_output_new(sixel_write_function fn_write, void *priv)
{
    sixel_output_t *output = malloc(sizeof(sixel_output_t) + SIXEL_OUTPUT_PACKET_SIZE * 2);
    if (output == NULL) {
        printf("sixel_output_new: sixel_allocator_malloc() failed.");
        return NULL;
    }

    output->has_8bit_control = 0;
    output->has_sdm_glitch = 0;
    output->has_gri_arg_limit = 1;
    output->skip_dcs_envelope = 0;
    output->palette_type = SIXEL_PALETTETYPE_RGB;
    output->fn_write = fn_write;
    output->save_pixel = 0;
    output->save_count = 0;
    output->active_palette = -1;
    output->node_top = NULL;
    output->node_free = NULL;
    output->priv = priv;
    output->pos = 0;
    output->penetrate_multiplexer = 0;
    output->encode_policy = SIXEL_ENCODEPOLICY_AUTO;

    return output;
}

void sixel_dither_free(sixel_dither_t *ppdither)
{
    if (ppdither == NULL)
        return;

    free(ppdither);
}

sixel_dither_t *sixel_dither_new(void)
{
    int ncolors = SIXEL_PALETTE_MAX;

    /* zeroed: the definitions of all the palette entries are written, also the unused ones */
    sixel_dither_t *ppdither = calloc(1, sizeof(sixel_dither_t) + (ncolors * 3));
    if (ppdither == NULL) {
        printf("sixel_dither_new: sixel_allocator_malloc() failed.");
        return NULL;
    }

    ppdither->ncolors = SIXEL_PALETTE_MAX;
    ppdither->bodyonly = 0;
    ppdither->method_for_diffuse = SIXEL_DIFFUSE_FS;
    ppdither->palette = (unsigned char*)(ppdither + 1);

    return ppdither;
}
