/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include "libxson/render.h"

/* Block-only StrictYAML. Strings are UTF-8 and quoted; iovecs form one string.
 * Empty collections, malformed strings, quoted keys exceeding 1024 characters
 * (including quotes and escapes), and invalid call sequences fail through
 * XSON_RENDER_STATUS_IN_ERROR_STATE. Explicit keys are not emitted because the
 * parser does not support them. Discard partial output on error and use
 * xson_render_clear/reset before rendering again. */
int render_syaml_open(xson_render_t *r, xson_render_block_t type);

int render_syaml_close(xson_render_t *r, xson_render_block_t type);

int render_syaml_key(xson_render_t *r, xson_render_key_type_t type, xson_render_key_t k);

int render_syaml_value(xson_render_t *r, xson_render_value_type_t type, xson_render_value_t v);
