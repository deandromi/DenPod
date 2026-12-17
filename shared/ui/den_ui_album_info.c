/* den_ui_album_info.c — DenPod Album Info screen (B2). */
#include "den_ui_album_info.h"

#define INFO_MARGIN 12u
#define INFO_RIGHT_END 308u
#define INFO_COVER_X 12u
#define INFO_COVER_Y 42u
#define INFO_TEXT_X 92u
#define INFO_TEXT_MAX_W (INFO_RIGHT_END - INFO_TEXT_X)
#define INFO_RULE_Y 120u
#define INFO_LIST_Y0 126u
#define INFO_ROW_H 27u
#define INFO_TRACK_NUM_X 12u
#define INFO_TRACK_TITLE_X 40u

/* Windowed lookup: tracks[k] holds logical index (tracks_base + k). A
 * logical index outside [tracks_base, tracks_base + tracks_window) has no
 * entry here; tracks_window == 0 with tracks_base == 0 is the legacy full
 * array, so tracks_at(idx) == &tracks[idx] in that case. */
static const den_ui_album_track *album_info_track_at(
    const den_ui_album_info *info, uint32_t idx)
{
    uint32_t local;

    if ((info == NULL) || (info->tracks == NULL) ||
        (idx < info->tracks_base))
    {
        return NULL;
    }
    local = idx - info->tracks_base;
    if ((info->tracks_window != 0u) && (local >= info->tracks_window))
    {
        return NULL;
    }
    return &info->tracks[local];
}

static void sync_first(den_ui_album_info *info)
{
    if (info->track_count == 0u)
    {
        info->first = 0u;
        return;
    }
    if (info->selected < info->first)
    {
        info->first = info->selected;
    }
    if ((info->selected - info->first) >= DEN_UI_ALBUM_INFO_ROWS)
    {
        info->first = (info->selected - DEN_UI_ALBUM_INFO_ROWS) + 1u;
    }
}

void den_ui_album_info_init(den_ui_album_info *info,
                            const den_ui_album_meta *meta,
                            const den_ui_album_track *tracks,
                            uint32_t track_count)
{
    if (info == NULL)
    {
        return;
    }
    if (meta != NULL)
    {
        info->meta = *meta;
    }
    else
    {
        info->meta.title = NULL;
        info->meta.artist = NULL;
        info->meta.line1 = NULL;
        info->meta.line2 = NULL;
        info->meta.cover_68 = NULL;
        info->meta.cover_kind = 0u;
    }
    info->tracks = tracks;
    info->track_count = track_count;
    info->selected = 0u;
    info->first = 0u;
    info->room_state = DEN_UI_ROOM_QUIET;
    info->tracks_base = 0u;
    info->tracks_window = 0u;
}

void den_ui_album_info_select(den_ui_album_info *info, uint32_t index)
{
    if ((info == NULL) || (info->track_count == 0u))
    {
        return;
    }
    if (index >= info->track_count)
    {
        index = info->track_count - 1u;
    }
    info->selected = index;
    sync_first(info);
}

void den_ui_album_info_move(den_ui_album_info *info, int32_t delta)
{
    int64_t next;

    if ((info == NULL) || (info->track_count == 0u))
    {
        return;
    }
    next = (int64_t)info->selected + (int64_t)delta;
    if (next < 0)
    {
        next = 0;
    }
    if (next >= (int64_t)info->track_count)
    {
        next = (int64_t)info->track_count - 1;
    }
    info->selected = (uint32_t)next;
    sync_first(info);
}

uint8_t den_ui_album_info_press_center(const den_ui_album_info *info,
                                       uint32_t *out_track)
{
    if ((info == NULL) || (info->track_count == 0u)
        || (info->selected >= info->track_count))
    {
        return 0u;
    }
    if (out_track != NULL)
    {
        *out_track = info->selected;
    }
    return 1u;
}

den_err den_ui_album_info_draw(den_ui_frame *frame,
                               const den_ui_album_info *info)
{
    uint32_t row;

    if ((frame == NULL) || (frame->fb == NULL))
    {
        return DEN_ERR_STATE;
    }
    if (info == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((info->track_count > 0u) && (info->tracks == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    (void)den_ui_frame_clear(frame, DEN_UI_GROUND);
    den_ui_albums_draw_header(frame, "Album", NULL, info->room_state);

    /* Editorial album block */
    den_ui_type_draw_clipped(frame, DEN_UI_TRACK, INFO_TEXT_X, 64,
                             INFO_TEXT_MAX_W, info->meta.title, DEN_UI_INK);
    den_ui_type_draw_clipped(frame, DEN_UI_INFO, INFO_TEXT_X, 84,
                             INFO_TEXT_MAX_W, info->meta.artist, DEN_UI_INK);
    den_ui_type_draw_clipped(frame, DEN_UI_META, INFO_TEXT_X, 98,
                             INFO_TEXT_MAX_W, info->meta.line1, DEN_UI_MUTED);
    den_ui_type_draw_clipped(frame, DEN_UI_META, INFO_TEXT_X, 111,
                             INFO_TEXT_MAX_W, info->meta.line2, DEN_UI_MUTED);

    (void)den_ui_hairline(frame, INFO_MARGIN, INFO_RULE_Y, DEN_UI_COLUMN);

    /* Full-width tracklist */
    for (row = 0u; row < DEN_UI_ALBUM_INFO_ROWS; row++)
    {
        uint32_t idx = info->first + row;
        uint16_t row_y;
        uint16_t baseline;
        const den_ui_album_track *tr;
        uint8_t is_sel;
        const uint16_t avail = (uint16_t)(INFO_RIGHT_END - INFO_TRACK_TITLE_X);
        uint16_t dur_w = 0u;
        uint16_t title_max;

        if (idx >= info->track_count)
        {
            break;
        }
        row_y = (uint16_t)(INFO_LIST_Y0 + (row * INFO_ROW_H));
        row_y = (uint16_t)(row_y+den_ui_arrival_y(&frame->motion,row));
        baseline = (uint16_t)(row_y + 17u);
        tr = album_info_track_at(info, idx);
        if (tr == NULL)
        {
            continue;
        }
        is_sel = (idx == info->selected);

        if (is_sel)
        {
            den_ui_rect bar;
            bar.x = 0u;
            bar.y = (uint16_t)(row_y + 3 + frame->motion.dy);
            bar.w = 3u;
            bar.h = 18u;
            (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
        }

        if (tr->number != NULL)
        {
            (void)den_ui_type_draw(frame, DEN_UI_META, INFO_TRACK_NUM_X,
                                   (int16_t)baseline, tr->number, DEN_UI_MUTED);
        }
        if (tr->duration != NULL)
        {
            uint32_t dw = den_ui_type_width(DEN_UI_META, tr->duration);
            if (dw < avail)
            {
                dur_w = (uint16_t)dw;
                (void)den_ui_type_draw(frame, DEN_UI_META,
                                       (uint16_t)(INFO_RIGHT_END - dur_w),
                                       (int16_t)baseline, tr->duration,
                                       DEN_UI_MUTED);
                dur_w = (uint16_t)(dur_w + 8u);
            }
        }
        title_max = (avail > dur_w) ? (uint16_t)(avail - dur_w) : 0u;
        den_ui_type_draw_clipped(frame, DEN_UI_INFO, INFO_TRACK_TITLE_X,
                                 (int16_t)baseline, title_max, tr->title,
                                 is_sel ? DEN_UI_ACCENT : DEN_UI_INK);
    }

    uint16_t x=INFO_COVER_X, y=INFO_COVER_Y;
    if (frame->motion.cover_x)
    {
        unsigned t = frame->motion.progress;
        unsigned arc = (t*(256u-t))>>12;
        x = (uint16_t)den_ui_between(frame->motion.cover_x,INFO_COVER_X,t);
        y = (uint16_t)(den_ui_between(frame->motion.cover_y,INFO_COVER_Y,t)-(int)arc);
        den_ui_fade(frame,(den_ui_rect){0,0,260,32},den_ui_ease(t>128u?t-128u:0u,48u));
        den_ui_fade(frame,(den_ui_rect){0,33,320,84},den_ui_ease(t>213u?t-213u:0u,43u));
        den_ui_fade(frame,(den_ui_rect){0,117,320,123},den_ui_ease(t>134u?t-134u:0u,110u));
    }
    den_ui_albums_draw_cover_68(frame,x,y,info->meta.cover_68,info->meta.cover_kind);

    return DEN_OK;
}
