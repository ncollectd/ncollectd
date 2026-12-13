/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include "libxson/render.h"

void render_bson_init(xson_render_t *r);

int render_bson_open(xson_render_t *r, xson_render_block_t type, ssize_t size);

int render_bson_close(xson_render_t *r, xson_render_block_t type);

int render_bson_key(xson_render_t *r, xson_render_key_type_t type, xson_render_key_t k);

int render_bson_value(xson_render_t *r, xson_render_value_type_t type, xson_render_value_t v);
