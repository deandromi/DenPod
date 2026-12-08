/* den_ui_album_info.c — DenPod Album Info screen (B2). */
#include "den_ui_album_info.h"

#define INFO_MARGIN 12u
#define INFO_RIGHT_END 308u
#define INFO_COVER_X 12u
#define INFO_COVER_Y 42u
#define INFO_TEXT_X 92u
#define INFO_TEXT_MAX_W (INFO_RIGHT_END - INFO_TEXT_X)
#define INFO_RULE_Y 120u
#define INFO_LIST_Y0 128u
#define INFO_ROW_H 26u
#define INFO_TRACK_NUM_X 12u
#define INFO_TRACK_TITLE_X 28u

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
    if ((info == NULL) || (info->track_count == 0u))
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
    den_ui_albums_draw_cover_68(frame, INFO_COVER_X, INFO_COVER_Y,
                                info->meta.cover_68, info->meta.cover_kind);

    draw_clipped_text(frame, DEN_UI_NAME, INFO_TEXT_X, 62u, INFO_TEXT_MAX_W,
                      info->meta.title, DEN_UI_INK);
    draw_clipped_text(frame, DEN_UI_META, INFO_TEXT_X, 80u, INFO_TEXT_MAX_W,
                      info->meta.artist, DEN_UI_INK);
    draw_clipped_text(frame, DEN_UI_META, INFO_TEXT_X, 96u, INFO_TEXT_MAX_W,
                      info->meta.line1, DEN_UI_MUTED);
    draw_clipped_text(frame, DEN_UI_META, INFO_TEXT_X, 109u, INFO_TEXT_MAX_W,
                      info->meta.line2, DEN_UI_MUTED);

    (void)den_ui_hairline(frame, INFO_MARGIN, INFO_RULE_Y, DEN_UI_COLUMN);

    /* Full-width tracklist */
    for (row = 0u; row < DEN_UI_ALBUM_INFO_ROWS; row++)
    {
        uint32_t idx = info->first + row;
        uint16_t row_y;
        uint16_t baseline;
        const den_ui_album_track *tr;
        uint8_t is_sel;
        uint16_t dur_w = 0u;
        uint16_t title_max;

        if (idx >= info->track_count)
        {
            break;
        }
        row_y = (uint16_t)(INFO_LIST_Y0 + (row * INFO_ROW_H));
        baseline = (uint16_t)(row_y + 17u);
        tr = &info->tracks[idx];
        is_sel = (idx == info->selected);

        if (is_sel)
        {
            den_ui_rect bar;
            bar.x = 0u;
            bar.y = (uint16_t)(row_y + 3u);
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
            if (dw < (INFO_RIGHT_END - INFO_TRACK_TITLE_X))
            {
                dur_w = (uint16_t)dw;
                (void)den_ui_type_draw(frame, DEN_UI_META,
                                       (uint16_t)(INFO_RIGHT_END - dur_w),
                                       (int16_t)baseline, tr->duration,
                                       DEN_UI_MUTED);
                dur_w = (uint16_t)(dur_w + 8u);
            }
        }
        title_max = (uint16_t)((INFO_RIGHT_END - INFO_TRACK_TITLE_X) - dur_w);
        draw_clipped_text(frame, DEN_UI_NAME, INFO_TRACK_TITLE_X, baseline,
                          title_max, tr->title,
                          is_sel ? DEN_UI_ACCENT : DEN_UI_INK);
    }

    return DEN_OK;
}
