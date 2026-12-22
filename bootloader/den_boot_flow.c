/* den_boot_flow.c — see den_boot_flow.h. */

#include "den_boot_flow.h"

#include "den_boot_key.h"

static int is_slot_content_refusal(den_refusal reason)
{
    return (reason == DEN_REFUSE_MAGIC)
        || (reason == DEN_REFUSE_VERSION)
        || (reason == DEN_REFUSE_BOARD)
        || (reason == DEN_REFUSE_RANGE)
        || (reason == DEN_REFUSE_KEY)
        || (reason == DEN_REFUSE_DIGEST)
        || (reason == DEN_REFUSE_SIGNATURE)
        || (reason == DEN_REFUSE_RECORD_CRC);
}

/* Records why the boot refused, without letting a failed record turn a refusal into
 * something else. If a GOOD slot failed content verification (not a transient IO or
 * timeout error), demote it to TRYING with 1 attempt so the three-start fallback
 * reaches the spare slot.
 *
 * The write result is returned to the one caller that needs it: when the demotion
 * above is the write being attempted, a failure means the new state could not be
 * confirmed by read-back. den_state_write leaves `*state` and `*cache` unchanged.
 * Callers that only record a reason may discard the result as before.
 * DEN_REFUSE_STATE is returned when there is no loaded state to write.
 */
static den_refusal note_refusal(const den_sector_io *io, den_boot_state *state,
                                den_boot_state_cache *cache, uint32_t slot,
                                int demote_good, den_refusal reason)
{
    den_boot_state next;

    if ((state == 0) || (cache == 0) || (cache->loaded == 0u)) {
        return DEN_REFUSE_STATE;
    }
    next = *state;
    if ((demote_good != 0) && (slot <= 1u)
        && (next.slot_state[slot] == (uint16_t)DEN_SLOT_GOOD)
        && (is_slot_content_refusal(reason) != 0)) {
        next.slot_state[slot] = (uint16_t)DEN_SLOT_TRYING;
        next.attempts[slot] = 1u;
    }
    next.last_reason = (uint32_t)reason;
    return den_state_write(io, &next, state, cache);
}

/* The success tail, shared by the chosen slot and by the spare below so both hand
 * over the same page: the verified slot, its digest and the last confirmed state
 * generation. A demotion whose write or read-back fails leaves that generation
 * unchanged in memory. The next boot will read the state copies again.
 */
static void complete_decision(const den_verify_context *context,
                              const den_boot_state *state,
                              den_boot_decision *out)
{
    out->slot = out->verified.slot;
    den_boot_info_build(&out->info,
                        context->board_id,
                        out->verified.slot,
                        out->verified.load_address,
                        out->verified.image_length,
                        out->verified.image_sha256,
                        (uint16_t)DEN_BOOT_KEY_ID,
                        1u,
                        state->generation,
                        (uint32_t)DEN_REFUSE_NONE);
}

/* The damaged-state exception: the chosen GOOD slot failed content verification
 * and the demotion could not be confirmed. If the alternate state sector cannot
 * be written, the durable state can keep naming the corrupt slot GOOD. Every
 * restart would then choose it and try writing the same sector again without
 * looking at the spare.
 *
 * The spare is considered only if it is GOOD — proven, so it needs no write to be
 * launched, exactly as a chosen GOOD slot does — and it is verified in full by
 * den_verify_slot before anything is handed over. A TRYING spare is refused here
 * however valid its image: launching one needs its attempt recorded first, and
 * recording anything is what has just failed. A best-effort active_slot takeover
 * is attempted only after the spare verifies, using the normal den_state_write
 * path that targets the non-newest copy. Its failure never vetoes an already-GOOD
 * spare: the handoff remains truthful, and firmware promotion of an already-GOOD
 * slot needs no further state write. A later boot can retry the takeover.
 *
 * The spare is verified into a local first. den_verify_slot writes its output
 * only once every check has passed, but a local keeps a failed spare from leaving
 * anything in the caller's decision even if that ever changes. On any failure the
 * caller returns the original refusal, not this one's. */
static den_refusal try_good_spare(const den_sector_io *io,
                                  const den_verify_context *context,
                                  den_boot_state *state,
                                  den_boot_state_cache *cache,
                                  uint32_t failed_slot,
                                  den_boot_decision *out)
{
    uint32_t spare = (failed_slot == 0u) ? 1u : 0u;
    den_verified verified;
    den_boot_state next;
    den_refusal err;

    if (state->slot_state[spare] != (uint16_t)DEN_SLOT_GOOD) {
        return DEN_REFUSE_STATE;
    }
    err = den_verify_slot(io, context, spare, &verified);
    if (err != DEN_REFUSE_NONE) {
        return err;
    }
    if (verified.slot != spare) {
        return DEN_REFUSE_STATE;
    }

    next = *state;
    next.active_slot = spare;
    /* A GOOD spare needs no write to be launched. Keep the verified handoff
     * when this takeover cannot be confirmed; den_state_write leaves the
     * caller's state and generation unchanged on failure. */
    (void)den_state_write(io, &next, state, cache);
    out->verified = verified;
    complete_decision(context, state, out);
    return DEN_REFUSE_NONE;
}

den_refusal den_boot_decide(const den_sector_io *io,
                        const den_verify_context *context,
                        den_boot_state *state,
                        den_boot_state_cache *cache,
                        den_boot_decision *out)
{
    den_boot_choice choice;
    den_verified verified;
    den_refusal err;
    int active_was_good;

    if ((io == 0) || (context == 0) || (state == 0) || (cache == 0) || (out == 0)) {
        return DEN_REFUSE_ARGUMENT;
    }

    err = den_bootstate_choose(io, state, cache, &choice);
    if (err != DEN_REFUSE_NONE) {
        /* mark_failed already committed NO_IMAGE. Repeating that write
         * destroys the other copy's last verification failure. */
        if ((err != DEN_REFUSE_NO_IMAGE) || (state->last_reason != DEN_REFUSE_NO_IMAGE)) {
            (void)note_refusal(io, state, cache, 0u, 0, err);
        }
        return err;
    }

    active_was_good = (choice.slot <= 1u)
        && (state->slot_state[choice.slot] == (uint16_t)DEN_SLOT_GOOD);
    /* Verified into a local, for the reason try_good_spare gives: a refusal must
     * leave the caller's decision untouched, whichever slot was tried. */
    err = den_verify_slot(io, context, choice.slot, &verified);
    if (err != DEN_REFUSE_NONE) {
        den_refusal reason = err;
        den_refusal write_err;

        /* A TRYING slot had its attempt counted by den_bootstate_choose; a GOOD
         * slot failing verification is demoted to TRYING (1 attempt) so three
         * failed boots fall back cleanly to the other slot. */
        write_err = note_refusal(io, state, cache, choice.slot, 1, err);
        /* The exception, narrowly gated: a content failure (transient IO and
         * timeout refusals never demote, so they never reach the spare either),
         * on a slot that was GOOD, whose one demotion write did not commit. If
         * the write landed, the normal three-boot policy above owns what happens
         * next and this boot is a refusal, exactly as before. The spare is GOOD
         * and fully verified. Its best-effort takeover may commit a new active
         * slot and generation; if that write fails, the cached state remains
         * unchanged and a later boot can retry. */
        if ((active_was_good != 0) && (is_slot_content_refusal(reason) != 0)
            && (write_err != DEN_REFUSE_NONE)
            && (try_good_spare(io, context, state, cache, choice.slot, out)
                == DEN_REFUSE_NONE)) {
            return DEN_REFUSE_NONE;
        }
        return reason;
    }

    out->verified = verified;
    complete_decision(context, state, out);
    return DEN_REFUSE_NONE;
}
