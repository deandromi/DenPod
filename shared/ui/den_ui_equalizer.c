/* den_ui_equalizer.c — DenPod Equalizer 5-band vertical faders screen (EQ1). */
#include "den_ui_equalizer.h"

#define EQ_X0 44u
#define EQ_X_STEP 58u
#define EQ_TRACK_TOP 73u
#define EQ_TRACK_H 96u
#define EQ_ZERO_Y 121u
#define EQ_PX_PER_DB 4
#define EQ_LABEL_Y 198u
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
    uint16_t dx;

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

    /* Subtle 0 dB dotted reference line across all 5 bands. */
    for (dx = 24u; dx < 296u; dx = (uint16_t)(dx + 6u))
    {
        den_ui_rect dot;

        dot.x = dx;
        dot.y = EQ_ZERO_Y;
        dot.w = 2u;
        dot.h = 1u;
        (void)den_ui_fill(frame, dot, DEN_UI_HAIRLINE_ROLE);
    }

    for (i = 0u; i < DEN_UI_EQ_BANDS; i++)
    {
        uint16_t cx = (uint16_t)(EQ_X0 + i * EQ_X_STEP);
        int8_t db = clamp_db(eq->levels_db[i]);
        uint16_t ky = (uint16_t)((int32_t)EQ_ZERO_Y -
                                 ((int32_t)db * EQ_PX_PER_DB));
        uint16_t bottom = (uint16_t)(EQ_TRACK_TOP + EQ_TRACK_H);
        den_ui_role role = (i == eq->selected_band) ? DEN_UI_ACCENT
                                                    : DEN_UI_INK;
        den_ui_role fill_role = (i == eq->selected_band) ? DEN_UI_ACCENT
                                                         : DEN_UI_MUTED;
        den_ui_rect track;
        den_ui_rect active;
        den_ui_rect knob;
        den_ui_rect inner;
        uint32_t lw;
        uint16_t lx;

        track.x = (uint16_t)(cx - 1u);
        track.y = EQ_TRACK_TOP;
        track.w = 2u;
        track.h = EQ_TRACK_H;
        (void)den_ui_fill(frame, track, DEN_UI_HAIRLINE_ROLE);

        if (ky < bottom)
        {
            active.x = (uint16_t)(cx - 1u);
            active.y = ky;
            active.w = 2u;
            active.h = (uint16_t)(bottom - ky);
            (void)den_ui_fill(frame, active, fill_role);
        }

        knob.x = (uint16_t)(cx - 7u);
        knob.y = (uint16_t)(ky - 4u);
        knob.w = 14u;
        knob.h = 8u;
        (void)den_ui_fill(frame, knob, role);

        inner.x = (uint16_t)(cx - 5u);
        inner.y = (uint16_t)(ky - 2u);
        inner.w = 10u;
        inner.h = 4u;
        (void)den_ui_fill(frame, inner, DEN_UI_GROUND);

        lw = den_ui_type_width(DEN_UI_META, labels[i]);
        lx = (lw < (uint32_t)cx * 2u) ? (uint16_t)(cx - (lw >> 1)) : cx;
        (void)den_ui_type_draw(frame, DEN_UI_META, lx, EQ_LABEL_Y, labels[i],
                               role);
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
