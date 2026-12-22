/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_model_playback.c — the clock of what is playing, and the person's two
 * settings.
 *
 * No floating point, no divide, no allocation, no state outside the struct
 * the caller holds (§12.10). The elapsed clock is one field and two guards,
 * because a clock that can wrap is a clock that can lie (§6.4's Prev rule
 * reads it). Whether a track is playing is not here: that is the queue's
 * count, and a second answer is a second thing to keep in step.
 */
#include "den_model_playback.h"

int den_model_playback_init(den_model_playback *playback)
{
    if (playback == 0)
    {
        return 0;
    }
    playback->elapsed_ms = 0u;
    playback->shuffle = 0u;
    playback->repeat = DEN_MODEL_REPEAT_OFF;
    return 1;
}

int den_model_playback_start(den_model_playback *playback)
{
    if (playback == 0)
    {
        return 0;
    }
    /* A new row in the queue begins: the old track's clock does not follow it
     * in. shuffle and repeat are the person's and are untouched (§3.6). */
    playback->elapsed_ms = 0u;
    return 1;
}

int den_model_playback_stop(den_model_playback *playback)
{
    /* Stop and start share the same clock reset; shuffle and repeat survive
     * both (§3.6). */
    return den_model_playback_start(playback);
}

int den_model_playback_advance(den_model_playback *playback, uint32_t ms)
{
    if (playback == 0)
    {
        return 0;
    }
    if (playback->elapsed_ms > (UINT32_MAX - ms))
    {
        /* Saturate, never wrap: a wrapped clock answers "just started"
         * (§6.4's three-second rule) at the top of its range, and the honest
         * statement at forty-nine days is that the clock is full. */
        playback->elapsed_ms = UINT32_MAX;
    }
    else
    {
        playback->elapsed_ms = playback->elapsed_ms + ms;
    }
    return 1;
}

uint32_t den_model_playback_elapsed(const den_model_playback *playback)
{
    return (playback == 0) ? 0u : playback->elapsed_ms;
}

int den_model_playback_seek(den_model_playback *playback, uint32_t ms)
{
    if (playback == 0)
    {
        return 0;
    }
    playback->elapsed_ms = ms;
    return 1;
}

int den_model_playback_set_shuffle(den_model_playback *playback, uint8_t on)
{
    if (playback == 0)
    {
        return 0;
    }
    playback->shuffle = (on != 0u) ? 1u : 0u;
    return 1;
}

int den_model_playback_shuffle(const den_model_playback *playback)
{
    return (playback == 0) ? 0 : (int)playback->shuffle;
}

int den_model_playback_set_repeat(den_model_playback *playback,
                                  den_model_repeat repeat)
{
    if (playback == 0)
    {
        return 0;
    }
    if ((repeat != DEN_MODEL_REPEAT_OFF) && (repeat != DEN_MODEL_REPEAT_ONE) &&
        (repeat != DEN_MODEL_REPEAT_ALL))
    {
        return 0; /* a fourth word is not one the screen can draw */
    }
    playback->repeat = repeat;
    return 1;
}

den_model_repeat den_model_playback_repeat(const den_model_playback *playback)
{
    return (playback == 0) ? DEN_MODEL_REPEAT_OFF : playback->repeat;
}

/* Legacy entries infer validity from a nonzero id. Explicit KNOWN makes zero
 * a real grouping key; explicit UNKNOWN matches nothing, including another
 * unknown, so entries whose metadata could not be read never clump together. */
static int shuffle_id_known(uint32_t id, uint8_t valid)
{
    if (valid == DEN_MODEL_SHUFFLE_ID_KNOWN)
    {
        return 1;
    }
    if (valid == DEN_MODEL_SHUFFLE_ID_UNKNOWN)
    {
        return 0;
    }
    return (id != 0u) ? 1 : 0;
}

static int shuffle_same_id(uint32_t a, uint8_t a_valid,
                           uint32_t b, uint8_t b_valid)
{
    return (shuffle_id_known(a, a_valid) != 0)
        && (shuffle_id_known(b, b_valid) != 0) && (a == b);
}

static int shuffle_clumps(const den_model_playback_shuffle_entry *entry,
                          uint32_t prev_album_id, uint8_t prev_album_valid,
                          uint32_t prev_artist_id, uint8_t prev_artist_valid)
{
    return shuffle_same_id(entry->album_id, entry->album_id_valid,
                           prev_album_id, prev_album_valid)
        || shuffle_same_id(entry->artist_id, entry->artist_id_valid,
                           prev_artist_id, prev_artist_valid);
}

/* The still-remaining group sizes, counted once into the entries' own
 * working fields and decremented as entries are placed, so the order is
 * quadratic in count rather than cubic: recounting per candidate per
 * position would be millions of comparisons at the queue cap. An unknown
 * id is a group of one — the entry itself, which a singleton counts too. */
static void shuffle_count_groups(den_model_playback_shuffle_entry *entries,
                                 uint32_t count)
{
    uint32_t i;
    uint32_t j;

    for (i = 0u; i < count; ++i)
    {
        uint32_t album_group = 0u;
        uint32_t artist_group = 0u;

        for (j = 0u; j < count; ++j)
        {
            if (shuffle_same_id(entries[i].album_id,
                                entries[i].album_id_valid,
                                entries[j].album_id,
                                entries[j].album_id_valid) != 0)
            {
                ++album_group;
            }
            if (shuffle_same_id(entries[i].artist_id,
                                entries[i].artist_id_valid,
                                entries[j].artist_id,
                                entries[j].artist_id_valid) != 0)
            {
                ++artist_group;
            }
        }
        entries[i].album_group = (album_group > 0u) ? album_group : 1u;
        entries[i].artist_group = (artist_group > 0u) ? artist_group : 1u;
    }
}

/* One entry placed: every entry still remaining that shared its album or
 * artist has one fewer of that group left to spread. */
static void shuffle_spend_group(den_model_playback_shuffle_entry *entries,
                                uint32_t from, uint32_t count,
                                const den_model_playback_shuffle_entry *placed)
{
    uint32_t i;

    for (i = from; i < count; ++i)
    {
        if ((shuffle_same_id(placed->album_id, placed->album_id_valid,
                             entries[i].album_id, entries[i].album_id_valid) != 0)
            && (entries[i].album_group > 0u))
        {
            entries[i].album_group -= 1u;
        }
        if ((shuffle_same_id(placed->artist_id, placed->artist_id_valid,
                             entries[i].artist_id, entries[i].artist_id_valid) != 0)
            && (entries[i].artist_group > 0u))
        {
            entries[i].artist_group -= 1u;
        }
    }
}

/*
 * The whole-run smart shuffle over one block of entries, unchanged in
 * every particular: the same tiers, the same group spending, the same
 * random tie-break clamped the same way. den_model_playback_smart_shuffle
 * calls it directly for a run of at most DEN_MODEL_SHUFFLE_BLOCK_MAX, and
 * once per block — with the previous block's last placed entry as the
 * predecessor — for anything larger. The caller has already refused a
 * null array and a missing random_fn; a block of one needs neither the
 * counting nor the picking loop, and both are skipped here.
 */
static int den_model_playback_shuffle_block(
    den_model_playback_shuffle_entry *entries, uint32_t count,
    uint32_t prev_album_id, uint8_t prev_album_valid,
    uint32_t prev_artist_id, uint8_t prev_artist_valid, int has_prev,
    den_model_playback_random_fn random_fn, void *random_context)
{
    uint32_t out;

    if (count <= 1u)
    {
        return 1;
    }

    shuffle_count_groups(entries, count);

    for (out = 0u; out + 1u < count; ++out)
    {
        /* The predecessor: the caller's track for position 0, the entry
         * already placed from position 1 on. */
        int have_prev = (out > 0u) || (has_prev != 0);
        uint32_t pred_album = (out > 0u) ? entries[out - 1u].album_id
                                         : prev_album_id;
        uint32_t pred_artist = (out > 0u) ? entries[out - 1u].artist_id
                                          : prev_artist_id;
        uint8_t pred_album_valid = (out > 0u)
                                       ? entries[out - 1u].album_id_valid
                                       : prev_album_valid;
        uint8_t pred_artist_valid = (out > 0u)
                                        ? entries[out - 1u].artist_id_valid
                                        : prev_artist_valid;
        uint32_t best_tier = 4u;
        uint32_t best_album_group = 0u;
        uint32_t best_artist_group = 0u;
        uint32_t eligible = 0u;
        uint32_t pick;
        uint32_t seen = 0u;
        uint32_t chosen = out;
        uint32_t i;

        for (i = out; i < count; ++i)
        {
            uint32_t tier;
            uint32_t album_group;
            uint32_t artist_group;

            if (have_prev && shuffle_clumps(&entries[i], pred_album, pred_album_valid,
                                            pred_artist, pred_artist_valid))
            {
                tier = 2u;
            }
            else
            {
                tier = 0u;
            }
            if (entries[i].just_played != 0u)
            {
                tier += 1u;
            }
            album_group = entries[i].album_group;
            artist_group = entries[i].artist_group;

            if ((tier < best_tier)
                || ((tier == best_tier) && (album_group > best_album_group))
                || ((tier == best_tier) && (album_group == best_album_group)
                    && (artist_group > best_artist_group)))
            {
                best_tier = tier;
                best_album_group = album_group;
                best_artist_group = artist_group;
                eligible = 1u;
            }
            else if ((tier == best_tier)
                     && (album_group == best_album_group)
                     && (artist_group == best_artist_group))
            {
                ++eligible;
            }
        }

        /* Random among the equal-best, last. random_fn is only called
         * with a limit it can lose fairly, and an out-of-contract return
         * is clamped to the last equal-best entry, never believed. */
        if (eligible > 1u)
        {
            pick = random_fn(random_context, eligible);
            if (pick >= eligible)
            {
                pick = eligible - 1u;
            }
        }
        else
        {
            pick = 0u;
        }

        for (i = out; i < count; ++i)
        {
            uint32_t tier;

            if (have_prev && shuffle_clumps(&entries[i], pred_album, pred_album_valid,
                                            pred_artist, pred_artist_valid))
            {
                tier = 2u;
            }
            else
            {
                tier = 0u;
            }
            if (entries[i].just_played != 0u)
            {
                tier += 1u;
            }
            if ((tier != best_tier)
                || (entries[i].album_group != best_album_group)
                || (entries[i].artist_group != best_artist_group))
            {
                continue;
            }
            if (seen == pick)
            {
                chosen = i;
                break;
            }
            ++seen;
        }

        if (chosen != out)
        {
            den_model_playback_shuffle_entry tmp = entries[out];

            entries[out] = entries[chosen];
            entries[chosen] = tmp;
        }

        /* The placed entry leaves the remaining pool: spend one from each
         * remaining entry that shared its album or artist. The counts
         * travelled with the entries through the swap above. */
        shuffle_spend_group(entries, out + 1u, count, &entries[out]);
    }
    return 1;
}

int den_model_playback_smart_shuffle_ex(
    den_model_playback_shuffle_entry *entries, uint32_t count,
    uint32_t prev_album_id, uint32_t prev_artist_id,
    uint8_t prev_album_valid, uint8_t prev_artist_valid, int has_prev,
    den_model_playback_random_fn random_fn, void *random_context)
{
    uint32_t offset;
    uint32_t seam_album_id;
    uint32_t seam_artist_id;
    uint8_t seam_album_valid;
    uint8_t seam_artist_valid;
    int seam_has_prev;

    if (entries == 0)
    {
        return 0;
    }
    if ((count > 1u) && (random_fn == 0))
    {
        return 0;
    }
    if (count <= 1u)
    {
        return 1;
    }
    if (count <= DEN_MODEL_SHUFFLE_BLOCK_MAX)
    {
        /* The whole run is one block: the order above, exactly. */
        return den_model_playback_shuffle_block(
            entries, count, prev_album_id, prev_album_valid,
            prev_artist_id, prev_artist_valid, has_prev, random_fn,
            random_context);
    }

    /* Larger runs shuffle in blocks of up to DEN_MODEL_SHUFFLE_BLOCK_MAX,
     * partitioned by subtraction — never a divide. Each block after the
     * first takes the previous block's last placed entry as its
     * predecessor, so the first pick of a block is de-clumped against the
     * seam exactly as position 0 is against the caller's track. The cost
     * is one block's quadratic work per block: DEN_MODEL_SHUFFLE_BLOCK_MAX
     * comparisons per entry, linear in count. */
    offset = 0u;
    seam_album_id = prev_album_id;
    seam_artist_id = prev_artist_id;
    seam_album_valid = prev_album_valid;
    seam_artist_valid = prev_artist_valid;
    seam_has_prev = has_prev;
    while (offset < count)
    {
        uint32_t remaining = count - offset;
        uint32_t block = (remaining > DEN_MODEL_SHUFFLE_BLOCK_MAX)
                             ? DEN_MODEL_SHUFFLE_BLOCK_MAX
                             : remaining;
        const den_model_playback_shuffle_entry *seam_entry;

        if (den_model_playback_shuffle_block(
                entries + offset, block, seam_album_id, seam_album_valid,
                seam_artist_id, seam_artist_valid, seam_has_prev, random_fn,
                random_context) != 1)
        {
            return 0;
        }
        seam_entry = &entries[offset + block - 1u];
        seam_album_id = seam_entry->album_id;
        seam_artist_id = seam_entry->artist_id;
        seam_album_valid = seam_entry->album_id_valid;
        seam_artist_valid = seam_entry->artist_id_valid;
        seam_has_prev = 1;
        offset += block;
    }
    return 1;
}

int den_model_playback_smart_shuffle(
    den_model_playback_shuffle_entry *entries, uint32_t count,
    uint32_t prev_album_id, uint32_t prev_artist_id, int has_prev,
    den_model_playback_random_fn random_fn, void *random_context)
{
    return den_model_playback_smart_shuffle_ex(
        entries, count, prev_album_id, prev_artist_id,
        DEN_MODEL_SHUFFLE_ID_LEGACY, DEN_MODEL_SHUFFLE_ID_LEGACY, has_prev,
        random_fn, random_context);
}
