/* den_ui_albums.c — DenPod Albums 3x2 cover grid screen (A2). */
#include "den_ui_albums.h"
#include "den_ui_art.h"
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
#define TITLE_START_US 1200000u
#define TITLE_PIXEL_US 50000u
#define TITLE_END_US 1000000u
#define ALBUMS_RING_PAD 2u
#define ALBUMS_AZ_LINE_X 286u
#define ALBUMS_AZ_TEXT_X 298u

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
    const den_ui_art_colours *colours;
    den_ui_rect bar;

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

    colours = den_ui_art_cover(DEN_UI_ART_ALBUM_COVERS, kind);

    den_ui_frame_fill_clipped_rgb(frame, x, y, DEN_UI_ALBUMS_COVER_SIZE,
                                  DEN_UI_ALBUMS_COVER_SIZE, colours->bg);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 8u),
                                  (uint16_t)(y + 10u), 52u, 35u, colours->mid);

    den_ui_art_disc(frame, (int32_t)x + 34, (int32_t)y + 27,
                     11, 9, 11, colours->fg);

    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 8u),
                                  (uint16_t)(y + 50u), 31u, 2u, colours->fg);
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
    static const uint8_t anchors[8] = {
        (uint8_t)'A', (uint8_t)'D', (uint8_t)'G', (uint8_t)'K',
        (uint8_t)'M', (uint8_t)'R', (uint8_t)'T', (uint8_t)'Z'
    };
    uint8_t c;
    uint32_t i;
    uint8_t best = (uint8_t)'A';

    if ((label == NULL) || (label[0] == '\0'))
    {
        return 'A';
    }
    /* The first byte is an unsigned value on every host. In particular, a
     * UTF-8 leading byte must not become negative on a signed-char host and
     * select a different rail bucket from the device. */
    c = (uint8_t)label[0];
    if ((c >= (uint8_t)'a') && (c <= (uint8_t)'z'))
    {
        c = (uint8_t)(c - ((uint8_t)'a' - (uint8_t)'A'));
    }
    for (i = 0u; i < 8u; i++)
    {
        if (c >= anchors[i])
        {
            best = anchors[i];
        }
    }
    return (char)best;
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

void den_ui_albums_invalidate_titles(den_ui_albums *albums)
{
    for (uint32_t i = 0u; i < DEN_UI_ALBUMS_PAGE; ++i)
        albums->titles[i].text = NULL;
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
    albums->marquee_title = NULL;
    den_ui_albums_invalidate_titles(albums);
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
    den_ui_tile_outline(frame,x,y,DEN_UI_ALBUMS_COVER_SIZE);
}

static den_ui_album_title *album_title_measure(den_ui_albums *albums,
                                                uint32_t index, const char *text)
{
    if (text == NULL)
        return NULL;
    den_ui_album_title *title = &albums->titles[index % DEN_UI_ALBUMS_PAGE];
    if (title->text == text)
        return title;
    title->text = text;
    title->width = den_ui_type_ink(DEN_UI_BODY, text, &title->bearing);
    if (title->width > TITLE_WIDTH)
    {
        char *short_title = title->abbreviated;
        size_t n = den_ui_type_fit(DEN_UI_BODY, text,
                                   TITLE_WIDTH - den_ui_type_width(DEN_UI_BODY, "..."));
        if (n > sizeof title->abbreviated - 4u)
        {
            n = sizeof title->abbreviated - 4u;
            while (n && ((uint8_t)text[n] & 192u) == 128u)
                --n;
        }
        while (n && text[n - 1u] == ' ')
            --n;
        for (size_t i = 0u; i < n; ++i)
            short_title[i] = text[i];
        short_title[n++] = '.';
        short_title[n++] = '.';
        short_title[n++] = '.';
        short_title[n] = '\0';
        title->short_width = den_ui_type_ink(DEN_UI_BODY, short_title,
                                              &title->short_bearing);
    }
    return title;
}

int den_ui_albums_tick(den_ui_albums *albums, uint32_t elapsed_us)
{
    if (albums == NULL || albums->selected >= albums->count)
        return 0;
    if (albums->ladder_letter != 0u)
    {
        albums->hover_us = albums->title_step = albums->title_wait_us = 0u;
        return 0;
    }
    const den_ui_album_item *item = albums_item_at(albums, albums->selected);
    const char *text = item != NULL ? item->title : NULL;
    if (text != albums->marquee_title)
    {
        albums->marquee_title = text;
        albums->hover_us = albums->title_step = albums->title_wait_us = 0u;
    }
    uint32_t old_hover = albums->hover_us;
    uint32_t left = TITLE_START_US + DEN_UI_SELECT - old_hover;
    albums->hover_us += elapsed_us < left ? elapsed_us : left;
    int lifting = albums->hover_us > TITLE_START_US && albums->hover_us != old_hover;
    if (albums->hover_us < TITLE_START_US)
    {
        albums->title_wait_us = albums->hover_us;
        return lifting;
    }
    const den_ui_album_title *title = album_title_measure(albums, albums->selected, text);
    if (title == NULL || title->width <= TITLE_WIDTH)
        return lifting;

    uint32_t old_step = albums->title_step;
    uint32_t last_step = title->width - TITLE_WIDTH + 1u;
    uint32_t step = old_step;
    uint32_t wait = albums->title_wait_us;
    if (step > last_step)
        step = wait = 0u;
    for (;;)
    {
        uint32_t delay = step == 0u ? TITLE_START_US :
                         step == last_step ? TITLE_END_US : TITLE_PIXEL_US;
        uint32_t until = delay - wait;
        if (elapsed_us < until)
        {
            wait += elapsed_us;
            break;
        }
        elapsed_us -= until;
        wait = 0u;
        if (step == last_step)
            step = 0u;
        else
        {
            ++step;
            uint32_t pixels = elapsed_us / TITLE_PIXEL_US;
            if (pixels > last_step - step)
                pixels = last_step - step;
            step += pixels;
            elapsed_us -= pixels * TITLE_PIXEL_US;
        }
    }
    albums->title_step = step;
    albums->title_wait_us = wait;
    return lifting || step != old_step;
}

static void album_title(den_ui_frame *frame, uint16_t x, uint16_t y,
                        const den_ui_album_title *metrics, uint32_t step, den_ui_role role)
{
    if (metrics == NULL)
        return;
    const char *title = metrics->text;
    uint32_t width = metrics->width;
    int32_t bearing = metrics->bearing;
    if (width > TITLE_WIDTH && step == 0u)
    {
        title = metrics->abbreviated;
        width = metrics->short_width;
        bearing = metrics->short_bearing;
    }
    int32_t pen = (int32_t)x - bearing;
    if (width <= TITLE_WIDTH)
        pen += (int32_t)((TITLE_WIDTH-width)>>1);
    else if (step != 0u)
        pen -= (int32_t)(step - 1u);
    /* Intersect the horizontal title slot with the caller's dirty viewport. */
    den_ui_rect clip = frame->clip;
    uint16_t left = x > clip.x ? x : clip.x;
    uint16_t right = (uint16_t)(x + TITLE_WIDTH);
    if (right > clip.x + clip.w)
        right = (uint16_t)(clip.x + clip.w);
    if (right <= left)
        return;
    den_ui_frame_set_clip(frame,left,clip.y,(uint16_t)(right-left),clip.h);
    (void)den_ui_type_draw_offset(frame,DEN_UI_BODY,pen,(int16_t)(y+85u),title,role);
    den_ui_frame_set_clip(frame,clip.x,clip.y,clip.w,clip.h);
}

den_err den_ui_albums_draw(den_ui_frame *frame, den_ui_albums *albums)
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
        cy = (uint16_t)(cy+den_ui_row_offset(&frame->motion)+den_ui_arrival_y(&frame->motion,row*3u));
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
                if (is_sel && albums->hover_us > TITLE_START_US)
                {
                    unsigned t = den_ui_ease(albums->hover_us-TITLE_START_US,DEN_UI_SELECT);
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

            album_title(frame, cx, cy, album_title_measure(albums, idx, item->title),
                        is_sel ? albums->title_step : 0u,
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
