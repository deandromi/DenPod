/* den_boot_flow.c — see den_boot_flow.h. */

#include "den_boot_flow.h"

#include "den_boot_key.h"

/* Records why the boot refused, without letting a failed record turn a refusal into
 * something else. The refusal is returned either way, and a reason that could not
 * be persisted is not written into memory as though it had been. */
static void note_reason(const den_sector_io *io, den_boot_state *state,
                        den_boot_state_cache *cache, den_refusal reason)
{
    den_boot_state next;

    if ((state == 0) || (cache == 0) || (cache->loaded == 0u)) {
        return;
    }
    next = *state;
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
        note_reason(io, state, cache, err);
        return err;
    }

    err = den_verify_slot(io, context, choice.slot, &out->verified);
    if (err != DEN_REFUSE_NONE) {
        /* The slot was tried and did not prove itself. The attempt was already
         * counted by den_bootstate_choose, so this is not counted twice; three of
         * these and the slot is marked failed. */
        note_reason(io, state, cache, err);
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
