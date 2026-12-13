/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include "libxson/common.h"
#include "libxson/bson.h"
#include <stddef.h>

/* Event driven parser for the binary representation defined in libxson/bson.h.
 *
 * It has the same interface as the JSON parser (libxson/json_parse.h):
 * the same callbacks (xson_callbacks_t) and the same status codes
 * (json_status_t), with the functions prefixed with bson_ instead of json_.
 *
 * Every element starts with a type byte: the high nibble is the type
 * (bson_type_t) and the low nibble is the number of bytes of the big endian
 * number that follows:
 *   - null, false, true, array end and map end have no data.
 *   - int and uint are followed by an integer of 1, 2, 4 or 8 bytes.
 *   - float is followed by an IEEE 754 number of 4 or 8 bytes.
 *   - string and key are followed by its length in 0 (it is empty), 1, 2, 4
 *     or 8 bytes and the string, that is not null terminated.
 *   - array and map are optionally followed by the number of elements
 *     in 1, 2, 4 or 8 bytes: the number of values of an array or the number
 *     of key value pairs of a map.  The parser ignores it, they always
 *     finish with an array end or a map end.  A map is a list of keys
 *     each one followed by its value.
 *
 * As in the JSON parser, if the xson_number callback is not NULL it is used
 * for all the numbers, that are converted to its string representation,
 * otherwise xson_integer and xson_double are used.
 */

typedef enum {
    /**
     * By default the parser will verify that all strings and keys are
     * valid UTF8 and will emit a parse error if this is not so.
     */
    BSON_DONT_VALIDATE_STRINGS = 0x01,
    /**
     * By default the parser will ensure the entire input was consumed and
     * will raise an error otherwise.  Enabling this flag will cause the
     * parser to stop after the first value, bson_parser_get_bytes_consumed()
     * returns where it finish.
     */
    BSON_ALLOW_TRAILING_GARBAGE = 0x02,
    /**
     * Allow multiple values to be parsed by a single handle.
     */
    BSON_ALLOW_MULTIPLE_VALUES = 0x04,
    /**
     * By default bson_parser_complete() will raise an error if the top
     * level value was not completely consumed.  Setting this flag
     * suppresses that check.
     */
    BSON_ALLOW_PARTIAL_VALUES = 0x08
} bson_option_t;

typedef enum {
    BSON_PARSER_STATE_START = 0,
    BSON_PARSER_STATE_PARSE_COMPLETE,
    BSON_PARSER_STATE_PARSE_ERROR,
    BSON_PARSER_STATE_MAP_NEED_KEY,
    BSON_PARSER_STATE_MAP_NEED_VAL,
    BSON_PARSER_STATE_ARRAY_NEED_VAL,
    BSON_PARSER_STATE_GOT_VALUE
} bson_parser_state_t;

typedef enum {
    /* waiting for the type byte of the next element */
    BSON_PARSER_READ_TYPE,
    /* reading the number that follows the type */
    BSON_PARSER_READ_NUMBER,
    /* reading the bytes of a string or a key */
    BSON_PARSER_READ_STRING
} bson_parser_read_t;

typedef struct {
    const xson_callbacks_t *callbacks;
    void *ctx;
    const char *parse_error;
    /* the number of bytes consumed from the last client buffer,
     * in the case of an error this will be an error offset */
    size_t bytes_consumed;
    /* the number of bytes consumed from the previous client buffers */
    uint64_t total_consumed;
    /* the element that is being read, it can be split between chunks */
    bson_parser_read_t read;
    uint8_t type;
    uint8_t number[8];
    uint8_t number_len;
    uint8_t number_size;
    uint64_t string_len;
    /* temporary storage for strings split between chunks */
    json_buf_t buf;
    /* a stack of states */
    json_bytestack_t state_stack;
    /* bitfield */
    unsigned int flags;
} bson_parser_t;

/** initialize a parser handle
 *  \param flags      a bitfield of bson_option_t
 *  \param callbacks  a callbacks structure specifying the functions to call
 *                    when different entities are encountered in the input.
 *                    May be NULL, which is only useful for validation.
 *  \param ctx        a context pointer that will be passed to callbacks.
 */
void bson_parser_init(bson_parser_t *hand, unsigned int flags,
                      const xson_callbacks_t *callbacks, void *ctx);

/** free a parser handle */
void bson_parser_free(bson_parser_t *handle);

/** Parse some bson!
 *  \param hand - a handle to the bson parser
 *  \param bson_data - a pointer to the data to be parsed
 *  \param bson_data_length - the length, in bytes, of input data
 */
json_status_t bson_parser_parse(bson_parser_t *hand, const unsigned char *bson_data,
                                size_t bson_data_length);

/** Tell the parser that there is no more input.
 *  It is an error if the top level value is not complete.
 *
 *  \param hand - a handle to the bson parser
 */
json_status_t bson_parser_complete(bson_parser_t *hand);

/** get an error string describing the state of the parse.
 *
 *  If verbose is non-zero, the message will include the bytes, in
 *  hexadecimal, of the last chunk where the error occurred, with the byte
 *  of the error between brackets.
 *
 *  \returns A dynamically allocated string will be returned which should
 *  be freed with bson_parser_free_error
 */
unsigned char *bson_parser_get_error(bson_parser_t *hand, int verbose,
                                     const unsigned char *bson_data, size_t bson_data_length);

/** get the amount of data consumed from the last chunk passed to the parser.
 *  In the event an error is encountered during parsing, this is the offset
 *  into the most recent chunk where the error occurred. */
size_t bson_parser_get_bytes_consumed(bson_parser_t *hand);

/** free an error returned from bson_parser_get_error */
void bson_parser_free_error(unsigned char *str);
