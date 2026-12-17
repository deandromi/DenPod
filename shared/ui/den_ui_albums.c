/* den_ui_albums.c — DenPod Albums 3x2 cover grid screen (A2). */
#include "den_ui_albums.h"
#include "den_ui_list.h"

#include "den_ui_battery.h"

#define ALBUMS_MARGIN 12u
#define ALBUMS_HEADER_Y 22u
#define ALBUMS_HEADER_RULE_Y 32u
#define ALBUMS_META_RIGHT 276u
#define ALBUMS_META_GAP 8u
#define ALBUMS_ROOM_X 284u
#define ALBUMS_ROOM_Y 4u
#define ALBUMS_GRID_X0 12u
#define ALBUMS_GRID_Y0 40u
#define ALBUMS_COL_STEP 90u
#define ALBUMS_ROW_STEP 98u
#define TITLE_WIDTH DEN_UI_ALBUMS_COVER_SIZE
#define ALBUMS_RING_PAD 2u
#define ALBUMS_AZ_LINE_X 286u
#define ALBUMS_AZ_TEXT_X 298u

static den_rgb565 rgb888_to_565(uint8_t r, uint8_t g, uint8_t b)
{
    return (den_rgb565)((((uint16_t)(r >> 3)) << 11) |
                        (((uint16_t)(g >> 2)) << 5) |
                        ((uint16_t)(b >> 3)));
}

/* Windowed lookup: items[k] holds logical index (items_base + k). A logical
 * index outside [items_base, items_base + items_window) has no entry here;
 * items_window == 0 with items_base == 0 is the legacy full array, so
 * items_at(idx) == &items[idx] in that case. */
static const den_ui_album_item *albums_item_at(const den_ui_albums *albums,
                                               uint32_t idx)
{
    uint32_t local;

    if ((albums == NULL) || (albums->items == NULL) ||
        (idx < albums->items_base))
    {
        return NULL;
    }
    local = idx - albums->items_base;
    if ((albums->items_window != 0u) && (local >= albums->items_window))
    {
        return NULL;
    }
    return &albums->items[local];
}

void den_ui_audible(den_ui_frame *frame,uint32_t index,uint16_t x,uint16_t y)
{
    if (frame->motion.audible != index+1u) return;
    (void)den_ui_fill(frame,(den_ui_rect){(uint16_t)(x+3),(uint16_t)(y+3),15,14},DEN_UI_GROUND);
    for (unsigned i=0;i<3;i++)
    {
        unsigned beat=(frame->motion.rhythm*(i+2u)+i*91u)&255u;
        uint16_t h=(uint16_t)(3u+((beat*(256u-beat)*7u)>>14));
        (void)den_ui_fill(frame,(den_ui_rect){(uint16_t)(x+6u+i*4u),(uint16_t)(y+15-h),2,h},DEN_UI_ACCENT);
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
        den_ui_frame_blit_clipped_rgb565(
            frame, (int32_t)x, (int32_t)y, (uint16_t)DEN_UI_ALBUMS_COVER_SIZE,
            (uint16_t)DEN_UI_ALBUMS_COVER_SIZE, cover_68,
            (uint16_t)DEN_UI_ALBUMS_COVER_SIZE);
        return;
    }

    while (k >= 6u)
    {
        k = (uint8_t)(k - 6u);
    }
    bg = rgb888_to_565(pal_rgb[k][0], pal_rgb[k][1], pal_rgb[k][2]);
    mid = rgb888_to_565(pal_rgb[k][3], pal_rgb[k][4], pal_rgb[k][5]);
    fg = rgb888_to_565(pal_rgb[k][6], pal_rgb[k][7], pal_rgb[k][8]);

    den_ui_frame_fill_clipped_rgb(frame, x, y, DEN_UI_ALBUMS_COVER_SIZE,
                                  DEN_UI_ALBUMS_COVER_SIZE, bg);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 8u),
                                  (uint16_t)(y + 10u), 52u, 35u, mid);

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
                den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 23u + dx),
                                              (uint16_t)(y + 16u + dy), 1u,
                                              1u, fg);
            }
        }
    }

    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 8u),
                                  (uint16_t)(y + 50u), 31u, 2u, fg);
    bar.x = (uint16_t)(x + 8u);
    bar.y = (uint16_t)(y + 55u);
    bar.w = 20u;
    bar.h = 2u;
    (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
}

void den_ui_albums_caption(den_ui_frame *frame, uint16_t x, uint16_t y,
                           const char *name, const char *meta, den_ui_role role)
{
    unsigned line;
    for (line=0; line<2u; ++line)
    {
        const char *text = line ? meta : name;
        den_ui_style font = line ? DEN_UI_META : DEN_UI_BODY;
        uint32_t width;
        if (!text || !*text) continue;
        width = den_ui_type_width(font,text);
        if (width > 82u) width = 82u;
        (void)den_ui_type_draw_width(frame,font,(uint16_t)(x+34u-(width>>1)),
            (int16_t)(y+(line ? 93u : meta ? 80u : 85u)),text,line ? DEN_UI_MUTED : role,82u);
    }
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
        uint16_t meta_right =
            (frame->battery_visible != 0u)
                ? (uint16_t)DEN_UI_BATTERY_META_RIGHT
                : (uint16_t)ALBUMS_META_RIGHT;
        uint32_t mw = den_ui_type_width(DEN_UI_META, right_meta);
        uint32_t left_floor = ALBUMS_MARGIN;
        uint32_t desired;
        uint32_t mx;

        /* The meta may not run left into the title (or the margin), nor
         * right past meta_right into the battery icon or the room logo.
         * A short meta keeps its usual right-aligned start, so ordinary
         * headers are pixel-identical; a long one starts at the floor
         * after the title and is truncated on a glyph boundary. */
        if (title != NULL)
        {
            uint32_t tw = den_ui_type_width(DEN_UI_NAME, title);

            if (tw >= (uint32_t)meta_right)
            {
                left_floor = (uint32_t)meta_right;
            }
            else
            {
                left_floor =
                    (uint32_t)ALBUMS_MARGIN + tw + (uint32_t)ALBUMS_META_GAP;
                if (left_floor > (uint32_t)meta_right)
                {
                    left_floor = (uint32_t)meta_right;
                }
            }
        }
        desired = (mw < (uint32_t)meta_right)
                      ? ((uint32_t)meta_right - mw)
                      : left_floor;
        mx = (desired < left_floor) ? left_floor : desired;
        if (mx < (uint32_t)meta_right)
        {
            (void)den_ui_type_draw_width(
                frame, DEN_UI_META, (uint16_t)mx, 21u, right_meta,
                DEN_UI_MUTED, (uint32_t)meta_right - mx);
        }
    }
    (void)den_ui_room_draw(frame, ALBUMS_ROOM_X, ALBUMS_ROOM_Y, room_state);
    if (frame->battery_visible != 0u)
    {
        (void)den_ui_battery_draw(frame, frame->battery_percent_255,
                                  frame->battery_charging);
    }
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
    den_ui_list_sync_first_row(albums->count, albums->selected,
                               &albums->first_row, DEN_UI_ALBUMS_COLS,
                               DEN_UI_ALBUMS_ROWS);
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
    albums->hover_us = albums->title_step = albums->title_wait_us = 0u;
    albums->selected = 0u;
    albums->first_row = 0u;
    albums->count_text = NULL;
    albums->room_state = DEN_UI_ROOM_QUIET;
    albums->ladder_letter = 0u;
    albums->items_base = 0u;
    albums->items_window = 0u;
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
    if (albums->selected != index)
        albums->hover_us = albums->title_step = albums->title_wait_us = 0u;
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
    den_ui_albums_select(albums, (uint32_t)next);
}

uint8_t den_ui_albums_press_center(const den_ui_albums *albums,
                                   uint32_t *out_index)
{
    if ((albums == NULL) || (albums->count == 0u)
        || (albums->selected >= albums->count))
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

int den_ui_albums_tick(den_ui_albums *albums, uint32_t elapsed_us)
{
    const den_ui_album_item *item;
    uint32_t width, delay;
    int lifting = albums && albums->hover_us < 1200000u + DEN_UI_SELECT;
    if (!albums || albums->selected >= albums->count) return 0;
    if (albums->ladder_letter)
    {
        albums->hover_us = albums->title_step = albums->title_wait_us = 0u;
        return 0;
    }
    if (albums->hover_us < 1200000u + DEN_UI_SELECT)
    {
        uint32_t left = 1200000u + DEN_UI_SELECT - albums->hover_us;
        albums->hover_us += elapsed_us < left ? elapsed_us : left;
    }
    delay = albums->title_step ? 50000u : 1200000u;
    if (albums->title_wait_us < delay && elapsed_us < delay - albums->title_wait_us)
    {
        albums->title_wait_us += elapsed_us;
        return lifting && albums->hover_us > 1200000u;
    }
    item = albums_item_at(albums, albums->selected);
    width = item ? den_ui_type_ink(DEN_UI_BODY, item->title, NULL) : 0u;
    if (width <= TITLE_WIDTH)
    {
        albums->title_wait_us = 0u;
        return lifting && albums->hover_us > 1200000u;
    }
    if (albums->title_step > width - TITLE_WIDTH)
    {
        if (elapsed_us < 1000000u - albums->title_wait_us)
        {
            albums->title_wait_us += elapsed_us;
            return 0;
        }
        albums->title_step = 0u;
    }
    else
        ++albums->title_step;
    albums->title_wait_us = 0u;
    return 1;
}

static void album_title(den_ui_frame *frame, uint16_t x, uint16_t y,
                        const char *title, uint32_t step, den_ui_role role)
{
    char short_title[96];
    den_ui_rect clip = frame->clip;
    int32_t bearing, pen;
    uint32_t width;
    if (!title) return;
    width = den_ui_type_ink(DEN_UI_BODY, title, &bearing);
    if (width > TITLE_WIDTH && !step)
    {
        size_t n = den_ui_type_fit(DEN_UI_BODY,title,
                                  TITLE_WIDTH - den_ui_type_width(DEN_UI_BODY,"..."));
        size_t i;
        if (n > sizeof short_title - 4u)
        {
            n = sizeof short_title - 4u;
            while (n && ((uint8_t)title[n] & 192u) == 128u) --n;
        }
        while (n && title[n-1] == ' ') --n;
        for (i=0;i<n;++i) short_title[i]=title[i];
        short_title[n++]='.';
        short_title[n++]='.';
        short_title[n++]='.';
        short_title[n]=0;
        title=short_title;
        width = den_ui_type_ink(DEN_UI_BODY,title,&bearing);
    }
    pen = (int32_t)x-bearing;
    if (width <= TITLE_WIDTH) pen += (int32_t)((TITLE_WIDTH-width)>>1);
    else if (step) pen -= (int32_t)(step-1u);
    /* Intersect the horizontal title slot with the caller's dirty viewport. */
    {
        uint16_t left = x > clip.x ? x : clip.x;
        uint16_t right = (uint16_t)(x + TITLE_WIDTH);
        if (right > clip.x + clip.w) right = (uint16_t)(clip.x + clip.w);
        if (right <= left) return;
        den_ui_frame_set_clip(frame,left,clip.y,(uint16_t)(right-left),clip.h);
    }
    (void)den_ui_type_draw_offset(frame,DEN_UI_BODY,pen,(int16_t)(y+85u),title,role);
    den_ui_frame_set_clip(frame,clip.x,clip.y,clip.w,clip.h);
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

    {
        uint32_t sel = (albums->selected < albums->count) ? albums->selected
                                                          : 0u;
        const den_ui_album_item *sel_item = albums_item_at(albums, sel);

        den_ui_albums_draw_az_rail(
            frame, (sel_item != NULL) ? sel_item->title : NULL);
    }

    const den_ui_album_item *moving = NULL;
    idx = albums->first_row * DEN_UI_ALBUMS_COLS;
    for (row = 0u; row < DEN_UI_ALBUMS_ROWS; row++)
    {
        uint16_t cy = (uint16_t)(ALBUMS_GRID_Y0 + (row * ALBUMS_ROW_STEP));
        cy = (uint16_t)(cy+den_ui_row_offset(&frame->motion));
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
            item = albums_item_at(albums, idx);
            if (item == NULL)
            {
                idx++;
                continue;
            }
            is_sel = (idx == albums->selected);

            {
                uint16_t x = cx, y = cy;
                if (is_sel && albums->hover_us > 1200000u)
                {
                    unsigned t = den_ui_ease(albums->hover_us-1200000u,DEN_UI_SELECT);
                    int lift = den_ui_between(0,4,t);
                    if (lift && !frame->motion.cover_x)
                    {
                        uint16_t inset=(uint16_t)(lift+1);
                        (void)den_ui_fill(frame,(den_ui_rect){(uint16_t)(x+inset),
                            (uint16_t)(y+69),(uint16_t)(68-2*inset),2},DEN_UI_HAIRLINE_ROLE);
                    }
                    y = (uint16_t)(y-lift);
                }
                if (is_sel && frame->motion.cover_x)
                {
                    /* A travelling cover must paint above every other tile. */
                    moving = item;
                }
                else
                {
                    if (is_sel) draw_selection_ring(frame,x,y);
                    den_ui_albums_draw_cover_68(frame,x,y,item->cover_68,item->cover_kind);
                    den_ui_audible(frame,idx,x,y);
                }
            }

            album_title(frame, cx, cy, item->title, is_sel ? albums->title_step : 0u,
                                  is_sel ? DEN_UI_ACCENT : DEN_UI_INK);
            idx++;
        }
    }

    if (moving)
    {
        uint16_t x = (uint16_t)den_ui_between(12,frame->motion.cover_x,frame->motion.progress);
        unsigned t=frame->motion.progress;
        unsigned arc=(t*(256u-t))>>12;
        uint16_t y = (uint16_t)(den_ui_between(42,frame->motion.cover_y,t)-(int)arc);
        den_ui_fade(frame,(den_ui_rect){0,111,270,24},den_ui_ease(t>215u?t-215u:0u,41u));
        den_ui_fade(frame,(den_ui_rect){0,33,320,207},den_ui_ease(t>128u?t-128u:0u,128u));
        den_ui_fade(frame,(den_ui_rect){0,0,260,32},den_ui_ease(t>128u?t-128u:0u,48u));
        if (t>224u) draw_selection_ring(frame,x,y);
        den_ui_albums_draw_cover_68(frame,x,y,moving->cover_68,moving->cover_kind);
        den_ui_audible(frame,albums->selected,x,y);
    }
    if (albums->ladder_letter != 0u)
    {
        (void)den_ui_list_draw_ladder(frame, albums->ladder_letter);
    }
    return DEN_OK;
}
