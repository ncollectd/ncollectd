// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) Tobias Waldekranz
// SPDX-FileContributor: Tobias Waldekranz <tobias at waldekranz.com>

// From https://github.com/wkz/ply

#pragma GCC diagnostic ignored "-Wunused-result"

#define _GNU_SOURCE 
#include <assert.h>
#include <errno.h>
#include <fnmatch.h>
#include <glob.h>
#include <stdio.h>
#include <string.h>

#include "libutils/common.h"
#include "ply.h"
#include "internal.h"

#include "xprobe.h"

#ifdef FNM_EXTMATCH
/* Support extended matching if we're on glibc. */
#  define PLY_FNM_FLAGS FNM_EXTMATCH
#else
#  define PLY_FNM_FLAGS 0
#endif

static int xprobe_stem(struct ply_probe *pb, char type, char *stem, size_t size)
{
    return snprintf(stem, size, "%c:%s/p%"PRIxPTR"_", type, pb->ply->group, (uintptr_t)pb);
}

static int __xprobe_create(FILE *ctrl, const char *stem, const char *func)
{
    char *funcname;
    char *offs;

    if (strchr(func, '/'))
        funcname = strdup(strrchr(func, '/') + 1);
    else
        funcname = strdup(func);
    assert(funcname);

    while (1) {
        offs = strpbrk(funcname, "+-:;~!@#$%^&*()[]{}<>|?=., ");
        if (!offs)
            break;

        *offs = '_';
    }

    fputs(stem,     ctrl);
    fputs(funcname, ctrl);
    fputc( ' ',     ctrl);
    fputs(func,     ctrl);
    fputc('\n',     ctrl);
    PLUGIN_DEBUG("Writing xprobe: %s%s %s.", stem, funcname, func);

    free(funcname);
    return strlen(stem) + 2 * strlen(func) + 2;
}

static int xprobe_glob(struct ply_probe *pb, glob_t *gl)
{
    char *evglob = NULL;
    int err;

    if (asprintf(&evglob, "%sevents/%s/p%"PRIxPTR"_*",
                 tracepath(), pb->ply->group, (uintptr_t)pb) < 0)
        return -ENOMEM;

    err = glob(evglob, 0, NULL, gl);
    free(evglob);

    if (!err)
        return 0;

    return err == GLOB_NOMATCH ? -ENOENT : -EINVAL;
}

#if 0
static char *xprobe_func(struct ply_probe *pb, char *path)
{
    char *slash;

    path += strlen(tracepath()) + strlen("events/");
    path += strlen(pb->ply->group);

    slash = strchr(path, '/');
    assert(slash);
    *slash = '\0';
    return path;
}
#endif

/* Close the events and remove every probe created by this ply_probe,
 * also when only some of them were created. */
static int xprobe_destroy(struct ply_probe *pb)
{
    struct xprobe *xp = pb->provider_data;
    glob_t gl;
    size_t i, evstart;
    int err, pending;

    if (xp->evfds) {
        for (i = 0; i < xp->n_evs; i++) {
            if (xp->evfds[i] < 0)
                continue;

            if (xp->evfds[i] == pb->ply->group_fd)
                pb->ply->group_fd = -1;

            close(xp->evfds[i]);
        }

        sfree(&xp->evfds);
    }
    xp->n_evs = 0;

    err = xprobe_glob(pb, &gl);
    if (err)
        return (err == -ENOENT) ? 0 : err;

    evstart = strlen(tracepath()) + strlen("events/");
    pending = 0;

    for (i = 0; i < gl.gl_pathc; i++) {
        fputs("-:", xp->ctrl);
        pending += 2;
        fputs(&gl.gl_pathv[i][evstart], xp->ctrl);
        pending += strlen(&gl.gl_pathv[i][evstart]);
        fputc('\n', xp->ctrl);
        PLUGIN_DEBUG("Writing xprobe: -:%s.", &gl.gl_pathv[i][evstart]);
        pending++;

        /* The kernel parser doesn't deal with a probe definition
         * being split across two writes. So if there's less than
         * 512 bytes left, flush the buffer. */
        if (pending > (0x1000 - 0x200)) {
            err = fflush(xp->ctrl);
            if (err)
                break;

            pending = 0;
        }
    }

    globfree(&gl);

    if (!err && fflush(xp->ctrl))
        err = -errno;

    return err;
}

int xprobe_detach(struct ply_probe *pb)
{
    struct xprobe *xp = pb->provider_data;
    int err = 0;

    if (!xp)
        return 0;

    if (xp->ctrl) {
        err = xprobe_destroy(pb);
        fclose(xp->ctrl);
    }

    free(xp);
    pb->provider_data = NULL;

    return err;
}


static int xprobe_create_pattern(struct ply_probe *pb)
{
    struct xprobe *xp = pb->provider_data;
    struct ksym *sym;
    int err, init = 0, pending = 0;

    ksyms_foreach(sym, pb->ply->ksyms) {
        if (!strcmp(sym->sym, "_sinittext"))
            init++;
        if (!strcmp(sym->sym, "_einittext"))
            init--;

        /* Ignore all functions in the init segment. They are
         * not tracable. */
        if (init)
            continue;

        /* Ignore GCC-internal symbols. */
        if (strchr(sym->sym, '.'))
            continue;

        if (fnmatch(xp->pattern, sym->sym, PLY_FNM_FLAGS))
            continue;

        pending += __xprobe_create(xp->ctrl, xp->stem, sym->sym);
        xp->n_evs++;

        /* The kernel parser doesn't deal with a probe definition
         * being split across two writes. So if there's less than
         * 512 bytes left, flush the buffer. */
        if (pending > (0x1000 - 0x200)) {
            err = fflush(xp->ctrl);
            if (err) {
                PLUGIN_ERROR("%s: Unable to create xprobe: %s.", sym->sym, strerror(errno));
                return -errno;
            }

            pending = 0;
        }
    }

    return 0;
}    

static int xprobe_create(struct ply_probe *pb)
{
    struct xprobe *xp = pb->provider_data;
    int err = 0;

    int len = xprobe_stem(pb, xp->type, xp->stem, sizeof(xp->stem));
    if ((len < 0) || ((size_t)len >= sizeof(xp->stem))) {
        PLUGIN_ERROR("%s: Probe group name '%s' is too long.", pb->probe, pb->ply->group);
        return -ENAMETOOLONG;
    }

    if (strpbrk(xp->pattern, "?*[!@") && pb->ply->ksyms) {
        err = xprobe_create_pattern(pb);
    } else {
        __xprobe_create(xp->ctrl, xp->stem, xp->pattern);
        xp->n_evs++;
    }

    if (!err) {
        err = fflush(xp->ctrl) ? -errno : 0;
        if (err) {
            PLUGIN_ERROR("%s: Unable to create xprobe: %s.", pb->probe, strerror(errno));
        }
    }
    return err;
}

static int __xprobe_attach(struct ply_probe *pb)
{
    struct xprobe *xp = pb->provider_data;
    glob_t gl;
    int err, i;

    err = xprobe_glob(pb, &gl);
    if (err)
        return err;

    if (gl.gl_pathc != xp->n_evs) {
        PLUGIN_ERROR("%s: Created %zu probe events, but %zu were found.",
                     pb->probe, xp->n_evs, gl.gl_pathc);
        globfree(&gl);
        return -EINVAL;
    }

    for (i = 0; i < (int)gl.gl_pathc; i++) {
        xp->evfds[i] = perf_event_attach(pb, gl.gl_pathv[i],
                         pb->special);
        if (xp->evfds[i] < 0) {
            err = xp->evfds[i];
            PLUGIN_ERROR("%s: Unable to attach xprobe: %s.", pb->probe, strerror(errno));
            break;
        }
    }

    globfree(&gl);
    return err;
}

int xprobe_attach(struct ply_probe *pb)
{
    struct xprobe *xp = pb->provider_data;
    int err;

    /* TODO: mode should be a+ and we should clean this up on detach. */
    xp->ctrl = fopenf("a+", "%s%s", tracepath(), xp->ctrl_name);
    if (!xp->ctrl)
        return -errno;

    err = setvbuf(xp->ctrl, NULL, _IOFBF, 0x1000);
    if (err) {
        err = -errno;
        goto err_close;
    }

    err = xprobe_create(pb);
    if (err)
        goto err_destroy;

    xp->evfds = xcalloc(xp->n_evs, sizeof(*xp->evfds));
    for (size_t i = 0; i < xp->n_evs; i++)
        xp->evfds[i] = -1;

    err = __xprobe_attach(pb);
    if (err)
        goto err_destroy;

    return 0;

err_destroy:
    xprobe_destroy(pb);
err_close:
    fclose(xp->ctrl);
    xp->ctrl = NULL;
    return err;
}
