#include "den_ui_music_game.h"
#include "den_ui_albums.h"

void den_ui_music_reset(den_ui_music_game *g, int timeline, int fresh)
{
    den_quiz_save *s = &g->save;
    uint32_t i;
    if (fresh || s->stage == DEN_QUIZ_LOADING)
    {
        for (i = 0u; i < 4u; i++)
            s->hash[i] = 0u;
        s->count = 0u;
        s->answer = 0u;
        for (i = 0; i < 4; i++)
            s->order[i] = (uint8_t)i;
    }
    if (fresh)
        g->restoring = 0u;
    s->answer = s->order[0];
    s->timeline = (uint8_t)timeline;
    s->selected = s->attempts = s->score = s->used = 0u;
    s->stage = s->count ? DEN_QUIZ_READY : DEN_QUIZ_IDLE;
    g->playing = g->correct = 0u;
    g->request = (uint8_t)(!timeline && s->count);
    g->dirty = 1u;
}

void den_ui_music_turn(den_ui_music_game *g, int delta)
{
    den_quiz_save *s = &g->save;
    int i = s->selected;
    if (!delta || g->restoring || s->stage != DEN_QUIZ_READY)
        return;
    do
    {
        i += delta;
        if (i < 0 || i >= s->count)
            return;
    } while (s->used & (1u << i));
    s->selected = (uint8_t)i;
    g->dirty = 1u;
}

void den_ui_music_choose(den_ui_music_game *g)
{
    den_quiz_save *s = &g->save;
    uint8_t i;
    if (g->restoring)
        return;
    if (s->stage == DEN_QUIZ_EMPTY || s->stage == DEN_QUIZ_ERROR)
    {
        den_ui_music_reset(g, s->timeline, 1);
        return;
    }
    if (s->stage == DEN_QUIZ_REVEAL)
    {
        if (s->attempts >= s->count)
        {
            s->stage = DEN_QUIZ_COMPLETE;
        }
        else
        {
            s->stage = DEN_QUIZ_READY;
            s->selected = 0u;
            if (s->used & 1u)
                den_ui_music_turn(g, 1);
            if (!s->timeline)
            {
                s->answer = s->order[s->attempts];
                g->request = 1u;
            }
        }
        g->dirty = 1u;
        return;
    }
    if (g->restoring || s->stage != DEN_QUIZ_READY)
        return;
    if (s->timeline)
    {
        s->answer = s->selected;
        for (i = 0u; i < s->count; i++)
            if (!(s->used & (1u << i)) && g->year[i] < g->year[s->answer])
                s->answer = i;
        s->used |= (uint8_t)(1u << s->answer);
    }
    g->correct = (uint8_t)(s->answer == s->selected);
    if (g->correct)
        s->score++;
    s->attempts++;
    s->stage = DEN_QUIZ_REVEAL;
    g->request = 0u;
    g->dirty = 1u;
}

den_err den_ui_music_draw(den_ui_frame *f, const den_ui_music_game *g)
{
    if (!f || !g)
        return DEN_ERR_ARGUMENT;
    const den_quiz_save *s = &g->save;
    uint8_t i;
    char score[8] = {'0', ' ', '/', ' ', '0', 0};
    int reveal = s->stage == DEN_QUIZ_REVEAL || s->stage == DEN_QUIZ_COMPLETE;
    const char *prompt = s->timeline  ? "Which came first?"
                         : g->playing ? "Listening..."
                                      : "Name the track";
    score[0] = (char)('0' + s->score);
    score[4] = (char)('0' + s->attempts);
    (void)den_ui_frame_clear(f, DEN_UI_GROUND);
    den_ui_albums_draw_header(f, s->timeline ? "Music Timeline" : "Needle Drop",
                              s->attempts ? score : NULL, DEN_UI_ROOM_QUIET);
    if (g->restoring || s->stage < DEN_QUIZ_READY || s->stage >= DEN_QUIZ_EMPTY)
    {
        den_ui_type_draw_centered(f, DEN_UI_NAME, 108,
                                  s->stage == DEN_QUIZ_ERROR   ? "Track unavailable"
                                  : s->stage == DEN_QUIZ_EMPTY ? "More music needed"
                                                               : "Finding tracks...",
                                  DEN_UI_INK);
        if (s->stage >= DEN_QUIZ_EMPTY)
        {
            den_ui_type_draw_centered(f, DEN_UI_META, 134,
                                      s->timeline
                                          ? "Sync songs from two different years"
                                          : "Sync two playable songs of 5 s or longer",
                                      DEN_UI_MUTED);
            den_ui_type_draw_centered(f, DEN_UI_META, 228,
                                      "Centre retries   ·   Menu returns", DEN_UI_MUTED);
        }
        return DEN_OK;
    }
    if (s->stage == DEN_QUIZ_COMPLETE)
        prompt = "Round complete";
    else if (reveal)
        prompt = g->correct ? "Correct!" : "The answer is marked";
    den_ui_type_draw_centered(f, DEN_UI_NAME, 55, prompt, DEN_UI_INK);
    for (i = 0u; i < s->count; i++)
    {
        int marked = i == (reveal ? s->answer : s->selected);
        uint16_t y = (uint16_t)(78u + i * 37u);
        if (marked)
        {
            den_ui_rect bar = {0u, (uint16_t)(y - 12 + f->motion.dy), 3u, 28u};
            (void)den_ui_fill(f, bar, DEN_UI_ACCENT);
        }
        (void)den_ui_type_draw_width(f, DEN_UI_NAME, 12, (int16_t)y, g->title[i],
                                     marked                  ? DEN_UI_ACCENT
                                     : (s->used & (1u << i)) ? DEN_UI_MUTED
                                                             : DEN_UI_INK,
                                     244u);
        (void)den_ui_type_draw_width(f, DEN_UI_META, 12, (int16_t)(y + 14u), g->artist[i],
                                     DEN_UI_MUTED, 244u);
        if (s->timeline && (s->used & (1u << i)))
        {
            char year[6];
            den_ui_games_fmt_u32(year, sizeof year, g->year[i]);
            (void)den_ui_type_draw(f, DEN_UI_INFO, 272, (int16_t)y, year, DEN_UI_MUTED);
        }
    }
    den_ui_type_draw_centered(f, DEN_UI_META, 229,
                              s->stage == DEN_QUIZ_COMPLETE ? "Centre for options"
                              : reveal                      ? "Centre continues"
                              : s->timeline
                                  ? "Centre chooses   ·   Play options"
                                  : "Centre guesses   ·   Next replays   ·   Play options",
                              DEN_UI_MUTED);
    return DEN_OK;
}
