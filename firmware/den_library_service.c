#include "den_library_service.h"

#include "den_library_playlists.h"
#include "den_library_spoken.h"
#include "den_library_windows.h"

/* Each handler owns one screen's service pass. The dispatcher below only
 * selects the handler and records the screen transition; no screen's window
 * or cover policy is hidden in a shared conditional chain. */

static int service_root(den_library_bridge *b)
{
    const den_ui_root *home;
    unsigned index;
    unsigned row;

    if (b->app->light_off || b->app->panel_asleep)
        return 0;
    home = &b->app->ui_router.root;
    index = home->preview_index;
    if (home->selected == DEN_UI_ROOT_ALBUMS && b->album_win_len != 0u)
    {
        row = den_ui_router_preview_slot(index, b->album_win_len, 0u, 0u);
        return den_library_windows_fill_one_cover(
            b, &b->albums[row].cover_68, b->album_cover_hash[row]);
    }
    if (home->selected == DEN_UI_ROOT_PLAYLISTS && b->playlist_count != 0u)
    {
        row = den_ui_router_preview_slot(index, b->playlist_count, 0u, 0u);
        return den_library_windows_fill_one_cover(
            b, &b->playlist_items[row].cover_68,
            b->playlist_data[row].cover_hash);
    }
    if (home->selected == DEN_UI_ROOT_PODCASTS && b->podcast_count != 0u)
    {
        row = den_ui_router_preview_slot(index, b->podcast_count, 0u, 0u);
        return den_library_windows_fill_one_cover(
            b, &b->podcasts[row].cover_68, b->podcast_groups[row].cover_hash);
    }
    if (home->selected == DEN_UI_ROOT_AUDIOBOOKS && b->audiobook_count != 0u)
    {
        row = den_ui_router_preview_slot(index, b->audiobook_count, 0u, 0u);
        return den_library_windows_fill_one_cover(
            b, &b->audiobooks[row].cover_68,
            b->audiobook_groups[row].cover_hash);
    }
    return 0;
}

static int service_albums(den_library_bridge *b)
{
    uint32_t first = b->app->albums.first_row * DEN_UI_ALBUMS_COLS;
    uint32_t anchor = den_library_text_window_anchor(
        b->app->albums.selected, first, DEN_UI_ALBUMS_PAGE,
        b->album_win_base, b->album_win_len, b->album_count);
    int changed = 0;
    uint32_t i;

    if (anchor != b->album_win_base)
    {
        den_library_windows_fill_album_window(b, anchor);
        changed = 1;
    }
    /* Only visible tiles cost a cover; the rest of the 32-row window stays
     * resident without doing I/O. */
    for (i = 0u; i < DEN_UI_ALBUMS_PAGE; ++i)
    {
        uint32_t row = first + i;

        if (row >= b->album_count)
            break;
        if (row < b->album_win_base
            || row >= b->album_win_base + b->album_win_len)
            continue;
        changed |= den_library_windows_fill_one_cover(
            b, &b->albums[row - b->album_win_base].cover_68,
            b->album_cover_hash[row - b->album_win_base]);
    }
    return changed;
}

static int service_artists(den_library_bridge *b)
{
    uint32_t first = b->app->artists.first_row * DEN_UI_ARTISTS_COLS;
    uint32_t anchor = den_library_text_window_anchor(
        b->app->artists.selected, first,
        DEN_UI_ARTISTS_COLS * DEN_UI_ARTISTS_ROWS,
        b->artist_win_base, b->artist_win_len, b->artist_count);

    if (anchor == b->artist_win_base)
        return 0;
    den_library_windows_fill_artist_window(b, anchor);
    return 1;
}

static int service_playlists(den_library_bridge *b)
{
    uint32_t first = b->app->playlists.first_row * DEN_UI_PLAYLISTS_COLS;
    int changed = 0;
    uint32_t i;

    for (i = 0u; i < DEN_UI_PLAYLISTS_COLS * DEN_UI_PLAYLISTS_ROWS; ++i)
    {
        uint32_t row = first + i;

        if (row >= b->playlist_count)
            break;
        changed |= den_library_windows_fill_one_cover(
            b, &b->playlist_items[row].cover_68,
            b->playlist_data[row].cover_hash);
    }
    return changed;
}

static int service_podcasts(den_library_bridge *b, uint8_t screen_changed)
{
    uint32_t first = b->app->podcasts.first_row * DEN_UI_PODCASTS_COLS;
    int changed = 0;
    uint32_t i;

    for (i = 0u; i < DEN_UI_PODCASTS_COLS * DEN_UI_PODCASTS_ROWS; ++i)
    {
        uint32_t row = first + i;

        if (row >= b->podcast_count)
            break;
        changed |= den_library_windows_fill_one_cover(
            b, &b->podcasts[row].cover_68, b->podcast_groups[row].cover_hash);
        if (screen_changed != 0u)
        {
            /* Resume positions are log scans, so refresh unplayed dots on
             * entry rather than on every idle pass. */
            den_library_spoken_progress(b, 1u, row);
            changed = 1;
        }
    }
    return changed;
}

static int service_audiobooks(den_library_bridge *b, uint8_t screen_changed)
{
    uint32_t first = b->app->audiobooks.first_row * DEN_UI_AUDIOBOOKS_COLS;
    int changed = 0;
    uint32_t i;

    for (i = 0u; i < DEN_UI_AUDIOBOOKS_COLS * DEN_UI_AUDIOBOOKS_ROWS; ++i)
    {
        uint32_t row = first + i;

        if (row >= b->audiobook_count)
            break;
        changed |= den_library_windows_fill_one_cover(
            b, &b->audiobooks[row].cover_68,
            b->audiobook_groups[row].cover_hash);
        if (screen_changed != 0u)
        {
            den_library_spoken_progress(b, 2u, row);
            changed = 1;
        }
    }
    return changed;
}

static int service_album_info(den_library_bridge *b)
{
    uint32_t want = b->app->albums.selected;
    uint32_t anchor;

    if ((den_ui_screen)b->last_screen == DEN_UI_SCREEN_ARTIST_DETAIL)
    {
        uint32_t global = 0u;

        if (den_library_windows_artist_row_global(
                b, b->app->artist_detail.selected, &global) == 0u)
            return 0;
        want = global;
    }
    if (want >= b->album_count)
        want = 0u;
    if (b->album_loaded == 0u || b->album_loaded_index != want)
    {
        den_library_windows_load_album(b, want);
        return 1;
    }
    anchor = den_library_text_window_anchor(
        b->app->album_info.selected, b->app->album_info.first, 1u,
        b->album_tracks_base, b->album_tracks_len, b->album_track_count);
    if (anchor == b->album_tracks_base)
        return 0;
    den_library_windows_fill_album_tracks_window(b, anchor);
    return 1;
}

static int service_artist_detail(den_library_bridge *b)
{
    uint32_t want = b->app->artists.selected;
    uint32_t anchor;

    if (want >= b->artist_count)
        want = 0u;
    if (b->artist_loaded == 0u || b->artist_loaded_index != want)
    {
        den_library_windows_load_artist(b, want);
        return 1;
    }
    anchor = den_library_text_window_anchor(
        b->app->artist_detail.selected, b->app->artist_detail.first, 1u,
        b->artist_albums_base, b->artist_albums_len, b->artist_album_total);
    if (anchor == b->artist_albums_base)
        return 0;
    den_library_windows_fill_artist_albums_window(b, anchor);
    return 1;
}

static int service_playlist_detail(den_library_bridge *b)
{
    uint32_t want = b->app->playlists.selected;
    uint32_t anchor;

    if (want >= b->playlist_count)
        want = 0u;
    if (b->playlist_loaded == 0u || b->playlist_loaded_index != want)
    {
        den_library_playlists_load(b, want);
        return 1;
    }
    anchor = den_library_text_window_anchor(
        b->app->playlist_detail.selected, b->app->playlist_detail.first, 1u,
        b->playlist_tracks_base, b->playlist_tracks_len,
        b->playlist_track_count);
    if (anchor == b->playlist_tracks_base)
        return 0;
    den_library_playlists_fill_window(b, anchor);
    return 1;
}

static int service_podcast_detail(den_library_bridge *b)
{
    uint32_t want = b->app->podcasts.selected;
    uint32_t anchor;

    if (want >= b->podcast_count)
        want = 0u;
    if (b->podcast_loaded == 0u || b->podcast_loaded_index != want)
    {
        den_library_spoken_load_podcast(b, want);
        return 1;
    }
    anchor = den_library_text_window_anchor(
        b->app->podcast_detail.selected, b->app->podcast_detail.first, 1u,
        b->podcast_episodes_base, b->podcast_episodes_len,
        b->podcast_episode_count);
    if (anchor == b->podcast_episodes_base)
        return 0;
    den_library_spoken_fill_podcast_window(b, anchor);
    return 1;
}

static int service_audiobook_detail(den_library_bridge *b)
{
    uint32_t want = b->app->audiobooks.selected;
    uint32_t anchor;

    if (want >= b->audiobook_count)
        want = 0u;
    if (b->audiobook_loaded == 0u || b->audiobook_loaded_index != want)
    {
        den_library_spoken_load_audiobook(b, want);
        return 1;
    }
    anchor = den_library_text_window_anchor(
        b->app->audiobook_detail.selected, b->app->audiobook_detail.first, 1u,
        b->audiobook_chapters_base, b->audiobook_chapters_len,
        b->audiobook_chapter_count);
    if (anchor == b->audiobook_chapters_base)
        return 0;
    den_library_spoken_fill_audiobook_window(b, anchor);
    return 1;
}

int den_library_service_dispatch(den_library_bridge *bridge)
{
    den_ui_screen active;
    uint8_t screen_changed;
    int changed = 0;

    active = bridge->app->ui_router.active;
    screen_changed = (den_ui_screen)bridge->last_screen != active ? 1u : 0u;

    switch (active)
    {
    case DEN_UI_SCREEN_ROOT:
        changed = service_root(bridge);
        break;
    case DEN_UI_SCREEN_ALBUMS:
        changed = service_albums(bridge);
        break;
    case DEN_UI_SCREEN_ARTISTS:
        changed = service_artists(bridge);
        break;
    case DEN_UI_SCREEN_PLAYLISTS:
        changed = service_playlists(bridge);
        break;
    case DEN_UI_SCREEN_PODCASTS:
        changed = service_podcasts(bridge, screen_changed);
        break;
    case DEN_UI_SCREEN_AUDIOBOOKS:
        changed = service_audiobooks(bridge, screen_changed);
        break;
    case DEN_UI_SCREEN_ALBUM_INFO:
        changed = service_album_info(bridge);
        break;
    case DEN_UI_SCREEN_ARTIST_DETAIL:
        changed = service_artist_detail(bridge);
        break;
    case DEN_UI_SCREEN_PLAYLIST_DETAIL:
        changed = service_playlist_detail(bridge);
        break;
    case DEN_UI_SCREEN_PODCAST_DETAIL:
        changed = service_podcast_detail(bridge);
        break;
    case DEN_UI_SCREEN_AUDIOBOOK_DETAIL:
        changed = service_audiobook_detail(bridge);
        break;
    default:
        break;
    }
    bridge->last_screen = (uint8_t)active;
    return changed;
}
