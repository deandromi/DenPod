/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test_usb_bridge.c — the firmware's mass-storage bridge against a cable and a
 * drive that do not exist.
 *
 * §12.17: the bridge under test is the device's own source. This file is the
 * other three ends of it: a PMU whose OOCSTAT bit is the cable, an OTG core
 * that records what it was asked to send, and an ATA drive that answers the
 * task file the storage service writes.
 *
 * The suite is end to end on purpose. A SETUP packet goes through the same
 * handler endpoint zero uses, a CBW goes through the same Bulk-Only Transport a
 * cable drives, and a READ or WRITE crosses the 4096-to-512 translation and the
 * ATA protocol. A unit test of the bridge's branches would be green while the
 * first CBW stalled.
 *
 * What it cannot say is what a 6G does: the drive is a model, the controller is
 * a model, and no cable has been on the port (§14.5 — tested, not run).
 *
 * The two models repeat the chip's numbers rather than reading the driver's
 * private block, so a typo in either is a failing case instead of two files
 * that agree with each other and not with the hardware.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_ata_6g.h"
#include "den_board_6g.h"
#include "den_fake_i2c.h"
#include "den_fake_panel.h"
#include "den_msc.h"
#include "den_pmu.h"
#include "den_test.h"
#include "den_usb.h"
#include "den_usb_bridge.h"

/* --- the drive in the model ----------------------------------------------- */

/* 512 MiB, below the 28-bit line, so the protocol chooses READ/WRITE SECTORS
 * (0x20/0x30) and the model needs no LBA48 latch. */
#define TEST_SECTORS 0x100000ull

/* The 6G's known music-volume base (den_msc.c's table). An MBR whose first
 * partition ends in 4 KiB units at 0xC03F ends here in 512-byte sectors. */
#define TEST_SHROUD 0x601F8ull
#define TEST_MBR_COUNT 0xC03Fu

#define FD_BSY 0x80u
#define FD_DRDY 0x40u
#define FD_DRQ 0x08u
#define FD_ERR 0x01u

#define FD_IDLE 0u
#define FD_IDENTIFY 1u
#define FD_READ 2u
#define FD_WRITE 3u

struct fake_drive
{
    uint8_t regs[DEN_ATA_REG_LAST];
    uint8_t identify[512];
    uint8_t mbr[512];

    uint64_t lba;
    uint32_t count;
    uint32_t done;
    uint32_t offset;
    uint32_t phase;

    uint32_t flushes;
    uint32_t written_bytes;
    uint32_t written_sum;
    uint64_t last_write_sector;

    uint8_t status;
    uint8_t mbr_present;
    uint8_t refuse_flush;
    uint8_t superfloppy_present;

    /* A spun-down 6G is BSY until it is ready; the model reports that as a
     * millisecond on the suite's clock, so the connect budget can be shown
     * doing its job (and the 2 s answer budget shown not to). */
    uint32_t spin_up_until;
};

static struct fake_drive drive;
static uint32_t now_ms;

static void drive_put_word(uint8_t *data, uint32_t index, uint16_t value)
{
    data[index * 2u] = (uint8_t)(value & 0xFFu);
    data[index * 2u + 1u] = (uint8_t)(value >> 8);
}

static void put_le32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
    p[2] = (uint8_t)((value >> 16) & 0xFFu);
    p[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
           | ((uint32_t)p[3] << 24);
}

static void put_be32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)((value >> 24) & 0xFFu);
    p[1] = (uint8_t)((value >> 16) & 0xFFu);
    p[2] = (uint8_t)((value >> 8) & 0xFFu);
    p[3] = (uint8_t)(value & 0xFFu);
}

static uint8_t drive_byte(const struct fake_drive *d, uint64_t sector,
                          uint32_t offset)
{
    /* The HFS+ volume header the bridge's shroud probe validates: 'H+',
     * version 4, at the shroud base +1024 (sector +2). */
    static const uint8_t hfs_header[4] = { 0x48u, 0x2Bu, 0u, 4u };

    if ((sector == 0u) && (d->mbr_present != 0u))
        return d->mbr[offset];
    if ((sector == (TEST_SHROUD + 2u)) && (offset < 4u))
        return hfs_header[offset];
    if ((sector == 2u) && (d->superfloppy_present != 0u) && (offset < 4u))
        return hfs_header[offset];
    return (uint8_t)(((sector * 31u) + (uint64_t)offset) & 0xFFu);
}

static uint64_t drive_lba(const struct fake_drive *d)
{
    return (uint64_t)d->regs[DEN_ATA_REG_LBA0]
           | ((uint64_t)d->regs[DEN_ATA_REG_LBA1] << 8)
           | ((uint64_t)d->regs[DEN_ATA_REG_LBA2] << 16)
           | ((uint64_t)(d->regs[DEN_ATA_REG_LBA3] & 0x0Fu) << 24);
}

static void drive_command(struct fake_drive *d, uint8_t opcode)
{
    switch (opcode) {
    case 0xECu: /* IDENTIFY DEVICE */
        d->phase = FD_IDENTIFY;
        d->offset = 0u;
        d->status = (uint8_t)(FD_DRDY | FD_DRQ);
        return;
    case 0x20u: /* READ SECTORS */
    case 0x24u: /* READ SECTORS EXT */
        d->lba = drive_lba(d);
        d->count = (d->regs[DEN_ATA_REG_COUNT] == 0u)
                       ? 256u
                       : (uint32_t)d->regs[DEN_ATA_REG_COUNT];
        d->done = 0u;
        d->offset = 0u;
        d->phase = FD_READ;
        d->status = (uint8_t)(FD_DRDY | FD_DRQ);
        return;
    case 0x30u: /* WRITE SECTORS */
    case 0x34u: /* WRITE SECTORS EXT */
        d->lba = drive_lba(d);
        d->count = (d->regs[DEN_ATA_REG_COUNT] == 0u)
                       ? 256u
                       : (uint32_t)d->regs[DEN_ATA_REG_COUNT];
        d->done = 0u;
        d->offset = 0u;
        d->phase = FD_WRITE;
        d->status = (uint8_t)(FD_DRDY | FD_DRQ);
        d->last_write_sector = d->lba;
        return;
    case 0xE7u: /* FLUSH CACHE */
    case 0xEAu: /* FLUSH CACHE EXT */
        ++d->flushes;
        d->phase = FD_IDLE;
        d->status = d->refuse_flush ? (uint8_t)(FD_DRDY | FD_ERR) : FD_DRDY;
        return;
    default:
        d->phase = FD_IDLE;
        d->status = (uint8_t)(FD_DRDY | FD_ERR);
        return;
    }
}

static uint8_t drive_data_in(struct fake_drive *d)
{
    uint8_t value;

    if (d->phase == FD_IDENTIFY) {
        value = d->identify[d->offset];
        ++d->offset;
        if (d->offset == 512u) {
            d->phase = FD_IDLE;
            d->status = FD_DRDY;
        }
        return value;
    }
    if (d->phase == FD_READ) {
        value = drive_byte(d, d->lba + (uint64_t)d->done, d->offset);
        ++d->offset;
        if (d->offset == 512u) {
            d->offset = 0u;
            ++d->done;
            if (d->done == d->count) {
                d->phase = FD_IDLE;
                d->status = FD_DRDY;
            }
        }
        return value;
    }
    return 0u;
}

static void drive_data_out(struct fake_drive *d, uint8_t value)
{
    if (d->phase != FD_WRITE)
        return;
    ++d->written_bytes;
    d->written_sum += value;
    ++d->offset;
    if (d->offset == 512u) {
        d->offset = 0u;
        ++d->done;
        if (d->done == d->count) {
            d->phase = FD_IDLE;
            d->status = FD_DRDY;
        }
    }
}

static uint8_t drive_in8(void *context, enum den_ata_reg reg)
{
    struct fake_drive *d = (struct fake_drive *)context;

    if (reg == DEN_ATA_REG_DATA)
        return drive_data_in(d);
    if (((reg == DEN_ATA_REG_STATUS) || (reg == DEN_ATA_REG_ALT_STATUS))
        && (now_ms < d->spin_up_until))
        return FD_BSY;
    if ((reg == DEN_ATA_REG_STATUS) || (reg == DEN_ATA_REG_ALT_STATUS))
        return d->status;
    if (reg < DEN_ATA_REG_LAST)
        return d->regs[reg];
    return 0xFFu;
}

static void drive_out8(void *context, enum den_ata_reg reg, uint8_t value)
{
    struct fake_drive *d = (struct fake_drive *)context;

    if (reg == DEN_ATA_REG_DATA) {
        drive_data_out(d, value);
        return;
    }
    if (reg == DEN_ATA_REG_STATUS) {
        drive_command(d, value);
        return;
    }
    if (reg < DEN_ATA_REG_LAST)
        d->regs[reg] = value;
}

static void drive_build(uint8_t shrouded)
{
    memset(&drive, 0, sizeof drive);
    drive_put_word(drive.identify, 60u,
                   (uint16_t)(TEST_SECTORS & 0xFFFFu));
    drive_put_word(drive.identify, 61u,
                   (uint16_t)((TEST_SECTORS >> 16) & 0xFFFFu));
    if (shrouded != 0u) {
        put_le32(&drive.mbr[446u + 8u], 0u); /* partition start */
        put_le32(&drive.mbr[446u + 12u], TEST_MBR_COUNT);
        drive.mbr[510] = 0x55u;
        drive.mbr[511] = 0xAAu;
    }
    drive.mbr_present = shrouded;
    drive.status = FD_DRDY;
}

/* --- the 6G ATA controller, as far as power-up looks ---------------------- */

#define ATA_READY 0x38700078u
#define ATA_CONTROL 0x38700000u
#define ATA_READY_ARM 0x00000002u

struct fake_ata_model
{
    uint32_t powered;
    uint32_t power_writes;
};

static struct fake_ata_model ata_model;

static uint32_t ata_model_read(void *context, uint32_t address)
{
    (void)context;
    /* The power sequence's only read is the READY handshake; ARM asserted is
     * what a live controller reports. */
    if (address == ATA_READY)
        return ATA_READY_ARM;
    return 0u;
}

static void ata_model_write(void *context, uint32_t address, uint32_t value)
{
    struct fake_ata_model *model = (struct fake_ata_model *)context;

    if (address == ATA_CONTROL) {
        ++model->power_writes;
        model->powered = (uint8_t)(value & 1u);
    }
}

/* --- the cable ------------------------------------------------------------ */

struct fake_cable
{
    const den_usb_callbacks *cb;
    void *context;

    uint8_t stage[DEN_USB_BULK_MAX_XFER];
    void *rx_dst;
    uint32_t rx_len;
    const uint8_t *tx_src;
    uint32_t tx_len;
    uint8_t rx_armed;
    uint8_t tx_armed;

    den_err init_result;
    uint32_t inits;
    uint32_t stops;
    uint32_t polls;
    uint32_t ep0_sends;
    uint32_t ep0_acks;
    uint32_t ep0_stalls;
    uint32_t ep0_last_len;
    uint8_t ep0_last[DEN_USB_EP0_MAX_PACKET];
    uint8_t ep_in_enabled;
    uint8_t ep_out_enabled;
    uint8_t address;
    /* The host is on the bus sending resets/SETUPs: cable_poll then bumps
     * usb->setups, which is how the real controller reports host activity. */
    uint8_t host_activity;

    /* What the teardown looked like at the moment the controller was stopped:
     * the flush count and the ATA rail. The order is a requirement, not an
     * implementation detail, so it is recorded rather than inferred. */
    uint32_t flushes_at_stop;
    uint8_t rail_at_stop;
};

static struct fake_cable cable;

static den_err cable_init(den_usb *usb, const den_usb_callbacks *callbacks,
                          void *context)
{
    (void)usb;
    ++cable.inits;
    cable.cb = callbacks;
    cable.context = context;
    return cable.init_result;
}

static den_err cable_stop(den_usb *usb)
{
    (void)usb;
    ++cable.stops;
    cable.flushes_at_stop = drive.flushes;
    cable.rail_at_stop = fp_i2c_register(0x1Bu);
    cable.rx_armed = 0u;
    cable.tx_armed = 0u;
    cable.rx_dst = NULL;
    return DEN_OK;
}

static void cable_poll(den_usb *usb)
{
    ++cable.polls;
    if ((cable.host_activity != 0u) && (usb != NULL))
        usb->setups++;
}

static den_err cable_ep0_send(den_usb *usb, const void *data, uint32_t length)
{
    const uint8_t *bytes = (const uint8_t *)data;
    uint32_t i;

    (void)usb;
    ++cable.ep0_sends;
    cable.ep0_last_len = (length < DEN_USB_EP0_MAX_PACKET)
                             ? length
                             : (uint32_t)DEN_USB_EP0_MAX_PACKET;
    for (i = 0u; i < cable.ep0_last_len; ++i)
        cable.ep0_last[i] = bytes[i];
    return DEN_OK;
}

static den_err cable_ep0_ack(den_usb *usb)
{
    (void)usb;
    ++cable.ep0_acks;
    return DEN_OK;
}

static den_err cable_ep0_stall(den_usb *usb)
{
    (void)usb;
    ++cable.ep0_stalls;
    return DEN_OK;
}

static den_err cable_set_address(den_usb *usb, uint8_t address)
{
    (void)usb;
    cable.address = address;
    return DEN_OK;
}

static den_err cable_ep_enable_bulk(den_usb *usb, uint8_t ep,
                                    uint8_t direction)
{
    (void)usb;
    if ((ep == 1u) && (direction == DEN_USB_DIR_IN))
        cable.ep_in_enabled = 1u;
    if ((ep == 2u) && (direction == DEN_USB_DIR_OUT))
        cable.ep_out_enabled = 1u;
    return DEN_OK;
}

static den_err cable_bulk_tx(den_usb *usb, uint8_t ep, const void *data,
                             uint32_t length)
{
    (void)usb;
    (void)ep;
    if (cable.tx_armed != 0u)
        return DEN_ERR_BUSY;
    cable.tx_src = (const uint8_t *)data;
    cable.tx_len = length;
    cable.tx_armed = 1u;
    return DEN_OK;
}

static den_err cable_bulk_rx(den_usb *usb, uint8_t ep, void *data,
                             uint32_t length)
{
    (void)usb;
    (void)ep;
    if (cable.rx_armed != 0u)
        return DEN_ERR_BUSY;
    cable.rx_dst = data;
    cable.rx_len = length;
    cable.rx_armed = 1u;
    return DEN_OK;
}

static den_err cable_bulk_stall(den_usb *usb, uint8_t ep, uint8_t direction,
                                uint8_t stalled)
{
    (void)usb;
    (void)ep;
    (void)direction;
    (void)stalled;
    return DEN_OK;
}

static const den_usb_bridge_ops cable_ops = {
    cable_init,
    cable_stop,
    cable_poll,
    cable_ep0_send,
    cable_ep0_ack,
    cable_ep0_stall,
    cable_set_address,
    cable_ep_enable_bulk,
    cable_bulk_tx,
    cable_bulk_rx,
    cable_bulk_stall
};

/* The host's half of the cable. A transfer is only delivered when the device
 * has armed one, which is the driver's contract and the reason a phase error
 * shows up here rather than as a hang. */
static void cable_host_out(const uint8_t *data, uint32_t length)
{
    if ((cable.rx_armed == 0u) || (cable.cb == NULL)
        || (length > (uint32_t)sizeof cable.stage))
        return;
    memcpy(cable.stage, data, length);
    cable.rx_armed = 0u;
    cable.cb->bulk_out_complete(cable.context, 2u, cable.stage, length);
}

static void cable_host_in(void)
{
    if ((cable.tx_armed == 0u) || (cable.cb == NULL))
        return;
    cable.tx_armed = 0u;
    cable.cb->bulk_in_complete(cable.context, 1u, cable.tx_len);
}

static void cable_send_setup(den_usb_setup *setup)
{
    if (cable.cb == NULL)
        return;
    cable.cb->setup_request(cable.context, setup, NULL, 0u);
}

static void cable_configure(uint8_t value)
{
    if (cable.cb != NULL)
        cable.cb->configured(cable.context, value);
}

/* What den_usb does before its bus_reset callback: the endpoints are dropped
 * and the configuration is cleared. */
static void cable_bus_reset(void)
{
    cable.rx_armed = 0u;
    cable.tx_armed = 0u;
    if ((cable.cb != NULL) && (cable.cb->bus_reset != NULL))
        cable.cb->bus_reset(cable.context);
}

/* --- the bridge under test ------------------------------------------------ */

static den_usb_bridge bridge;
static den_pmu pmu;
static uint32_t next_tag = 0x11223344u;
static uint32_t last_tag;

static uint32_t test_clock(void *context)
{
    (void)context;
    ++now_ms;
    return now_ms;
}

static int fresh(void)
{
    den_ata_6g_mmio mmio;

    fp_i2c_reset();
    memset(&bridge, 0, sizeof bridge);
    memset(&pmu, 0, sizeof pmu);
    memset(&cable, 0, sizeof cable);
    memset(&ata_model, 0, sizeof ata_model);
    now_ms = 0u;
    drive_build(1u);

    CHECK_EQ(den_pmu_init(&pmu), DEN_OK);
    CHECK_EQ(den_usb_bridge_init(&bridge, &pmu, test_clock, NULL), DEN_OK);

    mmio.read32 = ata_model_read;
    mmio.write32 = ata_model_write;
    mmio.context = &ata_model;
    CHECK_EQ(den_ata_6g_bind(&bridge.ata_dev, mmio), DEN_OK);

    /* The protocol above the 6G port is the same source on the device; the
     * drive behind it is this file's model. */
    bridge.ata.port.context = &drive;
    bridge.ata.port.in8 = drive_in8;
    bridge.ata.port.out8 = drive_out8;
    bridge.ata.port.settle = NULL;

    bridge.ops = cable_ops;
    cable.init_result = DEN_OK;
    return 0;
}

static void cable_plug(void)
{
    fp_i2c_set_register(0x12u, 0x04u);
    now_ms += DEN_USB_BRIDGE_VBUS_MS + 1u;
}

static void cable_unplug(void)
{
    fp_i2c_set_register(0x12u, 0x00u);
    now_ms += DEN_USB_BRIDGE_VBUS_MS + 1u;
}

/* Cable in: the PHY soft-connects before any ATA work (PHY first). A bare
 * PHY-up is not a host: `active` stays 0 (no Sync hijack, no playback
 * stop) and the 100 mA limit stands until a host or the charger timeout
 * raises it. */
static int plug_and_connect_phy(void)
{
    cable_plug();
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(bridge.active, 0u);
    CHECK_EQ(bridge.state, DEN_USB_BRIDGE_PHY_UP_NO_HOST);
    CHECK_EQ(den_usb_bridge_needs_boost(&bridge), 1u);
    CHECK_EQ(cable.inits, 1u);
    CHECK(cable.cb != NULL);
    /* usb_power(0,0) at PHY-up: last GPIO write is charge-disabled. */
    CHECK_EQ(fp_get()->gpiocmd, 0xc010fu);
    return 0;
}

/* The host speaks (bus activity), the rail settles, the controller powers
 * up, IDENTIFY answers: the sliced bring-up reaches READY. */
static int host_appears_and_ready(void)
{
    cable.host_activity = 1u;
    den_usb_bridge_poll(&bridge); /* transition only: no ATA step yet */
    CHECK_EQ(bridge.state, DEN_USB_BRIDGE_ENUMERATING);
    CHECK_EQ(bridge.active, 1u);
    CHECK_EQ(bridge.rail_on, 0u);
    den_usb_bridge_poll(&bridge); /* rail on: settle starts */
    now_ms += DEN_USB_BRIDGE_RAIL_SETTLE_MS + 1u;
    den_usb_bridge_poll(&bridge); /* settle done: controller power-up */
    den_usb_bridge_poll(&bridge); /* IDENTIFY + window selection */
    CHECK_EQ(bridge.state, DEN_USB_BRIDGE_READY);
    CHECK_EQ(den_usb_bridge_needs_boost(&bridge), 1u);
    return 0;
}

/* Cable in, connect, one configuration: the state a host leaves the device in
 * before it sends the first CBW. */
static int attach(void)
{
    if (fresh() != 0)
        return 1;
    if (plug_and_connect_phy() != 0)
        return 1;
    if (host_appears_and_ready() != 0)
        return 1;
    cable_configure(1u);
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(cable.rx_armed, 1u);
    return 0;
}

/* The same, for a host that enumerated at high speed: the negotiated maximum
 * packet is 512 and everything that depends on it must agree. */
static int attach_high_speed(void)
{
    if (fresh() != 0)
        return 1;
    bridge.usb.high_speed = 1u;
    if (plug_and_connect_phy() != 0)
        return 1;
    if (host_appears_and_ready() != 0)
        return 1;
    cable_configure(1u);
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(cable.rx_armed, 1u);
    return 0;
}

static void issue_cbw(uint32_t data_length, uint8_t direction_in,
                      const uint8_t *cdb, uint8_t cdb_length)
{
    uint8_t cbw[31];
    uint32_t i;

    memset(cbw, 0, sizeof cbw);
    put_le32(&cbw[0], 0x43425355u); /* "USBC" */
    last_tag = next_tag;
    ++next_tag;
    put_le32(&cbw[4], last_tag);
    put_le32(&cbw[8], data_length);
    cbw[12] = (uint8_t)(direction_in != 0u ? 0x80u : 0x00u);
    cbw[13] = 0u; /* LUN 0 */
    cbw[14] = cdb_length;
    for (i = 0u; i < (uint32_t)cdb_length; ++i)
        cbw[15u + i] = cdb[i];
    cable_host_out(cbw, 31u);
}

static void issue_read(uint32_t lba, uint32_t blocks)
{
    uint8_t cdb[10];

    memset(cdb, 0, sizeof cdb);
    cdb[0] = 0x28u; /* READ(10) */
    put_be32(&cdb[2], lba);
    cdb[7] = (uint8_t)((blocks >> 8) & 0xFFu);
    cdb[8] = (uint8_t)(blocks & 0xFFu);
    issue_cbw(blocks << 12, 1u, cdb, 10u);
}

static void issue_write(uint32_t lba, uint32_t blocks)
{
    uint8_t cdb[10];

    memset(cdb, 0, sizeof cdb);
    cdb[0] = 0x2Au; /* WRITE(10) */
    put_be32(&cdb[2], lba);
    cdb[7] = (uint8_t)((blocks >> 8) & 0xFFu);
    cdb[8] = (uint8_t)(blocks & 0xFFu);
    issue_cbw(blocks << 12, 0u, cdb, 10u);
}

static int complete_csw(void)
{
    const uint8_t *csw;

    den_usb_bridge_poll(&bridge);
    CHECK_EQ(cable.tx_armed, 1u);
    CHECK_EQ(cable.tx_len, 13u);
    csw = cable.tx_src;
    CHECK_EQ(get_le32(&csw[0]), 0x53425355u); /* "USBS" */
    CHECK_EQ(get_le32(&csw[4]), last_tag);
    CHECK_EQ(get_le32(&csw[8]), 0u); /* residue */
    CHECK_EQ(csw[12], 0u);           /* passed */
    cable_host_in();
    CHECK(den_msc_idle(&bridge.msc));
    return 0;
}

static int read_one_block(void)
{
    uint32_t mismatches = 0u;
    uint32_t i;
    const uint8_t *data;

    issue_read(0u, 1u);
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(cable.tx_armed, 1u);
    CHECK_EQ(cable.tx_len, DEN_MSC_BLOCK_BYTES);

    data = cable.tx_src;
    for (i = 0u; i < DEN_MSC_BLOCK_BYTES; ++i) {
        uint64_t sector = TEST_SHROUD + (uint64_t)(i >> DEN_MSC_SECTOR_LOG2);
        uint32_t offset = i & (DEN_MSC_SECTOR_BYTES - 1u);

        if (data[i] != drive_byte(&drive, sector, offset))
            ++mismatches;
    }
    CHECK_EQ(mismatches, 0u);
    cable_host_in();

    return complete_csw();
}

static int write_one_block(void)
{
    uint8_t payload[DEN_MSC_BLOCK_BYTES];
    uint32_t expected_sum = 0u;
    uint32_t i;

    issue_write(1u, 1u);
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(cable.rx_armed, 1u);
    CHECK_EQ(cable.rx_len, DEN_MSC_BLOCK_BYTES);

    for (i = 0u; i < DEN_MSC_BLOCK_BYTES; ++i) {
        payload[i] = (uint8_t)((i * 7u + 3u) & 0xFFu);
        expected_sum += payload[i];
    }
    cable_host_out(payload, DEN_MSC_BLOCK_BYTES);

    CHECK_EQ(bridge.wrote, 1u);
    CHECK_EQ(drive.written_bytes, DEN_MSC_BLOCK_BYTES);
    CHECK_EQ(drive.written_sum, expected_sum);
    CHECK_EQ(drive.last_write_sector, TEST_SHROUD + 8u);

    return complete_csw();
}

static int start_stop_eject(void)
{
    uint8_t cdb[6];

    memset(cdb, 0, sizeof cdb);
    cdb[0] = 0x1Bu; /* START STOP UNIT */
    cdb[4] = 0x02u; /* LOEJ without START: eject */
    issue_cbw(0u, 0u, cdb, 6u);

    /* The command is parsed when the CBW completes: the flush and the eject
     * callback have already happened. */
    CHECK_EQ(bridge.ejected, 1u);
    CHECK_EQ(drive.flushes, 1u);
    return complete_csw();
}

/* --- the cases ------------------------------------------------------------ */

static int case_connect_needs_vbus(void)
{
    if (fresh() != 0)
        return 1;

    den_usb_bridge_poll(&bridge);
    CHECK_EQ(bridge.active, 0u);
    CHECK_EQ(cable.inits, 0u);
    CHECK_EQ(fp_i2c_register(0x1Bu), 0u);

    /* PHY first: the soft-connect lands with no ATA rail, no controller
     * power-up, and a zero-sector media-absent LUN. */
    if (plug_and_connect_phy() != 0)
        return 1;
    CHECK_EQ(bridge.usb_ready, 1u);
    CHECK_EQ(ata_model.powered, 0u);
    CHECK_EQ(fp_i2c_register(0x1Bu), 0u);
    CHECK_EQ(bridge.msc.media_present, 0u);
    CHECK_EQ(bridge.msc.disk.sector_count_512, 0u);

    /* Host activity starts the sliced ATA bring-up to READY. */
    if (host_appears_and_ready() != 0)
        return 1;
    CHECK_EQ(ata_model.powered, 1u);
    CHECK_EQ(fp_i2c_register(0x1Bu), 1u);
    CHECK_EQ(bridge.msc.media_present, 1u);
    CHECK_EQ(bridge.msc.disk.base_sector_512, TEST_SHROUD);
    CHECK_EQ(bridge.msc.disk.sector_count_512, TEST_SECTORS - TEST_SHROUD);
    CHECK_EQ(bridge.msc.disk.read_only, false);
    /* The shroud window is 8-sector aligned: 4096-byte host blocks. */
    CHECK_EQ(bridge.msc.block_log2, DEN_MSC_BLOCK_LOG2);
    CHECK_EQ(bridge.msc.high_speed, 0u);
    CHECK_EQ(bridge.msc.configured, 0u);
    return 0;
}

static int case_connect_without_shroud(void)
{
    if (fresh() != 0)
        return 1;
    drive_build(0u);

    if (plug_and_connect_phy() != 0)
        return 1;

    /* No MBR, no shroud, no superfloppy header: no validated music
     * window can be proven, so the medium is refused rather than
     * presenting sectors 0..sectors writable over USB MSC. IDENTIFY
     * succeeded, so the refusal retries it throttled. */
    cable.host_activity = 1u;
    den_usb_bridge_poll(&bridge); /* transition only */
    den_usb_bridge_poll(&bridge); /* rail on */
    now_ms += DEN_USB_BRIDGE_RAIL_SETTLE_MS + 1u;
    den_usb_bridge_poll(&bridge); /* controller power-up */
    den_usb_bridge_poll(&bridge); /* IDENTIFY + refused window */

    CHECK_EQ(bridge.active, 1u);
    CHECK_EQ(bridge.state, DEN_USB_BRIDGE_ENUMERATING);
    CHECK_EQ(bridge.msc.media_present, 0u);
    CHECK_EQ(bridge.msc.disk.sector_count_512, 0u);
    CHECK_EQ(bridge.last_err, DEN_ERR_STATE);
    CHECK_EQ(bridge.ata_step, DEN_USB_BRIDGE_ATA_IDENTIFY);
    return 0;
}

/* A genuine HFS+ superfloppy (volume header at sector 2, no MBR)
 * validates the whole disk, so whole-disk writable presentation is
 * preserved — now at 4096-byte blocks, the aligned validated window. */
static int case_connect_superfloppy(void)
{
    if (fresh() != 0)
        return 1;
    drive_build(0u);
    drive.superfloppy_present = 1u;

    if (plug_and_connect_phy() != 0)
        return 1;
    if (host_appears_and_ready() != 0)
        return 1;

    CHECK_EQ(bridge.active, 1u);
    CHECK_EQ(bridge.msc.media_present, 1u);
    CHECK_EQ(bridge.msc.disk.base_sector_512, 0u);
    CHECK_EQ(bridge.msc.disk.sector_count_512, TEST_SECTORS);
    CHECK_EQ(bridge.msc.disk.read_only, false);
    CHECK_EQ(bridge.msc.block_log2, DEN_MSC_BLOCK_LOG2);
    return 0;
}

/* FW-01: the poll that first sees the host moves to ENUMERATING
 * without powering the ATA rail — main polls the bridge before
 * fw_release_for_usb shuts storage's ATA power down. The next poll
 * (storage released) starts the settle, and the bring-up proceeds
 * to READY with real rail power. */
static int case_transition_poll_does_not_power_the_rail(void)
{
    if (fresh() != 0)
        return 1;

    if (plug_and_connect_phy() != 0)
        return 1;

    cable.host_activity = 1u;
    den_usb_bridge_poll(&bridge); /* transition pass */
    CHECK_EQ(bridge.state, DEN_USB_BRIDGE_ENUMERATING);
    CHECK_EQ(bridge.rail_on, 0u);
    CHECK_EQ(ata_model.powered, 0u);
    CHECK_EQ(fp_i2c_register(0x1Bu), 0u);

    /* Storage released between polls (fw_release_for_usb in main). */
    den_usb_bridge_poll(&bridge); /* rail on: settle starts */
    CHECK_EQ(bridge.rail_on, 1u);
    now_ms += DEN_USB_BRIDGE_RAIL_SETTLE_MS + 1u;
    den_usb_bridge_poll(&bridge); /* controller power-up */
    CHECK_EQ(ata_model.powered, 1u);
    den_usb_bridge_poll(&bridge); /* IDENTIFY + window selection */
    CHECK_EQ(bridge.state, DEN_USB_BRIDGE_READY);
    CHECK_EQ(bridge.msc.media_present, 1u);
    return 0;
}

static int case_ep0_and_configuration(void)
{
    den_usb_setup setup;

    if (attach() != 0)
        return 1;

    /* den_usb answers SET_CONFIGURATION itself and reports it through
     * `configured`; the bridge must not arm a second status stage. */
    CHECK_EQ(cable.ep0_acks, 0u);
    CHECK_EQ(bridge.msc.configured, 1u);
    CHECK_EQ(cable.ep_in_enabled, 1u);
    CHECK_EQ(cable.ep_out_enabled, 1u);

    memset(&setup, 0, sizeof setup);
    setup.bmRequestType = 0x80u;
    setup.bRequest = 0x06u; /* GET_DESCRIPTOR */
    setup.wValue = 0x0100u; /* device */
    setup.wLength = 18u;
    cable_send_setup(&setup);
    CHECK_EQ(cable.ep0_last_len, 18u);
    CHECK_EQ(cable.ep0_last[0], 18u);
    CHECK_EQ(cable.ep0_last[1], 1u);

    memset(&setup, 0, sizeof setup);
    setup.bmRequestType = 0xA1u;
    setup.bRequest = 0xFEu; /* GET_MAX_LUN */
    setup.wIndex = 0u;
    setup.wLength = 1u;
    cable_send_setup(&setup);
    CHECK_EQ(cable.ep0_last_len, 1u);
    CHECK_EQ(cable.ep0_last[0], 0u);
    return 0;
}

static int case_bus_reset_reconfigures(void){
    if (attach() != 0)
        return 1;
    CHECK_EQ(bridge.msc.configured, 1u);
    CHECK_EQ(cable.rx_armed, 1u);

    cable_bus_reset();
    CHECK_EQ(bridge.msc.configured, 0u);
    CHECK_EQ(cable.ep0_acks, 0u); /* the synthesized answer arms nothing */

    /* Unconfigured: no CBW may be armed. */
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(cable.rx_armed, 0u);

    cable_configure(1u);
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(bridge.msc.configured, 1u);
    CHECK_EQ(cable.rx_armed, 1u);
    return 0;
}

/* The negotiated speed reaches den_msc's descriptor, the DMA length, and the
 * bounce buffers' alignment — the three places a mismatch shows up first. */
static int case_high_speed_512_and_aligned(void)
{
    den_usb_setup setup;

    if (attach_high_speed() != 0)
        return 1;

    /* 32-byte alignment is the core's DMA requirement, checked on the bytes
     * themselves rather than on the declaration that asked for it. */
    CHECK_EQ((uintptr_t)bridge.bulk_rx_buf % 32u, 0u);
    CHECK_EQ((uintptr_t)bridge.bulk_tx_buf % 32u, 0u);
    CHECK_EQ((uintptr_t)bridge.ep0_bounce % 32u, 0u);

    CHECK_EQ(sizeof bridge.bulk_rx_buf, DEN_MSC_BLOCK_BYTES);
    CHECK_EQ(sizeof bridge.bulk_tx_buf, DEN_MSC_BLOCK_BYTES);

    CHECK_EQ(bridge.msc.high_speed, 1u);
    CHECK_EQ(den_usb_bulk_max_packet(&bridge.usb), 512u);

    /* The CBW is 31 bytes and the core may write a whole 512-byte packet. */
    CHECK_EQ(cable.rx_len, 512u);

    /* The descriptor the host reads says the same size, at both endpoint
     * descriptors (config 9 + interface 9, then two 7-byte endpoints). */
    memset(&setup, 0, sizeof setup);
    setup.bmRequestType = 0x80u;
    setup.bRequest = 0x06u; /* GET_DESCRIPTOR */
    setup.wValue = 0x0200u; /* configuration */
    setup.wLength = 32u;
    cable_send_setup(&setup);
    CHECK_EQ(cable.ep0_last_len, 32u);
    CHECK_EQ(cable.ep0_last[22], 0x00u); /* 512 = 0x0200, little-endian */
    CHECK_EQ(cable.ep0_last[23], 0x02u);
    CHECK_EQ(cable.ep0_last[29], 0x00u);
    CHECK_EQ(cable.ep0_last[30], 0x02u);

    /* The whole command still crosses the bounce buffer: a READ's CBW is
     * copied from the uncached alias into den_msc's own 31-byte staging block,
     * and the data stage follows. */
    return read_one_block();
}

/* Full speed is the other half of the same claim: 31 bytes round to 64. */
static int case_full_speed_64(void)
{
    if (attach() != 0)
        return 1;
    CHECK_EQ(bridge.msc.high_speed, 0u);
    CHECK_EQ(den_usb_bulk_max_packet(&bridge.usb), 64u);
    CHECK_EQ(cable.rx_len, 64u);
    return read_one_block();
}

static int case_read_10(void)
{
    if (attach() != 0)
        return 1;
    return read_one_block();
}static int case_write_10(void)
{
    if (attach() != 0)
        return 1;
    return write_one_block();
}

static int case_eject_latches_without_reset(void)
{
    if (attach() != 0)
        return 1;
    if (start_stop_eject() != 0)
        return 1;

    /* The CSW has been answered, so the bridge can take the LUN down —
     * and latch: no reset (that looped eject→reboot→remount forever), and
     * no re-attach while VBUS simply stays high. */
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(bridge.active, 0u);
    CHECK_EQ(bridge.state, DEN_USB_BRIDGE_EJECTED_LATCHED);
    CHECK_EQ(den_usb_bridge_needs_boost(&bridge), 0u);
    CHECK_EQ(bridge.should_reset, 0u);
    CHECK_EQ(cable.stops, 1u);
    CHECK_EQ(fp_i2c_register(0x1Bu), 0u);
    CHECK(drive.flushes >= 2u); /* once for the eject, once for the teardown */
    /* The teardown flushed before stopping the controller, and the rail was
     * still up when the controller went down. */
    CHECK_EQ(cable.flushes_at_stop, 2u);
    CHECK_EQ(cable.rail_at_stop, 1u);

    den_usb_bridge_poll(&bridge);
    CHECK_EQ(cable.inits, 1u); /* still latched: no new session */
    CHECK_EQ(bridge.active, 0u);

    /* A VBUS cycle (0 then 1) starts a fresh session. */
    cable_unplug();
    den_usb_bridge_poll(&bridge);
    cable_plug();
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(cable.inits, 2u);
    /* The fake host is still talking, so the fresh PHY session found host
     * activity in its first poll and went straight to enumerating. */
    CHECK_EQ(bridge.state, DEN_USB_BRIDGE_ENUMERATING);
    return 0;
}

static int case_vbus_drop_without_write_does_not_reset(void)
{
    if (attach() != 0)
        return 1;

    cable_unplug();
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(bridge.active, 0u);
    CHECK_EQ(bridge.state, DEN_USB_BRIDGE_DETACHED);
    CHECK_EQ(bridge.should_reset, 0u);
    CHECK_EQ(cable.stops, 1u);
    CHECK_EQ(fp_i2c_register(0x1Bu), 0u);
    /* Nothing was written, so nothing is owed a flush. */
    CHECK_EQ(drive.flushes, 0u);
    CHECK_EQ(cable.flushes_at_stop, 0u);
    CHECK_EQ(cable.rail_at_stop, 1u); /* rail off after the stop, not before */
    return 0;
}

static int case_vbus_drop_after_write_flushes_without_reset(void)
{
    if (attach() != 0)
        return 1;
    if (write_one_block() != 0)
        return 1;

    cable_unplug();
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(bridge.active, 0u);
    /* The write was flushed cleanly on the way out: reusable, no reset.
     * (should_reset is now only a write whose flush itself failed.) */
    CHECK_EQ(bridge.should_reset, 0u);
    CHECK_EQ(drive.flushes, 1u);
    CHECK_EQ(cable.flushes_at_stop, 1u);
    CHECK_EQ(cable.stops, 1u);
    return 0;
}

static int case_vbus_read_is_throttled(void)
{
    uint32_t after_first;
    uint32_t after_second;
    uint32_t after_wait;

    if (fresh() != 0)
        return 1;

    den_usb_bridge_poll(&bridge); /* the first sample */
    after_first = fp_i2c_get()->register_reads;
    den_usb_bridge_poll(&bridge); /* one millisecond later */
    after_second = fp_i2c_get()->register_reads;
    CHECK_EQ(after_second, after_first);

    now_ms += DEN_USB_BRIDGE_VBUS_MS;
    den_usb_bridge_poll(&bridge);
    after_wait = fp_i2c_get()->register_reads;
    CHECK_EQ(after_wait, after_first + 1u);
    return 0;
}

/* Bug #1: after the device has been idle the 6G spins down, and spin-up plus
 * IDENTIFY takes longer than §10.9's two-second answer budget. Five seconds is
 * outside 2 s and inside DEN_USB_BRIDGE_CONNECT_MS, so the connect succeeding
 * here is the budget doing its job. */
static int case_slow_spin_up_connects(void)
{
    if (fresh() != 0)
        return 1;
    drive.spin_up_until = now_ms + 5000u;

    if (plug_and_connect_phy() != 0)
        return 1;
    if (host_appears_and_ready() != 0)
        return 1;

    CHECK_EQ(bridge.active, 1u);
    CHECK_EQ(bridge.last_err, DEN_OK);
    CHECK_EQ(ata_model.powered, 1u);
    CHECK_EQ(fp_i2c_register(0x1Bu), 1u);
    /* The steady-state budget is back: the MSC callbacks keep §10.9's 2 s. */
    CHECK_EQ(bridge.ata.limit_ms, DEN_ATA_ANSWER_MS);
    return 0;
}

/* An ATA bring-up that fails while the cable is attached must not cut
 * AUTOLDO (the cut restarts spin-up), and must not drop the USB device:
 * the host still sees the enumerated device with no medium, and IDENTIFY
 * retries throttled without re-resetting the controller. The cable
 * leaving is what removes the rail. */
static int case_failed_connect_keeps_the_rail(void)
{
    uint32_t writes;

    if (fresh() != 0)
        return 1;
    drive.spin_up_until = 0xFFFFFFFFu; /* never ready */

    if (plug_and_connect_phy() != 0)
        return 1;
    cable.host_activity = 1u;
    den_usb_bridge_poll(&bridge); /* ENUMERATING: transition pass only */
    CHECK_EQ(bridge.state, DEN_USB_BRIDGE_ENUMERATING);
    CHECK_EQ(bridge.rail_on, 0u);
    den_usb_bridge_poll(&bridge); /* rail on: settle starts */
    now_ms += DEN_USB_BRIDGE_RAIL_SETTLE_MS + 1u;
    den_usb_bridge_poll(&bridge); /* controller power-up */
    den_usb_bridge_poll(&bridge); /* IDENTIFY attempt 1: times out */

    CHECK_EQ(bridge.state, DEN_USB_BRIDGE_ENUMERATING);
    CHECK_EQ(bridge.active, 1u); /* USB stays up for the host */
    CHECK_EQ(bridge.msc.media_present, 0u);
    CHECK_EQ(bridge.last_err, DEN_ERR_TIMEOUT);
    CHECK_EQ(bridge.identify_tries, 1u);
    CHECK_EQ(bridge.rail_on, 1u);
    CHECK_EQ(ata_model.powered, 1u);
    CHECK_EQ(fp_i2c_register(0x1Bu), 1u);
    CHECK_EQ(cable.inits, 1u);

    cable_unplug();
    writes = fp_i2c_get()->register_writes;
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(bridge.rail_on, 0u);
    CHECK_EQ(fp_i2c_register(0x1Bu), 0u);
    CHECK(fp_i2c_get()->register_writes > writes);
    return 0;
}

static int case_charger_timeout_and_late_host(void)
{
    if (fresh() != 0)
        return 1;

    /* VBUS with no host activity: PHY up, rail off, then CHARGER_IDLE. */
    if (plug_and_connect_phy() != 0)
        return 1;
    CHECK_EQ(fp_i2c_register(0x1Bu), 0u);

    now_ms += DEN_USB_BRIDGE_CHARGER_TIMEOUT_MS + 1u;
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(bridge.state, DEN_USB_BRIDGE_CHARGER_IDLE);
    CHECK_EQ(den_usb_bridge_needs_boost(&bridge), 0u);
    CHECK_EQ(bridge.active, 0u); /* the Charging screen may show now */
    CHECK_EQ(bridge.usb_ready, 1u); /* but the PHY stayed connected */
    CHECK_EQ(cable.stops, 0u);
    CHECK_EQ(fp_i2c_register(0x1Bu), 0u);
    /* Entering charger-idle raises the 500 mA limit, which re-enables
     * battery charge on the LTC4066 pins (last write 0xc010e). */
    CHECK_EQ(fp_get()->gpiocmd, 0xc010eu);

    den_usb_bridge_poll(&bridge);
    CHECK_EQ(bridge.state, DEN_USB_BRIDGE_CHARGER_IDLE);

    /* A host arrives late on the same cable: enumeration resumes with no
     * PHY re-init. */
    if (host_appears_and_ready() != 0)
        return 1;
    CHECK_EQ(cable.inits, 1u);
    CHECK_EQ(bridge.msc.disk.base_sector_512, TEST_SHROUD);
    return 0;
}

static int case_charge_hold_withdraws_media(void)
{
    if (fresh() != 0)
        return 1;
    den_usb_bridge_set_charge_hold(&bridge, 1u);
    if (plug_and_connect_phy() != 0)
        return 1;

    bridge.usb.resets++;
    now_ms += DEN_USB_BRIDGE_CHARGER_TIMEOUT_MS + 1u;
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(bridge.active, 0u);
    CHECK_EQ(bridge.rail_on, 0u);
    CHECK_EQ(fp_get()->gpiocmd, 0xc010fu); /* configuration still pending */

    bridge.usb.configured = 1u;
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(fp_get()->gpiocmd, 0xc010eu);
    CHECK_EQ(bridge.active, 0u);
    CHECK_EQ(bridge.rail_on, 0u);
    CHECK_EQ(bridge.msc.disk.sector_count_512, 0u);

    den_usb_bridge_set_charge_hold(&bridge, 0u);
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(bridge.state, DEN_USB_BRIDGE_ENUMERATING);
    CHECK_EQ(bridge.rail_on, 0u); /* ownership still changes before ATA */

    if (fresh() != 0)
        return 1;
    den_usb_bridge_set_charge_hold(&bridge, 1u);
    if (plug_and_connect_phy() != 0)
        return 1;
    now_ms += DEN_USB_BRIDGE_CHARGER_TIMEOUT_MS + 1u;
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(bridge.state, DEN_USB_BRIDGE_CHARGER_IDLE);
    CHECK_EQ(fp_get()->gpiocmd, 0xc010eu);
    CHECK_EQ(bridge.rail_on, 0u);
    CHECK_EQ(bridge.active, 0u);
    return 0;
}

static int case_precaptured_music_window(void)
{
    /* Aligned window: exposed verbatim at 4096-byte blocks. */
    if (fresh() != 0)
        return 1;
    drive_build(0u);
    den_usb_bridge_set_music_window(&bridge, 0x10000u, 0x8000u);
    if (plug_and_connect_phy() != 0)
        return 1;
    if (host_appears_and_ready() != 0)
        return 1;
    CHECK_EQ(bridge.msc.disk.base_sector_512, 0x10000u);
    CHECK_EQ(bridge.msc.disk.sector_count_512, 0x8000u);
    CHECK_EQ(bridge.msc.block_log2, DEN_MSC_BLOCK_LOG2);

    /* Unaligned base: 512-byte blocks. */
    if (fresh() != 0)
        return 1;
    drive_build(0u);
    den_usb_bridge_set_music_window(&bridge, 0x10001u, 0x8000u);
    if (plug_and_connect_phy() != 0)
        return 1;
    if (host_appears_and_ready() != 0)
        return 1;
    CHECK_EQ(bridge.msc.disk.base_sector_512, 0x10001u);
    CHECK_EQ(bridge.msc.block_log2, DEN_MSC_SMALL_BLOCK_LOG2);

    /* A window that no longer fits the drive is ignored: the probed
     * shroud window of this (shrouded) drive is exposed instead. */
    if (fresh() != 0)
        return 1;
    den_usb_bridge_set_music_window(&bridge, TEST_SECTORS - 16u, 0x1000u);
    if (plug_and_connect_phy() != 0)
        return 1;
    if (host_appears_and_ready() != 0)
        return 1;
    CHECK_EQ(bridge.msc.disk.base_sector_512, TEST_SHROUD);
    return 0;
}

static int case_missing_core_latches_until_replug(void)
{
    if (fresh() != 0)
        return 1;
    cable.init_result = DEN_ERR_UNSUPPORTED;

    cable_plug();
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(bridge.active, 0u);
    CHECK_EQ(bridge.unsupported, 1u);
    CHECK_EQ(cable.inits, 1u);
    CHECK_EQ(fp_i2c_register(0x1Bu), 0u);

    /* While this attach lasts the dead core is not asked again (QEMU must
     * not spam ATA/init on every poll)... */
    now_ms += 5000u;
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(cable.inits, 1u);

    /* ...but VBUS falling clears the latch, so a replug retries. */
    cable_unplug();
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(bridge.unsupported, 0u);
    cable_plug();
    den_usb_bridge_poll(&bridge);
    CHECK_EQ(cable.inits, 2u);
    CHECK_EQ(bridge.unsupported, 1u);
    return 0;
}

static int case_shutdown_preserves_unflushed_session(void)
{
    if (attach() != 0 || write_one_block() != 0)
        return 1;
    drive.refuse_flush = 1u;
    CHECK_EQ(den_usb_bridge_shutdown(&bridge), DEN_ERR_STATE);
    CHECK_EQ(bridge.active, 1u);
    CHECK_EQ(bridge.rail_on, 1u);
    CHECK_EQ(bridge.wrote, 1u);
    CHECK_EQ(cable.stops, 0u);

    drive.refuse_flush = 0u;
    CHECK_EQ(den_usb_bridge_shutdown(&bridge), DEN_OK);
    CHECK_EQ(drive.flushes, 2u);
    CHECK_EQ(bridge.active, 0u);
    CHECK_EQ(bridge.rail_on, 0u);
    CHECK_EQ(cable.stops, 1u);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "shutdown waits for a successful flush",
          case_shutdown_preserves_unflushed_session },
        { "connect needs vbus", case_connect_needs_vbus },
        { "connect without a shroud", case_connect_without_shroud },
        { "connect as an HFS+ superfloppy", case_connect_superfloppy },
        { "the transition poll does not power the rail",
          case_transition_poll_does_not_power_the_rail },
        { "ep0 and configuration", case_ep0_and_configuration },
        { "bus reset reconfigures", case_bus_reset_reconfigures },
        { "high speed is 512 bytes and 32-byte aligned",
          case_high_speed_512_and_aligned },
        { "full speed is 64 bytes", case_full_speed_64 },
        { "read(10) streams a block", case_read_10 },
        { "write(10) reaches the drive", case_write_10 },
        { "eject latches for a vbus cycle, no reset", case_eject_latches_without_reset },
        { "vbus drop without a write", case_vbus_drop_without_write_does_not_reset },
        { "vbus drop after a write flushes, no reset", case_vbus_drop_after_write_flushes_without_reset },
        { "vbus is read every 20 ms", case_vbus_read_is_throttled },
        { "a slow spin-up still connects", case_slow_spin_up_connects },
        { "a failed connect keeps the rail", case_failed_connect_keeps_the_rail },
        { "charger timeout, then a late host", case_charger_timeout_and_late_host },
        { "charge hold negotiates without media or ATA", case_charge_hold_withdraws_media },
        { "a precaptured music window wins", case_precaptured_music_window },
        { "missing core latches until replug", case_missing_core_latches_until_replug }
    };

    drive_build(1u);
    return den_test_run("usb_bridge", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
