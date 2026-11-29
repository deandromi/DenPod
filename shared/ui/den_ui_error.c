/* den_ui_error.c — DenPod Error screen (ER1, §3.7). */
#include "den_ui_error.h"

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

void den_ui_error_init(den_ui_error *err)
{
    if (err == NULL)
    {
        return;
    }
    err->code_text = NULL;
    err->title = "Error";
    err->detail_text = NULL;
    err->hint_text = "Press Centre to retry or Menu to return";
    err->music_safe = 1u;
}

den_err den_ui_error_draw(den_ui_frame *frame, const den_ui_error *err)
{
    den_ui_rect full;

    if (frame == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (frame->fb == NULL)
    {
        return DEN_ERR_STATE;
    }
    if (err == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }

    full.x = 0u;
    full.y = 0u;
    full.w = DEN_FB_W;
    full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);

    den_ui_albums_draw_header(frame, "Error", err->code_text,
                              DEN_UI_ROOM_ERROR);

    (void)den_ui_room_draw_scaled(frame, 136u, 52u, 2u, DEN_UI_ROOM_ERROR);
    draw_centered(frame, DEN_UI_NAME, 142, err->title, DEN_UI_INK);

    if (err->music_safe != 0u)
    {
        draw_centered(frame, DEN_UI_META, 164, "Your music is safe",
                      DEN_UI_ACCENT);
    }
    else
    {
        draw_centered(frame, DEN_UI_META, 164, "Check volume before continuing",
                      DEN_UI_ACCENT);
    }

    draw_centered(frame, DEN_UI_META, 184, err->detail_text, DEN_UI_MUTED);
    draw_centered(frame, DEN_UI_META, 216, err->hint_text, DEN_UI_MUTED);

    return DEN_OK;
}
