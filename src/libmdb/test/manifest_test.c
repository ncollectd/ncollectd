// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/manifest.h"
#include "libmdb/test/io_mem.h"
#include "libtest/testing.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The MANIFEST of the example of the format: its CRC is the one that
 * fase-4/reference.py calculates, without this code. */
static const char reference[] = "ncmdb 1\n"
                                "uuid 6f1c2a90-5b7e-4d11-9a3c-0e8d4f2b7a15\n"
                                "created 1798000000000\n"
                                "partition 86400000\n"
                                "next_seq 00000089\n"
                                "id_reserve 15073280\n"
                                "wal 00000088\n"
                                "catalog 00000007 13689912\n"
                                "data 20261222 2 00000039 00000081 0000 4698120331 9a41c07e\n"
                                "data 20261222 2 00000039 00000081 0001 4701466208 c2f0517d\n"
                                "data 20261223 1 00000081 00000086 0000 557811902 03fd9b10\n"
                                "data 20261223 0 00000087 00000087 0000 80063571 6b20d9f4\n"
                                "crc32c 44d1aea6\n";

static const uint8_t reference_uuid[MANIFEST_UUID_SIZE] = {0x6f, 0x1c, 0x2a, 0x90, 0x5b, 0x7e,
                                                           0x4d, 0x11, 0x9a, 0x3c, 0x0e, 0x8d,
                                                           0x4f, 0x2b, 0x7a, 0x15};

static const mdb_manifest_data_t reference_data[] = {
    {20261222, 2, 57, 129, 0, 4698120331ULL, 0x9a41c07e},
    {20261222, 2, 57, 129, 1, 4701466208ULL, 0xc2f0517d},
    {20261223, 1, 129, 134, 0, 557811902, 0x03fd9b10},
    {20261223, 0, 135, 135, 0, 80063571, 0x6b20d9f4},
};

/* The MANIFEST of the example, with its files added in another order. */
static int reference_manifest(mdb_manifest_t *manifest)
{
    memset(manifest, 0, sizeof(*manifest));
    memcpy(manifest->uuid, reference_uuid, sizeof(reference_uuid));
    manifest->created = 1798000000000ULL;
    manifest->partition = MANIFEST_DAY;
    manifest->next_seq = 137;
    manifest->id_reserve = 15073280;
    manifest->wal = 136;
    manifest->catalog = 7;
    manifest->catalog_size = 13689912;

    static const size_t order[] = {3, 0, 2, 1};
    for (size_t i = 0; i < 4; i++) {
        int status = mdb_manifest_data_add(manifest, &reference_data[order[i]]);
        if (status != 0)
            return status;
    }

    return 0;
}

static bool manifest_equal(const mdb_manifest_t *a, const mdb_manifest_t *b)
{
    if ((memcmp(a->uuid, b->uuid, sizeof(a->uuid)) != 0) || (a->created != b->created) ||
        (a->partition != b->partition) || (a->next_seq != b->next_seq) ||
        (a->id_reserve != b->id_reserve) || (a->wal != b->wal) || (a->catalog != b->catalog) ||
        (a->catalog_size != b->catalog_size) || (a->data_num != b->data_num))
        return false;

    for (size_t i = 0; i < a->data_num; i++) {
        const mdb_manifest_data_t *da = &a->data[i];
        const mdb_manifest_data_t *db = &b->data[i];
        if ((da->partition != db->partition) || (da->level != db->level) ||
            (da->seq_min != db->seq_min) || (da->seq_max != db->seq_max) ||
            (da->chunk != db->chunk) || (da->size != db->size) ||
            (da->footer_crc != db->footer_crc))
            return false;
    }

    return true;
}

/* The text that is written is the one of the format, and it is read */
DEF_TEST(reference)
{
    mdb_manifest_t manifest;
    EXPECT_EQ_INT(0, reference_manifest(&manifest));
    EXPECT_EQ_INT(4, manifest.data_num);

    char *text = NULL;
    size_t size = 0;
    EXPECT_EQ_INT(0, mdb_manifest_encode(&manifest, &text, &size));
    OK(text != NULL);
    EXPECT_EQ_INT(strlen(reference), size);
    OK(memcmp(text, reference, size) == 0);
    if (memcmp(text, reference, size) != 0)
        printf("%.*s", (int)size, text);
    free(text);

    mdb_manifest_t read = {0};
    EXPECT_EQ_INT(0, mdb_manifest_decode(reference, strlen(reference), &read));
    OK(manifest_equal(&manifest, &read));
    for (size_t i = 0; i < 4; i++)
        OK1(read.data[i].footer_crc == reference_data[i].footer_crc, "the order of the files");

    mdb_manifest_t copy = {0};
    EXPECT_EQ_INT(0, mdb_manifest_copy(&copy, &read));
    OK(manifest_equal(&copy, &read));
    OK(copy.data != read.data);

    char uuid[40];
    mdb_manifest_uuid_str(read.uuid, uuid);
    EXPECT_EQ_STR("6f1c2a90-5b7e-4d11-9a3c-0e8d4f2b7a15", uuid);

    char path[128];
    EXPECT_EQ_INT(0, mdb_manifest_data_path("/var/db", &read.data[0], path, sizeof(path)));
    EXPECT_EQ_STR("/var/db/data/20261222/L2-00000039-00000081-0000.dat", path);
    EXPECT_EQ_INT(0, mdb_manifest_data_path("db", &read.data[3], path, sizeof(path)));
    EXPECT_EQ_STR("db/data/20261223/L0-00000087-00000087-0000.dat", path);
    EXPECT_EQ_INT(ENAMETOOLONG, mdb_manifest_data_path("db", &read.data[3], path, 20));
    /* the biggest numbers: all the digits that they need, in hexadecimal */
    mdb_manifest_data_t big = {.partition = 20261223, .level = 1, .seq_min = 0x1ff,
                               .seq_max = UINT64_MAX, .chunk = UINT16_MAX};
    EXPECT_EQ_INT(0, mdb_manifest_data_path("db", &big, path, sizeof(path)));
    EXPECT_EQ_STR("db/data/20261223/L1-000001ff-ffffffffffffffff-ffff.dat", path);
    big.chunk = 26;
    EXPECT_EQ_INT(0, mdb_manifest_data_path("db", &big, path, sizeof(path)));
    EXPECT_EQ_STR("db/data/20261223/L1-000001ff-ffffffffffffffff-001a.dat", path);

    /* the list of files */
    EXPECT_EQ_INT(EEXIST, mdb_manifest_data_add(&read, &reference_data[2]));
    EXPECT_EQ_INT(0, mdb_manifest_data_remove(&read, &reference_data[2]));
    EXPECT_EQ_INT(ENOENT, mdb_manifest_data_remove(&read, &reference_data[2]));
    EXPECT_EQ_INT(3, read.data_num);
    OK(!manifest_equal(&copy, &read));
    EXPECT_EQ_INT(0, mdb_manifest_data_add(&read, &reference_data[2]));
    OK(manifest_equal(&copy, &read));
    for (size_t i = 0; i < 4; i++)
        EXPECT_EQ_INT(0, mdb_manifest_data_remove(&read, &reference_data[i]));
    EXPECT_EQ_INT(0, read.data_num);

    /* without files */
    EXPECT_EQ_INT(0, mdb_manifest_encode(&read, &text, &size));
    mdb_manifest_t empty = {0};
    EXPECT_EQ_INT(0, mdb_manifest_decode(text, size, &empty));
    OK(manifest_equal(&read, &empty));
    EXPECT_EQ_INT(0, empty.data_num);
    free(text);

    mdb_manifest_reset(&empty);
    mdb_manifest_reset(&copy);
    mdb_manifest_reset(&read);
    mdb_manifest_reset(&manifest);
    mdb_manifest_reset(&manifest);
    mdb_manifest_reset(NULL);

    return 0;
}

/* What is not a MANIFEST */
DEF_TEST(invalid)
{
    size_t size = strlen(reference);
    char *text = malloc(size + 64);
    OK(text != NULL);
    mdb_manifest_t manifest = {0};

    EXPECT_EQ_INT(EINVAL, mdb_manifest_decode(NULL, 0, &manifest));
    EXPECT_EQ_INT(EINVAL, mdb_manifest_decode(reference, size, NULL));
    EXPECT_EQ_INT(EBADMSG, mdb_manifest_decode("", 0, &manifest));

    /* every bit of the text: none is read as a MANIFEST */
    int read = 0;
    for (size_t i = 0; i < size; i++) {
        for (unsigned int bit = 0; bit < 8; bit++) {
            memcpy(text, reference, size);
            text[i] = (char)(text[i] ^ (1 << bit));
            if (mdb_manifest_decode(text, size, &manifest) == 0) {
                printf("the bit %u of the byte %zu is not seen\n", bit, i);
                mdb_manifest_reset(&manifest);
                read++;
            }
        }
    }
    EXPECT_EQ_INT(0, read);

    /* cut in any byte, and with bytes after its end */
    for (size_t i = 0; i < size; i++) {
        if (mdb_manifest_decode(reference, i, &manifest) == 0)
            read++;
    }
    EXPECT_EQ_INT(0, read);
    memcpy(text, reference, size);
    memcpy(text + size, "\n", 2);
    EXPECT_EQ_INT(EBADMSG, mdb_manifest_decode(text, size + 1, &manifest));
    static const char after[] = "data 20261224 0 00000088 00000088 0000 5 00000000\n";
    memcpy(text + size, after, sizeof(after));
    EXPECT_EQ_INT(EBADMSG, mdb_manifest_decode(text, size + sizeof(after) - 1, &manifest));

    /* A version that is not known: its CRC is not looked at */
    memcpy(text, reference, size);
    text[6] = '2';
    EXPECT_EQ_INT(ENOTSUP, mdb_manifest_decode(text, size, &manifest));
    text[6] = '0';
    EXPECT_EQ_INT(EBADMSG, mdb_manifest_decode(text, size, &manifest));
    free(text);

    /* What cannot be written, and what is written and not read: the text
     * has its CRC */
    static const struct {
        const char *what;
        uint64_t partition;
        mdb_manifest_data_t data;
    } bad[] = {
        {"a partition that is not days", 3600000, {20261222, 0, 1, 1, 0, 100, 0}},
        {"no partition", 0, {20261222, 0, 1, 1, 0, 100, 0}},
        {"a month that does not exist", MANIFEST_DAY, {20261322, 0, 1, 1, 0, 100, 0}},
        {"a day that does not exist", MANIFEST_DAY, {20260230, 0, 1, 1, 0, 100, 0}},
        {"a year before the times", MANIFEST_DAY, {19691231, 0, 1, 1, 0, 100, 0}},
        {"a level that does not exist", MANIFEST_DAY, {20261222, 3, 1, 1, 0, 100, 0}},
        {"sequences that are not in order", MANIFEST_DAY, {20261222, 0, 2, 1, 0, 100, 0}},
        {"a file without bytes", MANIFEST_DAY, {20261222, 0, 1, 1, 0, 0, 0}},
    };
    for (size_t i = 0; i < (sizeof(bad) / sizeof(bad[0])); i++) {
        mdb_manifest_t invalid = {.partition = bad[i].partition, .catalog = 1, .catalog_size = 40};
        OK1(mdb_manifest_data_add(&invalid, &bad[i].data) == 0, "mdb_manifest_data_add");
        size_t text_size = 0;
        OK1(mdb_manifest_encode(&invalid, &text, &text_size) == EINVAL, bad[i].what);
        OK1(text == NULL, "no text");
        mdb_manifest_reset(&invalid);
    }

    /* the days that are valid */
    mdb_manifest_t valid = {.partition = 7 * MANIFEST_DAY, .catalog = 1, .catalog_size = 40};
    mdb_manifest_data_t first_day = {19700101, 0, 1, 1, 0, 100, 0};
    mdb_manifest_data_t leap_day = {20280229, 2, 1, UINT64_MAX, UINT16_MAX, UINT64_MAX, UINT32_MAX};
    EXPECT_EQ_INT(0, mdb_manifest_data_add(&valid, &leap_day));
    EXPECT_EQ_INT(0, mdb_manifest_data_add(&valid, &first_day));
    valid.created = UINT64_MAX;
    valid.id_reserve = UINT64_MAX;
    valid.catalog = 123456789012ULL;
    size_t text_size = 0;
    EXPECT_EQ_INT(0, mdb_manifest_encode(&valid, &text, &text_size));
    /* the numbers of the names of the files, as they are in them */
    OK(strstr(text, "catalog 1cbe991a14 40\n") != NULL);
    OK(strstr(text, "data 20280229 2 00000001 ffffffffffffffff ffff 18446744073709551615 "
                    "ffffffff\n") != NULL);
    mdb_manifest_t read_valid = {0};
    EXPECT_EQ_INT(0, mdb_manifest_decode(text, text_size, &read_valid));
    OK(manifest_equal(&valid, &read_valid));
    free(text);
    mdb_manifest_reset(&read_valid);
    mdb_manifest_reset(&valid);

    EXPECT_EQ_INT(EINVAL, mdb_manifest_encode(NULL, &text, &text_size));
    EXPECT_EQ_INT(EINVAL, mdb_manifest_data_add(NULL, &first_day));
    EXPECT_EQ_INT(EINVAL, mdb_manifest_data_remove(NULL, &first_day));

    return 0;
}

/* The days of the partitions */
DEF_TEST(days)
{
    EXPECT_EQ_UINT64(19700101, mdb_manifest_partition_day(0));
    EXPECT_EQ_UINT64(19700101, mdb_manifest_partition_day(MANIFEST_DAY - 1));
    EXPECT_EQ_UINT64(19700102, mdb_manifest_partition_day(MANIFEST_DAY));
    EXPECT_EQ_UINT64(20261231, mdb_manifest_partition_day(1798675200000ULL));
    EXPECT_EQ_UINT64(20261231, mdb_manifest_partition_day(1798675200000ULL + MANIFEST_DAY - 1));
    EXPECT_EQ_UINT64(20270101, mdb_manifest_partition_day(1798675200000ULL + MANIFEST_DAY));
    EXPECT_EQ_UINT64(20000229, mdb_manifest_partition_day(951782400000ULL));
    EXPECT_EQ_UINT64(20380119, mdb_manifest_partition_day(2147483647000ULL));
    EXPECT_EQ_UINT64(99991231, mdb_manifest_partition_day(253402300799999ULL));
    EXPECT_EQ_UINT64(0, mdb_manifest_partition_day(253402300800000ULL));
    EXPECT_EQ_UINT64(0, mdb_manifest_partition_day(UINT64_MAX));

    EXPECT_EQ_UINT64(0, mdb_manifest_partition_start(19700101));
    EXPECT_EQ_UINT64(MANIFEST_DAY, mdb_manifest_partition_start(19700102));
    EXPECT_EQ_UINT64(1798675200000ULL, mdb_manifest_partition_start(20261231));
    EXPECT_EQ_UINT64(951782400000ULL, mdb_manifest_partition_start(20000229));
    EXPECT_EQ_UINT64(0, mdb_manifest_partition_start(21000229));
    EXPECT_EQ_UINT64(0, mdb_manifest_partition_start(20260431));
    EXPECT_EQ_UINT64(0, mdb_manifest_partition_start(20260010));
    EXPECT_EQ_UINT64(0, mdb_manifest_partition_start(20260100));
    EXPECT_EQ_UINT64(0, mdb_manifest_partition_start(19691231));
    EXPECT_EQ_UINT64(0, mdb_manifest_partition_start(0));
    EXPECT_EQ_UINT64(0, mdb_manifest_partition_start(UINT32_MAX));

    /* every day of four hundred years: the day after the one before */
    int fails = 0;
    uint32_t prev = 0;
    for (uint64_t days = 0; days < 146097; days++) {
        uint32_t day = mdb_manifest_partition_day(days * MANIFEST_DAY + 12345);
        if ((day <= prev) || (mdb_manifest_partition_start(day) != (days * MANIFEST_DAY)))
            fails++;
        prev = day;
    }
    EXPECT_EQ_INT(0, fails);
    EXPECT_EQ_UINT64(23691231, prev);

    return 0;
}

static const char *read_status(mdb_io_t *io, mdb_manifest_t *manifest)
{
    static char buf[64];

    mdb_manifest_reset(manifest);
    int status = mdb_manifest_read(io, "db", manifest);
    if (status != 0) {
        snprintf(buf, sizeof(buf), "error %d", status);
        return buf;
    }

    snprintf(buf, sizeof(buf), "next_seq %" PRIu64, manifest->next_seq);

    return buf;
}

static size_t tmp_entries(mdb_io_t *io)
{
    mdb_io_list_t list = {0};
    size_t num = SIZE_MAX;

    if (mdb_io_list(io, "db/tmp", &list) == 0)
        num = list.num;
    mdb_io_list_free(&list);

    return num;
}

/* A database with a MANIFEST that is durable: the one of the example */
static mdb_io_t *database(mdb_manifest_t *manifest)
{
    mdb_io_t *io = mdb_io_mem_new();
    if (io == NULL)
        return NULL;

    if ((reference_manifest(manifest) != 0) || (mdb_io_mkdir(io, "db") != 0) ||
        (mdb_io_mkdir(io, "db/tmp") != 0) || (mdb_io_sync_dir(io, "/") != 0) ||
        (mdb_io_sync_dir(io, "db") != 0) || (mdb_manifest_write(io, "db", manifest) != 0)) {
        mdb_io_mem_free(io);
        return NULL;
    }

    return io;
}

/* The MANIFEST of a database is written and read */
DEF_TEST(files)
{
    mdb_manifest_t manifest;
    mdb_manifest_t read = {0};

    mdb_io_t *io = mdb_io_mem_new();
    OK(io != NULL);
    EXPECT_EQ_INT(0, reference_manifest(&manifest));

    /* there is no database, and it has no MANIFEST */
    EXPECT_EQ_INT(ENOENT, mdb_manifest_read(io, "db", &read));
    EXPECT_EQ_INT(ENOENT, mdb_manifest_write(io, "db", &manifest));
    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "db"));
    EXPECT_EQ_INT(ENOENT, mdb_manifest_read(io, "db", &read));
    EXPECT_EQ_INT(ENOENT, mdb_manifest_write(io, "db", &manifest));
    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "db/tmp"));
    EXPECT_EQ_INT(ENOENT, mdb_manifest_read(io, "db", &read));
    EXPECT_EQ_INT(EINVAL, mdb_manifest_read(NULL, "db", &read));
    EXPECT_EQ_INT(EINVAL, mdb_manifest_write(io, NULL, &manifest));

    EXPECT_EQ_INT(0, mdb_manifest_write(io, "db", &manifest));
    EXPECT_EQ_INT(0, tmp_entries(io));
    EXPECT_EQ_INT(0, mdb_manifest_read(io, "db", &read));
    OK(manifest_equal(&manifest, &read));

    /* the bytes of the file are the text */
    mdb_io_file_t *file = NULL;
    char text[1024];
    size_t done = 0;
    EXPECT_EQ_INT(0, mdb_io_open(io, "db/MANIFEST", MDB_IO_READ, &file));
    EXPECT_EQ_INT(0, mdb_io_pread(file, text, sizeof(text), 0, &done));
    EXPECT_EQ_INT(0, mdb_io_close(file));
    EXPECT_EQ_INT(strlen(reference), done);
    OK(memcmp(text, reference, done) == 0);

    /* it is written again, whole */
    manifest.next_seq = 138;
    EXPECT_EQ_INT(0, mdb_manifest_data_remove(&manifest, &reference_data[0]));
    EXPECT_EQ_INT(0, mdb_manifest_write(io, "db", &manifest));
    EXPECT_EQ_STR("next_seq 138", read_status(io, &read));
    OK(manifest_equal(&manifest, &read));
    EXPECT_EQ_INT(0, tmp_entries(io));

    /* one that cannot be written does not change the one of the database */
    manifest.partition = 1;
    EXPECT_EQ_INT(EINVAL, mdb_manifest_write(io, "db", &manifest));
    EXPECT_EQ_STR("next_seq 138", read_status(io, &read));

    /* files that are not a MANIFEST */
    EXPECT_EQ_INT(0, mdb_io_open(io, "db/MANIFEST", MDB_IO_WRITE, &file));
    EXPECT_EQ_INT(0, mdb_io_pwrite(file, "X", 1, 30));
    EXPECT_EQ_INT(0, mdb_io_close(file));
    EXPECT_EQ_STR("error 74", read_status(io, &read));
    EXPECT_EQ_INT(0, mdb_io_open(io, "db/MANIFEST", MDB_IO_WRITE | MDB_IO_TRUNC, &file));
    EXPECT_EQ_INT(0, mdb_io_close(file));
    EXPECT_EQ_STR("error 74", read_status(io, &read));
    EXPECT_EQ_INT(0, mdb_io_unlink(io, "db/MANIFEST"));
    EXPECT_EQ_INT(0, mdb_io_mkdir(io, "db/MANIFEST"));
    OK(mdb_manifest_read(io, "db", &read) != 0);

    EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    mdb_manifest_reset(&read);
    mdb_manifest_reset(&manifest);
    mdb_io_mem_free(io);

    return 0;
}

typedef struct {
    bool done;       /* the new one has to be the one that is read */
    size_t states;
    size_t old;      /* states with the old one */
    size_t new;      /* states with the new one */
    size_t broken;   /* states where no MANIFEST is read */
    size_t wrong;    /* the old one is read after the new one was written */
    size_t overflow;
} power_t;

/* The power is cut now, in all the ways. */
static void power_cut(power_t *power, mdb_io_t *io)
{
    mdb_io_mem_enum_t all = {0};
    mdb_manifest_t manifest = {0};

    do {
        mdb_io_t *after = mdb_io_mem_clone(io);
        if ((after == NULL) || (mdb_io_mem_crash(after, mdb_io_mem_choose_enum, &all) != 0)) {
            power->overflow++;
            mdb_io_mem_free(after);
            break;
        }

        power->states++;
        const char *status = read_status(after, &manifest);
        if (strcmp(status, "next_seq 137") == 0) {
            power->old++;
            if (power->done)
                power->wrong++;
        } else if (strcmp(status, "next_seq 200") == 0) {
            power->new++;
        } else {
            power->broken++;
        }

        mdb_io_mem_free(after);
    } while (mdb_io_mem_enum_next(&all));

    if (all.overflow)
        power->overflow++;

    mdb_manifest_reset(&manifest);
}

static void power_hook(void *ctx, mdb_io_t *io, const mdb_io_mem_op_t *op)
{
    if (mdb_io_mem_kind_writes(op->kind))
        power_cut(ctx, io);
}

/* Write a new MANIFEST with the power cut after every operation: skip is
 * the number of one of its operations that is a synchronization and is not
 * done, or 0. */
static int power_run(power_t *power, uint64_t skip)
{
    mdb_manifest_t manifest;

    memset(power, 0, sizeof(*power));

    mdb_io_t *io = database(&manifest);
    if (io == NULL)
        return -1;

    manifest.next_seq = 200;
    manifest.catalog_size += 1000;

    if (skip > 0)
        mdb_io_mem_fault(io, skip, MDB_IO_MEM_FAULT_SKIP, 0, false);
    mdb_io_mem_hook(io, power_hook, power);
    uint64_t before = mdb_io_mem_ops(io);
    int status = mdb_manifest_write(io, "db", &manifest);
    int ops = (int)(mdb_io_mem_ops(io) - before);
    mdb_io_mem_hook(io, NULL, NULL);

    if (status == 0) {
        power->done = true;
        power_cut(power, io);
    }

    mdb_manifest_reset(&manifest);
    mdb_io_mem_free(io);

    return status == 0 ? ops : -1;
}

/* The power is cut after every operation: the database has the old
 * MANIFEST or the new one, never a part of one, and the new one when it is
 * written */
DEF_TEST(power)
{
    power_t power;

    /* open, write, synchronize, rename and synchronize the directory */
    int ops = power_run(&power, 0);
    printf("%d operations, %zu states: %zu with the old one and %zu with the new one\n", ops,
           power.states, power.old, power.new);
    EXPECT_EQ_INT(5, ops);
    OK(power.states > 8);
    OK(power.old > 3);
    OK(power.new > 1);
    EXPECT_EQ_INT(0, power.broken);
    EXPECT_EQ_INT(0, power.wrong);
    EXPECT_EQ_INT(0, power.overflow);

    /* without the synchronization of the file its name can have a part of
     * it */
    ops = power_run(&power, 3);
    printf("without the synchronization of the file: %zu states without a MANIFEST\n",
           power.broken);
    EXPECT_EQ_INT(5, ops);
    OK(power.broken > 0);

    /* and without the one of the directory the old one can come back */
    ops = power_run(&power, 5);
    printf("without the synchronization of the directory: %zu states with the old one after "
           "the new one\n", power.wrong);
    EXPECT_EQ_INT(5, ops);
    EXPECT_EQ_INT(0, power.broken);
    OK(power.wrong > 0);

    return 0;
}

/* Every operation fails, one by one: the database has a MANIFEST that is
 * whole */
DEF_TEST(faults)
{
    static const struct {
        mdb_io_mem_fault_t fault;
        int error;
        bool sticky;
    } faults[] = {
        {MDB_IO_MEM_FAULT_ERROR, EIO, false},
        {MDB_IO_MEM_FAULT_ERROR, ENOSPC, false},
        {MDB_IO_MEM_FAULT_SHORT, ENOSPC, false},
        {MDB_IO_MEM_FAULT_ERROR, EIO, true},
    };

    int fails = 0;
    for (size_t f = 0; f < (sizeof(faults) / sizeof(faults[0])); f++) {
        for (uint64_t n = 1; n <= 5; n++) {
            mdb_manifest_t manifest;
            mdb_manifest_t read = {0};
            mdb_io_t *io = database(&manifest);
            OK1(io != NULL, "database");

            manifest.next_seq = 200;
            mdb_io_mem_fault(io, n, faults[f].fault, faults[f].error, faults[f].sticky);
            int status = mdb_manifest_write(io, "db", &manifest);
            mdb_io_mem_fault(io, 0, MDB_IO_MEM_FAULT_ERROR, 0, false);

            if (status != faults[f].error)
                fails++;

            /* the new one only if what failed is the last operation, the
             * directory: it is not durable */
            const char *now = read_status(io, &read);
            if (strcmp(now, n < 5 ? "next_seq 137" : "next_seq 200") != 0) {
                printf("fault %zu at the operation %" PRIu64 ": %s\n", f, n, now);
                fails++;
            }

            if (mdb_io_mem_open_files(io) != 0)
                fails++;

            /* the temporary file is removed, if it has not its name */
            if (!faults[f].sticky && (tmp_entries(io) != 0))
                fails++;

            /* and it is written after that */
            if ((mdb_manifest_write(io, "db", &manifest) != 0) ||
                (strcmp(read_status(io, &read), "next_seq 200") != 0))
                fails++;

            mdb_manifest_reset(&read);
            mdb_manifest_reset(&manifest);
            mdb_io_mem_free(io);
        }
    }
    EXPECT_EQ_INT(0, fails);

    /* an error when it is read is not a MANIFEST that is damaged */
    mdb_manifest_t manifest;
    mdb_manifest_t read = {0};
    mdb_io_t *io = database(&manifest);
    OK(io != NULL);
    for (uint64_t n = 1; n <= 2; n++) {
        mdb_io_mem_fault(io, n, MDB_IO_MEM_FAULT_ERROR, EIO, false);
        EXPECT_EQ_INT(EIO, mdb_manifest_read(io, "db", &read));
        EXPECT_EQ_INT(0, mdb_io_mem_open_files(io));
    }
    EXPECT_EQ_INT(0, mdb_manifest_read(io, "db", &read));
    mdb_manifest_reset(&read);
    mdb_manifest_reset(&manifest);
    mdb_io_mem_free(io);

    return 0;
}

/* The files of the system */
DEF_TEST(posix)
{
    char dir[] = "manifest_test.XXXXXX";
    OK(mkdtemp(dir) != NULL);

    char tmp[64];
    char path[64];
    snprintf(tmp, sizeof(tmp), "%s/tmp", dir);
    snprintf(path, sizeof(path), "%s/MANIFEST", dir);

    mdb_io_t *io = mdb_io_posix();
    mdb_manifest_t manifest;
    mdb_manifest_t read = {0};
    int status = reference_manifest(&manifest);
    if (status == 0)
        status = mdb_io_mkdir(io, tmp);
    if (status == 0)
        status = mdb_manifest_write(io, dir, &manifest);
    if (status == 0)
        status = mdb_manifest_read(io, dir, &read);
    bool equal = (status == 0) && manifest_equal(&manifest, &read);

    manifest.next_seq++;
    if (status == 0)
        status = mdb_manifest_write(io, dir, &manifest);
    mdb_manifest_reset(&read);
    if (status == 0)
        status = mdb_manifest_read(io, dir, &read);
    equal = equal && (status == 0) && manifest_equal(&manifest, &read);

    mdb_io_unlink(io, path);
    mdb_io_rmdir(io, tmp);
    EXPECT_EQ_INT(0, mdb_io_rmdir(io, dir));
    EXPECT_EQ_INT(0, status);
    OK(equal);

    mdb_manifest_reset(&read);
    mdb_manifest_reset(&manifest);

    return 0;
}

int main(void)
{
    RUN_TEST(reference);
    RUN_TEST(invalid);
    RUN_TEST(days);
    RUN_TEST(files);
    RUN_TEST(power);
    RUN_TEST(faults);
    RUN_TEST(posix);

    END_TEST;
}
