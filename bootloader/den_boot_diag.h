/* den_boot_diag.h — what step 4 saw, read back through its own sector seam.
 *
 * §10.5's decision has one refusal whose cause is not a return value: the state
 * read refused to call either copy valid, so there is no slot to try and the
 * picture has to say why. `den_boot_splash_code`'s third band carries eight
 * bits, and until this module those bits were three yes/no answers about one
 * sector. A device on a bench needs more than that: whether the *drive's* first
 * sector looks like a disk at all, whether the record area is where this build
 * thinks it is, and whether a read of it is stable.
 *
 * So the probe reads the sectors the decision was refused over — twice, where a
 * second read can say something a first cannot — and fills three things:
 *
 *   - `diag`, the eight bits the third band draws, MSB first;
 *   - `rows`, the sixteen bytes the grid above the mark draws, two per row;
 *   - the individual flags below, because a host suite can assert a cause and
 *     the band can only assert that some cause happened.
 *
 * It is deliberately not part of `den_boot_flow`: the decision does not consult
 * this, and a diagnostic that can change the decision is a second decision. The
 * caller runs this on the way to a refusal with the same `den_sector_io` the
 * decision used, so its reads are the seam's own and a failing read is data
 * rather than a second refusal (§12.12: a refusal is one place).
 *
 * Layer: 4 (bootloader), reading layer 3's sector seam like every other boot
 * module. No register, no address, no allocation.
 */
#ifndef DEN_BOOT_DIAG_H
#define DEN_BOOT_DIAG_H

#include <stdint.h>

#include "den_block.h"
#include "den_sector_io.h"

typedef struct den_boot_diag_report
{
    /* The four bytes of each sector that the grid shows. lba0 is the drive's own
     * sector 0: its first two bytes and its MBR signature; hdr and st0 are the
     * first four bytes of the record area's header and state0 sectors. */
    uint8_t lba0[4];            /* bytes 0, 1, 510, 511 */
    uint8_t hdr[4];             /* bytes 0..3 of DEN_RECORDS_SECTOR */
    uint8_t st0[4];             /* bytes 0..3 of the first state0 read */

    /* What the reads said. Each is 1 or 0; every one of them is filled even when
     * the read that would set it refused, so a caller never reads stale bits. */
    uint8_t mbr_sig;            /* lba0[2..3] == 0x55, 0xAA */
    uint8_t hdr_ok;             /* the header sector read at all */
    uint8_t hdr_magic;          /* it begins with DENPBOOT */
    uint8_t st0_identical;      /* two reads of state0 returned all 512 same bytes */
    uint8_t st0_nonzero;        /* the first state0 read has any non-zero byte */
    uint8_t st0_magic;          /* it begins with DENPSTAT */
    uint8_t st0_swapped;        /* it begins with EDPN: a byte-swapped read */
    uint8_t found_0800;         /* DENPBOOT at 0x0800, the record area at 4 KiB */
    uint8_t found_near;         /* DENPBOOT in the near set below */
    uint8_t sectors_clamped;    /* capacity exceeded the grid's 32 bits */

    /* The third band, as drawn: bit 7 is 0 so this form is never the loaded-state
     * form (whose bit 7 is 1), bit 6 hdr_magic, bit 5 found_0800, bit 4
     * found_near, bit 3 st0_identical, bit 2 mbr_sig, bit 1 st0_nonzero, and
     * bit 0 the build sentinel, so a band is never all hairline. */
    uint8_t diag;

    /* The grid above the mark: eight rows of two bytes, MSB first. Row 0 is
     * lba0[0..1], 1 lba0[2..3], 2 hdr[0..1], 3 hdr[2..3], 4 st0[0..1],
     * 5 st0[2..3], 6 the displayed sector count's bytes 3 and 2, 7 its bytes
     * 1 and 0. A count above 32 bits is saturated at 0xFFFFFFFF and marked by
     * sectors_clamped rather than wrapped. The first byte of a row is the
     * left-hand group of pips, the second the right; within a group bit 7 is
     * leftmost. */
    uint8_t rows[8][2];
} den_boot_diag_report;

/* Read the record area's own sectors and fill `out`. `sectors` is the drive's
 * addressable count, which is the last row of the grid (and the one number that
 * says whether a 4 KiB-unit misreading of the capacity is the cause).
 *
 * Every read goes through `io->read`; a refusal leaves that part of the report
 * zeroed and is not returned, because this function runs on the way to a refusal
 * that has already been decided. A NULL `io` or `out` is ignored. */
void den_boot_diag_probe(den_sector_io *io, den_lba_t sectors,
                         den_boot_diag_report *out);

/* The production form with a separate physical-LBA read for the drive's own
 * sector 0. Record-area reads still use `io`; only LBA0 uses `raw_read`.
 * A NULL raw_read falls back to `io->read`, which is what the host wrapper
 * above uses. */
typedef den_refusal (*den_boot_diag_raw_read)(void *context, uint64_t sector,
                                              uint32_t count, uint8_t *into);
void den_boot_diag_probe_raw(den_sector_io *io,
                             den_boot_diag_raw_read raw_read,
                             void *raw_context, den_lba_t sectors,
                             den_boot_diag_report *out);

#endif /* DEN_BOOT_DIAG_H */
