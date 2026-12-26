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

static void draw_line_rgb(den_ui_frame *frame, int32_t x0, int32_t y0,
                          int32_t x1, int32_t y1, uint16_t thick,
                          den_rgb565 color)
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
            den_ui_frame_fill_clipped_rgb(frame, (uint16_t)x0, (uint16_t)y0,
                                          thick, thick, color);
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

static void draw_volume_bar(den_ui_frame *frame, uint8_t volume_255, int sleeve)
{
    den_ui_rect r;
    unsigned t = frame->motion.progress;
    unsigned drop = frame->motion.volume_change ?
        (unsigned)den_ui_between(0,5,frame->motion.volume ? 256u-t : t) : 0u;
    uint16_t bar_x = sleeve ? 200u : 42u;
    uint16_t bar_w = (uint16_t)(NP_RIGHT_END - bar_x);
    uint16_t fill_w = (uint16_t)(((uint32_t)bar_w * (uint32_t)volume_255) >> 8);

    (void)den_ui_type_draw(frame, DEN_UI_META, sleeve ? 170u : NP_MARGIN, (int16_t)(236u+drop), "Vol",
                           DEN_UI_MUTED);
    r.x = bar_x;
    r.y = (uint16_t)(231u+drop);
    r.w = bar_w;
    r.h = 2u;
    (void)den_ui_fill(frame, r, DEN_UI_HAIRLINE_ROLE);

    if (volume_255 == 255u)
    {
        fill_w = bar_w;
    }
    if (fill_w > 0u)
    {
        r.w = fill_w;
        (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
    }
    if (frame->motion.volume_change)
        den_ui_fade(frame,(den_ui_rect){sleeve ? 164u : 0u,228,320,12},frame->motion.volume?t:256u-t);
}

/* Interpolate two palette colours in sixteenths, keeping the red and
 * blue fields separate from green during the multiply. */
static den_rgb565 slider_mix(den_rgb565 a, den_rgb565 b, uint32_t alpha)
{
    uint32_t inv = 16u - alpha;
    uint32_t rb = (a & 0xF81Fu) * inv + (b & 0xF81Fu) * alpha;
    uint32_t g = (a & 0x07E0u) * inv + (b & 0x07E0u) * alpha;
    return (den_rgb565)(((rb >> 4) & 0xF81Fu) | ((g >> 4) & 0x07E0u));
}

/* A 20 by 14 capsule, with half-pixel coverage at the rounded ends. */
static void draw_slider_thumb(den_ui_frame *frame, uint16_t centre, int y, uint8_t scrub)
{
    den_rgb565 row[20];
    const den_rgb565 *rgb = frame->palette->rgb;
    den_rgb565 edge = slider_mix(rgb[DEN_UI_GROUND], rgb[DEN_UI_MUTED], 9u);
    int dy;
    for (dy = -7; dy < 7; dy++)
    {
        int x;
        int v = 2 * dy + 1;
        for (x = 0; x < 20; x++)
        {
            int dx = x < 7 ? 13 - 2*x : x > 12 ? 2*x - 25 : 0;
            uint32_t d = (uint32_t)(dx*dx + v*v);
            uint32_t outer = d >= 225u ? 0u : d <= 169u ? 16u : ((225u-d)*9u)>>5;
            uint32_t inner = d >= 169u ? 0u : d <= 121u ? 16u : ((169u-d)*21u)>>6;
            den_rgb565 bg = rgb[DEN_UI_GROUND];
            den_rgb565 face = rgb[scrub ? DEN_UI_ACCENT : DEN_UI_GROUND];
            if (dy >= -2 && dy <= 2)
                bg = rgb[x < 10 ? DEN_UI_ACCENT : DEN_UI_HAIRLINE_ROLE];
            if (x >= 9 && x <= 10 && dy >= -3 && dy < 3)
                face = rgb[scrub ? DEN_UI_GROUND : DEN_UI_ACCENT];
            row[x] = slider_mix(slider_mix(bg, edge, outer), face, inner);
        }
        den_ui_frame_blit_clipped_rgb565(frame, (int)centre - 10, y + dy,
                                          20u, 1u, row, 20u);
    }
}

static void progress_rect(den_ui_frame *frame, int x, int y, int w, int h, den_ui_role role)
{
    den_ui_rect rect = { (uint16_t)x, (uint16_t)y, (uint16_t)w, (uint16_t)h };
    if (w > 0)
        (void)den_ui_fill(frame, rect, role);
}

static void draw_progress(den_ui_frame *frame, const den_ui_now_playing *np,
                          int left, int y)
{
    int right = NP_RIGHT_END;
    int width = right - left;
    int pos = left + (np->progress_255 == 255u ? width :
                      (width * np->progress_255 + 128) >> 8);
    int x;
    if (np->progress_style == DEN_UI_NP_STUDIO)
    {
        int i;
        if (pos < left + 10) pos = left + 10;
        if (pos > right - 10) pos = right - 10;
        for (i = -2; i <= 2; i++)
        {
            int inset = i == -2 || i == 2 ? 1 : 0;
            progress_rect(frame, left + inset, y+i, pos-left-inset, 1, DEN_UI_ACCENT);
            progress_rect(frame, pos, y+i, right-pos-inset, 1, DEN_UI_HAIRLINE_ROLE);
        }
        draw_slider_thumb(frame, (uint16_t)pos, y, np->scrub_active);
        return;
    }
    if (pos < left + 1) pos = left + 1;
    if (pos > right - 2) pos = right - 2;
    if (np->progress_style == DEN_UI_NP_WAVEFORM)
    {
        /* Pool the same time intervals into either 74 or 35 columns.
         * Unknown intervals stay at the baseline until heard. */
        unsigned start = 0u;
        unsigned columns = np->layout == DEN_UI_NP_SLEEVE ? 35u : DEN_UI_NP_LEVELS;
        unsigned boundary = 0u;
        for (x = left; x < right; x += 4)
        {
            unsigned level = 0u;
            int amplitude;
            boundary += DEN_UI_NP_LEVELS;
            while (start < DEN_UI_NP_LEVELS && start * columns < boundary)
            {
                if (np->waveform[start] > level)
                    level = np->waveform[start];
                start++;
            }
            amplitude = 1 + (int)((level * 11u + 128u) >> 8);
            if (np->playing && x > pos-12 && x < pos+12 && level)
            {
                unsigned wave=(frame->motion.rhythm*2u+(unsigned)x*6u)&255u;
                unsigned weight=wave*(256u-wave);
                amplitude += (int)((level*weight*3u)>>22);
            }
            if (x + 2 <= pos - 2 || x >= pos + 4)
                progress_rect(frame, x, y-amplitude, 2, 2*amplitude,
                              x < pos ? DEN_UI_ACCENT : DEN_UI_HAIRLINE_ROLE);
        }
        progress_rect(frame, pos-1, y-14, 2, 28, np->scrub_active ? DEN_UI_INK : DEN_UI_ACCENT);
    }
    else
    {
        progress_rect(frame, left, y-2, pos-left-5, 4, DEN_UI_ACCENT);
        progress_rect(frame, pos+5, y-2, right-pos-5, 4, DEN_UI_HAIRLINE_ROLE);
        progress_rect(frame, pos-1, y-8, 3, 16, np->scrub_active ? DEN_UI_ACCENT : DEN_UI_INK);
    }
}

static void draw_clock_band(den_ui_frame *frame, const den_ui_now_playing *np)
{
    const char *mode_tag = NULL;
    const char *right = np->premiere_mode ? NULL :
                        (np->duration ? np->duration : np->remaining);
    int sleeve = np->layout == DEN_UI_NP_SLEEVE;
    uint16_t left = sleeve ? 170u : NP_MARGIN;
    uint16_t limit = sleeve ? 66u : 92u;
    int16_t baseline = sleeve ? 213 : 218;
    uint32_t rw = den_ui_type_width(DEN_UI_INFO, right);
    den_ui_rect band = { left, 172u, (uint16_t)(NP_RIGHT_END-left), 56u };
    if (frame->palette == NULL)
        return;
    (void)den_ui_fill(frame, band, DEN_UI_GROUND);
    if (!np->premiere_mode)
        draw_progress(frame, np, left, sleeve ? 187 : 192);
    if (np->elapsed)
        (void)den_ui_type_draw_width(frame, DEN_UI_INFO, left, baseline, np->elapsed,
                                     np->progress_style ? DEN_UI_ACCENT : DEN_UI_INK, limit);
    if (right)
    {
        uint16_t rx = (uint16_t)(NP_RIGHT_END - (rw < limit ? rw : limit));
        (void)den_ui_type_draw_width(frame, DEN_UI_INFO, rx, baseline, right, DEN_UI_MUTED, limit);
    }
    if (np->premiere_mode)
    {
        mode_tag = "Album Premiere";
    }
    else if ((np->shuffle != 0u) && (np->repeat != (uint8_t)DEN_UI_NP_REPEAT_OFF))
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

    if (np->scrub_active != 0u)
        mode_tag = "Scrub";
    if (mode_tag != NULL)
    {
        uint32_t width = den_ui_type_width(DEN_UI_META, mode_tag);
        (void)den_ui_type_draw(frame, DEN_UI_META,
                               (uint16_t)((sleeve ? 239u : 160u) - (width >> 1)), sleeve ? 225 : 215,
                               mode_tag, DEN_UI_ACCENT);
    }
}

/* Break on words first. A long unbroken name can still split at a
 * complete UTF-8 glyph in the smaller face. */
static size_t title_break(den_ui_style style, const char *title, uint16_t width)
{
    size_t fit = den_ui_type_fit(style, title, width);
    size_t end = fit;

    if (title[fit] == 0)
        return fit;
    while ((end != 0u) && (title[end] != ' '))
        end--;
    if (end == 0u)
        return fit;

    /* For a two-line title, move short trailing words to the second
     * line while that brings the line widths closer together. */
    while (end > 1u)
    {
        size_t prev = end - 1u;
        uint32_t first;
        uint32_t second;
        while ((prev != 0u) && (title[prev] != ' '))
            prev--;
        if (prev == 0u)
            break;
        first = den_ui_type_width_n(style, title, prev);
        second = den_ui_type_width(style, title + end + 1u);
        if ((first <= second) || (den_ui_type_width(style, title + prev + 1u) > width))
            break;
        end = prev;
    }
    return end;
}

static int draw_track_title(den_ui_frame *frame, const char *title,
                             uint16_t x, uint16_t width, uint16_t centre)
{
    den_ui_style style = DEN_UI_TRACK;
    size_t end;
    const char *next;
    int16_t baseline;

    if ((title == NULL) || (title[0] == 0))
        return 0;
    end = title_break(style, title, width);
    next = title + end;
    while (*next == ' ')
        next++;
    if (((title[end] != 0) && (title[end] != ' '))
        || (next[den_ui_type_fit(style, next, width)] != 0))
    {
        style = DEN_UI_NAME;
        end = title_break(style, title, width);
        next = title + end;
        while (*next == ' ')
            next++;
    }
    /* The cap-height centre of one line or the pair sits on the cover
     * centre. Use the actual face metrics for the fallback. */
    baseline = (int16_t)(centre + (den_ui_type_font(style)->cap >> 1));
    if (*next != 0)
        baseline = (int16_t)(baseline - 11);
    (void)den_ui_type_draw_width(frame, style, x, baseline, title, DEN_UI_INK,
                                 den_ui_type_width_n(style, title, end));
    if (*next != 0)
        (void)den_ui_type_draw_width(frame, style, x, (int16_t)(baseline + 22),
                                     next, DEN_UI_INK, width);
    return *next != 0;
}

static void draw_artist_album(den_ui_frame *frame, const den_ui_now_playing *np,
                              uint16_t x, uint16_t width, int16_t baseline)
{
    uint32_t artist = den_ui_type_width(DEN_UI_BODY, np->artist);
    uint32_t album = den_ui_type_width(DEN_UI_BODY, np->album);
    uint32_t available = (uint32_t)width - 13u;
    if ((artist == 0u) || (album == 0u))
    {
        (void)den_ui_type_draw_width(frame, DEN_UI_BODY, x, baseline,
                                     (artist != 0u) ? np->artist : np->album,
                                     DEN_UI_ACCENT, width);
        return;
    }
    if (artist + album > available)
    {
        uint32_t limit = available - ((album < (available >> 1)) ? album
                                                               : (available >> 1));
        size_t end = den_ui_type_fit(DEN_UI_BODY, np->artist, limit);
        artist = den_ui_type_width_n(DEN_UI_BODY, np->artist, end);
    }
    (void)den_ui_type_draw_width(frame, DEN_UI_BODY, x, baseline, np->artist,
                                 DEN_UI_ACCENT, artist);
    {
        den_ui_rect dot = { (uint16_t)(x + artist + 5u), (uint16_t)(baseline - 5), 3u, 3u };
        (void)den_ui_fill(frame, dot, DEN_UI_ACCENT);
    }
    (void)den_ui_type_draw_width(frame, DEN_UI_BODY, (uint16_t)(x + artist + 13u),
                                 baseline, np->album, DEN_UI_ACCENT, available - artist);
}

/* Beside scales 112/120 in Q16. Sleeve uses the native artwork size. */
static int settle(const den_ui_frame *frame)
{
    const den_ui_motion *m = &frame->motion;
    if (m->track_change) return den_ui_between(6,0,m->track_progress);
    if (!m->ended) return den_ui_arrival_y(m,0);
    unsigned t = den_ui_ease(m->sampled-m->end_at,DEN_UI_TRACK_TIME);
    return (int)((t*(256u-t))>>11);
}

static void player_cover(den_ui_frame *frame, const den_ui_now_playing *np)
{
    den_rgb565 row[120];
    uint32_t size = 120u;
    uint32_t step = 61167u;
    uint32_t y, x;
    if (!np->cover_112)
    {
        draw_cover_112(frame, 16u, (uint16_t)(53+settle(frame)), NULL, np->cover_kind);
        return;
    }
    for (y = 0; y < size; y++)
    {
        uint32_t src = ((y * step + (step >> 1)) >> 16) * DEN_UI_NP_COVER_SIZE;
        for (x = 0; x < size; x++)
            row[x] = np->cover_112[src + ((x * step + (step >> 1)) >> 16)];
        den_ui_frame_blit_clipped_rgb565(frame, 12, (int)y + 49 + settle(frame),
                                         (uint16_t)size, 1u, row, (uint16_t)size);
    }
}

/* Vote in RGB333 but retain an actual RGB565 pixel from the winning
 * group. Averaging unrelated colours here would muddy the whole field. */
static void sleeve_patch(const den_rgb565 *cover, unsigned left, unsigned top,
                         unsigned rgb[3])
{
    uint8_t votes[512] = {0};
    unsigned x, y, best = 0u;
    den_rgb565 chosen = 0u;
    for (y = 0; y < 15u; y++)
        for (x = 0; x < 15u; x++)
        {
            den_rgb565 pixel = cover[(top + y * 4u) * DEN_UI_NP_COVER_SIZE + left + x * 3u];
            unsigned bucket = ((pixel >> 7) & 448u) | ((pixel >> 5) & 56u) | ((pixel >> 2) & 7u);
            if (++votes[bucket] > best)
            {
                best = votes[bucket];
                chosen = pixel;
            }
        }
    rgb[0] = ((unsigned)chosen >> 11) << 3;
    rgb[1] = (chosen >> 3) & 252u;
    rgb[2] = (chosen & 31u) << 3;
}

/* Ease each transition toward its brighter endpoint. This keeps the
 * overlap luminous without adding a channel absent from both samples. */
static unsigned sleeve_mix(unsigned a, unsigned b, unsigned weight)
{
    unsigned lift = (weight * (256u - weight)) >> 8;
    unsigned t = a > b ? weight - lift : weight + lift;
    return (a * (256u - t) + b * t + 128u) >> 8;
}

static int sleeve_field(den_ui_frame *frame, const den_rgb565 *cover)
{
    /* Distribute fractional RGB565 steps across neighbouring pixels. */
    static const uint8_t threshold[4][4] = {
        {0, 4, 1, 5}, {6, 2, 7, 3}, {1, 5, 0, 4}, {7, 3, 6, 2}
    };
    unsigned patches[2][3][3], stops[3][3];
    den_rgb565 row[156];
    unsigned i, j, x, y, c;
    if (!cover)
    {
        frame->motion.palette_valid = frame->motion.blending = 0;
        den_ui_frame_fill_clipped_rgb(frame, 0, 0, 156, 240, rgb888_to_565(22, 36, 53));
        return 0;
    }
    for (j = 0; j < 2u; j++)
        for (i = 0; i < 3u; i++)
            sleeve_patch(cover, 2u + 32u * i, 3u + 48u * j, patches[j][i]);
    if (frame->motion.ready)
    {
        den_ui_motion *m = &frame->motion;
        int changed = 0;
        for (j=0;j<2;j++) for (i=0;i<3;i++) for (c=0;c<3;c++)
            if (m->colors[j][i][c] != patches[j][i][c]) changed = 1;
        if (changed && m->palette_valid)
        {
            m->palette_at = m->sampled;
            m->blending = 1;
        }
        m->palette_valid = 1;
        unsigned t = den_ui_ease(m->sampled-m->palette_at,DEN_UI_TRACK_TIME);
        for (j=0;j<2;j++) for (i=0;i<3;i++) for (c=0;c<3;c++)
        {
            /* A second skip inherits the last displayed swatch. */
            if (changed)
                m->prior[j][i][c] = (uint8_t)sleeve_mix(m->prior[j][i][c],
                    m->colors[j][i][c],m->palette_progress);
            m->colors[j][i][c] = (uint8_t)patches[j][i][c];
            if (m->blending) patches[j][i][c] = sleeve_mix(m->prior[j][i][c],patches[j][i][c],t);
        }
        m->palette_progress = m->blending ? (uint16_t)t : 256u;
    }

    for (y = 0; y < 240u; y++)
    {
        unsigned vertical = y < 160u ? (y * 205u) >> 7 : 256u;
        /* Bring the lower centre swatch behind the labels. Keep a small
         * tonal shift even on flat artwork, without a dark overlay. */
        unsigned focus = y < 134u ? 0u : y < 178u ? (y - 134u) * 5u : 220u;
        unsigned shade = y < 134u ? (134u - y) >> 2 : (y - 134u) >> 1;
        for (i = 0; i < 3u; i++)
            for (c = 0; c < 3u; c++)
            {
                unsigned value = sleeve_mix(patches[0][i][c], patches[1][i][c], vertical);
                value = sleeve_mix(value, patches[1][1][c], focus);
                stops[i][c] = (value * (256u - shade)) >> 8;
            }
        for (x = 0; x < 156u; x++)
        {
            unsigned rgb[3];
            unsigned bias = threshold[y & 3u][x & 3u];
            i = x < 78u ? 0u : 1u;
            /* 841 / 256 approximates the Q8 step for 78 pixels. */
            unsigned t = ((x - i * 78u) * 841u) >> 8;
            for (c = 0; c < 3u; c++)
                rgb[c] = sleeve_mix(stops[i][c], stops[i+1u][c], t);
            row[x] = rgb888_to_565((uint8_t)(rgb[0] + bias),
                                   (uint8_t)(rgb[1] + (bias >> 1)),
                                   (uint8_t)(rgb[2] + bias));
        }
        den_ui_frame_blit_clipped_rgb565(frame, 0, (int)y, 156u, 1u, row, 156u);
    }
    return 3u * patches[1][1][0] + 6u * patches[1][1][1] + patches[1][1][2] > 1370u;
}

static void draw_sleeve(den_ui_frame *frame, const den_ui_now_playing *np)
{
    den_ui_palette text = *frame->palette;
    den_ui_frame label = *frame;
    int i;
    if (sleeve_field(frame, np->cover_112))
        text.rgb[DEN_UI_MUTED] = text.rgb[DEN_UI_INK];
    else
    {
        text.rgb[DEN_UI_INK] = frame->palette->rgb[DEN_UI_GROUND];
        text.rgb[DEN_UI_MUTED] = frame->palette->rgb[DEN_UI_HAIRLINE_ROLE];
    }
    label.palette = &text;
    draw_cover_112(frame, 22u, (uint16_t)(22+settle(frame)), np->cover_112, np->cover_kind);
    if (np->album)
        (void)den_ui_type_draw_width(&label, DEN_UI_NAME, 12, 187, np->album, DEN_UI_INK, 132);
    if (np->artist)
        (void)den_ui_type_draw_width(&label, DEN_UI_INFO, 12, 212, np->artist, DEN_UI_MUTED, 132);
    if (frame->motion.play_change)
    {
        unsigned t = np->playing ? frame->motion.progress : 256u-frame->motion.progress;
        for (i=0;i<6;i++)
        {
            int h = den_ui_between(i==2 || i==3 ? 0 : 10,10-2*i,t);
            if (h) progress_rect(frame,170+i,23-h/2,1,h,DEN_UI_ACCENT);
        }
    }
    else if (np->playing)
    {
        for (i = 0; i < 5; i++)
            progress_rect(frame, 170+i, 18+i, 1, 10-2*i, DEN_UI_ACCENT);
    }
    else
    {
        progress_rect(frame, 170, 18, 2, 10, DEN_UI_ACCENT);
        progress_rect(frame, 174, 18, 2, 10, DEN_UI_ACCENT);
    }
    if (np->track_of && !np->premiere_mode)
        (void)den_ui_type_draw_width(frame, DEN_UI_META, 182, 27, np->track_of, DEN_UI_ACCENT, 126);
    draw_track_title(frame, np->title, 170, 138, 91);
}

static void draw_full(den_ui_frame *frame, const den_ui_now_playing *np)
{
    int sleeve = np->layout == DEN_UI_NP_SLEEVE;
    int wrapped = 0;
    if (sleeve)
        draw_sleeve(frame, np);
    else
    {
        den_ui_albums_draw_header(frame, "Now playing",
                                  np->premiere_mode ? NULL : np->track_of,
                                  effective_room(np));
        player_cover(frame, np);
        wrapped = draw_track_title(frame, np->title, 146, 162, 109);
        draw_artist_album(frame, np, 146, 162, wrapped ? 79 : 89);
    }
    if (np->show_format && np->format)
        (void)den_ui_type_draw_width(frame, DEN_UI_META, sleeve ? 170u : 146u,
                                     sleeve ? 154 : wrapped ? 146 : 136, np->format, DEN_UI_MUTED,
                                     sleeve ? 138u : 162u);
    if (frame->motion.track_change)
    {
        den_ui_rect text={sleeve ? 164u : 142u,36,178,126};
        den_ui_fade(frame,text,80u+((frame->motion.track_progress*176u)>>8));
    }
    draw_clock_band(frame, np);
    if (np->volume_visible || frame->motion.volume_change)
        draw_volume_bar(frame, np->volume_255, sleeve);
}

/* Centre cycles views. Show the sequence only after leaving the player. */
static void view_tabs(den_ui_frame *frame, const den_ui_now_playing *np)
{
    static const char *const labels[] = {"Player","Minimal","Vinyl","Queue","Notes"};
    static const uint16_t standard[] = {12,70,139,192};
    static const uint16_t with_notes[] = {12,70,139,247,192};
    const uint16_t *left = np->liner_note != NULL ? with_notes : standard;
    unsigned count = np->liner_note != NULL ? DEN_UI_NP_VIEW_COUNT : DEN_UI_NP_VIEW_NOTES;
    den_ui_albums_draw_header(frame,NULL,NULL,effective_room(np));
    for (unsigned i = 0u; i < count; ++i)
    {
        int active = i == np->view;
        if (active)
        {
            unsigned prev = frame->motion.prior_pane;
            if (prev >= count)
                prev &= 3u;
            unsigned t=den_ui_arrival(&frame->motion,0);
            int x=den_ui_between(left[prev],left[i],t);
            int w=den_ui_between((int)den_ui_type_width(DEN_UI_INFO,labels[prev]),
                                 (int)den_ui_type_width(DEN_UI_INFO,labels[i]),t);
            (void)den_ui_fill(frame,(den_ui_rect){(uint16_t)x,30,(uint16_t)w,2},DEN_UI_ACCENT);
        }
        (void)den_ui_type_draw(frame,DEN_UI_INFO,left[i],22,
                               labels[i],active ? DEN_UI_ACCENT : DEN_UI_MUTED);
    }
}

static void draw_minimal(den_ui_frame *frame, const den_ui_now_playing *np)
{
    uint16_t cover_x = 104u; /* (320 - 112) >> 1 */
    uint32_t tw;
    uint32_t aw;
    uint16_t tx;
    uint16_t ax;

    view_tabs(frame,np);

    if (frame->motion.direction && !frame->motion.prior_pane)
        cover_x=(uint16_t)den_ui_between(np->layout==DEN_UI_NP_SLEEVE ? 22 : 16,
                                         cover_x,frame->motion.page_progress);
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
    if (frame->motion.direction || frame->motion.track_change)
        den_ui_fade(frame,(den_ui_rect){0,165,320,55},frame->motion.track_change ?
                    frame->motion.track_progress : den_ui_arrival(&frame->motion,4));
}

/* Quarter-wave sine table scaled to 127 (7-bit fixed point), 128 steps/turn. */
static int32_t trig128_sin(unsigned angle)
{
    static const int8_t q[33] = {
        0,   6,  12,  19,  25,  31,  37,  43,
        49,  54,  60,  65,  71,  76,  81,  85,
        90,  94,  98, 102, 106, 109, 112, 115,
       117, 120, 122, 123, 125, 126, 126, 127,
       127
    };
    unsigned a = angle & 127u;
    unsigned k = a & 31u;
    int32_t v = (int32_t)q[(a & 32u) ? (32u - k) : k];
    return (a & 64u) ? -v : v;
}

static int32_t trig128_cos(unsigned angle)
{
    return trig128_sin(angle + 32u);
}

/* Tiny 3x5 silkscreen digits for the turntable's 33/45 RPM fascia mark. */
static void draw_micro_digit(den_ui_frame *frame, uint16_t x, uint16_t y,
                             uint8_t digit, den_rgb565 color)
{
    static const uint8_t d3[5] = { 7u, 1u, 7u, 1u, 7u };
    static const uint8_t d4[5] = { 5u, 5u, 7u, 1u, 1u };
    static const uint8_t d5[5] = { 7u, 4u, 7u, 1u, 7u };
    const uint8_t *rows = (digit == 3u) ? d3 : ((digit == 4u) ? d4 : d5);
    uint16_t r;
    uint16_t c;

    for (r = 0u; r < 5u; ++r)
    {
        for (c = 0u; c < 3u; ++c)
        {
            if ((rows[r] & (uint8_t)(4u >> c)) != 0u)
            {
                den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + c),
                                              (uint16_t)(y + r), 1u, 1u, color);
            }
        }
    }
}

static void draw_filled_disc(den_ui_frame *frame, int32_t cx, int32_t cy,
                             int32_t radius, den_rgb565 color)
{
    int32_t r2 = radius * radius;
    int32_t dy;

    for (dy = -radius; dy <= radius; ++dy)
    {
        int32_t dx = 0;
        while ((dx * dx + dy * dy) <= r2)
        {
            ++dx;
        }
        if (dx > 0)
        {
            int32_t span = dx - 1;
            int32_t x0 = cx - span;
            int32_t y0 = cy + dy;
            if ((x0 >= 0) && (y0 >= 0))
            {
                den_ui_frame_fill_clipped_rgb(frame, (uint16_t)x0, (uint16_t)y0,
                                              (uint16_t)(span * 2 + 1), 1u,
                                              color);
            }
        }
    }
}

/* Full-fledged animated DenPod museum turntable:
 * - Architectural cream-stone & walnut-trimmed plinth with drop shadow,
 *   corner fasteners, tactile Start/Stop keycap, 33/45 speed marks, strobe
 *   prism lamp and vertical pitch fader.
 * - Machined aluminum platter with 24 animated strobe dots, matte vinyl with
 *   micro-grooves, track-break bands, anisotropic diagonal light sheen and
 *   rotating groove shimmer.
 * - Rotating centre label: spins actual album cover art when available, or
 *   DenPod's accent editorial record label with rotating side-A print stripes.
 * - S-shaped brushed-aluminum tonearm with gimbal, counterweight, anti-skate
 *   dial, cast shadow and dynamic cueing + song-progress groove tracking. */
static void draw_turntable(den_ui_frame *frame, const den_ui_now_playing *np)
{
    const int32_t cx = 66;
    const int32_t cy = 134;
    const unsigned angle =
        ((frame->motion.rotation >> 14) + ((unsigned)np->vinyl_phase << 5)) & 127u;
    const int32_t cos_a = trig128_cos(angle);
    const int32_t sin_a = trig128_sin(angle);
    const den_rgb565 accent = frame->palette->rgb[DEN_UI_ACCENT];
    const den_rgb565 ink = frame->palette->rgb[DEN_UI_INK];
    const den_rgb565 muted = frame->palette->rgb[DEN_UI_MUTED];
    const den_rgb565 hairline = frame->palette->rgb[DEN_UI_HAIRLINE_ROLE];

    /* Architectural DenPod plinth & brushed-metal palette */
    const den_rgb565 shadow_col   = rgb888_to_565(0xEBu, 0xE5u, 0xDBu);
    const den_rgb565 plinth_bg    = rgb888_to_565(0xF6u, 0xF3u, 0xEDu);
    const den_rgb565 plinth_hi    = rgb888_to_565(0xFDu, 0xFBu, 0xF7u);
    const den_rgb565 plinth_lo    = rgb888_to_565(0xE6u, 0xDFu, 0xD4u);
    const den_rgb565 walnut_lt    = rgb888_to_565(0xD6u, 0xC9u, 0xB5u);
    const den_rgb565 walnut_dk    = rgb888_to_565(0xC2u, 0xB2u, 0x9Au);
    const den_rgb565 well_dk      = rgb888_to_565(0xD8u, 0xD0u, 0xC2u);
    const den_rgb565 well_lt      = rgb888_to_565(0xEEu, 0xE8u, 0xDEu);
    const den_rgb565 metal_hi     = rgb888_to_565(0xE2u, 0xDCu, 0xD2u);
    const den_rgb565 metal_mid    = rgb888_to_565(0xC8u, 0xC0u, 0xB4u);
    const den_rgb565 metal_dk     = rgb888_to_565(0x8Eu, 0x85u, 0x78u);
    const den_rgb565 anodized     = rgb888_to_565(0x2Eu, 0x2Au, 0x25u);
    const den_rgb565 anodized_hi  = rgb888_to_565(0x4Cu, 0x46u, 0x3Eu);
    const den_rgb565 mat_lip      = rgb888_to_565(0x26u, 0x22u, 0x1Eu);
    const den_rgb565 vinyl_groove = rgb888_to_565(0x21u, 0x1Eu, 0x19u);
    const den_rgb565 vinyl_dead   = rgb888_to_565(0x1Bu, 0x18u, 0x15u);
    const den_rgb565 vinyl_sheen1 = rgb888_to_565(0x2Au, 0x26u, 0x20u);
    const den_rgb565 vinyl_sheen2 = rgb888_to_565(0x39u, 0x34u, 0x2Cu);
    const den_rgb565 vinyl_glint  = rgb888_to_565(0x4Du, 0x46u, 0x3Cu);
    const den_rgb565 label_cream  = rgb888_to_565(0xF6u, 0xF3u, 0xEDu);
    const den_rgb565 label_soft   = slider_mix(accent, label_cream, 10u);
    const den_rgb565 arm_shadow   = rgb888_to_565(0xDDu, 0xD5u, 0xC8u);
    const den_rgb565 spec_white   = rgb888_to_565(0xFFu, 0xFFu, 0xFFu);

    den_rgb565 scan[103];
    int32_t dy;
    unsigned i;

    /* 1) Plinth soft cast shadow + beveled architectural chassis */
    den_ui_frame_fill_clipped_rgb(frame, 136u, 50u, 2u, 176u, shadow_col);
    den_ui_frame_fill_clipped_rgb(frame, 14u, 224u, 124u, 2u, shadow_col);
    draw_soft_card(frame, 12u, 48u, 124u, 176u);

    /* Subtle top/left highlight bevel and bottom/right inner shadow */
    den_ui_frame_fill_clipped_rgb(frame, 13u, 49u, 122u, 1u, plinth_hi);
    den_ui_frame_fill_clipped_rgb(frame, 13u, 49u, 1u, 174u, plinth_hi);
    den_ui_frame_fill_clipped_rgb(frame, 13u, 222u, 122u, 1u, plinth_lo);
    den_ui_frame_fill_clipped_rgb(frame, 134u, 49u, 1u, 174u, plinth_lo);

    /* Warm walnut architectural side cheeks */
    den_ui_frame_fill_clipped_rgb(frame, 13u, 50u, 2u, 172u, walnut_lt);
    den_ui_frame_fill_clipped_rgb(frame, 15u, 50u, 1u, 172u, walnut_dk);
    den_ui_frame_fill_clipped_rgb(frame, 132u, 50u, 1u, 172u, walnut_dk);
    den_ui_frame_fill_clipped_rgb(frame, 133u, 50u, 2u, 172u, walnut_lt);

    /* Recessed horizontal deck fascia line above bottom controls */
    den_ui_frame_fill_clipped_rgb(frame, 17u, 195u, 114u, 1u, plinth_lo);
    den_ui_frame_fill_clipped_rgb(frame, 17u, 196u, 114u, 1u, plinth_hi);

    /* Four recessed corner isolation fasteners */
    {
        static const uint16_t fx[4] = { 19u, 127u, 19u, 127u };
        static const uint16_t fy[4] = { 52u, 52u, 217u, 217u };
        for (i = 0u; i < 4u; ++i)
        {
            den_ui_frame_fill_clipped_rgb(frame, fx[i], fy[i], 2u, 2u, metal_dk);
            den_ui_frame_fill_clipped_rgb(frame, fx[i], fy[i], 1u, 1u, plinth_hi);
        }
    }

    /* 45-RPM brushed-aluminum spindle adapter resting in top-left recessed pocket */
    draw_filled_disc(frame, 28, 66, 9, plinth_lo);
    draw_filled_disc(frame, 28, 66, 8, metal_mid);
    draw_filled_disc(frame, 27, 65, 6, metal_hi);
    draw_filled_disc(frame, 28, 66, 3, plinth_bg);
    den_ui_frame_fill_clipped_rgb(frame, 27u, 65u, 2u, 2u, well_dk);

    /* 2) Platter well, machined aluminum rim, 12" vinyl & rotating label (scanline-blitted) */
    for (dy = -51; dy <= 51; ++dy)
    {
        int32_t dy2 = dy * dy;
        int32_t max_dx = 0;
        int32_t dx;
        int32_t py = cy + dy;

        if ((py < 0) || (py >= (int32_t)DEN_FB_H))
        {
            continue;
        }
        while (((max_dx + 1) * (max_dx + 1) + dy2) <= 2601)
        {
            ++max_dx;
        }
        for (dx = -max_dx; dx <= max_dx; ++dx)
        {
            int32_t d2 = (dx * dx) + dy2;
            den_rgb565 col = plinth_bg;

            if (d2 > 2401)
            {
                /* Recessed circular platter well shadow */
                col = ((dx + dy) < 0) ? well_dk : well_lt;
            }
            else if (d2 > 2209)
            {
                /* Machined aluminum platter bevel */
                col = ((dx + dy) < 0) ? metal_hi : metal_mid;
            }
            else if (d2 > 2116)
            {
                /* Dark rubber platter mat lip */
                col = mat_lip;
            }
            else if (d2 > 361)
            {
                /* 12" Vinyl grooves + dual diagonal sheen + rotating shimmer */
                int32_t diag = dx - dy;
                int32_t abs_diag = (diag < 0) ? -diag : diag;
                int32_t rot_u = (dx * cos_a - dy * sin_a) >> 7;
                int32_t rot_v = (dx * sin_a + dy * cos_a) >> 7;
                int32_t abs_rv = (rot_v < 0) ? -rot_v : rot_v;

                if (d2 >= 2025)
                {
                    col = mat_lip; /* Lead-in outer bevel */
                }
                else if (d2 <= 441)
                {
                    /* Inner run-out deadwax with subtle lock-groove ring */
                    col = ((d2 >= 382) && (d2 <= 402)) ? vinyl_sheen1 : vinyl_dead;
                }
                else if (((d2 >= 1255) && (d2 <= 1305)) ||
                         ((d2 >= 750) && (d2 <= 790)))
                {
                    /* Smooth silent track-break gap between album tracks */
                    col = ink;
                }
                else
                {
                    /* Crisp evenly spaced concentric vinyl grooves (no quadratic moire) */
                    uint8_t is_ring = (uint8_t)(
                        ((d2 >= 1820) && (d2 <= 1875)) ||
                        ((d2 >= 1530) && (d2 <= 1580)) ||
                        ((d2 >= 1040) && (d2 <= 1082)) ||
                        ((d2 >= 890)  && (d2 <= 926))  ||
                        ((d2 >= 585)  && (d2 <= 616))  ||
                        ((d2 >= 475)  && (d2 <= 502)));
                    col = is_ring ? vinyl_groove : ink;
                }

                /* Anisotropic bowtie specular light sheen across upper-left & lower-right */
                if ((d2 > 441) && (d2 < 2025))
                {
                    if ((abs_diag * 5) < ((dx * dx + dy2) >> 5) + 18)
                    {
                        col = vinyl_sheen2;
                    }
                    else if ((abs_diag * 3) < ((dx * dx + dy2) >> 5) + 28)
                    {
                        col = (col == ink) ? vinyl_sheen1 : vinyl_sheen2;
                    }
                    /* Subtle rotating groove reflections orbiting 180 deg apart */
                    if ((abs_rv == 0) && (rot_u > 23) && (rot_u < 42))
                    {
                        col = vinyl_glint;
                    }
                    else if ((abs_rv <= 1) && (rot_u > 25) && (rot_u < 40))
                    {
                        col = vinyl_sheen2;
                    }
                    else if ((abs_rv == 0) && (rot_u < -24) && (rot_u > -41))
                    {
                        col = vinyl_sheen1;
                    }
                }
            }
            else if (d2 > 225)
            {
                /* Inner deadwax collar around the record label */
                col = ((d2 >= 248) && (d2 <= 264)) ? vinyl_sheen1 : vinyl_dead;
            }
            else if (d2 > 12)
            {
                /* Rotating centre record label (r = 4..15) */
                int32_t lx = (dx * cos_a - dy * sin_a) >> 7;
                int32_t ly = (dx * sin_a + dy * cos_a) >> 7;
                int32_t abs_lx = (lx < 0) ? -lx : lx;

                if (np->cover_112 != NULL)
                {
                    if (d2 >= 196)
                    {
                        col = accent; /* Crisp accent collar around spinning album art */
                    }
                    else if (d2 <= 25)
                    {
                        col = label_cream;
                    }
                    else
                    {
                        int32_t sx = 56 + (lx * 3);
                        int32_t sy = 56 + (ly * 3);
                        if (sx < 0) sx = 0;
                        if (sx > 111) sx = 111;
                        if (sy < 0) sy = 0;
                        if (sy > 111) sy = 111;
                        col = np->cover_112[(uint32_t)sy * 112u + (uint32_t)sx];
                    }
                }
                else
                {
                    /* DenPod editorial accent label with rotating print stripes */
                    col = accent;
                    if (d2 >= 200)
                    {
                        col = label_cream;
                    }
                    else if (d2 <= 22)
                    {
                        col = label_soft;
                    }
                    else if ((ly >= -11) && (ly <= -9) && (abs_lx <= 7))
                    {
                        col = label_cream;
                    }
                    else if ((ly == -6) && (abs_lx <= 5))
                    {
                        col = label_soft;
                    }
                    else if ((ly >= 8) && (ly <= 9) && (abs_lx <= 6))
                    {
                        col = ink;
                    }
                }
            }
            else
            {
                /* Machined chrome centre spindle (r <= 3) */
                if ((dx == -1) && (dy == -1))
                {
                    col = spec_white;
                }
                else if (d2 <= 4)
                {
                    col = metal_hi;
                }
                else
                {
                    col = ((dx + dy) > 0) ? metal_dk : metal_mid;
                }
            }

            scan[dx + max_dx] = col;
        }
        den_ui_frame_blit_clipped_rgb565(frame, cx - max_dx, py,
                                         (uint16_t)(max_dx * 2 + 1), 1u,
                                         scan, (uint16_t)(max_dx * 2 + 1));
    }

    /* 3) 24 Animated strobe dots marching around the machined aluminum rim (r = 49) */
    {
        static const uint8_t strobe_ang[24] = {
              0u,   5u,  11u,  16u,  21u,  27u,  32u,  37u,
             43u,  48u,  53u,  59u,  64u,  69u,  75u,  80u,
             85u,  91u,  96u, 101u, 107u, 112u, 117u, 123u
        };
        for (i = 0u; i < 24u; ++i)
        {
            unsigned dot_a = ((unsigned)strobe_ang[i] + angle) & 127u;
            int32_t sx = cx + ((trig128_cos(dot_a) * 49) >> 7);
            int32_t sy = cy + ((trig128_sin(dot_a) * 49) >> 7);
            if ((sx >= 13) && (sx <= 134) && (sy >= 49) && (sy <= 222))
            {
                den_ui_frame_fill_clipped_rgb(frame, (uint16_t)sx, (uint16_t)sy,
                                              2u, 2u, anodized);
            }
        }
    }

    /* Optical strobe prism housing + glowing emitter aiming at platter rim */
    den_ui_frame_fill_clipped_rgb(frame, 17u, 174u, 7u, 9u, anodized);
    den_ui_frame_fill_clipped_rgb(frame, 18u, 175u, 5u, 1u, anodized_hi);
    if (np->playing != 0u)
    {
        /* Subtle strobe pulse synchronized to platter rotation */
        den_rgb565 glow = ((angle & 3u) == 0u)
                              ? slider_mix(accent, spec_white, 5u)
                              : accent;
        den_ui_frame_fill_clipped_rgb(frame, 22u, 176u, 3u, 5u, glow);
        den_ui_frame_fill_clipped_rgb(frame, 25u, 177u, 2u, 3u,
                                      slider_mix(accent, plinth_bg, 9u));
    }
    else
    {
        den_ui_frame_fill_clipped_rgb(frame, 22u, 176u, 2u, 5u, metal_dk);
    }

    /* 4) Vertical pitch fader on right side of plinth (x = 122..131, y = 148..190) */
    den_ui_frame_fill_clipped_rgb(frame, 126u, 150u, 2u, 38u, anodized);
    den_ui_frame_fill_clipped_rgb(frame, 125u, 150u, 1u, 38u, plinth_lo);
    den_ui_frame_fill_clipped_rgb(frame, 128u, 150u, 1u, 38u, plinth_hi);
    for (i = 0u; i < 5u; ++i)
    {
        uint16_t ty = (uint16_t)(152u + i * 8u);
        den_ui_frame_fill_clipped_rgb(frame, 121u, ty, 3u, 1u,
                                      (i == 2u) ? accent : metal_dk);
    }
    /* Pitch slider thumb at zero-detent center */
    den_ui_frame_fill_clipped_rgb(frame, 122u, 166u, 9u, 6u, metal_mid);
    den_ui_frame_fill_clipped_rgb(frame, 122u, 166u, 9u, 1u, plinth_hi);
    den_ui_frame_fill_clipped_rgb(frame, 122u, 171u, 9u, 1u, metal_dk);
    den_ui_frame_fill_clipped_rgb(frame, 123u, 168u, 7u, 1u, ink);

    /* 5) Bottom tactile control fascia (Start/Stop button + 33/45 RPM + DenPod mark) */
    /* Start/Stop beveled keycap */
    den_ui_frame_fill_clipped_rgb(frame, 19u, 200u, 22u, 14u, metal_hi);
    den_ui_frame_fill_clipped_rgb(frame, 19u, 200u, 22u, 1u, plinth_hi);
    den_ui_frame_fill_clipped_rgb(frame, 19u, 213u, 22u, 1u, metal_dk);
    den_ui_frame_fill_clipped_rgb(frame, 40u, 200u, 1u, 14u, metal_dk);
    den_ui_frame_fill_clipped_rgb(frame, 19u, 200u, 1u, 14u, hairline);
    den_ui_frame_fill_clipped_rgb(frame, 24u, 206u, 12u, 2u,
                                  (np->playing != 0u) ? accent : metal_dk);

    /* 33 / 45 RPM indicators */
    den_ui_frame_fill_clipped_rgb(frame, 47u, 202u, 15u, 11u, plinth_lo);
    den_ui_frame_fill_clipped_rgb(frame, 48u, 203u, 13u, 9u, plinth_bg);
    draw_micro_digit(frame, 50u, 205u, 3u, (np->playing != 0u) ? ink : muted);
    draw_micro_digit(frame, 55u, 205u, 3u, (np->playing != 0u) ? ink : muted);
    den_ui_frame_fill_clipped_rgb(frame, 50u, 214u, 9u, 2u,
                                  (np->playing != 0u) ? accent : hairline);

    den_ui_frame_fill_clipped_rgb(frame, 66u, 202u, 15u, 11u, plinth_lo);
    den_ui_frame_fill_clipped_rgb(frame, 67u, 203u, 13u, 9u, plinth_bg);
    draw_micro_digit(frame, 69u, 205u, 4u, muted);
    draw_micro_digit(frame, 74u, 205u, 5u, muted);

    /* Subtle DenPod architectural badge mark on bottom right fascia */
    den_ui_frame_fill_clipped_rgb(frame, 92u, 206u, 28u, 1u, hairline);
    den_ui_frame_fill_clipped_rgb(frame, 92u, 209u, 18u, 1u, metal_mid);
    den_ui_frame_fill_clipped_rgb(frame, 114u, 208u, 4u, 3u,
                                  (np->playing != 0u) ? accent : muted);

    /* 6) Tonearm assembly: base, counterweight, anti-skate dial, rest & S-arm */
    {
        const int32_t piv_x = 116;
        const int32_t piv_y = 68;
        unsigned arrive = den_ui_arrival(&frame->motion, 4u);
        unsigned play_t;
        unsigned cue_t;
        int32_t vinyl_x;
        int32_t vinyl_y;
        int32_t tip_x;
        int32_t tip_y;
        int32_t elbow_x;
        int32_t elbow_y;
        int32_t head_x;
        int32_t head_y;

        /* Tonearm rest cradle */
        den_ui_frame_fill_clipped_rgb(frame, 119u, 124u, 6u, 7u, anodized);
        den_ui_frame_fill_clipped_rgb(frame, 120u, 125u, 4u, 2u, metal_mid);

        /* Gimbal circular base & bearing housing */
        draw_filled_disc(frame, piv_x, piv_y, 11, anodized);
        draw_filled_disc(frame, piv_x, piv_y, 9, anodized_hi);
        draw_filled_disc(frame, piv_x, piv_y, 7, metal_mid);
        draw_filled_disc(frame, piv_x - 1, piv_y - 1, 5, metal_hi);
        draw_filled_disc(frame, piv_x, piv_y, 3, anodized);
        den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(piv_x - 1),
                                      (uint16_t)(piv_y - 1), 1u, 1u, spec_white);

        /* Counterweight barrel behind the gimbal */
        draw_line_rgb(frame, piv_x + 2, piv_y - 6, piv_x + 6, piv_y - 13, 6u, anodized);
        draw_line_rgb(frame, piv_x + 4, piv_y - 9, piv_x + 6, piv_y - 11, 2u, metal_hi);

        /* Anti-skate micro-dial next to the gimbal */
        draw_filled_disc(frame, 126, 82, 3, metal_mid);
        den_ui_frame_fill_clipped_rgb(frame, 125u, 81u, 2u, 2u, anodized);

        /* Dynamic cueing: smoothly cues on arrival and Play/Pause toggles */
        if (frame->motion.play_change != 0u)
        {
            play_t = (np->playing != 0u)
                         ? frame->motion.progress
                         : (256u - frame->motion.progress);
        }
        else
        {
            play_t = (np->playing != 0u) ? 256u : 0u;
        }
        cue_t = (arrive * play_t) >> 8;

        /* Track-progress groove sweep: outer groove (103,131) -> inner groove (93,136) */
        vinyl_x = 103 - ((10 * (int32_t)np->progress_255) >> 8);
        vinyl_y = 131 + ((5 * (int32_t)np->progress_255) >> 8);

        /* Interpolate between parked arm rest (120,136) and active vinyl groove */
        tip_x = den_ui_between(120, vinyl_x, cue_t);
        tip_y = den_ui_between(136, vinyl_y, cue_t);

        /* S-shaped tonearm elbow curves gently outward before angling to the groove */
        elbow_x = piv_x + (((tip_x - piv_x) * 128) >> 8) + 7;
        elbow_y = 114;
        head_x = tip_x + 3;
        head_y = tip_y - 5;

        /* Soft cast shadow offset slightly down-right */
        draw_line_rgb(frame, piv_x + 2, piv_y + 3, elbow_x + 2, elbow_y + 3,
                      2u, arm_shadow);
        draw_line_rgb(frame, elbow_x + 2, elbow_y + 3, head_x + 2, head_y + 3,
                      2u, arm_shadow);

        /* Brushed aluminum S-shaped arm tube (dark backing + bright metallic core) */
        draw_line_rgb(frame, piv_x, piv_y, elbow_x, elbow_y, 3u, ink);
        draw_line_rgb(frame, elbow_x, elbow_y, head_x, head_y, 3u, ink);
        draw_line_rgb(frame, piv_x, piv_y, elbow_x, elbow_y, 1u, metal_hi);
        draw_line_rgb(frame, elbow_x, elbow_y, head_x, head_y, 1u, metal_hi);

        /* Anodized headshell bracket + sleek metallic finger lift */
        draw_line_rgb(frame, head_x, head_y, tip_x - 1, tip_y + 1, 5u, anodized);
        draw_line_rgb(frame, head_x + 3, head_y + 1, head_x + 6, head_y - 2,
                      1u, metal_dk);

        /* Accent cartridge body centered directly over (tip_x, tip_y) */
        if ((tip_x >= 3) && (tip_y >= 3))
        {
            den_ui_rect cart;
            cart.x = (uint16_t)(tip_x - 2);
            cart.y = (uint16_t)(tip_y - 2);
            cart.w = 6u;
            cart.h = 6u;
            (void)den_ui_fill(frame, cart, DEN_UI_ACCENT);
            /* Specular metallic top highlight on cartridge + fine stylus needle tip */
            den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(tip_x - 2),
                                          (uint16_t)(tip_y - 2), 6u, 1u,
                                          slider_mix(accent, spec_white, 5u));
            den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(tip_x - 2),
                                          (uint16_t)(tip_y + 4), 2u, 1u,
                                          anodized);
            den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(tip_x - 2),
                                          (uint16_t)(tip_y + 5), 1u, 1u,
                                          metal_hi);
        }
    }
}

static void draw_lyrics(den_ui_frame *frame, const den_ui_now_playing *np)
{
    uint32_t i;
    uint16_t lx = 154u;
    uint16_t lw = (uint16_t)(NP_RIGHT_END - lx);

    view_tabs(frame,np);
    draw_turntable(frame, np);

    if ((np->lyric_count == 0u) || (np->lyrics == NULL))
    {
        (void)den_ui_type_draw(frame, DEN_UI_BODY, lx, 124u, "No lyrics",
                               DEN_UI_MUTED);
        return;
    }

    for (i = 0u; i < DEN_UI_NP_LYRIC_ROWS; i++)
    {
        uint32_t idx = np->lyric_first + i;
        uint16_t y = (uint16_t)(66 + (int)i*28 + den_ui_arrival_y(&frame->motion,i));
        uint8_t is_act = (idx == np->lyric_active);
        uint8_t is_sel = (uint8_t)((np->lyric_browsing != 0u) && (idx == np->lyric_selected));

        if (idx >= np->lyric_count)
        {
            break;
        }
        if (np->lyric_browsing != 0u)
        {
            if (is_sel)
            {
                den_ui_rect bar;
                bar.x = 144u;
                bar.y = (uint16_t)(y - 10 + frame->motion.dy);
                bar.w = 3u;
                bar.h = 13u;
                (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
            }
            else if (is_act)
            {
                den_ui_rect dot;
                dot.x = 145u;
                dot.y = (uint16_t)(y - 7);
                dot.w = 2u;
                dot.h = 7u;
                (void)den_ui_fill(frame, dot, DEN_UI_HAIRLINE_ROLE);
            }
            den_ui_type_draw_clipped(frame, DEN_UI_BODY, lx, (int16_t)y, lw,
                                     np->lyrics[idx],
                                     is_sel ? DEN_UI_ACCENT
                                            : (is_act ? DEN_UI_INK : DEN_UI_MUTED));
            continue;
        }
        if (is_act)
        {
            den_ui_rect bar;
            bar.x = 144u;
            bar.y = (uint16_t)(y - 10 + frame->motion.dy);
            bar.w = 3u;
            bar.h = 13u;
            (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
        }
        den_ui_type_draw_clipped(frame, DEN_UI_BODY, lx, (int16_t)y, lw,
                                 np->lyrics[idx],
                                 is_act ? DEN_UI_INK : DEN_UI_MUTED);
        if (is_act && np->lyric_fraction && np->lyrics[idx])
        {
            den_ui_frame ink = *frame;
            uint32_t width = den_ui_type_width(DEN_UI_BODY,np->lyrics[idx]);
            uint32_t right = lx + (((width < lw ? width : lw)*np->lyric_fraction)>>8);
            if (right > ink.clip.x)
            {
                if (right < ink.clip.x+ink.clip.w) ink.clip.w = (uint16_t)(right-ink.clip.x);
                den_ui_type_draw_clipped(&ink,DEN_UI_BODY,lx,(int16_t)y,lw,np->lyrics[idx],DEN_UI_ACCENT);
            }
        }
    }
    if (np->lyric_browsing != 0u)
    {
        (void)den_ui_hairline(frame, lx, 206u, lw);
        (void)den_ui_type_draw_clipped(frame, DEN_UI_META, lx, 224, lw,
                                       "Centre - Play here", DEN_UI_ACCENT);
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

    view_tabs(frame,np);

    if (np->cover_112)
    {
        den_rgb565 line[32];
        unsigned x,y;
        for (y=0;y<32;y++)
        {
            for (x=0;x<32;x++) line[x]=np->cover_112[((y*7u)>>1)*112u+((x*7u)>>1)];
            den_ui_frame_blit_clipped_rgb565(frame,12,(int32_t)(44u+y),32,1,line,32);
        }
    }
    else draw_cover_32(frame,12,44,np->cover_kind);
    (void)den_ui_type_draw_width(frame,DEN_UI_NAME,56,57,np->title ? np->title : "Nothing playing",DEN_UI_INK,194);
    if (np->artist)
        (void)den_ui_type_draw_width(frame,DEN_UI_META,56,74,np->artist,DEN_UI_MUTED,246);
    if (np->title)
        (void)den_ui_type_draw(frame,DEN_UI_META,267,56,np->playing ? "Playing" : "Paused",DEN_UI_ACCENT);
    (void)den_ui_hairline(frame,12,86,296);
    (void)den_ui_type_draw(frame,DEN_UI_META,12,103,"Up next",DEN_UI_MUTED);
    if (np->queue_carrying || (np->queue_count_text && !np->premiere_mode))
    {
        const char *mv = np->queue_carrying ? "Moving" : np->queue_count_text;
        uint32_t mw = den_ui_type_width(DEN_UI_META, mv);
        (void)den_ui_type_draw(frame, DEN_UI_META, (uint16_t)(298u - mw), 100u,
                               mv, DEN_UI_ACCENT);
    }

    if ((np->queue_count == 0u) || (np->queue == NULL))
    {
        den_ui_type_draw_centered(frame,DEN_UI_INFO,161,"No more tracks",DEN_UI_MUTED);
        return;
    }

    for (unsigned pass=0; pass<=DEN_UI_NP_QUEUE_ROWS; ++pass)
    {
        unsigned selected=np->queue_selected-np->queue_first;
        int carried=(np->queue_carrying || frame->motion.reorder) &&
                    selected<DEN_UI_NP_QUEUE_ROWS;
        if (pass==DEN_UI_NP_QUEUE_ROWS && !carried) break;
        if (carried && pass==selected) continue;
        row = pass==DEN_UI_NP_QUEUE_ROWS ? selected : pass;
        uint32_t idx = np->queue_first + row;
        unsigned opacity=256u;
        uint16_t row_y;
        uint16_t baseline;
        const den_ui_np_queue_item *item;
        uint8_t is_sel;
        uint16_t dur_w = 0u;
        uint16_t title_max;

        if (idx >= np->queue_count)
        {
            continue;
        }
        row_y = (uint16_t)(108 + (int)row*30 + den_ui_arrival_y(&frame->motion,row));
        if (frame->motion.reorder)
        {
            unsigned t = den_ui_ease(frame->motion.sampled-frame->motion.reorder_at,DEN_UI_COVER);
            /* Keep the item and its label together. Only tracks from
             * outside the old window lack a source position. */
            if (frame->motion.entering & (1u<<row))
            {
                opacity = t;
                row_y = (uint16_t)(row_y+den_ui_between(8,0,t));
            }
            else
            {
                row_y = (uint16_t)(row_y+den_ui_between(30*frame->motion.delta[row],0,t));
                if (!carried && frame->motion.delta[row] && row!=selected)
                    opacity = 256u-((t*(256u-t))>>7);
            }
        }
        else if (frame->motion.queue_change)
            row_y = (uint16_t)(row_y+den_ui_between(30,0,frame->motion.progress));
        if (np->queue_carrying && idx == np->queue_selected)
            row_y = (uint16_t)(row_y-den_ui_between(0,3,frame->motion.progress));
        baseline = (uint16_t)(row_y + 16u);
        item = now_playing_queue_at(np, idx);
        if (item == NULL)
        {
            continue;
        }
        is_sel = carried ? pass==DEN_UI_NP_QUEUE_ROWS : idx==np->queue_selected;
        /* Paint crossing labels on separate opaque rows, focus last. */
        if (frame->motion.reorder)
            (void)den_ui_fill(frame,(den_ui_rect){0,row_y,320,24},DEN_UI_GROUND);

        if (is_sel)
        {
            den_ui_rect bar;

            if (np->queue_carrying != 0u)
            {
                (void)den_ui_fill(frame,(den_ui_rect){0,row_y,320,26},DEN_UI_GROUND);
                (void)den_ui_hairline(frame,NP_MARGIN,(uint16_t)(row_y+25),DEN_UI_COLUMN);
                den_rgb565 carry_bg = rgb888_to_565(0xF3u, 0xECu, 0xE2u);
                den_ui_frame_fill_clipped_rgb(frame, NP_MARGIN, row_y,
                                              DEN_UI_COLUMN, 24u, carry_bg);
            }
            bar.x = 0u;
            bar.y = (uint16_t)(row_y + 3 + (carried ? 0 : frame->motion.dy));
            bar.w = (np->queue_carrying != 0u) ? 5u : 3u;
            bar.h = 20u;
            (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
        }

        if (item->number != NULL && !np->premiere_mode)
        {
            (void)den_ui_type_draw(frame, DEN_UI_META, NP_MARGIN,
                                   (int16_t)baseline, item->number,
                                   is_sel ? DEN_UI_ACCENT : DEN_UI_MUTED);
        }

        if (item->duration != NULL && !np->premiere_mode)
        {
            uint32_t dw = den_ui_type_width(DEN_UI_META, item->duration);
            if (dw < (NP_RIGHT_END - 40u))
            {
                dur_w = (uint16_t)dw;
                (void)den_ui_type_draw(frame, DEN_UI_META,
                                       (uint16_t)(NP_RIGHT_END - dur_w),
                                       (int16_t)baseline, item->duration,
                                       DEN_UI_MUTED);
                dur_w = (uint16_t)(dur_w + 8u);
            }
        }

        title_max = ((uint16_t)(NP_RIGHT_END - 40u) > dur_w)
                        ? (uint16_t)((NP_RIGHT_END - 40u) - dur_w)
                        : 0u;
        den_ui_type_draw_clipped(frame, DEN_UI_INFO, 40u, (int16_t)baseline,
                                 title_max, np->premiere_mode ?
                                     "Upcoming track" : item->title,
                                 is_sel ? DEN_UI_ACCENT : DEN_UI_INK);
        if (opacity<256u) den_ui_fade(frame,(den_ui_rect){0,row_y,320,24},opacity);
    }
}

/* Measure and draw with the same glyph advances. Prefer a word boundary,
 * falling back to the last complete glyph for a long unbroken word. */
static const char *note_next_line(const char *line, size_t *length)
{
    size_t fit = den_ui_type_fit(DEN_UI_INFO, line, DEN_UI_COLUMN);
    size_t at = 0u;
    size_t word_end = 0u;

    while (at < fit && line[at] != '\r' && line[at] != '\n')
    {
        if (line[at] == ' ' || line[at] == '\t')
            word_end = at;
        ++at;
    }
    *length = at;
    if (line[at] != '\r' && line[at] != '\n' && line[at] != '\0')
    {
        if (word_end != 0u && line[at] != ' ' && line[at] != '\t')
            at = word_end;
        *length = at;
        while (line[at] == ' ' || line[at] == '\t')
            ++at;
    }
    if (line[at] == '\r')
        ++at;
    if (line[at] == '\n')
        ++at;
    return line + at;
}

void den_ui_now_playing_set_liner_note(den_ui_now_playing *np, const char *note)
{
    size_t length;

    if (np == NULL)
        return;
    np->liner_note = (note != NULL && note[0] != '\0') ? note : NULL;
    np->note_first = 0u;
    np->note_lines = 0u;
    if (np->liner_note == NULL)
    {
        if (np->view == DEN_UI_NP_VIEW_NOTES)
            np->view = DEN_UI_NP_VIEW_FULL;
        return;
    }
    for (const char *line = note; line[0] != '\0'; ++np->note_lines)
        line = note_next_line(line, &length);
}

static void draw_notes(den_ui_frame *frame, const den_ui_now_playing *np)
{
    const char *line = np->liner_note;

    den_ui_albums_draw_header(frame, "Liner Notes", NULL, effective_room(np));
    if (line == NULL)
        return;
    for (uint32_t i = 0u; i < np->note_first + DEN_UI_NP_NOTE_ROWS && *line != '\0'; ++i)
    {
        size_t length;
        const char *next = note_next_line(line, &length);
        if (i >= np->note_first)
        {
            int16_t y = (int16_t)(55u + 18u * (i - np->note_first));
            (void)den_ui_type_draw_n(frame, DEN_UI_INFO, NP_MARGIN, y,
                                     line, length, DEN_UI_INK);
        }
        line = next;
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
    np->layout = DEN_UI_NP_BESIDE;
    np->progress_style = DEN_UI_NP_STUDIO;
    np->bpm = 0u;
    np->energy = 0u;
    np->dynamics = 0u;
    np->pulse = 0u;
    for (unsigned i=0;i<8;i++) np->bands[i]=0u;
    np->waveform_complete = 0u;
    for (unsigned i = 0; i < DEN_UI_NP_LEVELS; i++)
        np->waveform[i] = 0u;
    np->show_format = 1u;
    np->progress_255 = 0u;
    np->volume_255 = 128u;
    np->volume_visible = 0u;
    np->vinyl_phase = 0u;
    np->cover_kind = 0u;
    np->queue_carrying = 0u;
    np->scrub_active = 0u;
    np->blind_mode = 0u;
    np->blind_revealed = 0u;
    np->premiere_mode = 0u;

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
    np->lyric_fraction = 0u;
    np->lyric_active = 0u;
    np->lyric_selected = 0u;
    np->lyric_seek_index = 0u;
    np->lyric_browsing = 0u;
    np->lyric_seek_pending = 0u;
    den_ui_now_playing_set_liner_note(np, NULL);

    np->queue = NULL;
    np->queue_count = 0u;
    np->queue_selected = 0u;
    np->queue_first = 0u;
    np->queue_count_text = NULL;
    np->queue_base = 0u;
    np->queue_window = 0u;

    np->room_override = DEN_UI_ROOM_QUIET;
}

static int listening_blind(const den_ui_now_playing *np)
{
    return np->blind_mode && !np->blind_revealed &&
           (np->view == DEN_UI_NP_VIEW_FULL || np->view == DEN_UI_NP_VIEW_MINIMAL);
}

static void draw_blind(den_ui_frame *frame, const den_ui_now_playing *np)
{
    den_ui_albums_draw_header(frame, "Blind Listening", NULL, DEN_UI_ROOM_QUIET);
    (void)den_ui_fill(frame, (den_ui_rect){104u, 45u, 112u, 112u}, DEN_UI_HAIRLINE_ROLE);
    draw_filled_disc(frame, 160, 101, 42, frame->palette->rgb[DEN_UI_INK]);
    draw_filled_disc(frame, 160, 101, 14, frame->palette->rgb[DEN_UI_ACCENT]);
    draw_filled_disc(frame, 160, 101, 2, frame->palette->rgb[DEN_UI_INK]);
    den_ui_type_draw_centered(frame, DEN_UI_NAME, 185, "Listening blind", DEN_UI_INK);
    den_ui_type_draw_centered(frame, DEN_UI_INFO, 215, "Centre · Reveal", DEN_UI_MUTED);
    if (np->volume_visible)
        draw_volume_bar(frame, np->volume_255, 0);
}

void den_ui_now_playing_press_center(den_ui_now_playing *np)
{
    if (np == NULL)
    {
        return;
    }
    if (listening_blind(np))
    {
        np->blind_revealed = 1u;
        return;
    }
    if ((np->view == (uint8_t)DEN_UI_NP_VIEW_LYRICS)
        && (np->lyric_browsing != 0u)
        && (np->lyric_count > 0u))
    {
        if (np->lyric_selected >= np->lyric_count)
        {
            np->lyric_selected = np->lyric_count - 1u;
        }
        np->lyric_active = np->lyric_selected;
        np->lyric_browsing = 0u;
        np->lyric_seek_index = np->lyric_selected;
        np->lyric_seek_pending = 1u;
        return;
    }
    np->lyric_browsing = 0u;
    if (np->view == DEN_UI_NP_VIEW_LYRICS && np->liner_note != NULL)
        np->view = DEN_UI_NP_VIEW_NOTES;
    else if (np->view == DEN_UI_NP_VIEW_NOTES)
        np->view = DEN_UI_NP_VIEW_QUEUE;
    else
        np->view = (uint8_t)((np->view + 1u) & 3u);
}

uint8_t den_ui_now_playing_take_lyric_seek(den_ui_now_playing *np,
                                           uint32_t *out_index)
{
    if ((np == NULL) || (np->lyric_seek_pending == 0u))
    {
        return 0u;
    }
    if (out_index != NULL)
    {
        *out_index = np->lyric_seek_index;
    }
    np->lyric_seek_pending = 0u;
    return 1u;
}

uint8_t den_ui_now_playing_press_menu(den_ui_now_playing *np)
{
    if (np == NULL)
    {
        return 1u;
    }
    if ((np->view == (uint8_t)DEN_UI_NP_VIEW_LYRICS)
        && (np->lyric_browsing != 0u))
    {
        np->lyric_browsing = 0u;
        return 0u;
    }
    if (np->view != (uint8_t)DEN_UI_NP_VIEW_FULL)
    {
        np->lyric_browsing = 0u;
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
    if (np->view == DEN_UI_NP_VIEW_NOTES)
    {
        uint32_t max_first = np->note_lines > DEN_UI_NP_NOTE_ROWS
            ? np->note_lines - DEN_UI_NP_NOTE_ROWS : 0u;
        next = (int64_t)np->note_first + delta;
        if (next < 0)
            next = 0;
        if (next > (int64_t)max_first)
            next = max_first;
        np->note_first = (uint32_t)next;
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
        int64_t next_sel;

        if (np->lyric_count == 0u)
        {
            return;
        }
        if (np->lyric_browsing == 0u)
        {
            np->lyric_selected =
                (np->lyric_active < np->lyric_count) ? np->lyric_active : 0u;
            np->lyric_browsing = 1u;
        }
        next_sel = (int64_t)np->lyric_selected + (int64_t)delta;
        if (next_sel < 0)
        {
            next_sel = 0;
        }
        if ((uint64_t)next_sel >= (uint64_t)np->lyric_count)
        {
            next_sel = (int64_t)(np->lyric_count - 1u);
        }
        np->lyric_selected = (uint32_t)next_sel;
        if (np->lyric_count > DEN_UI_NP_LYRIC_ROWS)
        {
            max_first = np->lyric_count - DEN_UI_NP_LYRIC_ROWS;
        }
        np->lyric_first =
            (np->lyric_selected <= max_first) ? np->lyric_selected : max_first;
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
    if ((frame == NULL) || (frame->fb == NULL) || (frame->palette == NULL))
    {
        return DEN_ERR_STATE;
    }
    if ((np == NULL) || ((uint32_t)np->view >= DEN_UI_NP_VIEW_COUNT))
    {
        return DEN_ERR_ARGUMENT;
    }

    (void)den_ui_frame_clear(frame, DEN_UI_GROUND);
    if (listening_blind(np))
    {
        draw_blind(frame, np);
        return DEN_OK;
    }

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
        case DEN_UI_NP_VIEW_NOTES:
            draw_notes(frame, np);
            break;
        default:
            return DEN_ERR_ARGUMENT;
    }

    return DEN_OK;
}

den_err den_ui_now_playing_draw_clock(den_ui_frame *frame,
                                      const den_ui_now_playing *np)
{
    if ((frame == NULL) || (frame->fb == NULL) || (frame->palette == NULL))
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

    if (!listening_blind(np))
        draw_clock_band(frame, np);
    return DEN_OK;
}
