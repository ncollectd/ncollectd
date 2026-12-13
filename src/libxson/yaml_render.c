// SPDX-License-Identifier: GPL-2.0-only

#include "ncollectd.h"
#include "libxson/yaml_render.h"

/* Decode across iovec boundaries and escape Unicode line breaks as well as
 * ASCII controls: literal line breaks in YAML quotes would be folded. */
static int render_syaml_quote(strbuf_t *buf, const char *string,
                              const struct iovec *iov, int iovcnt)
{
    if (string != NULL)
        iovcnt = 1;
    else if ((iovcnt < 0) || ((iovcnt > 0) && (iov == NULL)))
        return -1;

    int status = strbuf_putchar(buf, '"');
    uint32_t code = 0;
    uint32_t minimum = 0;
    unsigned int remaining = 0;
    for (int i = 0; i < iovcnt; i++) {
        const char *str = string != NULL ? string : iov[i].iov_base;
        size_t len = string != NULL ? strlen(string) : iov[i].iov_len;
        if ((str == NULL) && (len != 0))
            return -1;
        for (size_t j = 0; j < len; j++) {
            unsigned char c = (unsigned char)str[j];
            if (remaining != 0) {
                if ((c & 0xc0) != 0x80)
                    return -1;
                code = (code << 6) | (c & 0x3f);
                if (--remaining != 0)
                    continue;
                if ((code < minimum) || (code > 0x10ffff) ||
                    ((code >= 0xd800) && (code <= 0xdfff)))
                    return -1;
            } else if (c >= 0x80) {
                if ((c >= 0xc2) && (c <= 0xdf)) {
                    code = c & 0x1f;
                    minimum = 0x80;
                    remaining = 1;
                } else if ((c >= 0xe0) && (c <= 0xef)) {
                    code = c & 0x0f;
                    minimum = 0x800;
                    remaining = 2;
                } else if ((c >= 0xf0) && (c <= 0xf4)) {
                    code = c & 0x07;
                    minimum = 0x10000;
                    remaining = 3;
                } else {
                    return -1;
                }
                continue;
            } else {
                code = c;
            }

            switch (code) {
            case '"': status |= strbuf_putstr(buf, "\\\""); break;
            case '\\': status |= strbuf_putstr(buf, "\\\\"); break;
            case '\n': status |= strbuf_putstr(buf, "\\n"); break;
            case '\r': status |= strbuf_putstr(buf, "\\r"); break;
            case '\t': status |= strbuf_putstr(buf, "\\t"); break;
            default:
                if ((code >= 0x20) && (code < 0x7f)) {
                    status |= strbuf_putchar(buf, (char)code);
                } else {
                    const char *hex = "0123456789abcdef";
                    unsigned int digits = code <= 0xffff ? 4 : 8;
                    status |= strbuf_putstr(buf, digits == 4 ? "\\u" : "\\U");
                    for (unsigned int n = digits; n > 0; n--)
                        status |= strbuf_putchar(buf, hex[(code >> (4 * (n - 1))) & 0xf]);
                }
                break;
            }
            if (status != 0)
                return status;
        }
    }
    if (remaining != 0)
        return -1;
    return status | strbuf_putchar(buf, '"');
}

int render_syaml_open(xson_render_t *r, xson_render_block_t type)
{
    if ((type != XSON_RENDER_BLOCK_MAP) && (type != XSON_RENDER_BLOCK_ARRAY))
        return -1;

    /* The shared API increments depth before opening a collection. */
    switch (r->state[r->depth - 1]) {
    case XSON_RENDER_STATE_START:
        return r->depth == 1 ? 0 : -1;
    case XSON_RENDER_STATE_MAP_VAL:
        return strbuf_putchar(r->buf, '\n');
    case XSON_RENDER_STATE_ARRAY_START:
    case XSON_RENDER_STATE_IN_ARRAY: {
        int status = r->depth > 2 ? strbuf_putxchar(r->buf, ' ', 2 * (r->depth - 2)) : 0;
        return status | strbuf_putstr(r->buf, "-\n");
    }
    default:
        return -1;
    }
}

int render_syaml_close(xson_render_t *r, xson_render_block_t type)
{
    /* Close is dispatched after decrementing depth. Reject missing values
     * and mismatched closing calls rather than emitting a different tree. */
    xson_render_state_t state = r->state[r->depth + 1];
    const char *empty = NULL;
    switch (type) {
    case XSON_RENDER_BLOCK_MAP:
        if (state == XSON_RENDER_STATE_MAP_KEY)
            return 0;
        if (state != XSON_RENDER_STATE_MAP_START)
            return -1;
        empty = "{}\n";
        break;
    case XSON_RENDER_BLOCK_ARRAY:
        if (state == XSON_RENDER_STATE_IN_ARRAY)
            return 0;
        if (state != XSON_RENDER_STATE_ARRAY_START)
            return -1;
        empty = "[]\n";
        break;
    default:
        return -1;
    }

    /* An empty collection has no block style, it is rendered as '{}' or '[]'
     * in the line of its key or of its sequence entry, replacing the line
     * break written when it was opened. */
    if (r->depth == 0)
        return strbuf_putstr(r->buf, empty);
    if ((r->buf->pos == 0) || (r->buf->ptr[r->buf->pos - 1] != '\n'))
        return -1;
    r->buf->ptr[r->buf->pos - 1] = ' ';
    return strbuf_putstr(r->buf, empty);
}

int render_syaml_key(xson_render_t *r, xson_render_key_type_t type, xson_render_key_t k)
{
    if ((r->depth == 0) ||
        ((r->state[r->depth] != XSON_RENDER_STATE_MAP_START) &&
         (r->state[r->depth] != XSON_RENDER_STATE_MAP_KEY)))
        return -1;

    int status = r->depth > 1 ? strbuf_putxchar(r->buf, ' ', 2 * (r->depth - 1)) : 0;
    size_t start = r->buf->pos;
    switch (type) {
    case XSON_RENDER_KEY_TYPE_STRING:
        if (k.string == NULL)
            return -1;
        status |= render_syaml_quote(r->buf, k.string, NULL, 0);
        break;
    case XSON_RENDER_KEY_TYPE_IOV:
        status |= render_syaml_quote(r->buf, NULL, k.iov, k.iovcnt);
        break;
    default:
        return -1;
    }

    if (status != 0)
        return status;
    /* All emitted characters are ASCII. The parser does not support explicit
     * keys, so reject quoted keys exceeding YAML's 1024-character limit. */
    if (r->buf->pos - start > 1024)
        return -1;
    return status | strbuf_putchar(r->buf, ':');
}

int render_syaml_value(xson_render_t *r, xson_render_value_type_t type, xson_render_value_t v)
{
    int status = 0;
    switch (r->state[r->depth]) {
    case XSON_RENDER_STATE_START:
        if (r->depth != 0)
            return -1;
        break;
    case XSON_RENDER_STATE_MAP_VAL:
        status |= strbuf_putchar(r->buf, ' ');
        break;
    case XSON_RENDER_STATE_ARRAY_START:
    case XSON_RENDER_STATE_IN_ARRAY:
        if (r->depth > 1)
            status |= strbuf_putxchar(r->buf, ' ', 2 * (r->depth - 1));
        status |= strbuf_putstr(r->buf, "- ");
        break;
    default:
        return -1;
    }

    switch (type) {
    case XSON_RENDER_VALUE_TYPE_NULL:
        status |= strbuf_putstr(r->buf, "null");
        break;
    case XSON_RENDER_VALUE_TYPE_STRING:
        if (v.string == NULL)
            return -1;
        status |= render_syaml_quote(r->buf, v.string, NULL, 0);
        break;
    case XSON_RENDER_VALUE_TYPE_IOV:
        status |= render_syaml_quote(r->buf, NULL, v.iov, v.iovcnt);
        break;
    case XSON_RENDER_VALUE_TYPE_FLOAT:
        status |= strbuf_putdouble(r->buf, v.fnumber);
        break;
    case XSON_RENDER_VALUE_TYPE_DOUBLE:
        status |= strbuf_putdouble(r->buf, v.dnumber);
        break;
    case XSON_RENDER_VALUE_TYPE_INTEGER:
        status |= strbuf_putint(r->buf, v.inumber);
        break;
    case XSON_RENDER_VALUE_TYPE_UINTEGER:
        status |= strbuf_putuint(r->buf, v.unumber);
        break;
    case XSON_RENDER_VALUE_TYPE_TRUE:
        status |= strbuf_putstr(r->buf, "true");
        break;
    case XSON_RENDER_VALUE_TYPE_FALSE:
        status |= strbuf_putstr(r->buf, "false");
        break;
    default:
        return -1;
    }
    return status | strbuf_putchar(r->buf, '\n');
}
