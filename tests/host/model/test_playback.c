/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * test_playback.c — §4.4's position state, as state.
 *
 * The properties in the order a bug would hurt:
 *
 *   1. The queue is the one owner of "what is playing" and "track n of m".
 *      This struct holds the clock and the person's two settings and no copy
 *      of the track, so there is no second answer to disagree with the queue.
 *   2. The clock restarts at zero when the playing row changes, and stops at
 *      zero when the run ends; neither operation can be refused for "nothing
 *      is playing", because that answer is the queue's.
 *   3. Shuffle and repeat are the person's (§3.6: "No shuffle turning itself
 *      on"): they survive every restart and every stop.
 *   4. The elapsed clock saturates, never wraps — §6.4's three-second Prev
 *      rule reads this clock, and a wrap would answer "just started" at the
 *      top of its range.
 */
#include "den_test.h"

#include "den_model_playback.h"
#include "den_model_queue.h"

/* Ids a test can tell apart at a glance; every one is nonzero. */
#define TRACK_A ((den_model_track)31)
#define TRACK_B ((den_model_track)32)

static int test_init_is_a_stopped_clock_with_no_settings(void)
{
    den_model_playback playback;

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0u);
    CHECK_EQ(den_model_playback_shuffle(&playback), 0);
    CHECK_EQ(den_model_playback_repeat(&playback), DEN_MODEL_REPEAT_OFF);
    return 0;
}

static int test_start_restarts_the_clock(void)
{
    den_model_playback playback;

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_advance(&playback, 5000u), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 5000u);

    /* A new playing row begins: the old track's clock does not follow it in. */
    CHECK_EQ(den_model_playback_start(&playback), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0u);

    /* Restarting an already-zero clock is still a restart, not an error. */
    CHECK_EQ(den_model_playback_start(&playback), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0u);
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
    CHECK_EQ(den_model_playback_start(&playback), 1);
    CHECK_EQ(den_model_playback_shuffle(&playback), 1);
    CHECK_EQ(den_model_playback_repeat(&playback), DEN_MODEL_REPEAT_ONE);

    CHECK_EQ(den_model_playback_stop(&playback), 1);
    CHECK_EQ(den_model_playback_shuffle(&playback), 1);
    CHECK_EQ(den_model_playback_repeat(&playback), DEN_MODEL_REPEAT_ONE);

    CHECK_EQ(den_model_playback_start(&playback), 1);
    CHECK_EQ(den_model_playback_shuffle(&playback), 1);
    CHECK_EQ(den_model_playback_repeat(&playback), DEN_MODEL_REPEAT_ONE);
    return 0;
}

static int test_advance_ticks_the_elapsed_clock(void)
{
    den_model_playback playback;
    uint32_t i;

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_start(&playback), 1);

    for (i = 0u; i < 4u; i++)
    {
        CHECK_EQ(den_model_playback_advance(&playback, 250u), 1);
    }
    CHECK_EQ(den_model_playback_elapsed(&playback), 1000u);

    /* A tick of zero is a tick; it is not an error. */
    CHECK_EQ(den_model_playback_advance(&playback, 0u), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 1000u);

    /* There is no playing gate to fail: a tick after a stop is a caller that
     * ticked a clock it stopped, and the clock records what it was told. */
    CHECK_EQ(den_model_playback_stop(&playback), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0u);
    CHECK_EQ(den_model_playback_advance(&playback, 250u), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 250u);
    return 0;
}

static int test_seek_sets_the_clock_exactly(void)
{
    den_model_playback playback;

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_start(&playback), 1);

    /* §6.4's held Prev/Next is a scrub, and its restart of the current track
     * is a seek to zero. */
    CHECK_EQ(den_model_playback_advance(&playback, 4000u), 1);
    CHECK_EQ(den_model_playback_seek(&playback, 123456u), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 123456u);
    CHECK_EQ(den_model_playback_seek(&playback, 0u), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0u);

    /* A seek is the caller's arithmetic; whether a row is playing is the
     * queue's, so this module does not gate it. */
    CHECK_EQ(den_model_playback_stop(&playback), 1);
    CHECK_EQ(den_model_playback_seek(&playback, 100u), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 100u);
    return 0;
}

static int test_the_clock_saturates_rather_than_wraps(void)
{
    den_model_playback playback;

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_start(&playback), 1);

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

/* The one seam the two modules share, proved as one story: the queue says what
 * plays; whoever changes its row 0 restarts this clock. */
static int test_the_queue_owns_what_is_playing_and_restarts_the_clock(void)
{
    den_model_queue queue;
    den_model_track slots[2];
    const den_model_track two[2] = { TRACK_A, TRACK_B };
    den_model_track playing = DEN_MODEL_TRACK_NONE;
    den_model_playback playback;

    CHECK_EQ(den_model_queue_init(&queue, slots, 2u), 1);
    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_set_shuffle(&playback, 1u), 1);

    /* Nothing is playing because the queue is empty; this struct has no
     * playing answer of its own to contradict it. */
    CHECK_EQ(den_model_queue_count(&queue), 0u);

    CHECK_EQ(den_model_queue_set(&queue, two, 2u), 1);
    CHECK_EQ(den_model_queue_count(&queue), 2u);
    CHECK_EQ(den_model_queue_playing(&queue, &playing), 1);
    CHECK_EQ(playing, TRACK_A);
    CHECK_EQ(den_model_playback_start(&playback), 1);
    CHECK_EQ(den_model_playback_advance(&playback, 1000u), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 1000u);

    /* Advance consumes row 0; the new row is the queue's answer, and the
     * caller restarts the clock because the playing row changed. */
    CHECK_EQ(den_model_queue_advance(&queue), 1);
    CHECK_EQ(den_model_queue_count(&queue), 1u);
    CHECK_EQ(den_model_queue_playing(&queue, &playing), 1);
    CHECK_EQ(playing, TRACK_B);
    CHECK_EQ(den_model_playback_start(&playback), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0u);

    /* Emptying the run ends "playing" at the queue; the person's settings are
     * not the queue's to clear. */
    CHECK_EQ(den_model_queue_clear(&queue), 1);
    CHECK_EQ(den_model_queue_count(&queue), 0u);
    CHECK_EQ(den_model_queue_playing(&queue, &playing), 0);
    CHECK_EQ(den_model_playback_shuffle(&playback), 1);
    return 0;
}

static int test_stop_returns_the_clock_to_zero(void)
{
    den_model_playback playback;

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_start(&playback), 1);
    CHECK_EQ(den_model_playback_advance(&playback, 60000u), 1);

    CHECK_EQ(den_model_playback_stop(&playback), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0u);

    /* A stop never has to be conditional: stopping again still succeeds. */
    CHECK_EQ(den_model_playback_stop(&playback), 1);
    CHECK_EQ(den_model_playback_elapsed(&playback), 0u);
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

    CHECK_EQ(den_model_playback_init(&playback), 1);
    CHECK_EQ(den_model_playback_set_shuffle(&playback, 1u), 1);
    CHECK_EQ(den_model_playback_start(&playback), 1);
    CHECK_EQ(den_model_playback_advance(&playback, 7u), 1);

    CHECK_EQ(den_model_playback_init(0), 0);
    CHECK_EQ(den_model_playback_start(0), 0);
    CHECK_EQ(den_model_playback_stop(0), 0);
    CHECK_EQ(den_model_playback_advance(0, 250u), 0);
    CHECK_EQ(den_model_playback_elapsed(0), 0u);
    CHECK_EQ(den_model_playback_seek(0, 100u), 0);
    CHECK_EQ(den_model_playback_set_shuffle(0, 1u), 0);
    CHECK_EQ(den_model_playback_shuffle(0), 0);
    CHECK_EQ(den_model_playback_set_repeat(0, DEN_MODEL_REPEAT_ONE), 0);
    CHECK_EQ(den_model_playback_repeat(0), DEN_MODEL_REPEAT_OFF);

    /* The state is untouched by all of that. */
    CHECK_EQ(den_model_playback_elapsed(&playback), 7u);
    CHECK_EQ(den_model_playback_shuffle(&playback), 1);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "init is a stopped clock with no settings",
          test_init_is_a_stopped_clock_with_no_settings },
        { "start restarts the clock", test_start_restarts_the_clock },
        { "shuffle and repeat are the person's, not the track's",
          test_shuffle_and_repeat_are_the_persons_not_the_tracks },
        { "advance ticks the elapsed clock",
          test_advance_ticks_the_elapsed_clock },
        { "seek sets the clock exactly", test_seek_sets_the_clock_exactly },
        { "the clock saturates rather than wraps",
          test_the_clock_saturates_rather_than_wraps },
        { "the queue owns what is playing and restarts the clock",
          test_the_queue_owns_what_is_playing_and_restarts_the_clock },
        { "stop returns the clock to zero",
          test_stop_returns_the_clock_to_zero },
        { "repeat is three words and refuses a fourth",
          test_repeat_is_three_words_and_refuses_a_fourth },
        { "shuffle round trips and normalises",
          test_shuffle_round_trips_and_normalises },
        { "null is survivable", test_null_is_survivable },
    };

    return den_test_run("model playback", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
