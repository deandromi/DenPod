/* den_ui_charging.c — DenPod Charging screen (CH1, §3.6). */
#include "den_ui_charging.h"

#define CH_MARGIN 12u
#define CH_BAR_W 104u
#define CH_BAR_X 108u
#define CH_BAR_Y 154u
#define CH_DIVIDER_Y 188u

void den_ui_charging_init(den_ui_charging *charging)
{
    if (charging == NULL)
    {
        return;
    }
    charging->percent_255 = 0u;
    charging->percent_text = "0%";
    charging->status_text = "Charging";
    charging->track_title = NULL;
    charging->track_artist = NULL;
    charging->playback_state = NULL;
    charging->room_state = DEN_UI_ROOM_QUIET;
}

den_err den_ui_charging_draw(den_ui_frame *frame,
                             const den_ui_charging *charging)
{
    den_ui_rect full;
    den_ui_rect bar;
    den_ui_rect rule;

    if (frame == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (frame->fb == NULL)
    {
        return DEN_ERR_STATE;
    }
    if (charging == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }

    full.x = 0u;
    full.y = 0u;
    full.w = DEN_FB_W;
    full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);

    den_ui_albums_draw_header(frame, "Charging", charging->percent_text,
                              charging->room_state);

    (void)den_ui_room_draw_scaled(frame, 136u, 52u, 2u, charging->room_state);
    den_ui_type_draw_centered(frame, DEN_UI_DISPLAY, 134, charging->percent_text,
                              DEN_UI_INK);

    bar.x = CH_BAR_X;
    bar.y = CH_BAR_Y;
    bar.w = CH_BAR_W;
    bar.h = 3u;
    (void)den_ui_fill(frame, bar, DEN_UI_HAIRLINE_ROLE);
    if (charging->percent_255 > 0u)
    {
        uint16_t fw = (charging->percent_255 == 255u)
                          ? CH_BAR_W
                          : (uint16_t)(((uint32_t)CH_BAR_W *
                                        (uint32_t)charging->percent_255) >>
                                       8);
        if (frame->battery_charging && frame->motion.ready && fw < CH_BAR_W)
        {
            unsigned t=frame->motion.sweep;
            unsigned sweep=((CH_BAR_W-fw)*t)>>8;
            den_ui_rect pulse={(uint16_t)((unsigned)bar.x+fw+sweep),bar.y,1,bar.h};
            for (unsigned j=0;j<9 && j<=sweep && sweep<CH_BAR_W-fw;j++)
            {
                pulse.x=(uint16_t)((unsigned)bar.x+fw+sweep-j);
                (void)den_ui_fill(frame,pulse,DEN_UI_ACCENT);
                den_ui_fade(frame,pulse,(((t*(256u-t))>>6)*(10u-j))>>4);
            }
        }
        bar.w = (fw > 0u) ? fw : 1u;
        (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
    }

    den_ui_type_draw_centered(frame, DEN_UI_META, 172, charging->status_text,
                              DEN_UI_MUTED);

    if (charging->track_title != NULL)
    {
        rule.x = CH_MARGIN;
        rule.y = CH_DIVIDER_Y;
        rule.w = (uint16_t)(DEN_FB_W - 2u * CH_MARGIN);
        rule.h = 1u;
        (void)den_ui_fill(frame, rule, DEN_UI_HAIRLINE_ROLE);

        (void)den_ui_type_draw(frame, DEN_UI_BODY, CH_MARGIN, 211,
                               charging->track_title, DEN_UI_INK);
        if (charging->track_artist != NULL)
        {
            (void)den_ui_type_draw(frame, DEN_UI_META, CH_MARGIN, 224,
                                   charging->track_artist, DEN_UI_MUTED);
        }
        if (charging->playback_state != NULL)
        {
            uint32_t sw = den_ui_type_width(DEN_UI_META,
                                            charging->playback_state);
            uint16_t sx = (sw < (DEN_FB_W - 24u))
                              ? (uint16_t)(DEN_FB_W - CH_MARGIN - sw)
                              : 240u;
            (void)den_ui_type_draw(frame, DEN_UI_META, sx, 218,
                                   charging->playback_state, DEN_UI_ACCENT);
        }
    }

    return DEN_OK;
}
