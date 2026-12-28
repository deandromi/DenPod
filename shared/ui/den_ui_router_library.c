/* den_ui_router_library.c — movement and Centre actions for borrowed screens. */
#include "den_ui_router_library.h"
#include "den_ui_router_stack.h"

static den_ui_screen den_ui_router_library_open_target(
    const den_ui_router *router, den_ui_screen screen)
{
    switch (screen)
    {
    case DEN_UI_SCREEN_ALBUMS:
        return ((router->library.album_info != NULL)
                && (den_ui_albums_press_center(router->library.albums, NULL) != 0u))
               ? DEN_UI_SCREEN_ALBUM_INFO : screen;
    case DEN_UI_SCREEN_ARTISTS:
        return ((router->library.artist_detail != NULL)
                && (den_ui_artists_press_center(router->library.artists, NULL) != 0u))
               ? DEN_UI_SCREEN_ARTIST_DETAIL : screen;
    case DEN_UI_SCREEN_ARTIST_DETAIL:
        return ((router->library.album_info != NULL)
                && (den_ui_artist_detail_press_center(
                        router->library.artist_detail, NULL) != 0u))
               ? DEN_UI_SCREEN_ALBUM_INFO : screen;
    case DEN_UI_SCREEN_PLAYLISTS:
        return ((router->library.playlist_detail != NULL)
                && (den_ui_playlists_press_center(router->library.playlists, NULL) != 0u))
               ? DEN_UI_SCREEN_PLAYLIST_DETAIL : screen;
    case DEN_UI_SCREEN_PODCASTS:
        return ((router->library.podcast_detail != NULL)
                && (den_ui_podcasts_press_center(router->library.podcasts, NULL) != 0u))
               ? DEN_UI_SCREEN_PODCAST_DETAIL : screen;
    case DEN_UI_SCREEN_AUDIOBOOKS:
        return ((router->library.audiobook_detail != NULL)
                && (den_ui_audiobooks_press_center(
                        router->library.audiobooks, NULL) != 0u))
               ? DEN_UI_SCREEN_AUDIOBOOK_DETAIL : screen;
    default:
        return screen;
    }
}

int den_ui_router_library_move(den_ui_router *router, int32_t delta)
{
    switch (router->active)
    {
    case DEN_UI_SCREEN_ALBUMS:
        if (router->library.albums != NULL)
        {
            uint32_t selected = router->library.albums->selected;
            den_ui_albums_move(router->library.albums, delta);
            return router->library.albums->selected != selected;
        }
        return 0;
    case DEN_UI_SCREEN_ARTISTS:
        if (router->library.artists != NULL)
        {
            uint32_t selected = router->library.artists->selected;
            den_ui_artists_move(router->library.artists, delta);
            return router->library.artists->selected != selected;
        }
        return 0;
    case DEN_UI_SCREEN_PLAYLISTS:
        if (router->library.playlists != NULL)
        {
            uint32_t selected = router->library.playlists->selected;
            den_ui_playlists_move(router->library.playlists, delta);
            return router->library.playlists->selected != selected;
        }
        return 0;
    case DEN_UI_SCREEN_PODCASTS:
        if (router->library.podcasts != NULL)
        {
            uint32_t selected = router->library.podcasts->selected;
            den_ui_podcasts_move(router->library.podcasts, delta);
            return router->library.podcasts->selected != selected;
        }
        return 0;
    case DEN_UI_SCREEN_AUDIOBOOKS:
        if (router->library.audiobooks != NULL)
        {
            uint32_t selected = router->library.audiobooks->selected;
            den_ui_audiobooks_move(router->library.audiobooks, delta);
            return router->library.audiobooks->selected != selected;
        }
        return 0;
    case DEN_UI_SCREEN_ALBUM_INFO:
        if (router->library.album_info != NULL)
        {
            uint32_t selected = router->library.album_info->selected;
            den_ui_album_info_move(router->library.album_info, delta);
            return router->library.album_info->selected != selected;
        }
        return 0;
    case DEN_UI_SCREEN_ARTIST_DETAIL:
        if (router->library.artist_detail != NULL)
        {
            uint32_t selected = router->library.artist_detail->selected;
            den_ui_artist_detail_move(router->library.artist_detail, delta);
            return router->library.artist_detail->selected != selected;
        }
        return 0;
    case DEN_UI_SCREEN_PLAYLIST_DETAIL:
        if (router->library.playlist_detail != NULL)
        {
            uint32_t selected = router->library.playlist_detail->selected;
            den_ui_playlist_detail_move(router->library.playlist_detail, delta);
            return router->library.playlist_detail->selected != selected;
        }
        return 0;
    case DEN_UI_SCREEN_PODCAST_DETAIL:
        if (router->library.podcast_detail != NULL)
        {
            uint32_t selected = router->library.podcast_detail->selected;
            den_ui_podcast_detail_move(router->library.podcast_detail, delta);
            return router->library.podcast_detail->selected != selected;
        }
        return 0;
    case DEN_UI_SCREEN_AUDIOBOOK_DETAIL:
        if (router->library.audiobook_detail != NULL)
        {
            uint32_t selected = router->library.audiobook_detail->selected;
            den_ui_audiobook_detail_move(router->library.audiobook_detail, delta);
            return router->library.audiobook_detail->selected != selected;
        }
        return 0;
    default:
        return 0;
    }
}

static uint8_t den_ui_router_library_window_local(uint32_t index, uint32_t base,
                                                  uint32_t window,
                                                  uint32_t *out_local)
{
    uint32_t local;

    if ((out_local == NULL) || (index < base))
    {
        return 0u;
    }
    local = index - base;
    if ((window != 0u) && (local >= window))
    {
        return 0u;
    }
    *out_local = local;
    return 1u;
}

int den_ui_router_library_center(den_ui_router *router)
{
    switch (router->active)
    {
    case DEN_UI_SCREEN_ALBUMS:
    case DEN_UI_SCREEN_ARTISTS:
    case DEN_UI_SCREEN_PLAYLISTS:
    case DEN_UI_SCREEN_PODCASTS:
    case DEN_UI_SCREEN_AUDIOBOOKS:
    case DEN_UI_SCREEN_ARTIST_DETAIL:
    {
        den_ui_screen target = den_ui_router_library_open_target(
            router, router->active);
        return target != router->active && den_ui_router_push(router, target);
    }
    case DEN_UI_SCREEN_ALBUM_INFO:
    case DEN_UI_SCREEN_PLAYLIST_DETAIL:
    case DEN_UI_SCREEN_PODCAST_DETAIL:
    case DEN_UI_SCREEN_AUDIOBOOK_DETAIL:
    {
        uint32_t index = 0u;
        const char *title = NULL;
        const char *artist = NULL;
        const char *album = NULL;
        const char *duration = NULL;
        uint8_t cover_kind = 0u;
        uint8_t has_item = 0u;
        uint8_t set_duration = 0u;

        if ((router->active == DEN_UI_SCREEN_ALBUM_INFO)
            && (router->library.album_info != NULL)
            && (den_ui_album_info_press_center(router->library.album_info, &index) != 0u))
        {
            const den_ui_album_info *info = router->library.album_info;
            uint32_t local = 0u;
            if ((info->tracks != NULL)
                && (den_ui_router_library_window_local(
                        index, info->tracks_base, info->tracks_window, &local) != 0u))
            {
                title = info->tracks[local].title;
                artist = info->meta.artist;
                album = info->meta.title;
                duration = info->tracks[local].duration;
                cover_kind = info->meta.cover_kind;
                has_item = 1u;
                set_duration = 1u;
            }
        }
        else if ((router->active == DEN_UI_SCREEN_PLAYLIST_DETAIL)
                 && (router->library.playlist_detail != NULL)
                 && (den_ui_playlist_detail_press_center(
                         router->library.playlist_detail, &index) != 0u))
        {
            const den_ui_playlist_detail *playlist = router->library.playlist_detail;
            uint32_t local = 0u;
            if ((playlist->tracks != NULL)
                && (den_ui_router_library_window_local(
                        index, playlist->tracks_base, playlist->tracks_window,
                        &local) != 0u))
            {
                title = playlist->tracks[local].title;
                artist = playlist->meta.title;
                album = playlist->tracks[local].meta;
                cover_kind = playlist->meta.mosaic_kinds[0];
                has_item = 1u;
            }
        }
        else if ((router->active == DEN_UI_SCREEN_PODCAST_DETAIL)
                 && (router->library.podcast_detail != NULL)
                 && (den_ui_podcast_detail_press_center(
                         router->library.podcast_detail, &index) != 0u))
        {
            const den_ui_podcast_detail *podcast = router->library.podcast_detail;
            uint32_t local = 0u;
            if ((podcast->episodes != NULL)
                && (den_ui_router_library_window_local(
                        index, podcast->episodes_base, podcast->episodes_window,
                        &local) != 0u))
            {
                title = podcast->episodes[local].title;
                artist = podcast->meta.title;
                album = podcast->episodes[local].meta;
                cover_kind = podcast->meta.cover_kind;
                has_item = 1u;
            }
        }
        else if ((router->active == DEN_UI_SCREEN_AUDIOBOOK_DETAIL)
                 && (router->library.audiobook_detail != NULL)
                 && (den_ui_audiobook_detail_press_center(
                         router->library.audiobook_detail, &index) != 0u))
        {
            const den_ui_audiobook_detail *audiobook = router->library.audiobook_detail;
            uint32_t local = 0u;
            if ((audiobook->chapters != NULL)
                && (den_ui_router_library_window_local(
                        index, audiobook->chapters_base, audiobook->chapters_window,
                        &local) != 0u))
            {
                title = audiobook->chapters[local].title;
                artist = audiobook->meta.author;
                album = audiobook->meta.title;
                cover_kind = audiobook->meta.cover_kind;
                has_item = 1u;
            }
        }
        if ((has_item != 0u)
            && (den_ui_router_push_or_replace(router, DEN_UI_SCREEN_NOW_PLAYING) != 0u))
        {
            router->now_playing.title = title;
            router->now_playing.artist = artist;
            router->now_playing.album = album;
            if (set_duration != 0u)
            {
                router->now_playing.duration = duration;
            }
            router->now_playing.cover_kind = cover_kind;
            router->now_playing.cover_112 = NULL;
            router->now_playing.playing = 1u;
            return 1;
        }
        return 0;
    }
    default:
        return 0;
    }
}

void den_ui_router_set_ladder(den_ui_router *router, uint8_t letter)
{
    if (router == NULL)
    {
        return;
    }
    if (router->library.albums != NULL)
    {
        router->library.albums->ladder_letter = letter;
    }
    if (router->library.artists != NULL)
    {
        router->library.artists->ladder_letter = letter;
    }
    if (router->library.playlists != NULL)
    {
        router->library.playlists->ladder_letter = letter;
    }
    if (router->library.podcasts != NULL)
    {
        router->library.podcasts->ladder_letter = letter;
    }
    if (router->library.audiobooks != NULL)
    {
        router->library.audiobooks->ladder_letter = letter;
    }
}
