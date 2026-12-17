/* den_ui_sudoku.c — Sudoku: embedded puzzles, wheel cursor, drawn conflicts. */
#include "den_ui_sudoku.h"

#include "den_ui_albums.h"
#include "den_ui_games.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define SUDOKU_CELL 20u
#define SUDOKU_GRID_W (DEN_UI_SUDOKU_SIDE * SUDOKU_CELL)
#define SUDOKU_X0 ((DEN_FB_W - SUDOKU_GRID_W) >> 1)
#define SUDOKU_Y0 40u
#define SUDOKU_FOOTER_Y 232u
#define SUDOKU_DIGITS "0123456789"

/* Four puzzles, 42/36/32/28 givens, each with exactly one solution. '0' is
 * a blank. The solutions are not stored: solved is judged by the rules. */
static const char *const sudoku_puzzles[DEN_UI_SUDOKU_PUZZLES] = {
    "790010638138070000640003917256930800080006050400058200000000084807040106064091720",
    "030008015102600000870900062008009200309000086406850007000704000200090104547080029",
    "000080430000000010384000952040108000000000504032006009005067040001050806003019705",
    "780060000041003000000001000018327400030000020500000008020176040009050800000009065"
};

/* Which third of the grid a row or column index falls in, without dividing
 * by three: the arm has no divide instruction to spend on it. */
static const uint8_t sudoku_thirds[DEN_UI_SUDOKU_SIDE] = {
    0u, 0u, 0u, 1u, 1u, 1u, 2u, 2u, 2u
};

static void sudoku_row_col(uint32_t index, uint32_t *row, uint32_t *col)
{
    uint32_t r = 0u;
    uint32_t c = index;

    while (c >= DEN_UI_SUDOKU_SIDE)
    {
        c -= DEN_UI_SUDOKU_SIDE;
        r++;
    }
    *row = r;
    *col = c;
}

static int32_t clamp_steps(int32_t delta, int32_t limit)
{
    if (delta > limit)
    {
        return limit;
    }
    if (delta < -limit)
    {
        return -limit;
    }
    return delta;
}

/* The one derivation of "in progress": entries differ from the printed
 * puzzle, or the cursor has moved off cell 0, or the puzzle is solved. Used
 * by restore and by every live edit/wheel step so the Games "Continue" label
 * is identical before and after a reboot. */
static uint8_t sudoku_progress(const den_ui_sudoku *game)
{
    const char *puzzle;
    uint32_t i;

    if (game->puzzle >= DEN_UI_SUDOKU_PUZZLES)
    {
        return 1u;
    }
    puzzle = sudoku_puzzles[game->puzzle];
    for (i = 0u; i < DEN_UI_SUDOKU_CELLS; i++)
    {
        if ((uint32_t)game->entries[i] != (uint32_t)(puzzle[i] - '0'))
        {
            return 1u;
        }
    }
    if ((game->cursor != 0u) || (game->solved != 0u))
    {
        return 1u;
    }
    return 0u;
}

static void refresh_value_text(den_ui_sudoku *game)
{
    char digit[2];
    uint32_t len = 0u;

    if (game->in_progress != 0u)
    {
        game->value_text[0] = '\0';
        den_ui_games_append(game->value_text, sizeof(game->value_text), &len,
                            "Continue");
        return;
    }
    digit[0] = SUDOKU_DIGITS[(uint32_t)game->puzzle + 1u];
    digit[1] = '\0';
    game->value_text[0] = '\0';
    den_ui_games_append(game->value_text, sizeof(game->value_text), &len,
                        "Puzzle ");
    den_ui_games_append(game->value_text, sizeof(game->value_text), &len,
                        digit);
}

void den_ui_sudoku_init(den_ui_sudoku *game, uint32_t seed)
{
    if (game == NULL)
    {
        return;
    }
    game->still = 0u;
    game->hide_conflicts = 0u;
    den_ui_sudoku_new_game(game, seed);
}

void den_ui_sudoku_new_game(den_ui_sudoku *game, uint32_t seed)
{
    const char *puzzle;
    uint32_t i;

    if (game == NULL)
    {
        return;
    }
    game->writing = game->motion = 0u;
    game->puzzle = (uint8_t)(seed & (DEN_UI_SUDOKU_PUZZLES - 1u));
    puzzle = sudoku_puzzles[game->puzzle];
    for (i = 0u; i < DEN_UI_SUDOKU_CELLS; i++)
    {
        uint8_t d = (uint8_t)(puzzle[i] - '0');

        game->entries[i] = d;
        game->givens[i] = (d != 0u) ? 1u : 0u;
    }
    game->cursor = 0u;
    game->editing = 0u;
    game->edit_value = 0u;
    game->solved = 0u;
    game->in_progress = 0u;
    refresh_value_text(game);
}

uint8_t den_ui_sudoku_restore(den_ui_sudoku *game, uint8_t puzzle,
                              const uint8_t entries[DEN_UI_SUDOKU_CELLS],
                              uint8_t cursor, uint8_t solved)
{
    const char *puzzle_text;
    uint32_t i;

    if ((game == NULL) || (entries == NULL)
        || (puzzle >= DEN_UI_SUDOKU_PUZZLES)
        || (cursor >= DEN_UI_SUDOKU_CELLS) || (solved > 1u))
    {
        return 0u;
    }
    puzzle_text = sudoku_puzzles[puzzle];
    for (i = 0u; i < DEN_UI_SUDOKU_CELLS; i++)
    {
        uint8_t given = (uint8_t)(puzzle_text[i] - '0');

        if ((entries[i] > 9u) || ((given != 0u) && (entries[i] != given)))
        {
            return 0u;
        }
    }
    game->puzzle = puzzle;
    for (i = 0u; i < DEN_UI_SUDOKU_CELLS; i++)
    {
        uint8_t given = (uint8_t)(puzzle_text[i] - '0');

        game->givens[i] = (given != 0u) ? 1u : 0u;
        game->entries[i] = entries[i];
    }
    game->writing = game->motion = 0u;
    game->cursor = cursor;
    game->editing = 0u;
    game->edit_value = 0u;
    game->solved = den_ui_sudoku_is_solved(game);
    game->in_progress = sudoku_progress(game);
    refresh_value_text(game);
    return 1u;
}

void den_ui_sudoku_wheel(den_ui_sudoku *game, int32_t delta)
{
    if (game == NULL)
    {
        return;
    }
    if (game->editing != 0u)
    {
        int32_t v = (int32_t)game->edit_value +
                    clamp_steps(delta, 10);

        while (v > 9)
        {
            v -= 10;
        }
        while (v < 0)
        {
            v += 10;
        }
        game->motion = game->still ? 0u : DEN_UI_GAME_STEPS;
        game->edit_value = (uint8_t)v;
        return;
    }
    {
        int32_t at = (int32_t)game->cursor +
                     clamp_steps(delta, (int32_t)DEN_UI_SUDOKU_CELLS - 1);

        while (at >= (int32_t)DEN_UI_SUDOKU_CELLS)
        {
            at -= (int32_t)DEN_UI_SUDOKU_CELLS;
        }
        while (at < 0)
        {
            at += (int32_t)DEN_UI_SUDOKU_CELLS;
        }
        if ((uint8_t)at != game->cursor)
        {
            game->motion = game->still ? 0u : DEN_UI_GAME_STEPS;
            game->writing = 0;
            game->cursor = (uint8_t)at;
            game->in_progress = sudoku_progress(game);
            refresh_value_text(game);
        }
        else
        {
            game->cursor = (uint8_t)at;
        }
    }
}

void den_ui_sudoku_press_center(den_ui_sudoku *game)
{
    uint32_t at;

    if (game == NULL)
    {
        return;
    }
    if (game->solved != 0u)
    {
        /* The next puzzle in the table: new_game takes a seed whose low
         * bits are the index, so the next index is the next seed. */
        den_ui_sudoku_new_game(game, (uint32_t)game->puzzle + 1u);
        return;
    }
    if (game->cursor >= DEN_UI_SUDOKU_CELLS)
    {
        game->cursor = 0u;
    }
    at = game->cursor;
    if (game->givens[at] == 0u)
        game->motion = game->still ? 0u : DEN_UI_GAME_STEPS;
    if (game->editing != 0u)
    {
        if (game->givens[at] == 0u)
        {
            game->writing = 1u;
            game->entries[at] = game->edit_value;
        }
        game->editing = 0u;
        game->solved = den_ui_sudoku_is_solved(game);
        game->in_progress = sudoku_progress(game);
        refresh_value_text(game);
        return;
    }
    if (game->givens[at] == 0u)
    {
        game->writing = 0u;
        game->editing = 1u;
        game->edit_value = game->entries[at];
    }
}

uint8_t den_ui_sudoku_cancel_edit(den_ui_sudoku *game)
{
    if ((game == NULL) || (game->editing == 0u))
    {
        return 0u;
    }
    game->editing = 0u;
    return 1u;
}

uint8_t den_ui_sudoku_conflict(const den_ui_sudoku *game, uint32_t index)
{
    uint32_t row;
    uint32_t col;
    uint32_t j;
    uint8_t digit;

    if ((game == NULL) || (index >= DEN_UI_SUDOKU_CELLS))
    {
        return 0u;
    }
    digit = game->entries[index];
    if (digit == 0u)
    {
        return 0u;
    }
    sudoku_row_col(index, &row, &col);
    for (j = 0u; j < DEN_UI_SUDOKU_CELLS; j++)
    {
        uint32_t jr;
        uint32_t jc;

        if ((j == index) || (game->entries[j] != digit))
        {
            continue;
        }
        sudoku_row_col(j, &jr, &jc);
        if ((jr == row) || (jc == col) ||
            ((sudoku_thirds[jr] == sudoku_thirds[row]) &&
             (sudoku_thirds[jc] == sudoku_thirds[col])))
        {
            return 1u;
        }
    }
    return 0u;
}

uint8_t den_ui_sudoku_is_solved(const den_ui_sudoku *game)
{
    uint32_t i;

    if (game == NULL)
    {
        return 0u;
    }
    for (i = 0u; i < DEN_UI_SUDOKU_CELLS; i++)
    {
        if ((game->entries[i] == 0u) ||
            (den_ui_sudoku_conflict(game, i) != 0u))
        {
            return 0u;
        }
    }
    return 1u;
}

static void draw_status(den_ui_frame *frame, const den_ui_sudoku *game)
{
    const char *line;
    uint32_t w;
    uint16_t x;

    if (game->solved != 0u)
    {
        line = "Solved!   ·   Centre options";
    }
    else if (game->editing != 0u)
    {
        line = "Wheel picks   ·   Centre saves   ·   Menu cancels";
    }
    else
    {
        line = "Wheel moves   ·   Centre edits   ·   Play options";
    }
    w = den_ui_type_width(DEN_UI_META, line);
    x = (w < DEN_FB_W) ? (uint16_t)((DEN_FB_W - w) >> 1) : DEN_UI_MARGIN;
    (void)den_ui_type_draw(frame, DEN_UI_META, x, SUDOKU_FOOTER_Y, line,
                           DEN_UI_MUTED);
}

den_err den_ui_sudoku_draw(den_ui_frame *frame, const den_ui_sudoku *game)
{
    den_ui_rect full;
    uint32_t i;
    uint32_t k;

    if ((frame == NULL) || (game == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (frame->fb == NULL)
    {
        return DEN_ERR_STATE;
    }
    if (game->cursor >= DEN_UI_SUDOKU_CELLS)
    {
        return DEN_ERR_ARGUMENT;
    }

    full.x = 0u;
    full.y = 0u;
    full.w = DEN_FB_W;
    full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);

    den_ui_albums_draw_header(frame, "Sudoku", game->value_text,
                              DEN_UI_ROOM_QUIET);

    /* Given cells sit on the hairline tint, so what was printed and what
     * was entered can be told apart before a digit is read. */
    for (i = 0u; i < DEN_UI_SUDOKU_CELLS; i++)
    {
        uint32_t row;
        uint32_t col;
        den_ui_rect cell;

        if (game->givens[i] == 0u)
        {
            continue;
        }
        sudoku_row_col(i, &row, &col);
        cell.x = (uint16_t)(SUDOKU_X0 + (col * SUDOKU_CELL));
        cell.y = (uint16_t)(SUDOKU_Y0 + (row * SUDOKU_CELL));
        cell.w = SUDOKU_CELL;
        cell.h = SUDOKU_CELL;
        den_ui_frame_fill_clipped_rgb(frame, cell.x, cell.y, cell.w, cell.h, 0xF79Cu);
    }

    /* The grid: one pixel between cells, two at the box edges. */
    for (k = 0u; k <= DEN_UI_SUDOKU_SIDE; k++)
    {
        den_ui_rect vline;
        uint16_t thick = ((k == 3u) || (k == 6u)) ? 2u : 1u;
        uint16_t pos = (uint16_t)(SUDOKU_X0 + (k * SUDOKU_CELL));

        vline.x = (uint16_t)(pos - (thick >> 1));
        vline.y = SUDOKU_Y0;
        vline.w = thick;
        vline.h = SUDOKU_GRID_W;
        (void)den_ui_fill(frame, vline, thick == 2u ? DEN_UI_MUTED : DEN_UI_HAIRLINE_ROLE);

        {
            den_ui_rect hline;

            hline.x = SUDOKU_X0;
            hline.y = (uint16_t)(SUDOKU_Y0 + (k * SUDOKU_CELL) -
                                 (thick >> 1));
            hline.w = SUDOKU_GRID_W;
            hline.h = thick;
            (void)den_ui_fill(frame, hline, thick == 2u ? DEN_UI_MUTED : DEN_UI_HAIRLINE_ROLE);
        }
    }

    for (i = 0u; i < DEN_UI_SUDOKU_CELLS; i++)
    {
        uint32_t row;
        uint32_t col;
        uint16_t x;
        uint16_t y;
        uint8_t digit;
        uint8_t is_cursor;
        den_ui_role role;
        char text[2];

        sudoku_row_col(i, &row, &col);
        x = (uint16_t)(SUDOKU_X0 + (col * SUDOKU_CELL));
        y = (uint16_t)(SUDOKU_Y0 + (row * SUDOKU_CELL));
        is_cursor = (i == game->cursor);
        digit = game->entries[i];
        if (is_cursor && (game->editing != 0u))
        {
            den_ui_rect cell;

            cell.x = x;
            cell.y = y;
            cell.w = SUDOKU_CELL;
            cell.h = SUDOKU_CELL;
            (void)den_ui_fill(frame, cell, DEN_UI_ACCENT);
            digit = game->edit_value;
            role = DEN_UI_GROUND;
        }
        else if ((game->hide_conflicts == 0u) && (den_ui_sudoku_conflict(game, i) != 0u))
        {
            den_ui_rect mark = { (uint16_t)(x + 5u), (uint16_t)(y + 17u), 10u, 2u };
            (void)den_ui_fill(frame, mark, DEN_UI_ACCENT);
            role = DEN_UI_ACCENT;
        }
        else
        {
            role = game->givens[i] ? DEN_UI_INK : DEN_UI_ACCENT;
        }

        if (digit != 0u)
        {
            uint32_t tw;

            text[0] = SUDOKU_DIGITS[digit];
            text[1] = '\0';
            tw = den_ui_type_width(DEN_UI_INFO, text);
            den_ui_frame ink = *frame;
            if (is_cursor && game->writing && game->motion)
            {
                unsigned bottom = y+16u-(14u*game->motion)/DEN_UI_GAME_STEPS;
                if (bottom <= ink.clip.y) continue;
                if (bottom < ink.clip.y+ink.clip.h) ink.clip.h = (uint16_t)(bottom-ink.clip.y);
            }
            (void)den_ui_type_draw(
                &ink, DEN_UI_INFO,
                (uint16_t)(x + ((SUDOKU_CELL - (uint16_t)tw) >> 1)),
                (int16_t)(y + 15u - (is_cursor && !game->writing ? game->motion/5u : 0u)), text, role);
        }

        if (is_cursor && (game->editing == 0u))
        {
            den_ui_rect edge;

            uint16_t inset = (uint16_t)((game->motion+4u)/5u);
            uint16_t side = (uint16_t)(SUDOKU_CELL - 2u * inset);
            edge.x = (uint16_t)(x + inset);
            edge.y = (uint16_t)(y + inset);
            edge.w = side;
            edge.h = 2u;
            (void)den_ui_fill(frame, edge, DEN_UI_ACCENT);
            edge.y = (uint16_t)((uint32_t)y + inset + side - 2u);
            (void)den_ui_fill(frame, edge, DEN_UI_ACCENT);
            edge.y = (uint16_t)(y + inset);
            edge.w = 2u;
            edge.h = side;
            (void)den_ui_fill(frame, edge, DEN_UI_ACCENT);
            edge.x = (uint16_t)((uint32_t)x + inset + side - 2u);
            (void)den_ui_fill(frame, edge, DEN_UI_ACCENT);
        }
    }

    draw_status(frame, game);
    return DEN_OK;
}
