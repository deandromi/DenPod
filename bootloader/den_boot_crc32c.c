/* den_boot_crc32c.c — see den_boot_crc32c.h. */

#include "den_boot_crc32c.h"

uint32_t den_boot_crc32c_update(uint32_t crc, const uint8_t *data, size_t length)
{
    size_t i;
    uint32_t value = crc;
    unsigned bit;

    for (i = 0u; i < length; i++) {
        value ^= (uint32_t)data[i];
        for (bit = 0u; bit < 8u; bit++) {
            /* Branchless: the mask is all ones when the low bit is set. */
            uint32_t mask = (uint32_t)0u - (value & 1u);
            value = (value >> 1) ^ (DEN_BOOT_CRC32C_POLY & mask);
        }
    }
    return value;
}

uint32_t den_boot_crc32c(const uint8_t *data, size_t length)
{
    return ~den_boot_crc32c_update(0xFFFFFFFFu, data, length);
}
