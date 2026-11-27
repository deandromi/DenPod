/* DenPod HAL — the section table of §12.4. See den_mmu.h for why it exists. */
#include <stdint.h>

#include "den_board.h"
#include "den_mmu.h"

/* ARMv5 short-descriptor section (§13.4's table format, ARM ARM):
 *   bits 1:0   0b10      section, not a coarse or fine page table
 *   bit  4     1         implementation defined, set to 1 in every example
 *                        on this core including the donor's map_section()
 *   bits 11:10 0b11      access permission: supervisor read/write, no user
 *                        access. There is no user mode in this firmware.
 *   bit  3     B         write buffer
 *   bit  2     C         cacheable
 * Source: Rockbox `firmware/target/arm/mmu-arm.S` map_section(), which sets
 * pa | flags | 0x410 | 0x2 and passes CACHE_ALL = 0x0C for cached sections.
 */
#define DEN_SECTION_BASE 0x00000412u
#define DEN_SECTION_CACHED_BIT 0x00000004u
#define DEN_SECTION_BUFFERED_BIT 0x00000008u

#define DEN_MIB_SHIFT 20u
#define DEN_SECTION_BYTES 0x00100000u

/* The three boundaries of §12.4's map, as section numbers. */
#define DEN_SECTIONS_CACHED (DEN_BOARD_IO_BASE >> DEN_MIB_SHIFT) /* 0x380 */
#define DEN_SECTIONS_IO \
    ((DEN_BOARD_IO_BASE + DEN_BOARD_IO_SIZE) >> DEN_MIB_SHIFT)    /* 0x400 */
/* The alias mirrors everything *below the peripheral window* at +0x40000000,
 * so it is 0x380 sections long, not the whole 1 GiB the offset suggests:
 * 0x400 .. 0x780. Writing the offset's size here instead of its first
 * section was the first bug this table had, and the host suite caught it. */
#define DEN_SECTIONS_ALIAS (DEN_SECTIONS_IO + DEN_SECTIONS_CACHED) /* 0x780 */

static uint32_t den_section_descriptor(uint32_t section)
{
    uint32_t physical;
    uint32_t flags;

    if (section == 0u) {
        /* Virtual 0x0 holds the exception vectors, so it points at the
         * vector page rather than at itself. The donor makes the same thing
         * happen with MIUCON's remap bit; doing it in the table keeps one
         * mechanism instead of two, and leaves a boot register we cannot
         * read on a bench alone. */
        physical = DEN_BOARD_VECTOR_BASE;
        flags = DEN_SECTION_CACHED_BIT | DEN_SECTION_BUFFERED_BIT;
    } else if (section < DEN_SECTIONS_CACHED) {
        /* SRAM and DRAM, identity mapped, cached (§12.4). */
        physical = section << DEN_MIB_SHIFT;
        flags = DEN_SECTION_CACHED_BIT | DEN_SECTION_BUFFERED_BIT;
    } else if (section < DEN_SECTIONS_IO) {
        /* The peripheral window, uncached (§12.4). */
        physical = section << DEN_MIB_SHIFT;
        flags = 0u;
    } else if (section < DEN_SECTIONS_ALIAS) {
        /* Everything below the peripheral window, again, at +0x40000000,
         * uncached: the alias of §12.4 and §12.9. */
        physical = (section - DEN_SECTIONS_IO) << DEN_MIB_SHIFT;
        flags = 0u;
    } else {
        /* Unmapped. A touch is a data abort, which is the answer we want
         * from a bug rather than a silent write into nothing. */
        return 0u;
    }

    return physical | DEN_SECTION_BASE | flags;
}

void den_mmu_build(uint32_t *table)
{
    uint32_t section;

    for (section = 0u; section < DEN_MMU_SECTION_COUNT; ++section) {
        table[section] = den_section_descriptor(section);
    }
}
