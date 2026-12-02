/* den_boot_disk.c — see den_boot_disk.h.
 *
 * The ATA protocol is `den_ata.c`'s and is not repeated here. What is here is
 * the 6G's PIO port: one 16-bit register that the protocol reads a byte at a
 * time, and the power sequence from the donor's `ata_power_up()`
 * (firmware/target/arm/s5l8702/ipod6g/storage_ata-6g.c). The addresses are
 * the donor's (emCORE's s5l8702.h names the same block for this SoC), carried
 * with the sequence that uses them (§16.6).
 *
 * §12.3 puts a register address in the HAL. This body is the boot lane's
 * because the HAL has no ATA port yet and a lane may not write another lane's
 * path (AGENTS.md §3.1); it is one candidate for the HAL when that lane adds
 * the device port, and the protocol above it does not change if it moves.
 */
#include "den_boot_disk.h"

#include <stddef.h>

#include "den_block.h"
#include "den_records.h"

#ifndef DEN_BOOT_HOST
#include "den_clock.h"
#include "den_hw.h"
#endif

/* Donor CLOCKGATE_ATA is gate 5 (`s5l87xx.h`). den_clock.h names the gates the
 * tree used before this lane and belongs to the HAL; naming the number here,
 * with its source, is the one line this file adds rather than edits there. */
#define DEN_BOOT_CLOCK_GATE_ATA 5u

/* The S5L8702 ATA controller block. */
#define DEN_ATA_BASE 0x38700000u
#define DEN_ATA_CONTROL (DEN_ATA_BASE + 0x00u)
#define DEN_ATA_COMMAND (DEN_ATA_BASE + 0x08u)
#define DEN_ATA_SWRST (DEN_ATA_BASE + 0x0cu)
#define DEN_ATA_CFG (DEN_ATA_BASE + 0x18u)
#define DEN_ATA_PIO_TIME (DEN_ATA_BASE + 0x2cu)
#define DEN_ATA_PIO_DTR (DEN_ATA_BASE + 0x54u)  /* data, 16 bits at a time */
#define DEN_ATA_PIO_FED (DEN_ATA_BASE + 0x58u)  /* features / error */
#define DEN_ATA_PIO_SCR (DEN_ATA_BASE + 0x5cu)  /* sector count */
#define DEN_ATA_PIO_LLR (DEN_ATA_BASE + 0x60u)  /* LBA low */
#define DEN_ATA_PIO_LMR (DEN_ATA_BASE + 0x64u)  /* LBA mid */
#define DEN_ATA_PIO_LHR (DEN_ATA_BASE + 0x68u)  /* LBA high */
#define DEN_ATA_PIO_DVR (DEN_ATA_BASE + 0x6cu)  /* device / head */
#define DEN_ATA_PIO_CSD (DEN_ATA_BASE + 0x70u)  /* command, and status read */
#define DEN_ATA_PIO_DAD (DEN_ATA_BASE + 0x74u)  /* device control */
#define DEN_ATA_PIO_READY (DEN_ATA_BASE + 0x78u)
#define DEN_ATA_PIO_RDATA (DEN_ATA_BASE + 0x7cu)

/* The PIO handshake's two bits, and a bound on each wait (§10.9). The donor
 * yields inside an unbounded loop; a bootloader with one thread has nothing to
 * yield to, so the loop is counted instead. */
#define DEN_ATA_READY_ARM 0x00000002u
#define DEN_ATA_READY_DATA 0x00000001u
#define DEN_ATA_PORT_SPIN_LIMIT 1000000u

/* The donor's 10 s IDENTIFY limit (`ata_identify`, `storage_ata-6g.c:554`): a
 * HDD that has been asleep spins up before it answers. It is this bind's only
 * use of a limit longer than §10.9's answer window, and the read path is put
 * back on DEN_ATA_ANSWER_MS the moment the drive has answered. */
#define DEN_BOOT_IDENTIFY_MS 10000u

/* The CE-ATA strap: PDAT(11) bit 1 (`storage_ata-6g.c:1207`). PDAT is at
 * GPIO_BASE + 0x4 and the groups are 0x20 apart (den_board_6g.c:45-48). */
#define DEN_BOOT_PDAT11 0x3cf00164u
#define DEN_BOOT_CEATA_STRAP 0x00000002u

/* The S5L8702 ATA controller's control register: BIT(0) enables the
 * controller, and that is the write the donor makes (`storage_ata-6g.c`,
 * `ATA_CONTROL = BIT(0)`). BIT(1) is the controller's clock-down status and is
 * read back to see it stop, not written to stop it. nIEN is not here at all:
 * it belongs to the task file's device-control register (`ATA_PIO_DAD`). */
#define DEN_ATA_CONTROL_ENABLE 0x00000001u
#define DEN_ATA_CFG_RESET 0x00000001u
#define DEN_ATA_CFG_PIO16 0x00000040u
#define DEN_ATA_SWRST_RESET 0x00000001u

/* The controller command register's stop-DMA bit (Rockbox `s5l87xx.h:1522`,
 * `ATA_COMMAND = BIT(1)`; the write is `storage_ata-6g.c:945-946`). The PIO
 * path below reads the data register a word at a time and must not race a DMA
 * engine left running by whatever came before this image. */
#define DEN_ATA_COMMAND_STOP_DMA 0x00000002u

/* The donor's conservative PIO timing. The UDMA/MDMA negotiation below this is
 * skipped on purpose: §10.6 gives the whole boot 300 ms and a few sectors at
 * the slow timing cost microseconds, while a mistimed UDMA mode costs a retry
 * this image cannot report. */
#define DEN_ATA_PIO_TIMING 0x000191f7u

static den_refusal refusal_from_ata(den_ata_status status)
{
    switch (status)
    {
        case DEN_ATA_OK:
            return DEN_REFUSE_NONE;
        case DEN_ATA_TIMEOUT:
            return DEN_REFUSE_TIMEOUT;
        case DEN_ATA_PARAM:
            return DEN_REFUSE_ARGUMENT;
        case DEN_ATA_IO:
        case DEN_ATA_NO_DRIVE:
        case DEN_ATA_UNSUPPORTED:
        case DEN_ATA_BUSY:
        default:
            return DEN_REFUSE_IO;
    }
}

static den_err error_from_ata(den_ata_status status)
{
    switch (status)
    {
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
        default:
            return DEN_ERR_STATE;
    }
}

/* One read of `count` sectors, chunked to what one ATA command can name. The
 * record layer's longest read is four sectors, so the chunking is for a caller
 * that comes later and is not a second path today. */
static den_refusal disk_read_sectors(den_boot_disk *disk, uint64_t base,
                                     uint64_t sector, uint32_t count,
                                     uint8_t *into)
{
    uint32_t done = 0u;

    if ((disk == NULL) || (into == NULL) || (count == 0u))
    {
        return DEN_REFUSE_ARGUMENT;
    }
    if (disk->ready == 0u)
    {
        return DEN_REFUSE_STATE;
    }
    if ((sector > disk->ident.sectors)
        || (base > (disk->ident.sectors - sector))
        || ((uint64_t)count > (disk->ident.sectors - (base + sector))))
    {
        return DEN_REFUSE_ARGUMENT;
    }

    /* A failed transfer may leave the 16-bit latch mid-word; the next
     * transfer's first DATA byte must not inherit that half. The port's own
     * timeout flag is per call, so a previous transfer cannot taint this one. */
    disk->half = 0u;
    disk->word = 0u;
    disk->port_timeout = 0u;

    while (done < count)
    {
        uint32_t chunk = count - done;
        den_ata_status status;

        if (chunk > DEN_BLOCK_MAX_SECTORS)
        {
            chunk = DEN_BLOCK_MAX_SECTORS;
        }
        status = den_ata_read(&disk->ata, &disk->ident,
                              base + sector + done, chunk,
                              into + ((size_t)done * DEN_BLOCK_SECTOR_BYTES));
        /* The protocol can report OK on a word the controller never armed if
         * the port gave up its READY handshake; the port's flag is the only
         * place that fact survives. */
        if (disk->port_timeout != 0u)
        {
            return DEN_REFUSE_TIMEOUT;
        }
        if (status != DEN_ATA_OK)
        {
            return refusal_from_ata(status);
        }
        done += chunk;
    }
    return DEN_REFUSE_NONE;
}

static den_refusal disk_read(den_sector_io *self, uint64_t sector,
                             uint32_t count, uint8_t *into)
{
    den_boot_disk *disk = (den_boot_disk *)self;

    if (disk == NULL)
    {
        return DEN_REFUSE_ARGUMENT;
    }
    return disk_read_sectors(disk, disk->base_sector, sector, count, into);
}

/* A write, blocking, because the record layer's `write` is one sector and its
 * caller cannot carry a request. den_ata's own poll loop supplies the §10.9
 * deadline; this only keeps calling it until it stops saying "in flight". */
static den_ata_status write_blocking(den_boot_disk *disk, uint64_t sector,
                                     uint32_t count, const uint8_t *from)
{
    struct den_ata_request request;
    den_ata_status status;

    status = den_ata_begin_write(&request, &disk->ata, &disk->ident, sector,
                                 count, from);
    if (status != DEN_ATA_OK)
    {
        return status;
    }
    for (;;)
    {
        status = den_ata_poll(&request, &disk->ata);
        if (status != DEN_ATA_BUSY)
        {
            return status;
        }
    }
}

/* One cache flush, blocking: the drive owns the write cache, so a write is not
 * on the medium until this returns. This mirrors the storage lane's
 * den_disk_flush_sectors: begin_flush issues FLUSH CACHE (0xE7) or FLUSH CACHE
 * EXT (0xEA) and den_ata_poll supplies §10.9's deadline. A boot record that is
 * read back after a reset depends on this, not on the write command returning. */
static den_ata_status flush_blocking(den_boot_disk *disk)
{
    struct den_ata_request request;
    den_ata_status status;

    status = den_ata_begin_flush(&request, &disk->ata, &disk->ident);
    if (status != DEN_ATA_OK)
    {
        return status;
    }
    for (;;)
    {
        status = den_ata_poll(&request, &disk->ata);
        if (status != DEN_ATA_BUSY)
        {
            return status;
        }
    }
}

static den_refusal disk_write_sectors(den_boot_disk *disk, uint64_t base,
                                      uint64_t sector, uint32_t count,
                                      const uint8_t *from, uint8_t do_flush)
{
    uint32_t done = 0u;

    if ((disk == NULL) || (from == NULL) || (count == 0u))
    {
        return DEN_REFUSE_ARGUMENT;
    }
    if (disk->ready == 0u)
    {
        return DEN_REFUSE_STATE;
    }
    if ((sector > disk->ident.sectors)
        || (base > (disk->ident.sectors - sector))
        || ((uint64_t)count > (disk->ident.sectors - (base + sector))))
    {
        return DEN_REFUSE_ARGUMENT;
    }

    /* Same latch rule as the read path: a half-word left by a failed transfer
     * must not become the low byte of this one. */
    disk->half = 0u;
    disk->word = 0u;
    disk->port_timeout = 0u;

    while (done < count)
    {
        uint32_t chunk = count - done;
        den_ata_status status;

        if (chunk > DEN_BLOCK_MAX_SECTORS)
        {
            chunk = DEN_BLOCK_MAX_SECTORS;
        }
        status = write_blocking(disk, base + sector + done, chunk,
                                from + ((size_t)done * DEN_BLOCK_SECTOR_BYTES));
        if (disk->port_timeout != 0u)
        {
            return DEN_REFUSE_TIMEOUT;
        }
        if (status != DEN_ATA_OK)
        {
            return refusal_from_ata(status);
        }
        done += chunk;
    }

    if (do_flush != 0u)
    {
        den_ata_status status = flush_blocking(disk);

        if (disk->port_timeout != 0u)
        {
            return DEN_REFUSE_TIMEOUT;
        }
        if (status != DEN_ATA_OK)
        {
            return refusal_from_ata(status);
        }
    }
    return DEN_REFUSE_NONE;
}

static den_refusal disk_write(den_sector_io *self, uint64_t sector,
                              uint32_t count, const uint8_t *from)
{
    den_boot_disk *disk = (den_boot_disk *)self;

    if (disk == NULL)
    {
        return DEN_REFUSE_ARGUMENT;
    }
    return disk_write_sectors(disk, disk->base_sector, sector, count, from, 1u);
}

den_refusal den_boot_disk_raw_read(den_boot_disk *disk, uint64_t lba,
                                   uint32_t count, uint8_t *into)
{
    return disk_read_sectors(disk, 0u, lba, count, into);
}

den_refusal den_boot_disk_raw_write(den_boot_disk *disk, uint64_t lba,
                                    uint32_t count, const uint8_t *from)
{
    return disk_write_sectors(disk, 0u, lba, count, from, 0u);
}

den_refusal den_boot_disk_flush(den_boot_disk *disk)
{
    den_ata_status status;

    if (disk == NULL)
    {
        return DEN_REFUSE_ARGUMENT;
    }
    if (disk->ready == 0u)
    {
        return DEN_REFUSE_STATE;
    }
    disk->half = 0u;
    disk->word = 0u;
    disk->port_timeout = 0u;
    status = flush_blocking(disk);
    if (disk->port_timeout != 0u)
    {
        return DEN_REFUSE_TIMEOUT;
    }
    if (status != DEN_ATA_OK)
    {
        return refusal_from_ata(status);
    }
    return DEN_REFUSE_NONE;
}

den_err den_boot_disk_bind(den_boot_disk *disk, struct den_ata_port port,
                           den_ata_clock clock, void *clock_context)
{
    den_ata_status status;

    if ((disk == NULL) || (clock == NULL) || (port.in8 == NULL)
        || (port.out8 == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    disk->ready = 0u;
    disk->half = 0u;
    disk->word = 0u;
    disk->port_timeout = 0u;
    disk->base_sector = 0u;
    disk->ata.port = port;
    disk->ata.clock = clock;
    disk->ata.clock_context = clock_context;
    disk->ata.limit_ms = DEN_BOOT_IDENTIFY_MS;

    disk->io.read = disk_read;
    disk->io.write = disk_write;
    disk->io.sector_bytes = DEN_BLOCK_SECTOR_BYTES;

    /* IDENTIFY starts with a DATA byte, so the split latch must be at a word
     * boundary even if a previous bind or transfer stopped halfway through. */
    disk->half = 0u;
    disk->word = 0u;

    status = den_ata_identify(&disk->ata, &disk->ident);
    /* A settlement or data word the controller never armed is a dead port,
     * whatever the protocol above made of the byte it received. */
    if (disk->port_timeout != 0u)
    {
        return DEN_ERR_TIMEOUT;
    }
    if (status != DEN_ATA_OK)
    {
        return error_from_ata(status);
    }

    /* The drive has answered, so the longer limit is over: every sector read
     * from here is §10.9's answer window, not a spin-up. */
    disk->ata.limit_ms = DEN_ATA_ANSWER_MS;
    if (disk->ident.sector_bytes != (uint16_t)DEN_BLOCK_SECTOR_BYTES)
    {
        /* §9.8's arithmetic is the 512-byte one; a 4Kn drive is a refusal, not
         * a quiet reinterpretation. */
        return DEN_ERR_UNSUPPORTED;
    }
    if (disk->ident.sectors == 0u)
    {
        return DEN_ERR_STATE;
    }

    disk->ready = 1u;
    return DEN_OK;
}

static uint32_t mbr_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
           | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint8_t try_record_base(den_boot_disk *disk, uint64_t base)
{
    den_boot_header header;

    if ((base > disk->ident.sectors)
        || ((disk->ident.sectors - base)
            <= (uint64_t)(DEN_RECORDS_SECTOR + DEN_SEC_STATE1)))
    {
        return 0u;
    }
    disk->base_sector = base;
    return (den_header_read(&disk->io, &header) == DEN_REFUSE_NONE) ? 1u : 0u;
}

/* Check `cand` and its ±1 4 KiB block neighbours (±8 512-byte sectors): Apple
 * Disk Mode may either map USB block 0 to the partition boundary or synthesize
 * a virtual MBR in front of it. */
static uint8_t try_record_near(den_boot_disk *disk, uint64_t cand)
{
    if (try_record_base(disk, cand) != 0u)
    {
        return 1u;
    }
    if ((cand >= 8u) && (try_record_base(disk, cand - 8u) != 0u))
    {
        return 1u;
    }
    if ((disk->ident.sectors >= 8u)
        && (cand <= (disk->ident.sectors - 8u))
        && (try_record_base(disk, cand + 8u) != 0u))
    {
        return 1u;
    }
    return 0u;
}

uint8_t den_boot_disk_locate_records(den_boot_disk *disk)
{
    /* Known Apple 6G/7G shrouded firmware partition boundaries (in 512-byte
     * sectors): 192/64/128/256 MiB plus 0, 63 or 126 4 KiB blocks (MBR track
     * alignments), intermediate 32 MiB steps, and the 638-block / 62 MiB
     * bench offsets. */
    static const uint32_t shrouded_bases[] = {
        0x000601f8u, 0x00060000u, 0x000603f0u,
        0x000201f8u, 0x00020000u, 0x000203f0u,
        0x000401f8u, 0x00040000u, 0x000403f0u,
        0x000801f8u, 0x00080000u,
        0x000101f8u, 0x00010000u,
        0x000301f8u, 0x00030000u,
        0x000501f8u, 0x00050000u,
        0x000701f8u, 0x00070000u,
        0x000013f0u, 0x0001f000u, 0x000001f8u
    };
    uint8_t mbr[DEN_SECTOR_BYTES];
    uint32_t i;

    if ((disk == NULL) || (disk->ready == 0u))
    {
        return 0u;
    }

    if (try_record_base(disk, 0u) != 0u)
    {
        return 1u;
    }

    disk->base_sector = 0u;
    if ((disk->io.read(&disk->io, 0u, 1u, mbr) == DEN_REFUSE_NONE)
        && (mbr[DEN_SECTOR_BYTES - 2u] == 0x55u)
        && (mbr[DEN_SECTOR_BYTES - 1u] == 0xaau))
    {
        for (i = 0u; i < 4u; i++)
        {
            const uint8_t *entry = &mbr[446u + (i * 16u)];
            uint32_t start = mbr_le32(&entry[8]);
            uint32_t count = mbr_le32(&entry[12]);
            uint64_t end;

            if ((start == 0u) && (count == 0u))
            {
                continue;
            }
            end = (uint64_t)start + (uint64_t)count;
            if ((try_record_near(disk, (uint64_t)start) != 0u)
                || (try_record_near(disk, (uint64_t)start << 3) != 0u)
                || (try_record_near(disk, end) != 0u)
                || (try_record_near(disk, end << 3) != 0u))
            {
                return 1u;
            }
        }
    }

    for (i = 0u; i < (uint32_t)(sizeof(shrouded_bases) / sizeof(shrouded_bases[0]));
         i++)
    {
        if (try_record_near(disk, (uint64_t)shrouded_bases[i]) != 0u)
        {
            return 1u;
        }
    }

    disk->base_sector = 0u;
    return 0u;
}

#ifndef DEN_BOOT_HOST

/* --- the device's binding of the register file ---------------------------- */

/* §12.3 puts a register address in the HAL, and this is the whole of the boot
 * lane's use of it: two calls that the port below cannot see past. */
static uint32_t boot_mmio_read32(void *context, uint32_t address)
{
    (void)context;
    return den_hw_read32(address);
}

static void boot_mmio_write32(void *context, uint32_t address, uint32_t value)
{
    (void)context;
    den_hw_write32(address, value);
}

#endif /* DEN_BOOT_HOST */

/* --- the controller's 16-bit port -----------------------------------------
 *
 * The 6G's ATA block has one 16-bit data register and a READY register whose two
 * bits are the handshake: ARM says the controller will accept an access, DATA
 * says the word is in the latch. Every access goes through it — the task file's
 * own registers as much as the data register, because a raw load of an
 * `ATA_PIO_*` address is a bus access the controller did not arm
 * (the donor's `ata_read_cbr`, `storage_ata-6g.c:117-146`).
 *
 * The register file is behind `den_boot_mmio`, so this machine is compiled twice
 * and the suite runs these exact functions against a model file
 * (tests/host/boot/test_boot_disk.c). The image differs in one binding.
 */

static uint32_t port_ready(den_boot_disk *disk)
{
    return disk->mmio.read32(disk->mmio.context, DEN_ATA_PIO_READY);
}

static uint16_t port_read_word(den_boot_disk *disk, uint32_t address)
{
    uint32_t spin;

    for (spin = 0u; spin < DEN_ATA_PORT_SPIN_LIMIT; spin++)
    {
        if ((port_ready(disk) & DEN_ATA_READY_ARM) != 0u)
        {
            break;
        }
    }
    if (spin == DEN_ATA_PORT_SPIN_LIMIT)
    {
        /* No arm means no access: reading the register anyway would latch
         * whatever the controller last held. Record it and read nothing. */
        disk->port_timeout = 1u;
        return 0xffffu;
    }
    /* The arm read is the donor's: reading the register latches the word. */
    (void)disk->mmio.read32(disk->mmio.context, address);
    for (spin = 0u; spin < DEN_ATA_PORT_SPIN_LIMIT; spin++)
    {
        if ((port_ready(disk) & DEN_ATA_READY_DATA) != 0u)
        {
            break;
        }
    }
    if (spin == DEN_ATA_PORT_SPIN_LIMIT)
    {
        /* The word was never asserted; RDATA is the previous transfer's. */
        disk->port_timeout = 1u;
        return 0xffffu;
    }
    return (uint16_t)disk->mmio.read32(disk->mmio.context, DEN_ATA_PIO_RDATA);
}

static void port_write_word(den_boot_disk *disk, uint32_t address,
                            uint16_t value)
{
    uint32_t spin;

    for (spin = 0u; spin < DEN_ATA_PORT_SPIN_LIMIT; spin++)
    {
        if ((port_ready(disk) & DEN_ATA_READY_ARM) != 0u)
        {
            break;
        }
    }
    if (spin == DEN_ATA_PORT_SPIN_LIMIT)
    {
        /* An un-armed write is dropped by the controller, so the protocol
         * would otherwise believe a task-file byte had landed. */
        disk->port_timeout = 1u;
        return;
    }
    disk->mmio.write32(disk->mmio.context, address, (uint32_t)value);
}

/* The task file as a port. The controller has a 16-bit data register and the
 * protocol above it reads bytes, so one word is latched and split here. */
uint8_t den_boot_disk_in8(void *context, enum den_ata_reg reg)
{
    den_boot_disk *disk = (den_boot_disk *)context;

    switch (reg)
    {
        case DEN_ATA_REG_DATA:
            if (disk->half == 0u)
            {
                disk->word = port_read_word(disk, DEN_ATA_PIO_DTR);
                disk->half = 1u;
                return (uint8_t)(disk->word & 0xffu);
            }
            disk->half = 0u;
            return (uint8_t)(disk->word >> 8);

        case DEN_ATA_REG_ERROR:
            return (uint8_t)port_read_word(disk, DEN_ATA_PIO_FED);
        case DEN_ATA_REG_COUNT:
            return (uint8_t)port_read_word(disk, DEN_ATA_PIO_SCR);
        case DEN_ATA_REG_LBA0:
            return (uint8_t)port_read_word(disk, DEN_ATA_PIO_LLR);
        case DEN_ATA_REG_LBA1:
            return (uint8_t)port_read_word(disk, DEN_ATA_PIO_LMR);
        case DEN_ATA_REG_LBA2:
            return (uint8_t)port_read_word(disk, DEN_ATA_PIO_LHR);
        case DEN_ATA_REG_LBA3:
            return (uint8_t)port_read_word(disk, DEN_ATA_PIO_DVR);
        case DEN_ATA_REG_STATUS:
            /* The command/status register: a write is a command, a read is the
             * status. */
            return (uint8_t)port_read_word(disk, DEN_ATA_PIO_CSD);
        case DEN_ATA_REG_ALT_STATUS:
            /* Device control when written, the alternate status when read: on
             * this controller that is ATA_PIO_DAD, which is what the donor's
             * RDY/DRQ/ERR polls read (`storage_ata-6g.c:117-146`). */
            return (uint8_t)port_read_word(disk, DEN_ATA_PIO_DAD);
        case DEN_ATA_REG_LAST:
        default:
            return 0xffu;
    }
}

void den_boot_disk_out8(void *context, enum den_ata_reg reg, uint8_t value)
{
    den_boot_disk *disk = (den_boot_disk *)context;

    switch (reg)
    {
        case DEN_ATA_REG_DATA:
            if (disk->half == 0u)
            {
                disk->word = value;
                disk->half = 1u;
                return;
            }
            disk->half = 0u;
            port_write_word(disk, DEN_ATA_PIO_DTR,
                            (uint16_t)(disk->word | ((uint16_t)value << 8)));
            return;

        case DEN_ATA_REG_ERROR:
            port_write_word(disk, DEN_ATA_PIO_FED, value);
            return;
        case DEN_ATA_REG_COUNT:
            port_write_word(disk, DEN_ATA_PIO_SCR, value);
            return;
        case DEN_ATA_REG_LBA0:
            port_write_word(disk, DEN_ATA_PIO_LLR, value);
            return;
        case DEN_ATA_REG_LBA1:
            port_write_word(disk, DEN_ATA_PIO_LMR, value);
            return;
        case DEN_ATA_REG_LBA2:
            port_write_word(disk, DEN_ATA_PIO_LHR, value);
            return;
        case DEN_ATA_REG_LBA3:
            port_write_word(disk, DEN_ATA_PIO_DVR, value);
            return;
        case DEN_ATA_REG_STATUS:
            port_write_word(disk, DEN_ATA_PIO_CSD, value);
            return;
        case DEN_ATA_REG_ALT_STATUS:
            port_write_word(disk, DEN_ATA_PIO_DAD, value);
            return;
        case DEN_ATA_REG_LAST:
        default:
            return;
    }
}

/* The donor reads the task file between accesses rather than sleeping. The
 * 400 ns of §16.6 is written as the CBR read it is made of: on this controller
 * every `ATA_PIO_*` register access must go through the READY handshake, so a
 * raw load of `ATA_PIO_DAD` is not a delay — it is a bus access the controller
 * did not arm (`ata_read_cbr(&ATA_PIO_DAD)`, `storage_ata-6g.c:117-146`). */
void den_boot_disk_settle(void *context)
{
    den_boot_disk *disk = (den_boot_disk *)context;

    (void)port_read_word(disk, DEN_ATA_PIO_DAD);
}

#ifndef DEN_BOOT_HOST

/* Milliseconds of the caller's clock, waited out here. The clock wraps (§1.2),
 * so the difference is unsigned and a wrap costs nothing. */
static void wait_ms(den_ata_clock clock, void *context, uint32_t ms)
{
    uint32_t start = clock(context);

    while ((uint32_t)(clock(context) - start) < ms)
    {
    }
}

/* The donor's power sequence, with the delays it uses and the GPIO pins it
 * sets: PCON7..10 to 0x4444 per nibble selects the ATA function on each pin.
 * The five waits are the donor's (`storage_ata-6g.c:706-715`: HZ/100, HZ/100,
 * HZ/100, HZ/10, HZ/5), copied exactly rather than rounded: §16.6 carries that
 * sequence as the knowledge, and a shorter wait here would be this lane's guess
 * in place of it. */
static den_err ata_power(den_ata_clock clock, void *context)
{
    uint32_t pcon10;
    uint32_t spin;

    den_hw_write32(0x3cf000e0u, 0x44444444u);   /* PCON7 */
    den_hw_write32(0x3cf00100u, 0x44444444u);   /* PCON8 */
    den_hw_write32(0x3cf00120u, 0x44444444u);   /* PCON9 */
    pcon10 = den_hw_read32(0x3cf00140u);        /* PCON10, upper pins kept */
    den_hw_write32(0x3cf00140u, (pcon10 & 0xffff0000u) | 0x00004444u);

    if (den_clock_enable(DEN_BOOT_CLOCK_GATE_ATA) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }

    den_hw_write32(DEN_ATA_CFG, DEN_ATA_CFG_RESET);
    wait_ms(clock, context, 10u);
    den_hw_write32(DEN_ATA_CFG, 0u);
    wait_ms(clock, context, 10u);

    den_hw_write32(DEN_ATA_SWRST, DEN_ATA_SWRST_RESET);
    wait_ms(clock, context, 10u);
    den_hw_write32(DEN_ATA_SWRST, 0u);
    wait_ms(clock, context, 100u);

    den_hw_write32(DEN_ATA_CONTROL, DEN_ATA_CONTROL_ENABLE);
    wait_ms(clock, context, 200u);

    den_hw_write32(DEN_ATA_PIO_TIME, DEN_ATA_PIO_TIMING);
    den_hw_write32(DEN_ATA_PIO_LHR, 0u);
    den_hw_write32(DEN_ATA_CFG, DEN_ATA_CFG_PIO16);

    for (spin = 0u; spin < DEN_ATA_PORT_SPIN_LIMIT; spin++)
    {
        if ((den_hw_read32(DEN_ATA_PIO_READY) & DEN_ATA_READY_ARM) != 0u)
        {
            /* The PIO path below is the only data path this image runs; stop
             * any DMA the previous stage left armed before the first access
             * (`storage_ata-6g.c:945-946`). */
            den_hw_write32(DEN_ATA_COMMAND, DEN_ATA_COMMAND_STOP_DMA);
            return DEN_OK;
        }
    }
    return DEN_ERR_TIMEOUT;
}

den_err den_boot_disk_open(den_boot_disk *disk, den_ata_clock clock,
                           void *clock_context)
{
    struct den_ata_port port;
    den_err err;

    if ((disk == NULL) || (clock == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    err = ata_power(clock, clock_context);
    if (err != DEN_OK)
    {
        return err;
    }

    /* The registers before the port, because the bind's IDENTIFY is the first
     * register access and it goes through this table. */
    disk->mmio.context = NULL;
    disk->mmio.read32 = boot_mmio_read32;
    disk->mmio.write32 = boot_mmio_write32;

    port.context = disk;
    port.in8 = den_boot_disk_in8;
    port.out8 = den_boot_disk_out8;
    port.settle = den_boot_disk_settle;
    return den_boot_disk_bind(disk, port, clock, clock_context);
}

/* The CE-ATA strap, read rather than assumed: some 6Gs are fitted with the
 * CE-ATA variant, and the donor chooses its whole command path on this one
 * bit (`storage_ata-6g.c:1207`). The GPIO clock is opened first because this
 * may run before anything else has, and a gated GPIO block reads as zero. */
uint8_t den_boot_disk_ceata_strap(void)
{
    (void)den_clock_enable(DEN_CLOCK_GATE_GPIO);
    return ((den_hw_read32(DEN_BOOT_PDAT11) & DEN_BOOT_CEATA_STRAP) != 0u) ? 1u
                                                                         : 0u;
}

#else /* DEN_BOOT_HOST */

/* No strap on a host: the model port is an ATA drive, so the diagnostic reads
 * zero and the image's own branch is what a device will prove. */
uint8_t den_boot_disk_ceata_strap(void)
{
    return 0u;
}

#endif /* DEN_BOOT_HOST */
