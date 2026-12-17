/* den_ui_sync.c — DenPod Sync screen (SY1, §3.5). */
#include "den_ui_sync.h"

#define SY_BAR_X 56u
#define SY_BAR_Y 166u
#define SY_BAR_W 208u

void den_ui_sync_init(den_ui_sync *sync)
{
    if (sync == NULL)
    {
        return;
    }
    sync->progress_255 = 0u;
    sync->host_text = "Companion";
    sync->title = "Syncing library";
    sync->meta_text = NULL;
    sync->warning_text = "Do not disconnect";
}

den_err den_ui_sync_draw(den_ui_frame *frame, const den_ui_sync *sync)
{
    den_ui_rect full;
    den_ui_rect bar;

    if (frame == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (frame->fb == NULL)
    {
        return DEN_ERR_STATE;
    }
    if (sync == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }

    full.x = 0u;
    full.y = 0u;
    full.w = DEN_FB_W;
    full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);

    den_ui_albums_draw_header(frame, "Sync", sync->host_text,
                              DEN_UI_ROOM_SYNCING);

    if (frame->motion.ready && sync->progress_255 < 255u)
    {
        unsigned t = den_ui_ease(frame->motion.phase & 7u,7);
        uint16_t x = (uint16_t)den_ui_between(118,196,t);
        uint16_t y = (uint16_t)(77u-((t*(256u-t))>>10));
        (void)den_ui_fill(frame,(den_ui_rect){77,67,48,32},DEN_UI_INK);
        (void)den_ui_fill(frame,(den_ui_rect){79,69,44,28},DEN_UI_GROUND);
        (void)den_ui_fill(frame,(den_ui_rect){72,101,58,3},DEN_UI_INK);
        (void)den_ui_fill(frame,(den_ui_rect){198,61,32,49},DEN_UI_INK);
        (void)den_ui_fill(frame,(den_ui_rect){200,63,28,21},DEN_UI_GROUND);
        (void)den_ui_type_draw(frame,DEN_UI_NAME,205,101,"O",DEN_UI_GROUND);
        (void)den_ui_fill(frame,(den_ui_rect){x,y,18,18},DEN_UI_ACCENT);
        (void)den_ui_type_draw(frame,DEN_UI_META,(uint16_t)(x+5),(int16_t)(y+13),"o",DEN_UI_GROUND);
    }
    else (void)den_ui_room_draw_scaled(frame, 136u, 56u, 2u, DEN_UI_ROOM_SYNCING);
    den_ui_type_draw_centered(frame, DEN_UI_NAME, 146, sync->title, DEN_UI_INK);

    bar.x = SY_BAR_X;
    bar.y = SY_BAR_Y;
    bar.w = SY_BAR_W;
    bar.h = 3u;
    (void)den_ui_fill(frame, bar, DEN_UI_HAIRLINE_ROLE);
    if (sync->progress_255 > 0u)
    {
        uint16_t fw = (sync->progress_255 == 255u)
                          ? SY_BAR_W
                          : (uint16_t)(((uint32_t)SY_BAR_W *
                                        (uint32_t)sync->progress_255) >>
                                       8);
        bar.w = (fw > 0u) ? fw : 1u;
        (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
    }

    den_ui_type_draw_centered(frame, DEN_UI_META, 186, sync->meta_text,
                              DEN_UI_MUTED);
    den_ui_type_draw_centered(frame, DEN_UI_META, 204, sync->warning_text,
                              DEN_UI_MUTED);

    return DEN_OK;
}
