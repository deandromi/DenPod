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
    const char *right = np->duration ? np->duration : np->remaining;
    int sleeve = np->layout == DEN_UI_NP_SLEEVE;
    uint16_t left = sleeve ? 170u : NP_MARGIN;
    uint16_t limit = sleeve ? 66u : 92u;
    int16_t baseline = sleeve ? 213 : 218;
    uint32_t rw = den_ui_type_width(DEN_UI_INFO, right);
    den_ui_rect band = { left, 172u, (uint16_t)(NP_RIGHT_END-left), 56u };
    if (frame->palette == NULL)
        return;
    (void)den_ui_fill(frame, band, DEN_UI_GROUND);
    draw_progress(frame, np, left, sleeve ? 187 : 192);
    if (np->elapsed)
        (void)den_ui_type_draw_width(frame, DEN_UI_INFO, left, baseline, np->elapsed,
                                     np->progress_style ? DEN_UI_ACCENT : DEN_UI_INK, limit);
    if (right)
    {
        uint16_t rx = (uint16_t)(NP_RIGHT_END - (rw < limit ? rw : limit));
        (void)den_ui_type_draw_width(frame, DEN_UI_INFO, rx, baseline, right, DEN_UI_MUTED, limit);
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
    if (np->track_of)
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
        den_ui_albums_draw_header(frame, "Now playing", np->track_of, effective_room(np));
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
    static const char *const labels[] = {"Player","Minimal","Vinyl","Queue"};
    static const uint16_t left[] = {12,70,139,192};
    unsigned i;
    den_ui_albums_draw_header(frame,NULL,NULL,effective_room(np));
    for (i=0;i<4;i++)
    {
        int active = i == np->view;
        if (active)
        {
            unsigned prev=frame->motion.prior_pane&3u;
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

/* Quarter circle of radius 22 px, sampled at 128 positions per turn. */
static int groove_position(unsigned angle)
{
    static const int8_t sine[33]={0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,
                                  16,17,18,18,19,19,20,20,21,21,21,22,22,22,22,22};
    unsigned k=angle&31u;
    int v=sine[(angle&32u) ? 32u-k : k];
    return (angle&64u) ? -v : v;
}

static void draw_turntable(den_ui_frame *frame, uint8_t phase)
{
    int32_t dy;
    int32_t dx;
    uint16_t cx = 66u;
    uint16_t cy = 134u;
    den_rgb565 groove = rgb888_to_565(0x2Du, 0x29u, 0x23u);
    den_ui_rect r;
    unsigned p = (frame->motion.rotation>>14) + ((unsigned)phase<<5);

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
    r.x = (uint16_t)((int32_t)cx + groove_position(p) - 1);
    r.y = (uint16_t)((int32_t)cy - groove_position(p+32u) - 1);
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
    int swing=den_ui_between(22,0,den_ui_arrival(&frame->motion,4));
    draw_line_role(frame, 114, 72, 110+swing*3/4, 118-swing/16, 2u, DEN_UI_INK);
    draw_line_role(frame, 110+swing*3/4, 118-swing/16, 96+swing, 136+swing/8, 2u, DEN_UI_INK);

    r.x = (uint16_t)(91+swing);
    r.y = (uint16_t)(134+swing/8);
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

    view_tabs(frame,np);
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
        uint16_t y = (uint16_t)(66 + (int)i*28 + den_ui_arrival_y(&frame->motion,i));
        uint8_t is_act = (idx == np->lyric_active);

        if (idx >= np->lyric_count)
        {
            break;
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
    if (np->queue_carrying || np->queue_count_text)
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

        if (item->number != NULL)
        {
            (void)den_ui_type_draw(frame, DEN_UI_META, NP_MARGIN,
                                   (int16_t)baseline, item->number,
                                   is_sel ? DEN_UI_ACCENT : DEN_UI_MUTED);
        }

        if (item->duration != NULL)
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
                                 title_max, item->title,
                                 is_sel ? DEN_UI_ACCENT : DEN_UI_INK);
        if (opacity<256u) den_ui_fade(frame,(den_ui_rect){0,row_y,320,24},opacity);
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
    if ((frame == NULL) || (frame->fb == NULL) || (frame->palette == NULL))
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

    draw_clock_band(frame, np);
    return DEN_OK;
}
