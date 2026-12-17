/* SPDX-License-Identifier: GPL-2.0-only */

#pragma once

/* The sizes must be less than 2^63 bytes. */
#define SIZE_MAX_BYTES 9223372036854775808.0

/* Parse a size like "512B", "10MiB" or "1.5GB" to a number of bytes: a decimal
 * number followed by a unit, without spaces. The units are B, kB, MB, GB, TB
 * (powers of 1000) or KiB, MiB, GiB, TiB (powers of 1024), the case is ignored
 * and the unit is mandatory.
 * Returns 0, EINVAL if it is not a size or ERANGE if it is not less than
 * SIZE_MAX_BYTES. */
int size_parse_bytes(const char *str, double *bytes);
