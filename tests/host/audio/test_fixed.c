/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * test_fixed.c — §11.4's arithmetic, checked against references written the
 * slow obvious way.
 *
 * The references below divide. That is the point of them: the module is
 * forbidden a divide (§11.4, §1.2) and the suite is the place where the divide
 * is affordable, so a reference that uses `/` and `%` is an independent
 * statement of what the fast path must equal rather than a restatement of it.
 *
 * Where a property is claimed for every sample, it is checked for every sample:
 * all 65,536 int16 values, not a sample of them. A rounding rule that is right
 * for a thousand inputs and wrong at the tie is exactly the bug that ships.
 */
#include "den_test.h"

#include "den_audio_fixed.h"

/* Round half away from zero, written as "divide, look at the remainder". */
static int64_t reference_round_away(int64_t value, unsigned shift)
{
    const int64_t divisor = (int64_t)1 << shift;
    int64_t quotient = value / divisor;
    const int64_t remainder = value % divisor;

    if (remainder >= (divisor / 2)) {
        quotient += 1;
    }
    if (remainder <= -(divisor / 2)) {
        quotient -= 1;
    }
    return quotient;
}

static int64_t clamp_32(int64_t value)
{
    if (value > 2147483647LL) {
        return 2147483647LL;
    }
    if (value < -2147483648LL) {
        return -2147483648LL;
    }
    return value;
}

static int test_sat16(void)
{
    CHECK_EQ(den_audio_sat16(0), 0);
    CHECK_EQ(den_audio_sat16(DEN_AUDIO_MAX16), DEN_AUDIO_MAX16);
    CHECK_EQ(den_audio_sat16(DEN_AUDIO_MIN16), DEN_AUDIO_MIN16);
    CHECK_EQ(den_audio_sat16(2147483647), DEN_AUDIO_MAX16);
    CHECK_EQ(den_audio_sat16(-2147483647 - 1), DEN_AUDIO_MIN16);
    CHECK_EQ(den_audio_sat16(32768), DEN_AUDIO_MAX16);
    CHECK_EQ(den_audio_sat16(-32769), DEN_AUDIO_MIN16);
    return 0;
}

static int test_sat32(void)
{
    CHECK_EQ(den_audio_sat32(0), 0);
    CHECK_EQ(den_audio_sat32(9223372036854775807LL), 2147483647);
    CHECK_EQ(den_audio_sat32(-9223372036854775807LL - 1), -2147483647 - 1);
    CHECK_EQ(den_audio_sat32(2147483648LL), 2147483647);
    CHECK_EQ(den_audio_sat32(-2147483649LL), -2147483647 - 1);
    return 0;
}

static int test_rounding_is_away_from_zero(void)
{
    /* The ties, both signs: this is the one place a "round half up" mistake is
     * visible, and it is half a least-significant bit of DC on every signal. */
    CHECK_EQ(den_audio_round_shift16(1, 1), 1);   /* +0.5 -> +1 */
    CHECK_EQ(den_audio_round_shift16(-1, 1), -1); /* -0.5 -> -1 */
    CHECK_EQ(den_audio_round_shift16(3, 2), 1);   /* +0.75 -> +1 */
    CHECK_EQ(den_audio_round_shift16(-3, 2), -1); /* -0.75 -> -1 */
    CHECK_EQ(den_audio_round_shift16(2, 2), 1);   /* +0.5 -> +1 */
    CHECK_EQ(den_audio_round_shift16(-2, 2), -1);

    CHECK_EQ(den_audio_round_shift16(4, 2), 1);   /* exact stays exact */
    CHECK_EQ(den_audio_round_shift16(-4, 2), -1);
    CHECK_EQ(den_audio_round_shift16(0, 40), 0);

    CHECK_EQ(den_audio_round_shift16((int64_t)65535, 0), 32767);       /* shift 0 clamps */
    CHECK_EQ(den_audio_round_shift16(-(int64_t)65535, 0), DEN_AUDIO_MIN16);
    return 0;
}

static int test_round_shift64_does_not_saturate(void)
{
    /* The 64-bit form is the fractional path's rounding: the equaliser's
     * Q15.10 biquad state multiplies Q29 coefficients whose products exceed an
     * int32, and its coefficient builder goes through the same form. A clamp
     * here would reshape a filter or a state; the caller clamps once at the
     * end. These values would saturate the 32-bit form; this one must not. */
    CHECK_EQ(den_audio_round_shift64(1, 1), 1);
    CHECK_EQ(den_audio_round_shift64(-1, 1), -1);
    CHECK_EQ(den_audio_round_shift64(3, 2), 1);
    CHECK_EQ(den_audio_round_shift64(-3, 2), -1);
    CHECK_EQ(den_audio_round_shift64(0, 40), 0);
    CHECK_EQ(den_audio_round_shift64(1234567890123LL, 0), 1234567890123LL);
    CHECK_EQ(den_audio_round_shift64(1LL << 40, 20), 1LL << 20);
    CHECK_EQ(den_audio_round_shift64(3LL << 33, 30), 24);
    return 0;
}

static int test_rounding_agrees_with_the_reference(void)
{
    int64_t value;

    for (value = -70000; value <= 70000; value++) {
        if ((int16_t)den_audio_round_shift16(value, 3) !=
            (int16_t)reference_round_away(value, 3)) {
            return 1;
        }
        if ((int32_t)den_audio_round_shift32(value * 1000, 11) !=
            (int32_t)clamp_32(reference_round_away(value * 1000, 11))) {
            return 1;
        }
    }
    return 0;
}

static int test_unity_is_identity_for_every_sample(void)
{
    int32_t value;

    for (value = -32768; value <= 32767; value++) {
        if (den_audio_apply_q30((int16_t)value, DEN_AUDIO_UNITY_Q30) !=
            (int16_t)value) {
            return 1;
        }
    }
    return 0;
}

static int test_apply_q30_agrees_with_the_reference(void)
{
    static const int32_t k_gains[] = {
        0,                    /* silence */
        DEN_AUDIO_UNITY_Q30 / 2,   /* half */
        -DEN_AUDIO_UNITY_Q30 / 2,  /* half, inverted */
        DEN_AUDIO_UNITY_Q30,       /* unity */
        (DEN_AUDIO_UNITY_Q30 / 2) * 3, /* 1.5x, which clamps full-scale material */
        1,                    /* the smallest step above silence */
    };
    unsigned g;
    int32_t value;

    for (g = 0; g < sizeof(k_gains) / sizeof(k_gains[0]); g++) {
        for (value = -32768; value <= 32767; value++) {
            const int64_t product = (int64_t)value * (int64_t)k_gains[g];
            int64_t expected = clamp_32(reference_round_away(product, 30));

            if (expected > DEN_AUDIO_MAX16) {
                expected = DEN_AUDIO_MAX16;
            }
            if (expected < DEN_AUDIO_MIN16) {
                expected = DEN_AUDIO_MIN16;
            }
            if ((int32_t)den_audio_apply_q30((int16_t)value, k_gains[g]) !=
                (int32_t)expected) {
                return 1;
            }
        }
    }
    return 0;
}

static int test_mul_q31(void)
{
    CHECK_EQ(den_audio_mul_q31(1 << 30, 1 << 30), 1 << 29);      /* 0.5 * 0.5 */
    CHECK_EQ(den_audio_mul_q31(-(1 << 30), 1 << 30), -(1 << 29));
    CHECK_EQ(den_audio_mul_q31(-(1 << 30), -(1 << 30)), 1 << 29);
    CHECK_EQ(den_audio_mul_q31(0, -(1 << 30)), 0);
    /* The extreme product is 2^62, which does not fit a Q31 result: it clamps
     * rather than wrapping, and wrapping here would be a full-scale click. */
    CHECK_EQ(den_audio_mul_q31(-2147483647 - 1, -2147483647 - 1), 2147483647);
    /* (1 - 2^-31)^2 is just under 1.0, so the answer is one step below the
     * maximum and no clamp happens: a clamp here would mean the arithmetic had
     * already left the range. */
    CHECK_EQ(den_audio_mul_q31(2147483647, 2147483647), 2147483646);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "sat16", test_sat16 },
        { "sat32", test_sat32 },
        { "rounding is away from zero", test_rounding_is_away_from_zero },
        { "round_shift64 does not saturate",
          test_round_shift64_does_not_saturate },
        { "rounding agrees with the reference", test_rounding_agrees_with_the_reference },
        { "unity is identity for every sample", test_unity_is_identity_for_every_sample },
        { "apply_q30 agrees with the reference", test_apply_q30_agrees_with_the_reference },
        { "mul_q31", test_mul_q31 },
    };

    return den_test_run("audio fixed point", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
