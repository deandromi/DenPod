/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * CRC-32C (Castagnoli), the checksum §9.5 puts on every state record.
 *
 * Bitwise and table-free on purpose: a table is 1 KiB of constant data and a
 * second thing that can be wrong (§13.6's spirit — no generated data unless it
 * is measured). The cost is cycles on a 64 MB partition scanned once at boot,
 * which is why the scan streams in chunks rather than hashing the whole bank.
 */
#ifndef DEN_CRC32C_H
#define DEN_CRC32C_H

#include <stddef.h>
#include <stdint.h>

/* `seed` is the previous result, or 0 for the first chunk. */
uint32_t den_crc32c(uint32_t seed, const void *data, size_t length);

#endif
