/* den_ui_playlist_detail.c — DenPod Playlist Detail screen (PD1). */
#include "den_ui_playlist_detail.h"

#define PD_MARGIN 12u
#define PD_TILE_Y 42u
#define PD_INFO_X 92u
#define PD_INFO_MAX_W 216u
#define PD_DIVIDER_Y 120u
#define PD_LIST_Y0 126u
#define PD_ROW_STEP 27u
#define PD_NUM_X 12u
#define PD_TITLE_X 40u

/* Windowed lookup: tracks[k] holds logical index (tracks_base + k). A
 * logical index outside [tracks_base, tracks_base + tracks_window) has no
 * entry here; tracks_window == 0 with tracks_base == 0 is the legacy full
 * array, so tracks_at(idx) == &tracks[idx] in that case. */
static const den_ui_playlist_track *playlist_detail_track_at(
    const den_ui_playlist_detail *detail, uint32_t idx)
{
    uint32_t local;

    if ((detail == NULL) || (detail->tracks == NULL) ||
        (idx < detail->tracks_base))
    {
        return NULL;
    }
    local = idx - detail->tracks_base;
    if ((detail->tracks_window != 0u) && (local >= detail->tracks_window))
    {
        return NULL;
    }
    return &detail->tracks[local];
}

static void sync_first(den_ui_playlist_detail *detail)
{
    if (detail->track_count == 0u)
    {
        detail->first = 0u;
        return;
    }
    if (detail->selected < detail->first)
    {
        detail->first = detail->selected;
    }
    if ((detail->selected - detail->first) >= DEN_UI_PLAYLIST_DETAIL_ROWS)
    {
        detail->first = detail->selected - DEN_UI_PLAYLIST_DETAIL_ROWS + 1u;
    }
}

void den_ui_playlist_detail_init(den_ui_playlist_detail *detail,
                                 const den_ui_playlist_meta *meta,
                                 const den_ui_playlist_track *tracks,
                                 uint32_t track_count)
{
    uint32_t i;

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
        detail->meta.cover_68 = NULL;
        for (i = 0u; i < 4u; i++)
        {
            detail->meta.mosaic_kinds[i] = (uint8_t)i;
        }
    }
    detail->tracks = tracks;
    detail->track_count = track_count;
    detail->selected = 0u;
    detail->first = 0u;
    detail->count_text = NULL;
    detail->room_state = DEN_UI_ROOM_QUIET;
    detail->tracks_base = 0u;
    detail->tracks_window = 0u;
}

void den_ui_playlist_detail_move(den_ui_playlist_detail *detail, int32_t delta)
{
    int64_t next;

    if ((detail == NULL) || (detail->track_count == 0u))
    {
        return;
    }
    next = (int64_t)detail->selected + (int64_t)delta;
    if (next < 0)
    {
        next = 0;
    }
    else if ((uint64_t)next >= (uint64_t)detail->track_count)
    {
        next = (int64_t)(detail->track_count - 1u);
    }
    detail->selected = (uint32_t)next;
    sync_first(detail);
}

void den_ui_playlist_detail_select(den_ui_playlist_detail *detail,
                                   uint32_t index)
{
    if ((detail == NULL) || (detail->track_count == 0u))
    {
        return;
    }
    if (index >= detail->track_count)
    {
        index = detail->track_count - 1u;
    }
    detail->selected = index;
    sync_first(detail);
}

uint8_t den_ui_playlist_detail_press_center(
    const den_ui_playlist_detail *detail, uint32_t *out_track)
{
    if ((detail == NULL) || (detail->track_count == 0u) ||
        (detail->selected >= detail->track_count))
    {
        return 0u;
    }
    if (out_track != NULL)
    {
        *out_track = detail->selected;
    }
    return 1u;
}

den_err den_ui_playlist_detail_draw(den_ui_frame *frame,
                                    const den_ui_playlist_detail *detail)
{
    den_ui_rect full;
    den_ui_rect rule;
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
    if ((detail->track_count > 0u) && (detail->tracks == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    full.x = 0u;
    full.y = 0u;
    full.w = DEN_FB_W;
    full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);

    den_ui_albums_draw_header(frame, "Playlist", detail->count_text,
                              detail->room_state);

    den_ui_playlists_draw_mosaic_68(frame, PD_MARGIN, PD_TILE_Y,
                                    detail->meta.cover_68,
                                    detail->meta.mosaic_kinds);
    den_ui_type_draw_clipped(frame, DEN_UI_TRACK, PD_INFO_X, 64, PD_INFO_MAX_W,
                             detail->meta.title, DEN_UI_INK);
    den_ui_type_draw_clipped(frame, DEN_UI_INFO, PD_INFO_X, 84, PD_INFO_MAX_W,
                             detail->meta.line1, DEN_UI_MUTED);
    den_ui_type_draw_clipped(frame, DEN_UI_META, PD_INFO_X, 98, PD_INFO_MAX_W,
                             detail->meta.line2, DEN_UI_MUTED);

    rule.x = PD_MARGIN;
    rule.y = PD_DIVIDER_Y;
    rule.w = (uint16_t)(DEN_FB_W - 2u * PD_MARGIN);
    rule.h = 1u;
    (void)den_ui_fill(frame, rule, DEN_UI_HAIRLINE_ROLE);

    if (detail->track_count == 0u)
    {
        (void)den_ui_type_draw(frame, DEN_UI_META, PD_MARGIN,
                               (int16_t)(PD_LIST_Y0 + 14u), "No tracks",
                               DEN_UI_MUTED);
        return DEN_OK;
    }

    /* Render up to 5 rows so a partial 5th row acts as a scroll cue (§5.4). */
    for (row = 0u; row < (DEN_UI_PLAYLIST_DETAIL_ROWS + 1u); row++)
    {
        uint32_t idx = detail->first + row;
        uint16_t y = (uint16_t)(PD_LIST_Y0 + row * PD_ROW_STEP);
        y = (uint16_t)(y+den_ui_arrival_y(&frame->motion,row));
        const den_ui_playlist_track *tr;
        uint32_t meta_w = 0u;
        uint16_t title_max_w;
        den_ui_role title_role;

        if (idx >= detail->track_count)
        {
            break;
        }
        tr = playlist_detail_track_at(detail, idx);
        if (tr == NULL)
        {
            continue;
        }
        title_role = (idx == detail->selected) ? DEN_UI_ACCENT : DEN_UI_INK;

        if (idx == detail->selected)
        {
            den_ui_rect bar;

            bar.x = 0u;
            bar.y = (uint16_t)(y + 2 + frame->motion.dy);
            bar.w = 3u;
            bar.h = 20u;
            (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
        }

        if (tr->number != NULL)
        {
            (void)den_ui_type_draw(frame, DEN_UI_META, PD_NUM_X,
                                   (int16_t)(y + 15u), tr->number,
                                   DEN_UI_MUTED);
        }

        if (tr->meta != NULL)
        {
            meta_w = den_ui_type_width(DEN_UI_META, tr->meta);
            if (meta_w < (DEN_FB_W - PD_TITLE_X - 24u))
            {
                uint16_t mx = (uint16_t)(DEN_FB_W - PD_MARGIN - meta_w);
                (void)den_ui_type_draw(frame, DEN_UI_META, mx,
                                       (int16_t)(y + 15u), tr->meta,
                                       DEN_UI_MUTED);
            }
        }

        title_max_w = ((meta_w > 0u) && (meta_w < (DEN_FB_W - PD_TITLE_X - 24u)))
                          ? (uint16_t)(DEN_FB_W - PD_MARGIN - meta_w -
                                       PD_TITLE_X - 8u)
                          : (uint16_t)(DEN_FB_W - PD_MARGIN - PD_TITLE_X);
        den_ui_type_draw_clipped(frame, DEN_UI_INFO, PD_TITLE_X,
                                 (int16_t)(y + 16u), title_max_w, tr->title,
                                 title_role);
    }

    return DEN_OK;
}
