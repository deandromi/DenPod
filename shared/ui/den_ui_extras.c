/* den_ui_extras.c — Extra's navigation, Sonic DNA and listening pages. */
#include "den_ui_extras.h"
#include "den_ui_router_stack.h"

void den_ui_router_set_blind_mode(den_ui_router *router, uint8_t enabled)
{
    if (router != NULL)
    {
        den_ui_listening_set_blind(&router->now_playing, enabled);
    }
}

int den_ui_extras_move(den_ui_router *router, int32_t delta)
{
    if (router->extras_page == DEN_UI_EXTRAS_GAMES)
    {
        uint8_t old = router->games.selected;
        if ((delta > 0) && (router->games.selected + 1u < DEN_UI_EXTRAS_ROWS))
        {
            router->games.selected++;
        }
        else if ((delta < 0) && (router->games.selected != 0u))
        {
            router->games.selected--;
        }
        return router->games.selected != old;
    }
    if ((router->extras_page == DEN_UI_EXTRAS_PROFILE)
        && (router->similar_open != 0u) && (router->similar_count > 0u))
    {
        uint8_t old = router->similar_selected;
        uint8_t first = router->similar_first;
        uint32_t total = (uint32_t)router->similar_count + 1u;
        int32_t next = (int32_t)router->similar_selected + delta;

        if (next < 0)
        {
            next = 0;
        }
        if ((uint32_t)next >= total)
        {
            next = (int32_t)(total - 1u);
        }
        router->similar_selected = (uint8_t)next;
        if (router->similar_selected < router->similar_first)
        {
            router->similar_first = router->similar_selected;
        }
        if ((uint32_t)(router->similar_selected - router->similar_first)
            >= DEN_UI_SIMILAR_ROWS)
        {
            router->similar_first =
                (uint8_t)((router->similar_selected - DEN_UI_SIMILAR_ROWS) + 1u);
        }
        return (router->similar_selected != old) || (router->similar_first != first);
    }
    if (router->extras_page == DEN_UI_EXTRAS_LISTENING)
    {
        return den_ui_listening_move(&router->listening, delta);
    }
    return 0;
}

int den_ui_extras_center(den_ui_router *router)
{
    if (router->extras_page == DEN_UI_EXTRAS_PROFILE)
    {
        if (router->similar_open == 0u)
        {
            if ((router->similar_count > 0u) && (router->similar_items != NULL))
            {
                router->similar_open = 1u;
                router->similar_selected = 0u;
                router->similar_first = 0u;
                return 1;
            }
        }
        else if ((router->similar_count > 0u) && (router->similar_items != NULL))
        {
            uint8_t start = (router->similar_selected > 0u)
                ? (uint8_t)(router->similar_selected - 1u) : 0u;
            if (start >= router->similar_count)
            {
                start = 0u;
            }
            router->similar_play_index = start;
            router->similar_play_pending = 1u;
            router->similar_open = 0u;
            router->extras_page = DEN_UI_EXTRAS_GAMES;
            return den_ui_router_push_or_replace(router, DEN_UI_SCREEN_NOW_PLAYING);
        }
        return 0;
    }
    if (router->extras_page == DEN_UI_EXTRAS_LISTENING)
    {
        den_ui_listening_center(&router->listening, &router->now_playing);
        return 1;
    }
    if (router->extras_page != DEN_UI_EXTRAS_GAMES)
    {
        return 0;
    }
    if (router->games.selected >= DEN_UI_GAMES_COUNT)
    {
        static const den_ui_extras_page destinations[] = {
            DEN_UI_EXTRAS_PROFILE, DEN_UI_EXTRAS_JOURNEY, DEN_UI_EXTRAS_LISTENING
        };
        router->extras_page = destinations[router->games.selected - DEN_UI_GAMES_COUNT];
        router->similar_open = 0u;
        (void)den_ui_listening_back(&router->listening);
        return 1;
    }
    {
        den_ui_screen target;
        router->history_open = 0u;
        router->game_options = 0u;
        router->confirm_restart = 0u;
        target = (den_ui_screen)(DEN_UI_SCREEN_GAME2048
                                + (int)den_ui_games_selected(&router->games));
        return (den_ui_router_screen_allowed(router, target) != 0u)
               && den_ui_router_push(router, target);
    }
}

int den_ui_extras_menu(den_ui_router *router)
{
    if ((router->active != DEN_UI_SCREEN_GAMES)
        || (router->extras_page == DEN_UI_EXTRAS_GAMES))
    {
        return 0;
    }
    if ((router->extras_page == DEN_UI_EXTRAS_PROFILE)
        && (router->similar_open != 0u))
    {
        router->similar_open = 0u;
        return 1;
    }
    if ((router->extras_page != DEN_UI_EXTRAS_LISTENING)
        || !den_ui_listening_back(&router->listening))
    {
        router->extras_page = DEN_UI_EXTRAS_GAMES;
    }
    return 1;
}

unsigned den_ui_extras_pane(const den_ui_router *router)
{
    if (router->extras_page == DEN_UI_EXTRAS_LISTENING)
    {
        /* Similar Tracks already owns the pane immediately after Compass. */
        if (router->listening.page == DEN_UI_LISTENING_OTG)
            return DEN_UI_EXTRAS_LISTENING + (unsigned)DEN_UI_LISTENING_OTG + 1u;
        return DEN_UI_EXTRAS_LISTENING + (unsigned)router->listening.page;
    }
    if ((router->extras_page == DEN_UI_EXTRAS_PROFILE)
        && (router->similar_open != 0u))
    {
        return DEN_UI_EXTRAS_LISTENING + (unsigned)DEN_UI_LISTENING_COMPASS + 1u;
    }
    return (unsigned)router->extras_page;
}

void den_ui_router_set_similar(den_ui_router *router,
                               const den_ui_similar_item *items,
                               uint8_t count)
{
    if (router == NULL)
    {
        return;
    }
    if ((items == NULL) || (count == 0u))
    {
        router->similar_items = NULL;
        router->similar_count = 0u;
        router->similar_open = 0u;
        router->similar_selected = 0u;
        router->similar_first = 0u;
        return;
    }
    if (count > DEN_UI_SIMILAR_MAX)
    {
        count = (uint8_t)DEN_UI_SIMILAR_MAX;
    }
    router->similar_items = items;
    router->similar_count = count;
    if (router->similar_selected > count)
    {
        router->similar_selected = 0u;
        router->similar_first = 0u;
    }
}

uint8_t den_ui_router_take_similar_play(den_ui_router *router,
                                        uint8_t *out_start_index)
{
    if ((router == NULL) || (router->similar_play_pending == 0u))
    {
        return 0u;
    }
    if (out_start_index != NULL)
    {
        *out_start_index = router->similar_play_index;
    }
    router->similar_play_pending = 0u;
    return 1u;
}

static void den_ui_extras_count_text(char out[16], uint8_t count,
                                     const char *singular, const char *plural)
{
    char number[12];
    uint32_t length = 0u;

    den_ui_games_fmt_u32(number, sizeof number, count);
    den_ui_games_append(out, 16u, &length, number);
    den_ui_games_append(out, 16u, &length,
                        (count == 1u) ? singular : plural);
}

static den_err den_ui_extras_draw_similar(den_ui_frame *frame,
                                          const den_ui_router *router)
{
    char count_buf[16];
    uint32_t total = (uint32_t)router->similar_count + 1u;
    unsigned row;

    den_ui_extras_count_text(count_buf, router->similar_count,
                             " match", " matches");
    den_ui_albums_draw_header(frame, "Similar Tracks", count_buf,
                              DEN_UI_ROOM_QUIET);
    for (row = 0u; row < DEN_UI_SIMILAR_ROWS; row++)
    {
        uint32_t index = (uint32_t)router->similar_first + row;
        int16_t row_y = (int16_t)(48 + (int)row * 46
                                 + den_ui_arrival_y(&frame->motion, row));
        uint8_t selected = (uint8_t)(index == router->similar_selected);

        if (index >= total)
        {
            break;
        }
        if (selected != 0u)
        {
            den_ui_rect bar = {
                0u, (uint16_t)(row_y + 6 + frame->motion.dy), 3u, 26u
            };
            (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
        }
        if (index == 0u)
        {
            (void)den_ui_type_draw_width(frame, DEN_UI_NAME, 12,
                                         (int16_t)(row_y + 18), "Play all similar",
                                         selected ? DEN_UI_ACCENT : DEN_UI_INK, 296u);
            (void)den_ui_type_draw_width(frame, DEN_UI_META, 12,
                                         (int16_t)(row_y + 34),
                                         "Queue matched tracks in order",
                                         DEN_UI_MUTED, 296u);
        }
        else if (router->similar_items != NULL)
        {
            const den_ui_similar_item *item = &router->similar_items[index - 1u];
            uint16_t match_w = 0u;

            if (item->match != NULL)
            {
                uint32_t width = den_ui_type_width(DEN_UI_META, item->match);
                if (width < 60u)
                {
                    match_w = (uint16_t)(width + 10u);
                    (void)den_ui_type_draw(frame, DEN_UI_META,
                                           (uint16_t)(308u - width),
                                           (int16_t)(row_y + 18), item->match,
                                           selected ? DEN_UI_ACCENT : DEN_UI_MUTED);
                }
            }
            if (item->title != NULL)
            {
                (void)den_ui_type_draw_width(frame, DEN_UI_NAME, 12,
                                             (int16_t)(row_y + 18), item->title,
                                             selected ? DEN_UI_ACCENT : DEN_UI_INK,
                                             (uint16_t)(296u - match_w));
            }
            if (item->artist != NULL)
            {
                (void)den_ui_type_draw_width(frame, DEN_UI_META, 12,
                                             (int16_t)(row_y + 34), item->artist,
                                             DEN_UI_MUTED, 296u);
            }
        }
        if (((row + 1u) < DEN_UI_SIMILAR_ROWS) && ((index + 1u) < total))
        {
            (void)den_ui_hairline(frame, 12u, (uint16_t)(row_y + 43), 296u);
        }
    }
    return DEN_OK;
}

static const char *den_ui_extras_energy_label(uint8_t energy)
{
    if (energy < 64u)
    {
        return "Calm";
    }
    if (energy < 128u)
    {
        return "Moderate";
    }
    if (energy < 192u)
    {
        return "Energetic";
    }
    return "Intense";
}

static den_err den_ui_extras_draw_discovery(den_ui_frame *frame,
                                            const den_ui_router *router)
{
    const den_ui_now_playing *now_playing = &router->now_playing;
    unsigned i;
    char bpm[12];

    (void)den_ui_frame_clear(frame, DEN_UI_GROUND);
    if (router->extras_page == DEN_UI_EXTRAS_JOURNEY)
    {
        den_ui_albums_draw_header(frame, "Musical Journey", "This session",
                                  DEN_UI_ROOM_QUIET);
        if (router->journey_count == 0u)
        {
            den_ui_type_draw_centered(frame, DEN_UI_INFO, 126,
                                      "Play a song to begin", DEN_UI_MUTED);
        }
        for (i = 0u; i < router->journey_count; i++)
        {
            int16_t y = (int16_t)(64 + 34 * (int)i
                                 + den_ui_arrival_y(&frame->motion, i));
            (void)den_ui_type_draw(frame, DEN_UI_META, 12, y,
                                   i ? "Earlier" : "Latest", DEN_UI_MUTED);
            (void)den_ui_type_draw_width(frame, DEN_UI_NAME, 70, y,
                                         router->journey[i],
                                         i ? DEN_UI_INK : DEN_UI_ACCENT, 238u);
        }
        return DEN_OK;
    }
    if ((router->similar_open != 0u) && (router->similar_count > 0u)
        && (router->similar_items != NULL))
    {
        return den_ui_extras_draw_similar(frame, router);
    }
    den_ui_albums_draw_header(frame, "Sonic DNA", NULL, DEN_UI_ROOM_QUIET);
    if (now_playing->title != NULL)
    {
        (void)den_ui_type_draw_width(frame, DEN_UI_NAME, 12, 60,
                                     now_playing->title, DEN_UI_INK, 296u);
    }
    if (!now_playing->waveform_complete || !now_playing->title)
    {
        den_ui_type_draw_centered(frame, DEN_UI_INFO, 123,
            now_playing->title ? "Sync this song for audio analysis"
                               : "Play an analysed song to begin", DEN_UI_MUTED);
        return DEN_OK;
    }
    for (i = 0u; i < 8u; i++)
    {
        uint16_t height = (uint16_t)(1u + ((now_playing->bands[i] * 78u) >> 8));
        den_ui_rect bar;
        height = (uint16_t)den_ui_between(1, height,
                                         den_ui_arrival(&frame->motion, i));
        bar = (den_ui_rect){ (uint16_t)(14u + i * 37u),
                            (uint16_t)(152u - height), 32u, height };
        (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
    }
    (void)den_ui_type_draw(frame, DEN_UI_META, 12, 167, "Bass", DEN_UI_MUTED);
    (void)den_ui_type_draw(frame, DEN_UI_META, 278, 167, "Treble", DEN_UI_MUTED);
    den_ui_games_fmt_u32(bpm, sizeof bpm, now_playing->bpm);
    (void)den_ui_type_draw(frame, DEN_UI_INFO, 12, 191, "BPM", DEN_UI_MUTED);
    (void)den_ui_type_draw(frame, DEN_UI_INFO, 48, 191,
                           now_playing->bpm ? bpm : "Free", DEN_UI_INK);
    (void)den_ui_type_draw(frame, DEN_UI_INFO, 148, 191, "Energy", DEN_UI_MUTED);
    (void)den_ui_type_draw(frame, DEN_UI_INFO, 204, 191,
                           den_ui_extras_energy_label(now_playing->energy), DEN_UI_INK);
    (void)den_ui_hairline(frame, 12u, 204u, 296u);
    if ((router->similar_count > 0u) && (router->similar_items != NULL))
    {
        char count[16];
        uint32_t width;
        den_ui_extras_count_text(count, router->similar_count, " song", " songs");
        (void)den_ui_type_draw(frame, DEN_UI_INFO, 12, 226,
                               "Centre - Find similar", DEN_UI_ACCENT);
        width = den_ui_type_width(DEN_UI_META, count);
        (void)den_ui_type_draw(frame, DEN_UI_META, (uint16_t)(308u - width), 226,
                               count, DEN_UI_MUTED);
    }
    else
    {
        (void)den_ui_type_draw(frame, DEN_UI_META, 12, 226,
                               "Sync more tracks to find similar", DEN_UI_MUTED);
    }
    return DEN_OK;
}

den_err den_ui_extras_draw(den_ui_frame *frame, const den_ui_router *router)
{
    den_ui_games list;

    if (router->extras_page == DEN_UI_EXTRAS_LISTENING)
    {
        return den_ui_listening_draw(frame, &router->listening,
                                     router->now_playing.blind_mode);
    }
    if (router->extras_page != DEN_UI_EXTRAS_GAMES)
    {
        return den_ui_extras_draw_discovery(frame, router);
    }
    {
        const den_ui_chess *chess = &router->chess;
        uint32_t i;
        list = router->games;
        list.values[DEN_UI_GAME_CHESS] = chess->result ? "Finished" :
            (chess->pos.side || chess->pos.quiet || chess->pos.rights != 15u
             || chess->last_to != 64u) ? "Continue" :
            chess->pos.mode ? "vs iPod" : "Two players";
        for (i = 0u; i < 2u; i++)
        {
            const den_quiz_save *save = &router->quiz[i].save;
            list.values[i ? DEN_UI_GAME_TIMELINE : DEN_UI_GAME_NEEDLE] =
                save->stage == DEN_QUIZ_COMPLETE ? "Finished" :
                (save->stage == DEN_QUIZ_READY || save->stage == DEN_QUIZ_REVEAL)
                ? "Continue" : i ? "By year" : "5 seconds";
        }
    }
    return den_ui_games_draw(frame, &list);
}
