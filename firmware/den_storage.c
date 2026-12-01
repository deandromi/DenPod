/* den_storage.c — see den_storage.h.
 *
 * One order, and it is the connector's again: rail, controller, identity, MBR.
 * The teardown is the rail last, after a flush, so a powered-down drive is not
 * left holding a write it never wrote.
 *
 * The MBR parser is deliberately the smallest thing that can be right: type,
 * start, count, and a check that the span fits the drive. It never invents a
 * window that the table does not contain, and a state partition is believed
 * only after §9.5's own log accepts its headers — the type byte alone is a
 * claim, not proof.
 */
#include "den_storage.h"

#include <stddef.h>

#include "den_block.h"
#include "den_board_6g.h"
#include "den_disk.h"
#include "den_msc.h"
#include "den_state_log.h"

/* The task file as bytes; the 6G HAL owns the 16-bit latch and the READY
 * handshake, exactly as den_usb_bridge's adapter does. */
static uint8_t storage_port_in8(void *context, enum den_ata_reg reg)
{
    return den_ata_6g_in8(context, (uint8_t)reg);
}

static void storage_port_out8(void *context, enum den_ata_reg reg, uint8_t value)
{
    den_ata_6g_out8(context, (uint8_t)reg, value);
}

static void storage_port_settle(void *context)
{
    den_ata_6g_settle(context);
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
           | ((uint32_t)p[3] << 24);
}

static bool storage_read_512(void *context, uint64_t sector, uint32_t count,
                             void *buffer)
{
    den_storage *s = (den_storage *)context;

    if ((s == NULL) || (buffer == NULL) || (count == 0u))
        return false;
    den_ata_6g_latch_clear(&s->ata_dev);
    if (den_ata_read(&s->ata, &s->ident, (den_lba_t)sector, count, buffer)
        != DEN_ATA_OK)
        return false;
    return (s->ata_dev.port_timeout == 0u) ? true : false;
}

static uint64_t storage_partition_start(const uint8_t *entry)
{
    return ((uint64_t)get_le32(&entry[8]) << DEN_MSC_BLOCK_SHIFT);
}

static uint64_t storage_partition_count(const uint8_t *entry)
{
    return ((uint64_t)get_le32(&entry[12]) << DEN_MSC_BLOCK_SHIFT);
}

/* §9.5's partition is the 64 MB window the log promises, not whatever the
 * partition table happens to be larger than. A shorter partition cannot hold
 * the two banks and is not accepted. */
static int storage_state_valid(den_storage *s, uint64_t base, uint64_t length)
{
    struct den_disk_state window;
    struct den_state_log log;
    union den_state_index_slot slots[16];

    if (length < (uint64_t)DEN_STATE_PARTITION_BYTES)
        return 0;
    if (den_disk_open_state(&window, &s->ata, &s->ident, base,
                            (den_offset_t)DEN_STATE_PARTITION_BYTES, NULL, NULL)
        != 0)
        return 0;
    /* Open, never format: a partition whose headers do not validate is not a
     * state partition this image may write (§9.4). */
    return den_state_log_open(&log, &window.media, slots, 16u) == DEN_STATE_OK;
}

static void storage_probe_table(den_storage *s, const uint8_t *mbr)
{
    uint32_t i;

    for (i = 0u; i < DEN_STORAGE_MBR_ENTRIES; ++i)
    {
        const uint8_t *entry = &mbr[DEN_STORAGE_MBR_BASE
                                    + (i * DEN_STORAGE_MBR_STRIDE)];
        uint8_t type = entry[4];
        uint64_t start = storage_partition_start(entry);
        uint64_t count = storage_partition_count(entry);
        uint64_t end = start + count;

        if ((type == 0x00u) || (count == 0u))
            continue;
        /* A table that names a span past the drive is not a table this image
         * can use; skip the entry rather than expose a negative window. */
        if ((end < start) || (end > s->ident.sectors))
            continue;

        if ((type == DEN_STORAGE_TYPE_HFS) && (s->have_music == 0u))
        {
            s->music_base = start << DEN_BLOCK_SECTOR_LOG2;
            s->music_length = count << DEN_BLOCK_SECTOR_LOG2;
            s->have_music = 1u;
        }
        else if ((type == DEN_STORAGE_TYPE_STATE) && (s->have_state == 0u))
        {
            if (storage_state_valid(s, start << DEN_BLOCK_SECTOR_LOG2,
                                    count << DEN_BLOCK_SECTOR_LOG2))
            {
                s->state_base = start << DEN_BLOCK_SECTOR_LOG2;
                s->state_length = (uint64_t)DEN_STATE_PARTITION_BYTES;
                s->have_state = 1u;
            }
        }
    }
}

den_err den_storage_open(den_storage *storage, den_pmu *pmu,
                         uint32_t (*clock_ms)(void *), void *clock_ctx)
{
    uint8_t mbr[DEN_BLOCK_SECTOR_BYTES];
    den_ata_status status;
    den_err err;

    if ((storage == NULL) || (pmu == NULL) || (clock_ms == NULL))
        return DEN_ERR_ARGUMENT;
    if (storage->open != 0u)
        return DEN_OK;

    storage->pmu = pmu;
    storage->clock_ms = clock_ms;
    storage->clock_ctx = clock_ctx;
    storage->have_music = 0u;
    storage->have_state = 0u;
    storage->ready = 0u;

    err = den_board_6g_ata_power(pmu, 1u);
    if (err != DEN_OK)
        return err;
    storage->powered = 1u;

    storage->ata_dev.mmio.read32 = NULL;
    storage->ata_dev.mmio.write32 = NULL;
    storage->ata_dev.mmio.context = NULL;

    /* The port is bound before the controller is brought up so every later
     * path — including the one-time connect's failure path — has a valid task
     * file to talk to. `ready` is what says IDENTIFY answered, and a flush is
     * only attempted after that. */
    storage->ata.port.context = &storage->ata_dev;
    storage->ata.port.in8 = storage_port_in8;
    storage->ata.port.out8 = storage_port_out8;
    storage->ata.port.settle = storage_port_settle;
    storage->ata.clock = clock_ms;
    storage->ata.clock_context = clock_ctx;

    /* The one-time connect gets the drive's spin-up budget; the steady state
     * below puts §10.9's two seconds back before anything reads a partition. */
    storage->ata.limit_ms = DEN_STORAGE_CONNECT_MS;

    err = den_ata_6g_power_up(&storage->ata_dev, clock_ms, clock_ctx);
    if (err != DEN_OK)
    {
        den_storage_release(storage);
        return err;
    }

    status = den_ata_identify(&storage->ata, &storage->ident);
    if (storage->ata_dev.port_timeout != 0u)
    {
        den_storage_release(storage);
        return DEN_ERR_TIMEOUT;
    }
    if (status != DEN_ATA_OK)
    {
        den_storage_release(storage);
        return DEN_ERR_STATE;
    }
    storage->ready = 1u;

    storage->ata.limit_ms = DEN_ATA_ANSWER_MS;

    /* The MBR is the one read that is part of opening, so it uses the answer
     * budget now that the drive is awake. */
    status = den_ata_read(&storage->ata, &storage->ident,
                          (den_lba_t)DEN_STORAGE_MBR_SECTOR, 1u, mbr);
    if ((status == DEN_ATA_OK) && (storage->ata_dev.port_timeout == 0u)
        && (mbr[510] == 0x55u) && (mbr[511] == 0xAAu))
    {
        storage_probe_table(storage, mbr);
    }

    /* No HFS+ entry: the shroud boundary den_msc recognises is the best the
     * table can offer, and it is still a boundary the disk itself answered. */
    if (storage->have_music == 0u)
    {
        struct den_msc_disk probe;
        uint64_t base;

        probe.sector_count_512 = 0u;
        probe.base_sector_512 = 0u;
        probe.read_only = 1u;
        probe.read_512 = storage_read_512;
        probe.write_512 = NULL;
        probe.flush = NULL;
        probe.on_eject = NULL;
        probe.context = storage;
        base = den_msc_detect_shrouded_base(&probe);
        if ((base != 0u) && (base < storage->ident.sectors))
        {
            storage->music_base = base << DEN_BLOCK_SECTOR_LOG2;
            storage->music_length =
                (storage->ident.sectors - base) << DEN_BLOCK_SECTOR_LOG2;
            storage->have_music = 1u;
        }
    }

    storage->open = 1u;
    return DEN_OK;
}

void den_storage_release(den_storage *storage)
{
    if (storage == NULL)
        return;
    storage->open = 0u;
    if (storage->powered == 0u)
        return;
    /* A flush is best effort and only meaningful after IDENTIFY answered: the
     * one-time connect's own failure path arrives here with no task file that
     * has ever been talked to, and flushing then would drive a register the
     * controller did not arm. */
    if ((storage->ready != 0u) && (storage->clock_ms != NULL))
    {
        struct den_ata_request request;

        if (den_ata_begin_flush(&request, &storage->ata, &storage->ident)
            == DEN_ATA_OK)
        {
            while (den_ata_poll(&request, &storage->ata) == DEN_ATA_BUSY)
            {
            }
        }
    }
    (void)den_board_6g_ata_power(storage->pmu, 0u);
    storage->powered = 0u;
    storage->ready = 0u;
}

den_err den_storage_reopen(den_storage *storage)
{
    if (storage == NULL)
        return DEN_ERR_ARGUMENT;
    if (storage->open != 0u)
        return DEN_OK;
    return den_storage_open(storage, storage->pmu, storage->clock_ms,
                            storage->clock_ctx);
}

int den_storage_music_window(const den_storage *storage, uint64_t *base,
                             uint64_t *length)
{
    if ((storage == NULL) || (base == NULL) || (length == NULL)
        || (storage->have_music == 0u))
        return 0;
    *base = storage->music_base;
    *length = storage->music_length;
    return 1;
}

int den_storage_state_window(const den_storage *storage, uint64_t *base,
                             uint64_t *length)
{
    if ((storage == NULL) || (base == NULL) || (length == NULL)
        || (storage->have_state == 0u))
        return 0;
    *base = storage->state_base;
    *length = storage->state_length;
    return 1;
}
