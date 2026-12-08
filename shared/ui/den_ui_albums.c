/* den_ui_albums.c — DenPod Albums 3x2 cover grid screen (A2). */
#include "den_ui_albums.h"
#include "den_ui_list.h"

#define ALBUMS_MARGIN 12u
#define ALBUMS_HEADER_Y 22u
#define ALBUMS_HEADER_RULE_Y 32u
#define ALBUMS_META_RIGHT 276u
#define ALBUMS_ROOM_X 284u
#define ALBUMS_ROOM_Y 4u
#define ALBUMS_GRID_X0 12u
#define ALBUMS_GRID_Y0 42u
#define ALBUMS_COL_STEP 90u
#define ALBUMS_ROW_STEP 98u
#define ALBUMS_TEXT_MAX_W 82u
#define ALBUMS_RING_PAD 2u
#define ALBUMS_AZ_LINE_X 286u
#define ALBUMS_AZ_TEXT_X 298u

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

void den_ui_albums_draw_cover_68(den_ui_frame *frame, uint16_t x, uint16_t y,
                                 const den_rgb565 *cover_68, uint8_t kind)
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

    if ((frame == NULL) || (frame->fb == NULL))
    {
        return;
    }

    if (cover_68 != NULL)
    {
        uint16_t row;
        uint16_t col;
        for (row = 0u; row < DEN_UI_ALBUMS_COVER_SIZE; row++)
        {
            for (col = 0u; col < DEN_UI_ALBUMS_COVER_SIZE; col++)
            {
                fill_clipped_rgb(frame, (uint16_t)(x + col),
                                 (uint16_t)(y + row), 1u, 1u,
                                 cover_68[(uint32_t)row * DEN_UI_ALBUMS_COVER_SIZE + col]);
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

    fill_clipped_rgb(frame, x, y, DEN_UI_ALBUMS_COVER_SIZE,
                     DEN_UI_ALBUMS_COVER_SIZE, bg);
    fill_clipped_rgb(frame, (uint16_t)(x + 8u), (uint16_t)(y + 10u), 52u,
                     35u, mid);

    /* 22px vinyl circle at centre (34, 27) with 6px centre hole */
    for (dy = 0u; dy < 22u; dy++)
    {
        int32_t cy = (int32_t)dy - 11;
        for (dx = 0u; dx < 22u; dx++)
        {
            int32_t cx = (int32_t)dx - 11;
            int32_t d2 = (cx * cx) + (cy * cy);
            if ((d2 <= 121) && (d2 > 9))
            {
                fill_clipped_rgb(frame, (uint16_t)(x + 23u + dx),
                                 (uint16_t)(y + 16u + dy), 1u, 1u, fg);
            }
        }
    }

    fill_clipped_rgb(frame, (uint16_t)(x + 8u), (uint16_t)(y + 50u), 31u, 2u,
                     fg);
    bar.x = (uint16_t)(x + 8u);
    bar.y = (uint16_t)(y + 55u);
    bar.w = 20u;
    bar.h = 2u;
    (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
}

void den_ui_albums_draw_header(den_ui_frame *frame, const char *title,
                               const char *right_meta,
                               den_ui_room_state room_state)
{
    if ((frame == NULL) || (frame->fb == NULL))
    {
        return;
    }
    if (title != NULL)
    {
        (void)den_ui_type_draw(frame, DEN_UI_NAME, ALBUMS_MARGIN,
                               ALBUMS_HEADER_Y, title, DEN_UI_MUTED);
    }
    if (right_meta != NULL)
    {
        uint32_t mw = den_ui_type_width(DEN_UI_META, right_meta);
        uint16_t mx = (mw < ALBUMS_META_RIGHT)
                          ? (uint16_t)(ALBUMS_META_RIGHT - mw)
                          : ALBUMS_MARGIN;
        (void)den_ui_type_draw(frame, DEN_UI_META, mx, 21u, right_meta,
                               DEN_UI_MUTED);
    }
    (void)den_ui_room_draw(frame, ALBUMS_ROOM_X, ALBUMS_ROOM_Y, room_state);
    (void)den_ui_hairline(frame, ALBUMS_MARGIN, ALBUMS_HEADER_RULE_Y,
                          DEN_UI_COLUMN);
}

static char az_anchor_for(const char *label)
{
    static const char anchors[8] = { 'A', 'D', 'G', 'K', 'M', 'R', 'T', 'Z' };
    char c;
    uint32_t i;
    char best = 'A';

    if ((label == NULL) || (label[0] == '\0'))
    {
        return 'A';
    }
    c = label[0];
    if ((c >= 'a') && (c <= 'z'))
    {
        c = (char)(c - ('a' - 'A'));
    }
    for (i = 0u; i < 8u; i++)
    {
        if (c >= anchors[i])
        {
            best = anchors[i];
        }
    }
    return best;
}

void den_ui_albums_draw_az_rail(den_ui_frame *frame, const char *active_label)
{
    static const char *const letters[8] = {
        "A", "D", "G", "K", "M", "R", "T", "Z"
    };
    den_ui_rect vline;
    char active;
    uint32_t i;

    if ((frame == NULL) || (frame->fb == NULL))
    {
        return;
    }
    vline.x = ALBUMS_AZ_LINE_X;
    vline.y = 42u;
    vline.w = 1u;
    vline.h = 186u;
    (void)den_ui_fill(frame, vline, DEN_UI_HAIRLINE_ROLE);

    active = az_anchor_for(active_label);
    for (i = 0u; i < 8u; i++)
    {
        uint16_t y = (uint16_t)(54u + (i * 24u));
        uint32_t lw = den_ui_type_width(DEN_UI_META, letters[i]);
        uint16_t lx = (uint16_t)(ALBUMS_AZ_TEXT_X - (lw >> 1));
        den_ui_role role =
            (letters[i][0] == active) ? DEN_UI_ACCENT : DEN_UI_MUTED;
        (void)den_ui_type_draw(frame, DEN_UI_META, lx, (int16_t)y, letters[i],
                               role);
    }
}

static void sync_first_row(den_ui_albums *albums)
{
    uint32_t first_idx;

    if (albums->count == 0u)
    {
        albums->first_row = 0u;
        return;
    }
    first_idx = albums->first_row * DEN_UI_ALBUMS_COLS;
    while (albums->selected < first_idx)
    {
        albums->first_row--;
        first_idx -= DEN_UI_ALBUMS_COLS;
    }
    /* The page is first_idx .. first_idx + PAGE. Comparing the distance rather
     * than first_idx + PAGE cannot wrap in the last page of the index space;
     * the add is only reached while the distance is still a whole page, so it
     * cannot pass UINT32_MAX either. */
    while ((albums->selected - first_idx) >= DEN_UI_ALBUMS_PAGE)
    {
        albums->first_row++;
        first_idx += DEN_UI_ALBUMS_COLS;
    }
}

void den_ui_albums_init(den_ui_albums *albums, const den_ui_album_item *items,
                        uint32_t count)
{
    if (albums == NULL)
    {
        return;
    }
    albums->items = items;
    albums->count = count;
    albums->selected = 0u;
    albums->first_row = 0u;
    albums->count_text = NULL;
    albums->room_state = DEN_UI_ROOM_QUIET;
    albums->ladder_letter = 0u;
}

void den_ui_albums_select(den_ui_albums *albums, uint32_t index)
{
    if ((albums == NULL) || (albums->count == 0u))
    {
        return;
    }
    if (index >= albums->count)
    {
        index = albums->count - 1u;
    }
    albums->selected = index;
    sync_first_row(albums);
}

void den_ui_albums_move(den_ui_albums *albums, int32_t delta)
{
    int64_t next;

    if ((albums == NULL) || (albums->count == 0u))
    {
        return;
    }
    next = (int64_t)albums->selected + (int64_t)delta;
    if (next < 0)
    {
        next = 0;
    }
    if (next >= (int64_t)albums->count)
    {
        next = (int64_t)albums->count - 1;
    }
    albums->selected = (uint32_t)next;
    sync_first_row(albums);
}

uint8_t den_ui_albums_press_center(const den_ui_albums *albums,
                                   uint32_t *out_index)
{
    if ((albums == NULL) || (albums->count == 0u))
    {
        return 0u;
    }
    if (out_index != NULL)
    {
        *out_index = albums->selected;
    }
    return 1u;
}

static void draw_selection_ring(den_ui_frame *frame, uint16_t x, uint16_t y)
{
    den_ui_rect r;
    uint16_t rx = (uint16_t)(x - ALBUMS_RING_PAD);
    uint16_t ry = (uint16_t)(y - ALBUMS_RING_PAD);
    uint16_t rw = (uint16_t)(DEN_UI_ALBUMS_COVER_SIZE + (2u * ALBUMS_RING_PAD));

    /* Top and bottom 2px bars */
    r.x = rx;
    r.y = ry;
    r.w = rw;
    r.h = ALBUMS_RING_PAD;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);

    r.y = (uint16_t)(y + DEN_UI_ALBUMS_COVER_SIZE);
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);

    /* Left and right 2px bars */
    r.x = rx;
    r.y = y;
    r.w = ALBUMS_RING_PAD;
    r.h = DEN_UI_ALBUMS_COVER_SIZE;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);

    r.x = (uint16_t)(x + DEN_UI_ALBUMS_COVER_SIZE);
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
}

den_err den_ui_albums_draw(den_ui_frame *frame, const den_ui_albums *albums)
{
    uint32_t row;
    uint32_t col;
    uint32_t idx;

    if ((frame == NULL) || (frame->fb == NULL))
    {
        return DEN_ERR_STATE;
    }
    if (albums == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((albums->count > 0u) && (albums->items == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    (void)den_ui_frame_clear(frame, DEN_UI_GROUND);
    den_ui_albums_draw_header(frame, "Albums", albums->count_text,
                              albums->room_state);

    if (albums->count == 0u)
    {
        (void)den_ui_type_draw(frame, DEN_UI_BODY, ALBUMS_MARGIN, 118u,
                               "No albums", DEN_UI_MUTED);
        return DEN_OK;
    }

    den_ui_albums_draw_az_rail(frame,
                               albums->items[albums->selected].title);

    idx = albums->first_row * DEN_UI_ALBUMS_COLS;
    for (row = 0u; row < DEN_UI_ALBUMS_ROWS; row++)
    {
        uint16_t cy = (uint16_t)(ALBUMS_GRID_Y0 + (row * ALBUMS_ROW_STEP));
        for (col = 0u; col < DEN_UI_ALBUMS_COLS; col++)
        {
            uint16_t cx;
            const den_ui_album_item *item;
            uint8_t is_sel;

            if (idx >= albums->count)
            {
                row = DEN_UI_ALBUMS_ROWS;
                break;
            }
            cx = (uint16_t)(ALBUMS_GRID_X0 + (col * ALBUMS_COL_STEP));
            item = &albums->items[idx];
            is_sel = (idx == albums->selected);

            if (is_sel)
            {
                draw_selection_ring(frame, cx, cy);
            }
            den_ui_albums_draw_cover_68(frame, cx, cy, item->cover_68,
                                        item->cover_kind);

            draw_clipped_text(frame, DEN_UI_BODY, cx, (uint16_t)(cy + 81u),
                              ALBUMS_TEXT_MAX_W, item->title,
                              is_sel ? DEN_UI_ACCENT : DEN_UI_INK);
            draw_clipped_text(frame, DEN_UI_META, cx, (uint16_t)(cy + 92u),
                              ALBUMS_TEXT_MAX_W, item->artist, DEN_UI_MUTED);
            idx++;
        }
    }

    if (albums->ladder_letter != 0u)
    {
        (void)den_ui_list_draw_ladder(frame, albums->ladder_letter);
    }
    return DEN_OK;
}
