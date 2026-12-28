/* den_bootstate.c — see den_bootstate.h. */

#include "den_bootstate.h"

static uint32_t other_slot(uint32_t slot)
{
    return (slot == 0u) ? 1u : 0u;
}

/* Decides about one slot without touching the other, and records the attempt.
 *
 * `*usable` is set when the slot may be launched. The status is switched on as the
 * enumeration it is, converted at this boundary: that is what keeps -Wswitch able
 * to refuse a new state this module forgot to handle. */
static den_refusal consider(const den_sector_io *io, den_boot_state *state,
                            den_boot_state_cache *cache, uint32_t slot, int *usable)
{
    uint16_t raw = state->slot_state[slot];
    den_slot_state status;
    den_boot_state next;
    den_refusal err;

    *usable = 0;
    if (raw > (uint16_t)DEN_SLOT_FAILED) {
        /* Readable but not one of §10.5's four: refuse rather than guess. */
        return DEN_REFUSE_STATE;
    }
    status = (den_slot_state)raw;

    switch (status) {
    case DEN_SLOT_GOOD:
        *usable = 1;
        return DEN_REFUSE_NONE;

    case DEN_SLOT_TRYING:
        if (state->attempts[slot] >= (uint16_t)DEN_BOOT_ATTEMPTS_MAX) {
            /* Three starts, no promotion. This is the fallback of §10.5. */
            return den_bootstate_mark_failed(io, state, cache, slot);
        }
        next = *state;
        next.attempts[slot] = (uint16_t)(next.attempts[slot] + 1u);
        err = den_state_write(io, &next, state, cache);
        if (err != DEN_REFUSE_NONE) {
            /* The attempt could not be recorded, so it will not be remembered
             * either. Launching anyway is how an image gets unlimited tries. */
            return DEN_REFUSE_STATE;
        }
        *usable = 1;
        return DEN_REFUSE_NONE;

    case DEN_SLOT_FAILED:
    case DEN_SLOT_EMPTY:
        return DEN_REFUSE_NONE;
    }

    /* Every enumeration value is above; this is the line the compiler needs when a
     * new one is added without a case here. */
    return DEN_REFUSE_STATE;
}

den_refusal den_bootstate_choose(const den_sector_io *io, den_boot_state *state,
                                 den_boot_state_cache *cache, den_boot_choice *out)
{
    uint32_t first;
    uint32_t second;
    den_refusal err;
    int usable = 0;
    den_refusal avoided = DEN_REFUSE_NONE;

    if ((state == 0) || (cache == 0) || (out == 0)) {
        return DEN_REFUSE_ARGUMENT;
    }
    if (cache->loaded == 0u) {
        /* Nothing has ever been written here. §10.10: the bootloader does not invent
         * an image, and it does not know whether there is music. */
        return DEN_REFUSE_NO_IMAGE;
    }
    if (state->active_slot > 1u) {
        return DEN_REFUSE_STATE;
    }

    first = state->active_slot;
    second = other_slot(first);

    err = consider(io, state, cache, first, &usable);
    if (usable != 0) {
        /* The preferred slot may be tried. The other one only matters if this fails
         * later, so record why it was not chosen in the meantime. */
        out->slot = first;
        out->avoided = DEN_REFUSE_NONE;
        return DEN_REFUSE_NONE;
    }
    if (err != DEN_REFUSE_NONE) {
        avoided = err;
    } else if (state->slot_state[first] == (uint16_t)DEN_SLOT_FAILED) {
        avoided = DEN_REFUSE_NO_IMAGE;
    }

    err = consider(io, state, cache, second, &usable);
    if (usable != 0) {
        /* Take over: the next boot must not start by trying the slot that just
         * failed, or the fallback is only as good as the counter. The write is
         * still attempted, so a working medium records the takeover. But a
         * GOOD spare has already proven itself and needs no write to be
         * launched (den_bootstate.h), so a failed switch must not veto it:
         * the caller still verifies the image before jumping (§10.3). A
         * TRYING spare keeps the stricter rule — consider() has already made
         * its attempt durable, and its takeover still has to land. */
        den_boot_state next = *state;
        den_refusal write_err;

        next.active_slot = second;
        write_err = den_state_write(io, &next, state, cache);
        if ((write_err != DEN_REFUSE_NONE)
            && (state->slot_state[second] != (uint16_t)DEN_SLOT_GOOD)) {
            return DEN_REFUSE_STATE;
        }
        out->slot = second;
        out->avoided = (avoided != DEN_REFUSE_NONE) ? avoided : DEN_REFUSE_NO_IMAGE;
        return DEN_REFUSE_NONE;
    }
    if (err != DEN_REFUSE_NONE) {
        /* A real error from the second slot outranks a mere NO_IMAGE from
         * the first: "the attempt could not be recorded" is a different
         * failure of a different owner than "there is nothing there" (§8.5),
         * and collapsing it to NO_IMAGE would misclassify a potentially
         * transient state-write failure as the terminal no-image refusal. */
        if ((avoided == DEN_REFUSE_NONE) || (avoided == DEN_REFUSE_NO_IMAGE)) {
            avoided = err;
        }
    }

    /* Neither slot may be tried. If one of them failed for a reason more specific
     * than "there is nothing there", that reason is the answer: "the attempt could
     * not be recorded" and "there is no image" are different failures of different
     * owners (§8.5). */
    return (avoided != DEN_REFUSE_NONE) ? avoided : DEN_REFUSE_NO_IMAGE;
}

den_refusal den_bootstate_promote(const den_sector_io *io, den_boot_state *state,
                                  den_boot_state_cache *cache, uint32_t slot)
{
    den_boot_state next;

    if ((state == 0) || (cache == 0) || (slot > 1u)) {
        return DEN_REFUSE_ARGUMENT;
    }
    if (cache->loaded == 0u) {
        return DEN_REFUSE_STATE;
    }
    if (state->slot_state[slot] == (uint16_t)DEN_SLOT_GOOD) {
        /* Already proven, so there is nothing to write and nothing to
         * refuse. This answer comes before the active_slot guard on
         * purpose, and it is the promote side of the asymmetry
         * den_bootstate.h names for choose(): the bootloader may have
         * handed off to a verified GOOD spare whose best-effort takeover
         * of active_slot did not land, and the firmware now running from
         * that spare is describing reality — the state simply has not
         * recorded the switch yet. Refusing here would turn a working
         * handoff into a false promotion failure. */
        return DEN_REFUSE_NONE;
    }
    if (state->active_slot != slot) {
        /* A firmware promoting a slot it is not running from is not describing
         * reality, and the state is the only record of which slot booted. The
         * guard keeps every slot that actually needs the write: the promotion
         * about to be recorded must not claim a switch that did not happen.
         * Only a slot that needs no write (above) is answered without it. */
        return DEN_REFUSE_STATE;
    }

    next = *state;
    next.slot_state[slot] = (uint16_t)DEN_SLOT_GOOD;
    next.attempts[slot] = 0u;
    next.last_reason = 0u;
    return den_state_write(io, &next, state, cache);
}

den_refusal den_bootstate_mark_failed(const den_sector_io *io, den_boot_state *state,
                                      den_boot_state_cache *cache, uint32_t slot)
{
    den_boot_state next;

    if ((state == 0) || (cache == 0) || (slot > 1u)) {
        return DEN_REFUSE_ARGUMENT;
    }
    if (cache->loaded == 0u) {
        return DEN_REFUSE_STATE;
    }
    next = *state;
    next.slot_state[slot] = (uint16_t)DEN_SLOT_FAILED;
    next.last_reason = (uint32_t)DEN_REFUSE_NO_IMAGE;
    return den_state_write(io, &next, state, cache);
}
