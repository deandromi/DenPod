/* den_prefs_queue.c — the type-3 saved queue, split from den_prefs.c.
 *
 * Three formats share one type namespace, newest first:
 *
 *   v2 (generationed chunked)  a 16-byte manifest at key 16 + parity carrying
 *                              count, cursor, elapsed, generation, version;
 *                              16-byte chunk headers at key 16 + parity*16 +
 *                              index. The manifest is written last as the
 *                              commit record; two parities mean an interrupted
 *                              save overwrites only the older slot.
 *   v1 (original chunked)      an 8-byte manifest at key 1 with the hashes in
 *                              8-byte-header chunk records. Readable forever.
 *   legacy (single record)     one record at key 1, 8-byte header + up to 120
 *                              hashes. A queue of at most 120 tracks saves in
 *                              exactly this format, byte for byte.
 *
 * The load path tries v2 first (two passes: collect committed manifests, then
 * prove every chunk present), then falls back to the v1/legacy scan. The v1
 * scan is one focused visitor here rather than a branch in a shared
 * monolithic visitor, so the chunk-assembly state is local to this file.
 */
#include "den_prefs_queue.h"

#include <stddef.h>

/* --- v1 / legacy scan ---------------------------------------------------- */

/* One v1 or legacy queue scan's answers. The legacy single record is complete
 * on its own; the v1 chunked format assembles across the chunk records that
 * follow its manifest (compaction preserves that order). */
struct prefs_queue_v1_scan
{
    den_prefs_queue_record *out;
    uint8_t chunked;          /* a v1 chunked manifest was seen */
    uint16_t total;           /* the manifest's track count */
    uint16_t chunks_needed;
    uint16_t chunk_mask;      /* which chunks have arrived */
    uint16_t chunk_full_mask; /* all chunks present */
    uint8_t found;
};

static den_state_status prefs_visit_queue_v1(void *context, uint16_t type,
                                             uint32_t key,
                                             const void *payload,
                                             uint32_t length)
{
    struct prefs_queue_v1_scan *scan =
        (struct prefs_queue_v1_scan *)context;
    const uint8_t *bytes = (const uint8_t *)payload;

    if ((scan == NULL) || (payload == NULL))
    {
        return DEN_STATE_OK;
    }

    if ((type == DEN_PREFS_TYPE_QUEUE)
        && (key == DEN_PREFS_KEY_QUEUE_STATE)
        && (length >= DEN_PREFS_QUEUE_HEADER_BYTES))
    {
        uint16_t count = den_prefs_le16(&bytes[0]);
        uint16_t cursor = den_prefs_le16(&bytes[2]);

        if ((count <= DEN_PREFS_QUEUE_CHUNK_TRACKS)
            && (length
                == DEN_PREFS_QUEUE_HEADER_BYTES + ((uint32_t)count * 8u)))
        {
            /* The legacy single record, complete on its own — including
             * every record an older firmware wrote. It supersedes any
             * chunked assembly in progress: chunk records still in the log
             * from an earlier, larger queue are not this queue's tail. */
            uint32_t i;

            scan->chunked = 0u;
            scan->total = count;
            scan->chunks_needed = 1u;
            scan->chunk_mask = 0u;
            scan->chunk_full_mask = 0u;
            scan->found = 1u;
            scan->out->count = count;
            scan->out->cursor = cursor;
            scan->out->elapsed_ms = den_prefs_le32(&bytes[4]);
            for (i = 0u; i < (uint32_t)count; ++i)
            {
                scan->out->hashes[i] =
                    den_prefs_le64(&bytes[DEN_PREFS_QUEUE_HEADER_BYTES
                                          + (i * 8u)]);
            }
        }
        else if ((count > DEN_PREFS_QUEUE_CHUNK_TRACKS)
                 && (count <= DEN_PREFS_QUEUE_MAX_TRACKS)
                 && (length == DEN_PREFS_QUEUE_HEADER_BYTES))
        {
            /* The v1 chunked manifest: header alone, hashes in the chunk
             * records that follow it. The assembly starts empty; refusal to
             * complete is a torn save, answered by found staying clear. */
            uint16_t i;

            scan->chunked = 1u;
            scan->total = count;
            scan->chunks_needed = den_prefs_queue_chunks_needed(count);
            scan->chunk_mask = 0u;
            scan->chunk_full_mask = 0u;
            for (i = 0u; i < scan->chunks_needed; ++i)
            {
                scan->chunk_full_mask
                    = (uint16_t)(scan->chunk_full_mask
                                 | (uint16_t)(1u << i));
            }
            scan->found = 0u;
            scan->out->count = count;
            scan->out->cursor = cursor;
            scan->out->elapsed_ms = den_prefs_le32(&bytes[4]);
        }
        return DEN_STATE_OK;
    }

    if ((type == DEN_PREFS_TYPE_QUEUE_CHUNK)
        && (scan->chunked != 0u)
        && (length >= DEN_PREFS_QUEUE_CHUNK_HEADER_BYTES))
    {
        uint16_t chunk_count = den_prefs_le16(&bytes[0]);
        uint16_t chunk_index = den_prefs_le16(&bytes[2]);
        uint16_t total = den_prefs_le16(&bytes[4]);

        /* Only this assembly's chunks count: the total is the manifest's
         * identity here, so a chunk left by another queue (above all one
         * with a different total) cannot splice into this one. */
        if ((total == scan->total)
            && (chunk_index < scan->chunks_needed)
            && (chunk_count
                == den_prefs_queue_chunk_expected(total, chunk_index))
            && (chunk_count <= DEN_PREFS_QUEUE_CHUNK_TRACKS)
            && (length == DEN_PREFS_QUEUE_CHUNK_HEADER_BYTES
                            + ((uint32_t)chunk_count * 8u)))
        {
            uint32_t offset = (uint32_t)chunk_index
                                * DEN_PREFS_QUEUE_CHUNK_TRACKS;
            uint32_t i;

            for (i = 0u; i < (uint32_t)chunk_count; ++i)
            {
                scan->out->hashes[offset + i] =
                    den_prefs_le64(&bytes[DEN_PREFS_QUEUE_CHUNK_HEADER_BYTES
                                          + (i * 8u)]);
            }
            scan->chunk_mask
                = (uint16_t)(scan->chunk_mask
                             | (uint16_t)(1u << chunk_index));
            if (scan->chunk_mask == scan->chunk_full_mask)
                scan->found = 1u;
        }
    }
    return DEN_STATE_OK;
}

/* --- v2: generationed chunked queues -------------------------------------- */

/* The manifest is the commit record, so the first pass only collects committed
 * descriptors; the second pass proves that every chunk for one descriptor is
 * present before exposing it. Two file-static workspaces keep the 8 KiB
 * assembly off the device stack. */
typedef struct
{
    uint16_t count;
    uint16_t cursor;
    uint32_t elapsed_ms;
    uint32_t generation;
    uint32_t epoch;
    uint8_t parity;
    uint8_t valid;
} prefs_queue_v2_manifest;

typedef struct
{
    prefs_queue_v2_manifest candidate[2];
    uint32_t epoch;
} prefs_queue_v2_scan;

typedef struct
{
    const prefs_queue_v2_manifest *want;
    den_prefs_queue_record *assembly;
    uint32_t epoch;
    uint16_t mask;
    uint16_t full_mask;
    uint8_t seen_manifest;
    uint8_t done;
} prefs_queue_v2_assembly_scan;

static den_prefs_queue_record s_prefs_queue_v2_assembly;

static void prefs_queue_v2_clear(void *memory, uint32_t length)
{
    uint8_t *bytes = (uint8_t *)memory;
    uint32_t i;

    for (i = 0u; i < length; ++i)
    {
        bytes[i] = 0u;
    }
}

static uint8_t prefs_queue_old_manifest(uint16_t type, uint32_t key,
                                        const uint8_t *bytes, uint32_t length)
{
    uint16_t count;

    if ((type != DEN_PREFS_TYPE_QUEUE)
        || (key != DEN_PREFS_KEY_QUEUE_STATE)
        || (length < DEN_PREFS_QUEUE_HEADER_BYTES))
    {
        return 0u;
    }
    count = den_prefs_le16(&bytes[0]);
    if (count <= DEN_PREFS_QUEUE_CHUNK_TRACKS)
    {
        return (length == DEN_PREFS_QUEUE_HEADER_BYTES
                           + ((uint32_t)count * 8u))
                   ? 1u : 0u;
    }
    return ((count <= DEN_PREFS_QUEUE_MAX_TRACKS)
            && (length == DEN_PREFS_QUEUE_HEADER_BYTES))
               ? 1u : 0u;
}

static uint8_t prefs_queue_v2_manifest_at(uint16_t type, uint32_t key,
                                          const uint8_t *bytes, uint32_t length,
                                          prefs_queue_v2_manifest *out)
{
    uint16_t count;
    uint32_t generation;
    uint32_t parity;

    if ((type != DEN_PREFS_TYPE_QUEUE)
        || (key < DEN_PREFS_QUEUE_V2_KEY_BASE)
        || (key > (DEN_PREFS_QUEUE_V2_KEY_BASE + 1u))
        || (length != DEN_PREFS_QUEUE_V2_HEADER_BYTES))
    {
        return 0u;
    }
    count = den_prefs_le16(&bytes[0]);
    generation = den_prefs_le32(&bytes[8]);
    parity = key - DEN_PREFS_QUEUE_V2_KEY_BASE;
    if ((count <= DEN_PREFS_QUEUE_CHUNK_TRACKS)
        || (count > DEN_PREFS_QUEUE_MAX_TRACKS)
        || (den_prefs_le16(&bytes[12]) != DEN_PREFS_QUEUE_V2_VERSION)
        || (den_prefs_le16(&bytes[14]) != 0u)
        || ((generation & 1u) != parity))
    {
        return 0u;
    }
    out->count = count;
    out->cursor = den_prefs_le16(&bytes[2]);
    out->elapsed_ms = den_prefs_le32(&bytes[4]);
    out->generation = generation;
    out->parity = (uint8_t)parity;
    out->valid = 1u;
    return 1u;
}

static den_state_status prefs_queue_v2_scan_visit(void *context, uint16_t type,
                                                  uint32_t key,
                                                  const void *payload,
                                                  uint32_t length)
{
    prefs_queue_v2_scan *scan = (prefs_queue_v2_scan *)context;
    const uint8_t *bytes = (const uint8_t *)payload;
    prefs_queue_v2_manifest parsed;

    if ((scan == NULL) || (payload == NULL))
    {
        return DEN_STATE_OK;
    }
    if (prefs_queue_old_manifest(type, key, bytes, length) != 0u)
    {
        /* A legacy save is a complete queue and starts a new generation
         * epoch. Older generationed candidates must not supersede it. */
        scan->epoch++;
        prefs_queue_v2_clear(scan->candidate,
                             (uint32_t)sizeof scan->candidate);
        return DEN_STATE_OK;
    }
    if (prefs_queue_v2_manifest_at(type, key, bytes, length, &parsed) != 0u)
    {
        parsed.epoch = scan->epoch;
        scan->candidate[parsed.parity] = parsed;
    }
    return DEN_STATE_OK;
}

static uint8_t prefs_queue_generation_newer(uint32_t left, uint32_t right)
{
    return ((left != right)
            && ((uint32_t)(left - right) < 0x80000000u))
               ? 1u : 0u;
}

static den_state_status prefs_queue_v2_assembly_visit(void *context,
                                                      uint16_t type,
                                                      uint32_t key,
                                                      const void *payload,
                                                      uint32_t length)
{
    prefs_queue_v2_assembly_scan *scan =
        (prefs_queue_v2_assembly_scan *)context;
    const uint8_t *bytes = (const uint8_t *)payload;
    const prefs_queue_v2_manifest *want;
    uint16_t chunk_count;
    uint16_t chunk_index;
    uint32_t offset;
    uint32_t i;

    if ((scan == NULL) || (payload == NULL) || (scan->done != 0u))
    {
        return DEN_STATE_OK;
    }
    want = scan->want;
    if (prefs_queue_old_manifest(type, key, bytes, length) != 0u)
    {
        scan->epoch++;
        if (scan->epoch > want->epoch)
        {
            scan->done = 1u;
        }
        else if (scan->epoch == want->epoch)
        {
            scan->mask = 0u;
        }
        return DEN_STATE_OK;
    }
    if ((type == DEN_PREFS_TYPE_QUEUE)
        && (key == (DEN_PREFS_QUEUE_V2_KEY_BASE + want->parity))
        && (scan->epoch == want->epoch)
        && (length == DEN_PREFS_QUEUE_V2_HEADER_BYTES)
        && (den_prefs_le32(&bytes[8]) == want->generation))
    {
        prefs_queue_v2_manifest parsed;

        if ((prefs_queue_v2_manifest_at(type, key, bytes, length, &parsed) != 0u)
            && (parsed.count == want->count)
            && (parsed.cursor == want->cursor)
            && (parsed.elapsed_ms == want->elapsed_ms))
        {
            scan->seen_manifest = 1u;
            scan->done = 1u; /* commit-last: later chunks are another save */
        }
        return DEN_STATE_OK;
    }
    if ((type != DEN_PREFS_TYPE_QUEUE_CHUNK)
        || (scan->epoch != want->epoch)
        || (length < DEN_PREFS_QUEUE_V2_HEADER_BYTES))
    {
        return DEN_STATE_OK;
    }

    chunk_count = den_prefs_le16(&bytes[0]);
    chunk_index = den_prefs_le16(&bytes[2]);
    if ((den_prefs_le16(&bytes[4]) != want->count)
        || (den_prefs_le32(&bytes[8]) != want->generation)
        || (den_prefs_le16(&bytes[6]) != 0u)
        || (den_prefs_le16(&bytes[12]) != DEN_PREFS_QUEUE_V2_VERSION)
        || (den_prefs_le16(&bytes[14]) != 0u)
        || (chunk_index >= den_prefs_queue_chunks_needed(want->count))
        || (chunk_count
            != den_prefs_queue_chunk_expected(want->count, chunk_index))
        || (length != DEN_PREFS_QUEUE_V2_HEADER_BYTES
                         + ((uint32_t)chunk_count * 8u))
        || (key != (DEN_PREFS_QUEUE_V2_KEY_BASE
                    + ((uint32_t)want->parity * DEN_PREFS_QUEUE_V2_KEY_STRIDE)
                    + chunk_index)))
    {
        return DEN_STATE_OK;
    }

    offset = (uint32_t)chunk_index * DEN_PREFS_QUEUE_CHUNK_TRACKS;
    for (i = 0u; i < (uint32_t)chunk_count; ++i)
    {
        scan->assembly->hashes[offset + i] =
            den_prefs_le64(&bytes[DEN_PREFS_QUEUE_V2_HEADER_BYTES + (i * 8u)]);
    }
    scan->mask = (uint16_t)(scan->mask | (uint16_t)(1u << chunk_index));
    return DEN_STATE_OK;
}

static den_err prefs_queue_v2_assemble(den_prefs *prefs,
                                       const prefs_queue_v2_manifest *want,
                                       den_prefs_queue_record *out,
                                       uint8_t *complete)
{
    prefs_queue_v2_assembly_scan scan;
    den_err err;
    uint16_t bit;

    scan.want = want;
    scan.assembly = &s_prefs_queue_v2_assembly;
    scan.epoch = 0u;
    scan.mask = 0u;
    scan.full_mask = 0u;
    scan.seen_manifest = 0u;
    scan.done = 0u;
    for (bit = 0u; bit < den_prefs_queue_chunks_needed(want->count); ++bit)
    {
        scan.full_mask = (uint16_t)(scan.full_mask | (uint16_t)(1u << bit));
    }
    *complete = 0u;
    err = den_prefs_read_log(prefs, prefs_queue_v2_assembly_visit, &scan);
    if (err != DEN_OK)
    {
        return err;
    }
    if ((scan.seen_manifest == 0u) || (scan.mask != scan.full_mask))
    {
        return DEN_OK;
    }

    *complete = 1u;
    if (out != NULL)
    {
        uint32_t i;

        out->count = want->count;
        out->cursor = want->cursor;
        out->elapsed_ms = want->elapsed_ms;
        for (i = 0u; i < (uint32_t)want->count; ++i)
        {
            out->hashes[i] = s_prefs_queue_v2_assembly.hashes[i];
        }
    }
    return DEN_OK;
}

static den_err prefs_load_v2_queue(den_prefs *prefs,
                                   den_prefs_queue_record *out,
                                   uint32_t *generation, uint8_t *found)
{
    prefs_queue_v2_scan scan;
    int first = -1;
    int second = -1;
    uint32_t i;
    den_err err;

    if ((prefs == NULL) || (generation == NULL) || (found == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    prefs_queue_v2_clear(&scan, (uint32_t)sizeof scan);
    err = den_prefs_read_log(prefs, prefs_queue_v2_scan_visit, &scan);
    if (err != DEN_OK)
    {
        return err;
    }
    *generation = 0u;
    *found = 0u;

    for (i = 0u; i < 2u; ++i)
    {
        if (scan.candidate[i].valid == 0u)
        {
            continue;
        }
        if (first < 0)
        {
            first = (int)i;
        }
        else if (prefs_queue_generation_newer(
                     scan.candidate[i].generation,
                     scan.candidate[first].generation) != 0u)
        {
            second = first;
            first = (int)i;
        }
        else
        {
            second = (int)i;
        }
    }

    for (i = 0u; i < 2u; ++i)
    {
        int selected = (i == 0u) ? first : second;
        uint8_t complete = 0u;

        if (selected < 0)
        {
            continue;
        }
        err = prefs_queue_v2_assemble(prefs, &scan.candidate[selected], out,
                                      &complete);
        if (err != DEN_OK)
        {
            return err;
        }
        if (complete != 0u)
        {
            *generation = scan.candidate[selected].generation;
            *found = 1u;
            return DEN_OK;
        }
    }
    return DEN_OK;
}

/* --- the public load and save ---------------------------------------------- */

den_err den_prefs_load_queue(den_prefs *prefs, den_prefs_queue_record *out)
{
    struct prefs_queue_v1_scan scan;
    uint32_t generation = 0u;
    uint8_t found = 0u;
    den_err err;

    if ((prefs == NULL) || (out == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    out->count = 0u;
    out->cursor = 0u;
    out->elapsed_ms = 0u;
    err = prefs_load_v2_queue(prefs, out, &generation, &found);
    if (err != DEN_OK)
    {
        return err;
    }
    if (found != 0u)
    {
        return DEN_OK;
    }

    /* No complete generationed queue: read the original legacy/chunked
     * format exactly as before. */
    scan.out = out;
    scan.chunked = 0u;
    scan.total = 0u;
    scan.chunks_needed = 0u;
    scan.chunk_mask = 0u;
    scan.chunk_full_mask = 0u;
    scan.found = 0u;
    if (den_prefs_read_log(prefs, prefs_visit_queue_v1, &scan) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }
    if (scan.found == 0u)
    {
        return DEN_ERR_STATE;
    }
    return DEN_OK;
}

den_err den_prefs_save_queue(den_prefs *prefs, const den_prefs_queue_record *q)
{
    /* One chunk's worth of payload at a time — the old single-record buffer
     * grew with the queue, and 1024 hashes are 8 KiB of stack this frame
     * does not have to spend (§12.10's arena is the caller's, not a local's). */
    uint8_t payload[DEN_PREFS_QUEUE_V2_HEADER_BYTES
                    + (DEN_PREFS_QUEUE_CHUNK_TRACKS * 8u)];
    den_err err;
    uint32_t generation = 1u;
    uint32_t latest_generation = 0u;
    uint32_t parity;
    uint8_t found = 0u;
    uint32_t i;

    if ((prefs == NULL) || (q == NULL)
        || (q->count > DEN_PREFS_QUEUE_MAX_TRACKS))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }

    if (q->count <= DEN_PREFS_QUEUE_CHUNK_TRACKS)
    {
        /* The legacy one-record queue, byte for byte: a device that never
         * heard of chunks reads it exactly as it always has. */
        uint32_t len;

        den_prefs_put16(&payload[0], q->count);
        den_prefs_put16(&payload[2], q->cursor);
        den_prefs_put32(&payload[4], q->elapsed_ms);
        for (i = 0u; i < (uint32_t)q->count; ++i)
        {
            den_prefs_put64(&payload[DEN_PREFS_QUEUE_HEADER_BYTES + (i * 8u)],
                            q->hashes[i]);
        }
        len = DEN_PREFS_QUEUE_HEADER_BYTES + ((uint32_t)q->count * 8u);
        return den_prefs_append(prefs, DEN_PREFS_TYPE_QUEUE,
                                DEN_PREFS_KEY_QUEUE_STATE, payload, len);
    }

    /* Only a complete generation advances the next save's number. An
     * interrupted, uncommitted generation is therefore retried in the same
     * slot instead of overwriting the last complete one. */
    err = prefs_load_v2_queue(prefs, NULL, &latest_generation, &found);
    if (err != DEN_OK)
    {
        return err;
    }
    if (found != 0u)
    {
        generation = latest_generation + 1u;
    }
    parity = generation & 1u;

    /* Chunks first, manifest last. Until that final append succeeds there is
     * no commit record for this generation and readers keep the previous
     * complete queue. */
    {
        uint32_t offset = 0u;
        uint32_t index = 0u;

        while (offset < (uint32_t)q->count)
        {
            uint32_t remaining = (uint32_t)q->count - offset;
            uint32_t chunk_count = (remaining > DEN_PREFS_QUEUE_CHUNK_TRACKS)
                                       ? DEN_PREFS_QUEUE_CHUNK_TRACKS
                                       : remaining;
            uint32_t len;
            uint32_t key = DEN_PREFS_QUEUE_V2_KEY_BASE
                           + (parity * DEN_PREFS_QUEUE_V2_KEY_STRIDE) + index;

            den_prefs_put16(&payload[0], (uint16_t)chunk_count);
            den_prefs_put16(&payload[2], (uint16_t)index);
            den_prefs_put16(&payload[4], q->count);
            den_prefs_put16(&payload[6], 0u);
            den_prefs_put32(&payload[8], generation);
            den_prefs_put16(&payload[12], DEN_PREFS_QUEUE_V2_VERSION);
            den_prefs_put16(&payload[14], 0u);
            for (i = 0u; i < chunk_count; ++i)
            {
                den_prefs_put64(&payload[DEN_PREFS_QUEUE_V2_HEADER_BYTES
                                         + (i * 8u)],
                                q->hashes[offset + i]);
            }
            len = DEN_PREFS_QUEUE_V2_HEADER_BYTES + (chunk_count * 8u);
            err = den_prefs_append(prefs, DEN_PREFS_TYPE_QUEUE_CHUNK, key,
                                   payload, len);
            if (err != DEN_OK)
            {
                return err;
            }
            offset += chunk_count;
            ++index;
        }
    }

    den_prefs_put16(&payload[0], q->count);
    den_prefs_put16(&payload[2], q->cursor);
    den_prefs_put32(&payload[4], q->elapsed_ms);
    den_prefs_put32(&payload[8], generation);
    den_prefs_put16(&payload[12], DEN_PREFS_QUEUE_V2_VERSION);
    den_prefs_put16(&payload[14], 0u);
    return den_prefs_append(prefs, DEN_PREFS_TYPE_QUEUE,
                            DEN_PREFS_QUEUE_V2_KEY_BASE + parity, payload,
                            DEN_PREFS_QUEUE_V2_HEADER_BYTES);
}
