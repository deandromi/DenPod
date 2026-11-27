/* SPDX-License-Identifier: GPL-2.0-or-later */
/* CRC-32C, reflected, polynomial 0x1EDC6F41 (reflected: 0x82F63B78). */
#include "den_crc32c.h"

uint32_t den_crc32c(uint32_t seed, const void *data, size_t length)
{
    const uint8_t *bytes = (const uint8_t *)data;
    uint32_t crc = seed ^ 0xffffffffu;
    size_t i;
    unsigned int bit;

    for (i = 0; i < length; ++i) {
        crc ^= (uint32_t)bytes[i];
        for (bit = 0; bit < 8u; ++bit) {
            if ((crc & 1u) != 0u)
                crc = (crc >> 1) ^ 0x82f63b78u;
            else
                crc >>= 1;
        }
    }
    return crc ^ 0xffffffffu;
}
