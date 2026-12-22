/* den_promote.h — §10.5's promotion decision after the program's self-test.
 *
 * The firmware has proved itself by the time this runs (the panel came up, the
 * wheel polls, the clock and the PMU answered), and the drive is open. Which
 * slot to promote is the only question left, and the handoff page answers it
 * only when it is one this build wrote:
 *
 *   - a page that decodes and says the image was verified: promote the slot it
 *     names, the bootloader's own account of what it launched;
 *   - a page that did not decode, or no page at all (an older bootloader): the
 *     page cannot name a slot, so the state is asked which one is active and
 *     that slot is promoted. The state's guards stay the authority
 *     (den_bootstate_promote: loaded, and the slot must be the active one), and
 *     the promotion itself only ever moves TRYING to GOOD;
 *   - a page that decodes but says the image was not verified: nothing is
 *     promoted. The fallback's premise ("a bootloader that launched this image
 *     already verified it") is exactly what that page denies.
 *
 * A promotion that does not land is recorded (§8.5) instead of discarded: the
 * last failure then says which page was seen and what the state answered, which
 * is the diagnosis the device could not give while the result was void-cast.
 */
#ifndef DEN_PROMOTE_H_INCLUDED
#define DEN_PROMOTE_H_INCLUDED

#include <stdint.h>

#include "den_err.h"

/* Failure-record codes 10..15 belong to promotion. Code 9 is the library's
 * open refusal (main.c); update refusals use the disjoint range in
 * den_update.h, so a record never has to be guessed from its numeric code. */
#define DEN_PROMOTE_FAILURE_CODE_MIN 10u
#define DEN_PROMOTE_FAILURE_CODE_MAX 15u
#define DEN_PROMOTE_FAILURE_CODE DEN_PROMOTE_FAILURE_CODE_MIN

/* What the decision may call. Two contexts because the promotion goes to the
 * drive and the failure record goes to the settings store. */
typedef struct den_promote_io
{
    void *promote_context;
    void *log_context;
    den_err (*promote_slot)(void *context, uint32_t slot);
    den_err (*promote_active)(void *context);
    void (*log_failure)(void *context, uint16_t code, uint32_t detail,
                        uint64_t log_context);
} den_promote_io;

/* The production logger: §8.5's record with the firmware as its source. */
void den_promote_log_to_prefs(void *context, uint16_t code, uint32_t detail,
                              uint64_t log_context);

/* Decide and promote. `page_valid` is whether the handoff page decoded,
 * `page_verified` its verified field and `page_slot` its slot; all three are
 * ignored when the page did not decode.
 *
 * The failure record's payload is the error in `detail` and the page facts in
 * `log_context`: valid in bits 0-7, verified in 8-15, the slot in 16-31. A
 * fallback boot therefore reads back as valid=0, which is the fact the old
 * bootloader could not leave anywhere else. */
void den_promote_after_self_test(const den_promote_io *io,
                                uint8_t page_valid, uint8_t page_verified,
                                uint32_t page_slot);

#endif /* DEN_PROMOTE_H_INCLUDED */
