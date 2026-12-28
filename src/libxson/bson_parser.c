// SPDX-License-Identifier: GPL-2.0-only

#include "libxson/common.h"
#include "libxson/bson.h"
#include "libxson/bson_parse.h"
#include "libxson/encode.h"
#include "libxson/bytestack.h"
#include "libxson/buf.h"

#include <stdlib.h>
#include <stdio.h>
#include <inttypes.h>
#include <limits.h>
#include <string.h>
#include <math.h>

static json_status_t parse_error(bson_parser_t *hand, const char *error)
{
    json_bs_set(hand->state_stack, BSON_PARSER_STATE_PARSE_ERROR);
    hand->parse_error = error;
    return JSON_STATUS_ERROR;
}

/* a parser without a state is also in error: bson_parser_init had no memory for it */
static bool parse_failed(const bson_parser_t *hand)
{
    return json_bs_empty(hand->state_stack) ||
           (json_bs_current(hand->state_stack) == BSON_PARSER_STATE_PARSE_ERROR);
}

/* check for client cancellation */
#define _CC_CHK(x)                                                              \
    if (!(x)) {                                                                 \
        json_bs_set(hand->state_stack, BSON_PARSER_STATE_PARSE_ERROR);          \
        hand->parse_error = "client cancelled parse via callback return value"; \
        return JSON_STATUS_CLIENT_CANCELED;                                     \
    }

/* got a value, the transition depends on the state we're in */
static void parse_got_value(bson_parser_t *hand)
{
    switch (json_bs_current(hand->state_stack)) {
    case BSON_PARSER_STATE_START:
    case BSON_PARSER_STATE_GOT_VALUE:
        json_bs_set(hand->state_stack, BSON_PARSER_STATE_PARSE_COMPLETE);
        break;
    case BSON_PARSER_STATE_MAP_NEED_VAL:
        json_bs_set(hand->state_stack, BSON_PARSER_STATE_MAP_NEED_KEY);
        break;
    default:
        break;
    }
}

/* is the type byte valid?, and is the element allowed in the current state? */
static json_status_t parse_check_type(bson_parser_t *hand)
{
    uint8_t size = hand->type & 0x0F;
    bool valid = false;

    switch (hand->type & 0xF0) {
    case BSON_TYPE_NULL:
    case BSON_TYPE_FALSE:
    case BSON_TYPE_TRUE:
    case BSON_TYPE_ARRAY_END:
    case BSON_TYPE_MAP_END:
        valid = size == 0;
        break;
    case BSON_TYPE_INT:
    case BSON_TYPE_UINT:
        valid = (size == 1) || (size == 2) || (size == 4) || (size == 8);
        break;
    case BSON_TYPE_FLOAT:
        valid = (size == 4) || (size == 8);
        break;
    case BSON_TYPE_STRING:
    case BSON_TYPE_KEY:
    case BSON_TYPE_ARRAY:
    case BSON_TYPE_MAP:
        valid = (size == 0) || (size == 1) || (size == 2) || (size == 4) || (size == 8);
        break;
    }

    if (!valid)
        return parse_error(hand, "invalid type");

    bson_parser_state_t state = json_bs_current(hand->state_stack);

    switch (hand->type & 0xF0) {
    case BSON_TYPE_KEY:
        if (state != BSON_PARSER_STATE_MAP_NEED_KEY)
            return parse_error(hand, "a key is only allowed inside a map, after a value");
        break;
    case BSON_TYPE_MAP_END:
        if (state == BSON_PARSER_STATE_MAP_NEED_VAL)
            return parse_error(hand, "map end found after a key, a value was expected");
        if (state != BSON_PARSER_STATE_MAP_NEED_KEY)
            return parse_error(hand, "map end found outside of a map");
        break;
    case BSON_TYPE_ARRAY_END:
        if (state != BSON_PARSER_STATE_ARRAY_NEED_VAL)
            return parse_error(hand, "array end found outside of an array");
        break;
    default:
        if (state == BSON_PARSER_STATE_MAP_NEED_KEY)
            return parse_error(hand, "invalid map key (must be a key or the map end)");
        break;
    }

    return JSON_STATUS_OK;
}

static json_status_t parse_integer(bson_parser_t *hand, int64_t value)
{
    if (hand->callbacks) {
        if (hand->callbacks->xson_number) {
            char str[32];
            int len = snprintf(str, sizeof(str), "%" PRId64, value);
            _CC_CHK(hand->callbacks->xson_number(hand->ctx, str, (size_t)len));
        } else if (hand->callbacks->xson_integer) {
            _CC_CHK(hand->callbacks->xson_integer(hand->ctx, (long long)value));
        }
    }

    parse_got_value(hand);
    return JSON_STATUS_OK;
}

static json_status_t parse_uinteger(bson_parser_t *hand, uint64_t value)
{
    if (hand->callbacks) {
        if (hand->callbacks->xson_number) {
            char str[32];
            int len = snprintf(str, sizeof(str), "%" PRIu64, value);
            _CC_CHK(hand->callbacks->xson_number(hand->ctx, str, (size_t)len));
        } else if (hand->callbacks->xson_integer) {
            if (value > (uint64_t)LLONG_MAX)
                return parse_error(hand, "integer overflow");
            _CC_CHK(hand->callbacks->xson_integer(hand->ctx, (long long)value));
        }
    }

    parse_got_value(hand);
    return JSON_STATUS_OK;
}

static json_status_t parse_double(bson_parser_t *hand, double value)
{
    if (hand->callbacks) {
        if (hand->callbacks->xson_number) {
            char str[32];
            int len = 0;
            /* not finite numbers have no JSON representation,
             * this is what strtod understands */
            if (isnan(value))
                len = snprintf(str, sizeof(str), "nan");
            else if (isinf(value))
                len = snprintf(str, sizeof(str), value < 0 ? "-inf" : "inf");
            else
                len = snprintf(str, sizeof(str), "%.17g", value);
            _CC_CHK(hand->callbacks->xson_number(hand->ctx, str, (size_t)len));
        } else if (hand->callbacks->xson_double) {
            _CC_CHK(hand->callbacks->xson_double(hand->ctx, value));
        }
    }

    parse_got_value(hand);
    return JSON_STATUS_OK;
}

static json_status_t parse_string(bson_parser_t *hand, const unsigned char *str, size_t len)
{
    if (len == 0)
        str = (const unsigned char *)"";

    if (!(hand->flags & BSON_DONT_VALIDATE_STRINGS) && !json_string_validate_utf8(str, len))
        return parse_error(hand, "invalid bytes in UTF8 string");

    if ((hand->type & 0xF0) == BSON_TYPE_KEY) {
        if (hand->callbacks && hand->callbacks->xson_map_key) {
            _CC_CHK(hand->callbacks->xson_map_key(hand->ctx, (const char *)str, len));
        }
        json_bs_set(hand->state_stack, BSON_PARSER_STATE_MAP_NEED_VAL);
        return JSON_STATUS_OK;
    }

    if (hand->callbacks && hand->callbacks->xson_string) {
        _CC_CHK(hand->callbacks->xson_string(hand->ctx, (const char *)str, len));
    }

    parse_got_value(hand);
    return JSON_STATUS_OK;
}

/* the type and the number that follows it are complete */
static json_status_t parse_element(bson_parser_t *hand)
{
    uint64_t number = 0;
    for (size_t i = 0; i < hand->number_size; i++)
        number = (number << 8) | hand->number[i];

    hand->read = BSON_PARSER_READ_TYPE;

    switch (hand->type & 0xF0) {
    case BSON_TYPE_NULL:
        if (hand->callbacks && hand->callbacks->xson_null) {
            _CC_CHK(hand->callbacks->xson_null(hand->ctx));
        }
        parse_got_value(hand);
        break;
    case BSON_TYPE_FALSE:
    case BSON_TYPE_TRUE:
        if (hand->callbacks && hand->callbacks->xson_boolean) {
            _CC_CHK(hand->callbacks->xson_boolean(hand->ctx, hand->type == BSON_STYPE_TRUE));
        }
        parse_got_value(hand);
        break;
    case BSON_TYPE_INT:
        switch (hand->number_size) {
        case 1:
            return parse_integer(hand, (int8_t)number);
        case 2:
            return parse_integer(hand, (int16_t)number);
        case 4:
            return parse_integer(hand, (int32_t)number);
        default:
            return parse_integer(hand, (int64_t)number);
        }
    case BSON_TYPE_UINT:
        return parse_uinteger(hand, number);
    case BSON_TYPE_FLOAT:
        if (hand->number_size == 4) {
            uint32_t bits = (uint32_t)number;
            float value = 0;
            memcpy(&value, &bits, sizeof(value));
            return parse_double(hand, value);
        } else {
            double value = 0;
            memcpy(&value, &number, sizeof(value));
            return parse_double(hand, value);
        }
    case BSON_TYPE_STRING:
    case BSON_TYPE_KEY:
        if (number == 0)
            return parse_string(hand, NULL, 0);
#if SIZE_MAX < UINT64_MAX
        if (number > SIZE_MAX)
            return parse_error(hand, "string too long");
#endif
        hand->string_len = number;
        hand->read = BSON_PARSER_READ_STRING;
        json_buf_clear(&hand->buf);
        break;
    case BSON_TYPE_ARRAY:
        /* the number of elements is ignored, the array finish with the array end */
        if (hand->callbacks && hand->callbacks->xson_start_array) {
            _CC_CHK(hand->callbacks->xson_start_array(hand->ctx));
        }
        parse_got_value(hand);
        if (!json_bs_push(&hand->state_stack, BSON_PARSER_STATE_ARRAY_NEED_VAL))
            return parse_error(hand, "out of memory");
        break;
    case BSON_TYPE_MAP:
        /* the number of elements is ignored, the map finish with the map end */
        if (hand->callbacks && hand->callbacks->xson_start_map) {
            _CC_CHK(hand->callbacks->xson_start_map(hand->ctx));
        }
        parse_got_value(hand);
        if (!json_bs_push(&hand->state_stack, BSON_PARSER_STATE_MAP_NEED_KEY))
            return parse_error(hand, "out of memory");
        break;
    case BSON_TYPE_ARRAY_END:
        if (hand->callbacks && hand->callbacks->xson_end_array) {
            _CC_CHK(hand->callbacks->xson_end_array(hand->ctx));
        }
        json_bs_pop(hand->state_stack);
        break;
    case BSON_TYPE_MAP_END:
        if (hand->callbacks && hand->callbacks->xson_end_map) {
            _CC_CHK(hand->callbacks->xson_end_map(hand->ctx));
        }
        json_bs_pop(hand->state_stack);
        break;
    }

    return JSON_STATUS_OK;
}

static json_status_t bson_do_parse(bson_parser_t *hand, const unsigned char *data, size_t data_len)
{
    size_t *offset = &(hand->bytes_consumed);
    json_status_t status = JSON_STATUS_OK;

    if (parse_failed(hand))
        return JSON_STATUS_ERROR;

    hand->total_consumed += *offset;
    *offset = 0;

    while (status == JSON_STATUS_OK) {
        if (hand->read == BSON_PARSER_READ_TYPE) {
            if (json_bs_current(hand->state_stack) == BSON_PARSER_STATE_PARSE_COMPLETE) {
                if (hand->flags & BSON_ALLOW_MULTIPLE_VALUES) {
                    json_bs_set(hand->state_stack, BSON_PARSER_STATE_GOT_VALUE);
                } else {
                    if ((*offset != data_len) && !(hand->flags & BSON_ALLOW_TRAILING_GARBAGE))
                        return parse_error(hand, "trailing garbage");
                    return JSON_STATUS_OK;
                }
            }

            if (*offset == data_len)
                return JSON_STATUS_OK;

            hand->type = data[*offset];
            status = parse_check_type(hand);
            if (status != JSON_STATUS_OK)
                return status;
            (*offset)++;

            hand->number_size = hand->type & 0x0F;
            hand->number_len = 0;
            if (hand->number_size > 0)
                hand->read = BSON_PARSER_READ_NUMBER;
            else
                status = parse_element(hand);
        } else if (*offset == data_len) {
            return JSON_STATUS_OK;
        } else if (hand->read == BSON_PARSER_READ_NUMBER) {
            size_t len = hand->number_size - hand->number_len;
            if (len > (data_len - *offset))
                len = data_len - *offset;
            memcpy(hand->number + hand->number_len, data + *offset, len);
            hand->number_len += (uint8_t)len;
            *offset += len;
            if (hand->number_len == hand->number_size)
                status = parse_element(hand);
        } else {
            size_t avail = data_len - *offset;
            if ((json_buf_len(&hand->buf) == 0) && (avail >= hand->string_len)) {
                /* the whole string is in this chunk */
                size_t len = (size_t)hand->string_len;
                hand->read = BSON_PARSER_READ_TYPE;
                *offset += len;
                status = parse_string(hand, data + *offset - len, len);
            } else {
                size_t len = avail < hand->string_len ? avail : (size_t)hand->string_len;
                json_buf_append(&hand->buf, data + *offset, len);
                if (json_buf_failed(&hand->buf))
                    return parse_error(hand, "out of memory");
                hand->string_len -= len;
                *offset += len;
                if (hand->string_len == 0) {
                    hand->read = BSON_PARSER_READ_TYPE;
                    status = parse_string(hand, json_buf_data(&hand->buf),
                                                json_buf_len(&hand->buf));
                }
            }
        }
    }

    return status;
}

static json_status_t bson_do_finish(bson_parser_t *hand)
{
    if (parse_failed(hand))
        return JSON_STATUS_ERROR;

    hand->total_consumed += hand->bytes_consumed;
    hand->bytes_consumed = 0;

    switch (json_bs_current(hand->state_stack)) {
    case BSON_PARSER_STATE_GOT_VALUE:
    case BSON_PARSER_STATE_PARSE_COMPLETE:
        if (hand->read == BSON_PARSER_READ_TYPE)
            return JSON_STATUS_OK;
        break;
    default:
        break;
    }

    if (!(hand->flags & BSON_ALLOW_PARTIAL_VALUES))
        return parse_error(hand, "premature EOF");

    return JSON_STATUS_OK;
}

static unsigned char *bson_render_error_string(bson_parser_t *hand, const unsigned char *data,
                                               size_t data_len, int verbose)
{
    size_t offset = hand->bytes_consumed;
    const char *error_type = "unknown";
    const char *error_text = NULL;
    char text[128];

    if (parse_failed(hand)) {
        error_type = "parse";
        error_text = hand->parse_error;
    }

    text[0] = 0;

    /* the bytes around the error in hexadecimal */
    if (verbose && (data != NULL) && (offset <= data_len)) {
        size_t start = (offset >= 8 ? offset - 8 : 0);
        size_t end = (offset + 8 > data_len ? data_len : offset + 8);
        size_t n = 0;

        for (size_t i = start; i < end; i++)
            n += (size_t)snprintf(text + n, sizeof(text) - n, i == offset ? "[%02x]" : " %02x ",
                                  (unsigned int)data[i]);
        if (offset == data_len)
            n += (size_t)snprintf(text + n, sizeof(text) - n, "[]");
        snprintf(text + n, sizeof(text) - n, "\n");
    }

    size_t size = strlen(error_type) + (error_text != NULL ? strlen(error_text) : 0) +
                  strlen(text) + 64;
    char *str = malloc(size);
    if (str == NULL)
        return NULL;

    snprintf(str, size, "%s error%s%s at byte %" PRIu64 "\n%s", error_type,
             error_text != NULL ? ": " : "", error_text != NULL ? error_text : "",
             hand->total_consumed + offset, text);

    return (unsigned char *)str;
}

void bson_parser_init(bson_parser_t *hand, unsigned int flags,
                      const xson_callbacks_t *callbacks, void *ctx)
{
    memset(hand, 0, sizeof(*hand));
    hand->callbacks = callbacks;
    hand->ctx = ctx;
    hand->flags = flags;
    hand->read = BSON_PARSER_READ_TYPE;
    JSON_BS_INIT(hand->state_stack);
    if (!json_bs_push(&hand->state_stack, BSON_PARSER_STATE_START))
        hand->parse_error = "out of memory";
}

void bson_parser_free(bson_parser_t *handle)
{
    json_bs_free(handle->state_stack);
    json_buf_free(&handle->buf);
}

json_status_t bson_parser_parse(bson_parser_t *hand, const unsigned char *bson_data,
                                size_t bson_data_len)
{
    return bson_do_parse(hand, bson_data, bson_data_len);
}

json_status_t bson_parser_complete(bson_parser_t *hand)
{
    return bson_do_finish(hand);
}

unsigned char *bson_parser_get_error(bson_parser_t *hand, int verbose,
                                     const unsigned char *bson_data, size_t bson_data_len)
{
    return bson_render_error_string(hand, bson_data, bson_data_len, verbose);
}

size_t bson_parser_get_bytes_consumed(bson_parser_t *hand)
{
    if (!hand) return 0;
    else return hand->bytes_consumed;
}

void bson_parser_free_error(unsigned char *str)
{
    free(str);
}
