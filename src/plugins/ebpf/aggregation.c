// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) Tobias Waldekranz
// SPDX-FileContributor: Tobias Waldekranz <tobias at waldekranz.com>

// From https://github.com/wkz/ply

#pragma GCC diagnostic ignored "-Wunused-result"

#define _GNU_SOURCE 
#include <stdio.h>
#include <assert.h>
#include <errno.h>

#include "ply.h"
#include "internal.h"
#include "built-in.h"

static int count_ir_post(__attribute__((unused)) const struct func *func, struct node *n,
                         struct ply_probe *pb)
{
    struct node *mapop = n->up->expr.args;

    ir_emit_sym_to_reg(pb->ir, BPF_REG_0, mapop->sym);
    ir_emit_insn(pb->ir, ALU_IMM(BPF_ADD, 1), BPF_REG_0, 0);
    ir_emit_reg_to_sym(pb->ir, mapop->sym, BPF_REG_0);
    return 0;
}

struct type t_count_func = {
    .ttype = T_FUNC,
    .func = { .type = &t_ulong },
};

static struct func count_func = {
    .name = "count",
    .type = &t_count_func,
    .static_ret = 1,
    .ir_post = count_ir_post,
};


static int sum_ir_post(__attribute__((unused)) const struct func *func, struct node *n,
                       struct ply_probe *pb)
{
    struct node *mapop = n->up->expr.args;
    struct node *arg = n->expr.args;

    ir_emit_sym_to_reg(pb->ir, BPF_REG_0, mapop->sym);
    ir_emit_sym_to_reg(pb->ir, BPF_REG_1, arg->sym);
    ir_emit_insn(pb->ir, ALU64(BPF_ADD), BPF_REG_0, BPF_REG_1);
    ir_emit_reg_to_sym(pb->ir, mapop->sym, BPF_REG_0);
    return 0;
}

static int sum_type_infer(__attribute__((unused)) const struct func *func, struct node *n,
                          __attribute__((unused)) struct ply_probe *pb)
{
    struct node *arg = n->expr.args;

    if (n->sym->type || !arg->sym->type)
        return 0;

    struct type *t = type_base(arg->sym->type);
    if (t->ttype != T_SCALAR) {
        PLUGIN_ERROR("%s: can't sum non-scalar value %s (type '%s').",
                     STRNODELOC(n), STRNODE(arg), STRTYPE(arg->sym->type));
        return -EINVAL;
    }

    n->sym->type = &t_ulong;
    return 0;
}

static struct func sum_func = {
    .name = "sum",
    .type = &t_unary_func,
    .type_infer = sum_type_infer,
    .ir_post = sum_ir_post,
};

static uint64_t __quantize_total(struct type *t, const unsigned int *bucket)
{
    int i, len = type_base(t)->array.len;

    uint64_t total = 0;
    for (i = 0, total = 0; i < len; i++)
        total += bucket[i];

    return total;
}

static void __quantize_fprint_hist_unicode(FILE *fp, unsigned int count, uint64_t total)
{
    static const unsigned char bar_open[] = { 0xe2, 0x94, 0xa4 };
    static const unsigned char bar_close[] = { 0xe2, 0x94, 0x82 };

    int w = (((float)count / (float)total) * 256.0) + 0.5;
    int space = 32 - ((w +  7) >> 3);
    unsigned char block[] = { 0xe2, 0x96, 0x88 };

    fwrite(bar_open, sizeof(bar_open), 1, fp);

    for (; w > 8; w -= 8)
        fwrite(block, sizeof(block), 1, fp);

    if (w) {
        block[2] += 8 - w;
        fwrite(block, sizeof(block), 1, fp);
    }

    fprintf(fp, "%*s", space, "");
    fwrite(bar_close, sizeof(bar_close), 1, fp);
}

static int __quantize_fprint_value(FILE *fp, unsigned int count, uint64_t total)
{
    fprintf(fp, "\t%8u ", count);
    __quantize_fprint_hist_unicode(fp, count, total);
    fputc('\n', fp);
    return 0;
}

static int __quantize_normalize(int log2, char const **suffix)
{
    static const char *s[] = { NULL, "k", "M", "G", "T", "P", "Z" };

    if (!log2) {
        *suffix = s[0];
        return 0;
    }

    int i;
    for (i = 0; log2 >= 10; i++, log2 -= 10);

    *suffix = s[i];
    return (1 << log2);
}

static int __quantize_fprint_bucket_ext(struct type *t, FILE *fp, int i)
{
    struct type *arg_type = t->priv;

    int64_t slo = i ? (1LL  << i) : 0;
    int64_t ulo = i ? (1ULL << i) : 0;

    uint64_t shi = (1LL  << (i + 1)) - 1;
    uint64_t uhi = (1ULL << (i + 1)) - 1;

    fputs("\t[", fp);
    if (type_base(arg_type)->scalar.unsignd)
        type_fprint(arg_type, fp, &ulo);
    else
        type_fprint(arg_type, fp, &slo);

    fputs(", ", fp);
    if (type_base(arg_type)->scalar.unsignd)
        type_fprint(arg_type, fp, &uhi);
    else
        type_fprint(arg_type, fp, &shi);

    fputs("]", fp);
    return 0;
}

static int __quantize_fprint_bucket(struct type *t, FILE *fp, int i)
{
    struct type *arg_type = t->priv;
    const char *ls, *hs;

    if (arg_type->fprint_log2)
        return __quantize_fprint_bucket_ext(t, fp, i);

    int lo = __quantize_normalize(i    , &ls);
    int hi = __quantize_normalize(i + 1, &hs);

    /* closed interval for values < 1k, else open ended */
    if (!hs)
        fprintf(fp, "\t[%4d, %4d]", lo, hi - 1);
    else
        fprintf(fp, "\t[%*d%s, %*d%s)",
            ls ? 3 : 4, lo, ls ? ls : "",
            hs ? 3 : 4, hi, hs ? hs : "");

    return 0;
}

static int quantize_fprint(struct type *t, FILE *fp, const void *data)
{
    const unsigned int *bucket = data;
    struct type *arg_type = t->priv;
    uint64_t total = __quantize_total(t, bucket);
    int gap, i;

    fputc('\n', fp);

    int len = type_base(t)->array.len;

    /* signed argument => last bucket holds count of negative
     * values and should thus be listed first. */
    if (!type_base(arg_type)->scalar.unsignd) {
        len--;

        if (bucket[len]) {
            fputs("\t         < 0", fp);
            __quantize_fprint_value(fp, bucket[len], total);
            if (!bucket[0])
                fputs("\t...\n", fp);
        }
    }

    for (i = 0, gap = 0; i < len; i++) {
        if (bucket[i]) {
            if (gap) {
                if (gap != i)
                    fputs("\t...\n", fp);
                gap = 0;
            }

            __quantize_fprint_bucket(t, fp, i);
            __quantize_fprint_value(fp, bucket[i], total);
        } else {
            gap++;
        }
    }

    return 0;
}

static int quantize_ir_post(__attribute__((unused)) const struct func *func, struct node *n,
                            struct ply_probe *pb)
{
    struct node *mapop = n->up->expr.args;
    struct node *arg = n->expr.args;
    struct type *atype = type_base(n->sym->type)->array.type;
    size_t bucketsz = type_sizeof(atype);

    /* r0: bucket number
       r1: arg
       r2: arg copy, for 64-bit log2 operation
     */
    ir_emit_insn(pb->ir, MOV_IMM(0), BPF_REG_0, 0);

    ir_emit_sym_to_reg(pb->ir, BPF_REG_1, arg->sym);
    if (type_sizeof(type_return(arg->sym->type)) > 4) {
        ir_emit_insn(pb->ir, MOV64, BPF_REG_2, BPF_REG_1);
        ir_emit_insn(pb->ir, ALU64_IMM(BPF_RSH, 32), BPF_REG_2, 0);
        ir_emit_insn(pb->ir, JMP_IMM(BPF_JEQ, 0, 2), BPF_REG_2, 0);
        ir_emit_insn(pb->ir, ALU_IMM(BPF_ADD, 32), BPF_REG_0, 0);
        ir_emit_insn(pb->ir, MOV64, BPF_REG_1, BPF_REG_2);
    }

    for (int i = 16; i; i >>= 1) {
        ir_emit_insn(pb->ir, JMP_IMM(BPF_JLE, ((1 << i) - 1), 2), BPF_REG_1, 0);
        ir_emit_insn(pb->ir, ALU_IMM(BPF_ADD, i), BPF_REG_0, 0);
        ir_emit_insn(pb->ir, ALU64_IMM(BPF_RSH, i), BPF_REG_1, 0);
    }

    /* bucket in r0, convert it to an offset in the array */
    switch (bucketsz) {
    case 8:
        ir_emit_insn(pb->ir, ALU_IMM(BPF_LSH, 3), BPF_REG_0, 0);
        break;
    case 4:
        ir_emit_insn(pb->ir, ALU_IMM(BPF_LSH, 2), BPF_REG_0, 0);
        break;
    default:
        PLUGIN_ERROR("%s: unsupported bucket size %zu.", STRNODELOC(n), bucketsz);
        return -EINVAL;
    }

    ir_emit_ldbp(pb->ir, BPF_REG_1, mapop->sym->irs.stack);
    ir_emit_insn(pb->ir, ALU64(BPF_ADD), BPF_REG_1, BPF_REG_0);

    ir_emit_insn(pb->ir, MOV_IMM(1), BPF_REG_0, 0);
    ir_emit_insn(pb->ir, ST_XADD(bpf_width(bucketsz), 0), BPF_REG_1, BPF_REG_0);
    return 0;
    /* return map_ir_update(mapop, pb); */
}

static int quantize_type_infer(__attribute__((unused)) const struct func *func, struct node *n,
                               __attribute__((unused)) struct ply_probe *pb)
{
    struct node *arg = n->expr.args;

    if (n->sym->type || !arg->sym->type)
        return 0;

    struct type *t = type_base(arg->sym->type);
    if (t->ttype != T_SCALAR) {
        PLUGIN_ERROR("%s, can't quantize non-scalar value %s (type '%s').",
                     STRNODELOC(n), STRNODE(arg), STRTYPE(arg->sym->type));
        return -EINVAL;    
    }

    struct type *array = type_array_of(&t_uint, type_sizeof(t) * 8);

    /* The typedef carries the type of the argument in 'priv': it can only be
     * shared by the aggregations of arguments with the same type. */
    char *type_name;
    if (asprintf(&type_name, "quantize_%p_t", (void *)arg->sym->type) < 0)
        return -ENOMEM;

    n->sym->type = type_typedef(array, type_name);
    free(type_name);

    /* having access to the argument type lets us do (at least)
     * two things: (1) know whether the argument was signed or not
     * and thus, by extension, know how to interpret the top-most
     * bucket. (2) allow range output to be customized,
     * e.g. [256ms - 512ms] instead of [256G - 512G] and then
     * having to figure out what a giga-nanosecond is. */
    n->sym->type->priv = arg->sym->type;
    n->sym->type->fprint = quantize_fprint;
    return 0;
}

static struct func quantize_func = {
    .name = "quantize",
    .type = &t_unary_func,
    .type_infer = quantize_type_infer,
    .ir_post = quantize_ir_post,
};

void aggregation_init(void)
{
    built_in_register(&count_func);
    built_in_register(&sum_func);
    built_in_register(&quantize_func);
}
