// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2008 Alessandro Iurlano
// SPDX-FileCopyrightText: Copyright (C) 2008 Florian octo Forster
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Alessandro Iurlano <alessandro.iurlano at gmail.com>
// SPDX-FileContributor: Florian octo Forster <octo at collectd.org>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "libexpr/expr.h"

#include <dirent.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <sys/stat.h>
#include <sys/types.h>

#ifdef HAVE_SYS_SYSMACROS_H
#include <sys/sysmacros.h>
#endif

#define FC_RECURSIVE 1
#define FC_HIDDEN 2
#define FC_REGULAR 4

/* File that is being evaluated by the expression. */
typedef struct {
    const char *path;
    const char *name;
    const struct stat *st;
    double now;
} fc_file_t;

typedef struct {
    char *path;

    char *metric_files_size;
    char *help_files_size;
    char *metric_files_count;
    char *help_files_count;
    label_set_t labels;

    int options;

    /* Data counters */
    uint64_t files_num;
    uint64_t files_size;

    unsigned int max_depth;
    unsigned int depth;

    /* Selectors */
    char *name;
    int64_t mtime;
    int64_t size;

    fc_file_t file;
    expr_t *expr;

    /* Helper for the recursive functions */
    double tnow;
    time_t now;
} fc_directory_conf_t;

static fc_directory_conf_t **directories;
static size_t directories_num;

enum {
    FC_FILE_LINKS,
    FC_FILE_TYPE,
    FC_FILE_MODE,
    FC_FILE_PATH,
    FC_FILE_NAME,
    FC_FILE_INODE,
    FC_FILE_SIZE,
    FC_FILE_UID,
    FC_FILE_GID,
    FC_FILE_ATIME,
    FC_FILE_MTIME,
    FC_FILE_CTIME,
    FC_FILE_NOW,
    FC_FILE_MINOR,
    FC_FILE_MAJOR,
};

static const char *fc_file_type(mode_t mode)
{
    switch (mode & S_IFMT) {
    case S_IFBLK:
        return "b";
    case S_IFCHR:
        return "c";
    case S_IFDIR:
        return "d";
    case S_IFIFO:
        return "p";
    case S_IFLNK:
        return "l";
    case S_IFREG:
        return "f";
    case S_IFSOCK:
        return "s";
    default:
        break;
    }

    return "?";
}

static expr_value_t fc_file_get(void *obj, int magic)
{
    fc_file_t *file = obj;

    switch (magic) {
    case FC_FILE_LINKS:
        return expr_unsigned(file->st->st_nlink);
    case FC_FILE_TYPE:
        return expr_string(fc_file_type(file->st->st_mode));
    case FC_FILE_MODE:
        return expr_integer(file->st->st_mode & 07777);
    case FC_FILE_PATH:
        return expr_string(file->path);
    case FC_FILE_NAME:
        return expr_string(file->name);
    case FC_FILE_INODE:
        return expr_unsigned(file->st->st_ino);
    case FC_FILE_SIZE:
        return expr_integer(file->st->st_size);
    case FC_FILE_UID:
        return expr_unsigned(file->st->st_uid);
    case FC_FILE_GID:
        return expr_unsigned(file->st->st_gid);
#ifdef KERNEL_DARWIN
    case FC_FILE_ATIME:
        return expr_number(TIMESPEC_TO_DOUBLE(&file->st->st_atimespec));
    case FC_FILE_MTIME:
        return expr_number(TIMESPEC_TO_DOUBLE(&file->st->st_mtimespec));
    case FC_FILE_CTIME:
        return expr_number(TIMESPEC_TO_DOUBLE(&file->st->st_ctimespec));
#else
    case FC_FILE_ATIME:
        return expr_number(TIMESPEC_TO_DOUBLE(&file->st->st_atim));
    case FC_FILE_MTIME:
        return expr_number(TIMESPEC_TO_DOUBLE(&file->st->st_mtim));
    case FC_FILE_CTIME:
        return expr_number(TIMESPEC_TO_DOUBLE(&file->st->st_ctim));
#endif
    case FC_FILE_NOW:
        return expr_number(file->now);
    case FC_FILE_MINOR:
        return expr_unsigned(minor(file->st->st_dev));
    case FC_FILE_MAJOR:
        return expr_unsigned(major(file->st->st_dev));
    default:
        break;
    }

    return expr_undefined();
}

static const expr_prop_t fc_file_props[] = {
    EXPR_GETTER_NUMBER("links", fc_file_get, FC_FILE_LINKS),
    EXPR_GETTER_STRING("type",  fc_file_get, FC_FILE_TYPE),
    EXPR_GETTER_NUMBER("mode",  fc_file_get, FC_FILE_MODE),
    EXPR_GETTER_STRING("path",  fc_file_get, FC_FILE_PATH),
    EXPR_GETTER_STRING("name",  fc_file_get, FC_FILE_NAME),
    EXPR_GETTER_NUMBER("inode", fc_file_get, FC_FILE_INODE),
    EXPR_GETTER_NUMBER("size",  fc_file_get, FC_FILE_SIZE),
    EXPR_GETTER_NUMBER("uid",   fc_file_get, FC_FILE_UID),
    EXPR_GETTER_NUMBER("gid",   fc_file_get, FC_FILE_GID),
    EXPR_GETTER_NUMBER("atime", fc_file_get, FC_FILE_ATIME),
    EXPR_GETTER_NUMBER("mtime", fc_file_get, FC_FILE_MTIME),
    EXPR_GETTER_NUMBER("ctime", fc_file_get, FC_FILE_CTIME),
    EXPR_GETTER_NUMBER("now",   fc_file_get, FC_FILE_NOW),
    EXPR_GETTER_NUMBER("minor", fc_file_get, FC_FILE_MINOR),
    EXPR_GETTER_NUMBER("major", fc_file_get, FC_FILE_MAJOR),
};
static const expr_class_t fc_file_class = EXPR_CLASS("file", fc_file_props);

static void fc_free_dir(fc_directory_conf_t *dir)
{
    free(dir->path);
    free(dir->metric_files_size);
    free(dir->help_files_size);
    free(dir->metric_files_count);
    free(dir->help_files_count);
    free(dir->name);

    label_set_reset(&dir->labels);

    expr_free(dir->expr);

    free(dir);
}

static void fc_submit_dir(char *name, char *help, label_set_t *labels, double value)
{
    metric_family_t fam = {
            .name = name,
            .help = help,
            .type = METRIC_TYPE_GAUGE,
    };
    metric_family_append(&fam, VALUE_GAUGE(value), labels, NULL);
    plugin_dispatch_metric_family(&fam, 0);
}

static int fc_read_dir_callback(__attribute__((unused)) int dirfd, const char *dirname,
                                const char *filename, void *user_data)
{
    fc_directory_conf_t *dir = user_data;
    char abs_path[PATH_MAX];
    struct stat statbuf;

    if (dir == NULL)
        return -1;

    ssnprintf(abs_path, sizeof(abs_path), "%s/%s", dirname, filename);

    int status = lstat(abs_path, &statbuf);
    if (status != 0) {
        PLUGIN_ERROR("stat (%s) failed.", abs_path);
        return -1;
    }

    if (S_ISDIR(statbuf.st_mode) && (dir->options & FC_RECURSIVE)) {
        if (dir->depth >= dir->max_depth)
            return 0;

        unsigned int depth = dir->depth;

        dir->depth++;

        status = walk_directory(abs_path, fc_read_dir_callback, dir,
                                (dir->options & FC_HIDDEN) ? 1 : 0);

        dir->depth = depth;

        return status;
    } else if ((dir->options & FC_REGULAR) && !S_ISREG(statbuf.st_mode)) {
        return 0;
    }

    if (dir->expr != NULL) {
        dir->file = (fc_file_t){
            .path = abs_path, .name = filename, .st = &statbuf, .now = dir->tnow
        };
        bool match = expr_value_to_bool(expr_eval(dir->expr));
        dir->file = (fc_file_t){0};
        if (!match)
            return 0;
    }

    if (dir->name != NULL) {
        status = fnmatch(dir->name, filename, /* flags = */ 0);
        if (status != 0)
            return 0;
    }

    if (!S_ISREG(statbuf.st_mode)) {
        dir->files_num++;
        return 0;
    }

    if (dir->mtime != 0) {
        time_t mtime = dir->now;

        if (dir->mtime < 0)
            mtime += dir->mtime;
        else
            mtime -= dir->mtime;

        PLUGIN_DEBUG("Only collecting files that were touched %s %u.",
                     (dir->mtime < 0) ? "after" : "before", (unsigned int)mtime);

        if (((dir->mtime < 0) && (statbuf.st_mtime < mtime)) ||
            ((dir->mtime > 0) && (statbuf.st_mtime > mtime)))
            return 0;
    }

    if (dir->size != 0) {
        off_t size;

        if (dir->size < 0)
            size = (off_t)((-1) * dir->size);
        else
            size = (off_t)dir->size;

        if (((dir->size < 0) && (statbuf.st_size > size)) ||
            ((dir->size > 0) && (statbuf.st_size < size)))
            return 0;
    }

    dir->files_num++;
    dir->files_size += (uint64_t)statbuf.st_size;

    return 0;
}

static int fc_read_dir(fc_directory_conf_t *dir)
{
    dir->files_num = 0;
    dir->files_size = 0;

    dir->tnow = CDTIME_T_TO_DOUBLE(cdtime());

    dir->depth = 0;

    if (dir->mtime != 0)
        dir->now = time(NULL);

    int status = walk_directory(dir->path, fc_read_dir_callback, dir,
                                (dir->options & FC_HIDDEN) ? 1 : 0);
    if (status != 0) {
        PLUGIN_WARNING("walk_directory (%s) failed.", dir->path);
        return -1;
    }

    if (dir->metric_files_count != NULL)
        fc_submit_dir(dir->metric_files_count, dir->help_files_count,
                      &dir->labels, (double)dir->files_num);

    if (dir->metric_files_size != NULL)
        fc_submit_dir(dir->metric_files_size, dir->help_files_size,
                      &dir->labels, (double)dir->files_size);

    return 0;
}

static int fc_read(void)
{
    for (size_t i = 0; i < directories_num; i++)
        fc_read_dir(directories[i]);

    return 0;
}

/*
 * Config:
 * plugin filecount {
 *   directory "/path/to/dir" {
 *       metric-files-size "foo_bytes"
 *       metric-files-count "foo_files"
 *       name "*.conf"
 *       mtime -3600
 *       size "+10M"
 *       recursive true
 *       include-hidden false
 *   }
 * }
 *
 * Collect:
 * - Number of files
 * - Total size
 */

static int fc_config_add_dir_option(fc_directory_conf_t *dir, config_item_t *ci, int bit)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_BOOLEAN)) {
        PLUGIN_WARNING("The 'recursive' config options needs exactly one boolean argument.");
        return -1;
    }

    if (ci->values[0].value.boolean)
        dir->options |= bit;
    else
        dir->options &= ~bit;

    return 0;
}

static int fc_config_add_expr(fc_directory_conf_t *dir, config_item_t *ci)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    expr_ctx_t *ctx = expr_ctx_alloc();
    if (ctx == NULL) {
        PLUGIN_ERROR("expr_ctx_alloc failed.");
        return -1;
    }

    int status = expr_set_global(ctx, &fc_file_class, &dir->file);
    if (status != 0) {
        PLUGIN_ERROR("Failed to define the variables of the expression.");
        expr_ctx_free(ctx);
        return -1;
    }

    char errbuf[256];
    expr_t *expr = expr_compile(ctx, ci->values[0].value.string, errbuf, sizeof(errbuf));
    expr_ctx_free(ctx);
    if (expr == NULL) {
        PLUGIN_ERROR("Invalid expression '%s' in %s:%d: %s.", ci->values[0].value.string,
                     cf_get_file(ci), cf_get_lineno(ci), errbuf);
        return -1;
    }

    /* Release the expression of a previous 'expr' option. */
    expr_free(dir->expr);
    dir->expr = expr;

    return 0;
}

static int fc_config_add_dir(config_item_t *ci)
{
    /* Initialize `dir' */
    fc_directory_conf_t *dir = calloc(1, sizeof(*dir));
    if (dir == NULL) {
        PLUGIN_ERROR("calloc failed.");
        return -1;
    }

    int status = cf_util_get_string(ci, &dir->path);
    if (status != 0) {
        PLUGIN_ERROR("Missing directory name.");
        fc_free_dir(dir);
        return -1;
    }

    dir->max_depth = 256;
    dir->options = FC_RECURSIVE | FC_REGULAR;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *option = ci->children + i;

        if (strcasecmp("metric-files-size", option->key) == 0) {
            status = cf_util_get_string(option, &dir->metric_files_size);
        } else if (strcasecmp("help-files-size", option->key) == 0) {
            status = cf_util_get_string(option, &dir->help_files_size);
        } else if (strcasecmp("metric-files-count", option->key) == 0) {
            status = cf_util_get_string(option, &dir->metric_files_count);
        } else if (strcasecmp("help-files-count", option->key) == 0) {
            status = cf_util_get_string(option, &dir->help_files_count);
        } else if (strcasecmp("label", option->key) == 0) {
            status = cf_util_get_label(option, &dir->labels);
        } else if (strcasecmp("expr", option->key) == 0) {
            status = fc_config_add_expr(dir, option);
        } else if (strcasecmp("name", option->key) == 0) {
            status = cf_util_get_string(option, &dir->name);
        } else if (strcasecmp("mtime", option->key) == 0) {
            cdtime_t mtime = 0;
            status = cf_util_get_cdtime(option, &mtime);
            if (status == 0)
                dir->mtime = CDTIME_T_TO_TIME_T(mtime);
        } else if (strcasecmp("size", option->key) == 0) {
            uint64_t size;
            status = cf_util_get_size(option, &size);
            if (status == 0)
                dir->size = size;
        } else if (strcasecmp("recursive", option->key) == 0) {
            status = fc_config_add_dir_option(dir, option, FC_RECURSIVE);
        } else if (strcasecmp("include-hidden", option->key) == 0) {
            status = fc_config_add_dir_option(dir, option, FC_HIDDEN);
        } else if (strcasecmp("regular-only", option->key) == 0) {
            status = fc_config_add_dir_option(dir, option, FC_REGULAR);
        } else if (strcasecmp("max-depth", option->key) == 0) {
            status = cf_util_get_unsigned_int(option, &dir->max_depth);
        } else {
            PLUGIN_ERROR("Option '%s' in %s:%d is not allowed.",
                         option->key, cf_get_file(option), cf_get_lineno(option));
            status = -1;
        }

        if (status != 0)
            break;
    }

    if (status != 0) {
        fc_free_dir(dir);
        return -1;
    }

    if (dir->metric_files_size == NULL && dir->metric_files_count == NULL) {
        PLUGIN_WARNING("Both 'metric-files-size' and 'metric-files-count' "
                       "are disabled for '%s'. There's no metric to report.", dir->path);
        fc_free_dir(dir);
        return -1;
    }

    /* Ready to add it to list */
    fc_directory_conf_t **temp = realloc(directories, sizeof(*directories) * (directories_num + 1));
    if (temp == NULL) {
        PLUGIN_ERROR("realloc failed.");
        fc_free_dir(dir);
        return -1;
    }

    directories = temp;
    directories[directories_num] = dir;
    directories_num++;

    return 0;
}

static int fc_config(config_item_t *ci)
{
    int status = 0;

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("directory", child->key) == 0) {
            status = fc_config_add_dir(child);
        } else {
            PLUGIN_ERROR("The configuration option '%s' in %s:%d is not allowed here.",
                         child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0)
            return -1;
    }

    return 0;
}

static int fc_init(void)
{
    if (directories_num < 1) {
        PLUGIN_WARNING("No directories have been configured.");
        return -1;
    }

    return 0;
}

void module_register(void)
{
    plugin_register_config("filecount", fc_config);
    plugin_register_init("filecount", fc_init);
    plugin_register_read("filecount", fc_read);
}
