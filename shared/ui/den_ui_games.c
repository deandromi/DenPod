/* den_ui_games.c — the Games list and the helpers the games share. */
#include "den_ui_games.h"

#include "den_ui_albums.h"
#include "den_ui_room.h"

#define GAMES_MARGIN 12u
#define GAMES_ROW_Y0 42u
#define GAMES_ROW_STEP 25u
#define GAMES_BAR_X 0u
#define GAMES_FOOTER_Y 224u

static const char *const game_labels[DEN_UI_GAMES_COUNT] = {
    "2048",
    "Sudoku", "Needle Drop", "Chess", "Music Timeline",
    "Solitaire", "Minesweeper", "Othello",
    "Snake", "Connect Four", "Tetris", "Cover Memory"
};

void den_ui_game_rng_seed(den_ui_game_rng *rng, uint32_t seed)
{
    if (rng == NULL)
    {
        return;
    }
    rng->state = (seed != 0u) ? seed : 0x9E3779B9u;
}

uint32_t den_ui_game_rng_next(den_ui_game_rng *rng)
{
    uint32_t x;

    if (rng == NULL)
    {
        return 0u;
    }
    /* A state written behind our back could be the stuck zero; remap it the
     * same way seed does, so the generator can never sit still. */
    x = (rng->state != 0u) ? rng->state : 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng->state = x;
    return x;
}

void den_ui_games_fmt_u32(char *buf, uint32_t size, uint32_t value)
{
    static const uint32_t places[10] = {
        1000000000u, 100000000u, 10000000u, 1000000u, 100000u,
        10000u, 1000u, 100u, 10u, 1u
    };
    char digits[10];
    uint32_t needed = 0u;
    uint32_t started = 0u;
    uint32_t i;

    if ((buf == NULL) || (size == 0u))
    {
        return;
    }
    buf[0] = '\0';

    /* Count each digit out by subtraction: the largest value has ten digits
     * and each place is emptied at most nine times, which is the whole cost
     * of never dividing. */
    for (i = 0u; i < 10u; i++)
    {
        uint32_t digit = 0u;

        while (value >= places[i])
        {
            value -= places[i];
            digit++;
        }
        digits[i] = (char)('0' + digit);
        if ((started != 0u) || (digit != 0u) || (i == 9u))
        {
            started = 1u;
            needed++;
        }
    }

    if (needed + 1u > size)
    {
        return; /* buf[0] is already the terminator: nothing, not a cut-off */
    }
    {
        uint32_t out = 0u;
        uint32_t skipping = 1u;

        for (i = 0u; i < 10u; i++)
        {
            if (skipping != 0u)
            {
                if ((digits[i] == '0') && (i != 9u))
                {
                    continue;
                }
                skipping = 0u;
            }
            buf[out] = digits[i];
            out++;
        }
        buf[out] = '\0';
    }
}

void den_ui_games_append(char *buf, uint32_t size, uint32_t *len,
                         const char *text)
{
    uint32_t n;

    if ((buf == NULL) || (len == NULL) || (text == NULL) || (size == 0u))
    {
        return;
    }
    n = *len;
    if (n >= size)
    {
        n = size - 1u;
    }
    while ((*text != '\0') && (n + 1u < size))
    {
        buf[n] = *text;
        n++;
        text++;
    }
    buf[n] = '\0';
    *len = n;
}

void den_ui_games_init(den_ui_games *games)
{
    uint32_t i;

    if (games == NULL)
    {
        return;
    }
    games->selected = (uint8_t)DEN_UI_GAME_2048;
    for (i = 0u; i < DEN_UI_GAMES_COUNT; i++)
    {
        games->values[i] = NULL;
    }
}

void den_ui_games_move(den_ui_games *games, int32_t delta)
{
    int32_t next;

    if (games == NULL)
    {
        return;
    }
    next = (int32_t)games->selected + delta;
    if (next < 0)
    {
        next = 0;
    }
    else if (next > (int32_t)DEN_UI_GAMES_COUNT - 1)
    {
        next = (int32_t)DEN_UI_GAMES_COUNT - 1;
    }
    games->selected = (uint8_t)next;
}

den_ui_game_id den_ui_games_selected(const den_ui_games *games)
{
    if ((games == NULL) || (games->selected >= DEN_UI_GAMES_COUNT))
    {
        return DEN_UI_GAME_MEMORY;
    }
    return (den_ui_game_id)games->selected;
}

den_err den_ui_games_draw(den_ui_frame *frame, const den_ui_games *games)
{
    den_ui_rect full;
    uint32_t i;
    uint32_t first;

    if ((frame == NULL) || (games == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (frame->fb == NULL)
    {
        return DEN_ERR_STATE;
    }
    if ((uint32_t)games->selected >= DEN_UI_EXTRAS_ROWS)
    {
        return DEN_ERR_ARGUMENT;
    }

    full.x = 0u;
    full.y = 0u;
    full.w = DEN_FB_W;
    full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);

    den_ui_albums_draw_header(frame, "Extra's", "Games & music", DEN_UI_ROOM_QUIET);

    first = (games->selected >= 7u) ? (uint32_t)(games->selected - 6u) : 0u;
    if (first + 7u > DEN_UI_EXTRAS_ROWS)
    {
        first = DEN_UI_EXTRAS_ROWS - 7u;
    }
    (void)den_ui_hairline(frame, 12, (uint16_t)(168u - first * GAMES_ROW_STEP), 296);
    for (i = first; i < first + 7u && i < DEN_UI_EXTRAS_ROWS; i++)
    {
        uint16_t row_y = (uint16_t)(GAMES_ROW_Y0 + ((i - first) * GAMES_ROW_STEP) + (i>=5u ? 8u : 0u));
        row_y = (uint16_t)(row_y+den_ui_row_offset(&frame->motion)+den_ui_arrival_y(&frame->motion,i));
        uint16_t baseline = (uint16_t)(row_y + 18u);
        uint8_t is_selected = (games->selected == (uint8_t)i);
        const char *label;

        if (is_selected != 0u)
        {
            den_ui_rect bar;

            bar.x = GAMES_BAR_X;
            bar.y = (uint16_t)(row_y + 4 + frame->motion.dy);
            bar.w = 3u;
            bar.h = 18u;
            (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
        }
        if (i < DEN_UI_GAMES_COUNT)
        {
            label = game_labels[i];
        }
        else
        {
            static const char *const extra_labels[] = {
                "Sonic DNA", "Musical Journey", "Listening"
            };
            label = extra_labels[i - DEN_UI_GAMES_COUNT];
        }
        (void)den_ui_type_draw(frame, DEN_UI_NAME, GAMES_MARGIN,
                               (int16_t)baseline, label,
                               is_selected ? DEN_UI_ACCENT : DEN_UI_INK);
        if (i < DEN_UI_GAMES_COUNT && games->values[i] != NULL)
        {
            uint32_t vw = den_ui_type_width(DEN_UI_META, games->values[i]);
            uint16_t vx = (vw < (uint32_t)(DEN_FB_W - GAMES_MARGIN))
                              ? (uint16_t)(DEN_FB_W - GAMES_MARGIN - vw)
                              : GAMES_MARGIN;

            (void)den_ui_type_draw(frame, DEN_UI_META, vx,
                                   (int16_t)baseline, games->values[i],
                                   DEN_UI_MUTED);
        }
    }

    (void)den_ui_type_draw(frame,DEN_UI_META,246,(int16_t)(193u-first*25u),"Profile",DEN_UI_MUTED);
    (void)den_ui_type_draw(frame,DEN_UI_META,246,(int16_t)(218u-first*25u),"Recent",DEN_UI_MUTED);
    return DEN_OK;
}
