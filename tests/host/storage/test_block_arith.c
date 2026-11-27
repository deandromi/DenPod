/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The arithmetic of §9.8, as a suite.
 *
 * The old tree learned this lesson at the 128 GiB mark; the new ceiling is one
 * bit higher, and the failure mode is silent: a 32-bit intermediate turns the
 * top half of a drive into sector zero without an error anywhere. So the cases
 * below are the boundaries where 32 bits stop, and 8 billion is the number the
 * design actually claims.
 */
#include "den_block.h"
#include "storage_test.h"

static int test_offset_past_32_bits(void)
{
    /* classically wrong: 1u << 32 is 0 on a 32-bit int */
    CHECK_U64(den_block_offset(0ull), 0ull);
    CHECK_U64(den_block_offset(1ull), 512ull);
    CHECK_U64(den_block_offset(0x7fffffffull), 0xfffffffe00ull);
    CHECK_U64(den_block_offset(0x80000000ull), 0x10000000000ull);
    CHECK_U64(den_block_offset(0xffffffffull), 0x1fffffffe00ull);
    CHECK_U64(den_block_offset(0x100000000ull), 0x20000000000ull);
    CHECK_U64(den_block_offset(0x100000001ull), 0x20000000200ull);
    return 0;
}

static int test_four_terabytes(void)
{
    const den_lba_t sectors = DEN_BLOCK_4TB_SECTORS; /* 8,000,000,000 */
    den_offset_t end = 0;
    den_lba_t back = 0;

    /* 4 TB = 8e9 * 512 = 4.096e12 bytes; a 32-bit product is 0 here. */
    CHECK_U64(den_block_offset(sectors), 4096000000000ull);
    CHECK_U64(den_block_span_end(sectors - 1ull, 1u, &end), true);
    CHECK_U64(end, 4096000000000ull);
    CHECK(den_block_offset_of(end, &back));
    CHECK_U64(back, sectors);
    CHECK(den_block_offset_of(end - 1ull, &back) == false);
    return 0;
}

static int test_span_end_refuses_overflow(void)
{
    den_offset_t end = 0;

    /* The last sector and one more wraps 2^64/512; both must be refused. */
    CHECK_U64(den_block_span_end(DEN_BLOCK_LBA48_LIMIT - 1ull, 1u, &end), true);
    CHECK_U64(den_block_span_end(DEN_BLOCK_LBA48_LIMIT - 1ull, 2u, &end), false);
    CHECK_U64(den_block_span_end(DEN_BLOCK_LBA48_LIMIT, 1u, &end), false);
    CHECK_U64(den_block_span_end(0xffffffffull, 256u, &end), true);
    CHECK_U64(end, 0x2000001fe00ull);
    return 0;
}

static int test_range_within(void)
{
    const den_lba_t limit = DEN_BLOCK_4TB_SECTORS;

    CHECK(den_block_range_within(0, 0, limit));
    CHECK(den_block_range_within(0, 256, limit));
    CHECK(den_block_range_within(limit - 1ull, 1u, limit));
    CHECK(!den_block_range_within(limit - 1ull, 2u, limit));
    CHECK(!den_block_range_within(limit, 1u, limit));
    CHECK(den_block_range_within(limit, 0, limit));
    CHECK(!den_block_range_within(limit + 1ull, 0, limit));
    /* A limit past LBA48 is clamped rather than trusted. */
    CHECK(!den_block_range_within(DEN_BLOCK_LBA48_LIMIT, 1u,
                                  DEN_BLOCK_LBA48_LIMIT + 4096ull));
    return 0;
}

static int test_sectors_for(void)
{
    CHECK_U64(den_block_sectors_for(0), 0);
    CHECK_U64(den_block_sectors_for(1), 1);
    CHECK_U64(den_block_sectors_for(511), 1);
    CHECK_U64(den_block_sectors_for(512), 1);
    CHECK_U64(den_block_sectors_for(513), 2);
    /* 4 TB back to sectors: a 32-bit return would read as 0. */
    CHECK_U64(den_block_sectors_for(4096000000000ull), DEN_BLOCK_4TB_SECTORS);
    CHECK_U64(den_block_sectors_for(4096000000001ull), DEN_BLOCK_4TB_SECTORS + 1ull);
    return 0;
}

static int test_transfer_sectors(void)
{
    CHECK_U64(den_block_transfer_sectors(0, 128), 0);
    CHECK_U64(den_block_transfer_sectors(512, 128), 1);
    CHECK_U64(den_block_transfer_sectors(128 * 512, 128), 128);
    CHECK_U64(den_block_transfer_sectors(129 * 512, 128), 128);
    /* 256 is the ceiling, and the task file writes it as zero. */
    CHECK_U64(den_block_transfer_sectors(100000 * 512, 4096), 256);
    CHECK_U64(den_block_transfer_sectors(512, 0), 0);
    CHECK_U64(den_block_transfer_sectors(512, 1), 1);
    return 0;
}

static int test_lba48_split(void)
{
    uint8_t task[6];

    den_block_split_lba48(0ull, task);
    CHECK_U64(task[0], 0); CHECK_U64(task[1], 0); CHECK_U64(task[2], 0);
    CHECK_U64(task[3], 0); CHECK_U64(task[4], 0); CHECK_U64(task[5], 0);

    den_block_split_lba48(0x0102030405ull, task);
    CHECK_U64(task[0], 0x05); CHECK_U64(task[1], 0x04); CHECK_U64(task[2], 0x03);
    CHECK_U64(task[3], 0x02); CHECK_U64(task[4], 0x01); CHECK_U64(task[5], 0x00);

    /* The sector where a 32-bit port would have wrapped to zero. */
    den_block_split_lba48(0x100000000ull, task);
    CHECK_U64(task[0], 0); CHECK_U64(task[1], 0); CHECK_U64(task[2], 0);
    CHECK_U64(task[3], 0); CHECK_U64(task[4], 1); CHECK_U64(task[5], 0);

    den_block_split_lba48(DEN_BLOCK_LBA48_LIMIT - 1ull, task);
    CHECK_U64(task[0], 0xff); CHECK_U64(task[1], 0xff); CHECK_U64(task[2], 0xff);
    CHECK_U64(task[3], 0xff); CHECK_U64(task[4], 0xff); CHECK_U64(task[5], 0xff);
    return 0;
}

static int test_lba48_join_round_trips(void)
{
    uint8_t task[6];
    den_lba_t values[6];
    unsigned int i;

    values[0] = 0ull;
    values[1] = 1ull;
    values[2] = 0xffffffffull;
    values[3] = 0x100000000ull;
    values[4] = DEN_BLOCK_4TB_SECTORS - 1ull;
    values[5] = DEN_BLOCK_LBA48_LIMIT - 1ull;
    for (i = 0; i < 6u; ++i) {
        den_block_split_lba48(values[i], task);
        CHECK_U64(den_block_join_lba48(task), values[i]);
    }
    return 0;
}

/*
 * The long walk: every sector of a 4 TB drive, stepped so the whole range is
 * covered without eight billion iterations. If any step used 32 bits, the
 * offset would not be strictly increasing.
 *
 * Bound: 8,000,000,016 / 65536 + 2 steps, run in the host suite (§14.9).
 */
static int test_eight_billion_sectors_increase(void)
{
    const den_lba_t stride = 65536ull;
    den_lba_t sector;
    den_offset_t previous = 0;

    for (sector = 0; sector <= DEN_BLOCK_4TB_SECTORS; sector += stride) {
        den_offset_t offset = den_block_offset(sector);
        if (sector != 0)
            CHECK(offset > previous);
        CHECK_U64(offset, sector * 512ull);
        previous = offset;
    }
    /* The last sector is covered by its own step, not by the stride. */
    CHECK(den_block_offset(DEN_BLOCK_4TB_SECTORS - 1ull) > previous);
    return 0;
}

int main(void)
{
    static const struct storage_case cases[] = {
        { "offset past 32 bits", test_offset_past_32_bits },
        { "four terabytes", test_four_terabytes },
        { "span end refuses overflow", test_span_end_refuses_overflow },
        { "range within", test_range_within },
        { "sectors for bytes", test_sectors_for },
        { "transfer sectors", test_transfer_sectors },
        { "lba48 split", test_lba48_split },
        { "lba48 join round trips", test_lba48_join_round_trips },
        { "eight billion sectors increase", test_eight_billion_sectors_increase },
    };
    return storage_run("block", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
