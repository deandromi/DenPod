/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * fuzz_settings.c — the companion's 64-byte DNST settings.bin decoder
 * (den_prefs_decode_settings_bin in firmware/den_prefs_import.c) behind
 * LLVMFuzzerTestOneInput.
 *
 * The decoder refuses the whole blob before the caller applies its first
 * field: length must be exactly 64, magic "DNST", version 1, and a CRC-32C
 * over the first 60 bytes matching the stored word at byte 60. A random
 * mutation cannot accidentally carry a valid CRC-32C, so without help the
 * field-validation code below the CRC check would never be reached. The
 * harness therefore runs four passes over the same input:
 *
 *   pass 0  the raw input at its own length — exercises the length and
 *           short-buffer refusals;
 *   pass 1  a 64-byte window (zero-padded or truncated) with the envelope
 *           untouched — exercises the magic, version and CRC refusals;
 *   pass 2  the same window with magic and version repaired — reaches the
 *           CRC check with attacker-controlled field bytes;
 *   pass 3  the same window with magic, version and CRC all repaired —
 *           reaches the per-field range validation and the EQ custom-band
 *           clamping, which is the deepest code in the decoder.
 *
 * The first input byte selects how many repairs each pass applies, so the
 * mutator explores both the refusal paths and the deep validation path.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_fuzz_common.h"
#include "den_crc32c.h"
#include "den_prefs.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    den_prefs_settings_bin out;
    uint8_t buf[DEN_PREFS_SETTINGS_BIN_BYTES];
    size_t copy;
    uint8_t mode;
    uint32_t crc;

    /* Pass 0: the raw input at its own arbitrary length. */
    (void)den_prefs_decode_settings_bin(data, size, &out);

    if (size == 0u)
    {
        return 0;
    }

    /* Build the 64-byte window: copy what the input has, zero-pad the rest. */
    copy = (size < sizeof buf) ? size : sizeof buf;
    memcpy(buf, data, copy);
    if (copy < sizeof buf)
    {
        memset(buf + copy, 0, sizeof buf - copy);
    }

    /* data[0] picks the repair level: 0 = none, 1 = magic, 2 = magic+version,
     * 3 = magic+version+CRC. The field bytes (8..59) always come from the
     * input, so the mutator controls every validated field. */
    mode = (uint8_t)(data[0] % 4u);

    /* Pass 1: envelope untouched. */
    (void)den_prefs_decode_settings_bin(buf, sizeof buf, &out);

    if (mode >= 1u)
    {
        /* "DNST" little-endian = 0x54534E44. */
        buf[0] = 0x44u;
        buf[1] = 0x4Eu;
        buf[2] = 0x53u;
        buf[3] = 0x54u;
        /* Pass 2: magic repaired, version and CRC still hostile. */
        (void)den_prefs_decode_settings_bin(buf, sizeof buf, &out);
    }
    if (mode >= 2u)
    {
        buf[4] = (uint8_t)(DEN_PREFS_SETTINGS_BIN_VERSION & 0xFFu);
        buf[5] = (uint8_t)(DEN_PREFS_SETTINGS_BIN_VERSION >> 8);
        (void)den_prefs_decode_settings_bin(buf, sizeof buf, &out);
    }
    if (mode >= 3u)
    {
        crc = den_crc32c(0u, buf, 60u);
        buf[60] = (uint8_t)(crc & 0xFFu);
        buf[61] = (uint8_t)((crc >> 8) & 0xFFu);
        buf[62] = (uint8_t)((crc >> 16) & 0xFFu);
        buf[63] = (uint8_t)((crc >> 24) & 0xFFu);
        /* Pass 3: fully valid envelope, hostile field bytes. This reaches
         * the range checks on bytes 8..17, 23, 32..35 and the EQ band
         * clamping at bytes 18..22. */
        (void)den_prefs_decode_settings_bin(buf, sizeof buf, &out);
    }
    return 0;
}
