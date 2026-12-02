// SPDX-License-Identifier: GPL-2.0-only

#include "ncollectd.h"
#include "log.h"
#include "libutils/config.h"
#include "libcompress/compress.h"
#include "libcompress/csnappy.h"
#include "libcompress/lz4.h"
#include "libcompress/slz.h"

int config_compress(config_item_t *ci, compress_format_t *format)
{
    if ((ci->values_num < 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        PLUGIN_WARNING("The '%s' config option needs at least one string argument.", ci->key);
        return -1;
    }

    char *fmt = ci->values[0].value.string;

    if (strcasecmp(fmt, "none") == 0) {
        *format = COMPRESS_FORMAT_NONE;
    } else if (strcasecmp(fmt, "snappy") == 0) {
        *format = COMPRESS_FORMAT_SNAPPY;
    } else if (strcasecmp(fmt, "lz4") == 0) {
        *format = COMPRESS_FORMAT_LZ4;
    } else if (strcasecmp(fmt, "gzip") == 0) {
        *format = COMPRESS_FORMAT_GZIP;
    } else if (strcasecmp(fmt, "zlib") == 0) {
        *format = COMPRESS_FORMAT_ZLIB;
    } else if (strcasecmp(fmt, "deflate") == 0) {
        *format = COMPRESS_FORMAT_DEFLATE;
    } else {
        PLUGIN_ERROR("Invalid format string: %s", fmt);
        return -1;
    }

    return 0;
}

const char *compress_get_encoding(compress_format_t format)
{
    switch (format) {
    case COMPRESS_FORMAT_NONE:
        return NULL;
    case COMPRESS_FORMAT_SNAPPY:
        return "snappy";
    case COMPRESS_FORMAT_LZ4:
        return "lz4";
    case COMPRESS_FORMAT_GZIP:
        return "gzip";
    case COMPRESS_FORMAT_ZLIB:
        /* HTTP "deflate" is the zlib format (RFC 9110 8.4.1.2). */
        return "deflate";
    case COMPRESS_FORMAT_DEFLATE:
         /* Raw deflate (RFC 1951) has no HTTP token, non-standard. */
        return "deflate";
    }

    return NULL;
}

char *compress(compress_format_t format, char *in_data, size_t in_data_len, size_t *out_data_len)
{
    switch (format) {
    case COMPRESS_FORMAT_NONE:
        *out_data_len = in_data_len;
        return in_data;
        break;
    case COMPRESS_FORMAT_SNAPPY: {
        if (in_data_len > (UINT32_MAX - 64 - UINT32_MAX / 6)) {
            PLUGIN_ERROR("Input data too large for snappy compression: %zu bytes", in_data_len);
            return NULL;
        }
        uint32_t compressed_length = csnappy_max_compressed_length(in_data_len);
        char *out_data = malloc(sizeof(*out_data)*compressed_length);
        if (out_data == NULL) {
            PLUGIN_ERROR("malloc failed");
            return NULL;
        }

        void *working = malloc(CSNAPPY_WORKMEM_BYTES);
        if (working == NULL) {
            free(out_data);
            PLUGIN_ERROR("malloc failed");
            return NULL;
        }
        uint32_t len = 0;
        csnappy_compress(in_data, in_data_len, out_data, &len,
                                  working, CSNAPPY_WORKMEM_BYTES_POWER_OF_TWO);
        free(working);
        *out_data_len = len;
        return out_data;
    }   break;
    case COMPRESS_FORMAT_LZ4: {
        if (in_data_len > LZ4_MAX_INPUT_SIZE) {
            PLUGIN_ERROR("Input data too large for lz4 compression: %zu bytes", in_data_len);
            return NULL;
        }
        int compressed_length = LZ4_compressBound(in_data_len);
        char *out_data = malloc(sizeof(*out_data)*compressed_length);
        if (out_data == NULL) {
            PLUGIN_ERROR("malloc failed");
            return NULL;
        }

        int len = LZ4_compress_default(in_data, out_data, in_data_len, compressed_length);
        if (len == 0) {
            PLUGIN_ERROR("LZ4 compresion failed");
            free(out_data);
            return NULL;
        }

        *out_data_len = len;
        return out_data;
    }   break;
    case COMPRESS_FORMAT_GZIP:
    case COMPRESS_FORMAT_ZLIB:
    case COMPRESS_FORMAT_DEFLATE: {
        if (in_data_len > INT_MAX) {
            PLUGIN_ERROR("Input data too large for slz compression: %zu bytes", in_data_len);
            return NULL;
        }
        int fmt = 0;
        if (format == COMPRESS_FORMAT_GZIP) {
            fmt = SLZ_FMT_GZIP;
        } else if (format == COMPRESS_FORMAT_ZLIB) {
            fmt = SLZ_FMT_ZLIB;
        } else if (format == COMPRESS_FORMAT_DEFLATE) {
            fmt = SLZ_FMT_DEFLATE;
        }

        struct slz_stream strm = {0};
        int status = slz_init(&strm, 1, fmt);
        if (status != 0) {
            PLUGIN_ERROR("slz_init failed");
            return NULL;
        }

        /* slz has no bound function: in fixed huffman mode each byte costs at
         * most 9 bits (stored blocks and matches are only used when cheaper),
         * plus block headers, the pending bit queue and the gzip/zlib header
         * and trailer (up to 18 bytes). */
        size_t out_size = in_data_len + in_data_len / 8 + 64;
        char *out_data = malloc(sizeof(*out_data)*out_size);
        if (out_data == NULL) {
            PLUGIN_ERROR("malloc failed");
            return NULL;
        }

        long size = slz_encode(&strm, out_data, in_data, in_data_len, 0);
        if (size < 0) {
            PLUGIN_ERROR("slz_encode failed");
            free(out_data);
            return NULL;
        }

        size += slz_finish(&strm, out_data+size);

        *out_data_len = size;
        return out_data;
    }   break;
    }

    return NULL;
}

int compress_free(compress_format_t format, char *data)
{
    switch (format) {
    case COMPRESS_FORMAT_NONE:
        break;
    case COMPRESS_FORMAT_SNAPPY:
        free(data);
        break;
    case COMPRESS_FORMAT_LZ4:
        free(data);
        break;
    case COMPRESS_FORMAT_GZIP:
    case COMPRESS_FORMAT_ZLIB:
    case COMPRESS_FORMAT_DEFLATE:
        free(data);
        break;
    }

    return 0;
}
