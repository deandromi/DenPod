/* den_boot_flow.h — the decision, in one place, so the suites test the real path.
 *
 * §10.5's two halves meet here: the boot state decides *which* slot is tried, and
 * §10.3's list decides whether it may be jumped to. Keeping them in one function that
 * the tests call is the difference between testing the bootloader and testing a
 * helper the bootloader happens to contain.
 */
#ifndef DEN_BOOT_FLOW_H
#define DEN_BOOT_FLOW_H

#include <stdint.h>

#include "den_boot_info.h"
#include "den_boot_types.h"
#include "den_bootstate.h"
#include "den_records.h"
#include "den_sector_io.h"
#include "den_verify.h"

typedef struct den_boot_decision {
    uint32_t slot;
    den_verified verified;
    den_boot_info info;         /* already built; valid only when outcome is DEN_REFUSE_NONE */
} den_boot_decision;

/* One boot. Returns DEN_REFUSE_NONE when the caller may jump to `decision->verified`.
 *
 * Every refusal leaves a reason in the boot state's `last_reason`, which is the one
 * record §12.14 allows the bootloader to write into the state partition: "the reason
 * is recorded, not recited" (§8.5). A failure to write that record is not a reason to
 * boot anyway, and a failure to write it while refusing is not a reason to lose the
 * refusal.
 *
 * One exception, for the state partition itself rather than for an image: when a
 * GOOD slot fails content verification and the demotion to TRYING cannot be
 * written (the alternate state sector is the one den_state_write can write, and
 * it does not answer), the durable state would name that same corrupt slot on
 * every restart. Only then, and only for a spare that is itself GOOD and passes
 * den_verify_slot in full, is the spare handed over without another state write.
 * The boot-info generation is the last one confirmed by a state read. A
 * TRYING spare is never launched this way. If the spare is ineligible or fails
 * verification, the original refusal is returned unchanged. */
den_refusal den_boot_decide(const den_sector_io *io,
                        const den_verify_context *context,
                        den_boot_state *state,
                        den_boot_state_cache *cache,
                        den_boot_decision *out);

#endif /* DEN_BOOT_FLOW_H */
