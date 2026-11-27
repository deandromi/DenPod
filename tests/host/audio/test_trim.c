/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * test_trim.c — §11.8 as arithmetic, with the seam as the assertion.
 *
 * The suite builds two streams whose music is a strictly increasing ramp, pads
 * each with junk at the head and tail, trims both, lays them end to end, and
 * compares the result against the two ramps joined — element by element. A
 * single frame of gap, overlap, or off-by-one at the seam changes the sequence
 * and fails.
 *
 * It then does the same at four block sizes, because the buffer splits a track
 * wherever it likes (§11.7) and the answer may not depend on where: one frame at
 * a time, seven, a hundred and thirteen, and one block larger than the stream.
 */
#include "den_test.h"

#include "den_audio_trim.h"

#define TRACK_A 1000u
#define TRACK_B 700u
#define LEAD_A  64u
#define TAIL_A  40u
#define LEAD_B  8u
#define TAIL_B  12u

#define STREAM_A (LEAD_A + TRACK_A + TAIL_A)
#define STREAM_B (LEAD_B + TRACK_B + TAIL_B)
#define MUSIC    (TRACK_A + TRACK_B)

/* -32000 is the junk frame: distinct from every music frame, so a leak of one
 * padded frame into the output is visible rather than plausible. */
#define JUNK ((int16_t)-32000)

static int16_t s_stream_a[STREAM_A];
static int16_t s_stream_b[STREAM_B];
static int16_t s_music[MUSIC];
static int16_t s_out[STREAM_A + STREAM_B];

/* The music of both tracks is one increasing ramp; that is what makes a shift
 * at the seam detectable. */
static void build(void)
{
    uint32_t i;

    for (i = 0u; i < MUSIC; i++) {
        s_music[i] = (int16_t)(i + 1u);
    }
    for (i = 0u; i < STREAM_A; i++) {
        s_stream_a[i] = JUNK;
    }
    for (i = 0u; i < TRACK_A; i++) {
        s_stream_a[LEAD_A + i] = s_music[i];
    }
    for (i = 0u; i < STREAM_B; i++) {
        s_stream_b[i] = JUNK;
    }
    for (i = 0u; i < TRACK_B; i++) {
        s_stream_b[LEAD_B + i] = s_music[TRACK_A + i];
    }
}

/* Runs one stream through the trim in blocks of `block` frames and appends the
 * music to `out` at `used`. Returns the new count, or the old one on a bug. */
static uint32_t run_stream(const int16_t *stream, uint32_t total,
                           const den_audio_span *span, uint32_t block,
                           int16_t *out, uint32_t used, uint32_t *kept)
{
    den_audio_trim trim;
    uint32_t position = 0u;

    if (den_audio_trim_init(&trim, span) == 0) {
        return used;
    }
    *kept = den_audio_trim_keep(&trim);

    while (position < total) {
        uint32_t frames = block;
        uint32_t first = 0u;
        uint32_t count;
        uint32_t i;

        if (frames > (total - position)) {
            frames = total - position;
        }
        count = den_audio_trim_block(&trim, frames, &first);
        if ((count != 0u) && (first + count > frames)) {
            return used; /* the trim pointed outside the block it was given */
        }
        for (i = 0u; i < count; i++) {
            out[used + i] = stream[position + first + i];
        }
        used += count;
        position += frames;
    }
    return used;
}

static int seam_is_exact_at(uint32_t block)
{
    const den_audio_span a = { STREAM_A, LEAD_A, TAIL_A, DEN_AUDIO_TIMING_EXACT };
    const den_audio_span b = { STREAM_B, LEAD_B, TAIL_B, DEN_AUDIO_TIMING_EXACT };
    uint32_t kept_a = 0u;
    uint32_t kept_b = 0u;
    uint32_t used = 0u;
    uint32_t i;

    build();
    used = run_stream(s_stream_a, STREAM_A, &a, block, s_out, used, &kept_a);
    used = run_stream(s_stream_b, STREAM_B, &b, block, s_out, used, &kept_b);

    if (kept_a != TRACK_A || kept_b != TRACK_B) {
        return 1;
    }
    if (used != MUSIC) {
        return 1;
    }
    for (i = 0u; i < MUSIC; i++) {
        if (s_out[i] != s_music[i]) {
            return 1;
        }
    }
    return 0;
}

static int test_the_seam_is_exact_one_frame_at_a_time(void)
{
    return seam_is_exact_at(1u);
}

static int test_the_seam_is_exact_at_seven_frames(void)
{
    return seam_is_exact_at(7u);
}

static int test_the_seam_is_exact_at_113_frames(void)
{
    return seam_is_exact_at(113u);
}

static int test_one_block_larger_than_the_stream(void)
{
    return seam_is_exact_at(100000u);
}

static int test_absent_timing_keeps_everything(void)
{
    const den_audio_span span = { STREAM_A, 0u, 0u, DEN_AUDIO_TIMING_ABSENT };
    den_audio_trim trim;
    uint32_t first = 0u;
    uint32_t kept = 0u;
    uint32_t used;

    build();
    used = run_stream(s_stream_a, STREAM_A, &span, 64u, s_out, 0u, &kept);

    /* §11.8: where the data is absent the silence is the stream's own and it is
     * not disguised. Everything is emitted, including the padding. */
    CHECK_EQ(kept, STREAM_A);
    CHECK_EQ(used, STREAM_A);

    /* And the lead is ignored even if a caller passes one: absence is a state,
     * not a zero that happens to be right. */
    {
        const den_audio_span lying = { STREAM_A, LEAD_A, TAIL_A, DEN_AUDIO_TIMING_ABSENT };

        CHECK_EQ(den_audio_trim_init(&trim, &lying), 1);
        CHECK_EQ(den_audio_trim_keep(&trim), STREAM_A);
        CHECK_EQ(den_audio_trim_block(&trim, 10u, &first), 10u);
        CHECK_EQ(first, 0u);
    }
    return 0;
}

static int test_a_lead_past_the_end_is_not_music(void)
{
    den_audio_span span = { 100u, 100u, 0u, DEN_AUDIO_TIMING_EXACT };
    den_audio_trim trim;

    CHECK_EQ(den_audio_trim_init(&trim, &span), 1);
    CHECK_EQ(den_audio_trim_keep(&trim), 0u);
    CHECK_EQ(trim.clamped, 0u); /* an empty track is empty, not corrupt */
    CHECK_EQ(den_audio_trim_done(&trim), 1);

    span.lead = 101u;
    CHECK_EQ(den_audio_trim_init(&trim, &span), 1);
    CHECK_EQ(den_audio_trim_keep(&trim), 0u);
    CHECK_EQ(trim.clamped, 1u); /* past the end: a tag that is wrong */
    return 0;
}

static int test_more_padding_than_music_clamps(void)
{
    den_audio_span span = { 100u, 10u, 91u, DEN_AUDIO_TIMING_EXACT };
    den_audio_trim trim;

    CHECK_EQ(den_audio_trim_init(&trim, &span), 1);
    CHECK_EQ(den_audio_trim_keep(&trim), 0u);
    CHECK_EQ(trim.clamped, 1u);

    /* Exactly all of it: nothing left to play, and nothing wrong with the tag. */
    span.tail = 90u;
    CHECK_EQ(den_audio_trim_init(&trim, &span), 1);
    CHECK_EQ(den_audio_trim_keep(&trim), 0u);
    CHECK_EQ(trim.clamped, 0u);
    return 0;
}

static int test_the_cursor_advances_by_the_block(void)
{
    const den_audio_span span = { 1000u, 100u, 100u, DEN_AUDIO_TIMING_EXACT };
    den_audio_trim trim;
    uint32_t first = 0u;

    CHECK_EQ(den_audio_trim_init(&trim, &span), 1);
    CHECK_EQ(den_audio_trim_keep(&trim), 800u);

    /* Wholly inside the lead: nothing to emit, and the cursor still moves. */
    CHECK_EQ(den_audio_trim_block(&trim, 40u, &first), 0u);
    CHECK_EQ(den_audio_trim_position(&trim), 40u);
    CHECK_EQ(den_audio_trim_done(&trim), 0);

    /* Straddles the start: 60 frames of lead, 10 of music, at index 60. */
    CHECK_EQ(den_audio_trim_block(&trim, 70u, &first), 10u);
    CHECK_EQ(first, 60u);
    CHECK_EQ(den_audio_trim_position(&trim), 110u);

    /* A block of zero frames changes nothing at all, not even the cursor. */
    CHECK_EQ(den_audio_trim_block(&trim, 0u, &first), 0u);
    CHECK_EQ(den_audio_trim_position(&trim), 110u);

    /* The whole middle, then the tail straddle: 890 left to the end of music. */
    CHECK_EQ(den_audio_trim_block(&trim, 890u, &first), 790u);
    CHECK_EQ(first, 0u);
    CHECK_EQ(den_audio_trim_done(&trim), 1);
    return 0;
}

static int test_null_is_survivable(void)
{
    den_audio_trim trim;
    const den_audio_span span = { 10u, 0u, 0u, DEN_AUDIO_TIMING_EXACT };

    CHECK_EQ(den_audio_trim_init(0, &span), 0);
    CHECK_EQ(den_audio_trim_init(&trim, 0), 0);
    CHECK_EQ(den_audio_trim_block(0, 10u, 0), 0u);
    CHECK_EQ(den_audio_trim_keep(0), 0u);
    CHECK_EQ(den_audio_trim_position(0), 0u);
    CHECK_EQ(den_audio_trim_done(0), 1);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "seam exact, one frame at a time", test_the_seam_is_exact_one_frame_at_a_time },
        { "seam exact at seven frames", test_the_seam_is_exact_at_seven_frames },
        { "seam exact at 113 frames", test_the_seam_is_exact_at_113_frames },
        { "one block larger than the stream", test_one_block_larger_than_the_stream },
        { "absent timing keeps everything", test_absent_timing_keeps_everything },
        { "a lead past the end is not music", test_a_lead_past_the_end_is_not_music },
        { "more padding than music clamps", test_more_padding_than_music_clamps },
        { "the cursor advances by the block", test_the_cursor_advances_by_the_block },
        { "null is survivable", test_null_is_survivable },
    };

    return den_test_run("audio trim", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
