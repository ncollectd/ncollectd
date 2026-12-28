/* SPDX-License-Identifier: GPL-2.0                                                   */
/* SPDX-FileCopyrightText: Copyright (C) 92, 1995-1999 Free Software Foundation, Inc. */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* CRC-32C (Castagnoli) of the data. It is the standard one, with the initial
 * value and the result inverted: the CRC of "123456789" is 0xE3069283, and
 * the one of no data is 0. It is the CRC of the crc32 instruction of SSE 4.2,
 * of iSCSI and of ext4. */
uint32_t mdb_crc32c(const void *data, size_t size);

/* The CRC in parts: crc is the CRC of the data that is before this one, 0 if
 * there is none. mdb_crc32c_update(mdb_crc32c(a, alen), b, blen) is the CRC of a
 * followed by b. */
uint32_t mdb_crc32c_update(uint32_t crc, const void *data, size_t size);

/* The same with a table, byte by byte: mdb_crc32c_update uses it if the processor
 * does not have an instruction to calculate this CRC. */
uint32_t mdb_crc32c_update_table(uint32_t crc, const void *data, size_t size);

/* True if mdb_crc32c_update uses the instruction of the processor. */
bool mdb_crc32c_hardware(void);
