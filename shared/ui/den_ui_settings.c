/* den_ui_settings.c — DenPod Settings screen (ST1, §4.7 + §5.6 Accent). */
#include "den_ui_settings.h"

#define ST_MARGIN 12u
#define ST_LABEL_X 14u
#define ST_Y0 40u
#define ST_STEP 28u
#define ST_SWATCH_SIZE 10u

static void sync_first(den_ui_settings *settings)
{
    if (settings->count == 0u)
    {
        settings->first = 0u;
        return;
    }
    if (settings->selected < settings->first)
    {
        settings->first = settings->selected;
    }
    if ((settings->selected - settings->first) >= DEN_UI_SETTINGS_ROWS)
    {
        /* The distance, not first + rows: the sum wraps in the last rows of
         * the index space. */
        settings->first = settings->selected - DEN_UI_SETTINGS_ROWS + 1u;
    }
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
    settings->switches = 0u;
    settings->first = 0u;
    settings->heading = "Settings";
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
    sync_first(settings);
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
    sync_first(settings);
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

const char *den_ui_settings_accent_name(den_ui_accent accent)
{
    static const char *const names[DEN_UI_ACCENT_COUNT] = {
        "Terracotta", "Blue", "Green", "Red", "Indigo"
    };

    if ((uint32_t)accent >= (uint32_t)DEN_UI_ACCENT_COUNT)
    {
        return names[DEN_UI_ACCENT_TERRACOTTA];
    }
    return names[accent];
}

void den_ui_settings_cycle_accent(den_ui_accent *accent, int32_t delta)
{
    int32_t v;

    if (accent == NULL)
    {
        return;
    }
    v = (int32_t)*accent + delta;
    while (v < 0)
    {
        v += (int32_t)DEN_UI_ACCENT_COUNT;
    }
    while (v >= (int32_t)DEN_UI_ACCENT_COUNT)
    {
        v -= (int32_t)DEN_UI_ACCENT_COUNT;
    }
    *accent = (den_ui_accent)v;
}

den_err den_ui_settings_draw(den_ui_frame *frame,
                             const den_ui_settings *settings)
{
    den_ui_rect full;
    uint32_t row;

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

    den_ui_albums_draw_header(frame, settings->heading, settings->count_text,
                              settings->room_state);

    for (row = 0u; row < DEN_UI_SETTINGS_ROWS; row++)
    {
        uint32_t idx = settings->first + row;
        uint16_t y = (uint16_t)(ST_Y0 + row * ST_STEP);
        y = (uint16_t)(y+den_ui_row_offset(&frame->motion)+den_ui_arrival_y(&frame->motion,row));
        const den_ui_setting_row *r;
        uint32_t val_w = 0u;
        uint16_t right_edge = (uint16_t)(DEN_FB_W - ST_MARGIN);
        uint16_t label_max_w;
        den_ui_role label_role;
        den_ui_role val_role;

        if (idx >= settings->count)
        {
            break;
        }
        r = &settings->rows[idx];

        if (idx == settings->selected)
        {
            den_ui_rect bar;

            bar.x = 0u;
            bar.y = (uint16_t)(y + 3 + frame->motion.dy);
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

        if (r->show_accent_swatch != 0u)
        {
            den_ui_rect sw;

            sw.x = (uint16_t)(right_edge - ST_SWATCH_SIZE);
            sw.y = (uint16_t)(y + 8u);
            sw.w = ST_SWATCH_SIZE;
            sw.h = ST_SWATCH_SIZE;
            (void)den_ui_fill(frame, sw, DEN_UI_ACCENT);
            right_edge = (uint16_t)(sw.x - 6u);
        }

        if (idx<8u && (settings->switches & (1u<<idx)) && r->value)
        {
            int on = r->value[0]=='O' && r->value[1]=='n';
            int t = frame->motion.toggle && idx == settings->selected ?
                den_ui_between(0,12,frame->motion.progress) : 12;
            uint16_t x = (uint16_t)(right_edge-25);
            (void)den_ui_fill(frame,(den_ui_rect){x,(uint16_t)(y+10),24,4},DEN_UI_HAIRLINE_ROLE);
            (void)den_ui_fill(frame,(den_ui_rect){(uint16_t)(x+(on?t:12-t)),(uint16_t)(y+6),12,12},on?DEN_UI_ACCENT:DEN_UI_MUTED);
            right_edge = (uint16_t)(x-6);
        }
        if (r->value != NULL)
        {
            val_w = den_ui_type_width(DEN_UI_META, r->value);
            if (val_w < (uint32_t)(right_edge - ST_LABEL_X - 16u))
            {
                uint16_t vx = (uint16_t)(right_edge - val_w);
                (void)den_ui_type_draw(frame, DEN_UI_META, vx,
                                       (int16_t)(y + 16u), r->value, val_role);
                right_edge = (uint16_t)(vx - 8u);
            }
        }

        label_max_w = (right_edge > ST_LABEL_X)
                          ? (uint16_t)(right_edge - ST_LABEL_X)
                          : 0u;
        den_ui_type_draw_clipped(frame, DEN_UI_NAME, ST_LABEL_X,
                                 (int16_t)(y + 17u), label_max_w, r->label,
                                 label_role);
    }

    return DEN_OK;
}
