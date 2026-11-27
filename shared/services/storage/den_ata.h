/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ATA: tell the drive who it is, then read sectors — with §10.9's limit as a
 * refusal rather than a longer wait.
 *
 * The protocol lives here, in the storage service, and the registers do not:
 * every access goes through struct den_ata_port, which the HAL implements with
 * the two instructions it is allowed to have (§12.3, §13.4). That is why this
 * file can be exercised on a Mac and why a register address cannot appear above
 * the HAL.
 *
 * Sectors are 512 bytes (§9.8). A 4Kn drive is refused rather than supported
 * quietly, because it would move every number in §9.7 and that is a decision.
 */
#ifndef DEN_ATA_H
#define DEN_ATA_H

#include <stdint.h>

#include "den_block.h"

/* The width is stated because this crosses an interface (§13.7). */
typedef uint8_t den_ata_status;
enum {
    DEN_ATA_OK = 0,
    DEN_ATA_IO = 1,         /* the drive reported ERR/DF, or the port gave no data */
    DEN_ATA_TIMEOUT = 2,    /* §10.9's limit expired: refuse, do not wait longer */
    DEN_ATA_PARAM = 3,      /* the caller asked for something impossible */
    DEN_ATA_NO_DRIVE = 4,   /* nothing answered, or it is not a plain ATA device */
    DEN_ATA_UNSUPPORTED = 5 /* a 4Kn drive, which §9.8's arithmetic does not cover */
};

/* Task-file registers. Only the HAL may map these to addresses (§12.3). */
enum den_ata_reg {
    DEN_ATA_REG_DATA = 0,      /* read: 16-bit data, here as two byte reads */
    DEN_ATA_REG_ERROR,         /* read: error,   write: features */
    DEN_ATA_REG_COUNT,         /* sector count, or its high byte for LBA48 */
    DEN_ATA_REG_LBA0,
    DEN_ATA_REG_LBA1,
    DEN_ATA_REG_LBA2,
    DEN_ATA_REG_LBA3,          /* device/head; the high byte of an LBA48 sector */
    DEN_ATA_REG_STATUS,        /* read: status,  write: command */
    DEN_ATA_REG_ALT_STATUS,    /* read: alt status, write: device control */
    DEN_ATA_REG_LAST
};

struct den_ata_port {
    void *context;
    uint8_t (*in8)(void *context, enum den_ata_reg reg);
    void (*out8)(void *context, enum den_ata_reg reg, uint8_t value);
    /* 400 ns after a command or a status read; may be NULL on a fast bus. */
    void (*settle)(void *context);
};

/* Milliseconds, monotonic, wrapping. The HAL supplies it; a caller cannot. */
typedef uint32_t (*den_ata_clock)(void *context);

/* §10.9: "ATA answering — ~2 s — refuse, show the room". */
#define DEN_ATA_ANSWER_MS 2000u

struct den_ata {
    struct den_ata_port port;
    den_ata_clock clock;
    void *clock_context;
    uint32_t limit_ms;
};

/* What IDENTIFY DEVICE told us. Strings are trimmed and NUL-terminated. */
struct den_ata_ident {
    den_lba_t sectors;      /* addressable sectors, 48-bit when lba48 */
    uint16_t sector_bytes;  /* 512; anything else is refused by den_ata_read */
    uint8_t lba48;
    uint8_t removable;
    char model[41];
    char serial[21];
    char firmware[9];
};

/*
 * Ask the drive who it is. Returns DEN_ATA_NO_DRIVE when the bus floats or the
 * signature says ATAPI, DEN_ATA_TIMEOUT when the deadline expires first, and
 * DEN_ATA_IO when the drive reports an error.
 */
den_ata_status den_ata_identify(const struct den_ata *ata,
                                struct den_ata_ident *out);

/*
 * Read `count` sectors (1..256) from `sector` into `buffer`. Every wait is
 * bounded by ata->limit_ms: on expiry this returns DEN_ATA_TIMEOUT, which is a
 * refusal — the caller shows the room (§8.3, §10.9) and does not retry in a
 * loop. A range outside the drive is DEN_ATA_PARAM and touches no register.
 */
den_ata_status den_ata_read(const struct den_ata *ata,
                            const struct den_ata_ident *ident,
                            den_lba_t sector, uint32_t count, void *buffer);

const char *den_ata_strerror(den_ata_status status);

#endif
