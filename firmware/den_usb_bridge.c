/* den_usb_bridge.c — see den_usb_bridge.h.
 *
 * The order below is the order of a connector: the drive's rail, the
 * controller's PHY, the drive's identity, the shroud, the LUN, the cable. The
 * teardown is the same list backwards, with the cache flush first because it is
 * the only step whose data cannot be recovered afterwards (§9.5's rule for the
 * state log, applied to the medium).
 *
 * No floating point, no divide, no allocator and no second thread: the image's
 * checks (§13.8, §13.9) refuse them, and this module needs none.
 *
 * What waits, and why it is bounded: den_msc's disk callbacks are synchronous
 * by its own contract — one 4 KiB block per call, the ATA state machine polled
 * underneath — and the connect path runs power-up and IDENTIFY once when the
 * cable appears. Every one of those is bounded by DEN_ATA_ANSWER_MS (§10.9);
 * the steady-state loop adds no wait, and §12.12's yield point is between
 * blocks. The trade is stated rather than hidden: a cable arriving may hold a
 * frame for the drive's identify time, which is the cost of the LUN existing.
 */
#include "den_usb_bridge.h"

#include <stdbool.h>
#include <stddef.h>

#include "den_board_6g.h"

/* The caller's struct arrives with whatever the stack held; there is no
 * memset in this image (-nostdlib), and a byte loop cannot be turned into a
 * libcall the linker would refuse. */
static void bridge_zero(den_usb_bridge *bridge)
{
    uint8_t *bytes = (uint8_t *)bridge;
    uint32_t i;

    for (i = 0u; i < (uint32_t)sizeof *bridge; ++i)
        bytes[i] = 0u;
}

/* Wrap-safe deadline test (§1.2): the clock is milliseconds and wraps. A
 * difference in the top half of the range is "not yet", in the bottom half
 * "now". */
static bool bridge_deadline_reached(uint32_t now, uint32_t deadline)
{
    return (uint32_t)(now - deadline) < 0x80000000u;
}

/* --- the ATA port --------------------------------------------------------
 *
 * den_ata speaks the task file as bytes; den_ata_6g owns the 16-bit latch and
 * the READY handshake. The adapter is two casts and no policy, which is what
 * the layer boundary between them is for (§12.2).
 */

static uint8_t bridge_port_in8(void *context, enum den_ata_reg reg)
{
    return den_ata_6g_in8(context, (uint8_t)reg);
}

static void bridge_port_out8(void *context, enum den_ata_reg reg, uint8_t value)
{
    den_ata_6g_out8(context, (uint8_t)reg, value);
}

static void bridge_port_settle(void *context)
{
    den_ata_6g_settle(context);
}

/* --- the disk den_msc sees -----------------------------------------------
 *
 * The window is the music volume: the shroud's end to the end of the drive, in
 * 512-byte sectors. `read_only` is false because this is the connected path
 * §7.8 describes, where the companion installs an image; §8.6's read-only
 * service LUN is a different mount of the same disk and not this module.
 */

static bool bridge_disk_read(void *context, uint64_t sector, uint32_t count,
                             void *buffer)
{
    den_usb_bridge *b = (den_usb_bridge *)context;

    if ((b == NULL) || (buffer == NULL) || (count == 0u))
        return false;
    den_ata_6g_latch_clear(&b->ata_dev);
    if (den_ata_read(&b->ata, &b->ident, (den_lba_t)sector, count, buffer)
        != DEN_ATA_OK)
        return false;
    return b->ata_dev.port_timeout == 0u;
}

static bool bridge_disk_write(void *context, uint64_t sector, uint32_t count,
                              const void *buffer)
{
    den_usb_bridge *b = (den_usb_bridge *)context;
    struct den_ata_request request;
    den_ata_status status;

    if ((b == NULL) || (buffer == NULL) || (count == 0u))
        return false;

    /* Set before the first byte: a write that fails halfway has still changed
     * the medium, and the next boot must not trust what it remembers. */
    b->wrote = 1u;

    den_ata_6g_latch_clear(&b->ata_dev);
    status = den_ata_begin_write(&request, &b->ata, &b->ident,
                                 (den_lba_t)sector, count, buffer);
    if (status != DEN_ATA_OK)
        return false;
    for (;;) {
        status = den_ata_poll(&request, &b->ata);
        if (status != DEN_ATA_BUSY)
            return (status == DEN_ATA_OK) && (b->ata_dev.port_timeout == 0u);
    }
}

static bool bridge_disk_flush(void *context)
{
    den_usb_bridge *b = (den_usb_bridge *)context;
    struct den_ata_request request;
    den_ata_status status;

    if (b == NULL)
        return false;
    den_ata_6g_latch_clear(&b->ata_dev);
    status = den_ata_begin_flush(&request, &b->ata, &b->ident);
    if (status != DEN_ATA_OK)
        return false;
    for (;;) {
        status = den_ata_poll(&request, &b->ata);
        if (status != DEN_ATA_BUSY)
            return (status == DEN_ATA_OK) && (b->ata_dev.port_timeout == 0u);
    }
}

static void bridge_disk_eject(void *context)
{
    den_usb_bridge *b = (den_usb_bridge *)context;

    if (b != NULL)
        b->ejected = 1u;
}

/* --- the USB transport den_msc sees --------------------------------------
 *
 * den_msc names endpoints as USB addresses (0x81 in, 0x02 out); den_usb names
 * them as an index and a direction (EP1 IN, EP2 OUT). The mapping is the one
 * the descriptors promise.
 */

static uint8_t bridge_endpoint_number(uint8_t endpoint)
{
    return (endpoint == DEN_MSC_EP_IN) ? 1u : 2u;
}

static uint8_t bridge_endpoint_direction(uint8_t endpoint)
{
    return (endpoint == DEN_MSC_EP_IN) ? DEN_USB_DIR_IN : DEN_USB_DIR_OUT;
}

static bool bridge_ep0_tx(void *context, const uint8_t *data, uint16_t length)
{
    den_usb_bridge *b = (den_usb_bridge *)context;
    uint32_t count = (uint32_t)length;
    uint32_t i;

    if ((b == NULL) || (data == NULL) || (count > DEN_USB_EP0_MAX_PACKET))
        return false;
    for (i = 0u; i < count; ++i)
        b->ep0_bounce[i] = data[i];
    return b->ops.ep0_send(&b->usb, b->ep0_bounce, count) == DEN_OK;
}

static void bridge_ep0_ack(void *context)
{
    den_usb_bridge *b = (den_usb_bridge *)context;

    if (b == NULL)
        return;
    /* SET_CONFIGURATION reaches den_msc through den_usb's `configured`
     * callback, after den_usb has already armed the status stage. den_msc's
     * answer includes an ack, so it is swallowed here: one status stage, not
     * two re-arms of the same endpoint. */
    if (b->configuring != 0u)
        return;
    (void)b->ops.ep0_ack(&b->usb);
}

static void bridge_ep0_stall(void *context)
{
    den_usb_bridge *b = (den_usb_bridge *)context;

    if (b != NULL)
        (void)b->ops.ep0_stall(&b->usb);
}

static void bridge_set_address(void *context, uint8_t address)
{
    den_usb_bridge *b = (den_usb_bridge *)context;

    if (b != NULL)
        (void)b->ops.set_address(&b->usb, address);
}

static void bridge_config_eps(void *context, bool configured)
{
    den_usb_bridge *b = (den_usb_bridge *)context;

    if (b == NULL)
        return;
    if (!configured)
        return; /* den_usb's own unconfigure path already dropped the endpoints */
    (void)b->ops.ep_enable_bulk(&b->usb, 1u, DEN_USB_DIR_IN);
    (void)b->ops.ep_enable_bulk(&b->usb, 2u, DEN_USB_DIR_OUT);
}

static bool bridge_bulk_tx(void *context, const uint8_t *data, uint32_t length)
{
    den_usb_bridge *b = (den_usb_bridge *)context;
    uint32_t i;

    if ((b == NULL) || (data == NULL) || (length == 0u)
        || (length > DEN_MSC_BLOCK_BYTES))
        return false;
    /* The core cleans and reads this buffer with its DMA, so it must be the
     * struct's 32-byte-aligned copy, not den_msc's word-aligned staging
     * block. */
    for (i = 0u; i < length; ++i)
        b->bulk_tx_buf[i] = data[i];
    b->tx_src = b->bulk_tx_buf;
    return b->ops.bulk_tx(&b->usb, 1u, b->bulk_tx_buf, length) == DEN_OK;
}

static bool bridge_bulk_rx(void *context, uint8_t *data, uint32_t length)
{
    den_usb_bridge *b = (den_usb_bridge *)context;
    uint32_t mps;
    uint32_t dma_len;

    if ((b == NULL) || (data == NULL) || (length == 0u)
        || (length > DEN_MSC_BLOCK_BYTES))
        return false;

    /* The core writes whole packets, so the DMA length is the transfer rounded
     * up to the negotiated maximum packet size. The bounce buffer is one USB
     * block, which is a multiple of both 64 and 512 — the cap is therefore a
     * statement, not a second rounding. */
    mps = den_usb_bulk_max_packet(&b->usb);
    if ((mps == 0u) || ((mps & (mps - 1u)) != 0u))
        return false;
    dma_len = (length + (mps - 1u)) & ~(mps - 1u);
    if (dma_len > DEN_MSC_BLOCK_BYTES)
        dma_len = DEN_MSC_BLOCK_BYTES;

    b->rx_dst = data;
    b->rx_len = length;
    if (b->ops.bulk_rx(&b->usb, 2u, b->bulk_rx_buf, dma_len) != DEN_OK) {
        b->rx_dst = NULL;
        b->rx_len = 0u;
        return false;
    }
    return true;
}

static void bridge_bulk_stall(void *context, uint8_t endpoint, bool stalled)
{
    den_usb_bridge *b = (den_usb_bridge *)context;

    if (b == NULL)
        return;
    (void)b->ops.bulk_stall(&b->usb, bridge_endpoint_number(endpoint),
                            bridge_endpoint_direction(endpoint),
                            (uint8_t)(stalled ? 1u : 0u));
}

/* --- den_usb's five notifications ---------------------------------------- */

static void bridge_usb_setup(void *context, const den_usb_setup *setup,
                             const void *data, uint32_t length)
{
    den_usb_bridge *b = (den_usb_bridge *)context;
    uint8_t raw[8];

    (void)data;
    (void)length;
    if ((b == NULL) || (setup == NULL))
        return;
    /* den_msc wants the eight bytes in the order they arrived, and the struct's
     * two 16-bit fields are the host's little-endian by the controller's own
     * definition. Spelled out rather than cast, so the byte order is visible. */
    raw[0] = setup->bmRequestType;
    raw[1] = setup->bRequest;
    raw[2] = (uint8_t)(setup->wValue & 0xFFu);
    raw[3] = (uint8_t)(setup->wValue >> 8);
    raw[4] = (uint8_t)(setup->wIndex & 0xFFu);
    raw[5] = (uint8_t)(setup->wIndex >> 8);
    raw[6] = (uint8_t)(setup->wLength & 0xFFu);
    raw[7] = (uint8_t)(setup->wLength >> 8);
    /* The speed can be observed here before the host asks for a descriptor,
     * which is the first answer whose packet size depends on it. */
    den_msc_set_speed(&b->msc, b->usb.high_speed != 0u);
    (void)den_msc_handle_setup(&b->msc, raw);
}

static void bridge_usb_bulk_out(void *context, uint8_t ep, const void *data,
                                uint32_t length)
{
    den_usb_bridge *b = (den_usb_bridge *)context;
    const uint8_t *source = (const uint8_t *)data;
    uint8_t *target;
    uint32_t i;

    (void)ep;
    if ((b == NULL) || (data == NULL))
        return;
    target = b->rx_dst;
    if (target == NULL)
        return;
    /* The controller's completion hands out the uncached alias, because the
     * DMA wrote physical memory and the cache may still remember the old
     * bytes. Reading through the alias and writing the cached buffer is the
     * invalidate this platform's mapping lets us skip (§12.4). */
    if (length > b->rx_len)
        length = b->rx_len;
    for (i = 0u; i < length; ++i)
        target[i] = source[i];
    b->rx_dst = NULL;
    b->rx_len = 0u;
    den_msc_rx_done(&b->msc, length);
}

static void bridge_usb_bulk_in(void *context, uint8_t ep, uint32_t length)
{
    den_usb_bridge *b = (den_usb_bridge *)context;

    (void)ep;
    if (b == NULL)
        return;
    b->tx_src = NULL;
    den_msc_tx_done(&b->msc, length);
}

/* den_usb answers SET_CONFIGURATION itself, so den_msc never sees the packet
 * it is written around. Hand it the request it would have received;
 * `configuring` keeps its ack from arming a second status stage, because
 * den_usb has already armed one. A value above 1 is a host den_usb accepted by
 * masking and den_msc's own rule refuses, so it is not passed on. */
static void bridge_configure_msc(den_usb_bridge *b, uint8_t configuration)
{
    uint8_t setup[8];

    if (configuration > 1u)
        return;
    setup[0] = 0x00u;
    setup[1] = 0x09u; /* SET_CONFIGURATION, host to device */
    setup[2] = configuration;
    setup[3] = 0x00u;
    setup[4] = 0x00u;
    setup[5] = 0x00u;
    setup[6] = 0x00u;
    setup[7] = 0x00u;
    /* SET_CONFIGURATION is the last moment the speed is known before the first
     * bulk transfer; den_msc's descriptor and the core's packets must agree. */
    den_msc_set_speed(&b->msc, b->usb.high_speed != 0u);
    b->configuring = 1u;
    (void)den_msc_handle_setup(&b->msc, setup);
    b->configuring = 0u;
}

static void bridge_usb_bus_reset(void *context)
{
    den_usb_bridge *b = (den_usb_bridge *)context;

    if (b == NULL)
        return;
    /* den_usb has reset its endpoints and cleared its configuration; tell the
     * service the same fact in the one vocabulary it exposes. The service's
     * own reset is part of that answer; config_eps(false) has nothing to undo,
     * because the controller's reset already dropped the endpoints. */
    den_msc_set_speed(&b->msc, false);
    bridge_configure_msc(b, 0u);
}

static void bridge_usb_configured(void *context, uint8_t configuration)
{
    den_usb_bridge *b = (den_usb_bridge *)context;

    if (b != NULL)
        bridge_configure_msc(b, configuration);
}

static const den_usb_callbacks bridge_callbacks = {
    bridge_usb_setup,
    bridge_usb_bulk_out,
    bridge_usb_bulk_in,
    bridge_usb_bus_reset,
    bridge_usb_configured
};

/* --- the connect and the teardown ---------------------------------------- */

/* The drive's status vocabulary, narrowed to the program's (§12.15). */
static den_err bridge_ata_error(den_ata_status status)
{
    switch (status) {
    case DEN_ATA_TIMEOUT:
        return DEN_ERR_TIMEOUT;
    case DEN_ATA_PARAM:
        return DEN_ERR_ARGUMENT;
    case DEN_ATA_NO_DRIVE:
    case DEN_ATA_UNSUPPORTED:
        return DEN_ERR_UNSUPPORTED;
    case DEN_ATA_OK:
    case DEN_ATA_IO:
    case DEN_ATA_BUSY:
    default:
        return DEN_ERR_STATE;
    }
}

static void bridge_rail_off(den_usb_bridge *b)
{
    if (b->usb_ready != 0u) {
        (void)b->ops.stop(&b->usb);
        b->usb_ready = 0u;
    }
    (void)den_board_6g_ata_power(b->pmu, 0u);
    b->rail_on = 0u;
}

/* A connect that did not finish. The limit goes back to §10.9's answer budget
 * before returning, so the steady-state MSC callbacks keep their two seconds.
 *
 * The rail is the point of this function. A spun-down 6G can take longer than
 * one retry to answer IDENTIFY, and cutting AUTOLDO restarts that wait from
 * zero: the old path power-cycled the drive every 1 s and never connected.
 * While the cable is attached the drive stays powered across retries. Only a
 * cable that has left, or a core that will never be there, removes the rail. */
static den_err bridge_fail(den_usb_bridge *b, den_err err)
{
    b->last_err = err;
    b->ata.limit_ms = DEN_ATA_ANSWER_MS;
    if (b->usb_ready != 0u) {
        (void)b->ops.stop(&b->usb);
        b->usb_ready = 0u;
    }
    if ((b->vbus == 0u) || (err == DEN_ERR_UNSUPPORTED) || (b->unsupported != 0u))
        bridge_rail_off(b);
    return err;
}

/* The shroud: Apple's Disk Mode hides the firmware area, so LBA 0 of the LUN is
 * the sector after the first partition. `den_msc` owns the recognition; this
 * only gives it a disk whose read is the bridge's. */
static uint64_t bridge_shrouded_base(den_usb_bridge *b)
{
    struct den_msc_disk probe;

    probe.sector_count_512 = 0u;
    probe.base_sector_512 = 0u;
    probe.read_only = true;
    probe.read_512 = bridge_disk_read;
    probe.write_512 = NULL;
    probe.flush = NULL;
    probe.on_eject = NULL;
    probe.context = b;
    return den_msc_detect_shrouded_base(&probe);
}

static den_err bridge_start(den_usb_bridge *b)
{
    struct den_msc_disk disk;
    struct den_msc_usb transport;
    den_ata_status status;
    uint64_t base;
    den_err err;

    err = den_board_6g_ata_power(b->pmu, 1u);
    if (err != DEN_OK)
        return bridge_fail(b, err);
    b->rail_on = 1u;

    /* The one-time connect gets the drive's spin-up budget, not §10.9's answer
     * budget. It is restored by bridge_fail or at the end of a successful
     * start, so no MSC callback inherits it. */
    b->ata.limit_ms = DEN_USB_BRIDGE_CONNECT_MS;

    err = den_ata_6g_power_up(&b->ata_dev, b->clock_ms, b->clock_ctx);
    if (err != DEN_OK)
        return bridge_fail(b, err);

    status = den_ata_identify(&b->ata, &b->ident);
    if (b->ata_dev.port_timeout != 0u)
        return bridge_fail(b, DEN_ERR_TIMEOUT);
    if (status != DEN_ATA_OK)
        return bridge_fail(b, bridge_ata_error(status));

    /* The shroud probe reads the MBR through den_ata_read, so it is part of
     * the same one-time connect and runs under the same budget. */
    base = bridge_shrouded_base(b);
    /* A shroud that does not fit the drive it was read from is not a window:
     * expose the whole disk rather than a negative length. */
    if (base >= b->ident.sectors)
        base = 0u;

    b->ata.limit_ms = DEN_ATA_ANSWER_MS;

    disk.sector_count_512 = b->ident.sectors - base;
    disk.base_sector_512 = base;
    disk.read_only = false;
    disk.read_512 = bridge_disk_read;
    disk.write_512 = bridge_disk_write;
    disk.flush = bridge_disk_flush;
    disk.on_eject = bridge_disk_eject;
    disk.context = b;

    transport.context = b;
    transport.ep0_tx = bridge_ep0_tx;
    transport.ep0_stall = bridge_ep0_stall;
    transport.ep0_ack = bridge_ep0_ack;
    transport.set_address = bridge_set_address;
    transport.config_eps = bridge_config_eps;
    transport.bulk_tx = bridge_bulk_tx;
    transport.bulk_rx = bridge_bulk_rx;
    transport.bulk_stall = bridge_bulk_stall;

    err = den_msc_init(&b->msc, &transport, &disk);
    if (err != DEN_OK)
        return bridge_fail(b, err);
    /* The controller's packets are 64 bytes; the descriptor must say so. */
    den_msc_set_speed(&b->msc, false);

    err = b->ops.init(&b->usb, &bridge_callbacks, b);
    if (err != DEN_OK) {
        /* A core that is not there will not be there on the next pass either:
         * QEMU's S5L8702 model leaves GHWCFG2 zero and den_usb refuses before
         * touching the PHY. Remember it instead of powering the drive up once
         * a second forever. */
        if (err == DEN_ERR_UNSUPPORTED)
            b->unsupported = 1u;
        return bridge_fail(b, err);
    }

    b->last_err = DEN_OK;
    b->usb_ready = 1u;
    b->active = 1u;
    b->ejected = 0u;
    b->wrote = 0u;
    b->rx_dst = NULL;
    b->rx_len = 0u;
    b->tx_src = NULL;
    return DEN_OK;
}

/* `restart` is the answer to "may the next boot trust the volume as it is?".
 * The flush comes first because it is the only step whose data cannot be
 * recovered afterwards. */
static void bridge_stop(den_usb_bridge *b, uint8_t restart)
{
    struct den_ata_request request;

    if (den_ata_begin_flush(&request, &b->ata, &b->ident) == DEN_ATA_OK) {
        while (den_ata_poll(&request, &b->ata) == DEN_ATA_BUSY) {
        }
    }
    bridge_rail_off(b);

    b->active = 0u;
    b->ejected = 0u;
    b->wrote = 0u;
    b->rx_dst = NULL;
    b->rx_len = 0u;
    b->tx_src = NULL;
    if (restart != 0u)
        b->should_reset = 1u;
    b->next_try_ms = b->clock_ms(b->clock_ctx) + DEN_USB_BRIDGE_RETRY_MS;
}

/* --- the public surface -------------------------------------------------- */

den_err den_usb_bridge_init(den_usb_bridge *bridge, den_pmu *pmu,
                            uint32_t (*clock_ms)(void *), void *clock_ctx)
{
    if ((bridge == NULL) || (pmu == NULL) || (clock_ms == NULL))
        return DEN_ERR_ARGUMENT;

    bridge_zero(bridge);
    bridge->pmu = pmu;
    bridge->clock_ms = clock_ms;
    bridge->clock_ctx = clock_ctx;
    bridge->ops.init = den_usb_init;
    bridge->ops.stop = den_usb_stop;
    bridge->ops.poll = den_usb_poll;
    bridge->ops.ep0_send = den_usb_ep0_send;
    bridge->ops.ep0_ack = den_usb_ep0_ack;
    bridge->ops.ep0_stall = den_usb_ep0_stall;
    bridge->ops.set_address = den_usb_set_address;
    bridge->ops.ep_enable_bulk = den_usb_ep_enable_bulk;
    bridge->ops.bulk_tx = den_usb_bulk_tx;
    bridge->ops.bulk_rx = den_usb_bulk_rx;
    bridge->ops.bulk_stall = den_usb_bulk_stall;

    bridge->ata.port.context = &bridge->ata_dev;
    bridge->ata.port.in8 = bridge_port_in8;
    bridge->ata.port.out8 = bridge_port_out8;
    bridge->ata.port.settle = bridge_port_settle;
    bridge->ata.clock = clock_ms;
    bridge->ata.clock_context = clock_ctx;
    bridge->ata.limit_ms = DEN_ATA_ANSWER_MS;

    den_msc_set_speed(&bridge->msc, false);

    /* The first connect is immediate: the deadline is one retry in the past,
     * and the subtraction stays right across a clock wrap (§1.2). */
    bridge->next_try_ms = clock_ms(clock_ctx) - DEN_USB_BRIDGE_RETRY_MS;
    return DEN_OK;
}

static void bridge_sample_vbus(den_usb_bridge *b, uint32_t now)
{
    uint8_t connected = 0u;

    if ((b->vbus_seen != 0u)
        && ((uint32_t)(now - b->last_vbus_ms) < DEN_USB_BRIDGE_VBUS_MS))
        return;
    b->vbus_seen = 1u;
    b->last_vbus_ms = now;
    /* A refused I2C read is not a cable leaving: keep the last sample and ask
     * again on the next pass inside the throttle. */
    if (den_board_6g_usb_vbus(b->pmu, &connected) == DEN_OK)
        b->vbus = connected;
}

void den_usb_bridge_poll(den_usb_bridge *bridge)
{
    den_usb_bridge *b = bridge;
    uint32_t now;

    if ((b == NULL) || (b->clock_ms == NULL) || (b->pmu == NULL))
        return;
    now = b->clock_ms(b->clock_ctx);

    bridge_sample_vbus(b, now);

    if (b->active == 0u) {
        if (b->vbus == 0u) {
            /* A failed connect keeps the rail up while the cable is attached;
             * the pass that first sees the cable gone is the one that removes
             * it. bridge_rail_off is idempotent, so the common unplugged case
             * costs one branch and no I2C write. */
            if (b->rail_on != 0u)
                bridge_rail_off(b);
            return;
        }
        if (b->unsupported != 0u)
            return;
        if (!bridge_deadline_reached(now, b->next_try_ms))
            return;
        if (bridge_start(b) != DEN_OK) {
            b->next_try_ms = now + DEN_USB_BRIDGE_RETRY_MS;
            return;
        }
        /* Attach is enumeration: the host has not sent a command yet. */
        return;
    }

    b->ops.poll(&b->usb);

    /* A cable that left is gone now: the host cannot need an answer. An eject
     * is different — the host is still there and is owed the CSW — so it waits
     * until den_msc has nothing in flight. */
    if (b->vbus == 0u) {
        bridge_stop(b, (uint8_t)(b->wrote != 0u ? 1u : 0u));
        return;
    }
    if ((b->ejected != 0u) && den_msc_idle(&b->msc)) {
        bridge_stop(b, 1u);
        return;
    }
    (void)den_msc_poll(&b->msc);
}

void den_usb_bridge_shutdown(den_usb_bridge *bridge)
{
    if ((bridge == NULL) || (bridge->clock_ms == NULL))
        return;
    if (bridge->active != 0u)
        bridge_stop(bridge, 0u);
}
