/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * test_playback.c — §4.4's position state, as state.
 *
 * The properties in the order a bug would hurt:
 *
 *   1. What is playing is one track or none, and the none is zeros, so a
 *      fresh struct cannot lie about having started.
 *   2. "Track n of m" is one fact with two halves, and a start that would
 *      draw an n past its m is refused rather than stored.
 *   3. Shuffle and repeat are the person's (§3.6: "No shuffle turning itself
 *      on"): they survive every track change and every stop.
 *   4. The elapsed clock saturates, never wraps — §6.4's three-second Prev
 *      rule reads this clock, and a wrap would answer "just started" at the
 *      top of its range.
 */
#include "den_test.h"

#include "den_model_playback.h"

static int test_init_is_nothing_playing_and_nothing_set(void)
{
    den_model_playback playback;
    den_model_track got = (den_model_track)77u;
    uint32_t ordinal = 99u;
    uint32_t length = 99u;

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_playing(&playback), 0);
    CHECK_EQ(den_model_playback_track(&playback, &got), 0);
    CHECK_EQ(got, (den_model_track)77u); /* refused reads leave the output */
    CHECK_EQ(den_model_playback_position(&playback, &ordinal, &length), 0);
    CHECK_EQ(ordinal, 99u);
    CHECK_EQ(length, 99u);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0u);
    CHECK_EQ(den_model_playback_shuffle(&playback), 0);
    CHECK_EQ(den_model_playback_repeat(&playback), DEN_MODEL_REPEAT_OFF);
    CHECK_EQ(den_model_playback_advance(&playback, 250u), 0);
    CHECK_EQ(den_model_playback_seek(&playback, 250u), 0);
    return 0;
}

static int test_start_sets_what_is_playing_and_n_of_m(void)
{
    den_model_playback playback;
    den_model_track got = DEN_MODEL_TRACK_NONE;
    uint32_t ordinal = 0u;
    uint32_t length = 0u;

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_start(&playback, (den_model_track)31u, 0u, 12u),
             1);
    CHECK_EQ(den_model_playback_playing(&playback), 1);
    CHECK_EQ(den_model_playback_track(&playback, &got), 1);
    CHECK_EQ(got, (den_model_track)31u);
    CHECK_EQ(den_model_playback_position(&playback, &ordinal, &length), 1);
    CHECK_EQ(ordinal, 0u);
    CHECK_EQ(length, 12u);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0u);

    /* The clock the old track had does not follow the new one in. */
    CHECK_EQ(den_model_playback_advance(&playback, 5000u), 1);
    CHECK_EQ(den_model_playback_start(&playback, (den_model_track)32u, 1u, 12u),
             1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0u);
    CHECK_EQ(den_model_playback_position(&playback, &ordinal, &length), 1);
    CHECK_EQ(ordinal, 1u);
    CHECK_EQ(length, 12u);
    return 0;
}

static int test_start_refuses_what_cannot_be_played(void)
{
    den_model_playback playback;
    den_model_track got = DEN_MODEL_TRACK_NONE;
    uint32_t ordinal = 0u;
    uint32_t length = 0u;

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_start(&playback, (den_model_track)31u, 4u, 12u),
             1);

    /* No track cannot begin. */
    CHECK_EQ(den_model_playback_start(&playback, DEN_MODEL_TRACK_NONE, 0u, 1u),
             0);
    /* A run of zero cannot be playing. */
    CHECK_EQ(den_model_playback_start(&playback, (den_model_track)32u, 0u, 0u),
             0);
    /* An ordinal past its length would draw "track 13 of 12". */
    CHECK_EQ(den_model_playback_start(&playback, (den_model_track)32u, 12u, 12u),
             0);
    CHECK_EQ(den_model_playback_start(&playback, (den_model_track)32u, 13u, 12u),
             0);

    /* Every refusal left what was playing alone. */
    CHECK_EQ(den_model_playback_track(&playback, &got), 1);
    CHECK_EQ(got, (den_model_track)31u);
    CHECK_EQ(den_model_playback_position(&playback, &ordinal, &length), 1);
    CHECK_EQ(ordinal, 4u);
    CHECK_EQ(length, 12u);
    return 0;
}

static int test_shuffle_and_repeat_are_the_persons_not_the_tracks(void)
{
    den_model_playback playback;

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_set_shuffle(&playback, 1u), 1);
    CHECK_EQ(den_model_playback_set_repeat(&playback, DEN_MODEL_REPEAT_ONE), 1);

    /* §3.6: "No shuffle turning itself on" — and nothing turns itself off
     * either: a new track is not the person's consent to a new answer. */
    CHECK_EQ(den_model_playback_start(&playback, (den_model_track)31u, 0u, 12u),
             1);
    CHECK_EQ(den_model_playback_shuffle(&playback), 1);
    CHECK_EQ(den_model_playback_repeat(&playback), DEN_MODEL_REPEAT_ONE);

    CHECK_EQ(den_model_playback_stop(&playback), 1);
    CHECK_EQ(den_model_playback_shuffle(&playback), 1);
    CHECK_EQ(den_model_playback_repeat(&playback), DEN_MODEL_REPEAT_ONE);

    CHECK_EQ(den_model_playback_start(&playback, (den_model_track)32u, 1u, 12u),
             1);
    CHECK_EQ(den_model_playback_shuffle(&playback), 1);
    CHECK_EQ(den_model_playback_repeat(&playback), DEN_MODEL_REPEAT_ONE);
    return 0;
}

static int test_advance_ticks_the_elapsed_clock(void)
{
    den_model_playback playback;
    uint32_t i;

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_start(&playback, (den_model_track)31u, 0u, 12u),
             1);

    for (i = 0u; i < 4u; i++)
    {
        CHECK_EQ(den_model_playback_advance(&playback, 250u), 1);
    }
    CHECK_EQ(den_model_playback_elapsed(&playback), 1000u);

    /* A tick of zero is a tick; it is not an error. */
    CHECK_EQ(den_model_playback_advance(&playback, 0u), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 1000u);

    /* Stopped, the clock does not move and the tick is refused. */
    CHECK_EQ(den_model_playback_stop(&playback), 1);
    CHECK_EQ(den_model_playback_advance(&playback, 250u), 0);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0u);
    return 0;
}

static int test_seek_sets_the_clock_exactly(void)
{
    den_model_playback playback;

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_start(&playback, (den_model_track)31u, 0u, 12u),
             1);

    /* §6.4's held Prev/Next is a scrub, and its restart of the current track
     * is a seek to zero. */
    CHECK_EQ(den_model_playback_advance(&playback, 4000u), 1);
    CHECK_EQ(den_model_playback_seek(&playback, 123456u), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 123456u);
    CHECK_EQ(den_model_playback_seek(&playback, 0u), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0u);

    CHECK_EQ(den_model_playback_stop(&playback), 1);
    CHECK_EQ(den_model_playback_seek(&playback, 100u), 0);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0u);
    return 0;
}

static int test_the_clock_saturates_rather_than_wraps(void)
{
    den_model_playback playback;

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_start(&playback, (den_model_track)31u, 0u, 12u),
             1);

    /* 0xffff0000 is four gigabytes of milliseconds short of the top: one
     * huge tick crosses it, and the honest answer at the top is that the
     * clock is full, not that the track just began. */
    CHECK_EQ(den_model_playback_advance(&playback, 0xffff0000u), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0xffff0000u);
    CHECK_EQ(den_model_playback_advance(&playback, 0x20000u), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0xffffffffu);
    CHECK_EQ(den_model_playback_advance(&playback, 1u), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0xffffffffu);

    /* A seek is the way out of a full clock, and it is exact. */
    CHECK_EQ(den_model_playback_seek(&playback, 0u), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0u);
    return 0;
}

static int test_stop_clears_what_is_playing(void)
{
    den_model_playback playback;
    den_model_track got = DEN_MODEL_TRACK_NONE;
    uint32_t ordinal = 0u;
    uint32_t length = 0u;

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_start(&playback, (den_model_track)31u, 7u, 12u),
             1);
    CHECK_EQ(den_model_playback_advance(&playback, 60000u), 1);

    CHECK_EQ(den_model_playback_stop(&playback), 1);
    CHECK_EQ(den_model_playback_playing(&playback), 0);
    CHECK_EQ(den_model_playback_track(&playback, &got), 0);
    CHECK_EQ(den_model_playback_position(&playback, &ordinal, &length), 0);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0u);

    /* A stop never has to be conditional: stopping again still succeeds. */
    CHECK_EQ(den_model_playback_stop(&playback), 1);
    return 0;
}

static int test_repeat_is_three_words_and_refuses_a_fourth(void)
{
    den_model_playback playback;

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_repeat(&playback), DEN_MODEL_REPEAT_OFF);

    CHECK_EQ(den_model_playback_set_repeat(&playback, DEN_MODEL_REPEAT_ONE), 1);
    CHECK_EQ(den_model_playback_repeat(&playback), DEN_MODEL_REPEAT_ONE);
    CHECK_EQ(den_model_playback_set_repeat(&playback, DEN_MODEL_REPEAT_ALL), 1);
    CHECK_EQ(den_model_playback_repeat(&playback), DEN_MODEL_REPEAT_ALL);
    CHECK_EQ(den_model_playback_set_repeat(&playback, DEN_MODEL_REPEAT_OFF), 1);
    CHECK_EQ(den_model_playback_repeat(&playback), DEN_MODEL_REPEAT_OFF);

    /* The width is stated (§13.7), so a raw byte can carry a value the screen
     * cannot draw; the module refuses it and keeps the person's word. */
    CHECK_EQ(den_model_playback_set_repeat(&playback, (den_model_repeat)3u), 0);
    CHECK_EQ(den_model_playback_repeat(&playback), DEN_MODEL_REPEAT_OFF);
    CHECK_EQ(den_model_playback_set_repeat(&playback, (den_model_repeat)255u),
             0);
    CHECK_EQ(den_model_playback_repeat(&playback), DEN_MODEL_REPEAT_OFF);
    return 0;
}

static int test_shuffle_round_trips_and_normalises(void)
{
    den_model_playback playback;

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_set_shuffle(&playback, 1u), 1);
    CHECK_EQ(den_model_playback_shuffle(&playback), 1);
    CHECK_EQ(den_model_playback_set_shuffle(&playback, 0u), 1);
    CHECK_EQ(den_model_playback_shuffle(&playback), 0);

    /* The caller's bool needs no normalising of its own: any nonzero is on,
     * and the module stores 0 or 1. */
    CHECK_EQ(den_model_playback_set_shuffle(&playback, 42u), 1);
    CHECK_EQ(den_model_playback_shuffle(&playback), 1);
    return 0;
}

static int test_null_is_survivable(void)
{
    den_model_playback playback;
    den_model_track got = (den_model_track)77u;
    uint32_t ordinal = 9u;
    uint32_t length = 9u;

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_start(&playback, (den_model_track)31u, 0u, 12u),
             1);

    CHECK_EQ(den_model_playback_init(0), 0);
    CHECK_EQ(den_model_playback_start(0, (den_model_track)31u, 0u, 12u), 0);
    CHECK_EQ(den_model_playback_stop(0), 0);
    CHECK_EQ(den_model_playback_playing(0), 0);
    CHECK_EQ(den_model_playback_track(0, &got), 0);
    CHECK_EQ(den_model_playback_track(&playback, 0), 0);
    CHECK_EQ(den_model_playback_position(0, &ordinal, &length), 0);
    CHECK_EQ(den_model_playback_position(&playback, 0, &length), 0);
    CHECK_EQ(den_model_playback_position(&playback, &ordinal, 0), 0);
    CHECK_EQ(den_model_playback_elapsed(0), 0u);
    CHECK_EQ(den_model_playback_seek(0, 100u), 0);
    CHECK_EQ(den_model_playback_set_shuffle(0, 1u), 0);
    CHECK_EQ(den_model_playback_shuffle(0), 0);
    CHECK_EQ(den_model_playback_set_repeat(0, DEN_MODEL_REPEAT_ONE), 0);
    CHECK_EQ(den_model_playback_repeat(0), DEN_MODEL_REPEAT_OFF);

    /* The state is untouched by all of that. */
    CHECK_EQ(den_model_playback_playing(&playback), 1);
    CHECK_EQ(den_model_playback_track(&playback, &got), 1);
    CHECK_EQ(got, (den_model_track)31u);
    CHECK_EQ(den_model_playback_position(&playback, &ordinal, &length), 1);
    CHECK_EQ(ordinal, 0u);
    CHECK_EQ(length, 12u);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "init is nothing playing and nothing set",
          test_init_is_nothing_playing_and_nothing_set },
        { "start sets what is playing and n of m",
          test_start_sets_what_is_playing_and_n_of_m },
        { "start refuses what cannot be played",
          test_start_refuses_what_cannot_be_played },
        { "shuffle and repeat are the person's, not the track's",
          test_shuffle_and_repeat_are_the_persons_not_the_tracks },
        { "advance ticks the elapsed clock",
          test_advance_ticks_the_elapsed_clock },
        { "seek sets the clock exactly", test_seek_sets_the_clock_exactly },
        { "the clock saturates rather than wraps",
          test_the_clock_saturates_rather_than_wraps },
        { "stop clears what is playing", test_stop_clears_what_is_playing },
        { "repeat is three words and refuses a fourth",
          test_repeat_is_three_words_and_refuses_a_fourth },
        { "shuffle round trips and normalises",
          test_shuffle_round_trips_and_normalises },
        { "null is survivable", test_null_is_survivable },
    };

    return den_test_run("model playback", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
