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
 * reaches the spare slot. */
static void note_refusal(const den_sector_io *io, den_boot_state *state,
                         den_boot_state_cache *cache, uint32_t slot,
                         int demote_good, den_refusal reason)
{
    den_boot_state next;

    if ((state == 0) || (cache == 0) || (cache->loaded == 0u)) {
        return;
    }
    next = *state;
    if ((demote_good != 0) && (slot <= 1u)
        && (next.slot_state[slot] == (uint16_t)DEN_SLOT_GOOD)
        && (is_slot_content_refusal(reason) != 0)) {
        next.slot_state[slot] = (uint16_t)DEN_SLOT_TRYING;
        next.attempts[slot] = 1u;
    }
    next.last_reason = (uint32_t)reason;
    (void)den_state_write(io, &next, state, cache);
}

den_refusal den_boot_decide(const den_sector_io *io,
                        const den_verify_context *context,
                        den_boot_state *state,
                        den_boot_state_cache *cache,
                        den_boot_decision *out)
{
    den_boot_choice choice;
    den_refusal err;

    if ((io == 0) || (context == 0) || (state == 0) || (cache == 0) || (out == 0)) {
        return DEN_REFUSE_ARGUMENT;
    }

    err = den_bootstate_choose(io, state, cache, &choice);
    if (err != DEN_REFUSE_NONE) {
        note_refusal(io, state, cache, 0u, 0, err);
        return err;
    }

    err = den_verify_slot(io, context, choice.slot, &out->verified);
    if (err != DEN_REFUSE_NONE) {
        /* A TRYING slot had its attempt counted by den_bootstate_choose; a GOOD
         * slot failing verification is demoted to TRYING (1 attempt) so three
         * failed boots fall back cleanly to the other slot. */
        note_refusal(io, state, cache, choice.slot, 1, err);
        return err;
    }

    out->slot = choice.slot;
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
    return DEN_REFUSE_NONE;
}
