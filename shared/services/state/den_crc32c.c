/* DenPod services — CRC-32C. See den_crc32c.h. */
#include <stdint.h>

#include "den_crc32c.h"

#define DEN_CRC32C_POLY 0x82f63b78u
#define DEN_CRC32C_MASK 0xffffffffu

uint32_t den_crc32c_begin(void)
{
    return DEN_CRC32C_MASK;
}

uint32_t den_crc32c_update(uint32_t stream, const uint8_t *data,
                           uint32_t length)
{
    uint32_t index;
    uint32_t value = stream;

    if (length == 0u) {
        return stream;
    }

    for (index = 0u; index < length; ++index) {
        uint32_t bit;
        value ^= (uint32_t)data[index];
        for (bit = 0u; bit < 8u; ++bit) {
            if ((value & 1u) != 0u) {
                value = (value >> 1) ^ DEN_CRC32C_POLY;
            } else {
                value >>= 1;
            }
        }
    }
    return value & DEN_CRC32C_MASK;
}

uint32_t den_crc32c_end(uint32_t stream)
{
    return (stream ^ DEN_CRC32C_MASK) & DEN_CRC32C_MASK;
}

uint32_t den_crc32c(const uint8_t *data, uint32_t length)
{
    return den_crc32c_end(den_crc32c_update(den_crc32c_begin(), data, length));
}
