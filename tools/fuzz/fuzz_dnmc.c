/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * fuzz_dnmc.c — the Mood Compass DNMC binary sidecar parser
 * (den_library_bridge_mood_tracks in firmware/den_library_sidecar.c) behind
 * LLVMFuzzerTestOneInput.
 *
 * The DNMC file is a 12-byte header (magic "DNMC", version 1, entry count),
 * count 12-byte entries (uint64 hash, int8 valence, int8 arousal, two reserved
 * zero bytes) and a trailing CRC-32C over header plus entries. The parser
 * reads through a den_library_read_fn callback, so the harness serves the
 * fuzz input from memory — no filesystem, no index.
 *
 * As with the settings decoder, a random mutation cannot accidentally carry
 * a valid CRC-32C or a self-consistent entry count, so the harness runs
 * several passes with increasing levels of envelope repair, selected by the
 * first input byte:
 *
 *   pass 0  the raw input as the file image — refusal paths;
 *   pass 1  magic and version repaired — reaches the size/count check;
 *   pass 2  entry count repaired to match the buffer — reaches per-entry
 *           valence/arousal/reserved validation and the ranking insert;
 *   pass 3  trailing CRC repaired too — reaches the final CRC comparison
 *           and the resolve step (stubbed: the bridge has no index).
 *
 * The bridge is a static zeroed instance with only `open`, `mood_open` and
 * `mood_context` set, so the HFS+ fallback path is never taken. The three
 * external symbols the kept code references but this harness does not
 * exercise — den_library_bridge_resolve_hashes, den_hfs_filesystem_open_file,
 * den_hfs_index_read — are stubbed below; every other function in
 * den_library_sidecar.c is dead-stripped at link time.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_fuzz_common.h"
#include "den_crc32c.h"
#include "den_library_sidecar.h"

#define FUZZ_DNMC_HEADER_BYTES 12u
#define FUZZ_DNMC_ENTRY_BYTES 12u
#define FUZZ_DNMC_CRC_BYTES 4u
#define FUZZ_DNMC_MAGIC 0x434D4E44u /* "DNMC" little-endian */
#define FUZZ_DNMC_VERSION 1u
#define FUZZ_DNMC_REPAIR_CAP (70u * 1024u)

/* --- stubs for symbols the kept code references but never exercises ----- */

den_err den_library_bridge_resolve_hashes(den_library_bridge *bridge,
                                          const uint64_t *hashes,
                                          uint16_t count,
                                          den_model_track *out_tracks)
{
    uint16_t i;

    (void)bridge;
    (void)hashes;
    for (i = 0u; i < count; ++i)
    {
        out_tracks[i] = DEN_MODEL_TRACK_NONE;
    }
    return DEN_OK;
}

int den_hfs_filesystem_open_file(struct den_hfs_filesystem *filesystem,
                                 const char *path, struct den_hfs_file *file)
{
    (void)filesystem;
    (void)path;
    (void)file;
    return -1;
}

int den_hfs_index_read(void *context, uint64_t offset, void *buffer,
                       size_t length)
{
    (void)context;
    (void)offset;
    (void)buffer;
    (void)length;
    return -1;
}

/* --- the memory-backed sidecar ------------------------------------------ */

struct fuzz_dnmc_file
{
    const uint8_t *data;
    size_t size;
};

static int dnmc_read(void *context, uint64_t offset, void *buffer,
                     size_t length)
{
    struct fuzz_dnmc_file *file = (struct fuzz_dnmc_file *)context;
    uint8_t *out = (uint8_t *)buffer;
    size_t i;

    if (offset > (uint64_t)file->size)
    {
        return -1;
    }
    if ((uint64_t)length > (uint64_t)file->size - offset)
    {
        return -1;
    }
    for (i = 0u; i < length; ++i)
    {
        out[i] = file->data[(size_t)offset + i];
    }
    return 0;
}

static int dnmc_open(void *context, const char *path,
                     den_library_read_fn *read, void **read_context,
                     uint64_t *size)
{
    struct fuzz_dnmc_file *file = (struct fuzz_dnmc_file *)context;

    (void)path;
    *read = dnmc_read;
    *read_context = file;
    *size = (uint64_t)file->size;
    return 0;
}

/* --- the harness ---------------------------------------------------------- */

static den_library_bridge s_bridge;
static struct fuzz_dnmc_file s_file;
static uint8_t s_repair[FUZZ_DNMC_REPAIR_CAP];
static den_model_track s_tracks[DEN_LIBRARY_MOOD_TRACKS];
static int s_bridge_ready;

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void run_one(const uint8_t *data, size_t size, int8_t valence,
                    int8_t arousal)
{
    s_file.data = data;
    s_file.size = size;
    (void)den_library_bridge_mood_tracks(&s_bridge, valence, arousal,
                                         s_tracks);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    uint8_t mode;
    int8_t valence;
    int8_t arousal;
    size_t repair_size;
    uint32_t count;
    uint32_t crc;

    if (size == 0u)
    {
        return 0;
    }

    /* The bridge is 4.76 MB; initialise it once, not per input. The parser
     * only reads open/mood_open/mood_context and never mutates the bridge
     * on the mood_open path (resolve_hashes is stubbed), so the zeroed
     * static state stays valid across iterations. */
    if (!s_bridge_ready)
    {
        memset(&s_bridge, 0, sizeof s_bridge);
        s_bridge.open = 1u;
        s_bridge.mood_open = dnmc_open;
        s_bridge.mood_context = &s_file;
        s_bridge_ready = 1;
    }

    mode = (uint8_t)(data[0] % 4u);
    valence = (size > 1u) ? (int8_t)data[1] : 0;
    arousal = (size > 2u) ? (int8_t)data[2] : 0;

    /* Pass 0: the raw input as the file image. */
    run_one(data, size, valence, arousal);

    if (mode == 0u)
    {
        return 0;
    }

    /* Build a repairable copy. The buffer must hold header + entries + CRC. */
    repair_size = size;
    if (repair_size > FUZZ_DNMC_REPAIR_CAP)
    {
        repair_size = FUZZ_DNMC_REPAIR_CAP;
    }
    if (repair_size < FUZZ_DNMC_HEADER_BYTES + FUZZ_DNMC_CRC_BYTES)
    {
        return 0;
    }
    memcpy(s_repair, data, repair_size);

    if (mode >= 1u)
    {
        /* Magic "DNMC" and version 1. */
        put_le32(s_repair + 0u, FUZZ_DNMC_MAGIC);
        put_le32(s_repair + 4u, FUZZ_DNMC_VERSION);
        run_one(s_repair, repair_size, valence, arousal);
    }

    if (mode >= 2u)
    {
        /* Entry count that makes the size equation hold:
         * size == 16 + count * 12. Round down to a whole number of
         * entries and truncate the buffer to match. */
        size_t payload = repair_size - FUZZ_DNMC_HEADER_BYTES
                         - FUZZ_DNMC_CRC_BYTES;

        count = (uint32_t)(payload / FUZZ_DNMC_ENTRY_BYTES);
        repair_size = FUZZ_DNMC_HEADER_BYTES + FUZZ_DNMC_CRC_BYTES
                      + (size_t)count * FUZZ_DNMC_ENTRY_BYTES;
        put_le32(s_repair + 8u, count);
        run_one(s_repair, repair_size, valence, arousal);
    }

    if (mode >= 3u)
    {
        /* Trailing CRC-32C over header + entries. */
        size_t crc_at = repair_size - FUZZ_DNMC_CRC_BYTES;

        crc = den_crc32c(0u, s_repair, crc_at);
        put_le32(s_repair + crc_at, crc);
        run_one(s_repair, repair_size, valence, arousal);
    }
    return 0;
}
