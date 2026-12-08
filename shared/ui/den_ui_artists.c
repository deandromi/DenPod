/* den_ui_artists.c — DenPod Artists 3x2 monogram grid with A-Z rail (AR3). */
#include "den_ui_artists.h"
#include "den_ui_list.h"

#define ARTISTS_MARGIN 12u
#define ARTISTS_GRID_X0 12u
#define ARTISTS_GRID_Y0 42u
#define ARTISTS_COL_STEP 90u
#define ARTISTS_ROW_STEP 98u
#define ARTISTS_TEXT_MAX_W 82u
#define ARTISTS_RING_PAD 2u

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

static char to_upper_ascii(char c)
{
    if ((c >= 'a') && (c <= 'z'))
    {
        return (char)(c - ('a' - 'A'));
    }
    return c;
}

static void derive_monogram(const char *monogram, const char *name,
                            char out[3])
{
    uint32_t i;

    if ((monogram != NULL) && (monogram[0] != '\0'))
    {
        out[0] = monogram[0];
        out[1] = monogram[1];
        out[2] = '\0';
        return;
    }
    out[0] = '?';
    out[1] = '\0';
    out[2] = '\0';
    if ((name == NULL) || (name[0] == '\0'))
    {
        return;
    }
    out[0] = to_upper_ascii(name[0]);
    for (i = 1u; name[i] != '\0'; i++)
    {
        if ((name[i - 1u] == ' ') && (name[i] != ' '))
        {
            out[1] = to_upper_ascii(name[i]);
            return;
        }
    }
}

void den_ui_artists_draw_tile_68(den_ui_frame *frame, uint16_t x, uint16_t y,
                                 const char *monogram, const char *name,
                                 uint8_t accent)
{
    den_rgb565 soft = rgb888_to_565(0xF6u, 0xF3u, 0xEDu);
    den_ui_rect r;
    int32_t dy;
    int32_t dx;
    char mono[3];
    uint32_t mw;
    uint16_t mx;

    if ((frame == NULL) || (frame->fb == NULL))
    {
        return;
    }

    /* Through the viewport, not straight at the framebuffer: a tile clipped by
     * a narrowed frame must not mark a row it never wrote (§12.16). */
    fill_clipped_rgb(frame, x, y, DEN_UI_ARTISTS_TILE_SIZE,
                     DEN_UI_ARTISTS_TILE_SIZE, soft);

    /* 1px hairline border */
    r.x = x;
    r.y = y;
    r.w = DEN_UI_ARTISTS_TILE_SIZE;
    r.h = 1u;
    (void)den_ui_fill(frame, r, DEN_UI_HAIRLINE_ROLE);
    r.y = (uint16_t)(y + DEN_UI_ARTISTS_TILE_SIZE - 1u);
    (void)den_ui_fill(frame, r, DEN_UI_HAIRLINE_ROLE);
    r.y = y;
    r.w = 1u;
    r.h = DEN_UI_ARTISTS_TILE_SIZE;
    (void)den_ui_fill(frame, r, DEN_UI_HAIRLINE_ROLE);
    r.x = (uint16_t)(x + DEN_UI_ARTISTS_TILE_SIZE - 1u);
    (void)den_ui_fill(frame, r, DEN_UI_HAIRLINE_ROLE);

    /* Subtle vinyl ring (r=18 at centre (x+34, y+30)) */
    for (dy = -18; dy <= 18; dy++)
    {
        for (dx = -18; dx <= 18; dx++)
        {
            int32_t d2 = (dx * dx) + (dy * dy);
            if ((d2 >= 289) && (d2 <= 340))
            {
                r.x = (uint16_t)((int32_t)x + 34 + dx);
                r.y = (uint16_t)((int32_t)y + 30 + dy);
                r.w = 1u;
                r.h = 1u;
                (void)den_ui_fill(frame, r, DEN_UI_HAIRLINE_ROLE);
            }
        }
    }

    derive_monogram(monogram, name, mono);
    mw = den_ui_type_width(DEN_UI_NAME, mono);
    mx = (mw < DEN_UI_ARTISTS_TILE_SIZE)
             ? (uint16_t)(x + ((DEN_UI_ARTISTS_TILE_SIZE - mw) >> 1))
             : x;
    (void)den_ui_type_draw(frame, DEN_UI_NAME, mx, (int16_t)(y + 36u), mono,
                           (accent != 0u) ? DEN_UI_ACCENT : DEN_UI_INK);

    r.x = (uint16_t)(x + 22u);
    r.y = (uint16_t)(y + 55u);
    r.w = 24u;
    r.h = 2u;
    (void)den_ui_fill(frame, r,
                      (accent != 0u) ? DEN_UI_ACCENT : DEN_UI_HAIRLINE_ROLE);
}

static void draw_selection_ring(den_ui_frame *frame, uint16_t x, uint16_t y)
{
    den_ui_rect r;
    uint16_t rx = (uint16_t)(x - ARTISTS_RING_PAD);
    uint16_t ry = (uint16_t)(y - ARTISTS_RING_PAD);
    uint16_t rw = (uint16_t)(DEN_UI_ARTISTS_TILE_SIZE + (2u * ARTISTS_RING_PAD));

    r.x = rx;
    r.y = ry;
    r.w = rw;
    r.h = ARTISTS_RING_PAD;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);

    r.y = (uint16_t)(y + DEN_UI_ARTISTS_TILE_SIZE);
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);

    r.x = rx;
    r.y = y;
    r.w = ARTISTS_RING_PAD;
    r.h = DEN_UI_ARTISTS_TILE_SIZE;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);

    r.x = (uint16_t)(x + DEN_UI_ARTISTS_TILE_SIZE);
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
}

static void sync_first_row(den_ui_artists *artists)
{
    uint32_t first_idx;

    if (artists->count == 0u)
    {
        artists->first_row = 0u;
        return;
    }
    first_idx = artists->first_row * DEN_UI_ARTISTS_COLS;
    while (artists->selected < first_idx)
    {
        artists->first_row--;
        first_idx -= DEN_UI_ARTISTS_COLS;
    }
    /* Distance, not first_idx + a page: the sum wraps in the last page of the
     * index space. See den_ui_albums.c's copy of this arithmetic. */
    while ((artists->selected - first_idx) >=
           (DEN_UI_ARTISTS_COLS * DEN_UI_ARTISTS_ROWS))
    {
        artists->first_row++;
        first_idx += DEN_UI_ARTISTS_COLS;
    }
}

void den_ui_artists_init(den_ui_artists *artists,
                         const den_ui_artist_item *items, uint32_t count)
{
    if (artists == NULL)
    {
        return;
    }
    artists->items = items;
    artists->count = count;
    artists->selected = 0u;
    artists->first_row = 0u;
    artists->count_text = NULL;
    artists->room_state = DEN_UI_ROOM_QUIET;
    artists->ladder_letter = 0u;
}

void den_ui_artists_select(den_ui_artists *artists, uint32_t index)
{
    if ((artists == NULL) || (artists->count == 0u))
    {
        return;
    }
    if (index >= artists->count)
    {
        index = artists->count - 1u;
    }
    artists->selected = index;
    sync_first_row(artists);
}

void den_ui_artists_move(den_ui_artists *artists, int32_t delta)
{
    int64_t next;

    if ((artists == NULL) || (artists->count == 0u))
    {
        return;
    }
    next = (int64_t)artists->selected + (int64_t)delta;
    if (next < 0)
    {
        next = 0;
    }
    if (next >= (int64_t)artists->count)
    {
        next = (int64_t)artists->count - 1;
    }
    artists->selected = (uint32_t)next;
    sync_first_row(artists);
}

uint8_t den_ui_artists_press_center(const den_ui_artists *artists,
                                    uint32_t *out_index)
{
    if ((artists == NULL) || (artists->count == 0u))
    {
        return 0u;
    }
    if (out_index != NULL)
    {
        *out_index = artists->selected;
    }
    return 1u;
}

den_err den_ui_artists_draw(den_ui_frame *frame, const den_ui_artists *artists)
{
    uint32_t row;
    uint32_t col;
    uint32_t idx;

    if ((frame == NULL) || (frame->fb == NULL))
    {
        return DEN_ERR_STATE;
    }
    if (artists == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((artists->count > 0u) && (artists->items == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    (void)den_ui_frame_clear(frame, DEN_UI_GROUND);
    den_ui_albums_draw_header(frame, "Artists", artists->count_text,
                              artists->room_state);

    if (artists->count == 0u)
    {
        (void)den_ui_type_draw(frame, DEN_UI_BODY, ARTISTS_MARGIN, 118u,
                               "No artists", DEN_UI_MUTED);
        return DEN_OK;
    }

    den_ui_albums_draw_az_rail(frame,
                               artists->items[artists->selected].name);

    idx = artists->first_row * DEN_UI_ARTISTS_COLS;
    for (row = 0u; row < DEN_UI_ARTISTS_ROWS; row++)
    {
        uint16_t cy = (uint16_t)(ARTISTS_GRID_Y0 + (row * ARTISTS_ROW_STEP));
        for (col = 0u; col < DEN_UI_ARTISTS_COLS; col++)
        {
            uint16_t cx;
            const den_ui_artist_item *item;
            uint8_t is_sel;

            if (idx >= artists->count)
            {
                row = DEN_UI_ARTISTS_ROWS;
                break;
            }
            cx = (uint16_t)(ARTISTS_GRID_X0 + (col * ARTISTS_COL_STEP));
            item = &artists->items[idx];
            is_sel = (idx == artists->selected);

            if (is_sel)
            {
                draw_selection_ring(frame, cx, cy);
            }
            den_ui_artists_draw_tile_68(frame, cx, cy, item->monogram,
                                        item->name, is_sel);

            draw_clipped_text(frame, DEN_UI_BODY, cx, (uint16_t)(cy + 81u),
                              ARTISTS_TEXT_MAX_W, item->name,
                              is_sel ? DEN_UI_ACCENT : DEN_UI_INK);
            draw_clipped_text(frame, DEN_UI_META, cx, (uint16_t)(cy + 92u),
                              ARTISTS_TEXT_MAX_W, item->meta, DEN_UI_MUTED);
            idx++;
        }
    }

    if (artists->ladder_letter != 0u)
    {
        (void)den_ui_list_draw_ladder(frame, artists->ladder_letter);
    }
    return DEN_OK;
}
