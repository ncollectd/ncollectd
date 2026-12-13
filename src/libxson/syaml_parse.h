/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include "libxson/common.h"
#include "libxson/syaml_scan.h"
#include <stddef.h>

/* StrictYAML (https://github.com/crdoconnor/strictyaml) event driven parser.
 *
 * It has the same interface as the JSON parser (libxson/json_parse.h):
 * the same callbacks (xson_callbacks_t) and the same status codes
 * (json_status_t), with the functions prefixed with syaml_ instead of json_.
 *
 * In StrictYAML all the scalars are strings, they are passed to the
 * xson_string callback unless SYAML_TYPED_PLAIN_SCALARS is set.
 * An empty value is an empty string.
 *
 * Flow style is not allowed, with the exception of the empty mapping '{}'
 * and the empty sequence '[]' as a whole value, because an empty collection
 * can't be written in block style.
 *
 * A line break is LF, CR LF or CR.  Tab characters are only allowed inside
 * quoted and block scalars, and control characters must be escaped in a
 * double quoted scalar.  Mappings and sequences can be nested up to
 * JSON_MAX_DEPTH levels.
 */

typedef enum {
    /**
     * By default the parser will verify that the input is valid UTF8
     * and will emit a parse error if this is not so.
     */
    SYAML_DONT_VALIDATE_STRINGS = 0x01,
    /**
     * Allow multiple documents, separated by '---', to be parsed by
     * a single handle.  By default a second document is a parse error.
     */
    SYAML_ALLOW_MULTIPLE_VALUES = 0x04,
    /**
     * By default syaml_parser_complete() will raise an error if the input
     * has no document.  Setting this flag suppresses that check.
     */
    SYAML_ALLOW_PARTIAL_VALUES = 0x08,
    /**
     * This is not StrictYAML: plain (unquoted) scalars that are a JSON
     * literal (null, true, false or a number) are passed to the xson_null,
     * xson_boolean and xson_number (or xson_integer and xson_double) callbacks,
     * and an empty value to xson_null.  This allows to use callbacks written
     * for JSON that expect typed values.
     */
    SYAML_TYPED_PLAIN_SCALARS = 0x10
} syaml_option_t;

typedef enum {
    /* no document found yet */
    SYAML_PARSER_STATE_START = 0,
    /* inside a document */
    SYAML_PARSER_STATE_DOCUMENT,
    /* after a document end marker */
    SYAML_PARSER_STATE_DOCUMENT_END,
    SYAML_PARSER_STATE_PARSE_COMPLETE,
    SYAML_PARSER_STATE_PARSE_ERROR,
    SYAML_PARSER_STATE_LEXICAL_ERROR
} syaml_parser_state_t;

/* an open block mapping or block sequence */
typedef struct {
    unsigned char type;
    unsigned char state;
    /* column of the keys or of the sequence entries */
    int indent;
    /* column of the mappings that are values of this mapping */
    int child_indent;
} syaml_block_t;

typedef struct {
    const xson_callbacks_t *callbacks;
    void *ctx;
    syaml_scanner_t scanner;
    syaml_parser_state_t state;
    const char *parse_error;
    /* line (starting at 1) and column (starting at 0) of the error */
    size_t error_line;
    size_t error_column;
    /* is bytes_consumed the offset of the error? */
    bool error_offset;
    /* the number of bytes consumed from the last client buffer,
     * in the case of an error this will be an error offset */
    size_t bytes_consumed;
    /* a stack of open blocks */
    syaml_block_t *blocks;
    size_t blocks_size;
    size_t blocks_used;
    /* the current document started with '---' */
    bool explicit_start;
    /* number of documents found */
    size_t documents;
    /* bitfield */
    unsigned int flags;
} syaml_parser_t;

/** initialize a parser handle
 *  \param flags      a bitfield of syaml_option_t
 *  \param callbacks  a callbacks structure specifying the functions to call
 *                    when different entities are encountered in the input
 *                    text.  May be NULL, which is only useful for validation.
 *  \param ctx        a context pointer that will be passed to callbacks.
 */
void syaml_parser_init(syaml_parser_t *hand, unsigned int flags,
                       const xson_callbacks_t *callbacks, void *ctx);

/** free a parser handle */
void syaml_parser_free(syaml_parser_t *handle);

/** Parse some yaml!
 *  \param hand - a handle to the yaml parser
 *  \param syaml_txt - a pointer to the UTF8 yaml text to be parsed
 *  \param syaml_txt_length - the length, in bytes, of input text
 */
json_status_t syaml_parser_parse(syaml_parser_t *hand, const unsigned char *syaml_txt,
                                 size_t syaml_txt_length);

/** Parse any remaining buffered yaml.
 *  Since this is a stream-based parser, without an explicit end of input,
 *  it can't know if the last line or the last scalar are complete,
 *  and the open mappings and sequences are not closed.
 *
 *  \param hand - a handle to the yaml parser
 */
json_status_t syaml_parser_complete(syaml_parser_t *hand);

/** get an error string describing the state of the parse.
 *
 *  If verbose is non-zero, the message will include the text where
 *  the error occurred (if it is in the last chunk), along with an arrow
 *  pointing to the specific char.
 *
 *  \returns A dynamically allocated string will be returned which should
 *  be freed with syaml_parser_free_error
 */
unsigned char *syaml_parser_get_error(syaml_parser_t *hand, int verbose,
                                      const unsigned char *syaml_txt, size_t syaml_txt_length);

/** get the amount of data consumed from the last chunk passed to the parser.
 *  In the event an error is encountered during parsing, this is the offset
 *  into the most recent chunk where the error occurred or, if the error is
 *  not located in that chunk, where the scan stopped. */
size_t syaml_parser_get_bytes_consumed(syaml_parser_t *hand);

/** free an error returned from syaml_parser_get_error */
void syaml_parser_free_error(unsigned char *str);
