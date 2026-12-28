// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2026 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "ncollectd.h"
#include "libmdb/manifest.h"
#include "libmdb/crc32c.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The format is in manifest.h. */

/* A MANIFEST of more bytes than this is not read: 100 bytes per file */
#define MANIFEST_SIZE_MAX (64 * 1024 * 1024)

#define MANIFEST_LEVELS 3

void mdb_manifest_reset(mdb_manifest_t *manifest)
{
    if (manifest == NULL)
        return;

    free(manifest->data);
    memset(manifest, 0, sizeof(*manifest));
}

int mdb_manifest_copy(mdb_manifest_t *dst, const mdb_manifest_t *src)
{
    mdb_manifest_data_t *data = NULL;

    if (src->data_num > 0) {
        data = malloc(src->data_num * sizeof(*data));
        if (data == NULL)
            return ENOMEM;
        memcpy(data, src->data, src->data_num * sizeof(*data));
    }

    *dst = *src;
    dst->data = data;
    dst->data_alloc = src->data_num;

    return 0;
}

/* The order of the files: partition, sequences, chunk and level. */
static int manifest_data_cmp(const mdb_manifest_data_t *a, const mdb_manifest_data_t *b)
{
    if (a->partition != b->partition)
        return a->partition < b->partition ? -1 : 1;
    if (a->seq_min != b->seq_min)
        return a->seq_min < b->seq_min ? -1 : 1;
    if (a->seq_max != b->seq_max)
        return a->seq_max < b->seq_max ? -1 : 1;
    if (a->chunk != b->chunk)
        return a->chunk < b->chunk ? -1 : 1;
    if (a->level != b->level)
        return a->level < b->level ? -1 : 1;

    return 0;
}

/* The place of a file in the list: the first one that is not before it. */
static size_t manifest_data_find(const mdb_manifest_t *manifest, const mdb_manifest_data_t *data)
{
    size_t low = 0;
    size_t high = manifest->data_num;

    while (low < high) {
        size_t mid = low + (high - low) / 2;
        if (manifest_data_cmp(&manifest->data[mid], data) < 0)
            low = mid + 1;
        else
            high = mid;
    }

    return low;
}

int mdb_manifest_data_add(mdb_manifest_t *manifest, const mdb_manifest_data_t *data)
{
    if ((manifest == NULL) || (data == NULL))
        return EINVAL;

    size_t pos = manifest_data_find(manifest, data);
    if ((pos < manifest->data_num) && (manifest_data_cmp(&manifest->data[pos], data) == 0))
        return EEXIST;

    if (manifest->data_num == manifest->data_alloc) {
        size_t alloc = manifest->data_alloc == 0 ? 16 : manifest->data_alloc * 2;
        mdb_manifest_data_t *tmp = realloc(manifest->data, alloc * sizeof(*tmp));
        if (tmp == NULL)
            return ENOMEM;
        manifest->data = tmp;
        manifest->data_alloc = alloc;
    }

    if (pos < manifest->data_num)
        memmove(&manifest->data[pos + 1], &manifest->data[pos],
                (manifest->data_num - pos) * sizeof(*manifest->data));
    manifest->data[pos] = *data;
    manifest->data_num++;

    return 0;
}

int mdb_manifest_data_remove(mdb_manifest_t *manifest, const mdb_manifest_data_t *data)
{
    if ((manifest == NULL) || (data == NULL))
        return EINVAL;

    size_t pos = manifest_data_find(manifest, data);
    if ((pos >= manifest->data_num) || (manifest_data_cmp(&manifest->data[pos], data) != 0))
        return ENOENT;

    manifest->data_num--;
    if (pos < manifest->data_num)
        memmove(&manifest->data[pos], &manifest->data[pos + 1],
                (manifest->data_num - pos) * sizeof(*manifest->data));

    return 0;
}

/* Days since 1970-01-01 of a date, and the date of a number of days: the
 * calendar of today, for all the years. */
static int64_t manifest_days_from_date(int64_t year, unsigned int month, unsigned int day)
{
    year -= month <= 2 ? 1 : 0;
    int64_t era = (year >= 0 ? year : year - 399) / 400;
    unsigned int yoe = (unsigned int)(year - era * 400);
    unsigned int doy = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
    unsigned int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;

    return era * 146097 + (int64_t)doe - 719468;
}

static void manifest_date_from_days(int64_t days, int64_t *year, unsigned int *month,
                                    unsigned int *day)
{
    days += 719468;
    int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    unsigned int doe = (unsigned int)(days - era * 146097);
    unsigned int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned int mp = (5 * doy + 2) / 153;

    *day = doy - (153 * mp + 2) / 5 + 1;
    *month = mp < 10 ? mp + 3 : mp - 9;
    *year = (int64_t)yoe + era * 400 + (*month <= 2 ? 1 : 0);
}

uint32_t mdb_manifest_partition_day(uint64_t time)
{
    int64_t year = 0;
    unsigned int month = 0;
    unsigned int day = 0;

    manifest_date_from_days((int64_t)(time / MANIFEST_DAY), &year, &month, &day);

    /* the years of four digits: the other ones have no name */
    if ((year < 1970) || (year > 9999))
        return 0;

    return (uint32_t)year * 10000 + month * 100 + day;
}

uint64_t mdb_manifest_partition_start(uint32_t day)
{
    unsigned int year = day / 10000;
    unsigned int month = (day / 100) % 100;
    unsigned int mday = day % 100;

    if ((year < 1970) || (year > 9999) || (month < 1) || (month > 12) || (mday < 1) || (mday > 31))
        return 0;

    uint64_t start = (uint64_t)manifest_days_from_date(year, month, mday) * MANIFEST_DAY;

    /* a day that the month does not have is the one of another month */
    if (mdb_manifest_partition_day(start) != day)
        return 0;

    return start;
}

static bool manifest_data_valid(const mdb_manifest_data_t *data)
{
    /* the first day has the time 0: its name is valid too */
    if ((mdb_manifest_partition_start(data->partition) == 0) && (data->partition != 19700101))
        return false;

    return (data->level < MANIFEST_LEVELS) && (data->seq_min <= data->seq_max) && (data->size > 0);
}

static bool manifest_valid(const mdb_manifest_t *manifest)
{
    if ((manifest->partition == 0) || ((manifest->partition % MANIFEST_DAY) != 0))
        return false;

    for (size_t i = 0; i < manifest->data_num; i++) {
        if (!manifest_data_valid(&manifest->data[i]))
            return false;

        /* they are sorted, and every one is in the list one time */
        if ((i > 0) && (manifest_data_cmp(&manifest->data[i - 1], &manifest->data[i]) >= 0))
            return false;
    }

    return true;
}

void mdb_manifest_uuid_str(const uint8_t *uuid, char *buf)
{
    static const char hex[] = "0123456789abcdef";
    size_t pos = 0;

    for (size_t i = 0; i < MANIFEST_UUID_SIZE; i++) {
        if ((i == 4) || (i == 6) || (i == 8) || (i == 10))
            buf[pos++] = '-';
        buf[pos++] = hex[uuid[i] >> 4];
        buf[pos++] = hex[uuid[i] & 0x0f];
    }
    buf[pos] = '\0';
}

int mdb_manifest_data_path(const char *dir, const mdb_manifest_data_t *data, char *buf,
                           size_t buf_size)
{
    int len = snprintf(buf, buf_size, "%s/data/%08" PRIu32 "/L%u-" MDB_NAME_SEQ "-" MDB_NAME_SEQ
                       "-" MDB_NAME_CHUNK ".dat", dir, data->partition, (unsigned int)data->level,
                       data->seq_min, data->seq_max, (unsigned int)data->chunk);

    if ((len < 0) || ((size_t)len >= buf_size))
        return ENAMETOOLONG;

    return 0;
}

int mdb_manifest_encode(const mdb_manifest_t *manifest, char **ret_text, size_t *ret_size)
{
    if ((manifest == NULL) || (ret_text == NULL) || (ret_size == NULL))
        return EINVAL;

    *ret_text = NULL;
    *ret_size = 0;

    if (!manifest_valid(manifest))
        return EINVAL;

    /* the lines of the files have 100 bytes at most */
    size_t alloc = 512 + manifest->data_num * 100;
    char *text = malloc(alloc);
    if (text == NULL)
        return ENOMEM;

    char uuid[40];
    mdb_manifest_uuid_str(manifest->uuid, uuid);

    size_t size = 0;
    int len = snprintf(text, alloc, "ncmdb %d\nuuid %s\ncreated %" PRIu64 "\npartition %" PRIu64
                       "\nnext_seq " MDB_NAME_SEQ "\nid_reserve %" PRIu64 "\nwal " MDB_NAME_SEQ
                       "\ncatalog " MDB_NAME_SEQ " %" PRIu64 "\n", MANIFEST_VERSION, uuid,
                       manifest->created, manifest->partition, manifest->next_seq,
                       manifest->id_reserve, manifest->wal, manifest->catalog,
                       manifest->catalog_size);
    if ((len < 0) || ((size_t)len >= alloc)) {
        free(text);
        return EINVAL;
    }
    size = (size_t)len;

    for (size_t i = 0; i < manifest->data_num; i++) {
        const mdb_manifest_data_t *data = &manifest->data[i];
        len = snprintf(text + size, alloc - size, "data %08" PRIu32 " %u " MDB_NAME_SEQ " "
                       MDB_NAME_SEQ " " MDB_NAME_CHUNK " %" PRIu64 " %08" PRIx32 "\n",
                       data->partition,
                       (unsigned int)data->level, data->seq_min, data->seq_max,
                       (unsigned int)data->chunk, data->size, data->footer_crc);
        if ((len < 0) || ((size_t)len >= (alloc - size))) {
            free(text);
            return EINVAL;
        }
        size += (size_t)len;
    }

    len = snprintf(text + size, alloc - size, "crc32c %08" PRIx32 "\n", mdb_crc32c(text, size));
    if ((len < 0) || ((size_t)len >= (alloc - size))) {
        free(text);
        return EINVAL;
    }
    size += (size_t)len;

    *ret_text = text;
    *ret_size = size;

    return 0;
}

/* What is left of the text to read. */
typedef struct {
    const char *pos;
    const char *end;
} manifest_text_t;

/* The text goes on with these bytes: the name of a line and its space. */
static bool manifest_text_skip(manifest_text_t *text, const char *str)
{
    size_t len = strlen(str);

    if (((size_t)(text->end - text->pos) < len) || (memcmp(text->pos, str, len) != 0))
        return false;

    text->pos += len;

    return true;
}

/* A number with its digits and nothing else, and the byte that is after it:
 * a space or the end of the line. */
static bool manifest_text_number(manifest_text_t *text, int base, char after, uint64_t *value)
{
    uint64_t number = 0;
    size_t digits = 0;

    while (text->pos < text->end) {
        char c = *text->pos;
        uint64_t digit = 0;

        if ((c >= '0') && (c <= '9'))
            digit = (uint64_t)(c - '0');
        else if ((base == 16) && (c >= 'a') && (c <= 'f'))
            digit = (uint64_t)(c - 'a') + 10;
        else
            break;

        if (number > ((UINT64_MAX - digit) / (uint64_t)base))
            return false;
        number = number * (uint64_t)base + digit;
        digits++;
        text->pos++;
    }

    if ((digits == 0) || (text->pos == text->end) || (*text->pos != after))
        return false;

    text->pos++;
    *value = number;

    return true;
}

static bool manifest_text_line(manifest_text_t *text, const char *name, int base,
                               uint64_t *value)
{
    return manifest_text_skip(text, name) && manifest_text_number(text, base, '\n', value);
}

static bool manifest_text_uuid(manifest_text_t *text, uint8_t *uuid)
{
    if (!manifest_text_skip(text, "uuid "))
        return false;

    for (size_t i = 0; i < MANIFEST_UUID_SIZE; i++) {
        if (((i == 4) || (i == 6) || (i == 8) || (i == 10)) && !manifest_text_skip(text, "-"))
            return false;

        unsigned int byte = 0;
        for (int j = 0; j < 2; j++) {
            if (text->pos == text->end)
                return false;

            char c = *text->pos++;
            if ((c >= '0') && (c <= '9'))
                byte = byte * 16 + (unsigned int)(c - '0');
            else if ((c >= 'a') && (c <= 'f'))
                byte = byte * 16 + (unsigned int)(c - 'a') + 10;
            else
                return false;
        }
        uuid[i] = (uint8_t)byte;
    }

    return manifest_text_skip(text, "\n");
}

int mdb_manifest_decode(const char *data, size_t size, mdb_manifest_t *manifest)
{
    if ((data == NULL) || (manifest == NULL))
        return EINVAL;

    manifest_text_t text = {.pos = data, .end = data + size};
    uint64_t version = 0;

    if (!manifest_text_line(&text, "ncmdb ", 10, &version) || (version == 0))
        return EBADMSG;

    /* what a version after this one has is not known, nor its CRC */
    if (version > MANIFEST_VERSION)
        return ENOTSUP;

    mdb_manifest_t result = {0};
    uint64_t crc = 0;
    int status = EBADMSG;

    if (!manifest_text_uuid(&text, result.uuid) ||
        !manifest_text_line(&text, "created ", 10, &result.created) ||
        !manifest_text_line(&text, "partition ", 10, &result.partition) ||
        !manifest_text_line(&text, "next_seq ", 16, &result.next_seq) ||
        !manifest_text_line(&text, "id_reserve ", 10, &result.id_reserve) ||
        !manifest_text_line(&text, "wal ", 16, &result.wal) ||
        !manifest_text_skip(&text, "catalog ") ||
        !manifest_text_number(&text, 16, ' ', &result.catalog) ||
        !manifest_text_number(&text, 10, '\n', &result.catalog_size))
        goto error;

    while (manifest_text_skip(&text, "data ")) {
        uint64_t fields[7] = {0};

        /* the sequences, the chunk and the CRC are hexadecimal: the numbers
         * of the name of the file are written as they are in it */
        for (size_t i = 0; i < 7; i++) {
            int base = ((i == 2) || (i == 3) || (i == 4) || (i == 6)) ? 16 : 10;
            if (!manifest_text_number(&text, base, i == 6 ? '\n' : ' ', &fields[i]))
                goto error;
        }

        if ((fields[0] > UINT32_MAX) || (fields[1] > UINT8_MAX) || (fields[4] > UINT16_MAX) ||
            (fields[6] > UINT32_MAX))
            goto error;

        mdb_manifest_data_t file = {.partition = (uint32_t)fields[0], .level = (uint8_t)fields[1],
                                    .seq_min = fields[2], .seq_max = fields[3],
                                    .chunk = (uint16_t)fields[4], .size = fields[5],
                                    .footer_crc = (uint32_t)fields[6]};

        /* in the order of the list: at its end */
        if ((result.data_num > 0) &&
            (manifest_data_cmp(&result.data[result.data_num - 1], &file) >= 0))
            goto error;

        status = mdb_manifest_data_add(&result, &file);
        if (status != 0)
            goto error;
        status = EBADMSG;
    }

    /* the CRC is of all the bytes before its line, that is the last one */
    const char *crc_line = text.pos;
    if (!manifest_text_skip(&text, "crc32c ") || ((text.end - text.pos) != 9) ||
        !manifest_text_number(&text, 16, '\n', &crc) || (text.pos != text.end))
        goto error;

    /* a fuzzer does not find the CRC of what it changes */
    bool crc_ok = crc == mdb_crc32c(data, (size_t)(crc_line - data));
#ifdef FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION
    crc_ok = true;
#endif
    if (!crc_ok)
        goto error;

    if (!manifest_valid(&result))
        goto error;

    *manifest = result;

    return 0;

error:
    mdb_manifest_reset(&result);

    return status;
}

/* The path of a file of the database, that is freed by the caller. */
static char *manifest_path(const char *dir, const char *name)
{
    size_t len = strlen(dir) + 1 + strlen(name) + 1;
    char *path = malloc(len);

    if (path != NULL)
        snprintf(path, len, "%s/%s", dir, name);

    return path;
}

int mdb_manifest_read(mdb_io_t *io, const char *dir, mdb_manifest_t *manifest)
{
    if ((io == NULL) || (dir == NULL) || (manifest == NULL))
        return EINVAL;

    char *path = manifest_path(dir, MANIFEST_NAME);
    if (path == NULL)
        return ENOMEM;

    mdb_io_file_t *file = NULL;
    int status = mdb_io_open(io, path, MDB_IO_READ, &file);
    free(path);
    if (status != 0)
        return status;

    uint64_t size = 0;
    char *text = NULL;

    status = mdb_io_size(file, &size);
    if ((status == 0) && ((size == 0) || (size > MANIFEST_SIZE_MAX)))
        status = EBADMSG;

    if (status == 0) {
        text = malloc((size_t)size);
        if (text == NULL)
            status = ENOMEM;
    }

    if (status == 0)
        status = mdb_io_pread_all(file, text, (size_t)size, 0);

    mdb_io_close(file);

    if (status == 0)
        status = mdb_manifest_decode(text, (size_t)size, manifest);

    free(text);

    return status;
}

int mdb_manifest_write(mdb_io_t *io, const char *dir, const mdb_manifest_t *manifest)
{
    return mdb_manifest_write_named(io, dir, manifest, NULL);
}

int mdb_manifest_write_named(mdb_io_t *io, const char *dir, const mdb_manifest_t *manifest,
                             bool *named)
{
    if (named != NULL)
        *named = false;

    if ((io == NULL) || (dir == NULL) || (manifest == NULL))
        return EINVAL;

    char *text = NULL;
    size_t size = 0;
    int status = mdb_manifest_encode(manifest, &text, &size);
    if (status != 0)
        return status;

    char *path = manifest_path(dir, MANIFEST_NAME);
    char *tmp_path = manifest_path(dir, "tmp/" MANIFEST_NAME);
    if ((path == NULL) || (tmp_path == NULL)) {
        free(path);
        free(tmp_path);
        free(text);
        return ENOMEM;
    }

    mdb_io_file_t *file = NULL;
    status = mdb_io_open(io, tmp_path, MDB_IO_WRITE | MDB_IO_CREATE | MDB_IO_TRUNC, &file);
    if (status == 0) {
        status = mdb_io_pwrite(file, text, size, 0);
        if (status == 0)
            status = mdb_io_sync(file);

        int close_status = mdb_io_close(file);
        if (status == 0)
            status = close_status;

        /* With its name when all of it is durable, and durable with its
         * name when its directory is */
        if (status == 0)
            status = mdb_io_rename(io, tmp_path, path);

        if (status == 0) {
            if (named != NULL)
                *named = true;
            status = mdb_io_sync_dir(io, dir);
        } else {
            mdb_io_unlink(io, tmp_path);
        }
    }

    free(path);
    free(tmp_path);
    free(text);

    return status;
}
