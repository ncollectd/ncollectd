// SPDX-License-Identifier: GPL-2.0-only

/* The numbers of the templates and of the image are read and written with a point,
 * whatever the locale of the program that uses the library is */

#include "libgraph/internal.h"

/* Only the numbers are the ones of the locale C: the names of the months and of the
 * days, and the characters, are the ones of the locale that the thread has. The locale
 * is made from it every time, as it can change between the calls. */
locale_t graph_locale_enter(void)
{
    locale_t current = uselocale((locale_t) 0);
    locale_t base = duplocale(current);
    if (base == (locale_t) 0)
        return (locale_t) 0;

    locale_t made = newlocale(LC_NUMERIC_MASK, "C", base);
    /* without it the numbers are as the program has them, as before */
    if (made == (locale_t) 0) {
        freelocale(base);
        return (locale_t) 0;
    }
    locale_t old = uselocale(made);
    /* the one that was made is not used: it is not left without its memory */
    if (old == (locale_t) 0)
        freelocale(made);
    return old;
}

void graph_locale_leave(locale_t old)
{
    if (old == (locale_t) 0)
        return;
    locale_t made = uselocale(old);
    if ((made != (locale_t) 0) && (made != LC_GLOBAL_LOCALE))
        freelocale(made);
}
