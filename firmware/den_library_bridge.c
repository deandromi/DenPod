#include "den_library_bridge.h"

#include <stddef.h>

#include "den_library_service.h"
#include "den_library_sidecar.h"
#include "den_library_spoken.h"
#include "den_library_playlists.h"
#include "den_library_windows.h"


/* A plain copy with a guaranteed terminator; `capacity` includes it. A string
 * longer than the buffer keeps its first `capacity - 1` bytes: these buffers
 * are display text (a playlist's title, an episode's meta), never a path, so a
 * truncated label is a label and not a different track (§9.9's rule is about
 * paths). */
void den_library_text_copy(char *out, uint32_t capacity, const char *text)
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

uint8_t den_library_text_same(const char *a, const char *b)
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

char den_library_text_lower(char c)
{
    if ((c >= 'A') && (c <= 'Z'))
        return (char)(c - 'A' + 'a');
    return c;
}

/* A case-insensitive prefix. The prefixes this file asks about are ASCII, so
 * folding ASCII is the whole rule. */
uint8_t den_library_text_prefix(const char *text, const char *prefix)
{
    while (*prefix != '\0')
    {
        if (den_library_text_lower(*text) != *prefix)
            return 0u;
        ++text;
        ++prefix;
    }
    return 1u;
}

/* value in decimal, then `suffix`. Returns nothing; the buffer is always
 * terminated. The divisor is the constant ten (§1.2). */
void den_library_text_count(char *out, uint32_t capacity, uint32_t value,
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
void den_library_text_duration(char *out, uint32_t capacity, uint32_t ms)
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
 * or divide helper; den_library_text_spoken_total_add's cap keeps both operands safe. */
uint32_t den_library_text_udiv64(uint64_t numerator, uint64_t denominator)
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

uint8_t den_library_text_progress_255(uint64_t elapsed_ms, uint64_t duration_ms)
{
    uint32_t progress;

    if (duration_ms == 0u)
        return 0u;
    if (elapsed_ms >= duration_ms)
        return 255u;
    progress = den_library_text_udiv64(elapsed_ms * 255u, duration_ms);
    return (progress > 255u) ? 255u : (uint8_t)progress;
}

/* Spoken totals are accumulated in 64 bits. Cap them at UINT64_MAX / 255 so
 * the progress numerator cannot overflow and den_library_text_udiv64's remainder can always
 * shift left safely; real groups are many orders of magnitude below this cap. */
uint64_t den_library_text_spoken_total_add(uint64_t total, uint32_t value)
{
    const uint64_t cap = UINT64_MAX / 255u;

    if (total >= cap || (uint64_t)value > cap - total)
        return cap;
    return total + (uint64_t)value;
}

uint32_t den_library_text_min_u32(uint32_t a, uint32_t b)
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
uint32_t den_library_text_window_anchor(uint32_t selected, uint32_t first,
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

    bridge->sorted_end_valid = (uint8_t)(den_library_spoken_find_unsorted_start(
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
    den_library_windows_build(bridge);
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
        den_library_text_copy(bridge->error_code, sizeof bridge->error_code, "E-07");
        den_library_text_copy(bridge->error_title, sizeof bridge->error_title,
                "Music partition missing");
        den_library_text_copy(bridge->error_detail, sizeof bridge->error_detail,
                "Code E-07 - No music volume found");
        bridge->degraded = 1u;
        return DEN_ERR_STATE;
    }
    if (den_disk_init(&bridge->disk, &storage->ata, &storage->ident, base,
                      length, NULL, NULL) != 0)
    {
        den_library_text_copy(bridge->error_code, sizeof bridge->error_code, "E-04");
        den_library_text_copy(bridge->error_title, sizeof bridge->error_title,
                "Disk read timeout");
        den_library_text_copy(bridge->error_detail, sizeof bridge->error_detail,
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
        den_library_text_copy(bridge->error_code, sizeof bridge->error_code, "E-08");
        den_library_text_copy(bridge->error_title, sizeof bridge->error_title,
                "Volume unreadable");
        den_library_text_copy(bridge->error_detail, sizeof bridge->error_detail,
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
        den_library_text_copy(bridge->error_code, sizeof bridge->error_code, "E-08");
        den_library_text_copy(bridge->error_title, sizeof bridge->error_title,
                "Journal replay needed");
        den_library_text_copy(bridge->error_detail, sizeof bridge->error_detail,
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
        den_library_text_copy(bridge->error_code, sizeof bridge->error_code, "E-09");
        den_library_text_copy(bridge->error_title, sizeof bridge->error_title,
                "Index unavailable");
        den_library_text_copy(bridge->error_detail, sizeof bridge->error_detail,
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
        den_library_text_copy(bridge->error_code, sizeof bridge->error_code, "E-09");
        den_library_text_copy(bridge->error_title, sizeof bridge->error_title,
                "Index damaged");
        den_library_text_copy(bridge->error_detail, sizeof bridge->error_detail,
                "Code E-09 - /denpod-index unreadable");
        bridge->degraded = 1u;
        return err;
    }

    /* §9.10's covers and the playlist directory are both beside the music, on
     * the same mounted volume; a directory that is absent is an empty screen. */
    bridge->cover_read = den_library_sidecar_hfs_cover_read;
    bridge->cover_context = bridge;
    den_library_playlists_open_dir(bridge);
    return DEN_OK;
}

const den_model_track *den_library_bridge_loaded_tracks(const den_library_bridge *b,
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
               ? den_library_bridge_loaded_tracks(NULL, 0u, 0u, NULL, count)
               : den_library_bridge_loaded_tracks(bridge, bridge->album_loaded,
                                  bridge->album_tracks_len, bridge->album_refs,
                                  count);
}

const den_model_track *den_library_bridge_playlist_tracks(
    const den_library_bridge *bridge, uint32_t *count)
{
    const den_library_playlist *list;

    if ((bridge == NULL) || (bridge->playlist_loaded == 0u)
        || (bridge->playlist_loaded_index >= bridge->playlist_count))
        return den_library_bridge_loaded_tracks(NULL, 0u, 0u, NULL, count);
    list = &bridge->playlist_data[bridge->playlist_loaded_index];
    if (list->is_memory != 0u)
        return den_library_bridge_loaded_tracks(bridge, bridge->playlist_loaded,
                                list->mem_len, list->refs, count);
    return den_library_bridge_loaded_tracks(bridge, bridge->playlist_loaded,
                            list->cached_len, bridge->playlist_cache_refs,
                            count);
}

const den_model_track *den_library_bridge_podcast_tracks(
    const den_library_bridge *bridge, uint32_t *count)
{
    if ((bridge == NULL) || (bridge->podcast_loaded == 0u)
        || (bridge->podcast_loaded_index >= bridge->podcast_count))
        return den_library_bridge_loaded_tracks(NULL, 0u, 0u, NULL, count);
    return den_library_bridge_loaded_tracks(
        bridge, bridge->podcast_loaded,
        bridge->podcast_groups[bridge->podcast_loaded_index].count,
        bridge->podcast_groups[bridge->podcast_loaded_index].refs, count);
}

const den_model_track *den_library_bridge_audiobook_tracks(
    const den_library_bridge *bridge, uint32_t *count)
{
    if ((bridge == NULL) || (bridge->audiobook_loaded == 0u)
        || (bridge->audiobook_loaded_index >= bridge->audiobook_count))
        return den_library_bridge_loaded_tracks(NULL, 0u, 0u, NULL, count);
    return den_library_bridge_loaded_tracks(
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
    n = den_library_text_min_u32(max_count, bridge->album_track_count - start);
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
    return den_library_playlists_copy_range(bridge, bridge->playlist_loaded_index,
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
    n = den_library_text_min_u32(max_count, group->count - start);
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
    n = den_library_text_min_u32(max_count, group->count - start);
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
int den_library_bridge_hfs_path_open(den_library_bridge *bridge, const char *path,
                            struct den_hfs_file *out)
{
    /* A 511-byte indexed path may acquire .lrc and a leading slash. */
    char rooted[517];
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
    struct den_hfs_file file;

    if ((bridge == NULL) || (read == NULL) || (context == NULL)
        || (length == NULL) || (bridge->has_filesystem == 0u))
        return -1;
    if (den_model_library_path(&bridge->library, track, path, sizeof path)
        != DEN_MODEL_LIBRARY_OK)
        return -1;
    if (den_library_bridge_hfs_path_open(bridge, path, &file) != DEN_HFS_OK)
        return -1;
    bridge->track_file = file;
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

/* The public entry point stays here; the screen-specific work lives in
 * den_library_service.c so this composition root remains small. */
int den_library_bridge_service(den_library_bridge *bridge)
{
    if (bridge == NULL || bridge->open == 0u || bridge->app == NULL)
        return 0;
    return den_library_service_dispatch(bridge);
}
