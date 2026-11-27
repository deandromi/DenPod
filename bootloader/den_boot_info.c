/* den_boot_info.c — see den_boot_info.h. */

#include "den_boot_info.h"

#include "den_crc32c.h"

#define OFF_MAGIC 0u
#define OFF_VERSION 8u
#define OFF_SIZE 10u
#define OFF_BOARD 12u
#define OFF_SLOT 16u
#define OFF_LOAD 20u
#define OFF_LENGTH 24u
#define OFF_KEY_ID 28u
#define OFF_VERIFIED 30u
#define OFF_SHA256 32u
#define OFF_GENERATION 64u
#define OFF_REASON 68u
#define OFF_CRC 124u

static void put_u16(uint8_t *block, uint32_t at, uint16_t value)
{
    block[at] = (uint8_t)(value & 0xFFu);
    block[at + 1u] = (uint8_t)(value >> 8);
}

static void put_u32(uint8_t *block, uint32_t at, uint32_t value)
{
    put_u16(block, at, (uint16_t)(value & 0xFFFFu));
    put_u16(block, at + 2u, (uint16_t)(value >> 16));
}

static uint16_t get_u16(const uint8_t *block, uint32_t at)
{
    return (uint16_t)((uint16_t)block[at] | ((uint16_t)block[at + 1u] << 8));
}

static uint32_t get_u32(const uint8_t *block, uint32_t at)
{
    return (uint32_t)get_u16(block, at) | ((uint32_t)get_u16(block, at + 2u) << 16);
}

void den_boot_info_build(den_boot_info *info, uint32_t board_id, uint32_t slot,
                         uint32_t load_address, uint32_t image_length,
                         const uint8_t image_sha256[32], uint16_t key_id,
                         uint8_t verified, uint32_t state_generation, uint32_t last_reason)
{
    uint32_t i;

    if (info == 0) {
        return;
    }
    info->board_id = board_id;
    info->slot = slot;
    info->load_address = load_address;
    info->image_length = image_length;
    info->key_id = key_id;
    info->verified = (verified != 0u) ? 1u : 0u;
    info->reserved0 = 0u;
    info->state_generation = state_generation;
    info->last_reason = last_reason;
    for (i = 0u; i < 32u; i++) {
        info->image_sha256[i] = (image_sha256 != 0) ? image_sha256[i] : 0u;
    }
}

den_refusal den_boot_info_encode(const den_boot_info *info, uint8_t block[DEN_BOOT_INFO_BYTES])
{
    uint32_t i;

    if ((info == 0) || (block == 0)) {
        return DEN_REFUSE_ARGUMENT;
    }
    for (i = 0u; i < DEN_BOOT_INFO_BYTES; i++) {
        block[i] = 0u;
    }
    for (i = 0u; i < 8u; i++) {
        block[OFF_MAGIC + i] = (uint8_t)DEN_BOOT_INFO_MAGIC[i];
    }
    put_u16(block, OFF_VERSION, DEN_BOOT_INFO_VERSION);
    put_u16(block, OFF_SIZE, (uint16_t)DEN_BOOT_INFO_BYTES);
    put_u32(block, OFF_BOARD, info->board_id);
    put_u32(block, OFF_SLOT, info->slot);
    put_u32(block, OFF_LOAD, info->load_address);
    put_u32(block, OFF_LENGTH, info->image_length);
    put_u16(block, OFF_KEY_ID, info->key_id);
    block[OFF_VERIFIED] = (info->verified != 0u) ? 1u : 0u;
    for (i = 0u; i < 32u; i++) {
        block[OFF_SHA256 + i] = info->image_sha256[i];
    }
    put_u32(block, OFF_GENERATION, info->state_generation);
    put_u32(block, OFF_REASON, info->last_reason);
    /* The CRC covers the bytes before its own field, and they are contiguous: one
     * chunk, first-chunk seed. §9.5's module is the only CRC-32C in the tree. */
    put_u32(block, OFF_CRC, den_crc32c(0u, block, OFF_CRC));
    return DEN_REFUSE_NONE;
}

den_refusal den_boot_info_decode(const uint8_t block[DEN_BOOT_INFO_BYTES], den_boot_info *info)
{
    uint32_t i;

    if ((block == 0) || (info == 0)) {
        return DEN_REFUSE_ARGUMENT;
    }
    for (i = 0u; i < 8u; i++) {
        if (block[OFF_MAGIC + i] != (uint8_t)DEN_BOOT_INFO_MAGIC[i]) {
            return DEN_REFUSE_BOOT_INFO;
        }
    }
    if (get_u16(block, OFF_VERSION) != DEN_BOOT_INFO_VERSION) {
        return DEN_REFUSE_BOOT_INFO;
    }
    if (get_u16(block, OFF_SIZE) != (uint16_t)DEN_BOOT_INFO_BYTES) {
        return DEN_REFUSE_BOOT_INFO;
    }
    if (den_crc32c(0u, block, OFF_CRC) != get_u32(block, OFF_CRC)) {
        return DEN_REFUSE_BOOT_INFO;
    }
    if (block[OFF_VERIFIED] > 1u) {
        return DEN_REFUSE_BOOT_INFO;
    }

    info->board_id = get_u32(block, OFF_BOARD);
    info->slot = get_u32(block, OFF_SLOT);
    info->load_address = get_u32(block, OFF_LOAD);
    info->image_length = get_u32(block, OFF_LENGTH);
    info->key_id = get_u16(block, OFF_KEY_ID);
    info->verified = block[OFF_VERIFIED];
    info->reserved0 = 0u;
    for (i = 0u; i < 32u; i++) {
        info->image_sha256[i] = block[OFF_SHA256 + i];
    }
    info->state_generation = get_u32(block, OFF_GENERATION);
    info->last_reason = get_u32(block, OFF_REASON);
    return DEN_REFUSE_NONE;
}
