/* den_gaps.c — the list itself. Data, in §10.8's order, and nothing else. */
#include "den_gaps.h"

#include <stddef.h>

/* One entry per step of §10.8 that this image does not perform, plus §10.5's
 * promotion. The order is the order: a reader who walks this table walks the
 * boot that does not happen yet, and a suite can compare it with the order the
 * program does run (test_app.c).
 *
 * The reasons are written to stay true: they name what is missing and where it
 * would come from, not what any lane happened to be doing on the day this file
 * was written. The day a module lands, its entry here is a lie the suite
 * catches, because the suite asserts that a gap exists for every step that is
 * not registered. */
static const den_gap gaps[] =
{
    {
        "wheel up",
        "§10.8, §1.2",
        "hal",
        "den_wheel exists in the HAL, but no board file publishes a raw phase "
        "reader and shared/services/input/ does not exist, so there is nothing "
        "to register as the input participant",
        0u
    },
    {
        "state partition opened",
        "§10.8, §9.5",
        "storage",
        "the state partition has no transport in this image, and §10.5's boot "
        "records belong to the boot lane; a second reader of them is forbidden "
        "(§3.1.2), so this image links neither services/state nor "
        "services/storage",
        0u
    },
    {
        "index opened",
        "§10.8, §12.13",
        "storage",
        "shared/formats/index has no reader on main; §12.13's page cache and "
        "its bypass path are not landed",
        1u
    },
    {
        "audio initialised",
        "§10.8, §11",
        "audio",
        "shared/services/audio and shared/formats/decoders have no module on "
        "main; §11's ring and its fixed-point path are not landed",
        2u
    },
    {
        "playback",
        "§10.8, §12.2 layer 5",
        "model",
        "shared/model is not landed; the library, the queue and what is playing "
        "have nothing to run",
        3u
    },
    {
        "self-test promotion",
        "§10.5, §14.8 case 2",
        "boot + integrator",
        "den_bootstate_promote lives in bootloader/, which §12.6 does not let "
        "the firmware link; reaching it is a seam for the integrator, and a "
        "second implementation of the boot records is forbidden (§3.1.2)",
        DEN_GAP_NO_GROUP
    }
};

uint32_t den_gap_count(void)
{
    return (uint32_t)(sizeof gaps / sizeof gaps[0]);
}

const den_gap *den_gap_at(uint32_t index)
{
    if (index >= den_gap_count())
    {
        return NULL;
    }
    return &gaps[index];
}
