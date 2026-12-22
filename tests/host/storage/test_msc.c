/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The mass-storage service against a transport and a disk that do not exist.
 *
 * The suite is deliberately end to end: a SETUP packet goes through the same
 * handler endpoint zero uses, a CBW goes through the same bulk state machine a
 * cable drives, and every byte of a READ or WRITE crosses the 4096-to-512
 * translation. A unit test of the SCSI switch would be green while the host
 * hung on the first phase error, which is the failure this suite exists to
 * catch.
 */
#include "den_msc.h"
#include "storage_test.h"

#include <stddef.h>
#include <string.h>

#define FAKE_SECTORS 2048u
#define FAKE_HOST_BYTES 16384u
#define FAKE_DEVICE_BYTES 16384u

struct fake_disk {
    uint8_t bytes[FAKE_SECTORS * 512u];
    uint32_t read_requests;
    uint32_t write_requests;
    uint32_t flush_requests;
    uint32_t eject_requests;
    uint64_t last_read_sector;
    uint64_t last_write_sector;
    uint32_t last_read_count;
    uint32_t last_write_count;
    uint8_t patterned;
    uint8_t fail_read;
    uint8_t fail_write;
    uint8_t fail_flush;
};

struct fake_usb {
    struct den_msc *msc;
    uint8_t ep0[128];
    uint16_t ep0_length;
    uint16_t ep0_acks;
    uint16_t ep0_stalls;
    uint8_t address;
    uint8_t configured;
    uint8_t halted_in;
    uint8_t halted_out;
    uint16_t stall_in_calls;
    uint16_t stall_out_calls;

    uint8_t host[FAKE_HOST_BYTES];
    uint32_t host_length;
    uint32_t host_pos;

    uint8_t device[FAKE_DEVICE_BYTES];
    uint32_t device_length;
    const uint8_t *tx_data;
    uint32_t tx_length;
    uint8_t *rx_data;
    uint32_t rx_length;
    uint8_t tx_pending;
    uint8_t rx_pending;

    uint8_t last_csw[13];
    uint32_t last_data_length;
    uint32_t current_tag;
    uint8_t got_csw;
};

static struct fake_disk fake_disk;
static struct fake_usb fake_usb;
static struct den_msc msc;
static uint32_t next_tag = 0x11223344u;
static uint8_t transfer[8192];

/* --- byte order, the test's own copy ------------------------------------- */

static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
           | ((uint32_t)p[3] << 24);
}

static uint16_t get_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t get_be24(const uint8_t *p)
{
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
}

static uint32_t get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
           | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t get_be64(const uint8_t *p)
{
    return ((uint64_t)get_be32(p) << 32) | (uint64_t)get_be32(p + 4);
}

static void put_le32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
    p[2] = (uint8_t)((value >> 16) & 0xFFu);
    p[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static uint8_t fake_pattern(uint64_t sector, uint32_t offset)
{
    return (uint8_t)(((sector * 13u) + (offset * 7u) + 0x5Au) & 0xFFu);
}

/* --- the disk ------------------------------------------------------------ */

static bool fake_read_512(void *context, uint64_t sector, uint32_t count,
                          void *buffer)
{
    struct fake_disk *disk = context;
    uint8_t *out = buffer;
    uint32_t i;

    if (disk->fail_read != 0u)
        return false;
    ++disk->read_requests;
    disk->last_read_sector = sector;
    disk->last_read_count = count;
    for (i = 0u; i < (count * 512u); ++i) {
        uint64_t at = sector + (i >> 9);
        uint32_t offset = i & 511u;
        if ((disk->patterned != 0u) || (at >= FAKE_SECTORS))
            out[i] = fake_pattern(at, offset);
        else
            out[i] = disk->bytes[((uint32_t)at << 9) + offset];
    }
    return true;
}

static bool fake_write_512(void *context, uint64_t sector, uint32_t count,
                           const void *buffer)
{
    struct fake_disk *disk = context;
    const uint8_t *in = buffer;
    uint32_t i;

    if (disk->fail_write != 0u)
        return false;
    ++disk->write_requests;
    disk->last_write_sector = sector;
    disk->last_write_count = count;
    for (i = 0u; i < (count * 512u); ++i) {
        uint64_t at = sector + (i >> 9);
        uint32_t offset = i & 511u;
        if (at < FAKE_SECTORS)
            disk->bytes[((uint32_t)at << 9) + offset] = in[i];
    }
    return true;
}

static bool fake_flush(void *context)
{
    struct fake_disk *disk = context;

    ++disk->flush_requests;
    return disk->fail_flush == 0u;
}

static void fake_eject(void *context)
{
    struct fake_disk *disk = context;

    ++disk->eject_requests;
}

/* --- the transport ------------------------------------------------------- */

static bool fake_ep0_tx(void *context, const uint8_t *data, uint16_t length)
{
    struct fake_usb *usb = context;

    if (length > sizeof(usb->ep0))
        return false;
    memcpy(usb->ep0, data, length);
    usb->ep0_length = length;
    return true;
}

static void fake_ep0_stall(void *context)
{
    struct fake_usb *usb = context;

    ++usb->ep0_stalls;
}

static void fake_ep0_ack(void *context)
{
    struct fake_usb *usb = context;

    ++usb->ep0_acks;
}

static void fake_set_address(void *context, uint8_t address)
{
    struct fake_usb *usb = context;

    usb->address = address;
}

static void fake_config_eps(void *context, bool configured)
{
    struct fake_usb *usb = context;

    usb->configured = configured ? 1u : 0u;
}

static bool fake_bulk_tx(void *context, const uint8_t *data, uint32_t length)
{
    struct fake_usb *usb = context;

    if (usb->tx_pending != 0u)
        return false;
    if ((usb->device_length + length) > sizeof(usb->device))
        return false;
    memcpy(&usb->device[usb->device_length], data, length);
    usb->device_length += length;
    usb->tx_data = data;
    usb->tx_length = length;
    usb->tx_pending = 1u;
    return true;
}

static bool fake_bulk_rx(void *context, uint8_t *data, uint32_t length)
{
    struct fake_usb *usb = context;

    if (usb->rx_pending != 0u)
        return false;
    if (length > (usb->host_length - usb->host_pos))
        return false;
    memcpy(data, &usb->host[usb->host_pos], length);
    usb->host_pos += length;
    usb->rx_data = data;
    usb->rx_length = length;
    usb->rx_pending = 1u;
    return true;
}

static void fake_bulk_stall(void *context, uint8_t endpoint, bool stalled)
{
    struct fake_usb *usb = context;

    if (endpoint == DEN_MSC_EP_IN) {
        usb->halted_in = stalled ? 1u : 0u;
        if (stalled)
            ++usb->stall_in_calls;
    } else if (endpoint == DEN_MSC_EP_OUT) {
        usb->halted_out = stalled ? 1u : 0u;
        if (stalled)
            ++usb->stall_out_calls;
    }
}

static void fake_rx_complete(void)
{
    uint32_t length = fake_usb.rx_length;

    fake_usb.rx_pending = 0u;
    den_msc_rx_done(fake_usb.msc, length);
}

static void fake_tx_complete(void)
{
    uint32_t length = fake_usb.tx_length;
    uint8_t is_csw;

    is_csw = (uint8_t)((length == 13u) && (fake_usb.tx_data[0] == 0x55u)
                       && (fake_usb.tx_data[1] == 0x53u)
                       && (fake_usb.tx_data[2] == 0x42u)
                       && (fake_usb.tx_data[3] == 0x53u));
    fake_usb.tx_pending = 0u;
    if (is_csw != 0u) {
        memcpy(fake_usb.last_csw, fake_usb.tx_data, 13u);
        fake_usb.last_data_length = fake_usb.device_length - 13u;
        fake_usb.got_csw = 1u;
    }
    den_msc_tx_done(fake_usb.msc, length);
}

/* --- the harness --------------------------------------------------------- */

static void host_reset(void)
{
    fake_usb.host_length = 0u;
    fake_usb.host_pos = 0u;
}

static void host_append(const uint8_t *data, uint32_t length)
{
    memcpy(&fake_usb.host[fake_usb.host_length], data, length);
    fake_usb.host_length += length;
}

static den_err control(uint8_t type, uint8_t request, uint16_t value,
                       uint16_t index, uint16_t length)
{
    uint8_t setup[8];

    fake_usb.ep0_length = 0u;
    fake_usb.ep0_acks = 0u;
    fake_usb.ep0_stalls = 0u;
    setup[0] = type;
    setup[1] = request;
    setup[2] = (uint8_t)(value & 0xFFu);
    setup[3] = (uint8_t)((value >> 8) & 0xFFu);
    setup[4] = (uint8_t)(index & 0xFFu);
    setup[5] = (uint8_t)((index >> 8) & 0xFFu);
    setup[6] = (uint8_t)(length & 0xFFu);
    setup[7] = (uint8_t)((length >> 8) & 0xFFu);
    return den_msc_handle_setup(&msc, setup);
}

static int configure(void)
{
    CHECK(control(0x00u, 0x09u, 1u, 0u, 0u) == DEN_OK);
    CHECK(fake_usb.configured == 1u);
    return 0;
}

static int msc_setup(bool read_only, uint64_t sectors, uint64_t base)
{
    struct den_msc_usb usb;
    struct den_msc_disk disk;

    memset(&fake_disk, 0, sizeof(fake_disk));
    memset(&fake_usb, 0, sizeof(fake_usb));
    memset(&msc, 0, sizeof(msc));
    memset(transfer, 0, sizeof(transfer));

    fake_usb.msc = &msc;

    usb.context = &fake_usb;
    usb.ep0_tx = fake_ep0_tx;
    usb.ep0_stall = fake_ep0_stall;
    usb.ep0_ack = fake_ep0_ack;
    usb.set_address = fake_set_address;
    usb.config_eps = fake_config_eps;
    usb.bulk_tx = fake_bulk_tx;
    usb.bulk_rx = fake_bulk_rx;
    usb.bulk_stall = fake_bulk_stall;

    disk.sector_count_512 = sectors;
    disk.base_sector_512 = base;
    disk.read_only = read_only;
    disk.read_512 = fake_read_512;
    disk.write_512 = fake_write_512;
    disk.flush = fake_flush;
    disk.on_eject = fake_eject;
    disk.context = &fake_disk;

    CHECK(den_msc_init(&msc, &usb, &disk) == DEN_OK);
    CHECK(den_msc_idle(&msc));
    return 0;
}

static void build_cbw(uint8_t cbw[31], uint32_t tag, uint32_t transfer_length,
                      bool in, uint8_t lun, const uint8_t *cdb,
                      uint8_t cdb_length)
{
    memset(cbw, 0, 31u);
    put_le32(&cbw[0], 0x43425355u);
    put_le32(&cbw[4], tag);
    put_le32(&cbw[8], transfer_length);
    cbw[12] = in ? 0x80u : 0x00u;
    cbw[13] = (uint8_t)(lun & 0x0Fu);
    cbw[14] = (uint8_t)(cdb_length & 0x1Fu);
    memcpy(&cbw[15], cdb, cdb_length);
}

static int run_bot_full(const uint8_t *cdb, uint8_t cdb_length,
                        uint32_t transfer_length, bool in, const uint8_t *out,
                        uint32_t out_length, uint8_t lun)
{
    uint8_t cbw[31];
    uint32_t tag = next_tag++;
    uint32_t i;

    host_reset();
    fake_usb.device_length = 0u;
    fake_usb.got_csw = 0u;
    fake_usb.last_data_length = 0u;
    fake_usb.current_tag = tag;
    build_cbw(cbw, tag, transfer_length, in, lun, cdb, cdb_length);
    host_append(cbw, 31u);
    if (out_length != 0u)
        host_append(out, out_length);

    for (i = 0u; i < 512u; ++i) {
        den_err error;

        /*
         * BOT §6.7.2 Cases 4 and 5 end a short IN data stage by stalling
         * EP_IN. The host's CLEAR_FEATURE(ENDPOINT_HALT) is what lets the
         * CSW follow, so a host model that never clears it would hang here.
         */
        if (fake_usb.halted_in != 0u)
            CHECK(control(0x02u, 0x01u, 0u, DEN_MSC_EP_IN, 0u) == DEN_OK);

        error = den_msc_poll(&msc);

        if (fake_usb.tx_pending != 0u) {
            fake_tx_complete();
            if (fake_usb.got_csw != 0u)
                return 0;
            continue;
        }
        if (fake_usb.rx_pending != 0u) {
            fake_rx_complete();
            continue;
        }
        if ((error == DEN_ERR_STATE) || (error == DEN_ERR_ARGUMENT))
            return -1;
        if ((error == DEN_OK) && den_msc_idle(&msc))
            break;
    }
    return -1;
}

static int run_bot(const uint8_t *cdb, uint8_t cdb_length,
                   uint32_t transfer_length, bool in, const uint8_t *out,
                   uint32_t out_length)
{
    return run_bot_full(cdb, cdb_length, transfer_length, in, out, out_length,
                        0u);
}

static int expect_csw(uint8_t status)
{
    CHECK(fake_usb.got_csw != 0u);
    CHECK(fake_usb.last_csw[0] == 0x55u);
    CHECK(fake_usb.last_csw[1] == 0x53u);
    CHECK(fake_usb.last_csw[2] == 0x42u);
    CHECK(fake_usb.last_csw[3] == 0x53u);
    CHECK(get_le32(&fake_usb.last_csw[4]) == fake_usb.current_tag);
    CHECK(fake_usb.last_csw[12] == status);
    return 0;
}

static uint32_t csw_residue(void)
{
    return get_le32(&fake_usb.last_csw[8]);
}

static int get_sense(uint8_t sense[18])
{
    const uint8_t cdb[6] = {0x03u, 0x00u, 0x00u, 0x00u, 18u, 0x00u};

    CHECK(run_bot(cdb, 6u, 18u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length >= 18u);
    memcpy(sense, fake_usb.device, 18u);
    return 0;
}

static int descriptor_is_string(const uint8_t *descriptor, const char *text)
{
    uint16_t length = descriptor[0];
    uint32_t chars;
    uint32_t i;

    if ((length < 2u) || (descriptor[1] != 3u))
        return 0;
    chars = (uint32_t)((length - 2u) >> 1);
    if (chars != (uint32_t)strlen(text))
        return 0;
    for (i = 0u; i < chars; ++i) {
        if (descriptor[2u + (i << 1)] != (uint8_t)text[i])
            return 0;
        if (descriptor[3u + (i << 1)] != 0u)
            return 0;
    }
    return 1;
}

/* --- endpoint zero: descriptors ------------------------------------------ */

static int case_descriptors(void)
{
    if (msc_setup(false, 512u, 0u) != 0)
        return 1;

    CHECK(control(0x80u, 0x06u, 0x0100u, 0u, 18u) == DEN_OK);
    CHECK(fake_usb.ep0_length == 18u);
    CHECK(fake_usb.ep0[0] == 18u);
    CHECK(fake_usb.ep0[1] == 1u);
    CHECK(get_le16(&fake_usb.ep0[2]) == 0x0200u);
    CHECK(fake_usb.ep0[7] == 64u);
    CHECK(get_le16(&fake_usb.ep0[8]) != 0u);
    CHECK(fake_usb.ep0[17] == 1u);

    CHECK(control(0x80u, 0x06u, 0x0200u, 0u, 32u) == DEN_OK);
    CHECK(fake_usb.ep0_length == 32u);
    CHECK(get_le16(&fake_usb.ep0[2]) == 32u);
    /* Parse the descriptor the way a host does: config, then interface, then
     * two endpoints, each at the offset its predecessor's bLength names. */
    CHECK(fake_usb.ep0[0] == 9u);
    CHECK(fake_usb.ep0[1] == 2u);
    CHECK(fake_usb.ep0[9] == 9u);
    CHECK(fake_usb.ep0[10] == 4u);
    CHECK(fake_usb.ep0[11] == 0u);
    CHECK(fake_usb.ep0[13] == 2u);
    CHECK(fake_usb.ep0[14] == 0x08u);
    CHECK(fake_usb.ep0[15] == 0x06u);
    CHECK(fake_usb.ep0[16] == 0x50u);
    CHECK(fake_usb.ep0[18] == 7u);
    CHECK(fake_usb.ep0[19] == 5u);
    CHECK(fake_usb.ep0[20] == DEN_MSC_EP_IN);
    CHECK(fake_usb.ep0[21] == 0x02u);
    CHECK(get_le16(&fake_usb.ep0[22]) == 512u);
    CHECK(fake_usb.ep0[25] == 7u);
    CHECK(fake_usb.ep0[26] == 5u);
    CHECK(fake_usb.ep0[27] == DEN_MSC_EP_OUT);
    CHECK(fake_usb.ep0[28] == 0x02u);
    CHECK(get_le16(&fake_usb.ep0[29]) == 512u);
    CHECK(fake_usb.ep0[31] == 0u);

    /* A host may read the nine-byte header first. */
    CHECK(control(0x80u, 0x06u, 0x0200u, 0u, 9u) == DEN_OK);
    CHECK(fake_usb.ep0_length == 9u);
    CHECK(get_le16(&fake_usb.ep0[2]) == 32u);

    den_msc_set_speed(&msc, false);
    CHECK(control(0x80u, 0x06u, 0x0200u, 0u, 32u) == DEN_OK);
    CHECK(get_le16(&fake_usb.ep0[22]) == 64u);
    CHECK(get_le16(&fake_usb.ep0[29]) == 64u);

    /* The other-speed descriptor inverts the current speed. */
    CHECK(control(0x80u, 0x06u, 0x0700u, 0u, 32u) == DEN_OK);
    CHECK(fake_usb.ep0[1] == 7u);
    CHECK(get_le16(&fake_usb.ep0[22]) == 512u);
    CHECK(get_le16(&fake_usb.ep0[29]) == 512u);

    CHECK(control(0x80u, 0x06u, 0x0600u, 0u, 10u) == DEN_OK);
    CHECK(fake_usb.ep0_length == 10u);
    CHECK(fake_usb.ep0[1] == 6u);
    CHECK(fake_usb.ep0[7] == 64u);

    CHECK(control(0x80u, 0x06u, 0x0500u, 0u, 10u) == DEN_ERR_UNSUPPORTED);
    CHECK(fake_usb.ep0_stalls == 1u);
    return 0;
}

static int case_strings(void)
{
    if (msc_setup(false, 512u, 0u) != 0)
        return 1;

    CHECK(control(0x80u, 0x06u, 0x0300u, 0x0409u, 255u) == DEN_OK);
    CHECK(fake_usb.ep0_length == 4u);
    CHECK(fake_usb.ep0[1] == 3u);
    CHECK(fake_usb.ep0[2] == 0x09u);
    CHECK(fake_usb.ep0[3] == 0x04u);

    CHECK(control(0x80u, 0x06u, 0x0301u, 0x0409u, 255u) == DEN_OK);
    CHECK(descriptor_is_string(fake_usb.ep0, "DenPod"));

    CHECK(control(0x80u, 0x06u, 0x0302u, 0x0409u, 255u) == DEN_OK);
    CHECK(descriptor_is_string(fake_usb.ep0, "DenPod Classic"));

    CHECK(control(0x80u, 0x06u, 0x0303u, 0x0409u, 255u) == DEN_OK);
    CHECK(descriptor_is_string(fake_usb.ep0, DEN_MSC_SERIAL_DEFAULT));

    CHECK(den_msc_set_serial(&msc, "DEN1234567890") == DEN_OK);
    CHECK(control(0x80u, 0x06u, 0x0303u, 0x0409u, 255u) == DEN_OK);
    CHECK(descriptor_is_string(fake_usb.ep0, "DEN1234567890"));

    /* The host may ask for fewer bytes than the descriptor holds. */
    CHECK(control(0x80u, 0x06u, 0x0302u, 0x0409u, 4u) == DEN_OK);
    CHECK(fake_usb.ep0_length == 4u);

    CHECK(control(0x80u, 0x06u, 0x0309u, 0x0409u, 255u)
          == DEN_ERR_UNSUPPORTED);
    CHECK(fake_usb.ep0_stalls == 1u);
    return 0;
}

/* --- endpoint zero: standard and class requests -------------------------- */

static int case_standard_requests(void)
{
    if (msc_setup(false, 512u, 0u) != 0)
        return 1;

    CHECK(control(0x80u, 0x00u, 0u, 0u, 2u) == DEN_OK);
    CHECK(fake_usb.ep0_length == 2u);
    CHECK(fake_usb.ep0[0] == 0u);
    CHECK(fake_usb.ep0[1] == 0u);

    CHECK(control(0x00u, 0x05u, 7u, 0u, 0u) == DEN_OK);
    CHECK(fake_usb.address == 7u);
    CHECK(fake_usb.ep0_acks == 1u);

    CHECK(control(0x00u, 0x09u, 1u, 0u, 0u) == DEN_OK);
    CHECK(fake_usb.configured == 1u);
    CHECK(msc.config_value == 1u);
    CHECK(fake_usb.ep0_acks == 1u);

    CHECK(control(0x80u, 0x08u, 0u, 0u, 1u) == DEN_OK);
    CHECK(fake_usb.ep0_length == 1u);
    CHECK(fake_usb.ep0[0] == 1u);

    CHECK(control(0x81u, 0x0Au, 0u, 0u, 1u) == DEN_OK);
    CHECK(fake_usb.ep0_length == 1u);
    CHECK(fake_usb.ep0[0] == 0u);

    CHECK(control(0x00u, 0x0Bu, 0u, 0u, 0u) == DEN_OK);
    CHECK(fake_usb.ep0_acks == 1u);

    CHECK(control(0x02u, 0x03u, 0u, DEN_MSC_EP_IN, 0u) == DEN_OK);
    CHECK(fake_usb.halted_in == 1u);
    CHECK(fake_usb.stall_in_calls == 1u);
    CHECK(control(0x82u, 0x00u, 0u, DEN_MSC_EP_IN, 2u) == DEN_OK);
    CHECK(fake_usb.ep0[0] == 1u);
    CHECK(control(0x02u, 0x01u, 0u, DEN_MSC_EP_IN, 0u) == DEN_OK);
    CHECK(fake_usb.halted_in == 0u);
    CHECK(control(0x82u, 0x00u, 0u, DEN_MSC_EP_IN, 2u) == DEN_OK);
    CHECK(fake_usb.ep0[0] == 0u);

    CHECK(control(0x02u, 0x03u, 0u, DEN_MSC_EP_OUT, 0u) == DEN_OK);
    CHECK(fake_usb.halted_out == 1u);
    CHECK(control(0x02u, 0x01u, 0u, DEN_MSC_EP_OUT, 0u) == DEN_OK);
    CHECK(fake_usb.halted_out == 0u);

    CHECK(control(0x00u, 0x09u, 0u, 0u, 0u) == DEN_OK);
    CHECK(fake_usb.configured == 0u);

    CHECK(control(0x80u, 0x99u, 0u, 0u, 0u) == DEN_ERR_UNSUPPORTED);
    CHECK(control(0x00u, 0x05u, 200u, 0u, 0u) == DEN_ERR_UNSUPPORTED);
    CHECK(control(0x00u, 0x09u, 2u, 0u, 0u) == DEN_ERR_UNSUPPORTED);
    return 0;
}

static int case_bot_class_requests(void)
{
    if (msc_setup(false, 512u, 0u) != 0)
        return 1;

    CHECK(control(0xA1u, 0xFEu, 0u, 0u, 1u) == DEN_OK);
    CHECK(fake_usb.ep0_length == 1u);
    CHECK(fake_usb.ep0[0] == 0u);

    CHECK(control(0x21u, 0xFFu, 0u, 0u, 0u) == DEN_OK);
    CHECK(fake_usb.ep0_acks == 1u);
    CHECK(den_msc_idle(&msc));

    CHECK(control(0xA1u, 0xFFu, 0u, 0u, 0u) == DEN_ERR_UNSUPPORTED);
    CHECK(control(0x21u, 0xFEu, 0u, 0u, 1u) == DEN_ERR_UNSUPPORTED);
    return 0;
}

/* --- the transport -------------------------------------------------------- */

static int case_test_unit_ready(void)
{
    const uint8_t cdb[6] = {0x00u, 0u, 0u, 0u, 0u, 0u};

    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;

    CHECK(run_bot(cdb, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(csw_residue() == 0u);
    CHECK(fake_usb.last_data_length == 0u);
    return 0;
}

static int case_malformed_cbw(void)
{
    uint8_t cbw[31];
    uint8_t cdb[6] = {0x00u, 0u, 0u, 0u, 0u, 0u};

    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;

    /* A CBW with the wrong signature stalls both bulk pipes. */
    memset(cbw, 0, sizeof(cbw));
    host_reset();
    host_append(cbw, 31u);
    CHECK(den_msc_poll(&msc) == DEN_OK);
    CHECK(fake_usb.rx_pending == 1u);
    fake_rx_complete();
    CHECK(fake_usb.stall_in_calls == 1u);
    CHECK(fake_usb.stall_out_calls == 1u);
    CHECK(den_msc_idle(&msc) == false);
    CHECK(den_msc_poll(&msc) == DEN_ERR_STATE);

    /*
     * BULK_ONLY_RESET restarts the BOT state machine but does not clear
     * the halts or their data toggles (BOT §3.1): the transport is idle
     * again with both pipes still stalled, and the host's CLEAR_FEATURE
     * is what clears each halt.
     */
    CHECK(control(0x21u, 0xFFu, 0u, 0u, 0u) == DEN_OK);
    CHECK(den_msc_idle(&msc));
    CHECK(msc.halted_in == 1u);
    CHECK(msc.halted_out == 1u);
    CHECK(fake_usb.halted_in == 1u);
    CHECK(fake_usb.halted_out == 1u);
    CHECK(control(0x02u, 0x01u, 0u, DEN_MSC_EP_IN, 0u) == DEN_OK);
    CHECK(fake_usb.halted_in == 0u);
    CHECK(control(0x02u, 0x01u, 0u, DEN_MSC_EP_OUT, 0u) == DEN_OK);
    CHECK(fake_usb.halted_out == 0u);

    /* A short CBW is the same refusal. */
    host_reset();
    host_append(cbw, 31u);
    CHECK(den_msc_poll(&msc) == DEN_OK);
    fake_usb.rx_length = 30u; /* the pipe reports a short packet */
    fake_rx_complete();
    CHECK(fake_usb.stall_in_calls == 2u);
    CHECK(control(0x21u, 0xFFu, 0u, 0u, 0u) == DEN_OK);
    CHECK(fake_usb.halted_in == 1u);
    CHECK(fake_usb.halted_out == 1u);
    CHECK(control(0x02u, 0x01u, 0u, DEN_MSC_EP_IN, 0u) == DEN_OK);
    CHECK(control(0x02u, 0x01u, 0u, DEN_MSC_EP_OUT, 0u) == DEN_OK);
    CHECK(fake_usb.halted_in == 0u);
    CHECK(fake_usb.halted_out == 0u);

    /* A CBW whose CB length is zero is malformed as well. */
    build_cbw(cbw, 1u, 0u, false, 0u, cdb, 6u);
    cbw[14] = 0u;
    host_reset();
    host_append(cbw, 31u);
    CHECK(den_msc_poll(&msc) == DEN_OK);
    fake_rx_complete();
    CHECK(fake_usb.stall_in_calls == 3u);
    return 0;
}

/* --- SCSI ---------------------------------------------------------------- */

static int case_inquiry(void)
{
    uint8_t sense[18];
    uint8_t cdb[6] = {0x12u, 0x00u, 0x00u, 0x00u, 36u, 0x00u};

    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;

    CHECK(run_bot(cdb, 6u, 36u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 36u);
    CHECK(fake_usb.device[0] == 0x00u);
    CHECK((fake_usb.device[1] & 0x80u) != 0u);
    CHECK(fake_usb.device[2] == 0x05u);
    CHECK(fake_usb.device[4] == 31u);
    CHECK(memcmp(&fake_usb.device[8], "DenPod  ", 8u) == 0);
    CHECK(memcmp(&fake_usb.device[16], "Classic", 7u) == 0);
    CHECK(memcmp(&fake_usb.device[32], "1.00", 4u) == 0);

    /* A host that asks for more than the descriptor holds gets a short data
     * stage and the difference as CSW residue, not a stall. */
    cdb[4] = 96u;
    CHECK(run_bot(cdb, 6u, 96u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 36u);
    CHECK(csw_residue() == 60u);

    /* The supported-pages page lists 0x00 and 0x80. */
    cdb[1] = 0x01u;
    cdb[2] = 0x00u;
    cdb[4] = 6u;
    CHECK(run_bot(cdb, 6u, 6u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 6u);
    CHECK(fake_usb.device[3] == 2u);
    CHECK(fake_usb.device[4] == 0x00u);
    CHECK(fake_usb.device[5] == 0x80u);

    /* The unit-serial page carries the serial descriptor's text. */
    cdb[2] = 0x80u;
    cdb[4] = 32u;
    CHECK(run_bot(cdb, 6u, 32u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.device[1] == 0x80u);
    CHECK(fake_usb.device[3] == 16u);
    CHECK(memcmp(&fake_usb.device[4], DEN_MSC_SERIAL_DEFAULT, 16u) == 0);

    /* An unsupported page is an illegal field, not an empty page. */
    cdb[2] = 0x01u;
    cdb[4] = 8u;
    CHECK(run_bot(cdb, 6u, 8u, true, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x05u);
    CHECK(sense[12] == 0x24u);
    CHECK(sense[13] == 0x00u);

    /* Allocation length below the descriptor's own length truncates it. */
    cdb[1] = 0x00u;
    cdb[2] = 0x00u;
    cdb[4] = 8u;
    CHECK(run_bot(cdb, 6u, 8u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 8u);
    return 0;
}

static int case_capacity(void)
{
    uint8_t cdb10[10];
    uint8_t cdb16[16];
    uint8_t format[12];
    uint8_t luns[12];

    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;

    memset(cdb10, 0, sizeof(cdb10));
    cdb10[0] = 0x25u;
    CHECK(run_bot(cdb10, 10u, 8u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 8u);
    CHECK(get_be32(&fake_usb.device[0]) == 63u);
    CHECK(get_be32(&fake_usb.device[4]) == 4096u);

    memset(cdb16, 0, sizeof(cdb16));
    cdb16[0] = 0x9Eu;
    cdb16[1] = 0x10u;
    CHECK(run_bot(cdb16, 16u, 32u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 32u);
    CHECK(get_be64(&fake_usb.device[0]) == 63u);
    CHECK(get_be32(&fake_usb.device[8]) == 4096u);
    CHECK(get_be32(&fake_usb.device[12]) == 0u);

    memset(format, 0, sizeof(format));
    format[0] = 0x23u;
    format[8] = 0x0Cu;
    CHECK(run_bot(format, 12u, 12u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 12u);
    CHECK(get_be32(&fake_usb.device[0]) == 8u);
    CHECK(get_be32(&fake_usb.device[4]) == 64u);
    CHECK(fake_usb.device[8] == 0x02u);
    CHECK(get_be24(&fake_usb.device[9]) == 4096u);

    memset(luns, 0, sizeof(luns));
    luns[0] = 0xA0u;
    luns[10] = 0x10u;
    CHECK(run_bot(luns, 12u, 16u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 16u);
    CHECK(get_be32(&fake_usb.device[0]) == 8u);
    CHECK(get_be32(&fake_usb.device[4]) == 0u);
    CHECK(get_be64(&fake_usb.device[8]) == 0u);
    return 0;
}

static int case_mode_sense(void)
{
    uint8_t cdb6[6] = {0x1Au, 0x00u, 0x3Fu, 0x00u, 12u, 0x00u};
    uint8_t cdb10[10] = {0x5Au, 0x00u, 0x3Fu, 0x00u, 0u,
                         0u,    0u,    0u,    16u,   0x00u};

    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;

    CHECK(run_bot(cdb6, 6u, 12u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 12u);
    CHECK(fake_usb.device[0] == 11u);
    CHECK((fake_usb.device[2] & 0x80u) == 0u);
    CHECK(fake_usb.device[3] == 8u);
    CHECK(get_be32(&fake_usb.device[4]) == 64u);
    CHECK(fake_usb.device[8] == 0u);
    CHECK(get_be24(&fake_usb.device[9]) == 4096u);

    CHECK(run_bot(cdb10, 10u, 16u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 16u);
    CHECK(get_be16(&fake_usb.device[0]) == 14u);
    CHECK((fake_usb.device[3] & 0x80u) == 0u);
    CHECK(get_be16(&fake_usb.device[6]) == 8u);
    CHECK(get_be32(&fake_usb.device[8]) == 64u);
    CHECK(fake_usb.device[12] == 0u);
    CHECK(get_be24(&fake_usb.device[13]) == 4096u);

    /* Write protect is the media's state, and MODE SENSE(10) puts it in the
     * eighth byte of its header on purpose. */
    msc.disk.read_only = true;
    CHECK(run_bot(cdb6, 6u, 12u, true, NULL, 0u) == 0);
    CHECK((fake_usb.device[2] & 0x80u) != 0u);
    CHECK(run_bot(cdb10, 10u, 16u, true, NULL, 0u) == 0);
    CHECK((fake_usb.device[3] & 0x80u) != 0u);
    msc.disk.read_only = false;

    /* DBD removes the block descriptor but not the header. */
    cdb6[1] = 0x08u;
    cdb6[4] = 4u;
    CHECK(run_bot(cdb6, 6u, 4u, true, NULL, 0u) == 0);
    CHECK(fake_usb.last_data_length == 4u);
    CHECK(fake_usb.device[0] == 3u);
    CHECK(fake_usb.device[3] == 0u);
    cdb10[1] = 0x08u;
    cdb10[8] = 8u;
    CHECK(run_bot(cdb10, 10u, 8u, true, NULL, 0u) == 0);
    CHECK(fake_usb.last_data_length == 8u);
    CHECK(get_be16(&fake_usb.device[0]) == 6u);
    CHECK(get_be16(&fake_usb.device[6]) == 0u);
    return 0;
}

static int case_read_translation(void)
{
    uint8_t cdb[10];
    uint8_t cdb16[16];
    uint8_t sense[18];
    uint32_t i;

    if (msc_setup(false, 512u, 16u) != 0)
        return 1;
    if (configure() != 0)
        return 1;
    fake_disk.patterned = 1u;

    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x28u;
    cdb[5] = 5u; /* LBA */
    cdb[8] = 2u; /* blocks */
    CHECK(run_bot(cdb, 10u, 8192u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 8192u);
    for (i = 0u; i < 8192u; ++i) {
        uint64_t sector = 16u + (5u * 8u) + (i >> 9);
        CHECK(fake_usb.device[i] == fake_pattern(sector, i & 511u));
    }
    CHECK(fake_disk.read_requests == 2u);
    CHECK(fake_disk.last_read_sector == (16u + (6u * 8u)));
    CHECK(fake_disk.last_read_count == 8u);

    /* READ(16) uses the same translation with a 64-bit LBA. */
    memset(cdb16, 0, sizeof(cdb16));
    cdb16[0] = 0x88u;
    cdb16[9] = 63u;
    cdb16[13] = 1u;
    CHECK(run_bot(cdb16, 16u, 4096u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 4096u);
    for (i = 0u; i < 4096u; ++i) {
        uint64_t sector = 16u + (63u * 8u) + (i >> 9);
        CHECK(fake_usb.device[i] == fake_pattern(sector, i & 511u));
    }

    /* The last block is LBA 63; 64 is outside the window. */
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x28u;
    cdb[5] = 64u;
    cdb[8] = 1u;
    CHECK(run_bot(cdb, 10u, 4096u, true, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_usb.last_data_length == 0u);
    CHECK(csw_residue() == 4096u);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x05u);
    CHECK(sense[12] == 0x21u);

    /* A zero-block transfer is a legal no-op, not an out-of-range read. */
    cdb[5] = 0u;
    cdb[8] = 0u;
    CHECK(run_bot(cdb, 10u, 0u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 0u);
    return 0;
}

static int case_above_two_tib(void)
{
    const uint64_t base = 0x100000000ull; /* 2 TiB in 512-byte sectors (§9.8) */
    uint8_t cdb[10];
    uint32_t i;

    if (msc_setup(false, 512u, base) != 0)
        return 1;
    if (configure() != 0)
        return 1;
    fake_disk.patterned = 1u;

    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x28u;
    cdb[5] = 1u; /* one USB block above the 32-bit sector line */
    cdb[8] = 1u;
    CHECK(run_bot(cdb, 10u, 4096u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 4096u);
    CHECK(fake_disk.last_read_sector == (base + 8u));
    for (i = 0u; i < 4096u; ++i) {
        uint64_t sector = base + 8u + (i >> 9);
        CHECK(fake_usb.device[i] == fake_pattern(sector, i & 511u));
    }

    memset(transfer, 0xC3, 4096u);
    cdb[0] = 0x2Au;
    cdb[5] = 2u;
    CHECK(run_bot(cdb, 10u, 4096u, false, transfer, 4096u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_disk.last_write_sector == (base + 16u));
    return 0;
}

static int case_write_translation(void)
{
    uint8_t cdb[10];
    uint8_t cdb16[16];
    uint8_t sync[10];
    uint8_t sense[18];
    uint32_t write_requests;
    uint32_t i;
    uint8_t *stored;

    if (msc_setup(false, 512u, 16u) != 0)
        return 1;
    if (configure() != 0)
        return 1;

    memset(transfer, 0x5A, 4096u);
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x2Au;
    cdb[5] = 3u;
    cdb[8] = 1u;
    CHECK(run_bot(cdb, 10u, 4096u, false, transfer, 4096u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_disk.write_requests == 1u);
    CHECK(fake_disk.last_write_sector == (16u + (3u * 8u)));
    CHECK(fake_disk.last_write_count == 8u);
    stored = &fake_disk.bytes[(16u + (3u * 8u)) << 9];
    for (i = 0u; i < 4096u; ++i)
        CHECK(stored[i] == 0x5Au);

    /* WRITE(16) carries a 64-bit LBA and a 32-bit block count. */
    memset(cdb16, 0, sizeof(cdb16));
    cdb16[0] = 0x8Au;
    cdb16[9] = 4u;
    cdb16[13] = 2u;
    memset(transfer, 0x33, 8192u);
    CHECK(run_bot(cdb16, 16u, 8192u, false, transfer, 8192u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_disk.write_requests == 3u);
    CHECK(fake_disk.last_write_sector == (16u + (5u * 8u)));

    memset(sync, 0, sizeof(sync));
    sync[0] = 0x35u;
    CHECK(run_bot(sync, 10u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_disk.flush_requests == 1u);

    /* An out-of-range WRITE still has to take the host's data before the
     * CSW. */
    write_requests = fake_disk.write_requests;
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x2Au;
    cdb[5] = 64u;
    cdb[8] = 1u;
    memset(transfer, 0x44, 4096u);
    CHECK(run_bot(cdb, 10u, 4096u, false, transfer, 4096u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_usb.host_pos == fake_usb.host_length);
    CHECK(fake_disk.write_requests == write_requests);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x05u);
    CHECK(sense[12] == 0x21u);

    /* A write error is reported after the bytes are in, not before. */
    fake_disk.fail_write = 1u;
    cdb[5] = 0u; /* a legal LBA, so the write path is reached */
    CHECK(run_bot(cdb, 10u, 4096u, false, transfer, 4096u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x03u);
    CHECK(sense[12] == 0x0Cu);
    fake_disk.fail_write = 0u;

    /* Flush failure is a medium error on SYNCHRONIZE CACHE. */
    fake_disk.fail_flush = 1u;
    CHECK(run_bot(sync, 10u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x03u);
    CHECK(sense[12] == 0x0Cu);
    return 0;
}

/*
 * One WRITE whose DATA OUT packet arrives reported short: the host queue
 * holds the full block so the endpoint arms, but the completion reports
 * `reported_length`. That is the cable delivering a short packet.
 */
static int run_short_out(const uint8_t *cdb, uint8_t cdb_length,
                         uint32_t transfer_length, uint32_t reported_length)
{
    uint8_t cbw[31];
    uint32_t tag = next_tag++;
    uint32_t guard;

    host_reset();
    fake_usb.device_length = 0u;
    fake_usb.got_csw = 0u;
    fake_usb.last_data_length = 0u;
    fake_usb.current_tag = tag;
    build_cbw(cbw, tag, transfer_length, false, 0u, cdb, cdb_length);
    host_append(cbw, 31u);
    host_append(transfer, transfer_length);

    CHECK(den_msc_poll(&msc) == DEN_OK);
    CHECK(fake_usb.rx_pending == 1u);
    fake_rx_complete();

    for (guard = 0u; guard < 64u; ++guard) {
        den_err error = den_msc_poll(&msc);

        if (fake_usb.rx_pending != 0u) {
            fake_usb.rx_length = reported_length;
            fake_rx_complete();
            continue;
        }
        if (fake_usb.tx_pending != 0u) {
            fake_tx_complete();
            if (fake_usb.got_csw != 0u)
                return 0;
            continue;
        }
        if ((error == DEN_ERR_STATE) || (error == DEN_ERR_ARGUMENT))
            return -1;
        if ((error == DEN_ERR_BUSY) || ((error == DEN_OK) && den_msc_idle(&msc)))
            break;
    }
    return -1;
}

static int case_short_out_packet_writes_nothing(void)
{
    uint8_t cdb[10];
    uint32_t i;

    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;

    memset(transfer, 0x5Au, 4096u);
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x2Au;
    cdb[8] = 1u;

    /* 512 bytes of the requested 4096: aligned, but short. Phase error,
     * and not one sector reaches the backing media. */
    CHECK(run_short_out(cdb, 10u, 4096u, 512u) == 0);
    CHECK(expect_csw(2u) == 0);
    CHECK(fake_disk.write_requests == 0u);

    /* 1000 bytes: short and not a whole number of sectors. */
    CHECK(run_short_out(cdb, 10u, 4096u, 1000u) == 0);
    CHECK(expect_csw(2u) == 0);
    CHECK(fake_disk.write_requests == 0u);

    /* A full aligned block still stores and passes. */
    CHECK(run_bot(cdb, 10u, 4096u, false, transfer, 4096u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_disk.write_requests == 1u);
    CHECK(fake_disk.last_write_count == 8u);
    for (i = 0u; i < 4096u; ++i)
        CHECK(fake_disk.bytes[i] == 0x5Au);

    /* At a 512-byte logical block size the requested chunk is 512 bytes,
     * so a 512-byte packet is in full (not short) and stores its sector. */
    CHECK(den_msc_set_block_bytes(&msc, 512u) == DEN_OK);
    CHECK(run_bot(cdb, 10u, 512u, false, transfer, 512u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_disk.write_requests == 2u);
    CHECK(fake_disk.last_write_count == 1u);
    return 0;
}

static int case_read_only_write_drains(void)
{
    uint8_t cdb[10];
    uint8_t cdb16[16];
    uint8_t sense[18];
    uint32_t write_requests;

    if (msc_setup(true, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;

    memset(transfer, 0xA5, 8192u);
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x2Au;
    cdb[8] = 2u;
    CHECK(run_bot(cdb, 10u, 8192u, false, transfer, 8192u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_usb.host_pos == fake_usb.host_length);
    CHECK(csw_residue() == 0u);
    CHECK(fake_usb.last_data_length == 0u);
    CHECK(fake_disk.write_requests == 0u);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x07u);
    CHECK(sense[12] == 0x27u);
    CHECK(sense[13] == 0x00u);

    /* The same drain with WRITE(16). */
    write_requests = fake_disk.write_requests;
    memset(cdb16, 0, sizeof(cdb16));
    cdb16[0] = 0x8Au;
    cdb16[13] = 1u;
    memset(transfer, 0x5C, 4096u);
    CHECK(run_bot(cdb16, 16u, 4096u, false, transfer, 4096u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_usb.host_pos == fake_usb.host_length);
    CHECK(csw_residue() == 0u);
    CHECK(fake_disk.write_requests == write_requests);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x07u);

    /* Read-only media still reads. */
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x28u;
    cdb[8] = 1u;
    CHECK(run_bot(cdb, 10u, 4096u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 4096u);
    return 0;
}

static int case_eject(void)
{
    uint8_t start_stop[6] = {0x1Bu, 0x00u, 0x00u, 0x00u, 0x02u, 0x00u};
    uint8_t test_ready[6] = {0x00u, 0u, 0u, 0u, 0u, 0u};
    uint8_t read[10];
    uint8_t sense[18];
    uint32_t ejects;

    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;

    CHECK(run_bot(start_stop, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_disk.flush_requests == 1u);
    CHECK(fake_disk.eject_requests == 1u);

    CHECK(run_bot(test_ready, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x02u);
    CHECK(sense[12] == 0x3Au);

    memset(read, 0, sizeof(read));
    read[0] = 0x28u;
    read[8] = 1u;
    CHECK(run_bot(read, 10u, 4096u, true, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_usb.last_data_length == 0u);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x02u);
    CHECK(sense[12] == 0x3Au);

    /* START loads the medium again; LOEJ|START is the load form. */
    start_stop[4] = 0x01u;
    CHECK(run_bot(start_stop, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(run_bot(test_ready, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);

    start_stop[4] = 0x03u;
    CHECK(run_bot(start_stop, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);

    /* An eject whose flush fails reports the error and keeps the medium. */
    ejects = fake_disk.eject_requests;
    fake_disk.fail_flush = 1u;
    start_stop[4] = 0x02u;
    CHECK(run_bot(start_stop, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_disk.eject_requests == ejects);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x03u);
    return 0;
}

static int case_prevent_allow(void)
{
    uint8_t cdb[6] = {0x1Eu, 0u, 0u, 0u, 1u, 0u};
    uint8_t start_stop[6] = {0x1Bu, 0x00u, 0x00u, 0x00u, 0x02u, 0x00u};
    uint8_t sense[18];
    uint32_t ejects;

    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;

    CHECK(run_bot(cdb, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(msc.prevent == 1u);

    /* PREVENT active: START STOP eject is refused with MEDIUM REMOVAL PREVENTED. */
    ejects = fake_disk.eject_requests;
    CHECK(run_bot(start_stop, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_disk.eject_requests == ejects);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x05u);
    CHECK(sense[12] == 0x53u);
    CHECK(sense[13] == 0x02u);

    cdb[4] = 0u;
    CHECK(run_bot(cdb, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(msc.prevent == 0u);

    CHECK(run_bot(start_stop, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_disk.eject_requests == (ejects + 1u));
    return 0;
}

static int case_invalid_lun_and_opcode(void)
{
    uint8_t test_ready[6] = {0x00u, 0u, 0u, 0u, 0u, 0u};
    uint8_t unknown[6] = {0xC0u, 0u, 0u, 0u, 0u, 0u};
    uint8_t sense[18];

    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;

    CHECK(run_bot_full(test_ready, 6u, 0u, false, NULL, 0u, 1u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x05u);
    CHECK(sense[12] == 0x25u);

    CHECK(run_bot(unknown, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x05u);
    CHECK(sense[12] == 0x20u);

    /* A ten-byte CDB delivered in six is refused before its missing fields are
     * read as whatever the previous command left in the CBW. */
    {
        uint8_t short_read[6] = {0x28u, 0u, 0u, 0u, 0u, 0u};
        CHECK(run_bot(short_read, 6u, 4096u, true, NULL, 0u) == 0);
        CHECK(expect_csw(1u) == 0);
        CHECK(get_sense(sense) == 0);
        CHECK(sense[2] == 0x05u);
        CHECK(sense[12] == 0x24u);
    }

    /* An unsupported command that carries OUT data is drained first: the host
     * has already committed the bytes by the time it reads the CSW. */
    memset(transfer, 0x77, 4096u);
    CHECK(run_bot(unknown, 6u, 4096u, false, transfer, 4096u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_usb.host_pos == fake_usb.host_length);
    CHECK(csw_residue() == 0u);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x05u);
    CHECK(sense[12] == 0x20u);
    return 0;
}

/* --- Apple Disk Mode's shroud -------------------------------------------- */

static int case_shrouded_base(void)
{
    struct den_msc_disk disk;
    uint8_t *mbr = fake_disk.bytes;

    memset(&fake_disk, 0, sizeof(fake_disk));
    memset(&disk, 0, sizeof(disk));
    disk.read_512 = fake_read_512;
    disk.context = &fake_disk;

    CHECK(den_msc_detect_shrouded_base(&disk) == 0u);

    /* Apple's 6G MBR entry 0: 4 KiB block 63, 49152 blocks, so its end is
     * 0x601F8 in 512-byte sectors. */
    memset(mbr, 0, 512u);
    mbr[510] = 0x55u;
    mbr[511] = 0xAAu;
    put_le32(&mbr[446u + 8u], 63u);
    put_le32(&mbr[446u + 12u], 49152u);
    CHECK(den_msc_detect_shrouded_base(&disk) == 0x601F8u);

    /* A virtual MBR already in 512-byte units names the music partition's
     * start; the same boundary is still recognisable. */
    memset(mbr, 0, 512u);
    mbr[510] = 0x55u;
    mbr[511] = 0xAAu;
    put_le32(&mbr[446u + 8u], 0x601F8u);
    put_le32(&mbr[446u + 12u], 128u);
    CHECK(den_msc_detect_shrouded_base(&disk) == 0x601F8u);

    /* An unknown boundary is refused, not guessed. */
    memset(mbr, 0, 512u);
    mbr[510] = 0x55u;
    mbr[511] = 0xAAu;
    put_le32(&mbr[446u + 8u], 100u);
    put_le32(&mbr[446u + 12u], 200u);
    CHECK(den_msc_detect_shrouded_base(&disk) == 0u);

    /* A read that fails is unshrouded as far as the caller can tell. */
    fake_disk.fail_read = 1u;
    CHECK(den_msc_detect_shrouded_base(&disk) == 0u);
    return 0;
}

/* --- BOT §6.7.2 short-data cases ----------------------------------------- */

/*
 * Case 4: the host expects an IN data stage and the command answers with none.
 * The device stalls EP_IN and holds the CSW until the host clears the halt; the
 * CSW that follows still carries the failure. This drives the machine without
 * run_bot, because run_bot would clear the halt before the test could see it.
 */
static int case_bot_case_four(void)
{
    uint8_t cdb[6] = {0x12u, 0x01u, 0x01u, 0x00u, 8u, 0x00u}; /* INQUIRY pg 1 */
    uint8_t cbw[31];
    uint32_t tag = next_tag++;
    uint8_t sense[18];
    uint32_t guard;
    int stalled = 0;

    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;

    host_reset();
    fake_usb.device_length = 0u;
    fake_usb.got_csw = 0u;
    fake_usb.last_data_length = 0u;
    fake_usb.current_tag = tag;
    build_cbw(cbw, tag, 8u, true, 0u, cdb, 6u);
    host_append(cbw, 31u);

    for (guard = 0u; guard < 64u; ++guard) {
        den_err error = den_msc_poll(&msc);

        if (fake_usb.tx_pending != 0u) {
            fake_tx_complete();
            continue;
        }
        if (fake_usb.rx_pending != 0u) {
            fake_rx_complete();
            continue;
        }
        if (fake_usb.halted_in != 0u) {
            stalled = 1;
            break;
        }
        if ((error == DEN_ERR_STATE) || (error == DEN_ERR_ARGUMENT))
            return -1;
        if ((error == DEN_ERR_BUSY) || ((error == DEN_OK) && den_msc_idle(&msc)))
            break;
    }

    CHECK(stalled == 1);
    CHECK(fake_usb.got_csw == 0u);
    CHECK(fake_usb.halted_in == 1u);
    CHECK(fake_usb.stall_in_calls == 1u);
    CHECK(den_msc_idle(&msc) == false);

    /* Only CLEAR_FEATURE(ENDPOINT_HALT) releases the CSW. */
    CHECK(control(0x02u, 0x01u, 0u, DEN_MSC_EP_IN, 0u) == DEN_OK);
    CHECK(fake_usb.halted_in == 0u);
    for (guard = 0u; (guard < 64u) && (fake_usb.got_csw == 0u); ++guard) {
        (void)den_msc_poll(&msc);
        if (fake_usb.tx_pending != 0u)
            fake_tx_complete();
        if (fake_usb.rx_pending != 0u)
            fake_rx_complete();
    }
    CHECK(fake_usb.got_csw == 1u);
    CHECK(expect_csw(1u) == 0);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x05u);
    CHECK(sense[12] == 0x24u);
    return 0;
}

/*
 * Case 5: the host asked for 4608 bytes, the device sends one 4096-byte block,
 * and 4096 is an exact multiple of the 512-byte max packet size. The host
 * cannot see a short packet, so the device must stall EP_IN before the CSW.
 */
static int case_bot_case_five(void)
{
    uint8_t cdb[10];
    uint8_t cbw[31];
    uint32_t tag = next_tag++;
    uint32_t guard;
    int stalled = 0;

    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;
    fake_disk.patterned = 1u;

    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x28u; /* READ(10), one block */
    cdb[8] = 1u;

    host_reset();
    fake_usb.device_length = 0u;
    fake_usb.got_csw = 0u;
    fake_usb.last_data_length = 0u;
    fake_usb.current_tag = tag;
    build_cbw(cbw, tag, 4608u, true, 0u, cdb, 10u);
    host_append(cbw, 31u);

    for (guard = 0u; guard < 64u; ++guard) {
        den_err error = den_msc_poll(&msc);

        if (fake_usb.tx_pending != 0u) {
            fake_tx_complete();
            continue;
        }
        if (fake_usb.rx_pending != 0u) {
            fake_rx_complete();
            continue;
        }
        if (fake_usb.halted_in != 0u) {
            stalled = 1;
            break;
        }
        if ((error == DEN_ERR_STATE) || (error == DEN_ERR_ARGUMENT))
            return -1;
        if ((error == DEN_ERR_BUSY) || ((error == DEN_OK) && den_msc_idle(&msc)))
            break;
    }

    CHECK(stalled == 1);
    CHECK(fake_usb.got_csw == 0u);
    CHECK(fake_usb.halted_in == 1u);
    CHECK(fake_usb.device_length == 4096u);

    CHECK(control(0x02u, 0x01u, 0u, DEN_MSC_EP_IN, 0u) == DEN_OK);
    CHECK(fake_usb.halted_in == 0u);
    for (guard = 0u; (guard < 64u) && (fake_usb.got_csw == 0u); ++guard) {
        (void)den_msc_poll(&msc);
        if (fake_usb.tx_pending != 0u)
            fake_tx_complete();
        if (fake_usb.rx_pending != 0u)
            fake_rx_complete();
    }
    CHECK(fake_usb.got_csw == 1u);
    CHECK(expect_csw(0u) == 0);
    CHECK(csw_residue() == 512u);
    return 0;
}

static int case_verify_ten(void)
{
    uint8_t cdb[10] = {0x2Fu, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
    uint8_t short_cdb[6] = {0x2Fu, 0u, 0u, 0u, 0u, 0u};
    uint8_t sense[18];

    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;

    CHECK(run_bot(cdb, 10u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 0u);

    /* A ten-byte CDB delivered in six is refused before the missing fields
     * are read as whatever the previous command left in the CBW. */
    CHECK(run_bot(short_cdb, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x05u);
    CHECK(sense[12] == 0x24u);
    return 0;
}

static int unlock_hook_called = 0;
static bool unlock_hook_allow = true;
static bool unlock_hook_last_arg = false;

static bool fake_write_unlock(void *context, bool unlock)
{
    (void)context;
    ++unlock_hook_called;
    unlock_hook_last_arg = unlock;
    return unlock_hook_allow;
}

static int case_service_mode_vendor(void)
{
    uint8_t inquiry_cdb[6] = {0x12u, 0x00u, 0x00u, 0x00u, 36u, 0x00u};
    uint8_t tur_cdb[6] = {0x00u, 0u, 0u, 0u, 0u, 0u};
    uint8_t mode_sense6[6] = {0x1Au, 0x00u, 0x3Fu, 0x00u, 12u, 0x00u};
    uint8_t status_cdb[10] = {DEN_MSC_SCSI_VENDOR_DENPOD,
                              (uint8_t)'D', (uint8_t)'E', (uint8_t)'N',
                              (uint8_t)'P', DEN_MSC_VENDOR_STATUS,
                              0u, 0u, 0u, 0u};
    uint8_t unlock_cdb[10] = {DEN_MSC_SCSI_VENDOR_DENPOD,
                              (uint8_t)'D', (uint8_t)'E', (uint8_t)'N',
                              (uint8_t)'P', DEN_MSC_VENDOR_UNLOCK,
                              (uint8_t)'R', (uint8_t)'W', (uint8_t)'O',
                              (uint8_t)'K'};
    uint8_t relock_cdb[10] = {DEN_MSC_SCSI_VENDOR_DENPOD,
                              (uint8_t)'D', (uint8_t)'E', (uint8_t)'N',
                              (uint8_t)'P', DEN_MSC_VENDOR_RELOCK,
                              (uint8_t)'R', (uint8_t)'O', (uint8_t)'L',
                              (uint8_t)'K'};
    uint8_t write_cdb[10] = {0x2Au, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 1u, 0u};
    uint8_t bad_magic_cdb[10] = {DEN_MSC_SCSI_VENDOR_DENPOD,
                                 (uint8_t)'X', (uint8_t)'Y', (uint8_t)'Z',
                                 (uint8_t)'W', DEN_MSC_VENDOR_UNLOCK,
                                 (uint8_t)'R', (uint8_t)'W', (uint8_t)'O',
                                 (uint8_t)'K'};
    uint8_t sense[18];

    if (msc_setup(true, 1024u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;

    CHECK(den_msc_is_read_only(&msc) == true);
    CHECK(den_msc_set_product(&msc, "DenPod Service") == DEN_OK);
    den_msc_set_service_info(&msc, 0x0407u);

    /* Product string and INQUIRY product field reflect Service Mode. */
    CHECK(control(0x80u, 0x06u, 0x0302u, 0x0409u, 64u) == DEN_OK);
    CHECK(descriptor_is_string(fake_usb.ep0, "DenPod Service"));
    CHECK(run_bot(inquiry_cdb, 6u, 36u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(memcmp(&fake_usb.device[8], "DenPod  ", 8u) == 0);
    CHECK(memcmp(&fake_usb.device[16], "DenPod Service  ", 16u) == 0);

    /* Before allow_write_unlock is enabled, unlock is refused (DATA PROTECT)
     * and writes remain blocked. */
    CHECK(run_bot(unlock_cdb, 10u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x07u);
    CHECK(sense[12] == 0x27u);
    CHECK(den_msc_is_read_only(&msc) == true);

    /* Enable write unlock with a callback; first test callback refusal. */
    unlock_hook_called = 0;
    unlock_hook_allow = false;
    CHECK(den_msc_set_write_unlock(&msc, true, fake_write_unlock, NULL)
          == DEN_OK);

    CHECK(run_bot(bad_magic_cdb, 10u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x05u);
    CHECK(unlock_hook_called == 0);

    CHECK(run_bot(unlock_cdb, 10u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(unlock_hook_called == 1);
    CHECK(unlock_hook_last_arg == true);
    CHECK(den_msc_is_read_only(&msc) == true);

    /* Vendor status while still read-only. */
    CHECK(run_bot(status_cdb, 10u, 16u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 16u);
    CHECK(memcmp(&fake_usb.device[0], "DENP", 4u) == 0);
    CHECK(fake_usb.device[4] == 1u);
    CHECK(fake_usb.device[5]
          == (DEN_MSC_STATUS_FLAG_READ_ONLY | DEN_MSC_STATUS_FLAG_CAN_UNLOCK));
    CHECK(get_le16(&fake_usb.device[6]) == 0x0407u);
    CHECK(get_le32(&fake_usb.device[8]) == 1024u);
    CHECK(get_le32(&fake_usb.device[12]) == 0u);

    /* Allow unlock, confirm WRITE(10) succeeds and MODE SENSE WP clears.
     * The unlock transitions read-only, so the first media command first
     * fails UNIT ATTENTION (06/28/00) exactly once. */
    unlock_hook_allow = true;
    CHECK(run_bot(unlock_cdb, 10u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(den_msc_is_read_only(&msc) == false);
    CHECK(msc.unit_attention_pending == 1u);

    CHECK(run_bot(tur_cdb, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(msc.unit_attention_pending == 0u);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x06u);
    CHECK(sense[12] == 0x28u);
    CHECK(sense[13] == 0x00u);
    CHECK(run_bot(tur_cdb, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);

    CHECK(run_bot(mode_sense6, 6u, 12u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK((fake_usb.device[2] & 0x80u) == 0u);

    memset(transfer, 0xA5, 4096u);
    CHECK(run_bot(write_cdb, 10u, 4096u, false, transfer, 4096u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_disk.write_requests == 1u);
    CHECK(fake_disk.bytes[0] == 0xA5u);

    /* Status now shows unlocked_once without read_only. */
    CHECK(run_bot(status_cdb, 10u, 16u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.device[5]
          == (DEN_MSC_STATUS_FLAG_CAN_UNLOCK
              | DEN_MSC_STATUS_FLAG_UNLOCKED_ONCE));

    /* Relock restores read-only and refuses subsequent WRITE(10). */
    CHECK(run_bot(relock_cdb, 10u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(unlock_hook_last_arg == false);
    CHECK(den_msc_is_read_only(&msc) == true);

    /* The relock transitions read-only back, so the next WRITE first
     * drains and fails UNIT ATTENTION (06/28/00) with nothing stored;
     * the WRITE after that reaches the read-only DATA PROTECT refusal. */
    CHECK(msc.unit_attention_pending == 1u);
    memset(transfer, 0x5Au, 4096u);
    CHECK(run_bot(write_cdb, 10u, 4096u, false, transfer, 4096u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_disk.write_requests == 1u);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x06u);
    CHECK(sense[12] == 0x28u);
    CHECK(sense[13] == 0x00u);

    memset(transfer, 0x5Au, 4096u);
    CHECK(run_bot(write_cdb, 10u, 4096u, false, transfer, 4096u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_disk.write_requests == 1u);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x07u);
    CHECK(sense[12] == 0x27u);

    /* Direct read-only setter obeys write_512 presence. */
    den_msc_set_read_only(&msc, false);
    CHECK(den_msc_is_read_only(&msc) == false);
    den_msc_set_read_only(&msc, true);
    CHECK(den_msc_is_read_only(&msc) == true);
    CHECK(den_msc_set_product(&msc, NULL) == DEN_OK);
    CHECK(run_bot(inquiry_cdb, 6u, 36u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(memcmp(&fake_usb.device[16], "Classic         ", 16u) == 0);
    return 0;
}

static int case_service_mode_unit_attention(void)
{
    uint8_t inquiry_cdb[6] = {0x12u, 0x00u, 0x00u, 0x00u, 36u, 0x00u};
    uint8_t tur_cdb[6] = {0x00u, 0u, 0u, 0u, 0u, 0u};
    uint8_t mode_sense6[6] = {0x1Au, 0x00u, 0x3Fu, 0x00u, 12u, 0x00u};
    uint8_t mode_sense10[10] = {0x5Au, 0x00u, 0x3Fu, 0x00u, 0u,
                                0u,    0u,    0u,    16u,   0x00u};
    uint8_t report_luns_cdb[12] = {0xA0u, 0u, 0u, 0u, 0u, 0u,
                                   0u,    0u, 0u, 0u, 0u, 0u};
    uint8_t status_cdb[10] = {DEN_MSC_SCSI_VENDOR_DENPOD,
                              (uint8_t)'D', (uint8_t)'E', (uint8_t)'N',
                              (uint8_t)'P', DEN_MSC_VENDOR_STATUS,
                              0u, 0u, 0u, 0u};
    uint8_t unlock_cdb[10] = {DEN_MSC_SCSI_VENDOR_DENPOD,
                              (uint8_t)'D', (uint8_t)'E', (uint8_t)'N',
                              (uint8_t)'P', DEN_MSC_VENDOR_UNLOCK,
                              (uint8_t)'R', (uint8_t)'W', (uint8_t)'O',
                              (uint8_t)'K'};
    uint8_t relock_cdb[10] = {DEN_MSC_SCSI_VENDOR_DENPOD,
                              (uint8_t)'D', (uint8_t)'E', (uint8_t)'N',
                              (uint8_t)'P', DEN_MSC_VENDOR_RELOCK,
                              (uint8_t)'R', (uint8_t)'O', (uint8_t)'L',
                              (uint8_t)'K'};
    uint8_t write_cdb[10] = {0x2Au, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 1u, 0u};
    uint8_t sense[18];
    uint32_t write_requests;

    if (msc_setup(true, 1024u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;
    unlock_hook_called = 0;
    unlock_hook_allow = true;
    CHECK(den_msc_set_write_unlock(&msc, true, fake_write_unlock, NULL)
          == DEN_OK);
    CHECK(msc.unit_attention_pending == 0u);

    /* The unlock's own vendor RESULT passes, and the read-only transition
     * leaves UNIT ATTENTION pending for the next media command. */
    CHECK(run_bot(unlock_cdb, 10u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(den_msc_is_read_only(&msc) == false);
    CHECK(msc.unit_attention_pending == 1u);

    /* Vendor STATUS, INQUIRY and REPORT LUNS pass without consuming it. */
    CHECK(run_bot(status_cdb, 10u, 16u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(msc.unit_attention_pending == 1u);
    CHECK(run_bot(inquiry_cdb, 6u, 36u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(msc.unit_attention_pending == 1u);
    CHECK(run_bot(report_luns_cdb, 12u, 16u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 16u);
    CHECK(msc.unit_attention_pending == 1u);

    /* The next TEST UNIT READY fails CHECK CONDITION with sense 06/28/00,
     * REQUEST SENSE reports it, and the UA is spent exactly once. */
    CHECK(run_bot(tur_cdb, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(msc.unit_attention_pending == 0u);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x06u);
    CHECK(sense[12] == 0x28u);
    CHECK(sense[13] == 0x00u);

    /* TEST UNIT READY passes again, both MODE SENSE forms report the
     * write-protect bit cleared, and WRITE(10) stores. */
    CHECK(run_bot(tur_cdb, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(run_bot(mode_sense6, 6u, 12u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK((fake_usb.device[2] & 0x80u) == 0u);
    CHECK(run_bot(mode_sense10, 10u, 16u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK((fake_usb.device[3] & 0x80u) == 0u);
    memset(transfer, 0xA5, 4096u);
    CHECK(run_bot(write_cdb, 10u, 4096u, false, transfer, 4096u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_disk.write_requests == 1u);
    CHECK(fake_disk.bytes[0] == 0xA5u);

    /* Relock restores read-only and raises UNIT ATTENTION again. A
     * WRITE(10) issued while it is pending drains its whole OUT stage,
     * stores nothing and answers 06/28/00 with the pipe still in phase:
     * the following TUR passes and the next WRITE reaches DATA PROTECT. */
    CHECK(run_bot(relock_cdb, 10u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(den_msc_is_read_only(&msc) == true);
    CHECK(msc.unit_attention_pending == 1u);
    write_requests = fake_disk.write_requests;
    memset(transfer, 0x5Au, 4096u);
    CHECK(run_bot(write_cdb, 10u, 4096u, false, transfer, 4096u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_usb.host_pos == fake_usb.host_length);
    CHECK(fake_disk.write_requests == write_requests);
    CHECK(msc.unit_attention_pending == 0u);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x06u);
    CHECK(sense[12] == 0x28u);
    CHECK(sense[13] == 0x00u);
    CHECK(run_bot(tur_cdb, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    memset(transfer, 0x5Au, 4096u);
    CHECK(run_bot(write_cdb, 10u, 4096u, false, transfer, 4096u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_disk.write_requests == write_requests);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x07u);
    CHECK(sense[12] == 0x27u);
    return 0;
}

static int case_cbw_direction_mismatch_stalls(void)
{
    uint8_t cbw[31];
    uint8_t write_cdb[10] = {0x2Au, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 1u, 0u};
    uint8_t read_cdb[10] = {0x28u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 1u, 0u};
    uint8_t tur_cdb[6] = {0x00u, 0u, 0u, 0u, 0u, 0u};

    /* WRITE(10) claiming Data-IN must stall both bulk pipes and not arm RX. */
    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;
    host_reset();
    build_cbw(cbw, next_tag++, 4096u, true, 0u, write_cdb, 10u);
    host_append(cbw, 31u);
    CHECK(den_msc_poll(&msc) == DEN_OK);
    CHECK(fake_usb.rx_pending == 1u);
    fake_rx_complete();
    CHECK(den_msc_idle(&msc) == false);
    CHECK(den_msc_poll(&msc) == DEN_ERR_STATE);
    CHECK(fake_usb.halted_in == 1u);
    CHECK(fake_usb.halted_out == 1u);
    CHECK(fake_usb.stall_in_calls == 1u);
    CHECK(fake_usb.stall_out_calls == 1u);
    CHECK(fake_usb.rx_pending == 0u);
    CHECK(fake_disk.write_requests == 0u);

    /* READ(10) claiming Data-OUT must stall both bulk pipes and not arm TX. */
    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;
    host_reset();
    build_cbw(cbw, next_tag++, 4096u, false, 0u, read_cdb, 10u);
    host_append(cbw, 31u);
    CHECK(den_msc_poll(&msc) == DEN_OK);
    CHECK(fake_usb.rx_pending == 1u);
    fake_rx_complete();
    CHECK(den_msc_idle(&msc) == false);
    CHECK(den_msc_poll(&msc) == DEN_ERR_STATE);
    CHECK(fake_usb.halted_in == 1u);
    CHECK(fake_usb.halted_out == 1u);
    CHECK(fake_usb.stall_in_calls == 1u);
    CHECK(fake_usb.stall_out_calls == 1u);
    CHECK(fake_usb.tx_pending == 0u);

    /* TEST UNIT READY with non-zero transfer length must stall both pipes. */
    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;
    host_reset();
    build_cbw(cbw, next_tag++, 512u, false, 0u, tur_cdb, 6u);
    host_append(cbw, 31u);
    CHECK(den_msc_poll(&msc) == DEN_OK);
    CHECK(fake_usb.rx_pending == 1u);
    fake_rx_complete();
    CHECK(den_msc_idle(&msc) == false);
    CHECK(den_msc_poll(&msc) == DEN_ERR_STATE);
    CHECK(fake_usb.halted_in == 1u);
    CHECK(fake_usb.halted_out == 1u);
    CHECK(fake_usb.stall_in_calls == 1u);
    CHECK(fake_usb.stall_out_calls == 1u);
    return 0;
}

static int case_large_lun_block_count_saturates(void)
{
    uint8_t cdb6[6] = {0x1Au, 0x00u, 0x3Fu, 0x00u, 12u, 0x00u};
    uint8_t cdb10[10] = {0x5Au, 0x00u, 0x3Fu, 0x00u, 0u,
                         0u,    0u,    0u,    16u,   0x00u};
    uint8_t format[12];

    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;
    msc.disk.sector_count_512 = 0x100000005ull * 8ull;

    CHECK(run_bot(cdb6, 6u, 12u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 12u);
    CHECK(get_be32(&fake_usb.device[4]) == 0x00FFFFFFu);
    CHECK(fake_usb.device[8] == 0u);
    CHECK(get_be24(&fake_usb.device[9]) == 4096u);

    /* 4 TB LUN (0x3B9ACA00 blocks): density stays 0, 24-bit count clamps,
     * in both header shapes. */
    msc.disk.sector_count_512 = 0x3B9ACA00ull * 8ull;
    CHECK(run_bot(cdb6, 6u, 12u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 12u);
    CHECK(get_be32(&fake_usb.device[4]) == 0x00FFFFFFu);
    CHECK(run_bot(cdb10, 10u, 16u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 16u);
    CHECK(get_be32(&fake_usb.device[8]) == 0x00FFFFFFu);
    CHECK(fake_usb.device[8] == 0u); /* density code, not count bits */
    msc.disk.sector_count_512 = 0x100000005ull * 8ull;

    /* Past 32 bits the count still clamps to the descriptor's 24 bits: the
     * top byte of the be32 is the density code and must stay zero. */
    CHECK(run_bot(cdb10, 10u, 16u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 16u);
    CHECK(get_be32(&fake_usb.device[8]) == 0x00FFFFFFu);
    CHECK(fake_usb.device[8] == 0u);
    CHECK(fake_usb.device[12] == 0u);
    CHECK(get_be24(&fake_usb.device[13]) == 4096u);

    memset(format, 0, sizeof(format));
    format[0] = 0x23u;
    format[8] = 0x0Cu;
    CHECK(run_bot(format, 12u, 12u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 12u);
    CHECK(get_be32(&fake_usb.device[4]) == 0xFFFFFFFFu);
    CHECK(fake_usb.device[8] == 0x02u);
    CHECK(get_be24(&fake_usb.device[9]) == 4096u);
    return 0;
}

static int case_mid_transfer_failures(void)
{
    uint8_t cdb[10];
    uint8_t tur[6] = {0x00u, 0u, 0u, 0u, 0u, 0u};
    uint8_t cbw[31];
    uint8_t sense[18];
    uint32_t tag;
    uint32_t guard;
    int stalled;

    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;
    fake_disk.patterned = 1u;

    /* 1. Mid-READ failure on block 1 of 2 stalls EP_IN (BOT Case 5). */
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x28u;
    cdb[8] = 2u;
    host_reset();
    fake_usb.device_length = 0u;
    fake_usb.got_csw = 0u;
    fake_usb.last_data_length = 0u;
    tag = next_tag++;
    fake_usb.current_tag = tag;
    build_cbw(cbw, tag, 8192u, true, 0u, cdb, 10u);
    host_append(cbw, 31u);
    stalled = 0;
    for (guard = 0u; guard < 128u; ++guard) {
        den_err error = den_msc_poll(&msc);
        if (fake_disk.read_requests == 1u)
            fake_disk.fail_read = 1u;
        if (fake_usb.tx_pending != 0u) {
            fake_tx_complete();
            continue;
        }
        if (fake_usb.rx_pending != 0u) {
            fake_rx_complete();
            continue;
        }
        if (fake_usb.halted_in != 0u) {
            stalled = 1;
            break;
        }
        if ((error == DEN_ERR_STATE) || (error == DEN_ERR_ARGUMENT))
            return -1;
        if ((error == DEN_ERR_BUSY) || ((error == DEN_OK) && den_msc_idle(&msc)))
            break;
    }
    CHECK(stalled == 1);
    CHECK(fake_usb.got_csw == 0u);
    CHECK(fake_usb.device_length == 4096u);
    fake_disk.fail_read = 0u;
    CHECK(control(0x02u, 0x01u, 0u, DEN_MSC_EP_IN, 0u) == DEN_OK);
    for (guard = 0u; (guard < 64u) && (fake_usb.got_csw == 0u); ++guard) {
        (void)den_msc_poll(&msc);
        if (fake_usb.tx_pending != 0u)
            fake_tx_complete();
    }
    CHECK(fake_usb.got_csw == 1u);
    CHECK(expect_csw(1u) == 0);
    CHECK(csw_residue() == 4096u);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x03u);
    CHECK(sense[12] == 0x11u);

    /* 2. Zero-block READ with non-zero CBW length stalls EP_IN cleanly. */
    cdb[8] = 0u;
    host_reset();
    fake_usb.device_length = 0u;
    fake_usb.got_csw = 0u;
    tag = next_tag++;
    fake_usb.current_tag = tag;
    build_cbw(cbw, tag, 4096u, true, 0u, cdb, 10u);
    host_append(cbw, 31u);
    stalled = 0;
    for (guard = 0u; guard < 64u; ++guard) {
        den_err error = den_msc_poll(&msc);
        if (fake_usb.tx_pending != 0u) {
            fake_tx_complete();
            continue;
        }
        if (fake_usb.rx_pending != 0u) {
            fake_rx_complete();
            continue;
        }
        if (fake_usb.halted_in != 0u) {
            stalled = 1;
            break;
        }
        if ((error == DEN_ERR_STATE) || (error == DEN_ERR_ARGUMENT))
            return -1;
        if ((error == DEN_ERR_BUSY) || ((error == DEN_OK) && den_msc_idle(&msc)))
            break;
    }
    CHECK(stalled == 1);
    CHECK(fake_usb.got_csw == 0u);
    CHECK(control(0x02u, 0x01u, 0u, DEN_MSC_EP_IN, 0u) == DEN_OK);
    for (guard = 0u; (guard < 64u) && (fake_usb.got_csw == 0u); ++guard) {
        (void)den_msc_poll(&msc);
        if (fake_usb.tx_pending != 0u)
            fake_tx_complete();
    }
    CHECK(expect_csw(0u) == 0);
    CHECK(csw_residue() == 4096u);

    /* 3. Mid-WRITE failure drains remaining OUT bytes before CSW so next CBW works. */
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x2Au;
    cdb[8] = 2u;
    memset(transfer, 0x5Au, 8192u);
    fake_disk.fail_write = 1u;
    CHECK(run_bot(cdb, 10u, 8192u, false, transfer, 8192u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_usb.host_pos == fake_usb.host_length);
    fake_disk.fail_write = 0u;
    CHECK(run_bot(tur, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    return 0;
}

static int case_set_block_bytes(void)
{
    if (msc_setup(false, 512u, 0u) != 0)
        return 1;

    /* `den_msc_init` defaults: 4096-byte blocks, medium present, whatever
     * the caller left in the struct. */
    CHECK(msc.block_log2 == DEN_MSC_BLOCK_LOG2);
    CHECK(msc.block_shift == DEN_MSC_BLOCK_SHIFT);
    CHECK(msc.media_present == 1u);

    CHECK(den_msc_set_block_bytes(NULL, 512u) == DEN_ERR_ARGUMENT);

    CHECK(den_msc_set_block_bytes(&msc, 512u) == DEN_OK);
    CHECK(msc.block_log2 == 9u);
    CHECK(msc.block_shift == 0u);

    /* Every other size is refused and leaves the selection unchanged. */
    CHECK(den_msc_set_block_bytes(&msc, 0u) == DEN_ERR_ARGUMENT);
    CHECK(msc.block_log2 == 9u);
    CHECK(msc.block_shift == 0u);
    CHECK(den_msc_set_block_bytes(&msc, 1024u) == DEN_ERR_ARGUMENT);
    CHECK(msc.block_log2 == 9u);
    CHECK(msc.block_shift == 0u);
    CHECK(den_msc_set_block_bytes(&msc, 8192u) == DEN_ERR_ARGUMENT);
    CHECK(msc.block_log2 == 9u);
    CHECK(msc.block_shift == 0u);

    CHECK(den_msc_set_block_bytes(&msc, 4096u) == DEN_OK);
    CHECK(msc.block_log2 == 12u);
    CHECK(msc.block_shift == 3u);
    CHECK(den_msc_set_block_bytes(&msc, 0u) == DEN_ERR_ARGUMENT);
    CHECK(msc.block_log2 == 12u);
    CHECK(msc.block_shift == 3u);

    /* The staging buffer is 4096 bytes at either logical block size. */
    CHECK(sizeof(msc.block) == DEN_MSC_BLOCK_BYTES);
    return 0;
}

static int case_block_size_512_translation(void)
{
    uint8_t cdb10[10];
    uint8_t cdb16[16];
    uint8_t sense[18];
    uint32_t i;

    if (msc_setup(false, 512u, 16u) != 0)
        return 1;
    if (configure() != 0)
        return 1;
    CHECK(den_msc_set_block_bytes(&msc, 512u) == DEN_OK);
    fake_disk.patterned = 1u;

    /* 512 sectors at a 512-byte block size: 512 logical blocks, last 511. */
    memset(cdb10, 0, sizeof(cdb10));
    cdb10[0] = 0x25u;
    CHECK(run_bot(cdb10, 10u, 8u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 8u);
    CHECK(get_be32(&fake_usb.device[0]) == 511u);
    CHECK(get_be32(&fake_usb.device[4]) == 512u);

    memset(cdb16, 0, sizeof(cdb16));
    cdb16[0] = 0x9Eu;
    cdb16[1] = 0x10u;
    CHECK(run_bot(cdb16, 16u, 32u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(get_be64(&fake_usb.device[0]) == 511u);
    CHECK(get_be32(&fake_usb.device[8]) == 512u);

    /* A single 512-byte block moves 512 bytes and reads one sector. */
    memset(cdb10, 0, sizeof(cdb10));
    cdb10[0] = 0x28u;
    cdb10[8] = 1u;
    CHECK(run_bot(cdb10, 10u, 512u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 512u);
    CHECK(fake_disk.read_requests == 1u);
    CHECK(fake_disk.last_read_sector == 16u);
    CHECK(fake_disk.last_read_count == 1u);
    for (i = 0u; i < 512u; ++i) {
        uint64_t sector = 16u + (i >> 9);
        CHECK(fake_usb.device[i] == fake_pattern(sector, i & 511u));
    }

    /* Two blocks: shift 0 translation, one sector per block. */
    memset(cdb10, 0, sizeof(cdb10));
    cdb10[0] = 0x28u;
    cdb10[5] = 5u;
    cdb10[8] = 2u;
    CHECK(run_bot(cdb10, 10u, 1024u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 1024u);
    CHECK(fake_disk.read_requests == 3u);
    CHECK(fake_disk.last_read_sector == (16u + 6u));
    CHECK(fake_disk.last_read_count == 1u);
    for (i = 0u; i < 1024u; ++i) {
        uint64_t sector = 16u + 5u + (i >> 9);
        CHECK(fake_usb.device[i] == fake_pattern(sector, i & 511u));
    }

    /* WRITE(10) at the small size writes one sector per block. */
    memset(transfer, 0x6B, 1024u);
    memset(cdb10, 0, sizeof(cdb10));
    cdb10[0] = 0x2Au;
    cdb10[5] = 3u;
    cdb10[8] = 2u;
    CHECK(run_bot(cdb10, 10u, 1024u, false, transfer, 1024u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_disk.write_requests == 2u);
    CHECK(fake_disk.last_write_sector == (16u + 4u));
    CHECK(fake_disk.last_write_count == 1u);
    for (i = 0u; i < 1024u; ++i)
        CHECK(fake_disk.bytes[((16u + 3u + (i >> 9)) << 9) + (i & 511u)]
              == 0x6Bu);

    /* WRITE(16) and READ(16) use the same shift-0 translation. */
    memset(transfer, 0x33, 512u);
    memset(cdb16, 0, sizeof(cdb16));
    cdb16[0] = 0x8Au;
    cdb16[9] = 7u;
    cdb16[13] = 1u;
    CHECK(run_bot(cdb16, 16u, 512u, false, transfer, 512u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_disk.last_write_sector == (16u + 7u));
    CHECK(fake_disk.last_write_count == 1u);

    memset(cdb16, 0, sizeof(cdb16));
    cdb16[0] = 0x88u;
    cdb16[8] = 1u; /* LBA 511 = 0x01FF */
    cdb16[9] = 0xFFu;
    cdb16[13] = 1u;
    CHECK(run_bot(cdb16, 16u, 512u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_disk.last_read_sector == (16u + 511u));
    CHECK(fake_disk.last_read_count == 1u);

    /* LBA 512 is outside a 512-block window at this block size. */
    memset(cdb10, 0, sizeof(cdb10));
    cdb10[0] = 0x28u;
    cdb10[4] = 2u; /* LBA 512, big-endian in bytes 2..5 */
    cdb10[8] = 1u;
    CHECK(run_bot(cdb10, 10u, 512u, true, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(csw_residue() == 512u);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x05u);
    CHECK(sense[12] == 0x21u);
    return 0;
}

static int case_media_present_false(void)
{
    uint8_t tur[6] = {0x00u, 0u, 0u, 0u, 0u, 0u};
    uint8_t inquiry[6] = {0x12u, 0x00u, 0u, 0u, 36u, 0x00u};
    uint8_t evpd[6] = {0x12u, 0x01u, 0x80u, 0u, 32u, 0x00u};
    uint8_t mode6[6] = {0x1Au, 0x00u, 0x3Fu, 0x00u, 12u, 0x00u};
    uint8_t mode10[10] = {0x5Au, 0x00u, 0x3Fu, 0x00u, 0u,
                          0u,    0u,    0u,    16u,   0x00u};
    uint8_t cap10[10];
    uint8_t cap16[16];
    uint8_t read10[10];
    uint8_t read16[16];
    uint8_t write10[10];
    uint8_t write16[16];
    uint8_t sync_cdb[10];
    uint8_t verify_cdb[10];
    uint8_t sense[18];
    uint32_t reads;
    uint32_t writes;
    uint32_t flushes;

    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;

    CHECK(run_bot(tur, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);

    den_msc_set_media_present(NULL, false);
    den_msc_set_media_present(&msc, false);
    CHECK(msc.media_present == 0u);
    reads = fake_disk.read_requests;
    writes = fake_disk.write_requests;
    flushes = fake_disk.flush_requests;

    /* INQUIRY, standard and EVPD, still answers cleanly. */
    CHECK(run_bot(inquiry, 6u, 36u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 36u);
    CHECK(memcmp(&fake_usb.device[8], "DenPod  ", 8u) == 0);

    CHECK(run_bot(evpd, 6u, 32u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.device[1] == 0x80u);
    CHECK(fake_usb.device[3] == 16u);

    /* MODE SENSE(6) and (10) still answer cleanly. */
    CHECK(run_bot(mode6, 6u, 12u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 12u);
    CHECK(run_bot(mode10, 10u, 16u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 16u);

    /* TEST UNIT READY fails NOT READY / MEDIUM NOT PRESENT. */
    CHECK(run_bot(tur, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x02u);
    CHECK(sense[12] == 0x3Au);
    CHECK(sense[13] == 0x00u);

    /* READ CAPACITY(10) and (16) fail the same way, IN stalled (Case 4). */
    memset(cap10, 0, sizeof(cap10));
    cap10[0] = 0x25u;
    CHECK(run_bot(cap10, 10u, 8u, true, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_usb.last_data_length == 0u);
    CHECK(csw_residue() == 8u);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x02u);
    CHECK(sense[12] == 0x3Au);

    memset(cap16, 0, sizeof(cap16));
    cap16[0] = 0x9Eu;
    cap16[1] = 0x10u;
    CHECK(run_bot(cap16, 16u, 32u, true, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_usb.last_data_length == 0u);
    CHECK(csw_residue() == 32u);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x02u);
    CHECK(sense[12] == 0x3Au);

    /* READ(10) and READ(16) fail without touching the disk. */
    memset(read10, 0, sizeof(read10));
    read10[0] = 0x28u;
    read10[8] = 1u;
    CHECK(run_bot(read10, 10u, 4096u, true, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_usb.last_data_length == 0u);
    CHECK(csw_residue() == 4096u);
    CHECK(fake_disk.read_requests == reads);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x02u);
    CHECK(sense[12] == 0x3Au);

    memset(read16, 0, sizeof(read16));
    read16[0] = 0x88u;
    read16[13] = 1u;
    CHECK(run_bot(read16, 16u, 4096u, true, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_disk.read_requests == reads);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x02u);
    CHECK(sense[12] == 0x3Au);

    /* WRITE(10) and WRITE(16) drain the OUT stage, then fail. */
    memset(transfer, 0xA5, 4096u);
    memset(write10, 0, sizeof(write10));
    write10[0] = 0x2Au;
    write10[8] = 1u;
    CHECK(run_bot(write10, 10u, 4096u, false, transfer, 4096u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_usb.host_pos == fake_usb.host_length);
    CHECK(csw_residue() == 0u);
    CHECK(fake_disk.write_requests == writes);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x02u);
    CHECK(sense[12] == 0x3Au);

    memset(write16, 0, sizeof(write16));
    write16[0] = 0x8Au;
    write16[13] = 1u;
    CHECK(run_bot(write16, 16u, 4096u, false, transfer, 4096u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_usb.host_pos == fake_usb.host_length);
    CHECK(fake_disk.write_requests == writes);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x02u);
    CHECK(sense[12] == 0x3Au);

    /* SYNCHRONIZE CACHE and VERIFY(10) fail without flushing. */
    memset(sync_cdb, 0, sizeof(sync_cdb));
    sync_cdb[0] = 0x35u;
    CHECK(run_bot(sync_cdb, 10u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_disk.flush_requests == flushes);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x02u);
    CHECK(sense[12] == 0x3Au);

    memset(verify_cdb, 0, sizeof(verify_cdb));
    verify_cdb[0] = 0x2Fu;
    CHECK(run_bot(verify_cdb, 10u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x02u);
    CHECK(sense[12] == 0x3Au);
    CHECK(sense[13] == 0x00u);

    /* REQUEST SENSE itself keeps answering (the get_sense calls above). */

    /* Transition: bind a new window and present the medium again. */
    CHECK(den_msc_set_disk_window(&msc, 16u, 512u) == DEN_OK);
    CHECK(msc.disk.base_sector_512 == 16u);
    CHECK(msc.disk.sector_count_512 == 512u);
    den_msc_set_media_present(&msc, true);
    CHECK(msc.media_present == 1u);

    CHECK(run_bot(tur, 6u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);

    memset(cap10, 0, sizeof(cap10));
    cap10[0] = 0x25u;
    CHECK(run_bot(cap10, 10u, 8u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(get_be32(&fake_usb.device[0]) == 63u);
    CHECK(get_be32(&fake_usb.device[4]) == 4096u);

    memset(read10, 0, sizeof(read10));
    read10[0] = 0x28u;
    read10[8] = 1u;
    CHECK(run_bot(read10, 10u, 4096u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(fake_usb.last_data_length == 4096u);
    CHECK(fake_disk.last_read_sector == 16u);
    return 0;
}

static int case_zero_sector_window(void)
{
    uint8_t cap10[10];
    uint8_t cap16[16];
    uint8_t sense[18];

    /* Init with no sectors at all: the bridge's before-ATA state. The
     * `msc_setup` check is the init itself succeeding. */
    if (msc_setup(false, 0u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;
    CHECK(msc.disk.sector_count_512 == 0u);

    /* Effective block count zero: READ CAPACITY refuses NOT READY instead
     * of subtracting one and wrapping, or faking a block. */
    memset(cap10, 0, sizeof(cap10));
    cap10[0] = 0x25u;
    CHECK(run_bot(cap10, 10u, 8u, true, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_usb.last_data_length == 0u);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x02u);
    CHECK(sense[12] == 0x3Au);
    CHECK(sense[13] == 0x00u);

    memset(cap16, 0, sizeof(cap16));
    cap16[0] = 0x9Eu;
    cap16[1] = 0x10u;
    CHECK(run_bot(cap16, 16u, 32u, true, NULL, 0u) == 0);
    CHECK(expect_csw(1u) == 0);
    CHECK(fake_usb.last_data_length == 0u);
    CHECK(get_sense(sense) == 0);
    CHECK(sense[2] == 0x02u);
    CHECK(sense[12] == 0x3Au);

    /* Binding a real window (no re-init) makes the same commands answer. */
    CHECK(den_msc_set_disk_window(&msc, 0u, 512u) == DEN_OK);
    CHECK(run_bot(cap10, 10u, 8u, true, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(get_be32(&fake_usb.device[0]) == 63u);
    CHECK(get_be32(&fake_usb.device[4]) == 4096u);
    den_msc_set_media_present(&msc, false);
    CHECK(den_msc_set_disk_window(&msc, 0u, 0u) == DEN_OK);
    CHECK(msc.disk.sector_count_512 == 0u);
    return 0;
}

static int case_set_disk_window_validation(void)
{
    const uint64_t limit = 1ull << 48; /* DEN_BLOCK_LBA48_LIMIT */

    if (msc_setup(false, 512u, 0u) != 0)
        return 1;

    CHECK(den_msc_set_disk_window(NULL, 0u, 512u) == DEN_ERR_ARGUMENT);

    CHECK(den_msc_set_disk_window(&msc, 16u, 512u) == DEN_OK);
    CHECK(msc.disk.base_sector_512 == 16u);
    CHECK(msc.disk.sector_count_512 == 512u);

    /* Overflow of base+count: refused, window unchanged. */
    CHECK(den_msc_set_disk_window(&msc, 0xFFFFFFFFFFFFFFFFull, 1u)
          == DEN_ERR_ARGUMENT);
    CHECK(msc.disk.base_sector_512 == 16u);
    CHECK(msc.disk.sector_count_512 == 512u);

    /* Past the LBA48 ceiling in its three forms, window unchanged. */
    CHECK(den_msc_set_disk_window(&msc, 0u, limit + 1u)
          == DEN_ERR_ARGUMENT);
    CHECK(den_msc_set_disk_window(&msc, limit, 1u) == DEN_ERR_ARGUMENT);
    CHECK(den_msc_set_disk_window(&msc, limit + 1u, 0u)
          == DEN_ERR_ARGUMENT);
    CHECK(msc.disk.base_sector_512 == 16u);
    CHECK(msc.disk.sector_count_512 == 512u);

    /* An end exactly at the ceiling is the init rule's boundary: accepted,
     * including the zero-count window at the ceiling. */
    CHECK(den_msc_set_disk_window(&msc, 0u, limit) == DEN_OK);
    CHECK(msc.disk.sector_count_512 == limit);
    CHECK(den_msc_set_disk_window(&msc, limit, 0u) == DEN_OK);
    CHECK(msc.disk.base_sector_512 == limit);
    CHECK(msc.disk.sector_count_512 == 0u);
    return 0;
}

static int case_bot_reset_and_bus_reset(void)
{
    uint8_t cbw[31];
    uint8_t unlock_cdb[10] = {DEN_MSC_SCSI_VENDOR_DENPOD,
                              (uint8_t)'D', (uint8_t)'E', (uint8_t)'N',
                              (uint8_t)'P', DEN_MSC_VENDOR_UNLOCK,
                              (uint8_t)'R', (uint8_t)'W', (uint8_t)'O',
                              (uint8_t)'K'};

    /* --- BOT reset: phase resets, halts and toggles are preserved. --- */
    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;
    unlock_hook_called = 0;
    unlock_hook_allow = true;
    CHECK(den_msc_set_write_unlock(&msc, true, fake_write_unlock, NULL)
          == DEN_OK);
    den_msc_set_read_only(&msc, false);
    CHECK(den_msc_is_read_only(&msc) == false);
    msc.ejected = 1u;

    /* A malformed CBW stalls both pipes and wedges the transport. */
    memset(cbw, 0, sizeof(cbw));
    host_reset();
    host_append(cbw, 31u);
    CHECK(den_msc_poll(&msc) == DEN_OK);
    CHECK(fake_usb.rx_pending == 1u);
    fake_rx_complete();
    CHECK(fake_usb.stall_in_calls == 1u);
    CHECK(fake_usb.stall_out_calls == 1u);
    CHECK(den_msc_poll(&msc) == DEN_ERR_STATE);

    den_msc_bot_reset(&msc);
    CHECK(den_msc_idle(&msc));
    CHECK(msc.halted_in == 1u);
    CHECK(msc.halted_out == 1u);
    CHECK(fake_usb.halted_in == 1u);
    CHECK(fake_usb.halted_out == 1u);
    CHECK(fake_usb.stall_in_calls == 1u);
    CHECK(fake_usb.stall_out_calls == 1u);
    /* Medium and unlock state are not transfer state: preserved. */
    CHECK(msc.ejected == 1u);
    CHECK(msc.media_present == 1u);
    CHECK(den_msc_is_read_only(&msc) == false);

    /* The BULK_ONLY_RESET class request takes the same path. */
    CHECK(control(0x21u, 0xFFu, 0u, 0u, 0u) == DEN_OK);
    CHECK(fake_usb.ep0_acks == 1u);
    CHECK(den_msc_idle(&msc));
    CHECK(msc.halted_in == 1u);
    CHECK(msc.halted_out == 1u);
    CHECK(fake_usb.halted_in == 1u);
    CHECK(fake_usb.halted_out == 1u);

    den_msc_bot_reset(NULL);

    /* --- bus reset: halts cleared, and the unlock relocks. --- */
    if (msc_setup(true, 512u, 0u) != 0)
        return 1;
    if (configure() != 0)
        return 1;
    unlock_hook_called = 0;
    unlock_hook_allow = true;
    CHECK(den_msc_set_write_unlock(&msc, true, fake_write_unlock, NULL)
          == DEN_OK);
    CHECK(run_bot(unlock_cdb, 10u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(den_msc_is_read_only(&msc) == false);

    CHECK(control(0x02u, 0x03u, 0u, DEN_MSC_EP_IN, 0u) == DEN_OK);
    CHECK(control(0x02u, 0x03u, 0u, DEN_MSC_EP_OUT, 0u) == DEN_OK);
    CHECK(fake_usb.halted_in == 1u);
    CHECK(fake_usb.halted_out == 1u);

    den_msc_reset(&msc);
    CHECK(den_msc_idle(&msc));
    CHECK(msc.halted_in == 0u);
    CHECK(msc.halted_out == 0u);
    CHECK(fake_usb.halted_in == 0u);
    CHECK(fake_usb.halted_out == 0u);
    CHECK(den_msc_is_read_only(&msc) == true);

    /* SET_CONFIGURATION is a bus-reset path: it relocks the same way. */
    CHECK(run_bot(unlock_cdb, 10u, 0u, false, NULL, 0u) == 0);
    CHECK(expect_csw(0u) == 0);
    CHECK(den_msc_is_read_only(&msc) == false);
    CHECK(control(0x00u, 0x09u, 1u, 0u, 0u) == DEN_OK);
    CHECK(fake_usb.configured == 1u);
    CHECK(den_msc_is_read_only(&msc) == true);

    /* --- a normally writable disk is not relocked by a bus reset. --- */
    if (msc_setup(false, 512u, 0u) != 0)
        return 1;
    CHECK(den_msc_is_read_only(&msc) == false);
    den_msc_reset(&msc);
    CHECK(den_msc_is_read_only(&msc) == false);
    den_msc_reset(NULL);
    return 0;
}

static int case_service_control(void)
{
    uint8_t setup[8] = {0xC0u, 0xE0u, 1u, 0u, 0x44u, 0x50u, 16u, 0u};
    if (msc_setup(true, 512u, 0u) != 0 || configure() != 0)
        return 1;
    CHECK(den_msc_handle_setup(&msc, setup) != DEN_OK);
    CHECK(den_msc_is_read_only(&msc));
    CHECK(den_msc_set_write_unlock(&msc, true, fake_write_unlock, NULL) == DEN_OK);
    unlock_hook_allow = false;
    CHECK(den_msc_handle_setup(&msc, setup) == DEN_OK);
    CHECK(den_msc_is_read_only(&msc));
    CHECK(fake_usb.ep0_length == 16u && fake_usb.ep0[5] == 3u);
    unlock_hook_allow = true;
    setup[6] = 15u;
    CHECK(den_msc_handle_setup(&msc, setup) != DEN_OK);
    CHECK(den_msc_is_read_only(&msc));
    setup[6] = 16u;
    CHECK(den_msc_handle_setup(&msc, setup) == DEN_OK);
    CHECK(!den_msc_is_read_only(&msc));
    CHECK(fake_usb.ep0[5] == 6u);
    setup[2] = 3u;
    CHECK(den_msc_handle_setup(&msc, setup) == DEN_OK);
    CHECK(fake_usb.ep0[5] == 6u);
    setup[2] = 2u;
    CHECK(den_msc_handle_setup(&msc, setup) == DEN_OK);
    CHECK(den_msc_is_read_only(&msc));
    CHECK(fake_usb.ep0[5] == 7u);
    return 0;
}

static const struct storage_case cases[] = {
    {"Service Mode control transfer requires confirmation", case_service_control},
    {"endpoint zero descriptors", case_descriptors},
    {"string descriptors", case_strings},
    {"standard requests", case_standard_requests},
    {"bulk-only class requests", case_bot_class_requests},
    {"test unit ready", case_test_unit_ready},
    {"malformed CBW recovery", case_malformed_cbw},
    {"inquiry and vital product data", case_inquiry},
    {"capacity commands", case_capacity},
    {"mode sense six and ten", case_mode_sense},
    {"read translation, 4K to 512", case_read_translation},
    {"translation above the 2 TiB line", case_above_two_tib},
    {"write translation and flush", case_write_translation},
    {"short or unaligned OUT packet writes nothing",
     case_short_out_packet_writes_nothing},
    {"read-only write drains before DATA PROTECT", case_read_only_write_drains},
    {"start stop eject and load", case_eject},
    {"prevent and allow removal", case_prevent_allow},
    {"invalid LUN and opcode", case_invalid_lun_and_opcode},
    {"shrouded partition base", case_shrouded_base},
    {"BOT case 4, short IN stalls before the CSW", case_bot_case_four},
    {"BOT case 5, exact-MPS short IN stalls before the CSW", case_bot_case_five},
    {"VERIFY(10) takes no data", case_verify_ten},
    {"Service Mode vendor unlock, relock, status and identity",
     case_service_mode_vendor},
    {"Service Mode vendor UNIT ATTENTION on unlock and relock",
     case_service_mode_unit_attention},
    {"CBW direction mismatch stalls both bulk pipes",
     case_cbw_direction_mismatch_stalls},
    {"large LUN block counts saturate 32-bit MSC descriptors",
     case_large_lun_block_count_saturates},
    {"mid-transfer READ/WRITE failures and zero-block READ",
     case_mid_transfer_failures},
    {"logical block size selection and refusals", case_set_block_bytes},
    {"512-byte logical block capacity and translation",
     case_block_size_512_translation},
    {"media withdrawn: inquiry answers, media commands refuse",
     case_media_present_false},
    {"zero-sector window init and READ CAPACITY refusal",
     case_zero_sector_window},
    {"disk window LBA48 validation", case_set_disk_window_validation},
    {"BOT reset preserves halts; bus reset clears and relocks",
     case_bot_reset_and_bus_reset}
};

int main(void)
{
    return storage_run("msc", cases, (int)(sizeof(cases) / sizeof(cases[0])));
}
