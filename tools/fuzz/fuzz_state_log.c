/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * fuzz_state_log.c — §9.5's state log, the boot partition's fixed records and
 * the boot-info page behind LLVMFuzzerTestOneInput.
 *
 * The input is a scratch copy of a medium, not a file. The state log's media
 * callbacks report a 64 MiB partition: the first 128 KiB are the input, the
 * rest reads as zero, and writes past the copy are accepted and discarded so
 * a compaction can commit into the other bank. A read or write that would
 * leave the partition is refused before it touches anything, which is the
 * invariant the harness exists to hold the module to.
 *
 * The same bytes are the boot partition's record area: a den_sector_io maps
 * sector DEN_RECORDS_SECTOR onto the start of the input, so the header, the
 * manifests and the two state copies are reachable from a 2.5 KiB seed
 * instead of a 34 MiB sparse file. Reads and writes are bounded to an
 * eight-sector window; anything outside is an I/O refusal, never an access.
 *
 * A short write budget, chosen by the input, is what makes a power cut:
 * media_write reports fewer bytes than asked and the log's own rule decides
 * what survives.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_boot_info.h"
#include "den_bootstate.h"
#include "den_crc32c.h"
#include "den_fuzz_common.h"
#include "den_records.h"
#include "den_state_log.h"

#define FUZZ_MEDIA_BYTES (128u * 1024u)
#define FUZZ_INDEX_SLOTS 256u
#define FUZZ_RECORD_SECTORS 8u
#define FUZZ_VISITS_MAX 4096u

static uint8_t s_media[FUZZ_MEDIA_BYTES];
static size_t s_media_size;
static int64_t s_write_budget;
static uint32_t s_writes;
static uint32_t s_flushes;

static struct den_state_log s_log;
static union den_state_index_slot s_index[FUZZ_INDEX_SLOTS];
static uint8_t s_scratch[DEN_STATE_MAX_PAYLOAD];
static uint8_t s_record_store[FUZZ_RECORD_SECTORS * DEN_SECTOR_BYTES];

/* --- the state log's medium --------------------------------------------- */

static int32_t media_read(void *context, uint64_t offset, void *buffer,
                          uint32_t length)
{
    uint8_t *out = (uint8_t *)buffer;
    uint32_t i;

    (void)context;
    if (offset > (uint64_t)DEN_STATE_PARTITION_BYTES)
    {
        return -1;
    }
    if ((uint64_t)length > (uint64_t)DEN_STATE_PARTITION_BYTES - offset)
    {
        return -1;
    }
    for (i = 0u; i < length; ++i)
    {
        uint64_t at = offset + (uint64_t)i;

        out[i] = (at < (uint64_t)s_media_size) ? s_media[(size_t)at] : 0u;
    }
    return 0;
}

static int32_t media_write(void *context, uint64_t offset, const void *data,
                           uint32_t length)
{
    const uint8_t *in = (const uint8_t *)data;
    uint32_t take = length;
    uint32_t i;

    (void)context;
    if (offset > (uint64_t)DEN_STATE_PARTITION_BYTES)
    {
        return -1;
    }
    if ((uint64_t)length > (uint64_t)DEN_STATE_PARTITION_BYTES - offset)
    {
        return -1;
    }
    if (s_write_budget >= 0)
    {
        if ((uint64_t)s_write_budget < (uint64_t)take)
        {
            take = (uint32_t)s_write_budget;
        }
        s_write_budget -= (int64_t)take;
    }
    for (i = 0u; i < take; ++i)
    {
        uint64_t at = offset + (uint64_t)i;

        if (at < (uint64_t)s_media_size)
        {
            s_media[(size_t)at] = in[i];
        }
        /* Past the fuzz copy the medium is virtual: the write lands nowhere
         * and is reported as written, which is what lets a compaction commit
         * its header into the other bank. */
    }
    ++s_writes;
    return (int32_t)take;
}

static int32_t media_flush(void *context)
{
    (void)context;
    ++s_flushes;
    return 0;
}

/* --- the visit callback -------------------------------------------------- */

struct visit_state
{
    uint32_t records;
    uint32_t bytes;
};

static den_state_status visit(void *context, uint16_t type, uint32_t key,
                              const void *payload, uint32_t length)
{
    struct visit_state *state = (struct visit_state *)context;

    (void)key;
    if (length > 0u)
    {
        (void)den_crc32c((uint32_t)type, payload, length);
    }
    state->records += 1u;
    state->bytes += length;
    /* A bound on the caller's side too: a log that never ends must come back
     * as a refusal from the visit, not as a fuzzer that never returns. */
    if (state->records > FUZZ_VISITS_MAX)
    {
        return DEN_STATE_PARAM;
    }
    return DEN_STATE_OK;
}

static void exercise_log(const uint8_t *data, size_t size)
{
    struct den_state_media media;
    struct visit_state seen;
    den_state_status status;

    memset(s_media, 0, sizeof s_media);
    s_media_size = size < FUZZ_MEDIA_BYTES ? size : FUZZ_MEDIA_BYTES;
    memcpy(s_media, data, s_media_size);
    s_write_budget = -1;
    s_writes = 0u;
    s_flushes = 0u;
    if ((size > 4u) && ((data[2] & 0x80u) != 0u))
    {
        /* A cut mid-write: at most a few KiB, so the log stays fast. */
        s_write_budget = (int64_t)((uint32_t)data[3] << 4);
    }

    media.context = NULL;
    media.read = media_read;
    media.write = media_write;
    media.flush = media_flush;

    memset(&s_log, 0, sizeof s_log);
    status = den_state_log_open(&s_log, &media, s_index, FUZZ_INDEX_SLOTS);
    if (status == DEN_STATE_OK)
    {
        uint32_t payload = 0u;

        memset(&seen, 0, sizeof seen);
        (void)den_state_log_read(&s_log, s_scratch, sizeof s_scratch, visit,
                                 &seen);

        if (size >= 8u)
        {
            payload = (uint32_t)data[1] % (DEN_STATE_MAX_PAYLOAD + 1u);
            if (payload <= size - 8u)
            {
                (void)den_state_log_append(&s_log, 1u,
                                           den_fuzz_le32(data + 4u),
                                           data + 8u, payload);
            }
        }
        s_write_budget = -1;
        (void)den_state_log_compact(&s_log, s_scratch, sizeof s_scratch);
        memset(&seen, 0, sizeof seen);
        (void)den_state_log_read(&s_log, s_scratch, sizeof s_scratch, visit,
                                 &seen);
        s_write_budget = -1;
    }
    else if ((status == DEN_STATE_CORRUPT) && ((data[0] & 1u) != 0u))
    {
        /* Format destroys by intent, so the input has to ask for it. */
        if (den_state_log_format(&s_log, &media) == DEN_STATE_OK)
        {
            (void)den_state_log_open(&s_log, &media, s_index,
                                     FUZZ_INDEX_SLOTS);
        }
        s_write_budget = -1;
    }
}

/* --- the boot partition's fixed records --------------------------------- */

static int record_span(uint64_t sector, uint32_t count, size_t *at)
{
    uint64_t first = (sector >= (uint64_t)DEN_RECORDS_SECTOR)
                         ? sector - (uint64_t)DEN_RECORDS_SECTOR
                         : sector;
    uint64_t offset = first * (uint64_t)DEN_SECTOR_BYTES;
    uint64_t span = (uint64_t)count * (uint64_t)DEN_SECTOR_BYTES;

    if (offset > (uint64_t)sizeof s_record_store)
    {
        return -1;
    }
    if (span > (uint64_t)sizeof s_record_store - offset)
    {
        return -1;
    }
    *at = (size_t)offset;
    return 0;
}

static den_refusal record_read(den_sector_io *self, uint64_t sector,
                               uint32_t count, uint8_t *into)
{
    size_t at = 0u;
    uint32_t i;

    (void)self;
    if (record_span(sector, count, &at) != 0)
    {
        return DEN_REFUSE_IO;
    }
    for (i = 0u; i < count * DEN_SECTOR_BYTES; ++i)
    {
        into[i] = s_record_store[at + i];
    }
    return DEN_REFUSE_NONE;
}

static den_refusal record_write(den_sector_io *self, uint64_t sector,
                                uint32_t count, const uint8_t *from)
{
    size_t at = 0u;
    uint32_t i;

    (void)self;
    if (record_span(sector, count, &at) != 0)
    {
        return DEN_REFUSE_IO;
    }
    for (i = 0u; i < count * DEN_SECTOR_BYTES; ++i)
    {
        s_record_store[at + i] = from[i];
    }
    return DEN_REFUSE_NONE;
}

static void exercise_records(const uint8_t *data, size_t size)
{
    den_sector_io io;
    den_boot_header header;
    den_manifest manifest;
    den_boot_state state;
    den_boot_state_cache cache;
    den_boot_choice choice;
    den_boot_info info;
    uint8_t sha[32];
    uint8_t block[DEN_BOOT_INFO_BYTES];
    size_t copied = size < sizeof s_record_store ? size : sizeof s_record_store;
    uint32_t i;

    memset(s_record_store, 0, sizeof s_record_store);
    memcpy(s_record_store, data, copied);

    io.read = record_read;
    io.write = record_write;
    io.sector_bytes = DEN_SECTOR_BYTES;

    (void)den_header_read(&io, &header);
    (void)den_manifest_read(&io, 0u, &manifest);
    (void)den_manifest_read(&io, 1u, &manifest);

    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);
    if (den_state_read(&io, &state, &cache) == DEN_REFUSE_NONE)
    {
        memset(&choice, 0, sizeof choice);
        (void)den_bootstate_choose(&io, &state, &cache, &choice);
        (void)den_bootstate_promote(&io, &state, &cache,
                                    state.active_slot & 1u);
        (void)den_bootstate_mark_failed(&io, &state, &cache,
                                        (uint32_t)(data[0] & 1u));
    }

    for (i = 0u; i < sizeof sha; ++i)
    {
        sha[i] = data[(i * 7u) % size];
    }
    den_boot_info_build(&info, den_fuzz_le32(data), data[0], data[1],
                        den_fuzz_le32(data + 4u), sha, (uint16_t)data[2],
                        (uint8_t)(data[3] & 1u), den_fuzz_le32(data + 8u),
                        den_fuzz_le32(data + 12u));
    if (den_boot_info_encode(&info, block) == DEN_REFUSE_NONE)
    {
        (void)den_boot_info_decode(block, &info);
    }
    if (size >= DEN_BOOT_INFO_BYTES)
    {
        (void)den_boot_info_decode(data, &info);
    }
    (void)den_crc32c(0u, data, size < 256u ? size : 256u);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size == 0u)
    {
        return 0;
    }
    exercise_log(data, size);
    if (size >= 16u)
    {
        exercise_records(data, size);
    }
    return 0;
}
