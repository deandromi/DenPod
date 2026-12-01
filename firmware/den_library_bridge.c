/* den_library_bridge.c — see den_library_bridge.h.
 *
 * The reading order is the layer order, and each step refuses before the next
 * starts: mount the volume, bind the index file, open the reader, fill the
 * cache, open the library. A refusal anywhere leaves this bridge closed, and
 * the screens are never pointed at a half-built table.
 *
 * Every integer that reaches a screen is formatted here, not by printf: this
 * image is -nostdlib and the divisors are constants, so the compiler folds them
 * into multiplies and no divide helper is pulled in.
 */
#include "den_library_bridge.h"

#include <stddef.h>

/* A plain copy with a guaranteed terminator; `capacity` includes it. */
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

/* value in decimal, then `suffix`. Returns nothing; the buffer is always
 * terminated. */
static void lb_count_text(char *out, uint32_t capacity, uint32_t value,
                          const char *suffix)
{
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

static void lb_bind_screens(den_library_bridge *b)
{
    den_app *app = b->app;

    if (app == NULL)
        return;

    den_ui_albums_init(&app->albums, b->albums, b->album_count);
    app->albums.count_text = b->album_count_text;
    den_ui_artists_init(&app->artists, b->artists, b->artist_count);
    app->artists.count_text = b->artist_count_text;
    den_ui_recent_init(&app->recent, b->recent, b->recent_count);
    app->recent.count_text = b->recent_count_text;

    /* The router's pointers are the program's own structs, set once in
     * app_enter_loop. Nothing here replaces them, so a refresh keeps the
     * router pointed at the same object it drew a moment ago. */
}

static void lb_build_albums(den_library_bridge *b)
{
    struct den_model_library_view view;
    uint32_t i = 0u;

    b->album_count = 0u;
    if (den_model_library_begin(&b->library, DEN_MODEL_LIBRARY_ALBUMS, &view)
        != 0)
        return;

    while (i < DEN_LIBRARY_ALBUMS_MAX)
    {
        struct den_model_library_entry *entry = &b->album_entries[i];
        int next = den_model_library_next(&b->library, &view, entry);

        if (next <= 0)
            break;

        lb_copy(b->album_titles[i], DEN_LIBRARY_ALBUM_TITLE_BYTES,
                "Untitled");
        if (den_model_library_album_name(&b->library, entry->track,
                                         b->album_titles[i],
                                         DEN_LIBRARY_ALBUM_TITLE_BYTES)
            != DEN_MODEL_LIBRARY_OK)
        {
            /* The accessor refuses rather than truncating; keep the stand-in
             * already in the buffer. */
            lb_copy(b->album_titles[i], DEN_LIBRARY_ALBUM_TITLE_BYTES,
                    "Untitled");
        }
        lb_copy(b->album_artists[i], DEN_LIBRARY_ALBUM_ARTIST_BYTES, "");
        if (den_model_library_artist_name(&b->library, entry->track,
                                          b->album_artists[i],
                                          DEN_LIBRARY_ALBUM_ARTIST_BYTES)
            != DEN_MODEL_LIBRARY_OK)
        {
            lb_copy(b->album_artists[i], DEN_LIBRARY_ALBUM_ARTIST_BYTES,
                    "Unknown");
        }

        b->albums[i].title = b->album_titles[i];
        b->albums[i].artist = b->album_artists[i];
        b->albums[i].cover_68 = NULL;
        b->albums[i].cover_kind = (uint8_t)(i % 6u);
        ++i;
    }
    b->album_count = i;
    lb_count_text(b->album_count_text, (uint32_t)sizeof b->album_count_text,
                  b->album_count, NULL);
}

static void lb_build_artists(den_library_bridge *b)
{
    struct den_model_library_view view;
    uint32_t i = 0u;

    b->artist_count = 0u;
    if (den_model_library_begin(&b->library, DEN_MODEL_LIBRARY_ARTISTS, &view)
        != 0)
        return;

    while (i < DEN_LIBRARY_ARTISTS_MAX)
    {
        struct den_model_library_entry *entry = &b->artist_entries[i];
        int next = den_model_library_next(&b->library, &view, entry);

        if (next <= 0)
            break;

        lb_copy(b->artist_names[i], DEN_LIBRARY_ARTIST_NAME_BYTES, "Unknown");
        if (den_model_library_artist_name(&b->library, entry->track,
                                          b->artist_names[i],
                                          DEN_LIBRARY_ARTIST_NAME_BYTES)
            != DEN_MODEL_LIBRARY_OK)
        {
            lb_copy(b->artist_names[i], DEN_LIBRARY_ARTIST_NAME_BYTES,
                    "Unknown");
        }
        lb_count_text(b->artist_metas[i],
                      (uint32_t)sizeof b->artist_metas[i], entry->tracks,
                      " tracks");

        b->artists[i].name = b->artist_names[i];
        b->artists[i].meta = b->artist_metas[i];
        b->artists[i].monogram = NULL;
        ++i;
    }
    b->artist_count = i;
    lb_count_text(b->artist_count_text, (uint32_t)sizeof b->artist_count_text,
                  b->artist_count, NULL);
}

/* §9.9's index carries no "added date" — the record has no such field — so a
 * Recently added screen cannot be filled from a fact the index does not hold.
 * This projects the album order, and says so here rather than inventing a
 * recency the file never wrote. */
static void lb_build_recent(den_library_bridge *b)
{
    uint32_t i;
    uint32_t n = (b->album_count < DEN_LIBRARY_RECENT_MAX) ? b->album_count
                                                           : DEN_LIBRARY_RECENT_MAX;

    for (i = 0u; i < n; ++i)
    {
        lb_copy(b->recent_titles[i], DEN_LIBRARY_ALBUM_TITLE_BYTES,
                b->album_titles[i]);
        lb_copy(b->recent_metas[i], DEN_LIBRARY_ALBUM_ARTIST_BYTES,
                b->album_artists[i]);
        b->recent[i].title = b->recent_titles[i];
        b->recent[i].meta = b->recent_metas[i];
        b->recent[i].cover_20 = NULL;
        b->recent[i].cover_kind = (uint8_t)(i % 6u);
    }
    b->recent_count = n;
    lb_count_text(b->recent_count_text, (uint32_t)sizeof b->recent_count_text,
                  b->recent_count, NULL);
}

static void lb_build(den_library_bridge *b)
{
    struct den_model_library_counts counts;

    lb_build_albums(b);
    lb_build_artists(b);
    lb_build_recent(b);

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

static void lb_load_album(den_library_bridge *b, uint32_t index)
{
    struct den_model_library_entry *entry;
    uint32_t limit;
    uint32_t i;

    if (index >= b->album_count)
        index = 0u;
    entry = &b->album_entries[index];

    lb_copy(b->album_meta_title, DEN_LIBRARY_META_BYTES,
            b->album_titles[index]);
    lb_copy(b->album_meta_artist, DEN_LIBRARY_META_BYTES,
            b->album_artists[index]);
    lb_count_text(b->album_meta_line1, DEN_LIBRARY_META_BYTES, entry->tracks,
                  " tracks");
    b->album_meta_line2[0] = '\0';

    b->album_meta.title = b->album_meta_title;
    b->album_meta.artist = b->album_meta_artist;
    b->album_meta.line1 = b->album_meta_line1;
    b->album_meta.line2 = b->album_meta_line2;
    b->album_meta.cover_68 = NULL;
    b->album_meta.cover_kind = (uint8_t)(index % 6u);

    limit = (entry->tracks < DEN_LIBRARY_TRACKS_MAX) ? entry->tracks
                                                     : DEN_LIBRARY_TRACKS_MAX;
    for (i = 0u; i < limit; ++i)
    {
        den_model_track track = DEN_MODEL_TRACK_NONE;
        struct den_model_library_track_info info;

        if (den_model_library_order_track(&b->library,
                                          DEN_MODEL_LIBRARY_ORDER_ALBUM,
                                          entry->first + i,
                                          &track) != DEN_MODEL_LIBRARY_OK)
            break;
        if (den_model_library_track(&b->library, track, &info)
            != DEN_MODEL_LIBRARY_OK)
            break;

        lb_count_text(b->track_numbers[i],
                      (uint32_t)sizeof b->track_numbers[i], info.number,
                      NULL);
        lb_copy(b->track_titles[i], DEN_LIBRARY_TRACK_TITLE_BYTES, "");
        if (den_model_library_title(&b->library, track, b->track_titles[i],
                                    DEN_LIBRARY_TRACK_TITLE_BYTES)
            != DEN_MODEL_LIBRARY_OK)
        {
            lb_copy(b->track_titles[i], DEN_LIBRARY_TRACK_TITLE_BYTES,
                    "Untitled");
        }
        lb_duration_text(b->track_durations[i],
                         (uint32_t)sizeof b->track_durations[i],
                         info.duration_ms);

        b->album_tracks[i].number = b->track_numbers[i];
        b->album_tracks[i].title = b->track_titles[i];
        b->album_tracks[i].duration = b->track_durations[i];
        b->album_refs[i] = track;
    }
    b->album_track_count = i;

    if (b->app != NULL)
    {
        den_ui_album_info_init(&b->app->album_info, &b->album_meta,
                               b->album_tracks, b->album_track_count);
    }
    b->album_loaded = 1u;
    b->album_loaded_index = index;
}

static uint32_t lb_global_album_of(const den_library_bridge *b,
                                   const struct den_model_library_entry *entry)
{
    uint32_t i;

    for (i = 0u; i < b->album_count; ++i)
    {
        if ((b->album_entries[i].first == entry->first)
            && (b->album_entries[i].id == entry->id))
            return i;
    }
    return 0u;
}

static void lb_load_artist(den_library_bridge *b, uint32_t index)
{
    struct den_model_library_artist_albums cursor;
    struct den_model_library_entry *artist;
    uint32_t i = 0u;

    if (index >= b->artist_count)
        index = 0u;
    artist = &b->artist_entries[index];

    lb_copy(b->artist_meta_name, DEN_LIBRARY_META_BYTES,
            b->artist_names[index]);
    lb_count_text(b->artist_meta_line1, DEN_LIBRARY_META_BYTES,
                  artist->tracks, " tracks");
    b->artist_meta_line2[0] = '\0';
    b->artist_meta.name = b->artist_meta_name;
    b->artist_meta.monogram = NULL;
    b->artist_meta.line1 = b->artist_meta_line1;
    b->artist_meta.line2 = b->artist_meta_line2;

    if (den_model_library_artist_albums_begin(&b->library, artist->track,
                                              &cursor)
        == DEN_MODEL_LIBRARY_OK)
    {
        while (i < DEN_LIBRARY_TRACKS_MAX)
        {
            struct den_model_library_entry entry;
            int next = den_model_library_artist_albums_next(&b->library,
                                                            &cursor, &entry);

            if (next <= 0)
                break;

            lb_copy(b->artist_album_titles[i], DEN_LIBRARY_ALBUM_TITLE_BYTES,
                    "Untitled");
            if (den_model_library_album_name(&b->library, entry.track,
                                             b->artist_album_titles[i],
                                             DEN_LIBRARY_ALBUM_TITLE_BYTES)
                != DEN_MODEL_LIBRARY_OK)
            {
                lb_copy(b->artist_album_titles[i],
                        DEN_LIBRARY_ALBUM_TITLE_BYTES, "Untitled");
            }
            lb_count_text(b->artist_album_metas[i],
                          (uint32_t)sizeof b->artist_album_metas[i],
                          entry.tracks, " tracks");

            b->artist_albums[i].title = b->artist_album_titles[i];
            b->artist_albums[i].meta = b->artist_album_metas[i];
            b->artist_albums[i].cover_20 = NULL;
            b->artist_albums[i].cover_kind = (uint8_t)(i % 6u);
            b->artist_album_global[i] = lb_global_album_of(b, &entry);
            ++i;
        }
    }

    if (b->app != NULL)
    {
        den_ui_artist_detail_init(&b->app->artist_detail, &b->artist_meta,
                                  b->artist_albums, i);
    }
    b->artist_loaded = 1u;
    b->artist_loaded_index = index;
}

void den_library_bridge_init(den_library_bridge *bridge, den_app *app)
{
    if (bridge == NULL)
        return;
    bridge->app = app;
    bridge->open = 0u;
    bridge->has_filesystem = 0u;
    bridge->album_loaded = 0u;
    bridge->artist_loaded = 0u;
    bridge->album_count = 0u;
    bridge->artist_count = 0u;
    bridge->recent_count = 0u;
    bridge->album_track_count = 0u;
    bridge->last_screen = (uint8_t)DEN_UI_SCREEN_ROOT;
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

    bridge->read = read;
    bridge->read_context = context;
    bridge->read_length = length;
    bridge->open = 1u;
    bridge->album_loaded = 0u;
    bridge->artist_loaded = 0u;
    lb_build(bridge);
    return DEN_OK;
}

den_err den_library_bridge_open_hfs(den_library_bridge *bridge,
                                    den_storage *storage)
{
    uint64_t base = 0u;
    uint64_t length = 0u;

    if ((bridge == NULL) || (storage == NULL))
        return DEN_ERR_ARGUMENT;
    bridge->has_filesystem = 0u;
    if (!den_storage_music_window(storage, &base, &length))
        return DEN_ERR_STATE;
    if (den_disk_init(&bridge->disk, &storage->ata, &storage->ident, base,
                      length, NULL, NULL) != 0)
        return DEN_ERR_STATE;
    if (den_hfs_filesystem_mount(&bridge->filesystem, den_disk_read,
                                 &bridge->disk, 0u, length,
                                 bridge->hfs_scratch,
                                 sizeof bridge->hfs_scratch)
        != DEN_HFS_OK)
        return DEN_ERR_STATE;
    if (den_hfs_filesystem_open_file(&bridge->filesystem, "/denpod-index",
                                     &bridge->index_file)
        != DEN_HFS_OK)
        return DEN_ERR_STATE;

    bridge->has_filesystem = 1u;
    return den_library_bridge_open_index(bridge, den_hfs_index_read,
                                         &bridge->index_file,
                                         bridge->index_file.size);
}

int den_library_bridge_service(den_library_bridge *bridge)
{
    den_ui_screen active;
    int changed = 0;

    if ((bridge == NULL) || (bridge->open == 0u) || (bridge->app == NULL))
        return 0;

    active = bridge->app->ui_router.active;
    if (active == DEN_UI_SCREEN_ALBUM_INFO)
    {
        uint32_t want = bridge->app->albums.selected;

        if ((den_ui_screen)bridge->last_screen == DEN_UI_SCREEN_ARTIST_DETAIL)
        {
            uint32_t row = bridge->app->artist_detail.selected;

            if (row < DEN_LIBRARY_TRACKS_MAX)
                want = bridge->artist_album_global[row];
        }
        else if ((den_ui_screen)bridge->last_screen == DEN_UI_SCREEN_RECENT)
        {
            want = bridge->app->recent.selected;
        }
        if (want >= bridge->album_count)
            want = 0u;
        if ((bridge->album_loaded == 0u)
            || (bridge->album_loaded_index != want))
        {
            lb_load_album(bridge, want);
            changed = 1;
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
    }

    bridge->last_screen = (uint8_t)active;
    return changed;
}

const den_model_track *den_library_bridge_album_tracks(
    const den_library_bridge *bridge, uint32_t *count)
{
    if ((bridge == NULL) || (bridge->album_loaded == 0u))
    {
        if (count != NULL)
            *count = 0u;
        return NULL;
    }
    if (count != NULL)
        *count = bridge->album_track_count;
    return bridge->album_refs;
}

int den_library_bridge_track_info(den_library_bridge *bridge,
                                  den_model_track track,
                                  struct den_model_library_track_info *info)
{
    if ((bridge == NULL) || (bridge->open == 0u) || (info == NULL))
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    return den_model_library_track(&bridge->library, track, info);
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
    if (den_hfs_filesystem_open_file(&bridge->filesystem, path,
                                     &bridge->track_file)
        != DEN_HFS_OK)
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
    bridge->open = 0u;
    bridge->has_filesystem = 0u;
    bridge->album_loaded = 0u;
    bridge->artist_loaded = 0u;
    bridge->album_count = 0u;
    bridge->artist_count = 0u;
    bridge->recent_count = 0u;
    bridge->album_track_count = 0u;
    if (bridge->app != NULL)
    {
        den_library_bridge_init(bridge, bridge->app);
    }
}
