// SPDX-License-Identifier: GPL-2.0-only

#include "libxson/common.h"
#include "libxson/syaml_scan.h"
#include "libxson/encode.h"
#include "libxson/buf.h"

#include <stdlib.h>
#include <string.h>

/* StrictYAML scanner.
 *
 * StrictYAML (https://github.com/crdoconnor/strictyaml) is a subset of YAML:
 * only block mappings, block sequences and scalars (plain, quoted, literal
 * and folded) are allowed.  Flow style, anchors, aliases, tags, directives
 * and complex keys are rejected.  The exception are the empty mapping '{}'
 * and the empty sequence '[]', that can't be written in block style.
 *
 * Without flow style a YAML document is line oriented, so the scanner works
 * on whole lines.  To support stream parsing the incomplete line at the end
 * of a chunk is saved in line_buf and completed with the next chunk.
 *
 * The tokens carry the column where they start, the parser uses it to build
 * the structure of the document.  Scalars that span more than one line are
 * assembled here, the scanner only needs to know the column of the last key
 * or sequence entry (parent_indent) to find where they end.
 */

/* internal token: the line was consumed, scan the next one */
#define SYAML_TOK_NONE ((syaml_tok_t)-1)

#define CHOMP_CLIP  0
#define CHOMP_STRIP '-'
#define CHOMP_KEEP  '+'

typedef enum {
    LINE_OK,
    LINE_NEED_MORE,
    LINE_END
} line_status_t;

static inline bool is_blank(unsigned char c)
{
    return (c == ' ') || (c == '\t');
}

static inline bool is_blank_at(const unsigned char *p, size_t n, size_t pos)
{
    return (pos >= n) || is_blank(p[pos]);
}

static inline bool is_document_marker(const unsigned char *p, size_t n, unsigned char c)
{
    return (n >= 3) && (p[0] == c) && (p[1] == c) && (p[2] == c) && is_blank_at(p, n, 3);
}

static inline void buf_reset(json_buf_t *buf)
{
    json_buf_clear(buf);
    /* ensure that the buffer has data even if nothing is appended */
    json_buf_ensure_available(buf, 1);
}

static void buf_append_breaks(json_buf_t *buf, size_t n)
{
    for (size_t i = 0; i < n; i++)
        json_buf_append(buf, "\n", 1);
}

static syaml_tok_t scan_error(syaml_scanner_t *s, syaml_scan_error_t error, size_t col)
{
    s->error = error;
    s->tok_line = s->line;
    s->tok_col = col;
    return SYAML_TOK_ERROR;
}

static syaml_tok_t scan_scalar(syaml_scanner_t *s, const unsigned char **out_buf, size_t *out_len)
{
    s->mode = SYAML_SCAN_MODE_BLOCK;
    if (json_buf_failed(&s->buf))
        return scan_error(s, SYAML_SCAN_NO_MEMORY, 0);
    s->tok_line = s->scalar_line;
    s->tok_col = s->scalar_col;
    *out_buf = json_buf_data(&s->buf);
    *out_len = json_buf_len(&s->buf);
    return SYAML_TOK_SCALAR;
}

void syaml_scan_init(syaml_scanner_t *s, bool validate_utf8)
{
    memset(s, 0, sizeof(*s));
    s->validate_utf8 = validate_utf8;
    s->parent_indent = -1;
}

void syaml_scan_free(syaml_scanner_t *s)
{
    json_buf_free(&s->line_buf);
    json_buf_free(&s->buf);
}

void syaml_scan_set_eof(syaml_scanner_t *s)
{
    s->eof = true;
}

syaml_scan_error_t syaml_scan_get_error(syaml_scanner_t *s)
{
    return s->error;
}

bool syaml_scan_token_offset(syaml_scanner_t *s, size_t *offset)
{
    if (!s->have_line || !s->line_in_txt || (s->tok_line != s->line))
        return false;
    *offset = s->line_txt_offset + (s->tok_col < s->line_len ? s->tok_col : s->line_len);
    return true;
}

const char *syaml_scan_error_to_string(syaml_scan_error_t error)
{
    switch (error) {
    case SYAML_SCAN_E_OK:
        return "ok, no error";
    case SYAML_SCAN_INVALID_UTF8:
        return "invalid bytes in UTF8 string";
    case SYAML_SCAN_CONTROL_CHAR:
        return "control characters are not allowed (use an escape sequence "
               "inside a double quoted scalar)";
    case SYAML_SCAN_TAB_INDENTATION:
        return "tab characters are not allowed in indentation";
    case SYAML_SCAN_TAB_SEPARATION:
        return "tab characters are not allowed to separate tokens";
    case SYAML_SCAN_TAB_PLAIN_SCALAR:
        return "tab characters are not allowed in plain scalars or keys "
               "(surround with ' and ' to make text appear literally)";
    case SYAML_SCAN_DIRECTIVE:
        return "directives are not allowed";
    case SYAML_SCAN_FLOW_STYLE:
        return "flow style is not allowed (surround with ' and ' to make text appear literally)";
    case SYAML_SCAN_ANCHOR:
        return "anchors are not allowed (surround with ' and ' to make text appear literally)";
    case SYAML_SCAN_ALIAS:
        return "aliases are not allowed (surround with ' and ' to make text appear literally)";
    case SYAML_SCAN_TAG:
        return "tags are not allowed (do not specify types in markup)";
    case SYAML_SCAN_COMPLEX_KEY:
        return "complex keys are not allowed";
    case SYAML_SCAN_RESERVED_INDICATOR:
        return "a plain scalar cannot start with a reserved indicator";
    case SYAML_SCAN_EMPTY_KEY:
        return "missing mapping key before ':'";
    case SYAML_SCAN_MULTILINE_KEY:
        return "a mapping key must be in a single line";
    case SYAML_SCAN_MAPPING_NOT_ALLOWED:
        return "mapping values are not allowed here";
    case SYAML_SCAN_SEQUENCE_NOT_ALLOWED:
        return "sequence entries are not allowed here";
    case SYAML_SCAN_INVALID_BLOCK_SCALAR_HEADER:
        return "invalid block scalar header";
    case SYAML_SCAN_INVALID_ESCAPED_CHAR:
        return "inside a double quoted scalar, '\\' occurs before a character "
               "which it may not";
    case SYAML_SCAN_INVALID_HEX_CHAR:
        return "invalid (non-hex) character occurs in an escape sequence";
    case SYAML_SCAN_INVALID_CODE_POINT:
        return "invalid unicode code point in an escape sequence";
    case SYAML_SCAN_UNTERMINATED_QUOTED_SCALAR:
        return "unexpected end of stream inside a quoted scalar";
    case SYAML_SCAN_GARBAGE_AFTER_QUOTED_SCALAR:
        return "unexpected characters after a quoted scalar";
    case SYAML_SCAN_GARBAGE_AFTER_DOCUMENT_END:
        return "unexpected characters after the document end marker";
    case SYAML_SCAN_NO_MEMORY:
        return "out of memory";
    }
    return "unknown error code";
}

/* a line break is LF, CR LF or CR */
static const unsigned char *find_line_break(syaml_scanner_t *s, const unsigned char *txt,
                                            size_t txt_len, size_t offset)
{
    /* the cache is reset by fetch_line() when a new chunk starts */
    if (!s->lf_valid || (s->lf_offset < offset) || (s->lf_offset > txt_len)) {
        const unsigned char *lf = memchr(txt + offset, '\n', txt_len - offset);
        s->lf_offset = lf != NULL ? (size_t)(lf - txt) : txt_len;
        s->lf_valid = true;
    }

    const unsigned char *cr = memchr(txt + offset, '\r', s->lf_offset - offset);
    if (cr != NULL)
        return cr;
    return s->lf_offset < txt_len ? txt + s->lf_offset : NULL;
}

/* Only the printable characters are allowed, the C0 control characters
 * (except tab), DEL, the C1 control characters (except NEL) and the
 * noncharacters U+FFFE and U+FFFF must be escaped in a double quoted scalar.
 * Returns the position of the first invalid character or n. */
static size_t find_control_char(const unsigned char *p, size_t n, bool utf8)
{
    for (size_t i = 0; i < n; i++) {
        unsigned char c = p[i];
        if ((c >= 0x20) && (c < 0x7F))
            continue;
        if ((c < 0x20) || (c == 0x7F)) {
            if (c == '\t')
                continue;
            return i;
        }
        if (!utf8)
            continue;
        if ((c == 0xC2) && ((i + 1) < n) && (p[i + 1] <= 0x9F) && (p[i + 1] != 0x85))
            return i;
        if ((c == 0xEF) && ((i + 2) < n) && (p[i + 1] == 0xBF) && (p[i + 2] >= 0xBE))
            return i;
    }
    return n;
}

/* skip the blanks that separate two tokens, sets tab if there is a tab */
static size_t skip_separation(const unsigned char *p, size_t n, size_t pos, bool *tab)
{
    *tab = false;
    while ((pos < n) && is_blank(p[pos])) {
        if (p[pos] == '\t')
            *tab = true;
        pos++;
    }
    return pos;
}

static bool has_tab(const unsigned char *p, size_t start, size_t end)
{
    return (end > start) && (memchr(p + start, '\t', end - start) != NULL);
}

/* get the next whole line, without the line break */
static line_status_t fetch_line(syaml_scanner_t *s, const unsigned char *txt, size_t txt_len,
                                size_t *offset)
{
    if (!s->line_partial)
        buf_reset(&s->line_buf);

    /* the offset is zero only at the start of a chunk */
    if (*offset == 0)
        s->lf_valid = false;

    /* the LF of a CR LF that was split between two chunks */
    if (s->skip_lf && (*offset < txt_len)) {
        if (txt[*offset] == '\n')
            (*offset)++;
        s->skip_lf = false;
    }

    const unsigned char *start = txt + *offset;
    size_t avail = txt_len - *offset;
    const unsigned char *nl = avail > 0 ? find_line_break(s, txt, txt_len, *offset) : NULL;

    if (nl == NULL) {
        if (avail > 0) {
            json_buf_append(&s->line_buf, start, avail);
            s->line_partial = true;
            *offset = txt_len;
        }
        /* the chunk is exhausted */
        s->lf_valid = false;
        if (!s->eof)
            return LINE_NEED_MORE;
        if (!s->line_partial)
            return LINE_END;
        /* the last line has no line break */
        s->line_ptr = json_buf_data(&s->line_buf);
        s->line_len = json_buf_len(&s->line_buf);
        s->line_in_txt = false;
    } else {
        size_t len = nl - start;
        if (s->line_partial) {
            json_buf_append(&s->line_buf, start, len);
            s->line_ptr = json_buf_data(&s->line_buf);
            s->line_len = json_buf_len(&s->line_buf);
            s->line_in_txt = false;
        } else {
            s->line_ptr = start;
            s->line_len = len;
            s->line_in_txt = true;
            s->line_txt_offset = *offset;
        }
        *offset += len + 1;
        if (*nl == '\r') {
            if (*offset == txt_len)
                s->skip_lf = true;
            else if (txt[*offset] == '\n')
                (*offset)++;
        }
    }

    s->line_partial = false;
    s->have_line = true;
    s->line_has_key = false;
    s->line_pos = 0;
    s->line++;

    /* skip the byte order mark */
    if ((s->line == 1) && (s->line_len >= 3) && (memcmp(s->line_ptr, "\xEF\xBB\xBF", 3) == 0)) {
        s->line_ptr += 3;
        s->line_len -= 3;
        if (s->line_in_txt)
            s->line_txt_offset += 3;
    }

    return LINE_OK;
}

static int hex_digit(unsigned char c)
{
    if ((c >= '0') && (c <= '9'))
        return c - '0';
    if ((c >= 'a') && (c <= 'f'))
        return c - 'a' + 10;
    if ((c >= 'A') && (c <= 'F'))
        return c - 'A' + 10;
    return -1;
}

static bool scan_hex(const unsigned char *p, size_t n, size_t pos, size_t digits, uint32_t *cp)
{
    if ((n - pos) < digits)
        return false;

    uint32_t value = 0;
    for (size_t i = 0; i < digits; i++) {
        int d = hex_digit(p[pos + i]);
        if (d < 0)
            return false;
        value = (value << 4) | (uint32_t)d;
    }

    *cp = value;
    return true;
}

static void buf_append_utf8(json_buf_t *buf, uint32_t cp)
{
    unsigned char utf8[4];
    size_t len = 0;

    if (cp < 0x80) {
        utf8[len++] = (unsigned char)cp;
    } else if (cp < 0x800) {
        utf8[len++] = (unsigned char)(0xC0 | (cp >> 6));
        utf8[len++] = (unsigned char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        utf8[len++] = (unsigned char)(0xE0 | (cp >> 12));
        utf8[len++] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        utf8[len++] = (unsigned char)(0x80 | (cp & 0x3F));
    } else {
        utf8[len++] = (unsigned char)(0xF0 | (cp >> 18));
        utf8[len++] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
        utf8[len++] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        utf8[len++] = (unsigned char)(0x80 | (cp & 0x3F));
    }

    json_buf_append(buf, utf8, len);
}

/* decode the escape sequence that starts at p[*pos] (after the backslash) */
static syaml_scan_error_t scan_escape(syaml_scanner_t *s, const unsigned char *p, size_t n,
                                      size_t *pos)
{
    uint32_t cp = 0;
    size_t digits = 0;

    switch (p[*pos]) {
    case '0':  cp = 0x00;   break;
    case 'a':  cp = 0x07;   break;
    case 'b':  cp = 0x08;   break;
    case 't':
    case '\t': cp = 0x09;   break;
    case 'n':  cp = 0x0A;   break;
    case 'v':  cp = 0x0B;   break;
    case 'f':  cp = 0x0C;   break;
    case 'r':  cp = 0x0D;   break;
    case 'e':  cp = 0x1B;   break;
    case ' ':  cp = 0x20;   break;
    case '"':  cp = 0x22;   break;
    case '/':  cp = 0x2F;   break;
    case '\\': cp = 0x5C;   break;
    case 'N':  cp = 0x85;   break;
    case '_':  cp = 0xA0;   break;
    case 'L':  cp = 0x2028; break;
    case 'P':  cp = 0x2029; break;
    case 'x':  digits = 2;  break;
    case 'u':  digits = 4;  break;
    case 'U':  digits = 8;  break;
    default:
        return SYAML_SCAN_INVALID_ESCAPED_CHAR;
    }
    (*pos)++;

    if (digits > 0) {
        if (!scan_hex(p, n, *pos, digits, &cp))
            return SYAML_SCAN_INVALID_HEX_CHAR;
        *pos += digits;

        /* be lenient with JSON style surrogate pairs */
        if ((digits == 4) && (cp >= 0xD800) && (cp <= 0xDBFF)) {
            uint32_t low = 0;
            if (((n - *pos) < 6) || (p[*pos] != '\\') || (p[*pos + 1] != 'u') ||
                !scan_hex(p, n, *pos + 2, 4, &low) || (low < 0xDC00) || (low > 0xDFFF))
                return SYAML_SCAN_INVALID_CODE_POINT;
            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
            *pos += 6;
        }

        if ((cp > 0x10FFFF) || ((cp >= 0xD800) && (cp <= 0xDFFF)))
            return SYAML_SCAN_INVALID_CODE_POINT;
    }

    buf_append_utf8(&s->buf, cp);
    return SYAML_SCAN_E_OK;
}

/* find the end of a plain scalar in a line, starting at pos.
 * It ends before a ':' followed by a blank (it is a key),
 * before a '#' preceded by a blank (a comment), or at the end of the line.
 * Returns the position after the trailing blanks are removed. */
static size_t scan_plain(const unsigned char *p, size_t n, size_t pos, size_t *stop)
{
    size_t i = pos;

    while (i < n) {
        if ((p[i] == ':') && is_blank_at(p, n, i + 1))
            break;
        if ((p[i] == '#') && (i > pos) && is_blank(p[i - 1]))
            break;
        i++;
    }
    *stop = i;

    while ((i > pos) && is_blank(p[i - 1]))
        i--;
    return i;
}

/* scan a line of a quoted scalar, starting at line_pos */
static syaml_tok_t scan_quoted_line(syaml_scanner_t *s, bool first_line,
                                    const unsigned char **out_buf, size_t *out_len)
{
    const unsigned char *p = s->line_ptr;
    size_t n = s->line_len;
    size_t pos = s->line_pos;

    if (!first_line) {
        while ((pos < n) && is_blank(p[pos]))
            pos++;

        if (pos == n) {
            s->breaks++;
            s->have_line = false;
            return SYAML_TOK_NONE;
        }

        /* line folding: a line break is a space, unless it is escaped
         * or is followed by empty lines */
        if (s->breaks > 1)
            buf_append_breaks(&s->buf, s->breaks - 1);
        else if (!s->escaped_break)
            json_buf_append(&s->buf, " ", 1);
        s->breaks = 0;
        s->escaped_break = false;
    }

    /* the length of the scalar without the trailing blanks of the line */
    size_t mark = json_buf_len(&s->buf);

    while (pos < n) {
        unsigned char c = p[pos];

        if (c == s->quote) {
            if ((c == '\'') && ((pos + 1) < n) && (p[pos + 1] == '\'')) {
                json_buf_append(&s->buf, "'", 1);
                mark = json_buf_len(&s->buf);
                pos += 2;
                continue;
            }

            /* end of the scalar, only a ':' or a comment can follow in this line */
            size_t end = ++pos;
            bool tab = false;
            pos = skip_separation(p, n, pos, &tab);
            if (tab)
                return scan_error(s, SYAML_SCAN_TAB_SEPARATION, end);

            if ((pos < n) && (p[pos] == ':') && is_blank_at(p, n, pos + 1)) {
                if (s->mode == SYAML_SCAN_MODE_QUOTED)
                    return scan_error(s, SYAML_SCAN_MULTILINE_KEY, pos);
                if (s->line_has_key)
                    return scan_error(s, SYAML_SCAN_MAPPING_NOT_ALLOWED, pos);
                if (json_buf_failed(&s->buf))
                    return scan_error(s, SYAML_SCAN_NO_MEMORY, pos);
                s->line_has_key = true;
                s->line_pos = pos + 1;
                s->parent_indent = (int)s->scalar_col;
                s->tok_line = s->scalar_line;
                s->tok_col = s->scalar_col;
                *out_buf = json_buf_data(&s->buf);
                *out_len = json_buf_len(&s->buf);
                return SYAML_TOK_KEY;
            }

            if ((pos < n) && ((p[pos] != '#') || (pos == end)))
                return scan_error(s, SYAML_SCAN_GARBAGE_AFTER_QUOTED_SCALAR, pos);

            s->have_line = false;
            return scan_scalar(s, out_buf, out_len);
        }

        if ((c == '\\') && (s->quote == '"')) {
            pos++;
            if (pos == n) {
                /* escaped line break, the blanks before it are preserved */
                s->escaped_break = true;
                mark = json_buf_len(&s->buf);
                break;
            }
            size_t start = pos;
            syaml_scan_error_t error = scan_escape(s, p, n, &pos);
            if (error != SYAML_SCAN_E_OK)
                return scan_error(s, error, start);
            mark = json_buf_len(&s->buf);
            continue;
        }

        /* append everything up to the next special character */
        size_t start = pos;
        size_t last = pos;
        while ((pos < n) && (p[pos] != s->quote) && (p[pos] != '\\' || s->quote != '"')) {
            if (!is_blank(p[pos]))
                last = pos + 1;
            pos++;
        }
        size_t len = json_buf_len(&s->buf);
        json_buf_append(&s->buf, p + start, pos - start);
        if (last > start)
            mark = len + (last - start);
    }

    /* the text up to the mark can be missing */
    if (json_buf_failed(&s->buf))
        return scan_error(s, SYAML_SCAN_NO_MEMORY, pos);

    /* the scalar continues in the next line */
    json_buf_truncate(&s->buf, mark);
    s->breaks = 1;
    s->mode = SYAML_SCAN_MODE_QUOTED;
    s->have_line = false;
    return SYAML_TOK_NONE;
}

/* scan the header of a literal or folded scalar, starting at pos */
static syaml_tok_t scan_block_scalar_header(syaml_scanner_t *s, size_t pos)
{
    const unsigned char *p = s->line_ptr;
    size_t n = s->line_len;
    int increment = 0;

    s->scalar_line = s->line;
    s->scalar_col = pos;
    s->block_folded = p[pos] == '>';
    s->block_chomp = CHOMP_CLIP;
    s->block_has_text = false;
    s->block_more_indented = false;
    s->breaks = 0;
    s->tok_style = s->block_folded ? SYAML_SCALAR_FOLDED : SYAML_SCALAR_LITERAL;

    /* the indentation and chomping indicators can be in any order */
    size_t i = pos + 1;
    for (; i < n; i++) {
        if (((p[i] == '+') || (p[i] == '-')) && (s->block_chomp == CHOMP_CLIP))
            s->block_chomp = (char)p[i];
        else if ((p[i] >= '1') && (p[i] <= '9') && (increment == 0))
            increment = p[i] - '0';
        else
            break;
    }

    size_t end = i;
    bool tab = false;
    i = skip_separation(p, n, i, &tab);
    if (tab)
        return scan_error(s, SYAML_SCAN_TAB_SEPARATION, end);
    if ((i < n) && ((p[i] != '#') || (i == end)))
        return scan_error(s, SYAML_SCAN_INVALID_BLOCK_SCALAR_HEADER, i);

    /* without an indentation indicator the indentation
     * is detected from the first non-empty line */
    s->block_indent = -1;
    if (increment > 0)
        s->block_indent = s->parent_indent >= 0 ? s->parent_indent + increment : increment;

    buf_reset(&s->buf);
    s->mode = SYAML_SCAN_MODE_BLOCK_SCALAR;
    s->have_line = false;
    return SYAML_TOK_NONE;
}

static syaml_tok_t scan_block_scalar_end(syaml_scanner_t *s,
                                         const unsigned char **out_buf, size_t *out_len)
{
    if (s->block_chomp != CHOMP_STRIP) {
        if (s->block_has_text)
            json_buf_append(&s->buf, "\n", 1);
        if (s->block_chomp == CHOMP_KEEP)
            buf_append_breaks(&s->buf, s->breaks);
    }

    return scan_scalar(s, out_buf, out_len);
}

/* scan a line of a literal or folded scalar */
static syaml_tok_t scan_block_scalar_line(syaml_scanner_t *s,
                                          const unsigned char **out_buf, size_t *out_len)
{
    const unsigned char *p = s->line_ptr;
    size_t n = s->line_len;
    size_t indent = 0;

    while ((indent < n) && (p[indent] == ' '))
        indent++;

    if (indent == n) {
        /* an empty line, the spaces after the indentation are text */
        if ((s->block_indent < 0) || (n <= (size_t)s->block_indent)) {
            s->breaks++;
            s->have_line = false;
            return SYAML_TOK_NONE;
        }
    } else {
        bool end = false;
        if (s->block_indent < 0) {
            if ((int)indent <= s->parent_indent)
                end = true;
            else
                s->block_indent = (int)indent;
        } else if (indent < (size_t)s->block_indent) {
            end = true;
        }

        if (!end && (indent == 0))
            end = is_document_marker(p, n, '-') || is_document_marker(p, n, '.');

        if (end) {
            /* the line is not part of the scalar, it will be scanned again */
            return scan_block_scalar_end(s, out_buf, out_len);
        }
    }

    p += s->block_indent;
    n -= s->block_indent;

    bool more_indented = is_blank(p[0]);

    if (!s->block_has_text) {
        buf_append_breaks(&s->buf, s->breaks);
    } else if (s->block_folded && !more_indented && !s->block_more_indented) {
        if (s->breaks == 0)
            json_buf_append(&s->buf, " ", 1);
        else
            buf_append_breaks(&s->buf, s->breaks);
    } else {
        buf_append_breaks(&s->buf, s->breaks + 1);
    }

    json_buf_append(&s->buf, p, n);

    s->block_has_text = true;
    s->block_more_indented = more_indented;
    s->breaks = 0;
    s->have_line = false;
    return SYAML_TOK_NONE;
}

/* a plain scalar is pending, check if the line is a continuation of the scalar */
static syaml_tok_t scan_plain_line(syaml_scanner_t *s,
                                   const unsigned char **out_buf, size_t *out_len)
{
    const unsigned char *p = s->line_ptr;
    size_t n = s->line_len;
    size_t indent = 0;

    while ((indent < n) && (p[indent] == ' '))
        indent++;

    size_t pos = indent;
    while ((pos < n) && is_blank(p[pos]))
        pos++;

    if (pos == n) {
        s->breaks++;
        s->have_line = false;
        return SYAML_TOK_NONE;
    }

    if ((p[pos] == '#') || ((int)indent <= s->parent_indent) ||
        is_document_marker(p, n, '-') || is_document_marker(p, n, '.')) {
        /* the line is not part of the scalar, it will be scanned again */
        return scan_scalar(s, out_buf, out_len);
    }

    if (pos != indent)
        return scan_error(s, SYAML_SCAN_TAB_INDENTATION, indent);

    size_t stop = 0;
    size_t end = scan_plain(p, n, pos, &stop);
    if ((stop < n) && (p[stop] == ':'))
        return scan_error(s, SYAML_SCAN_MAPPING_NOT_ALLOWED, stop);
    if (has_tab(p, pos, stop))
        return scan_error(s, SYAML_SCAN_TAB_PLAIN_SCALAR,
                          (size_t)((const unsigned char *)memchr(p + pos, '\t', stop - pos) - p));

    /* line folding: a line break is a space, unless it is followed by empty lines */
    if (s->breaks == 0)
        json_buf_append(&s->buf, " ", 1);
    else
        buf_append_breaks(&s->buf, s->breaks);
    s->breaks = 0;

    json_buf_append(&s->buf, p + pos, end - pos);

    s->have_line = false;
    /* nothing can follow after a comment */
    if (stop < n)
        return scan_scalar(s, out_buf, out_len);
    return SYAML_TOK_NONE;
}

/* scan the next token of a line, starting at line_pos */
static syaml_tok_t scan_block_line(syaml_scanner_t *s,
                                   const unsigned char **out_buf, size_t *out_len)
{
    const unsigned char *p = s->line_ptr;
    size_t n = s->line_len;
    size_t pos = s->line_pos;

    if (pos == 0) {
        while ((pos < n) && (p[pos] == ' '))
            pos++;

        size_t indent = pos;
        while ((pos < n) && is_blank(p[pos]))
            pos++;

        if ((pos == n) || (p[pos] == '#')) {
            s->have_line = false;
            return SYAML_TOK_NONE;
        }

        if (pos != indent)
            return scan_error(s, SYAML_SCAN_TAB_INDENTATION, indent);

        if (pos == 0) {
            if (is_document_marker(p, n, '-')) {
                s->line_pos = 3;
                s->parent_indent = -1;
                s->tok_line = s->line;
                s->tok_col = 0;
                return SYAML_TOK_DOCUMENT_START;
            }

            if (is_document_marker(p, n, '.')) {
                bool tab = false;
                pos = skip_separation(p, n, 3, &tab);
                if (tab)
                    return scan_error(s, SYAML_SCAN_TAB_SEPARATION, 3);
                if ((pos < n) && (p[pos] != '#'))
                    return scan_error(s, SYAML_SCAN_GARBAGE_AFTER_DOCUMENT_END, pos);
                s->have_line = false;
                s->parent_indent = -1;
                s->tok_line = s->line;
                s->tok_col = 0;
                return SYAML_TOK_DOCUMENT_END;
            }

            if (p[0] == '%')
                return scan_error(s, SYAML_SCAN_DIRECTIVE, 0);
        }
    } else {
        /* the previous token always ends before a blank or the end of the line */
        bool tab = false;
        size_t start = pos;
        pos = skip_separation(p, n, pos, &tab);
        if (tab)
            return scan_error(s, SYAML_SCAN_TAB_SEPARATION, start);

        if ((pos == n) || (p[pos] == '#')) {
            s->have_line = false;
            return SYAML_TOK_NONE;
        }
    }

    switch (p[pos]) {
    case '-':
        if (is_blank_at(p, n, pos + 1)) {
            if (s->line_has_key)
                return scan_error(s, SYAML_SCAN_SEQUENCE_NOT_ALLOWED, pos);
            s->line_pos = pos + 1;
            s->parent_indent = (int)pos;
            s->tok_line = s->line;
            s->tok_col = pos;
            return SYAML_TOK_SEQ_ENTRY;
        }
        break;
    case '?':
        if (is_blank_at(p, n, pos + 1))
            return scan_error(s, SYAML_SCAN_COMPLEX_KEY, pos);
        break;
    case '[':
    case '{':
        /* an empty collection has no block style, so '{}' and '[]' are
         * the only flow style allowed, as the whole value */
        if ((pos + 1 < n) && (p[pos + 1] == (p[pos] == '{' ? '}' : ']'))) {
            bool tab = false;
            size_t end = skip_separation(p, n, pos + 2, &tab);
            if (tab)
                return scan_error(s, SYAML_SCAN_TAB_SEPARATION, pos + 2);
            if ((end == n) || ((p[end] == '#') && (end > pos + 2))) {
                s->have_line = false;
                s->tok_line = s->line;
                s->tok_col = pos;
                return p[pos] == '{' ? SYAML_TOK_EMPTY_MAP : SYAML_TOK_EMPTY_SEQ;
            }
        }
        return scan_error(s, SYAML_SCAN_FLOW_STYLE, pos);
    case ']':
    case '}':
    case ',':
        return scan_error(s, SYAML_SCAN_FLOW_STYLE, pos);
    case '&':
        return scan_error(s, SYAML_SCAN_ANCHOR, pos);
    case '*':
        return scan_error(s, SYAML_SCAN_ALIAS, pos);
    case '!':
        return scan_error(s, SYAML_SCAN_TAG, pos);
    case '%':
    case '@':
    case '`':
        return scan_error(s, SYAML_SCAN_RESERVED_INDICATOR, pos);
    case '|':
    case '>':
        return scan_block_scalar_header(s, pos);
    case '\'':
    case '"':
        s->quote = p[pos];
        s->tok_style = p[pos] == '"' ? SYAML_SCALAR_DOUBLE_QUOTED : SYAML_SCALAR_SINGLE_QUOTED;
        s->scalar_line = s->line;
        s->scalar_col = pos;
        s->breaks = 0;
        s->escaped_break = false;
        s->line_pos = pos + 1;
        buf_reset(&s->buf);
        return scan_quoted_line(s, true, out_buf, out_len);
    default:
        break;
    }

    size_t stop = 0;
    size_t end = scan_plain(p, n, pos, &stop);

    if (has_tab(p, pos, stop))
        return scan_error(s, SYAML_SCAN_TAB_PLAIN_SCALAR,
                          (size_t)((const unsigned char *)memchr(p + pos, '\t', stop - pos) - p));

    if ((stop < n) && (p[stop] == ':')) {
        if (end == pos)
            return scan_error(s, SYAML_SCAN_EMPTY_KEY, pos);
        if (s->line_has_key)
            return scan_error(s, SYAML_SCAN_MAPPING_NOT_ALLOWED, stop);
        s->line_has_key = true;
        s->line_pos = stop + 1;
        s->parent_indent = (int)pos;
        s->tok_line = s->line;
        s->tok_col = pos;
        *out_buf = p + pos;
        *out_len = end - pos;
        return SYAML_TOK_KEY;
    }

    buf_reset(&s->buf);
    json_buf_append(&s->buf, p + pos, end - pos);
    s->tok_style = SYAML_SCALAR_PLAIN;
    s->scalar_line = s->line;
    s->scalar_col = pos;
    s->breaks = 0;
    s->have_line = false;

    /* nothing can follow after a comment */
    if (stop < n)
        return scan_scalar(s, out_buf, out_len);

    /* the scalar can continue in the next lines */
    s->mode = SYAML_SCAN_MODE_PLAIN;
    return SYAML_TOK_NONE;
}

syaml_tok_t syaml_scan(syaml_scanner_t *s, const unsigned char *txt, size_t txt_len,
                       size_t *offset, const unsigned char **out_buf, size_t *out_len)
{
    syaml_tok_t tok = SYAML_TOK_NONE;

    *out_buf = NULL;
    *out_len = 0;

    while (tok == SYAML_TOK_NONE) {
        if (s->error != SYAML_SCAN_E_OK)
            return SYAML_TOK_ERROR;

        if (!s->have_line) {
            if (s->stream_end)
                return SYAML_TOK_STREAM_END;

            line_status_t status = fetch_line(s, txt, txt_len, offset);
            /* the line is not whole */
            if (json_buf_failed(&s->line_buf))
                return scan_error(s, SYAML_SCAN_NO_MEMORY, 0);
            if (status == LINE_NEED_MORE)
                return SYAML_TOK_EOF;

            if (status == LINE_END) {
                /* flush the pending scalar */
                switch (s->mode) {
                case SYAML_SCAN_MODE_PLAIN:
                    return scan_scalar(s, out_buf, out_len);
                case SYAML_SCAN_MODE_BLOCK_SCALAR:
                    return scan_block_scalar_end(s, out_buf, out_len);
                case SYAML_SCAN_MODE_QUOTED:
                    return scan_error(s, SYAML_SCAN_UNTERMINATED_QUOTED_SCALAR, 0);
                case SYAML_SCAN_MODE_BLOCK:
                    break;
                }
                s->stream_end = true;
                s->tok_line = s->line + 1;
                s->tok_col = 0;
                return SYAML_TOK_STREAM_END;
            }

            if (s->validate_utf8 && !json_string_validate_utf8(s->line_ptr, s->line_len))
                return scan_error(s, SYAML_SCAN_INVALID_UTF8, 0);

            size_t ctrl = find_control_char(s->line_ptr, s->line_len, s->validate_utf8);
            if (ctrl < s->line_len)
                return scan_error(s, SYAML_SCAN_CONTROL_CHAR, ctrl);
        }

        switch (s->mode) {
        case SYAML_SCAN_MODE_BLOCK:
            tok = scan_block_line(s, out_buf, out_len);
            break;
        case SYAML_SCAN_MODE_PLAIN:
            tok = scan_plain_line(s, out_buf, out_len);
            break;
        case SYAML_SCAN_MODE_QUOTED:
            tok = scan_quoted_line(s, false, out_buf, out_len);
            break;
        case SYAML_SCAN_MODE_BLOCK_SCALAR:
            tok = scan_block_scalar_line(s, out_buf, out_len);
            break;
        }
    }

    return tok;
}
