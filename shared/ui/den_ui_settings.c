/* den_ui_settings.c — DenPod Settings screen (ST1, §4.7). */
#include "den_ui_settings.h"

#define ST_MARGIN 12u
#define ST_LABEL_X 14u
#define ST_Y0 40u
#define ST_STEP 28u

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

void den_ui_settings_init(den_ui_settings *settings,
                          const den_ui_setting_row *rows, uint32_t count)
{
    if (settings == NULL)
    {
        return;
    }
    settings->rows = rows;
    settings->count = count;
    settings->selected = 0u;
    settings->count_text = NULL;
    settings->room_state = DEN_UI_ROOM_QUIET;
}

void den_ui_settings_move(den_ui_settings *settings, int32_t delta)
{
    int64_t next;

    if ((settings == NULL) || (settings->count == 0u))
    {
        return;
    }
    next = (int64_t)settings->selected + (int64_t)delta;
    if (next < 0)
    {
        next = 0;
    }
    else if ((uint64_t)next >= (uint64_t)settings->count)
    {
        next = (int64_t)(settings->count - 1u);
    }
    settings->selected = (uint32_t)next;
}

void den_ui_settings_select(den_ui_settings *settings, uint32_t index)
{
    if ((settings == NULL) || (settings->count == 0u))
    {
        return;
    }
    if (index >= settings->count)
    {
        index = settings->count - 1u;
    }
    settings->selected = index;
}

uint8_t den_ui_settings_press_center(const den_ui_settings *settings,
                                     uint32_t *out_index)
{
    if ((settings == NULL) || (settings->count == 0u) ||
        (settings->selected >= settings->count))
    {
        return 0u;
    }
    if (out_index != NULL)
    {
        *out_index = settings->selected;
    }
    return 1u;
}

den_err den_ui_settings_draw(den_ui_frame *frame,
                             const den_ui_settings *settings)
{
    den_ui_rect full;
    uint32_t i;
    uint32_t visible;

    if (frame == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (frame->fb == NULL)
    {
        return DEN_ERR_STATE;
    }
    if (settings == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((settings->count > 0u) && (settings->rows == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    full.x = 0u;
    full.y = 0u;
    full.w = DEN_FB_W;
    full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);

    den_ui_albums_draw_header(frame, "Settings", settings->count_text,
                              settings->room_state);

    visible = (settings->count < DEN_UI_SETTINGS_ROWS) ? settings->count
                                                       : DEN_UI_SETTINGS_ROWS;
    for (i = 0u; i < visible; i++)
    {
        uint16_t y = (uint16_t)(ST_Y0 + i * ST_STEP);
        const den_ui_setting_row *r = &settings->rows[i];
        uint32_t val_w = 0u;
        uint16_t label_max_w;
        den_ui_role label_role;
        den_ui_role val_role;

        if (i == settings->selected)
        {
            den_ui_rect bar;

            bar.x = 0u;
            bar.y = (uint16_t)(y + 3u);
            bar.w = 3u;
            bar.h = 19u;
            (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
            label_role = DEN_UI_ACCENT;
            val_role = DEN_UI_ACCENT;
        }
        else
        {
            label_role = DEN_UI_INK;
            val_role = DEN_UI_MUTED;
        }

        if (r->value != NULL)
        {
            val_w = den_ui_type_width(DEN_UI_META, r->value);
            if (val_w < (DEN_FB_W - ST_LABEL_X - 24u))
            {
                uint16_t vx = (uint16_t)(DEN_FB_W - ST_MARGIN - val_w);
                (void)den_ui_type_draw(frame, DEN_UI_META, vx,
                                       (int16_t)(y + 16u), r->value, val_role);
            }
        }

        label_max_w = ((val_w > 0u) && (val_w < (DEN_FB_W - ST_LABEL_X - 24u)))
                          ? (uint16_t)(DEN_FB_W - ST_MARGIN - val_w -
                                       ST_LABEL_X - 8u)
                          : (uint16_t)(DEN_FB_W - ST_MARGIN - ST_LABEL_X);
        draw_clipped_text(frame, DEN_UI_NAME, ST_LABEL_X, (uint16_t)(y + 17u),
                          label_max_w, r->label, label_role);
    }

    return DEN_OK;
}
