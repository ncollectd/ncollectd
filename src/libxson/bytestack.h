/* SPDX-License-Identifier: GPL-2.0-only OR ISC                   */
/* SPDX-FileCopyrightText: Copyright (c) 2007-2014, Lloyd Hilaiel */
/* SPDX-FileContributor: Lloyd Hilaiel <me at lloyd.io>           */
#pragma once

/* A header only implementation of a simple stack of bytes, used in YAJL
 * to maintain parse state.  */
#include "libxson/common.h"

#include <stdlib.h>

#define JSON_BS_INC 128

/* initialize a bytestack */
#define JSON_BS_INIT(obs) {    \
        (obs).stack = NULL;    \
        (obs).size = 0;        \
        (obs).used = 0;        \
    }

/* initialize a bytestack */
#define json_bs_free(obs)                 \
    if ((obs).stack) free((obs).stack);

#define json_bs_current(obs)               \
    (assert((obs).used > 0), (obs).stack[(obs).used - 1])

/* a stack without memory for its first item has no top */
#define json_bs_empty(obs) ((obs).used == 0)

/* returns false without memory, and the stack is as it was */
static inline bool json_bs_push(json_bytestack_t *obs, unsigned char byte)
{
    if (obs->used == obs->size) {
        unsigned char *stack = realloc(obs->stack, obs->size + JSON_BS_INC);
        if (stack == NULL)
            return false;
        obs->stack = stack;
        obs->size += JSON_BS_INC;
    }
    obs->stack[obs->used++] = byte;
    return true;
}

/* removes the top item of the stack, returns nothing */
#define json_bs_pop(obs) { ((obs).used)--; }

#define json_bs_set(obs, byte)                          \
    (obs).stack[((obs).used) - 1] = (byte);
