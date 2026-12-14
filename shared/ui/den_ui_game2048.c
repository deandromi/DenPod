/* den_ui_game2048.c — 2048: slide, merge, spawn, and a 4x4 board to draw. */
#include "den_ui_game2048.h"

#include "den_ui_albums.h"
#include "den_ui_room.h"

#define G2048_CELL 40u
#define G2048_GAP 4u
#define G2048_GRID_W ((DEN_UI_2048_SIDE * G2048_CELL) + \
                      ((DEN_UI_2048_SIDE - 1u) * G2048_GAP))
#define G2048_X0 ((DEN_FB_W - G2048_GRID_W) >> 1)
#define G2048_Y0 44u
#define G2048_AIM_BAR 6u
#define G2048_FOOTER_Y 228u

static const char *const tile_text[DEN_UI_2048_MAX_EXP] = {
    "2", "4", "8", "16", "32", "64", "128", "256",
    "512", "1024", "2048", "4096", "8192", "16384", "32768"
};

static const char *const aim_names[4] = {
    "Up", "Right", "Down", "Left"
};

static den_rgb565 rgb888_to_565(uint8_t r, uint8_t g, uint8_t b)
{
    return (den_rgb565)((((uint16_t)(r >> 3)) << 11) |
                        (((uint16_t)(g >> 2)) << 5) |
                        ((uint16_t)(b >> 3)));
}

static void refresh_text(den_ui_game2048 *game)
{
    char num[12];
    uint32_t len;

    den_ui_games_fmt_u32(num, sizeof(num), game->score);
    len = 0u;
    game->score_text[0] = '\0';
    den_ui_games_append(game->score_text, sizeof(game->score_text), &len,
                        "Score ");
    den_ui_games_append(game->score_text, sizeof(game->score_text), &len,
                        num);

    den_ui_games_fmt_u32(num, sizeof(num), game->best);
    len = 0u;
    game->best_text[0] = '\0';
    den_ui_games_append(game->best_text, sizeof(game->best_text), &len,
                        "Best ");
    den_ui_games_append(game->best_text, sizeof(game->best_text), &len, num);
}

static void spawn_tile(den_ui_game2048 *game)
{
    uint32_t tries;
    uint32_t i;
    uint8_t exp;

    /* Try random cells first; a board with two holes left finds one in a few
     * tries, and the scan below is the bound that keeps this finite. */
    for (tries = 0u; tries < 64u; tries++)
    {
        i = den_ui_game_rng_next(&game->rng) & (DEN_UI_2048_CELLS - 1u);
        if (game->tiles[i] == 0u)
        {
            break;
        }
    }
    if (tries >= 64u)
    {
        for (i = 0u; i < DEN_UI_2048_CELLS; i++)
        {
            if (game->tiles[i] == 0u)
            {
                break;
            }
        }
        if (i >= DEN_UI_2048_CELLS)
        {
            return; /* full board: nothing to spawn on */
        }
    }
    exp = ((den_ui_game_rng_next(&game->rng) & 7u) == 0u) ? 2u : 1u;
    game->tiles[i] = exp;
}

static void finish_move(den_ui_game2048 *game)
{
    uint32_t i;

    if (game->score > game->best)
    {
        game->best = game->score;
    }
    refresh_text(game);

    if ((game->won == 0u) && (game->keep_going == 0u))
    {
        for (i = 0u; i < DEN_UI_2048_CELLS; i++)
        {
            if (game->tiles[i] >= DEN_UI_2048_WIN_EXP)
            {
                game->won = 1u;
                break;
            }
        }
    }
    game->over = den_ui_game2048_is_over(game);
}

void den_ui_game2048_init(den_ui_game2048 *game, uint32_t seed)
{
    if (game == NULL)
    {
        return;
    }
    game->best = 0u;
    den_ui_game2048_new_game(game, seed);
}

void den_ui_game2048_new_game(den_ui_game2048 *game, uint32_t seed)
{
    uint32_t i;

    if (game == NULL)
    {
        return;
    }
    for (i = 0u; i < DEN_UI_2048_CELLS; i++)
    {
        game->tiles[i] = 0u;
    }
    game->score = 0u;
    game->aim = (uint8_t)DEN_UI_2048_UP;
    game->over = 0u;
    game->won = 0u;
    game->keep_going = 0u;
    den_ui_game_rng_seed(&game->rng, seed);
    spawn_tile(game);
    spawn_tile(game);
    refresh_text(game);
    /* Two tiles on an empty board can always move, so over stays 0. */
}

uint8_t den_ui_game2048_restore(den_ui_game2048 *game,
                                const uint8_t tiles[DEN_UI_2048_CELLS],
                                uint32_t score, uint32_t best, uint8_t aim,
                                uint8_t over, uint8_t won, uint8_t keep_going,
                                uint32_t rng_state)
{
    uint32_t i;
    uint8_t has_tile = 0u;

    if ((game == NULL) || (tiles == NULL) || (aim >= DEN_UI_2048_SIDE)
        || (over > 1u) || (won > 1u) || (keep_going > 1u))
    {
        return 0u;
    }
    for (i = 0u; i < DEN_UI_2048_CELLS; i++)
    {
        if (tiles[i] > DEN_UI_2048_MAX_EXP)
        {
            return 0u;
        }
        if (tiles[i] != 0u)
        {
            has_tile = 1u;
        }
    }
    if (has_tile == 0u)
    {
        return 0u;
    }
    for (i = 0u; i < DEN_UI_2048_CELLS; i++)
    {
        game->tiles[i] = tiles[i];
    }
    game->score = score;
    game->best = best;
    game->aim = aim;
    game->won = won;
    game->keep_going = keep_going;
    /* `over` is derived from the restored board, never trusted from the
     * snapshot: a full locked board with a stale 0 must not be stuck. */
    game->over = den_ui_game2048_is_over(game);
    game->rng.state = rng_state;
    refresh_text(game);
    return 1u;
}

void den_ui_game2048_rotate(den_ui_game2048 *game, int32_t delta)
{
    int32_t steps;

    if (game == NULL)
    {
        return;
    }
    if (game->aim >= 4u)
    {
        game->aim = (uint8_t)DEN_UI_2048_UP;
    }
    steps = delta;
    if (steps > 3)
    {
        steps = 3;
    }
    else if (steps < -3)
    {
        steps = -3;
    }
    while (steps > 0)
    {
        game->aim = (uint8_t)((game->aim + 1u) & 3u);
        steps--;
    }
    while (steps < 0)
    {
        game->aim = (uint8_t)((game->aim + DEN_UI_2048_SIDE - 1u) & 3u);
        steps++;
    }
}

uint8_t den_ui_game2048_move(den_ui_game2048 *game, den_ui_2048_dir dir)
{
    uint32_t line;
    uint8_t changed = 0u;

    if ((game == NULL) || ((uint32_t)dir >= DEN_UI_2048_SIDE))
    {
        return 0u;
    }
    if (game->over != 0u)
    {
        return 0u;
    }

    for (line = 0u; line < DEN_UI_2048_SIDE; line++)
    {
        uint8_t packed[DEN_UI_2048_SIDE];
        uint32_t base;
        int32_t step;
        uint32_t k;
        uint32_t count = 0u;

        switch (dir)
        {
        case DEN_UI_2048_LEFT:
            base = line * DEN_UI_2048_SIDE;
            step = 1;
            break;
        case DEN_UI_2048_RIGHT:
            base = (line * DEN_UI_2048_SIDE) + (DEN_UI_2048_SIDE - 1u);
            step = -1;
            break;
        case DEN_UI_2048_UP:
            base = line;
            step = (int32_t)DEN_UI_2048_SIDE;
            break;
        case DEN_UI_2048_DOWN:
        default:
            base = line + ((DEN_UI_2048_SIDE - 1u) * DEN_UI_2048_SIDE);
            step = -(int32_t)DEN_UI_2048_SIDE;
            break;
        }

        for (k = 0u; k < DEN_UI_2048_SIDE; k++)
        {
            int32_t idx = (int32_t)base + ((int32_t)k * step);
            uint8_t v = game->tiles[(uint32_t)idx];

            if (v != 0u)
            {
                packed[count] = v;
                count++;
            }
        }

        /* Merge from the edge the tiles slide toward. A pair at the maximum
         * exponent does not merge: there is no name above 32768 here. */
        {
            uint8_t merged[DEN_UI_2048_SIDE];
            uint32_t m = 0u;
            uint32_t j = 0u;

            while (j < count)
            {
                if (((j + 1u) < count) && (packed[j + 1u] == packed[j]) &&
                    (packed[j] < DEN_UI_2048_MAX_EXP))
                {
                    uint8_t ne = (uint8_t)(packed[j] + 1u);

                    merged[m] = ne;
                    m++;
                    game->score += (uint32_t)1u << ne;
                    j += 2u;
                }
                else
                {
                    merged[m] = packed[j];
                    m++;
                    j++;
                }
            }
            for (k = 0u; k < DEN_UI_2048_SIDE; k++)
            {
                packed[k] = (k < m) ? merged[k] : 0u;
            }
        }

        for (k = 0u; k < DEN_UI_2048_SIDE; k++)
        {
            int32_t idx = (int32_t)base + ((int32_t)k * step);

            if (game->tiles[(uint32_t)idx] != packed[k])
            {
                changed = 1u;
            }
            game->tiles[(uint32_t)idx] = packed[k];
        }
    }

    if (changed == 0u)
    {
        return 0u;
    }
    spawn_tile(game);
    finish_move(game);
    return 1u;
}

void den_ui_game2048_press_center(den_ui_game2048 *game)
{
    if (game == NULL)
    {
        return;
    }
    if (game->over != 0u)
    {
        uint32_t best = game->best;

        den_ui_game2048_new_game(game, den_ui_game_rng_next(&game->rng));
        game->best = best;
        refresh_text(game);
        return;
    }
    if ((game->won != 0u) && (game->keep_going == 0u))
    {
        game->keep_going = 1u;
        game->won = 0u;
        return;
    }
    if (game->aim >= DEN_UI_2048_SIDE)
    {
        game->aim = (uint8_t)DEN_UI_2048_UP;
    }
    (void)den_ui_game2048_move(game, (den_ui_2048_dir)game->aim);
}

uint8_t den_ui_game2048_is_over(const den_ui_game2048 *game)
{
    uint32_t i;

    if (game == NULL)
    {
        return 1u;
    }
    for (i = 0u; i < DEN_UI_2048_CELLS; i++)
    {
        uint32_t col;
        uint32_t row;

        if (game->tiles[i] == 0u)
        {
            return 0u;
        }
        /* Column and row by counted subtraction (column = i - row*4), so no
         * divide is needed to ask about the neighbours to the right and
         * below. */
        row = 0u;
        col = i;
        while (col >= DEN_UI_2048_SIDE)
        {
            col -= DEN_UI_2048_SIDE;
            row++;
        }
        if (col + 1u < DEN_UI_2048_SIDE)
        {
            if (game->tiles[i + 1u] == game->tiles[i])
            {
                return 0u;
            }
        }
        if (row + 1u < DEN_UI_2048_SIDE)
        {
            if (game->tiles[i + DEN_UI_2048_SIDE] == game->tiles[i])
            {
                return 0u;
            }
        }
    }
    return 1u;
}

static void draw_status(den_ui_frame *frame, const den_ui_game2048 *game)
{
    char line[56];
    uint32_t len = 0u;
    uint32_t w;
    uint16_t x;

    line[0] = '\0';
    if (game->over != 0u)
    {
        den_ui_games_append(line, sizeof(line), &len,
                            "No moves left - Centre: new game");
    }
    else if (game->won != 0u)
    {
        den_ui_games_append(line, sizeof(line), &len,
                            "2048! Centre keeps going");
    }
    else
    {
        den_ui_games_append(line, sizeof(line), &len, "Aim ");
        if (game->aim < 4u)
        {
            den_ui_games_append(line, sizeof(line), &len, aim_names[game->aim]);
        }
        den_ui_games_append(line, sizeof(line), &len,
                            " - Centre slides");
    }
    w = den_ui_type_width(DEN_UI_META, line);
    x = (w < DEN_FB_W) ? (uint16_t)((DEN_FB_W - w) >> 1) : DEN_UI_MARGIN;
    (void)den_ui_type_draw(frame, DEN_UI_META, x, G2048_FOOTER_Y, line,
                           DEN_UI_MUTED);
}

den_err den_ui_game2048_draw(den_ui_frame *frame, const den_ui_game2048 *game)
{
    den_ui_rect full;
    uint32_t i;

    if ((frame == NULL) || (game == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (frame->fb == NULL)
    {
        return DEN_ERR_STATE;
    }

    full.x = 0u;
    full.y = 0u;
    full.w = DEN_FB_W;
    full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);

    den_ui_albums_draw_header(frame, "2048", game->score_text,
                              DEN_UI_ROOM_QUIET);

    for (i = 0u; i < DEN_UI_2048_CELLS; i++)
    {
        uint32_t col = i & 3u;
        uint32_t row = i >> 2;
        uint16_t x = (uint16_t)(G2048_X0 + (col * (G2048_CELL + G2048_GAP)));
        uint16_t y = (uint16_t)(G2048_Y0 + (row * (G2048_CELL + G2048_GAP)));
        uint8_t exp = game->tiles[i];
        den_ui_rect cell;

        cell.x = x;
        cell.y = y;
        cell.w = G2048_CELL;
        cell.h = G2048_CELL;
        if (exp == 0u)
        {
            (void)den_ui_fill(frame, cell, DEN_UI_HAIRLINE_ROLE);
            continue;
        }
        {
            /* A warm ramp from the ground to ink by exponent: the value is
             * readable from the shade before the number is. Division-free:
             * each step is a fixed subtract per channel. */
            uint8_t e = (exp > DEN_UI_2048_MAX_EXP) ? DEN_UI_2048_MAX_EXP
                                                    : exp;
            uint8_t r = (uint8_t)(216u - ((uint32_t)e * 13u));
            uint8_t g = (uint8_t)(208u - ((uint32_t)e * 13u));
            uint8_t b = (uint8_t)(192u - ((uint32_t)e * 12u));
            den_rgb565 fill = rgb888_to_565(r, g, b);
            const char *text = tile_text[e - 1u];
            /* Four digits and more (1024 up) take the smaller size: the
             * name size would run past a 40 px cell. */
            den_ui_style style = (e >= 10u) ? DEN_UI_BODY : DEN_UI_NAME;
            uint32_t tw = den_ui_type_width(style, text);
            uint16_t tx = (tw < G2048_CELL)
                              ? (uint16_t)(x + ((G2048_CELL - tw) >> 1))
                              : (uint16_t)(x + 1u);

            den_ui_frame_fill_clipped_rgb(frame, x, y, G2048_CELL,
                                          G2048_CELL, fill);
            (void)den_ui_type_draw(frame, style, tx,
                                   (int16_t)(y + 27u), text,
                                   (e >= 6u) ? DEN_UI_GROUND : DEN_UI_INK);
        }
    }

    /* The aim, drawn where it points: one accent bar on the edge the next
     * Centre press slides toward. */
    if ((game->over == 0u) && (game->aim < 4u))
    {
        den_ui_rect bar;

        bar.w = 3u;
        bar.h = 3u;
        switch ((den_ui_2048_dir)game->aim)
        {
        case DEN_UI_2048_LEFT:
            bar.x = (uint16_t)(G2048_X0 - G2048_AIM_BAR);
            bar.y = G2048_Y0;
            bar.h = G2048_GRID_W;
            break;
        case DEN_UI_2048_RIGHT:
            bar.x = (uint16_t)(G2048_X0 + G2048_GRID_W + G2048_AIM_BAR - 3u);
            bar.y = G2048_Y0;
            bar.h = G2048_GRID_W;
            break;
        case DEN_UI_2048_UP:
            bar.x = G2048_X0;
            bar.y = (uint16_t)(G2048_Y0 - G2048_AIM_BAR);
            bar.w = G2048_GRID_W;
            break;
        case DEN_UI_2048_DOWN:
        default:
            bar.x = G2048_X0;
            bar.y = (uint16_t)(G2048_Y0 + G2048_GRID_W + G2048_AIM_BAR - 3u);
            bar.w = G2048_GRID_W;
            break;
        }
        (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
    }

    draw_status(frame, game);
    return DEN_OK;
}
