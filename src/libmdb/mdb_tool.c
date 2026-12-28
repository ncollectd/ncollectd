// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

/* Check and dump the files of a database of libmdb: its data files, its
 * catalog, the segments of its WAL and its MANIFEST, and all of them with
 * its directory.
 *
 *   mdbtool check PATH...
 *   mdbtool dump [-s] [-b] [-p] [-e] [-k METRIC:ID] FILE
 */

#include "ncollectd.h"
#include "libmdb/catalog.h"
#include "libmdb/datafile.h"
#include "libmdb/manifest.h"
#include "libmdb/wal.h"
#include "log.h"

#include <sys/stat.h>

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* What the libraries log goes to the standard error. */
void plugin_log(int level, __attribute__((unused)) const char *file,
                __attribute__((unused)) int line, __attribute__((unused)) const char *func,
                const char *format, ...)
{
    va_list ap;

    fprintf(stderr, "%s: ", level <= LOG_ERR ? "error" : level == LOG_WARNING ? "warning" : "info");
    va_start(ap, format);
    vfprintf(stderr, format, ap);
    va_end(ap);
    fprintf(stderr, "\n");
}

static void usage(FILE *out)
{
    fprintf(out, "Usage: mdbtool check PATH...\n"
                 "       mdbtool dump [-s] [-b] [-p] [-e] [-k METRIC:ID] FILE\n"
                 "\n"
                 "check   Read all the bytes of every file and say what is wrong in it: a data\n"
                 "        file, a copy of the catalog, a segment of the WAL or a MANIFEST.\n"
                 "        With the directory of a database, its MANIFEST and all the files\n"
                 "        that it has. Nothing is changed. The exit status is 0 if all is\n"
                 "        right.\n"
                 "dump    Print what a file has. A MANIFEST: its fields. A copy of the\n"
                 "        catalog, or a segment of the WAL: its records. A data file: its\n"
                 "        header and its footer, and\n"
                 "          -s  a line for every strip\n"
                 "          -b  a line for every block\n"
                 "          -p  a line for every point\n"
                 "          -e  the present series: the ID and the last time of every one\n"
                 "          -k  only the strip of the series with this key\n");
}

/* A time in milliseconds as a date in UTC, in buf. */
static const char *time_str(uint64_t ms, char *buf, size_t buf_size)
{
    time_t seconds = (time_t)(ms / 1000);
    struct tm tm;

    if ((gmtime_r(&seconds, &tm) == NULL) ||
        (strftime(buf, buf_size, "%Y-%m-%dT%H:%M:%S", &tm) == 0)) {
        snprintf(buf, buf_size, "?");
        return buf;
    }

    size_t len = strlen(buf);
    snprintf(buf + len, buf_size - len, ".%03uZ", (unsigned int)(ms % 1000));

    return buf;
}

static const char *type_name(uint8_t type)
{
    switch ((mdb_value_type_t)type) {
    case MDB_VALUE_TYPE_GAUGE_FLOAT64:
        return "gauge-float64";
    case MDB_VALUE_TYPE_GAUGE_INT64:
        return "gauge-int64";
    case MDB_VALUE_TYPE_COUNTER_UINT64:
        return "counter-uint64";
    case MDB_VALUE_TYPE_COUNTER_FLOAT64:
        return "counter-float64";
    case MDB_VALUE_TYPE_INFO:
        return "info";
    case MDB_VALUE_TYPE_STATE_SET:
        return "state-set";
    }

    return "?";
}

static const char *codec_name(uint8_t codec)
{
    switch ((mdb_codec_value_t)codec) {
    case MDB_CODEC_VALUE_NONE:
        return "none";
    case MDB_CODEC_VALUE_INT:
        return "int";
    case MDB_CODEC_VALUE_FLOAT_RAW:
        return "float-raw";
    case MDB_CODEC_VALUE_ALP:
        return "alp";
    }

    return "?";
}

static void report(void *ctx, const char *message)
{
    printf("%s: %s\n", (const char *)ctx, message);
}

/* What a path is. */
typedef enum {
    KIND_NONE,
    KIND_DIR,
    KIND_DATA,
    KIND_CATALOG,
    KIND_WAL,
    KIND_MANIFEST,
} kind_t;

static kind_t path_kind(const char *path, int *error)
{
    struct stat st;
    char magic[8] = {0};

    *error = 0;

    if (stat(path, &st) != 0) {
        *error = errno;
        return KIND_NONE;
    }

    if (S_ISDIR(st.st_mode))
        return KIND_DIR;

    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        *error = errno;
        return KIND_NONE;
    }
    size_t size = fread(magic, 1, sizeof(magic), file);
    fclose(file);

    if ((size == sizeof(magic)) && (memcmp(magic, "NCMDBDF1", sizeof(magic)) == 0))
        return KIND_DATA;
    if ((size == sizeof(magic)) && (memcmp(magic, "NCMDBCT1", sizeof(magic)) == 0))
        return KIND_CATALOG;
    if ((size == sizeof(magic)) && (memcmp(magic, "NCMDBWL1", sizeof(magic)) == 0))
        return KIND_WAL;
    if ((size >= 6) && (memcmp(magic, "ncmdb ", 6) == 0))
        return KIND_MANIFEST;

    /* a file without its first bytes: what its name says */
    const char *name = strrchr(path, '/');
    name = name == NULL ? path : name + 1;
    size_t len = strlen(name);
    if ((len > 4) && (strcmp(name + len - 4, ".dat") == 0))
        return KIND_DATA;
    if ((len > 4) && (strcmp(name + len - 4, ".cat") == 0))
        return KIND_CATALOG;
    if ((len > 4) && (strcmp(name + len - 4, ".wal") == 0))
        return KIND_WAL;
    if (strcmp(name, MANIFEST_NAME) == 0)
        return KIND_MANIFEST;

    return KIND_NONE;
}

static const char *status_str(int status)
{
    if (status == EBADMSG)
        return "it is damaged";
    if (status == ENOTSUP)
        return "it is of a version that is not known";

    return strerror(status);
}

/* Read a MANIFEST that is not in the directory of a database. */
static int manifest_read_file(const char *path, mdb_manifest_t *manifest)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL)
        return errno;

    size_t alloc = 65536;
    size_t size = 0;
    char *text = malloc(alloc);
    int status = text == NULL ? ENOMEM : 0;

    while (status == 0) {
        size_t num = fread(text + size, 1, alloc - size, file);
        size += num;
        if (num == 0)
            break;

        if (size == alloc) {
            alloc *= 2;
            char *tmp = realloc(text, alloc);
            if (tmp == NULL)
                status = ENOMEM;
            else
                text = tmp;
        }
    }
    if ((status == 0) && ferror(file))
        status = EIO;
    fclose(file);

    if (status == 0)
        status = mdb_manifest_decode(text, size, manifest);
    free(text);

    return status;
}

static int check_data(const char *path, const uint8_t *uuid)
{
    char *ctx = strdup(path);
    int status = mdb_datafile_check(mdb_io_posix(), path, uuid, report, ctx != NULL ? ctx : "");
    free(ctx);

    if (status == 0)
        printf("%s: ok\n", path);
    else if (status == EBADMSG)
        printf("%s: the file is damaged\n", path);
    else if (status == ENOTSUP)
        printf("%s: the file is of a version that is not known\n", path);
    else
        printf("%s: the file cannot be checked: %s\n", path, strerror(status));

    return status;
}

/* Check a copy of a catalog: uuid and number are the ones that it has to
 * have, if uuid is not NULL, and synced the bytes that it has at least. */
static int check_catalog(const char *path, const uint8_t *uuid, uint64_t number, uint64_t synced)
{
    uint8_t file_uuid[CATALOG_UUID_SIZE];
    uint64_t file_number = 0;
    mdb_catalog_load_t load = {0};

    int status = mdb_catalog_read_file(mdb_io_posix(), path, NULL, NULL, file_uuid, &file_number,
                                       &load);
    if (status != 0) {
        printf("%s: the catalog cannot be read: %s\n", path, status_str(status));
        return status;
    }

    if ((uuid != NULL) &&
        ((memcmp(uuid, file_uuid, sizeof(file_uuid)) != 0) || (number != file_number))) {
        printf("%s: it is not the catalog of the MANIFEST\n", path);
        status = EBADMSG;
    }

    if (load.size < synced) {
        printf("%s: it has %" PRIu64 " bytes, and the MANIFEST says %" PRIu64 "\n", path,
               load.size, synced);
        status = EBADMSG;
    }

    if (load.lost > 0) {
        printf("%s: %" PRIu64 " bytes are not of a block that is valid\n", path, load.lost);
        status = EBADMSG;
    }

    if (status == 0)
        printf("%s: ok, %" PRIu64 " records in %" PRIu64 " blocks\n", path, load.records,
               load.blocks);
    else
        printf("%s: the catalog is damaged\n", path);

    return status;
}

/* Check a segment of the WAL: the one of the database of the uuid with the
 * sequence seq, or any with NULL and 0. */
static int check_wal(const char *path, const uint8_t *uuid, uint64_t seq, bool *closed)
{
    mdb_wal_read_t info = {0};

    if (closed != NULL)
        *closed = false;

    int status = mdb_wal_read_file(mdb_io_posix(), path, uuid, seq, NULL, NULL, &info);
    if (status != 0) {
        printf("%s: the segment of the WAL cannot be read: %s\n", path,
               (status == EBADMSG) && (uuid != NULL) ? "it is not the one of the MANIFEST"
                                                     : status_str(status));
        return status;
    }

    if (closed != NULL)
        *closed = info.closed;

    /* a database that is opened reads it until there, and writes its close */
    if (info.valid < info.size) {
        printf("%s: the %" PRIu64 " bytes after %" PRIu64 " are not a record\n", path,
               info.size - info.valid, info.valid);
        printf("%s: the segment is damaged, or the power was cut while it was written\n", path);
        return EBADMSG;
    }

    printf("%s: ok, segment " MDB_NAME_SEQ ", %" PRIu64 " records, %" PRIu64 " points, %s\n", path,
           info.seq, info.records, info.points, info.closed ? "closed" : "without close");

    return 0;
}

static int check_seq_cmp(const void *a, const void *b)
{
    uint64_t sa = *(const uint64_t *)a;
    uint64_t sb = *(const uint64_t *)b;

    return sa < sb ? -1 : sa > sb ? 1 : 0;
}

/* Check the segments of the WAL of a database: the ones from the segment
 * of its MANIFEST. */
static int check_wal_dir(const char *dir, const mdb_manifest_t *manifest)
{
    mdb_io_t *io = mdb_io_posix();
    mdb_io_list_t list = {0};
    char path[4096];

    int n = snprintf(path, sizeof(path), "%s/wal", dir);
    if ((n < 0) || ((size_t)n >= sizeof(path)))
        return ENAMETOOLONG;

    int status = mdb_io_list(io, path, &list);
    if (status != 0) {
        printf("%s: the directory of the WAL cannot be read: %s\n", path, strerror(status));
        return status;
    }

    uint64_t *seqs = malloc((list.num > 0 ? list.num : 1) * sizeof(*seqs));
    if (seqs == NULL) {
        mdb_io_list_free(&list);
        return ENOMEM;
    }

    size_t num = 0;
    for (size_t i = 0; i < list.num; i++) {
        uint64_t seq = 0;
        if (mdb_wal_parse_name(list.entries[i].name, &seq) && (seq >= manifest->wal))
            seqs[num++] = seq;
    }
    mdb_io_list_free(&list);
    qsort(seqs, num, sizeof(*seqs), check_seq_cmp);

    int result = 0;
    if ((num == 0) || (seqs[0] != manifest->wal)) {
        printf("%s: the segment " MDB_NAME_SEQ " of the WAL, the one of the MANIFEST, is not there\n",
               dir, manifest->wal);
        result = EBADMSG;
    }

    for (size_t i = 0; i < num; i++) {
        bool closed = false;

        if (mdb_wal_path(dir, seqs[i], path, sizeof(path)) != 0) {
            result = ENAMETOOLONG;
            continue;
        }

        if (check_wal(path, manifest->uuid, seqs[i], &closed) != 0) {
            result = EBADMSG;
        } else if (!closed && ((i + 1) < num)) {
            printf("%s: it has no close and it is not the last segment: the %zu after it are "
                   "not read\n", path, num - i - 1);
            result = EBADMSG;
        }
    }

    free(seqs);

    return result;
}

/* Check a database: its MANIFEST and the files that it has. */
static int check_dir(const char *dir)
{
    mdb_io_t *io = mdb_io_posix();
    mdb_manifest_t manifest = {0};
    char path[4096];

    int status = mdb_manifest_read(io, dir, &manifest);
    if (status != 0) {
        printf("%s: the MANIFEST cannot be read: %s\n", dir, status_str(status));
        return status;
    }

    char uuid[40];
    mdb_manifest_uuid_str(manifest.uuid, uuid);
    printf("%s: database %s, catalog " MDB_NAME_SEQ ", WAL from the segment " MDB_NAME_SEQ
           ", %zu data files\n", dir, uuid, manifest.catalog, manifest.wal, manifest.data_num);

    int result = 0;
    for (unsigned int copy = 0; copy < CATALOG_COPIES; copy++) {
        if (mdb_catalog_path(dir, manifest.catalog, copy, path, sizeof(path)) != 0) {
            result = ENAMETOOLONG;
            continue;
        }
        if (check_catalog(path, manifest.uuid, manifest.catalog, manifest.catalog_size) != 0)
            result = EBADMSG;
    }

    if (check_wal_dir(dir, &manifest) != 0)
        result = EBADMSG;

    for (size_t i = 0; i < manifest.data_num; i++) {
        const mdb_manifest_data_t *data = &manifest.data[i];

        if (mdb_manifest_data_path(dir, data, path, sizeof(path)) != 0) {
            result = ENAMETOOLONG;
            continue;
        }

        if (check_data(path, manifest.uuid) != 0) {
            result = EBADMSG;
            continue;
        }

        /* the file that the MANIFEST says */
        mdb_datafile_t *df = NULL;
        if (mdb_datafile_open(io, path, manifest.uuid, &df) != 0) {
            result = EBADMSG;
            continue;
        }
        const mdb_datafile_info_t *info = mdb_datafile_info(df);
        if ((info->size != data->size) || (info->footer_crc != data->footer_crc) ||
            (info->params.level != data->level) || (info->params.seq_min != data->seq_min) ||
            (info->params.seq_max != data->seq_max) || (info->params.chunk != data->chunk) ||
            (mdb_manifest_partition_day(info->params.partition_start) != data->partition)) {
            printf("%s: it is not the file of the MANIFEST\n", path);
            result = EBADMSG;
        }
        mdb_datafile_close(df);
    }

    mdb_manifest_reset(&manifest);

    printf("%s: %s\n", dir, result == 0 ? "ok" : "the database has damage");

    return result;
}

static int cmd_check(int argc, char **argv)
{
    if (argc < 1) {
        usage(stderr);
        return 2;
    }

    int result = 0;
    for (int i = 0; i < argc; i++) {
        mdb_manifest_t manifest = {0};
        int error = 0;
        int status = 0;

        switch (path_kind(argv[i], &error)) {
        case KIND_DIR:
            status = check_dir(argv[i]);
            break;
        case KIND_CATALOG:
            status = check_catalog(argv[i], NULL, 0, 0);
            break;
        case KIND_WAL:
            status = check_wal(argv[i], NULL, 0, NULL);
            break;
        case KIND_MANIFEST:
            status = manifest_read_file(argv[i], &manifest);
            if (status == 0)
                printf("%s: ok, %zu data files\n", argv[i], manifest.data_num);
            else
                printf("%s: the MANIFEST cannot be read: %s\n", argv[i], status_str(status));
            mdb_manifest_reset(&manifest);
            break;
        case KIND_DATA:
            /* a file of any database */
            status = check_data(argv[i], NULL);
            break;
        case KIND_NONE:
            if (error != 0)
                printf("%s: the file cannot be opened: %s\n", argv[i], strerror(error));
            else
                printf("%s: it is not a file of a database\n", argv[i]);
            status = EINVAL;
            break;
        }

        if (status != 0)
            result = 1;
    }

    return result;
}

static int dump_cat_metric(__attribute__((unused)) void *ctx, uint32_t number, const char *name)
{
    printf("metric %" PRIu32 " %s\n", number, name);
    return 0;
}

static int dump_cat_series(__attribute__((unused)) void *ctx, uint64_t id, uint32_t metric,
                           uint64_t created, const mdb_catalog_label_t *labels, size_t labels_num)
{
    char buf[64];

    printf("series %" PRIu64 " metric %" PRIu32 " created %s", id, metric,
           time_str(created, buf, sizeof(buf)));
    for (size_t i = 0; i < labels_num; i++)
        printf(" %s=\"%s\"", labels[i].name, labels[i].value);
    printf("\n");
    return 0;
}

static int dump_cat_removal(__attribute__((unused)) void *ctx, uint64_t id)
{
    printf("removal %" PRIu64 "\n", id);
    return 0;
}

static int dump_cat_family(__attribute__((unused)) void *ctx, const char *name, uint8_t type,
                           const char *unit, const char *help)
{
    printf("family %s type %u unit \"%s\" help \"%s\"\n", name, (unsigned int)type, unit, help);
    return 0;
}

/* The states of a state set, in the catalog and in the WAL: every one with
 * its bit in the masks of the points of the series. */
static int dump_cat_states(__attribute__((unused)) void *ctx, uint64_t id, uint32_t first,
                           uint64_t time, const mdb_catalog_label_t *states, size_t states_num)
{
    char buf[64];

    printf("states %" PRIu64 " since %s", id,
           time == 0 ? "always" : time_str(time, buf, sizeof(buf)));
    for (size_t i = 0; i < states_num; i++)
        printf(" %zu=\"%s\"", (size_t)first + i, states[i].name);
    printf("\n");

    return 0;
}

static int dump_catalog(const char *path)
{
    static const mdb_catalog_loader_t loader = {
        .metric = dump_cat_metric,
        .series = dump_cat_series,
        .removal = dump_cat_removal,
        .family = dump_cat_family,
        .states = dump_cat_states,
    };
    uint8_t uuid[CATALOG_UUID_SIZE];
    uint64_t number = 0;
    mdb_catalog_load_t load = {0};
    char buf[40];

    /* the header first: the records are printed while they are read */
    int status = mdb_catalog_read_file(mdb_io_posix(), path, NULL, NULL, uuid, &number, &load);
    if (status != 0)
        return status;

    mdb_manifest_uuid_str(uuid, buf);
    printf("file: %s\n", path);
    printf("size: %" PRIu64 " bytes\n", load.size);
    printf("uuid: %s\n", buf);
    printf("number: " MDB_NAME_SEQ "\n", number);
    printf("blocks: %" PRIu64 "\n", load.blocks);
    printf("records: %" PRIu64 "\n", load.records);
    if (load.lost > 0)
        printf("damaged: %" PRIu64 " bytes are not of a block that is valid\n", load.lost);

    return mdb_catalog_read_file(mdb_io_posix(), path, &loader, NULL, NULL, NULL, NULL);
}

static int dump_wal_points(__attribute__((unused)) void *ctx, size_t n, const uint64_t *ids,
                           const uint64_t *times, const uint64_t *types,
                           const uint64_t *intervals, const uint64_t *values)
{
    char buf[64];

    for (size_t i = 0; i < n; i++) {
        printf("point %" PRIu64 " %" PRIu64 " %s %s interval %" PRIu64 " ", ids[i], times[i],
               time_str(times[i], buf, sizeof(buf)), type_name((uint8_t)types[i]),
               intervals[i]);

        switch ((mdb_value_type_t)types[i]) {
        case MDB_VALUE_TYPE_GAUGE_FLOAT64:
        case MDB_VALUE_TYPE_COUNTER_FLOAT64: {
            double value = 0;
            memcpy(&value, &values[i], sizeof(value));
            printf("%.17g\n", value);
        }   break;
        case MDB_VALUE_TYPE_GAUGE_INT64:
            printf("%" PRId64 "\n", (int64_t)values[i]);
            break;
        case MDB_VALUE_TYPE_STATE_SET:
            printf("%016" PRIx64 "\n", values[i]);
            break;
        default:
            printf("%" PRIu64 "\n", values[i]);
            break;
        }
    }

    return 0;
}

static int dump_wal_series(__attribute__((unused)) void *ctx, uint64_t id, uint32_t metric,
                           const char *name, uint64_t created, const mdb_catalog_label_t *labels,
                           size_t labels_num)
{
    char buf[64];

    printf("series %" PRIu64 " metric %" PRIu32 " %s created %s", id, metric, name,
           time_str(created, buf, sizeof(buf)));
    for (size_t i = 0; i < labels_num; i++)
        printf(" %s=\"%s\"", labels[i].name, labels[i].value);
    printf("\n");

    return 0;
}

static int dump_wal_removal(__attribute__((unused)) void *ctx, uint64_t id, uint64_t time)
{
    char buf[64];

    printf("removal %" PRIu64 " %s\n", id, time_str(time, buf, sizeof(buf)));

    return 0;
}

/* A segment of the WAL: its points are printed as they are read, also the
 * ones of the samples of its lists. */
static int dump_wal(const char *path)
{
    static const mdb_wal_reader_t reader = {
        .points = dump_wal_points,
        .series = dump_wal_series,
        .removal = dump_wal_removal,
        .family = dump_cat_family,
        .states = dump_cat_states,
    };
    mdb_wal_read_t info = {0};
    char buf[40];

    int status = mdb_wal_read_file(mdb_io_posix(), path, NULL, 0, NULL, NULL, &info);
    if (status != 0)
        return status;

    mdb_manifest_uuid_str(info.uuid, buf);
    printf("file: %s\n", path);
    printf("size: %" PRIu64 " bytes\n", info.size);
    printf("uuid: %s\n", buf);
    printf("segment: " MDB_NAME_SEQ "\n", info.seq);
    printf("records: %" PRIu64 "\n", info.records);
    printf("points: %" PRIu64 "\n", info.points);
    printf("close: %s\n", info.closed ? "yes" : "no");
    if (info.valid < info.size)
        printf("damaged: the %" PRIu64 " bytes after %" PRIu64 " are not a record\n",
               info.size - info.valid, info.valid);

    return mdb_wal_read_file(mdb_io_posix(), path, NULL, 0, &reader, NULL, NULL);
}

static int dump_manifest(const char *path)
{
    mdb_manifest_t manifest = {0};
    char buf[64];

    int status = manifest_read_file(path, &manifest);
    if (status != 0)
        return status;

    mdb_manifest_uuid_str(manifest.uuid, buf);
    printf("file: %s\n", path);
    printf("uuid: %s\n", buf);
    printf("created: %s\n", time_str(manifest.created, buf, sizeof(buf)));
    printf("partition: %" PRIu64 " ms\n", manifest.partition);
    printf("next sequence: " MDB_NAME_SEQ "\n", manifest.next_seq);
    printf("reserve of IDs: %" PRIu64 "\n", manifest.id_reserve);
    printf("first segment of the WAL: " MDB_NAME_SEQ "\n", manifest.wal);
    printf("catalog: " MDB_NAME_SEQ ", %" PRIu64 " bytes synchronized\n", manifest.catalog,
           manifest.catalog_size);
    printf("data files: %zu\n", manifest.data_num);
    for (size_t i = 0; i < manifest.data_num; i++) {
        const mdb_manifest_data_t *data = &manifest.data[i];
        char name[128];
        if (mdb_manifest_data_path("", data, name, sizeof(name)) == 0)
            printf("data %s size %" PRIu64 " crc %08" PRIx32 "\n", name + 1, data->size,
                   data->footer_crc);
    }

    mdb_manifest_reset(&manifest);

    return 0;
}

typedef struct {
    bool strips;
    bool blocks;
    bool points;
    bool present;
    bool has_key;
    mdb_datafile_key_t key;
} dump_t;

static void dump_info(const char *path, const mdb_datafile_info_t *info)
{
    const mdb_datafile_params_t *params = &info->params;
    char buf[64];
    char buf2[64];

    printf("file: %s\n", path);
    printf("size: %" PRIu64 " bytes\n", info->size);
    printf("uuid: ");
    for (size_t i = 0; i < DATAFILE_UUID_SIZE; i++)
        printf("%s%02x", ((i == 4) || (i == 6) || (i == 8) || (i == 10)) ? "-" : "",
               (unsigned int)params->uuid[i]);
    printf("\n");
    printf("level: %u\n", (unsigned int)params->level);
    printf("sequences: " MDB_NAME_SEQ " to " MDB_NAME_SEQ "\n", params->seq_min, params->seq_max);
    printf("chunk: " MDB_NAME_CHUNK "%s\n", (unsigned int)params->chunk,
           info->last_chunk ? " (the last one)" : "");
    printf("resolution: %" PRIu32 " ms\n", params->resolution);
    printf("partition: %s, %" PRIu64 " ms\n",
           time_str(params->partition_start, buf, sizeof(buf)), params->partition_duration);
    printf("created: %s\n", time_str(params->created, buf, sizeof(buf)));
    printf("keys: %" PRIu32 ":%" PRIu64 " to %" PRIu32 ":%" PRIu64 "\n", info->first_key.metric,
           info->first_key.id, info->last_key.metric, info->last_key.id);
    printf("times: %s to %s\n", time_str(info->time_min, buf, sizeof(buf)),
           time_str(info->time_max, buf2, sizeof(buf2)));
    printf("strips: %" PRIu64 "\n", info->strips);
    printf("blocks: %" PRIu64 "\n", info->blocks);
    printf("points: %" PRIu64 "\n", info->points);
    printf("directory: %" PRIu64 " pages at %" PRIu64 "\n", info->dir_pages, info->dir_offset);
    printf("first keys: at %" PRIu64 "\n", info->keys_offset);
    printf("present series: %" PRIu64 " bytes at %" PRIu64 "\n", info->present_size,
           info->present_offset);
    printf("crc of the footer: %08" PRIx32 "\n", info->footer_crc);
}

static void dump_point(mdb_datafile_key_t key, uint8_t type, uint64_t time, mdb_point_value_t value)
{
    char buf[64];

    printf("point %" PRIu32 ":%" PRIu64 " %" PRIu64 " %s ", key.metric, key.id, time,
           time_str(time, buf, sizeof(buf)));

    switch ((mdb_value_type_t)type) {
    case MDB_VALUE_TYPE_GAUGE_FLOAT64:
    case MDB_VALUE_TYPE_COUNTER_FLOAT64:
        printf("%.17g\n", value.float64);
        break;
    case MDB_VALUE_TYPE_GAUGE_INT64:
        printf("%" PRId64 "\n", value.int64);
        break;
    case MDB_VALUE_TYPE_COUNTER_UINT64:
    case MDB_VALUE_TYPE_INFO:
        printf("%" PRIu64 "\n", value.uint64);
        break;
    case MDB_VALUE_TYPE_STATE_SET:
        /* the mask of the states */
        printf("%016" PRIx64 "\n", value.uint64);
        break;
    }
}

/* Print the strip of the entry of the cursor. */
static int dump_strip(const dump_t *dump, const mdb_datafile_cursor_t *cursor, uint8_t **buf,
                      size_t *buf_size, uint64_t *times, mdb_point_value_t *values)
{
    mdb_datafile_strip_t strip;
    mdb_datafile_key_t key = cursor->key;
    char tbuf[64];
    char tbuf2[64];

    int status = mdb_datafile_strip_read(cursor, buf, buf_size, &strip);
    if (status != 0) {
        fprintf(stderr, "the strip of %" PRIu32 ":%" PRIu64 " at %" PRIu64 " cannot be read: %s\n",
                key.metric, key.id, cursor->offset,
                status == EBADMSG ? "it is damaged" : strerror(status));
        return status;
    }

    /* its blocks: first to know what it has */
    mdb_datafile_blocks_t blocks;
    mdb_block_view_t block;
    uint64_t num = 0;
    uint64_t points = 0;
    uint64_t first = 0;
    uint64_t last = 0;

    mdb_datafile_strip_blocks(&strip, &blocks);
    while ((status = mdb_datafile_blocks_next(&blocks, &block)) == 0) {
        if (num == 0)
            first = block.time;
        last = block.time + block.span;
        points += block.num;
        num++;
    }

    if (status != ENOENT) {
        fprintf(stderr, "the block %" PRIu64 " of the strip of %" PRIu32 ":%" PRIu64
                " is not valid\n", num, key.metric, key.id);
        return status;
    }

    if (dump->strips)
        printf("strip %" PRIu32 ":%" PRIu64 " interval %" PRIu64 " offset %" PRIu64 " size %"
               PRIu64 " blocks %" PRIu64 " points %" PRIu64 " %s to %s\n", key.metric, key.id,
               strip.interval, cursor->offset, cursor->size, num, points,
               time_str(first, tbuf, sizeof(tbuf)), time_str(last, tbuf2, sizeof(tbuf2)));

    if (!dump->blocks && !dump->points)
        return 0;

    mdb_datafile_strip_blocks(&strip, &blocks);
    while (mdb_datafile_blocks_next(&blocks, &block) == 0) {
        if (dump->blocks)
            printf("block %" PRIu32 ":%" PRIu64 " %s %s points %u time %" PRIu64 " %s span %"
                   PRIu32 " bytes %u+%u\n", key.metric, key.id, type_name(block.type),
                   codec_name(block.codec), (unsigned int)block.num, block.time,
                   time_str(block.time, tbuf, sizeof(tbuf)), block.span,
                   (unsigned int)block.time_size, (unsigned int)block.value_size);

        if (!dump->points)
            continue;

        status = mdb_block_view_decode(&block, times, values);
        if (status != 0) {
            fprintf(stderr, "a block of the strip of %" PRIu32 ":%" PRIu64 " cannot be decoded\n",
                    key.metric, key.id);
            return EBADMSG;
        }

        for (size_t i = 0; i < block.num; i++)
            dump_point(key, block.type, times[i], values[i]);
    }

    return 0;
}

static int dump_present(__attribute__((unused)) void *ctx, uint64_t id, uint64_t last)
{
    char buf[64];

    printf("present %" PRIu64 " %" PRIu64 " %s\n", id, last, time_str(last, buf, sizeof(buf)));

    return 0;
}

static int dump_file(const dump_t *dump, const char *path)
{
    mdb_datafile_t *df = NULL;

    int status = mdb_datafile_open(mdb_io_posix(), path, NULL, &df);
    if (status != 0) {
        /* why it is not opened */
        mdb_datafile_check(mdb_io_posix(), path, NULL, report, (void *)(uintptr_t)path);
        return status;
    }

    dump_info(path, mdb_datafile_info(df));

    if (dump->strips || dump->blocks || dump->points) {
        mdb_datafile_cursor_t *cursor = malloc(sizeof(*cursor));
        uint64_t *times = malloc(MDB_BLOCK_MAX_POINTS * sizeof(*times));
        mdb_point_value_t *values = malloc(MDB_BLOCK_MAX_POINTS * sizeof(*values));
        uint8_t *buf = NULL;
        size_t buf_size = 0;

        if ((cursor == NULL) || (times == NULL) || (values == NULL)) {
            status = ENOMEM;
        } else {
            mdb_datafile_cursor_init(cursor, df);

            if (dump->has_key) {
                status = mdb_datafile_cursor_find(cursor, dump->key.metric, dump->key.id);
                if (status == 0)
                    status = dump_strip(dump, cursor, &buf, &buf_size, times, values);
                else if (status == ENOENT)
                    fprintf(stderr, "the file does not have the series %" PRIu32 ":%" PRIu64 "\n",
                            dump->key.metric, dump->key.id);
            } else {
                status = mdb_datafile_cursor_first(cursor);
                while (status == 0) {
                    status = dump_strip(dump, cursor, &buf, &buf_size, times, values);
                    if (status == 0)
                        status = mdb_datafile_cursor_next(cursor);
                }
                if (status == ENOENT)
                    status = 0;
            }

            if ((status != 0) && (status != ENOENT))
                fprintf(stderr, "the directory cannot be read: %s\n",
                        status == EBADMSG ? "it is damaged" : strerror(status));
        }

        free(buf);
        free(times);
        free(values);
        free(cursor);
    }

    if ((status == 0) && dump->present) {
        status = mdb_datafile_present(df, dump_present, NULL);
        if (status != 0)
            fprintf(stderr, "the present series cannot be read: %s\n",
                    status == EBADMSG ? "they are damaged" : strerror(status));
    }

    mdb_datafile_close(df);

    return status;
}

static int cmd_dump(int argc, char **argv)
{
    dump_t dump = {0};
    const char *path = NULL;

    for (int i = 0; i < argc; i++) {
        const char *arg = argv[i];

        if (strcmp(arg, "-s") == 0) {
            dump.strips = true;
        } else if (strcmp(arg, "-b") == 0) {
            dump.blocks = true;
        } else if (strcmp(arg, "-p") == 0) {
            dump.points = true;
        } else if (strcmp(arg, "-e") == 0) {
            dump.present = true;
        } else if ((strcmp(arg, "-k") == 0) && ((i + 1) < argc)) {
            char *end = NULL;
            const char *key = argv[++i];

            errno = 0;
            unsigned long long metric = strtoull(key, &end, 10);
            if ((errno != 0) || (end == key) || (*end != ':') || (metric == 0) ||
                (metric > UINT32_MAX)) {
                fprintf(stderr, "'%s' is not the key of a series: METRIC:ID\n", key);
                return 2;
            }

            const char *id_str = end + 1;
            errno = 0;
            unsigned long long id = strtoull(id_str, &end, 10);
            if ((errno != 0) || (end == id_str) || (*end != '\0') || (id == 0)) {
                fprintf(stderr, "'%s' is not the key of a series: METRIC:ID\n", key);
                return 2;
            }

            dump.has_key = true;
            dump.key = (mdb_datafile_key_t){.metric = (uint32_t)metric, .id = id};
            /* its strip is what is asked for */
            if (!dump.blocks && !dump.points)
                dump.strips = true;
        } else if ((arg[0] == '-') || (path != NULL)) {
            usage(stderr);
            return 2;
        } else {
            path = arg;
        }
    }

    if (path == NULL) {
        usage(stderr);
        return 2;
    }

    int error = 0;
    int status = 0;

    switch (path_kind(path, &error)) {
    case KIND_CATALOG:
        status = dump_catalog(path);
        break;
    case KIND_WAL:
        status = dump_wal(path);
        break;
    case KIND_MANIFEST:
        status = dump_manifest(path);
        break;
    case KIND_DIR:
        fprintf(stderr, "%s is a directory: dump its MANIFEST, or check it\n", path);
        return 2;
    case KIND_DATA:
    case KIND_NONE:
        /* what is not known is looked at as a data file, that says why it
         * is not one */
        status = dump_file(&dump, path);
        break;
    }

    if (status == 0)
        return 0;

    if (status == ENOENT)
        return 1;

    fprintf(stderr, "%s: %s\n", path, status == EBADMSG ? "the file is damaged" :
            status == ENOTSUP ? "the file is of a version that is not known" : strerror(status));

    return 1;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        usage(stderr);
        return 2;
    }

    if (strcmp(argv[1], "check") == 0)
        return cmd_check(argc - 2, argv + 2);

    if (strcmp(argv[1], "dump") == 0)
        return cmd_dump(argc - 2, argv + 2);

    if ((strcmp(argv[1], "-h") == 0) || (strcmp(argv[1], "--help") == 0)) {
        usage(stdout);
        return 0;
    }

    usage(stderr);

    return 2;
}
