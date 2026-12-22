/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * fuzz_msc.c — USB mass storage (Bulk-Only Transport and the SCSI subset)
 * behind LLVMFuzzerTestOneInput.
 *
 * The input is a stream of 31-byte command blocks: each becomes a CBW whose
 * signature and tag the harness supplies, while the transfer length,
 * direction, LUN, CDB length and CDB come from the bytes. A fake transport
 * stands in for the cable and a fake disk for the drive, so den_msc_poll,
 * den_msc_rx_done and den_msc_tx_done run the same state machine a host would
 * drive. Every poll loop has a ceiling and every transfer is completed, so a
 * malformed command can only stall the machine, never the fuzzer.
 *
 * The same bytes also drive endpoint zero (SET_CONFIGURATION first, then raw
 * 8-byte setup packets) and §9.8's sector arithmetic, whose round trips are
 * checked rather than merely called.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_block.h"
#include "den_fuzz_common.h"
#include "den_msc.h"

#define FUZZ_DISK_SECTORS 128u
#define FUZZ_HOST_MAX 16384u
#define FUZZ_ROUNDS_MAX 16u
#define FUZZ_POLLS_MAX 128u
#define FUZZ_EP0_MAX 256u

static uint8_t s_disk[FUZZ_DISK_SECTORS * DEN_MSC_SECTOR_BYTES];
static struct den_msc s_msc;

/* The geometry the harness declares to den_msc, and the whole-disk geometry
 * the shroud probe uses. The fake disk refuses anything outside the geometry
 * it is given, so a den_msc that reaches past its declared window is refused
 * instead of being silently served from the backing store -- the backing
 * store is larger than the window on purpose, and that difference is what
 * the refusal has to catch. A count of zero means the whole disk, which is
 * the geometry the firmware builds for its shroud probe. */
struct fake_disk
{
    uint64_t base;
    uint64_t count;
};

static struct fake_disk s_window;
static struct fake_disk s_whole_disk = { 0u, 0u };

struct fake_usb
{
    struct den_msc *msc;

    uint8_t ep0[FUZZ_EP0_MAX];
    uint16_t ep0_length;
    uint16_t ep0_acks;
    uint16_t ep0_stalls;

    uint8_t host[FUZZ_HOST_MAX];
    uint32_t host_length;
    uint32_t host_position;

    const uint8_t *tx_data;
    uint32_t tx_length;
    uint8_t *rx_data;
    uint32_t rx_length;
    uint8_t tx_pending;
    uint8_t rx_pending;

    uint8_t halted_in;
    uint8_t halted_out;
};

static struct fake_usb s_usb;

/* --- the disk ------------------------------------------------------------ */

static bool disk_read(void *context, uint64_t sector, uint32_t count,
                      void *buffer)
{
    const struct fake_disk *disk = (const struct fake_disk *)context;
    uint8_t *out = (uint8_t *)buffer;
    uint64_t rel;
    size_t bytes;
    size_t i;

    /* The backing store, overflow-safe: sector + count may not pass its end. */
    if (sector >= (uint64_t)FUZZ_DISK_SECTORS)
    {
        return false;
    }
    if ((uint64_t)count > (uint64_t)FUZZ_DISK_SECTORS - sector)
    {
        return false;
    }
    /* The window declared to den_msc: [base, base + count). */
    if (disk->count != 0u)
    {
        if (sector < disk->base)
        {
            return false;
        }
        rel = sector - disk->base;
        if (rel >= disk->count)
        {
            return false;
        }
        if ((uint64_t)count > disk->count - rel)
        {
            return false;
        }
    }
    bytes = (size_t)count * DEN_MSC_SECTOR_BYTES;
    for (i = 0u; i < bytes; ++i)
    {
        out[i] = s_disk[(size_t)(sector * DEN_MSC_SECTOR_BYTES) + i];
    }
    return true;
}

static bool disk_write(void *context, uint64_t sector, uint32_t count,
                       const void *buffer)
{
    const struct fake_disk *disk = (const struct fake_disk *)context;
    const uint8_t *in = (const uint8_t *)buffer;
    uint64_t rel;
    size_t bytes;
    size_t i;

    if (sector >= (uint64_t)FUZZ_DISK_SECTORS)
    {
        return false;
    }
    if ((uint64_t)count > (uint64_t)FUZZ_DISK_SECTORS - sector)
    {
        return false;
    }
    if (disk->count != 0u)
    {
        if (sector < disk->base)
        {
            return false;
        }
        rel = sector - disk->base;
        if (rel >= disk->count)
        {
            return false;
        }
        if ((uint64_t)count > disk->count - rel)
        {
            return false;
        }
    }
    bytes = (size_t)count * DEN_MSC_SECTOR_BYTES;
    for (i = 0u; i < bytes; ++i)
    {
        s_disk[(size_t)(sector * DEN_MSC_SECTOR_BYTES) + i] = in[i];
    }
    return true;
}

static bool disk_flush(void *context)
{
    (void)context;
    return true;
}

static void disk_eject(void *context)
{
    (void)context;
}

/* --- the transport ------------------------------------------------------- */

static bool usb_ep0_tx(void *context, const uint8_t *data, uint16_t length)
{
    struct fake_usb *usb = (struct fake_usb *)context;

    if (length > FUZZ_EP0_MAX)
    {
        return false;
    }
    memcpy(usb->ep0, data, length);
    usb->ep0_length = length;
    return true;
}

static void usb_ep0_stall(void *context)
{
    struct fake_usb *usb = (struct fake_usb *)context;

    ++usb->ep0_stalls;
}

static void usb_ep0_ack(void *context)
{
    struct fake_usb *usb = (struct fake_usb *)context;

    ++usb->ep0_acks;
}

static void usb_set_address(void *context, uint8_t address)
{
    (void)context;
    (void)address;
}

static void usb_config_eps(void *context, bool configured)
{
    (void)context;
    (void)configured;
}

static bool usb_bulk_tx(void *context, const uint8_t *data, uint32_t length)
{
    struct fake_usb *usb = (struct fake_usb *)context;

    if (usb->tx_pending != 0u)
    {
        return false;
    }
    usb->tx_data = data;
    usb->tx_length = length;
    usb->tx_pending = 1u;
    return true;
}

static bool usb_bulk_rx(void *context, uint8_t *data, uint32_t length)
{
    struct fake_usb *usb = (struct fake_usb *)context;

    if (usb->rx_pending != 0u)
    {
        return false;
    }
    if (usb->host_position > usb->host_length)
    {
        return false;
    }
    if (length > usb->host_length - usb->host_position)
    {
        return false;
    }
    memcpy(data, &usb->host[usb->host_position], length);
    usb->host_position += length;
    usb->rx_data = data;
    usb->rx_length = length;
    usb->rx_pending = 1u;
    return true;
}

static void usb_bulk_stall(void *context, uint8_t endpoint, bool stalled)
{
    struct fake_usb *usb = (struct fake_usb *)context;

    if (endpoint == DEN_MSC_EP_IN)
    {
        usb->halted_in = stalled ? 1u : 0u;
    }
    else if (endpoint == DEN_MSC_EP_OUT)
    {
        usb->halted_out = stalled ? 1u : 0u;
    }
}

static void complete_tx(int shorten)
{
    uint32_t length = s_usb.tx_length;

    s_usb.tx_pending = 0u;
    if ((shorten != 0) && (length > 1u))
    {
        length /= 2u;
    }
    den_msc_tx_done(&s_msc, length);
}

static void complete_rx(int shorten)
{
    uint32_t length = s_usb.rx_length;

    s_usb.rx_pending = 0u;
    if (shorten != 0)
    {
        /* A short CBW is a malformed one; a short data stage is a host that
         * stopped mid-transfer. Both are states the service must survive. */
        length = (length == 31u) ? 30u : length / 2u;
    }
    den_msc_rx_done(&s_msc, length);
}

static void clear_halt(uint8_t endpoint)
{
    uint8_t setup[8] = { 0x02u, 0x01u, 0u, 0u, 0u, 0u, 0u, 0u };

    setup[4] = endpoint;
    (void)den_msc_handle_setup(&s_msc, setup);
}

static void put_le32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
    p[2] = (uint8_t)((value >> 16) & 0xFFu);
    p[3] = (uint8_t)((value >> 24) & 0xFFu);
}

/* One CBW, its data stage and its CSW, driven to completion or to the poll
 * ceiling. */
static void bot_round(const uint8_t *chunk, size_t size, uint32_t round,
                      int shorten_tx, int shorten_rx)
{
    uint8_t cbw[31];
    uint32_t transfer;
    uint32_t cdb_length;
    uint32_t guard;
    uint32_t i;

    memset(cbw, 0, sizeof cbw);
    for (i = 0u; (i < sizeof cbw) && (i < size); ++i)
    {
        cbw[i] = chunk[i];
    }
    cbw[0] = 0x55u; /* "USBC" */
    cbw[1] = 0x53u;
    cbw[2] = 0x42u;
    cbw[3] = 0x43u;
    put_le32(cbw + 4, round + 1u);
    transfer = den_fuzz_le32(cbw + 8) & 0x1FFFu;
    put_le32(cbw + 8, transfer);
    cdb_length = cbw[14] & 0x1Fu;
    if (cdb_length == 0u)
    {
        cdb_length = 6u;
    }
    if (cdb_length > 16u)
    {
        cdb_length = 16u;
    }
    cbw[14] = (uint8_t)cdb_length;
    cbw[13] &= 0x0Fu; /* LUN 0 only; anything else is a legal refusal */

    s_usb.host_length = 0u;
    s_usb.host_position = 0u;
    for (i = 0u; i < sizeof cbw; ++i)
    {
        s_usb.host[s_usb.host_length++] = cbw[i];
    }
    if ((cbw[12] & 0x80u) == 0u)
    {
        /* OUT: the host has already committed the payload. */
        for (i = 0u; i < transfer; ++i)
        {
            s_usb.host[s_usb.host_length++] =
                (size != 0u) ? chunk[(i + 5u) % size] : 0xA5u;
        }
    }

    s_usb.tx_pending = 0u;
    s_usb.rx_pending = 0u;
    s_usb.halted_in = 0u;
    s_usb.halted_out = 0u;
    den_msc_reset(&s_msc);

    for (guard = 0u; guard < FUZZ_POLLS_MAX; ++guard)
    {
        den_err error = den_msc_poll(&s_msc);

        if (s_usb.tx_pending != 0u)
        {
            complete_tx(shorten_tx);
            continue;
        }
        if (s_usb.rx_pending != 0u)
        {
            complete_rx(shorten_rx);
            continue;
        }
        if (s_usb.halted_in != 0u)
        {
            clear_halt(DEN_MSC_EP_IN);
            continue;
        }
        if (s_usb.halted_out != 0u)
        {
            clear_halt(DEN_MSC_EP_OUT);
            continue;
        }
        if ((error == DEN_ERR_STATE) || (error == DEN_ERR_ARGUMENT))
        {
            break;
        }
        if (den_msc_idle(&s_msc))
        {
            break;
        }
    }
    s_usb.tx_pending = 0u;
    s_usb.rx_pending = 0u;
    den_msc_reset(&s_msc);
}

/* Endpoint zero: configure once, then raw setup packets from the input. */
static void setup_round(const uint8_t *data, size_t size)
{
    uint8_t configure[8] = { 0x00u, 0x09u, 0x01u, 0x00u, 0u, 0u, 0u, 0u };
    size_t at;

    (void)den_msc_handle_setup(&s_msc, configure);
    for (at = 0u; (at + 8u <= size) && (at < 64u); at += 8u)
    {
        (void)den_msc_handle_setup(&s_msc, data + at);
    }
}

/* §9.8's arithmetic, and its round trips: a split that cannot be joined is a
 * sector number nobody can address. */
static void geometry(const uint8_t *data, size_t size)
{
    uint32_t first = (size >= 4u) ? den_fuzz_le32(data) : 0u;
    uint32_t count = (size >= 5u) ? data[4] : 0u;
    den_offset_t end = 0u;
    uint32_t move;
    uint8_t split[6];

    if (den_block_offset((den_lba_t)first) != (den_offset_t)first * 512u)
    {
        den_fuzz_violation("fuzz_msc", "a sector offset is not the sector shifted");
    }
    (void)den_block_span_end((den_lba_t)first, count, &end);
    (void)den_block_range_within((den_lba_t)first, count, DEN_BLOCK_4TB_SECTORS);
    move = den_block_transfer_sectors((den_offset_t)first * 8u, count);
    if ((move > DEN_BLOCK_MAX_SECTORS) || (move > count))
    {
        den_fuzz_violation("fuzz_msc", "a transfer exceeded its own clamp");
    }
    den_block_split_lba48((den_lba_t)first, split);
    if (den_block_join_lba48(split) != (den_lba_t)first)
    {
        den_fuzz_violation("fuzz_msc", "an LBA48 split did not round-trip");
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct den_msc_usb usb;
    struct den_msc_disk disk;
    struct den_msc_disk probe;
    uint32_t rounds;
    uint32_t round;
    size_t i;

    if (size == 0u)
    {
        return 0;
    }
    for (i = 0u; i < sizeof s_disk; ++i)
    {
        s_disk[i] = data[i % size];
    }

    memset(&s_usb, 0, sizeof s_usb);
    s_usb.msc = &s_msc;
    memset(&s_msc, 0, sizeof s_msc);

    usb.context = &s_usb;
    usb.ep0_tx = usb_ep0_tx;
    usb.ep0_stall = usb_ep0_stall;
    usb.ep0_ack = usb_ep0_ack;
    usb.set_address = usb_set_address;
    usb.config_eps = usb_config_eps;
    usb.bulk_tx = usb_bulk_tx;
    usb.bulk_rx = usb_bulk_rx;
    usb.bulk_stall = usb_bulk_stall;

    s_window.base = (size >= 8u) ? (uint64_t)(den_fuzz_le32(data + 4u) % 64u)
                                 : 0u;
    s_window.count = 64u;
    disk.sector_count_512 = s_window.count;
    disk.base_sector_512 = s_window.base;
    disk.read_only = (data[0] & 0x04u) != 0u;
    disk.read_512 = disk_read;
    disk.write_512 = disk_write;
    disk.flush = disk_flush;
    disk.on_eject = disk_eject;
    disk.context = &s_window;

    if (den_msc_init(&s_msc, &usb, &disk) != DEN_OK)
    {
        return 0;
    }
    den_msc_set_speed(&s_msc, (data[0] & 1u) != 0u);
    (void)den_msc_set_serial(&s_msc, "0123456789ABCDEF");
    (void)den_msc_set_product(&s_msc,
                              ((data[0] & 2u) != 0u) ? "DenPod Service" : "");
    (void)den_msc_set_write_unlock(&s_msc, true, NULL, NULL);
    den_msc_set_read_only(&s_msc, disk.read_only);
    den_msc_set_service_info(&s_msc,
                             (size >= 4u) ? (uint16_t)den_fuzz_le32(data) : 0u);

    setup_round(data, size);

    rounds = (uint32_t)(size / 31u);
    if (rounds > FUZZ_ROUNDS_MAX)
    {
        rounds = FUZZ_ROUNDS_MAX;
    }
    for (round = 0u; round < rounds; ++round)
    {
        bot_round(data + (size_t)round * 31u,
                  size - (size_t)round * 31u, round,
                  (data[0] & 0x08u) != 0u, (data[0] & 0x10u) != 0u);
    }

    geometry(data, size);

    /* The shroud probe reads physical sector 0, so it gets the whole-disk
     * geometry the firmware builds for it (base 0, count 0, read-only) --
     * not the windowed LUN, which could not answer sector 0 at all. */
    probe = disk;
    probe.sector_count_512 = 0u;
    probe.base_sector_512 = 0u;
    probe.read_only = true;
    probe.write_512 = NULL;
    probe.flush = NULL;
    probe.on_eject = NULL;
    probe.context = &s_whole_disk;
    (void)den_msc_detect_shrouded_base(&probe);

    /* The fake disk must refuse exactly what the declared window excludes:
     * one sector past its end and one below its base. A fake that answered
     * outside the window would hide a den_msc that reaches past it, so the
     * fidelity is checked on every input rather than assumed. */
    {
        uint8_t sector_buf[DEN_MSC_SECTOR_BYTES];

        if (!disk_read(&s_window, s_window.base, 1u, sector_buf))
        {
            den_fuzz_violation("fuzz_msc", "an in-window read was refused");
        }
        if (disk_read(&s_window, s_window.base + s_window.count, 1u,
                      sector_buf))
        {
            den_fuzz_violation("fuzz_msc",
                               "a read past the declared window was answered");
        }
        if (s_window.base != 0u
            && disk_read(&s_window, s_window.base - 1u, 1u, sector_buf))
        {
            den_fuzz_violation("fuzz_msc",
                               "a read below the declared window was answered");
        }
    }
    return 0;
}
