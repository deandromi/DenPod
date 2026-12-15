/* den_ui_now_playing.c — DenPod Now Playing horizontal stack (§4.4). */
#include "den_ui_now_playing.h"

#include "den_ui_albums.h"

#define NP_MARGIN 12u
#define NP_RIGHT_END 308u

static const uint8_t cover_pal_rgb[6][9] = {
    { 0x1E, 0x2D, 0x3D, 0x2E, 0x4A, 0x62, 0xE8, 0xDF, 0xCE },
    { 0x2C, 0x22, 0x1E, 0x6B, 0x34, 0x23, 0xEF, 0xE6, 0xD8 },
    { 0x1C, 0x28, 0x26, 0x37, 0x5A, 0x53, 0xE4, 0xEC, 0xE9 },
    { 0x2B, 0x26, 0x2D, 0x58, 0x4B, 0x5C, 0xED, 0xE7, 0xEE },
    { 0x2F, 0x2A, 0x22, 0x75, 0x65, 0x4D, 0xF2, 0xEC, 0xE1 },
    { 0x1E, 0x24, 0x2B, 0x3B, 0x4A, 0x59, 0xE5, 0xEB, 0xF0 }
};

static den_rgb565 rgb888_to_565(uint8_t r, uint8_t g, uint8_t b)
{
    return (den_rgb565)((((uint16_t)(r >> 3)) << 11) |
                        (((uint16_t)(g >> 2)) << 5) |
                        ((uint16_t)(b >> 3)));
}

static void draw_soft_card(den_ui_frame *frame, uint16_t x, uint16_t y,
                           uint16_t w, uint16_t h)
{
    den_rgb565 soft = rgb888_to_565(0xF6u, 0xF3u, 0xEDu);
    den_ui_rect r;

    den_ui_frame_fill_clipped_rgb(frame, x, y, w, h, soft);

    r.x = x;
    r.y = y;
    r.w = w;
    r.h = 1u;
    (void)den_ui_fill(frame, r, DEN_UI_HAIRLINE_ROLE);

    r.y = (uint16_t)(((uint32_t)y + (uint32_t)h) - 1u);
    (void)den_ui_fill(frame, r, DEN_UI_HAIRLINE_ROLE);

    r.y = y;
    r.w = 1u;
    r.h = h;
    (void)den_ui_fill(frame, r, DEN_UI_HAIRLINE_ROLE);

    r.x = (uint16_t)(((uint32_t)x + (uint32_t)w) - 1u);
    (void)den_ui_fill(frame, r, DEN_UI_HAIRLINE_ROLE);
}

static void draw_cover_112(den_ui_frame *frame, uint16_t x, uint16_t y,
                           const den_rgb565 *cover_112, uint8_t kind)
{
    uint8_t k = kind;
    den_rgb565 bg;
    den_rgb565 mid;
    den_rgb565 fg;
    den_ui_rect bar;
    uint16_t dy;
    uint16_t dx;

    if (cover_112 != NULL)
    {
        den_ui_frame_blit_clipped_rgb565(frame, (int32_t)x, (int32_t)y,
                                         (uint16_t)DEN_UI_NP_COVER_SIZE,
                                         (uint16_t)DEN_UI_NP_COVER_SIZE,
                                         cover_112,
                                         (uint16_t)DEN_UI_NP_COVER_SIZE);
        return;
    }

    while (k >= 6u)
    {
        k = (uint8_t)(k - 6u);
    }
    bg = rgb888_to_565(cover_pal_rgb[k][0], cover_pal_rgb[k][1],
                       cover_pal_rgb[k][2]);
    mid = rgb888_to_565(cover_pal_rgb[k][3], cover_pal_rgb[k][4],
                        cover_pal_rgb[k][5]);
    fg = rgb888_to_565(cover_pal_rgb[k][6], cover_pal_rgb[k][7],
                       cover_pal_rgb[k][8]);

    den_ui_frame_fill_clipped_rgb(frame, x, y, DEN_UI_NP_COVER_SIZE,
                                  DEN_UI_NP_COVER_SIZE, bg);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 13u),
                                  (uint16_t)(y + 16u), 85u, 58u, mid);

    /* 38px vinyl circle at centre (56, 45) with 8px centre hole */
    for (dy = 0u; dy < 38u; dy++)
    {
        int32_t cy = (int32_t)dy - 19;
        for (dx = 0u; dx < 38u; dx++)
        {
            int32_t cx = (int32_t)dx - 19;
            int32_t d2 = (cx * cx) + (cy * cy);
            if ((d2 <= 361) && (d2 > 16))
            {
                den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 37u + dx),
                                              (uint16_t)(y + 26u + dy), 1u, 1u,
                                              fg);
            }
        }
    }

    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 13u),
                                  (uint16_t)(y + 83u), 52u, 3u, fg);
    bar.x = (uint16_t)(x + 13u);
    bar.y = (uint16_t)(y + 91u);
    bar.w = 34u;
    bar.h = 3u;
    (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
}

static void draw_cover_32(den_ui_frame *frame, uint16_t x, uint16_t y,
                          uint8_t kind)
{
    uint8_t k = kind;
    den_rgb565 bg;
    den_rgb565 mid;
    den_rgb565 fg;
    den_ui_rect bar;

    while (k >= 6u)
    {
        k = (uint8_t)(k - 6u);
    }
    bg = rgb888_to_565(cover_pal_rgb[k][0], cover_pal_rgb[k][1],
                       cover_pal_rgb[k][2]);
    mid = rgb888_to_565(cover_pal_rgb[k][3], cover_pal_rgb[k][4],
                        cover_pal_rgb[k][5]);
    fg = rgb888_to_565(cover_pal_rgb[k][6], cover_pal_rgb[k][7],
                       cover_pal_rgb[k][8]);

    den_ui_frame_fill_clipped_rgb(frame, x, y, 32u, 32u, bg);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 4u),
                                  (uint16_t)(y + 4u), 24u, 17u, mid);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 11u),
                                  (uint16_t)(y + 8u), 10u, 9u, fg);
    bar.x = (uint16_t)(x + 4u);
    bar.y = (uint16_t)(y + 25u);
    bar.w = 12u;
    bar.h = 2u;
    (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
}

static void draw_line_role(den_ui_frame *frame, int32_t x0, int32_t y0,
                           int32_t x1, int32_t y1, uint16_t thick,
                           den_ui_role role)
{
    int32_t dx = (x1 >= x0) ? (x1 - x0) : (x0 - x1);
    int32_t sx = (x0 < x1) ? 1 : -1;
    int32_t dy = (y1 >= y0) ? -(y1 - y0) : -(y0 - y1);
    int32_t sy = (y0 < y1) ? 1 : -1;
    int32_t err = dx + dy;

    for (;;)
    {
        if ((x0 >= 0) && (y0 >= 0))
        {
            den_ui_rect r;
            r.x = (uint16_t)x0;
            r.y = (uint16_t)y0;
            r.w = thick;
            r.h = thick;
            (void)den_ui_fill(frame, r, role);
        }
        if ((x0 == x1) && (y0 == y1))
        {
            break;
        }
        {
            int32_t e2 = 2 * err;
            if (e2 >= dy)
            {
                err += dy;
                x0 += sx;
            }
            if (e2 <= dx)
            {
                err += dx;
                y0 += sy;
            }
        }
    }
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

    (void)den_ui_type_draw(frame, DEN_UI_META, NP_MARGIN, 236u, "Vol",
                           DEN_UI_MUTED);
    r.x = bar_x;
    r.y = 231u;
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

/* The FULL view's clock band: the white transport area, its progress
 * track and playhead, and the elapsed/duration/remaining timestamps. Both
 * the full draw and the clock-only redraw run this one helper, so a tick
 * writes exactly the pixels a full draw would write in these rows. */
static void draw_clock_band(den_ui_frame *frame, const den_ui_now_playing *np)
{
    den_ui_rect bar;
    uint16_t track_x = 16u;
    uint16_t track_w = 288u;
    uint16_t fill_w;

    /* Clear the prior tick, including the moving playhead and old digits. */
    den_ui_rect band = { NP_MARGIN, 170u, 296u, 54u };
    (void)den_ui_fill(frame, band, DEN_UI_GROUND);

    bar.x = track_x;
    bar.y = 188u;
    bar.w = track_w;
    bar.h = 2u;
    (void)den_ui_fill(frame, bar, DEN_UI_HAIRLINE_ROLE);

    fill_w = (uint16_t)(((uint32_t)track_w * (uint32_t)np->progress_255) >> 8);
    if (np->progress_255 == 255u)
    {
        fill_w = track_w;
    }
    if (fill_w > 0u)
    {
        bar.w = fill_w;
        (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
    }

    /* 6x6 playhead knob (8x8 while scrubbing) */
    if (np->scrub_active != 0u)
    {
        bar.x = (uint16_t)(((uint32_t)track_x + (uint32_t)fill_w) - 4u);
        bar.y = 185u;
        bar.w = 8u;
        bar.h = 8u;
    }
    else
    {
        bar.x = (uint16_t)(((uint32_t)track_x + (uint32_t)fill_w) - 3u);
        bar.y = 186u;
        bar.w = 6u;
        bar.h = 6u;
    }
    (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);

    if (np->elapsed != NULL)
    {
        (void)den_ui_type_draw(frame, DEN_UI_INFO, track_x, 214u, np->elapsed,
                               DEN_UI_INK);
    }
    if (np->duration != NULL)
    {
        uint32_t dw = den_ui_type_width(DEN_UI_INFO, np->duration);
        uint16_t dx = (dw < 120u) ? (uint16_t)(160u - (dw >> 1)) : 120u;
        (void)den_ui_type_draw(frame, DEN_UI_INFO, dx, 214u, np->duration,
                               DEN_UI_MUTED);
    }
    if (np->remaining != NULL)
    {
        uint32_t rw = den_ui_type_width(DEN_UI_INFO, np->remaining);
        uint16_t rx = (rw < 296u) ? (uint16_t)(304u - rw) : track_x;
        (void)den_ui_type_draw(frame, DEN_UI_INFO, rx, 214u, np->remaining,
                               DEN_UI_MUTED);
    }
}

static void draw_full(den_ui_frame *frame, const den_ui_now_playing *np)
{
    uint16_t text_x = 140u;
    uint16_t text_w = (uint16_t)(NP_RIGHT_END - text_x);
    const char *mode_tag = NULL;

    den_ui_albums_draw_header(frame, "Now playing", np->track_of,
                              effective_room(np));
    draw_cover_112(frame, NP_MARGIN, 44u, np->cover_112, np->cover_kind);

    den_ui_type_draw_clipped(frame, DEN_UI_NAME, text_x, 68, text_w, np->title,
                             DEN_UI_INK);
    den_ui_type_draw_clipped(frame, DEN_UI_INFO, text_x, 88, text_w, np->artist,
                             DEN_UI_INK);
    den_ui_type_draw_clipped(frame, DEN_UI_META, text_x, 104, text_w, np->album,
                             DEN_UI_MUTED);

    (void)den_ui_hairline(frame, text_x, 116u, text_w);

    if ((np->show_format != 0u) && (np->format != NULL))
    {
        den_ui_type_draw_clipped(frame, DEN_UI_META, text_x, 134, text_w,
                                 np->format, DEN_UI_MUTED);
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

    if ((mode_tag != NULL) && (np->scrub_active == 0u))
    {
        den_ui_type_draw_clipped(frame, DEN_UI_META, text_x, 151, text_w,
                                 mode_tag, DEN_UI_INK);
    }
    if (np->scrub_active != 0u)
    {
        const char *scrub_tag = "Scrub";
        uint32_t sw = den_ui_type_width(DEN_UI_META, scrub_tag);
        uint16_t sx = (sw < text_w) ? (uint16_t)(NP_RIGHT_END - sw) : text_x;
        (void)den_ui_type_draw(frame, DEN_UI_META, sx, 151u, scrub_tag,
                               DEN_UI_INK);
    }

    draw_clock_band(frame, np);

    if (np->volume_visible != 0u)
    {
        draw_volume_bar(frame, np->volume_255);
    }
}

static void draw_minimal(den_ui_frame *frame, const den_ui_now_playing *np)
{
    uint16_t cover_x = 104u; /* (320 - 112) >> 1 */
    uint32_t tw;
    uint32_t aw;
    uint16_t tx;
    uint16_t ax;

    den_ui_albums_draw_header(frame, "Now playing", NULL, effective_room(np));
    draw_cover_112(frame, cover_x, 48u, np->cover_112, np->cover_kind);

    if (np->title != NULL)
    {
        tw = den_ui_type_width(DEN_UI_NAME, np->title);
        tx = (tw < DEN_UI_COLUMN)
                 ? (uint16_t)(NP_MARGIN + ((DEN_UI_COLUMN - tw) >> 1))
                 : NP_MARGIN;
        den_ui_type_draw_clipped(frame, DEN_UI_NAME, tx, 188, DEN_UI_COLUMN,
                                 np->title, DEN_UI_INK);
    }
    if (np->artist != NULL)
    {
        aw = den_ui_type_width(DEN_UI_META, np->artist);
        ax = (aw < DEN_UI_COLUMN)
                 ? (uint16_t)(NP_MARGIN + ((DEN_UI_COLUMN - aw) >> 1))
                 : NP_MARGIN;
        den_ui_type_draw_clipped(frame, DEN_UI_META, ax, 206, DEN_UI_COLUMN,
                                 np->artist, DEN_UI_MUTED);
    }
}

static void draw_turntable(den_ui_frame *frame, uint8_t phase)
{
    int32_t dy;
    int32_t dx;
    uint16_t cx = 66u;
    uint16_t cy = 134u;
    den_rgb565 groove = rgb888_to_565(0x2Du, 0x29u, 0x23u);
    den_ui_rect r;
    static const int8_t mark_dx[4] = { 0, 22, 0, -22 };
    static const int8_t mark_dy[4] = { -22, 0, 22, 0 };
    uint8_t p = (uint8_t)(phase & 3u);

    /* Turntable plinth */
    draw_soft_card(frame, 12u, 54u, 118u, 148u);

    /* Vinyl platter (r=46) */
    for (dy = -46; dy <= 46; dy++)
    {
        for (dx = -46; dx <= 46; dx++)
        {
            int32_t d2 = (dx * dx) + (dy * dy);
            if ((d2 <= 2116) && (d2 > 12))
            {
                uint16_t px = (uint16_t)((int32_t)cx + dx);
                uint16_t py = (uint16_t)((int32_t)cy + dy);
                if (d2 <= 225)
                {
                    r.x = px;
                    r.y = py;
                    r.w = 1u;
                    r.h = 1u;
                    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
                }
                else if (((d2 >= 1400) && (d2 <= 1480)) ||
                         ((d2 >= 870) && (d2 <= 930)) ||
                         ((d2 >= 460) && (d2 <= 505)))
                {
                    den_ui_frame_fill_clipped_rgb(frame, px, py, 1u, 1u,
                                                  groove);
                }
                else
                {
                    r.x = px;
                    r.y = py;
                    r.w = 1u;
                    r.h = 1u;
                    (void)den_ui_fill(frame, r, DEN_UI_INK);
                }
            }
        }
    }

    /* Rotating groove highlight */
    r.x = (uint16_t)((int32_t)cx + (int32_t)mark_dx[p] - 1);
    r.y = (uint16_t)((int32_t)cy + (int32_t)mark_dy[p] - 1);
    r.w = 3u;
    r.h = 3u;
    (void)den_ui_fill(frame, r, DEN_UI_GROUND);

    /* Tonearm pivot at (114, 72) */
    for (dy = -7; dy <= 7; dy++)
    {
        for (dx = -7; dx <= 7; dx++)
        {
            int32_t d2 = (dx * dx) + (dy * dy);
            if (((d2 >= 30) && (d2 <= 49)) || (d2 <= 6))
            {
                r.x = (uint16_t)(114 + dx);
                r.y = (uint16_t)(72 + dy);
                r.w = 1u;
                r.h = 1u;
                (void)den_ui_fill(frame, r, DEN_UI_MUTED);
            }
        }
    }

    /* Tonearm & cartridge resting on the vinyl */
    draw_line_role(frame, 114, 72, 110, 118, 2u, DEN_UI_INK);
    draw_line_role(frame, 110, 118, 96, 136, 2u, DEN_UI_INK);

    r.x = 91u;
    r.y = 134u;
    r.w = 6u;
    r.h = 6u;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);

    /* Strobe / speed indicator dot */
    r.x = 22u;
    r.y = 188u;
    r.w = 4u;
    r.h = 4u;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
}

static void draw_lyrics(den_ui_frame *frame, const den_ui_now_playing *np)
{
    uint32_t i;
    uint16_t lx = 154u;
    uint16_t lw = (uint16_t)(NP_RIGHT_END - lx);

    den_ui_albums_draw_header(frame, "Lyrics", NULL, effective_room(np));
    draw_turntable(frame, np->vinyl_phase);

    if ((np->lyric_count == 0u) || (np->lyrics == NULL))
    {
        (void)den_ui_type_draw(frame, DEN_UI_BODY, lx, 124u, "No lyrics",
                               DEN_UI_MUTED);
        return;
    }

    for (i = 0u; i < DEN_UI_NP_LYRIC_ROWS; i++)
    {
        uint32_t idx = np->lyric_first + i;
        uint16_t y = (uint16_t)(66u + (i * 28u));
        uint8_t is_act = (idx == np->lyric_active);

        if (idx >= np->lyric_count)
        {
            break;
        }
        if (is_act)
        {
            den_ui_rect bar;
            bar.x = 144u;
            bar.y = (uint16_t)(y - 10u);
            bar.w = 3u;
            bar.h = 13u;
            (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
        }
        den_ui_type_draw_clipped(frame, DEN_UI_BODY, lx, (int16_t)y, lw,
                                 np->lyrics[idx],
                                 is_act ? DEN_UI_INK : DEN_UI_MUTED);
    }
}

/* Windowed lookup: queue[k] holds logical index (queue_base + k). A logical
 * index outside [queue_base, queue_base + queue_window) has no entry here;
 * queue_window == 0 with queue_base == 0 is the legacy full array, so
 * queue_at(idx) == &queue[idx] in that case. */
static const den_ui_np_queue_item *now_playing_queue_at(
    const den_ui_now_playing *np, uint32_t idx)
{
    uint32_t local;

    if ((np == NULL) || (np->queue == NULL) || (idx < np->queue_base))
    {
        return NULL;
    }
    local = idx - np->queue_base;
    if ((np->queue_window != 0u) && (local >= np->queue_window))
    {
        return NULL;
    }
    return &np->queue[local];
}

static void draw_queue(den_ui_frame *frame, const den_ui_now_playing *np)
{
    uint32_t row;

    den_ui_albums_draw_header(frame, "Queue", np->queue_count_text,
                              effective_room(np));

    /* Q1: Now Playing mini-card (x=12, y=40, w=296, h=44) */
    draw_soft_card(frame, NP_MARGIN, 40u, 296u, 44u);
    draw_cover_32(frame, 18u, 46u, np->cover_kind);
    den_ui_type_draw_clipped(frame, DEN_UI_BODY, 58u, 59, 184u,
                             (np->title != NULL) ? np->title : "Quiet",
                             DEN_UI_INK);
    den_ui_type_draw_clipped(frame, DEN_UI_META, 58u, 73, 184u, np->artist,
                             DEN_UI_MUTED);
    {
        const char *tag = "PLAYING";
        uint32_t tw = den_ui_type_width(DEN_UI_META, tag);
        (void)den_ui_type_draw(frame, DEN_UI_META, (uint16_t)(298u - tw), 65u,
                               tag, DEN_UI_ACCENT);
    }

    (void)den_ui_type_draw(frame, DEN_UI_META, NP_MARGIN, 100u, "UP NEXT",
                           DEN_UI_MUTED);
    if (np->queue_carrying != 0u)
    {
        const char *mv = "MOVING";
        uint32_t mw = den_ui_type_width(DEN_UI_META, mv);
        (void)den_ui_type_draw(frame, DEN_UI_META, (uint16_t)(298u - mw), 100u,
                               mv, DEN_UI_ACCENT);
    }

    if ((np->queue_count == 0u) || (np->queue == NULL))
    {
        (void)den_ui_type_draw(frame, DEN_UI_BODY, NP_MARGIN, 136u,
                               "Nothing up next", DEN_UI_MUTED);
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
        row_y = (uint16_t)(108u + (row * 30u));
        baseline = (uint16_t)(row_y + 16u);
        item = now_playing_queue_at(np, idx);
        if (item == NULL)
        {
            continue;
        }
        is_sel = (idx == np->queue_selected);

        if (is_sel)
        {
            den_ui_rect bar;

            if (np->queue_carrying != 0u)
            {
                den_rgb565 carry_bg = rgb888_to_565(0xF3u, 0xECu, 0xE2u);
                den_ui_frame_fill_clipped_rgb(frame, NP_MARGIN, row_y,
                                              DEN_UI_COLUMN, 24u, carry_bg);
            }
            bar.x = 0u;
            bar.y = (uint16_t)(row_y + 3u);
            bar.w = (np->queue_carrying != 0u) ? 5u : 3u;
            bar.h = 20u;
            (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
        }

        if (item->number != NULL)
        {
            (void)den_ui_type_draw(frame, DEN_UI_META, NP_MARGIN,
                                   (int16_t)baseline, item->number,
                                   is_sel ? DEN_UI_ACCENT : DEN_UI_MUTED);
        }

        if (item->duration != NULL)
        {
            uint32_t dw = den_ui_type_width(DEN_UI_META, item->duration);
            if (dw < (NP_RIGHT_END - 32u))
            {
                dur_w = (uint16_t)dw;
                (void)den_ui_type_draw(frame, DEN_UI_META,
                                       (uint16_t)(NP_RIGHT_END - dur_w),
                                       (int16_t)baseline, item->duration,
                                       DEN_UI_MUTED);
                dur_w = (uint16_t)(dur_w + 8u);
            }
        }

        title_max = ((uint16_t)(NP_RIGHT_END - 32u) > dur_w)
                        ? (uint16_t)((NP_RIGHT_END - 32u) - dur_w)
                        : 0u;
        den_ui_type_draw_clipped(frame, DEN_UI_NAME, 32u, (int16_t)baseline,
                                 title_max, item->title,
                                 is_sel ? DEN_UI_ACCENT : DEN_UI_INK);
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
    np->queue_carrying = 0u;
    np->scrub_active = 0u;

    np->title = NULL;
    np->artist = NULL;
    np->album = NULL;
    np->track_of = NULL;
    np->elapsed = NULL;
    np->duration = NULL;
    np->remaining = NULL;
    np->format = NULL;
    np->cover_112 = NULL;

    np->lyrics = NULL;
    np->lyric_count = 0u;
    np->lyric_first = 0u;
    np->lyric_active = 0u;

    np->queue = NULL;
    np->queue_count = 0u;
    np->queue_selected = 0u;
    np->queue_first = 0u;
    np->queue_count_text = NULL;
    np->queue_base = 0u;
    np->queue_window = 0u;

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
        /* The distance, not first + rows: the sum wraps in the last rows of
         * the index space and the window would jump backwards. */
        if ((np->queue_selected - np->queue_first) >= DEN_UI_NP_QUEUE_ROWS)
        {
            np->queue_first =
                (np->queue_selected - DEN_UI_NP_QUEUE_ROWS) + 1u;
        }
        return;
    }
    if (np->view == (uint8_t)DEN_UI_NP_VIEW_LYRICS)
    {
        uint32_t max_first = 0u;
        int64_t next_first;

        if (np->lyric_count > DEN_UI_NP_LYRIC_ROWS)
        {
            max_first = np->lyric_count - DEN_UI_NP_LYRIC_ROWS;
        }
        next_first = (int64_t)np->lyric_first + (int64_t)delta;
        if (next_first < 0)
        {
            next_first = 0;
        }
        if ((uint64_t)next_first > (uint64_t)max_first)
        {
            next_first = (int64_t)max_first;
        }
        np->lyric_first = (uint32_t)next_first;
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

den_err den_ui_now_playing_draw_clock(den_ui_frame *frame,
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
    if (np->view != (uint8_t)DEN_UI_NP_VIEW_FULL)
    {
        return DEN_ERR_ARGUMENT;
    }

    draw_clock_band(frame, np);
    return DEN_OK;
}
