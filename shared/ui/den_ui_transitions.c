/* den_ui_transitions.c — Home previews, card travel and screen drawing. */
#include "den_ui_transitions.h"
#include "den_ui_extras.h"
#include "den_ui_game_rounds.h"
#include "den_ui_router_settings.h"

const den_ui_transition_card_binding
    den_ui_transition_card_bindings[DEN_UI_TRANSITION_CARD_COUNT] = {
    { DEN_UI_SCREEN_ARTISTS, DEN_UI_SCREEN_ARTIST_DETAIL, 90u, 0u },
    { DEN_UI_SCREEN_PLAYLISTS, DEN_UI_SCREEN_PLAYLIST_DETAIL, 102u, 0u },
    { DEN_UI_SCREEN_ALBUMS, DEN_UI_SCREEN_ALBUM_INFO, 90u, 1u }
};

unsigned den_ui_router_preview_slot(unsigned index, unsigned count,
                                    unsigned base, unsigned window)
{
    unsigned available = count > base ? count - base : 0u;

    index &= 255u;
    if (window && window < available)
    {
        available = window;
    }
    if (!available)
    {
        return 256u;
    }
    if (available == 1u)
    {
        return 0u;
    }
    while (index >= available)
    {
        index -= available;
    }
    return index;
}

static const uint16_t den_ui_transition_icons[7][11] = {
    { 0x78f, 0x78f, 0x78f, 0x78f, 0, 0, 0, 0x78f, 0x78f, 0x78f, 0x78f },
    { 0x7ff, 0x491, 0x591, 0x7ff, 0x491, 0x495, 0x7ff, 0x491, 0x4d1, 0x491, 0x7ff },
    { 0x07f, 0x07f, 0x042, 0x042, 0x042, 0x04e, 0x1de, 0x3ce, 0x3c0, 0x180, 0 },
    { 0x020, 0x070, 0x020, 0x18c, 0x3fe, 0x3fe, 0x1fc, 0x0f8, 0x0f8, 0, 0x1fc },
    { 0x104, 0x7ff, 0x505, 0x7ff, 0x401, 0x555, 0x401, 0x555, 0x401, 0x401, 0x7ff },
    { 0x020, 0x020, 0x022, 0x0a2, 0x2aa, 0x7ff, 0x2aa, 0x0a2, 0x022, 0x020, 0x020 },
    { 0x070, 0x18c, 0x202, 0x422, 0x421, 0x439, 0x401, 0x402, 0x202, 0x18c, 0x070 }
};

static void den_ui_transitions_home_tile(den_ui_frame *frame,
    const den_ui_router_library *library, unsigned section, unsigned id,
    uint16_t x, unsigned opacity)
{
    static const char *const labels[] = {
        "2048", "Sudoku", "Needle Drop", "Chess", "Music Timeline",
        "Sonic DNA", "Musical Journey"
    };
    const char *name = NULL;
    unsigned slot = 0u;

    if (!opacity || section == DEN_UI_ROOT_SLEEP)
    {
        return;
    }
    switch (section)
    {
    case DEN_UI_ROOT_ALBUMS:
        if (library->albums && library->albums->items)
        {
            const den_ui_albums *view = library->albums;
            slot = den_ui_router_preview_slot(id, view->count,
                                              view->items_base, view->items_window);
            if (slot == 256u)
            {
                break;
            }
            name = view->items[slot].title;
            den_ui_albums_draw_cover_68(frame, x, 46, view->items[slot].cover_68,
                                        view->items[slot].cover_kind);
        }
        break;
    case DEN_UI_ROOT_ARTISTS:
        if (library->artists && library->artists->items)
        {
            const den_ui_artists *view = library->artists;
            slot = den_ui_router_preview_slot(id, view->count,
                                              view->items_base, view->items_window);
            if (slot == 256u)
            {
                break;
            }
            name = view->items[slot].name;
            den_ui_artists_draw_tile_68(frame, x, 46, view->items[slot].monogram,
                                        name, 1u);
        }
        break;
    case DEN_UI_ROOT_PLAYLISTS:
        if (library->playlists && library->playlists->items)
        {
            const den_ui_playlists *view = library->playlists;
            slot = den_ui_router_preview_slot(id, view->count,
                                              view->items_base, view->items_window);
            if (slot == 256u)
            {
                break;
            }
            name = view->items[slot].title;
            den_ui_playlists_draw_mosaic_68(frame, x, 46,
                view->items[slot].cover_68, view->items[slot].mosaic_kinds);
        }
        break;
    case DEN_UI_ROOT_PODCASTS:
        if (library->podcasts && library->podcasts->items)
        {
            const den_ui_podcasts *view = library->podcasts;
            slot = den_ui_router_preview_slot(id, view->count,
                                              view->items_base, view->items_window);
            if (slot == 256u)
            {
                break;
            }
            name = view->items[slot].title;
            den_ui_albums_draw_cover_68(frame, x, 46, view->items[slot].cover_68,
                                        view->items[slot].cover_kind);
        }
        break;
    case DEN_UI_ROOT_AUDIOBOOKS:
        if (library->audiobooks && library->audiobooks->items)
        {
            const den_ui_audiobooks *view = library->audiobooks;
            slot = den_ui_router_preview_slot(id, view->count,
                                              view->items_base, view->items_window);
            if (slot == 256u)
            {
                break;
            }
            name = view->items[slot].title;
            den_ui_albums_draw_cover_68(frame, x, 46, view->items[slot].cover_68,
                                        view->items[slot].cover_kind);
        }
        break;
    case DEN_UI_ROOT_GAMES:
        slot = den_ui_router_preview_slot(id, 7u, 0u, 0u);
        name = labels[slot];
        (void)den_ui_fill(frame, (den_ui_rect){ x, 46u, 68u, 68u }, DEN_UI_ACCENT);
        if (slot == DEN_UI_GAME_2048)
        {
            unsigned phase = frame->motion.rhythm;
            for (unsigned k = 0u; k < 4u; k++)
            {
                unsigned local = (phase + 64u * k) & 255u;
                unsigned t = den_ui_ease(local < 128u ? local : 256u - local, 96u);
                int inset = den_ui_between(0, 5, t);
                int left = (k & 1u) ? 40 - inset : 12 + inset;
                int top = (k & 2u) ? 40 - inset : 12 + inset;
                (void)den_ui_fill(frame, (den_ui_rect){
                    (uint16_t)(x + left), (uint16_t)(46 + top), 16u, 16u
                }, DEN_UI_GROUND);
            }
            break;
        }
        for (unsigned y = 0u; y < 11u; y++)
        {
            for (unsigned bit = 0u; bit < 11u; bit++)
            {
                unsigned t = frame->motion.sweep;
                int bounce = (int)((t * (256u - t)) >> 11);
                int dx = 0;
                int dy = 0;
                if (slot == DEN_UI_GAME_SUDOKU && y != 10u && bit != 10u
                    && y % 3u && bit % 3u)
                {
                    unsigned phase = frame->motion.rhythm;
                    if (phase < y * 16u || phase > 200u + y * 5u)
                    {
                        continue;
                    }
                }
                if (slot == DEN_UI_GAME_NEEDLE)
                {
                    unsigned beat = (frame->motion.rhythm * 2u) & 255u;
                    int lift = (int)((beat * (256u - beat)) >> 12);
                    dy = -bounce / 2 + (bit < 5u ? -lift : lift);
                }
                if (slot == DEN_UI_GAME_CHESS)
                {
                    unsigned hop = (2u * frame->motion.rhythm) & 255u;
                    dy = -(int)((hop * (256u - hop)) >> 11);
                    dx = den_ui_between(-6, 6, den_ui_ease(
                        frame->motion.rhythm < 128u ? hop : 256u - hop, 256u));
                }
                if (slot == DEN_UI_GAME_TIMELINE && (y == 5u || y == 7u)
                    && bit && bit < 10u)
                {
                    unsigned date = (y == 7u ? 4u : 0u) + (bit >> 1);
                    unsigned phase = frame->motion.rhythm;
                    if (phase < date * 18u || phase > 207u + date * 6u)
                    {
                        continue;
                    }
                }
                if (den_ui_transition_icons[slot][y] & (1024u >> bit))
                {
                    (void)den_ui_fill(frame, (den_ui_rect){
                        (uint16_t)((int)x + 12 + (int)bit * 4 + dx),
                        (uint16_t)(58 + (int)y * 4 + dy), 4u, 4u
                    }, DEN_UI_GROUND);
                }
            }
        }
        break;
    case DEN_UI_ROOT_SETTINGS:
        name = den_ui_router_settings_section_label(id);
        for (slot = 0u; slot < 3u; slot++)
        {
            uint16_t y = (uint16_t)(61u + slot * 18u);
            (void)den_ui_hairline(frame, x, y, 68u);
            (void)den_ui_fill(frame, (den_ui_rect){
                (uint16_t)(x + 8u + ((slot * 23u + id * 13u) & 47u)),
                (uint16_t)(y - 4u), 7u, 9u
            }, DEN_UI_ACCENT);
        }
        break;
    default:
        break;
    }
    den_ui_fade(frame, (den_ui_rect){ x, 46u, 68u, 68u }, opacity);
    if (opacity <= 128u)
    {
        return;
    }
    if (name)
    {
        uint32_t width = den_ui_type_width(DEN_UI_BODY, name);
        (void)den_ui_type_draw_width(frame, DEN_UI_BODY,
            width < 136u ? (uint16_t)(240u - (width >> 1)) : 172u,
            136, name, DEN_UI_INK, 136u);
    }
    else
    {
        (void)den_ui_type_draw(frame, DEN_UI_NAME, 172, 80,
            den_ui_root_item_label((den_ui_root_item)section), DEN_UI_INK);
        (void)den_ui_type_draw(frame, DEN_UI_META, 172, 100,
                               "No items yet", DEN_UI_MUTED);
    }
    den_ui_fade(frame, (den_ui_rect){ 166u, 119u, 150u, 30u }, (opacity - 128u) * 2u);
    if (!name)
    {
        den_ui_fade(frame, (den_ui_rect){ 166u, 55u, 150u, 55u },
                    (opacity - 128u) * 2u);
    }
}

static den_err den_ui_transitions_draw_home(den_ui_frame *frame,
                                            const den_ui_router *router)
{
    const den_ui_now_playing *now_playing = &router->now_playing;
    den_ui_root home = router->root;

    if (now_playing->title && now_playing->title[0])
    {
        home.now_playing.active = 1u;
        home.now_playing.title = now_playing->title;
        home.now_playing.artist = now_playing->artist;
        home.now_playing.playing = now_playing->playing;
        home.now_playing.progress_255 = now_playing->progress_255;
        home.now_playing.cover_112 = now_playing->cover_112;
    }
    {
        den_err status = den_ui_root_draw(frame, &home);
        if (status != DEN_OK)
        {
            return status;
        }
    }
    if (home.selected == DEN_UI_ROOT_SLEEP || home.update_notice
        || home.previews[home.selected].rows[0])
    {
        return DEN_OK;
    }
    (void)den_ui_fill(frame, (den_ui_rect){ 166u, 35u, 150u, 118u }, DEN_UI_GROUND);
    {
        const den_ui_motion *motion = &frame->motion;
        if (motion->preview_active || motion->home_change)
        {
            unsigned t = motion->preview_active ? motion->preview : motion->progress;
            int direction = motion->home_change && motion->origin > 0 ? -1 : 1;
            int shift = den_ui_between(0, 82, t);
            unsigned previous = motion->home_change ? motion->prior_home : home.selected;
            unsigned id = motion->home_change ? motion->prior_index : home.preview_index;
            unsigned next = motion->preview_active ? (uint8_t)(id + 1u) : home.preview_index;
            den_ui_frame layer = *frame;
            unsigned left = layer.clip.x > 166u ? layer.clip.x : 166u;
            unsigned right = (unsigned)layer.clip.x + layer.clip.w;

            if (right > 314u)
            {
                right = 314u;
            }
            if (left >= right)
            {
                return DEN_OK;
            }
            layer.clip.x = (uint16_t)left;
            layer.clip.w = (uint16_t)(right - left);
            if (t < 128u)
            {
                den_ui_transitions_home_tile(&layer, &router->library, previous, id,
                    (uint16_t)(206 - direction * shift), 256u - t);
            }
            den_ui_transitions_home_tile(&layer, &router->library, home.selected, next,
                (uint16_t)(206 + direction * (82 - shift)), t);
            if (t >= 128u)
            {
                den_ui_transitions_home_tile(&layer, &router->library, previous, id,
                    (uint16_t)(206 - direction * shift), 256u - t);
            }
        }
        else
        {
            den_ui_transitions_home_tile(frame, &router->library,
                                         home.selected, home.preview_index, 206u, 256u);
        }
    }
    return DEN_OK;
}

static const den_ui_transition_card_binding *den_ui_transitions_card_binding(
    uint8_t card)
{
    unsigned i;
    for (i = 0u; i < DEN_UI_TRANSITION_CARD_COUNT; i++)
    {
        if (den_ui_transition_card_bindings[i].list == card)
        {
            return &den_ui_transition_card_bindings[i];
        }
    }
    return NULL;
}

static uint8_t den_ui_transitions_card_ready(den_ui_frame *frame,
                                             const den_ui_router *router)
{
    const den_ui_transition_card_binding *binding =
        den_ui_transitions_card_binding(frame->motion.card);

    if (binding == NULL)
    {
        return 0u;
    }
    switch (binding->list)
    {
    case DEN_UI_SCREEN_ARTISTS:
        return (uint8_t)(router->library.artists && router->library.artist_detail);
    case DEN_UI_SCREEN_PLAYLISTS:
        return (uint8_t)(router->library.playlists && router->library.playlist_detail);
    case DEN_UI_SCREEN_ALBUMS:
        return (uint8_t)(router->library.albums && router->library.album_info);
    default:
        return 0u;
    }
}

static den_err den_ui_transitions_draw_card(den_ui_frame *frame,
                                            const den_ui_router *router)
{
    const den_ui_motion *motion = &frame->motion;
    const den_ui_router_library *library = &router->library;
    const den_ui_transition_card_binding *binding =
        den_ui_transitions_card_binding(motion->card);
    unsigned t = motion->card == router->active ? 256u - motion->progress
                                                : motion->progress;
    den_err status;

    if (binding == NULL)
    {
        return DEN_ERR_STATE;
    }
    if (binding->screen_owned)
    {
        uint16_t presented = frame->motion.progress;
        unsigned to_detail = router->active == DEN_UI_SCREEN_ALBUM_INFO
            ? presented : 256u - presented;
        if (to_detail < 128u)
        {
            frame->motion.progress = (uint16_t)(256u - to_detail);
            status = den_ui_albums_draw(frame, library->albums);
        }
        else
        {
            frame->motion.progress = (uint16_t)to_detail;
            status = den_ui_album_info_draw(frame, library->album_info);
        }
        frame->motion.progress = presented;
        return status;
    }
    if (t < 128u)
    {
        status = binding->list == DEN_UI_SCREEN_ARTISTS
            ? den_ui_artists_draw(frame, library->artists)
            : den_ui_playlists_draw(frame, library->playlists);
        if (status != DEN_OK)
        {
            return status;
        }
        (void)den_ui_fill(frame, (den_ui_rect){
            (uint16_t)(motion->cover_x - 2u), (uint16_t)(motion->cover_y - 2u),
            72u, 72u
        }, DEN_UI_GROUND);
        den_ui_fade(frame, (den_ui_rect){ 0u, 33u, 320u, 207u },
                    den_ui_ease(128u - t, 128u));
        den_ui_fade(frame, (den_ui_rect){ 0u, 0u, 260u, 32u },
                    den_ui_ease(128u - t, 48u));
    }
    else
    {
        status = binding->list == DEN_UI_SCREEN_ARTISTS
            ? den_ui_artist_detail_draw(frame, library->artist_detail)
            : den_ui_playlist_detail_draw(frame, library->playlist_detail);
        if (status != DEN_OK)
        {
            return status;
        }
        (void)den_ui_fill(frame, (den_ui_rect){ 12u, 42u, 68u, 68u }, DEN_UI_GROUND);
        den_ui_fade(frame, (den_ui_rect){ 0u, 0u, 260u, 32u },
                    den_ui_ease(t - 128u, 48u));
        den_ui_fade(frame, (den_ui_rect){ 0u, 33u, 320u, 84u },
                    den_ui_ease(t > 241u ? t - 241u : 0u, 15u));
        den_ui_fade(frame, (den_ui_rect){ 0u, 117u, 320u, 123u },
                    den_ui_ease(t - 128u, 112u));
    }
    {
        uint16_t x = (uint16_t)den_ui_between(motion->cover_x, 12, t);
        uint16_t y = (uint16_t)(den_ui_between(motion->cover_y, 42, t)
                               - (int)((t * (256u - t)) >> 12));
        if (t < 32u)
        {
            den_ui_tile_outline(frame, x, y, 68u);
        }
        if (binding->list == DEN_UI_SCREEN_ARTISTS)
        {
            den_ui_artists_draw_tile_68(frame, x, y,
                library->artist_detail->meta.monogram,
                library->artist_detail->meta.name, 1u);
        }
        else
        {
            den_ui_playlists_draw_mosaic_68(frame, x, y,
                library->playlist_detail->meta.cover_68,
                library->playlist_detail->meta.mosaic_kinds);
        }
    }
    return DEN_OK;
}

static den_err den_ui_transitions_draw_screen(den_ui_frame *frame,
                                              const den_ui_router *router)
{
    den_ui_screen active;

    if ((frame == NULL) || (router == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (frame->fb == NULL)
    {
        return DEN_ERR_STATE;
    }
    active = router->active;
    frame->battery_visible = (uint8_t)(
        active != DEN_UI_SCREEN_CHARGING && active != DEN_UI_SCREEN_NOW_PLAYING
        && active != DEN_UI_SCREEN_SYNC && active != DEN_UI_SCREEN_ERROR
        && (router->battery_always_visible || router->battery_plugged
            || router->battery_charging));
    frame->battery_percent_255 = router->battery_percent_255;
    frame->battery_charging = (router->battery_charging != 0u) ? 1u : 0u;
    den_ui_frame_set_palette(frame, &router->palette);

    if (router->game_options && den_ui_router_is_game(active))
    {
        return den_ui_game_options_draw(frame, router);
    }
    if (den_ui_transitions_card_ready(frame, router))
    {
        return den_ui_transitions_draw_card(frame, router);
    }
    switch (active)
    {
    case DEN_UI_SCREEN_ROOT:
        return den_ui_transitions_draw_home(frame, router);
    case DEN_UI_SCREEN_ALBUMS:
        return router->library.albums
            ? den_ui_albums_draw(frame, router->library.albums) : DEN_ERR_STATE;
    case DEN_UI_SCREEN_ARTISTS:
        return router->library.artists
            ? den_ui_artists_draw(frame, router->library.artists) : DEN_ERR_STATE;
    case DEN_UI_SCREEN_PLAYLISTS:
        return router->library.playlists
            ? den_ui_playlists_draw(frame, router->library.playlists) : DEN_ERR_STATE;
    case DEN_UI_SCREEN_PODCASTS:
        return router->library.podcasts
            ? den_ui_podcasts_draw(frame, router->library.podcasts) : DEN_ERR_STATE;
    case DEN_UI_SCREEN_AUDIOBOOKS:
        return router->library.audiobooks
            ? den_ui_audiobooks_draw(frame, router->library.audiobooks) : DEN_ERR_STATE;
    case DEN_UI_SCREEN_ALBUM_INFO:
        return router->library.album_info
            ? den_ui_album_info_draw(frame, router->library.album_info) : DEN_ERR_STATE;
    case DEN_UI_SCREEN_ARTIST_DETAIL:
        return router->library.artist_detail
            ? den_ui_artist_detail_draw(frame, router->library.artist_detail)
            : DEN_ERR_STATE;
    case DEN_UI_SCREEN_PLAYLIST_DETAIL:
        return router->library.playlist_detail
            ? den_ui_playlist_detail_draw(frame, router->library.playlist_detail)
            : DEN_ERR_STATE;
    case DEN_UI_SCREEN_PODCAST_DETAIL:
        return router->library.podcast_detail
            ? den_ui_podcast_detail_draw(frame, router->library.podcast_detail)
            : DEN_ERR_STATE;
    case DEN_UI_SCREEN_AUDIOBOOK_DETAIL:
        return router->library.audiobook_detail
            ? den_ui_audiobook_detail_draw(frame, router->library.audiobook_detail)
            : DEN_ERR_STATE;
    case DEN_UI_SCREEN_SETTINGS:
        return den_ui_router_settings_draw(frame, router);
    case DEN_UI_SCREEN_EQUALIZER:
        return den_ui_equalizer_draw(frame, &router->equalizer);
    case DEN_UI_SCREEN_NOW_PLAYING:
        return den_ui_now_playing_draw(frame, &router->now_playing);
    case DEN_UI_SCREEN_CHARGING:
        return den_ui_charging_draw(frame, &router->charging);
    case DEN_UI_SCREEN_SYNC:
        return den_ui_sync_draw(frame, &router->sync);
    case DEN_UI_SCREEN_ERROR:
        return den_ui_error_draw(frame, &router->error);
    case DEN_UI_SCREEN_GAMES:
        return den_ui_extras_draw(frame, router);
    case DEN_UI_SCREEN_CHESS:
        return den_ui_chess_draw(frame, &router->chess);
    case DEN_UI_SCREEN_NEEDLE:
    case DEN_UI_SCREEN_TIMELINE:
        return den_ui_music_draw(frame,
            &router->quiz[active == DEN_UI_SCREEN_TIMELINE]);
    case DEN_UI_SCREEN_GAME2048:
        return den_ui_game2048_draw(frame, &router->game2048);
    case DEN_UI_SCREEN_SUDOKU:
        return den_ui_sudoku_draw(frame, &router->sudoku);
    case DEN_UI_SCREEN_SOLITAIRE:
        return den_ui_solitaire_draw(frame, &router->solitaire);
    case DEN_UI_SCREEN_MINESWEEPER:
        return den_ui_minesweeper_draw(frame, &router->minesweeper);
    case DEN_UI_SCREEN_OTHELLO:
        return den_ui_othello_draw(frame, &router->othello);
    case DEN_UI_SCREEN_SNAKE:
        return den_ui_snake_draw(frame, &router->snake);
    case DEN_UI_SCREEN_CONNECT4:
        return den_ui_connect4_draw(frame, &router->connect4);
    case DEN_UI_SCREEN_TETRIS:
        return den_ui_tetris_draw(frame, &router->tetris);
    case DEN_UI_SCREEN_MEMORY:
        return den_ui_memory_draw(frame, &router->memory);
    case DEN_UI_SCREEN_COUNT:
    default:
        return DEN_ERR_STATE;
    }
}

den_err den_ui_router_draw(den_ui_frame *frame, const den_ui_router *router)
{
    den_err status = den_ui_transitions_draw_screen(frame, router);
    den_ui_screen screen;

    if (status != DEN_OK)
    {
        return status;
    }
    if (frame->motion.intro && den_ui_router_is_game(router->active)
        && !router->game_options)
    {
        unsigned t = frame->motion.progress;
        unsigned slot = (unsigned)router->active - DEN_UI_SCREEN_GAME2048;
        for (int j = 0; j < 26; j++)
        {
            int distance = j < 13 ? 12 - j : j - 13;
            unsigned begin = (unsigned)(52 + distance * 7);
            den_ui_fade(frame, (den_ui_rect){
                0u, (uint16_t)(33 + j * 8), 320u, 8u
            }, den_ui_ease(t > begin ? t - begin : 0u, 120u));
        }
        if (slot == DEN_UI_GAME_2048 && t < 212u)
        {
            unsigned flight = den_ui_ease(t, 212u);
            int spread = den_ui_between(12, 66, flight);
            int half = den_ui_between(9, 20, flight);
            for (int k = 0; k < 4; k++)
            {
                int x = 160 + ((k & 1) ? spread : -spread);
                int y = 126 + ((k & 2) ? spread : -spread);
                den_ui_rect tile = {
                    (uint16_t)(x - half), (uint16_t)(y - half),
                    (uint16_t)(2 * half), (uint16_t)(2 * half)
                };
                (void)den_ui_fill(frame, tile, DEN_UI_ACCENT);
                den_ui_fade(frame, tile, den_ui_ease(212u - t, 150u));
            }
        }
        else if (t < 156u && slot < 7u)
        {
            int side = den_ui_between(48, 92, t);
            int x = 160 - side / 2;
            int y = 132 - side / 2;
            den_ui_rect stamp = {
                (uint16_t)x, (uint16_t)y, (uint16_t)side, (uint16_t)side
            };
            (void)den_ui_fill(frame, stamp, DEN_UI_ACCENT);
            for (int j = 0; j < 11; j++)
            {
                for (int i = 0; i < 11; i++)
                {
                    int x0;
                    int y0;
                    int x1;
                    int y1;
                    if (!(den_ui_transition_icons[slot][j] & (1024u >> i)))
                    {
                        continue;
                    }
                    x0 = ((i + 2) * side + 7) / 15;
                    y0 = ((j + 2) * side + 7) / 15;
                    x1 = ((i + 3) * side + 7) / 15;
                    y1 = ((j + 3) * side + 7) / 15;
                    (void)den_ui_fill(frame, (den_ui_rect){
                        (uint16_t)(x + x0), (uint16_t)(y + y0),
                        (uint16_t)(x1 - x0), (uint16_t)(y1 - y0)
                    }, DEN_UI_GROUND);
                }
            }
            den_ui_fade(frame, stamp, den_ui_ease(156u - t, 110u));
        }
    }
    screen = router->active;
    if (frame->motion.direction
        && (screen == DEN_UI_SCREEN_ALBUMS || screen == DEN_UI_SCREEN_ARTISTS
            || screen == DEN_UI_SCREEN_PLAYLISTS || screen == DEN_UI_SCREEN_PODCASTS
            || screen == DEN_UI_SCREEN_AUDIOBOOKS))
    {
        unsigned step = (screen == DEN_UI_SCREEN_ALBUMS
                         || screen == DEN_UI_SCREEN_ARTISTS) ? 90u : 102u;
        for (unsigned j = 0u; j < 2u; j++)
        {
            for (unsigned i = 0u; i < 3u; i++)
            {
                unsigned phase = den_ui_arrival(&frame->motion, 2u * (i + j));
                den_ui_rect tile = {
                    (uint16_t)(10u + i * step),
                    (uint16_t)(38 + 98 * (int)j
                               + den_ui_arrival_y(&frame->motion, 3u * j)),
                    72u, 72u
                };
                den_ui_fade(frame, tile, 152u + ((phase * 104u) >> 8));
            }
        }
    }
    if (frame->motion.append)
    {
        unsigned t = den_ui_ease(frame->motion.sampled - frame->motion.append_at,
                                 DEN_UI_TRACK_TIME);
        int x = den_ui_between(42, 278, t);
        int y = den_ui_between(65, 13, t);
        int size = den_ui_between(25, 9, t);
        const den_rgb565 *cover = NULL;

        switch (frame->motion.previous)
        {
        case DEN_UI_SCREEN_ALBUM_INFO:
            if (router->library.album_info)
            {
                cover = router->library.album_info->meta.cover_68;
            }
            break;
        case DEN_UI_SCREEN_PLAYLIST_DETAIL:
            if (router->library.playlist_detail)
            {
                cover = router->library.playlist_detail->meta.cover_68;
            }
            break;
        default:
            break;
        }
        if (cover)
        {
            static const unsigned steps[] = {
                1934u, 1740u, 1582u, 1450u, 1339u, 1243u, 1160u, 1088u, 1024u,
                967u, 916u, 870u, 828u, 791u, 756u, 725u, 696u
            };
            unsigned stride = steps[size - 9];
            for (int j = 0; j < size; j++)
            {
                for (int i = 0; i < size; i++)
                {
                    unsigned sx = ((unsigned)i * stride) >> 8;
                    unsigned sy = ((unsigned)j * stride) >> 8;
                    if (sx > 67u)
                    {
                        sx = 67u;
                    }
                    if (sy > 67u)
                    {
                        sy = 67u;
                    }
                    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + i),
                        (uint16_t)(y + j), 1u, 1u, cover[sy * 68u + sx]);
                }
            }
        }
        else
        {
            (void)den_ui_fill(frame, (den_ui_rect){
                (uint16_t)x, (uint16_t)y, (uint16_t)size, (uint16_t)size
            }, DEN_UI_ACCENT);
            (void)den_ui_fill(frame, (den_ui_rect){
                (uint16_t)(x + size / 3), (uint16_t)(y + size / 3),
                (uint16_t)(size / 3), (uint16_t)(size / 3)
            }, DEN_UI_GROUND);
        }
        for (int j = 0; j < 3; j++)
        {
            (void)den_ui_fill(frame, (den_ui_rect){
                290u, (uint16_t)(12 + j * 4), 12u, 2u
            }, DEN_UI_INK);
        }
    }
    return status;
}
