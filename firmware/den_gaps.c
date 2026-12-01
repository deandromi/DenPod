/* den_gaps.c — the list itself. Data, in §10.8's order, and nothing else. */
#include "den_gaps.h"

#include <stddef.h>

/* One entry per promise this image still does not keep. The list shrank as the
 * program grew: the panel, the wheel's reader, §9.5's partition, §9.9's index,
 * the audio path and playback are composed today — main.c opens the drive and
 * the index, den_app polls the wheel reader, and den_playback_bridge composes
 * the decoders, ring, equaliser and model. What remains is the one hand-off §10.5
 * puts outside this program and the one hardware stage the composed audio path
 * cannot reach.
 *
 * A reason names two things and only two: the module that is landed, and the
 * registration or composition that is not. It may not say a module is missing,
 * because every module this table once called missing now exists. The day a step
 * is composed and registered, its entry here is a duplicate the suite catches by
 * name. */
static const den_gap gaps[] =
{
    {
        "self-test promotion",
        "§10.5, §14.8 case 2",
        "boot + integrator",
        "den_bootstate_promote belongs to the bootloader program (§12.2); the "
        "firmware has no seam that calls it, and a second implementation is "
        "forbidden (§3.1.2)",
        DEN_GAP_NO_GROUP
    },
    {
        "hardware DAC/I2S output",
        "§11.2, §11.7, §12.9",
        "audio + hal",
        "the six decoders, the ring and the equaliser are composed by "
        "den_playback_bridge and produce interleaved samples; no step owns the "
        "codec's I2S DMA, so the ring is consumed by the step rather than by a "
        "DAC and §14.7's output measurement has not been taken",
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
