/* den_verify.h — the list of §10.3, in the order §10.3 gives it.
 *
 * "Before it jumps to anything, all of these, and any one failing means no jump."
 * Each check has its own refusal, because a bootloader that says only "no" cannot be
 * debugged and a suite that asserts only "refused" cannot tell five tests apart.
 *
 * Two things this module does **not** take as parameters:
 *
 *   - the public key. It uses den_boot_key_public by name (§10.4). A parameter would
 *     make "exactly one key" a habit instead of a property.
 *   - the memory map. It takes a window from the caller, because §12.8 leaves the
 *     map's real numbers open and inventing them here would be the exact fault §12.7
 *     describes: a chosen number becoming a fact.
 */
#ifndef DEN_VERIFY_H
#define DEN_VERIFY_H

#include <stdint.h>

#include "den_boot_types.h"
#include "den_records.h"
#include "den_sector_io.h"

/* Where an image may be loaded. Supplied by board/, because it is a fact about the
 * machine and not about the verifier. `load_max` is inclusive. */
typedef struct den_boot_window {
    uint32_t load_min;
    uint32_t load_max;
} den_boot_window;

typedef struct den_verify_context {
    uint32_t board_id;          /* the board we are running on */
    den_boot_window window;
} den_verify_context;

typedef struct den_verified {
    uint32_t slot;
    uint32_t load_address;
    uint32_t image_length;
    uint8_t  image_sha256[32];
} den_verified;

/* Runs §10.3 over one slot's manifest and image. On DEN_REFUSE_NONE, `out` describes exactly
 * what was verified and the caller may jump to it. On anything else, `out` is
 * untouched and nothing about the image may be believed. */
den_refusal den_verify_slot(const den_sector_io *io,
                        const den_verify_context *context,
                        uint32_t slot,
                        den_verified *out);

#endif /* DEN_VERIFY_H */
