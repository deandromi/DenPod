/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * test_queue.c — §4.5's queue and §6.5's carry, as state.
 *
 * The properties in the order a bug would hurt:
 *
 *   1. The playing row is protected: §6.5's pickup refuses it, and this
 *      module's removal refuses it too, because the design gives no answer
 *      for "the row that is playing was deleted".
 *   2. The carry moves it — and only it. The others keep their relative
 *      order, which is the whole of §6.5's sentence, and it is proved twice:
 *      by hand on four rows, and against a second implementation over
 *      thousands of pseudo-random carry steps.
 *   3. Menu puts it back where it came from — exactly, from any distance.
 *   4. What plays next is a fact, not a guess: row 0 plays, row 1 is next,
 *      and an empty queue says empty rather than error.
 *   5. A carried row blocks every other edit, because the person holding a
 *      row is doing one thing, and a track that ends mid-carry is an event
 *      the design has not settled — so the module refuses it.
 *
 * The suite may divide; the module may not (mk/model.mk refuses the object
 * if it links a divide helper, the same refusal mk/audio.mk makes).
 */
#include "den_test.h"

#include "den_model_queue.h"

/* Ids a test can tell apart at a glance; every one is nonzero. */
#define ID_A ((den_model_track)10)
#define ID_B ((den_model_track)11)
#define ID_C ((den_model_track)12)
#define ID_D ((den_model_track)13)
#define ID_E ((den_model_track)14)

static int rows_match(const den_model_queue *queue, const den_model_track *want,
                       uint32_t count)
{
    den_model_track got;
    uint32_t i;

    for (i = 0u; i < (uint32_t)count; i++)
    {
        got = DEN_MODEL_TRACK_NONE;
        if (den_model_queue_row(queue, (uint32_t)i, &got) != 1)
        {
            return 0;
        }
        if (got != want[i])
        {
            return 0;
        }
    }
    return 1;
}

static int test_init_refuses_what_cannot_hold_a_row(void)
{
    den_model_queue queue;
    den_model_track slots[4];
    den_model_track got = ID_A;

    CHECK_EQ(den_model_queue_init(0, slots, 4u), 0);
    CHECK_EQ(den_model_queue_init(&queue, 0, 4u), 0);
    CHECK_EQ(den_model_queue_init(&queue, slots, 0u), 0);
    CHECK_EQ(den_model_queue_init(&queue, slots, 1u), 1);

    CHECK_EQ(den_model_queue_count(&queue), 0u);
    CHECK_EQ(den_model_queue_upcoming(&queue), 0u);
    CHECK_EQ(den_model_queue_carrying(&queue), 0);
    CHECK_EQ(den_model_queue_playing(&queue, &got), 0);
    CHECK_EQ(den_model_queue_next(&queue, &got), 0);
    CHECK_EQ(den_model_queue_row(&queue, 0u, &got), 0);
    CHECK_EQ(got, ID_A); /* refused reads leave the output alone */
    return 0;
}

static int test_set_starts_a_run_with_the_playing_row_first(void)
{
    den_model_queue queue;
    den_model_track slots[4];
    den_model_track got;
    const den_model_track four[4] = { ID_A, ID_B, ID_C, ID_D };
    const den_model_track with_none[2] = { ID_A, DEN_MODEL_TRACK_NONE };
    const den_model_track again[2] = { ID_E, ID_A };

    CHECK_EQ(den_model_queue_init(&queue, slots, 4u), 1);

    CHECK_EQ(den_model_queue_set(&queue, four, 4u), 1);
    CHECK_EQ(den_model_queue_count(&queue), 4u);
    CHECK_EQ(den_model_queue_upcoming(&queue), 3u);
    CHECK(rows_match(&queue, four, 4u));
    CHECK_EQ(den_model_queue_playing(&queue, &got), 1);
    CHECK_EQ(got, ID_A);
    CHECK_EQ(den_model_queue_next(&queue, &got), 1);
    CHECK_EQ(got, ID_B);
    CHECK_EQ(den_model_queue_row(&queue, 3u, &got), 1);
    CHECK_EQ(got, ID_D);
    CHECK_EQ(den_model_queue_row(&queue, 4u, &got), 0);

    /* Over capacity: refused, and the run that was there is still there. */
    CHECK_EQ(den_model_queue_set(&queue, four, 5u), 0);
    CHECK(rows_match(&queue, four, 4u));

    /* A "no track" row is not a row. */
    CHECK_EQ(den_model_queue_set(&queue, with_none, 2u), 0);
    CHECK(rows_match(&queue, four, 4u));

    /* A null array with a count is refused; the set replaces the run. */
    CHECK_EQ(den_model_queue_set(&queue, 0, 2u), 0);
    CHECK_EQ(den_model_queue_set(&queue, again, 2u), 1);
    CHECK(rows_match(&queue, again, 2u));

    /* Setting nothing clears the run. */
    CHECK_EQ(den_model_queue_set(&queue, 0, 0u), 1);
    CHECK_EQ(den_model_queue_count(&queue), 0u);
    return 0;
}

static int test_the_playing_row_is_not_editable(void)
{
    den_model_queue queue;
    den_model_track slots[4];
    const den_model_track three[3] = { ID_A, ID_B, ID_C };
    const den_model_track one[1] = { ID_A };

    CHECK_EQ(den_model_queue_init(&queue, slots, 4u), 1);

    /* §6.5: "The row that is playing cannot be picked up. The gesture simply
     * does not begin there." */
    CHECK_EQ(den_model_queue_set(&queue, three, 3u), 1);
    CHECK_EQ(den_model_queue_pick_up(&queue, 0u), 0);
    CHECK_EQ(den_model_queue_carrying(&queue), 0);
    /* And this module's own reading of the same protection: the row that is
     * playing is not removable either. */
    CHECK_EQ(den_model_queue_remove(&queue, 0u), 0);
    CHECK(rows_match(&queue, three, 3u));

    /* A run of one row is only the playing row, so it is not editable at all. */
    CHECK_EQ(den_model_queue_set(&queue, one, 1u), 1);
    CHECK_EQ(den_model_queue_pick_up(&queue, 0u), 0);
    CHECK_EQ(den_model_queue_remove(&queue, 0u), 0);
    CHECK_EQ(den_model_queue_count(&queue), 1u);
    return 0;
}

static int test_remove_takes_the_row_and_shifts_what_is_below(void)
{
    den_model_queue queue;
    den_model_track slots[4];
    const den_model_track three[3] = { ID_A, ID_B, ID_C };
    const den_model_track after_first[2] = { ID_A, ID_C };
    const den_model_track after_second[1] = { ID_A };

    CHECK_EQ(den_model_queue_init(&queue, slots, 4u), 1);
    CHECK_EQ(den_model_queue_set(&queue, three, 3u), 1);

    CHECK_EQ(den_model_queue_remove(&queue, 1u), 1);
    CHECK(rows_match(&queue, after_first, 2u));
    CHECK_EQ(den_model_queue_count(&queue), 2u);

    CHECK_EQ(den_model_queue_remove(&queue, 1u), 1);
    CHECK(rows_match(&queue, after_second, 1u));

    CHECK_EQ(den_model_queue_remove(&queue, 1u), 0); /* past the end now */
    CHECK_EQ(den_model_queue_remove(&queue, 0u), 0); /* the playing row */
    CHECK_EQ(den_model_queue_count(&queue), 1u);

    /* An empty queue has nothing to remove. */
    CHECK_EQ(den_model_queue_advance(&queue), 1);
    CHECK_EQ(den_model_queue_remove(&queue, 0u), 0);
    return 0;
}

static int test_pick_up_holds_one_row_and_names_where_it_is(void)
{
    den_model_queue queue;
    den_model_track slots[4];
    uint32_t row = 99u;
    const den_model_track three[3] = { ID_A, ID_B, ID_C };

    CHECK_EQ(den_model_queue_init(&queue, slots, 4u), 1);
    CHECK_EQ(den_model_queue_set(&queue, three, 3u), 1);

    /* One row at a time: §6.5's wheel moves "it — and only it". */
    CHECK_EQ(den_model_queue_pick_up(&queue, 1u), 1);
    CHECK_EQ(den_model_queue_carrying(&queue), 1);
    CHECK_EQ(den_model_queue_carry_row(&queue, &row), 1);
    CHECK_EQ(row, 1u);
    CHECK_EQ(den_model_queue_pick_up(&queue, 1u), 0);
    CHECK_EQ(den_model_queue_pick_up(&queue, 2u), 0);

    /* Not carried: the carry reads refuse. */
    CHECK_EQ(den_model_queue_carry_drop(&queue), 1);
    CHECK_EQ(den_model_queue_carry_row(&queue, &row), 0);
    CHECK_EQ(row, 1u); /* untouched by the refusal */
    CHECK_EQ(den_model_queue_pick_up(&queue, 3u), 0); /* past the end */
    CHECK_EQ(den_model_queue_pick_up(&queue, 0u), 0); /* §6.5 again */

    /* Nothing playing: no row exists to pick up. */
    CHECK_EQ(den_model_queue_clear(&queue), 1);
    CHECK_EQ(den_model_queue_pick_up(&queue, 0u), 0);
    return 0;
}

static int test_the_wheel_moves_it_and_only_it(void)
{
    den_model_queue queue;
    den_model_track slots[4];
    uint32_t row = 0u;
    const den_model_track four[4] = { ID_A, ID_B, ID_C, ID_D };
    const den_model_track b_last[4] = { ID_A, ID_C, ID_D, ID_B };

    CHECK_EQ(den_model_queue_init(&queue, slots, 4u), 1);
    CHECK_EQ(den_model_queue_set(&queue, four, 4u), 1);

    /* Two steps down: B passes C and D, and C stays above D — the others keep
     * their relative order, which is the "and only it" of §6.5. */
    CHECK_EQ(den_model_queue_pick_up(&queue, 1u), 1);
    CHECK_EQ(den_model_queue_carry_move(&queue, 2), 1);
    CHECK(rows_match(&queue, b_last, 4u));
    CHECK_EQ(den_model_queue_carry_row(&queue, &row), 1);
    CHECK_EQ(row, 3u);

    /* Five steps up clamps at row 1: nothing passes above the playing row. */
    CHECK_EQ(den_model_queue_carry_move(&queue, -5), 1);
    CHECK(rows_match(&queue, four, 4u));
    CHECK_EQ(den_model_queue_carry_row(&queue, &row), 1);
    CHECK_EQ(row, 1u);

    /* Already clamped at the top: another step up stays put. */
    CHECK_EQ(den_model_queue_carry_move(&queue, -1), 1);
    CHECK_EQ(den_model_queue_carry_row(&queue, &row), 1);
    CHECK_EQ(row, 1u);

    /* Ninety-nine steps down clamps at the last row. */
    CHECK_EQ(den_model_queue_carry_move(&queue, 99), 1);
    CHECK(rows_match(&queue, b_last, 4u));
    CHECK_EQ(den_model_queue_carry_row(&queue, &row), 1);
    CHECK_EQ(row, 3u);

    /* A turn of the wheel that moves nothing is not an error. */
    CHECK_EQ(den_model_queue_carry_move(&queue, 0), 1);
    CHECK(rows_match(&queue, b_last, 4u));

    /* Not carrying: the wheel does nothing to the queue. */
    CHECK_EQ(den_model_queue_carry_drop(&queue), 1);
    CHECK_EQ(den_model_queue_carry_move(&queue, 1), 0);

    /* A two-row run cannot carry anywhere: row 0 is playing and row 1 is
     * already last. */
    CHECK_EQ(den_model_queue_set(&queue, four, 2u), 1);
    CHECK_EQ(den_model_queue_pick_up(&queue, 1u), 1);
    CHECK_EQ(den_model_queue_carry_move(&queue, -1), 1);
    CHECK_EQ(den_model_queue_carry_move(&queue, 1), 1);
    CHECK_EQ(den_model_queue_carry_row(&queue, &row), 1);
    CHECK_EQ(row, 1u);
    return 0;
}

static int test_drop_keeps_it_where_it_lands(void)
{
    den_model_queue queue;
    den_model_track slots[4];
    const den_model_track four[4] = { ID_A, ID_B, ID_C, ID_D };
    const den_model_track b_last[4] = { ID_A, ID_C, ID_D, ID_B };

    CHECK_EQ(den_model_queue_init(&queue, slots, 4u), 1);
    CHECK_EQ(den_model_queue_set(&queue, four, 4u), 1);

    CHECK_EQ(den_model_queue_pick_up(&queue, 1u), 1);
    CHECK_EQ(den_model_queue_carry_move(&queue, 2), 1);

    /* §6.5: "Centre drops it where it lands." */
    CHECK_EQ(den_model_queue_carry_drop(&queue), 1);
    CHECK_EQ(den_model_queue_carrying(&queue), 0);
    CHECK(rows_match(&queue, b_last, 4u));

    /* The carry is over: dropping again, and the carry reads, refuse. */
    CHECK_EQ(den_model_queue_carry_drop(&queue), 0);
    CHECK_EQ(den_model_queue_carry_cancel(&queue), 0);
    CHECK_EQ(den_model_queue_carry_move(&queue, 1), 0);
    CHECK(rows_match(&queue, b_last, 4u));
    return 0;
}

static int test_cancel_returns_it_to_where_it_came_from(void)
{
    den_model_queue queue;
    den_model_track slots[4];
    const den_model_track four[4] = { ID_A, ID_B, ID_C, ID_D };
    const den_model_track b_last[4] = { ID_A, ID_C, ID_D, ID_B };
    const den_model_track d_second[4] = { ID_A, ID_D, ID_B, ID_C };

    CHECK_EQ(den_model_queue_init(&queue, slots, 4u), 1);
    CHECK_EQ(den_model_queue_set(&queue, four, 4u), 1);

    /* §6.5: "Menu puts it back where it came from" — from any distance, and
     * the others fall back around it. */
    CHECK_EQ(den_model_queue_pick_up(&queue, 1u), 1);
    CHECK_EQ(den_model_queue_carry_move(&queue, 2), 1);
    CHECK(rows_match(&queue, b_last, 4u));
    CHECK_EQ(den_model_queue_carry_cancel(&queue), 1);
    CHECK_EQ(den_model_queue_carrying(&queue), 0);
    CHECK(rows_match(&queue, four, 4u));

    /* Upward first, then cancel: still exactly the original run. */
    CHECK_EQ(den_model_queue_pick_up(&queue, 3u), 1);
    CHECK_EQ(den_model_queue_carry_move(&queue, -2), 1);
    CHECK(rows_match(&queue, d_second, 4u));
    CHECK_EQ(den_model_queue_carry_cancel(&queue), 1);
    CHECK(rows_match(&queue, four, 4u));

    /* A pickup with no move, cancelled, is the same run too. */
    CHECK_EQ(den_model_queue_pick_up(&queue, 2u), 1);
    CHECK_EQ(den_model_queue_carry_cancel(&queue), 1);
    CHECK(rows_match(&queue, four, 4u));
    return 0;
}

static int test_a_carried_row_blocks_every_other_edit(void)
{
    den_model_queue queue;
    den_model_track slots[4];
    den_model_track got;
    const den_model_track three[3] = { ID_A, ID_B, ID_C };
    const den_model_track moved[3] = { ID_A, ID_C, ID_B };

    CHECK_EQ(den_model_queue_init(&queue, slots, 4u), 1);
    CHECK_EQ(den_model_queue_set(&queue, three, 3u), 1);
    CHECK_EQ(den_model_queue_pick_up(&queue, 1u), 1);
    CHECK_EQ(den_model_queue_carry_move(&queue, 1), 1);
    CHECK(rows_match(&queue, moved, 3u));

    /* §6.5's "removing is a separate act from carrying", taken to its
     * conclusion: while a row is held, the carry is the only thing happening
     * to the queue. */
    CHECK_EQ(den_model_queue_append(&queue, ID_E), 0);
    CHECK_EQ(den_model_queue_remove(&queue, 2u), 0);
    CHECK_EQ(den_model_queue_set(&queue, three, 3u), 0);
    CHECK_EQ(den_model_queue_clear(&queue), 0);
    CHECK_EQ(den_model_queue_play_from(&queue, 2u), 0);
    /* The one the design has not settled: a track ends mid-carry. The module
     * refuses rather than inventing a fixup for the row in hand. */
    CHECK_EQ(den_model_queue_advance(&queue), 0);
    CHECK_EQ(den_model_queue_count(&queue), 3u);
    CHECK(rows_match(&queue, moved, 3u));

    /* The carry's own acts still work, and ending them unblocks the rest.
     * The -1 put B back at row 1 before the drop, so the run is {A, B, C, E}
     * and what plays next is the row right under the playing one. */
    CHECK_EQ(den_model_queue_carry_move(&queue, -1), 1);
    CHECK_EQ(den_model_queue_carry_drop(&queue), 1);
    CHECK_EQ(den_model_queue_append(&queue, ID_E), 1);
    CHECK_EQ(den_model_queue_next(&queue, &got), 1);
    CHECK_EQ(got, ID_B);
    return 0;
}

static int test_advance_hands_the_run_to_the_next_row(void)
{
    den_model_queue queue;
    den_model_track slots[4];
    den_model_track got;
    const den_model_track three[3] = { ID_A, ID_B, ID_C };
    const den_model_track two[2] = { ID_B, ID_C };
    const den_model_track one[1] = { ID_C };

    CHECK_EQ(den_model_queue_init(&queue, slots, 4u), 1);
    CHECK_EQ(den_model_queue_set(&queue, three, 3u), 1);

    CHECK_EQ(den_model_queue_next(&queue, &got), 1);
    CHECK_EQ(got, ID_B);

    CHECK_EQ(den_model_queue_advance(&queue), 1);
    CHECK(rows_match(&queue, two, 2u));
    CHECK_EQ(den_model_queue_playing(&queue, &got), 1);
    CHECK_EQ(got, ID_B);
    CHECK_EQ(den_model_queue_upcoming(&queue), 1u);

    CHECK_EQ(den_model_queue_advance(&queue), 1);
    CHECK(rows_match(&queue, one, 1u));
    CHECK_EQ(den_model_queue_upcoming(&queue), 0u);
    CHECK_EQ(den_model_queue_next(&queue, &got), 0);

    /* The last row is consumed like any other: the return says a row was
     * consumed, and the empty queue is the caller's answer that the run is
     * over. */
    CHECK_EQ(den_model_queue_advance(&queue), 1);
    CHECK_EQ(den_model_queue_count(&queue), 0u);
    CHECK_EQ(den_model_queue_playing(&queue, &got), 0);
    CHECK_EQ(den_model_queue_advance(&queue), 0);
    return 0;
}

static int test_play_from_makes_the_chosen_row_the_playing_row(void)
{
    den_model_queue queue;
    den_model_track slots[4];
    den_model_track got;
    const den_model_track four[4] = { ID_A, ID_B, ID_C, ID_D };
    const den_model_track from_two[2] = { ID_C, ID_D };

    CHECK_EQ(den_model_queue_init(&queue, slots, 4u), 1);
    CHECK_EQ(den_model_queue_set(&queue, four, 4u), 1);

    /* §6.4's Centre in the queue: "play from here." The rows above the
     * chosen one are skipped, and what follows it is untouched. */
    CHECK_EQ(den_model_queue_play_from(&queue, 2u), 1);
    CHECK(rows_match(&queue, from_two, 2u));
    CHECK_EQ(den_model_queue_playing(&queue, &got), 1);
    CHECK_EQ(got, ID_C);
    CHECK_EQ(den_model_queue_next(&queue, &got), 1);
    CHECK_EQ(got, ID_D);

    /* The playing row already plays, so choosing it changes nothing. */
    CHECK_EQ(den_model_queue_play_from(&queue, 0u), 1);
    CHECK(rows_match(&queue, from_two, 2u));

    CHECK_EQ(den_model_queue_play_from(&queue, 2u), 0); /* past the end now */
    CHECK_EQ(den_model_queue_clear(&queue), 1);
    CHECK_EQ(den_model_queue_play_from(&queue, 0u), 0); /* nothing playing */
    return 0;
}

static int test_append_is_the_lists_act_not_the_queues(void)
{
    den_model_queue queue;
    den_model_track slots[4];
    den_model_track got;
    const den_model_track two[2] = { ID_A, ID_B };
    const den_model_track three[3] = { ID_A, ID_B, ID_E };
    const den_model_track back[3] = { ID_A, ID_B, ID_C };

    CHECK_EQ(den_model_queue_init(&queue, slots, 3u), 1);

    /* §4.5: "Nothing is added from the queue — adding happens in the lists,
     * where the choice was made." With nothing playing there is no "next" to
     * append after, so the lists play something first. */
    CHECK_EQ(den_model_queue_append(&queue, ID_E), 0);
    CHECK_EQ(den_model_queue_set(&queue, two, 2u), 1);
    CHECK_EQ(den_model_queue_append(&queue, ID_E), 1);
    CHECK(rows_match(&queue, three, 3u));
    CHECK_EQ(den_model_queue_next(&queue, &got), 1);
    CHECK_EQ(got, ID_B);

    /* Full storage, and a "no track": both refused, both change nothing. */
    CHECK_EQ(den_model_queue_append(&queue, ID_A), 0);
    CHECK_EQ(den_model_queue_count(&queue), 3u);
    CHECK_EQ(den_model_queue_remove(&queue, 2u), 1);
    CHECK_EQ(den_model_queue_append(&queue, DEN_MODEL_TRACK_NONE), 0);
    CHECK_EQ(den_model_queue_count(&queue), 2u);
    CHECK_EQ(den_model_queue_append(&queue, ID_C), 1);
    CHECK(rows_match(&queue, back, 3u));
    return 0;
}

static int test_capacity_one_holds_only_the_playing_row(void)
{
    den_model_queue queue;
    den_model_track slots[1];
    const den_model_track one[1] = { ID_A };
    const den_model_track two[2] = { ID_A, ID_B };

    CHECK_EQ(den_model_queue_init(&queue, slots, 1u), 1);
    CHECK_EQ(den_model_queue_set(&queue, two, 2u), 0);
    CHECK_EQ(den_model_queue_set(&queue, one, 1u), 1);
    CHECK_EQ(den_model_queue_count(&queue), 1u);
    CHECK_EQ(den_model_queue_append(&queue, ID_B), 0);
    CHECK_EQ(den_model_queue_pick_up(&queue, 0u), 0);

    /* The run of one ends like any other: consumed, and the queue is empty. */
    CHECK_EQ(den_model_queue_advance(&queue), 1);
    CHECK_EQ(den_model_queue_count(&queue), 0u);
    return 0;
}

/* The ring: logical rows are (head + row) wrapped by one subtract, so every
 * edit — advance, play_from, append, remove, carry — is exercised here with
 * head away from slot 0 and rows living on both sides of the physical end.
 * The queue carries no repeat word of its own (repeat is
 * den_model_playback's setting), so advance always consumes: the repeated
 * advances below are the ring being walked to and past its wrap point. */
static int test_ring_wraparound_for_every_edit(void)
{
    den_model_queue queue;
    den_model_track slots[8];
    den_model_track got;
    uint32_t row = 0u;
    const den_model_track eight[8] = {
        ID_A, ID_B, ID_C, ID_D, ID_E, (den_model_track)15, (den_model_track)16,
        (den_model_track)17
    };
    const den_model_track after_advance[5] = { ID_D, ID_E, (den_model_track)15,
                                               (den_model_track)16,
                                               (den_model_track)17 };
    const den_model_track after_play_from[3] = { (den_model_track)15,
                                                 (den_model_track)16,
                                                 (den_model_track)17 };
    const den_model_track refilled[8] = { (den_model_track)15,
                                          (den_model_track)16,
                                          (den_model_track)17,
                                          (den_model_track)18,
                                          (den_model_track)19,
                                          (den_model_track)20,
                                          (den_model_track)21,
                                          (den_model_track)22 };
    const den_model_track after_remove[7] = { (den_model_track)15,
                                              (den_model_track)17,
                                              (den_model_track)18,
                                              (den_model_track)19,
                                              (den_model_track)20,
                                              (den_model_track)21,
                                              (den_model_track)22 };
    const den_model_track carried_up[7] = { (den_model_track)15,
                                            (den_model_track)17,
                                            (den_model_track)21,
                                            (den_model_track)18,
                                            (den_model_track)19,
                                            (den_model_track)20,
                                            (den_model_track)22 };
    const den_model_track dropped[7] = { (den_model_track)15,
                                         (den_model_track)17,
                                         (den_model_track)18,
                                         (den_model_track)19,
                                         (den_model_track)20,
                                         (den_model_track)22,
                                         (den_model_track)21 };
    const den_model_track wrapped_tail[4] = { (den_model_track)19,
                                              (den_model_track)20,
                                              (den_model_track)22,
                                              (den_model_track)21 };
    const den_model_track wrapped_play[3] = { (den_model_track)21,
                                              (den_model_track)22,
                                              (den_model_track)23 };
    const den_model_track two[2] = { ID_A, ID_B };

    CHECK_EQ(den_model_queue_init(&queue, slots, 8u), 1);
    CHECK_EQ(den_model_queue_set(&queue, eight, 8u), 1);
    CHECK_EQ(queue.head, 0u);

    /* Advance is a head move, not a shift: three rows consumed, head at 3,
     * and the remaining rows read exactly as they did when added. */
    CHECK_EQ(den_model_queue_advance(&queue), 1);
    CHECK_EQ(den_model_queue_advance(&queue), 1);
    CHECK_EQ(den_model_queue_advance(&queue), 1);
    CHECK_EQ(queue.head, 3u);
    CHECK_EQ(den_model_queue_count(&queue), 5u);
    CHECK(rows_match(&queue, after_advance, 5u));

    /* Play-from skips by re-homing head on the chosen row. */
    CHECK_EQ(den_model_queue_play_from(&queue, 2u), 1);
    CHECK_EQ(queue.head, 5u);
    CHECK_EQ(den_model_queue_count(&queue), 3u);
    CHECK(rows_match(&queue, after_play_from, 3u));

    /* Appending past the physical end wraps into the low slots. */
    CHECK_EQ(den_model_queue_append(&queue, (den_model_track)18), 1);
    CHECK_EQ(den_model_queue_append(&queue, (den_model_track)19), 1);
    CHECK_EQ(den_model_queue_append(&queue, (den_model_track)20), 1);
    CHECK_EQ(den_model_queue_append(&queue, (den_model_track)21), 1);
    CHECK_EQ(den_model_queue_append(&queue, (den_model_track)22), 1);
    CHECK_EQ(den_model_queue_count(&queue), 8u);
    CHECK(rows_match(&queue, refilled, 8u));
    CHECK_EQ(queue.slots[0], (den_model_track)18);
    CHECK_EQ(queue.slots[4], (den_model_track)22);

    /* Remove shifts the rows below up, across the wrap. */
    CHECK_EQ(den_model_queue_remove(&queue, 1u), 1);
    CHECK(rows_match(&queue, after_remove, 7u));

    /* The carry moves through the ring in both directions, and Menu puts
     * the row back at its origin through the wrap too. */
    CHECK_EQ(den_model_queue_pick_up(&queue, 5u), 1);
    CHECK_EQ(den_model_queue_carry_move(&queue, -3), 1);
    CHECK(rows_match(&queue, carried_up, 7u));
    CHECK_EQ(den_model_queue_carry_row(&queue, &row), 1);
    CHECK_EQ(row, 2u);
    CHECK_EQ(den_model_queue_carry_cancel(&queue), 1);
    CHECK(rows_match(&queue, after_remove, 7u));
    CHECK_EQ(den_model_queue_pick_up(&queue, 6u), 1);
    CHECK_EQ(den_model_queue_carry_move(&queue, -1), 1);
    CHECK_EQ(den_model_queue_carry_drop(&queue), 1);
    CHECK(rows_match(&queue, dropped, 7u));

    /* Walking head off the physical end wraps it to slot 0. */
    CHECK_EQ(den_model_queue_advance(&queue), 1);
    CHECK_EQ(den_model_queue_advance(&queue), 1);
    CHECK_EQ(den_model_queue_advance(&queue), 1);
    CHECK_EQ(queue.head, 0u);
    CHECK_EQ(den_model_queue_count(&queue), 4u);
    CHECK(rows_match(&queue, wrapped_tail, 4u));
    CHECK_EQ(den_model_queue_play_from(&queue, 0u), 1);
    CHECK(rows_match(&queue, wrapped_tail, 4u));

    /* Emptying the run and setting a fresh one re-homes the ring. */
    CHECK_EQ(den_model_queue_play_from(&queue, 3u), 1);
    CHECK_EQ(den_model_queue_playing(&queue, &got), 1);
    CHECK_EQ(got, (den_model_track)21);
    CHECK_EQ(den_model_queue_advance(&queue), 1);
    CHECK_EQ(den_model_queue_count(&queue), 0u);
    CHECK_EQ(den_model_queue_set(&queue, two, 2u), 1);
    CHECK_EQ(queue.head, 0u);
    CHECK(rows_match(&queue, two, 2u));

    /* Play-from itself wraps: head 6 + row 5 crosses capacity 8 to slot 3. */
    CHECK_EQ(den_model_queue_set(&queue, eight, 8u), 1);
    CHECK_EQ(den_model_queue_play_from(&queue, 6u), 1);
    CHECK_EQ(queue.head, 6u);
    CHECK_EQ(den_model_queue_append(&queue, (den_model_track)18), 1);
    CHECK_EQ(den_model_queue_append(&queue, (den_model_track)19), 1);
    CHECK_EQ(den_model_queue_append(&queue, (den_model_track)20), 1);
    CHECK_EQ(den_model_queue_append(&queue, (den_model_track)21), 1);
    CHECK_EQ(den_model_queue_append(&queue, (den_model_track)22), 1);
    CHECK_EQ(den_model_queue_append(&queue, (den_model_track)23), 1);
    CHECK_EQ(den_model_queue_play_from(&queue, 5u), 1);
    CHECK_EQ(queue.head, 3u);
    CHECK_EQ(den_model_queue_count(&queue), 3u);
    CHECK(rows_match(&queue, wrapped_play, 3u));
    return 0;
}

/* More rows than 8,192 — and past the old 65,535 ceiling, which is the
 * point of the widening: a run that simply did not fit the old type. */
#define LARGE_ROWS 70000u

static int test_more_than_8192_rows_in_one_run(void)
{
    static den_model_track slots[LARGE_ROWS];
    static den_model_track source[LARGE_ROWS];
    den_model_queue queue;
    den_model_track got;
    uint32_t row = 0u;
    uint32_t i;
    const den_model_track two[2] = { 700001u, 700002u };

    for (i = 0u; i < LARGE_ROWS; i++)
    {
        source[i] = (den_model_track)(i + 1u);
    }
    CHECK_EQ(den_model_queue_init(&queue, slots, LARGE_ROWS), 1);
    CHECK_EQ(den_model_queue_set(&queue, source, LARGE_ROWS), 1);
    CHECK_EQ(den_model_queue_count(&queue), LARGE_ROWS);
    CHECK_EQ(den_model_queue_upcoming(&queue), LARGE_ROWS - 1u);
    CHECK(rows_match(&queue, source, LARGE_ROWS));
    CHECK_EQ(den_model_queue_row(&queue, LARGE_ROWS - 1u, &got), 1);
    CHECK_EQ(got, (den_model_track)LARGE_ROWS);
    CHECK_EQ(den_model_queue_row(&queue, LARGE_ROWS, &got), 0);

    /* Play from past the old ceiling: 4,464 rows remain, head re-homed. */
    CHECK_EQ(den_model_queue_play_from(&queue, 65536u), 1);
    CHECK_EQ(queue.head, 65536u);
    CHECK_EQ(den_model_queue_count(&queue), LARGE_ROWS - 65536u);
    CHECK(rows_match(&queue, &source[65536u], LARGE_ROWS - 65536u));

    /* Appending at the wrapped end lands in physical slot 0. */
    CHECK_EQ(den_model_queue_append(&queue, (den_model_track)700001u), 1);
    CHECK_EQ(queue.slots[0], (den_model_track)700001u);
    CHECK_EQ(den_model_queue_row(&queue, 4464u, &got), 1);
    CHECK_EQ(got, (den_model_track)700001u);

    /* Remove and carry behave at the far end of a wrapped large run. */
    CHECK_EQ(den_model_queue_remove(&queue, 1u), 1);
    CHECK_EQ(den_model_queue_count(&queue), 4464u);
    CHECK_EQ(den_model_queue_row(&queue, 1u, &got), 1);
    CHECK_EQ(got, (den_model_track)65539u);
    CHECK_EQ(den_model_queue_pick_up(&queue, 4463u), 1);
    CHECK_EQ(den_model_queue_carry_move(&queue, -2), 1);
    CHECK_EQ(den_model_queue_carry_row(&queue, &row), 1);
    CHECK_EQ(row, 4461u);
    CHECK_EQ(den_model_queue_row(&queue, row, &got), 1);
    CHECK_EQ(got, (den_model_track)700001u);
    CHECK_EQ(den_model_queue_carry_cancel(&queue), 1);
    CHECK_EQ(den_model_queue_row(&queue, 4463u, &got), 1);
    CHECK_EQ(got, (den_model_track)700001u);

    /* Advancing through all but the last row leaves the appended track
     * playing at the physical end; one more advance wraps head to slot 0
     * and empties the run. */
    for (i = 0u; i < 4463u; i++)
    {
        CHECK_EQ(den_model_queue_advance(&queue), 1);
    }
    CHECK_EQ(queue.head, 69999u);
    CHECK_EQ(den_model_queue_count(&queue), 1u);
    CHECK_EQ(den_model_queue_playing(&queue, &got), 1);
    CHECK_EQ(got, (den_model_track)700001u);
    CHECK_EQ(den_model_queue_advance(&queue), 1);
    CHECK_EQ(queue.head, 0u);
    CHECK_EQ(den_model_queue_count(&queue), 0u);
    CHECK_EQ(den_model_queue_set(&queue, two, 2u), 1);
    CHECK_EQ(queue.head, 0u);
    CHECK(rows_match(&queue, two, 2u));
    return 0;
}

/* --- the second implementation the long carry run is checked against -----
 *
 * Two passes where the module splices in one: take the row out, then put it
 * back somewhere else. Written from §6.5's words rather than from the module,
 * so agreement between the two is evidence rather than a tautology.
 *
 * Both helpers and every array in the proof are SHADOW_ROWS long. The insert
 * starts at the last row, not one past it: it used to loop from 8 on an array
 * of 8 and wrote the stack redzone on every one of the 4,000 steps.
 */
#define SHADOW_ROWS 8u

static void shadow_remove(den_model_track *rows, uint32_t at,
                          den_model_track *out)
{
    uint32_t i;

    *out = rows[at];
    for (i = (uint32_t)at; i + 1u < SHADOW_ROWS; i++)
    {
        rows[i] = rows[i + 1u];
    }
}

static void shadow_insert(den_model_track *rows, uint32_t at,
                          den_model_track value)
{
    uint32_t i;

    for (i = SHADOW_ROWS - 1u; i > (uint32_t)at; i--)
    {
        rows[i] = rows[i - 1u];
    }
    rows[at] = value;
}

static uint32_t next_step(uint32_t *state)
{
    *state = (*state * 1664525u) + 1013904223u;
    return *state >> 16;
}

static int test_carry_and_drop_survive_a_long_interleaving(void)
{
    den_model_queue queue;
    den_model_track slots[SHADOW_ROWS];
    den_model_track shadow[SHADOW_ROWS];
    uint32_t state = 1u; /* fixed: the run is the same on every machine */
    uint32_t step;
    uint32_t carried = 0u;
    uint32_t origin = 0u;
    const den_model_track eight[SHADOW_ROWS] = {
        ID_A, ID_B, ID_C, ID_D, (den_model_track)15, (den_model_track)16,
        (den_model_track)17, (den_model_track)18
    };

    CHECK_EQ(den_model_queue_init(&queue, slots, SHADOW_ROWS), 1);
    CHECK_EQ(den_model_queue_set(&queue, eight, SHADOW_ROWS), 1);
    for (step = 0u; step < SHADOW_ROWS; step++)
    {
        shadow[step] = eight[step];
    }

    for (step = 0u; step < 4000u; step++)
    {
        uint32_t roll = next_step(&state);

        if (den_model_queue_carrying(&queue) == 0)
        {
            /* The suite may divide; the module may not. */
            carried = (uint32_t)(1u + (roll % (SHADOW_ROWS - 1u)));
            origin = carried;
            CHECK_EQ(den_model_queue_pick_up(&queue, carried), 1);
        }
        else if ((roll % 5u) < 3u)
        {
            int32_t steps = (int32_t)(roll % 9u) - 4;
            int32_t target = (int32_t)carried + steps;
            den_model_track held;

            if (target < 1)
            {
                target = 1;
            }
            if (target > (int32_t)(SHADOW_ROWS - 1u))
            {
                target = (int32_t)(SHADOW_ROWS - 1u);
            }
            shadow_remove(shadow, carried, &held);
            shadow_insert(shadow, (uint32_t)target, held);
            carried = (uint32_t)target;
            CHECK_EQ(den_model_queue_carry_move(&queue, steps), 1);
        }
        else if ((roll % 5u) == 3u)
        {
            den_model_track held;

            /* Menu: back to the origin, exactly. */
            if (carried != origin)
            {
                shadow_remove(shadow, carried, &held);
                shadow_insert(shadow, origin, held);
            }
            carried = origin;
            CHECK_EQ(den_model_queue_carry_cancel(&queue), 1);
            CHECK_EQ(den_model_queue_carrying(&queue), 0);
        }
        else
        {
            /* Centre: it stays where it landed. */
            CHECK_EQ(den_model_queue_carry_drop(&queue), 1);
            CHECK_EQ(den_model_queue_carrying(&queue), 0);
        }

        CHECK(rows_match(&queue, shadow, SHADOW_ROWS));
        CHECK_EQ(den_model_queue_count(&queue), SHADOW_ROWS);
        CHECK_EQ(den_model_queue_row(&queue, 0u, &(den_model_track){ 0u }), 1);
        /* §6.5: the playing row never moves while another row is carried. */
        {
            den_model_track playing = DEN_MODEL_TRACK_NONE;

            CHECK_EQ(den_model_queue_playing(&queue, &playing), 1);
            CHECK_EQ(playing, ID_A);
        }
        if (den_model_queue_carrying(&queue) == 1)
        {
            uint32_t where = 0u;

            CHECK_EQ(den_model_queue_carry_row(&queue, &where), 1);
            CHECK(where >= 1u);
            CHECK(where <= (uint32_t)(SHADOW_ROWS - 1u));
            CHECK_EQ(where, carried);
        }
    }
    return 0;
}

static int test_null_is_survivable(void)
{
    den_model_queue queue;
    den_model_track slots[4];
    den_model_track got = ID_A;
    uint32_t row = 7u;
    const den_model_track two[2] = { ID_A, ID_B };

    CHECK_EQ(den_model_queue_init(&queue, slots, 4u), 1);
    CHECK_EQ(den_model_queue_set(&queue, two, 2u), 1);

    CHECK_EQ(den_model_queue_count(0), 0u);
    CHECK_EQ(den_model_queue_upcoming(0), 0u);
    CHECK_EQ(den_model_queue_carrying(0), 0);
    CHECK_EQ(den_model_queue_row(0, 0u, &got), 0);
    CHECK_EQ(den_model_queue_row(&queue, 0u, 0), 0);
    CHECK_EQ(den_model_queue_playing(0, &got), 0);
    CHECK_EQ(den_model_queue_next(0, &got), 0);
    CHECK_EQ(den_model_queue_set(0, two, 2u), 0);
    CHECK_EQ(den_model_queue_append(0, ID_A), 0);
    CHECK_EQ(den_model_queue_remove(0, 1u), 0);
    CHECK_EQ(den_model_queue_pick_up(0, 1u), 0);
    CHECK_EQ(den_model_queue_carry_row(&queue, 0), 0);
    CHECK_EQ(den_model_queue_carry_row(0, &row), 0);
    CHECK_EQ(row, 7u);
    CHECK_EQ(den_model_queue_carry_move(0, 1), 0);
    CHECK_EQ(den_model_queue_carry_drop(0), 0);
    CHECK_EQ(den_model_queue_carry_cancel(0), 0);
    CHECK_EQ(den_model_queue_advance(0), 0);
    CHECK_EQ(den_model_queue_play_from(0, 1u), 0);
    CHECK_EQ(den_model_queue_clear(0), 0);

    /* The queue itself is untouched by all of that. */
    CHECK(rows_match(&queue, two, 2u));
    CHECK_EQ(den_model_queue_playing(&queue, &got), 1);
    CHECK_EQ(got, ID_A);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "init refuses what cannot hold a row",
          test_init_refuses_what_cannot_hold_a_row },
        { "set starts a run with the playing row first",
          test_set_starts_a_run_with_the_playing_row_first },
        { "the playing row is not editable",
          test_the_playing_row_is_not_editable },
        { "remove takes the row and shifts what is below",
          test_remove_takes_the_row_and_shifts_what_is_below },
        { "pick up holds one row and names where it is",
          test_pick_up_holds_one_row_and_names_where_it_is },
        { "the wheel moves it and only it",
          test_the_wheel_moves_it_and_only_it },
        { "drop keeps it where it lands",
          test_drop_keeps_it_where_it_lands },
        { "cancel returns it to where it came from",
          test_cancel_returns_it_to_where_it_came_from },
        { "a carried row blocks every other edit",
          test_a_carried_row_blocks_every_other_edit },
        { "advance hands the run to the next row",
          test_advance_hands_the_run_to_the_next_row },
        { "play from makes the chosen row the playing row",
          test_play_from_makes_the_chosen_row_the_playing_row },
        { "append is the lists' act, not the queue's",
          test_append_is_the_lists_act_not_the_queues },
        { "capacity one holds only the playing row",
          test_capacity_one_holds_only_the_playing_row },
        { "ring wraparound for every edit",
          test_ring_wraparound_for_every_edit },
        { "more than 8192 rows in one run",
          test_more_than_8192_rows_in_one_run },
        { "carry and drop survive a long interleaving",
          test_carry_and_drop_survive_a_long_interleaving },
        { "null is survivable", test_null_is_survivable },
    };

    return den_test_run("model queue", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
