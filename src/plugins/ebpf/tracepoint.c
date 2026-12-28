// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) Tobias Waldekranz
// SPDX-FileContributor: Tobias Waldekranz <tobias at waldekranz.com>

// From https://github.com/wkz/ply

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <string.h>

#include "ply.h"
#include "internal.h"

struct tracepoint {
    struct func data_func;

    char *path;
    int evfd;
};

static int tracepoint_data_loc_fprint(__attribute__((unused)) struct type *t, FILE *fp,
                                      const void *_data)
{
    const uint32_t *data = _data;

    return fprintf(fp, "dynamic(%u bytes, offset %#x)", *data >> 16, *data & 0xffff);
}

struct type t_tracepoint_data_loc = {
    .ttype = T_TYPEDEF,
    .tdef = {
        .name = ":__data_loc",
        .type = &t_u32,
    },
    .fprint = tracepoint_data_loc_fprint,
};

static int tracepoint_dyn_ir_post(__attribute__((unused)) const struct func *func, struct node *n,
                                  struct ply_probe *pb)
{
    struct node *ctx, *arg;
    struct ir *ir = pb->ir;
    ctx = n->expr.args;
    arg = ctx->next;

    n->sym->irs.hint.stack = 1;
    ir_init_sym(ir, n->sym);

    ir_emit_bzero(ir, n->sym->irs.stack, (size_t)type_sizeof(n->sym->type));

    /* Load __data_loc to R2 and R4 */
    ir_emit_sym_to_reg(ir, BPF_REG_2, arg->sym);
    ir_emit_insn(ir, MOV, BPF_REG_4, BPF_REG_2);

    ir_emit_ldbp(ir, BPF_REG_1, n->sym->irs.stack);

    /* Actual length is in upper half of __data_loc, cap it to the
     * maximum allocated space. */
    ir_emit_insn(ir, ALU_IMM(BPF_RSH, 16), BPF_REG_2, 0);
    ir_emit_insn(ir, JMP_IMM(BPF_JLE, n->sym->irs.size, 1), BPF_REG_2, 0);
    ir_emit_insn(ir, MOV_IMM(n->sym->irs.size), BPF_REG_2, 0);

    /* Source address is ctx + the offset in the lower half of
     * __data_loc. */
    ir_emit_sym_to_reg(ir, BPF_REG_3, ctx->sym);
    ir_emit_insn(ir, ALU_IMM(BPF_AND, 0xffff), BPF_REG_4, 0);
    ir_emit_insn(ir, ALU64(BPF_ADD), BPF_REG_3, BPF_REG_4);

    ir_emit_insn(ir, CALL(BPF_FUNC_probe_read_kernel), 0, 0);
    return 0;
}

static int tracepoint_dyn_rewrite(__attribute__((unused)) const struct func *func, struct node *n,
                                  __attribute__((unused)) struct ply_probe *pb)
{
    struct node *arg = n->expr.args;
    if (arg == NULL) {
        PLUGIN_ERROR("%s: '%s' requires a dynamic data pointer (__data_loc) argument.",
                     STRNODELOC(n), STRNODE(n));
        return -EINVAL;
    }

    if (node_is(arg, "ctx"))
        return 0;

    struct node *ctx = node_expr(&n->loc, "ctx", NULL);
    ctx->up = arg->up;

    ctx->next = arg;
    arg->prev = ctx;
    n->expr.args = ctx;
    return 0;
}

static int tracepoint_dyn_type_infer(__attribute__((unused)) const struct func *func,
                                     struct node *n, struct ply_probe *pb)
{
    size_t sz = pb->ply->string_size;

    if (n->sym->type)
        return 0;

    struct node *ctx = n->expr.args;
    if (!node_is(ctx, "ctx"))
        return 0;

    struct node *arg = ctx->next;
    struct node *len = arg->next;

    if (!(arg->sym->type && (!len || len->sym->type)))
        return 0;

    if (arg->sym->type != &t_tracepoint_data_loc) {
        PLUGIN_ERROR("%s: expected a dynamic data pointer (__data_loc), but '%s' is of type '%s.'",
                     STRNODELOC(n), STRNODE(arg), STRTYPE(arg->sym->type));
        return -EINVAL;
    }

    if (len) {
        if (len->ntype != N_NUM) {
            PLUGIN_ERROR("%s: length must be a constant, but '%s' is of type '%s'.",
                         STRNODELOC(n), STRNODE(len), STRTYPE(len->sym->type));
            return -EINVAL;
        }

        sz = (size_t)len->num.u64;
        if (sz > MAX_BPF_STACK) {
            PLUGIN_ERROR("%s: length is larger than the maximum allowed stack size (%d).",
                         STRNODELOC(n), MAX_BPF_STACK);
            return -EINVAL;
        }
    }

    n->sym->type = type_array_of(&t_char, sz);
    return 0;
}

static struct func tracepoint_dyn_func = {
    .name = "dyn",
    .type = &t_vargs_func,
    .type_infer = tracepoint_dyn_type_infer,
    .rewrite = tracepoint_dyn_rewrite,
    .ir_post = tracepoint_dyn_ir_post,
};

static int tracepoint_data_ir_post(__attribute__((unused)) const struct func *func, struct node *n,
                                   __attribute__((unused)) struct ply_probe *pb)
{
    struct node *ctx = n->expr.args;

    n->sym->irs = ctx->sym->irs;
    return 0;
}

static int tracepoint_data_rewrite(__attribute__((unused)) const struct func *func, struct node *n,
                                   __attribute__((unused)) struct ply_probe *pb)
{
    node_expr_append(&n->loc, n, node_expr(&n->loc, "ctx", NULL));
    return 0;
}

static const struct func tracepoint_data_func = {
    /* This a template - the type will be specific to each
     * tracepoint and will be generated dynamically. */
    .name = "data",
    .static_ret = 1,
    .rewrite = tracepoint_data_rewrite,
    .ir_post = tracepoint_data_ir_post,
};

static int tracepoint_sym_alloc(struct ply_probe *pb, struct node *n)
{
    struct tracepoint *tp = pb->provider_data;
    const struct func *func = NULL;

    switch (n->ntype) {
    case N_EXPR:
        if (!strcmp(n->expr.func, "data")) {
            func = &tp->data_func;
            n->expr.ident = 1;
        } else if (!strcmp(n->expr.func, "dyn")) {
            func = &tracepoint_dyn_func;
        }

        break;
    default:
        break;
    }

    if (!func)
        return -ENOENT;

    int err = func_static_validate(func, n);
    if (err)
        return err;

    n->sym = sym_alloc(&pb->locals, n, func);
    if (!n->sym)
        return -ENOMEM;

    if (func->static_ret)
        n->sym->type = func_return_type(func);
    return 0;
}

static struct type *tracepoint_parse_type(const char *str, unsigned long size,
                      unsigned long sign)
{
    int explicit_sign = 1;

    if (!strncmp(str, "__data_loc ", sizeof("__data_loc")))
        return &t_tracepoint_data_loc;

    if (!strncmp(str, "signed ", sizeof("signed")))
        str += sizeof("signed");
    else if (!strncmp(str, "unsigned ", sizeof("unsigned")))
        str += sizeof("unsigned");
    else
        explicit_sign = 0;

    /* Find all basic scalars. */
    if (!strcmp(str, "char"))
        return explicit_sign ? (sign ? &t_schar : &t_uchar) : &t_char;
    else if (!strcmp(str, "short"))
        return explicit_sign ? (sign ? &t_sshort : &t_ushort) : &t_short;
    else if (!strcmp(str, "int"))
        return explicit_sign ? (sign ? &t_sint : &t_uint) : &t_int;
    else if (!strcmp(str, "long"))
        return explicit_sign ? (sign ? &t_slong : &t_ulong) : &t_long;
    else if (!strcmp(str, "long long"))
        return explicit_sign ? (sign ? &t_sllong : &t_ullong) : &t_llong;

    /* Fallback to {u,s}{8,16,32,64} for all other cases. */
    switch (size) {
    case 1:
        return sign ? &t_s8 : &t_u8;
    case 2:
        return sign ? &t_s16 : &t_u16;
    case 4:
        return sign ? &t_s32 : &t_u32;
    case 8:
        return sign ? &t_s64 : &t_u64;
    }

    /* TODO: We should probably mark pointers as such, rather than
     * treating it as a u32/u64. */
    return NULL;
}

static int tracepoint_parse_field(char *line, struct tfield *f, size_t *struct_size)
{
    unsigned long len = 0;
    char *save;

    char *type   = strtok_r(line, ";", &save);
    char *offs_s = strtok_r(NULL, ";", &save);
    char *size_s = strtok_r(NULL, ";", &save);
    char *sign_s = strtok_r(NULL, ";", &save);
    if (!(type && offs_s && size_s && sign_s))
        return -EINVAL;

    while (isspace((unsigned char)*type))
        type++;
    while (isspace((unsigned char)*offs_s))
        offs_s++;
    while (isspace((unsigned char)*size_s))
        size_s++;
    while (isspace((unsigned char)*sign_s))
        sign_s++;

    if ((strncmp(type, "field:", strlen("field:")) != 0) ||
        (strncmp(offs_s, "offset:", strlen("offset:")) != 0) ||
        (strncmp(size_s, "size:", strlen("size:")) != 0) ||
        (strncmp(sign_s, "signed:", strlen("signed:")) != 0))
        return -EINVAL;

    type   += strlen("field:");
    offs_s += strlen("offset:");
    size_s += strlen("size:");
    sign_s += strlen("signed:");

    unsigned long offs = strtoul(offs_s, NULL, 0);
    unsigned long size = strtoul(size_s, NULL, 0);
    unsigned long sign = strtoul(sign_s, NULL, 0);
    if ((offs == ULONG_MAX) || (size == ULONG_MAX) || (sign == ULONG_MAX))
        return -EINVAL;

    char *name = rindex(type, ' ');
    if (!name)
        return -EINVAL;
    *name++ = '\0';

    char *array = index(name, '[');
    if (array) {
        *array++ = '\0';
        len = strtoul(array, NULL, 0);
        if (len == ULONG_MAX)
            return -EINVAL;

        /* flexible arrays ([] or [0]) and lengths that are not numbers
         * can not be described, skip the field. */
        if (len == 0)
            return 1;

        size /= len;
    }

    /* PLUGIN_DEBUG("type:%s name:%s len:%lu offs:%lu size:%lu sign:%lu.", */
    /*    type, name, len, offs, size, sign); */

    struct type *t = tracepoint_parse_type(type, size, sign);
    if (!t)
        return -EINVAL;

    f->name = strdup(name);
    if (!f->name)
        return -ENOMEM;
    f->type = len ? type_array_of(t, len) : t;
    if (!f->type) {
        free(f->name);
        f->name = NULL;
        return -ENOMEM;
    }
    f->offset = offs;
    *struct_size = offs + type_sizeof(f->type);
    return 0;
}

static int tracepoint_parse(struct ply_probe *pb)
{
    struct tracepoint *tp = pb->provider_data;
    struct type *t = tp->data_func.type->ptr.type;
    char *line = NULL;
    size_t len = 0;
    int n = 0;

    FILE *fmt = fopenf("r", "%s/format", tp->path);
    if (!fmt)
        return -ENOENT;

    while (getline(&line, &len, fmt) >= 0) {
        if (!strstr(line, "field:"))
            continue;

        struct tfield *fields = realloc(t->sou.fields, sizeof(*t->sou.fields) * (n + 1));
        if (fields == NULL) {
            free(line);
            fclose(fmt);
            for (int i = 0; i < n; i++)
                free(t->sou.fields[i].name);
            free(t->sou.fields);
            t->sou.fields = NULL;
            return -ENOMEM;
        }
        t->sou.fields = fields;
        n++;

        int err = tracepoint_parse_field(line, &t->sou.fields[n - 1], &t->sou.size);
        if (err < 0) {
            free(line);
            fclose(fmt);
            for (int i = 0; i < (n - 1); i++)
                free(t->sou.fields[i].name);
            free(t->sou.fields);
            t->sou.fields = NULL;
            return err;
        }

        if (err > 0)
            n--;
    }

    free(line);
    fclose(fmt);

    struct tfield *fields = realloc(t->sou.fields, sizeof(*t->sou.fields) * (n + 1));
    if (fields == NULL) {
        for (int i = 0; i < n; i++)
            free(t->sou.fields[i].name);
        free(t->sou.fields);
        t->sou.fields = NULL;
        return -ENOMEM;
    }
    t->sou.fields = fields;
    t->sou.fields[n] = (struct tfield) { .name = NULL, .type = NULL };
    return 0;
}

static int tracepoint_attach(struct ply_probe *pb)
{
    struct tracepoint *tp = pb->provider_data;

    tp->evfd = perf_event_attach(pb, tp->path, 0);
    if (tp->evfd < 0) {
        PLUGIN_ERROR("%s: Unable to attach tracepoint: %s.",
           pb->probe, strerror(errno));
        int err = tp->evfd;
        tp->evfd = -1;
        return err;
    }

    return 0;
}

static int tracepoint_detach(struct ply_probe *pb)
{
    struct tracepoint *tp = pb->provider_data;
    if (tp == NULL)
        return 0;

    if (tp->evfd >= 0) {
        if (tp->evfd == pb->ply->group_fd)
            pb->ply->group_fd = -1;
        close(tp->evfd);
        tp->evfd = -1;
    }

    if (tp->data_func.type != NULL) {
        struct type *t = tp->data_func.type->ptr.type;
        if (t != NULL) {
            if (t->sou.fields != NULL) {
                tfields_foreach(f, t->sou.fields) {
                    free(f->name);
                }
                free(t->sou.fields);
            }
            free(t);
        }
        free(tp->data_func.type);
    }

    free(tp->path);
    free(tp);
    pb->provider_data = NULL;
    return 0;
}

static int tracepoint_probe(struct ply_probe *pb)
{
    struct tracepoint *tp = xcalloc(1, sizeof(*tp));
    tp->evfd = -1;
    pb->provider_data = tp;

    const char *name = strchr(pb->probe, ':');
    assert(name);
    name++;

    size_t pathsz = 0;
    FILE *fp = open_memstream(&tp->path, &pathsz);
    if (fp == NULL) {
        free(tp);
        pb->provider_data = NULL;
        return -ENOMEM;
    }
    fprintf(fp, "%sevents/%s", tracepath(), name);
    fclose(fp);
    if (tp->path == NULL) {
        free(tp);
        pb->provider_data = NULL;
        return -ENOMEM;
    }

    tp->data_func = tracepoint_data_func;

    struct type *data_t  = xcalloc(1, sizeof(*data_t));
    *data_t = (struct type) {
        .ttype = T_STRUCT,
        .sou = { .name = "data" },
    };

    struct type *datap_t = xcalloc(1, sizeof(*datap_t));
    *datap_t = (struct type) {
        .ttype = T_POINTER,
        .ptr = { .type = data_t, .bpf = 1 },
    };

    tp->data_func.type = datap_t;

    int err = tracepoint_parse(pb);
    if (err) {
        PLUGIN_ERROR("%s: Unable to parse tracepoint at %s.", pb->probe, tp->path);
        goto err_free;
    }
    return 0;

err_free:

    free(tp->data_func.type->ptr.type);
    free(tp->data_func.type);
    free(tp->path);
    free(tp);
    pb->provider_data = NULL;
    return err;
}

struct provider tracepoint = {
    .name      = "tracepoint",
    .prog_type = BPF_PROG_TYPE_TRACEPOINT,
    .sym_alloc = tracepoint_sym_alloc,
    .probe     = tracepoint_probe,
    .attach    = tracepoint_attach,
    .detach    = tracepoint_detach,
};
