/* den_gaps.c — the list itself. Data, in §10.8's order, and nothing else. */
#include "den_gaps.h"

#include <stddef.h>

/* One entry per step of §10.8 that this image does not perform, plus §10.5's
 * promotion. The order is the order: a reader who walks this table walks the
 * boot that does not happen yet, and a suite compares it with the order the
 * program does run (test_app.c).
 *
 * A reason names two things and only two: the module that is landed, and the
 * registration or composition that is not. It may not say a module is missing,
 * because every module this table once called missing now exists — and the
 * sentence that said otherwise stayed green for as long as the suite compared
 * the table with a second copy of itself. The day a step is composed and
 * registered, its entry here is a duplicate the suite catches by name. */
static const den_gap gaps[] =
{
    {
        "wheel up",
        "§10.8, §1.2",
        "hal",
        "den_wheel and shared/services/input are landed and the loop's input "
        "participant polls the wheel; what group 0 lacks is the board's raw "
        "phase reader, so a bring-up step would have nothing to initialise and "
        "the poll answers the idle stub",
        0u
    },
    {
        "state partition opened",
        "§10.8, §9.5",
        "storage",
        "den_state_log and the storage modules are landed; this image binds no "
        "ATA transport, opens no partition window and registers no state step",
        0u
    },
    {
        "index opened",
        "§10.8, §12.13",
        "storage",
        "den_index and its page cache are landed; this image has no storage "
        "transport and no index step",
        1u
    },
    {
        "audio initialised",
        "§10.8, §11",
        "audio",
        "the six decoders, the ring, the equaliser and the gain stages are "
        "landed; no step composes them into an audio path",
        2u
    },
    {
        "playback",
        "§10.8, §12.2 layer 5",
        "model",
        "the library, the queue and the playback state are landed; no step "
        "composes them with the index and the audio path",
        3u
    },
    {
        "self-test promotion",
        "§10.5, §14.8 case 2",
        "boot + integrator",
        "den_bootstate_promote belongs to the bootloader program (§12.2); the "
        "firmware has no seam that calls it, and a second implementation is "
        "forbidden (§3.1.2)",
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
