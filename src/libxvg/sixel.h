
#pragma once

typedef int (*sixel_write_function)(char *data, int size, void *priv);

typedef struct sixel_dither sixel_dither_t;

typedef struct sixel_output sixel_output_t;

sixel_dither_t *sixel_dither_new(void);
void sixel_dither_free(sixel_dither_t *ppdither);

sixel_output_t *sixel_output_new(sixel_write_function fn_write, void *priv);
void sixel_output_free(sixel_output_t *output);

/*
 * Encodes an image of 32-bit premultiplied ARGB pixels (0xAARRGGBB) without
 * padding between the rows. The pixels are modified by the dithering.
 * Returns 0 on success.
 */
int sixel_encode(void *data, int width, int height, sixel_dither_t *dither, sixel_output_t *output);
