/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * USB Mass Storage: Bulk-Only Transport and the SCSI subset macOS sends.
 * See den_msc.h for the contract and for the two seams a caller provides.
 *
 * The state machine is §12.12's: `den_msc_poll` starts one bulk transfer and
 * returns; the transport reports its completion through rx_done/tx_done; the
 * next poll starts the next transfer. Nothing here waits, spins or blocks.
 *
 * Two properties the file is arranged around:
 *
 *  - A malformed CBW stalls both bulk pipes, and only BULK_ONLY_RESET clears
 *    them. That is the transport's own recovery rule, not a choice.
 *  - A WRITE against read-only media is drained to the last byte before the
 *    CSW carries CHECK CONDITION. Answering earlier is a phase error the host
 *    discovers on its next command.
 *
 * No divide: the 4096-byte logical block is eight 512-byte sectors and both
 * translations are shifts (§9.8).
 */
#include "den_msc.h"

#include "den_block.h"

#include <stddef.h>

/* --- the on-the-wire constants -------------------------------------------- */

#define DEN_MSC_CBW_SIGNATURE 0x43425355u /* "USBC", little-endian */
#define DEN_MSC_CSW_SIGNATURE 0x53425355u /* "USBS", little-endian */
#define DEN_MSC_CBW_BYTES 31u
#define DEN_MSC_CSW_BYTES 13u
#define DEN_MSC_CSW_PASSED 0u
#define DEN_MSC_CSW_FAILED 1u
#define DEN_MSC_CSW_PHASE_ERROR 2u

/* The state machine's phases. */
#define DEN_MSC_PHASE_IDLE 0u
#define DEN_MSC_PHASE_DATA_IN 1u
#define DEN_MSC_PHASE_DATA_OUT 2u
#define DEN_MSC_PHASE_DRAIN 3u
#define DEN_MSC_PHASE_STATUS 4u
#define DEN_MSC_PHASE_STALLED 5u

/* SETUP request fields. */
#define DEN_MSC_REQ_GET_STATUS 0x00u
#define DEN_MSC_REQ_CLEAR_FEATURE 0x01u
#define DEN_MSC_REQ_SET_FEATURE 0x03u
#define DEN_MSC_REQ_SET_ADDRESS 0x05u
#define DEN_MSC_REQ_GET_DESCRIPTOR 0x06u
#define DEN_MSC_REQ_GET_CONFIGURATION 0x08u
#define DEN_MSC_REQ_SET_CONFIGURATION 0x09u
#define DEN_MSC_REQ_GET_INTERFACE 0x0Au
#define DEN_MSC_REQ_SET_INTERFACE 0x0Bu
#define DEN_MSC_REQ_GET_MAX_LUN 0xFEu
#define DEN_MSC_REQ_BULK_ONLY_RESET 0xFFu

#define DEN_MSC_REQ_IN 0x80u
#define DEN_MSC_REQ_TYPE_MASK 0x60u
#define DEN_MSC_REQ_TYPE_STANDARD 0x00u
#define DEN_MSC_REQ_TYPE_CLASS 0x20u
#define DEN_MSC_RECIPIENT_MASK 0x1Fu
#define DEN_MSC_RECIPIENT_DEVICE 0x00u
#define DEN_MSC_RECIPIENT_INTERFACE 0x01u
#define DEN_MSC_RECIPIENT_ENDPOINT 0x02u

#define DEN_MSC_FEATURE_HALT 0x00u

/* Descriptor types. */
#define DEN_MSC_DESC_DEVICE 0x01u
#define DEN_MSC_DESC_CONFIG 0x02u
#define DEN_MSC_DESC_STRING 0x03u
#define DEN_MSC_DESC_DEVICE_QUALIFIER 0x06u
#define DEN_MSC_DESC_OTHER_SPEED_CONFIG 0x07u

/* The one configuration: mass storage, SCSI transparent command set, BOT. */
#define DEN_MSC_CONFIG_VALUE 1u
#define DEN_MSC_INTERFACE_CLASS 0x08u
#define DEN_MSC_INTERFACE_SUBCLASS 0x06u
#define DEN_MSC_INTERFACE_PROTOCOL 0x50u
#define DEN_MSC_CONFIG_BYTES 32u
#define DEN_MSC_DEVICE_BYTES 18u
#define DEN_MSC_QUALIFIER_BYTES 10u
#define DEN_MSC_STRING_BYTES_MAX 64u

/* The vendor/product pair is a placeholder for §15.12's name clearance; it
 * does not affect mass-storage enumeration, which keys on the interface. */
#define DEN_MSC_VENDOR_ID 0x1209u
#define DEN_MSC_PRODUCT_ID 0x0001u
#define DEN_MSC_DEVICE_VERSION 0x0100u
#define DEN_MSC_MAX_PACKET0 64u
#define DEN_MSC_MAX_POWER 0xFAu /* 500 mA, bus powered */

/* SCSI opcodes this module answers. */
#define DEN_MSC_SCSI_TEST_UNIT_READY 0x00u
#define DEN_MSC_SCSI_REQUEST_SENSE 0x03u
#define DEN_MSC_SCSI_INQUIRY 0x12u
#define DEN_MSC_SCSI_MODE_SENSE_6 0x1Au
#define DEN_MSC_SCSI_START_STOP_UNIT 0x1Bu
#define DEN_MSC_SCSI_PREVENT_ALLOW 0x1Eu
#define DEN_MSC_SCSI_READ_FORMAT_CAPACITIES 0x23u
#define DEN_MSC_SCSI_READ_CAPACITY_10 0x25u
#define DEN_MSC_SCSI_READ_10 0x28u
#define DEN_MSC_SCSI_WRITE_10 0x2Au
#define DEN_MSC_SCSI_VERIFY_10 0x2Fu
#define DEN_MSC_SCSI_SYNCHRONIZE_CACHE_10 0x35u
#define DEN_MSC_SCSI_MODE_SENSE_10 0x5Au
#define DEN_MSC_SCSI_READ_16 0x88u
#define DEN_MSC_SCSI_WRITE_16 0x8Au
#define DEN_MSC_SCSI_READ_CAPACITY_16 0x9Eu
#define DEN_MSC_SCSI_REPORT_LUNS 0xA0u

/* Sense keys and the additional sense codes used below. */
#define DEN_MSC_SENSE_NO_SENSE 0x00u
#define DEN_MSC_SENSE_NOT_READY 0x02u
#define DEN_MSC_SENSE_MEDIUM_ERROR 0x03u
#define DEN_MSC_SENSE_ILLEGAL_REQUEST 0x05u
#define DEN_MSC_SENSE_DATA_PROTECT 0x07u

#define DEN_MSC_ASC_INVALID_OPCODE 0x20u
#define DEN_MSC_ASC_LBA_OUT_OF_RANGE 0x21u
#define DEN_MSC_ASC_INVALID_FIELD 0x24u
#define DEN_MSC_ASC_LUN_NOT_SUPPORTED 0x25u
#define DEN_MSC_ASC_WRITE_ERROR 0x0Cu
#define DEN_MSC_ASC_READ_ERROR 0x11u
#define DEN_MSC_ASC_MEDIUM_NOT_PRESENT 0x3Au
#define DEN_MSC_ASC_WRITE_PROTECTED 0x27u
#define DEN_MSC_ASC_MEDIUM_REMOVAL_PREVENTED 0x53u

/* --- byte order ----------------------------------------------------------- */

static uint16_t msc_get_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t msc_get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
           | ((uint32_t)p[3] << 24);
}

static uint16_t msc_get_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t msc_get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
           | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t msc_get_be64(const uint8_t *p)
{
    return ((uint64_t)msc_get_be32(p) << 32) | (uint64_t)msc_get_be32(p + 4);
}

static void msc_put_le16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
}

static void msc_put_le32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
    p[2] = (uint8_t)((value >> 16) & 0xFFu);
    p[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static void msc_put_be16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)((value >> 8) & 0xFFu);
    p[1] = (uint8_t)(value & 0xFFu);
}

static void msc_put_be24(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)((value >> 16) & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
    p[2] = (uint8_t)(value & 0xFFu);
}

static void msc_put_be32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)((value >> 24) & 0xFFu);
    p[1] = (uint8_t)((value >> 16) & 0xFFu);
    p[2] = (uint8_t)((value >> 8) & 0xFFu);
    p[3] = (uint8_t)(value & 0xFFu);
}

static void msc_put_be64(uint8_t *p, uint64_t value)
{
    msc_put_be32(p, (uint32_t)(value >> 32));
    msc_put_be32(p + 4, (uint32_t)(value & 0xFFFFFFFFu));
}

/* --- small byte helpers --------------------------------------------------- */

static void msc_zero(uint8_t *p, uint32_t length)
{
    uint32_t i;

    for (i = 0u; i < length; ++i)
        p[i] = 0u;
}

static void msc_copy(uint8_t *to, const uint8_t *from, uint32_t length)
{
    uint32_t i;

    for (i = 0u; i < length; ++i)
        to[i] = from[i];
}

/* A fixed-width INQUIRY field, padded with spaces as SCSI requires. */
static void msc_padded(uint8_t *to, const char *from, uint32_t width)
{
    uint32_t i = 0u;

    while ((i < width) && (from[i] != '\0')) {
        to[i] = (uint8_t)from[i];
        ++i;
    }
    while (i < width) {
        to[i] = (uint8_t)' ';
        ++i;
    }
}

/* USB strings are UTF-16LE. ASCII is the only text this device sends. */
static uint16_t msc_string_descriptor(uint8_t *out, const char *text)
{
    uint32_t chars = 0u;
    uint32_t i;

    while ((text[chars] != '\0')
           && (chars < ((DEN_MSC_STRING_BYTES_MAX - 2u) >> 1)))
        ++chars;
    out[0] = (uint8_t)(2u + (chars << 1));
    out[1] = DEN_MSC_DESC_STRING;
    for (i = 0u; i < chars; ++i) {
        out[2u + (i << 1)] = (uint8_t)text[i];
        out[3u + (i << 1)] = 0u;
    }
    return (uint16_t)(2u + (chars << 1));
}

/* --- descriptors ---------------------------------------------------------- */

static uint16_t msc_device_descriptor(uint8_t *out)
{
    msc_zero(out, DEN_MSC_DEVICE_BYTES);
    out[0] = (uint8_t)DEN_MSC_DEVICE_BYTES;
    out[1] = DEN_MSC_DESC_DEVICE;
    msc_put_le16(&out[2], 0x0200u); /* USB 2.0 */
    out[4] = 0u;                    /* class is the interface's */
    out[5] = 0u;
    out[6] = 0u;
    out[7] = (uint8_t)DEN_MSC_MAX_PACKET0;
    msc_put_le16(&out[8], DEN_MSC_VENDOR_ID);
    msc_put_le16(&out[10], DEN_MSC_PRODUCT_ID);
    msc_put_le16(&out[12], DEN_MSC_DEVICE_VERSION);
    out[14] = 1u; /* iManufacturer */
    out[15] = 2u; /* iProduct */
    out[16] = 3u; /* iSerialNumber */
    out[17] = 1u; /* bNumConfigurations */
    return (uint16_t)DEN_MSC_DEVICE_BYTES;
}

static uint16_t msc_config_descriptor(uint8_t *out, bool high_speed,
                                      bool other_speed)
{
    uint16_t packet = high_speed ? 512u : 64u;

    msc_zero(out, DEN_MSC_CONFIG_BYTES);
    out[0] = 9u;
    out[1] = (uint8_t)(other_speed ? DEN_MSC_DESC_OTHER_SPEED_CONFIG
                                   : DEN_MSC_DESC_CONFIG);
    msc_put_le16(&out[2], (uint16_t)DEN_MSC_CONFIG_BYTES);
    out[4] = 1u; /* bNumInterfaces */
    out[5] = (uint8_t)DEN_MSC_CONFIG_VALUE;
    out[6] = 0u; /* iConfiguration */
    out[7] = 0x80u; /* bus powered */
    out[8] = (uint8_t)DEN_MSC_MAX_POWER;

    out[9] = 9u;
    out[10] = 4u; /* interface */
    out[11] = 0u; /* bInterfaceNumber */
    out[12] = 0u; /* bAlternateSetting */
    out[13] = 2u; /* bNumEndpoints */
    out[14] = (uint8_t)DEN_MSC_INTERFACE_CLASS;
    out[15] = (uint8_t)DEN_MSC_INTERFACE_SUBCLASS;
    out[16] = (uint8_t)DEN_MSC_INTERFACE_PROTOCOL;
    out[17] = 0u; /* iInterface */

    out[18] = 7u;
    out[19] = 5u; /* endpoint */
    out[20] = (uint8_t)DEN_MSC_EP_IN;
    out[21] = 0x02u; /* bulk */
    msc_put_le16(&out[22], packet);
    out[24] = 0u;

    out[25] = 7u;
    out[26] = 5u;
    out[27] = (uint8_t)DEN_MSC_EP_OUT;
    out[28] = 0x02u;
    msc_put_le16(&out[29], packet);
    out[31] = 0u;

    return (uint16_t)DEN_MSC_CONFIG_BYTES;
}

static uint16_t msc_qualifier_descriptor(uint8_t *out)
{
    msc_zero(out, DEN_MSC_QUALIFIER_BYTES);
    out[0] = (uint8_t)DEN_MSC_QUALIFIER_BYTES;
    out[1] = DEN_MSC_DESC_DEVICE_QUALIFIER;
    msc_put_le16(&out[2], 0x0200u);
    out[4] = 0u;
    out[5] = 0u;
    out[6] = 0u;
    out[7] = (uint8_t)DEN_MSC_MAX_PACKET0;
    out[8] = 1u; /* bNumConfigurations */
    return (uint16_t)DEN_MSC_QUALIFIER_BYTES;
}

/* --- sense ---------------------------------------------------------------- */

static void msc_sense_set(struct den_msc *msc, uint8_t key, uint8_t asc,
                          uint8_t ascq)
{
    msc_zero(msc->sense, 18u);
    msc->sense[0] = 0x70u; /* current error, fixed format */
    msc->sense[2] = (uint8_t)(key & 0x0Fu);
    msc->sense[7] = 10u; /* additional sense length */
    msc->sense[12] = asc;
    msc->sense[13] = ascq;
}

static void msc_sense_clear(struct den_msc *msc)
{
    msc_sense_set(msc, DEN_MSC_SENSE_NO_SENSE, 0u, 0u);
}

/* --- state transitions ---------------------------------------------------- */

static void msc_status_begin(struct den_msc *msc)
{
    msc->phase = DEN_MSC_PHASE_STATUS;
    msc->streaming = 0u;
    msc->block_ready = 0u;
    if (msc->status == DEN_MSC_CSW_PASSED)
        msc_sense_clear(msc);
    msc->csw[0] = 0x55u; /* "USBS" */
    msc->csw[1] = 0x53u;
    msc->csw[2] = 0x42u;
    msc->csw[3] = 0x53u;
    msc_put_le32(&msc->csw[4], msc->tag);
    msc_put_le32(&msc->csw[8], msc->data_residue);
    msc->csw[12] = msc->status;
}

static void msc_fail(struct den_msc *msc, uint8_t key, uint8_t asc,
                     uint8_t ascq)
{
    msc_sense_set(msc, key, asc, ascq);
    msc->status = DEN_MSC_CSW_FAILED;
    msc->data_remaining = 0u;
    /*
     * BOT §6.7.2 Case 4 (Hi > Dn): the host is waiting for an IN data stage
     * this command will not deliver. Stalling the IN pipe is how the host
     * learns the data stage ended short; the CSW waits until the host clears
     * the halt (den_msc_poll's STATUS phase).
     */
    if ((msc->direction_in != 0u) && (msc->data_expected != 0u)) {
        msc->halted_in = 1u;
        msc->usb.bulk_stall(msc->usb.context, DEN_MSC_EP_IN, true);
    }
    msc_status_begin(msc);
}

/*
 * A failure that still has OUT data coming. The host will send it whatever the
 * device answered, so it is read and discarded before the CSW.
 */
static void msc_fail_drain(struct den_msc *msc, uint8_t key, uint8_t asc,
                           uint8_t ascq)
{
    msc_sense_set(msc, key, asc, ascq);
    msc->status = DEN_MSC_CSW_FAILED;
    msc->data_remaining = msc->data_expected;
    msc->data_residue = msc->data_expected;
    if (msc->data_remaining == 0u)
        msc_status_begin(msc);
    else
        msc->phase = DEN_MSC_PHASE_DRAIN;
}

static void msc_fail_cdb(struct den_msc *msc, bool host_out, uint8_t key,
                         uint8_t asc, uint8_t ascq)
{
    if (host_out)
        msc_fail_drain(msc, key, asc, ascq);
    else
        msc_fail(msc, key, asc, ascq);
}

/* A command with no data stage. Any bytes the CBW promised stay as residue. */
static void msc_no_data(struct den_msc *msc)
{
    msc->data_remaining = 0u;
    msc_status_begin(msc);
}

/* A short reply already staged in `block`. */
static void msc_data_in(struct den_msc *msc, uint32_t length)
{
    if (length > msc->data_expected)
        length = msc->data_expected;
    msc->streaming = 0u;
    msc->block_ready = 0u;
    msc->data_remaining = length;
    if (length == 0u)
        msc_status_begin(msc);
    else
        msc->phase = DEN_MSC_PHASE_DATA_IN;
}

/* The host-visible logical block in bytes: a shift, never a divide. The
 * staging buffer is `DEN_MSC_BLOCK_BYTES` regardless; one poll step moves
 * one logical block (`msc->block` holds 8 x 512-byte blocks or 1 x 4096). */
static uint32_t msc_block_bytes(const struct den_msc *msc)
{
    return 1u << msc->block_log2;
}

/* No medium to talk to: withdrawn by the bridge, or ejected by the host. */
static bool msc_media_absent(const struct den_msc *msc)
{
    return (msc->media_present == 0u) || (msc->ejected != 0u);
}

static uint64_t msc_block_count(const struct den_msc *msc)
{
    return msc->disk.sector_count_512 >> msc->block_shift;
}

static uint32_t msc_block_count_32(const struct den_msc *msc)
{
    uint64_t blocks = msc_block_count(msc);

    return (blocks > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)blocks;
}

static bool msc_lba_range(const struct den_msc *msc, uint64_t lba,
                          uint64_t blocks)
{
    uint64_t total = msc_block_count(msc);

    if (lba > total)
        return false;
    return blocks <= (total - lba);
}

/* Start a READ: `blocks` USB blocks, clamped to the host's byte count. */
static void msc_read_start(struct den_msc *msc, uint64_t lba, uint64_t blocks)
{
    uint64_t bytes = blocks << msc->block_log2;

    if (bytes > (uint64_t)msc->data_expected)
        bytes = (uint64_t)msc->data_expected;

    msc->lba = lba;
    msc->streaming = 1u;
    msc->block_ready = 0u;
    msc->data_remaining = (uint32_t)bytes;
    if (bytes == 0u) {
        if ((msc->direction_in != 0u) && (msc->data_expected != 0u)) {
            msc->halted_in = 1u;
            msc->usb.bulk_stall(msc->usb.context, DEN_MSC_EP_IN, true);
        }
        msc_status_begin(msc);
    } else {
        msc->phase = DEN_MSC_PHASE_DATA_IN;
    }
}

/* Start a WRITE. The CBW's byte count must agree with the CDB's blocks. */
static void msc_write_start(struct den_msc *msc, uint64_t lba, uint64_t blocks)
{
    uint64_t bytes = blocks << msc->block_log2;

    if (bytes != (uint64_t)msc->data_expected) {
        msc_fail_drain(msc, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                       DEN_MSC_ASC_INVALID_FIELD, 0u);
        return;
    }
    msc->lba = lba;
    msc->data_remaining = msc->data_expected;
    msc->data_residue = msc->data_expected;
    if (msc->data_remaining == 0u)
        msc_status_begin(msc);
    else
        msc->phase = DEN_MSC_PHASE_DATA_OUT;
}

/* --- the SCSI command set ------------------------------------------------- */

static void msc_inquiry(struct den_msc *msc, const uint8_t *cdb)
{
    bool evpd = (cdb[1] & 0x01u) != 0u;
    uint8_t page = cdb[2];
    uint32_t serial_length;
    uint32_t length;

    if (!evpd) {
        if (page != 0u) {
            msc_fail(msc, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                     DEN_MSC_ASC_INVALID_FIELD, 0u);
            return;
        }
        msc_zero(msc->block, 36u);
        msc->block[0] = 0x00u; /* direct-access block device */
        msc->block[1] = 0x80u; /* removable medium */
        msc->block[2] = 0x05u; /* SPC-3 */
        msc->block[3] = 0x02u; /* response data format */
        msc->block[4] = 31u;   /* additional length */
        msc_padded(&msc->block[8], "DenPod", 8u);
        msc_padded(&msc->block[16],
                   (msc->has_product_override != 0u) ? msc->product_override
                                                     : "Classic",
                   16u);
        msc_padded(&msc->block[32], "1.00", 4u);
        msc_data_in(msc, 36u);
        return;
    }

    if (page == 0x00u) {
        msc_zero(msc->block, 6u);
        msc->block[1] = 0x00u; /* supported pages */
        msc->block[3] = 2u;
        msc->block[4] = 0x00u;
        msc->block[5] = 0x80u;
        msc_data_in(msc, 6u);
        return;
    }
    if (page == 0x80u) {
        serial_length = 0u;
        while ((msc->serial[serial_length] != '\0') && (serial_length < 16u))
            ++serial_length;
        length = 4u + serial_length;
        msc_zero(msc->block, length);
        msc->block[1] = 0x80u;
        msc->block[3] = (uint8_t)serial_length;
        msc_copy(&msc->block[4], (const uint8_t *)msc->serial, serial_length);
        msc_data_in(msc, length);
        return;
    }

    msc_fail(msc, DEN_MSC_SENSE_ILLEGAL_REQUEST, DEN_MSC_ASC_INVALID_FIELD,
             0u);
}

static void msc_mode_sense_6(struct den_msc *msc, const uint8_t *cdb)
{
    bool dbd = (cdb[1] & 0x08u) != 0u;
    uint32_t total = dbd ? 4u : 12u;
    uint32_t blocks = msc_block_count_32(msc);

    msc_zero(msc->block, total);
    msc->block[0] = (uint8_t)(total - 1u); /* mode data length */
    msc->block[1] = 0u;                   /* medium type */
    msc->block[2] = msc->disk.read_only ? 0x80u : 0x00u; /* write protect */
    msc->block[3] = (uint8_t)(dbd ? 0u : 8u); /* block descriptor length */
    if (!dbd) {
        if (blocks > 0xFFFFFFu)
            blocks = 0xFFFFFFu;
        msc_put_be32(&msc->block[4], blocks);
        msc->block[8] = 0u; /* reserved */
        msc_put_be24(&msc->block[9], msc_block_bytes(msc));
    }
    msc_data_in(msc, total);
}

static void msc_mode_sense_10(struct den_msc *msc, const uint8_t *cdb)
{
    bool dbd = (cdb[1] & 0x08u) != 0u;
    uint32_t total = dbd ? 8u : 16u;
    uint32_t blocks = msc_block_count_32(msc);

    msc_zero(msc->block, total);
    msc_put_be16(&msc->block[0], (uint16_t)(total - 2u));
    msc->block[2] = 0u;
    /* macOS reads the write-protect bit from byte 3 of the eight-byte header,
     * not from the six-byte header's byte 2. */
    msc->block[3] = msc->disk.read_only ? 0x80u : 0x00u;
    msc->block[4] = 0u;
    msc->block[5] = 0u;
    msc_put_be16(&msc->block[6], (uint16_t)(dbd ? 0u : 8u));
    if (!dbd) {
        /* The block descriptor's count is 24 bits and the byte above it
         * (block[8]) is the density code, so a LUN past 2^24-1 blocks is
         * clamped here exactly as MODE SENSE(6) clamps it: an unclamped
         * be32 would land the count's top byte in the density code. */
        if (blocks > 0xFFFFFFu)
            blocks = 0xFFFFFFu;
        msc_put_be32(&msc->block[8], blocks);
        msc->block[12] = 0u; /* reserved */
        msc_put_be24(&msc->block[13], msc_block_bytes(msc));
    }
    msc_data_in(msc, total);
}

static void msc_read_capacity_10(struct den_msc *msc)
{
    uint64_t blocks = msc_block_count(msc);
    uint64_t value;
    uint32_t last;

    /* No medium, or a window with no whole logical block in it (a zero
     * sector count before ATA comes up): NOT READY, never a wrapped or
     * faked last LBA. `msc_fail` stalls EP_IN for the short IN stage. */
    if ((blocks == 0u) || msc_media_absent(msc)) {
        msc_fail(msc, DEN_MSC_SENSE_NOT_READY,
                 DEN_MSC_ASC_MEDIUM_NOT_PRESENT, 0u);
        return;
    }
    value = blocks - 1u;
    last = (value > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)value;
    msc_zero(msc->block, 8u);
    msc_put_be32(&msc->block[0], last);
    msc_put_be32(&msc->block[4], msc_block_bytes(msc));
    msc_data_in(msc, 8u);
}

static void msc_read_capacity_16(struct den_msc *msc, const uint8_t *cdb)
{
    uint8_t service = (uint8_t)(cdb[1] & 0x1Fu);
    uint64_t blocks = msc_block_count(msc);
    uint64_t last;

    if (service != 0x10u) {
        msc_fail(msc, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                 DEN_MSC_ASC_INVALID_FIELD, 0u);
        return;
    }
    /* As READ CAPACITY(10): no medium or no whole logical block is
     * NOT READY, never a wrapped last LBA. */
    if ((blocks == 0u) || msc_media_absent(msc)) {
        msc_fail(msc, DEN_MSC_SENSE_NOT_READY,
                 DEN_MSC_ASC_MEDIUM_NOT_PRESENT, 0u);
        return;
    }
    last = blocks - 1u;
    msc_zero(msc->block, 32u);
    msc_put_be64(&msc->block[0], last);
    msc_put_be32(&msc->block[8], msc_block_bytes(msc));
    msc_data_in(msc, 32u);
}

static void msc_read_format_capacities(struct den_msc *msc)
{
    uint32_t blocks = msc_block_count_32(msc);

    msc_zero(msc->block, 12u);
    msc_put_be32(&msc->block[0], 8u); /* capacity list length */
    msc_put_be32(&msc->block[4], blocks);
    msc->block[8] = 0x02u; /* formatted media */
    msc_put_be24(&msc->block[9], msc_block_bytes(msc));
    msc_data_in(msc, 12u);
}

static void msc_report_luns(struct den_msc *msc)
{
    msc_zero(msc->block, 16u);
    msc_put_be32(&msc->block[0], 8u); /* LUN list length */
    /* bytes 4-7 reserved; bytes 8-15 are LUN 0, already zero */
    msc_data_in(msc, 16u);
}

static void msc_read_10(struct den_msc *msc, const uint8_t *cdb)
{
    uint64_t lba = (uint64_t)msc_get_be32(&cdb[2]);
    uint32_t blocks = (uint32_t)msc_get_be16(&cdb[7]);

    if (msc_media_absent(msc)) {
        msc_fail(msc, DEN_MSC_SENSE_NOT_READY,
                 DEN_MSC_ASC_MEDIUM_NOT_PRESENT, 0u);
        return;
    }
    if (!msc_lba_range(msc, lba, blocks)) {
        msc_fail(msc, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                 DEN_MSC_ASC_LBA_OUT_OF_RANGE, 0u);
        return;
    }
    msc_read_start(msc, lba, blocks);
}

static void msc_read_16(struct den_msc *msc, const uint8_t *cdb)
{
    uint64_t lba = msc_get_be64(&cdb[2]);
    uint32_t blocks = msc_get_be32(&cdb[10]);

    if (msc_media_absent(msc)) {
        msc_fail(msc, DEN_MSC_SENSE_NOT_READY,
                 DEN_MSC_ASC_MEDIUM_NOT_PRESENT, 0u);
        return;
    }
    /* The byte count is the CBW's 32-bit field; a block count that cannot fit
     * it is a CDB this transport cannot carry. */
    if (blocks > (0xFFFFFFFFu >> msc->block_log2)) {
        msc_fail(msc, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                 DEN_MSC_ASC_INVALID_FIELD, 0u);
        return;
    }
    if (!msc_lba_range(msc, lba, blocks)) {
        msc_fail(msc, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                 DEN_MSC_ASC_LBA_OUT_OF_RANGE, 0u);
        return;
    }
    msc_read_start(msc, lba, blocks);
}

static void msc_write_10(struct den_msc *msc, const uint8_t *cdb)
{
    uint64_t lba = (uint64_t)msc_get_be32(&cdb[2]);
    uint32_t blocks = (uint32_t)msc_get_be16(&cdb[7]);

    if (msc_media_absent(msc)) {
        msc_fail_drain(msc, DEN_MSC_SENSE_NOT_READY,
                       DEN_MSC_ASC_MEDIUM_NOT_PRESENT, 0u);
        return;
    }
    if (msc->disk.read_only) {
        msc_fail_drain(msc, DEN_MSC_SENSE_DATA_PROTECT,
                       DEN_MSC_ASC_WRITE_PROTECTED, 0u);
        return;
    }
    if (!msc_lba_range(msc, lba, blocks)) {
        msc_fail_drain(msc, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                       DEN_MSC_ASC_LBA_OUT_OF_RANGE, 0u);
        return;
    }
    msc_write_start(msc, lba, blocks);
}

static void msc_write_16(struct den_msc *msc, const uint8_t *cdb)
{
    uint64_t lba = msc_get_be64(&cdb[2]);
    uint32_t blocks = msc_get_be32(&cdb[10]);

    if (msc_media_absent(msc)) {
        msc_fail_drain(msc, DEN_MSC_SENSE_NOT_READY,
                       DEN_MSC_ASC_MEDIUM_NOT_PRESENT, 0u);
        return;
    }
    if (msc->disk.read_only) {
        msc_fail_drain(msc, DEN_MSC_SENSE_DATA_PROTECT,
                       DEN_MSC_ASC_WRITE_PROTECTED, 0u);
        return;
    }
    if (blocks > (0xFFFFFFFFu >> msc->block_log2)) {
        msc_fail_drain(msc, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                       DEN_MSC_ASC_INVALID_FIELD, 0u);
        return;
    }
    if (!msc_lba_range(msc, lba, blocks)) {
        msc_fail_drain(msc, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                       DEN_MSC_ASC_LBA_OUT_OF_RANGE, 0u);
        return;
    }
    msc_write_start(msc, lba, blocks);
}

static void msc_start_stop(struct den_msc *msc, const uint8_t *cdb)
{
    uint8_t flags = cdb[4];
    bool load_eject = (flags & 0x02u) != 0u;
    bool start = (flags & 0x01u) != 0u;

    if (load_eject && !start) {
        if (msc->prevent != 0u) {
            msc_fail(msc, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                     DEN_MSC_ASC_MEDIUM_REMOVAL_PREVENTED, 0x02u);
            return;
        }
        if ((msc->disk.flush != NULL)
            && !msc->disk.flush(msc->disk.context)) {
            msc_fail(msc, DEN_MSC_SENSE_MEDIUM_ERROR,
                     DEN_MSC_ASC_WRITE_ERROR, 0u);
            return;
        }
        if (!msc->ejected) {
            msc->ejected = 1u;
            if (msc->disk.on_eject != NULL)
                msc->disk.on_eject(msc->disk.context);
        }
        msc_no_data(msc);
        return;
    }
    if (load_eject && start) {
        msc->ejected = 0u;
        msc_no_data(msc);
        return;
    }
    if (start)
        msc->ejected = 0u;
    msc_no_data(msc);
}

static bool msc_service_unlock(struct den_msc *msc)
{
    if ((msc->allow_write_unlock == 0u) || (msc->disk.write_512 == NULL))
        return false;
    if ((msc->on_write_unlock != NULL)
        && !msc->on_write_unlock(msc->unlock_context, true))
        return false;
    if (msc->disk.read_only)
        msc->unit_attention_pending = 1u;
    msc->disk.read_only = false;
    msc->unlocked_once = 1u;
    return true;
}

static void msc_service_relock(struct den_msc *msc)
{
    if (msc->on_write_unlock != NULL)
        (void)msc->on_write_unlock(msc->unlock_context, false);
    if (!msc->disk.read_only)
        msc->unit_attention_pending = 1u;
    msc->disk.read_only = true;
}

static void msc_service_status(const struct den_msc *msc, uint8_t *out)
{
    uint8_t flags = 0u;
    if (msc->disk.read_only)
        flags = (uint8_t)(flags | DEN_MSC_STATUS_FLAG_READ_ONLY);
    if ((msc->allow_write_unlock != 0u) && (msc->disk.write_512 != NULL))
        flags = (uint8_t)(flags | DEN_MSC_STATUS_FLAG_CAN_UNLOCK);
    if (msc->unlocked_once != 0u)
        flags = (uint8_t)(flags | DEN_MSC_STATUS_FLAG_UNLOCKED_ONCE);
    msc_zero(out, DEN_MSC_VENDOR_STATUS_BYTES);
    out[0] = (uint8_t)'D';
    out[1] = (uint8_t)'E';
    out[2] = (uint8_t)'N';
    out[3] = (uint8_t)'P';
    out[4] = 1u;
    out[5] = flags;
    msc_put_le16(&out[6], msc->service_refusal_code);
    msc_put_le32(&out[8],
                 (uint32_t)(msc->disk.sector_count_512 & 0xFFFFFFFFu));
    msc_put_le32(&out[12],
                 (uint32_t)(msc->disk.sector_count_512 >> 32));
}

static void msc_vendor_denpod(struct den_msc *msc, const uint8_t *cdb,
                              bool host_out)
{
    uint8_t subcommand = cdb[5];

    if ((cdb[1] != (uint8_t)'D') || (cdb[2] != (uint8_t)'E')
        || (cdb[3] != (uint8_t)'N') || (cdb[4] != (uint8_t)'P')) {
        msc_fail_cdb(msc, host_out, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                     DEN_MSC_ASC_INVALID_FIELD, 0u);
        return;
    }

    switch (subcommand) {
    case DEN_MSC_VENDOR_UNLOCK:
        if (host_out || (msc->data_expected != 0u)) {
            msc_fail_cdb(msc, host_out, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                         DEN_MSC_ASC_INVALID_FIELD, 0u);
            return;
        }
        if ((cdb[6] != (uint8_t)'R') || (cdb[7] != (uint8_t)'W')
            || (cdb[8] != (uint8_t)'O') || (cdb[9] != (uint8_t)'K')) {
            msc_fail(msc, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                     DEN_MSC_ASC_INVALID_FIELD, 0u);
            return;
        }
        if (!msc_service_unlock(msc)) {
            msc_fail(msc, DEN_MSC_SENSE_DATA_PROTECT,
                     DEN_MSC_ASC_WRITE_PROTECTED, 0u);
            return;
        }
        msc_no_data(msc);
        return;

    case DEN_MSC_VENDOR_RELOCK:
        if (host_out || (msc->data_expected != 0u)) {
            msc_fail_cdb(msc, host_out, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                         DEN_MSC_ASC_INVALID_FIELD, 0u);
            return;
        }
        if ((cdb[6] != (uint8_t)'R') || (cdb[7] != (uint8_t)'O')
            || (cdb[8] != (uint8_t)'L') || (cdb[9] != (uint8_t)'K')) {
            msc_fail(msc, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                     DEN_MSC_ASC_INVALID_FIELD, 0u);
            return;
        }
        msc_service_relock(msc);
        msc_no_data(msc);
        return;

    case DEN_MSC_VENDOR_STATUS: {
        if ((msc->direction_in == 0u)
            || (msc->data_expected < DEN_MSC_VENDOR_STATUS_BYTES)) {
            msc_fail_cdb(msc, host_out, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                         DEN_MSC_ASC_INVALID_FIELD, 0u);
            return;
        }
        msc_service_status(msc, msc->block);
        msc_data_in(msc, DEN_MSC_VENDOR_STATUS_BYTES);
        return;
    }

    default:
        msc_fail_cdb(msc, host_out, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                     DEN_MSC_ASC_INVALID_FIELD, 0u);
        return;
    }
}

static uint8_t msc_cdb_required(uint8_t opcode)
{
    switch (opcode) {
    case DEN_MSC_SCSI_READ_16:
    case DEN_MSC_SCSI_WRITE_16:
    case DEN_MSC_SCSI_READ_CAPACITY_16:
        return 16u;
    case DEN_MSC_SCSI_READ_10:
    case DEN_MSC_SCSI_WRITE_10:
    case DEN_MSC_SCSI_VERIFY_10:
    case DEN_MSC_SCSI_MODE_SENSE_10:
    case DEN_MSC_SCSI_SYNCHRONIZE_CACHE_10:
    case DEN_MSC_SCSI_READ_CAPACITY_10:
    case DEN_MSC_SCSI_VENDOR_DENPOD:
        return 10u;
    case DEN_MSC_SCSI_READ_FORMAT_CAPACITIES:
    case DEN_MSC_SCSI_REPORT_LUNS:
        return 12u;
    default:
        return 6u;
    }
}

static void msc_pipe_stall(struct den_msc *msc);

static void msc_command(struct den_msc *msc)
{
    const uint8_t *cdb = &msc->cbw[15];
    uint8_t opcode = cdb[0];
    uint8_t lun = (uint8_t)(msc->cbw[13] & 0x0Fu);
    bool host_out = (msc->direction_in == 0u) && (msc->data_expected != 0u);

    msc->status = DEN_MSC_CSW_PASSED;
    msc->data_remaining = 0u;
    msc->data_residue = msc->data_expected;
    msc->streaming = 0u;
    msc->block_ready = 0u;

    if (lun != 0u) {
        msc_fail_cdb(msc, host_out, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                     DEN_MSC_ASC_LUN_NOT_SUPPORTED, 0u);
        return;
    }
    if (msc->cdb_length < msc_cdb_required(opcode)) {
        msc_fail_cdb(msc, host_out, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                     DEN_MSC_ASC_INVALID_FIELD, 0u);
        return;
    }

    if (msc->data_expected != 0u) {
        switch (opcode) {
        case DEN_MSC_SCSI_REQUEST_SENSE:
        case DEN_MSC_SCSI_INQUIRY:
        case DEN_MSC_SCSI_MODE_SENSE_6:
        case DEN_MSC_SCSI_MODE_SENSE_10:
        case DEN_MSC_SCSI_READ_FORMAT_CAPACITIES:
        case DEN_MSC_SCSI_READ_CAPACITY_10:
        case DEN_MSC_SCSI_READ_CAPACITY_16:
        case DEN_MSC_SCSI_READ_10:
        case DEN_MSC_SCSI_READ_16:
        case DEN_MSC_SCSI_REPORT_LUNS:
            if (msc->direction_in == 0u) {
                msc_pipe_stall(msc);
                return;
            }
            break;
        case DEN_MSC_SCSI_WRITE_10:
        case DEN_MSC_SCSI_WRITE_16:
            if (msc->direction_in != 0u) {
                msc_pipe_stall(msc);
                return;
            }
            break;
        case DEN_MSC_SCSI_TEST_UNIT_READY:
        case DEN_MSC_SCSI_VERIFY_10:
        case DEN_MSC_SCSI_SYNCHRONIZE_CACHE_10:
        case DEN_MSC_SCSI_PREVENT_ALLOW:
        case DEN_MSC_SCSI_START_STOP_UNIT:
            msc_pipe_stall(msc);
            return;
        default:
            break;
        }
    }

    /* UNIT ATTENTION (06/28/00) after a vendor unlock/relock changed the
     * write-protect state. INQUIRY, REQUEST SENSE, REPORT LUNS and the
     * vendor command itself pass without consuming it, so the host can
     * still identify the device and the service can still answer STATUS;
     * the first other command fails and clears it, exactly once.
     * msc_fail_cdb keeps the BOT pipe in phase: OUT stages drain, IN
     * stages stall, no-data commands answer with the CSW alone. */
    if ((msc->unit_attention_pending != 0u)
        && (opcode != DEN_MSC_SCSI_INQUIRY)
        && (opcode != DEN_MSC_SCSI_REQUEST_SENSE)
        && (opcode != DEN_MSC_SCSI_REPORT_LUNS)
        && (opcode != DEN_MSC_SCSI_VENDOR_DENPOD)) {
        msc->unit_attention_pending = 0u;
        msc_fail_cdb(msc, host_out, DEN_MSC_SENSE_UNIT_ATTENTION,
                     DEN_MSC_ASC_MEDIUM_CHANGED, 0u);
        return;
    }

    switch (opcode) {
    case DEN_MSC_SCSI_TEST_UNIT_READY:
        if (msc_media_absent(msc))
            msc_fail(msc, DEN_MSC_SENSE_NOT_READY,
                     DEN_MSC_ASC_MEDIUM_NOT_PRESENT, 0u);
        else
            msc_no_data(msc);
        break;

    case DEN_MSC_SCSI_REQUEST_SENSE: {
        uint32_t length = cdb[4];
        if (length > 18u)
            length = 18u;
        msc_copy(msc->block, msc->sense, length);
        msc_sense_clear(msc);
        msc_data_in(msc, length);
        break;
    }

    case DEN_MSC_SCSI_INQUIRY:
        msc_inquiry(msc, cdb);
        break;

    case DEN_MSC_SCSI_MODE_SENSE_6:
        msc_mode_sense_6(msc, cdb);
        break;

    case DEN_MSC_SCSI_MODE_SENSE_10:
        msc_mode_sense_10(msc, cdb);
        break;

    case DEN_MSC_SCSI_READ_FORMAT_CAPACITIES:
        msc_read_format_capacities(msc);
        break;

    case DEN_MSC_SCSI_READ_CAPACITY_10:
        msc_read_capacity_10(msc);
        break;

    case DEN_MSC_SCSI_READ_CAPACITY_16:
        msc_read_capacity_16(msc, cdb);
        break;

    case DEN_MSC_SCSI_READ_10:
        msc_read_10(msc, cdb);
        break;

    case DEN_MSC_SCSI_READ_16:
        msc_read_16(msc, cdb);
        break;

    case DEN_MSC_SCSI_WRITE_10:
        msc_write_10(msc, cdb);
        break;

    case DEN_MSC_SCSI_WRITE_16:
        msc_write_16(msc, cdb);
        break;

    case DEN_MSC_SCSI_VERIFY_10:
        if (msc_media_absent(msc))
            msc_fail(msc, DEN_MSC_SENSE_NOT_READY,
                     DEN_MSC_ASC_MEDIUM_NOT_PRESENT, 0u);
        else
            msc_no_data(msc);
        break;

    case DEN_MSC_SCSI_SYNCHRONIZE_CACHE_10:
        if (msc_media_absent(msc))
            msc_fail(msc, DEN_MSC_SENSE_NOT_READY,
                     DEN_MSC_ASC_MEDIUM_NOT_PRESENT, 0u);
        else if ((msc->disk.flush != NULL)
                 && !msc->disk.flush(msc->disk.context))
            msc_fail(msc, DEN_MSC_SENSE_MEDIUM_ERROR,
                     DEN_MSC_ASC_WRITE_ERROR, 0u);
        else
            msc_no_data(msc);
        break;

    case DEN_MSC_SCSI_PREVENT_ALLOW:
        msc->prevent = (uint8_t)(cdb[4] & 0x01u);
        msc_no_data(msc);
        break;

    case DEN_MSC_SCSI_START_STOP_UNIT:
        msc_start_stop(msc, cdb);
        break;

    case DEN_MSC_SCSI_REPORT_LUNS:
        msc_report_luns(msc);
        break;

    case DEN_MSC_SCSI_VENDOR_DENPOD:
        msc_vendor_denpod(msc, cdb, host_out);
        break;

    default:
        msc_fail_cdb(msc, host_out, DEN_MSC_SENSE_ILLEGAL_REQUEST,
                     DEN_MSC_ASC_INVALID_OPCODE, 0u);
        break;
    }
}

/* --- the Bulk-Only Transport ---------------------------------------------- */

static void msc_pipe_stall(struct den_msc *msc)
{
    msc->phase = DEN_MSC_PHASE_STALLED;
    msc->busy = 0u;
    msc->data_remaining = 0u;
    msc->data_residue = 0u;
    msc->streaming = 0u;
    msc->block_ready = 0u;
    msc->halted_in = 1u;
    msc->halted_out = 1u;
    msc->usb.bulk_stall(msc->usb.context, DEN_MSC_EP_IN, true);
    msc->usb.bulk_stall(msc->usb.context, DEN_MSC_EP_OUT, true);
}

static void msc_cbw_received(struct den_msc *msc, uint32_t length)
{
    uint8_t cb_length;

    if (length != DEN_MSC_CBW_BYTES) {
        msc_pipe_stall(msc);
        return;
    }
    if (msc_get_le32(msc->cbw) != DEN_MSC_CBW_SIGNATURE) {
        msc_pipe_stall(msc);
        return;
    }
    cb_length = (uint8_t)(msc->cbw[14] & 0x1Fu);
    if ((cb_length == 0u) || (cb_length > 16u)) {
        msc_pipe_stall(msc);
        return;
    }

    msc->tag = msc_get_le32(&msc->cbw[4]);
    msc->data_expected = msc_get_le32(&msc->cbw[8]);
    msc->direction_in = (uint8_t)((msc->cbw[12] & DEN_MSC_REQ_IN) ? 1u : 0u);
    msc->cdb_length = cb_length;
    msc_command(msc);
}

static uint64_t msc_physical_sector(const struct den_msc *msc, uint64_t lba)
{
    return msc->disk.base_sector_512 + (lba << msc->block_shift);
}

static bool msc_load_block(struct den_msc *msc)
{
    /* One logical block: 8 sectors at 4096 bytes, 1 at 512. */
    return msc->disk.read_512(msc->disk.context,
                              msc_physical_sector(msc, msc->lba),
                              (uint32_t)(1u << msc->block_shift), msc->block);
}

static bool msc_store_block(struct den_msc *msc, uint32_t length)
{
    uint32_t sectors = length >> DEN_MSC_SECTOR_LOG2;

    if (sectors == 0u)
        return true;
    if (msc->disk.write_512 == NULL)
        return false;
    return msc->disk.write_512(msc->disk.context,
                               msc_physical_sector(msc, msc->lba), sectors,
                               msc->block);
}

static void msc_data_in_done(struct den_msc *msc, uint32_t length)
{
    uint32_t requested = msc->chunk;

    if (length > requested)
        length = requested;
    if (length > msc->data_remaining)
        length = msc->data_remaining;

    msc->data_remaining -= length;
    if (length <= msc->data_residue)
        msc->data_residue -= length;
    else
        msc->data_residue = 0u;

    if (length < requested)
        msc->data_remaining = 0u;

    if (msc->data_remaining == 0u) {
        /*
         * BOT §6.7.2 Case 5 (Hi > Di, Di an exact multiple of the max packet
         * size): the host asked for more than was sent, and the amount sent
         * ended on a full packet, so the host cannot tell the data stage ended.
         * Stalling the IN pipe marks the end; without it the host would take
         * the 13-byte CSW as the next data packet.
         */
        if (msc->data_residue != 0u) {
            uint32_t sent = msc->data_expected - msc->data_residue;
            uint32_t mps = (msc->high_speed != 0u) ? 512u : 64u;

            if ((sent != 0u) && ((sent & (mps - 1u)) == 0u)) {
                msc->halted_in = 1u;
                msc->usb.bulk_stall(msc->usb.context, DEN_MSC_EP_IN, true);
            }
        }
        msc_status_begin(msc);
        return;
    }
    if (msc->streaming) {
        msc->lba += 1u; /* the next logical block, not its sectors */
        msc->block_ready = 0u;
    }
}

static void msc_data_out_done(struct den_msc *msc, uint32_t length)
{
    uint32_t requested = msc->chunk;

    if (length > requested)
        length = requested;
    if (length > msc->data_remaining)
        length = msc->data_remaining;

    msc->data_remaining -= length;
    if (length <= msc->data_residue)
        msc->data_residue -= length;
    else
        msc->data_residue = 0u;

    if ((length != 0u) && !msc->disk.read_only) {
        /* A short or unaligned OUT packet is refused before anything is
         * stored: msc_store_block writes floor(length / 512) sectors, so
         * checking after it would put a partial block on the media before
         * the phase error was reported. */
        if (((length & (DEN_MSC_SECTOR_BYTES - 1u)) != 0u) ||
            ((length < requested) && (msc->status == DEN_MSC_CSW_PASSED))) {
            msc->status = DEN_MSC_CSW_PHASE_ERROR;
            msc->data_remaining = 0u;
            msc_status_begin(msc);
            return;
        }
        if (!msc_store_block(msc, length)) {
            msc_sense_set(msc, DEN_MSC_SENSE_MEDIUM_ERROR,
                          DEN_MSC_ASC_WRITE_ERROR, 0u);
            msc->status = DEN_MSC_CSW_FAILED;
            if (msc->data_remaining == 0u)
                msc_status_begin(msc);
            else
                msc->phase = DEN_MSC_PHASE_DRAIN;
            return;
        }
    }

    if ((length < requested) || (msc->data_remaining == 0u)) {
        if ((length < requested) && (msc->status == DEN_MSC_CSW_PASSED))
            msc->status = DEN_MSC_CSW_PHASE_ERROR;
        msc->data_remaining = 0u;
        msc_status_begin(msc);
        return;
    }
    msc->lba += 1u; /* the next logical block */
}

static void msc_drain_done(struct den_msc *msc, uint32_t length)
{
    uint32_t requested = msc->chunk;

    if (length > requested)
        length = requested;
    if (length > msc->data_remaining)
        length = msc->data_remaining;

    msc->data_remaining -= length;
    if (length <= msc->data_residue)
        msc->data_residue -= length;
    else
        msc->data_residue = 0u;

    if ((length < requested) || (msc->data_remaining == 0u)) {
        msc->data_remaining = 0u;
        msc_status_begin(msc);
        return;
    }
    msc->lba += 1u; /* the next logical block */
    msc->block_ready = 0u;
}

/* --- the public surface --------------------------------------------------- */

den_err den_msc_init(struct den_msc *msc, const struct den_msc_usb *usb,
                     const struct den_msc_disk *disk)
{
    if ((msc == NULL) || (usb == NULL) || (disk == NULL))
        return DEN_ERR_ARGUMENT;
    if ((usb->ep0_tx == NULL) || (usb->ep0_stall == NULL)
        || (usb->ep0_ack == NULL) || (usb->bulk_tx == NULL)
        || (usb->bulk_rx == NULL) || (usb->bulk_stall == NULL))
        return DEN_ERR_ARGUMENT;
    if (disk->read_512 == NULL)
        return DEN_ERR_ARGUMENT;
    if (!disk->read_only && (disk->write_512 == NULL))
        return DEN_ERR_ARGUMENT;
    if (disk->base_sector_512 > DEN_BLOCK_LBA48_LIMIT)
        return DEN_ERR_ARGUMENT;
    if (disk->sector_count_512
        > (DEN_BLOCK_LBA48_LIMIT - disk->base_sector_512))
        return DEN_ERR_ARGUMENT;

    msc->usb = *usb;
    msc->disk = *disk;

    msc->tag = 0u;
    msc->data_expected = 0u;
    msc->data_remaining = 0u;
    msc->data_residue = 0u;
    msc->chunk = 0u;
    msc->lba = 0u;
    msc->phase = DEN_MSC_PHASE_IDLE;
    msc->status = DEN_MSC_CSW_PASSED;
    msc->cdb_length = 0u;
    msc->direction_in = 0u;
    msc->streaming = 0u;
    msc->block_ready = 0u;
    msc->busy = 0u;
    msc->high_speed = 1u;
    msc->configured = 0u;
    msc->config_value = 0u;
    msc->address = 0u;
    msc->ejected = 0u;
    msc->block_log2 = (uint8_t)DEN_MSC_BLOCK_LOG2;
    msc->block_shift = (uint8_t)DEN_MSC_BLOCK_SHIFT;
    msc->media_present = 1u;
    msc->prevent = 0u;
    msc->halted_in = 0u;
    msc->halted_out = 0u;
    msc->allow_write_unlock = 0u;
    msc->unlocked_once = 0u;
    msc->unit_attention_pending = 0u;
    msc->has_product_override = 0u;
    msc->service_refusal_code = 0u;
    msc_zero((uint8_t *)msc->product_override, (uint32_t)DEN_MSC_PRODUCT_MAX);
    msc->on_write_unlock = NULL;
    msc->unlock_context = NULL;
    msc_sense_clear(msc);
    msc_copy((uint8_t *)msc->serial,
             (const uint8_t *)DEN_MSC_SERIAL_DEFAULT,
             (uint32_t)(sizeof(DEN_MSC_SERIAL_DEFAULT) - 1u));
    msc->serial[sizeof(DEN_MSC_SERIAL_DEFAULT) - 1u] = '\0';
    return DEN_OK;
}

void den_msc_set_speed(struct den_msc *msc, bool high_speed)
{
    if (msc != NULL)
        msc->high_speed = high_speed ? 1u : 0u;
}

den_err den_msc_set_block_bytes(struct den_msc *msc, uint32_t block_bytes)
{
    if (msc == NULL)
        return DEN_ERR_ARGUMENT;
    if (block_bytes == DEN_MSC_SECTOR_BYTES) {
        msc->block_log2 = (uint8_t)DEN_MSC_SMALL_BLOCK_LOG2;
        msc->block_shift = (uint8_t)DEN_MSC_SMALL_BLOCK_SHIFT;
        return DEN_OK;
    }
    if (block_bytes == DEN_MSC_BLOCK_BYTES) {
        msc->block_log2 = (uint8_t)DEN_MSC_BLOCK_LOG2;
        msc->block_shift = (uint8_t)DEN_MSC_BLOCK_SHIFT;
        return DEN_OK;
    }
    return DEN_ERR_ARGUMENT;
}

void den_msc_set_media_present(struct den_msc *msc, bool present)
{
    if (msc != NULL)
        msc->media_present = present ? 1u : 0u;
}

den_err den_msc_set_disk_window(struct den_msc *msc,
                                uint64_t base_sector_512,
                                uint64_t sector_count_512)
{
    if (msc == NULL)
        return DEN_ERR_ARGUMENT;
    /* The same LBA48 ceiling `den_msc_init` applies, overflow first so the
     * subtraction below cannot wrap. A zero count passes both checks. */
    if (sector_count_512 > (((uint64_t)0 - (uint64_t)1) - base_sector_512))
        return DEN_ERR_ARGUMENT;
    if (base_sector_512 > DEN_BLOCK_LBA48_LIMIT)
        return DEN_ERR_ARGUMENT;
    if (sector_count_512
        > (DEN_BLOCK_LBA48_LIMIT - base_sector_512))
        return DEN_ERR_ARGUMENT;
    msc->disk.base_sector_512 = base_sector_512;
    msc->disk.sector_count_512 = sector_count_512;
    return DEN_OK;
}

den_err den_msc_set_serial(struct den_msc *msc, const char *serial)
{
    uint32_t i = 0u;

    if ((msc == NULL) || (serial == NULL))
        return DEN_ERR_ARGUMENT;
    while ((i < (DEN_MSC_SERIAL_MAX - 1u)) && (serial[i] != '\0')) {
        msc->serial[i] = serial[i];
        ++i;
    }
    msc->serial[i] = '\0';
    return DEN_OK;
}

den_err den_msc_set_product(struct den_msc *msc, const char *product)
{
    uint32_t i = 0u;

    if (msc == NULL)
        return DEN_ERR_ARGUMENT;
    if ((product == NULL) || (product[0] == '\0')) {
        msc->has_product_override = 0u;
        msc_zero((uint8_t *)msc->product_override,
                 (uint32_t)DEN_MSC_PRODUCT_MAX);
        return DEN_OK;
    }
    while ((i < (DEN_MSC_PRODUCT_MAX - 1u)) && (product[i] != '\0')) {
        msc->product_override[i] = product[i];
        ++i;
    }
    msc->product_override[i] = '\0';
    msc->has_product_override = 1u;
    return DEN_OK;
}

den_err den_msc_set_write_unlock(struct den_msc *msc, bool allow,
                                 bool (*on_write_unlock)(void *context,
                                                         bool unlock),
                                 void *context)
{
    if (msc == NULL)
        return DEN_ERR_ARGUMENT;
    if (allow && (msc->disk.write_512 == NULL))
        return DEN_ERR_ARGUMENT;
    msc->allow_write_unlock = allow ? 1u : 0u;
    msc->on_write_unlock = on_write_unlock;
    msc->unlock_context = context;
    return DEN_OK;
}

void den_msc_set_read_only(struct den_msc *msc, bool read_only)
{
    if (msc == NULL)
        return;
    if (!read_only && (msc->disk.write_512 == NULL))
        return;
    msc->disk.read_only = read_only;
}

void den_msc_set_service_info(struct den_msc *msc, uint16_t refusal_code)
{
    if (msc != NULL)
        msc->service_refusal_code = refusal_code;
}

bool den_msc_is_read_only(const struct den_msc *msc)
{
    if (msc == NULL)
        return true;
    return msc->disk.read_only;
}

static bool msc_control_in(struct den_msc *msc, const uint8_t *data,
                           uint16_t length, uint16_t requested)
{
    if (length > requested)
        length = requested;
    if (!msc->usb.ep0_tx(msc->usb.context, data, length)) {
        msc->usb.ep0_stall(msc->usb.context);
        return false;
    }
    return true;
}

static bool msc_endpoint_known(uint8_t endpoint)
{
    return (endpoint == DEN_MSC_EP_IN) || (endpoint == DEN_MSC_EP_OUT);
}

static den_err msc_get_descriptor(struct den_msc *msc, uint8_t type,
                                  uint8_t index, uint16_t requested)
{
    uint8_t response[DEN_MSC_STRING_BYTES_MAX];
    uint16_t length;

    switch (type) {
    case DEN_MSC_DESC_DEVICE:
        if (index != 0u) {
            msc->usb.ep0_stall(msc->usb.context);
            return DEN_ERR_UNSUPPORTED;
        }
        length = msc_device_descriptor(response);
        break;

    case DEN_MSC_DESC_CONFIG:
        if (index != 0u) {
            msc->usb.ep0_stall(msc->usb.context);
            return DEN_ERR_UNSUPPORTED;
        }
        length = msc_config_descriptor(response, msc->high_speed != 0u, false);
        break;

    case DEN_MSC_DESC_OTHER_SPEED_CONFIG:
        if (index != 0u) {
            msc->usb.ep0_stall(msc->usb.context);
            return DEN_ERR_UNSUPPORTED;
        }
        length = msc_config_descriptor(response, msc->high_speed == 0u, true);
        break;

    case DEN_MSC_DESC_DEVICE_QUALIFIER:
        if (index != 0u) {
            msc->usb.ep0_stall(msc->usb.context);
            return DEN_ERR_UNSUPPORTED;
        }
        length = msc_qualifier_descriptor(response);
        break;

    case DEN_MSC_DESC_STRING:
        if (index == 0u) {
            response[0] = 4u;
            response[1] = DEN_MSC_DESC_STRING;
            response[2] = 0x09u; /* en-US */
            response[3] = 0x04u;
            length = 4u;
        } else if (index == 1u) {
            length = msc_string_descriptor(response, "DenPod");
        } else if (index == 2u) {
            length = msc_string_descriptor(
                response,
                (msc->has_product_override != 0u) ? msc->product_override
                                                  : "DenPod Classic");
        } else if (index == 3u) {
            length = msc_string_descriptor(response, msc->serial);
        } else {
            msc->usb.ep0_stall(msc->usb.context);
            return DEN_ERR_UNSUPPORTED;
        }
        break;

    default:
        msc->usb.ep0_stall(msc->usb.context);
        return DEN_ERR_UNSUPPORTED;
    }

    return msc_control_in(msc, response, length, requested)
               ? DEN_OK
               : DEN_ERR_UNSUPPORTED;
}

den_err den_msc_handle_setup(struct den_msc *msc, const uint8_t setup[8])
{
    uint8_t type;
    uint8_t request;
    uint8_t recipient;
    uint16_t value;
    uint16_t index;
    uint16_t length;

    if ((msc == NULL) || (setup == NULL))
        return DEN_ERR_ARGUMENT;

    type = setup[0];
    request = setup[1];
    value = msc_get_le16(&setup[2]);
    index = msc_get_le16(&setup[4]);
    length = msc_get_le16(&setup[6]);
    recipient = (uint8_t)(type & DEN_MSC_RECIPIENT_MASK);

    /* Device-recipient vendor request for hosts whose disk driver owns
     * the SCSI task interface. Only Service Mode installs a physical
     * confirmation callback. Never borrow the bulk transfer buffer. */
    if ((type == 0xC0u) && (request == DEN_MSC_SCSI_VENDOR_DENPOD)
        && (index == 0x5044u) && (length == DEN_MSC_VENDOR_STATUS_BYTES)
        && (msc->configured != 0u) && (msc->phase == DEN_MSC_PHASE_IDLE)
        && (msc->allow_write_unlock != 0u) && (msc->on_write_unlock != NULL)
        && ((value == DEN_MSC_VENDOR_STATUS) || (value == DEN_MSC_VENDOR_RELOCK)
            || (value == DEN_MSC_VENDOR_UNLOCK))) {
        uint8_t reply[DEN_MSC_VENDOR_STATUS_BYTES];
        bool was_locked = msc->disk.read_only;
        if (value == DEN_MSC_VENDOR_UNLOCK)
            (void)msc_service_unlock(msc);
        if (value == DEN_MSC_VENDOR_RELOCK)
            msc_service_relock(msc);
        msc_service_status(msc, reply);
        if (!msc_control_in(msc, reply, sizeof(reply), length)) {
            if (was_locked && !msc->disk.read_only)
                msc_service_relock(msc);
            return DEN_ERR_UNSUPPORTED;
        }
        return DEN_OK;
    }

    if ((type & DEN_MSC_REQ_TYPE_MASK) == DEN_MSC_REQ_TYPE_STANDARD) {
        if ((type & DEN_MSC_REQ_IN) != 0u) {
            switch (request) {
            case DEN_MSC_REQ_GET_STATUS: {
                uint8_t status[2] = {0u, 0u};
                if (recipient == DEN_MSC_RECIPIENT_ENDPOINT) {
                    uint8_t endpoint = (uint8_t)(index & 0xFFu);
                    if (!msc_endpoint_known(endpoint)) {
                        msc->usb.ep0_stall(msc->usb.context);
                        return DEN_ERR_UNSUPPORTED;
                    }
                    if ((endpoint == DEN_MSC_EP_IN) && (msc->halted_in != 0u))
                        status[0] = 1u;
                    if ((endpoint == DEN_MSC_EP_OUT) && (msc->halted_out != 0u))
                        status[0] = 1u;
                }
                if (!msc_control_in(msc, status, 2u, length))
                    return DEN_ERR_UNSUPPORTED;
                return DEN_OK;
            }

            case DEN_MSC_REQ_GET_DESCRIPTOR:
                return msc_get_descriptor(msc, (uint8_t)(value >> 8),
                                          (uint8_t)(value & 0xFFu), length);

            case DEN_MSC_REQ_GET_CONFIGURATION: {
                uint8_t response = msc->config_value;
                if (!msc_control_in(msc, &response, 1u, length))
                    return DEN_ERR_UNSUPPORTED;
                return DEN_OK;
            }

            case DEN_MSC_REQ_GET_INTERFACE: {
                uint8_t response = 0u;
                if (!msc_control_in(msc, &response, 1u, length))
                    return DEN_ERR_UNSUPPORTED;
                return DEN_OK;
            }

            default:
                break;
            }
        } else {
            switch (request) {
            case DEN_MSC_REQ_SET_ADDRESS:
                if (value > 127u) {
                    msc->usb.ep0_stall(msc->usb.context);
                    return DEN_ERR_UNSUPPORTED;
                }
                msc->address = (uint8_t)value;
                msc->usb.ep0_ack(msc->usb.context);
                if (msc->usb.set_address != NULL)
                    msc->usb.set_address(msc->usb.context, msc->address);
                return DEN_OK;

            case DEN_MSC_REQ_SET_CONFIGURATION:
                if (value > 1u) {
                    msc->usb.ep0_stall(msc->usb.context);
                    return DEN_ERR_UNSUPPORTED;
                }
                den_msc_reset(msc);
                msc->config_value = (uint8_t)value;
                msc->configured = (uint8_t)(value == 1u ? 1u : 0u);
                if (msc->usb.config_eps != NULL)
                    msc->usb.config_eps(msc->usb.context,
                                        value == 1u);
                msc->usb.ep0_ack(msc->usb.context);
                return DEN_OK;

            case DEN_MSC_REQ_SET_INTERFACE:
                if ((index != 0u) || (value != 0u)) {
                    msc->usb.ep0_stall(msc->usb.context);
                    return DEN_ERR_UNSUPPORTED;
                }
                msc->usb.ep0_ack(msc->usb.context);
                return DEN_OK;

            case DEN_MSC_REQ_SET_FEATURE:
            case DEN_MSC_REQ_CLEAR_FEATURE:
                if ((recipient != DEN_MSC_RECIPIENT_ENDPOINT)
                    || (value != DEN_MSC_FEATURE_HALT)) {
                    msc->usb.ep0_stall(msc->usb.context);
                    return DEN_ERR_UNSUPPORTED;
                } else {
                    uint8_t endpoint = (uint8_t)(index & 0xFFu);
                    bool halted = request == DEN_MSC_REQ_SET_FEATURE;
                    if (!msc_endpoint_known(endpoint)) {
                        msc->usb.ep0_stall(msc->usb.context);
                        return DEN_ERR_UNSUPPORTED;
                    }
                    if (endpoint == DEN_MSC_EP_IN)
                        msc->halted_in = halted ? 1u : 0u;
                    else
                        msc->halted_out = halted ? 1u : 0u;
                    msc->usb.bulk_stall(msc->usb.context, endpoint, halted);
                    msc->usb.ep0_ack(msc->usb.context);
                    return DEN_OK;
                }

            default:
                break;
            }
        }
    } else if ((type & DEN_MSC_REQ_TYPE_MASK) == DEN_MSC_REQ_TYPE_CLASS) {
        if ((request == DEN_MSC_REQ_GET_MAX_LUN)
            && ((type & DEN_MSC_REQ_IN) != 0u)
            && (recipient == DEN_MSC_RECIPIENT_INTERFACE)) {
            uint8_t response = 0u; /* one LUN */
            if (!msc_control_in(msc, &response, 1u, length))
                return DEN_ERR_UNSUPPORTED;
            return DEN_OK;
        }
        if ((request == DEN_MSC_REQ_BULK_ONLY_RESET)
            && ((type & DEN_MSC_REQ_IN) == 0u)
            && (recipient == DEN_MSC_RECIPIENT_INTERFACE)) {
            den_msc_bot_reset(msc);
            msc->usb.ep0_ack(msc->usb.context);
            return DEN_OK;
        }
    }

    msc->usb.ep0_stall(msc->usb.context);
    return DEN_ERR_UNSUPPORTED;
}

den_err den_msc_poll(struct den_msc *msc)
{
    uint32_t attempt;

    if (msc == NULL)
        return DEN_ERR_ARGUMENT;
    if (msc->busy != 0u)
        return DEN_ERR_BUSY;

    for (attempt = 0u; attempt < 4u; ++attempt) {
        if (msc->busy != 0u)
            return DEN_ERR_BUSY;

        switch (msc->phase) {
        case DEN_MSC_PHASE_IDLE:
            if (msc->configured == 0u)
                return DEN_OK;
            msc->busy = 1u;
            if (!msc->usb.bulk_rx(msc->usb.context, msc->cbw,
                                  (uint32_t)DEN_MSC_CBW_BYTES)) {
                msc->busy = 0u;
                return DEN_ERR_BUSY;
            }
            return DEN_OK;

        case DEN_MSC_PHASE_DATA_IN:
            if (msc->data_remaining == 0u) {
                msc_status_begin(msc);
                continue;
            }
            if ((msc->streaming != 0u) && (msc->block_ready == 0u)) {
                if (!msc_load_block(msc)) {
                    msc_fail(msc, DEN_MSC_SENSE_MEDIUM_ERROR,
                             DEN_MSC_ASC_READ_ERROR, 0u);
                    return DEN_OK;
                }
                msc->block_ready = 1u;
            }
            /* One logical block per step: 4096 bytes at the default size,
             * 512 at the small size, so a single small block moves 512
             * bytes and the done callbacks advance `lba` by one block. */
            msc->chunk = (msc->data_remaining < msc_block_bytes(msc))
                             ? msc->data_remaining
                             : msc_block_bytes(msc);
            msc->busy = 1u;
            if (!msc->usb.bulk_tx(msc->usb.context, msc->block, msc->chunk)) {
                msc->busy = 0u;
                return DEN_ERR_BUSY;
            }
            return DEN_OK;

        case DEN_MSC_PHASE_DATA_OUT:
        case DEN_MSC_PHASE_DRAIN:
            if (msc->data_remaining == 0u) {
                msc_status_begin(msc);
                continue;
            }
            msc->chunk = (msc->data_remaining < msc_block_bytes(msc))
                             ? msc->data_remaining
                             : msc_block_bytes(msc);
            msc->busy = 1u;
            if (!msc->usb.bulk_rx(msc->usb.context, msc->block, msc->chunk)) {
                msc->busy = 0u;
                return DEN_ERR_BUSY;
            }
            return DEN_OK;

        case DEN_MSC_PHASE_STATUS:
            /*
             * A stalled IN pipe is BOT's short-data signal (Cases 4 and 5).
             * The CSW is the next thing the host reads only after it has
             * cleared the halt, so hold the status stage until then.
             */
            if (msc->halted_in != 0u)
                return DEN_OK;
            msc->busy = 1u;
            if (!msc->usb.bulk_tx(msc->usb.context, msc->csw,
                                  (uint32_t)DEN_MSC_CSW_BYTES)) {
                msc->busy = 0u;
                return DEN_ERR_BUSY;
            }
            return DEN_OK;

        case DEN_MSC_PHASE_STALLED:
            return DEN_ERR_STATE;

        default:
            return DEN_ERR_STATE;
        }
    }
    return DEN_OK;
}

void den_msc_rx_done(struct den_msc *msc, uint32_t length)
{
    if ((msc == NULL) || (msc->busy == 0u))
        return;
    msc->busy = 0u;

    switch (msc->phase) {
    case DEN_MSC_PHASE_IDLE:
        msc_cbw_received(msc, length);
        break;
    case DEN_MSC_PHASE_DATA_OUT:
        msc_data_out_done(msc, length);
        break;
    case DEN_MSC_PHASE_DRAIN:
        msc_drain_done(msc, length);
        break;
    default:
        break;
    }
}

void den_msc_tx_done(struct den_msc *msc, uint32_t length)
{
    if ((msc == NULL) || (msc->busy == 0u))
        return;
    msc->busy = 0u;

    if (msc->phase == DEN_MSC_PHASE_STATUS) {
        msc->phase = DEN_MSC_PHASE_IDLE;
        return;
    }
    if (msc->phase == DEN_MSC_PHASE_DATA_IN)
        msc_data_in_done(msc, length);
}

bool den_msc_idle(const struct den_msc *msc)
{
    if (msc == NULL)
        return false;
    return (msc->phase == DEN_MSC_PHASE_IDLE) && (msc->busy == 0u);
}

void den_msc_bot_reset(struct den_msc *msc)
{
    if (msc == NULL)
        return;
    msc->phase = DEN_MSC_PHASE_IDLE;
    msc->busy = 0u;
    msc->data_expected = 0u;
    msc->data_remaining = 0u;
    msc->data_residue = 0u;
    msc->chunk = 0u;
    msc->streaming = 0u;
    msc->block_ready = 0u;
    msc_sense_clear(msc);
    /* `halted_in`/`halted_out` (and their endpoint stalls and data
     * toggles) are deliberately untouched: a Bulk-Only Reset restarts the
     * BOT state machine, and the host's CLEAR_FEATURE is what clears a
     * halt. `ejected`, media presence, block size and `read_only` are
     * medium/config state, not transfer state, and survive too. */
}

void den_msc_reset(struct den_msc *msc)
{
    if (msc == NULL)
        return;
    den_msc_bot_reset(msc);
    msc->halted_in = 0u;
    msc->halted_out = 0u;
    /* A bus reset / SET_CONFIGURATION ends any Service Mode unlock, so it
     * cannot leak across a re-enumeration. A normally writable disk (write
     * unlock never enabled) keeps its initial `read_only`. */
    if (msc->allow_write_unlock != 0u)
        msc->disk.read_only = true;
    msc->unit_attention_pending = 0u;
    msc->usb.bulk_stall(msc->usb.context, DEN_MSC_EP_IN, false);
    msc->usb.bulk_stall(msc->usb.context, DEN_MSC_EP_OUT, false);
}

/* The 512-byte boundary at which Apple's Disk Mode starts the music volume.
 * The values are the boot chain's shrouded bases (den_boot_disk.c), which are
 * the known 6G/7G firmware partition ends. */
static const uint32_t den_msc_shroud_bases[] = {
    0x000601f8u, 0x00060000u, 0x000603f0u, 0x000201f8u, 0x00020000u,
    0x000203f0u, 0x000401f8u, 0x00040000u, 0x000403f0u, 0x000801f8u,
    0x00080000u, 0x000101f8u, 0x00010000u, 0x000301f8u, 0x00030000u,
    0x000501f8u, 0x00050000u, 0x000701f8u, 0x00070000u, 0x000013f0u,
    0x0001f000u, 0x000001f8u
};

static bool msc_known_shroud_base(uint64_t base)
{
    uint32_t i;

    for (i = 0u;
         i < (uint32_t)(sizeof(den_msc_shroud_bases)
                        / sizeof(den_msc_shroud_bases[0]));
         ++i) {
        if (base == (uint64_t)den_msc_shroud_bases[i])
            return true;
    }
    return false;
}

uint64_t den_msc_detect_shrouded_base(const struct den_msc_disk *disk)
{
    uint8_t mbr[DEN_MSC_SECTOR_BYTES];
    uint32_t i;

    if ((disk == NULL) || (disk->read_512 == NULL))
        return 0u;
    if (!disk->read_512(disk->context, 0u, 1u, mbr))
        return 0u;
    if ((mbr[510] != 0x55u) || (mbr[511] != 0xAAu))
        return 0u;

    for (i = 0u; i < 4u; ++i) {
        const uint8_t *entry = &mbr[446u + (i * 16u)];
        uint64_t start = (uint64_t)msc_get_le32(&entry[8]);
        uint64_t count = (uint64_t)msc_get_le32(&entry[12]);
        uint64_t end;
        uint64_t candidate;

        if ((start == 0u) && (count == 0u))
            continue;
        end = start + count;

        /* The Apple MBR expresses the shroud in 4 KiB units, so its end
         * becomes a 512-byte sector by shifting left three. The other three
         * forms are accepted because a virtual MBR may already be in 512-byte
         * units, and the boot chain learned to read both. */
        candidate = end << 3;
        if (msc_known_shroud_base(candidate))
            return candidate;
        if (msc_known_shroud_base(end))
            return end;
        candidate = start << 3;
        if (msc_known_shroud_base(candidate))
            return candidate;
        if (msc_known_shroud_base(start))
            return start;
    }
    return 0u;
}
