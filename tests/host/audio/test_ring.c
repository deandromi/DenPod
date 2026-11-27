/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * test_ring.c — §12.9's bookkeeping.
 *
 * The properties that matter, in the order a bug would hurt:
 *
 *   1. The producer is never handed a chunk the consumer has not released.
 *      Everything else is an optimisation; this one is the music.
 *   2. The mask is the modulo. Checked against `%` for every index a long run
 *      reaches, at five ring sizes — the suite may divide, the module may not.
 *   3. Occupancy is a difference, so the 32-bit wrap is not a special case. The
 *      arithmetic is proved as a pure function, because filling a ring four
 *      billion times is not a test, it is a wait.
 *   4. Full and empty refuse rather than wrap.
 */
#include "den_test.h"

#include "den_audio_ring.h"

static int test_init_refuses_what_is_not_a_power_of_two(void)
{
    den_audio_ring ring;

    CHECK_EQ(den_audio_ring_init(&ring, 2u), 1);
    CHECK_EQ(den_audio_ring_init(&ring, 4u), 1);
    CHECK_EQ(den_audio_ring_init(&ring, 1024u), 1);
    CHECK_EQ(den_audio_ring_init(&ring, 0u), 0);
    CHECK_EQ(den_audio_ring_init(&ring, 1u), 0);
    CHECK_EQ(den_audio_ring_init(&ring, 3u), 0);
    CHECK_EQ(den_audio_ring_init(&ring, 6u), 0);
    CHECK_EQ(den_audio_ring_init(&ring, 1000u), 0);
    CHECK_EQ(den_audio_ring_init(0, 8u), 0);
    return 0;
}

static int test_the_mask_is_the_modulo(void)
{
    static const uint32_t k_chunks[] = { 2u, 4u, 8u, 256u, 1024u };
    unsigned c;

    for (c = 0u; c < (unsigned)(sizeof(k_chunks) / sizeof(k_chunks[0])); c++) {
        den_audio_ring ring;
        uint32_t i;

        CHECK_EQ(den_audio_ring_init(&ring, k_chunks[c]), 1);
        for (i = 0u; i < 4096u; i++) {
            uint32_t index = 0u;

            CHECK_EQ(den_audio_ring_next_write(&ring, &index), 1);
            /* The suite is allowed a divide; the module is not. */
            CHECK_EQ(index, i % k_chunks[c]);
            CHECK_EQ(den_audio_ring_publish(&ring), 1);
            CHECK_EQ(den_audio_ring_consume(&ring), 1);
        }
    }
    return 0;
}

static int test_the_producer_waits_for_the_consumer(void)
{
    den_audio_ring ring;
    uint32_t index = 0u;

    CHECK_EQ(den_audio_ring_init(&ring, 2u), 1);
    CHECK_EQ(den_audio_ring_filled(&ring), 0u);
    CHECK_EQ(den_audio_ring_space(&ring), 2u);

    /* Fill both chunks: the DMA is now playing 0 and 1 is queued. */
    CHECK_EQ(den_audio_ring_next_write(&ring, &index), 1);
    CHECK_EQ(index, 0u);
    CHECK_EQ(den_audio_ring_publish(&ring), 1);
    CHECK_EQ(den_audio_ring_next_write(&ring, &index), 1);
    CHECK_EQ(index, 1u);
    CHECK_EQ(den_audio_ring_publish(&ring), 1);
    CHECK_EQ(den_audio_ring_filled(&ring), 2u);

    /* Full: the producer is refused, and refused again. A ring that wrapped here
     * would overwrite the chunk the DMA is reading. */
    CHECK_EQ(den_audio_ring_next_write(&ring, &index), 0);
    CHECK_EQ(den_audio_ring_publish(&ring), 0);
    CHECK_EQ(den_audio_ring_filled(&ring), 2u);

    /* The DMA finishes chunk 0, so chunk 0 becomes the producer's next target —
     * and chunk 1, which is still queued, does not. */
    CHECK_EQ(den_audio_ring_next_read(&ring, &index), 1);
    CHECK_EQ(index, 0u);
    CHECK_EQ(den_audio_ring_consume(&ring), 1);
    CHECK_EQ(den_audio_ring_next_write(&ring, &index), 1);
    CHECK_EQ(index, 0u);
    CHECK_EQ(den_audio_ring_publish(&ring), 1);
    CHECK_EQ(den_audio_ring_filled(&ring), 2u);
    return 0;
}

static int test_empty_refuses(void)
{
    den_audio_ring ring;
    uint32_t index = 99u;

    CHECK_EQ(den_audio_ring_init(&ring, 8u), 1);
    CHECK_EQ(den_audio_ring_next_read(&ring, &index), 0);
    CHECK_EQ(index, 99u); /* untouched when there is nothing to read */
    CHECK_EQ(den_audio_ring_consume(&ring), 0);
    CHECK_EQ(den_audio_ring_filled(&ring), 0u);
    CHECK_EQ(den_audio_ring_space(&ring), 8u);
    return 0;
}

static int test_a_million_cycles_stay_within_the_ring(void)
{
    den_audio_ring ring;
    uint32_t i;

    CHECK_EQ(den_audio_ring_init(&ring, 16u), 1);
    for (i = 0u; i < 1000000u; i++) {
        uint32_t index = 0u;
        const uint32_t filled = den_audio_ring_filled(&ring);

        CHECK_EQ(filled + den_audio_ring_space(&ring), 16u);

        if ((filled < 16u) && ((i % 3u) != 0u)) {
            /* The producer runs two steps for every one the consumer takes, so
             * the ring fills, stalls at full, and drains — which is the shape
             * of a refill against a disk that is slower than the decoder. */
            CHECK_EQ(den_audio_ring_next_write(&ring, &index), 1);
            CHECK(index < 16u);
            CHECK_EQ(den_audio_ring_publish(&ring), 1);
        } else if (filled > 0u) {
            CHECK_EQ(den_audio_ring_next_read(&ring, &index), 1);
            CHECK(index < 16u);
            CHECK_EQ(den_audio_ring_consume(&ring), 1);
        } else {
            /* Empty and this step wanted to read: the module is right to refuse
             * and the loop simply waits for the next one. */
            CHECK_EQ(den_audio_ring_next_read(&ring, &index), 0);
        }
        CHECK(den_audio_ring_filled(&ring) <= 16u);
    }
    return 0;
}

static int test_the_wrap_is_not_a_special_case(void)
{
    /* Occupancy is write - read, and both are free-running: this is the pair
     * that would break if occupancy were a comparison instead of a difference. */
    CHECK_EQ(den_audio_ring_difference(0u, 0u), 0u);
    CHECK_EQ(den_audio_ring_difference(5u, 0u), 5u);
    CHECK_EQ(den_audio_ring_difference(5u, 4294967294u), 7u);
    CHECK_EQ(den_audio_ring_difference(0u, 4294967295u), 1u);
    CHECK_EQ(den_audio_ring_difference(4294967295u, 4294967294u), 1u);
    /* Full ring across the wrap: 8 published on top of 2^32 - 4 released. */
    CHECK_EQ(den_audio_ring_difference(3u, 4294967291u), 8u);
    return 0;
}

static int test_null_is_survivable(void)
{
    uint32_t index = 7u;
    den_audio_ring fresh = { 0u, 0u, 0u, 0u };

    CHECK_EQ(den_audio_ring_chunks(0), 0u);
    CHECK_EQ(den_audio_ring_filled(0), 0u);
    CHECK_EQ(den_audio_ring_space(0), 0u);
    CHECK_EQ(den_audio_ring_next_write(0, &index), 0);
    CHECK_EQ(den_audio_ring_next_read(0, &index), 0);
    CHECK_EQ(den_audio_ring_publish(0), 0);
    CHECK_EQ(den_audio_ring_consume(0), 0);
    CHECK_EQ(index, 7u);
    /* An uninitialised ring has no space, so it never hands out a chunk. */
    CHECK_EQ(den_audio_ring_space(&fresh), 0u);
    CHECK_EQ(den_audio_ring_next_write(&fresh, &index), 0);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "init refuses what is not a power of two", test_init_refuses_what_is_not_a_power_of_two },
        { "the mask is the modulo", test_the_mask_is_the_modulo },
        { "the producer waits for the consumer", test_the_producer_waits_for_the_consumer },
        { "empty refuses", test_empty_refuses },
        { "a million cycles stay within the ring", test_a_million_cycles_stay_within_the_ring },
        { "the wrap is not a special case", test_the_wrap_is_not_a_special_case },
        { "null is survivable", test_null_is_survivable },
    };

    return den_test_run("audio ring", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
