// SPDX-License-Identifier: GPL-2.0-only

#include "libxson/common.h"
#include "libxson/syaml_scan.h"
#include "libxson/syaml_parse.h"
#include "libxson/parser.h"
#include "libxson/buf.h"

#include <stdlib.h>
#include <stdio.h>
#include <limits.h>
#include <errno.h>
#include <string.h>
#include <math.h>

/* StrictYAML parser.
 *
 * The scanner returns the tokens with the column where they start.
 * The parser keeps a stack of the open block mappings and block sequences
 * with the column of their keys or entries, a token closes the blocks
 * that are more indented.
 */

#define SYAML_BLOCKS_INC 32

enum {
    SYAML_BLOCK_MAP,
    SYAML_BLOCK_SEQ
};

enum {
    /* a key or a sequence entry was found, waiting for its value */
    SYAML_BLOCK_NEED_VAL,
    /* waiting for the next key or the next sequence entry */
    SYAML_BLOCK_GOT_VAL
};

static json_status_t parse_error(syaml_parser_t *hand, const char *error)
{
    hand->state = SYAML_PARSER_STATE_PARSE_ERROR;
    hand->parse_error = error;
    hand->error_line = hand->scanner.tok_line;
    hand->error_column = hand->scanner.tok_col;
    hand->error_offset = syaml_scan_token_offset(&hand->scanner, &hand->bytes_consumed);
    return JSON_STATUS_ERROR;
}

/* check for client cancellation */
#define _CC_CHK(x)                                                              \
    if (!(x)) {                                                                 \
        hand->state = SYAML_PARSER_STATE_PARSE_ERROR;                           \
        hand->parse_error = "client cancelled parse via callback return value"; \
        hand->error_line = hand->scanner.tok_line;                              \
        hand->error_column = hand->scanner.tok_col;                             \
        return JSON_STATUS_CLIENT_CANCELED;                                     \
    }

static inline syaml_block_t *block_top(syaml_parser_t *hand)
{
    return hand->blocks_used > 0 ? &hand->blocks[hand->blocks_used - 1] : NULL;
}

/* the root node of a document was found */
static json_status_t document_start(syaml_parser_t *hand)
{
    if ((hand->documents > 0) && !(hand->flags & SYAML_ALLOW_MULTIPLE_VALUES))
        return parse_error(hand, "multiple documents are not allowed");

    hand->documents++;
    hand->state = SYAML_PARSER_STATE_DOCUMENT;
    return JSON_STATUS_OK;
}

static bool is_json_number(const unsigned char *str, size_t len, bool *is_double)
{
    size_t i = 0;

    *is_double = false;

    if ((i < len) && (str[i] == '-'))
        i++;

    if (i == len)
        return false;
    if (str[i] == '0') {
        i++;
    } else if ((str[i] >= '1') && (str[i] <= '9')) {
        while ((i < len) && (str[i] >= '0') && (str[i] <= '9'))
            i++;
    } else {
        return false;
    }

    if ((i < len) && (str[i] == '.')) {
        size_t start = ++i;
        while ((i < len) && (str[i] >= '0') && (str[i] <= '9'))
            i++;
        if (i == start)
            return false;
        *is_double = true;
    }

    if ((i < len) && ((str[i] == 'e') || (str[i] == 'E'))) {
        i++;
        if ((i < len) && ((str[i] == '+') || (str[i] == '-')))
            i++;
        size_t start = i;
        while ((i < len) && (str[i] >= '0') && (str[i] <= '9'))
            i++;
        if (i == start)
            return false;
        *is_double = true;
    }

    return i == len;
}

static json_status_t parse_null(syaml_parser_t *hand)
{
    if (hand->flags & SYAML_TYPED_PLAIN_SCALARS) {
        if (hand->callbacks && hand->callbacks->xson_null) {
            _CC_CHK(hand->callbacks->xson_null(hand->ctx));
        }
    } else if (hand->callbacks && hand->callbacks->xson_string) {
        _CC_CHK(hand->callbacks->xson_string(hand->ctx, "", 0));
    }

    return JSON_STATUS_OK;
}

/* buf is always null terminated */
static json_status_t parse_scalar(syaml_parser_t *hand, const unsigned char *buf, size_t buf_len)
{
    if (!hand->callbacks)
        return JSON_STATUS_OK;

    if ((hand->flags & SYAML_TYPED_PLAIN_SCALARS) &&
        (hand->scanner.tok_style == SYAML_SCALAR_PLAIN)) {
        bool is_double = false;

        if (((buf_len == 4) && (memcmp(buf, "null", 4) == 0)) ||
            ((buf_len == 1) && (buf[0] == '~'))) {
            if (hand->callbacks->xson_null) {
                _CC_CHK(hand->callbacks->xson_null(hand->ctx));
            }
            return JSON_STATUS_OK;
        }

        if (((buf_len == 4) && (memcmp(buf, "true", 4) == 0)) ||
            ((buf_len == 5) && (memcmp(buf, "false", 5) == 0))) {
            if (hand->callbacks->xson_boolean) {
                _CC_CHK(hand->callbacks->xson_boolean(hand->ctx, *buf == 't'));
            }
            return JSON_STATUS_OK;
        }

        if (is_json_number(buf, buf_len, &is_double)) {
            if (hand->callbacks->xson_number) {
                _CC_CHK(hand->callbacks->xson_number(hand->ctx, (const char *)buf, buf_len));
            } else if (!is_double && hand->callbacks->xson_integer) {
                errno = 0;
                long long int i = json_parse_integer(buf, (unsigned int)buf_len);
                if ((i == LLONG_MIN || i == LLONG_MAX) && errno == ERANGE)
                    return parse_error(hand, "integer overflow");
                _CC_CHK(hand->callbacks->xson_integer(hand->ctx, i));
            } else if (is_double && hand->callbacks->xson_double) {
                errno = 0;
                double d = strtod((const char *)buf, NULL);
                if ((d == HUGE_VAL || d == -HUGE_VAL) && errno == ERANGE)
                    return parse_error(hand, "numeric (floating point) overflow");
                _CC_CHK(hand->callbacks->xson_double(hand->ctx, d));
            }
            return JSON_STATUS_OK;
        }
    }

    if (hand->callbacks->xson_string) {
        _CC_CHK(hand->callbacks->xson_string(hand->ctx, (const char *)buf, buf_len));
    }

    return JSON_STATUS_OK;
}

static json_status_t block_push(syaml_parser_t *hand, unsigned char type, int indent)
{
    if (hand->blocks_used >= JSON_MAX_DEPTH)
        return parse_error(hand, "maximum nesting depth exceeded");

    if (hand->blocks_used == 0) {
        json_status_t status = document_start(hand);
        if (status != JSON_STATUS_OK)
            return status;
    } else {
        /* the new block is the value that the parent block was waiting for */
        syaml_block_t *block = block_top(hand);
        if (block == NULL)
            return parse_error(hand, "internal error: block top is NULL");
        block->state = SYAML_BLOCK_GOT_VAL;
    }

    if (type == SYAML_BLOCK_MAP) {
        if (hand->callbacks && hand->callbacks->xson_start_map) {
            _CC_CHK(hand->callbacks->xson_start_map(hand->ctx));
        }
    } else {
        if (hand->callbacks && hand->callbacks->xson_start_array) {
            _CC_CHK(hand->callbacks->xson_start_array(hand->ctx));
        }
    }

    if (hand->blocks_used == hand->blocks_size) {
        size_t size = hand->blocks_size + SYAML_BLOCKS_INC;
        syaml_block_t *tmp = realloc(hand->blocks, sizeof(*hand->blocks) * size);
        if (tmp == NULL)
            return parse_error(hand, "out of memory");
        hand->blocks = tmp;
        hand->blocks_size = size;
    }

    syaml_block_t *block = &hand->blocks[hand->blocks_used++];
    block->type = type;
    block->state = SYAML_BLOCK_GOT_VAL;
    block->indent = indent;
    block->child_indent = -1;

    return JSON_STATUS_OK;
}

static json_status_t block_pop(syaml_parser_t *hand)
{
    syaml_block_t *block = block_top(hand);
    if (block == NULL)
        return parse_error(hand, "internal error: block top is NULL");

    if (block->state == SYAML_BLOCK_NEED_VAL) {
        /* a key or a sequence entry without value */
        json_status_t status = parse_null(hand);
        if (status != JSON_STATUS_OK)
            return status;
        block->state = SYAML_BLOCK_GOT_VAL;
    }

    if (block->type == SYAML_BLOCK_MAP) {
        if (hand->callbacks && hand->callbacks->xson_end_map) {
            _CC_CHK(hand->callbacks->xson_end_map(hand->ctx));
        }
    } else {
        if (hand->callbacks && hand->callbacks->xson_end_array) {
            _CC_CHK(hand->callbacks->xson_end_array(hand->ctx));
        }
    }

    hand->blocks_used--;
    return JSON_STATUS_OK;
}

static json_status_t block_pop_all(syaml_parser_t *hand)
{
    while (hand->blocks_used > 0) {
        json_status_t status = block_pop(hand);
        if (status != JSON_STATUS_OK)
            return status;
    }
    return JSON_STATUS_OK;
}

/* a document without content, only possible after '---' */
static json_status_t document_empty(syaml_parser_t *hand)
{
    json_status_t status = document_start(hand);
    if (status != JSON_STATUS_OK)
        return status;
    return parse_null(hand);
}

static json_status_t parse_key(syaml_parser_t *hand, const unsigned char *buf, size_t buf_len)
{
    int col = (int)hand->scanner.tok_col;
    json_status_t status = JSON_STATUS_OK;
    syaml_block_t *block = NULL;

    if (hand->state == SYAML_PARSER_STATE_DOCUMENT_END)
        return parse_error(hand, "expected '---' after the document end marker");

    /* close the blocks that are more indented, a sequence can be
     * in the same column as the key of the mapping that contains it */
    while ((block = block_top(hand)) != NULL) {
        if ((block->indent < col) || ((block->indent == col) && (block->type == SYAML_BLOCK_MAP)))
            break;
        status = block_pop(hand);
        if (status != JSON_STATUS_OK)
            return status;
    }

    if (block == NULL) {
        if (hand->state != SYAML_PARSER_STATE_START)
            return parse_error(hand, "bad indentation of a mapping entry");
        status = block_push(hand, SYAML_BLOCK_MAP, col);
    } else if (block->indent == col) {
        /* next key of the mapping, the previous key can have no value */
        if (block->state == SYAML_BLOCK_NEED_VAL)
            status = parse_null(hand);
    } else if (block->state != SYAML_BLOCK_NEED_VAL) {
        return parse_error(hand, "bad indentation of a mapping entry");
    } else {
        /* a mapping is the value of a key or of a sequence entry */
        if (block->type == SYAML_BLOCK_MAP) {
            if ((block->child_indent >= 0) && (block->child_indent != col))
                return parse_error(hand, "found mapping with indentation "
                                         "inconsistent with previous mapping");
            block->child_indent = col;
        }
        status = block_push(hand, SYAML_BLOCK_MAP, col);
    }

    if (status != JSON_STATUS_OK)
        return status;

    block = block_top(hand);
    if (block == NULL)
        return parse_error(hand, "internal error: block top is NULL");

    if (hand->callbacks && hand->callbacks->xson_map_key) {
        _CC_CHK(hand->callbacks->xson_map_key(hand->ctx, (const char *)buf, buf_len));
    }

    block->state = SYAML_BLOCK_NEED_VAL;
    return JSON_STATUS_OK;
}

static json_status_t parse_seq_entry(syaml_parser_t *hand)
{
    int col = (int)hand->scanner.tok_col;
    json_status_t status = JSON_STATUS_OK;
    syaml_block_t *block = NULL;

    if (hand->state == SYAML_PARSER_STATE_DOCUMENT_END)
        return parse_error(hand, "expected '---' after the document end marker");

    /* close the blocks that are more indented */
    while (((block = block_top(hand)) != NULL) && (block->indent > col)) {
        status = block_pop(hand);
        if (status != JSON_STATUS_OK)
            return status;
    }

    if (block == NULL) {
        if (hand->state != SYAML_PARSER_STATE_START)
            return parse_error(hand, "bad indentation of a sequence entry");
        status = block_push(hand, SYAML_BLOCK_SEQ, col);
    } else if ((block->indent == col) && (block->type == SYAML_BLOCK_SEQ)) {
        /* next entry of the sequence, the previous entry can have no value */
        if (block->state == SYAML_BLOCK_NEED_VAL)
            status = parse_null(hand);
    } else if (block->state != SYAML_BLOCK_NEED_VAL) {
        return parse_error(hand, "bad indentation of a sequence entry");
    } else {
        /* a sequence is the value of a key or of a sequence entry */
        status = block_push(hand, SYAML_BLOCK_SEQ, col);
    }

    if (status != JSON_STATUS_OK)
        return status;

    block = block_top(hand);
    if (block == NULL)
        return parse_error(hand, "internal error: block top is NULL");
    block->state = SYAML_BLOCK_NEED_VAL;

    return JSON_STATUS_OK;
}

/* a scalar or an empty collection is the value of the top block or the document */
static json_status_t value_begin(syaml_parser_t *hand)
{
    int col = (int)hand->scanner.tok_col;
    syaml_block_t *block = block_top(hand);
    if (block == NULL)
        return parse_error(hand, "internal error: block top is NULL");

    if (hand->state == SYAML_PARSER_STATE_DOCUMENT_END)
        return parse_error(hand, "expected '---' after the document end marker");

    if (block == NULL) {
        if (hand->state != SYAML_PARSER_STATE_START)
            return parse_error(hand, "unexpected scalar after the end of the document");
        json_status_t status = document_start(hand);
        if (status != JSON_STATUS_OK)
            return status;
    } else {
        if (block->state != SYAML_BLOCK_NEED_VAL) {
            if (block->type == SYAML_BLOCK_MAP)
                return parse_error(hand, "expected a mapping key, could not find ':'");
            return parse_error(hand, "expected a sequence entry, could not find '-'");
        }
        if (col <= block->indent)
            return parse_error(hand, "bad indentation of a scalar");
        block->state = SYAML_BLOCK_GOT_VAL;
    }

    return JSON_STATUS_OK;
}

static json_status_t parse_value(syaml_parser_t *hand, const unsigned char *buf, size_t buf_len)
{
    json_status_t status = value_begin(hand);
    if (status != JSON_STATUS_OK)
        return status;

    return parse_scalar(hand, buf, buf_len);
}

/* '{}' or '[]' */
static json_status_t parse_empty(syaml_parser_t *hand, unsigned char type)
{
    json_status_t status = value_begin(hand);
    if (status != JSON_STATUS_OK)
        return status;

    if (hand->blocks_used >= JSON_MAX_DEPTH)
        return parse_error(hand, "maximum nesting depth exceeded");

    if (!hand->callbacks)
        return JSON_STATUS_OK;

    if (type == SYAML_BLOCK_MAP) {
        if (hand->callbacks->xson_start_map) {
            _CC_CHK(hand->callbacks->xson_start_map(hand->ctx));
        }
        if (hand->callbacks->xson_end_map) {
            _CC_CHK(hand->callbacks->xson_end_map(hand->ctx));
        }
    } else {
        if (hand->callbacks->xson_start_array) {
            _CC_CHK(hand->callbacks->xson_start_array(hand->ctx));
        }
        if (hand->callbacks->xson_end_array) {
            _CC_CHK(hand->callbacks->xson_end_array(hand->ctx));
        }
    }

    return JSON_STATUS_OK;
}

static json_status_t parse_document_start(syaml_parser_t *hand)
{
    json_status_t status = JSON_STATUS_OK;

    if (hand->state == SYAML_PARSER_STATE_DOCUMENT)
        status = block_pop_all(hand);
    else if ((hand->state == SYAML_PARSER_STATE_START) && hand->explicit_start)
        status = document_empty(hand);

    if (status != JSON_STATUS_OK)
        return status;

    hand->state = SYAML_PARSER_STATE_START;
    hand->explicit_start = true;
    return JSON_STATUS_OK;
}

static json_status_t parse_document_end(syaml_parser_t *hand)
{
    json_status_t status = JSON_STATUS_OK;

    if (hand->state == SYAML_PARSER_STATE_DOCUMENT)
        status = block_pop_all(hand);
    else if ((hand->state == SYAML_PARSER_STATE_START) && hand->explicit_start)
        status = document_empty(hand);

    if (status != JSON_STATUS_OK)
        return status;

    hand->state = SYAML_PARSER_STATE_DOCUMENT_END;
    hand->explicit_start = false;
    return JSON_STATUS_OK;
}

static json_status_t parse_stream_end(syaml_parser_t *hand)
{
    json_status_t status = parse_document_end(hand);
    if (status != JSON_STATUS_OK)
        return status;

    if ((hand->documents == 0) && !(hand->flags & SYAML_ALLOW_PARTIAL_VALUES))
        return parse_error(hand, "premature EOF");

    hand->state = SYAML_PARSER_STATE_PARSE_COMPLETE;
    return JSON_STATUS_OK;
}

static json_status_t syaml_do_parse(syaml_parser_t *hand, const unsigned char *syaml_txt,
                                    size_t syaml_txt_len)
{
    size_t *offset = &(hand->bytes_consumed);
    json_status_t status = JSON_STATUS_OK;

    switch (hand->state) {
    case SYAML_PARSER_STATE_PARSE_COMPLETE:
        return JSON_STATUS_OK;
    case SYAML_PARSER_STATE_LEXICAL_ERROR:
    case SYAML_PARSER_STATE_PARSE_ERROR:
        return JSON_STATUS_ERROR;
    default:
        break;
    }

    *offset = 0;

    while (status == JSON_STATUS_OK) {
        const unsigned char *buf = NULL;
        size_t buf_len = 0;

        if (hand->state == SYAML_PARSER_STATE_PARSE_COMPLETE)
            break;

        syaml_tok_t tok = syaml_scan(&hand->scanner, syaml_txt, syaml_txt_len,
                                     offset, &buf, &buf_len);
        switch (tok) {
        case SYAML_TOK_EOF:
            return JSON_STATUS_OK;
        case SYAML_TOK_ERROR:
            parse_error(hand, NULL);
            hand->state = SYAML_PARSER_STATE_LEXICAL_ERROR;
            return JSON_STATUS_ERROR;
        case SYAML_TOK_STREAM_END:
            status = parse_stream_end(hand);
            break;
        case SYAML_TOK_DOCUMENT_START:
            status = parse_document_start(hand);
            break;
        case SYAML_TOK_DOCUMENT_END:
            status = parse_document_end(hand);
            break;
        case SYAML_TOK_SEQ_ENTRY:
            status = parse_seq_entry(hand);
            break;
        case SYAML_TOK_KEY:
            status = parse_key(hand, buf, buf_len);
            break;
        case SYAML_TOK_SCALAR:
            status = parse_value(hand, buf, buf_len);
            break;
        case SYAML_TOK_EMPTY_MAP:
            status = parse_empty(hand, SYAML_BLOCK_MAP);
            break;
        case SYAML_TOK_EMPTY_SEQ:
            status = parse_empty(hand, SYAML_BLOCK_SEQ);
            break;
        }
    }

    return status;
}

static unsigned char *syaml_render_error_string(syaml_parser_t *hand,
                                                const unsigned char *syaml_txt,
                                                size_t syaml_txt_len, int verbose)
{
    size_t offset = hand->bytes_consumed;
    const char *error_type = "unknown";
    const char *error_text = NULL;
    char text[72];
    const char *arrow = "                     (right here) ------^\n";

    if (hand->state == SYAML_PARSER_STATE_PARSE_ERROR) {
        error_type = "parse";
        error_text = hand->parse_error;
    } else if (hand->state == SYAML_PARSER_STATE_LEXICAL_ERROR) {
        error_type = "lexical";
        error_text = syaml_scan_error_to_string(syaml_scan_get_error(&hand->scanner));
    }

    text[0] = 0;

    /* we append as many spaces as needed to make sure the error
     * falls at char 41, if verbose was specified */
    if (verbose && hand->error_offset && (syaml_txt != NULL) && (offset <= syaml_txt_len)) {
        size_t start, end, i;
        size_t spaces_needed;

        spaces_needed = (offset < 30 ? 40 - offset : 10);
        start = (offset >= 30 ? offset - 30 : 0);
        end = (offset + 30 > syaml_txt_len ? syaml_txt_len : offset + 30);

        for (i = 0; i < spaces_needed; i++)
            text[i] = ' ';

        for (; start < end; start++, i++) {
            if (syaml_txt[start] != '\n' && syaml_txt[start] != '\r')
                text[i] = syaml_txt[start];
            else
                text[i] = ' ';
        }
        text[i++] = '\n';
        text[i] = 0;
    }

    size_t size = strlen(error_type) + (error_text != NULL ? strlen(error_text) : 0) +
                  strlen(text) + strlen(arrow) + 96;
    char *str = malloc(size);
    if (str == NULL)
        return NULL;

    if (hand->error_line > 0)
        snprintf(str, size, "%s error: %s at line %zu, column %zu\n%s%s", error_type,
                 error_text != NULL ? error_text : "unknown error",
                 hand->error_line, hand->error_column + 1, text, text[0] != 0 ? arrow : "");
    else
        snprintf(str, size, "%s error%s%s\n", error_type,
                 error_text != NULL ? ": " : "", error_text != NULL ? error_text : "");

    return (unsigned char *)str;
}

void syaml_parser_init(syaml_parser_t *hand, unsigned int flags,
                       const xson_callbacks_t *callbacks, void *ctx)
{
    memset(hand, 0, sizeof(*hand));
    hand->callbacks = callbacks;
    hand->ctx = ctx;
    hand->flags = flags;
    hand->state = SYAML_PARSER_STATE_START;
    syaml_scan_init(&hand->scanner, !(hand->flags & SYAML_DONT_VALIDATE_STRINGS));
}

void syaml_parser_free(syaml_parser_t *handle)
{
    free(handle->blocks);
    syaml_scan_free(&handle->scanner);
}

json_status_t syaml_parser_parse(syaml_parser_t *hand, const unsigned char *syaml_txt,
                                 size_t syaml_txt_len)
{
    return syaml_do_parse(hand, syaml_txt, syaml_txt_len);
}

json_status_t syaml_parser_complete(syaml_parser_t *hand)
{
    syaml_scan_set_eof(&hand->scanner);
    return syaml_do_parse(hand, (const unsigned char *)"", 0);
}

unsigned char *syaml_parser_get_error(syaml_parser_t *hand, int verbose,
                                      const unsigned char *syaml_txt, size_t syaml_txt_len)
{
    return syaml_render_error_string(hand, syaml_txt, syaml_txt_len, verbose);
}

size_t syaml_parser_get_bytes_consumed(syaml_parser_t *hand)
{
    if (!hand) return 0;
    else return hand->bytes_consumed;
}

void syaml_parser_free_error(unsigned char *str)
{
    free(str);
}
