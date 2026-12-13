/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ATA identification and PIO sector reads. See den_ata.h.
 *
 * Two properties are the reason this is one file and not three:
 *
 *  - Every wait ends in exactly one of three ways: the drive answered, the
 *    drive reported an error, or the deadline expired. There is no fourth
 *    ("it usually answers") and no loop that ignores the clock (§10.9).
 *  - No byte of an LBA passes through a 32-bit intermediate (§9.8).
 */
#include "den_ata.h"

#include <stddef.h>

#define DEN_ATA_STATUS_BSY 0x80u
#define DEN_ATA_STATUS_DRDY 0x40u
#define DEN_ATA_STATUS_DF 0x20u
#define DEN_ATA_STATUS_DRQ 0x08u
#define DEN_ATA_STATUS_ERR 0x01u

#define DEN_ATA_COMMAND_IDENTIFY 0xecu
#define DEN_ATA_COMMAND_READ 0x20u
#define DEN_ATA_COMMAND_READ_LBA48 0x24u
#define DEN_ATA_COMMAND_WRITE 0x30u
#define DEN_ATA_COMMAND_WRITE_LBA48 0x34u
#define DEN_ATA_COMMAND_FLUSH 0xe7u
#define DEN_ATA_COMMAND_FLUSH_LBA48 0xeau
#define DEN_ATA_COMMAND_STANDBY 0xE0u
#define DEN_ATA_COMMAND_SLEEP 0xE6u
#define DEN_ATA_DEVICE_LBA 0x40u

#define DEN_ATA_IDENTIFY_BYTES 512u

/* The request's phases (§12.12): issued, waiting, moving, confirming, flush. */
#define DEN_ATA_PHASE_IDLE 0u
#define DEN_ATA_PHASE_READY 1u
#define DEN_ATA_PHASE_SECTOR 2u
#define DEN_ATA_PHASE_FINISH 3u
#define DEN_ATA_PHASE_DONE 4u
#define DEN_ATA_PHASE_FLUSH 5u
#define DEN_ATA_PHASE_POWER 6u
#define DEN_ATA_POWER_NONE 0u
#define DEN_ATA_POWER_STANDBY 1u
#define DEN_ATA_POWER_SLEEP 2u
#define DEN_ATA_SECTOR_BYTES 512u

/* The 28-bit ceiling, where the old command cannot reach (§9.8). */
#define DEN_ATA_LBA28_LIMIT (1ull << 28)

/*
 * Is this struct fit to drive the protocol? Everything begin, poll and
 * identify dereference is checked here, so a caller's zeroed struct is a
 * refused request (§13.7's PARAM) and not a jump through a null function
 * pointer. The registers are the HAL's; the clock and the limit are the
 * caller's, and neither has a default.
 */
static den_ata_status den_ata_ready(const struct den_ata *ata)
{
    if (ata == NULL || ata->port.in8 == NULL || ata->port.out8 == NULL ||
        ata->clock == NULL || ata->limit_ms == 0u)
        return DEN_ATA_PARAM;
    return DEN_ATA_OK;
}

/*
 * The power state lives on the caller's struct, which the const-qualified
 * poll and begin signatures borrow. Issuing a data command is the wake, so
 * clearing `sleeping` here is what makes it transparent.
 */
static void den_ata_clear_sleeping(const struct den_ata *ata)
{
    struct den_ata *mutable_ata = (struct den_ata *)ata;

    mutable_ata->sleeping = 0u;
}

static uint8_t den_ata_in(const struct den_ata *ata, enum den_ata_reg reg)
{
    return ata->port.in8(ata->port.context, reg);
}

static void den_ata_out(const struct den_ata *ata, enum den_ata_reg reg,
                        uint8_t value)
{
    ata->port.out8(ata->port.context, reg, value);
}

static void den_ata_settle(const struct den_ata *ata)
{
    if (ata->port.settle != NULL)
        ata->port.settle(ata->port.context);
}

/*
 * The alternate status register, not the command/status one: every RDY/DRQ/ERR
 * wait polls ATA_PIO_DAD (ata_wait_for_rdy, ata_wait_for_start_of_transfer and
 * the end-of-transfer gate in storage_ata-6g.c:117-146), reading it has no
 * side effect, and it is the register a drive answers at any point in a PIO
 * transfer. The command register stays the write side of a command byte. The
 * one exception is the pre-command BSY gate below, which the donor reads from
 * the command/status register instead (storage_ata-6g.c:106-118).
 */
static uint8_t den_ata_status_now(const struct den_ata *ata)
{
    uint8_t status = den_ata_in(ata, DEN_ATA_REG_ALT_STATUS);
    den_ata_settle(ata);
    return status;
}

/* §10.9 in one function: the only way to keep waiting is to be under the limit. */
static uint8_t den_ata_expired(const struct den_ata *ata, uint32_t start)
{
    uint32_t now = ata->clock(ata->clock_context);
    return (uint8_t)((uint32_t)(now - start) >= ata->limit_ms ? 1u : 0u);
}

/*
 * BSY clear, and nothing else. This is the gate before a command register
 * write: a drive that has not finished the previous command ignores the next
 * one, and IDENTIFY must not wait for RDY here, because an ATAPI device and a
 * drive that is still initialising hold RDY clear while their signature is
 * already readable. ERR/DF are deliberately not inspected: they report the
 * command that just finished and the command register clears them, so the
 * error belongs to the request's poll and not to the gate before it. §10.9
 * bounds the loop.
 *
 * The command/status register (CSD), not the alternate one (DAD): this is the
 * gate before a command-register write, and the donor's ata_wait_for_not_bsy
 * reads ATA_CSD and settles after it (storage_ata-6g.c:106-118). On the 6G's
 * controller the CSD read is also the one that acknowledges the drive's
 * interrupt, which is the state the following command write expects; every
 * other wait here stays on DAD, exactly because those polls must not
 * acknowledge anything.
 */
static den_ata_status den_ata_wait_not_bsy(const struct den_ata *ata,
                                           uint32_t start)
{
    for (;;) {
        uint8_t status = den_ata_in(ata, DEN_ATA_REG_STATUS);

        den_ata_settle(ata);
        if ((status & DEN_ATA_STATUS_BSY) == 0u)
            return DEN_ATA_OK;
        if (den_ata_expired(ata, start) != 0u)
            return DEN_ATA_TIMEOUT;
    }
}

/*
 * COMMAND-READY: BSY clear and RDY set, the two bits the donor's
 * ata_wait_for_rdy asks for before it writes a task file
 * (storage_ata-6g.c). ERR/DF belong to the previous command — the command
 * register clears them — so they do not stop the next one; the request's poll
 * is where a drive's refusal is reported.
 */
static den_ata_status den_ata_wait_ready(const struct den_ata *ata,
                                         uint32_t start, uint8_t *status_out)
{
    uint8_t status;

    for (;;) {
        status = den_ata_status_now(ata);
        if ((status & (DEN_ATA_STATUS_BSY | DEN_ATA_STATUS_DRDY)) ==
            DEN_ATA_STATUS_DRDY) {
            if (status_out != NULL)
                *status_out = status;
            return DEN_ATA_OK;
        }
        if (den_ata_expired(ata, start) != 0u)
            return DEN_ATA_TIMEOUT;
    }
}

/*
 * IDENTIFY's signature gate: BSY clear, no more. RDY is not required — the
 * drive this check exists to refuse (ATAPI, SATA) is exactly the one that
 * answers with RDY clear and its signature in LBA1/LBA2 — but ERR/DF is the
 * drive's own refusal and ends the wait as DEN_ATA_IO.
 */
static den_ata_status den_ata_wait_identify_ready(const struct den_ata *ata,
                                                   uint32_t start,
                                                   uint8_t *status_out)
{
    uint8_t status;

    for (;;) {
        status = den_ata_status_now(ata);
        if ((status & DEN_ATA_STATUS_BSY) == 0u) {
            if ((status & (DEN_ATA_STATUS_ERR | DEN_ATA_STATUS_DF)) != 0u)
                return DEN_ATA_IO;
            if (status_out != NULL)
                *status_out = status;
            return DEN_ATA_OK;
        }
        if (den_ata_expired(ata, start) != 0u)
            return DEN_ATA_TIMEOUT;
    }
}

/*
 * The start of IDENTIFY's data: DRQ with BSY clear. The donor's
 * ata_wait_for_start_of_transfer() asks for DRQ, and ATA-8 has the drive
 * assert it when the 512 bytes are in its buffer whether or not it has
 * finished initialising. Waiting for RDY here refused a slow drive that had
 * every byte ready.
 */
static den_ata_status den_ata_wait_identify_data(const struct den_ata *ata,
                                                  uint32_t start,
                                                  uint8_t *status_out)
{
    uint8_t status;

    for (;;) {
        status = den_ata_status_now(ata);
        if ((status & DEN_ATA_STATUS_BSY) == 0u) {
            if ((status & (DEN_ATA_STATUS_ERR | DEN_ATA_STATUS_DF)) != 0u)
                return DEN_ATA_IO;
            if ((status & DEN_ATA_STATUS_DRQ) != 0u) {
                if (status_out != NULL)
                    *status_out = status;
                return DEN_ATA_OK;
            }
        }
        if (den_ata_expired(ata, start) != 0u)
            return DEN_ATA_TIMEOUT;
    }
}

/*
 * After the last IDENTIFY byte the drive drops DRQ and stops being busy. A
 * command written into that window is the one the drive has not accepted yet.
 */
static den_ata_status den_ata_wait_identify_done(const struct den_ata *ata,
                                                  uint32_t start)
{
    uint8_t status;

    for (;;) {
        status = den_ata_status_now(ata);
        if ((status & (DEN_ATA_STATUS_BSY | DEN_ATA_STATUS_DRQ)) == 0u) {
            if ((status & (DEN_ATA_STATUS_ERR | DEN_ATA_STATUS_DF)) != 0u)
                return DEN_ATA_IO;
            return DEN_ATA_OK;
        }
        if (den_ata_expired(ata, start) != 0u)
            return DEN_ATA_TIMEOUT;
    }
}

static uint16_t den_ata_word(const uint8_t *data, unsigned int index)
{
    const uint8_t *p = data + (unsigned long)(index * 2u);

    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/*
 * An ATA string is stored with each 16-bit word's two bytes swapped, which is
 * visible here as adjacency: "AB" arrives as 'B','A'.
 */
static void den_ata_string(char *out, unsigned int out_size, const uint8_t *data,
                           unsigned int first_word, unsigned int words)
{
    unsigned int i;
    unsigned int written = 0;

    for (i = 0; i < words; ++i) {
        const uint8_t *p = data + (unsigned long)((first_word + i) * 2u);
        if (written + 2u < out_size) {
            out[written] = (char)p[1];
            out[written + 1u] = (char)p[0];
        }
        written += 2u;
    }
    if (written > out_size - 1u)
        written = out_size - 1u;
    while (written > 0u &&
           (out[written - 1u] == ' ' || out[written - 1u] == '\0'))
        --written;
    out[written] = '\0';
}

static void den_ata_read_identify(const struct den_ata *ata, uint8_t *data)
{
    unsigned int i;

    for (i = 0; i < DEN_ATA_IDENTIFY_BYTES; ++i)
        data[i] = den_ata_in(ata, DEN_ATA_REG_DATA);
}

static void den_ata_parse_identify(const uint8_t *data,
                                   struct den_ata_ident *out)
{
    uint16_t word_83 = den_ata_word(data, 83u);
    uint16_t logical = den_ata_word(data, 106u);
    den_lba_t lba48_sectors;
    den_lba_t lba28_sectors;

    /*
     * Word 83 bit 10 is the 48-bit feature; bit 13 is FLUSH CACHE EXT, which
     * is a command of its own and not implied by the addressing. It is read
     * alone: some drives leave word 86 bit 10 (the enabled bit) clear while
     * the 48-bit commands answer, and the donor (storage_ata-6g.c) asks word
     * 83 only. The count is still checked below, so a drive that claims the
     * feature with no 48-bit count falls back to its 28-bit one.
     */
    out->lba48 = (uint8_t)((word_83 & 0x0400u) != 0u ? 1u : 0u);
    out->flush_ext = (uint8_t)((word_83 & 0x2000u) != 0u ? 1u : 0u);
    out->removable =
        (uint8_t)((den_ata_word(data, 0u) & 0x0080u) != 0u ? 1u : 0u);

    /*
     * Word 106 bits 15:14 equal 01 and bit 12 is set when the logical sector
     * is not 512 bytes; words 117/118 then give its size in 16-bit words, low
     * word first. Both bits are tested together (0xD000 == 0x5000), which is
     * ATA-8's rule and the donor's own test in storage_ata-6g.c:1226 — testing
     * bit 12 alone accepted a report ATA-8 has already marked invalid. The old
     * code read 118 as the low half: a 256-word (512-byte) report became 65536
     * and was refused as 4Kn, and a real 4Kn report became 4096 bytes and was
     * recorded as a size no drive has. Recorded as it is, so den_ata_read can
     * refuse it rather than read a 4Kn drive as eight 512-byte sectors.
     *
     * A report that says "not 512" and then gives zero words is malformed: a
     * truncated IDENTIFY, or a drive that set bit 12 and never filled
     * 117/118. Keeping 512 there was the driver inventing the one number
     * §9.8's arithmetic rests on, and the drive would have been read as eight
     * 512-byte sectors of a 4Kn one. Zero is recorded instead, which is not a
     * size: den_ata_transfer_ready() and den_disk refuse anything but 512
     * with DEN_ATA_UNSUPPORTED.
     */
    out->sector_bytes = 512u;
    if ((logical & 0xD000u) == 0x5000u) {
        uint32_t words = (uint32_t)den_ata_word(data, 117u) |
                         ((uint32_t)den_ata_word(data, 118u) << 16);
        uint64_t bytes = (uint64_t)words * 2ull;

        if (bytes == 0ull || bytes > 0xffffull)
            out->sector_bytes = 0u;
        else if (bytes != 512ull)
            out->sector_bytes = (uint16_t)bytes;
    }

    lba48_sectors = (den_lba_t)((uint32_t)den_ata_word(data, 100u) |
                                ((uint32_t)den_ata_word(data, 101u) << 16)) |
                    ((den_lba_t)((uint32_t)den_ata_word(data, 102u) |
                                 ((uint32_t)den_ata_word(data, 103u) << 16))
                     << 32);
    lba28_sectors = (den_lba_t)den_ata_word(data, 60u) |
                    ((den_lba_t)den_ata_word(data, 61u) << 16);

    if (out->lba48 != 0u && lba48_sectors != 0ull) {
        out->sectors = lba48_sectors;
    } else {
        out->lba48 = 0u;
        out->sectors = lba28_sectors;
    }

    den_ata_string(out->serial, sizeof(out->serial), data, 10u, 10u);
    den_ata_string(out->firmware, sizeof(out->firmware), data, 23u, 4u);
    den_ata_string(out->model, sizeof(out->model), data, 27u, 20u);
}

den_ata_status den_ata_identify(const struct den_ata *ata,
                                struct den_ata_ident *out)
{
    uint8_t data[DEN_ATA_IDENTIFY_BYTES];
    uint8_t status;
    den_ata_status result;
    uint32_t start;

    if (den_ata_ready(ata) != DEN_ATA_OK || out == NULL)
        return DEN_ATA_PARAM;

    start = ata->clock(ata->clock_context);

    /*
     * The command register is written only while BSY is clear: a drive that is
     * still spinning up (the 6G HDD takes about two seconds) or finishing the
     * previous command ignores it, and the ignored IDENTIFY is then answered
     * by nothing at all. §10.9's limit is the whole wait.
     */
    result = den_ata_wait_not_bsy(ata, start);
    if (result != DEN_ATA_OK)
        return result;

    den_ata_out(ata, DEN_ATA_REG_LBA3, 0u);
    den_ata_settle(ata);
    den_ata_out(ata, DEN_ATA_REG_STATUS, DEN_ATA_COMMAND_IDENTIFY);
    den_ata_settle(ata);

    status = den_ata_status_now(ata);
    /* A floating bus reads as zero; a drive always leaves one of these set. */
    if (status == 0u)
        return DEN_ATA_NO_DRIVE;

    /*
     * The signature gate. Waiting for RDY here was the old refusal: a drive
     * that is initialising, and every ATAPI device, holds RDY clear while its
     * signature is already in LBA1/LBA2.
     */
    result = den_ata_wait_identify_ready(ata, start, &status);
    if (result != DEN_ATA_OK)
        return result;

    /* ATAPI and SATA signatures live in LBA1/LBA2; neither is our drive. */
    if (den_ata_in(ata, DEN_ATA_REG_LBA1) != 0u ||
        den_ata_in(ata, DEN_ATA_REG_LBA2) != 0u)
        return DEN_ATA_NO_DRIVE;

    /*
     * The data gate: DRQ with BSY clear. The donor's
     * ata_wait_for_start_of_transfer() asks for DRQ and ATA-8 has the drive
     * raise it when the 512 bytes are buffered; RDY is not part of it.
     */
    result = den_ata_wait_identify_data(ata, start, &status);
    if (result != DEN_ATA_OK)
        return result;

    den_ata_read_identify(ata, data);

    /* The drive is not free until it has dropped DRQ. */
    result = den_ata_wait_identify_done(ata, start);
    if (result != DEN_ATA_OK)
        return result;

    den_ata_parse_identify(data, out);
    den_ata_clear_sleeping(ata);
    return DEN_ATA_OK;
}

/*
 * ATA-6's order for a 48-bit command: the high halves first, then the device
 * register, then the low halves, then the command. A drive latches the high
 * bytes as they arrive, which is why an emulated port must see them here and
 * not only at the end. `command` is 0x24 for a read and 0x34 for a write: the
 * task file is the same and only the command byte says which way the data goes.
 *
 * The count is 16 bits split across two writes. Sending zero for the high half
 * always is the bug that read 65,536 sectors for a 256-sector request: the
 * sector count register encodes 256 as 0x0100, not as 0x0000.
 */
static void den_ata_write_lba48(const struct den_ata *ata, den_lba_t sector,
                                uint32_t count, uint8_t command)
{
    uint8_t task[6];

    den_block_split_lba48(sector, task);

    den_ata_out(ata, DEN_ATA_REG_COUNT,
                (uint8_t)((count >> 8) & 0xffu)); /* count, high half */
    den_ata_out(ata, DEN_ATA_REG_LBA0, task[3]);      /* sector 24..31 */
    den_ata_out(ata, DEN_ATA_REG_LBA1, task[4]);      /* sector 32..39 */
    den_ata_out(ata, DEN_ATA_REG_LBA2, task[5]);      /* sector 40..47 */
    den_ata_settle(ata);

    den_ata_out(ata, DEN_ATA_REG_LBA3, DEN_ATA_DEVICE_LBA);
    den_ata_out(ata, DEN_ATA_REG_COUNT, (uint8_t)(count & 0xffu));
    den_ata_out(ata, DEN_ATA_REG_LBA0, task[0]);
    den_ata_out(ata, DEN_ATA_REG_LBA1, task[1]);
    den_ata_out(ata, DEN_ATA_REG_LBA2, task[2]);
    den_ata_settle(ata);

    den_ata_out(ata, DEN_ATA_REG_STATUS, command);
}

static void den_ata_write_lba28(const struct den_ata *ata, den_lba_t sector,
                                uint32_t count, uint8_t command)
{
    den_ata_out(ata, DEN_ATA_REG_COUNT, (uint8_t)(count & 0xffu));
    den_ata_out(ata, DEN_ATA_REG_LBA0, (uint8_t)(sector & 0xffull));
    den_ata_out(ata, DEN_ATA_REG_LBA1, (uint8_t)((sector >> 8) & 0xffull));
    den_ata_out(ata, DEN_ATA_REG_LBA2, (uint8_t)((sector >> 16) & 0xffull));
    den_ata_out(ata, DEN_ATA_REG_LBA3,
                (uint8_t)(DEN_ATA_DEVICE_LBA |
                          (uint8_t)((sector >> 24) & 0x0full)));
    den_ata_settle(ata);
    den_ata_out(ata, DEN_ATA_REG_STATUS, command);
}

/*
 * The checks every transfer shares. The LBA48 ceiling is checked on the drive
 * and not only on the request: an identification that claimed more sectors
 * than the command can name is a caller's bad ident, and issuing a 48-bit
 * command with the top bits truncated would read the wrong place rather than
 * refuse. Nothing is written to the port before this returns.
 */
static den_ata_status den_ata_transfer_ready(
    const struct den_ata *ata, const struct den_ata_ident *ident,
    den_lba_t sector, uint32_t count)
{
    if (den_ata_ready(ata) != DEN_ATA_OK || ident == NULL)
        return DEN_ATA_PARAM;
    if (count == 0u || count > DEN_BLOCK_MAX_SECTORS)
        return DEN_ATA_PARAM;
    if (ident->sectors > DEN_BLOCK_LBA48_LIMIT)
        return DEN_ATA_PARAM;
    if (!den_block_range_within(sector, count, ident->sectors))
        return DEN_ATA_PARAM;
    if (ident->sector_bytes != 512u)
        return DEN_ATA_UNSUPPORTED;
    if (ident->lba48 == 0u
        && (ident->sectors > DEN_ATA_LBA28_LIMIT
            || !den_block_range_within(sector, count, DEN_ATA_LBA28_LIMIT)))
        return DEN_ATA_PARAM;
    return DEN_ATA_OK;
}

static den_ata_status den_ata_begin_transfer(
    struct den_ata_request *request, const struct den_ata *ata,
    const struct den_ata_ident *ident, den_lba_t sector, uint32_t count,
    void *buffer, uint8_t write)
{
    if (request == NULL || buffer == NULL)
        return DEN_ATA_PARAM;

    den_ata_status status = den_ata_transfer_ready(ata, ident, sector, count);
    if (status != DEN_ATA_OK)
        return status;

    request->buffer = (uint8_t *)buffer;
    request->count = count;
    request->done = 0u;
    request->write = write;
    request->power = DEN_ATA_POWER_NONE;
    request->phase = DEN_ATA_PHASE_READY;
    request->start_ms = ata->clock(ata->clock_context);

    /*
     * The command gate: the task file may only be written to a drive that is
     * not busy and has said it is ready (the donor's ata_wait_for_rdy). It
     * comes after the range checks above, so a refused request still touches
     * no register, and it spends the request's own deadline: a drive that
     * never becomes ready is §10.9's refusal here, not a command the drive
     * ignores.
     */
    status = den_ata_wait_ready(ata, request->start_ms, NULL);
    if (status != DEN_ATA_OK) {
        /* No command was written, so the request must not look in flight. */
        request->phase = DEN_ATA_PHASE_IDLE;
        return status;
    }

    /*
     * The 48-bit commands are for what only they can name: a range whose end
     * lies past the 28-bit line. Everything below it goes out as READ/WRITE
     * SECTORS (0x20/0x30) even on an LBA48 drive — the donor's choice (ata.c's
     * read/write, storage_ata-6g.c), and the one CF and iFlash adapters need,
     * since several of them answer the 48-bit opcodes with ERR while the
     * 28-bit task file is exactly the one they emulate.
     */
    uint8_t lba48 = 0u;
    uint8_t command;

    if (ident->lba48 != 0u && (sector + count) > DEN_ATA_LBA28_LIMIT)
        lba48 = 1u;

    if (write != 0u)
        command = lba48 != 0u ? DEN_ATA_COMMAND_WRITE_LBA48
                              : DEN_ATA_COMMAND_WRITE;
    else
        command = lba48 != 0u ? DEN_ATA_COMMAND_READ_LBA48
                              : DEN_ATA_COMMAND_READ;
    if (lba48 != 0u)
        den_ata_write_lba48(ata, sector, count, command);
    else
        den_ata_write_lba28(ata, sector, count, command);
    den_ata_settle(ata);
    den_ata_clear_sleeping(ata);
    return DEN_ATA_OK;
}

den_ata_status den_ata_begin(struct den_ata_request *request,
                             const struct den_ata *ata,
                             const struct den_ata_ident *ident, den_lba_t sector,
                             uint32_t count, void *buffer)
{
    return den_ata_begin_transfer(request, ata, ident, sector, count, buffer,
                                  0u);
}

den_ata_status den_ata_begin_write(struct den_ata_request *request,
                                   const struct den_ata *ata,
                                   const struct den_ata_ident *ident,
                                   den_lba_t sector, uint32_t count,
                                   const void *buffer)
{
    return den_ata_begin_transfer(request, ata, ident, sector, count,
                                  (void *)buffer, 1u);
}

den_ata_status den_ata_begin_flush(struct den_ata_request *request,
                                   const struct den_ata *ata,
                                   const struct den_ata_ident *ident)
{
    den_ata_status status;

    if (request == NULL)
        return DEN_ATA_PARAM;
    if (den_ata_ready(ata) != DEN_ATA_OK || ident == NULL)
        return DEN_ATA_PARAM;
    if (ident->sector_bytes != 512u)
        return DEN_ATA_UNSUPPORTED;

    request->buffer = NULL;
    request->count = 0u;
    request->done = 0u;
    request->write = 0u;
    request->power = DEN_ATA_POWER_NONE;
    request->phase = DEN_ATA_PHASE_FLUSH;
    request->start_ms = ata->clock(ata->clock_context);

    /* FLUSH CACHE is a command too: the same gate as begin_transfer. */
    status = den_ata_wait_ready(ata, request->start_ms, NULL);
    if (status != DEN_ATA_OK) {
        /* No command was written, so the request must not look in flight. */
        request->phase = DEN_ATA_PHASE_IDLE;
        return status;
    }

    /*
     * A flush names no sector, so the device/head register is written zero
     * before the opcode (DVR=0, storage_ata-6g.c:1107). Without it the drive
     * inherits the device bits of the command before it — the 0x40 that a
     * 48-bit read leaves there, or a master/slave bit from an earlier setup.
     */
    den_ata_out(ata, DEN_ATA_REG_LBA3, 0u);
    den_ata_settle(ata);

    /*
     * FLUSH CACHE EXT is a 48-bit command that a 48-bit drive need not
     * implement: word 83 bit 13 is the capability, and some drives answer
     * 0xEA with ERR. The donor issues 0xEA only when the drive reports both
     * (storage_ata-6g.c:1094-1099); otherwise 0xE7 flushes the same cache.
     */
    den_ata_out(ata, DEN_ATA_REG_STATUS,
                ident->lba48 != 0u && ident->flush_ext != 0u
                    ? DEN_ATA_COMMAND_FLUSH_LBA48
                    : DEN_ATA_COMMAND_FLUSH);
    den_ata_settle(ata);
    den_ata_clear_sleeping(ata);
    return DEN_ATA_OK;
}

/*
 * A non-data power command (STANDBY IMMEDIATE, SLEEP): the same readiness
 * gate and the same completion shape as FLUSH, with no sector and no buffer.
 * `ident` may be NULL for the one-shot calls below, which have no ident to
 * check; when it is present the sector size is refused as everywhere else.
 */
static den_ata_status den_ata_begin_power(
    struct den_ata_request *request, const struct den_ata *ata,
    const struct den_ata_ident *ident, uint8_t command, uint8_t power)
{
    den_ata_status status;

    if (request == NULL)
        return DEN_ATA_PARAM;
    if (den_ata_ready(ata) != DEN_ATA_OK)
        return DEN_ATA_PARAM;
    if (ident != NULL && ident->sector_bytes != 512u)
        return DEN_ATA_UNSUPPORTED;

    request->buffer = NULL;
    request->count = 0u;
    request->done = 0u;
    request->write = 0u;
    request->power = power;
    request->phase = DEN_ATA_PHASE_POWER;
    request->start_ms = ata->clock(ata->clock_context);

    status = den_ata_wait_ready(ata, request->start_ms, NULL);
    if (status != DEN_ATA_OK) {
        request->phase = DEN_ATA_PHASE_IDLE;
        request->power = DEN_ATA_POWER_NONE;
        return status;
    }

    /* Like FLUSH, a power command names no sector: DVR=0 first. */
    den_ata_out(ata, DEN_ATA_REG_LBA3, 0u);
    den_ata_settle(ata);
    den_ata_out(ata, DEN_ATA_REG_STATUS, command);
    den_ata_settle(ata);
    return DEN_ATA_OK;
}

den_ata_status den_ata_begin_standby_request(struct den_ata_request *request,
                                             const struct den_ata *ata,
                                             const struct den_ata_ident *ident)
{
    return den_ata_begin_power(request, ata, ident, DEN_ATA_COMMAND_STANDBY,
                               DEN_ATA_POWER_STANDBY);
}

den_ata_status den_ata_begin_sleep_request(struct den_ata_request *request,
                                           const struct den_ata *ata,
                                           const struct den_ata_ident *ident)
{
    return den_ata_begin_power(request, ata, ident, DEN_ATA_COMMAND_SLEEP,
                               DEN_ATA_POWER_SLEEP);
}

static den_err den_ata_power_err(den_ata_status status)
{
    switch (status) {
    case DEN_ATA_OK:
        return DEN_OK;
    case DEN_ATA_TIMEOUT:
        return DEN_ERR_TIMEOUT;
    case DEN_ATA_PARAM:
        return DEN_ERR_ARGUMENT;
    case DEN_ATA_UNSUPPORTED:
        return DEN_ERR_UNSUPPORTED;
    case DEN_ATA_BUSY:
        return DEN_ERR_BUSY;
    case DEN_ATA_IO:
    case DEN_ATA_NO_DRIVE:
        return DEN_ERR_STATE;
    }
    return DEN_ERR_STATE;
}

static den_err den_ata_power_now(struct den_ata *ata, uint64_t now_us,
                                 uint8_t command, uint8_t power)
{
    struct den_ata_request request;
    den_ata_status status;

    if (ata == NULL)
        return DEN_ERR_ARGUMENT;
    ata->power_since_us = now_us;
    status = den_ata_begin_power(&request, ata, NULL, command, power);
    if (status != DEN_ATA_OK)
        return den_ata_power_err(status);
    do {
        status = den_ata_poll(&request, ata);
    } while (status == DEN_ATA_BUSY);
    return den_ata_power_err(status);
}

den_err den_ata_begin_standby(struct den_ata *ata, uint64_t now_us)
{
    return den_ata_power_now(ata, now_us, DEN_ATA_COMMAND_STANDBY,
                             DEN_ATA_POWER_STANDBY);
}

den_err den_ata_begin_sleep(struct den_ata *ata, uint64_t now_us)
{
    return den_ata_power_now(ata, now_us, DEN_ATA_COMMAND_SLEEP,
                             DEN_ATA_POWER_SLEEP);
}

/*
 * One step of §12.12's state machine. Every branch that does not finish returns
 * DEN_ATA_BUSY so the yield loop can draw, and every wait consults the deadline
 * before deciding to keep waiting (§10.9).
 */
den_ata_status den_ata_poll(struct den_ata_request *request,
                            const struct den_ata *ata)
{
    uint8_t status;
    uint32_t byte_index;
    uint8_t *target;

    if (request == NULL)
        return DEN_ATA_PARAM;
    if (den_ata_ready(ata) != DEN_ATA_OK)
        return DEN_ATA_PARAM;
    if (request->phase == DEN_ATA_PHASE_DONE)
        return DEN_ATA_OK;
    if (request->phase != DEN_ATA_PHASE_READY &&
        request->phase != DEN_ATA_PHASE_SECTOR &&
        request->phase != DEN_ATA_PHASE_FINISH &&
        request->phase != DEN_ATA_PHASE_FLUSH &&
        request->phase != DEN_ATA_PHASE_POWER)
        return DEN_ATA_PARAM;

    status = den_ata_status_now(ata);
    if ((status & DEN_ATA_STATUS_BSY) != 0)
        return den_ata_expired(ata, request->start_ms) != 0u ? DEN_ATA_TIMEOUT
                                                             : DEN_ATA_BUSY;

    if (request->phase == DEN_ATA_PHASE_FLUSH) {
        if ((status & (DEN_ATA_STATUS_ERR | DEN_ATA_STATUS_DF)) != 0)
            return DEN_ATA_IO;
        if ((status & DEN_ATA_STATUS_DRDY) != 0) {
            request->phase = DEN_ATA_PHASE_DONE;
            return DEN_ATA_OK;
        }
        return den_ata_expired(ata, request->start_ms) != 0u ? DEN_ATA_TIMEOUT
                                                             : DEN_ATA_BUSY;
    }

    if (request->phase == DEN_ATA_PHASE_POWER) {
        struct den_ata *mutable_ata = (struct den_ata *)ata;

        if ((status & (DEN_ATA_STATUS_ERR | DEN_ATA_STATUS_DF)) != 0)
            return DEN_ATA_IO;
        if ((status & DEN_ATA_STATUS_DRDY) != 0) {
            if (request->power == DEN_ATA_POWER_STANDBY)
                ++mutable_ata->standby_count;
            else if (request->power == DEN_ATA_POWER_SLEEP)
                ++mutable_ata->sleep_count;
            mutable_ata->sleeping = 1u;
            request->phase = DEN_ATA_PHASE_DONE;
            return DEN_ATA_OK;
        }
        return den_ata_expired(ata, request->start_ms) != 0u ? DEN_ATA_TIMEOUT
                                                             : DEN_ATA_BUSY;
    }

    if (request->phase == DEN_ATA_PHASE_READY) {
        if ((status & (DEN_ATA_STATUS_ERR | DEN_ATA_STATUS_DF)) != 0)
            return DEN_ATA_IO;
        /*
         * The start-of-transfer gate: BSY clear and DRQ set, and nothing more.
         * ATA-6 §3.2.9 defines the PIO data phase by those two bits; RDY is
         * not part of it, and the donor's ata_wait_for_start_of_transfer()
         * (storage_ata-6g.c:135-150, the same test at ata.c:284-290) asks for
         * exactly this pair. Requiring DRDY as well refused every conformant
         * drive, CF card and iFlash adapter that holds DRDY clear while DRQ is
         * up — and BSY was already checked above, ERR/DF just above this.
         */
        if ((status & DEN_ATA_STATUS_DRQ) == 0u)
            return den_ata_expired(ata, request->start_ms) != 0u
                       ? DEN_ATA_TIMEOUT
                       : DEN_ATA_BUSY;
        request->phase = DEN_ATA_PHASE_SECTOR;
        return DEN_ATA_BUSY; /* the data is wanted, but not in this slice */
    }

    if (request->phase == DEN_ATA_PHASE_FINISH) {
        if ((status & (DEN_ATA_STATUS_ERR | DEN_ATA_STATUS_DF)) != 0)
            return DEN_ATA_IO;
        /*
         * The end-of-transfer gate: after the last sector the drive reports
         * ready again only with RDY set and DRQ clear. Checking BSY alone (the
         * old behaviour) accepted a drive that was between the last sector and
         * the end of its shutdown, and the next command was issued into it.
         */
        if ((status & DEN_ATA_STATUS_DRDY) == 0 ||
            (status & DEN_ATA_STATUS_DRQ) != 0)
            return den_ata_expired(ata, request->start_ms) != 0u
                       ? DEN_ATA_TIMEOUT
                       : DEN_ATA_BUSY;
        request->phase = DEN_ATA_PHASE_DONE;
        return DEN_ATA_OK;
    }

    if ((status & (DEN_ATA_STATUS_ERR | DEN_ATA_STATUS_DF)) != 0)
        return DEN_ATA_IO;
    if ((status & DEN_ATA_STATUS_DRQ) == 0u)
        return den_ata_expired(ata, request->start_ms) != 0u ? DEN_ATA_TIMEOUT
                                                             : DEN_ATA_BUSY;

    target = request->buffer +
             (unsigned long)request->done * (unsigned long)DEN_ATA_SECTOR_BYTES;
    if (request->write != 0u) {
        /* WRITE SECTORS: the host hands the drive the bytes, one word at a
         * time. The port's out8 is the same register the read side's in8 is. */
        for (byte_index = 0; byte_index < DEN_ATA_SECTOR_BYTES; ++byte_index)
            den_ata_out(ata, DEN_ATA_REG_DATA, target[byte_index]);
    } else {
        for (byte_index = 0; byte_index < DEN_ATA_SECTOR_BYTES; ++byte_index)
            target[byte_index] = den_ata_in(ata, DEN_ATA_REG_DATA);
    }

    ++request->done;
    if (request->done == request->count) {
        request->phase = DEN_ATA_PHASE_FINISH;
        return DEN_ATA_BUSY; /* the drive may still report a late failure */
    }
    return DEN_ATA_BUSY;
}

den_ata_status den_ata_read(const struct den_ata *ata,
                            const struct den_ata_ident *ident,
                            den_lba_t sector, uint32_t count, void *buffer)
{
    struct den_ata_request request;
    den_ata_status status;

    request.buffer = NULL;
    request.count = 0u;
    request.done = 0u;
    request.start_ms = 0u;
    request.phase = DEN_ATA_PHASE_IDLE;
    request.write = 0u;
    request.power = DEN_ATA_POWER_NONE;

    status = den_ata_begin(&request, ata, ident, sector, count, buffer);
    if (status != DEN_ATA_OK)
        return status;

    do {
        status = den_ata_poll(&request, ata);
    } while (status == DEN_ATA_BUSY);

    return status;
}

const char *den_ata_strerror(den_ata_status status)
{
    switch (status) {
    case DEN_ATA_OK:
        return "ok";
    case DEN_ATA_IO:
        return "the drive reported an error";
    case DEN_ATA_TIMEOUT:
        return "the drive did not answer within §10.9's limit";
    case DEN_ATA_PARAM:
        return "impossible request";
    case DEN_ATA_NO_DRIVE:
        return "no ATA drive answered";
    case DEN_ATA_UNSUPPORTED:
        return "unsupported: a drive §9.8's arithmetic does not cover";
    case DEN_ATA_BUSY:
        return "in flight: poll again";
    }
    return "unknown";
}
