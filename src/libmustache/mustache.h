/* SPDX-License-Identifier: GPL-2.0-only OR MIT             */
/* SPDX-FileCopyrightText: Copyright (c) 2017 Martin Mitáš  */

/* Mustache4C (http://github.com/mity/mustache4c) */

#pragma once

#include <stdlib.h>

typedef struct mustache_template_t mustache_template_t;

enum {
    MUSTACHE_ERR_SUCCESS,
    MUSTACHE_ERR_DANGLINGTAGOPENER,
    MUSTACHE_ERR_DANGLINGTAGCLOSER,     /* Not reported: a closer alone is text. */
    MUSTACHE_ERR_INCOMPATIBLETAGCLOSER,
    MUSTACHE_ERR_NOTAGNAME,
    MUSTACHE_ERR_INVALIDTAGNAME,
    MUSTACHE_ERR_DANGLINGSECTIONOPENER,
    MUSTACHE_ERR_DANGLINGSECTIONCLOSER,
    MUSTACHE_ERR_SECTIONNAMEMISMATCH,
    MUSTACHE_ERR_SECTIONOPENERHERE,
    MUSTACHE_ERR_INVALIDDELIMITERS,
    MUSTACHE_ERR_PARTIALNOTALLOWED,     /* Only with MUSTACHE_FLAG_NOPARTIALS. */
    MUSTACHE_ERR_MAX
};

/* Flags of mustache_compile(). */
enum {
    MUSTACHE_FLAG_NOPARTIALS = 1 << 0   /* A partial tag `{{>name}}` is an error. */
};

typedef struct {
    void (*parse_error)(int /*err_code*/, const char * /*msg*/,
                        unsigned /*line*/, unsigned /*column*/, void * /*parser_data*/);
} mustache_parser_t;


/**
 * An interface the application has to implement, in order to output the result
 * of template processing.
 */
typedef struct {
    /**
     * Called to output the given text as it is.
     *
     * Non-zero return value aborts mustache_process().
     */
    int (*out_verbatim)(const char * /*output*/, size_t /*size*/, void * /*renderer_data*/);

    /**
     * Called to output the given text. Implementation has to escape it
     * appropriately with respect to the output format. E.g. for HTML output,
     * "<" should be translated to "&lt;" etc.
     *
     * Non-zero return value aborts mustache_process().
     *
     * If no escaping is desired, it can be pointer to the same function
     * as out_verbatim.
     */
    int (*out_escaped)(const char * /*output*/, size_t /*size*/, void * /*renderer_data*/);
} mustache_renderer_t;


/**
 * An interface the application has to implement, in order to feed
 * mustache_process() with data the template asks for.
 *
 * Tree hierarchy, immutable during the mustache_process() call, is assumed.
 * Each node of the hierarchy has to be uniquely identified by some pointer.
 *
 * The mustache_process() never dereferences any of the pointers. It only
 * uses them to refer to that node when calling any data provider callback.
 */
typedef struct {
    /**
     * Called to output contents of the given node. One of the mustache_renderer_t
     * output functions is provided, depending on the type of the mustache tag
     * (`{{...}}` versus `{{{...}}}` ). Implementation of dump() may call that
     * function arbitrarily.
     *
     * In many applications, it is not desirable/expected to be able dumping
     * specific nodes (e.g. if the node is list or array forming the data
     * tree hierarchy). In such cases, the implementation is allowed to just
     * return zero without calling the provided callback at all, output some
     * dummy string (e.g. "<<object>>"), or return non-zero value as an error
     * sign, depending what makes better sense for the application.
     *
     * Implementation of dump() must propagate renderer_data into the
     * callback as its last argument.
     *
     * Non-zero return value aborts mustache_process(). Typically, the
     * implementations should do so if any call of out_fn callback fails.
     */
    int (*dump)(void * /*node*/, int (* /*out_fn*/)(const char *, size_t, void *),
                void * /*renderer_data*/, void * /*provider_data*/);

    /**
     * Called once at the start of mustache_process(). It sets the initial
     * lookup context.
     *
     * It must not return NULL: the root is passed to get_child_by_name() without
     * any check. If there is no data, return a node without items.
     */
    void *(*get_root)(void * /*provider_data*/);

    /**
     * Called to get named item of the current node, or NULL if there is no item.
     *
     * If the node is not of appropriate type (e.g. if it is an array of
     * values), NULL has to be returned.
     */
    void *(*get_child_by_name)(void * /*node*/, const char * /*name*/,
                               size_t /*size*/, void * /*provider_data*/);

    /**
     * Called to get an indexed item of the current node, or NULL if there is
     * no such item.
     *
     * The main use is for iterating over arrays.
     *
     * However note that accordingly to the mustache specification, single
     * values (except FALSE, NULL, or empty lists) have to be iterable too.
     * For such simple values, the callback should return the node itself
     * for index 0, and NULL for any other index.
     */
    void *(*get_child_by_index)(void * /*node*/, unsigned /*index*/,
                                void * /*provider_data*/);

    /**
     * Called to get a partial template when mustache_process() handles
     * a partial tag `{{>name}}`.
     *
     * Implementation should perform lookup for the template (compile it, if
     * it is not), and return the template handle.
     *
     * If the lookup fails, the implementation reports it by returning NULL.
     */
    mustache_template_t *(*get_partial)(const char * /*name*/, size_t /*size*/,
                                        void * /*provider_data*/);
} mustache_dataprovider_t;


/**
 * Compile template text into a form suitable for mustache_process().
 *
 * If application processes multiple input data with a single template, it is
 * recommended to cache and reuse the compiled template as much as possible,
 * as the compiling may be relatively time-consuming operation.
 *
 * The name of a tag cannot contain white space nor any of the characters `{`
 * and `}`, also when the delimiters are not the default ones.
 *
 * @param templ_data Text of the template.
 * @param templ_size Length of the template text.
 * @param parser Pointer to structure with parser callbacks. May be @c NULL.
 * @param parser_data Pointer just propagated into the parser callbacks.
 * @param flags Zero, or MUSTACHE_FLAG_xxx constants combined.
 * @return Pointer to the compiled template, or @c NULL on an error. All the errors
 * of the template are reported with mustache_parser_t::parse_error(): @c NULL
 * without any call to it means that there is no memory.
 */
mustache_template_t *mustache_compile(const char *templ_data, size_t templ_size,
                                      const mustache_parser_t *parser, void *parser_data,
                                      unsigned flags);

/**
 * Release the template compiled with @c mustache_compile().
 *
 * @param t The template.
 */
void mustache_release(mustache_template_t *t);

/**
 * Process the template.
 *
 * The function outputs (via mustache_renderer_t::out_verbatim()) most of the
 * text of the template. Whenever it reaches a mustache tag, it calls
 * appropriate callback of mustache_dataprovider_t to change lookup context
 * or a callback of mustache_renderer_t to output contents of the current
 * context.
 *
 * @param t The template.
 * @param renderer Pointer to structure with output callbacks.
 * @param render_data Pointer just propagated to the output callbacks.
 * @param provider Pointer to structure with data-providing callbacks.
 * @param provider_data Pointer just propagated to the data-providing callbacks.
 * @return Zero on success, non-zero on failure.
 *
 * Note this operation can fail only if any callback returns an error
 * and aborts the operation, if the partials are nested too deeply (256
 * levels, e.g. a partial that includes itself without an end) or if
 * there is no memory.
 */
int mustache_process(const mustache_template_t *t,
                     const mustache_renderer_t *renderer, void *renderer_data,
                     const mustache_dataprovider_t *provider, void *provider_data);

