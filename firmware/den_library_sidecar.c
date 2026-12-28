#include "den_library_sidecar.h"

#include "den_crc32c.h"

/* --- §9.10's covers ------------------------------------------------------
 *
 * The companion writes `/Covers/<16 lowercase hex of the record's
 * content_hash>.rgb68` and `.rgb112`, exactly 9,248 and 25,088 bytes of
 * little-endian uint16_t RGB565 (DenPodCoverWriter.swift). The hash is the low
 * eight bytes of the digest as the index stores it, so the device looks a cover
 * up from the record it is already holding and never from a second identity.
 *
 * The six 68x68 slots are the 3x2 grid §4.3 draws; one 112x112 slot is §4.4's
 * Now Playing. The bytes go straight into the cache because both machines are
 * little-endian: the file's byte order is the panel's, which is the whole reason
 * the companion writes RGB565 and not PNG.
 */

static void lb_hex16(char *out, uint64_t hash)
{
    static const char digits[] = "0123456789abcdef";
    uint32_t i;

    for (i = 0u; i < 16u; ++i)
    {
        uint32_t shift = (15u - i) * 4u;

        out[i] = digits[(hash >> shift) & 0xFu];
    }
    out[16u] = '\0';
}

static void lb_cover_path(char *out, uint32_t capacity, uint64_t hash,
                          const char *suffix)
{
    uint32_t at = 0u;
    uint32_t i;
    char hex[17];

    lb_hex16(hex, hash);
    if (capacity < 10u)
    {
        if (capacity > 0u)
            out[0] = '\0';
        return;
    }
    out[at] = '/';
    ++at;
    for (i = 0u; "Covers/"[i] != '\0'; ++i)
    {
        out[at] = "Covers/"[i];
        ++at;
    }
    for (i = 0u; (hex[i] != '\0') && (at + 1u < capacity); ++i)
    {
        out[at] = hex[i];
        ++at;
    }
    for (i = 0u; (suffix[i] != '\0') && (at + 1u < capacity); ++i)
    {
        out[at] = suffix[i];
        ++at;
    }
    out[at] = '\0';
}

/* The device path: a bound file under the mounted volume, read whole. A file
 * whose size is not exactly the tile's is refused by the caller, which compares
 * `out_size` against the capacity, so this reader does not repeat that rule. */
int den_library_sidecar_hfs_cover_read(void *context, const char *path, void *buffer,
                             size_t capacity, size_t *out_size)
{
    den_library_bridge *b = (den_library_bridge *)context;
    size_t done = 0u;

    if ((b == NULL) || (path == NULL) || (buffer == NULL) || (out_size == NULL))
        return -1;
    if (b->has_filesystem == 0u)
        return -1;
    if (den_hfs_filesystem_open_file(&b->filesystem, path, &b->cover_file)
        != DEN_HFS_OK)
        return -1;
    if (b->cover_file.size > (uint64_t)capacity)
        return -1;
    if (den_hfs_file_read(&b->cover_file, 0u, buffer,
                          (size_t)b->cover_file.size, &done)
        != DEN_HFS_OK)
        return -1;
    *out_size = done;
    return 0;
}

static int lb_read_cover(den_library_bridge *b, uint64_t hash,
                         const char *suffix, void *buffer, size_t capacity)
{
    char path[48];
    size_t size = 0u;

    if ((b == NULL) || (b->cover_read == NULL))
        return -1;
    lb_cover_path(path, (uint32_t)sizeof path, hash, suffix);
    if (b->cover_read(b->cover_context, path, buffer, capacity, &size) != 0)
        return -1;
    return (size == capacity) ? 0 : -1;
}

const char *den_library_bridge_load_liner_note(den_library_bridge *bridge,
                                              uint64_t content_hash)
{
    char path[48];
    size_t size = 0u;

    if (bridge == NULL || bridge->open == 0u || bridge->cover_read == NULL
        || content_hash == 0u)
        return NULL;
    lb_cover_path(path, (uint32_t)sizeof path, content_hash, ".txt");
    if (bridge->cover_read(bridge->cover_context, path, bridge->liner_note,
                           DEN_LIBRARY_LINER_NOTE_BYTES, &size) != 0
        || size == 0u || size > DEN_LIBRARY_LINER_NOTE_BYTES)
        return NULL;
    for (size_t i = 0u; i < size; ++i)
    {
        if (bridge->liner_note[i] == '\0')
            return NULL;
    }
    bridge->liner_note[size] = '\0';
    return bridge->liner_note;
}

#define LB_MOOD_ENTRY_BYTES 12u
#define LB_MOOD_CHUNK_ENTRIES 32u

struct lb_mood_candidate
{
    uint64_t hash;
    uint32_t distance;
};

static uint32_t lb_mood_le32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8)
        | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static int32_t lb_mood_axis(uint8_t byte)
{
    return byte < 128u ? (int32_t)byte : (int32_t)byte - 256;
}

static void lb_mood_rank(struct lb_mood_candidate *best, uint16_t *used,
                         uint64_t hash, uint32_t distance)
{
    uint16_t at = 0u;
    uint16_t end = *used;

    while (at < end && (best[at].distance < distance
           || (best[at].distance == distance && best[at].hash < hash)))
    {
        if (best[at].hash == hash)
            return;
        ++at;
    }
    if (at == DEN_LIBRARY_MOOD_TRACKS)
        return;
    /* A duplicate can re-enter only with a shorter distance. Reuse its slot
     * as the end of the shift so the queue never repeats a hash. */
    for (uint16_t i = at; i < end; ++i)
    {
        if (best[i].hash == hash)
        {
            end = i;
            break;
        }
    }
    if (end == DEN_LIBRARY_MOOD_TRACKS)
        --end;
    else if (end == *used)
        ++*used;
    while (end > at)
    {
        best[end] = best[end - 1u];
        --end;
    }
    best[at] = (struct lb_mood_candidate){hash, distance};
}

void den_library_bridge_set_mood_reader(den_library_bridge *bridge,
    den_library_sidecar_open_fn open, void *context)
{
    if (bridge != NULL)
    {
        bridge->mood_open = open;
        bridge->mood_context = context;
    }
}

uint16_t den_library_bridge_mood_tracks(den_library_bridge *bridge,
    int8_t valence, int8_t arousal, den_model_track tracks[DEN_LIBRARY_MOOD_TRACKS])
{
    static const char path[] = "/.denpod/mood-compass.bin";
    struct lb_mood_candidate best[DEN_LIBRARY_MOOD_TRACKS];
    uint64_t hashes[DEN_LIBRARY_MOOD_TRACKS];
    uint8_t bytes[LB_MOOD_CHUNK_ENTRIES * LB_MOOD_ENTRY_BYTES];
    den_library_read_fn read;
    void *context;
    uint64_t size;
    uint64_t offset = 12u;
    uint32_t remaining;
    uint32_t crc;
    uint16_t used = 0u;
    uint16_t resolved = 0u;

    if (bridge == NULL || bridge->open == 0u || tracks == NULL
        || valence < -100 || valence > 100 || arousal < -100 || arousal > 100)
        return 0u;
    if (bridge->mood_open != NULL)
    {
        if (bridge->mood_open(bridge->mood_context, path, &read, &context, &size) != 0)
            return 0u;
    }
    else
    {
        if (bridge->has_filesystem == 0u
            || den_hfs_filesystem_open_file(&bridge->filesystem, path, &bridge->aux_file)
               != DEN_HFS_OK)
            return 0u;
        read = den_hfs_index_read;
        context = &bridge->aux_file;
        size = bridge->aux_file.size;
    }
    if (size < 16u || read == NULL || read(context, 0u, bytes, 12u) != 0
        || lb_mood_le32(bytes) != 0x434d4e44u || lb_mood_le32(bytes + 4u) != 1u)
        return 0u;
    remaining = lb_mood_le32(bytes + 8u);
    if (size != 16u + (uint64_t)remaining * LB_MOOD_ENTRY_BYTES)
        return 0u;
    crc = den_crc32c(0u, bytes, 12u);

    /* Consume the entire file in fixed-size chunks. The shortlist is local
     * until every entry and the trailing CRC have been validated. */
    while (remaining != 0u)
    {
        uint32_t count = remaining < LB_MOOD_CHUNK_ENTRIES
            ? remaining : LB_MOOD_CHUNK_ENTRIES;
        uint32_t length = count * LB_MOOD_ENTRY_BYTES;

        if (read(context, offset, bytes, length) != 0)
            return 0u;
        crc = den_crc32c(crc, bytes, length);
        for (uint32_t i = 0u; i < length; i += LB_MOOD_ENTRY_BYTES)
        {
            const uint8_t *entry = bytes + i;
            int32_t v = lb_mood_axis(entry[8]);
            int32_t a = lb_mood_axis(entry[9]);
            uint64_t hash = (uint64_t)lb_mood_le32(entry)
                | ((uint64_t)lb_mood_le32(entry + 4u) << 32);
            int32_t dv = v - valence;
            int32_t da = a - arousal;

            if (v < -100 || v > 100 || a < -100 || a > 100
                || entry[10] != 0u || entry[11] != 0u)
                return 0u;
            if (hash != 0u)
                lb_mood_rank(best, &used, hash, (uint32_t)(dv * dv + da * da));
        }
        offset += length;
        remaining -= count;
    }
    if (read(context, offset, bytes, 4u) != 0 || lb_mood_le32(bytes) != crc)
        return 0u;

    for (uint16_t i = 0u; i < used; ++i)
        hashes[i] = best[i].hash;
    if (den_library_bridge_resolve_hashes(bridge, hashes, used, tracks) != DEN_OK)
        return 0u;
    for (uint16_t i = 0u; i < used; ++i)
    {
        if (tracks[i] != DEN_MODEL_TRACK_NONE)
            tracks[resolved++] = tracks[i];
    }
    return resolved;
}

/* Clear any UI pointers still referencing an evicted (or invalidated) 68x68
 * cache slot so a drawn tile never displays the wrong cover's pixels. */
static void lb_cover68_detach(den_library_bridge *b, const den_rgb565 *slot_ptr)
{
    uint32_t i;

    if ((b == NULL) || (slot_ptr == NULL))
        return;
    for (i = 0u; i < b->album_win_len; ++i)
    {
        if (b->albums[i].cover_68 == slot_ptr)
            b->albums[i].cover_68 = NULL;
    }
    for (i = 0u; i < b->playlist_count; ++i)
    {
        if (b->playlist_items[i].cover_68 == slot_ptr)
            b->playlist_items[i].cover_68 = NULL;
    }
    for (i = 0u; i < b->podcast_count; ++i)
    {
        if (b->podcasts[i].cover_68 == slot_ptr)
            b->podcasts[i].cover_68 = NULL;
    }
    for (i = 0u; i < b->audiobook_count; ++i)
    {
        if (b->audiobooks[i].cover_68 == slot_ptr)
            b->audiobooks[i].cover_68 = NULL;
    }
    if (b->album_meta.cover_68 == slot_ptr)
        b->album_meta.cover_68 = NULL;
    if (b->playlist_meta.cover_68 == slot_ptr)
        b->playlist_meta.cover_68 = NULL;
}

const den_rgb565 *den_library_sidecar_cover68(den_library_bridge *b, uint64_t hash)
{
    uint32_t i;
    uint32_t victim = 0u;
    uint32_t oldest = 0xFFFFFFFFu;

    if (b == NULL)
        return NULL;

    for (i = 0u; i < DEN_LIBRARY_COVERS_MAX; ++i)
    {
        if ((b->cover68_age[i] != 0u) && (b->cover68_hash[i] == hash))
        {
            b->cover_age_counter++;
            b->cover68_age[i] = b->cover_age_counter;
            return (b->cover68_valid[i] != 0u) ? b->cover68[i] : NULL;
        }
    }

    for (i = 0u; i < DEN_LIBRARY_COVERS_MAX; ++i)
    {
        if (b->cover68_age[i] == 0u)
        {
            victim = i;
            oldest = 0u;
            break;
        }
        if (b->cover68_age[i] < oldest)
        {
            oldest = b->cover68_age[i];
            victim = i;
        }
    }
    (void)oldest;

    lb_cover68_detach(b, b->cover68[victim]);
    b->cover_age_counter++;
    b->cover68_hash[victim] = hash;
    b->cover68_age[victim] = b->cover_age_counter;
    b->cover68_valid[victim] = 0u;
    if (lb_read_cover(b, hash, ".rgb68", b->cover68[victim],
                      DEN_LIBRARY_COVER_68_BYTES)
        == 0)
    {
        b->cover68_valid[victim] = 1u;
        return b->cover68[victim];
    }
    return NULL;
}

/* The DNS1 sidecar is optional. Refuse stale, truncated or damaged
 * records before publishing even one bin of the previous track. */
void den_library_bridge_waveform(den_library_bridge *bridge, uint64_t hash,
                                 den_ui_now_playing *np)
{
    uint8_t data[128];
    unsigned i;
    uint32_t crc;
    if (!np)
        return;
    np->waveform_complete = 0u;
    np->energy = 0u;
    np->dynamics = 0u;
    np->bpm = 0u;
    np->pulse = 0u;
    for (i = 0; i < 8u; i++)
        np->bands[i] = 0u;
    for (i = 0; i < DEN_UI_NP_LEVELS; i++)
        np->waveform[i] = 0u;
    if (lb_read_cover(bridge, hash, ".dna", data, sizeof data) != 0 ||
        data[0] != 'D' || data[1] != 'N' || data[2] != 'S' || data[3] != '1')
        return;
    for (i = 0; i < 8; i++)
        if (data[4+i] != (uint8_t)(hash >> (8*i)))
            return;
    crc = den_crc32c(0u, data, 124u);
    for (i = 0; i < 4; i++)
        if (data[124+i] != (uint8_t)(crc >> (8*i)))
            return;
    for (i = 0; i < DEN_UI_NP_LEVELS; i++)
        np->waveform[i] = data[12+i];
    for (i = 0; i < 8; ++i)
        np->bands[i] = data[86+i];
    np->energy = data[94];
    np->dynamics = data[95];
    np->bpm = data[96];
    np->pulse = data[97];
    np->waveform_complete = 1u;
}

static void lb_fmt_pct(char out[6], uint8_t pct)
{
    unsigned pos = 0u;
    unsigned v = pct;

    if (v >= 100u)
    {
        out[0] = '1';
        out[1] = '0';
        out[2] = '0';
        out[3] = '%';
        out[4] = '\0';
        return;
    }
    if (v >= 10u)
    {
        unsigned tens = 0u;
        while (v >= 10u)
        {
            v -= 10u;
            ++tens;
        }
        out[pos++] = (char)('0' + tens);
    }
    out[pos++] = (char)('0' + v);
    out[pos++] = '%';
    out[pos] = '\0';
}

/* The DNM1 sidecar (Covers/<hash>.sim, 128 bytes) is optional. Refuse wrong
 * magic, mismatched source hash, out-of-range count/percentages or bad CRC
 * before publishing any row to the UI. */
uint8_t den_library_bridge_load_similar(den_library_bridge *bridge,
                                        uint64_t content_hash)
{
    uint8_t data[128];
    uint64_t hashes[DEN_UI_SIMILAR_MAX];
    den_model_track resolved[DEN_UI_SIMILAR_MAX];
    uint8_t pcts[DEN_UI_SIMILAR_MAX];
    uint8_t count;
    uint8_t out_n = 0u;
    uint32_t crc;
    unsigned i;

    if (bridge == NULL)
        return 0u;

    bridge->similar_count = 0u;
    bridge->similar_loaded_hash = content_hash;
    if (bridge->app != NULL)
        den_ui_router_set_similar(&bridge->app->ui_router, NULL, 0u);

    if ((bridge->open == 0u) || (content_hash == 0u))
        return 0u;
    if (lb_read_cover(bridge, content_hash, ".sim", data, sizeof data) != 0)
        return 0u;
    if ((data[0] != 'D') || (data[1] != 'N') || (data[2] != 'M') || (data[3] != '1'))
        return 0u;
    for (i = 0u; i < 8u; ++i)
    {
        if (data[4u + i] != (uint8_t)(content_hash >> (8u * i)))
            return 0u;
    }
    count = data[12];
    if ((count == 0u) || (count > DEN_UI_SIMILAR_MAX))
        return 0u;
    crc = den_crc32c(0u, data, 124u);
    for (i = 0u; i < 4u; ++i)
    {
        if (data[124u + i] != (uint8_t)(crc >> (8u * i)))
            return 0u;
    }

    for (i = 0u; i < count; ++i)
    {
        uint64_t h = 0u;
        unsigned b;

        if (data[112u + i] > 100u)
            return 0u;
        for (b = 0u; b < 8u; ++b)
            h |= ((uint64_t)data[16u + (i * 8u) + b]) << (8u * b);
        hashes[i] = h;
        pcts[i] = data[112u + i];
    }

    if (den_library_bridge_resolve_hashes(bridge, hashes, count, resolved)
        != DEN_OK)
        return 0u;
    for (i = 0u; i < count; ++i)
    {
        if ((resolved[i] == DEN_MODEL_TRACK_NONE) || (hashes[i] == content_hash))
            continue;
        bridge->similar_tracks[out_n] = resolved[i];
        if (den_library_bridge_display_title(bridge, resolved[i],
                                             bridge->similar_titles[out_n],
                                             DEN_LIBRARY_TRACK_TITLE_BYTES)
                != DEN_MODEL_LIBRARY_OK
            || bridge->similar_titles[out_n][0] == '\0')
        {
            bridge->similar_titles[out_n][0] = 'U';
            bridge->similar_titles[out_n][1] = 'n';
            bridge->similar_titles[out_n][2] = 't';
            bridge->similar_titles[out_n][3] = 'i';
            bridge->similar_titles[out_n][4] = 't';
            bridge->similar_titles[out_n][5] = 'l';
            bridge->similar_titles[out_n][6] = 'e';
            bridge->similar_titles[out_n][7] = 'd';
            bridge->similar_titles[out_n][8] = '\0';
        }
        if (den_library_bridge_display_artist_name(bridge, resolved[i],
                                                   bridge->similar_artists[out_n],
                                                   DEN_LIBRARY_ARTIST_NAME_BYTES)
            != DEN_MODEL_LIBRARY_OK)
        {
            bridge->similar_artists[out_n][0] = '\0';
        }
        lb_fmt_pct(bridge->similar_pcts[out_n], pcts[i]);
        bridge->similar_items[out_n].title = bridge->similar_titles[out_n];
        bridge->similar_items[out_n].artist =
            (bridge->similar_artists[out_n][0] != '\0')
                ? bridge->similar_artists[out_n]
                : NULL;
        bridge->similar_items[out_n].match = bridge->similar_pcts[out_n];
        ++out_n;
    }

    bridge->similar_count = out_n;
    if ((bridge->app != NULL) && (out_n > 0u))
        den_ui_router_set_similar(&bridge->app->ui_router,
                                  bridge->similar_items, out_n);
    return out_n;
}

const den_model_track *den_library_bridge_similar_tracks(
    const den_library_bridge *bridge, uint8_t *out_count)
{
    if (out_count != NULL)
        *out_count = 0u;
    if ((bridge == NULL) || (bridge->similar_count == 0u))
        return NULL;
    if (out_count != NULL)
        *out_count = bridge->similar_count;
    return bridge->similar_tracks;
}

const den_rgb565 *den_library_bridge_cover_112(den_library_bridge *bridge,
                                               uint64_t content_hash)
{
    if (bridge == NULL)
        return NULL;
    if ((bridge->cover112_used != 0u)
        && (bridge->cover112_hash == content_hash))
    {
        return (bridge->cover112_valid != 0u) ? bridge->cover112 : NULL;
    }

    bridge->cover112_hash = content_hash;
    bridge->cover112_used = 1u;
    bridge->cover112_valid = 0u;
    if (lb_read_cover(bridge, content_hash, ".rgb112", bridge->cover112,
                      DEN_LIBRARY_COVER_112_BYTES)
        == 0)
    {
        bridge->cover112_valid = 1u;
        return bridge->cover112;
    }
    return NULL;
}

void den_library_bridge_set_cover_reader(den_library_bridge *bridge,
                                         den_library_cover_read_fn fn,
                                         void *context)
{
    uint32_t i;

    if (bridge == NULL)
        return;
    bridge->cover_read = fn;
    bridge->cover_context = context;
    bridge->cover_age_counter = 0u;
    bridge->cover112_hash = 0u;
    bridge->cover112_valid = 0u;
    bridge->cover112_used = 0u;
    for (i = 0u; i < DEN_LIBRARY_COVERS_MAX; ++i)
    {
        lb_cover68_detach(bridge, bridge->cover68[i]);
        bridge->cover68_hash[i] = 0u;
        bridge->cover68_valid[i] = 0u;
        bridge->cover68_age[i] = 0u;
    }
    if ((bridge->app != NULL)
        && (bridge->app->ui_router.now_playing.cover_112 == bridge->cover112))
    {
        bridge->app->ui_router.now_playing.cover_112 = NULL;
    }
}


void den_library_bridge_set_settings_reader(den_library_bridge *bridge,
                                            den_library_settings_read_fn fn,
                                            void *context)
{
    if (bridge == NULL)
        return;
    bridge->settings_read = fn;
    bridge->settings_context = context;
}

int den_library_bridge_read_settings_bin(den_library_bridge *bridge,
                                         uint8_t out[64], size_t *out_len)
{
    size_t got = 0u;

    if ((bridge == NULL) || (out == NULL) || (out_len == NULL))
        return -1;
    *out_len = 0u;
    if (bridge->settings_read != NULL)
    {
        if (bridge->settings_read(bridge->settings_context, out, 64u, &got)
            != 0)
            return -1;
        *out_len = got;
        return 0;
    }
    if (bridge->has_filesystem == 0u)
        return -1;
    if (den_hfs_filesystem_open_file(&bridge->filesystem, "/.denpod/settings.bin",
                                     &bridge->aux_file)
        != DEN_HFS_OK)
        return -1;
    if (bridge->aux_file.size != 64u)
        return -1;
    if (den_hfs_file_read(&bridge->aux_file, 0u, out, 64u, &got) != DEN_HFS_OK)
        return -1;
    *out_len = got;
    return 0;
}
