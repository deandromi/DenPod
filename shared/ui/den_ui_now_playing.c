/* den_ui_now_playing.c — DenPod Now Playing horizontal stack (§4.4). */
#include "den_ui_now_playing.h"
#include "den_ui_art.h"
#include "den_ui_turntable.h"

#include "den_ui_albums.h"

#define NP_MARGIN 12u
#define NP_RIGHT_END 308u


static void draw_cover_112(den_ui_frame *frame, uint16_t x, uint16_t y,
                           const den_rgb565 *cover_112, uint8_t kind)
{
    const den_ui_art_colours *colours;
    den_ui_rect bar;

    if (cover_112 != NULL)
    {
        den_ui_frame_blit_clipped_rgb565(frame, (int32_t)x, (int32_t)y,
                                         (uint16_t)DEN_UI_NP_COVER_SIZE,
                                         (uint16_t)DEN_UI_NP_COVER_SIZE,
                                         cover_112,
                                         (uint16_t)DEN_UI_NP_COVER_SIZE);
        return;
    }

    colours = den_ui_art_cover(DEN_UI_ART_ALBUM_COVERS, kind);

    den_ui_frame_fill_clipped_rgb(frame, x, y, DEN_UI_NP_COVER_SIZE,
                                  DEN_UI_NP_COVER_SIZE, colours->bg);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 13u),
                                  (uint16_t)(y + 16u), 85u, 58u, colours->mid);

    den_ui_art_disc(frame, (int32_t)x + 56, (int32_t)y + 45,
                     19, 16, 19, colours->fg);

    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 13u),
                                  (uint16_t)(y + 83u), 52u, 3u, colours->fg);
    bar.x = (uint16_t)(x + 13u);
    bar.y = (uint16_t)(y + 91u);
    bar.w = 34u;
    bar.h = 3u;
    (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
}

static void draw_cover_32(den_ui_frame *frame, uint16_t x, uint16_t y,
                          uint8_t kind)
{
    const den_ui_art_colours *colours;
    den_ui_rect bar;

    colours = den_ui_art_cover(DEN_UI_ART_ALBUM_COVERS, kind);

    den_ui_frame_fill_clipped_rgb(frame, x, y, 32u, 32u, colours->bg);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 4u),
                                  (uint16_t)(y + 4u), 24u, 17u, colours->mid);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 11u),
                                  (uint16_t)(y + 8u), 10u, 9u, colours->fg);
    bar.x = (uint16_t)(x + 4u);
    bar.y = (uint16_t)(y + 25u);
    bar.w = 12u;
    bar.h = 2u;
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

static void draw_volume_bar(den_ui_frame *frame, const den_ui_now_playing *np,
                            int sleeve)
{
    den_ui_rect r;
    uint8_t volume_255 = np->volume_255;
    uint8_t ceiling = np->volume_ceiling;
    unsigned t = frame->motion.progress;
    unsigned drop = frame->motion.volume_change ?
        (unsigned)den_ui_between(0,5,frame->motion.volume ? 256u-t : t) : 0u;
    uint16_t bar_x = sleeve ? 200u : 42u;
    uint16_t bar_w = (uint16_t)(NP_RIGHT_END - bar_x);
    uint16_t fill_w;

    /* A ceiling below 255 caps the fill so the bar tells the truth. */
    if (ceiling > 0u && ceiling < 255u && volume_255 > ceiling)
    {
        volume_255 = ceiling;
    }
    fill_w = (uint16_t)(((uint32_t)bar_w * (uint32_t)volume_255) >> 8);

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

/* A 20 by 14 capsule, with half-pixel coverage at the rounded ends. */
static void draw_slider_thumb(den_ui_frame *frame, uint16_t centre, int y, uint8_t scrub)
{
    den_rgb565 row[20];
    const den_rgb565 *rgb = frame->palette->rgb;
    den_rgb565 edge = den_ui_art_mix(rgb[DEN_UI_GROUND], rgb[DEN_UI_MUTED], 9u);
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
            row[x] = den_ui_art_mix(den_ui_art_mix(bg, edge, outer), face, inner);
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

typedef struct np_visibility
{
    const char *clock_right;
    const char *track_of;
    const char *queue_meta;
    int details;
    int blind;
} np_visibility;

static np_visibility np_visible(const den_ui_now_playing *np)
{
    int details = np->premiere_mode == 0u;
    return (np_visibility){
        details ? (np->duration ? np->duration : np->remaining) : NULL,
        details ? np->track_of : NULL,
        np->queue_carrying ? "Moving" : details ? np->queue_count_text : NULL,
        details,
        np->blind_mode && !np->blind_revealed &&
            (np->view == DEN_UI_NP_VIEW_FULL || np->view == DEN_UI_NP_VIEW_MINIMAL)
    };
}

static void draw_clock_band(den_ui_frame *frame, const den_ui_now_playing *np,
                            const np_visibility *visible)
{
    const char *mode_tag = NULL;
    const char *right = visible->clock_right;
    int sleeve = np->layout == DEN_UI_NP_SLEEVE;
    uint16_t left = sleeve ? 170u : NP_MARGIN;
    uint16_t limit = sleeve ? 66u : 92u;
    int16_t baseline = sleeve ? 213 : 218;
    uint32_t rw = den_ui_type_width(DEN_UI_INFO, right);
    den_ui_rect band = { left, 172u, (uint16_t)(NP_RIGHT_END-left), 56u };
    if (frame->palette == NULL)
        return;
    (void)den_ui_fill(frame, band, DEN_UI_GROUND);
    if (visible->details)
        draw_progress(frame, np, left, sleeve ? 187 : 192);
    if (np->elapsed)
        (void)den_ui_type_draw_width(frame, DEN_UI_INFO, left, baseline, np->elapsed,
                                     np->progress_style ? DEN_UI_ACCENT : DEN_UI_INK, limit);
    if (right)
    {
        uint16_t rx = (uint16_t)(NP_RIGHT_END - (rw < limit ? rw : limit));
        (void)den_ui_type_draw_width(frame, DEN_UI_INFO, rx, baseline, right, DEN_UI_MUTED, limit);
    }
    if (!visible->details)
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
    else if (np->playback_speed != 0u)
    {
        static const char *const speed_tags[] = {
            "1.0x", "0.85x", "1.15x", "1.25x", "1.5x"
        };
        mode_tag = (np->playback_speed < 5u)
            ? speed_tags[np->playback_speed] : "1.0x";
    }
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

/* The 112 -> 120 cover rescale is a pure function of the cover pixels, so
 * the scaled tile is cached statically. The key is the cover pointer plus
 * its content hash, with the now-playing revision as a fast path: the
 * firmware reuses one cover buffer across tracks but bumps the revision on
 * every publication that can replace its content, so a matching pointer
 * and revision means the tile is still valid without re-hashing 12,544
 * pixels. A revision bump with an unchanged hash (volume turns, shuffles)
 * re-keys without rescanning. Bounded static buffer; no heap. */
#define NP_SCALED_COVER 120u
static struct
{
    const den_rgb565 *ptr;
    uint32_t hash;
    uint32_t revision;
    uint8_t valid;
    den_rgb565 tile[NP_SCALED_COVER * NP_SCALED_COVER];
} cover_cache;

static uint32_t cover_hash(const den_rgb565 *cover)
{
    uint32_t h = 2166136261u;
    uint32_t i;

    for (i = 0u; i < DEN_UI_NP_COVER_SIZE * DEN_UI_NP_COVER_SIZE; ++i)
    {
        h ^= (uint32_t)cover[i];
        h *= 16777619u;
    }
    return h;
}

static void player_cover(den_ui_frame *frame, const den_ui_now_playing *np)
{
    uint32_t size = NP_SCALED_COVER;
    uint32_t step = 61167u;
    uint32_t y, x;
    if (!np->cover_112)
    {
        draw_cover_112(frame, 16u, (uint16_t)(53+settle(frame)), NULL, np->cover_kind);
        return;
    }
    if ((cover_cache.valid == 0u) || (cover_cache.ptr != np->cover_112) ||
        (cover_cache.revision != np->revision))
    {
        uint32_t hash = cover_hash(np->cover_112);
        if ((cover_cache.valid == 0u) || (cover_cache.ptr != np->cover_112) ||
            (cover_cache.hash != hash))
        {
            for (y = 0; y < size; y++)
            {
                uint32_t src = ((y * step + (step >> 1)) >> 16) * DEN_UI_NP_COVER_SIZE;
                for (x = 0; x < size; x++)
                    cover_cache.tile[y * size + x] =
                        np->cover_112[src + ((x * step + (step >> 1)) >> 16)];
            }
            cover_cache.ptr = np->cover_112;
            cover_cache.hash = hash;
            cover_cache.valid = 1u;
        }
        cover_cache.revision = np->revision;
    }
    den_ui_frame_blit_clipped_rgb565(frame, 12, 49 + settle(frame),
                                     (uint16_t)size, (uint16_t)size,
                                     cover_cache.tile, (uint16_t)size);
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

/* The sleeve field is a pure function of the six post-blend patch colours
 * (18 bytes): the threshold matrix and every mix are constant. Cache the
 * 156x240 RGB565 field keyed by those bytes, so a steady sleeve redraw
 * costs 18 compares and one blit instead of 37,440 dithered pixels with
 * six 512-byte vote arrays. Bounded static buffer; no heap. */
#define NP_SLEEVE_W 156u
#define NP_SLEEVE_H 240u
static struct
{
    uint8_t key[18];
    uint8_t valid;
    den_rgb565 field[NP_SLEEVE_H * NP_SLEEVE_W];
} sleeve_cache;

static int sleeve_field(den_ui_frame *frame, const den_rgb565 *cover)
{
    /* Distribute fractional RGB565 steps across neighbouring pixels. */
    static const uint8_t threshold[4][4] = {
        {0, 4, 1, 5}, {6, 2, 7, 3}, {1, 5, 0, 4}, {7, 3, 6, 2}
    };
    unsigned patches[2][3][3], stops[3][3];
    unsigned i, j, x, y, c;
    if (!cover)
    {
        frame->motion.palette_valid = frame->motion.blending = 0;
        den_ui_frame_fill_clipped_rgb(frame, 0, 0, 156, 240, den_ui_rgb888_to_565(22, 36, 53));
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

    {
        uint8_t key[18];
        unsigned k = 0u;
        int hit = sleeve_cache.valid != 0u;

        for (j = 0u; j < 2u; ++j)
            for (i = 0u; i < 3u; ++i)
                for (c = 0u; c < 3u; ++c)
                    key[k++] = (uint8_t)patches[j][i][c];
        for (k = 0u; k < 18u; ++k)
            if (sleeve_cache.key[k] != key[k])
                hit = 0;
        if (hit == 0)
        {
            for (y = 0; y < NP_SLEEVE_H; y++)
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
                for (x = 0; x < NP_SLEEVE_W; x++)
                {
                    unsigned rgb[3];
                    unsigned bias = threshold[y & 3u][x & 3u];
                    i = x < 78u ? 0u : 1u;
                    /* 841 / 256 approximates the Q8 step for 78 pixels. */
                    unsigned t = ((x - i * 78u) * 841u) >> 8;
                    for (c = 0; c < 3u; c++)
                        rgb[c] = sleeve_mix(stops[i][c], stops[i+1u][c], t);
                    sleeve_cache.field[y * NP_SLEEVE_W + x] =
                        den_ui_rgb888_to_565((uint8_t)(rgb[0] + bias),
                                               (uint8_t)(rgb[1] + (bias >> 1)),
                                               (uint8_t)(rgb[2] + bias));
                }
            }
            for (k = 0u; k < 18u; ++k)
                sleeve_cache.key[k] = key[k];
            sleeve_cache.valid = 1u;
        }
        den_ui_frame_blit_clipped_rgb565(frame, 0, 0, (uint16_t)NP_SLEEVE_W,
                                         (uint16_t)NP_SLEEVE_H,
                                         sleeve_cache.field,
                                         (uint16_t)NP_SLEEVE_W);
    }
    return 3u * patches[1][1][0] + 6u * patches[1][1][1] + patches[1][1][2] > 1370u;
}

static void draw_sleeve(den_ui_frame *frame, const den_ui_now_playing *np,
                        const np_visibility *visible)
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
    if (visible->track_of != NULL)
        (void)den_ui_type_draw_width(frame, DEN_UI_META, 182, 27, visible->track_of, DEN_UI_ACCENT, 126);
    draw_track_title(frame, np->title, 170, 138, 91);
}

static void draw_full(den_ui_frame *frame, const den_ui_now_playing *np,
                      const np_visibility *visible)
{
    int sleeve = np->layout == DEN_UI_NP_SLEEVE;
    int wrapped = 0;
    if (sleeve)
        draw_sleeve(frame, np, visible);
    else
    {
        den_ui_albums_draw_header(frame, "Now playing",
                                  visible->track_of,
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
    draw_clock_band(frame, np, visible);
    if (np->volume_visible || frame->motion.volume_change)
        draw_volume_bar(frame, np, sleeve);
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
    if (np->volume_visible != 0u)
        draw_volume_bar(frame, np, 0);
}

static void draw_lyrics(den_ui_frame *frame, const den_ui_now_playing *np)
{
    uint32_t i;
    uint16_t lx = 154u;
    uint16_t lw = (uint16_t)(NP_RIGHT_END - lx);

    view_tabs(frame,np);
    den_ui_turntable_draw(frame, np);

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

static void draw_queue(den_ui_frame *frame, const den_ui_now_playing *np,
                       const np_visibility *visible)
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
    if (visible->queue_meta != NULL)
    {
        const char *mv = visible->queue_meta;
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
                den_rgb565 carry_bg = den_ui_rgb888_to_565(0xF3u, 0xECu, 0xE2u);
                den_ui_frame_fill_clipped_rgb(frame, NP_MARGIN, row_y,
                                              DEN_UI_COLUMN, 24u, carry_bg);
            }
            bar.x = 0u;
            bar.y = (uint16_t)(row_y + 3 + (carried ? 0 : frame->motion.dy));
            bar.w = (np->queue_carrying != 0u) ? 5u : 3u;
            bar.h = 20u;
            (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
        }

        if (item->number != NULL && visible->details)
        {
            (void)den_ui_type_draw(frame, DEN_UI_META, NP_MARGIN,
                                   (int16_t)baseline, item->number,
                                   is_sel ? DEN_UI_ACCENT : DEN_UI_MUTED);
        }

        if (item->duration != NULL && visible->details)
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
                                 title_max, visible->details ?
                                     item->title : "Upcoming track",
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
    note = (note != NULL && note[0] != '\0') ? note : NULL;
    /* The bridge can replace the content in the same backing buffer. */
    if (note != NULL || np->liner_note != NULL || np->note_first != 0u ||
        np->view == DEN_UI_NP_VIEW_NOTES)
        ++np->revision;
    np->liner_note = note;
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
    np->revision = 0u;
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
    np->volume_ceiling = 0u;
    np->playback_speed = 0u;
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
    np->liner_note = NULL;
    np->note_first = 0u;
    np->note_lines = 0u;

    np->queue = NULL;
    np->queue_count = 0u;
    np->queue_selected = 0u;
    np->queue_first = 0u;
    np->queue_count_text = NULL;
    np->queue_base = 0u;
    np->queue_window = 0u;

    np->room_override = DEN_UI_ROOM_QUIET;
}

void den_ui_now_playing_sync_revision(den_ui_now_playing *np,
                                      const den_ui_now_playing *previous)
{
    if (np->revision != previous->revision)
        return;
    if (np->view != previous->view || np->playing != previous->playing ||
        np->layout != previous->layout || np->progress_style != previous->progress_style ||
        np->show_format != previous->show_format || np->format != previous->format ||
        np->title != previous->title || np->artist != previous->artist ||
        np->album != previous->album || np->track_of != previous->track_of ||
        np->cover_112 != previous->cover_112 || np->cover_kind != previous->cover_kind ||
        np->room_override != previous->room_override ||
        np->blind_mode != previous->blind_mode || np->blind_revealed != previous->blind_revealed ||
        np->premiere_mode != previous->premiere_mode || np->liner_note != previous->liner_note ||
        np->note_first != previous->note_first || np->note_lines != previous->note_lines ||
        np->volume_visible != previous->volume_visible ||
        (np->volume_visible && np->volume_255 != previous->volume_255) ||
        np->volume_ceiling != previous->volume_ceiling ||
        np->playback_speed != previous->playback_speed ||
        np->shuffle != previous->shuffle || np->repeat != previous->repeat ||
        np->scrub_active != previous->scrub_active ||
        np->lyrics != previous->lyrics || np->lyric_count != previous->lyric_count ||
        np->lyric_first != previous->lyric_first || np->lyric_selected != previous->lyric_selected ||
        (np->view == DEN_UI_NP_VIEW_LYRICS && np->lyric_active != previous->lyric_active) ||
        np->lyric_browsing != previous->lyric_browsing ||
        np->queue != previous->queue || np->queue_count != previous->queue_count ||
        np->queue_count_text != previous->queue_count_text ||
        np->queue_first != previous->queue_first || np->queue_selected != previous->queue_selected ||
        np->queue_base != previous->queue_base || np->queue_window != previous->queue_window ||
        np->queue_carrying != previous->queue_carrying)
        ++np->revision;
}

static void draw_blind(den_ui_frame *frame, const den_ui_now_playing *np)
{
    den_ui_albums_draw_header(frame, "Blind Listening", NULL, DEN_UI_ROOM_QUIET);
    (void)den_ui_fill(frame, (den_ui_rect){104u, 45u, 112u, 112u}, DEN_UI_HAIRLINE_ROLE);
    den_ui_art_disc(frame, 160, 101, 42, -1, 43, frame->palette->rgb[DEN_UI_INK]);
    den_ui_art_disc(frame, 160, 101, 14, -1, 15, frame->palette->rgb[DEN_UI_ACCENT]);
    den_ui_art_disc(frame, 160, 101, 2, -1, 3, frame->palette->rgb[DEN_UI_INK]);
    den_ui_type_draw_centered(frame, DEN_UI_NAME, 185, "Listening blind", DEN_UI_INK);
    den_ui_type_draw_centered(frame, DEN_UI_INFO, 215, "Centre · Reveal", DEN_UI_MUTED);
    if (np->volume_visible)
        draw_volume_bar(frame, np, 0);
}

void den_ui_now_playing_press_center(den_ui_now_playing *np)
{
    if (np == NULL)
    {
        return;
    }
    ++np->revision;
    if (np_visible(np).blind)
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
        ++np->revision;
        return 0u;
    }
    if (np->view != (uint8_t)DEN_UI_NP_VIEW_FULL)
    {
        np->lyric_browsing = 0u;
        np->view = (uint8_t)DEN_UI_NP_VIEW_FULL;
        ++np->revision;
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
        if (np->note_first != (uint32_t)next)
        {
            np->note_first = (uint32_t)next;
            ++np->revision;
        }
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
        uint32_t previous_row = np->queue_selected;
        uint32_t previous_first = np->queue_first;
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
        if (np->queue_selected != previous_row || np->queue_first != previous_first)
            ++np->revision;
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
        uint32_t old_selected = np->lyric_selected;
        uint8_t old_browsing = np->lyric_browsing;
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
        if (old_browsing != np->lyric_browsing || old_selected != np->lyric_selected)
            ++np->revision;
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
    /* A volume ceiling caps the wheel too, so the bar and the level agree. */
    if (np->volume_ceiling > 0u && np->volume_ceiling < 255u &&
        next > (int64_t)np->volume_ceiling)
    {
        next = (int64_t)np->volume_ceiling;
    }
    if (np->volume_255 != (uint8_t)next || np->volume_visible == 0u)
        ++np->revision;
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
    np_visibility visible = np_visible(np);
    if (visible.blind)
    {
        draw_blind(frame, np);
        return DEN_OK;
    }

    switch ((den_ui_np_view)np->view)
    {
        case DEN_UI_NP_VIEW_FULL:
            draw_full(frame, np, &visible);
            break;
        case DEN_UI_NP_VIEW_MINIMAL:
            draw_minimal(frame, np);
            break;
        case DEN_UI_NP_VIEW_LYRICS:
            draw_lyrics(frame, np);
            break;
        case DEN_UI_NP_VIEW_QUEUE:
            draw_queue(frame, np, &visible);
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

    np_visibility visible = np_visible(np);
    if (!visible.blind)
        draw_clock_band(frame, np, &visible);
    return DEN_OK;
}
