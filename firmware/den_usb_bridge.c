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
#include "den_storage.h"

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
    if (b->rail_on != 0u)
    {
        (void)den_board_6g_ata_power(b->pmu, 0u);
        b->rail_on = 0u;
    }
}

/* An HFS+ volume header answers at this sector: 'H+', version 4, the pair
 * den_storage's music validator asks for. */
static uint8_t bridge_hfs_header_at(den_usb_bridge *b, uint64_t sector)
{
    uint8_t header[DEN_MSC_SECTOR_BYTES];

    if (!bridge_disk_read(b, sector, 1u, header))
        return 0u;
    return (uint8_t)(((header[0] == 0x48u) && (header[1] == 0x2Bu)
                      && (header[2] == 0u) && (header[3] == 4u))
                         ? 1u
                         : 0u);
}

/* A candidate music window (512-byte sectors) validates when a header
 * answers at its primary (+1024) or alternate (1024 from its end) spot. */
static uint8_t bridge_music_valid_sectors(den_usb_bridge *b, uint64_t base,
                                          uint64_t count)
{
    if (count < 3u)
        return 0u;
    if (bridge_hfs_header_at(b, base + 2u) != 0u)
        return 1u;
    return bridge_hfs_header_at(b, base + count - 2u);
}

/* den_storage_probe_io's music validator, in bytes, over the bridge's ATA. */
static int bridge_music_valid_bytes(void *context, uint64_t base_bytes,
                                    uint64_t length_bytes)
{
    den_usb_bridge *b = (den_usb_bridge *)context;

    if ((b == NULL) || (length_bytes < (3u * DEN_MSC_SECTOR_BYTES)))
        return 0;
    return (bridge_music_valid_sectors(
                b, base_bytes >> DEN_MSC_SECTOR_LOG2,
                length_bytes >> DEN_MSC_SECTOR_LOG2)
            != 0u)
               ? 1
               : 0;
}

static int bridge_read_sector_ctx(void *context, uint64_t sector, uint8_t *out)
{
    den_usb_bridge *b = (den_usb_bridge *)context;

    if ((b == NULL) || (out == NULL))
        return 0;
    return bridge_disk_read(b, sector, 1u, out) ? 1 : 0;
}

/* Flush the drive's cache when there is a drive to flush. Returns 1 when
 * the medium is flushed (or nothing was owed), 0 when the flush refused. */
static uint8_t bridge_flush_media(den_usb_bridge *b)
{
    if ((b->rail_on == 0u) || (b->ident_ready == 0u))
        return 1u;
    return bridge_disk_flush(b) ? 1u : 0u;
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

/* Probe for a validated music window on the identified drive, reusing the
 * storage lane's own discovery (den_storage_probe_mbr and its nested/GPT
 * helpers — one implementation, §3.1.2) over a scratch storage whose only
 * fact is the sector count. Falls back to a validated shroud boundary,
 * then to a raw HFS+ superfloppy at sector 0. Returns 1 when found. */
static uint8_t bridge_probe_window(den_usb_bridge *b, uint64_t *base_out,
                                   uint64_t *count_out)
{
    uint8_t mbr[DEN_MSC_SECTOR_BYTES];

    if (bridge_disk_read(b, 0u, 1u, mbr) && (mbr[510] == 0x55u)
        && (mbr[511] == 0xAAu))
    {
        den_storage scratch;
        den_storage_probe_io probe;
        uint8_t *scratch_bytes = (uint8_t *)&scratch;
        uint32_t i;
        uint64_t shroud;

        for (i = 0u; i < (uint32_t)sizeof scratch; ++i)
            scratch_bytes[i] = 0u;
        scratch.ident.sectors = b->ident.sectors;
        probe.context = b;
        probe.state_valid = NULL;
        probe.music_valid = bridge_music_valid_bytes;

        if ((den_storage_probe_mbr(&scratch, mbr, &probe) != 0)
            && (scratch.have_music != 0u))
        {
            *base_out = scratch.music_base >> DEN_MSC_SECTOR_LOG2;
            *count_out = scratch.music_length >> DEN_MSC_SECTOR_LOG2;
            return 1u;
        }
        if ((den_storage_probe_nested_mbr(&scratch, mbr, &probe,
                                          bridge_read_sector_ctx, b)
             != 0)
            && (scratch.have_music != 0u))
        {
            *base_out = scratch.music_base >> DEN_MSC_SECTOR_LOG2;
            *count_out = scratch.music_length >> DEN_MSC_SECTOR_LOG2;
            return 1u;
        }
        if ((den_storage_probe_gpt(&scratch, mbr, &probe,
                                   bridge_read_sector_ctx, b)
             != 0)
            && (scratch.have_music != 0u))
        {
            *base_out = scratch.music_base >> DEN_MSC_SECTOR_LOG2;
            *count_out = scratch.music_length >> DEN_MSC_SECTOR_LOG2;
            return 1u;
        }
        shroud = bridge_shrouded_base(b);
        if ((shroud != 0u) && (shroud < b->ident.sectors)
            && (bridge_music_valid_sectors(b, shroud,
                                           b->ident.sectors - shroud)
                != 0u))
        {
            *base_out = shroud;
            *count_out = b->ident.sectors - shroud;
            return 1u;
        }
    }
    if (bridge_music_valid_sectors(b, 0u, b->ident.sectors) != 0u)
    {
        *base_out = 0u;
        *count_out = b->ident.sectors;
        return 1u;
    }
    return 0u;
}

/* Choose the LUN window: a pre-captured music window that still fits,
 * else a probed validated one (4096-byte blocks when both edges are
 * 8-sector aligned). *validated_out says whether any validated music
 * window was proven at all: with none, the caller must refuse the
 * medium rather than fall back to the whole disk writable (§9.4,
 * §16.8 — the boot/state area is never presented over USB MSC). */
static void bridge_pick_window(den_usb_bridge *b, uint64_t *base_out,
                               uint64_t *count_out, uint32_t *block_out,
                               uint8_t *validated_out)
{
    uint64_t sectors = b->ident.sectors;
    uint8_t have = 0u;

    if ((b->have_music_window != 0u) && (b->music_count_sec != 0u)
        && (b->music_base_sec <= sectors)
        && (b->music_count_sec <= (sectors - b->music_base_sec)))
    {
        *base_out = b->music_base_sec;
        *count_out = b->music_count_sec;
        have = 1u;
    }
    else if (bridge_probe_window(b, base_out, count_out) != 0u)
    {
        have = 1u;
    }
    else
    {
        *base_out = 0u;
        *count_out = sectors;
    }

    if (validated_out != NULL)
        *validated_out = have;
    if (have == 0u)
        *block_out = DEN_MSC_SECTOR_BYTES;
    else
        *block_out = (uint32_t)((((*base_out) & 7u) == 0u)
                                        && (((*count_out) & 7u) == 0u)
                                    ? DEN_MSC_BLOCK_BYTES
                                    : DEN_MSC_SECTOR_BYTES);
}

/* Expose the picked window and present the medium. A setter refusal
 * (outside the LBA48 ceiling) keeps the medium withdrawn and retries the
 * identify step throttled rather than presenting a broken window. */
static void bridge_expose_window(den_usb_bridge *b)
{
    uint64_t base = 0u;
    uint64_t count = 0u;
    uint32_t block = DEN_MSC_SECTOR_BYTES;
    uint8_t validated = 0u;

    bridge_pick_window(b, &base, &count, &block, &validated);
    if (validated == 0u)
    {
        /* No validated music window could be proven: never fall back
         * to sectors 0..sectors writable. Refuse the medium exactly
         * like a setter refusal and retry IDENTIFY throttled. */
        b->last_err = DEN_ERR_STATE;
        den_msc_set_media_present(&b->msc, false);
        b->ata_step = DEN_USB_BRIDGE_ATA_IDENTIFY;
        b->next_try_ms = b->clock_ms(b->clock_ctx) + DEN_USB_BRIDGE_RETRY_MS;
        return;
    }
    if (b->ident.serial[0] != '\0')
        (void)den_msc_set_serial(&b->msc, b->ident.serial);
    if ((den_msc_set_disk_window(&b->msc, base, count) != DEN_OK)
        || (den_msc_set_block_bytes(&b->msc, block) != DEN_OK))
    {
        b->last_err = DEN_ERR_STATE;
        den_msc_set_media_present(&b->msc, false);
        b->ata_step = DEN_USB_BRIDGE_ATA_IDENTIFY;
        b->next_try_ms = b->clock_ms(b->clock_ctx) + DEN_USB_BRIDGE_RETRY_MS;
        return;
    }
    den_msc_set_media_present(&b->msc, true);
    b->state = DEN_USB_BRIDGE_READY;
    b->ata_step = DEN_USB_BRIDGE_ATA_NONE;
    b->last_err = DEN_OK;
    b->ejected = 0u;
    b->wrote = 0u;
}

/* One sliced step of the ATA bring-up. Runs only from ENUMERATING, with
 * ops.poll and den_msc_poll already serviced this pass, so the host keeps
 * its descriptors and commands answered while the drive wakes. */
static void bridge_enum_step(den_usb_bridge *b, uint32_t now)
{
    den_err err;
    den_ata_status status;

    if (b->ata_step == DEN_USB_BRIDGE_ATA_RAIL_SETTLE)
    {
        if (b->rail_on == 0u)
        {
            err = den_board_6g_ata_power(b->pmu, 1u);
            if (err != DEN_OK)
            {
                b->last_err = err;
                b->next_try_ms =
                    b->clock_ms(b->clock_ctx) + DEN_USB_BRIDGE_RETRY_MS;
                return;
            }
            b->rail_on = 1u;
            b->rail_on_ms = now;
        }
        if ((uint32_t)(now - b->rail_on_ms) < DEN_USB_BRIDGE_RAIL_SETTLE_MS)
            return;
        b->ata_step = DEN_USB_BRIDGE_ATA_POWER_UP;
        b->next_try_ms = now;
    }

    if (b->ata_step == DEN_USB_BRIDGE_ATA_POWER_UP)
    {
        if (!bridge_deadline_reached(now, b->next_try_ms))
            return;
        /* The one-time connect budget (§10.9's answer budget would refuse
         * a spun-down 6G); restored when IDENTIFY answers, so no MSC
         * callback inherits it. */
        b->ata.limit_ms = DEN_USB_BRIDGE_CONNECT_MS;
        err = den_ata_6g_power_up(&b->ata_dev, b->clock_ms, b->clock_ctx);
        if (err != DEN_OK)
        {
            b->ata.limit_ms = DEN_ATA_ANSWER_MS;
            b->last_err = err;
            b->next_try_ms =
                b->clock_ms(b->clock_ctx) + DEN_USB_BRIDGE_RETRY_MS;
            return;
        }
        b->ata_powered_up = 1u;
        b->identify_tries = 0u;
        b->ata_step = DEN_USB_BRIDGE_ATA_IDENTIFY;
        b->next_try_ms = now;
        return; /* IDENTIFY on a later pass: the slice is the point */
    }

    if (b->ata_step == DEN_USB_BRIDGE_ATA_IDENTIFY)
    {
        if (!bridge_deadline_reached(now, b->next_try_ms))
            return;
        b->ata.limit_ms = DEN_USB_BRIDGE_CONNECT_MS;
        status = den_ata_identify(&b->ata, &b->ident);
        if ((b->ata_dev.port_timeout != 0u) || (status != DEN_ATA_OK)
            || (b->ident.sectors == 0u) || (b->ident.sector_bytes != 512u))
        {
            den_err ferr;

            if ((b->ata_dev.port_timeout != 0u)
                || (status == DEN_ATA_TIMEOUT))
                ferr = DEN_ERR_TIMEOUT;
            else if ((b->ident.sectors == 0u)
                     || (b->ident.sector_bytes != 512u))
                ferr = DEN_ERR_STATE;
            else
                ferr = bridge_ata_error(status);
            b->last_err = ferr;
            /* The controller is not re-reset between IDENTIFY tries: a
             * slow spin-up answers on a later try with the same power-up.
             * Only three failures buy a fresh power-up. */
            b->identify_tries++;
            if (b->identify_tries >= 3u)
            {
                b->ata_powered_up = 0u;
                b->ata_step = DEN_USB_BRIDGE_ATA_POWER_UP;
                b->identify_tries = 0u;
                b->ata.limit_ms = DEN_ATA_ANSWER_MS;
            }
            b->next_try_ms =
                b->clock_ms(b->clock_ctx) + DEN_USB_BRIDGE_RETRY_MS;
            return;
        }
        b->ident_ready = 1u;
        b->ata.limit_ms = DEN_ATA_ANSWER_MS;
        bridge_expose_window(b);
    }
}

/* Bind den_msc to a zero-sector, media-absent disk: the LUN a host sees
 * while the PHY connects and the ATA side is still asleep. */
static den_err bridge_msc_bind_zero(den_usb_bridge *b)
{
    struct den_msc_disk disk;
    struct den_msc_usb transport;
    den_err err;

    disk.sector_count_512 = 0u;
    disk.base_sector_512 = 0u;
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
        return err;
    b->msc_ready = 1u;
    den_msc_set_media_present(&b->msc, false);
    b->last_high_speed = b->usb.high_speed;
    den_msc_set_speed(&b->msc, b->usb.high_speed != 0u);
    return DEN_OK;
}

/* PHY first: bind the absent-medium LUN, take the 100 mA limit, then
 * soft-connect the core — all before the ATA rail is touched. */
static den_err bridge_phy_start(den_usb_bridge *b, uint32_t now)
{
    den_err err;

    err = bridge_msc_bind_zero(b);
    if (err != DEN_OK)
    {
        b->last_err = err;
        b->next_try_ms =
            b->clock_ms(b->clock_ctx) + DEN_USB_BRIDGE_PHY_RETRY_MS;
        return err;
    }
    den_board_6g_usb_power(0u, 0u);
    err = b->ops.init(&b->usb, &bridge_callbacks, b);
    if (err != DEN_OK)
    {
        b->last_err = err;
        /* A core that is not there (QEMU's GHWCFG2 reads zero) latches for
         * this attach only — cleared when VBUS falls, so a replug retries
         * while a dead core is not asked on every pass. Any other refusal
         * retries from a fresh clock read taken after the attempt, so a
         * slow attempt cannot spin back-to-back. */
        if (err == DEN_ERR_UNSUPPORTED)
            b->unsupported = 1u;
        b->next_try_ms =
            b->clock_ms(b->clock_ctx) + DEN_USB_BRIDGE_PHY_RETRY_MS;
        return err;
    }
    b->usb_ready = 1u;
    /* PHY up is not a host: `active` stays 0 until a bus reset, SETUP or
     * configuration is seen, so a wall charger never takes the Sync
     * screen, stops playback or closes the library. */
    b->active = 0u;
    b->last_err = DEN_OK;
    b->snap_resets = b->usb.resets;
    b->snap_setups = b->usb.setups;
    b->host_seen = 0u;
    b->state = DEN_USB_BRIDGE_PHY_UP_NO_HOST;
    b->ata_step = DEN_USB_BRIDGE_ATA_NONE;
    b->phy_started_ms = now;
    b->ejected = 0u;
    b->wrote = 0u;
    b->rx_dst = NULL;
    b->rx_len = 0u;
    return DEN_OK;
}

/* A host has spoken: 500 mA, and the sliced ATA bring-up begins. */
static void bridge_begin_enumerating(den_usb_bridge *b, uint32_t now)
{
    b->host_seen = 1u;
    b->active = 1u;
    b->state = DEN_USB_BRIDGE_ENUMERATING;
    b->ata_step = DEN_USB_BRIDGE_ATA_RAIL_SETTLE;
    b->next_try_ms = now;
    den_board_6g_usb_power(1u, 0u);
}

/* The cable left. Flush only what was written (the flush comes first
 * because it is the only step whose data cannot be recovered afterwards);
 * should_reset latches only when that flush itself failed — a clean
 * unplug, written or not, is an ordinary stop the next boot re-reads. */
static void bridge_detach(den_usb_bridge *b)
{
    uint8_t flush_ok = 1u;

    if ((b->wrote != 0u) && (b->rail_on != 0u))
        flush_ok = bridge_flush_media(b);
    bridge_rail_off(b);
    if (flush_ok == 0u)
        b->should_reset = 1u;
    if (b->msc_ready != 0u)
        den_msc_set_media_present(&b->msc, false);

    b->active = 0u;
    b->ejected = 0u;
    b->wrote = 0u;
    b->rx_dst = NULL;
    b->rx_len = 0u;
    b->state = DEN_USB_BRIDGE_DETACHED;
    b->ata_step = DEN_USB_BRIDGE_ATA_NONE;
    b->host_seen = 0u;
    b->unsupported = 0u;
    b->ata_powered_up = 0u;
    b->ident_ready = 0u;
    b->identify_tries = 0u;
}

/* The host ejected the medium and den_msc is idle: flush, withdraw,
 * stop everything, and latch until a VBUS cycle. Deliberately no
 * should_reset — resetting here rebooted into a remount the host then
 * ejected again, forever. */
static void bridge_eject_latch(den_usb_bridge *b)
{
    (void)bridge_flush_media(b);
    if (b->msc_ready != 0u)
        den_msc_set_media_present(&b->msc, false);
    bridge_rail_off(b);

    b->active = 0u;
    b->ejected = 0u;
    b->wrote = 0u;
    b->rx_dst = NULL;
    b->rx_len = 0u;
    b->state = DEN_USB_BRIDGE_EJECTED_LATCHED;
    b->ata_step = DEN_USB_BRIDGE_ATA_NONE;
    b->host_seen = 0u;
    b->ata_powered_up = 0u;
    b->ident_ready = 0u;
    b->identify_tries = 0u;
}

static void bridge_maybe_eject(den_usb_bridge *b)
{
    if ((b->ejected != 0u) && den_msc_idle(&b->msc))
        bridge_eject_latch(b);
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
    bridge->state = DEN_USB_BRIDGE_DETACHED;
    bridge->ata_step = DEN_USB_BRIDGE_ATA_NONE;

    /* The first connect is immediate: the deadline is one retry in the past,
     * and the subtraction stays right across a clock wrap (§1.2). */
    bridge->next_try_ms = clock_ms(clock_ctx) - DEN_USB_BRIDGE_RETRY_MS;
    return DEN_OK;
}

void den_usb_bridge_set_music_window(den_usb_bridge *bridge,
                                     uint64_t base_sector_512,
                                     uint64_t sector_count_512)
{
    if (bridge == NULL)
        return;
    if (sector_count_512 == 0u)
    {
        bridge->have_music_window = 0u;
        bridge->music_base_sec = 0u;
        bridge->music_count_sec = 0u;
        return;
    }
    bridge->music_base_sec = base_sector_512;
    bridge->music_count_sec = sector_count_512;
    bridge->have_music_window = 1u;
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

static den_err bridge_shutdown(den_usb_bridge *bridge, uint8_t emergency);

void den_usb_bridge_set_charge_hold(den_usb_bridge *bridge, uint8_t held)
{
    if (held != 0u && (bridge->active != 0u || bridge->rail_on != 0u))
        (void)bridge_shutdown(bridge, 1u);
    bridge->charge_hold = held;
}

void den_usb_bridge_poll(den_usb_bridge *bridge)
{
    den_usb_bridge *b = bridge;
    uint32_t now;
    uint8_t prev_vbus;
    uint8_t had_sample;
    uint8_t rising;
    uint8_t already_enumerating;

    if ((b == NULL) || (b->clock_ms == NULL) || (b->pmu == NULL))
        return;
    now = b->clock_ms(b->clock_ctx);

    prev_vbus = b->vbus;
    had_sample = b->vbus_seen;
    bridge_sample_vbus(b, now);

    /* VBUS gone is final for this pass: the host cannot need an answer.
     * Detach flushes what was written, stops the PHY, removes the rail,
     * and clears the unsupported latch so the next plug retries. */
    if (b->vbus == 0u)
    {
        if ((b->state != DEN_USB_BRIDGE_DETACHED) || (b->active != 0u)
            || (b->usb_ready != 0u) || (b->rail_on != 0u))
            bridge_detach(b);
        else
            b->unsupported = 0u;
        return;
    }

    /* A rising edge (including the first sample ever, a boot onto a cable)
     * clears the unsupported latch: never permanently dead. */
    rising = (uint8_t)(((had_sample == 0u) || (prev_vbus == 0u)) ? 1u : 0u);
    if (rising != 0u)
    {
        b->unsupported = 0u;
        if (b->state == DEN_USB_BRIDGE_EJECTED_LATCHED)
            b->state = DEN_USB_BRIDGE_DETACHED;
    }
    if (b->state == DEN_USB_BRIDGE_EJECTED_LATCHED)
    {
        return; /* PHY stopped: nothing answers until the cycle completes */
    }

    if (b->state == DEN_USB_BRIDGE_DETACHED)
    {
        if (b->unsupported != 0u)
            return;
        if (!bridge_deadline_reached(now, b->next_try_ms))
            return;
        if (bridge_phy_start(b, now) != DEN_OK)
            return;
        /* Fall through: this same pass polls the fresh PHY. */
    }

    if (b->usb_ready == 0u)
        return;

    b->ops.poll(&b->usb);

    /* The negotiated speed reaches den_msc the pass it changes. */
    if (b->usb.high_speed != b->last_high_speed)
    {
        b->last_high_speed = b->usb.high_speed;
        if (b->msc_ready != 0u)
            den_msc_set_speed(&b->msc, b->usb.high_speed != 0u);
    }

    /* Host activity — a bus reset, a SETUP, or configuration since the
     * PHY connected — is what powers the ATA rail. In CHARGER_IDLE the
     * same test wakes enumeration seamlessly on a late host. Captured
     * before that check: the transition pass must not run an ATA step,
     * because main polls the bridge before fw_release_for_usb has shut
     * storage's ATA power down cleanly. The next pass runs RAIL_SETTLE
     * with the rail really free. */
    already_enumerating =
        (uint8_t)((b->state == DEN_USB_BRIDGE_ENUMERATING) ? 1u : 0u);
    if (((b->state == DEN_USB_BRIDGE_PHY_UP_NO_HOST)
         || (b->state == DEN_USB_BRIDGE_CHARGER_IDLE))
        && (b->host_seen == 0u)
        && ((b->usb.resets != b->snap_resets)
            || (b->usb.setups != b->snap_setups)
            || (b->usb.configured != 0u)))
    {
        if (b->charge_hold != 0u)
        {
            /* Answer USB with the existing media-absent LUN. A real host
             * grants the higher current when it configures the device. */
            if (b->usb.configured != 0u && b->state != DEN_USB_BRIDGE_CHARGER_IDLE)
            {
                b->state = DEN_USB_BRIDGE_CHARGER_IDLE;
                den_board_6g_usb_power(1u, 0u);
            }
            if (b->msc_ready != 0u)
                (void)den_msc_poll(&b->msc);
            return;
        }
        bridge_begin_enumerating(b, now);
    }

    switch (b->state)
    {
    case DEN_USB_BRIDGE_PHY_UP_NO_HOST:
        if ((uint32_t)(now - b->phy_started_ms)
            >= DEN_USB_BRIDGE_CHARGER_TIMEOUT_MS)
        {
            /* A wall charger: PHY stays for a late host, rail stays off,
             * and `active` drops so Charging may show. The 500 mA limit
             * re-enables battery charge (the 100 mA PHY-up limit disables
             * it in the LTC4066 pin logic), so a wall charger charges. */
            b->state = DEN_USB_BRIDGE_CHARGER_IDLE;
            b->active = 0u;
            den_board_6g_usb_power(1u, 0u);
        }
        if (b->msc_ready != 0u)
            (void)den_msc_poll(&b->msc);
        break;
    case DEN_USB_BRIDGE_CHARGER_IDLE:
        b->active = 0u;
        if (b->msc_ready != 0u)
            (void)den_msc_poll(&b->msc);
        break;
    case DEN_USB_BRIDGE_ENUMERATING:
        b->active = 1u;
        /* An eject whose CSW has completed (in ops.poll above) latches
         * before den_msc_poll re-arms the CBW pipe. */
        bridge_maybe_eject(b);
        if (b->state == DEN_USB_BRIDGE_ENUMERATING)
        {
            if (b->msc_ready != 0u)
                (void)den_msc_poll(&b->msc);
            if (already_enumerating != 0u)
                bridge_enum_step(b, now);
        }
        break;
    case DEN_USB_BRIDGE_READY:
        b->active = 1u;
        bridge_maybe_eject(b);
        if ((b->state == DEN_USB_BRIDGE_READY) && (b->msc_ready != 0u))
            (void)den_msc_poll(&b->msc);
        break;
    default:
        break;
    }
}

static den_err bridge_shutdown(den_usb_bridge *bridge, uint8_t emergency)
{
    if ((bridge == NULL) || (bridge->clock_ms == NULL))
        return DEN_OK;
    if ((bridge->active != 0u) || (bridge->usb_ready != 0u)
        || (bridge->rail_on != 0u))
    {
        if (bridge_flush_media(bridge) == 0u && emergency == 0u)
            return DEN_ERR_STATE;
        bridge_rail_off(bridge);
        if (bridge->msc_ready != 0u)
            den_msc_set_media_present(&bridge->msc, false);
        bridge->active = 0u;
        bridge->ejected = 0u;
        bridge->wrote = 0u;
        bridge->rx_dst = NULL;
        bridge->rx_len = 0u;
        bridge->state = DEN_USB_BRIDGE_DETACHED;
        bridge->ata_step = DEN_USB_BRIDGE_ATA_NONE;
        bridge->host_seen = 0u;
        bridge->ata_powered_up = 0u;
        bridge->ident_ready = 0u;
        bridge->identify_tries = 0u;
    }
    return DEN_OK;
}

den_err den_usb_bridge_shutdown(den_usb_bridge *bridge)
{
    return bridge_shutdown(bridge, 0u);
}

uint8_t den_usb_bridge_needs_boost(const den_usb_bridge *bridge)
{
    return ((bridge->active != 0u)
            || ((bridge->vbus != 0u)
                && (bridge->state != DEN_USB_BRIDGE_CHARGER_IDLE)
                && (bridge->state != DEN_USB_BRIDGE_EJECTED_LATCHED))) ? 1u : 0u;
}
