/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * A drive that exists only in memory, so the ATA protocol can be wrong on a Mac
 * instead of on the bench (§12.17: the HAL is the only seam).
 *
 * It models the part of ATA that the protocol depends on: the task file, the
 * status bits, and the order of a 48-bit command — the high halves of the count
 * and the sector arrive first and are latched, which is why a driver that
 * writes them in the wrong order is caught here rather than by a silent read of
 * the wrong sector.
 */
#ifndef DEN_FAKE_ATA_H
#define DEN_FAKE_ATA_H

#include <stdint.h>

#include "den_ata.h"
#include "den_block.h"

/* Four registers carry the count and the three LBA bytes, twice for LBA48. */
#define DEN_FAKE_ATA_LATCH 8u

struct den_fake_ata {
    uint8_t regs[DEN_ATA_REG_LAST];

    /* identify: the 512 bytes a drive returns, built by set_drive() */
    uint8_t identify[512];

    /*
     * The drive's contents: a pattern from offset when disk is NULL. A write
     * updates it, so read-back through the same drive is the real test of the
     * write path, and `disk_bytes` is the drive the window must fit.
     */
    uint8_t *disk;
    den_offset_t disk_bytes;

    den_lba_t last_lba;
    uint32_t last_count;
    uint8_t last_command;   /* the opcode the task file ended with */

    uint32_t clock_ms;
    uint32_t clock_step_ms; /* advance per register access */
    uint32_t accesses;      /* how many register accesses were made */
    uint32_t writes;        /* bytes the host has written to DATA */
    uint32_t flushes;       /* FLUSH CACHE commands the drive received */
    uint32_t standbys;      /* STANDBY IMMEDIATE commands received */
    uint32_t sleeps;        /* SLEEP commands received */

    /*
     * Which status register the host read. Both answer the same bits, as they
     * do on a drive, but they are not interchangeable on the device: a CSD
     * read acknowledges the interrupt and a DAD read does not. Only a count
     * can tell a pre-command gate on CSD from a poll on DAD, so the fake
     * keeps one.
     */
    uint32_t status_reads;     /* reads of the command/status register */
    uint32_t alt_status_reads; /* reads of the alternate status register */

    uint8_t phase;          /* 0 idle, 1 identify, 2 read, 3 write */
    uint32_t remaining;     /* bytes left in the current transfer */
    uint32_t offset;        /* bytes already moved out of the current sector */

    uint8_t latch[DEN_FAKE_ATA_LATCH];
    uint8_t latch_count;

    uint8_t float_bus;      /* status reads 0: nothing is there */
    uint8_t busy_stuck;     /* BSY never clears: the deadline case */

    /*
     * A drive that is still spinning up: the next `start_busy` status reads
     * report BSY and clear it. `command_while_busy` records a command byte
     * that arrived during that window, which is the ordering a pre-command
     * gate exists to prevent.
     */
    uint32_t start_busy;
    uint8_t command_while_busy;

    uint8_t error_status;   /* DRDY|ERR: the drive's own refusal */
    uint8_t stall_data;     /* stops asserting DRQ after the first sector */
    uint8_t atapi;          /* the ATAPI signature in LBA1/LBA2 */

    /*
     * The gates the driver used to skip. `no_ready_at_start` reports DRQ with
     * RDY clear, for a drive still initialising — during IDENTIFY as well as a
     * transfer; `no_ready_at_end` reports neither BSY nor RDY nor DRQ after the
     * last byte (a drive between the transfer and its shutdown);
     * `shutdown_busy` keeps BSY set for that many status reads after the last
     * byte.
     */
    uint8_t no_ready_at_start;
    uint8_t no_ready_at_end;
    uint32_t shutdown_busy;
};void den_fake_ata_init(struct den_fake_ata *fake);
void den_fake_ata_set_drive(struct den_fake_ata *fake, const char *model,
                            const char *serial, const char *firmware,
                            den_lba_t sectors, uint8_t lba48);
void den_fake_ata_set_28bit_drive(struct den_fake_ata *fake, den_lba_t sectors);

/*
 * Overwrite one IDENTIFY word. The cases that are about a particular word —
 * 83/86 for LBA48, 106 and 117/118 for the logical sector size — say so here
 * instead of growing set_drive() an argument for every field a drive reports.
 */
void den_fake_ata_set_word(struct den_fake_ata *fake, unsigned int index,
                           uint16_t value);

/* The byte a sector holds when no disk image is supplied. */
uint8_t den_fake_ata_pattern(den_offset_t offset);

/* The port callbacks, ready to drop into struct den_ata_port. */
struct den_ata_port den_fake_ata_port(struct den_fake_ata *fake);

uint32_t den_fake_ata_clock(void *context);

#endif
