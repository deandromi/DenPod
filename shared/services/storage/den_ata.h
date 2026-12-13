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
#include "den_err.h"

/* The width is stated because this crosses an interface (§13.7). */
typedef uint8_t den_ata_status;
enum {
    DEN_ATA_OK = 0,
    DEN_ATA_IO = 1,         /* the drive reported ERR/DF, or the port gave no data */
    DEN_ATA_TIMEOUT = 2,    /* §10.9's limit expired: refuse, do not wait longer */
    DEN_ATA_PARAM = 3,      /* the caller asked for something impossible */
    DEN_ATA_NO_DRIVE = 4,   /* nothing answered, or it is not a plain ATA device */
    DEN_ATA_UNSUPPORTED = 5, /* a 4Kn drive, which §9.8's arithmetic does not cover */
    DEN_ATA_BUSY = 6        /* the request is in flight: poll again, do not spin */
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
    /* Power state (§9.7's drive budget), appended so existing positional
     * initialisers keep their meaning. `sleeping` is set when a STANDBY
     * IMMEDIATE or SLEEP command completes through den_ata_poll, and is
     * cleared when the next read, write or flush is issued: the wake is
     * transparent to the caller. The counts are completed transitions. */
    uint8_t sleeping;
    uint32_t standby_count;
    uint32_t sleep_count;
    uint64_t power_since_us;
};

typedef struct den_ata den_ata;

/* What IDENTIFY DEVICE told us. Strings are trimmed and NUL-terminated. */
struct den_ata_ident {
    den_lba_t sectors;      /* addressable sectors, 48-bit when lba48 */
    uint16_t sector_bytes;  /* 512; anything else — including 0 — is refused */
    uint8_t lba48;          /* word 83 bit 10: 48-bit addressing */
    uint8_t flush_ext;      /* word 83 bit 13: FLUSH CACHE EXT is a command */
    uint8_t removable;
    char model[41];
    char serial[21];
    char firmware[9];
};

/*
 * One transfer in flight: a read, a write, or a cache flush. §12.12 refuses a
 * spin-wait on hardware, so a disk request is a state machine driven from the
 * yield loop: begin() issues the command and poll() moves at most one sector
 * before returning. The screen keeps drawing between two polls, which a
 * `while (BSY)` never could.
 *
 * The fields are private; a caller only ever hands the struct back.
 */
struct den_ata_request {
    uint8_t *buffer;
    uint32_t count;
    uint32_t done;
    uint32_t start_ms;
    uint8_t phase;
    uint8_t write; /* 1 for a write; poll moves the bytes the other way */
    uint8_t power; /* non-data power command: 0 none, 1 standby, 2 sleep */
};

/*
 * Ask the drive who it is. Returns DEN_ATA_NO_DRIVE when the bus floats or the
 * signature says ATAPI, DEN_ATA_TIMEOUT when the deadline expires first, and
 * DEN_ATA_IO when the drive reports an error.
 */
den_ata_status den_ata_identify(const struct den_ata *ata,
                                struct den_ata_ident *out);

/*
 * Start a read of `count` sectors (1..256) from `sector` into `buffer`: the
 * command is issued, nothing is transferred. A range outside the drive, or one
 * a 28-bit drive cannot address, is DEN_ATA_PARAM and touches no register. The
 * task file is written only when the drive is ready (BSY clear, RDY set); a
 * drive that is not ready before the limit expires is DEN_ATA_TIMEOUT and the
 * command is not written.
 */
den_ata_status den_ata_begin(struct den_ata_request *request,
                             const struct den_ata *ata,
                             const struct den_ata_ident *ident, den_lba_t sector,
                             uint32_t count, void *buffer);

/*
 * The same for a write: WRITE SECTORS (0x30), or WRITE SECTORS EXT (0x34)
 * when the range reaches past the 28-bit line — which is also the rule
 * den_ata_begin applies to READ SECTORS, so a sub-2^28 transfer on a 48-bit
 * drive is still the 28-bit opcode. The buffer is the source, not the
 * destination.
 */
den_ata_status den_ata_begin_write(struct den_ata_request *request,
                                   const struct den_ata *ata,
                                   const struct den_ata_ident *ident,
                                   den_lba_t sector, uint32_t count,
                                   const void *buffer);

/*
 * FLUSH CACHE (0xE7), or FLUSH CACHE EXT (0xEA) when the drive reports both
 * 48-bit addressing (word 83 bit 10) and the extended flush command (word 83
 * bit 13) — the donor's pair in storage_ata-6g.c:1094-1099. A 48-bit drive
 * that lacks bit 13 gets 0xE7: the two opcodes flush the same cache, and a
 * drive that never implemented 0xEA answers it with ERR, so the capability
 * and not the address width picks the opcode. The device/head register is
 * written zero first (DVR=0, storage_ata-6g.c:1107), so a flush does not
 * inherit the device bits of the command before it. The drive's own write
 * cache is on the medium when this finishes. The state log's `flush` is this
 * and not a no-op (§9.5's torn tail is about the log; a lost cache is about
 * the record). The same readiness gate as den_ata_begin applies: a drive that
 * is not ready before the limit expires is DEN_ATA_TIMEOUT and no command is
 * written.
 */
den_ata_status den_ata_begin_flush(struct den_ata_request *request,
                                   const struct den_ata *ata,
                                   const struct den_ata_ident *ident);

/*
 * Non-data power commands, driven through den_ata_poll like FLUSH: begin
 * issues STANDBY IMMEDIATE (0xE0) or SLEEP (0xE6) once the drive is ready,
 * poll waits for BSY clear with RDY set, and completion sets ata->sleeping
 * and increments the matching counter. The next read, write or flush clears
 * `sleeping` when its command is issued.
 */
den_ata_status den_ata_begin_standby_request(struct den_ata_request *request,
                                             const struct den_ata *ata,
                                             const struct den_ata_ident *ident);
den_ata_status den_ata_begin_sleep_request(struct den_ata_request *request,
                                           const struct den_ata *ata,
                                           const struct den_ata_ident *ident);

/*
 * The same power transitions as one bounded call, for a caller that has no
 * request of its own to poll: the command is issued and then polled to
 * completion under ata->limit_ms (§10.9), exactly as den_ata_read drives a
 * read. `now_us` is recorded in ata->power_since_us; the deadline itself is
 * taken from ata->clock, the only clock this module trusts. Returns DEN_OK
 * when the drive has entered the state, DEN_ERR_TIMEOUT when the limit
 * expires first, and DEN_ERR_ARGUMENT for an unusable ata.
 */
den_err den_ata_begin_standby(struct den_ata *ata, uint64_t now_us);
den_err den_ata_begin_sleep(struct den_ata *ata, uint64_t now_us);

/*
 * Move the request forward and return. DEN_ATA_BUSY means "still working, come
 * back"; DEN_ATA_OK means every sector is in (or out of) the buffer, or the
 * cache is on the medium. Every wait is bounded by ata->limit_ms, and reaching
 * it is DEN_ATA_TIMEOUT — a refusal (§10.9), not a longer wait.
 */
den_ata_status den_ata_poll(struct den_ata_request *request,
                            const struct den_ata *ata);

/*
 * The same read, blocking, for the boot chain — which has nothing else to do
 * while it waits and no screen to keep alive. Everything above the boot chain
 * uses begin() and poll() (§12.12).
 */
den_ata_status den_ata_read(const struct den_ata *ata,
                            const struct den_ata_ident *ident,
                            den_lba_t sector, uint32_t count, void *buffer);

const char *den_ata_strerror(den_ata_status status);

#endif
