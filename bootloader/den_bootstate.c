/* den_bootstate.c — see den_bootstate.h. */

#include "den_bootstate.h"

static uint32_t other_slot(uint32_t slot)
{
    return (slot == 0u) ? 1u : 0u;
}

/* Decides about one slot without touching the other, and records the attempt.
 *
 * `*usable` is set when the slot may be launched. `*persisted` says whether the
 * decision reached the disk, which is what decides whether a `trying` slot may be
 * launched at all. */
static den_refusal consider(const den_sector_io *io, den_boot_state *state, uint32_t slot,
                        int *usable, int *persisted)
{
    uint16_t status = state->slot_state[slot];

    *usable = 0;
    *persisted = 1;

    switch (status) {
    case DEN_SLOT_GOOD:
        *usable = 1;
        return DEN_REFUSE_NONE;

    case DEN_SLOT_TRYING:
        if (state->attempts[slot] >= (uint16_t)DEN_BOOTSTATE_TRIES) {
            /* Three starts, no promotion. This is the fallback of §10.5. */
            den_refusal err = den_bootstate_mark_failed(io, state, slot);
            *persisted = (err == DEN_REFUSE_NONE) ? 1 : 0;
            return err;
        }
        state->attempts[slot] = (uint16_t)(state->attempts[slot] + 1u);
        *usable = 1;
        {
            den_refusal err = den_state_write(io, state);
            if (err != DEN_REFUSE_NONE) {
                /* The attempt could not be recorded, so it will not be remembered
                 * either. Launching anyway is how an image gets unlimited tries. */
                *usable = 0;
                *persisted = 0;
                return DEN_REFUSE_STATE;
            }
        }
        return DEN_REFUSE_NONE;

    case DEN_SLOT_FAILED:
    case DEN_SLOT_EMPTY:
    default:
        return DEN_REFUSE_NONE;
    }
}

den_refusal den_bootstate_choose(const den_sector_io *io, den_boot_state *state, den_boot_choice *out)
{
    uint32_t first;
    uint32_t second;
    den_refusal err;
    int usable = 0;
    int persisted = 0;
    den_refusal avoided = DEN_REFUSE_NONE;

    if ((state == 0) || (out == 0)) {
        return DEN_REFUSE_ARGUMENT;
    }
    if (state->loaded == 0u) {
        /* Nothing has ever been written here. §10.10: the bootloader does not invent
         * an image, and it does not know whether there is music. */
        return DEN_REFUSE_NO_IMAGE;
    }

    first = state->active_slot;
    second = other_slot(first);

    err = consider(io, state, first, &usable, &persisted);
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

    err = consider(io, state, second, &usable, &persisted);
    if (usable != 0) {
        /* Take over: the next boot must not start by trying the slot that just
         * failed, or the fallback is only as good as the counter. */
        state->active_slot = second;
        {
            den_refusal write_err = den_state_write(io, state);
            if (write_err != DEN_REFUSE_NONE) {
                return DEN_REFUSE_STATE;
            }
        }
        out->slot = second;
        out->avoided = (avoided != DEN_REFUSE_NONE) ? avoided : DEN_REFUSE_NO_IMAGE;
        return DEN_REFUSE_NONE;
    }

    /* Neither slot may be tried. If one of them failed for a reason more specific
     * than "there is nothing there", that reason is the answer: "the attempt could
     * not be recorded" and "there is no image" are different failures of different
     * owners (§8.5). */
    return (avoided != DEN_REFUSE_NONE) ? avoided : DEN_REFUSE_NO_IMAGE;
}

den_refusal den_bootstate_promote(const den_sector_io *io, den_boot_state *state, uint32_t slot)
{
    if ((state == 0) || (slot > 1u)) {
        return DEN_REFUSE_ARGUMENT;
    }
    if (state->loaded == 0u) {
        return DEN_REFUSE_STATE;
    }
    if (state->active_slot != slot) {
        /* A firmware promoting a slot it is not running from is not describing
         * reality, and the state is the only record of which slot booted. */
        return DEN_REFUSE_STATE;
    }
    if (state->slot_state[slot] == (uint16_t)DEN_SLOT_GOOD) {
        return DEN_REFUSE_NONE;              /* already proven; nothing to write */
    }

    state->slot_state[slot] = (uint16_t)DEN_SLOT_GOOD;
    state->attempts[slot] = 0u;
    state->last_reason = 0u;
    return den_state_write(io, state);
}

den_refusal den_bootstate_mark_failed(const den_sector_io *io, den_boot_state *state, uint32_t slot)
{
    if ((state == 0) || (slot > 1u)) {
        return DEN_REFUSE_ARGUMENT;
    }
    if (state->loaded == 0u) {
        return DEN_REFUSE_STATE;
    }
    state->slot_state[slot] = (uint16_t)DEN_SLOT_FAILED;
    state->last_reason = (uint32_t)DEN_REFUSE_NO_IMAGE;
    return den_state_write(io, state);
}
