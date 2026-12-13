/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "den_fake_ata.h"

#include <string.h>

#define FAKE_BSY 0x80u
#define FAKE_DRDY 0x40u
#define FAKE_ERR 0x01u
#define FAKE_DRQ 0x08u
#define FAKE_DF 0x20u

static void fake_tick(struct den_fake_ata *fake)
{
    ++fake->accesses;
    fake->clock_ms += fake->clock_step_ms;
}

static void fake_put_word(uint8_t *identify, unsigned int index, uint16_t value)
{
    identify[index * 2u] = (uint8_t)(value & 0xffu);
    identify[index * 2u + 1u] = (uint8_t)(value >> 8);
}

/* A string of `words` words, each pair of characters swapped (ATA's order). */
static void fake_put_string(uint8_t *identify, unsigned int first_word,
                            const char *text, unsigned int words)
{
    unsigned long length = (unsigned long)strlen(text);
    unsigned int i;

    for (i = 0; i < words; ++i) {
        unsigned long index = (unsigned long)i * 2ul;
        char low = ' ';
        char high = ' ';

        if (index < length)
            low = text[index];
        if (index + 1ul < length)
            high = text[index + 1ul];
        identify[(first_word + i) * 2u] = (uint8_t)high;
        identify[(first_word + i) * 2u + 1u] = (uint8_t)low;
    }
}

void den_fake_ata_init(struct den_fake_ata *fake)
{
    memset(fake, 0, sizeof(*fake));
    fake->clock_step_ms = 1u;
    fake->regs[DEN_ATA_REG_STATUS] = FAKE_DRDY;
}

void den_fake_ata_set_drive(struct den_fake_ata *fake, const char *model,
                            const char *serial, const char *firmware,
                            den_lba_t sectors, uint8_t lba48)
{
    uint32_t low = (uint32_t)(sectors & 0xffffffffull);
    uint32_t high = (uint32_t)(sectors >> 32);

    memset(fake->identify, 0, sizeof(fake->identify));
    fake_put_word(fake->identify, 0u, 0x0040u);
    fake_put_string(fake->identify, 10u, serial, 10u);
    fake_put_string(fake->identify, 23u, firmware, 4u);
    fake_put_string(fake->identify, 27u, model, 20u);
    fake_put_word(fake->identify, 49u, 0x0200u); /* LBA supported */
    fake_put_word(fake->identify, 60u, (uint16_t)(low & 0xffffu));
    fake_put_word(fake->identify, 61u, (uint16_t)(low >> 16));
    if (lba48 != 0u) {
        /* Word 83 bit 10 is 48-bit addressing and bit 13 is FLUSH CACHE EXT;
         * a 48-bit drive that implements both is the ordinary case this fake
         * models. A test that wants a 48-bit drive without the extended
         * flush clears bit 13 with den_fake_ata_set_word(). */
        fake_put_word(fake->identify, 83u, 0x2400u);
        fake_put_word(fake->identify, 86u, 0x0400u);
        fake_put_word(fake->identify, 100u, (uint16_t)(low & 0xffffu));
        fake_put_word(fake->identify, 101u, (uint16_t)(low >> 16));
        fake_put_word(fake->identify, 102u, (uint16_t)(high & 0xffffu));
        fake_put_word(fake->identify, 103u, (uint16_t)(high >> 16));
    }
}

void den_fake_ata_set_28bit_drive(struct den_fake_ata *fake, den_lba_t sectors)
{
    den_fake_ata_set_drive(fake, "OLD DISK", "1", "0.1", sectors, 0u);
}

void den_fake_ata_set_word(struct den_fake_ata *fake, unsigned int index,
                           uint16_t value)
{
    fake_put_word(fake->identify, index, value);
}

uint8_t den_fake_ata_pattern(den_offset_t offset)
{
    uint32_t mix = (uint32_t)(offset * 2654435761ull) >> 13;
    return (uint8_t)(mix ^ (uint8_t)(offset >> 32));
}

static uint8_t fake_source_byte(const struct den_fake_ata *fake,
                                den_offset_t offset)
{
    if (fake->disk != NULL && offset < fake->disk_bytes)
        return fake->disk[offset];
    return den_fake_ata_pattern(offset);
}

static void fake_latch(struct den_fake_ata *fake, uint8_t value)
{
    unsigned int i;

    if (fake->latch_count == DEN_FAKE_ATA_LATCH) {
        for (i = 1; i < DEN_FAKE_ATA_LATCH; ++i)
            fake->latch[i - 1u] = fake->latch[i];
        --fake->latch_count;
    }
    fake->latch[fake->latch_count] = value;
    ++fake->latch_count;
}

/*
 * The eight latched bytes of a 48-bit command, in the order the driver wrote
 * them: count-high, sector 24..31, 32..39, 40..47, then count-low, 0..7, 8..15,
 * 16..23. Reading them back in that order is the whole point of the seam.
 */
static den_lba_t fake_lba48(const struct den_fake_ata *fake, uint32_t *count)
{
    unsigned int base = (unsigned int)fake->latch_count - DEN_FAKE_ATA_LATCH;
    den_lba_t sector;

    sector = (den_lba_t)fake->latch[base + 5u] |
             ((den_lba_t)fake->latch[base + 6u] << 8) |
             ((den_lba_t)fake->latch[base + 7u] << 16) |
             ((den_lba_t)fake->latch[base + 1u] << 24) |
             ((den_lba_t)fake->latch[base + 2u] << 32) |
             ((den_lba_t)fake->latch[base + 3u] << 40);
    *count = (uint32_t)fake->latch[base + 4u] |
             ((uint32_t)fake->latch[base] << 8);
    return sector;
}

static void fake_command(struct den_fake_ata *fake, uint8_t command)
{
    fake->offset = 0;
    fake->last_command = command;
    if (command == 0xecu) {
        fake->phase = 1u;
        fake->remaining = 512u;
        return;
    }
    if ((command == 0x24u || command == 0x34u) &&
        fake->latch_count >= DEN_FAKE_ATA_LATCH) {
        uint32_t count = 0;
        fake->last_lba = fake_lba48(fake, &count);
        if (count == 0u)
            count = 65536u; /* LBA48's 16-bit count: zero is 65,536 */
        fake->last_count = count;
        fake->phase = (uint8_t)(command == 0x34u ? 3u : 2u);
        fake->remaining = count * 512u;
        return;
    }
    if ((command == 0x20u || command == 0x30u) && fake->latch_count >= 4u) {
        unsigned int base = (unsigned int)fake->latch_count - 4u;
        uint32_t count = fake->latch[base];
        if (count == 0u)
            count = 256u; /* LBA28 encodes 256 as zero, as ATA-6 says */
        fake->last_lba =
            (den_lba_t)fake->latch[base + 1u] |
            ((den_lba_t)fake->latch[base + 2u] << 8) |
            ((den_lba_t)fake->latch[base + 3u] << 16) |
            ((den_lba_t)(fake->regs[DEN_ATA_REG_LBA3] & 0x0fu) << 24);
        fake->last_count = count;
        fake->phase = (uint8_t)(command == 0x30u ? 3u : 2u);
        fake->remaining = count * 512u;
        return;
    }
    if (command == 0xe7u || command == 0xeau) {
        /* A flush moves no data: the cache is the medium when it returns. */
        fake->phase = 0u;
        fake->remaining = 0u;
        ++fake->flushes;
    }
    if (command == 0xe0u) {
        fake->phase = 0u;
        fake->remaining = 0u;
        ++fake->standbys;
    }
    if (command == 0xe6u) {
        fake->phase = 0u;
        fake->remaining = 0u;
        ++fake->sleeps;
    }
}

static uint8_t fake_in8(void *context, enum den_ata_reg reg)
{
    struct den_fake_ata *fake = (struct den_fake_ata *)context;
    uint8_t value;

    fake_tick(fake);
    if (fake->float_bus != 0u)
        return 0u;

    switch (reg) {
    case DEN_ATA_REG_DATA: {
        den_offset_t absolute;
        if (fake->phase == 1u) {
            value = fake->identify[fake->offset];
        } else if (fake->phase == 2u) {
            absolute = fake->last_lba * 512ull + fake->offset;
            value = fake_source_byte(fake, absolute);
        } else {
            /* A write is moving the other way; the register is not readable. */
            return 0xffu;
        }
        ++fake->offset;
        if (fake->remaining > 0u)
            --fake->remaining;
        if (fake->remaining == 0u)
            fake->phase = 0u;
        return value;
    }
    case DEN_ATA_REG_STATUS:
    case DEN_ATA_REG_ALT_STATUS:
        if (reg == DEN_ATA_REG_STATUS)
            ++fake->status_reads;
        else
            ++fake->alt_status_reads;
        if (fake->busy_stuck != 0u)
            return FAKE_BSY;
        if (fake->start_busy != 0u) {
            --fake->start_busy;
            return FAKE_BSY;
        }
        if (fake->error_status != 0u)
            return (uint8_t)(FAKE_DRDY | FAKE_ERR | FAKE_DF);
        if (fake->phase == 0u && fake->shutdown_busy != 0u) {
            --fake->shutdown_busy;
            return FAKE_BSY;
        }
        if (fake->phase == 2u && fake->stall_data != 0u && fake->offset >= 512u)
            return FAKE_DRDY;
        if ((fake->phase == 1u || fake->phase == 2u || fake->phase == 3u) &&
            fake->no_ready_at_start != 0u)
            return FAKE_DRQ;
        if (fake->phase != 0u && fake->remaining > 0u)
            return (uint8_t)(FAKE_DRDY | FAKE_DRQ);
        if (fake->no_ready_at_end != 0u)
            return 0u;
        return FAKE_DRDY;
    case DEN_ATA_REG_LBA1:
        return fake->atapi != 0u ? 0x14u : 0u;
    case DEN_ATA_REG_LBA2:
        return fake->atapi != 0u ? 0xebu : 0u;
    default:
        return fake->regs[reg];
    }
}

static void fake_out8(void *context, enum den_ata_reg reg, uint8_t value)
{
    struct den_fake_ata *fake = (struct den_fake_ata *)context;

    fake_tick(fake);
    if (reg == DEN_ATA_REG_STATUS) {
        if (fake->start_busy != 0u)
            fake->command_while_busy = 1u;
        fake->regs[DEN_ATA_REG_STATUS] = FAKE_DRDY;
        fake_command(fake, value);
        return;
    }
    if (reg == DEN_ATA_REG_DATA && fake->phase == 3u) {
        den_offset_t absolute = fake->last_lba * 512ull + fake->offset;
        if (fake->disk != NULL && absolute < fake->disk_bytes)
            fake->disk[absolute] = value;
        ++fake->offset;
        ++fake->writes;
        if (fake->remaining > 0u)
            --fake->remaining;
        if (fake->remaining == 0u)
            fake->phase = 0u;
        return;
    }
    fake->regs[reg] = value;
    if (reg == DEN_ATA_REG_COUNT || reg == DEN_ATA_REG_LBA0 ||
        reg == DEN_ATA_REG_LBA1 || reg == DEN_ATA_REG_LBA2)
        fake_latch(fake, value);
}

struct den_ata_port den_fake_ata_port(struct den_fake_ata *fake)
{
    struct den_ata_port port;

    port.context = fake;
    port.in8 = fake_in8;
    port.out8 = fake_out8;
    port.settle = NULL;
    return port;
}

uint32_t den_fake_ata_clock(void *context)
{
    struct den_fake_ata *fake = (struct den_fake_ata *)context;

    return fake->clock_ms;
}
