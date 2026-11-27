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
#define DEN_ATA_DEVICE_LBA 0x40u

#define DEN_ATA_IDENTIFY_BYTES 512u

/* The request's phases (§12.12): issued, waiting, moving, confirming. */
#define DEN_ATA_PHASE_IDLE 0u
#define DEN_ATA_PHASE_READY 1u
#define DEN_ATA_PHASE_SECTOR 2u
#define DEN_ATA_PHASE_FINISH 3u
#define DEN_ATA_PHASE_DONE 4u
#define DEN_ATA_SECTOR_BYTES 512u

/* The 28-bit ceiling, where the old command cannot reach (§9.8). */
#define DEN_ATA_LBA28_LIMIT (1ull << 28)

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

static uint8_t den_ata_status_now(const struct den_ata *ata)
{
    uint8_t status = den_ata_in(ata, DEN_ATA_REG_STATUS);
    den_ata_settle(ata);
    return status;
}

/* §10.9 in one function: the only way to keep waiting is to be under the limit. */
static uint8_t den_ata_expired(const struct den_ata *ata, uint32_t start)
{
    uint32_t now = ata->clock(ata->clock_context);
    return (uint8_t)((uint32_t)(now - start) >= ata->limit_ms ? 1u : 0u);
}

static den_ata_status den_ata_wait_idle(const struct den_ata *ata,
                                        uint32_t start, uint8_t *status_out)
{
    uint8_t status;

    for (;;) {
        status = den_ata_status_now(ata);
        if ((status & DEN_ATA_STATUS_BSY) == 0) {
            if (status_out != NULL)
                *status_out = status;
            return DEN_ATA_OK;
        }
        if (den_ata_expired(ata, start) != 0u)
            return DEN_ATA_TIMEOUT;
    }
}

static den_ata_status den_ata_wait_data(const struct den_ata *ata,
                                        uint32_t start, uint8_t *status_out)
{
    uint8_t status;

    for (;;) {
        status = den_ata_status_now(ata);
        if ((status & DEN_ATA_STATUS_BSY) == 0) {
            if ((status & (DEN_ATA_STATUS_ERR | DEN_ATA_STATUS_DF)) != 0)
                return DEN_ATA_IO;
            if ((status & DEN_ATA_STATUS_DRQ) != 0) {
                if (status_out != NULL)
                    *status_out = status;
                return DEN_ATA_OK;
            }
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

    out->lba48 = (uint8_t)(((word_83 & 0x0400u) != 0u &&
                            (den_ata_word(data, 86u) & 0x0400u) != 0u)
                               ? 1u
                               : 0u);
    out->removable =
        (uint8_t)((den_ata_word(data, 0u) & 0x0080u) != 0u ? 1u : 0u);

    out->sector_bytes = 512u;
    if ((logical & 0x8000u) == 0u && (logical & 0x1000u) != 0u) {
        uint32_t bytes = (uint32_t)den_ata_word(data, 118u) |
                         ((uint32_t)den_ata_word(data, 117u) << 16);
        /* Recorded as it is, so den_ata_read can refuse it rather than read a
           4Kn drive as if it were eight 512-byte sectors. */
        if (bytes != 0u && bytes != 512u)
            out->sector_bytes = (uint16_t)(bytes > 0xffffu ? 0xffffu : bytes);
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

    if (ata == NULL || ata->port.in8 == NULL || ata->port.out8 == NULL ||
        ata->clock == NULL || ata->limit_ms == 0u || out == NULL)
        return DEN_ATA_PARAM;

    start = ata->clock(ata->clock_context);

    den_ata_out(ata, DEN_ATA_REG_LBA3, 0u);
    den_ata_settle(ata);
    den_ata_out(ata, DEN_ATA_REG_STATUS, DEN_ATA_COMMAND_IDENTIFY);
    den_ata_settle(ata);

    status = den_ata_status_now(ata);
    /* A floating bus reads as zero; a drive always leaves one of these set. */
    if (status == 0u)
        return DEN_ATA_NO_DRIVE;

    result = den_ata_wait_idle(ata, start, &status);
    if (result != DEN_ATA_OK)
        return result;

    /* ATAPI and SATA signatures live in LBA1/LBA2; neither is our drive. */
    if (den_ata_in(ata, DEN_ATA_REG_LBA1) != 0u ||
        den_ata_in(ata, DEN_ATA_REG_LBA2) != 0u)
        return DEN_ATA_NO_DRIVE;

    result = den_ata_wait_data(ata, start, &status);
    if (result != DEN_ATA_OK)
        return result;

    den_ata_read_identify(ata, data);
    den_ata_parse_identify(data, out);
    return DEN_ATA_OK;
}

/*
 * ATA-6's order for a 48-bit command: the high halves first, then the device
 * register, then the low halves, then the command. A drive latches the high
 * bytes as they arrive, which is why an emulated port must see them here and
 * not only at the end.
 */
static void den_ata_write_lba48(const struct den_ata *ata, den_lba_t sector,
                                uint32_t count)
{
    uint8_t task[6];

    den_block_split_lba48(sector, task);

    den_ata_out(ata, DEN_ATA_REG_COUNT, 0u);          /* count, high half */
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

    den_ata_out(ata, DEN_ATA_REG_STATUS, DEN_ATA_COMMAND_READ_LBA48);
}

static void den_ata_write_lba28(const struct den_ata *ata, den_lba_t sector,
                                uint32_t count)
{
    den_ata_out(ata, DEN_ATA_REG_COUNT, (uint8_t)(count & 0xffu));
    den_ata_out(ata, DEN_ATA_REG_LBA0, (uint8_t)(sector & 0xffull));
    den_ata_out(ata, DEN_ATA_REG_LBA1, (uint8_t)((sector >> 8) & 0xffull));
    den_ata_out(ata, DEN_ATA_REG_LBA2, (uint8_t)((sector >> 16) & 0xffull));
    den_ata_out(ata, DEN_ATA_REG_LBA3,
                (uint8_t)(DEN_ATA_DEVICE_LBA |
                          (uint8_t)((sector >> 24) & 0x0full)));
    den_ata_settle(ata);
    den_ata_out(ata, DEN_ATA_REG_STATUS, DEN_ATA_COMMAND_READ);
}

den_ata_status den_ata_begin(struct den_ata_request *request,
                             const struct den_ata *ata,
                             const struct den_ata_ident *ident, den_lba_t sector,
                             uint32_t count, void *buffer)
{
    if (request == NULL || ata == NULL || ident == NULL || buffer == NULL)
        return DEN_ATA_PARAM;
    if (count == 0u || count > DEN_BLOCK_MAX_SECTORS)
        return DEN_ATA_PARAM;
    if (!den_block_range_within(sector, count, ident->sectors))
        return DEN_ATA_PARAM;
    if (ident->sector_bytes != 512u)
        return DEN_ATA_UNSUPPORTED;
    if (ident->lba48 == 0u && sector >= DEN_ATA_LBA28_LIMIT)
        return DEN_ATA_PARAM;

    request->buffer = (uint8_t *)buffer;
    request->count = count;
    request->done = 0u;
    request->phase = DEN_ATA_PHASE_READY;
    request->start_ms = ata->clock(ata->clock_context);

    den_ata_out(ata, DEN_ATA_REG_LBA3, 0u);
    den_ata_settle(ata);
    if (ident->lba48 != 0u)
        den_ata_write_lba48(ata, sector, count);
    else
        den_ata_write_lba28(ata, sector, count);
    den_ata_settle(ata);
    return DEN_ATA_OK;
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

    if (request == NULL || ata == NULL)
        return DEN_ATA_PARAM;
    if (request->phase == DEN_ATA_PHASE_DONE)
        return DEN_ATA_OK;
    if (request->phase == DEN_ATA_PHASE_IDLE)
        return DEN_ATA_PARAM;

    status = den_ata_status_now(ata);
    if ((status & DEN_ATA_STATUS_BSY) != 0)
        return den_ata_expired(ata, request->start_ms) != 0u ? DEN_ATA_TIMEOUT
                                                             : DEN_ATA_BUSY;

    if (request->phase == DEN_ATA_PHASE_READY) {
        if ((status & (DEN_ATA_STATUS_ERR | DEN_ATA_STATUS_DF)) != 0)
            return DEN_ATA_IO;
        request->phase = DEN_ATA_PHASE_SECTOR;
        return DEN_ATA_BUSY; /* the data is wanted, but not in this slice */
    }

    if (request->phase == DEN_ATA_PHASE_FINISH) {
        if ((status & (DEN_ATA_STATUS_ERR | DEN_ATA_STATUS_DF)) != 0)
            return DEN_ATA_IO;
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
    for (byte_index = 0; byte_index < DEN_ATA_SECTOR_BYTES; ++byte_index)
        target[byte_index] = den_ata_in(ata, DEN_ATA_REG_DATA);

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
