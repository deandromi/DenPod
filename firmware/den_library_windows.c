#include "den_library_windows.h"

#include "den_library_sidecar.h"
#include "den_library_spoken.h"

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
void den_library_windows_fill_album_window(den_library_bridge *b, uint32_t base)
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
    len = den_library_text_min_u32(DEN_LIBRARY_WINDOW, total - base);
    for (i = 0u; i < len; ++i)
    {
        struct den_model_library_entry *entry = &b->album_entries[i];
        struct den_model_library_track_info info;
        uint32_t global = base + i;

        den_library_text_copy(b->album_titles[i], DEN_LIBRARY_ALBUM_TITLE_BYTES, "Untitled");
        den_library_text_copy(b->album_artists[i], DEN_LIBRARY_ALBUM_ARTIST_BYTES, "Unknown");
        b->album_cover_hash[i] = 0u;
        if (den_model_library_album_at(&b->library, global, entry)
            == DEN_MODEL_LIBRARY_OK)
        {
            if (den_library_bridge_display_album_name(
                    b, entry->track, b->album_titles[i],
                    DEN_LIBRARY_ALBUM_TITLE_BYTES)
                != DEN_MODEL_LIBRARY_OK)
            {
                den_library_text_copy(b->album_titles[i], DEN_LIBRARY_ALBUM_TITLE_BYTES,
                        "Untitled");
            }
            if (den_library_bridge_display_artist_name(
                    b, entry->track, b->album_artists[i],
                    DEN_LIBRARY_ALBUM_ARTIST_BYTES)
                != DEN_MODEL_LIBRARY_OK)
            {
                den_library_text_copy(b->album_artists[i], DEN_LIBRARY_ALBUM_ARTIST_BYTES,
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
    den_library_windows_fill_album_window(b, 0u);
    den_library_text_count(b->album_count_text, (uint32_t)sizeof b->album_count_text,
                  b->album_count, NULL);
}

/* Fill the artist window at `base` from den_model_library_artist_at;
 * `artist_count` is the whole total. */
void den_library_windows_fill_artist_window(den_library_bridge *b, uint32_t base)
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
    len = den_library_text_min_u32(DEN_LIBRARY_WINDOW, total - base);
    for (i = 0u; i < len; ++i)
    {
        struct den_model_library_entry *entry = &b->artist_entries[i];
        uint32_t global = base + i;

        den_library_text_copy(b->artist_names[i], DEN_LIBRARY_ARTIST_NAME_BYTES, "Unknown");
        den_library_text_copy(b->artist_metas[i], DEN_LIBRARY_ARTIST_META_BYTES, "");
        if (den_model_library_artist_at(&b->library, global, entry)
            == DEN_MODEL_LIBRARY_OK)
        {
            if (den_library_bridge_display_artist_name(
                    b, entry->track, b->artist_names[i],
                    DEN_LIBRARY_ARTIST_NAME_BYTES)
                != DEN_MODEL_LIBRARY_OK)
            {
                den_library_text_copy(b->artist_names[i], DEN_LIBRARY_ARTIST_NAME_BYTES,
                        "Unknown");
            }
            den_library_text_count(b->artist_metas[i],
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
    den_library_windows_fill_artist_window(b, 0u);
    den_library_text_count(b->artist_count_text,
                  (uint32_t)sizeof b->artist_count_text, b->artist_count,
                  NULL);
}

/* --- the tables, and the drill-downs ------------------------------------- */

void den_library_windows_build(den_library_bridge *b)
{
    struct den_model_library_counts counts;

    lb_build_albums(b);
    lb_build_artists(b);
    den_library_spoken_build(b);

    /* The table is capped; the header's meta is not. §9.9 counts the whole
     * collection, so the eyebrow says how many there are even when this arena
     * can only hold the first rows. */
    if (den_model_library_counts(&b->library, &counts) == DEN_MODEL_LIBRARY_OK)
    {
        den_library_text_count(b->album_count_text,
                      (uint32_t)sizeof b->album_count_text, counts.albums,
                      NULL);
        den_library_text_count(b->artist_count_text,
                      (uint32_t)sizeof b->artist_count_text, counts.artists,
                      NULL);
    }

    lb_bind_screens(b);
}

/* Fill the loaded album's track window at `base`: track metadata and display
 * text through the album order at order_first + base + i. The UI count stays
 * the album's whole total; tracks_base/tracks_window say which slice
 * `album_tracks[]` (and `album_refs[]`) holds. */
void den_library_windows_fill_album_tracks_window(den_library_bridge *b, uint32_t base)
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
    len = den_library_text_min_u32(DEN_LIBRARY_WINDOW, total - base);
    for (i = 0u; i < len; ++i)
    {
        den_model_track track = DEN_MODEL_TRACK_NONE;
        struct den_model_library_track_info info;

        den_library_text_copy(b->track_numbers[i],
                (uint32_t)sizeof b->track_numbers[i], "");
        den_library_text_copy(b->track_titles[i], DEN_LIBRARY_TRACK_TITLE_BYTES, "Untitled");
        den_library_text_copy(b->track_durations[i],
                (uint32_t)sizeof b->track_durations[i], "");
        if ((den_model_library_order_track(
                 &b->library, DEN_MODEL_LIBRARY_ORDER_ALBUM,
                 b->album_order_first + base + i, &track)
             == DEN_MODEL_LIBRARY_OK)
            && (den_model_library_track(&b->library, track, &info)
                == DEN_MODEL_LIBRARY_OK))
        {
            den_library_text_count(b->track_numbers[i],
                          (uint32_t)sizeof b->track_numbers[i],
                          info.number ? info.number : base+i+1u,
                          NULL);
            if (den_library_bridge_display_title(
                    b, track, b->track_titles[i], DEN_LIBRARY_TRACK_TITLE_BYTES)
                != DEN_MODEL_LIBRARY_OK)
            {
                den_library_text_copy(b->track_titles[i], DEN_LIBRARY_TRACK_TITLE_BYTES,
                        "Untitled");
            }
            den_library_text_duration(b->track_durations[i],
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

void den_library_windows_load_album(den_library_bridge *b, uint32_t index)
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

    den_library_text_copy(b->album_meta_title, DEN_LIBRARY_META_BYTES, "Untitled");
    if (den_library_bridge_display_album_name(b, entry->track,
                                              b->album_meta_title,
                                              DEN_LIBRARY_META_BYTES)
        != DEN_MODEL_LIBRARY_OK)
        den_library_text_copy(b->album_meta_title, DEN_LIBRARY_META_BYTES, "Untitled");
    den_library_text_copy(b->album_meta_artist, DEN_LIBRARY_META_BYTES, "");
    if (den_library_bridge_display_artist_name(b, entry->track,
                                               b->album_meta_artist,
                                               DEN_LIBRARY_META_BYTES)
        != DEN_MODEL_LIBRARY_OK)
        den_library_text_copy(b->album_meta_artist, DEN_LIBRARY_META_BYTES, "Unknown");
    den_library_text_count(b->album_meta_line1, DEN_LIBRARY_META_BYTES, entry->tracks,
                  " tracks");
    b->album_meta_line2[0] = '\0';

    b->album_meta.title = b->album_meta_title;
    b->album_meta.artist = b->album_meta_artist;
    b->album_meta.line1 = b->album_meta_line1;
    b->album_meta.line2 = b->album_meta_line2;
    b->album_meta.cover_68 = den_library_sidecar_cover68(b, b->album_loaded_cover_hash);
    b->album_meta.cover_kind = (uint8_t)(index % 6u);

    if (b->app != NULL)
    {
        den_ui_album_info_init(&b->app->album_info, &b->album_meta,
                               b->album_tracks, b->album_track_count);
    }
    den_library_windows_fill_album_tracks_window(b, 0u);
    b->album_loaded = 1u;
    b->album_loaded_index = index;
}

/* Fill the loaded artist's album window at `base` (logical, within the
 * artist's albums). Each row's exact global album index comes from
 * den_model_library_artist_album_at — no scan over the album window. */
void den_library_windows_fill_artist_albums_window(den_library_bridge *b, uint32_t base)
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
    len = den_library_text_min_u32(DEN_LIBRARY_WINDOW, total - base);
    for (i = 0u; i < len; ++i)
    {
        struct den_model_library_entry entry;
        uint32_t global = 0xFFFFFFFFu;

        den_library_text_copy(b->artist_album_titles[i], DEN_LIBRARY_ALBUM_TITLE_BYTES,
                "Untitled");
        den_library_text_copy(b->artist_album_metas[i],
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
                den_library_text_copy(b->artist_album_titles[i],
                        DEN_LIBRARY_ALBUM_TITLE_BYTES, "Untitled");
            }
            den_library_text_count(b->artist_album_metas[i],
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

void den_library_windows_load_artist(den_library_bridge *b, uint32_t index)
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

    den_library_text_copy(b->artist_meta_name, DEN_LIBRARY_META_BYTES, "Unknown");
    if (den_library_bridge_display_artist_name(b, artist->track,
                                               b->artist_meta_name,
                                               DEN_LIBRARY_META_BYTES)
        != DEN_MODEL_LIBRARY_OK)
        den_library_text_copy(b->artist_meta_name, DEN_LIBRARY_META_BYTES, "Unknown");
    den_library_text_count(b->artist_meta_line1, DEN_LIBRARY_META_BYTES,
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
    den_library_windows_fill_artist_albums_window(b, 0u);
    b->artist_loaded = 1u;
    b->artist_loaded_index = index;
}

int den_library_windows_fill_one_cover(den_library_bridge *b, const den_rgb565 **slot,
                             uint64_t content_hash)
{
    const den_rgb565 *cover = den_library_sidecar_cover68(b, content_hash);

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
uint8_t den_library_windows_artist_row_global(den_library_bridge *b, uint32_t row,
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
