/* den_bootstate.h — trying, good, failed, and the fallback, §10.5.
 *
 * The rule the section exists for: **three starts without a promotion mark an image
 * failed, and the previous slot takes over.** With two slots, a bad firmware costs
 * three boots and then a working device instead of a blue room.
 *
 * Two properties are not obvious from the table in §10.5 and are the reason this is
 * a module rather than four assignments:
 *
 *   - **A start is counted before it happens, not after.** The counter is written
 *     before the jump, so a firmware that hangs on its first instruction has still
 *     used up one of its three. Counting after a successful jump is how a device
 *     ends up in a loop that no power cycle escapes.
 *   - **An image that has proven itself needs no write to be launched.** If the boot
 *     state cannot be written, a `good` image is still launched and a `trying` one
 *     is refused. That includes a `good` spare reached after the active slot
 *     failed: the takeover of `active_slot` is attempted, but need not land for
 *     the spare to be chosen (the caller still verifies the image, §10.3).
 *     Without that asymmetry, one failing sector in the state record turns a
 *     working device into a refusal.
 *   - **A decision is committed only when its write lands.** Every function here
 *     builds the next persisted value beside the current one and changes the
 *     current one only after den_state_write has written it and read it back. A
 *     promotion that fails to write is therefore retried as a promotion, not
 *     mistaken for one that already happened.
 *
 * The state has two copies (§14.8 case 2). den_state_write writes the copy that is
 * not the newest, so a power cut during a promotion leaves the previous state
 * readable.
 */
#ifndef DEN_BOOTSTATE_H
#define DEN_BOOTSTATE_H

#include <stdint.h>

#include "den_boot_types.h"
#include "den_records.h"
#include "den_sector_io.h"

typedef struct den_boot_choice {
    uint32_t slot;         /* which slot to try */
    den_refusal  avoided;      /* why the other slot was not taken; DEN_REFUSE_NONE when none */
} den_boot_choice;

/* Decides which slot is tried, and records the attempt before the caller jumps.
 * Returns DEN_REFUSE_NO_IMAGE when neither slot may be tried, which is the point at
 * which §8 takes over. */
den_refusal den_bootstate_choose(const den_sector_io *io, den_boot_state *state,
                                 den_boot_state_cache *cache, den_boot_choice *out);

/* Promotion is done by the thing being tested (§10.5), because only it knows whether
 * it works. Called by the firmware after its self-test, with the slot it is running
 * from. A slot already marked GOOD needs no write, so it is answered
 * DEN_REFUSE_NONE even when the persisted active_slot names the other slot — the
 * bootloader's best-effort takeover may not have landed (the asymmetry above) —
 * while the active_slot guard keeps every slot that does need the write, so a
 * promotion never records a switch that did not happen. */
den_refusal den_bootstate_promote(const den_sector_io *io, den_boot_state *state,
                                  den_boot_state_cache *cache, uint32_t slot);

/* Marks a slot failed. Used by the three-start rule, and by a firmware that knows it
 * has failed a self-test it can survive long enough to report. */
den_refusal den_bootstate_mark_failed(const den_sector_io *io, den_boot_state *state,
                                      den_boot_state_cache *cache, uint32_t slot);

#endif /* DEN_BOOTSTATE_H */
