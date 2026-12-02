/* den_gaps.c — the list, and it is empty.
 *
 * The list shrank as the program grew, and on 2026-12-02 it reached zero: the
 * two entries it held were §10.5's self-test promotion and the hardware
 * DAC/I2S stage, and both are composed in this directory now. main.c calls
 * den_storage_promote_slot with the slot the boot-info page names, and
 * den_playback_bridge hands the ring to den_i2s and its CS42L55 through
 * den_codec.
 *
 * There is no zero-length array below. A C99 array with no elements is not the
 * language's, so the module keeps no table at all and the two accessors answer
 * the empty list: count zero, and every index past the end. The suite asserts
 * exactly that (tests/host/firmware/test_app.c), so an entry added here without
 * its registration is still caught by the same ratchet.
 */
#include "den_gaps.h"

#include <stddef.h>

uint32_t den_gap_count(void)
{
    return 0u;
}

const den_gap *den_gap_at(uint32_t index)
{
    (void)index;
    return NULL;
}
