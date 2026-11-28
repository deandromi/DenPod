/* den_ui_artist_detail.c — DenPod Artist Detail screen. */
#include "den_ui_artist_detail.h"

#define DETAIL_MARGIN 12u
#define DETAIL_RIGHT_END 308u
#define DETAIL_TEXT_X 92u
#define DETAIL_TEXT_MAX_W (DETAIL_RIGHT_END - DETAIL_TEXT_X)
#define DETAIL_RULE_Y 120u
#define DETAIL_LIST_Y0 126u
#define DETAIL_ROW_H 27u
#define DETAIL_ALBUM_TITLE_X 40u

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

static void draw_mini_cover_20(den_ui_frame *frame, uint16_t x, uint16_t y,
                               const den_rgb565 *cover_20, uint8_t kind)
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

    if (cover_20 != NULL)
    {
        uint16_t row;
        uint16_t col;
        for (row = 0u; row < 20u; row++)
        {
            for (col = 0u; col < 20u; col++)
            {
                fill_clipped_rgb(frame, (uint16_t)(x + col),
                                 (uint16_t)(y + row), 1u, 1u,
                                 cover_20[(uint32_t)row * 20u + col]);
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

    fill_clipped_rgb(frame, x, y, 20u, 20u, bg);
    fill_clipped_rgb(frame, (uint16_t)(x + 2u), (uint16_t)(y + 3u), 16u,
                     10u, mid);
    fill_clipped_rgb(frame, (uint16_t)(x + 7u), (uint16_t)(y + 5u), 6u,
                     6u, fg);
    bar.x = (uint16_t)(x + 2u);
    bar.y = (uint16_t)(y + 16u);
    bar.w = 8u;
    bar.h = 1u;
    (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
}

static void sync_first(den_ui_artist_detail *detail)
{
    if (detail->album_count == 0u)
    {
        detail->first = 0u;
        return;
    }
    if (detail->selected < detail->first)
    {
        detail->first = detail->selected;
    }
    if (detail->selected >= (detail->first + DEN_UI_ARTIST_DETAIL_ROWS))
    {
        detail->first = (detail->selected - DEN_UI_ARTIST_DETAIL_ROWS) + 1u;
    }
}

void den_ui_artist_detail_init(den_ui_artist_detail *detail,
                               const den_ui_artist_meta *meta,
                               const den_ui_artist_album *albums,
                               uint32_t album_count)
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
        detail->meta.name = NULL;
        detail->meta.monogram = NULL;
        detail->meta.line1 = NULL;
        detail->meta.line2 = NULL;
    }
    detail->albums = albums;
    detail->album_count = album_count;
    detail->selected = 0u;
    detail->first = 0u;
    detail->room_state = DEN_UI_ROOM_QUIET;
}

void den_ui_artist_detail_select(den_ui_artist_detail *detail, uint32_t index)
{
    if ((detail == NULL) || (detail->album_count == 0u))
    {
        return;
    }
    if (index >= detail->album_count)
    {
        index = detail->album_count - 1u;
    }
    detail->selected = index;
    sync_first(detail);
}

void den_ui_artist_detail_move(den_ui_artist_detail *detail, int32_t delta)
{
    int64_t next;

    if ((detail == NULL) || (detail->album_count == 0u))
    {
        return;
    }
    next = (int64_t)detail->selected + (int64_t)delta;
    if (next < 0)
    {
        next = 0;
    }
    if (next >= (int64_t)detail->album_count)
    {
        next = (int64_t)detail->album_count - 1;
    }
    detail->selected = (uint32_t)next;
    sync_first(detail);
}

uint8_t den_ui_artist_detail_press_center(const den_ui_artist_detail *detail,
                                          uint32_t *out_album)
{
    if ((detail == NULL) || (detail->album_count == 0u))
    {
        return 0u;
    }
    if (out_album != NULL)
    {
        *out_album = detail->selected;
    }
    return 1u;
}

den_err den_ui_artist_detail_draw(den_ui_frame *frame,
                                  const den_ui_artist_detail *detail)
{
    uint32_t row;

    if ((frame == NULL) || (frame->fb == NULL))
    {
        return DEN_ERR_STATE;
    }
    if (detail == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((detail->album_count > 0u) && (detail->albums == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    (void)den_ui_frame_clear(frame, DEN_UI_GROUND);
    den_ui_albums_draw_header(frame, "Artist", NULL, detail->room_state);

    den_ui_artists_draw_tile_68(frame, DETAIL_MARGIN, 42u,
                                detail->meta.monogram, detail->meta.name, 1u);

    draw_clipped_text(frame, DEN_UI_NAME, DETAIL_TEXT_X, 64u, DETAIL_TEXT_MAX_W,
                      detail->meta.name, DEN_UI_INK);
    draw_clipped_text(frame, DEN_UI_META, DETAIL_TEXT_X, 82u, DETAIL_TEXT_MAX_W,
                      detail->meta.line1, DEN_UI_MUTED);
    draw_clipped_text(frame, DEN_UI_META, DETAIL_TEXT_X, 98u, DETAIL_TEXT_MAX_W,
                      detail->meta.line2, DEN_UI_MUTED);

    (void)den_ui_hairline(frame, DETAIL_MARGIN, DETAIL_RULE_Y, DEN_UI_COLUMN);

    if (detail->album_count == 0u)
    {
        (void)den_ui_type_draw(frame, DEN_UI_BODY, DETAIL_MARGIN, 162u,
                               "No albums", DEN_UI_MUTED);
        return DEN_OK;
    }

    for (row = 0u; row <= DEN_UI_ARTIST_DETAIL_ROWS; row++)
    {
        uint32_t idx = detail->first + row;
        uint16_t row_y;
        uint16_t baseline;
        const den_ui_artist_album *al;
        uint8_t is_sel;
        uint16_t meta_w = 0u;
        uint16_t title_max;

        if (idx >= detail->album_count)
        {
            break;
        }
        row_y = (uint16_t)(DETAIL_LIST_Y0 + (row * DETAIL_ROW_H));
        baseline = (uint16_t)(row_y + 16u);
        al = &detail->albums[idx];
        is_sel = (idx == detail->selected);

        if (is_sel)
        {
            den_ui_rect bar;
            bar.x = 0u;
            bar.y = (uint16_t)(row_y + 2u);
            bar.w = 3u;
            bar.h = 20u;
            (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
        }

        draw_mini_cover_20(frame, DETAIL_MARGIN, (uint16_t)(row_y + 2u),
                           al->cover_20, al->cover_kind);

        if (al->meta != NULL)
        {
            uint32_t mw = den_ui_type_width(DEN_UI_META, al->meta);
            if (mw < (DETAIL_RIGHT_END - DETAIL_ALBUM_TITLE_X))
            {
                meta_w = (uint16_t)mw;
                (void)den_ui_type_draw(frame, DEN_UI_META,
                                       (uint16_t)(DETAIL_RIGHT_END - meta_w),
                                       (int16_t)baseline, al->meta,
                                       DEN_UI_MUTED);
                meta_w = (uint16_t)(meta_w + 8u);
            }
        }

        title_max =
            (uint16_t)((DETAIL_RIGHT_END - DETAIL_ALBUM_TITLE_X) - meta_w);
        draw_clipped_text(frame, DEN_UI_NAME, DETAIL_ALBUM_TITLE_X, baseline,
                          title_max, al->title,
                          is_sel ? DEN_UI_ACCENT : DEN_UI_INK);
    }

    return DEN_OK;
}
