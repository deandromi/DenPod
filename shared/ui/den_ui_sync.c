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
        unsigned phase = frame->motion.rhythm;
        unsigned t = den_ui_ease(phase>24u ? phase-24u : 0u,200u);
        unsigned scale = den_ui_ease(phase<128u ? phase : 256u-phase,48u);
        int x = den_ui_between(96,224,t);
        int y = den_ui_between(85,77,t)-(int)((t*(256u-t))>>10);
        /* Laptop with a three-row library. */
        (void)den_ui_fill(frame,(den_ui_rect){64,61,64,43},DEN_UI_INK);
        (void)den_ui_fill(frame,(den_ui_rect){66,63,60,39},DEN_UI_GROUND);
        (void)den_ui_fill(frame,(den_ui_rect){58,105,76,2},DEN_UI_INK);
        (void)den_ui_fill(frame,(den_ui_rect){62,107,68,1},DEN_UI_MUTED);
        for (unsigned j=0;j<3;j++)
        {
            uint16_t top=(uint16_t)(69u+j*10u);
            (void)den_ui_fill(frame,(den_ui_rect){72,top,7,7},j?DEN_UI_HAIRLINE_ROLE:DEN_UI_ACCENT);
            (void)den_ui_fill(frame,(den_ui_rect){83,(uint16_t)(top+1),(uint16_t)(36u-j*5u),2},DEN_UI_MUTED);
            (void)den_ui_fill(frame,(den_ui_rect){83,(uint16_t)(top+5),19,1},DEN_UI_HAIRLINE_ROLE);
        }
        /* Player and click wheel. */
        (void)den_ui_fill(frame,(den_ui_rect){207,58,34,55},DEN_UI_INK);
        (void)den_ui_fill(frame,(den_ui_rect){209,60,30,51},DEN_UI_GROUND);
        (void)den_ui_fill(frame,(den_ui_rect){211,62,26,20},DEN_UI_HAIRLINE_ROLE);
        for (int dy=-11;dy<=11;dy++) for (int dx=-11;dx<=11;dx++)
        {
            int d=dx*dx+dy*dy;
            if (d>=18 && d<=119)
                (void)den_ui_fill(frame,(den_ui_rect){(uint16_t)(224+dx),(uint16_t)(97+dy),1,1},DEN_UI_INK);
        }
        int half=den_ui_between(1,11,scale);
        den_ui_rect art={(uint16_t)(x-half),(uint16_t)(y-half),(uint16_t)(2*half),(uint16_t)(2*half)};
        (void)den_ui_fill(frame,art,DEN_UI_ACCENT);
        for (int dy=-6;dy<=6;dy++) for (int dx=-6;dx<=6;dx++)
        {
            int d=dx*dx+dy*dy;
            if (d>2 && d<=36 && d<half*half)
                (void)den_ui_fill(frame,(den_ui_rect){(uint16_t)(x+dx),(uint16_t)(y+dy),1,1},DEN_UI_GROUND);
        }
        if (phase>24u && phase<224u)
        {
            int width=den_ui_between(14,4,(t*(256u-t))>>6);
            (void)den_ui_fill(frame,(den_ui_rect){(uint16_t)(x-width/2),114,(uint16_t)width,1},DEN_UI_HAIRLINE_ROLE);
        }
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
