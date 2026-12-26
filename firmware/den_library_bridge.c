/* den_library_bridge.c — see den_library_bridge.h.
 *
 * The reading order is the layer order, and each step refuses before the next
 * starts: mount the volume, bind the index file, open the reader, fill the
 * cache, open the library. A refusal anywhere leaves this bridge closed, and
 * the screens are never pointed at a half-built table.
 *
 * Every integer that reaches a screen is formatted here, not by printf: this
 * image is -nostdlib and the divisors are constants, so the compiler folds them
 * into multiplies and no divide helper is pulled in. The one runtime divide
 * (a progress byte) is the shift/subtract loop below.
 */
#include "den_library_bridge.h"

#include <stddef.h>

#include "den_hfs_catalog.h"
#include "den_crc32c.h"
#include "den_prefs.h"

/* --- small text helpers --------------------------------------------------- */

/* A plain copy with a guaranteed terminator; `capacity` includes it. A string
 * longer than the buffer keeps its first `capacity - 1` bytes: these buffers
 * are display text (a playlist's title, an episode's meta), never a path, so a
 * truncated label is a label and not a different track (§9.9's rule is about
 * paths). */
static void lb_copy(char *out, uint32_t capacity, const char *text)
{
    uint32_t i = 0u;

    if ((out == NULL) || (capacity == 0u))
        return;
    if (text != NULL)
    {
        while ((i + 1u < capacity) && (text[i] != '\0'))
        {
            out[i] = text[i];
            ++i;
        }
    }
    out[i] = '\0';
}

static uint8_t lb_same(const char *a, const char *b)
{
    if ((a == NULL) || (b == NULL))
        return 0u;
    while ((*a != '\0') && (*a == *b))
    {
        ++a;
        ++b;
    }
    return (*a == *b) ? 1u : 0u;
}

static char lb_lower(char c)
{
    if ((c >= 'A') && (c <= 'Z'))
        return (char)(c - 'A' + 'a');
    return c;
}

/* A case-insensitive prefix. The prefixes this file asks about are ASCII, so
 * folding ASCII is the whole rule. */
static uint8_t lb_prefix(const char *text, const char *prefix)
{
    while (*prefix != '\0')
    {
        if (lb_lower(*text) != *prefix)
            return 0u;
        ++text;
        ++prefix;
    }
    return 1u;
}

/* value in decimal, then `suffix`. Returns nothing; the buffer is always
 * terminated. The divisor is the constant ten (§1.2). */
static void lb_count_text(char *out, uint32_t capacity, uint32_t value,
                          const char *suffix)
{
    const int singular = value == 1u;
    char digits[10];
    uint32_t count = 0u;
    uint32_t i;
    uint32_t at = 0u;

    if ((out == NULL) || (capacity == 0u))
        return;
    do
    {
        digits[count] = (char)('0' + (char)(value % 10u));
        ++count;
        value /= 10u;
    } while ((value != 0u) && (count < (uint32_t)sizeof digits));

    for (i = count; (i > 0u) && (at + 1u < capacity); ++at)
    {
        --i;
        out[at] = digits[i];
    }
    if (suffix != NULL)
    {
        for (i = 0u; (suffix[i] != '\0') && (at + 1u < capacity); ++i)
        {
            if (singular && suffix[i] == 's' && !suffix[i+1u])
                break;
            out[at] = suffix[i];
            ++at;
        }
    }
    out[at] = '\0';
}

/* "m:ss" from milliseconds. `/ 60000` and `% 60` are constant divisors: the
 * compiler emits multiplies, which is why §1.2's no-divide rule survives. */
static void lb_duration_text(char *out, uint32_t capacity, uint32_t ms)
{
    uint32_t minutes = ms / 60000u;
    uint32_t seconds = (ms / 1000u) % 60u;
    char digits[10];
    uint32_t count = 0u;
    uint32_t at = 0u;
    uint32_t i;

    if ((out == NULL) || (capacity == 0u))
        return;
    do
    {
        digits[count] = (char)('0' + (char)(minutes % 10u));
        ++count;
        minutes /= 10u;
    } while ((minutes != 0u) && (count < (uint32_t)sizeof digits));
    for (i = count; (i > 0u) && (at + 1u < capacity); ++at)
    {
        --i;
        out[at] = digits[i];
    }
    if (at + 3u < capacity)
    {
        out[at] = ':';
        out[at + 1u] = (char)('0' + (char)(seconds / 10u));
        out[at + 2u] = (char)('0' + (char)(seconds % 10u));
        at += 3u;
    }
    out[at] = '\0';
}

/* The divide the image does not have: a progress byte is elapsed * 255 /
 * duration and the divisor is a spoken group's total length, so `/` would be
 * __aeabi_uidiv or __aeabi_uldivmod under -nostdlib (§1.2). A 64-bit
 * shift-by-one loop handles multi-hour audiobooks and emits no libgcc shift
 * or divide helper; lb_spoken_total_add's cap keeps both operands safe. */
static uint32_t lb_udiv64(uint64_t numerator, uint64_t denominator)
{
    uint64_t quotient = 0u;
    uint64_t remainder = 0u;
    uint32_t i;

    if (denominator == 0u)
        return 0u;
    for (i = 0u; i < 64u; ++i)
    {
        remainder = (remainder << 1) | (numerator >> 63);
        numerator <<= 1;
        quotient <<= 1;
        if (remainder >= (uint64_t)denominator)
        {
            remainder -= (uint64_t)denominator;
            quotient |= 1u;
        }
    }
    return (quotient > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)quotient;
}

static uint8_t lb_progress_255(uint64_t elapsed_ms, uint64_t duration_ms)
{
    uint32_t progress;

    if (duration_ms == 0u)
        return 0u;
    if (elapsed_ms >= duration_ms)
        return 255u;
    progress = lb_udiv64(elapsed_ms * 255u, duration_ms);
    return (progress > 255u) ? 255u : (uint8_t)progress;
}

/* Spoken totals are accumulated in 64 bits. Cap them at UINT64_MAX / 255 so
 * the progress numerator cannot overflow and lb_udiv64's remainder can always
 * shift left safely; real groups are many orders of magnitude below this cap. */
static uint64_t lb_spoken_total_add(uint64_t total, uint32_t value)
{
    const uint64_t cap = UINT64_MAX / 255u;

    if (total >= cap || (uint64_t)value > cap - total)
        return cap;
    return total + (uint64_t)value;
}

static uint32_t lb_min_u32(uint32_t a, uint32_t b)
{
    return (a < b) ? a : b;
}

/* The window base that keeps `selected` and the whole visible page
 * (`page` rows starting at the first visible index, the last page partial
 * at the collection's end) resident: the current base when all of them
 * already are, else a refill anchored at the first visible row (or at the
 * selection when the first row cannot cover it). Checking the selection
 * and the first row alone leaves the page's last tile outside when the
 * window ends inside the page. One refill fills at most
 * DEN_LIBRARY_WINDOW rows, so a service pass stays inside the frame
 * budget. `page` 1 keeps a caller's previous first-row-only check. */
static uint32_t lb_window_anchor(uint32_t selected, uint32_t first,
                                 uint32_t page, uint32_t cur_base,
                                 uint32_t cur_len, uint32_t total)
{
    uint32_t anchor;
    uint32_t last;

    if (total == 0u)
        return 0u;
    if (selected >= total)
        selected = total - 1u;
    if (first >= total)
        first = selected;
    if (page == 0u)
        page = 1u;
    last = first + page - 1u;
    if (last >= total)
        last = total - 1u;
    if ((cur_len != 0u) && (selected >= cur_base)
        && (selected < cur_base + cur_len) && (first >= cur_base)
        && (last < cur_base + cur_len))
        return cur_base;
    anchor = first;
    if ((selected < anchor) || (selected >= anchor + DEN_LIBRARY_WINDOW))
        anchor = selected;
    return anchor;
}

/* --- display text ----------------------------------------------------------
 *
 * The strict accessors refuse a buffer that is too small, which is right
 * for a path (a truncated path names another file) and wrong for a label
 * a screen must draw anyway. These helpers resolve the track's record to
 * its text offset, measure the string (bounded by the caller's capacity:
 * past it the exact length no longer matters, only that it does not fit),
 * and read through den_model_library_text_display, which truncates
 * without splitting a codepoint. */
enum lb_text_which
{
    LB_TEXT_TITLE = 0,
    LB_TEXT_ARTIST = 1,
    LB_TEXT_ALBUM = 2
};

static int lb_display_text(den_library_bridge *b, den_model_track track,
                           enum lb_text_which which, char *out,
                           uint32_t capacity)
{
    struct den_index_record record;
    uint32_t number = 0u;
    uint32_t offset = 0u;
    size_t length;
    int rc;

    if ((b == NULL) || (out == NULL) || (capacity == 0u))
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    rc = den_model_library_number(&b->library, track, &number);
    if (rc != DEN_MODEL_LIBRARY_OK)
        return rc;
    rc = den_index_record(&b->index, &b->cache, number, &record);
    if (rc != DEN_INDEX_OK)
        return DEN_MODEL_LIBRARY_ERR_INDEX_READ;
    offset = (which == LB_TEXT_TITLE) ? record.title_offset
             : ((which == LB_TEXT_ARTIST) ? record.artist_offset
                                          : record.album_offset);
    if ((uint64_t)offset >= b->index.header.text_bytes)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    if (capacity == 1u)
        return den_model_library_text_display(&b->library, offset, 0u, out,
                                              capacity);

    rc = den_index_text_length(&b->index, &b->cache, offset, capacity, &length);
    if (rc == DEN_INDEX_ERR_BUFFER &&
        b->index.header.text_bytes - offset > capacity)
        length = capacity;
    else if (rc != DEN_INDEX_OK)
        return rc == DEN_INDEX_ERR_IO ? DEN_MODEL_LIBRARY_ERR_INDEX_READ
                                      : DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    return den_model_library_text_display(&b->library, offset, (uint32_t)length,
                                          out, capacity);
}

int den_library_bridge_display_title(den_library_bridge *bridge,
                                     den_model_track track, char *out,
                                     uint32_t capacity)
{
    return lb_display_text(bridge, track, LB_TEXT_TITLE, out, capacity);
}

int den_library_bridge_display_artist_name(den_library_bridge *bridge,
                                           den_model_track track, char *out,
                                           uint32_t capacity)
{
    return lb_display_text(bridge, track, LB_TEXT_ARTIST, out, capacity);
}

int den_library_bridge_display_album_name(den_library_bridge *bridge,
                                          den_model_track track, char *out,
                                          uint32_t capacity)
{
    return lb_display_text(bridge, track, LB_TEXT_ALBUM, out, capacity);
}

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
static int lb_hfs_cover_read(void *context, const char *path, void *buffer,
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

static const den_rgb565 *lb_cover68(den_library_bridge *b, uint64_t hash)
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

    (void)den_library_bridge_resolve_hashes(bridge, hashes, count, resolved);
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

/* --- the screen tables ---------------------------------------------------- */

static void lb_bind_screens(den_library_bridge *b)
{
    den_app *app = b->app;

    if (app == NULL)
        return;

    den_ui_albums_init(&app->albums, b->albums, b->album_count);
    app->albums.count_text = b->album_count_text;
    app->albums.items_base = b->album_win_base;
    app->albums.items_window = b->album_win_len;
    den_ui_artists_init(&app->artists, b->artists, b->artist_count);
    app->artists.count_text = b->artist_count_text;
    app->artists.items_base = b->artist_win_base;
    app->artists.items_window = b->artist_win_len;

    /* §4.3's three collection screens, bound the same way: the router's
     * pointers are the program's own structs, set once in app_enter_loop, and
     * this only fills the tables behind them. */
    den_ui_playlists_init(&app->playlists, b->playlist_items, b->playlist_count);
    app->playlists.count_text = b->playlist_count_text;
    den_ui_podcasts_init(&app->podcasts, b->podcasts, b->podcast_count);
    app->podcasts.count_text = b->podcast_count_text;
    den_ui_audiobooks_init(&app->audiobooks, b->audiobooks, b->audiobook_count);
    app->audiobooks.count_text = b->audiobook_count_text;
}

/* Fill the album window at `base` (at most DEN_LIBRARY_WINDOW rows) from
 * den_model_library_album_at. `album_count` is the whole total, set by the
 * caller; the screen's count is that total and its base/window say which
 * slice `albums[]` currently holds. */
static void lb_fill_album_window(den_library_bridge *b, uint32_t base)
{
    uint32_t total = b->album_count;
    uint32_t len;
    uint32_t i;

    if (total == 0u)
    {
        b->album_win_base = 0u;
        b->album_win_len = 0u;
        return;
    }
    if (base >= total)
        base = total - 1u;
    len = lb_min_u32(DEN_LIBRARY_WINDOW, total - base);
    for (i = 0u; i < len; ++i)
    {
        struct den_model_library_entry *entry = &b->album_entries[i];
        struct den_model_library_track_info info;
        uint32_t global = base + i;

        lb_copy(b->album_titles[i], DEN_LIBRARY_ALBUM_TITLE_BYTES, "Untitled");
        lb_copy(b->album_artists[i], DEN_LIBRARY_ALBUM_ARTIST_BYTES, "Unknown");
        b->album_cover_hash[i] = 0u;
        if (den_model_library_album_at(&b->library, global, entry)
            == DEN_MODEL_LIBRARY_OK)
        {
            if (den_library_bridge_display_album_name(
                    b, entry->track, b->album_titles[i],
                    DEN_LIBRARY_ALBUM_TITLE_BYTES)
                != DEN_MODEL_LIBRARY_OK)
            {
                lb_copy(b->album_titles[i], DEN_LIBRARY_ALBUM_TITLE_BYTES,
                        "Untitled");
            }
            if (den_library_bridge_display_artist_name(
                    b, entry->track, b->album_artists[i],
                    DEN_LIBRARY_ALBUM_ARTIST_BYTES)
                != DEN_MODEL_LIBRARY_OK)
            {
                lb_copy(b->album_artists[i], DEN_LIBRARY_ALBUM_ARTIST_BYTES,
                        "Unknown");
            }
            /* §9.10 names a cover by the record's hash; the album's first
             * record speaks for the album. */
            if (den_model_library_track(&b->library, entry->track, &info)
                == DEN_MODEL_LIBRARY_OK)
            {
                b->album_cover_hash[i] = info.content_hash;
            }
        }
        b->albums[i].title = b->album_titles[i];
        b->albums[i].artist = b->album_artists[i];
        b->albums[i].cover_68 = NULL;
        b->albums[i].cover_kind = (uint8_t)(global % 6u);
    }
    b->album_win_base = base;
    b->album_win_len = len;
    if (b->app != NULL)
    {
        den_ui_albums_invalidate_titles(&b->app->albums);
        b->app->albums.items = b->albums;
        b->app->albums.count = total;
        b->app->albums.items_base = base;
        b->app->albums.items_window = len;
    }
}

static void lb_build_albums(den_library_bridge *b)
{
    b->album_count = b->library.counts.albums;
    lb_fill_album_window(b, 0u);
    lb_count_text(b->album_count_text, (uint32_t)sizeof b->album_count_text,
                  b->album_count, NULL);
}

/* Fill the artist window at `base` from den_model_library_artist_at;
 * `artist_count` is the whole total. */
static void lb_fill_artist_window(den_library_bridge *b, uint32_t base)
{
    uint32_t total = b->artist_count;
    uint32_t len;
    uint32_t i;

    if (total == 0u)
    {
        b->artist_win_base = 0u;
        b->artist_win_len = 0u;
        return;
    }
    if (base >= total)
        base = total - 1u;
    len = lb_min_u32(DEN_LIBRARY_WINDOW, total - base);
    for (i = 0u; i < len; ++i)
    {
        struct den_model_library_entry *entry = &b->artist_entries[i];
        uint32_t global = base + i;

        lb_copy(b->artist_names[i], DEN_LIBRARY_ARTIST_NAME_BYTES, "Unknown");
        lb_copy(b->artist_metas[i], DEN_LIBRARY_ARTIST_META_BYTES, "");
        if (den_model_library_artist_at(&b->library, global, entry)
            == DEN_MODEL_LIBRARY_OK)
        {
            if (den_library_bridge_display_artist_name(
                    b, entry->track, b->artist_names[i],
                    DEN_LIBRARY_ARTIST_NAME_BYTES)
                != DEN_MODEL_LIBRARY_OK)
            {
                lb_copy(b->artist_names[i], DEN_LIBRARY_ARTIST_NAME_BYTES,
                        "Unknown");
            }
            lb_count_text(b->artist_metas[i],
                          (uint32_t)sizeof b->artist_metas[i], entry->tracks,
                          " tracks");
        }
        b->artists[i].name = b->artist_names[i];
        b->artists[i].meta = b->artist_metas[i];
        b->artists[i].monogram = NULL;
    }
    b->artist_win_base = base;
    b->artist_win_len = len;
    if (b->app != NULL)
    {
        b->app->artists.items = b->artists;
        b->app->artists.count = total;
        b->app->artists.items_base = base;
        b->app->artists.items_window = len;
    }
}

static void lb_build_artists(den_library_bridge *b)
{
    b->artist_count = b->library.counts.artists;
    lb_fill_artist_window(b, 0u);
    lb_count_text(b->artist_count_text,
                  (uint32_t)sizeof b->artist_count_text, b->artist_count,
                  NULL);
}

/* --- podcasts and audiobooks --------------------------------------------- */

/* 1 for `Podcasts/`, 2 for `Audiobooks/`, 0 for anything else. The leading
 * slash is optional because an index path and an m3u line need not agree about
 * it, and the prefix is folded to lower case because a Mac volume preserves
 * the case a person typed. */
static uint8_t lb_spoken_kind(const char *path)
{
    if (path == NULL)
        return 0u;
    if (path[0] == '/')
        ++path;
    if (lb_prefix(path, "podcasts/"))
        return 1u;
    if (lb_prefix(path, "audiobooks/"))
        return 2u;
    return 0u;
}

static den_library_spoken_group *lb_group_at(den_library_bridge *b,
                                             uint8_t kind, uint32_t index)
{
    return (kind == 1u) ? &b->podcast_groups[index]
                        : &b->audiobook_groups[index];
}

static uint32_t *lb_group_count_ptr(den_library_bridge *b, uint8_t kind)
{
    return (kind == 1u) ? &b->podcast_count : &b->audiobook_count;
}

static void lb_spoken_key_meta(const char *text, uint32_t *out_len,
                               uint32_t *out_hash)
{
    uint32_t len = 0u;
    uint32_t hash = 0x811C9DC5u;

    if (text != NULL)
    {
        while (text[len] != '\0')
        {
            hash ^= (uint32_t)(uint8_t)text[len];
            hash *= 0x01000193u;
            ++len;
        }
    }
    *out_len = len;
    *out_hash = hash;
}

static uint8_t lb_spoken_key_matches(const den_library_spoken_group *group,
                                     const char *text, uint32_t len,
                                     uint32_t hash)
{
    uint32_t i;

    if ((group->key_len != len) || (group->key_hash != hash))
        return 0u;
    for (i = 0u; (i + 1u < DEN_LIBRARY_SPOKEN_KEY_BYTES) && (text[i] != '\0');
         ++i)
    {
        if (group->key[i] != text[i])
            return 0u;
    }
    return (i == len) ? ((group->key[i] == '\0') ? 1u : 0u) : 1u;
}

/* Keep every group's refs contiguous when a track is inserted before another
 * group's run. The pool is shared by podcasts and audiobooks, so both kinds
 * must have their offsets and pointers moved together. */
static void lb_spoken_refs_after_insert(den_library_bridge *b,
                                        den_library_spoken_group *inserted,
                                        uint32_t insert_at)
{
    uint8_t kind;

    for (kind = 1u; kind <= 2u; ++kind)
    {
        uint32_t *count = lb_group_count_ptr(b, kind);
        uint32_t i;

        for (i = 0u; i < *count; ++i)
        {
            den_library_spoken_group *other = lb_group_at(b, kind, i);

            if ((other != inserted) && (other->count != 0u)
                && (other->pool_offset >= insert_at))
            {
                other->pool_offset++;
                other->refs = &b->spoken_track_pool[other->pool_offset];
            }
        }
    }
}

static den_err lb_add_spoken_group(den_library_bridge *b, uint8_t kind,
                                   const den_library_spoken_source *source)
{
    den_library_spoken_group *group;
    uint32_t *count;
    uint32_t i;
    uint32_t insert_at;
    uint32_t move;
    uint32_t key_len = 0u;
    uint32_t key_hash = 0u;
    uint32_t limit = (kind == 1u) ? DEN_LIBRARY_PODCASTS_MAX
                                  : DEN_LIBRARY_AUDIOBOOKS_MAX;

    lb_spoken_key_meta(source->album, &key_len, &key_hash);
    count = lb_group_count_ptr(b, kind);
    for (i = 0u; i < *count; ++i)
    {
        if (lb_spoken_key_matches(lb_group_at(b, kind, i), source->album,
                                  key_len, key_hash)
            != 0u)
            break;
    }

    if (i >= *count)
    {
        if (*count >= limit)
            return DEN_ERR_FULL;
        group = lb_group_at(b, kind, *count);
        group->refs = NULL;
        group->count = 0u;
        group->total = 0u;
        group->pool_offset = 0u;
        group->unplayed = 0u;
        group->cover_hash = source->content_hash;
        lb_copy(group->key, DEN_LIBRARY_SPOKEN_KEY_BYTES, source->album);
        group->key_len = key_len;
        group->key_hash = key_hash;
        if (kind == 1u)
        {
            lb_copy(b->podcast_titles[*count], DEN_LIBRARY_ALBUM_TITLE_BYTES,
                    source->album);
            b->podcasts[*count].title = b->podcast_titles[*count];
            b->podcasts[*count].meta = b->podcast_metas[*count];
            b->podcasts[*count].cover_68 = NULL;
            b->podcasts[*count].cover_kind = (uint8_t)(*count % 6u);
            b->podcasts[*count].has_unplayed = 0u;
        }
        else
        {
            lb_copy(b->audiobook_titles[*count], DEN_LIBRARY_ALBUM_TITLE_BYTES,
                    source->album);
            b->audiobooks[*count].title = b->audiobook_titles[*count];
            b->audiobooks[*count].author = b->audiobook_authors[*count];
            b->audiobooks[*count].cover_68 = NULL;
            b->audiobooks[*count].cover_kind = (uint8_t)(*count % 6u);
            b->audiobooks[*count].progress_255 = 0u;
            b->audiobook_authors[*count][0] = '\0';
            (void)den_library_bridge_display_artist_name(b, source->track,
                                                b->audiobook_authors[*count],
                                                DEN_LIBRARY_ARTIST_META_BYTES);
        }
        (*count)++;
    }

    group = lb_group_at(b, kind, i);
    group->total++;
    if (b->spoken_pool_used < DEN_LIBRARY_SPOKEN_TRACK_POOL)
    {
        if (group->count == 0u)
        {
            group->pool_offset = b->spoken_pool_used;
        }
        insert_at = group->pool_offset + group->count;
        for (move = b->spoken_pool_used; move > insert_at; --move)
        {
            b->spoken_track_pool[move] = b->spoken_track_pool[move - 1u];
        }
        b->spoken_track_pool[insert_at] = source->track;
        b->spoken_pool_used++;
        group->count++;
        group->refs = &b->spoken_track_pool[group->pool_offset];
        lb_spoken_refs_after_insert(b, group, insert_at);
    }
    return DEN_OK;
}

/* A show or book was added, so the screen's table is longer than it was; the
 * screen is rebound the way the playlists' is. During the index walk this is
 * the same bind the end of lb_build does again, and it costs one table init. */
static void lb_spoken_rebind(den_library_bridge *b, uint8_t kind)
{
    if (kind == 1u)
    {
        lb_count_text(b->podcast_count_text,
                      (uint32_t)sizeof b->podcast_count_text, b->podcast_count,
                      NULL);
        if (b->app != NULL)
        {
            den_ui_podcasts_init(&b->app->podcasts, b->podcasts,
                                 b->podcast_count);
            b->app->podcasts.count_text = b->podcast_count_text;
        }
    }
    else
    {
        lb_count_text(b->audiobook_count_text,
                      (uint32_t)sizeof b->audiobook_count_text,
                      b->audiobook_count, NULL);
        if (b->app != NULL)
        {
            den_ui_audiobooks_init(&b->app->audiobooks, b->audiobooks,
                                   b->audiobook_count);
            b->app->audiobooks.count_text = b->audiobook_count_text;
        }
    }
}

den_err den_library_bridge_add_spoken(den_library_bridge *bridge,
                                      const den_library_spoken_source *source)
{
    uint8_t kind;
    den_err err;

    if ((bridge == NULL) || (source == NULL) || (source->album == NULL)
        || (source->album[0] == '\0') || (source->track == DEN_MODEL_TRACK_NONE))
    {
        return DEN_ERR_ARGUMENT;
    }
    kind = lb_spoken_kind(source->path);
    if (kind == 0u)
        return DEN_ERR_UNSUPPORTED;

    err = lb_add_spoken_group(bridge, kind, source);
    if (err != DEN_OK)
        return err;

    lb_spoken_rebind(bridge, kind);
    return DEN_OK;
}

/* Lexicographical prefix comparison matching `DenPodIndexWriter` `pathSort`
 * (ASCII case-folded without stripping a leading '/'). Returns 0 while `path`
 * begins with lowercase `prefix`, < 0 before, > 0 after. */
static int lb_raw_lower_cmp_prefix(const char *path, const char *prefix)
{
    size_t i = 0u;

    while (prefix[i] != '\0')
    {
        unsigned char a = (unsigned char)lb_lower(path[i]);
        unsigned char b = (unsigned char)prefix[i];

        if (a != b)
            return (a < b) ? -1 : 1;
        ++i;
    }
    return 0;
}

/* First position in ORDER_PATH where `DEN_INDEX_FLAG_UNSORTED` is set, or
 * `total` if every track is sorted. Both segments are internally sorted by
 * pathSort. Returns 0 on success and -1 on a read refusal. */
static int lb_find_unsorted_start(den_library_bridge *b, uint32_t total,
                                  uint32_t *out_sorted_end)
{
    uint32_t lo = 0u;
    uint32_t hi = total;

    while (lo < hi)
    {
        uint32_t mid = lo + ((hi - lo) >> 1);
        den_model_track track = DEN_MODEL_TRACK_NONE;
        struct den_model_library_track_info info;

        if (den_model_library_order_track(&b->library,
                                          DEN_MODEL_LIBRARY_ORDER_PATH, mid,
                                          &track)
            != DEN_MODEL_LIBRARY_OK)
            return -1;
        if (den_model_library_track(&b->library, track, &info)
            != DEN_MODEL_LIBRARY_OK)
            return -1;
        if ((info.flags & DEN_INDEX_FLAG_UNSORTED) != 0u)
            hi = mid;
        else
            lo = mid + 1u;
    }
    *out_sorted_end = lo;
    return 0;
}

/* Compare the path at `position` in ORDER_PATH against lowercase `prefix`.
 * Returns 0 with a real comparison in `*out_cmp`, 1 when an over-long path
 * must be skipped, or -1 on any other read refusal. A skipped comparison has
 * no ordering information and must never be turned into a binary-search
 * direction. */
static int lb_path_cmp_prefix_at(den_library_bridge *b, uint32_t position,
                                 const char *prefix, int *out_cmp)
{
    den_model_track track = DEN_MODEL_TRACK_NONE;
    char path[512];
    int rc;

    if (den_model_library_order_track(&b->library, DEN_MODEL_LIBRARY_ORDER_PATH,
                                      position, &track)
        != DEN_MODEL_LIBRARY_OK)
        return -1;
    rc = den_model_library_path(&b->library, track, path, sizeof path);
    if (rc == DEN_MODEL_LIBRARY_ERR_BUFFER)
        return 1;
    if (rc != DEN_MODEL_LIBRARY_OK)
        return -1;
    *out_cmp = lb_raw_lower_cmp_prefix(path, prefix);
    return 0;
}

/* Try to register ORDER_PATH[`position`] as a spoken track. When `prefix` is
 * non-NULL, `*out_prefix_matches` receives 0 when the run has ended; when NULL,
 * `lb_spoken_kind` filters the path. Returns 0 on read stop, 1 otherwise. */
static int lb_try_add_spoken_at(den_library_bridge *b, uint32_t position,
                                const char *prefix, uint8_t *out_prefix_matches)
{
    den_model_track track = DEN_MODEL_TRACK_NONE;
    struct den_model_library_track_info info;
    den_library_spoken_source source;
    char path[512];
    char album[DEN_LIBRARY_SPOKEN_KEY_BYTES];

    if (out_prefix_matches != NULL)
        *out_prefix_matches = 1u;

    if (den_model_library_order_track(&b->library, DEN_MODEL_LIBRARY_ORDER_PATH,
                                      position, &track)
        != DEN_MODEL_LIBRARY_OK)
        return 0;
    if (den_model_library_path(&b->library, track, path, sizeof path)
        != DEN_MODEL_LIBRARY_OK)
        return 1;
    if (prefix != NULL)
    {
        if (lb_raw_lower_cmp_prefix(path, prefix) != 0)
        {
            if (out_prefix_matches != NULL)
                *out_prefix_matches = 0u;
            return 0;
        }
    }
    else if (lb_spoken_kind(path) == 0u)
    {
        return 1;
    }
    if (den_model_library_track(&b->library, track, &info)
        != DEN_MODEL_LIBRARY_OK)
        return 1;

    album[0] = '\0';
    (void)den_library_bridge_display_album_name(b, track, album, sizeof album);
    if (album[0] == '\0')
        lb_copy(album, sizeof album, "Unknown show");

    source.track = track;
    source.content_hash = info.content_hash;
    source.path = path;
    source.album = album;
    (void)den_library_bridge_add_spoken(b, &source);
    return 1;
}

/* Binary-search [seg_lo, seg_hi) in ORDER_PATH for `prefix`, then walk only
 * the matching contiguous run and register every spoken track in it. */
static void lb_scan_spoken_prefix(den_library_bridge *b, uint32_t seg_lo,
                                  uint32_t seg_hi, const char *prefix)
{
    uint32_t lo = seg_lo;
    uint32_t hi = seg_hi;
    uint32_t pos;
    uint8_t linear = 0u;

    while (lo < hi)
    {
        uint32_t mid = lo + ((hi - lo) >> 1);
        int cmp = 0;
        int rc = lb_path_cmp_prefix_at(b, mid, prefix, &cmp);

        if (rc < 0)
            return;
        if (rc > 0)
        {
            /* The documented policy skips an over-long path, but its ordering
             * is unknown. Walk the segment instead of guessing a direction;
             * lb_try_add_spoken_at applies the same strict-path refusal. */
            linear = 1u;
            lo = seg_lo;
            break;
        }
        if (cmp < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }

    for (pos = lo; pos < seg_hi; ++pos)
    {
        uint8_t matches = 0u;
        int rc = lb_try_add_spoken_at(b, pos, prefix, &matches);

        if (rc == 0)
        {
            /* In the fallback a non-match is not the end of the run: matches
             * can occur anywhere in the segment. A read stop still ends it. */
            if ((linear != 0u) && (matches == 0u))
                continue;
            break;
        }
        if ((linear == 0u) && (matches == 0u))
            break;
    }
}

/* Discover spoken tracks (`Podcasts/` and `Audiobooks/`) without scanning the
 * full library on large collections: binary-search the sorted and unsorted
 * halves of ORDER_PATH for each spoken prefix. Small libraries (<= 64) keep a
 * direct linear walk so tiny synthetic fixtures of any order still work. */
static void lb_build_spoken(den_library_bridge *b)
{
    uint32_t total = b->library.counts.tracks;

    b->podcast_count = 0u;
    b->audiobook_count = 0u;
    b->spoken_pool_used = 0u;

    if (total <= 64u)
    {
        uint32_t position;

        for (position = 0u; position < total; ++position)
        {
            if (lb_try_add_spoken_at(b, position, NULL, NULL) == 0)
                break;
        }
    }
    else
    {
        uint32_t sorted_end = b->sorted_end;
        static const char *const prefixes[4] = {
            "/audiobooks/", "/podcasts/", "audiobooks/", "podcasts/"
        };
        uint32_t p;

        if (b->sorted_end_valid != 0u)
        {
            for (p = 0u; p < 4u; ++p)
                lb_scan_spoken_prefix(b, 0u, sorted_end, prefixes[p]);
            if (sorted_end < total)
            {
                for (p = 0u; p < 4u; ++p)
                    lb_scan_spoken_prefix(b, sorted_end, total, prefixes[p]);
            }
        }
    }

    lb_count_text(b->podcast_count_text,
                  (uint32_t)sizeof b->podcast_count_text, b->podcast_count,
                  NULL);
    lb_count_text(b->audiobook_count_text,
                  (uint32_t)sizeof b->audiobook_count_text, b->audiobook_count,
                  NULL);
}

/* The progress of one show or book: the sum of its chapters' durations and the
 * sum of the positions the store remembers for them. Both are milliseconds, so
 * the bar is the one divide the image has (lb_udiv). A store that is absent or
 * has no record for a chapter counts as position 0, which is "unplayed". */
/* One chunked scan of a group's stored tracks: 64-bit duration and resumed-
 * position totals (one bulk resume load per DEN_LIBRARY_WINDOW chunk), and
 * the unplayed count over the stored rows. A store absence or a stale track
 * counts as position 0, which is "unplayed" — the have_info gate is FW-03's,
 * kept. */
static void lb_spoken_scan(den_library_bridge *b, uint8_t kind, uint32_t index,
                           uint64_t *out_duration, uint64_t *out_elapsed)
{
    den_library_spoken_group *group = lb_group_at(b, kind, index);
    uint64_t duration_total = 0u;
    uint64_t elapsed_total = 0u;
    uint32_t base = 0u;

    group->unplayed = 0u;
    while (base < group->count)
    {
        uint64_t hashes[DEN_LIBRARY_WINDOW];
        uint32_t resumed[DEN_LIBRARY_WINDOW];
        uint8_t found[DEN_LIBRARY_WINDOW];
        uint8_t have_info[DEN_LIBRARY_WINDOW];
        uint32_t n = lb_min_u32(DEN_LIBRARY_WINDOW, group->count - base);
        uint32_t i;

        for (i = 0u; i < n; ++i)
        {
            struct den_model_library_track_info info;

            hashes[i] = 0u;
            resumed[i] = 0u;
            found[i] = 0u;
            have_info[i] = 0u;
            if (den_library_bridge_track_info(b, group->refs[base + i], &info)
                != 0)
                continue;
            duration_total = lb_spoken_total_add(duration_total,
                                                 info.duration_ms);
            hashes[i] = info.content_hash;
            have_info[i] = 1u;
        }
        if ((b->app != NULL) && (b->app->prefs != NULL) && (n > 0u))
        {
            (void)den_prefs_load_resumes(b->app->prefs, hashes, n, resumed,
                                         found);
        }
        for (i = 0u; i < n; ++i)
        {
            uint32_t elapsed =
                ((have_info[i] != 0u) && (found[i] != 0u)) ? resumed[i] : 0u;

            elapsed_total = lb_spoken_total_add(elapsed_total, elapsed);
            if (elapsed == 0u)
                ++group->unplayed;
        }
        base += n;
    }
    *out_duration = duration_total;
    *out_elapsed = elapsed_total;
}

static void lb_spoken_progress(den_library_bridge *b, uint8_t kind,
                               uint32_t index)
{
    den_library_spoken_group *group = lb_group_at(b, kind, index);
    uint64_t duration_total = 0u;
    uint64_t elapsed_total = 0u;

    lb_spoken_scan(b, kind, index, &duration_total, &elapsed_total);
    if (kind == 1u)
    {
        b->podcasts[index].has_unplayed = (group->unplayed != 0u) ? 1u : 0u;
        lb_count_text(b->podcast_metas[index],
                      (uint32_t)sizeof b->podcast_metas[index], group->total,
                      " episodes");
        b->podcasts[index].meta = b->podcast_metas[index];
    }
    else
    {
        b->audiobooks[index].progress_255 =
            lb_progress_255(elapsed_total, duration_total);
    }
}

/* --- playlists ------------------------------------------------------------ */

/* A `.m3u` or `.m3u8`, case-insensitively: a Mac writes the extension the
 * person typed. */
static uint8_t lb_ends_with(const char *text, const char *suffix)
{
    size_t length = 0u;
    size_t tail = 0u;
    size_t i;

    if ((text == NULL) || (suffix == NULL))
        return 0u;
    while (text[length] != '\0')
        ++length;
    while (suffix[tail] != '\0')
        ++tail;
    if (tail > length)
        return 0u;
    for (i = 0u; i < tail; ++i)
    {
        if (lb_lower(text[length - tail + i]) != lb_lower(suffix[i]))
            return 0u;
    }
    return 1u;
}

static uint8_t lb_is_m3u_name(const char *name)
{
    return (lb_ends_with(name, ".m3u") || lb_ends_with(name, ".m3u8")) ? 1u
                                                                      : 0u;
}

/* A file's name without its extension: the playlist's title, as §4.3's tile
 * shows it. The last dot wins, and a name with no dot is the whole name. */
static void lb_strip_extension(char *out, uint32_t capacity, const char *name)
{
    uint32_t end = 0u;
    uint32_t dot = 0u;
    uint32_t i;

    if ((out == NULL) || (capacity == 0u))
        return;
    if (name != NULL)
    {
        while (name[end] != '\0')
        {
            if (name[end] == '.')
                dot = end;
            ++end;
        }
    }
    if ((dot == 0u) && (name != NULL))
        dot = end;
    for (i = 0u; (i < dot) && (i + 1u < capacity); ++i)
        out[i] = name[i];
    out[i] = '\0';
}

/* `left` then `right`, with one terminator. */
static void lb_join(char *out, uint32_t capacity, const char *left,
                    const char *right)
{
    uint32_t at = 0u;
    uint32_t i;

    if ((out == NULL) || (capacity == 0u))
        return;
    for (i = 0u; (left[i] != '\0') && (at + 1u < capacity); ++i)
    {
        out[at] = left[i];
        ++at;
    }
    for (i = 0u; (right[i] != '\0') && (at + 1u < capacity); ++i)
    {
        out[at] = right[i];
        ++at;
    }
    out[at] = '\0';
}

/* A path as the comparison wants it: no leading slash, backslashes as slashes,
 * ASCII case-folded to match `denpod-index` `pathSort` and HFS+ lookups. */
static int lb_path_compare(const char *left, const char *right)
{
    if (*left == '/')
        ++left;
    if (*right == '/')
        ++right;
    for (;;)
    {
        unsigned char a = (unsigned char)lb_lower((*left == '\\') ? '/' : *left);
        unsigned char b = (unsigned char)lb_lower((*right == '\\') ? '/' : *right);

        if (a != b)
            return (a < b) ? -1 : 1;
        if (a == '\0')
            return 0;
        ++left;
        ++right;
    }
}

/* Binary-search `[low, high)` in ORDER_PATH for `wanted`. */
static int lb_find_track_range(den_library_bridge *b, uint32_t low,
                               uint32_t high, const char *wanted,
                               den_model_track *out)
{
    char path[512];

    while (low < high)
    {
        uint32_t mid = low + ((high - low) >> 1);
        den_model_track track = DEN_MODEL_TRACK_NONE;
        int order;

        if (den_model_library_order_track(&b->library,
                                          DEN_MODEL_LIBRARY_ORDER_PATH, mid,
                                          &track)
            != DEN_MODEL_LIBRARY_OK)
            return -1;
        if (den_model_library_path(&b->library, track, path, sizeof path)
            != DEN_MODEL_LIBRARY_OK)
            return -1;
        order = lb_path_compare(path, wanted);
        if (order == 0)
        {
            *out = track;
            return 1;
        }
        if (order < 0)
            low = mid + 1u;
        else
            high = mid;
    }
    return 0;
}

/* The index's path order stores tagged tracks sorted before the
 * DEN_INDEX_FLAG_UNSORTED tail (each segment sorted by pathSort). Search both
 * segments so an unsorted track sorting earlier cannot hide a tagged one. */
static int lb_find_track(den_library_bridge *b, const char *wanted,
                         den_model_track *out)
{
    uint32_t total = b->library.counts.tracks;
    uint32_t sorted_end = b->sorted_end;
    int found;

    if (total == 0u)
        return 0;
    if (b->sorted_end_valid == 0u)
        return -1;
    found = lb_find_track_range(b, 0u, sorted_end, wanted, out);
    if (found != 0)
        return found;
    return lb_find_track_range(b, sorted_end, total, wanted, out);
}

/* One m3u line, trimmed, resolved against the index. DEN_MODEL_TRACK_NONE
 * when the line is empty, a comment, over-long, or names no track (a missing
 * file in a playlist is skipped, not a refusal of the whole list). */
static den_model_track lb_m3u_line_track(den_library_bridge *b, char *line,
                                         uint32_t length, uint8_t overflow)
{
    uint32_t start = 0u;
    uint32_t end = length;
    uint32_t k;
    den_model_track track = DEN_MODEL_TRACK_NONE;

    if (overflow != 0u)
        return DEN_MODEL_TRACK_NONE;
    while ((start < end) && ((line[start] == ' ') || (line[start] == '\t')))
        ++start;
    while ((end > start)
           && ((line[end - 1u] == ' ') || (line[end - 1u] == '\t')
               || (line[end - 1u] == '\r')))
        --end;
    if ((start == end) || (line[start] == '#'))
        return DEN_MODEL_TRACK_NONE;
    for (k = 0u; k + start < end; ++k)
        line[k] = line[start + k];
    line[end - start] = '\0';
    if (lb_find_track(b, line, &track) == 1)
        return track;
    return DEN_MODEL_TRACK_NONE;
}

/* Find the slot for `name`, creating it (and copying its title) when new.
 * Returns 0 only when the screen already holds DEN_LIBRARY_PLAYLISTS_MAX. */
static uint8_t lb_playlist_slot(den_library_bridge *b, const char *name,
                                uint32_t *out_slot)
{
    uint32_t i;

    for (i = 0u; i < b->playlist_count; ++i)
    {
        if (lb_same(b->playlist_titles[i], name) != 0u)
        {
            *out_slot = i;
            return 1u;
        }
    }
    if (b->playlist_count >= DEN_LIBRARY_PLAYLISTS_MAX)
        return 0u;
    *out_slot = b->playlist_count;
    b->playlist_count++;
    lb_copy(b->playlist_titles[*out_slot],
            (uint32_t)sizeof b->playlist_titles[*out_slot], name);
    return 1u;
}

static void lb_playlist_meta_fill(den_library_bridge *b, uint32_t slot,
                                  uint32_t total)
{
    lb_count_text(b->playlist_metas[slot],
                  (uint32_t)sizeof b->playlist_metas[slot], total, " tracks");
    b->playlist_items[slot].title = b->playlist_titles[slot];
    b->playlist_items[slot].meta = b->playlist_metas[slot];
    b->playlist_items[slot].cover_68 = NULL;
    b->playlist_items[slot].mosaic_kinds[0] = (uint8_t)(slot % 6u);
    b->playlist_items[slot].mosaic_kinds[1] = (uint8_t)((slot + 1u) % 6u);
    b->playlist_items[slot].mosaic_kinds[2] = (uint8_t)((slot + 2u) % 6u);
    b->playlist_items[slot].mosaic_kinds[3] = (uint8_t)((slot + 3u) % 6u);
}

typedef struct lb_playlist_scan
{
    den_model_track *out;
    uint64_t next;
    uint64_t cover;
    uint32_t start;
    uint32_t capacity;
    uint32_t copied;
    uint32_t resolved;
    uint8_t discover;
} lb_playlist_scan;

static void lb_hfs_finish_line(den_library_bridge *b, lb_playlist_scan *scan,
                               char *line, uint32_t length, uint8_t overflow,
                               uint64_t next)
{
    den_model_track track = lb_m3u_line_track(b, line, length, overflow);
    if (track == DEN_MODEL_TRACK_NONE)
        return;
    if (scan->discover != 0u && scan->cover == 0u)
    {
        struct den_model_library_track_info info;
        if (den_library_bridge_track_info(b, track, &info) == 0)
            scan->cover = info.content_hash;
    }
    if (scan->resolved++ >= scan->start && scan->copied < scan->capacity)
    {
        scan->out[scan->copied++] = track;
        scan->next = next;
    }
}

/* Discovery counts resolved tracks and records sparse line boundaries.
 * Later reads resume at one of those boundaries or the end of the cached
 * window. Missing files and comments never consume a logical position. */
static int lb_hfs_playlist_range(den_library_bridge *b,
                                 den_library_playlist *desc,
                                 lb_playlist_scan *scan)
{
    struct den_hfs_file file;
    uint64_t offset = scan->next;
    char line[512];
    uint32_t line_len = 0u;
    uint8_t overflow = 0u;

    if (den_hfs_filesystem_open_file(&b->filesystem, desc->hfs_path, &file)
        != DEN_HFS_OK)
        return 0;

    uint64_t seek_step = (file.size / DEN_LIBRARY_PLAYLIST_SEEKS) + 1u;
    uint64_t seek_at = seek_step;
    while (offset < file.size)
    {
        uint64_t remaining = file.size - offset;
        size_t bytes = remaining < sizeof b->playlist_scratch ?
                       (size_t)remaining : sizeof b->playlist_scratch;
        if (den_hfs_file_read(&file, offset, b->playlist_scratch, bytes, NULL)
            != DEN_HFS_OK)
            return 0;

        size_t first = 0u;
        if (offset == 0u && bytes >= 3u &&
            (uint8_t)b->playlist_scratch[0] == 0xEFu &&
            (uint8_t)b->playlist_scratch[1] == 0xBBu &&
            (uint8_t)b->playlist_scratch[2] == 0xBFu)
            first = 3u;
        for (size_t i = first; i < bytes; ++i)
        {
            char c = b->playlist_scratch[i];
            if (c == '\n')
            {
                uint64_t next = offset + i + 1u;
                lb_hfs_finish_line(b, scan, line, line_len, overflow, next);
                line_len = 0u;
                overflow = 0u;
                if (scan->discover == 0u && scan->copied == scan->capacity)
                    return 1;
                if (scan->discover != 0u && next >= seek_at &&
                    desc->seek_count < DEN_LIBRARY_PLAYLIST_SEEKS)
                {
                    den_library_playlist_seek *seek = &desc->seeks[desc->seek_count++];
                    seek->position = scan->resolved;
                    seek->offset = next;
                    seek_at = next + seek_step;
                }
            }
            else if (c != '\r')
            {
                if (line_len + 1u < sizeof line)
                    line[line_len++] = c;
                else
                    overflow = 1u;
            }
        }
        offset += bytes;
    }
    if (line_len != 0u || overflow != 0u)
        lb_hfs_finish_line(b, scan, line, line_len, overflow, offset);
    return 1;
}

/* Both queue playback and the screen use this window reader. When extending
 * the shared window in place, the overlapping prefix moves toward slot zero. */
static uint32_t lb_playlist_copy_range(den_library_bridge *b, uint32_t slot,
                                       uint32_t start, den_model_track *out,
                                       uint32_t max_count, uint64_t *next)
{
    if (b == NULL || out == NULL || max_count == 0u || slot >= b->playlist_count)
        return 0u;
    den_library_playlist *desc = &b->playlist_data[slot];
    if (desc->is_memory != 0u)
    {
        if (start >= desc->mem_len)
            return 0u;
        uint32_t n = lb_min_u32(max_count, desc->mem_len - start);
        for (uint32_t i = 0u; i < n; ++i)
            out[i] = desc->refs[start + i];
        return n;
    }
    if (start >= desc->track_count)
        return 0u;
    lb_playlist_scan scan = {0};
    scan.out = out;
    scan.start = start;
    scan.capacity = lb_min_u32(max_count, desc->track_count - start);
    if (slot == b->playlist_cache_slot && start >= desc->first_cached_pos)
    {
        uint32_t local = start - desc->first_cached_pos;
        if (local < desc->cached_len)
        {
            scan.copied = lb_min_u32(scan.capacity, desc->cached_len - local);
            for (uint32_t i = 0u; i < scan.copied; ++i)
                out[i] = b->playlist_cache_refs[local + i];
        }
        scan.resolved = desc->first_cached_pos + desc->cached_len;
        scan.next = b->playlist_cache_next;
    }
    if (scan.copied < scan.capacity)
    {
        uint32_t wanted = start + scan.copied;
        for (uint32_t i = 0u; i < desc->seek_count; ++i)
        {
            const den_library_playlist_seek *seek = &desc->seeks[i];
            if (seek->position > wanted)
                break;
            if (seek->offset > scan.next)
            {
                scan.resolved = seek->position;
                scan.next = seek->offset;
            }
        }
        /* The stream appends after any rows copied from the cache. */
        (void)lb_hfs_playlist_range(b, desc, &scan);
    }
    if (next != NULL)
        *next = scan.next;
    return scan.copied;
}

static void lb_playlist_rebind(den_library_bridge *b)
{
    lb_count_text(b->playlist_count_text,
                  (uint32_t)sizeof b->playlist_count_text, b->playlist_count,
                  NULL);
    if (b->app != NULL)
    {
        den_ui_playlists_init(&b->app->playlists, b->playlist_items,
                              b->playlist_count);
        b->app->playlists.count_text = b->playlist_count_text;
    }
}

den_err den_library_bridge_add_playlist_m3u(den_library_bridge *bridge,
                                            const char *name, const char *data,
                                            size_t length)
{
    den_library_playlist *list;
    uint32_t slot = 0u;
    uint32_t at = 0u;
    uint32_t resolved = 0u;
    size_t pos = 0u;
    char line[512];

    if ((bridge == NULL) || (name == NULL) || (name[0] == '\0')
        || (data == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    if (lb_playlist_slot(bridge, name, &slot) == 0u)
        return DEN_ERR_FULL;

    list = &bridge->playlist_data[slot];
    /* Replacing the playlist that owns the pool tail rewinds its segment. */
    if ((list->is_memory != 0u)
        && (list->mem_offset + list->mem_len == bridge->playlist_pool_used))
        bridge->playlist_pool_used = list->mem_offset;
    list->refs = NULL;
    list->count = 0u;
    list->track_count = 0u;
    list->cover_hash = 0u;
    list->mem_offset = bridge->playlist_pool_used;
    list->mem_len = 0u;
    list->first_cached_pos = 0u;
    list->cached_len = 0u;
    list->is_memory = 1u;
    if (bridge->playlist_cache_slot == slot)
        bridge->playlist_cache_slot = DEN_LIBRARY_PLAYLISTS_MAX;
    list->hfs_path[0] = '\0';

    /* A UTF-8 BOM is not a path and not a comment. */
    if ((length >= 3u)
        && ((unsigned char)data[0] == 0xEFu)
        && ((unsigned char)data[1] == 0xBBu)
        && ((unsigned char)data[2] == 0xBFu))
    {
        pos = 3u;
    }

    while (pos <= length)
    {
        char c = (char)0;

        at = 0u;
        while (pos < length)
        {
            c = data[pos];
            ++pos;
            if (c == '\n')
                break;
            if ((at + 1u < (uint32_t)sizeof line))
            {
                line[at] = (c == '\r') ? '\0' : c;
                if (c != '\r')
                    ++at;
            }
        }
        line[at] = '\0';
        if ((pos >= length) && (at == 0u))
            break;

        {
            den_model_track track = lb_m3u_line_track(bridge, line, at, 0u);

            if (track != DEN_MODEL_TRACK_NONE)
            {
                if (resolved == 0u)
                {
                    struct den_model_library_track_info info;

                    if (den_library_bridge_track_info(bridge, track, &info)
                        == 0)
                        list->cover_hash = info.content_hash;
                }
                ++resolved;
                if (bridge->playlist_pool_used
                    < DEN_LIBRARY_PLAYLIST_TRACK_POOL)
                {
                    if (list->refs == NULL)
                        list->refs = &bridge->playlist_track_pool
                                              [bridge->playlist_pool_used];
                    bridge->playlist_track_pool[bridge->playlist_pool_used] =
                        track;
                    bridge->playlist_pool_used++;
                    list->mem_len++;
                }
            }
        }
        if (pos >= length)
            break;
    }

    list->count = list->mem_len;
    list->track_count = resolved;
    lb_playlist_meta_fill(bridge, slot, resolved);
    bridge->playlist_loaded = 0u;
    lb_playlist_rebind(bridge);
    return DEN_OK;
}

/* The device's playlist directory: every `.m3u` and `.m3u8` in `/Playlists`,
 * registered by path and streamed on demand (one scan here for its total and
 * first cover). A directory that does not exist is not an error — a volume
 * with no playlists shows an empty screen — and one file that fails to read
 * is skipped for the same reason a line is. */
static void lb_open_playlists_dir(den_library_bridge *b)
{
    struct den_hfs_entry directory;
    struct den_hfs_entry entry;
    struct den_hfs_catalog_iter iter;
    char path[600];

    if (den_hfs_catalog_lookup_path(&b->filesystem.catalog, "/Playlists",
                                    &directory)
        != DEN_HFS_OK)
        return;
    if (directory.is_directory == 0u)
        return;

    if (den_hfs_catalog_iterate(&b->filesystem.catalog, directory.id, &iter,
                                &entry)
        <= 0)
        return;

    do
    {
        uint32_t slot = 0u;
        char title[DEN_LIBRARY_ALBUM_TITLE_BYTES];
        den_library_playlist *list;

        if ((entry.is_directory != 0u) || (entry.name[0] == '.')
            || (lb_is_m3u_name(entry.name) == 0u))
            continue;

        lb_join(path, (uint32_t)sizeof path, "/Playlists/", entry.name);
        lb_strip_extension(title, (uint32_t)sizeof title, entry.name);

        den_library_playlist found = {0};
        lb_copy(found.hfs_path, (uint32_t)sizeof found.hfs_path, path);
        lb_playlist_scan scan = {
            .out = b->playlist_cache_refs,
            .capacity = DEN_LIBRARY_WINDOW,
            .discover = 1u
        };
        b->playlist_cache_slot = UINT32_MAX;
        if (!lb_hfs_playlist_range(b, &found, &scan) ||
            lb_playlist_slot(b, title, &slot) == 0u)
            continue;

        list = &b->playlist_data[slot];
        /* Replacing a memory playlist of the same name rewinds its segment. */
        if (list->is_memory != 0u &&
            list->mem_offset + list->mem_len == b->playlist_pool_used)
            b->playlist_pool_used = list->mem_offset;
        found.refs = b->playlist_cache_refs;
        found.cached_len = scan.copied;
        found.count = found.track_count = scan.resolved;
        found.cover_hash = scan.cover;
        *list = found;
        b->playlist_cache_slot = slot;
        b->playlist_cache_next = scan.next;
        lb_playlist_meta_fill(b, slot, scan.resolved);
        b->playlist_loaded = 0u;
        lb_playlist_rebind(b);
    } while (den_hfs_catalog_next(&b->filesystem.catalog, &iter, &entry) > 0);
}

/* --- the tables, and the drill-downs ------------------------------------- */

static void lb_build(den_library_bridge *b)
{
    struct den_model_library_counts counts;

    lb_build_albums(b);
    lb_build_artists(b);
    lb_build_spoken(b);

    /* The table is capped; the header's meta is not. §9.9 counts the whole
     * collection, so the eyebrow says how many there are even when this arena
     * can only hold the first rows. */
    if (den_model_library_counts(&b->library, &counts) == DEN_MODEL_LIBRARY_OK)
    {
        lb_count_text(b->album_count_text,
                      (uint32_t)sizeof b->album_count_text, counts.albums,
                      NULL);
        lb_count_text(b->artist_count_text,
                      (uint32_t)sizeof b->artist_count_text, counts.artists,
                      NULL);
    }

    lb_bind_screens(b);
}

/* Fill the loaded album's track window at `base`: track metadata and display
 * text through the album order at order_first + base + i. The UI count stays
 * the album's whole total; tracks_base/tracks_window say which slice
 * `album_tracks[]` (and `album_refs[]`) holds. */
static void lb_fill_album_tracks_window(den_library_bridge *b, uint32_t base)
{
    uint32_t total = b->album_track_count;
    uint32_t len;
    uint32_t i;

    if (total == 0u)
    {
        b->album_tracks_base = 0u;
        b->album_tracks_len = 0u;
        if (b->app != NULL)
        {
            b->app->album_info.tracks_base = 0u;
            b->app->album_info.tracks_window = 0u;
        }
        return;
    }
    if (base >= total)
        base = total - 1u;
    len = lb_min_u32(DEN_LIBRARY_WINDOW, total - base);
    for (i = 0u; i < len; ++i)
    {
        den_model_track track = DEN_MODEL_TRACK_NONE;
        struct den_model_library_track_info info;

        lb_copy(b->track_numbers[i],
                (uint32_t)sizeof b->track_numbers[i], "");
        lb_copy(b->track_titles[i], DEN_LIBRARY_TRACK_TITLE_BYTES, "Untitled");
        lb_copy(b->track_durations[i],
                (uint32_t)sizeof b->track_durations[i], "");
        if ((den_model_library_order_track(
                 &b->library, DEN_MODEL_LIBRARY_ORDER_ALBUM,
                 b->album_order_first + base + i, &track)
             == DEN_MODEL_LIBRARY_OK)
            && (den_model_library_track(&b->library, track, &info)
                == DEN_MODEL_LIBRARY_OK))
        {
            lb_count_text(b->track_numbers[i],
                          (uint32_t)sizeof b->track_numbers[i],
                          info.number ? info.number : base+i+1u,
                          NULL);
            if (den_library_bridge_display_title(
                    b, track, b->track_titles[i], DEN_LIBRARY_TRACK_TITLE_BYTES)
                != DEN_MODEL_LIBRARY_OK)
            {
                lb_copy(b->track_titles[i], DEN_LIBRARY_TRACK_TITLE_BYTES,
                        "Untitled");
            }
            lb_duration_text(b->track_durations[i],
                             (uint32_t)sizeof b->track_durations[i],
                             info.duration_ms);
        }
        b->album_tracks[i].number = b->track_numbers[i];
        b->album_tracks[i].title = b->track_titles[i];
        b->album_tracks[i].duration = b->track_durations[i];
        b->album_refs[i] = track;
    }
    b->album_tracks_base = base;
    b->album_tracks_len = len;
    if (b->app != NULL)
    {
        b->app->album_info.tracks = b->album_tracks;
        b->app->album_info.track_count = total;
        b->app->album_info.tracks_base = base;
        b->app->album_info.tracks_window = len;
    }
}

static void lb_load_album(den_library_bridge *b, uint32_t index)
{
    struct den_model_library_entry *entry = &b->album_loaded_entry;
    struct den_model_library_track_info info;

    if (b->album_count == 0u)
    {
        b->album_track_count = 0u;
        b->album_tracks_base = 0u;
        b->album_tracks_len = 0u;
        b->album_loaded = 0u;
        if (b->app != NULL)
            den_ui_album_info_init(&b->app->album_info, NULL, NULL, 0u);
        return;
    }
    if (index >= b->album_count)
        index = 0u;
    if (den_model_library_album_at(&b->library, index, entry)
        != DEN_MODEL_LIBRARY_OK)
    {
        entry->id = 0u;
        entry->tracks = 0u;
        entry->first = 0u;
        entry->track = DEN_MODEL_TRACK_NONE;
    }
    b->album_order_first = entry->first;
    b->album_track_count = entry->tracks;
    b->album_loaded_cover_hash = 0u;
    if (den_model_library_track(&b->library, entry->track, &info)
        == DEN_MODEL_LIBRARY_OK)
        b->album_loaded_cover_hash = info.content_hash;

    lb_copy(b->album_meta_title, DEN_LIBRARY_META_BYTES, "Untitled");
    if (den_library_bridge_display_album_name(b, entry->track,
                                              b->album_meta_title,
                                              DEN_LIBRARY_META_BYTES)
        != DEN_MODEL_LIBRARY_OK)
        lb_copy(b->album_meta_title, DEN_LIBRARY_META_BYTES, "Untitled");
    lb_copy(b->album_meta_artist, DEN_LIBRARY_META_BYTES, "");
    if (den_library_bridge_display_artist_name(b, entry->track,
                                               b->album_meta_artist,
                                               DEN_LIBRARY_META_BYTES)
        != DEN_MODEL_LIBRARY_OK)
        lb_copy(b->album_meta_artist, DEN_LIBRARY_META_BYTES, "Unknown");
    lb_count_text(b->album_meta_line1, DEN_LIBRARY_META_BYTES, entry->tracks,
                  " tracks");
    b->album_meta_line2[0] = '\0';

    b->album_meta.title = b->album_meta_title;
    b->album_meta.artist = b->album_meta_artist;
    b->album_meta.line1 = b->album_meta_line1;
    b->album_meta.line2 = b->album_meta_line2;
    b->album_meta.cover_68 = lb_cover68(b, b->album_loaded_cover_hash);
    b->album_meta.cover_kind = (uint8_t)(index % 6u);

    if (b->app != NULL)
    {
        den_ui_album_info_init(&b->app->album_info, &b->album_meta,
                               b->album_tracks, b->album_track_count);
    }
    lb_fill_album_tracks_window(b, 0u);
    b->album_loaded = 1u;
    b->album_loaded_index = index;
}

/* Fill the loaded artist's album window at `base` (logical, within the
 * artist's albums). Each row's exact global album index comes from
 * den_model_library_artist_album_at — no scan over the album window. */
static void lb_fill_artist_albums_window(den_library_bridge *b, uint32_t base)
{
    uint32_t total = b->artist_album_total;
    uint32_t len;
    uint32_t i;

    if (total == 0u)
    {
        b->artist_albums_base = 0u;
        b->artist_albums_len = 0u;
        if (b->app != NULL)
        {
            b->app->artist_detail.albums_base = 0u;
            b->app->artist_detail.albums_window = 0u;
        }
        return;
    }
    if (base >= total)
        base = total - 1u;
    len = lb_min_u32(DEN_LIBRARY_WINDOW, total - base);
    for (i = 0u; i < len; ++i)
    {
        struct den_model_library_entry entry;
        uint32_t global = 0xFFFFFFFFu;

        lb_copy(b->artist_album_titles[i], DEN_LIBRARY_ALBUM_TITLE_BYTES,
                "Untitled");
        lb_copy(b->artist_album_metas[i],
                (uint32_t)sizeof b->artist_album_metas[i], "");
        if (den_model_library_artist_album_at(
                &b->library, b->artist_aa_first + base + i, &global, &entry)
            == DEN_MODEL_LIBRARY_OK)
        {
            if (den_library_bridge_display_album_name(
                    b, entry.track, b->artist_album_titles[i],
                    DEN_LIBRARY_ALBUM_TITLE_BYTES)
                != DEN_MODEL_LIBRARY_OK)
            {
                lb_copy(b->artist_album_titles[i],
                        DEN_LIBRARY_ALBUM_TITLE_BYTES, "Untitled");
            }
            lb_count_text(b->artist_album_metas[i],
                          (uint32_t)sizeof b->artist_album_metas[i],
                          entry.tracks, " tracks");
        }
        b->artist_albums[i].title = b->artist_album_titles[i];
        b->artist_albums[i].meta = b->artist_album_metas[i];
        b->artist_albums[i].cover_20 = NULL;
        b->artist_albums[i].cover_kind =
            (uint8_t)((global == 0xFFFFFFFFu ? i : global) % 6u);
        b->artist_album_global[i] = global;
    }
    b->artist_albums_base = base;
    b->artist_albums_len = len;
    if (b->app != NULL)
    {
        b->app->artist_detail.albums = b->artist_albums;
        b->app->artist_detail.album_count = total;
        b->app->artist_detail.albums_base = base;
        b->app->artist_detail.albums_window = len;
    }
}

static void lb_load_artist(den_library_bridge *b, uint32_t index)
{
    struct den_model_library_entry *artist = &b->artist_loaded_entry;

    if (b->artist_count == 0u)
    {
        b->artist_loaded = 0u;
        b->artist_album_total = 0u;
        b->artist_albums_base = 0u;
        b->artist_albums_len = 0u;
        if (b->app != NULL)
            den_ui_artist_detail_init(&b->app->artist_detail, NULL, NULL, 0u);
        return;
    }
    if (index >= b->artist_count)
        index = 0u;
    if (den_model_library_artist_at(&b->library, index, artist)
        != DEN_MODEL_LIBRARY_OK)
    {
        artist->id = 0u;
        artist->tracks = 0u;
        artist->first = 0u;
        artist->track = DEN_MODEL_TRACK_NONE;
    }
    b->artist_loaded_id = artist->id;
    b->artist_aa_first = 0u;
    b->artist_album_total = 0u;
    (void)den_model_library_artist_album_count(
        &b->library, artist->id, &b->artist_aa_first, &b->artist_album_total);

    lb_copy(b->artist_meta_name, DEN_LIBRARY_META_BYTES, "Unknown");
    if (den_library_bridge_display_artist_name(b, artist->track,
                                               b->artist_meta_name,
                                               DEN_LIBRARY_META_BYTES)
        != DEN_MODEL_LIBRARY_OK)
        lb_copy(b->artist_meta_name, DEN_LIBRARY_META_BYTES, "Unknown");
    lb_count_text(b->artist_meta_line1, DEN_LIBRARY_META_BYTES,
                  artist->tracks, " tracks");
    b->artist_meta_line2[0] = '\0';
    b->artist_meta.name = b->artist_meta_name;
    b->artist_meta.monogram = NULL;
    b->artist_meta.line1 = b->artist_meta_line1;
    b->artist_meta.line2 = b->artist_meta_line2;

    if (b->app != NULL)
    {
        den_ui_artist_detail_init(&b->app->artist_detail, &b->artist_meta,
                                  b->artist_albums, b->artist_album_total);
    }
    lb_fill_artist_albums_window(b, 0u);
    b->artist_loaded = 1u;
    b->artist_loaded_index = index;
}

/* Fill the loaded playlist's track window at `base`: from the pool for a
 * memory playlist, by streaming the disk file for an HFS one (which also
 * refreshes the descriptor's cached window). The UI count stays the whole
 * resolved total. */
static void lb_fill_playlist_window(den_library_bridge *b, uint32_t base)
{
    uint32_t total = b->playlist_track_count;
    uint32_t len;
    uint32_t i;
    den_library_playlist *list;

    if ((b->playlist_loaded_index >= b->playlist_count) || (total == 0u))
    {
        b->playlist_tracks_base = 0u;
        b->playlist_tracks_len = 0u;
        if (b->app != NULL)
        {
            b->app->playlist_detail.tracks_base = 0u;
            b->app->playlist_detail.tracks_window = 0u;
        }
        return;
    }
    if (base >= total)
        base = total - 1u;
    list = &b->playlist_data[b->playlist_loaded_index];
    if (list->is_memory != 0u)
    {
        len = lb_min_u32(DEN_LIBRARY_WINDOW,
                         (base < list->mem_len) ? (list->mem_len - base) : 0u);
    }
    else
    {
        len = lb_playlist_copy_range(b, b->playlist_loaded_index, base,
                                     b->playlist_cache_refs, DEN_LIBRARY_WINDOW,
                                     &b->playlist_cache_next);
        b->playlist_cache_slot = b->playlist_loaded_index;
        list->first_cached_pos = base;
        list->cached_len = len;
        list->refs = b->playlist_cache_refs;
    }
    for (i = 0u; i < len; ++i)
    {
        den_model_track track;
        struct den_model_library_track_info info;
        char artist[DEN_LIBRARY_ARTIST_NAME_BYTES];

        track = (list->is_memory != 0u)
                    ? b->playlist_track_pool[list->mem_offset + base + i]
                    : b->playlist_cache_refs[i];
        lb_count_text(b->playlist_track_numbers[i],
                      (uint32_t)sizeof b->playlist_track_numbers[i],
                      base + i + 1u, NULL);
        lb_copy(b->playlist_track_titles[i], DEN_LIBRARY_TRACK_TITLE_BYTES,
                "Untitled");
        (void)den_library_bridge_display_title(b, track,
                                       b->playlist_track_titles[i],
                                       DEN_LIBRARY_TRACK_TITLE_BYTES);
        artist[0] = '\0';
        (void)den_library_bridge_display_artist_name(b, track, artist,
                                             sizeof artist);
        if (den_model_library_track(&b->library, track, &info)
            == DEN_MODEL_LIBRARY_OK)
        {
            char duration[DEN_LIBRARY_TRACK_DURATION_BYTES];

            lb_duration_text(duration, (uint32_t)sizeof duration,
                             info.duration_ms);
            lb_copy(b->playlist_track_metas[i],
                    (uint32_t)sizeof b->playlist_track_metas[i], artist);
            {
                uint32_t at = 0u;
                uint32_t k;

                while ((at + 1u < (uint32_t)sizeof b->playlist_track_metas[i])
                       && (b->playlist_track_metas[i][at] != '\0'))
                    ++at;
                if ((at > 0u)
                    && (at + 3u < (uint32_t)sizeof b->playlist_track_metas[i]))
                {
                    b->playlist_track_metas[i][at] = ' ';
                    b->playlist_track_metas[i][at + 1u] = '-';
                    b->playlist_track_metas[i][at + 2u] = ' ';
                    at += 3u;
                }
                for (k = 0u; (duration[k] != '\0')
                            && (at + 1u
                                < (uint32_t)sizeof b->playlist_track_metas[i]);
                     ++k)
                {
                    b->playlist_track_metas[i][at] = duration[k];
                    ++at;
                }
                b->playlist_track_metas[i][at] = '\0';
            }
        }
        else
        {
            b->playlist_track_metas[i][0] = '\0';
        }

        b->playlist_tracks[i].number = b->playlist_track_numbers[i];
        b->playlist_tracks[i].title = b->playlist_track_titles[i];
        b->playlist_tracks[i].meta = b->playlist_track_metas[i];
    }
    b->playlist_tracks_base = base;
    b->playlist_tracks_len = len;
    if (b->app != NULL)
    {
        b->app->playlist_detail.tracks = b->playlist_tracks;
        b->app->playlist_detail.track_count = total;
        b->app->playlist_detail.tracks_base = base;
        b->app->playlist_detail.tracks_window = len;
    }
}

static void lb_load_playlist(den_library_bridge *b, uint32_t index)
{
    const den_library_playlist *list;

    if (b->playlist_count == 0u)
    {
        b->playlist_track_count = 0u;
        b->playlist_tracks_base = 0u;
        b->playlist_tracks_len = 0u;
        b->playlist_loaded = 0u;
        if (b->app != NULL)
            den_ui_playlist_detail_init(&b->app->playlist_detail, NULL, NULL, 0u);
        return;
    }
    if (index >= b->playlist_count)
        index = 0u;
    list = &b->playlist_data[index];

    lb_copy(b->playlist_meta_title, DEN_LIBRARY_META_BYTES,
            b->playlist_titles[index]);
    lb_count_text(b->playlist_meta_line1, DEN_LIBRARY_META_BYTES,
                  list->track_count, " tracks");
    b->playlist_meta_line2[0] = '\0';
    b->playlist_meta.title = b->playlist_meta_title;
    b->playlist_meta.line1 = b->playlist_meta_line1;
    b->playlist_meta.line2 = b->playlist_meta_line2;
    b->playlist_meta.cover_68 = lb_cover68(b, list->cover_hash);
    b->playlist_meta.mosaic_kinds[0] = b->playlist_items[index].mosaic_kinds[0];
    b->playlist_meta.mosaic_kinds[1] = b->playlist_items[index].mosaic_kinds[1];
    b->playlist_meta.mosaic_kinds[2] = b->playlist_items[index].mosaic_kinds[2];
    b->playlist_meta.mosaic_kinds[3] = b->playlist_items[index].mosaic_kinds[3];

    b->playlist_track_count = list->track_count;
    b->playlist_loaded_index = index;

    if (b->app != NULL)
    {
        den_ui_playlist_detail_init(&b->app->playlist_detail, &b->playlist_meta,
                                    b->playlist_tracks,
                                    b->playlist_track_count);
    }
    lb_fill_playlist_window(b, 0u);

    b->playlist_loaded = 1u;
}

/* Fill the loaded podcast's episode window at `base`: one bulk resume load
 * for the window (not one state-log walk per episode), titles and durations
 * through the library. Rows past the stored pool keep an Untitled title. */
static void lb_fill_podcast_window(den_library_bridge *b, uint32_t base)
{
    den_library_spoken_group *group;
    uint32_t total;
    uint32_t len;
    uint32_t i;
    uint64_t hashes[DEN_LIBRARY_WINDOW];
    uint32_t durations[DEN_LIBRARY_WINDOW];
    uint32_t resumed[DEN_LIBRARY_WINDOW];
    uint8_t found[DEN_LIBRARY_WINDOW];
    uint8_t have_info[DEN_LIBRARY_WINDOW];

    if (b->podcast_loaded_index >= b->podcast_count)
        return;
    group = &b->podcast_groups[b->podcast_loaded_index];
    total = group->total;
    if (total == 0u)
    {
        b->podcast_episodes_base = 0u;
        b->podcast_episodes_len = 0u;
        if (b->app != NULL)
        {
            b->app->podcast_detail.episodes_base = 0u;
            b->app->podcast_detail.episodes_window = 0u;
        }
        return;
    }
    if (base >= total)
        base = total - 1u;
    len = lb_min_u32(DEN_LIBRARY_WINDOW, total - base);
    for (i = 0u; i < len; ++i)
    {
        struct den_model_library_track_info info;

        hashes[i] = 0u;
        durations[i] = 0u;
        resumed[i] = 0u;
        found[i] = 0u;
        have_info[i] = 0u;
        if ((base + i < group->count)
            && (den_model_library_track(&b->library, group->refs[base + i],
                                        &info)
                == DEN_MODEL_LIBRARY_OK))
        {
            hashes[i] = info.content_hash;
            durations[i] = info.duration_ms;
            have_info[i] = 1u;
        }
    }
    if ((b->app != NULL) && (b->app->prefs != NULL) && (len > 0u))
        (void)den_prefs_load_resumes(b->app->prefs, hashes, len, resumed,
                                     found);
    for (i = 0u; i < len; ++i)
    {
        lb_copy(b->podcast_episode_titles[i], DEN_LIBRARY_TRACK_TITLE_BYTES,
                "Untitled");
        if (base + i < group->count)
            (void)den_library_bridge_display_title(
                b, group->refs[base + i], b->podcast_episode_titles[i],
                DEN_LIBRARY_TRACK_TITLE_BYTES);
        b->podcast_episodes[i].title = b->podcast_episode_titles[i];
        b->podcast_episodes[i].meta = b->podcast_episode_metas[i];
        b->podcast_episode_metas[i][0] = '\0';
        b->podcast_episodes[i].unplayed = 1u;
        if (have_info[i] != 0u)
        {
            lb_duration_text(b->podcast_episode_metas[i],
                             (uint32_t)sizeof b->podcast_episode_metas[i],
                             durations[i]);
        }
        if ((have_info[i] != 0u) && (found[i] != 0u) && (resumed[i] > 0u))
            b->podcast_episodes[i].unplayed = 0u;
    }
    b->podcast_episodes_base = base;
    b->podcast_episodes_len = len;
    if (b->app != NULL)
    {
        b->app->podcast_detail.episodes = b->podcast_episodes;
        b->app->podcast_detail.episode_count = total;
        b->app->podcast_detail.episodes_base = base;
        b->app->podcast_detail.episodes_window = len;
    }
}

static void lb_load_podcast(den_library_bridge *b, uint32_t index)
{
    den_library_spoken_group *group;

    if (b->podcast_count == 0u)
    {
        b->podcast_episode_count = 0u;
        b->podcast_episodes_base = 0u;
        b->podcast_episodes_len = 0u;
        b->podcast_loaded = 0u;
        if (b->app != NULL)
            den_ui_podcast_detail_init(&b->app->podcast_detail, NULL, NULL, 0u);
        return;
    }
    if (index >= b->podcast_count)
        index = 0u;
    group = &b->podcast_groups[index];
    lb_spoken_progress(b, 1u, index);

    lb_copy(b->podcast_meta_title, DEN_LIBRARY_META_BYTES,
            b->podcast_titles[index]);
    b->podcast_meta_line1[0] = '\0';
    if (group->count > 0u)
    {
        (void)den_library_bridge_display_artist_name(b, group->refs[0],
                                            b->podcast_meta_line1,
                                            DEN_LIBRARY_META_BYTES);
    }
    lb_count_text(b->podcast_meta_line2, DEN_LIBRARY_META_BYTES,
                  group->unplayed, " unplayed");
    b->podcast_meta.title = b->podcast_meta_title;
    b->podcast_meta.line1 = b->podcast_meta_line1;
    b->podcast_meta.line2 = b->podcast_meta_line2;
    b->podcast_meta.cover_96 = NULL;
    b->podcast_meta.cover_kind = b->podcasts[index].cover_kind;

    b->podcast_episode_count = group->total;
    b->podcast_loaded_index = index;
    if (b->app != NULL)
    {
        den_ui_podcast_detail_init(&b->app->podcast_detail, &b->podcast_meta,
                                   b->podcast_episodes,
                                   b->podcast_episode_count);
    }
    lb_fill_podcast_window(b, 0u);
    b->podcast_loaded = 1u;
}

/* Fill the loaded audiobook's chapter window at `base`, one bulk resume load
 * for the window. */
static void lb_fill_audiobook_window(den_library_bridge *b, uint32_t base)
{
    den_library_spoken_group *group;
    uint32_t total;
    uint32_t len;
    uint32_t i;
    uint64_t hashes[DEN_LIBRARY_WINDOW];
    uint32_t durations[DEN_LIBRARY_WINDOW];
    uint16_t numbers[DEN_LIBRARY_WINDOW];
    uint32_t resumed[DEN_LIBRARY_WINDOW];
    uint8_t found[DEN_LIBRARY_WINDOW];
    uint8_t have_info[DEN_LIBRARY_WINDOW];

    if (b->audiobook_loaded_index >= b->audiobook_count)
        return;
    group = &b->audiobook_groups[b->audiobook_loaded_index];
    total = group->total;
    if (total == 0u)
    {
        b->audiobook_chapters_base = 0u;
        b->audiobook_chapters_len = 0u;
        if (b->app != NULL)
        {
            b->app->audiobook_detail.chapters_base = 0u;
            b->app->audiobook_detail.chapters_window = 0u;
        }
        return;
    }
    if (base >= total)
        base = total - 1u;
    len = lb_min_u32(DEN_LIBRARY_WINDOW, total - base);
    for (i = 0u; i < len; ++i)
    {
        struct den_model_library_track_info info;

        hashes[i] = 0u;
        durations[i] = 0u;
        numbers[i] = 0u;
        resumed[i] = 0u;
        found[i] = 0u;
        have_info[i] = 0u;
        if ((base + i < group->count)
            && (den_model_library_track(&b->library, group->refs[base + i],
                                        &info)
                == DEN_MODEL_LIBRARY_OK))
        {
            hashes[i] = info.content_hash;
            durations[i] = info.duration_ms;
            numbers[i] = info.number;
            have_info[i] = 1u;
        }
    }
    if ((b->app != NULL) && (b->app->prefs != NULL) && (len > 0u))
        (void)den_prefs_load_resumes(b->app->prefs, hashes, len, resumed,
                                     found);
    for (i = 0u; i < len; ++i)
    {
        char number[DEN_LIBRARY_TRACK_NUMBER_BYTES];

        lb_copy(b->audiobook_chapter_titles[i], DEN_LIBRARY_TRACK_TITLE_BYTES,
                "Untitled");
        if (base + i < group->count)
            (void)den_library_bridge_display_title(
                b, group->refs[base + i], b->audiobook_chapter_titles[i],
                DEN_LIBRARY_TRACK_TITLE_BYTES);
        b->audiobook_chapters[i].title = b->audiobook_chapter_titles[i];
        b->audiobook_chapters[i].meta = b->audiobook_chapter_metas[i];
        b->audiobook_chapter_metas[i][0] = '\0';
        number[0] = '\0';
        if (have_info[i] != 0u)
        {
            lb_count_text(number, (uint32_t)sizeof number, numbers[i] ? numbers[i] : base+i+1u, NULL);
            lb_duration_text(b->audiobook_chapter_metas[i],
                             (uint32_t)sizeof b->audiobook_chapter_metas[i],
                             durations[i]);
        }
        lb_copy(b->audiobook_chapter_numbers[i],
                (uint32_t)sizeof b->audiobook_chapter_numbers[i], number);
        b->audiobook_chapters[i].number = b->audiobook_chapter_numbers[i];
    }
    b->audiobook_chapters_base = base;
    b->audiobook_chapters_len = len;
    if (b->app != NULL)
    {
        b->app->audiobook_detail.chapters = b->audiobook_chapters;
        b->app->audiobook_detail.chapter_count = total;
        b->app->audiobook_detail.chapters_base = base;
        b->app->audiobook_detail.chapters_window = len;
    }
}

static void lb_load_audiobook(den_library_bridge *b, uint32_t index)
{
    den_library_spoken_group *group;
    uint64_t duration_total = 0u;
    uint64_t elapsed_total = 0u;
    uint64_t remaining;

    if (b->audiobook_count == 0u)
    {
        b->audiobook_chapter_count = 0u;
        b->audiobook_chapters_base = 0u;
        b->audiobook_chapters_len = 0u;
        b->audiobook_loaded = 0u;
        if (b->app != NULL)
            den_ui_audiobook_detail_init(&b->app->audiobook_detail, NULL, NULL,
                                         0u);
        return;
    }
    if (index >= b->audiobook_count)
        index = 0u;
    group = &b->audiobook_groups[index];
    lb_spoken_progress(b, 2u, index);
    lb_spoken_scan(b, 2u, index, &duration_total, &elapsed_total);

    lb_copy(b->audiobook_meta_title, DEN_LIBRARY_META_BYTES,
            b->audiobook_titles[index]);
    b->audiobook_meta_author[0] = '\0';
    if (group->count > 0u)
    {
        (void)den_library_bridge_display_artist_name(b, group->refs[0],
                                            b->audiobook_meta_author,
                                            DEN_LIBRARY_META_BYTES);
    }
    remaining = (duration_total > elapsed_total)
                    ? (duration_total - elapsed_total)
                    : 0u;
    /* The established text formatter takes uint32_t milliseconds. Saturation
     * at that display boundary is explicit; the 64-bit subtraction above can
     * no longer wrap a long book's remaining time to zero. */
    lb_duration_text(b->audiobook_meta_remaining, DEN_LIBRARY_META_BYTES,
                     (remaining > (uint64_t)UINT32_MAX)
                         ? UINT32_MAX
                         : (uint32_t)remaining);
    b->audiobook_meta.title = b->audiobook_meta_title;
    b->audiobook_meta.author = b->audiobook_meta_author;
    b->audiobook_meta.remaining = b->audiobook_meta_remaining;
    b->audiobook_meta.cover_96 = NULL;
    b->audiobook_meta.cover_kind = b->audiobooks[index].cover_kind;
    b->audiobook_meta.progress_255 = b->audiobooks[index].progress_255;

    b->audiobook_chapter_count = group->total;
    b->audiobook_loaded_index = index;
    if (b->app != NULL)
    {
        den_ui_audiobook_detail_init(&b->app->audiobook_detail,
                                     &b->audiobook_meta,
                                     b->audiobook_chapters,
                                     b->audiobook_chapter_count);
    }
    lb_fill_audiobook_window(b, 0u);
    b->audiobook_loaded = 1u;
}

/* --- the public surface --------------------------------------------------- */

void den_library_bridge_init(den_library_bridge *bridge, den_app *app)
{
    uint32_t i;

    if (bridge == NULL)
        return;
    bridge->app = app;
    bridge->open = 0u;
    bridge->has_filesystem = 0u;
    bridge->album_loaded = 0u;
    bridge->artist_loaded = 0u;
    bridge->playlist_loaded = 0u;
    bridge->podcast_loaded = 0u;
    bridge->audiobook_loaded = 0u;
    bridge->album_count = 0u;
    bridge->artist_count = 0u;
    bridge->album_track_count = 0u;
    bridge->playlist_count = 0u;
    bridge->podcast_count = 0u;
    bridge->audiobook_count = 0u;
    bridge->similar_count = 0u;
    bridge->similar_loaded_hash = 0u;
    if (app != NULL)
        den_ui_router_set_similar(&app->ui_router, NULL, 0u);
    bridge->playlist_track_count = 0u;
    bridge->podcast_episode_count = 0u;
    bridge->audiobook_chapter_count = 0u;
    bridge->album_win_base = 0u;
    bridge->album_win_len = 0u;
    bridge->artist_win_base = 0u;
    bridge->artist_win_len = 0u;
    bridge->playlist_cache_slot = DEN_LIBRARY_PLAYLISTS_MAX;
    bridge->playlist_cache_next = 0u;
    bridge->playlist_pool_used = 0u;
    bridge->spoken_pool_used = 0u;
    bridge->album_order_first = 0u;
    bridge->album_loaded_cover_hash = 0u;
    bridge->album_tracks_base = 0u;
    bridge->album_tracks_len = 0u;
    bridge->artist_loaded_id = 0u;
    bridge->artist_aa_first = 0u;
    bridge->artist_album_total = 0u;
    bridge->artist_albums_base = 0u;
    bridge->artist_albums_len = 0u;
    bridge->playlist_tracks_base = 0u;
    bridge->playlist_tracks_len = 0u;
    bridge->podcast_episodes_base = 0u;
    bridge->podcast_episodes_len = 0u;
    bridge->audiobook_chapters_base = 0u;
    bridge->audiobook_chapters_len = 0u;
    bridge->last_screen = (uint8_t)DEN_UI_SCREEN_ROOT;

    /* The cover cache starts empty, and a slot's zero age is what says so: a
     * hash of zero in an unused slot is not a cached miss. The default reader
     * is the mounted volume's, chosen again by open_hfs. */
    bridge->cover_age_counter = 0u;
    bridge->cover_read = NULL;
    bridge->cover_context = NULL;
    bridge->cover112_hash = 0u;
    bridge->cover112_valid = 0u;
    bridge->cover112_used = 0u;
    bridge->lyric_count = 0u;
    bridge->lrc_read = NULL;
    bridge->lrc_context = NULL;
    bridge->settings_read = NULL;
    bridge->settings_context = NULL;
    bridge->mood_open = NULL;
    bridge->mood_context = NULL;
    bridge->error_code[0] = '\0';
    bridge->error_title[0] = '\0';
    bridge->error_detail[0] = '\0';
    bridge->degraded = 0u;
    for (i = 0u; i < DEN_LIBRARY_COVERS_MAX; ++i)
    {
        bridge->cover68_hash[i] = 0u;
        bridge->cover68_valid[i] = 0u;
        bridge->cover68_age[i] = 0u;
    }
}

den_err den_library_bridge_open_index(den_library_bridge *bridge,
                                      den_index_read_fn read, void *context,
                                      uint64_t length)
{
    if ((bridge == NULL) || (bridge->app == NULL) || (read == NULL))
        return DEN_ERR_ARGUMENT;
    bridge->open = 0u;

    if (den_index_open(&bridge->index, read, context, length) != DEN_INDEX_OK)
        return DEN_ERR_STATE;
    if (den_index_cache_init(&bridge->cache, bridge->cache_pages,
                             bridge->cache_tags, DEN_LIBRARY_CACHE_SLOTS)
        != DEN_INDEX_OK)
        return DEN_ERR_STATE;
    if (den_model_library_open(&bridge->library, &bridge->index,
                               &bridge->cache)
        != DEN_MODEL_LIBRARY_OK)
        return DEN_ERR_STATE;

    bridge->sorted_end_valid = (uint8_t)(lb_find_unsorted_start(
        bridge, bridge->library.counts.tracks, &bridge->sorted_end) == 0);
    bridge->open = 1u;
    bridge->album_loaded = 0u;
    bridge->artist_loaded = 0u;

    /* A reopen is a new index: the playlist and spoken tables describe the old
     * file's references, so they are emptied before the new walk fills them. */
    bridge->playlist_count = 0u;
    bridge->podcast_count = 0u;
    bridge->audiobook_count = 0u;
    bridge->similar_count = 0u;
    bridge->similar_loaded_hash = 0u;
    if (bridge->app != NULL)
        den_ui_router_set_similar(&bridge->app->ui_router, NULL, 0u);
    bridge->playlist_cache_slot = DEN_LIBRARY_PLAYLISTS_MAX;
    bridge->playlist_cache_next = 0u;
    bridge->playlist_pool_used = 0u;
    bridge->spoken_pool_used = 0u;
    bridge->playlist_loaded = 0u;
    bridge->podcast_loaded = 0u;
    bridge->audiobook_loaded = 0u;
    lb_build(bridge);
    return DEN_OK;
}

den_err den_library_bridge_open_hfs(den_library_bridge *bridge,
                                    den_storage *storage)
{
    uint64_t base = 0u;
    uint64_t length = 0u;
    den_err err;

    if ((bridge == NULL) || (storage == NULL))
        return DEN_ERR_ARGUMENT;
    bridge->has_filesystem = 0u;
    bridge->degraded = 0u;
    bridge->error_code[0] = '\0';
    bridge->error_title[0] = '\0';
    bridge->error_detail[0] = '\0';

    if (!den_storage_music_window(storage, &base, &length))
    {
        lb_copy(bridge->error_code, sizeof bridge->error_code, "E-07");
        lb_copy(bridge->error_title, sizeof bridge->error_title,
                "Music partition missing");
        lb_copy(bridge->error_detail, sizeof bridge->error_detail,
                "Code E-07 - No music volume found");
        bridge->degraded = 1u;
        return DEN_ERR_STATE;
    }
    if (den_disk_init(&bridge->disk, &storage->ata, &storage->ident, base,
                      length, NULL, NULL) != 0)
    {
        lb_copy(bridge->error_code, sizeof bridge->error_code, "E-04");
        lb_copy(bridge->error_title, sizeof bridge->error_title,
                "Disk read timeout");
        lb_copy(bridge->error_detail, sizeof bridge->error_detail,
                "Code E-04 - ATA storage init refused");
        bridge->degraded = 1u;
        return DEN_ERR_STATE;
    }
    if (den_hfs_filesystem_mount(&bridge->filesystem, den_disk_read,
                                 &bridge->disk, 0u, length,
                                 bridge->hfs_scratch,
                                 sizeof bridge->hfs_scratch)
        != DEN_HFS_OK)
    {
        lb_copy(bridge->error_code, sizeof bridge->error_code, "E-08");
        lb_copy(bridge->error_title, sizeof bridge->error_title,
                "Volume unreadable");
        lb_copy(bridge->error_detail, sizeof bridge->error_detail,
                "Code E-08 - HFS+ mount failed");
        bridge->degraded = 1u;
        return DEN_ERR_STATE;
    }
    if (bridge->filesystem.volume.journal_dirty != 0u)
    {
        /* §9.12: a dirty journal means the catalog may be mid-replay and
         * this reader cannot replay it. Tear the mount down cleanly
         * (nothing of it is kept) and refuse, with the repair the
         * person can apply: reconnect to a computer. */
        uint8_t *bytes = (uint8_t *)&bridge->filesystem;
        uint32_t i;

        for (i = 0u; i < (uint32_t)sizeof bridge->filesystem; ++i)
            bytes[i] = 0u;
        lb_copy(bridge->error_code, sizeof bridge->error_code, "E-08");
        lb_copy(bridge->error_title, sizeof bridge->error_title,
                "Journal replay needed");
        lb_copy(bridge->error_detail, sizeof bridge->error_detail,
                "Code E-08 - Journal replay needed - reconnect to a computer");
        bridge->degraded = 1u;
        return DEN_ERR_STATE;
    }
    /* A clean volume is usable even when the index is absent or damaged:
     * the updater inspects /.denpod/update.denpod through this filesystem
     * before the library below is refused. */
    bridge->has_filesystem = 1u;
    if (den_hfs_filesystem_open_file(&bridge->filesystem, "/denpod-index",
                                     &bridge->index_file)
        != DEN_HFS_OK)
    {
        lb_copy(bridge->error_code, sizeof bridge->error_code, "E-09");
        lb_copy(bridge->error_title, sizeof bridge->error_title,
                "Index unavailable");
        lb_copy(bridge->error_detail, sizeof bridge->error_detail,
                "Code E-09 - /denpod-index missing");
        bridge->degraded = 1u;
        return DEN_ERR_STATE;
    }

    bridge->has_filesystem = 1u;
    err = den_library_bridge_open_index(bridge, den_hfs_index_read,
                                        &bridge->index_file,
                                        bridge->index_file.size);
    if (err != DEN_OK)
    {
        lb_copy(bridge->error_code, sizeof bridge->error_code, "E-09");
        lb_copy(bridge->error_title, sizeof bridge->error_title,
                "Index damaged");
        lb_copy(bridge->error_detail, sizeof bridge->error_detail,
                "Code E-09 - /denpod-index unreadable");
        bridge->degraded = 1u;
        return err;
    }

    /* §9.10's covers and the playlist directory are both beside the music, on
     * the same mounted volume; a directory that is absent is an empty screen. */
    bridge->cover_read = lb_hfs_cover_read;
    bridge->cover_context = bridge;
    lb_open_playlists_dir(bridge);
    return DEN_OK;
}

static int lb_fill_one_cover(den_library_bridge *b, const den_rgb565 **slot,
                             uint64_t content_hash)
{
    const den_rgb565 *cover = lb_cover68(b, content_hash);

    if (*slot != cover)
    {
        *slot = cover;
        return 1;
    }
    return 0;
}

/* The exact global album behind Artist Detail row `row` of the loaded
 * artist: the window's recorded index when the row is resident, else one
 * artist_album_at lookup. Returns 0 on a miss. */
static uint8_t lb_artist_row_global(den_library_bridge *b, uint32_t row,
                                    uint32_t *out_global)
{
    if ((b == NULL) || (out_global == NULL) || (b->artist_loaded == 0u)
        || (row >= b->artist_album_total))
        return 0u;
    if ((row >= b->artist_albums_base)
        && (row < b->artist_albums_base + b->artist_albums_len))
    {
        *out_global = b->artist_album_global[row - b->artist_albums_base];
        return (*out_global != 0xFFFFFFFFu) ? 1u : 0u;
    }
    {
        struct den_model_library_entry entry;

        if (den_model_library_artist_album_at(
                &b->library, b->artist_aa_first + row, out_global, &entry)
            != DEN_MODEL_LIBRARY_OK)
            return 0u;
        return 1u;
    }
}

int den_library_bridge_service(den_library_bridge *bridge)
{
    den_ui_screen active;
    uint8_t screen_changed;
    int changed = 0;

    if ((bridge == NULL) || (bridge->open == 0u) || (bridge->app == NULL))
        return 0;

    active = bridge->app->ui_router.active;
    screen_changed = ((den_ui_screen)bridge->last_screen != active) ? 1u : 0u;
    if (active == DEN_UI_SCREEN_ROOT && !bridge->app->light_off && !bridge->app->panel_asleep)
    {
        const den_ui_root *home = &bridge->app->ui_router.root;
        unsigned index = home->preview_index;
        unsigned row;
        /* Load just the preview tile. Missing artwork is cached too. */
        if (home->selected == DEN_UI_ROOT_ALBUMS && bridge->album_win_len)
        {
            row = den_ui_router_preview_slot(index,bridge->album_win_len,0,0);
            changed = lb_fill_one_cover(bridge,&bridge->albums[row].cover_68,bridge->album_cover_hash[row]);
        }
        else if (home->selected == DEN_UI_ROOT_PLAYLISTS && bridge->playlist_count)
        {
            row = den_ui_router_preview_slot(index,bridge->playlist_count,0,0);
            changed = lb_fill_one_cover(bridge,&bridge->playlist_items[row].cover_68,bridge->playlist_data[row].cover_hash);
        }
        else if (home->selected == DEN_UI_ROOT_PODCASTS && bridge->podcast_count)
        {
            row = den_ui_router_preview_slot(index,bridge->podcast_count,0,0);
            changed = lb_fill_one_cover(bridge,&bridge->podcasts[row].cover_68,bridge->podcast_groups[row].cover_hash);
        }
        else if (home->selected == DEN_UI_ROOT_AUDIOBOOKS && bridge->audiobook_count)
        {
            row = den_ui_router_preview_slot(index,bridge->audiobook_count,0,0);
            changed = lb_fill_one_cover(bridge,&bridge->audiobooks[row].cover_68,bridge->audiobook_groups[row].cover_hash);
        }
    }
    else if (active == DEN_UI_SCREEN_ALBUMS)
    {
        /* §4.3's 3x2 window: refill the 32-row window when the visible rows
         * leave it, then only the tiles a person can see cost a cover. */
        uint32_t first = bridge->app->albums.first_row * DEN_UI_ALBUMS_COLS;
        uint32_t anchor = lb_window_anchor(bridge->app->albums.selected,
                                           first, DEN_UI_ALBUMS_PAGE,
                                           bridge->album_win_base,
                                           bridge->album_win_len,
                                           bridge->album_count);
        uint32_t i;

        if (anchor != bridge->album_win_base)
        {
            lb_fill_album_window(bridge, anchor);
            changed = 1;
        }
        for (i = 0u; i < DEN_UI_ALBUMS_PAGE; ++i)
        {
            uint32_t row = first + i;

            if (row >= bridge->album_count)
                break;
            if ((row < bridge->album_win_base)
                || (row >= bridge->album_win_base + bridge->album_win_len))
                continue;
            changed |= lb_fill_one_cover(
                bridge, &bridge->albums[row - bridge->album_win_base].cover_68,
                bridge->album_cover_hash[row - bridge->album_win_base]);
        }
    }
    else if (active == DEN_UI_SCREEN_ARTISTS)
    {
        uint32_t first = bridge->app->artists.first_row * DEN_UI_ARTISTS_COLS;
        uint32_t anchor = lb_window_anchor(
            bridge->app->artists.selected, first,
            DEN_UI_ARTISTS_COLS * DEN_UI_ARTISTS_ROWS,
            bridge->artist_win_base, bridge->artist_win_len,
            bridge->artist_count);

        if (anchor != bridge->artist_win_base)
        {
            lb_fill_artist_window(bridge, anchor);
            changed = 1;
        }
    }
    else if (active == DEN_UI_SCREEN_PLAYLISTS)
    {
        uint32_t first = bridge->app->playlists.first_row
                         * DEN_UI_PLAYLISTS_COLS;
        uint32_t i;

        for (i = 0u; i < (DEN_UI_PLAYLISTS_COLS * DEN_UI_PLAYLISTS_ROWS); ++i)
        {
            uint32_t row = first + i;

            if (row >= bridge->playlist_count)
                break;
            changed |= lb_fill_one_cover(
                bridge, &bridge->playlist_items[row].cover_68,
                bridge->playlist_data[row].cover_hash);
        }
    }
    else if (active == DEN_UI_SCREEN_PODCASTS)
    {
        uint32_t first = bridge->app->podcasts.first_row * DEN_UI_PODCASTS_COLS;
        uint32_t i;

        for (i = 0u; i < (DEN_UI_PODCASTS_COLS * DEN_UI_PODCASTS_ROWS); ++i)
        {
            uint32_t row = first + i;

            if (row >= bridge->podcast_count)
                break;
            changed |= lb_fill_one_cover(bridge, &bridge->podcasts[row].cover_68,
                                         bridge->podcast_groups[row].cover_hash);
            if (screen_changed != 0u)
            {
                /* A resume position is a log scan, so the list's "unplayed"
                 * dots are refreshed when a screen is entered and not on every
                 * idle pass. */
                lb_spoken_progress(bridge, 1u, row);
                changed = 1;
            }
        }
    }
    else if (active == DEN_UI_SCREEN_AUDIOBOOKS)
    {
        uint32_t first = bridge->app->audiobooks.first_row
                         * DEN_UI_AUDIOBOOKS_COLS;
        uint32_t i;

        for (i = 0u; i < (DEN_UI_AUDIOBOOKS_COLS * DEN_UI_AUDIOBOOKS_ROWS);
             ++i)
        {
            uint32_t row = first + i;

            if (row >= bridge->audiobook_count)
                break;
            changed |= lb_fill_one_cover(
                bridge, &bridge->audiobooks[row].cover_68,
                bridge->audiobook_groups[row].cover_hash);
            if (screen_changed != 0u)
            {
                lb_spoken_progress(bridge, 2u, row);
                changed = 1;
            }
        }
    }
    else if (active == DEN_UI_SCREEN_ALBUM_INFO)
    {
        uint32_t want = bridge->app->albums.selected;

        if ((den_ui_screen)bridge->last_screen == DEN_UI_SCREEN_ARTIST_DETAIL)
        {
            uint32_t global = 0u;

            if (lb_artist_row_global(bridge,
                                     bridge->app->artist_detail.selected,
                                     &global) != 0u)
            {
                want = global;
            }
            else
            {
                bridge->last_screen = (uint8_t)active;
                return changed;
            }
        }
        if (want >= bridge->album_count)
            want = 0u;
        if ((bridge->album_loaded == 0u)
            || (bridge->album_loaded_index != want))
        {
            lb_load_album(bridge, want);
            changed = 1;
        }
        else
        {
            uint32_t anchor = lb_window_anchor(
                bridge->app->album_info.selected, bridge->app->album_info.first,
                1u, bridge->album_tracks_base, bridge->album_tracks_len,
                bridge->album_track_count);

            if (anchor != bridge->album_tracks_base)
            {
                lb_fill_album_tracks_window(bridge, anchor);
                changed = 1;
            }
        }
    }
    else if (active == DEN_UI_SCREEN_ARTIST_DETAIL)
    {
        uint32_t want = bridge->app->artists.selected;

        if (want >= bridge->artist_count)
            want = 0u;
        if ((bridge->artist_loaded == 0u)
            || (bridge->artist_loaded_index != want))
        {
            lb_load_artist(bridge, want);
            changed = 1;
        }
        else
        {
            uint32_t anchor = lb_window_anchor(
                bridge->app->artist_detail.selected,
                bridge->app->artist_detail.first, 1u,
                bridge->artist_albums_base, bridge->artist_albums_len,
                bridge->artist_album_total);

            if (anchor != bridge->artist_albums_base)
            {
                lb_fill_artist_albums_window(bridge, anchor);
                changed = 1;
            }
        }
    }
    else if (active == DEN_UI_SCREEN_PLAYLIST_DETAIL)
    {
        uint32_t want = bridge->app->playlists.selected;

        if (want >= bridge->playlist_count)
            want = 0u;
        if ((bridge->playlist_loaded == 0u)
            || (bridge->playlist_loaded_index != want))
        {
            lb_load_playlist(bridge, want);
            changed = 1;
        }
        else
        {
            uint32_t anchor = lb_window_anchor(
                bridge->app->playlist_detail.selected,
                bridge->app->playlist_detail.first, 1u,
                bridge->playlist_tracks_base, bridge->playlist_tracks_len,
                bridge->playlist_track_count);

            if (anchor != bridge->playlist_tracks_base)
            {
                lb_fill_playlist_window(bridge, anchor);
                changed = 1;
            }
        }
    }
    else if (active == DEN_UI_SCREEN_PODCAST_DETAIL)
    {
        uint32_t want = bridge->app->podcasts.selected;

        if (want >= bridge->podcast_count)
            want = 0u;
        if ((bridge->podcast_loaded == 0u)
            || (bridge->podcast_loaded_index != want))
        {
            lb_load_podcast(bridge, want);
            changed = 1;
        }
        else
        {
            uint32_t anchor = lb_window_anchor(
                bridge->app->podcast_detail.selected,
                bridge->app->podcast_detail.first, 1u,
                bridge->podcast_episodes_base, bridge->podcast_episodes_len,
                bridge->podcast_episode_count);

            if (anchor != bridge->podcast_episodes_base)
            {
                lb_fill_podcast_window(bridge, anchor);
                changed = 1;
            }
        }
    }
    else if (active == DEN_UI_SCREEN_AUDIOBOOK_DETAIL)
    {
        uint32_t want = bridge->app->audiobooks.selected;

        if (want >= bridge->audiobook_count)
            want = 0u;
        if ((bridge->audiobook_loaded == 0u)
            || (bridge->audiobook_loaded_index != want))
        {
            lb_load_audiobook(bridge, want);
            changed = 1;
        }
        else
        {
            uint32_t anchor = lb_window_anchor(
                bridge->app->audiobook_detail.selected,
                bridge->app->audiobook_detail.first, 1u,
                bridge->audiobook_chapters_base, bridge->audiobook_chapters_len,
                bridge->audiobook_chapter_count);

            if (anchor != bridge->audiobook_chapters_base)
            {
                lb_fill_audiobook_window(bridge, anchor);
                changed = 1;
            }
        }
    }

    bridge->last_screen = (uint8_t)active;
    return changed;
}

static const den_model_track *lb_loaded_tracks(const den_library_bridge *b,
                                               uint8_t loaded, uint32_t n,
                                               const den_model_track *refs,
                                               uint32_t *count)
{
    if ((b == NULL) || (loaded == 0u))
    {
        if (count != NULL)
            *count = 0u;
        return NULL;
    }
    if (count != NULL)
        *count = n;
    return refs;
}

const den_model_track *den_library_bridge_album_tracks(
    const den_library_bridge *bridge, uint32_t *count)
{
    return (bridge == NULL)
               ? lb_loaded_tracks(NULL, 0u, 0u, NULL, count)
               : lb_loaded_tracks(bridge, bridge->album_loaded,
                                  bridge->album_tracks_len, bridge->album_refs,
                                  count);
}

const den_model_track *den_library_bridge_playlist_tracks(
    const den_library_bridge *bridge, uint32_t *count)
{
    const den_library_playlist *list;

    if ((bridge == NULL) || (bridge->playlist_loaded == 0u)
        || (bridge->playlist_loaded_index >= bridge->playlist_count))
        return lb_loaded_tracks(NULL, 0u, 0u, NULL, count);
    list = &bridge->playlist_data[bridge->playlist_loaded_index];
    if (list->is_memory != 0u)
        return lb_loaded_tracks(bridge, bridge->playlist_loaded,
                                list->mem_len, list->refs, count);
    return lb_loaded_tracks(bridge, bridge->playlist_loaded,
                            list->cached_len, bridge->playlist_cache_refs,
                            count);
}

const den_model_track *den_library_bridge_podcast_tracks(
    const den_library_bridge *bridge, uint32_t *count)
{
    if ((bridge == NULL) || (bridge->podcast_loaded == 0u)
        || (bridge->podcast_loaded_index >= bridge->podcast_count))
        return lb_loaded_tracks(NULL, 0u, 0u, NULL, count);
    return lb_loaded_tracks(
        bridge, bridge->podcast_loaded,
        bridge->podcast_groups[bridge->podcast_loaded_index].count,
        bridge->podcast_groups[bridge->podcast_loaded_index].refs, count);
}

const den_model_track *den_library_bridge_audiobook_tracks(
    const den_library_bridge *bridge, uint32_t *count)
{
    if ((bridge == NULL) || (bridge->audiobook_loaded == 0u)
        || (bridge->audiobook_loaded_index >= bridge->audiobook_count))
        return lb_loaded_tracks(NULL, 0u, 0u, NULL, count);
    return lb_loaded_tracks(
        bridge, bridge->audiobook_loaded,
        bridge->audiobook_groups[bridge->audiobook_loaded_index].count,
        bridge->audiobook_groups[bridge->audiobook_loaded_index].refs, count);
}

uint32_t den_library_bridge_track_count(const den_library_bridge *bridge)
{
    if ((bridge == NULL) || (bridge->open == 0u))
        return 0u;
    return bridge->library.counts.tracks;
}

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
           lb_spoken_kind(prefix) == 0u;
}

den_err den_library_bridge_build_duration(den_library_bridge *bridge,
    uint16_t target_minutes, den_model_track *tracks, uint32_t capacity,
    uint32_t *out_total_ms, uint32_t *out_count)
{
    uint32_t target = (uint32_t)target_minutes * 60000u;
    uint32_t records = den_library_bridge_track_count(bridge);
    uint32_t scanned = lb_min_u32(records, DEN_LIBRARY_DURATION_SCAN);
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

uint32_t den_library_bridge_album_track_count(
    const den_library_bridge *bridge)
{
    if ((bridge == NULL) || (bridge->album_loaded == 0u))
        return 0u;
    return bridge->album_track_count;
}

uint32_t den_library_bridge_copy_album_tracks(den_library_bridge *bridge,
                                              uint32_t start,
                                              den_model_track *out,
                                              uint32_t max_count)
{
    uint32_t n;
    uint32_t i;

    if ((bridge == NULL) || (out == NULL) || (max_count == 0u)
        || (bridge->album_loaded == 0u) || (start >= bridge->album_track_count))
        return 0u;
    n = lb_min_u32(max_count, bridge->album_track_count - start);
    for (i = 0u; i < n; ++i)
    {
        den_model_track track = DEN_MODEL_TRACK_NONE;

        if (den_model_library_order_track(
                &bridge->library, DEN_MODEL_LIBRARY_ORDER_ALBUM,
                bridge->album_order_first + start + i, &track)
            != DEN_MODEL_LIBRARY_OK)
            return i;
        out[i] = track;
    }
    return n;
}

uint32_t den_library_bridge_playlist_track_count(
    const den_library_bridge *bridge)
{
    if ((bridge == NULL) || (bridge->playlist_loaded == 0u)
        || (bridge->playlist_loaded_index >= bridge->playlist_count))
        return 0u;
    return bridge->playlist_data[bridge->playlist_loaded_index].track_count;
}

uint32_t den_library_bridge_copy_playlist_tracks(den_library_bridge *bridge,
                                                 uint32_t start,
                                                 den_model_track *out,
                                                 uint32_t max_count)
{
    if ((bridge == NULL) || (bridge->playlist_loaded == 0u))
        return 0u;
    return lb_playlist_copy_range(bridge, bridge->playlist_loaded_index,
                                  start, out, max_count, NULL);
}

uint32_t den_library_bridge_podcast_track_count(
    const den_library_bridge *bridge)
{
    if ((bridge == NULL) || (bridge->podcast_loaded == 0u)
        || (bridge->podcast_loaded_index >= bridge->podcast_count))
        return 0u;
    return bridge->podcast_groups[bridge->podcast_loaded_index].total;
}

uint32_t den_library_bridge_copy_podcast_tracks(den_library_bridge *bridge,
                                                uint32_t start,
                                                den_model_track *out,
                                                uint32_t max_count)
{
    const den_library_spoken_group *group;
    uint32_t n;
    uint32_t i;

    if ((bridge == NULL) || (out == NULL) || (max_count == 0u)
        || (bridge->podcast_loaded == 0u)
        || (bridge->podcast_loaded_index >= bridge->podcast_count))
        return 0u;
    group = &bridge->podcast_groups[bridge->podcast_loaded_index];
    if ((group->refs == NULL) || (start >= group->count))
        return 0u;
    n = lb_min_u32(max_count, group->count - start);
    for (i = 0u; i < n; ++i)
        out[i] = group->refs[start + i];
    return n;
}

uint32_t den_library_bridge_audiobook_track_count(
    const den_library_bridge *bridge)
{
    if ((bridge == NULL) || (bridge->audiobook_loaded == 0u)
        || (bridge->audiobook_loaded_index >= bridge->audiobook_count))
        return 0u;
    return bridge->audiobook_groups[bridge->audiobook_loaded_index].total;
}

uint32_t den_library_bridge_copy_audiobook_tracks(den_library_bridge *bridge,
                                                  uint32_t start,
                                                  den_model_track *out,
                                                  uint32_t max_count)
{
    const den_library_spoken_group *group;
    uint32_t n;
    uint32_t i;

    if ((bridge == NULL) || (out == NULL) || (max_count == 0u)
        || (bridge->audiobook_loaded == 0u)
        || (bridge->audiobook_loaded_index >= bridge->audiobook_count))
        return 0u;
    group = &bridge->audiobook_groups[bridge->audiobook_loaded_index];
    if ((group->refs == NULL) || (start >= group->count))
        return 0u;
    n = lb_min_u32(max_count, group->count - start);
    for (i = 0u; i < n; ++i)
        out[i] = group->refs[start + i];
    return n;
}

int den_library_bridge_track_info(den_library_bridge *bridge,
                                  den_model_track track,
                                  struct den_model_library_track_info *info)
{
    if ((bridge == NULL) || (bridge->open == 0u) || (info == NULL))
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    return den_model_library_track(&bridge->library, track, info);
}

/* Normalize index-relative paths ("Music/a.flac") to a rooted HFS+ path
 * ("/Music/a.flac") because den_hfs_filesystem_open_file requires a leading '/'. */
static int lb_open_hfs_path(den_library_bridge *bridge, const char *path,
                            struct den_hfs_file *out)
{
    char rooted[513];
    uint32_t i;

    if (path[0] == '/')
    {
        return den_hfs_filesystem_open_file(&bridge->filesystem, path, out);
    }
    rooted[0] = '/';
    for (i = 0u; path[i] != '\0'; ++i)
    {
        if ((i + 2u) > (uint32_t)sizeof rooted)
            return DEN_HFS_ERR_ARGUMENT;
        rooted[i + 1u] = path[i];
    }
    rooted[i + 1u] = '\0';
    return den_hfs_filesystem_open_file(&bridge->filesystem, rooted, out);
}

int den_library_bridge_track_source(den_library_bridge *bridge,
                                    den_model_track track,
                                    den_library_read_fn *read, void **context,
                                    uint64_t *length)
{
    char path[512];

    if ((bridge == NULL) || (read == NULL) || (context == NULL)
        || (length == NULL) || (bridge->has_filesystem == 0u))
        return -1;
    if (den_model_library_path(&bridge->library, track, path, sizeof path)
        != DEN_MODEL_LIBRARY_OK)
        return -1;
    if (lb_open_hfs_path(bridge, path, &bridge->track_file) != DEN_HFS_OK)
        return -1;
    *read = den_hfs_index_read;
    *context = &bridge->track_file;
    *length = bridge->track_file.size;
    return 0;
}

void den_library_bridge_close(den_library_bridge *bridge)
{
    if (bridge == NULL)
        return;
    if (bridge->app != NULL)
        den_ui_now_playing_set_liner_note(&bridge->app->ui_router.now_playing, NULL);
    den_library_bridge_init(bridge, bridge->app);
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
        uint32_t n = lb_min_u32(total - base, DEN_INDEX_HASH_BATCH);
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

static uint8_t lb_ladder_char(const char *label)
{
    char c;

    if ((label == NULL) || (label[0] == '\0'))
        return 0u;
    c = label[0];
    if ((c >= 'a') && (c <= 'z'))
        c = (char)(c - ('a' - 'A'));
    if ((c >= 'A') && (c <= 'Z'))
        return (uint8_t)c;
    return (uint8_t)'#';
}

uint8_t den_library_bridge_active_ladder_letter(
    const den_library_bridge *bridge)
{
    den_ui_screen active;

    if ((bridge == NULL) || (bridge->app == NULL))
        return 0u;
    active = bridge->app->ui_router.active;
    switch (active)
    {
    case DEN_UI_SCREEN_ALBUMS:
        if ((bridge->app->albums.selected >= bridge->album_win_base)
            && (bridge->app->albums.selected
                < bridge->album_win_base + bridge->album_win_len))
            return lb_ladder_char(bridge->albums[bridge->app->albums.selected
                                                 - bridge->album_win_base]
                                      .title);
        break;
    case DEN_UI_SCREEN_ARTISTS:
        if ((bridge->app->artists.selected >= bridge->artist_win_base)
            && (bridge->app->artists.selected
                < bridge->artist_win_base + bridge->artist_win_len))
            return lb_ladder_char(bridge->artists[bridge->app->artists.selected
                                                  - bridge->artist_win_base]
                                      .name);
        break;
    case DEN_UI_SCREEN_PLAYLISTS:
        if (bridge->app->playlists.selected < bridge->app->playlists.count)
            return lb_ladder_char(
                bridge->app->playlists.items[bridge->app->playlists.selected]
                    .title);
        break;
    case DEN_UI_SCREEN_PODCASTS:
        if (bridge->app->podcasts.selected < bridge->app->podcasts.count)
            return lb_ladder_char(
                bridge->app->podcasts.items[bridge->app->podcasts.selected]
                    .title);
        break;
    case DEN_UI_SCREEN_AUDIOBOOKS:
        if (bridge->app->audiobooks.selected < bridge->app->audiobooks.count)
            return lb_ladder_char(
                bridge->app->audiobooks.items[bridge->app->audiobooks.selected]
                    .title);
        break;
    default:
        break;
    }
    return 0u;
}

void den_library_bridge_set_lrc_reader(den_library_bridge *bridge,
                                       den_library_lrc_read_fn fn,
                                       void *context)
{
    if (bridge == NULL)
        return;
    bridge->lrc_read = fn;
    bridge->lrc_context = context;
}

static int lb_parse_u32_digits(const char *s, size_t max_len, size_t *pos,
                               uint32_t *out, uint32_t *digits)
{
    uint32_t v = 0u;
    uint32_t n = 0u;

    while ((*pos < max_len) && (s[*pos] >= '0') && (s[*pos] <= '9'))
    {
        if (n < 6u)
        {
            v = (v * 10u) + (uint32_t)(s[*pos] - '0');
        }
        n++;
        (*pos)++;
    }
    if (n == 0u)
        return 0;
    *out = v;
    *digits = n;
    return 1;
}

static int lb_parse_lrc_tag(const char *s, size_t len, size_t *pos,
                            uint32_t *out_ms)
{
    size_t p = *pos;
    uint32_t mins = 0u;
    uint32_t secs = 0u;
    uint32_t frac = 0u;
    uint32_t nd = 0u;
    uint32_t frac_ms = 0u;

    if ((p >= len) || (s[p] != '['))
        return 0;
    p++;
    if (!lb_parse_u32_digits(s, len, &p, &mins, &nd))
        return 0;
    if ((p >= len) || (s[p] != ':'))
        return 0;
    p++;
    if (!lb_parse_u32_digits(s, len, &p, &secs, &nd))
        return 0;
    if ((p < len) && ((s[p] == '.') || (s[p] == ':')))
    {
        p++;
        if (!lb_parse_u32_digits(s, len, &p, &frac, &nd))
            return 0;
        if (nd == 1u)
            frac_ms = frac * 100u;
        else if (nd == 2u)
            frac_ms = frac * 10u;
        else
            frac_ms = (nd == 3u) ? frac : 0u;
    }
    if ((p >= len) || (s[p] != ']'))
        return 0;
    p++;
    *pos = p;
    *out_ms = ((mins * 60u) + secs) * 1000u + frac_ms;
    return 1;
}

static void lb_insert_lyric(den_library_bridge *b, uint32_t ms,
                            const char *text, size_t tlen)
{
    uint32_t pos;
    uint32_t i;

    if (b->lyric_count >= DEN_LIBRARY_LYRIC_LINES_MAX)
        return;
    pos = b->lyric_count;
    while ((pos > 0u) && (b->lyric_times_ms[pos - 1u] > ms))
    {
        pos--;
    }
    for (i = b->lyric_count; i > pos; --i)
    {
        b->lyric_times_ms[i] = b->lyric_times_ms[i - 1u];
        lb_copy(b->lyric_lines[i], DEN_LIBRARY_LYRIC_LINE_BYTES,
                b->lyric_lines[i - 1u]);
    }
    b->lyric_times_ms[pos] = ms;
    {
        size_t n = (tlen < (size_t)(DEN_LIBRARY_LYRIC_LINE_BYTES - 1u))
                       ? tlen
                       : (size_t)(DEN_LIBRARY_LYRIC_LINE_BYTES - 1u);
        size_t k;

        for (k = 0u; k < n; ++k)
            b->lyric_lines[pos][k] = text[k];
        b->lyric_lines[pos][n] = '\0';
    }
    b->lyric_count++;
}

int den_library_bridge_parse_lrc(den_library_bridge *bridge, const char *data,
                                 size_t length)
{
    size_t pos = 0u;
    uint32_t i;

    if (bridge == NULL)
        return DEN_ERR_ARGUMENT;
    bridge->lyric_count = 0u;
    if ((data == NULL) || (length == 0u))
        return DEN_OK;

    if ((length >= 3u) && ((uint8_t)data[0] == 0xEFu)
        && ((uint8_t)data[1] == 0xBBu) && ((uint8_t)data[2] == 0xBFu))
    {
        pos = 3u;
    }

    while (pos < length)
    {
        size_t line_end = pos;
        uint32_t tag_ms[4];
        uint32_t tag_count = 0u;
        size_t scan_p = pos;

        while ((line_end < length) && (data[line_end] != '\n')
               && (data[line_end] != '\r'))
        {
            line_end++;
        }

        while ((tag_count < 4u)
               && lb_parse_lrc_tag(data, line_end, &scan_p,
                                   &tag_ms[tag_count]))
        {
            tag_count++;
        }

        if (tag_count > 0u)
        {
            size_t tstart = scan_p;
            size_t tend = line_end;
            uint32_t t;

            while ((tstart < tend)
                   && ((data[tstart] == ' ') || (data[tstart] == '\t')))
                tstart++;
            while ((tend > tstart)
                   && ((data[tend - 1u] == ' ') || (data[tend - 1u] == '\t')))
                tend--;
            if (tend > tstart)
            {
                for (t = 0u; t < tag_count; ++t)
                {
                    lb_insert_lyric(bridge, tag_ms[t], &data[tstart],
                                    tend - tstart);
                }
            }
        }

        pos = line_end;
        while ((pos < length)
               && ((data[pos] == '\r') || (data[pos] == '\n')))
        {
            pos++;
        }
    }

    for (i = 0u; i < bridge->lyric_count; ++i)
    {
        bridge->lyric_ptrs[i] = bridge->lyric_lines[i];
    }
    return DEN_OK;
}

int den_library_bridge_load_lrc(den_library_bridge *bridge,
                                den_model_track track)
{
    char path[512];
    char lrc_path[512];
    uint32_t last_dot = 0u;
    uint32_t last_slash = 0u;
    uint32_t i = 0u;
    size_t got = 0u;

    if (bridge == NULL)
        return DEN_ERR_ARGUMENT;
    bridge->lyric_count = 0u;
    if ((bridge->open == 0u) || (track == DEN_MODEL_TRACK_NONE))
        return -1;
    if (den_model_library_path(&bridge->library, track, path, sizeof path)
        != DEN_MODEL_LIBRARY_OK)
        return -1;

    while ((path[i] != '\0') && (i + 5u < sizeof lrc_path))
    {
        lrc_path[i] = path[i];
        if (path[i] == '/')
            last_slash = i + 1u;
        if (path[i] == '.')
            last_dot = i;
        ++i;
    }
    if ((last_dot > last_slash) && (last_dot + 5u <= sizeof lrc_path))
        i = last_dot;
    if (i + 5u > sizeof lrc_path)
        return -1;
    lrc_path[i] = '.';
    lrc_path[i + 1u] = 'l';
    lrc_path[i + 2u] = 'r';
    lrc_path[i + 3u] = 'c';
    lrc_path[i + 4u] = '\0';

    if (bridge->lrc_read != NULL)
    {
        if (bridge->lrc_read(bridge->lrc_context, lrc_path, bridge->lrc_scratch,
                             sizeof bridge->lrc_scratch, &got)
            != 0)
        {
            return -1;
        }
    }
    else if (bridge->has_filesystem != 0u)
    {
        if (lb_open_hfs_path(bridge, lrc_path, &bridge->aux_file)
            != DEN_HFS_OK)
        {
            return -1;
        }
        {
            size_t want =
                (bridge->aux_file.size < (uint64_t)sizeof bridge->lrc_scratch)
                    ? (size_t)bridge->aux_file.size
                    : sizeof bridge->lrc_scratch;
            if (den_hfs_file_read(&bridge->aux_file, 0u, bridge->lrc_scratch,
                                  want, &got)
                != DEN_HFS_OK)
            {
                return -1;
            }
        }
    }
    else
    {
        return -1;
    }
    return den_library_bridge_parse_lrc(bridge, bridge->lrc_scratch, got);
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
