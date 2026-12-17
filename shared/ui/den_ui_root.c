/* den_ui_root.c — the DenPod root screen, 4px-grid editorial layout. */
#include "den_ui_root.h"

#include "den_ui_battery.h"

#define ROOT_MARGIN 12u
#define ROOT_HEADER_Y 22u
#define ROOT_HEADER_RULE_Y 32u
#define ROOT_LIST_Y0 36u
#define ROOT_ROW_H 24u
#define ROOT_DIVIDER_X 156u
#define ROOT_RIGHT_X 172u
#define ROOT_RIGHT_END 308u
#define ROOT_PREVIEW_BAR_X 164u
#define ROOT_NP_RULE_Y 154u
#define ROOT_COVER_Y 168u
#define ROOT_NP_TEXT_X 236u
#define ROOT_NP_BAR_W 72u

static const char *const root_labels[DEN_UI_ROOT_COUNT] = {
    "Albums",
    "Artists",
    "Playlists",
    "Podcasts",
    "Audiobooks",
    "Sleep timer",
    "Extra's",
    "Settings"
};

static const char *const sleep_labels[DEN_UI_ROOT_SLEEP_COUNT] = {
    "Off",
    "10 minutes",
    "20 minutes",
    "30 minutes",
    "40 minutes",
    "50 minutes",
    "60 minutes",
    "70 minutes",
    "80 minutes",
    "90 minutes",
    "100 minutes",
    "110 minutes",
    "120 minutes",
    "End of album"
};

/* Keep the four-row window over the fourteen options from clipping the row the
 * person is pointing at. */
static void root_sleep_keep_visible(den_ui_root *root)
{
    uint8_t cursor = root->sleep_cursor;

    if (cursor >= (uint8_t)DEN_UI_ROOT_SLEEP_COUNT)
    {
        cursor = (uint8_t)(DEN_UI_ROOT_SLEEP_COUNT - 1u);
    }
    if (cursor < root->sleep_first)
    {
        root->sleep_first = cursor;
    }
    else if ((uint32_t)(cursor - root->sleep_first)
             >= DEN_UI_ROOT_SLEEP_VISIBLE)
    {
        root->sleep_first = (uint8_t)(cursor - DEN_UI_ROOT_SLEEP_VISIBLE + 1u);
    }
    if (root->sleep_first > (uint8_t)(DEN_UI_ROOT_SLEEP_COUNT
                                      - DEN_UI_ROOT_SLEEP_VISIBLE))
    {
        root->sleep_first = (uint8_t)(DEN_UI_ROOT_SLEEP_COUNT
                                      - DEN_UI_ROOT_SLEEP_VISIBLE);
    }
}

static void root_sleep_focus(den_ui_root *root, uint8_t option)
{
    root->sleep_cursor = option;
    if (option >= (uint8_t)DEN_UI_ROOT_SLEEP_VISIBLE)
    {
        root->sleep_first = (uint8_t)(option - DEN_UI_ROOT_SLEEP_VISIBLE + 1u);
    }
    else
    {
        root->sleep_first = 0u;
    }
    root_sleep_keep_visible(root);
}

static den_rgb565 rgb888_to_565(uint8_t r, uint8_t g, uint8_t b)
{
    return (den_rgb565)((((uint16_t)(r >> 3)) << 11) |
                        (((uint16_t)(g >> 2)) << 5) |
                        ((uint16_t)(b >> 3)));
}

static void draw_default_cover(den_ui_frame *frame, uint16_t x, uint16_t y)
{
    /* Minimalist slate-blue & ivory vinyl sleeve (56x56) when no art is loaded. */
    const den_rgb565 slate_bg = rgb888_to_565(0x1E, 0x2D, 0x3D);
    const den_rgb565 slate_in = rgb888_to_565(0x2E, 0x4A, 0x62);
    const den_rgb565 ivory = rgb888_to_565(0xE8, 0xDF, 0xCE);
    den_ui_rect r;
    uint16_t dy;
    uint16_t dx;

    if ((frame == NULL) || (frame->fb == NULL))
    {
        return;
    }
    den_ui_frame_fill_clipped_rgb(frame, x, y, DEN_UI_ROOT_COVER_SIZE,
                                  DEN_UI_ROOT_COVER_SIZE, slate_bg);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 7u),
                                  (uint16_t)(y + 8u), 42u, 29u, slate_in);

    /* Crisp 18px circle approximation at centre (28, 22) */
    for (dy = 0u; dy < 18u; dy++)
    {
        int32_t cy = (int32_t)dy - 9;
        for (dx = 0u; dx < 18u; dx++)
        {
            int32_t cx = (int32_t)dx - 9;
            int32_t d2 = (cx * cx) + (cy * cy);
            if ((d2 <= 81) && (d2 > 6))
            {
                den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 19u + dx),
                                              (uint16_t)(y + 13u + dy), 1u,
                                              1u, ivory);
            }
        }
    }

    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 7u),
                                  (uint16_t)(y + 42u), 26u, 2u, ivory);
    r.x = (uint16_t)(x + 7u);
    r.y = (uint16_t)(y + 46u);
    r.w = 17u;
    r.h = 2u;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
}

static void draw_cover_56(den_ui_frame *frame, uint16_t x, uint16_t y,
                          const den_rgb565 *cover)
{
    if (cover == NULL)
    {
        draw_default_cover(frame, x, y);
        return;
    }
    den_ui_frame_blit_clipped_rgb565(
        frame, (int32_t)x, (int32_t)y, (uint16_t)DEN_UI_ROOT_COVER_SIZE,
        (uint16_t)DEN_UI_ROOT_COVER_SIZE, cover,
        (uint16_t)DEN_UI_ROOT_COVER_SIZE);
}

void den_ui_root_init(den_ui_root *root)
{
    uint32_t i;
    uint32_t j;

    if (root == NULL)
    {
        return;
    }
    root->update_notice = NULL;
    root->preview_index = 0u;
    root->selected = 0u;
    root->focus = (uint8_t)DEN_UI_ROOT_FOCUS_NAV;
    root->sleep_active = (uint8_t)DEN_UI_SLEEP_OFF;
    root->sleep_cursor = (uint8_t)DEN_UI_SLEEP_OFF;
    root->sleep_first = 0u;
    root->room_override = DEN_UI_ROOM_QUIET;

    for (i = 0u; i < DEN_UI_ROOT_COUNT; i++)
    {
        root->previews[i].subtitle = NULL;
        for (j = 0u; j < DEN_UI_ROOT_PREVIEW_ROWS; j++)
        {
            root->previews[i].rows[j] = NULL;
            root->previews[i].counts[j] = NULL;
        }
    }
    root->now_playing.active = 0u;
    root->now_playing.playing = 0u;
    root->now_playing.progress_255 = 0u;
    root->now_playing.title = NULL;
    root->now_playing.artist = NULL;
    root->now_playing.elapsed = NULL;
    root->now_playing.duration = NULL;
    root->now_playing.cover_112 = NULL;
    root->now_playing.cover_56 = NULL;
}

void den_ui_root_move(den_ui_root *root, int32_t delta)
{
    int32_t next;
    int32_t limit;

    if (root == NULL)
    {
        return;
    }
    if (root->focus == (uint8_t)DEN_UI_ROOT_FOCUS_PREVIEW)
    {
        limit = (int32_t)DEN_UI_ROOT_SLEEP_COUNT - 1;
        next = (int32_t)root->sleep_cursor + delta;
        if (next < 0)
        {
            next = 0;
        }
        else if (next > limit)
        {
            next = limit;
        }
        root->sleep_cursor = (uint8_t)next;
        root_sleep_keep_visible(root);
        return;
    }

    limit = (int32_t)DEN_UI_ROOT_COUNT - 1;
    next = (int32_t)root->selected + delta;
    if (next < 0)
    {
        next = 0;
    }
    else if (next > limit)
    {
        next = limit;
    }
    if (root->selected != (uint8_t)next)
        root->preview_index = 0u;
    root->selected = (uint8_t)next;
}

den_ui_root_action den_ui_root_press_center(den_ui_root *root,
                                            den_ui_root_item *out_item)
{
    if (root == NULL)
    {
        return DEN_UI_ROOT_ACT_NONE;
    }
    if (root->focus == (uint8_t)DEN_UI_ROOT_FOCUS_PREVIEW)
    {
        root->sleep_active = root->sleep_cursor;
        root->focus = (uint8_t)DEN_UI_ROOT_FOCUS_NAV;
        return DEN_UI_ROOT_ACT_SLEEP_SET;
    }
    if (root->selected == (uint8_t)DEN_UI_ROOT_SLEEP)
    {
        uint8_t active = (root->sleep_active < (uint8_t)DEN_UI_ROOT_SLEEP_COUNT)
                             ? root->sleep_active
                             : (uint8_t)DEN_UI_SLEEP_OFF;

        root_sleep_focus(root, active);
        root->focus = (uint8_t)DEN_UI_ROOT_FOCUS_PREVIEW;
        return DEN_UI_ROOT_ACT_NONE;
    }
    if (out_item != NULL)
    {
        *out_item = (den_ui_root_item)root->selected;
    }
    return DEN_UI_ROOT_ACT_OPEN;
}

void den_ui_root_press_menu(den_ui_root *root)
{
    if (root == NULL)
    {
        return;
    }
    if (root->focus == (uint8_t)DEN_UI_ROOT_FOCUS_PREVIEW)
    {
        root->focus = (uint8_t)DEN_UI_ROOT_FOCUS_NAV;
    }
}

void den_ui_root_set_sleep(den_ui_root *root, den_ui_root_sleep opt)
{
    if ((root == NULL) || ((uint32_t)opt >= DEN_UI_ROOT_SLEEP_COUNT))
    {
        return;
    }
    root->sleep_active = (uint8_t)opt;
    root_sleep_focus(root, (uint8_t)opt);
}

const char *den_ui_root_item_label(den_ui_root_item item)
{
    if ((uint32_t)item >= DEN_UI_ROOT_COUNT)
    {
        return NULL;
    }
    return root_labels[item];
}

const char *den_ui_root_sleep_label(den_ui_root_sleep opt)
{
    if ((uint32_t)opt >= DEN_UI_ROOT_SLEEP_COUNT)
    {
        return NULL;
    }
    return sleep_labels[opt];
}

static void draw_sleep_preview(den_ui_frame *frame, const den_ui_root *root)
{
    uint32_t row;
    const char *sub;
    uint16_t y0 = 92u;
    uint16_t step = 18u;
    uint8_t in_preview = (root->focus == (uint8_t)DEN_UI_ROOT_FOCUS_PREVIEW);
    uint8_t active = (root->sleep_active < (uint8_t)DEN_UI_ROOT_SLEEP_COUNT)
                         ? root->sleep_active
                         : (uint8_t)DEN_UI_SLEEP_OFF;
    uint8_t first;

    (void)den_ui_type_draw(frame, DEN_UI_NAME, ROOT_RIGHT_X, 56u,
                           "Sleep timer", DEN_UI_INK);
    if (frame->motion.moon)
    {
        int visible = frame->motion.moon;
        for (int j=-7;j<=7;++j)
            for (int i=-7;i<=7;++i)
                if (i*i+j*j<=49 && (i-4)*(i-4)+(j+3)*(j+3)>36 && j < visible-8)
                    (void)den_ui_fill(frame,(den_ui_rect){(uint16_t)(294+i),(uint16_t)(48+j),1,1},DEN_UI_ACCENT);
        (void)den_ui_fill(frame,(den_ui_rect){283,56,22,3},DEN_UI_HAIRLINE_ROLE);
        (void)den_ui_fill(frame,(den_ui_rect){289,53,9,3},DEN_UI_HAIRLINE_ROLE);
    }
    sub = root->previews[DEN_UI_ROOT_SLEEP].subtitle;
    if (sub == NULL)
    {
        sub = sleep_labels[active];
    }
    (void)den_ui_type_draw(frame, DEN_UI_META, ROOT_RIGHT_X, 71u, sub,
                           DEN_UI_MUTED);

    /* Four rows stay inside the preview band above Now Playing's rule; the
     * window follows the cursor while choosing and the active row otherwise. */
    if (in_preview != 0u)
    {
        uint8_t cursor = (root->sleep_cursor < (uint8_t)DEN_UI_ROOT_SLEEP_COUNT)
                             ? root->sleep_cursor
                             : active;
        first = root->sleep_first;
        if (cursor < first)
        {
            first = cursor;
        }
        else if ((uint32_t)(cursor - first) >= DEN_UI_ROOT_SLEEP_VISIBLE)
        {
            first = (uint8_t)(cursor - DEN_UI_ROOT_SLEEP_VISIBLE + 1u);
        }
    }
    else
    {
        first = (active >= (uint8_t)DEN_UI_ROOT_SLEEP_VISIBLE)
                    ? (uint8_t)(active - DEN_UI_ROOT_SLEEP_VISIBLE + 1u)
                    : 0u;
    }
    if (first > (uint8_t)(DEN_UI_ROOT_SLEEP_COUNT - DEN_UI_ROOT_SLEEP_VISIBLE))
    {
        first = (uint8_t)(DEN_UI_ROOT_SLEEP_COUNT - DEN_UI_ROOT_SLEEP_VISIBLE);
    }

    for (row = 0u; row < DEN_UI_ROOT_SLEEP_VISIBLE; row++)
    {
        uint32_t i = (uint32_t)first + row;
        uint16_t y = (uint16_t)(y0 + (row * step));
        uint8_t is_cursor;
        uint8_t is_active;
        den_ui_role role;

        if (i >= DEN_UI_ROOT_SLEEP_COUNT)
        {
            break;
        }
        is_cursor = in_preview && (root->sleep_cursor == (uint8_t)i);
        is_active = (root->sleep_active == (uint8_t)i);
        role = is_cursor ? DEN_UI_ACCENT : DEN_UI_INK;

        if (is_cursor)
        {
            den_ui_rect bar;
            bar.x = ROOT_PREVIEW_BAR_X;
            bar.y = (uint16_t)(y - 10u);
            bar.w = 3u;
            bar.h = 12u;
            (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
        }
        (void)den_ui_type_draw(frame, DEN_UI_BODY, ROOT_RIGHT_X, (int16_t)y,
                               sleep_labels[i], role);
        if (is_active)
        {
            const char *tag = "active";
            uint32_t w = den_ui_type_width(DEN_UI_META, tag);
            (void)den_ui_type_draw(frame, DEN_UI_META,
                                   (uint16_t)(ROOT_RIGHT_END - w), (int16_t)y,
                                   tag, DEN_UI_MUTED);
        }
    }
}

static void draw_context_preview(den_ui_frame *frame, const den_ui_root *root)
{
    const den_ui_root_preview *pv = &root->previews[root->selected];
    const char *heading = root_labels[root->selected];
    uint32_t i;

    if (root->selected == (uint8_t)DEN_UI_ROOT_SLEEP)
    {
        draw_sleep_preview(frame, root);
        return;
    }

    (void)den_ui_type_draw(frame, DEN_UI_NAME, ROOT_RIGHT_X, 56u, heading,
                           DEN_UI_INK);
    if (pv->subtitle != NULL)
    {
        den_ui_type_draw_clipped(frame, DEN_UI_META, ROOT_RIGHT_X, 71,
                                 (uint16_t)(ROOT_RIGHT_END - ROOT_RIGHT_X),
                                 pv->subtitle, DEN_UI_MUTED);
    }

    for (i = 0u; i < DEN_UI_ROOT_PREVIEW_ROWS; i++)
    {
        uint16_t y = (uint16_t)(95u + (i * 19u));
        uint16_t avail = (uint16_t)(ROOT_RIGHT_END - ROOT_RIGHT_X);
        uint16_t count_w = 0u;
        uint16_t title_max;

        if (pv->rows[i] == NULL)
        {
            continue;
        }
        if (pv->counts[i] != NULL)
        {
            uint32_t cw = den_ui_type_width(DEN_UI_META, pv->counts[i]);
            if (cw < avail)
            {
                count_w = (uint16_t)cw;
                (void)den_ui_type_draw(frame, DEN_UI_META,
                                       (uint16_t)(ROOT_RIGHT_END - count_w),
                                       (int16_t)y, pv->counts[i], DEN_UI_MUTED);
                count_w = (uint16_t)(count_w + 6u);
            }
        }
        title_max = (avail > count_w) ? (uint16_t)(avail - count_w) : 0u;
        den_ui_type_draw_clipped(frame, DEN_UI_BODY, ROOT_RIGHT_X, (int16_t)y,
                                 title_max, pv->rows[i], DEN_UI_INK);
    }
}

static void draw_now_playing(den_ui_frame *frame,
                             const den_ui_root_now_playing *np)
{
    den_ui_rect bar;
    uint16_t fill_w;
    uint16_t text_w = (uint16_t)(ROOT_RIGHT_END - ROOT_NP_TEXT_X);

    (void)den_ui_hairline(frame, ROOT_RIGHT_X, ROOT_NP_RULE_Y,
                          (uint16_t)(ROOT_RIGHT_END - ROOT_RIGHT_X));
    if (!np->active)
    {
        (void)den_ui_type_draw(frame, DEN_UI_META, ROOT_RIGHT_X, 178, "Now playing", DEN_UI_MUTED);
        (void)den_ui_type_draw(frame, DEN_UI_NAME, ROOT_RIGHT_X, 204, "Nothing playing", DEN_UI_INK);
        if (frame->motion.phase >= 18u)
        {
            unsigned age=(frame->motion.sampled-frame->motion.pulse)%5120000u-2880000u;
            unsigned breath=den_ui_ease(age<1120000u ? age : 2240000u-age,1120000u);
            uint16_t top=(uint16_t)den_ui_between(167,164,breath);
            (void)den_ui_fill(frame,(den_ui_rect){275,top,15,22},DEN_UI_MUTED);
            (void)den_ui_fill(frame,(den_ui_rect){276,(uint16_t)(top+1),13,10},DEN_UI_GROUND);
            for (unsigned k=0;k<2;k++)
            {
                uint16_t x=(uint16_t)(278u+6u*k);
                (void)den_ui_fill(frame,(den_ui_rect){x,(uint16_t)(top+6),3,1},DEN_UI_INK);
                if (age<420000u || age>1880000u)
                    (void)den_ui_fill(frame,(den_ui_rect){(uint16_t)(x+1),(uint16_t)(top+4),1,2},DEN_UI_INK);
            }
            (void)den_ui_fill(frame,(den_ui_rect){280,(uint16_t)(top+14),5,5},DEN_UI_GROUND);
            (void)den_ui_fill(frame,(den_ui_rect){282,(uint16_t)(top+16),1,1},DEN_UI_MUTED);
            if (age>400000u && age<1880000u)
            {
                unsigned drift=den_ui_ease(age-400000u,1480000u);
                (void)den_ui_type_draw(frame,DEN_UI_META,(uint16_t)den_ui_between(292,301,drift),
                    (int16_t)den_ui_between(179,165,drift),"z",DEN_UI_MUTED);
                den_ui_fade(frame,(den_ui_rect){292,156,20,28},(drift*(256u-drift))>>6);
            }
            den_ui_fade(frame,(den_ui_rect){273,161,19,30},
                        den_ui_ease(age<1120000u ? age : 2240000u-age,300000u));
        }
        return;
    }
    if (np->cover_112)
    {
        uint16_t x, y;
        den_rgb565 line[56];
        for (y=0; y<56; ++y)
        {
            for (x=0; x<56; ++x) line[x]=np->cover_112[y*224u+x*2u];
            den_ui_frame_blit_clipped_rgb565(frame,ROOT_RIGHT_X,(int32_t)(ROOT_COVER_Y+y),56,1,line,56);
        }
    }
    else
        draw_cover_56(frame, ROOT_RIGHT_X, ROOT_COVER_Y, np->cover_56);
    (void)den_ui_type_draw(frame, DEN_UI_META, ROOT_NP_TEXT_X, 178,
                           np->playing ? "Playing" : "Paused", DEN_UI_ACCENT);
    den_ui_type_draw_clipped(frame, DEN_UI_BODY, ROOT_NP_TEXT_X, 196, text_w, np->title, DEN_UI_INK);
    den_ui_type_draw_clipped(frame, DEN_UI_META, ROOT_NP_TEXT_X, 211, text_w, np->artist, DEN_UI_MUTED);

    if (frame->motion.track_change)
        den_ui_fade(frame,(den_ui_rect){ROOT_RIGHT_X,163,140,58},
                    88u+((frame->motion.track_progress*168u)>>8));
    bar.x = ROOT_NP_TEXT_X;
    bar.y = 223u;
    bar.w = ROOT_NP_BAR_W;
    bar.h = 1u;
    (void)den_ui_fill(frame, bar, DEN_UI_HAIRLINE_ROLE);

    fill_w = np->progress_255 == 255u ? ROOT_NP_BAR_W : (uint16_t)((ROOT_NP_BAR_W * np->progress_255) >> 8);
    if (fill_w > ROOT_NP_BAR_W)
    {
        fill_w = ROOT_NP_BAR_W;
    }
    if (fill_w > 0u)
    {
        bar.w = fill_w;
        (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
    }

}

den_err den_ui_root_draw(den_ui_frame *frame, const den_ui_root *root)
{
    uint32_t i;
    den_ui_rect vline;
    den_ui_room_state room_state;
    uint8_t in_nav;

    if ((frame == NULL) || (frame->fb == NULL))
    {
        return DEN_ERR_STATE;
    }
    if ((root == NULL) || ((uint32_t)root->selected >= DEN_UI_ROOT_COUNT))
    {
        return DEN_ERR_ARGUMENT;
    }

    (void)den_ui_frame_clear(frame, DEN_UI_GROUND);

    /* Header: DenPod wordmark + isometric room + hairline at y=32 */
    if (frame->motion.boot)
    {
        den_ui_frame ink = *frame;
        unsigned t = den_ui_ease(frame->motion.sampled-frame->motion.boot_at,DEN_UI_COVER);
        unsigned right = ROOT_MARGIN + ((den_ui_type_width(DEN_UI_NAME,"DenPod")*t)>>8);
        if (right > ink.clip.x)
        {
            if (right < ink.clip.x+ink.clip.w) ink.clip.w = (uint16_t)(right-ink.clip.x);
            (void)den_ui_type_draw(&ink,DEN_UI_NAME,ROOT_MARGIN,ROOT_HEADER_Y,"DenPod",DEN_UI_MUTED);
        }
    }
    else (void)den_ui_type_draw(frame,DEN_UI_NAME,ROOT_MARGIN,ROOT_HEADER_Y,"DenPod",DEN_UI_MUTED);
    room_state = root->room_override;
    if ((room_state == DEN_UI_ROOM_QUIET) && (root->now_playing.playing != 0u))
    {
        room_state = DEN_UI_ROOM_PLAYING;
    }
    (void)den_ui_room_draw(frame, 284u, 4u, room_state);
    if (frame->battery_visible != 0u)
    {
        (void)den_ui_battery_draw(frame, frame->battery_percent_255,
                                  frame->battery_charging);
    }
    (void)den_ui_hairline(frame, ROOT_MARGIN, ROOT_HEADER_RULE_Y,
                          DEN_UI_COLUMN);

    /* Left navigation: §4.1's eight rows draw whole at the settled 24 px
     * height (36 + 8*24 = 228 of 240). Games holds the row Recently added
     * held (§4.1, as amended 2026-12-11), so no windowing is needed. */
    in_nav = (root->focus == (uint8_t)DEN_UI_ROOT_FOCUS_NAV);
    {
        for (i = 0u; i < DEN_UI_ROOT_COUNT; i++)
        {
            uint16_t row_y =
                (uint16_t)(ROOT_LIST_Y0 + (i * ROOT_ROW_H));
            row_y = (uint16_t)(row_y+den_ui_row_offset(&frame->motion));
            uint16_t baseline = (uint16_t)(row_y + 17u);
            uint8_t is_sel = (root->selected == (uint8_t)i);
            den_ui_role title_role = DEN_UI_INK;

            if (is_sel != 0u)
            {
                den_ui_rect bar;

                bar.x = 0u;
                bar.y = (uint16_t)(row_y + 5 + frame->motion.marker);
                bar.w = 3u;
                bar.h = ROOT_ROW_H-10u;
                if (frame->motion.wheel)
                {
                    unsigned t=den_ui_ease(frame->motion.sampled-frame->motion.wheel_at,DEN_UI_SELECT);
                    unsigned stretch=(t*(256u-t)*(3u+frame->motion.force))>>14;
                    bar.h=(uint16_t)(bar.h+stretch);
                    if (frame->motion.origin>0) bar.y=(uint16_t)(bar.y-stretch);
                }
                (void)den_ui_fill(frame, bar,
                                  in_nav ? DEN_UI_ACCENT : DEN_UI_MUTED);
                title_role = in_nav ? DEN_UI_ACCENT : DEN_UI_INK;
            }
            (void)den_ui_type_draw(frame, DEN_UI_NAME, ROOT_MARGIN,
                                   (int16_t)baseline, root_labels[i],
                                   title_role);
        }
    }

    /* Vertical divider */
    vline.x = ROOT_DIVIDER_X;
    vline.y = 44u;
    vline.w = 1u;
    vline.h = 184u;
    (void)den_ui_fill(frame, vline, DEN_UI_HAIRLINE_ROLE);

    /* Right column: context + Now Playing */
    if (root->update_notice != NULL)
    {
        (void)den_ui_type_draw(frame, DEN_UI_NAME, ROOT_RIGHT_X, 60,
                               "Update complete", DEN_UI_INK);
        (void)den_ui_type_draw(frame, DEN_UI_INFO, ROOT_RIGHT_X, 84,
                               root->update_notice, DEN_UI_MUTED);
    }
    else
    {
        draw_context_preview(frame, root);
    }
    draw_now_playing(frame, &root->now_playing);

    return DEN_OK;
}
