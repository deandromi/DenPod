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

/* --- §4.7 smart shuffling: the ordering policy ---------------------------
 * The random source is a stub the test steers: first-eligible, last-
 * eligible, an out-of-contract return, and a small LCG for seed sweeps.
 * The claims are the policy's own: a permutation out, de-clumping where
 * the remaining entries allow it, just-played behind fresh, and the
 * predecessor respected. */

struct shuffle_rng
{
    uint32_t state;
    uint32_t calls;
};

static uint32_t shuffle_rng_first(void *context, uint32_t limit)
{
    struct shuffle_rng *rng = (struct shuffle_rng *)context;

    (void)limit;
    rng->calls += 1u;
    return 0u;
}

static uint32_t shuffle_rng_last(void *context, uint32_t limit)
{
    struct shuffle_rng *rng = (struct shuffle_rng *)context;

    rng->calls += 1u;
    return (limit > 0u) ? (limit - 1u) : 0u;
}

static uint32_t shuffle_rng_over(void *context, uint32_t limit)
{
    struct shuffle_rng *rng = (struct shuffle_rng *)context;

    rng->calls += 1u;
    return limit + 100u; /* out of contract: the policy must clamp, not obey */
}

static uint32_t shuffle_rng_lcg(void *context, uint32_t limit)
{
    struct shuffle_rng *rng = (struct shuffle_rng *)context;
    uint32_t x = rng->state;

    if (x == 0u)
        x = 0x13579BDFu;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng->state = x;
    rng->calls += 1u;
    if (limit <= 1u)
        return 0u;
    return (uint32_t)(((uint64_t)(x & 0xFFFFu) * (uint64_t)limit) >> 16);
}

#define SHUFFLE_TRACK(i) ((den_model_track)(100u + (i)))

static void shuffle_fill(den_model_playback_shuffle_entry *entries,
                         const uint32_t *albums, const uint32_t *artists,
                         const uint8_t *just_played, uint32_t count)
{
    uint32_t i;

    for (i = 0u; i < count; ++i)
    {
        entries[i].track = SHUFFLE_TRACK(i);
        entries[i].album_id = (albums != NULL) ? albums[i] : 0u;
        entries[i].artist_id = (artists != NULL) ? artists[i] : 0u;
        entries[i].album_id_valid = DEN_MODEL_SHUFFLE_ID_LEGACY;
        entries[i].artist_id_valid = DEN_MODEL_SHUFFLE_ID_LEGACY;
        entries[i].just_played = (just_played != NULL) ? just_played[i] : 0u;
    }
}

static int shuffle_is_permutation(
    const den_model_playback_shuffle_entry *before,
    const den_model_playback_shuffle_entry *after, uint32_t count)
{
    uint32_t used[32];
    uint32_t i;
    uint32_t j;

    if (count > (uint32_t)(sizeof(used) / sizeof(used[0])))
        return 0;
    for (i = 0u; i < count; ++i)
        used[i] = 0u;
    for (i = 0u; i < count; ++i)
    {
        int found = 0;

        for (j = 0u; j < count; ++j)
        {
            if ((used[j] == 0u) && (after[j].track == before[i].track))
            {
                used[j] = 1u;
                found = 1;
                break;
            }
        }
        if (found == 0)
            return 0;
    }
    return 1;
}

static uint32_t shuffle_clumps(const den_model_playback_shuffle_entry *entries,
                               uint32_t count)
{
    uint32_t n = 0u;
    uint32_t i;

    for (i = 1u; i < count; ++i)
    {
        const den_model_playback_shuffle_entry *prev = &entries[i - 1u];
        const den_model_playback_shuffle_entry *cur = &entries[i];

        if (((prev->album_id != 0u) && (prev->album_id == cur->album_id))
            || ((prev->artist_id != 0u)
                && (prev->artist_id == cur->artist_id)))
        {
            ++n;
        }
    }
    return n;
}

static int shuffle_same_order(const den_model_playback_shuffle_entry *a,
                              const den_model_playback_shuffle_entry *b,
                              uint32_t count)
{
    uint32_t i;

    for (i = 0u; i < count; ++i)
    {
        if (a[i].track != b[i].track)
            return 0;
    }
    return 1;
}

static int test_smart_shuffle_permutates_and_moves(void)
{
    static const uint32_t albums[6] = { 1u, 2u, 3u, 4u, 5u, 6u };
    static const uint32_t artists[6] = { 11u, 12u, 13u, 14u, 15u, 16u };
    den_model_playback_shuffle_entry entries[6];
    den_model_playback_shuffle_entry before[6];
    den_model_playback_shuffle_entry alt[6];
    struct shuffle_rng rng = { 1u, 0u };

    shuffle_fill(before, albums, artists, NULL, 6u);

    shuffle_fill(entries, albums, artists, NULL, 6u);
    CHECK_EQ(den_model_playback_smart_shuffle(entries, 6u, 0u, 0u, 0,
                                              shuffle_rng_last, &rng),
             1);
    CHECK(shuffle_is_permutation(before, entries, 6u));
    CHECK(!shuffle_same_order(before, entries, 6u));

    shuffle_fill(alt, albums, artists, NULL, 6u);
    rng.state = 1u;
    CHECK_EQ(den_model_playback_smart_shuffle(alt, 6u, 0u, 0u, 0,
                                              shuffle_rng_first, &rng),
             1);
    CHECK(shuffle_is_permutation(before, alt, 6u));
    CHECK(!shuffle_same_order(entries, alt, 6u));
    return 0;
}

static int test_smart_shuffle_spreads_albums_for_every_seed(void)
{
    static const uint32_t albums[6] = { 1u, 1u, 2u, 2u, 3u, 3u };
    static const uint32_t artists[6] = { 11u, 12u, 13u, 14u, 15u, 16u };
    den_model_playback_shuffle_entry before[6];
    uint32_t seed;

    shuffle_fill(before, albums, artists, NULL, 6u);
    for (seed = 1u; seed <= 40u; ++seed)
    {
        den_model_playback_shuffle_entry entries[6];
        struct shuffle_rng rng = { seed * 2654435761u + 1u, 0u };

        shuffle_fill(entries, albums, artists, NULL, 6u);
        CHECK_EQ(den_model_playback_smart_shuffle(entries, 6u, 0u, 0u, 0,
                                                  shuffle_rng_lcg, &rng),
                 1);
        CHECK(shuffle_is_permutation(before, entries, 6u));
        CHECK_EQ(shuffle_clumps(entries, 6u), 0u);
    }
    return 0;
}

static int test_smart_shuffle_spreads_artists(void)
{
    static const uint32_t albums[6] = { 1u, 2u, 3u, 4u, 5u, 6u };
    static const uint32_t artists[6] = { 7u, 7u, 8u, 8u, 9u, 9u };
    den_model_playback_shuffle_entry before[6];
    uint32_t seed;

    shuffle_fill(before, albums, artists, NULL, 6u);
    for (seed = 1u; seed <= 40u; ++seed)
    {
        den_model_playback_shuffle_entry entries[6];
        struct shuffle_rng rng = { seed * 40503u + 7u, 0u };

        shuffle_fill(entries, albums, artists, NULL, 6u);
        CHECK_EQ(den_model_playback_smart_shuffle(entries, 6u, 0u, 0u, 0,
                                                  shuffle_rng_lcg, &rng),
                 1);
        CHECK(shuffle_is_permutation(before, entries, 6u));
        CHECK_EQ(shuffle_clumps(entries, 6u), 0u);
    }
    return 0;
}

static int test_smart_shuffle_puts_just_played_last(void)
{
    static const uint32_t albums[3] = { 1u, 2u, 3u };
    static const uint32_t artists[3] = { 11u, 12u, 13u };
    static const uint8_t played[3] = { 1u, 0u, 0u };
    den_model_playback_shuffle_entry entries[3];
    struct shuffle_rng rng = { 1u, 0u };

    shuffle_fill(entries, albums, artists, played, 3u);
    CHECK_EQ(den_model_playback_smart_shuffle(entries, 3u, 0u, 0u, 0,
                                              shuffle_rng_first, &rng),
             1);
    CHECK_EQ(entries[2].track, SHUFFLE_TRACK(0));

    shuffle_fill(entries, albums, artists, played, 3u);
    rng.calls = 0u;
    CHECK_EQ(den_model_playback_smart_shuffle(entries, 3u, 0u, 0u, 0,
                                              shuffle_rng_last, &rng),
             1);
    CHECK_EQ(entries[2].track, SHUFFLE_TRACK(0));
    return 0;
}

static int test_smart_shuffle_respects_the_predecessor(void)
{
    /* Predecessor: album 1, artist 9. Track 0 shares the album, track 1
     * shares the artist; tracks 2 and 3 share neither, so the first placed
     * entry is one of theirs, whichever stub picks. */
    static const uint32_t albums[4] = { 1u, 5u, 2u, 3u };
    static const uint32_t artists[4] = { 11u, 9u, 12u, 13u };
    den_model_playback_shuffle_entry entries[4];
    struct shuffle_rng rng = { 1u, 0u };

    shuffle_fill(entries, albums, artists, NULL, 4u);
    CHECK_EQ(den_model_playback_smart_shuffle(entries, 4u, 1u, 9u, 1,
                                              shuffle_rng_first, &rng),
             1);
    CHECK((entries[0].track == SHUFFLE_TRACK(2))
          || (entries[0].track == SHUFFLE_TRACK(3)));

    shuffle_fill(entries, albums, artists, NULL, 4u);
    CHECK_EQ(den_model_playback_smart_shuffle(entries, 4u, 1u, 9u, 1,
                                              shuffle_rng_last, &rng),
             1);
    CHECK((entries[0].track == SHUFFLE_TRACK(2))
          || (entries[0].track == SHUFFLE_TRACK(3)));
    return 0;
}

static int test_smart_shuffle_unknown_ids_match_nothing(void)
{
    /* An entry whose album is unknown does not clump with a predecessor
     * whose album is known, and unknown entries clump with nothing: the
     * unknown entry is the only non-clumping first pick here. */
    static const uint32_t albums[3] = { 0u, 1u, 1u };
    static const uint32_t artists[3] = { 0u, 11u, 12u };
    den_model_playback_shuffle_entry entries[3];
    den_model_playback_shuffle_entry before[3];
    struct shuffle_rng rng = { 1u, 0u };

    shuffle_fill(before, albums, artists, NULL, 3u);

    shuffle_fill(entries, albums, artists, NULL, 3u);
    CHECK_EQ(den_model_playback_smart_shuffle(entries, 3u, 1u, 0u, 1,
                                              shuffle_rng_last, &rng),
             1);
    CHECK_EQ(entries[0].track, SHUFFLE_TRACK(0));
    CHECK(shuffle_is_permutation(before, entries, 3u));

    shuffle_fill(entries, NULL, NULL, NULL, 3u);
    CHECK_EQ(den_model_playback_smart_shuffle(entries, 3u, 0u, 0u, 0,
                                              shuffle_rng_last, &rng),
             1);
    CHECK(shuffle_is_permutation(before, entries, 3u));
    CHECK_EQ(shuffle_clumps(entries, 3u), 0u);
    return 0;
}

static int test_smart_shuffle_explicit_zero_ids_are_real_groups(void)
{
    static const uint32_t albums[4] = { 0u, 0u, 1u, 1u };
    static const uint32_t artists[4] = { 100u, 101u, 102u, 103u };
    den_model_playback_shuffle_entry entries[4];
    den_model_playback_shuffle_entry before[4];
    struct shuffle_rng rng = { 1u, 0u };
    uint32_t i;

    shuffle_fill(before, albums, artists, NULL, 4u);
    shuffle_fill(entries, albums, artists, NULL, 4u);
    for (i = 0u; i < 4u; ++i)
    {
        entries[i].album_id_valid = DEN_MODEL_SHUFFLE_ID_KNOWN;
        entries[i].artist_id_valid = DEN_MODEL_SHUFFLE_ID_KNOWN;
        before[i].album_id_valid = DEN_MODEL_SHUFFLE_ID_KNOWN;
        before[i].artist_id_valid = DEN_MODEL_SHUFFLE_ID_KNOWN;
    }

    /* The predecessor is album zero too. Tracks 2 and 3 are the only
     * non-clumping first choices; after that the two album groups must
     * alternate instead of zero being treated as unknown. */
    CHECK_EQ(den_model_playback_smart_shuffle_ex(
                 entries, 4u, 0u, 999u,
                 DEN_MODEL_SHUFFLE_ID_KNOWN, DEN_MODEL_SHUFFLE_ID_KNOWN, 1,
                 shuffle_rng_first, &rng),
             1);
    CHECK(shuffle_is_permutation(before, entries, 4u));
    CHECK(entries[0].album_id != 0u);
    for (i = 1u; i < 4u; ++i)
    {
        CHECK(entries[i].album_id != entries[i - 1u].album_id);
    }
    return 0;
}

static int test_smart_shuffle_when_everything_clumps_still_permutates(void)
{
    static const uint32_t albums[5] = { 1u, 1u, 1u, 1u, 1u };
    static const uint32_t artists[5] = { 7u, 7u, 7u, 7u, 7u };
    den_model_playback_shuffle_entry entries[5];
    den_model_playback_shuffle_entry before[5];
    struct shuffle_rng rng = { 99u, 0u };

    shuffle_fill(before, albums, artists, NULL, 5u);
    shuffle_fill(entries, albums, artists, NULL, 5u);
    CHECK_EQ(den_model_playback_smart_shuffle(entries, 5u, 0u, 0u, 0,
                                              shuffle_rng_lcg, &rng),
             1);
    CHECK(shuffle_is_permutation(before, entries, 5u));
    /* Four adjacencies, all of them unavoidable: one album, one artist. */
    CHECK_EQ(shuffle_clumps(entries, 5u), 4u);
    return 0;
}

static int test_smart_shuffle_refusals_and_trivial_counts(void)
{
    static const uint32_t albums[3] = { 1u, 2u, 3u };
    static const uint32_t artists[3] = { 11u, 12u, 13u };
    den_model_playback_shuffle_entry entries[3];
    den_model_playback_shuffle_entry before[3];
    struct shuffle_rng rng = { 1u, 0u };

    shuffle_fill(before, albums, artists, NULL, 3u);

    CHECK_EQ(den_model_playback_smart_shuffle(NULL, 3u, 0u, 0u, 0,
                                              shuffle_rng_first, &rng),
             0);

    shuffle_fill(entries, albums, artists, NULL, 3u);
    CHECK_EQ(den_model_playback_smart_shuffle(entries, 3u, 0u, 0u, 0, NULL,
                                              NULL),
             0);
    CHECK(shuffle_same_order(before, entries, 3u)); /* untouched */

    /* A run of one needs no randomness and asks for none. */
    rng.calls = 0u;
    CHECK_EQ(den_model_playback_smart_shuffle(entries, 1u, 0u, 0u, 0, NULL,
                                              NULL),
             1);
    CHECK_EQ(rng.calls, 0u);
    CHECK_EQ(entries[0].track, SHUFFLE_TRACK(0));

    CHECK_EQ(den_model_playback_smart_shuffle(entries, 0u, 0u, 0u, 0, NULL,
                                              NULL),
             1);

    /* An out-of-contract random return is clamped, not believed: still a
     * permutation, still placed. */
    shuffle_fill(entries, albums, artists, NULL, 3u);
    CHECK_EQ(den_model_playback_smart_shuffle(entries, 3u, 0u, 0u, 0,
                                              shuffle_rng_over, &rng),
             1);
    CHECK(shuffle_is_permutation(before, entries, 3u));
    return 0;
}

static int test_smart_shuffle_varies_with_the_seed(void)
{
    static const uint32_t albums[6] = { 1u, 2u, 3u, 4u, 5u, 6u };
    static const uint32_t artists[6] = { 11u, 12u, 13u, 14u, 15u, 16u };
    den_model_playback_shuffle_entry first[6];
    den_model_playback_shuffle_entry entries[6];
    int varied = 0;
    uint32_t seed;

    shuffle_fill(first, albums, artists, NULL, 6u);
    {
        struct shuffle_rng rng = { 1u, 0u };

        CHECK_EQ(den_model_playback_smart_shuffle(first, 6u, 0u, 0u, 0,
                                                  shuffle_rng_lcg, &rng),
                 1);
    }
    for (seed = 2u; seed <= 20u; ++seed)
    {
        struct shuffle_rng rng = { seed * 2654435761u + 1u, 0u };

        shuffle_fill(entries, albums, artists, NULL, 6u);
        CHECK_EQ(den_model_playback_smart_shuffle(entries, 6u, 0u, 0u, 0,
                                                  shuffle_rng_lcg, &rng),
                 1);
        if (!shuffle_same_order(first, entries, 6u))
            varied = 1;
    }
    CHECK(varied);
    return 0;
}

/* --- blocked smart shuffle past DEN_MODEL_SHUFFLE_BLOCK_MAX ---------------
 * Large runs are shuffled in blocks of up to DEN_MODEL_SHUFFLE_BLOCK_MAX,
 * each block taking the previous block's last placed entry as its seam
 * predecessor. The fixture makes a clump-free order provably available in
 * every block — each album (and its tied artist) appears exactly twice per
 * 512-row block, so at every position a non-clumping entry remains until
 * the last two, and the mate left last differs from the entry before it —
 * which makes "zero clumps, seams included" an exact expectation rather
 * than a hope about one seed. Permutation is checked exactly too: the
 * track ids encode the original index, so every index must appear once. */

static void shuffle_fill_blocked(den_model_playback_shuffle_entry *entries,
                                 uint32_t count)
{
    uint32_t i;

    for (i = 0u; i < count; ++i)
    {
        entries[i].track = SHUFFLE_TRACK(i);
        entries[i].album_id = (i % 256u) + 1u;
        entries[i].artist_id = entries[i].album_id + 1000u;
        entries[i].album_id_valid = DEN_MODEL_SHUFFLE_ID_LEGACY;
        entries[i].artist_id_valid = DEN_MODEL_SHUFFLE_ID_LEGACY;
        entries[i].just_played = 0u;
    }
}

static int shuffle_large_is_permutation(
    const den_model_playback_shuffle_entry *entries, uint32_t count)
{
    static uint8_t seen[8192];
    uint32_t i;

    if (count > (uint32_t)(sizeof(seen) / sizeof(seen[0])))
        return 0;
    for (i = 0u; i < count; ++i)
        seen[i] = 0u;
    for (i = 0u; i < count; ++i)
    {
        uint32_t origin;

        if (entries[i].track < (den_model_track)100u)
            return 0;
        origin = (uint32_t)entries[i].track - 100u;
        if ((origin >= count) || (seen[origin] != 0u))
            return 0;
        seen[origin] = 1u;
    }
    return 1;
}

static int shuffle_seams_never_clump(
    const den_model_playback_shuffle_entry *entries, uint32_t count)
{
    uint32_t seam;

    for (seam = DEN_MODEL_SHUFFLE_BLOCK_MAX; seam < count;
         seam += DEN_MODEL_SHUFFLE_BLOCK_MAX)
    {
        const den_model_playback_shuffle_entry *prev = &entries[seam - 1u];
        const den_model_playback_shuffle_entry *cur = &entries[seam];

        if (((prev->album_id != 0u) && (prev->album_id == cur->album_id))
            || ((prev->artist_id != 0u)
                && (prev->artist_id == cur->artist_id)))
        {
            return 0;
        }
    }
    return 1;
}

static int test_smart_shuffle_4096_rows_blocked_and_anchored(void)
{
    static den_model_playback_shuffle_entry entries[4096];
    struct shuffle_rng rng = { 0x2545F491u, 0u };

    shuffle_fill_blocked(entries, 4096u);
    /* Anchor on track 0's own ids: the first placed entry must not clump
     * with the predecessor, in the blocked path as in the whole-run one. */
    CHECK_EQ(den_model_playback_smart_shuffle(entries, 4096u, 1u, 1001u, 1,
                                              shuffle_rng_lcg, &rng),
             1);
    CHECK(shuffle_large_is_permutation(entries, 4096u));
    CHECK_EQ(shuffle_clumps(entries, 4096u), 0u);
    CHECK(shuffle_seams_never_clump(entries, 4096u));
    CHECK(entries[0].album_id != 1u);
    CHECK(entries[0].artist_id != 1001u);
    CHECK(rng.calls > 0u);
    return 0;
}

static int test_smart_shuffle_8192_rows_is_a_deterministic_permutation(void)
{
    static den_model_playback_shuffle_entry entries[8192];
    static den_model_playback_shuffle_entry again[8192];
    struct shuffle_rng rng = { 0x1234567u, 0u };
    uint32_t i;
    int varied = 0;

    shuffle_fill_blocked(entries, 8192u);
    CHECK_EQ(den_model_playback_smart_shuffle(entries, 8192u, 0u, 0u, 0,
                                              shuffle_rng_lcg, &rng),
             1);
    CHECK(shuffle_large_is_permutation(entries, 8192u));
    CHECK_EQ(shuffle_clumps(entries, 8192u), 0u);
    CHECK(shuffle_seams_never_clump(entries, 8192u));

    /* Same input, same seed: the identical order out. */
    shuffle_fill_blocked(again, 8192u);
    rng.state = 0x1234567u;
    rng.calls = 0u;
    CHECK_EQ(den_model_playback_smart_shuffle(again, 8192u, 0u, 0u, 0,
                                              shuffle_rng_lcg, &rng),
             1);
    CHECK(shuffle_large_is_permutation(again, 8192u));
    CHECK(shuffle_same_order(entries, again, 8192u));

    /* A different seed still permutes and de-clumps, and (for this fixed
     * seed pair) lands somewhere else. */
    shuffle_fill_blocked(again, 8192u);
    rng.state = 0x89ABCDEFu;
    rng.calls = 0u;
    CHECK_EQ(den_model_playback_smart_shuffle(again, 8192u, 0u, 0u, 0,
                                              shuffle_rng_lcg, &rng),
             1);
    CHECK(shuffle_large_is_permutation(again, 8192u));
    CHECK_EQ(shuffle_clumps(again, 8192u), 0u);
    for (i = 0u; i < 8192u; ++i)
    {
        if (again[i].track != entries[i].track)
            varied = 1;
    }
    CHECK(varied);
    return 0;
}

static int test_smart_shuffle_one_row_past_a_block(void)
{
    static den_model_playback_shuffle_entry entries[513];
    struct shuffle_rng rng = { 99u, 0u };

    shuffle_fill_blocked(entries, 513u);
    CHECK_EQ(den_model_playback_smart_shuffle(entries, 513u, 0u, 0u, 0,
                                              shuffle_rng_lcg, &rng),
             1);
    CHECK(shuffle_large_is_permutation(entries, 513u));
    /* The 512-row block is clump-free by the fixture's construction; the
     * lone entry of the second block can only clump at the seam, and only
     * when nothing in its one-entry block could avoid the predecessor. */
    CHECK(shuffle_clumps(entries, 513u) <= 1u);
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
        { "smart shuffle permutates and moves",
          test_smart_shuffle_permutates_and_moves },
        { "smart shuffle spreads albums for every seed",
          test_smart_shuffle_spreads_albums_for_every_seed },
        { "smart shuffle spreads artists",
          test_smart_shuffle_spreads_artists },
        { "smart shuffle puts just-played last",
          test_smart_shuffle_puts_just_played_last },
        { "smart shuffle respects the predecessor",
          test_smart_shuffle_respects_the_predecessor },
        { "smart shuffle unknown ids match nothing",
          test_smart_shuffle_unknown_ids_match_nothing },
        { "smart shuffle explicit zero ids are real groups",
          test_smart_shuffle_explicit_zero_ids_are_real_groups },
        { "smart shuffle permutates when everything clumps",
          test_smart_shuffle_when_everything_clumps_still_permutates },
        { "smart shuffle refusals and trivial counts",
          test_smart_shuffle_refusals_and_trivial_counts },
        { "smart shuffle varies with the seed",
          test_smart_shuffle_varies_with_the_seed },
        { "smart shuffle 4096 rows blocked and anchored",
          test_smart_shuffle_4096_rows_blocked_and_anchored },
        { "smart shuffle 8192 rows deterministic permutation",
          test_smart_shuffle_8192_rows_is_a_deterministic_permutation },
        { "smart shuffle one row past a block",
          test_smart_shuffle_one_row_past_a_block },
    };

    return den_test_run("model playback", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
