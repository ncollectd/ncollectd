/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include "libxson/common.h"

typedef enum {
    /* the input chunk is exhausted, more data is needed */
    SYAML_TOK_EOF,
    SYAML_TOK_ERROR,
    SYAML_TOK_STREAM_END,
    /* '---' */
    SYAML_TOK_DOCUMENT_START,
    /* '...' */
    SYAML_TOK_DOCUMENT_END,
    /* '- ' */
    SYAML_TOK_SEQ_ENTRY,
    /* 'key:', the token text is the decoded key */
    SYAML_TOK_KEY,
    /* the token text is the decoded scalar */
    SYAML_TOK_SCALAR,
    /* '{}', the only flow mapping allowed */
    SYAML_TOK_EMPTY_MAP,
    /* '[]', the only flow sequence allowed */
    SYAML_TOK_EMPTY_SEQ
} syaml_tok_t;

typedef enum {
    SYAML_SCALAR_PLAIN,
    SYAML_SCALAR_SINGLE_QUOTED,
    SYAML_SCALAR_DOUBLE_QUOTED,
    SYAML_SCALAR_LITERAL,
    SYAML_SCALAR_FOLDED
} syaml_scalar_style_t;

typedef enum {
    SYAML_SCAN_E_OK = 0,
    SYAML_SCAN_INVALID_UTF8,
    SYAML_SCAN_CONTROL_CHAR,
    SYAML_SCAN_TAB_INDENTATION,
    SYAML_SCAN_TAB_SEPARATION,
    SYAML_SCAN_TAB_PLAIN_SCALAR,
    SYAML_SCAN_DIRECTIVE,
    SYAML_SCAN_FLOW_STYLE,
    SYAML_SCAN_ANCHOR,
    SYAML_SCAN_ALIAS,
    SYAML_SCAN_TAG,
    SYAML_SCAN_COMPLEX_KEY,
    SYAML_SCAN_RESERVED_INDICATOR,
    SYAML_SCAN_EMPTY_KEY,
    SYAML_SCAN_MULTILINE_KEY,
    SYAML_SCAN_MAPPING_NOT_ALLOWED,
    SYAML_SCAN_SEQUENCE_NOT_ALLOWED,
    SYAML_SCAN_INVALID_BLOCK_SCALAR_HEADER,
    SYAML_SCAN_INVALID_ESCAPED_CHAR,
    SYAML_SCAN_INVALID_HEX_CHAR,
    SYAML_SCAN_INVALID_CODE_POINT,
    SYAML_SCAN_UNTERMINATED_QUOTED_SCALAR,
    SYAML_SCAN_GARBAGE_AFTER_QUOTED_SCALAR,
    SYAML_SCAN_GARBAGE_AFTER_DOCUMENT_END,
    SYAML_SCAN_NO_MEMORY
} syaml_scan_error_t;

typedef enum {
    /* scanning the tokens of a line */
    SYAML_SCAN_MODE_BLOCK,
    /* a plain scalar is pending, the next lines can continue it */
    SYAML_SCAN_MODE_PLAIN,
    /* inside a quoted scalar that spans more than one line */
    SYAML_SCAN_MODE_QUOTED,
    /* inside a literal or folded block scalar */
    SYAML_SCAN_MODE_BLOCK_SCALAR
} syaml_scan_mode_t;

typedef struct {
    syaml_scan_error_t error;
    syaml_scan_mode_t mode;
    /* shall we validate utf8? */
    bool validate_utf8;
    /* no more input will be provided */
    bool eof;
    bool stream_end;

    /* the line being scanned: the scanner works on whole lines (a line
     * break is LF, CR LF or CR), a line
     * that is split between chunks is assembled in line_buf */
    const unsigned char *line_ptr;
    size_t line_len;
    size_t line_pos;
    /* number of the current line, starting at 1 */
    size_t line;
    bool have_line;
    bool line_partial;
    /* the last line ended with a CR at the end of the chunk,
     * if the next chunk starts with a LF it is the same line break */
    bool skip_lf;
    /* offset of the next LF in the chunk (or the length of the chunk),
     * to not search it again for every line that ends with a CR */
    bool lf_valid;
    size_t lf_offset;
    /* is line_ptr a pointer into the last chunk?, and at which offset */
    bool line_in_txt;
    size_t line_txt_offset;
    /* a key was already found in the current line */
    bool line_has_key;
    json_buf_t line_buf;

    /* line (starting at 1) and column (starting at 0) of the last token or error */
    size_t tok_line;
    size_t tok_col;
    syaml_scalar_style_t tok_style;

    /* column of the last key or sequence entry, scalars that span more
     * than one line must be more indented, -1 at the top level */
    int parent_indent;

    /* decoded scalar */
    json_buf_t buf;
    size_t scalar_line;
    size_t scalar_col;
    /* line breaks pending to be folded */
    size_t breaks;
    /* quoted scalars */
    unsigned char quote;
    bool escaped_break;
    /* block scalars */
    int block_indent;
    char block_chomp;
    bool block_folded;
    bool block_has_text;
    bool block_more_indented;
} syaml_scanner_t;

void syaml_scan_init(syaml_scanner_t *scanner, bool validate_utf8);

void syaml_scan_free(syaml_scanner_t *scanner);

/**
 * run/continue a scan. "offset" is an input/output parameter.
 * It should be initialized to zero for a new chunk of target text,
 * and upon subsequent calls with the same target text should passed
 * with the value of the previous invocation.
 *
 * SYAML_TOK_EOF is returned when the chunk is exhausted, the incomplete
 * line or scalar at the end of the chunk is kept inside the scanner.
 *
 * The output buffer of keys and scalars is only valid until the next call.
 */
syaml_tok_t syaml_scan(syaml_scanner_t *scanner, const unsigned char *txt, size_t txt_len,
                       size_t *offset, const unsigned char **out_buf, size_t *out_len);

/** tell the scanner that there is no more input: the next calls to
 *  syaml_scan will flush the pending tokens and return SYAML_TOK_STREAM_END */
void syaml_scan_set_eof(syaml_scanner_t *scanner);

const char *syaml_scan_error_to_string(syaml_scan_error_t error);

/** allows access to more specific information about the lexical
 *  error when syaml_scan returns SYAML_TOK_ERROR. */
syaml_scan_error_t syaml_scan_get_error(syaml_scanner_t *scanner);

/** get the offset in the last chunk of the last token or error,
 *  returns false if it is not inside the last chunk. */
bool syaml_scan_token_offset(syaml_scanner_t *scanner, size_t *offset);
