/* SPDX-License-Identifier: GPL-2.0-only OR MIT            */
/* SPDX-FileCopyrightText: Copyright (c) 2017 Martin Mitáš */

/* Mustache4C (http://github.com/mity/mustache4c) */

#include "mustache.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MUSTACHE_DEFAULTOPENER      "{{"
#define MUSTACHE_DEFAULTCLOSER      "}}"
#define MUSTACHE_MAXOPENERLENGTH    32
#define MUSTACHE_MAXCLOSERLENGTH    32

/* Maximum depth of nested partials. It stops a partial that includes itself
 * (directly or not) without an end. */
#define MUSTACHE_MAXPARTIALDEPTH    256

/**********************
 *** Growing Buffer ***
 **********************/

typedef struct {
    uint8_t *data;
    size_t n;
    size_t alloc;
} mustache_buffer_t;

static inline void mustache_buffer_free(mustache_buffer_t *buf)
{
    free(buf->data);
}

static int mustache_buffer_insert(mustache_buffer_t *buf, size_t off, const void *data, size_t n)
{
    /* Nothing to do, and buf->data may be NULL: memcpy() does not allow it. */
    if (n == 0)
        return 0;

    if ((buf->n + n) > buf->alloc) {
        size_t new_alloc = (buf->n + n) * 2;
        uint8_t *new_data = realloc(buf->data, new_alloc);
        if (new_data == NULL)
            return -1;

        buf->data = new_data;
        buf->alloc = new_alloc;
    }

    if (off < buf->n)
        memmove(buf->data + off + n, buf->data + off, buf->n - off);

    memcpy(buf->data + off, data, n);
    buf->n += n;
    return 0;
}

static inline int mustache_buffer_append(mustache_buffer_t *buf, const void *data, size_t n)
{
    return mustache_buffer_insert(buf, buf->n, data, n);
}

static int mustache_buffer_insert_num(mustache_buffer_t *buf, size_t off, uint64_t num)
{
    uint8_t tmp[16];
    size_t n = 0;

    tmp[15 - n++] = num & 0x7f;

    while (1) {
        num = num >> 7;
        if (num == 0)
            break;
        tmp[15 - n++] = 0x80 | (num & 0x7f);
    }

    return mustache_buffer_insert(buf, off, tmp+16-n, n);
}

static inline int mustache_buffer_append_num(mustache_buffer_t *buf, uint64_t num)
{
    return mustache_buffer_insert_num(buf, buf->n, num);
}

static uint64_t mustache_decode_num(const uint8_t *data, size_t off, size_t *p_off)
{
    uint64_t num = 0;

    while (data[off] >= 0x80) {
        num |= (data[off++] & 0x7f);
        num = num << 7;
    }

    num |= data[off++];
    *p_off = off;
    return num;
}

/****************************
 *** Stack Implementation ***
 ****************************/

typedef mustache_buffer_t mustache_stack_t;

static inline void mustache_stack_free(mustache_stack_t *stack)
{
    mustache_buffer_free(stack);
}

static inline int mustache_stack_is_empty(mustache_stack_t *stack)
{
    return (stack->n == 0);
}

static inline int mustache_stack_push(mustache_stack_t *stack, uintptr_t item)
{
    return mustache_buffer_append(stack, &item, sizeof(uintptr_t));
}

static inline uintptr_t mustache_stack_peek(mustache_stack_t *stack)
{
    return *((uintptr_t *)(stack->data + (stack->n - sizeof(uintptr_t))));
}

static inline uintptr_t mustache_stack_pop(mustache_stack_t *stack)
{
    uintptr_t item = mustache_stack_peek(stack);
    stack->n -= sizeof(uintptr_t);
    return item;
}


/***************************
 *** Parsing & Compiling ***
 ***************************/

#define MUSTACHE_ISANYOF2(ch, ch1, ch2)            ((ch) == (ch1) || (ch) == (ch2))
#define MUSTACHE_ISANYOF4(ch, ch1, ch2, ch3, ch4) \
    ((ch) == (ch1) || (ch) == (ch2) || (ch) == (ch3) || (ch) == (ch4))

#define MUSTACHE_ISWHITESPACE(ch)   MUSTACHE_ISANYOF4((ch), ' ', '\t', '\v', '\f')
#define MUSTACHE_ISNEWLINE(ch)      MUSTACHE_ISANYOF2((ch), '\r', '\n')

/* Keep in sync with MUSTACHE_ERR_xxx constants. */
static const char* mustache_err_messages[MUSTACHE_ERR_MAX] = {
    [MUSTACHE_ERR_SUCCESS] =
        "Success.",
    [MUSTACHE_ERR_DANGLINGTAGOPENER] =
        "Tag opener has no closer.",
    [MUSTACHE_ERR_DANGLINGTAGCLOSER] =
        "Tag closer has no opener.",
    [MUSTACHE_ERR_INCOMPATIBLETAGCLOSER] =
        "Tag closer is incompatible with its opener.",
    [MUSTACHE_ERR_NOTAGNAME] =
        "Tag has no name.",
    [MUSTACHE_ERR_INVALIDTAGNAME] =
        "Tag name is invalid.",
    [MUSTACHE_ERR_DANGLINGSECTIONOPENER] =
        "Section-opening tag has no closer.",
    [MUSTACHE_ERR_DANGLINGSECTIONCLOSER] =
        "Section-closing tag has no opener.",
    [MUSTACHE_ERR_SECTIONNAMEMISMATCH] =
        "Name of section-closing tag does not match corresponding section-opening tag.",
    [MUSTACHE_ERR_SECTIONOPENERHERE] =
        "The section-opening is located here.",
    [MUSTACHE_ERR_INVALIDDELIMITERS] =
        "Invalid specification of delimiters.",
    [MUSTACHE_ERR_PARTIALNOTALLOWED] =
        "Partials are not allowed here."
};

/* For the given template, we construct list of mustache_taginfo_t structures.
 * Along the way, we also check for any parsing errors and report them
 * to the app.
 */

typedef enum {
    MUSTACHE_TAGTYPE_NONE = 0,
    MUSTACHE_TAGTYPE_DELIM,             /* {{=@ @=}} */
    MUSTACHE_TAGTYPE_COMMENT,           /* {{! comment }} */
    MUSTACHE_TAGTYPE_VAR,               /* {{ var }} */
    MUSTACHE_TAGTYPE_VERBATIMVAR,       /* {{{ var }}} */
    MUSTACHE_TAGTYPE_VERBATIMVAR2,      /* {{& var }} */
    MUSTACHE_TAGTYPE_OPENSECTION,       /* {{# section }} */
    MUSTACHE_TAGTYPE_OPENSECTIONINV,    /* {{^ section }} */
    MUSTACHE_TAGTYPE_CLOSESECTION,      /* {{/ section }} */
    MUSTACHE_TAGTYPE_CLOSESECTIONINV,
    MUSTACHE_TAGTYPE_PARTIAL,           /* {{> partial }} */
    MUSTACHE_TAGTYPE_INDENT      /* for internal purposes. */
} mustache_tagtype_t;

typedef struct {
    mustache_tagtype_t type;
    size_t line;
    size_t col;
    size_t beg;
    size_t end;
    size_t name_beg;
    size_t name_end;
    int standalone;     /* The tag is alone in its line(s). */
} mustache_taginfo_t;

static void mustache_parse_error(__attribute__((unused)) int err_code,
                                 __attribute__((unused)) const char *msg,
                                 __attribute__((unused)) unsigned line,
                                 __attribute__((unused)) unsigned column,
                                 __attribute__((unused)) void *parser_data)
{
    /* noop */
}

static int mustache_is_std_closer(const char *closer, size_t closer_len)
{
    for (size_t off = 0; off < closer_len; off++) {
        if (closer[off] != '}')
            return 0;
    }

    return 1;
}

static int mustache_validate_tagname(const char *tagname, size_t size)
{
    /* An empty name is reported as MUSTACHE_ERR_NOTAGNAME. */
    if (size == 0)
        return 0;

    if ((size == 1) && (tagname[0] == '.'))
        return 0;

    /* Verify there is no whitespace and that '.' is used only as a delimiter
     * of non-empty tokens. A brace is a typo in the delimiters, as in "{{a}"
     * followed by the "}}" of a JSON document: without the error, the text up
     * to there would be lost. */
    if ((tagname[0] == '.') || (tagname[size-1] == '.'))
        return -1;
    for (size_t off = 0; off < size; off++) {
        if (MUSTACHE_ISWHITESPACE(tagname[off]) || MUSTACHE_ISANYOF2(tagname[off], '{', '}'))
            return -1;
        if ((tagname[off] == '.') && ((off+1) < size) && (tagname[off+1] == '.'))
            return -1;
    }

    return 0;
}

static int mustache_validate_sections(const char *templ_data, mustache_buffer_t *tags_buffer,
                                      const mustache_parser_t *parser, void *parser_data)
{
    mustache_taginfo_t *tags = (mustache_taginfo_t *) tags_buffer->data;
    unsigned n_tags = tags_buffer->n / sizeof(mustache_taginfo_t);
    mustache_stack_t section_stack = { 0 };
    mustache_taginfo_t *opener;
    int n_errors = 0;
    int ret = -1;

    for (unsigned i = 0; i < n_tags; i++) {
        switch(tags[i].type) {
        case MUSTACHE_TAGTYPE_OPENSECTION:
        case MUSTACHE_TAGTYPE_OPENSECTIONINV:
            if (mustache_stack_push(&section_stack, (uintptr_t) &tags[i]) != 0)
                goto err;
            break;
        case MUSTACHE_TAGTYPE_CLOSESECTION:
        case MUSTACHE_TAGTYPE_CLOSESECTIONINV:
            if (mustache_stack_is_empty(&section_stack)) {
                parser->parse_error(MUSTACHE_ERR_DANGLINGSECTIONCLOSER,
                        mustache_err_messages[MUSTACHE_ERR_DANGLINGSECTIONCLOSER],
                        (unsigned)tags[i].line, (unsigned)tags[i].col,
                        parser_data);
                n_errors++;
            } else {
                opener = (mustache_taginfo_t *) mustache_stack_pop(&section_stack);

                if (opener->name_end - opener->name_beg != tags[i].name_end - tags[i].name_beg  ||
                   memcmp(templ_data + opener->name_beg,
                          templ_data + tags[i].name_beg,
                          opener->name_end - opener->name_beg) != 0)
                {
                    parser->parse_error(MUSTACHE_ERR_SECTIONNAMEMISMATCH,
                            mustache_err_messages[MUSTACHE_ERR_SECTIONNAMEMISMATCH],
                            (unsigned)tags[i].line, (unsigned)tags[i].col,
                            parser_data);
                    parser->parse_error(MUSTACHE_ERR_SECTIONOPENERHERE,
                            mustache_err_messages[MUSTACHE_ERR_SECTIONOPENERHERE],
                            (unsigned)opener->line, (unsigned)opener->col,
                            parser_data);
                    n_errors++;
                }

                if (opener->type == MUSTACHE_TAGTYPE_OPENSECTIONINV)
                    tags[i].type = MUSTACHE_TAGTYPE_CLOSESECTIONINV;
            }
            break;
        default:
            break;
        }
    }

    if (!mustache_stack_is_empty(&section_stack)) {
        while (!mustache_stack_is_empty(&section_stack)) {
            opener = (mustache_taginfo_t *) mustache_stack_pop(&section_stack);

            parser->parse_error(MUSTACHE_ERR_DANGLINGSECTIONOPENER,
                    mustache_err_messages[MUSTACHE_ERR_DANGLINGSECTIONOPENER],
                    (unsigned)opener->line, (unsigned)opener->col,
                    parser_data);
            n_errors++;
        }
    }

    if (n_errors == 0)
        ret = 0;

err:
    mustache_stack_free(&section_stack);
    return ret;
}

static int mustache_parse_delimiters(const char *delim_spec, size_t size,
                                     char *opener, size_t *p_opener_len,
                                     char *closer, size_t *p_closer_len)
{
    size_t opener_beg = 0;
    size_t opener_end = opener_beg;
    while (opener_end < size) {
        if (MUSTACHE_ISWHITESPACE(delim_spec[opener_end]))
            break;
        if (delim_spec[opener_end] == '=')
            return -1;
        opener_end++;
    }
    if ((opener_end <= opener_beg) || ((opener_end - opener_beg) > MUSTACHE_MAXOPENERLENGTH))
        return -1;

    size_t closer_beg = opener_end;
    while (closer_beg < size) {
        if (!MUSTACHE_ISWHITESPACE(delim_spec[closer_beg]))
            break;
        closer_beg++;
    }
    if (closer_beg <= opener_end)
        return -1;

    size_t closer_end = closer_beg;
    while (closer_end < size) {
        if (MUSTACHE_ISWHITESPACE(delim_spec[closer_end]) || (delim_spec[closer_end] == '='))
            return -1;
        closer_end++;
    }
    if (closer_end <= closer_beg  ||   closer_end - closer_beg > MUSTACHE_MAXCLOSERLENGTH)
        return -1;

    memcpy(opener, delim_spec + opener_beg, opener_end - opener_beg);
    *p_opener_len = opener_end - opener_beg;
    memcpy(closer, delim_spec + closer_beg, closer_end - closer_beg);
    *p_closer_len = closer_end - closer_beg;
    return 0;
}

/* Find the closer of a tag that sets the delimiters. The new delimiters may
 * contain the current closer, as in "{{= {{ }} =}}", so it is the first one
 * after a '=' in the line.
 *
 * But if both delimiters are already complete before some other closer, the '='
 * is missing there, and what was found is only text or belongs to another tag,
 * as in "{{=<% %>}}<%a%>=}}". The exception is a new closer that ends with the
 * current one, as in "{{=[ ]}}=}}".
 *
 * Returns off, the beginning of the delimiters, if there is none. Then the first
 * closer ends the tag and it is reported as an error. */
static size_t mustache_find_delim_closer(const char *templ_data, size_t templ_size, size_t off,
                                         const char *closer, size_t closer_len)
{
    int has_inner = 0;
    size_t inner = 0;

    for (size_t pos = off; ((pos + closer_len) <= templ_size) &&
                           !MUSTACHE_ISNEWLINE(templ_data[pos]); pos++) {
        if (memcmp(templ_data + pos, closer, closer_len) != 0)
            continue;

        if ((pos > off) && (templ_data[pos-1] == '=')) {
            if (!has_inner)
                return pos;

            /* Go to the second delimiter. */
            size_t second = off;
            while ((second < inner) && !MUSTACHE_ISWHITESPACE(templ_data[second]))
                second++;
            while ((second < inner) && MUSTACHE_ISWHITESPACE(templ_data[second]))
                second++;
            if (second == inner)
                return pos;

            size_t end = pos - 1;
            while ((end > inner) && MUSTACHE_ISWHITESPACE(templ_data[end-1]))
                end--;

            return ((inner + closer_len) == end) ? pos : off;
        }

        if (!has_inner) {
            has_inner = 1;
            inner = pos;
        }
    }

    return off;
}

static int mustache_parse(const char *templ_data, size_t templ_size,
                          const mustache_parser_t *parser, void *parser_data, unsigned flags,
                          mustache_taginfo_t **p_tags, unsigned *p_n_tags)
{
    int n_errors = 0;
    char opener[MUSTACHE_MAXOPENERLENGTH] = MUSTACHE_DEFAULTOPENER;
    char closer[MUSTACHE_MAXCLOSERLENGTH] = MUSTACHE_DEFAULTCLOSER;
    size_t opener_len;
    size_t closer_len;
    size_t off = 0;
    size_t line = 1;
    size_t col = 1;
    mustache_taginfo_t current_tag = { 0 };
    mustache_buffer_t tags = { 0 };

    /* If this template will ever be used as a partial, it may inherit an
     * extra indentation from parent template, so we mark every line beginning
     * with the dummy tag for further processing in mustache_compile(). */
    if (off < templ_size) {
        current_tag.type = MUSTACHE_TAGTYPE_INDENT;
        current_tag.beg = off;
        current_tag.end = off;
        if (mustache_buffer_append(&tags, &current_tag, sizeof(mustache_taginfo_t)) != 0)
            goto err;
    }

    current_tag.type = MUSTACHE_TAGTYPE_NONE;

    opener_len = strlen(MUSTACHE_DEFAULTOPENER);
    closer_len = strlen(MUSTACHE_DEFAULTCLOSER);

    while (off < templ_size) {
        int is_opener, is_closer;

        is_opener = (((off + opener_len) <= templ_size) &&
                     (memcmp(templ_data+off, opener, opener_len) == 0));
        is_closer = (((off + closer_len) <= templ_size) &&
                     (memcmp(templ_data+off, closer, closer_len) == 0));
        if (is_opener && is_closer) {
            /* Opener and closer may be defined to be the same string.
             * Consider for example "{{=@ @=}}".
             * Determine the real meaning from current parser state:
             */
            if (current_tag.type == MUSTACHE_TAGTYPE_NONE)
                is_closer = 0;
            else
                is_opener = 0;
        }

        /* A comment ends in the first closer, an opener inside of it is only
         * text. The same for the tag that sets the delimiters, to allow
         * something like "{{={{ }}=}}". */
        if ((current_tag.type == MUSTACHE_TAGTYPE_COMMENT) ||
            (current_tag.type == MUSTACHE_TAGTYPE_DELIM))
            is_opener = 0;

        if (is_opener) {
            /* Handle tag opener "{{" */

            if (current_tag.type != MUSTACHE_TAGTYPE_NONE) {
                /* Opener after some previous opener??? */
                parser->parse_error(MUSTACHE_ERR_DANGLINGTAGOPENER,
                        mustache_err_messages[MUSTACHE_ERR_DANGLINGTAGOPENER],
                        (unsigned)current_tag.line, (unsigned)current_tag.col,
                        parser_data);
                n_errors++;
                current_tag.type = MUSTACHE_TAGTYPE_NONE;
            }

            current_tag.line = line;
            current_tag.col = col;
            current_tag.beg = off;
            current_tag.standalone = 0;
            off += opener_len;

            /* Also when the opener is the end of the template, to report it
             * as a tag without closer. */
            current_tag.type = MUSTACHE_TAGTYPE_VAR;

            /* White space is allowed before the character with the type of
             * the tag: "{{ #a }}" is a section, not a variable named "#a". */
            while (off < templ_size  &&  MUSTACHE_ISWHITESPACE(templ_data[off]))
                off++;

            if (off < templ_size) {
                switch(templ_data[off]) {
                case '=':  current_tag.type = MUSTACHE_TAGTYPE_DELIM; off++; break;
                case '!':  current_tag.type = MUSTACHE_TAGTYPE_COMMENT; off++; break;
                case '{':  current_tag.type = MUSTACHE_TAGTYPE_VERBATIMVAR; off++; break;
                case '&':  current_tag.type = MUSTACHE_TAGTYPE_VERBATIMVAR2; off++; break;
                case '#':  current_tag.type = MUSTACHE_TAGTYPE_OPENSECTION; off++; break;
                case '^':  current_tag.type = MUSTACHE_TAGTYPE_OPENSECTIONINV; off++; break;
                case '/':  current_tag.type = MUSTACHE_TAGTYPE_CLOSESECTION; off++; break;
                case '>':  current_tag.type = MUSTACHE_TAGTYPE_PARTIAL; off++; break;
                default:   break;
                }
            }

            while (off < templ_size  &&  MUSTACHE_ISWHITESPACE(templ_data[off]))
                off++;
            current_tag.name_beg = off;

            if (current_tag.type == MUSTACHE_TAGTYPE_DELIM)
                off = mustache_find_delim_closer(templ_data, templ_size, off, closer, closer_len);

            col += off - current_tag.beg;
        } else if (is_closer && (current_tag.type != MUSTACHE_TAGTYPE_NONE)) {
            /* Handle tag closer "}}". (A closer out of a tag is only text,
             * it is handled below as any other character.) */

            size_t closer_col = col;

            current_tag.name_end = off;
            off += closer_len;
            col += closer_len;
            if (current_tag.type == MUSTACHE_TAGTYPE_VERBATIMVAR) {
                /* Eat the extra '}'. Note it may be after the found
                 * closer (if closer is "}}" or before it for a custom
                 * closer. */
                if (current_tag.name_end > current_tag.name_beg  &&
                            templ_data[current_tag.name_end-1] == '}') {
                    current_tag.name_end--;
                } else if (mustache_is_std_closer(closer, closer_len)  &&
                            off < templ_size  &&  templ_data[off] == '}') {
                    off++;
                    col++;
                } else {
                    parser->parse_error(MUSTACHE_ERR_INCOMPATIBLETAGCLOSER,
                            mustache_err_messages[MUSTACHE_ERR_INCOMPATIBLETAGCLOSER],
                            (unsigned) line, (unsigned) closer_col, parser_data);
                    n_errors++;
                }
            } else if (current_tag.type == MUSTACHE_TAGTYPE_DELIM) {
                if (templ_data[current_tag.name_end - 1] != '=') {
                    parser->parse_error(MUSTACHE_ERR_INCOMPATIBLETAGCLOSER,
                            mustache_err_messages[MUSTACHE_ERR_INCOMPATIBLETAGCLOSER],
                            (unsigned) line, (unsigned) closer_col, parser_data);
                    n_errors++;
                } else if (current_tag.name_end > current_tag.name_beg) {
                    current_tag.name_end--;     /* Consume the closer's '=' */
                }
            }

            current_tag.end = off;

            /* If the tag is standalone, expand it to consume also any
             * preceding and following whitespace and also one new-line
             * (before or after). */
            size_t tmp_end = current_tag.end;
            while ((tmp_end < templ_size) && MUSTACHE_ISWHITESPACE(templ_data[tmp_end]))
                tmp_end++;

            if ((current_tag.type != MUSTACHE_TAGTYPE_VAR) &&
                (current_tag.type != MUSTACHE_TAGTYPE_VERBATIMVAR) &&
                (current_tag.type != MUSTACHE_TAGTYPE_VERBATIMVAR2) &&
                ((tmp_end >= templ_size) ||
                 (MUSTACHE_ISNEWLINE(templ_data[tmp_end])))) {
                size_t tmp_off = current_tag.beg;
                while ((tmp_off > 0) && MUSTACHE_ISWHITESPACE(templ_data[tmp_off-1]))
                    tmp_off--;
                if ((tmp_off == 0) || MUSTACHE_ISNEWLINE(templ_data[tmp_off-1])) {
                    current_tag.beg = tmp_off;
                    current_tag.end = tmp_end;
                    current_tag.standalone = 1;

                    /* The line does not output anything by itself, so it must
                     * not get the indentation inherited from a parent template:
                     * drop the dummy tag at the beginning of the line. (A
                     * standalone partial applies that indentation to its own
                     * lines.) */
                    if (tags.n >= sizeof(mustache_taginfo_t)) {
                        mustache_taginfo_t *last = (mustache_taginfo_t *)
                                (tags.data + tags.n - sizeof(mustache_taginfo_t));
                        if ((last->type == MUSTACHE_TAGTYPE_INDENT) &&
                            (last->beg == current_tag.beg))
                            tags.n -= sizeof(mustache_taginfo_t);
                    }

                    if ((current_tag.end < templ_size) && (templ_data[current_tag.end] == '\r'))
                        current_tag.end++;
                    if ((current_tag.end < templ_size) && (templ_data[current_tag.end] == '\n'))
                        current_tag.end++;
                }
            }

            while ((current_tag.name_end > current_tag.name_beg) &&
                        MUSTACHE_ISWHITESPACE(templ_data[current_tag.name_end-1]))
                current_tag.name_end--;

            if (current_tag.type != MUSTACHE_TAGTYPE_COMMENT) {
                if (current_tag.name_end <= current_tag.name_beg) {
                    parser->parse_error(MUSTACHE_ERR_NOTAGNAME,
                            mustache_err_messages[MUSTACHE_ERR_NOTAGNAME],
                            (unsigned)current_tag.line, (unsigned)current_tag.col,
                            parser_data);
                    n_errors++;
                }
            }

            if (current_tag.type == MUSTACHE_TAGTYPE_DELIM) {
                if (mustache_parse_delimiters(templ_data + current_tag.name_beg,
                        current_tag.name_end - current_tag.name_beg,
                        opener, &opener_len, closer, &closer_len) != 0)
                {
                    parser->parse_error(MUSTACHE_ERR_INVALIDDELIMITERS,
                            mustache_err_messages[MUSTACHE_ERR_INVALIDDELIMITERS],
                            (unsigned)current_tag.line, (unsigned)current_tag.col,
                            parser_data);
                    n_errors++;
                }

                /* From now on, ignore this tag. */
                current_tag.type = MUSTACHE_TAGTYPE_COMMENT;
            }

            if ((current_tag.type == MUSTACHE_TAGTYPE_PARTIAL) &&
                ((flags & MUSTACHE_FLAG_NOPARTIALS) != 0)) {
                parser->parse_error(MUSTACHE_ERR_PARTIALNOTALLOWED,
                        mustache_err_messages[MUSTACHE_ERR_PARTIALNOTALLOWED],
                        (unsigned)current_tag.line, (unsigned)current_tag.col,
                        parser_data);
                n_errors++;
            } else if (current_tag.type != MUSTACHE_TAGTYPE_COMMENT) {
                if (mustache_validate_tagname(templ_data + current_tag.name_beg,
                            current_tag.name_end - current_tag.name_beg) != 0) {
                    parser->parse_error(MUSTACHE_ERR_INVALIDTAGNAME,
                            mustache_err_messages[MUSTACHE_ERR_INVALIDTAGNAME],
                            (unsigned)current_tag.line, (unsigned)current_tag.col,
                            parser_data);
                    n_errors++;
                }
            }

            /* Remember the tag info. */
            if (mustache_buffer_append(&tags, &current_tag, sizeof(mustache_taginfo_t)) != 0)
                goto err;

            current_tag.type = MUSTACHE_TAGTYPE_NONE;
        } else if (MUSTACHE_ISNEWLINE(templ_data[off])) {
            /* Handle end of line. */

            if ((current_tag.type != MUSTACHE_TAGTYPE_NONE) &&
               (current_tag.type != MUSTACHE_TAGTYPE_COMMENT)) {
                parser->parse_error(MUSTACHE_ERR_DANGLINGTAGOPENER,
                        mustache_err_messages[MUSTACHE_ERR_DANGLINGTAGOPENER],
                        (unsigned)current_tag.line, (unsigned)current_tag.col,
                        parser_data);
                n_errors++;
                current_tag.type = MUSTACHE_TAGTYPE_NONE;
            }

            /* New line may be formed by digraph "\r\n". */
            if (templ_data[off] == '\r')
                off++;
            if ((off < templ_size) && (templ_data[off] == '\n'))
                off++;

            if ((current_tag.type == MUSTACHE_TAGTYPE_NONE) && (off < templ_size)) {
                current_tag.type = MUSTACHE_TAGTYPE_INDENT;
                current_tag.beg = off;
                current_tag.end = off;
                if (mustache_buffer_append(&tags, &current_tag, sizeof(mustache_taginfo_t)) != 0)
                    goto err;
                current_tag.type = MUSTACHE_TAGTYPE_NONE;
            }

            line++;
            col = 1;
        } else {
            /* Handle any other character. */
            off++;
            col++;
        }
    }

    if (current_tag.type != MUSTACHE_TAGTYPE_NONE) {
        /* The template ends inside of a tag. */
        parser->parse_error(MUSTACHE_ERR_DANGLINGTAGOPENER,
                mustache_err_messages[MUSTACHE_ERR_DANGLINGTAGOPENER],
                (unsigned)current_tag.line, (unsigned)current_tag.col,
                parser_data);
        n_errors++;
    }

    if (mustache_validate_sections(templ_data, &tags, parser, parser_data) != 0)
        goto err;

    /* Add an extra dummy tag marking end of the template. */
    current_tag.type = MUSTACHE_TAGTYPE_NONE;
    current_tag.beg = templ_size;
    current_tag.end = templ_size;
    if (mustache_buffer_append(&tags, &current_tag, sizeof(mustache_taginfo_t)) != 0)
        goto err;

    /* Success? */
    if (n_errors == 0) {
        *p_tags = (mustache_taginfo_t*) tags.data;
        *p_n_tags = tags.n / sizeof(mustache_taginfo_t);
        return 0;
    }

    /* Error path. */
err:
    mustache_buffer_free(&tags);
    *p_tags = NULL;
    *p_n_tags = 0;
    return -1;
}


/* The compiled template is a sequence of following instruction types.
 * The instructions have two types of arguments:
 *  -- NUM: a number encoded with mustache_buffer_[append|insert]_num().
 *  -- STR: a string (always preceded with a NUM denoting its length).
 */

/* Instruction denoting end of template.
 */
#define MUSTACHE_OP_EXIT            0

/* Instruction for outputting a literal text.
 *
 *   Arg #1: Length of the literal string (NUM).
 *   Arg #2: The literal string (STR).
 */
#define MUSTACHE_OP_LITERAL         1

/* Instruction to resolve a tag name.
 *
 *   Arg #1: (Relative) setjmp value (NUM).
 *   Arg #2: Count of names (NUM).
 *   Arg #3: Length of the 1st tag name (NUM).
 *   Arg #4: The tag name (STR).
 *   etc. (more names follow, up to the count in arg #2)
 *
 *   Registers: reg_node is set to the resolved node, or NULL.
 *              reg_jmpaddr is set to address where some next instruction may
 *              want to jump on some condition.
 */
#define MUSTACHE_OP_RESOLVE_setjmp  2

/* Instruction to resolve a tag name.
 *
 *   Arg #1: Count of names (NUM).
 *   Arg #2: Length of the tag name (NUM).
 *   Arg #3: The tag name (STR).
 *   etc. (more names follow, up to the count in arg #1)
 *
 *   Registers: reg_node is set to the resolved node, or NULL.
 */
#define MUSTACHE_OP_RESOLVE         3

/* Instructions to output a node.
 *
 * Registers: If it is not NULL, reg_node determines the node to output.
 *            Otherwise, it is noop.
 */
#define MUSTACHE_OP_OUTVERBATIM     4
#define MUSTACHE_OP_OUTESCAPED      5

/* Instruction to enter a node in register reg_node, i.e. to change a lookup
 * context for resolve instructions.
 *
 * Registers: If it is not NULL, reg_node is pushed to the stack.
 *            Otherwise, program counter is changed to address in reg_jmpaddr.
 */
#define MUSTACHE_OP_ENTER           6

/* Instruction to leave a node. The top node in the lookup context stack is
 * popped out.
 *
 * Arg #1: (Relative) setjmp value (NUM) for jumping back for next loop iteration.
 */
#define MUSTACHE_OP_LEAVE           7

/* Instruction to open inverted section.
 * Note there is no MUSTACHE_OP_LEAVEINV instruction as it is noop.
 *
 * Registers: If reg_node is NULL, continues normally.
 *            Otherwise, program counter is changed to address in reg_jmpaddr.
 */
#define MUSTACHE_OP_ENTERINV        8

/* Instruction to enter a standalone partial. Its lines are indented with the
 * current indentation plus the indentation of the tag.
 *
 * Arg #1: Length of the partial name (NUM).
 * Arg #2: The partial name (STR).
 * Arg #3: Length of the indentation string (NUM).
 * Arg #4: Indentation, i.e. string composed of whitespace characters (STR).
 */
#define MUSTACHE_OP_PARTIAL         9

/* Instruction to insert extra indentation (inherited from parent templates).
 */
#define MUSTACHE_OP_INDENT          10

/* Instruction to enter a partial whose tag is not standalone. Its lines are
 * not indented.
 *
 * Arg #1: Length of the partial name (NUM).
 * Arg #2: The partial name (STR).
 */
#define MUSTACHE_OP_PARTIALINLINE   11


static int mustache_compile_tagname(mustache_buffer_t *insns, const char *name, size_t size)
{
    unsigned n_tokens = 1;

    if ((size == 1) && (name[0] == '.')) {
        /* Implicit iterator. */
        n_tokens = 0;
    } else {
        for (unsigned i = 0; i < size; i++) {
            if (name[i] == '.')
                n_tokens++;
        }
    }

    if (mustache_buffer_append_num(insns, n_tokens) != 0)
        return -1;

    size_t tok_beg = 0;
    for (unsigned i = 0; i < n_tokens; i++) {
        size_t tok_end = tok_beg;
        while ((tok_end < size)  &&  (name[tok_end] != '.'))
            tok_end++;

        if (mustache_buffer_append_num(insns, tok_end - tok_beg) != 0)
            return -1;
        if (mustache_buffer_append(insns, name + tok_beg, tok_end - tok_beg) != 0)
            return -1;

        tok_beg = tok_end + 1;
    }

    return 0;
}

mustache_template_t *mustache_compile(const char *templ_data, size_t templ_size,
                                      const mustache_parser_t *parser, void *parser_data,
                                      unsigned flags)
{
    static const mustache_parser_t default_parser = { mustache_parse_error };
    mustache_taginfo_t* tags = NULL;
    size_t jmp_pos;
    unsigned n_tags;
    mustache_buffer_t insns = { 0 };
    mustache_stack_t jmp_pos_stack = { 0 };
    int done = 0;
    int success = 0;
    size_t indent_len;

    if (parser == NULL)
        parser = &default_parser;

    /* Collect all tags from the template. */
    if (mustache_parse(templ_data, templ_size, parser, parser_data, flags, &tags, &n_tags) != 0)
        goto err;

    /* Build the template */
#define APPEND(data, n)                                                                 \
        do {                                                                            \
            if (mustache_buffer_append(&insns, (data), (n)) != 0)                       \
                goto err;                                                               \
        } while (0)

#define APPEND_NUM(num)                                                                 \
        do {                                                                            \
            if (mustache_buffer_append_num(&insns, (uint64_t)(num)) != 0)               \
                goto err;                                                               \
        } while (0)

#define APPEND_TAGNAME(tag)                                                             \
        do {                                                                            \
            if (mustache_compile_tagname(&insns, templ_data + (tag)->name_beg,          \
                                        (tag)->name_end - (tag)->name_beg) != 0)        \
                goto err;                                                               \
        } while (0)

#define INSERT_NUM(pos, num)                                                            \
        do {                                                                            \
            if (mustache_buffer_insert_num(&insns, (pos), (uint64_t)(num)) != 0)        \
                goto err;                                                               \
        } while (0)

#define PUSH_JMP_POS()                                                                  \
        do {                                                                            \
            if (mustache_stack_push(&jmp_pos_stack, insns.n) != 0)                      \
                goto err;                                                               \
        } while (0)

#define POP_JMP_POS()       ((size_t) mustache_stack_pop(&jmp_pos_stack))

    size_t off = 0;
    mustache_taginfo_t* tag = &tags[0];
    while (1) {
        if (off < tag->beg) {
            /* Handle literal text before the next tag. */
            APPEND_NUM(MUSTACHE_OP_LITERAL);
            APPEND_NUM(tag->beg - off);
            APPEND(templ_data + off, tag->beg - off);
            off = tag->beg;
        }

        switch(tag->type) {
        case MUSTACHE_TAGTYPE_VAR:
        case MUSTACHE_TAGTYPE_VERBATIMVAR:
        case MUSTACHE_TAGTYPE_VERBATIMVAR2:
            APPEND_NUM(MUSTACHE_OP_RESOLVE);
            APPEND_TAGNAME(tag);
            APPEND_NUM((tag->type == MUSTACHE_TAGTYPE_VAR) ?
                        MUSTACHE_OP_OUTESCAPED : MUSTACHE_OP_OUTVERBATIM);
            break;

        case MUSTACHE_TAGTYPE_OPENSECTION:
            APPEND_NUM(MUSTACHE_OP_RESOLVE_setjmp);
            PUSH_JMP_POS();
            APPEND_TAGNAME(tag);
            APPEND_NUM(MUSTACHE_OP_ENTER);
            PUSH_JMP_POS();
            break;

        case MUSTACHE_TAGTYPE_CLOSESECTION:
            APPEND_NUM(MUSTACHE_OP_LEAVE);
            APPEND_NUM(insns.n - POP_JMP_POS());
            jmp_pos = POP_JMP_POS();
            INSERT_NUM(jmp_pos, insns.n - jmp_pos);
            break;

        case MUSTACHE_TAGTYPE_OPENSECTIONINV:
            APPEND_NUM(MUSTACHE_OP_RESOLVE_setjmp);
            PUSH_JMP_POS();
            APPEND_TAGNAME(tag);
            APPEND_NUM(MUSTACHE_OP_ENTERINV);
            break;

        case MUSTACHE_TAGTYPE_CLOSESECTIONINV:
            jmp_pos = POP_JMP_POS();
            INSERT_NUM(jmp_pos, insns.n - jmp_pos);
            break;

        case MUSTACHE_TAGTYPE_PARTIAL:
            APPEND_NUM(tag->standalone ? MUSTACHE_OP_PARTIAL : MUSTACHE_OP_PARTIALINLINE);
            APPEND_NUM(tag->name_end - tag->name_beg);
            APPEND(templ_data + tag->name_beg, tag->name_end - tag->name_beg);
            if (tag->standalone) {
                indent_len = 0;
                while (((tag->beg + indent_len) < tag->name_beg) &&
                       MUSTACHE_ISWHITESPACE(templ_data[tag->beg + indent_len]))
                    indent_len++;
                APPEND_NUM(indent_len);
                APPEND(templ_data + tag->beg, indent_len);
            }
            break;

        case MUSTACHE_TAGTYPE_INDENT:
            APPEND_NUM(MUSTACHE_OP_INDENT);
            break;

        case MUSTACHE_TAGTYPE_NONE:
            APPEND_NUM(MUSTACHE_OP_EXIT);
            done = 1;
            break;

        default:
            break;
        }

        if (done)
            break;

        off = tag->end;
        tag++;
    }

    success = 1;

err:
    free(tags);
    mustache_buffer_free(&jmp_pos_stack);
    if (success) {
        return (mustache_template_t*) insns.data;
    } else {
        mustache_buffer_free(&insns);
        return NULL;
    }
}

void mustache_release(mustache_template_t* t)
{
    if (t == NULL)
        return;

    free(t);
}


/**********************************
 *** Applying Compiled Template ***
 **********************************/

int mustache_process(const mustache_template_t *t,
                     const mustache_renderer_t *renderer, void *renderer_data,
                     const mustache_dataprovider_t *provider, void *provider_data)
{
    const uint8_t *insns = (const uint8_t*) t;
    size_t reg_pc = 0;      /* Program counter register. */
    size_t reg_jmpaddr = 0; /* Jump target address register. */
    void* reg_node = NULL;  /* Working node register. */
    int done = 0;
    mustache_stack_t node_stack = { 0 };
    mustache_stack_t index_stack = { 0 };
    mustache_stack_t partial_stack = { 0 };
    mustache_buffer_t indent_buffer = { 0 };
    size_t indent_off = 0;  /* Where the current indentation begins in indent_buffer. */
    int ret = -1;

#define PUSH_NODE()                                                          \
        do {                                                                 \
            if (mustache_stack_push(&node_stack, (uintptr_t) reg_node) != 0) \
                goto err;                                                    \
        } while (0)

#define POP_NODE()          ((void *) mustache_stack_pop(&node_stack))

#define PEEK_NODE()         ((void *) mustache_stack_peek(&node_stack))

#define PUSH_INDEX(index)                                                    \
        do {                                                                 \
            if (mustache_stack_push(&index_stack, (uintptr_t) (index)) != 0) \
                goto err;                                                    \
        } while (0)

#define POP_INDEX()         ((unsigned) mustache_stack_pop(&index_stack))

    reg_node = provider->get_root(provider_data);
    PUSH_NODE();

    while (!done) {
        unsigned opcode = (unsigned) mustache_decode_num(insns, reg_pc, &reg_pc);

        switch(opcode) {
        case MUSTACHE_OP_LITERAL: {
            size_t n = (size_t) mustache_decode_num(insns, reg_pc, &reg_pc);
            if (renderer->out_verbatim((const char*)(insns + reg_pc), n, renderer_data) != 0)
                goto err;
            reg_pc += n;
        }   break;
        case MUSTACHE_OP_RESOLVE_setjmp: {
            size_t jmp_len = (size_t) mustache_decode_num(insns, reg_pc, &reg_pc);
            reg_jmpaddr = reg_pc + jmp_len;
            __attribute__ ((fallthrough));
        }
        case MUSTACHE_OP_RESOLVE: {
            unsigned n_names = (unsigned) mustache_decode_num(insns, reg_pc, &reg_pc);
            unsigned i;

            if (n_names == 0) {
                /* Implicit iterator. */
                reg_node = PEEK_NODE();
                break;
            }

            for (i = 0; i < n_names; i++) {
                size_t name_len = (size_t) mustache_decode_num(insns, reg_pc, &reg_pc);
                const char* name = (const char*)(insns + reg_pc);
                reg_pc += name_len;

                if (i == 0) {
                    void **nodes = (void **) node_stack.data;
                    size_t n_nodes = node_stack.n / sizeof(void *);

                    while (n_nodes-- > 0) {
                        reg_node = provider->get_child_by_name(nodes[n_nodes], 
                                        name, name_len, provider_data);
                        if (reg_node != NULL)
                            break;
                    }
                } else if (reg_node != NULL) {
                    reg_node = provider->get_child_by_name(reg_node,
                                        name, name_len, provider_data);
                }
            }
        }   break;
        case MUSTACHE_OP_OUTVERBATIM:
        case MUSTACHE_OP_OUTESCAPED:
            if (reg_node != NULL) {
                int (*out)(const char *, size_t, void *);

                out = (opcode == MUSTACHE_OP_OUTVERBATIM) ?
                            renderer->out_verbatim : renderer->out_escaped;
                if (provider->dump(reg_node, out, renderer_data, provider_data) != 0)
                    goto err;
            }
            break;
        case MUSTACHE_OP_ENTER:
            if (reg_node != NULL) {
                PUSH_NODE();
                reg_node = provider->get_child_by_index(reg_node, 0, provider_data);
                if (reg_node != NULL) {
                    PUSH_NODE();
                    PUSH_INDEX(0);
                } else {
                    (void) POP_NODE();
                }
            }
            if (reg_node == NULL)
                reg_pc = reg_jmpaddr;
            break;
        case MUSTACHE_OP_LEAVE: {
            size_t jmp_base = reg_pc;
            size_t jmp_len = (size_t) mustache_decode_num(insns, reg_pc, &reg_pc);
            unsigned index = POP_INDEX();

            (void) POP_NODE();
            reg_node = provider->get_child_by_index(PEEK_NODE(), ++index, provider_data);
            if (reg_node != NULL) {
                PUSH_NODE();
                PUSH_INDEX(index);
                reg_pc = jmp_base - jmp_len;
            } else {
                (void) POP_NODE();
            }
        }   break;
        case MUSTACHE_OP_ENTERINV:
            if ((reg_node == NULL) ||
                (provider->get_child_by_index(reg_node, 0, provider_data) == NULL)) {
                /* Resolve failed: Noop, continue normally. */
            } else {
                reg_pc = reg_jmpaddr;
            }
            break;
        case MUSTACHE_OP_PARTIAL:
        case MUSTACHE_OP_PARTIALINLINE: {
            size_t name_len;
            const char *name;
            size_t indent_len = 0;
            const char *indent = NULL;
            mustache_template_t *partial;

            name_len = mustache_decode_num(insns, reg_pc, &reg_pc);
            name = (const char *) (insns + reg_pc);
            reg_pc += name_len;

            if (opcode == MUSTACHE_OP_PARTIAL) {
                indent_len = mustache_decode_num(insns, reg_pc, &reg_pc);
                indent = (const char *) (insns + reg_pc);
                reg_pc += indent_len;
            }

            partial = provider->get_partial(name, name_len, provider_data);
            if (partial != NULL) {
                /* Four items in the stack for every partial. */
                if ((partial_stack.n / (4 * sizeof(uintptr_t))) >= MUSTACHE_MAXPARTIALDEPTH)
                    goto err;

                if (mustache_stack_push(&partial_stack, (uintptr_t) insns) != 0)
                    goto err;
                if (mustache_stack_push(&partial_stack, (uintptr_t) reg_pc) != 0)
                    goto err;
                if (mustache_stack_push(&partial_stack, (uintptr_t) indent_buffer.n) != 0)
                    goto err;
                if (mustache_stack_push(&partial_stack, (uintptr_t) indent_off) != 0)
                    goto err;

                if (opcode == MUSTACHE_OP_PARTIAL) {
                    if (mustache_buffer_append(&indent_buffer, indent, indent_len) != 0)
                        goto err;
                } else {
                    /* The partial is in the middle of a line: no indentation. */
                    indent_off = indent_buffer.n;
                }

                reg_pc = 0;
                insns = (uint8_t *) partial;
            }
        }   break;
        case MUSTACHE_OP_INDENT:
            if (indent_buffer.n > indent_off) {
                if (renderer->out_verbatim((const char *)(indent_buffer.data + indent_off),
                                    indent_buffer.n - indent_off, renderer_data) != 0)
                    goto err;
            }
            break;
        case MUSTACHE_OP_EXIT:
            if (mustache_stack_is_empty(&partial_stack)) {
                done = 1;
            } else {
                indent_off = (size_t) mustache_stack_pop(&partial_stack);
                indent_buffer.n = (size_t) mustache_stack_pop(&partial_stack);
                reg_pc = (size_t) mustache_stack_pop(&partial_stack);
                insns = (uint8_t *) mustache_stack_pop(&partial_stack);
            }
            break;
        }
    }

    /* Success. */
    ret = 0;

err:
    mustache_stack_free(&node_stack);
    mustache_stack_free(&index_stack);
    mustache_stack_free(&partial_stack);
    mustache_buffer_free(&indent_buffer);
    return ret;
}
