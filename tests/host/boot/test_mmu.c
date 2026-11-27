/* Host suite: the section table of §12.4.
 *
 * The table is data, and data can be read on a Mac. That is the whole reason
 * den_mmu_build() is C and only den_mmu_enable() is assembly: the three
 * promises §12.4 makes — DRAM cached, peripherals uncached, DRAM again at
 * +0x40000000 uncached — are checked here, entry by entry, instead of being
 * argued about in a comment.
 */
#include <stdint.h>

#include "den_board.h"
#include "den_mmu.h"
#include "den_test.h"

#define SECTION_OF(address) ((uint32_t)(address) >> 20)

/* ARMv5 section descriptor, as den_mmu.c builds it. Source: Rockbox
 * `mmu-arm.S` map_section(), which sets pa | flags | 0x410 | 0x2. */
#define DESCRIPTOR_FLAGS 0x00000412u
#define CACHED 0x0000000cu

static uint32_t table[DEN_MMU_SECTION_COUNT];

static uint32_t expect(uint32_t physical, int cached)
{
    return (physical & 0xfff00000u) | DESCRIPTOR_FLAGS |
           (cached ? CACHED : 0u);
}

static int case_spots(void)
{
    /* Virtual 0x0 is the vector page, not itself. The donor gets the same
     * result from MIUCON's remap bit; this table is the one mechanism. */
    CHECK_EQ(table[0], expect(DEN_BOARD_VECTOR_BASE, 1));

    /* SRAM and DRAM, identity and cached. */
    CHECK_EQ(table[SECTION_OF(DEN_BOARD_IRAM0_BASE)],
             expect(DEN_BOARD_IRAM0_BASE, 1));
    CHECK_EQ(table[SECTION_OF(DEN_BOARD_IMAGE_BASE)], expect(0x22000000u, 1));
    CHECK_EQ(table[SECTION_OF(DEN_BOARD_DRAM_BASE)],
             expect(DEN_BOARD_DRAM_BASE, 1));
    CHECK_EQ(table[0x37fu], expect(0x37f00000u, 1));

    /* The peripheral window, uncached. */
    CHECK_EQ(table[0x380u], expect(0x38000000u, 0));
    CHECK_EQ(table[SECTION_OF(DEN_BOARD_CLK_BASE)], expect(0x3c500000u, 0));
    CHECK_EQ(table[0x3ffu], expect(0x3ff00000u, 0));

    /* DRAM again at +0x40000000, uncached: the alias of §12.4 and §12.9. */
    CHECK_EQ(table[0x400u], expect(0x00000000u, 0));
    CHECK_EQ(table[0x480u], expect(0x08000000u, 0));
    CHECK_EQ(table[0x77fu], expect(0x37f00000u, 0));

    /* Above the alias nothing is mapped: a touch is an abort. */
    CHECK_EQ(table[0x780u], 0u);
    CHECK_EQ(table[0xfffu], 0u);
    return 0;
}

static int case_every_section(void)
{
    uint32_t section;
    uint32_t cached_count = 0u;
    uint32_t alias_count = 0u;
    uint32_t fault_count = 0u;

    for (section = 0u; section < DEN_MMU_SECTION_COUNT; ++section) {
        uint32_t entry = table[section];

        if (entry == 0u) {
            ++fault_count;
            CHECK(section >= 0x780u);
            continue;
        }

        /* Every mapped entry is a section, not a page table. */
        CHECK_EQ(entry & 0x3u, 0x2u);
        /* Supervisor read/write, no user access: bits 11:10 are one. */
        CHECK_EQ(entry & 0x00000c00u, 0x00000400u);
        /* Bit 4 is set in every example on this core; keep it. */
        CHECK_EQ(entry & 0x10u, 0x10u);

        if ((entry & CACHED) != 0u) {
            ++cached_count;
            /* Everything cacheable is below the peripheral window. */
            CHECK(section < 0x380u);
            /* C without B is a write-through DRAM, which no one wants. */
            CHECK_EQ(entry & CACHED, CACHED);
        }

        if (section >= 0x400u) {
            ++alias_count;
            CHECK_EQ((entry & 0xfff00000u) >> 20, section - 0x400u);
        }
    }

    /* 0x380 cached, 0x80 peripheral, 0x380 aliased, 0x880 unmapped. */
    CHECK_EQ(cached_count, 0x380u);
    CHECK_EQ(alias_count, 0x380u);
    CHECK_EQ(fault_count, 0x880u);
    return 0;
}

static int case_identity_below_the_window(void)
{
    uint32_t section;

    for (section = 1u; section < 0x380u; ++section) {
        CHECK_EQ((table[section] & 0xfff00000u) >> 20, section);
    }
    return 0;
}

static const struct den_test_case cases[] = {
    {"the three promises", case_spots},
    {"every section", case_every_section},
    {"identity below the window", case_identity_below_the_window},
};

int main(void)
{
    den_mmu_build(table);
    return den_test_run("mmu", cases, (int)(sizeof(cases) / sizeof(cases[0])));
}
