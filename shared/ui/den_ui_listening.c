/* den_ui_listening.c — Listening lists, duration selection and playback actions. */
#include "den_ui_listening.h"

#include "den_ui_albums.h"
#include "den_ui_games.h"

enum { LISTEN_BLIND, LISTEN_PREMIERE, LISTEN_DURATION, LISTEN_PIN,
       LISTEN_ROOMS, LISTEN_MOOD, LISTEN_OTG, LISTEN_COUNT };

static const char *const labels[LISTEN_COUNT] = {
    "Blind Listening", "Album Premiere", "One Perfect Hour",
    "Pin current position", "Listening Rooms", "Mood Compass", "On-the-Go"
};
static const char *const rooms[] = { "Default", "Late Night", "On the Road" };
enum { ROOM_COUNT = sizeof rooms / sizeof rooms[0] };
static const char *const otg_labels[] = { "Add current track", "Play playlist", "Clear playlist" };
enum { OTG_COUNT = sizeof otg_labels / sizeof otg_labels[0] };

/* Clockwise from Energetic. Names and the model's target share the same row. */
static const den_ui_listening_mood moods[DEN_UI_MOOD_DIRECTIONS] = {
    { "Energetic", 0, 100 },
    { "Energetic & Upbeat", 71, 71 },
    { "Upbeat", 100, 0 },
    { "Calm & Upbeat", 71, -71 },
    { "Calm", 0, -100 },
    { "Calm & Melancholy", -71, -71 },
    { "Melancholy", -100, 0 },
    { "Energetic & Melancholy", -71, 71 }
};

const den_ui_listening_mood *den_ui_listening_mood_at(uint8_t index)
{
    return index < DEN_UI_MOOD_DIRECTIONS ? &moods[index] : NULL;
}

void den_ui_listening_init(den_ui_listening *state)
{
    *state = (den_ui_listening){ .duration_minutes = 60u };
}

static int clamp(int32_t value, int32_t first, int32_t last)
{
    if (value < first)
        return first;
    return value > last ? last : value;
}

int den_ui_listening_move(den_ui_listening *state, int32_t delta)
{
    uint8_t *cursor;
    uint8_t next;

    switch (state->page)
    {
    case DEN_UI_LISTENING_MENU:
        cursor = &state->selected;
        next = (uint8_t)clamp(*cursor + delta, 0, LISTEN_COUNT - 1);
        break;
    case DEN_UI_LISTENING_TIME:
        cursor = &state->duration_minutes;
        next = (uint8_t)clamp(*cursor + 5 * delta, 15, 120);
        break;
    case DEN_UI_LISTENING_ROOMS:
        cursor = &state->room_selected;
        next = (uint8_t)clamp(*cursor + delta, 0, ROOM_COUNT - 1);
        break;
    case DEN_UI_LISTENING_COMPASS:
        cursor = &state->mood_selected;
        next = (uint8_t)((*cursor + (uint32_t)delta) & (DEN_UI_MOOD_DIRECTIONS - 1u));
        break;
    case DEN_UI_LISTENING_OTG:
        cursor = &state->otg_selected;
        next = (uint8_t)clamp(*cursor + delta, 0, OTG_COUNT - 1);
        break;
    default:
        return 0;
    }
    int changed = next != *cursor || state->status != NULL;
    *cursor = next;
    state->status = NULL;
    return changed;
}

void den_ui_listening_set_blind(den_ui_now_playing *np, uint8_t enabled)
{
    if (np->blind_mode != (enabled != 0u))
    {
        np->blind_mode = (uint8_t)(enabled != 0u);
        np->blind_revealed = 0u;
        ++np->revision;
    }
}

void den_ui_listening_center(den_ui_listening *state, den_ui_now_playing *np)
{
    state->status = NULL;
    switch (state->page)
    {
    case DEN_UI_LISTENING_TIME: state->action = DEN_UI_LISTENING_DURATION; return;
    case DEN_UI_LISTENING_ROOMS: state->action = DEN_UI_LISTENING_ROOM; return;
    case DEN_UI_LISTENING_COMPASS: state->action = DEN_UI_LISTENING_MOOD; return;
    case DEN_UI_LISTENING_OTG:
        state->action = (den_ui_listening_action)(DEN_UI_LISTENING_OTG_ADD +
                                                  state->otg_selected);
        return;
    case DEN_UI_LISTENING_MENU: break;
    }

    switch (state->selected)
    {
    case LISTEN_BLIND:
        den_ui_listening_set_blind(np, (uint8_t)!np->blind_mode);
        break;
    case LISTEN_PREMIERE: state->action = DEN_UI_LISTENING_PREMIERE; break;
    case LISTEN_DURATION: state->page = DEN_UI_LISTENING_TIME; break;
    case LISTEN_PIN: state->action = DEN_UI_LISTENING_PIN; break;
    case LISTEN_ROOMS:
        state->room_selected = state->room_active;
        state->page = DEN_UI_LISTENING_ROOMS;
        break;
    case LISTEN_MOOD: state->page = DEN_UI_LISTENING_COMPASS; break;
    case LISTEN_OTG:
        state->otg_selected = 0u;
        state->page = DEN_UI_LISTENING_OTG;
        break;
    default: break;
    }
}

int den_ui_listening_back(den_ui_listening *state)
{
    int submenu = state->page != DEN_UI_LISTENING_MENU;
    state->page = DEN_UI_LISTENING_MENU;
    state->status = NULL;
    return submenu;
}

den_ui_listening_action den_ui_listening_take(den_ui_listening *state,
                                               uint8_t *argument)
{
    den_ui_listening_action action = state->action;
    state->action = DEN_UI_LISTENING_NONE;
    if (argument != NULL)
        *argument = action == DEN_UI_LISTENING_DURATION ? state->duration_minutes :
                    action == DEN_UI_LISTENING_ROOM ? state->room_selected :
                    action == DEN_UI_LISTENING_MOOD ? state->mood_selected : 0u;
    return action;
}

typedef struct listening_list
{
    const char *title;
    uint8_t selected, count, first, step;
} listening_list;

static listening_list current_list(const den_ui_listening *state)
{
    switch (state->page)
    {
    case DEN_UI_LISTENING_ROOMS:
        return (listening_list){ labels[LISTEN_ROOMS], state->room_selected, ROOM_COUNT, 58, 31 };
    case DEN_UI_LISTENING_COMPASS:
        return (listening_list){ labels[LISTEN_MOOD], state->mood_selected, DEN_UI_MOOD_DIRECTIONS, 49, 22 };
    case DEN_UI_LISTENING_OTG:
        return (listening_list){ labels[LISTEN_OTG], state->otg_selected, OTG_COUNT, 58, 31 };
    default:
        return (listening_list){ "Listening", state->selected, LISTEN_COUNT, 58, 28 };
    }
}

static int row_baseline(listening_list list, unsigned row)
{
    return (int)list.first + (int)list.step * (int)row;
}

int den_ui_listening_focus(const den_ui_listening *state)
{
    if (state->page == DEN_UI_LISTENING_TIME)
        return 0;
    listening_list list = current_list(state);
    return row_baseline(list, list.selected);
}

static void draw_list(den_ui_frame *frame, const den_ui_listening *state,
                      uint8_t blind)
{
    listening_list list = current_list(state);
    den_ui_albums_draw_header(frame, list.title, NULL, DEN_UI_ROOM_QUIET);
    int marker = row_baseline(list, list.selected) + frame->motion.dy;
    (void)den_ui_fill(frame, (den_ui_rect){0u, (uint16_t)(marker - 14), 3u, 19u},
                       DEN_UI_ACCENT);
    for (unsigned i = 0u; i < list.count; ++i)
    {
        int16_t y = (int16_t)row_baseline(list, i);
        den_ui_role role = i == list.selected ? DEN_UI_ACCENT : DEN_UI_INK;
        const char *label;
        const char *value = NULL;

        if (state->page == DEN_UI_LISTENING_ROOMS)
        {
            label = rooms[i];
            if (i == state->room_active)
                value = "Active";
        }
        else if (state->page == DEN_UI_LISTENING_COMPASS)
        {
            label = moods[i].label;
        }
        else if (state->page == DEN_UI_LISTENING_OTG)
        {
            label = otg_labels[i];
        }
        else
        {
            /* The footer shares the last baseline on the Listening menu. */
            if (i == LISTEN_OTG && state->status != NULL)
                break;
            label = labels[i];
            if (i == LISTEN_BLIND)
                value = blind ? "On" : "Off";
        }
        (void)den_ui_type_draw(frame, DEN_UI_NAME, 12u, y, label, role);
        if (value != NULL)
            (void)den_ui_type_draw(frame, DEN_UI_META, 260u, y, value, DEN_UI_MUTED);
    }
}

den_err den_ui_listening_draw(den_ui_frame *frame, const den_ui_listening *state,
                              uint8_t blind)
{
    const char *status = state->status;
    (void)den_ui_frame_clear(frame, DEN_UI_GROUND);
    if (state->page == DEN_UI_LISTENING_TIME)
    {
        char number[4];
        den_ui_albums_draw_header(frame, labels[LISTEN_DURATION], NULL, DEN_UI_ROOM_QUIET);
        den_ui_games_fmt_u32(number, sizeof number, state->duration_minutes);
        den_ui_type_draw_centered(frame, DEN_UI_DISPLAY, 109, number, DEN_UI_ACCENT);
        den_ui_type_draw_centered(frame, DEN_UI_INFO, 134, "minutes", DEN_UI_MUTED);
        den_ui_type_draw_centered(frame, DEN_UI_INFO, 178, "Turn wheel to adjust", DEN_UI_MUTED);
        if (status == NULL)
            status = "Centre · Build and play";
    }
    else
    {
        draw_list(frame, state, blind);
    }
    if (status != NULL)
        den_ui_type_draw_centered(frame, DEN_UI_INFO, 224, status, DEN_UI_ACCENT);
    return DEN_OK;
}
