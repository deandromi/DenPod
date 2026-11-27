/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * test_gain.c — §11.11's rule, and §11.2's claim that depends on it.
 *
 * Two things are proved here that a reader should be able to check by reading
 * the assertions rather than the implementation:
 *
 *   1. In bypass the block is *byte-identical* afterwards, for a block that
 *      covers the whole int16 range, and the multiply counter did not move. "No
 *      multiply" is therefore a counted fact, not a claim about intent.
 *   2. Out of bypass every sample is the arithmetic of den_audio_fixed.h and the
 *      counter moved by exactly the number of samples — so the counter is a
 *      truthful counter and not a decoration (§14.10).
 */
#include "den_test.h"

#include "den_audio_fixed.h"
#include "den_audio_gain.h"

#define BLOCK 512

static int16_t s_block[BLOCK];
static int16_t s_copy[BLOCK];

/* A deterministic sweep of the whole range, so a block that misses saturation
 * and a block that hits it are both in the suite. No allocation, no clock, no
 * rand(): a suite that cannot be re-run identically is not evidence (§14.11's
 * reasoning, applied to tests). */
static void fill_block(void)
{
    uint32_t state = 0x12345678u;
    uint32_t i;

    for (i = 0; i < BLOCK; i++) {
        state = (state * 1103515245u) + 12345u;
        /* Every fourth sample is an extreme, because the interesting failures
         * live at the ends and a random draw reaches them once in 65,536. */
        if ((i % 4u) == 0u) {
            s_block[i] = ((i % 8u) == 0u) ? (int16_t)DEN_AUDIO_MIN16
                                          : (int16_t)DEN_AUDIO_MAX16;
        } else {
            s_block[i] = (int16_t)(state >> 16);
        }
        s_copy[i] = s_block[i];
    }
}

static int test_init_is_unity_and_bypassed(void)
{
    den_audio_gain gain;

    den_audio_gain_init(&gain);
    CHECK_EQ(gain.gain_q30, DEN_AUDIO_UNITY_Q30);
    CHECK_EQ(gain.bypass, 1);
    CHECK_EQ(den_audio_gain_multiplies(&gain), 0);
    return 0;
}

static int test_bypass_touches_nothing(void)
{
    den_audio_gain gain;
    uint32_t i;

    fill_block();
    den_audio_gain_init(&gain);
    CHECK_EQ(den_audio_gain_apply(&gain, s_block, BLOCK), BLOCK);

    for (i = 0; i < BLOCK; i++) {
        if (s_block[i] != s_copy[i]) {
            return 1;
        }
    }
    /* §11.11, as a number: zero multiplies, not "a multiply by one". */
    CHECK_EQ(den_audio_gain_multiplies(&gain), 0);
    return 0;
}

static int test_unity_after_a_real_gain_skips_again(void)
{
    den_audio_gain gain;

    fill_block();
    den_audio_gain_init(&gain);
    CHECK_EQ(den_audio_gain_set(&gain, DEN_AUDIO_UNITY_Q30 / 2), 1);
    CHECK_EQ(gain.bypass, 0);
    CHECK_EQ(den_audio_gain_apply(&gain, s_block, BLOCK), BLOCK);
    CHECK_EQ(den_audio_gain_multiplies(&gain), BLOCK);

    CHECK_EQ(den_audio_gain_set(&gain, DEN_AUDIO_UNITY_Q30), 1);
    CHECK_EQ(gain.bypass, 1);
    /* A second pass over the already-halved block: identity, and no more
     * multiplies than the first pass performed. */
    CHECK_EQ(den_audio_gain_apply(&gain, s_block, BLOCK), BLOCK);
    CHECK_EQ(den_audio_gain_multiplies(&gain), BLOCK);
    return 0;
}

static int test_a_real_gain_is_the_fixed_point_arithmetic(void)
{
    den_audio_gain gain;
    uint32_t i;

    fill_block();
    den_audio_gain_init(&gain);
    CHECK_EQ(den_audio_gain_set(&gain, -(DEN_AUDIO_UNITY_Q30 / 2)), 1);
    CHECK_EQ(den_audio_gain_apply(&gain, s_block, BLOCK), BLOCK);

    for (i = 0; i < BLOCK; i++) {
        const int16_t expected =
            den_audio_apply_q30(s_copy[i], -(DEN_AUDIO_UNITY_Q30 / 2));

        if (s_block[i] != expected) {
            return 1;
        }
    }
    CHECK_EQ(den_audio_gain_multiplies(&gain), BLOCK);
    return 0;
}

static int test_a_boost_clamps_rather_than_wrapping(void)
{
    den_audio_gain gain;

    fill_block();
    den_audio_gain_init(&gain);
    /* 1.5x: +3.5 dB, and the largest boost Q30 can hold below 2.0. */
    CHECK_EQ(den_audio_gain_set(&gain, (DEN_AUDIO_UNITY_Q30 / 2) * 3), 1);
    CHECK_EQ(den_audio_gain_apply(&gain, s_block, BLOCK), BLOCK);

    /* A boost on full-scale material leaves the integer range, so it clamps.
     * It does not overflow into the opposite sign, which would be a click
     * louder than the music (see the header: §11.11's "cannot clip" needs the
     * headroom stage's position settled before this stage may be used for it). */
    CHECK_EQ(s_block[0], DEN_AUDIO_MIN16);
    CHECK_EQ(s_block[4], DEN_AUDIO_MAX16);
    return 0;
}

static int test_nothing_to_do(void)
{
    den_audio_gain gain;
    den_audio_gain fresh;

    fill_block();
    den_audio_gain_init(&gain);
    CHECK_EQ(den_audio_gain_apply(0, s_block, BLOCK), 0u);
    CHECK_EQ(den_audio_gain_apply(&gain, 0, BLOCK), 0u);
    CHECK_EQ(den_audio_gain_apply(&gain, s_block, 0u), 0u);
    CHECK_EQ(den_audio_gain_multiplies(&gain), 0u);

    CHECK_EQ(den_audio_gain_set(0, DEN_AUDIO_UNITY_Q30), 0);
    CHECK_EQ(den_audio_gain_multiplies(0), 0u);

    /* An uninitialised gain is a caller bug the module cannot see; what it can
     * promise is that NULL is survivable and that init is idempotent. */
    den_audio_gain_init(&fresh);
    den_audio_gain_init(&fresh);
    CHECK_EQ(fresh.bypass, 1);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "init is unity and bypassed", test_init_is_unity_and_bypassed },
        { "bypass touches nothing", test_bypass_touches_nothing },
        { "unity after a real gain skips again", test_unity_after_a_real_gain_skips_again },
        { "a real gain is the fixed-point arithmetic", test_a_real_gain_is_the_fixed_point_arithmetic },
        { "a boost clamps rather than wrapping", test_a_boost_clamps_rather_than_wrapping },
        { "nothing to do", test_nothing_to_do },
    };

    return den_test_run("audio gain", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
