#include "den_library_duration.h"

#include "den_library_spoken.h"

typedef struct lb_duration_candidate
{
    den_model_track track;
    uint32_t ms;
    uint8_t selected;
} lb_duration_candidate;

/* Bounded workspace for the single-threaded bridge. Retaining the filtered
 * candidates lets the swap pass run without re-reading the index. */
static lb_duration_candidate s_duration_candidates[DEN_LIBRARY_DURATION_SCAN];

/* The longest classification prefix is "/Audiobooks/". This probes only
 * the prefix needed to classify a track, even when its full path is long. */
static int lb_music_path(den_library_bridge *b, uint32_t offset)
{
    char prefix[sizeof "/Audiobooks/"];
    if ((uint64_t)offset >= b->index.header.text_bytes)
        return 0;
    uint64_t remaining = b->index.header.text_bytes - offset;
    size_t count = sizeof prefix - 1u;
    if (remaining < count)
        count = (size_t)remaining;
    if (den_index_cache_read(&b->cache, &b->index,
                             b->index.header.text_offset + offset,
                             prefix, count) != DEN_INDEX_OK)
        return 0;
    prefix[count] = '\0';
    size_t end = 0u;
    while (end < count && prefix[end] != '\0')
        ++end;
    return (end < count || (uint64_t)count < remaining) &&
           den_library_spoken_kind(prefix) == 0u;
}

den_err den_library_bridge_build_duration(den_library_bridge *bridge,
    uint16_t target_minutes, den_model_track *tracks, uint32_t capacity,
    uint32_t *out_total_ms, uint32_t *out_count)
{
    uint32_t target = (uint32_t)target_minutes * 60000u;
    uint32_t records = den_library_bridge_track_count(bridge);
    uint32_t scanned = den_library_text_min_u32(records, DEN_LIBRARY_DURATION_SCAN);
    uint64_t sample = records == 0u ? 0u : records - 1u;
    uint32_t candidates = 0u;
    uint32_t shortest = 0u;
    uint32_t total = 0u;
    uint32_t count = 0u;
    uint32_t swap_out = 0u;
    uint32_t swap_in = 0u;
    uint32_t gain = 0u;

    if (tracks == NULL || capacity == 0u || out_total_ms == NULL ||
        out_count == NULL || target_minutes < 10u || target_minutes > 180u)
        return DEN_ERR_ARGUMENT;
    *out_total_ms = 0u;
    *out_count = 0u;

    for (uint32_t i = 0u; i < scanned; ++i, sample += records)
    {
        /* For large libraries take the last record of each of the 512
         * evenly spaced bins, including the last record of the library. */
        uint32_t number = records <= scanned ? i :
            (uint32_t)(sample >> DEN_LIBRARY_DURATION_SHIFT);
        den_model_track track;
        struct den_index_record info;

        if (den_index_record(&bridge->index, &bridge->cache, number, &info) !=
                DEN_INDEX_OK ||
            info.duration_ms == 0u || (info.flags & DEN_INDEX_FLAG_UNPLAYABLE) ||
            info.format == DEN_INDEX_FORMAT_UNKNOWN ||
            info.format > DEN_INDEX_FORMAT_AAC ||
            !lb_music_path(bridge, info.path_offset) ||
            den_model_library_reference(&bridge->library, number, &track) !=
                DEN_MODEL_LIBRARY_OK)
            continue;
        lb_duration_candidate *candidate = &s_duration_candidates[candidates];
        candidate->track = track;
        candidate->ms = info.duration_ms;
        candidate->selected = (uint8_t)(count < capacity &&
                                         info.duration_ms <= target - total);
        if (candidate->selected)
        {
            total += info.duration_ms;
            ++count;
        }
        if (candidate->ms < s_duration_candidates[shortest].ms)
            shortest = candidates;
        ++candidates;
    }

    if (candidates == 0u)
        return DEN_ERR_STATE;
    if (count == 0u)
    {
        s_duration_candidates[shortest].selected = 1u;
        total = s_duration_candidates[shortest].ms;
    }
    else if (total < target)
    {
        /* Replace at most one chosen track, using the best improvement among
         * all pairs. Ties keep the earlier candidates in index order. */
        for (uint32_t i = 0u; i < candidates; ++i)
        {
            if (!s_duration_candidates[i].selected)
                continue;
            uint32_t old_ms = s_duration_candidates[i].ms;
            for (uint32_t j = 0u; j < candidates; ++j)
            {
                uint32_t new_ms = s_duration_candidates[j].ms;
                if (!s_duration_candidates[j].selected && new_ms > old_ms &&
                    new_ms - old_ms <= target - total && new_ms - old_ms > gain)
                {
                    swap_in = j;
                    swap_out = i;
                    gain = new_ms - old_ms;
                }
            }
        }
        if (gain != 0u)
        {
            s_duration_candidates[swap_out].selected = 0u;
            s_duration_candidates[swap_in].selected = 1u;
            total += gain;
        }
    }
    count = 0u;
    for (uint32_t i = 0u; i < candidates; ++i)
        if (s_duration_candidates[i].selected)
            tracks[count++] = s_duration_candidates[i].track;

    *out_count = count;
    *out_total_ms = total;
    return DEN_OK;
}

/* One index into the caller's hashes per possible uint16_t slot. The bridge
 * uses this workspace synchronously, including during queue and room restore. */
static uint16_t s_hash_slots[UINT16_MAX];

static void lb_hash_sift(const uint64_t *hashes, uint32_t root, uint32_t end)
{
    uint16_t slot = s_hash_slots[root];
    for (uint32_t child = 2u * root + 1u; child < end; child = 2u * root + 1u)
    {
        if (child + 1u < end &&
            hashes[s_hash_slots[child]] < hashes[s_hash_slots[child + 1u]])
            ++child;
        if (hashes[slot] >= hashes[s_hash_slots[child]])
            break;
        s_hash_slots[root] = s_hash_slots[child];
        root = child;
    }
    s_hash_slots[root] = slot;
}

static void lb_hash_sort(const uint64_t *hashes, uint32_t count)
{
    for (uint32_t i = count >> 1u; i != 0u; --i)
        lb_hash_sift(hashes, i - 1u, count);
    for (uint32_t i = count; i > 1u; --i)
    {
        uint16_t last = s_hash_slots[i - 1u];
        s_hash_slots[i - 1u] = s_hash_slots[0];
        s_hash_slots[0] = last;
        lb_hash_sift(hashes, 0u, i - 1u);
    }
}

static uint32_t lb_hash_publish(const uint64_t *hashes, uint32_t first,
                               uint32_t count, den_model_track track,
                               den_model_track *out)
{
    uint64_t hash = hashes[s_hash_slots[first]];
    do
    {
        out[s_hash_slots[first++]] = track;
    } while (first < count && hashes[s_hash_slots[first]] == hash);
    return first;
}

static den_err lb_hash_probe(den_library_bridge *b, uint64_t hash,
                             den_model_track *track)
{
    int rc = den_model_library_find_by_hash(&b->library, hash, track);
    return (rc == DEN_MODEL_LIBRARY_OK || rc == DEN_MODEL_LIBRARY_ERR_RANGE)
        ? DEN_OK : DEN_ERR_STATE;
}

/* The on-disk hash table is sorted. Read contiguous blocks and merge with
 * the sorted requests. If the file itself has duplicate hashes, the single
 * lookup's binary search determines which record wins. */
static den_err lb_hash_merge(den_library_bridge *b, const uint64_t *hashes,
                             uint32_t count, den_model_track *out)
{
    struct den_index_hash_entry entries[DEN_INDEX_HASH_BATCH];
    struct den_index_hash_entry previous = {0u, 0u};
    uint32_t request = 0u;
    uint32_t total = b->index.header.records;

    for (uint32_t base = 0u; base < total && request < count; )
    {
        uint32_t n = den_library_text_min_u32(total - base, DEN_INDEX_HASH_BATCH);
        if (den_index_hash_read(&b->index, base, entries, n) != DEN_INDEX_OK)
            return DEN_ERR_STATE;
        for (uint32_t i = 0u; i < n && request < count; ++i)
        {
            struct den_index_hash_entry entry = entries[i];
            while (request < count && hashes[s_hash_slots[request]] < entry.content_hash)
            {
                den_model_track track = DEN_MODEL_TRACK_NONE;
                uint64_t hash = hashes[s_hash_slots[request]];
                if (hash == previous.content_hash &&
                    den_model_library_reference(&b->library, previous.record,
                                                 &track) != DEN_MODEL_LIBRARY_OK)
                    return DEN_ERR_STATE;
                request = lb_hash_publish(hashes, request, count, track, out);
            }
            if (request < count && entry.content_hash == previous.content_hash &&
                entry.content_hash == hashes[s_hash_slots[request]])
            {
                den_model_track track = DEN_MODEL_TRACK_NONE;
                if (lb_hash_probe(b, entry.content_hash, &track) != DEN_OK)
                    return DEN_ERR_STATE;
                request = lb_hash_publish(hashes, request, count, track, out);
            }
            previous = entry;
        }
        base += n;
    }
    if (request < count && previous.content_hash == hashes[s_hash_slots[request]])
    {
        den_model_track track;
        if (den_model_library_reference(&b->library, previous.record, &track) !=
            DEN_MODEL_LIBRARY_OK)
            return DEN_ERR_STATE;
        (void)lb_hash_publish(hashes, request, count, track, out);
    }
    return DEN_OK;
}

/* Legacy records are in library order. Scan once and binary-search the
 * sorted requests for each record, preserving the first record on a tie. */
static den_err lb_hash_scan_records(den_library_bridge *b, const uint64_t *hashes,
                                    uint32_t count, den_model_track *out)
{
    uint32_t remaining = count;
    for (uint32_t i = 0u; i < b->index.header.records && remaining != 0u; ++i)
    {
        struct den_index_record record;
        if (den_index_record(&b->index, &b->cache, i, &record) != DEN_INDEX_OK)
            return DEN_ERR_STATE;
        uint32_t lo = 0u;
        uint32_t hi = count;
        while (lo < hi)
        {
            uint32_t mid = lo + ((hi - lo) >> 1u);
            if (hashes[s_hash_slots[mid]] < record.content_hash)
                lo = mid + 1u;
            else
                hi = mid;
        }
        if (lo < count && hashes[s_hash_slots[lo]] == record.content_hash &&
            out[s_hash_slots[lo]] == DEN_MODEL_TRACK_NONE)
        {
            den_model_track track;
            if (den_model_library_reference(&b->library, i, &track) != DEN_MODEL_LIBRARY_OK)
                return DEN_ERR_STATE;
            remaining -= lb_hash_publish(hashes, lo, count, track, out) - lo;
        }
    }
    return DEN_OK;
}

den_err den_library_bridge_resolve_hashes(den_library_bridge *bridge,
                                          const uint64_t *hashes,
                                          uint16_t count,
                                          den_model_track *out_tracks)
{
    uint32_t used = 0u;
    if (count == 0u)
        return DEN_OK;
    if (out_tracks == NULL)
        return DEN_ERR_ARGUMENT;
    for (uint16_t i = 0u; i < count; ++i)
    {
        out_tracks[i] = DEN_MODEL_TRACK_NONE;
        if (hashes != NULL && hashes[i] != 0u)
            s_hash_slots[used++] = i;
    }
    if (hashes == NULL)
        return DEN_ERR_ARGUMENT;
    if (bridge == NULL || bridge->open == 0u)
        return DEN_ERR_STATE;
    if (used == 0u)
        return DEN_OK;

    lb_hash_sort(hashes, used);
    if (den_index_has_dirs(&bridge->index) == 0)
        return lb_hash_scan_records(bridge, hashes, used, out_tracks);

    /* A sparse request is cheaper as direct probes, especially when most
     * of the supplied slots repeat the same content hash. */
    uint32_t distinct = 1u;
    for (uint32_t i = 1u; i < used; ++i)
        if (hashes[s_hash_slots[i]] != hashes[s_hash_slots[i - 1u]])
            ++distinct;
    /* Bound a full scan by the estimated number of direct index probes.
     * Sparse requests in a large library still use binary search. */
    uint32_t records = bridge->index.header.records;
    uint32_t probes = 0u;
    for (uint32_t n = records; n != 0u; n >>= 1u)
        ++probes;
    uint32_t batches = records / DEN_INDEX_HASH_BATCH + (records % DEN_INDEX_HASH_BATCH != 0u);
    if (distinct >= 64u && batches <= distinct * probes)
        return lb_hash_merge(bridge, hashes, used, out_tracks);

    den_err status = DEN_OK;
    for (uint32_t i = 0u; i < used; )
    {
        den_model_track track = DEN_MODEL_TRACK_NONE;
        if (lb_hash_probe(bridge, hashes[s_hash_slots[i]], &track) != DEN_OK)
            status = DEN_ERR_STATE;
        i = lb_hash_publish(hashes, i, used, track, out_tracks);
    }
    return status;
}

den_model_track den_library_bridge_find_by_hash(den_library_bridge *bridge,
                                                uint64_t content_hash)
{
    den_model_track trk = DEN_MODEL_TRACK_NONE;

    if ((bridge == NULL) || (bridge->open == 0u) || (content_hash == 0u))
        return DEN_MODEL_TRACK_NONE;
    (void)den_model_library_find_by_hash(&bridge->library, content_hash, &trk);
    return trk;
}

int den_library_bridge_seek_anchor(den_library_bridge *bridge,
                                   den_model_track track, unsigned int anchor,
                                   uint64_t *out_offset)
{
    uint32_t rec_num = 0u;

    if ((bridge == NULL) || (bridge->open == 0u) || (out_offset == NULL))
        return DEN_INDEX_ERR_ARGUMENT;
    if (den_model_library_number(&bridge->library, track, &rec_num)
        != DEN_MODEL_LIBRARY_OK)
    {
        return DEN_INDEX_ERR_NO_RECORD;
    }
    return den_index_seek_anchor(&bridge->index, &bridge->cache, rec_num,
                                 anchor, out_offset);
}
