/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "den_test.h"
#include "den_audio_speed.h"

static int case_steps(void)
{
    CHECK_EQ(den_audio_speed_step(0u), 65536u);
    CHECK_EQ(den_audio_speed_step(1u), 55706u);
    CHECK_EQ(den_audio_speed_step(2u), 75366u);
    CHECK_EQ(den_audio_speed_step(3u), 81920u);
    CHECK_EQ(den_audio_speed_step(4u), 98304u);
    CHECK_EQ(den_audio_speed_step(255u), 65536u);
    return 0;
}

static int case_unity(void)
{
    const int16_t input[] = { INT16_MIN, 27, -31, INT16_MAX };
    int16_t output[4];
    den_audio_speed speed;
    uint32_t consumed;

    den_audio_speed_init(&speed, 0u);
    CHECK_EQ(den_audio_speed_process(&speed, input, 2u, output, 2u, &consumed), 2u);
    CHECK_EQ(consumed, 2u);
    for (uint32_t i = 0u; i < 4u; ++i)
        CHECK_EQ(output[i], input[i]);
    CHECK_EQ(den_audio_speed_finish(&speed, output, 2u), 0u);
    return 0;
}

static int case_signed_interpolation(void)
{
    const int16_t input[] = { 0, 0, INT16_MIN, INT16_MAX, INT16_MAX, INT16_MIN };
    int16_t output[6];
    den_audio_speed speed;
    uint32_t consumed;

    den_audio_speed_init(&speed, 4u);
    CHECK_EQ(den_audio_speed_process(&speed, input, 3u, output, 3u, &consumed), 2u);
    CHECK_EQ(consumed, 3u);
    CHECK_EQ(output[0], 0);
    CHECK_EQ(output[1], 0);
    CHECK_EQ(output[2], -1);
    CHECK_EQ(output[3], 0);
    CHECK_EQ(den_audio_speed_finish(&speed, output, 3u), 0u);
    return 0;
}

static int case_chunk_and_output_boundaries(void)
{
    enum { FRAMES = 864, CAPACITY = 1024 };
    int16_t input[FRAMES * 2];
    int16_t whole[CAPACITY * 2];
    int16_t split[CAPACITY * 2];

    for (uint32_t i = 0u; i < FRAMES; ++i)
    {
        input[i * 2u] = (int16_t)(i * 17u);
        input[i * 2u + 1u] = (int16_t)-(int32_t)(i * 19u);
    }

    for (uint8_t level = 1u; level < DEN_AUDIO_SPEED_LEVELS; ++level)
    {
        den_audio_speed speed;
        uint32_t consumed, total, written = 0u, read = 0u;
        uint32_t step = den_audio_speed_step(level);

        den_audio_speed_init(&speed, level);
        total = den_audio_speed_process(&speed, input, FRAMES, whole,
                                        CAPACITY, &consumed);
        CHECK_EQ(consumed, FRAMES);
        total += den_audio_speed_finish(&speed, &whole[total * 2u], CAPACITY - total);
        CHECK_EQ(total, (FRAMES * DEN_AUDIO_SPEED_UNITY + step - 1u) / step);

        den_audio_speed_init(&speed, level);
        while (read < FRAMES)
        {
            uint32_t available = FRAMES - read;
            uint32_t n = den_audio_speed_process(&speed, &input[read * 2u],
                available < 7u ? available : 7u, &split[written * 2u], 1u, &consumed);
            CHECK(consumed != 0u || n != 0u);
            read += consumed;
            written += n;
            CHECK(written <= total);
        }
        while (written < total)
        {
            CHECK_EQ(den_audio_speed_finish(&speed, &split[written * 2u], 1u), 1u);
            ++written;
        }
        CHECK_EQ(den_audio_speed_finish(&speed, &split[written * 2u], 0u), 0u);
        for (uint32_t i = 0u; i < total * 2u; ++i)
            CHECK_EQ(split[i], whole[i]);
    }
    return 0;
}

int main(void)
{
    const struct den_test_case cases[] = {
        { "exact Q16.16 steps", case_steps },
        { "unity preserves every sample", case_unity },
        { "stereo interpolation at signed extremes", case_signed_interpolation },
        { "input and output partitions preserve phase and EOF length", case_chunk_and_output_boundaries }
    };
    return den_test_run("audio speed", cases, (int)(sizeof cases / sizeof cases[0]));
}
