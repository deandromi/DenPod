/* den_boot_diag.c — see den_boot_diag.h.
 *
 * Three sectors, one of them twice, and the sums that fit in one byte and one
 * grid. Everything here is the seam's own `read`: no cache, no register, no
 * second opinion about whether a sector is valid — the record layer already
 * refused, and this is the picture of what it refused over.
 */
#include "den_boot_diag.h"

#include "den_records.h"

/* The two record sectors the decision was refused over. They are the record
 * layer's numbers, not copies: a record area that moves moves this with it. */
#define DEN_DIAG_HEADER_SECTOR DEN_RECORDS_SECTOR
#define DEN_DIAG_STATE0_SECTOR (DEN_RECORDS_SECTOR + DEN_SEC_STATE0)

/* 8 MiB in 4 KiB units is 0x0800 sectors. The record area is 0x4000 * 512-byte
 * sectors, so the same byte offset read through a 4 KiB sector is this one:
 * 0x4000 * 512 / 4096 == 0x4000 / 8. If the magic is here, the drive or the
 * stage below counted 4 KiB sectors and the record is not missing — it is at an
 * address this build did not ask for. */
#define DEN_DIAG_SECTOR_4K (DEN_RECORDS_SECTOR / 8u)

/* The near-miss window: the eight sectors below the record area and the eight
 * above it, minus the area itself (its own read is `hdr`), and two further
 * LBAs.
 *
 * 0x20000 is the same byte offset as 0x4000 if the *writer* counted 4 KiB
 * sectors: 0x4000 * 4096 == 0x20000 * 512. 0x7E00 is the near sector the bench
 * readings that asked for this grid pointed at; it is a scan address, not a
 * derived one.
 *
 * PROVISIONAL (§14.2): the set is a scan, not a claim about where a record must
 * be. A bit only says the magic was found at one of these, and the panel between
 * two photographs is the evidence that says which. */
#define DEN_DIAG_NEAR_FIRST 0x3ff8u
#define DEN_DIAG_NEAR_LAST 0x4008u
#define DEN_DIAG_NEAR_A 0x7e00u
#define DEN_DIAG_NEAR_B 0x20000u

/* Does `count` bytes of `bytes` begin with `magic`? §13.8 keeps <string.h> out of
 * this image, and a diagnostic is not where a dependency grows. */
static uint8_t begins_with(const uint8_t *bytes, const char *magic,
                           uint32_t count)
{
    uint32_t i;

    for (i = 0u; i < count; i++)
    {
        if (bytes[i] != (uint8_t)magic[i])
        {
            return 0u;
        }
    }
    return 1u;
}

static uint8_t any_nonzero(const uint8_t *bytes, uint32_t count)
{
    uint32_t i;

    for (i = 0u; i < count; i++)
    {
        if (bytes[i] != 0u)
        {
            return 1u;
        }
    }
    return 0u;
}

static uint8_t all_identical(const uint8_t *a, const uint8_t *b, uint32_t count)
{
    uint32_t i;

    for (i = 0u; i < count; i++)
    {
        if (a[i] != b[i])
        {
            return 0u;
        }
    }
    return 1u;
}

/* One sector, one read: 1 when it begins with DENPBOOT. A refused read is a 0,
 * which is the same answer as a sector that does not hold the magic — the bit
 * says "found", and nothing was found. */
static uint8_t sector_finds(den_sector_io *io, den_lba_t sector)
{
    uint8_t block[DEN_SECTOR_BYTES];

    if (io->read(io, sector, 1u, block) != DEN_REFUSE_NONE)
    {
        return 0u;
    }
    return begins_with(block, DEN_HEADER_MAGIC, 8u);
}

void den_boot_diag_probe_raw(den_sector_io *io,
                             den_boot_diag_raw_read raw_read,
                             void *raw_context, den_lba_t sectors,
                             den_boot_diag_report *out)
{
    /* Two sectors of stack, because "the same sector read twice is the same
     * bytes" is a comparison and not a sum. 1 KiB against the 16 KiB stack. */
    uint8_t first[DEN_SECTOR_BYTES];
    uint8_t second[DEN_SECTOR_BYTES];
    den_lba_t scan;
    den_lba_t displayed_sectors = sectors;
    den_refusal first_read;
    uint32_t i;

    if ((io == 0) || (out == 0) || (io->read == 0))
    {
        return;
    }

    out->mbr_sig = 0u;
    out->hdr_ok = 0u;
    out->hdr_magic = 0u;
    out->st0_identical = 0u;
    out->st0_nonzero = 0u;
    out->st0_magic = 0u;
    out->st0_swapped = 0u;
    out->found_0800 = 0u;
    out->found_near = 0u;
    out->sectors_clamped = 0u;
    for (i = 0u; i < 4u; i++)
    {
        out->lba0[i] = 0u;
        out->hdr[i] = 0u;
        out->st0[i] = 0u;
    }
    for (i = 0u; i < 8u; i++)
    {
        out->rows[i][0] = 0u;
        out->rows[i][1] = 0u;
    }

    /* The drive's own first sector: an MBR carries 0x55 0xAA at 510..511, and
     * bytes 0..1 are the first two of whatever boot record is there. A drive
     * that answers all zeroes here did not get a first stage, which is a
     * different fault from a record area that is blank. */
    if (raw_read != 0)
    {
        first_read = raw_read(raw_context, 0u, 1u, first);
    }
    else
    {
        first_read = io->read(io, 0u, 1u, first);
    }
    if (first_read == DEN_REFUSE_NONE)
    {
        out->lba0[0] = first[0];
        out->lba0[1] = first[1];
        out->lba0[2] = first[DEN_SECTOR_BYTES - 2u];
        out->lba0[3] = first[DEN_SECTOR_BYTES - 1u];
        out->mbr_sig = (uint8_t)(((first[DEN_SECTOR_BYTES - 2u] == 0x55u)
                                  && (first[DEN_SECTOR_BYTES - 1u] == 0xaau))
                                     ? 1u
                                     : 0u);
    }

    /* The header the record area should hold. `hdr_ok` is the read and
     * `hdr_magic` is the content; the band draws the second, because a header
     * that read and is not ours is the case this exists for. */
    if (io->read(io, DEN_DIAG_HEADER_SECTOR, 1u, first) == DEN_REFUSE_NONE)
    {
        out->hdr_ok = 1u;
        out->hdr[0] = first[0];
        out->hdr[1] = first[1];
        out->hdr[2] = first[2];
        out->hdr[3] = first[3];
        out->hdr_magic = begins_with(first, DEN_HEADER_MAGIC, 8u);
    }

    /* State0 twice. The first read is what the other three state bits describe;
     * the second is only ever compared. A flash translation that returns two
     * different sectors for one address, or a seam that swaps its buffer between
     * calls, is invisible to one read and plain in two. */
    if (io->read(io, DEN_DIAG_STATE0_SECTOR, 1u, first) == DEN_REFUSE_NONE)
    {
        out->st0[0] = first[0];
        out->st0[1] = first[1];
        out->st0[2] = first[2];
        out->st0[3] = first[3];
        out->st0_nonzero = any_nonzero(first, DEN_SECTOR_BYTES);
        out->st0_magic = begins_with(first, DEN_STATE_MAGIC, 8u);
        out->st0_swapped = begins_with(first, "EDPN", 4u);

        if (io->read(io, DEN_DIAG_STATE0_SECTOR, 1u, second) == DEN_REFUSE_NONE)
        {
            out->st0_identical = all_identical(first, second, DEN_SECTOR_BYTES);
        }
    }

    /* Where else the header magic is. The 4 KiB form first, because it is the
     * one with an arithmetic reason behind it; then the near window. */
    out->found_0800 = sector_finds(io, DEN_DIAG_SECTOR_4K);
    for (scan = DEN_DIAG_NEAR_FIRST; scan <= DEN_DIAG_NEAR_LAST; scan++)
    {
        if (scan == DEN_DIAG_HEADER_SECTOR)
        {
            continue;
        }
        if (sector_finds(io, scan) != 0u)
        {
            out->found_near = 1u;
            break;
        }
    }
    if ((out->found_near == 0u) && (sector_finds(io, DEN_DIAG_NEAR_A) != 0u))
    {
        out->found_near = 1u;
    }
    if ((out->found_near == 0u) && (sector_finds(io, DEN_DIAG_NEAR_B) != 0u))
    {
        out->found_near = 1u;
    }

    /* The grid: the sixteen bytes the picture shows, in the order it shows them.
     * The sector count is last so the grid's bottom two rows are the drive's own
     * size — the number a wrong unit changes first. */
    out->rows[0][0] = out->lba0[0];
    out->rows[0][1] = out->lba0[1];
    out->rows[1][0] = out->lba0[2];
    out->rows[1][1] = out->lba0[3];
    out->rows[2][0] = out->hdr[0];
    out->rows[2][1] = out->hdr[1];
    out->rows[3][0] = out->hdr[2];
    out->rows[3][1] = out->hdr[3];
    out->rows[4][0] = out->st0[0];
    out->rows[4][1] = out->st0[1];
    out->rows[5][0] = out->st0[2];
    out->rows[5][1] = out->st0[3];
    if (displayed_sectors > (den_lba_t)0xffffffffu)
    {
        displayed_sectors = (den_lba_t)0xffffffffu;
        out->sectors_clamped = 1u;
    }
    out->rows[6][0] = (uint8_t)((displayed_sectors >> 24) & 0xffu);
    out->rows[6][1] = (uint8_t)((displayed_sectors >> 16) & 0xffu);
    out->rows[7][0] = (uint8_t)((displayed_sectors >> 8) & 0xffu);
    out->rows[7][1] = (uint8_t)(displayed_sectors & 0xffu);

    out->diag = (uint8_t)(((out->hdr_magic != 0u) ? 0x40u : 0u)
                          | ((out->found_0800 != 0u) ? 0x20u : 0u)
                          | ((out->found_near != 0u) ? 0x10u : 0u)
                          | ((out->st0_identical != 0u) ? 0x08u : 0u)
                          | ((out->mbr_sig != 0u) ? 0x04u : 0u)
                          | ((out->st0_nonzero != 0u) ? 0x02u : 0u)
                          | 0x01u);
}

void den_boot_diag_probe(den_sector_io *io, den_lba_t sectors,
                         den_boot_diag_report *out)
{
    den_boot_diag_probe_raw(io, 0, 0, sectors, out);
}
