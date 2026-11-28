/* den_ui_now_playing.c — DenPod Now Playing horizontal stack (§4.4). */
#include "den_ui_now_playing.h"

#include "den_ui_albums.h"

#define NP_MARGIN 12u
#define NP_RIGHT_END 308u
#define NP_BAR_W 296u

static den_rgb565 rgb888_to_565(uint8_t r, uint8_t g, uint8_t b)
{
    return (den_rgb565)((((uint16_t)(r >> 3)) << 11) |
                        (((uint16_t)(g >> 2)) << 5) |
                        ((uint16_t)(b >> 3)));
}

static void draw_clipped_text(den_ui_frame *frame, den_ui_style style,
                              uint16_t x, uint16_t y, uint16_t max_w,
                              const char *text, den_ui_role role)
{
    den_ui_rect saved;
    uint16_t right;
    uint16_t s_right;
    uint16_t nx;
    uint16_t nr;
    uint16_t nw;

    if ((text == NULL) || (max_w == 0u))
    {
        return;
    }
    saved = frame->clip;
    right = (uint16_t)(x + max_w);
    s_right = (uint16_t)(saved.x + saved.w);
    nx = (x > saved.x) ? x : saved.x;
    nr = (right < s_right) ? right : s_right;
    nw = (nr > nx) ? (uint16_t)(nr - nx) : 0u;
    den_ui_frame_set_clip(frame, nx, saved.y, nw, saved.h);
    (void)den_ui_type_draw(frame, style, x, (int16_t)y, text, role);
    den_ui_frame_set_clip(frame, saved.x, saved.y, saved.w, saved.h);
}

static void fill_clipped_rgb(den_ui_frame *frame, uint16_t x, uint16_t y,
                             uint16_t w, uint16_t h, den_rgb565 color)
{
    uint16_t x0 = x;
    uint16_t y0 = y;
    uint16_t x1 = (uint16_t)(x + w);
    uint16_t y1 = (uint16_t)(y + h);
    uint16_t cx1 = (uint16_t)(frame->clip.x + frame->clip.w);
    uint16_t cy1 = (uint16_t)(frame->clip.y + frame->clip.h);

    if (x0 < frame->clip.x)
    {
        x0 = frame->clip.x;
    }
    if (y0 < frame->clip.y)
    {
        y0 = frame->clip.y;
    }
    if (x1 > cx1)
    {
        x1 = cx1;
    }
    if (y1 > cy1)
    {
        y1 = cy1;
    }
    if ((x1 > x0) && (y1 > y0))
    {
        den_fb_fill_rect(frame->fb, x0, y0, (uint16_t)(x1 - x0),
                         (uint16_t)(y1 - y0), color);
    }
}

static void draw_cover_120(den_ui_frame *frame, uint16_t x, uint16_t y,
                           const den_rgb565 *cover_120, uint8_t kind)
{
    static const uint8_t pal_rgb[6][9] = {
        { 0x1E, 0x2D, 0x3D, 0x2E, 0x4A, 0x62, 0xE8, 0xDF, 0xCE },
        { 0x2C, 0x22, 0x1E, 0x6B, 0x34, 0x23, 0xEF, 0xE6, 0xD8 },
        { 0x1C, 0x28, 0x26, 0x37, 0x5A, 0x53, 0xE4, 0xEC, 0xE9 },
        { 0x2B, 0x26, 0x2D, 0x58, 0x4B, 0x5C, 0xED, 0xE7, 0xEE },
        { 0x2F, 0x2A, 0x22, 0x75, 0x65, 0x4D, 0xF2, 0xEC, 0xE1 },
        { 0x1E, 0x24, 0x2B, 0x3B, 0x4A, 0x59, 0xE5, 0xEB, 0xF0 }
    };
    uint8_t k = kind;
    den_rgb565 bg;
    den_rgb565 mid;
    den_rgb565 fg;
    den_ui_rect bar;
    uint16_t dy;
    uint16_t dx;

    if (cover_120 != NULL)
    {
        uint16_t row;
        uint16_t col;
        for (row = 0u; row < DEN_UI_NP_COVER_SIZE; row++)
        {
            for (col = 0u; col < DEN_UI_NP_COVER_SIZE; col++)
            {
                fill_clipped_rgb(frame, (uint16_t)(x + col),
                                 (uint16_t)(y + row), 1u, 1u,
                                 cover_120[(uint32_t)row * DEN_UI_NP_COVER_SIZE + col]);
            }
        }
        return;
    }

    while (k >= 6u)
    {
        k = (uint8_t)(k - 6u);
    }
    bg = rgb888_to_565(pal_rgb[k][0], pal_rgb[k][1], pal_rgb[k][2]);
    mid = rgb888_to_565(pal_rgb[k][3], pal_rgb[k][4], pal_rgb[k][5]);
    fg = rgb888_to_565(pal_rgb[k][6], pal_rgb[k][7], pal_rgb[k][8]);

    fill_clipped_rgb(frame, x, y, DEN_UI_NP_COVER_SIZE, DEN_UI_NP_COVER_SIZE,
                     bg);
    fill_clipped_rgb(frame, (uint16_t)(x + 14u), (uint16_t)(y + 16u), 92u,
                     62u, mid);

    /* 40px vinyl circle at centre (60, 48) with 10px centre hole */
    for (dy = 0u; dy < 40u; dy++)
    {
        int32_t cy = (int32_t)dy - 20;
        for (dx = 0u; dx < 40u; dx++)
        {
            int32_t cx = (int32_t)dx - 20;
            int32_t d2 = (cx * cx) + (cy * cy);
            if ((d2 <= 400) && (d2 > 25))
            {
                fill_clipped_rgb(frame, (uint16_t)(x + 40u + dx),
                                 (uint16_t)(y + 28u + dy), 1u, 1u, fg);
            }
        }
    }

    fill_clipped_rgb(frame, (uint16_t)(x + 14u), (uint16_t)(y + 88u), 55u, 3u,
                     fg);
    bar.x = (uint16_t)(x + 14u);
    bar.y = (uint16_t)(y + 96u);
    bar.w = 36u;
    bar.h = 3u;
    (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
}

static den_ui_room_state effective_room(const den_ui_now_playing *np)
{
    if (np->room_override != DEN_UI_ROOM_QUIET)
    {
        return np->room_override;
    }
    return (np->playing != 0u) ? DEN_UI_ROOM_PLAYING : DEN_UI_ROOM_QUIET;
}

static void draw_volume_bar(den_ui_frame *frame, uint8_t volume_255)
{
    den_ui_rect r;
    uint16_t bar_x = 42u;
    uint16_t bar_w = 266u;
    uint16_t fill_w = (uint16_t)(((uint32_t)bar_w * (uint32_t)volume_255) >> 8);

    (void)den_ui_type_draw(frame, DEN_UI_META, NP_MARGIN, 224u, "Vol",
                           DEN_UI_MUTED);
    r.x = bar_x;
    r.y = 220u;
    r.w = bar_w;
    r.h = 2u;
    (void)den_ui_fill(frame, r, DEN_UI_HAIRLINE_ROLE);

    if (fill_w > bar_w)
    {
        fill_w = bar_w;
    }
    if (fill_w > 0u)
    {
        r.w = fill_w;
        (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
    }
}

static void draw_full(den_ui_frame *frame, const den_ui_now_playing *np)
{
    den_ui_rect bar;
    uint16_t text_x = 148u;
    uint16_t text_w = (uint16_t)(NP_RIGHT_END - text_x);
    uint16_t fill_w;
    const char *mode_tag = NULL;

    den_ui_albums_draw_header(frame, "Now playing", np->track_of,
                              effective_room(np));
    draw_cover_120(frame, NP_MARGIN, 44u, np->cover_120, np->cover_kind);

    draw_clipped_text(frame, DEN_UI_NAME, text_x, 66u, text_w, np->title,
                      DEN_UI_INK);
    draw_clipped_text(frame, DEN_UI_META, text_x, 84u, text_w, np->artist,
                      DEN_UI_INK);
    draw_clipped_text(frame, DEN_UI_META, text_x, 99u, text_w, np->album,
                      DEN_UI_MUTED);

    if ((np->show_format != 0u) && (np->format != NULL))
    {
        draw_clipped_text(frame, DEN_UI_META, text_x, 122u, text_w, np->format,
                          DEN_UI_MUTED);
    }

    if ((np->shuffle != 0u) && (np->repeat != (uint8_t)DEN_UI_NP_REPEAT_OFF))
    {
        mode_tag = (np->repeat == (uint8_t)DEN_UI_NP_REPEAT_ONE)
                       ? "Shuffle - Repeat 1"
                       : "Shuffle - Repeat";
    }
    else if (np->shuffle != 0u)
    {
        mode_tag = "Shuffle";
    }
    else if (np->repeat == (uint8_t)DEN_UI_NP_REPEAT_ALL)
    {
        mode_tag = "Repeat";
    }
    else if (np->repeat == (uint8_t)DEN_UI_NP_REPEAT_ONE)
    {
        mode_tag = "Repeat 1";
    }

    if (mode_tag != NULL)
    {
        draw_clipped_text(frame, DEN_UI_META, text_x, 140u, text_w, mode_tag,
                          DEN_UI_ACCENT);
    }

    /* Progress bar at y=184 */
    bar.x = NP_MARGIN;
    bar.y = 184u;
    bar.w = NP_BAR_W;
    bar.h = 2u;
    (void)den_ui_fill(frame, bar, DEN_UI_HAIRLINE_ROLE);

    fill_w = (uint16_t)(((uint32_t)NP_BAR_W * (uint32_t)np->progress_255) >> 8);
    if (fill_w > NP_BAR_W)
    {
        fill_w = NP_BAR_W;
    }
    if (fill_w > 0u)
    {
        bar.w = fill_w;
        (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
    }

    if (np->elapsed != NULL)
    {
        (void)den_ui_type_draw(frame, DEN_UI_META, NP_MARGIN, 200u,
                               np->elapsed, DEN_UI_MUTED);
    }
    if (np->remaining != NULL)
    {
        uint32_t rw = den_ui_type_width(DEN_UI_META, np->remaining);
        uint16_t rx = (rw < NP_RIGHT_END) ? (uint16_t)(NP_RIGHT_END - rw)
                                          : NP_MARGIN;
        (void)den_ui_type_draw(frame, DEN_UI_META, rx, 200u, np->remaining,
                               DEN_UI_MUTED);
    }

    if (np->volume_visible != 0u)
    {
        draw_volume_bar(frame, np->volume_255);
    }
}

static void draw_minimal(den_ui_frame *frame, const den_ui_now_playing *np)
{
    uint16_t cover_x = 100u; /* (320 - 120) >> 1 */
    uint32_t tw;
    uint32_t aw;
    uint16_t tx;
    uint16_t ax;

    den_ui_albums_draw_header(frame, "Now playing", NULL, effective_room(np));
    draw_cover_120(frame, cover_x, 46u, np->cover_120, np->cover_kind);

    if (np->title != NULL)
    {
        tw = den_ui_type_width(DEN_UI_NAME, np->title);
        tx = (tw < DEN_UI_COLUMN)
                 ? (uint16_t)(NP_MARGIN + ((DEN_UI_COLUMN - tw) >> 1))
                 : NP_MARGIN;
        draw_clipped_text(frame, DEN_UI_NAME, tx, 190u, DEN_UI_COLUMN,
                          np->title, DEN_UI_INK);
    }
    if (np->artist != NULL)
    {
        aw = den_ui_type_width(DEN_UI_META, np->artist);
        ax = (aw < DEN_UI_COLUMN)
                 ? (uint16_t)(NP_MARGIN + ((DEN_UI_COLUMN - aw) >> 1))
                 : NP_MARGIN;
        draw_clipped_text(frame, DEN_UI_META, ax, 208u, DEN_UI_COLUMN,
                          np->artist, DEN_UI_MUTED);
    }
}

static void draw_vinyl(den_ui_frame *frame, uint16_t cx, uint16_t cy,
                       uint8_t phase)
{
    int32_t dy;
    int32_t dx;
    den_ui_rect r;
    static const int8_t mark_dx[4] = { 0, 22, 0, -22 };
    static const int8_t mark_dy[4] = { -22, 0, 22, 0 };
    uint8_t p = (uint8_t)(phase & 3u);

    for (dy = -48; dy <= 48; dy++)
    {
        for (dx = -48; dx <= 48; dx++)
        {
            int32_t d2 = (dx * dx) + (dy * dy);
            if ((d2 <= 2304) && (d2 > 16))
            {
                den_ui_role role = DEN_UI_INK;
                if (d2 <= 256)
                {
                    role = DEN_UI_ACCENT;
                }
                else if ((d2 >= 784) && (d2 <= 841))
                {
                    role = DEN_UI_MUTED;
                }
                else if ((d2 >= 1444) && (d2 <= 1521))
                {
                    role = DEN_UI_MUTED;
                }
                r.x = (uint16_t)((int32_t)cx + dx);
                r.y = (uint16_t)((int32_t)cy + dy);
                r.w = 1u;
                r.h = 1u;
                (void)den_ui_fill(frame, r, role);
            }
        }
    }

    /* Rotating groove highlight */
    r.x = (uint16_t)((int32_t)cx + (int32_t)mark_dx[p] - 2);
    r.y = (uint16_t)((int32_t)cy + (int32_t)mark_dy[p] - 2);
    r.w = 4u;
    r.h = 4u;
    (void)den_ui_fill(frame, r, DEN_UI_GROUND);
}

static void draw_lyrics(den_ui_frame *frame, const den_ui_now_playing *np)
{
    uint32_t i;
    uint16_t lx = 140u;
    uint16_t lw = (uint16_t)(NP_RIGHT_END - lx);

    den_ui_albums_draw_header(frame, "Lyrics", NULL, effective_room(np));
    draw_vinyl(frame, 68u, 128u, np->vinyl_phase);

    if ((np->lyric_count == 0u) || (np->lyrics == NULL))
    {
        (void)den_ui_type_draw(frame, DEN_UI_BODY, lx, 124u, "No lyrics",
                               DEN_UI_MUTED);
        return;
    }

    for (i = 0u; i < DEN_UI_NP_LYRIC_ROWS; i++)
    {
        uint32_t idx = np->lyric_first + i;
        uint16_t y = (uint16_t)(60u + (i * 28u));
        den_ui_role role;

        if (idx >= np->lyric_count)
        {
            break;
        }
        role = (idx == np->lyric_active) ? DEN_UI_INK : DEN_UI_MUTED;
        draw_clipped_text(frame, DEN_UI_BODY, lx, y, lw, np->lyrics[idx], role);
    }
}

static void draw_queue(den_ui_frame *frame, const den_ui_now_playing *np)
{
    uint32_t row;

    den_ui_albums_draw_header(frame, "Queue", np->queue_count_text,
                              effective_room(np));

    if ((np->queue_count == 0u) || (np->queue == NULL))
    {
        (void)den_ui_type_draw(frame, DEN_UI_BODY, NP_MARGIN, 118u,
                               "Queue is empty", DEN_UI_MUTED);
        return;
    }

    for (row = 0u; row < DEN_UI_NP_QUEUE_ROWS; row++)
    {
        uint32_t idx = np->queue_first + row;
        uint16_t row_y;
        uint16_t baseline;
        const den_ui_np_queue_item *item;
        uint8_t is_sel;
        uint16_t dur_w = 0u;
        uint16_t title_max;

        if (idx >= np->queue_count)
        {
            break;
        }
        row_y = (uint16_t)(38u + (row * 26u));
        baseline = (uint16_t)(row_y + 17u);
        item = &np->queue[idx];
        is_sel = (idx == np->queue_selected);

        if (is_sel)
        {
            den_ui_rect bar;
            bar.x = 0u;
            bar.y = (uint16_t)(row_y + 3u);
            bar.w = 3u;
            bar.h = 18u;
            (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
        }

        if (item->duration != NULL)
        {
            uint32_t dw = den_ui_type_width(DEN_UI_META, item->duration);
            if (dw < DEN_UI_COLUMN)
            {
                dur_w = (uint16_t)dw;
                (void)den_ui_type_draw(frame, DEN_UI_META,
                                       (uint16_t)(NP_RIGHT_END - dur_w),
                                       (int16_t)baseline, item->duration,
                                       DEN_UI_MUTED);
                dur_w = (uint16_t)(dur_w + 8u);
            }
        }

        title_max = (uint16_t)(DEN_UI_COLUMN - dur_w);
        draw_clipped_text(frame, DEN_UI_NAME, NP_MARGIN, baseline, title_max,
                          item->title, is_sel ? DEN_UI_ACCENT : DEN_UI_INK);
    }
}

void den_ui_now_playing_init(den_ui_now_playing *np)
{
    if (np == NULL)
    {
        return;
    }
    np->view = (uint8_t)DEN_UI_NP_VIEW_FULL;
    np->playing = 0u;
    np->shuffle = 0u;
    np->repeat = (uint8_t)DEN_UI_NP_REPEAT_OFF;
    np->show_format = 1u;
    np->progress_255 = 0u;
    np->volume_255 = 128u;
    np->volume_visible = 0u;
    np->vinyl_phase = 0u;
    np->cover_kind = 0u;

    np->title = NULL;
    np->artist = NULL;
    np->album = NULL;
    np->track_of = NULL;
    np->elapsed = NULL;
    np->remaining = NULL;
    np->format = NULL;
    np->cover_120 = NULL;

    np->lyrics = NULL;
    np->lyric_count = 0u;
    np->lyric_first = 0u;
    np->lyric_active = 0u;

    np->queue = NULL;
    np->queue_count = 0u;
    np->queue_selected = 0u;
    np->queue_first = 0u;
    np->queue_count_text = NULL;

    np->room_override = DEN_UI_ROOM_QUIET;
}

void den_ui_now_playing_press_center(den_ui_now_playing *np)
{
    if (np == NULL)
    {
        return;
    }
    np->view = (uint8_t)((np->view + 1u) & 3u);
}

uint8_t den_ui_now_playing_press_menu(den_ui_now_playing *np)
{
    if (np == NULL)
    {
        return 1u;
    }
    if (np->view != (uint8_t)DEN_UI_NP_VIEW_FULL)
    {
        np->view = (uint8_t)DEN_UI_NP_VIEW_FULL;
        return 0u;
    }
    return 1u;
}

void den_ui_now_playing_wheel(den_ui_now_playing *np, int32_t delta)
{
    int64_t next;

    if (np == NULL)
    {
        return;
    }
    if (np->view == (uint8_t)DEN_UI_NP_VIEW_QUEUE)
    {
        if (np->queue_count == 0u)
        {
            return;
        }
        next = (int64_t)np->queue_selected + (int64_t)delta;
        if (next < 0)
        {
            next = 0;
        }
        if (next >= (int64_t)np->queue_count)
        {
            next = (int64_t)np->queue_count - 1;
        }
        np->queue_selected = (uint32_t)next;
        if (np->queue_selected < np->queue_first)
        {
            np->queue_first = np->queue_selected;
        }
        if (np->queue_selected >= (np->queue_first + DEN_UI_NP_QUEUE_ROWS))
        {
            np->queue_first =
                (np->queue_selected - DEN_UI_NP_QUEUE_ROWS) + 1u;
        }
        return;
    }

    next = (int64_t)np->volume_255 + (int64_t)delta;
    if (next < 0)
    {
        next = 0;
    }
    if (next > 255)
    {
        next = 255;
    }
    np->volume_255 = (uint8_t)next;
    np->volume_visible = 1u;
}

den_err den_ui_now_playing_draw(den_ui_frame *frame,
                                const den_ui_now_playing *np)
{
    if ((frame == NULL) || (frame->fb == NULL))
    {
        return DEN_ERR_STATE;
    }
    if ((np == NULL) || ((uint32_t)np->view >= DEN_UI_NP_VIEW_COUNT))
    {
        return DEN_ERR_ARGUMENT;
    }

    (void)den_ui_frame_clear(frame, DEN_UI_GROUND);

    switch ((den_ui_np_view)np->view)
    {
        case DEN_UI_NP_VIEW_FULL:
            draw_full(frame, np);
            break;
        case DEN_UI_NP_VIEW_MINIMAL:
            draw_minimal(frame, np);
            break;
        case DEN_UI_NP_VIEW_LYRICS:
            draw_lyrics(frame, np);
            break;
        case DEN_UI_NP_VIEW_QUEUE:
            draw_queue(frame, np);
            break;
        default:
            return DEN_ERR_ARGUMENT;
    }

    return DEN_OK;
}
