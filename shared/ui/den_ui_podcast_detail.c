/* den_ui_podcast_detail.c — DenPod Podcast Detail screen (PE2). */
#include "den_ui_podcast_detail.h"

#define PE_MARGIN 12u
#define PE_COVER_Y 44u
#define PE_LEFT_MAX_W 98u
#define PE_SPLIT_X 120u
#define PE_LIST_X 136u
#define PE_LIST_Y0 42u
#define PE_ROW_STEP 37u
#define PE_RIGHT_MAX_W 172u

static den_rgb565 rgb888_to_565(uint8_t r, uint8_t g, uint8_t b)
{
    return (den_rgb565)((((uint16_t)(r >> 3)) << 11) |
                        (((uint16_t)(g >> 2)) << 5) |
                        ((uint16_t)(b >> 3)));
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

void den_ui_podcast_detail_draw_cover_96(den_ui_frame *frame, uint16_t x,
                                         uint16_t y,
                                         const den_rgb565 *cover_96,
                                         uint8_t kind)
{
    static const uint8_t pal[6][9] = {
        { 0x1Eu, 0x2Du, 0x3Du, 0x2Eu, 0x4Au, 0x62u, 0xE8u, 0xDFu, 0xCEu },
        { 0x2Cu, 0x22u, 0x1Eu, 0x6Bu, 0x34u, 0x23u, 0xEFu, 0xE6u, 0xD8u },
        { 0x1Cu, 0x28u, 0x26u, 0x37u, 0x5Au, 0x53u, 0xE4u, 0xECu, 0xE9u },
        { 0x2Bu, 0x26u, 0x2Du, 0x58u, 0x4Bu, 0x5Cu, 0xEDu, 0xE7u, 0xEEu },
        { 0x2Fu, 0x2Au, 0x22u, 0x75u, 0x65u, 0x4Du, 0xF2u, 0xECu, 0xE1u },
        { 0x24u, 0x29u, 0x2Eu, 0x4Au, 0x58u, 0x66u, 0xEAu, 0xECu, 0xEFu }
    };
    const uint8_t *p;
    den_rgb565 bg;
    den_rgb565 mid;
    den_rgb565 fg;
    den_ui_rect r;

    if ((frame == NULL) || (frame->fb == NULL))
    {
        return;
    }
    if (cover_96 != NULL)
    {
        uint16_t row;
        uint16_t col;
        uint16_t cx1 = (uint16_t)(frame->clip.x + frame->clip.w);
        uint16_t cy1 = (uint16_t)(frame->clip.y + frame->clip.h);

        for (row = 0u; row < DEN_UI_PODCAST_COVER_96; row++)
        {
            uint16_t py = (uint16_t)(y + row);
            if ((py < frame->clip.y) || (py >= cy1) || (py >= DEN_FB_H))
            {
                continue;
            }
            for (col = 0u; col < DEN_UI_PODCAST_COVER_96; col++)
            {
                uint16_t px = (uint16_t)(x + col);
                if ((px < frame->clip.x) || (px >= cx1) || (px >= DEN_FB_W))
                {
                    continue;
                }
                den_fb_fill_rect(
                    frame->fb, px, py, 1u, 1u,
                    cover_96[((uint32_t)row * DEN_UI_PODCAST_COVER_96) + col]);
            }
        }
        return;
    }

    p = pal[kind % 6u];
    bg = rgb888_to_565(p[0], p[1], p[2]);
    mid = rgb888_to_565(p[3], p[4], p[5]);
    fg = rgb888_to_565(p[6], p[7], p[8]);

    fill_clipped_rgb(frame, x, y, DEN_UI_PODCAST_COVER_96,
                     DEN_UI_PODCAST_COVER_96, bg);
    fill_clipped_rgb(frame, (uint16_t)(x + 12u), (uint16_t)(y + 13u), 72u,
                     50u, mid);
    fill_clipped_rgb(frame, (uint16_t)(x + 32u), (uint16_t)(y + 22u), 32u,
                     32u, fg);
    fill_clipped_rgb(frame, (uint16_t)(x + 44u), (uint16_t)(y + 34u), 8u, 8u,
                     bg);
    fill_clipped_rgb(frame, (uint16_t)(x + 12u), (uint16_t)(y + 71u), 44u,
                     3u, fg);

    r.x = (uint16_t)(x + 12u);
    r.y = (uint16_t)(y + 78u);
    r.w = 28u;
    r.h = 3u;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
}

static void sync_first(den_ui_podcast_detail *detail)
{
    if (detail->episode_count == 0u)
    {
        detail->first = 0u;
        return;
    }
    if (detail->selected < detail->first)
    {
        detail->first = detail->selected;
    }
    if (detail->selected >= (detail->first + DEN_UI_PODCAST_DETAIL_ROWS))
    {
        detail->first = detail->selected - DEN_UI_PODCAST_DETAIL_ROWS + 1u;
    }
}

void den_ui_podcast_detail_init(den_ui_podcast_detail *detail,
                                const den_ui_podcast_meta *meta,
                                const den_ui_podcast_episode *episodes,
                                uint32_t episode_count)
{
    if (detail == NULL)
    {
        return;
    }
    if (meta != NULL)
    {
        detail->meta = *meta;
    }
    else
    {
        detail->meta.title = NULL;
        detail->meta.line1 = NULL;
        detail->meta.line2 = NULL;
        detail->meta.cover_96 = NULL;
        detail->meta.cover_kind = 0u;
    }
    detail->episodes = episodes;
    detail->episode_count = episode_count;
    detail->selected = 0u;
    detail->first = 0u;
    detail->count_text = NULL;
    detail->room_state = DEN_UI_ROOM_QUIET;
}

void den_ui_podcast_detail_move(den_ui_podcast_detail *detail, int32_t delta)
{
    int64_t next;

    if ((detail == NULL) || (detail->episode_count == 0u))
    {
        return;
    }
    next = (int64_t)detail->selected + (int64_t)delta;
    if (next < 0)
    {
        next = 0;
    }
    else if ((uint64_t)next >= (uint64_t)detail->episode_count)
    {
        next = (int64_t)(detail->episode_count - 1u);
    }
    detail->selected = (uint32_t)next;
    sync_first(detail);
}

void den_ui_podcast_detail_select(den_ui_podcast_detail *detail,
                                  uint32_t index)
{
    if ((detail == NULL) || (detail->episode_count == 0u))
    {
        return;
    }
    if (index >= detail->episode_count)
    {
        index = detail->episode_count - 1u;
    }
    detail->selected = index;
    sync_first(detail);
}

uint8_t den_ui_podcast_detail_press_center(const den_ui_podcast_detail *detail,
                                           uint32_t *out_episode)
{
    if ((detail == NULL) || (detail->episode_count == 0u) ||
        (detail->selected >= detail->episode_count))
    {
        return 0u;
    }
    if (out_episode != NULL)
    {
        *out_episode = detail->selected;
    }
    return 1u;
}

den_err den_ui_podcast_detail_draw(den_ui_frame *frame,
                                   const den_ui_podcast_detail *detail)
{
    den_ui_rect full;
    den_ui_rect split;
    uint32_t row;

    if (frame == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (frame->fb == NULL)
    {
        return DEN_ERR_STATE;
    }
    if (detail == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((detail->episode_count > 0u) && (detail->episodes == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    full.x = 0u;
    full.y = 0u;
    full.w = DEN_FB_W;
    full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);

    den_ui_albums_draw_header(frame, "Podcast", detail->count_text,
                              detail->room_state);

    den_ui_podcast_detail_draw_cover_96(frame, PE_MARGIN, PE_COVER_Y,
                                        detail->meta.cover_96,
                                        detail->meta.cover_kind);
    draw_clipped_text(frame, DEN_UI_BODY, PE_MARGIN, 158u, PE_LEFT_MAX_W,
                      detail->meta.title, DEN_UI_INK);
    draw_clipped_text(frame, DEN_UI_META, PE_MARGIN, 174u, PE_LEFT_MAX_W,
                      detail->meta.line1, DEN_UI_MUTED);
    draw_clipped_text(frame, DEN_UI_META, PE_MARGIN, 189u, PE_LEFT_MAX_W,
                      detail->meta.line2, DEN_UI_MUTED);

    split.x = PE_SPLIT_X;
    split.y = 40u;
    split.w = 1u;
    split.h = 188u;
    (void)den_ui_fill(frame, split, DEN_UI_HAIRLINE_ROLE);

    if (detail->episode_count == 0u)
    {
        (void)den_ui_type_draw(frame, DEN_UI_META, PE_LIST_X, 56,
                               "No episodes", DEN_UI_MUTED);
        return DEN_OK;
    }

    for (row = 0u; row < DEN_UI_PODCAST_DETAIL_ROWS; row++)
    {
        uint32_t idx = detail->first + row;
        uint16_t y = (uint16_t)(PE_LIST_Y0 + row * PE_ROW_STEP);
        const den_ui_podcast_episode *ep;
        den_ui_role title_role;
        uint16_t tx = PE_LIST_X;

        if (idx >= detail->episode_count)
        {
            break;
        }
        ep = &detail->episodes[idx];
        title_role = (idx == detail->selected) ? DEN_UI_ACCENT : DEN_UI_INK;

        if (idx == detail->selected)
        {
            den_ui_rect bar;

            bar.x = 126u;
            bar.y = (uint16_t)(y + 3u);
            bar.w = 3u;
            bar.h = 24u;
            (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
        }

        if (ep->unplayed != 0u)
        {
            den_ui_rect dot;

            dot.x = PE_LIST_X;
            dot.y = (uint16_t)(y + 10u);
            dot.w = 4u;
            dot.h = 4u;
            (void)den_ui_fill(frame, dot, DEN_UI_ACCENT);
            tx = (uint16_t)(PE_LIST_X + 8u);
        }

        draw_clipped_text(frame, DEN_UI_BODY, tx, (uint16_t)(y + 15u),
                          (uint16_t)(DEN_FB_W - PE_MARGIN - tx), ep->title,
                          title_role);
        draw_clipped_text(frame, DEN_UI_META, PE_LIST_X, (uint16_t)(y + 28u),
                          PE_RIGHT_MAX_W, ep->meta, DEN_UI_MUTED);
    }

    return DEN_OK;
}
