/* Five horizontal bands in the same order as the Companion. */
#include "den_ui_equalizer.h"
#define EQ_FOOTER_Y 224u

static int8_t clamp_db(int32_t v)
{
    if (v < DEN_UI_EQ_MIN_DB)
    {
        return DEN_UI_EQ_MIN_DB;
    }
    if (v > DEN_UI_EQ_MAX_DB)
    {
        return DEN_UI_EQ_MAX_DB;
    }
    return (int8_t)v;
}

void den_ui_equalizer_init(den_ui_equalizer *eq)
{
    uint32_t i;

    if (eq == NULL)
    {
        return;
    }
    for (i = 0u; i < DEN_UI_EQ_BANDS; i++)
    {
        eq->levels_db[i] = 0;
    }
    eq->selected_band = 0u;
    eq->preset_name = NULL;
    eq->footer_text = "Wheel adjusts band - Centre next";
    eq->room_state = DEN_UI_ROOM_QUIET;
}

void den_ui_equalizer_select_band(den_ui_equalizer *eq, uint8_t band)
{
    if (eq == NULL)
    {
        return;
    }
    if (band >= DEN_UI_EQ_BANDS)
    {
        band = DEN_UI_EQ_BANDS - 1u;
    }
    eq->selected_band = band;
}

void den_ui_equalizer_next_band(den_ui_equalizer *eq)
{
    if (eq == NULL)
    {
        return;
    }
    eq->selected_band = (uint8_t)(eq->selected_band + 1u);
    if (eq->selected_band >= DEN_UI_EQ_BANDS)
    {
        eq->selected_band = 0u;
    }
}

void den_ui_equalizer_adjust(den_ui_equalizer *eq, int8_t delta_db)
{
    uint8_t idx;

    if (eq == NULL)
    {
        return;
    }
    idx = (eq->selected_band < DEN_UI_EQ_BANDS) ? eq->selected_band : 0u;
    eq->levels_db[idx] = clamp_db((int32_t)eq->levels_db[idx] +
                                  (int32_t)delta_db);
}

den_err den_ui_equalizer_draw(den_ui_frame *frame, const den_ui_equalizer *eq)
{
    static const char *const labels[DEN_UI_EQ_BANDS] = {
        "60", "230", "910", "3.6k", "14k"
    };
    den_ui_rect full;
    uint32_t i;
    static const char *const gains[] = {
        "-12 dB", "-11 dB", "-10 dB", "-9 dB", "-8 dB", "-7 dB", "-6 dB", "-5 dB", "-4 dB", "-3 dB", "-2 dB", "-1 dB", "+0 dB", "+1 dB", "+2 dB", "+3 dB", "+4 dB", "+5 dB", "+6 dB", "+7 dB", "+8 dB", "+9 dB", "+10 dB", "+11 dB", "+12 dB"
    };

    if (frame == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (frame->fb == NULL)
    {
        return DEN_ERR_STATE;
    }
    if (eq == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }

    full.x = 0u;
    full.y = 0u;
    full.w = DEN_FB_W;
    full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);

    den_ui_albums_draw_header(frame, "Equalizer", eq->preset_name,
                              eq->room_state);

    for (i = 0; i < DEN_UI_EQ_BANDS; ++i)
    {
        unsigned offset = (unsigned)(clamp_db(eq->levels_db[i])+12);
        uint16_t y = (uint16_t)(58u+i*33u);
        uint16_t x = (uint16_t)(63u+8u*offset);
        den_ui_role tone = eq->selected_band == i ? DEN_UI_ACCENT : DEN_UI_MUTED;
        const char *gain = gains[offset];
        if (frame->motion.eq_change)
            x = (uint16_t)den_ui_between(159+8*frame->motion.from[i],x,frame->motion.progress);
        if (eq->selected_band == i)
            (void)den_ui_fill(frame,(den_ui_rect){0,(uint16_t)(y-9+frame->motion.dy),3,18},DEN_UI_ACCENT);
        (void)den_ui_type_draw(frame,DEN_UI_INFO,12,(int16_t)(y+5u),labels[i],tone);
        (void)den_ui_fill(frame,(den_ui_rect){63,(uint16_t)(y-1u),192,3},DEN_UI_HAIRLINE_ROLE);
        if (x > 63u)
            (void)den_ui_fill(frame,(den_ui_rect){63,(uint16_t)(y-1u),(uint16_t)(x-63u),3},tone);
        (void)den_ui_fill(frame,(den_ui_rect){159,(uint16_t)(y-4u),1,9},DEN_UI_MUTED);
        for (int dy=-6;dy<=6;++dy)
        {
            int d = dy<0 ? -dy : dy;
            int w = d==6 ? 2 : d==5 ? 4 : d>=3 ? 5 : 6;
            (void)den_ui_fill(frame,(den_ui_rect){(uint16_t)(x-w),(uint16_t)(y+dy),(uint16_t)(2*w+1),1},tone);
            if (w>2 && d<5)
                (void)den_ui_fill(frame,(den_ui_rect){(uint16_t)(x-w+2),(uint16_t)(y+dy),(uint16_t)(2*w-3),1},DEN_UI_GROUND);
        }
        (void)den_ui_type_draw(frame,DEN_UI_META,(uint16_t)(308u-den_ui_type_width(DEN_UI_META,gain)),(int16_t)(y+4u),gain,tone);
    }

    if (eq->footer_text != NULL)
    {
        uint32_t fw = den_ui_type_width(DEN_UI_META, eq->footer_text);
        uint16_t fx = (fw < DEN_FB_W) ? (uint16_t)((DEN_FB_W - fw) >> 1) : 12u;
        (void)den_ui_type_draw(frame, DEN_UI_META, fx, EQ_FOOTER_Y,
                               eq->footer_text, DEN_UI_MUTED);
    }

    return DEN_OK;
}
