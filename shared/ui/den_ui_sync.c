/* den_ui_sync.c — DenPod Sync screen (SY1, §3.5). */
#include "den_ui_sync.h"

#define SY_BAR_X 56u
#define SY_BAR_Y 166u
#define SY_BAR_W 208u

static void draw_centered(den_ui_frame *frame, den_ui_style style, int16_t y,
                          const char *text, den_ui_role role)
{
    uint32_t w;
    uint16_t x;

    if (text == NULL)
    {
        return;
    }
    w = den_ui_type_width(style, text);
    x = (w < DEN_FB_W) ? (uint16_t)((DEN_FB_W - w) >> 1) : 12u;
    (void)den_ui_type_draw(frame, style, x, y, text, role);
}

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

    (void)den_ui_room_draw_scaled(frame, 136u, 56u, 2u, DEN_UI_ROOM_SYNCING);
    draw_centered(frame, DEN_UI_NAME, 146, sync->title, DEN_UI_INK);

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

    draw_centered(frame, DEN_UI_META, 186, sync->meta_text, DEN_UI_MUTED);
    draw_centered(frame, DEN_UI_META, 204, sync->warning_text, DEN_UI_MUTED);

    return DEN_OK;
}
