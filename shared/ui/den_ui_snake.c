/* den_ui_snake.c — Snake: queued turns, integer ticks, and a small board. */
#include "den_ui_snake.h"
#include "den_ui_albums.h"
#include "den_ui_room.h"
#include "den_ui_type.h"
#define SN_CELL DEN_UI_SNAKE_CELL_PX
#define SN_BOARD_W (DEN_UI_SNAKE_COLS * SN_CELL)
#define SN_BOARD_H (DEN_UI_SNAKE_ROWS * SN_CELL)
#define SN_X0 ((DEN_FB_W - SN_BOARD_W) >> 1)
#define SN_Y0 54u
#define SN_FRAME_X (SN_X0 - 1u)
#define SN_FRAME_Y (SN_Y0 - 1u)
#define SN_FRAME_W (SN_BOARD_W + 2u)
#define SN_FRAME_H (SN_BOARD_H + 2u)
#define SN_SCORE_Y 45u
#define SN_FOOTER_Y 235u
#define SN_SPEED_COUNT 12u
#define SN_SPECIAL_MAX 26u
typedef char sn_snapshot_fits[(sizeof(den_ui_snake_snapshot) <= 320u) ? 1 : -1];
static const uint16_t sn_speed[SN_SPEED_COUNT] = {
    180u, 170u, 160u, 150u, 140u, 130u,
    120u, 110u, 100u, 95u, 90u, 85u
};
static const int8_t sn_dx[4] = {0, 1, 0, -1};
static const int8_t sn_dy[4] = {-1, 0, 1, 0};
static uint8_t sn_opposite(uint8_t dir) { return (uint8_t)((dir + 2u) & 3u); }

/* Recover x/y by counted subtraction: 20 is not a power of two. */
static void sn_index_xy(uint16_t index, uint8_t *x, uint8_t *y) {
    uint16_t n = index, row = 0u;
    while (n >= DEN_UI_SNAKE_COLS)
    {
        n = (uint16_t)(n - DEN_UI_SNAKE_COLS);
        row++;
    }
    *x = (uint8_t)n; *y = (uint8_t)row;
}

static uint16_t sn_xy_index(uint8_t x, uint8_t y) {
    return (uint16_t)((uint32_t)y * DEN_UI_SNAKE_COLS + (uint32_t)x);
}

static void sn_put_le16(uint8_t *dst, uint16_t value) {
    dst[0] = (uint8_t)(value & 0xFFu); dst[1] = (uint8_t)(value >> 8);
}

static uint16_t sn_get_le16(const uint8_t *src) {
    return (uint16_t)((uint32_t)src[0] | ((uint32_t)src[1] << 8));
}

static void sn_put_le32(uint8_t *dst, uint32_t value) {
    dst[0] = (uint8_t)(value & 0xFFu); dst[1] = (uint8_t)(value >> 8);
    dst[2] = (uint8_t)(value >> 16); dst[3] = (uint8_t)(value >> 24);
}

static uint32_t sn_get_le32(const uint8_t *src) {
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}
static void sn_refresh_texts(den_ui_snake *game) {
    char num[12];
    uint32_t len = 0u;
    game->status_text[0] = '\0';
    if (game->over != 0u)
        den_ui_games_append(game->status_text, sizeof(game->status_text), &len,
                            "Over ");
    else if (game->paused != 0u)
        den_ui_games_append(game->status_text, sizeof(game->status_text), &len,
                            "Paused ");
    else
        den_ui_games_append(game->status_text, sizeof(game->status_text), &len,
                            "Score ");
    den_ui_games_fmt_u32(num, sizeof(num), game->score);
    den_ui_games_append(game->status_text, sizeof(game->status_text), &len, num);
    len = 0u;
    game->score_text[0] = '\0';
    den_ui_games_append(game->score_text, sizeof(game->score_text), &len,
                        "Score ");
    den_ui_games_append(game->score_text, sizeof(game->score_text), &len, num);
    den_ui_games_fmt_u32(num, sizeof(num), game->best);
    len = 0u;
    game->best_text[0] = '\0';
    den_ui_games_append(game->best_text, sizeof(game->best_text), &len, "Best ");
    den_ui_games_append(game->best_text, sizeof(game->best_text), &len, num);
}
static uint8_t sn_body_contains(const den_ui_snake *game, uint16_t cell) {
    uint32_t i;
    for (i = 0u; i < (uint32_t)game->length && i < DEN_UI_SNAKE_CELLS_MAX; i++)
        if (game->cells[i] == cell) return 1u;
    return 0u;
}
/* Rejection over a 9-bit mask avoids a divide by 280.  The scan is the
 * deterministic bound when the random candidates keep hitting the body. */
static uint8_t sn_spawn_food(den_ui_snake *game) {
    uint32_t tries;
    uint32_t i;
    for (tries = 0u; tries < 64u; tries++)
    {
        uint32_t candidate = den_ui_game_rng_next(&game->rng) & 0x1FFu;
        if (candidate >= DEN_UI_SNAKE_CELLS_MAX) continue;
        if (sn_body_contains(game, (uint16_t)candidate) != 0u) continue;
        sn_index_xy((uint16_t)candidate, &game->food_x, &game->food_y);
        return 1u;
    }
    for (i = 0u; i < DEN_UI_SNAKE_CELLS_MAX; i++)
    {
        if (sn_body_contains(game, (uint16_t)i) != 0u) continue;
        sn_index_xy((uint16_t)i, &game->food_x, &game->food_y);
        return 1u;
    }
    game->food_x = DEN_UI_SNAKE_NO_FOOD;
    game->food_y = DEN_UI_SNAKE_NO_FOOD;
    return 0u;
}
static void sn_clear_queue(den_ui_snake *game) {
    uint32_t i;
    for (i = 0u; i < DEN_UI_SNAKE_QUEUE_MAX; i++) game->queue[i] = 0u;
    game->queue_count = 0u;
    game->next_dir = game->dir;
}
static void sn_note_motion(den_ui_snake *game) {
    game->motion = (game->still != 0u) ? 0u : (uint8_t)DEN_UI_GAME_STEPS;
}
static uint8_t sn_queue_direction(den_ui_snake *game, uint8_t dir) {
    uint8_t base;
    if (game == NULL || dir > 3u || game->over != 0u) return 0u;
    if (game->queue_count >= DEN_UI_SNAKE_QUEUE_MAX) return 0u;
    base = (game->queue_count == 0u)
               ? game->dir
               : game->queue[game->queue_count - 1u];
    if (base > 3u || dir == base || dir == sn_opposite(base)) return 0u;
    game->queue[game->queue_count] = dir;
    game->queue_count++;
    game->next_dir = game->queue[0];
    sn_note_motion(game);
    return 1u;
}
static void sn_apply_direction(den_ui_snake *game) {
    uint8_t next;
    uint32_t i;
    if (game->queue_count == 0u)
    {
        game->next_dir = game->dir;
        return;
    }
    if (game->queue_count > DEN_UI_SNAKE_QUEUE_MAX)
    {
        sn_clear_queue(game);
        return;
    }
    next = game->queue[0];
    if (next <= 3u && next != game->dir && next != sn_opposite(game->dir))
        game->dir = next;
    for (i = 0u; i + 1u < (uint32_t)game->queue_count; i++)
        game->queue[i] = game->queue[i + 1u];
    game->queue_count--;
    game->queue[game->queue_count] = 0u;
    game->next_dir = (game->queue_count != 0u) ? game->queue[0] : game->dir;
}
static void sn_finish_over(den_ui_snake *game) {
    game->over = 1u;
    game->paused = 0u;
    game->accumulator = 0u;
    sn_clear_queue(game);
    sn_note_motion(game);
    sn_refresh_texts(game);
}
static uint32_t sn_speed_for(uint32_t score) {
    uint8_t i = 0u;
    while (i + 1u < SN_SPEED_COUNT && score > (uint32_t)i) i++;
    return (uint32_t)sn_speed[i];
}
/* One settled movement.  The tail is excluded from collision only when it
 * will actually vacate; eating keeps it and therefore makes it solid. */
static void sn_step(den_ui_snake *game) {
    uint8_t x, y;
    int32_t nx, ny;
    uint16_t new_cell;
    uint16_t old_length, new_length;
    uint32_t i;
    uint8_t eating = 0u;
    if (game->dir > 3u || game->length == 0u ||
        game->length > DEN_UI_SNAKE_CELLS_MAX)
    {
        sn_finish_over(game);
        return;
    }
    sn_apply_direction(game);
    sn_index_xy(game->cells[0], &x, &y);
    nx = (int32_t)x + (int32_t)sn_dx[game->dir];
    ny = (int32_t)y + (int32_t)sn_dy[game->dir];
    if (game->wrap_walls != 0u)
    {
        if (nx < 0) nx = (int32_t)DEN_UI_SNAKE_COLS - 1;
        else if (nx >= (int32_t)DEN_UI_SNAKE_COLS) nx = 0;
        if (ny < 0) ny = (int32_t)DEN_UI_SNAKE_ROWS - 1;
        else if (ny >= (int32_t)DEN_UI_SNAKE_ROWS) ny = 0;
    }
    else if (nx < 0 || ny < 0 || nx >= (int32_t)DEN_UI_SNAKE_COLS ||
             ny >= (int32_t)DEN_UI_SNAKE_ROWS)
    {
        sn_finish_over(game);
        return;
    }
    new_cell = sn_xy_index((uint8_t)nx, (uint8_t)ny);
    if (game->food_x < DEN_UI_SNAKE_COLS && game->food_y < DEN_UI_SNAKE_ROWS &&
        nx == (int32_t)game->food_x && ny == (int32_t)game->food_y)
        eating = 1u;
    for (i = 0u; i < (uint32_t)game->length; i++)
    {
        if (eating == 0u && i + 1u == (uint32_t)game->length) continue;
        if (game->cells[i] == new_cell)
        {
            sn_finish_over(game);
            return;
        }
    }
    old_length = game->length;
    if (eating != 0u && old_length >= DEN_UI_SNAKE_CELLS_MAX)
    {
        sn_finish_over(game);
        return;
    }
    new_length = (uint16_t)(old_length + ((eating != 0u) ? 1u : 0u));
    for (i = (uint32_t)new_length - 1u; i > 0u; i--)
        game->cells[i] = game->cells[i - 1u];
    game->cells[0] = new_cell;
    game->length = new_length;
    if (eating != 0u)
    {
        if (game->score < 0xFFFFFFFFu) game->score++;
        if (game->score > game->best) game->best = game->score;
        if (sn_spawn_food(game) == 0u)
        {
            sn_finish_over(game);
            return;
        }
    }
    sn_note_motion(game);
    sn_refresh_texts(game);
}
void den_ui_snake_new_game(den_ui_snake *game, uint32_t seed) {
    uint32_t i;
    if (game == NULL) return;
    for (i = 0u; i < DEN_UI_SNAKE_CELLS_MAX; i++) game->cells[i] = 0u;
    game->length = DEN_UI_SNAKE_INITIAL_LENGTH;
    game->cells[0] = sn_xy_index(10u, 7u);
    game->cells[1] = sn_xy_index(9u, 7u);
    game->cells[2] = sn_xy_index(8u, 7u);
    game->accumulator = 0u;
    game->score = 0u;
    game->dir = (uint8_t)DEN_UI_SNAKE_RIGHT;
    game->next_dir = game->dir;
    game->food_x = DEN_UI_SNAKE_NO_FOOD;
    game->food_y = DEN_UI_SNAKE_NO_FOOD;
    game->over = 0u;
    game->paused = 0u;
    game->motion = 0u;
    sn_clear_queue(game);
    den_ui_game_rng_seed(&game->rng, seed);
    if (sn_spawn_food(game) == 0u) sn_finish_over(game);
    else sn_refresh_texts(game);
}
void den_ui_snake_init(den_ui_snake *game, uint32_t seed) {
    if (game == NULL) return;
    game->best = 0u;
    game->wrap_walls = 0u;
    game->still = 0u;
    den_ui_snake_new_game(game, seed);
}
uint8_t den_ui_snake_set_wrap(den_ui_snake *game, uint8_t wrap) {
    if (game == NULL || wrap > 1u) return 0u;
    game->wrap_walls = wrap;
    return 1u;
}
uint8_t den_ui_snake_dir(den_ui_snake *game, uint8_t dir) {
    return sn_queue_direction(game, dir);
}
void den_ui_snake_wheel(den_ui_snake *game, int32_t delta) {
    uint8_t base;
    uint8_t next;
    if (game == NULL || delta == 0 || game->over != 0u ||
        game->queue_count >= DEN_UI_SNAKE_QUEUE_MAX)
        return;
    base = (game->queue_count == 0u)
               ? game->dir
               : game->queue[game->queue_count - 1u];
    if (base > 3u) return;
    next = (delta > 0) ? (uint8_t)((base + 1u) & 3u)
                       : (uint8_t)((base + 3u) & 3u);
    (void)den_ui_snake_dir(game, next);
}
void den_ui_snake_press_center(den_ui_snake *game) {
    if (game == NULL) return;
    if (game->over != 0u)
    {
        den_ui_snake_new_game(game, den_ui_game_rng_next(&game->rng));
        return;
    }
    game->paused = (game->paused == 0u) ? 1u : 0u;
    sn_refresh_texts(game);
}
void den_ui_snake_press_play(den_ui_snake *game) {
    if (game == NULL) return;
    if (game->over != 0u)
    {
        den_ui_snake_new_game(game, den_ui_game_rng_next(&game->rng));
        return;
    }
    if (game->paused != 0u) return;
    sn_step(game);
    game->accumulator = 0u;
}
uint8_t den_ui_snake_tick(den_ui_snake *game, uint32_t dt_ms) {
    uint32_t total;
    uint32_t step;
    uint8_t changed = 0u;
    if (game == NULL || game->over != 0u || game->paused != 0u) return 0u;
    if (game->motion > 0u) game->motion--;
    total = (uint32_t)game->accumulator + dt_ms;
    if (total < (uint32_t)game->accumulator) total = 0xFFFFFFFFu;
    while (game->over == 0u)
    {
        step = sn_speed_for(game->score);
        if (total < step) break;
        total -= step;
        sn_step(game);
        changed = 1u;
    }
    game->accumulator = (game->over != 0u) ? 0u : (uint16_t)total;
    return changed;
}
uint8_t den_ui_snake_is_over(const den_ui_snake *game) {
    return (game != NULL && game->over != 0u) ? 1u : 0u;
}
const char *den_ui_snake_status(const den_ui_snake *game) {
    return (game == NULL) ? "" : game->status_text;
}
/* --- fixed-size snapshot ------------------------------------------------- */
static uint8_t sn_snapshot_cell(const den_ui_snake_snapshot *snap,
                                uint32_t position, uint32_t *extra,
                                uint16_t *out) {
    uint8_t code = snap->cells[position];
    uint8_t packed;
    uint8_t nibble;
    if (code < 0xFEu)
    {
        *out = (uint16_t)code;
        return 1u;
    }
    if (*extra >= SN_SPECIAL_MAX) return 0u;
    packed = snap->overflow[(*extra) >> 1];
    nibble = ((*extra & 1u) != 0u) ? (uint8_t)(packed >> 4)
                                   : (uint8_t)(packed & 0x0Fu);
    if (code == 0xFEu)
        *out = (uint16_t)(254u + (uint32_t)nibble);
    else
    {
        if (nibble > 9u) return 0u;
        *out = (uint16_t)(270u + (uint32_t)nibble);
    }
    *extra = *extra + 1u;
    return 1u;
}
static uint8_t sn_body_adjacent(uint16_t a, uint16_t b, uint8_t wrap) {
    uint8_t ax, ay, bx, by;
    int32_t dx, dy;
    sn_index_xy(a, &ax, &ay);
    sn_index_xy(b, &bx, &by);
    dx = (int32_t)bx - (int32_t)ax;
    dy = (int32_t)by - (int32_t)ay;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    if (wrap != 0u)
    {
        if (dx == (int32_t)DEN_UI_SNAKE_COLS - 1) dx = 1;
        if (dy == (int32_t)DEN_UI_SNAKE_ROWS - 1) dy = 1;
    }
    return ((dx == 1 && dy == 0) || (dx == 0 && dy == 1)) ? 1u : 0u;
}
static uint8_t sn_snapshot_valid(const den_ui_snake_snapshot *snap,
                                 uint16_t *decoded) {
    uint32_t i, j;
    uint32_t extra = 0u;
    uint16_t length;
    uint32_t score, best, rng, accumulator;
    uint8_t queue_count;
    uint8_t previous;
    if (snap == NULL || decoded == NULL) return 0u;
    for (i = 0u; i < DEN_UI_SNAKE_CELLS_MAX; i++) decoded[i] = 0u;
    if (snap->magic[0] != (uint8_t)'S' || snap->magic[1] != (uint8_t)'N')
        return 0u;
    if (snap->version != 1u || (snap->flags & 0x80u) != 0u) return 0u;
    if (snap->dir > 3u || snap->next_dir > 3u) return 0u;
    queue_count = (uint8_t)((snap->flags & DEN_UI_SNAKE_SNAP_QUEUE_MASK) >>
                            DEN_UI_SNAKE_SNAP_QUEUE_SHIFT);
    if (queue_count > DEN_UI_SNAKE_QUEUE_MAX) return 0u;
    if ((queue_count == 0u && snap->next_dir != snap->dir) ||
        (queue_count != 0u && snap->next_dir != snap->queue[0]))
        return 0u;
    for (i = 0u; i < DEN_UI_SNAKE_QUEUE_MAX; i++)
    {
        if (i >= (uint32_t)queue_count)
        {
            if (snap->queue[i] != 0u) return 0u;
            continue;
        }
        if (snap->queue[i] > 3u) return 0u;
        previous = (i == 0u) ? snap->dir : snap->queue[i - 1u];
        if (snap->queue[i] == previous ||
            snap->queue[i] == sn_opposite(previous))
            return 0u;
    }
    length = sn_get_le16(snap->length_le);
    if (length == 0u || length > DEN_UI_SNAKE_CELLS_MAX) return 0u;
    score = sn_get_le32(snap->score_le);
    best = sn_get_le32(snap->best_le);
    rng = sn_get_le32(snap->rng_le);
    accumulator = (uint32_t)sn_get_le16(snap->accumulator_le);
    if (best < score || rng == 0u || accumulator >= sn_speed_for(score))
        return 0u;
    for (i = 0u; i < (uint32_t)length; i++)
    {
        if (sn_snapshot_cell(snap, i, &extra, &decoded[i]) == 0u) return 0u;
        if (decoded[i] >= DEN_UI_SNAKE_CELLS_MAX) return 0u;
        for (j = 0u; j < i; j++)
            if (decoded[j] == decoded[i]) return 0u;
        /* The wall option can change after a portal segment was made. */
        if (i > 0u && sn_body_adjacent(decoded[i - 1u], decoded[i], 0u) == 0u &&
            sn_body_adjacent(decoded[i - 1u], decoded[i], 1u) == 0u)
            return 0u;
    }
    for (i = (uint32_t)length; i < DEN_UI_SNAKE_CELLS_MAX; i++)
        if (snap->cells[i] != 0u) return 0u;
    for (i = extra; i < SN_SPECIAL_MAX; i++)
    {
        uint8_t packed = snap->overflow[i >> 1];
        uint8_t nibble = ((i & 1u) != 0u) ? (uint8_t)(packed >> 4)
                                          : (uint8_t)(packed & 0x0Fu);
        if (nibble != 0u) return 0u;
    }
    if (snap->food_x == DEN_UI_SNAKE_NO_FOOD ||
        snap->food_y == DEN_UI_SNAKE_NO_FOOD)
    {
        if (snap->food_x != DEN_UI_SNAKE_NO_FOOD ||
            snap->food_y != DEN_UI_SNAKE_NO_FOOD ||
            length != DEN_UI_SNAKE_CELLS_MAX ||
            (snap->flags & DEN_UI_SNAKE_SNAP_OVER) == 0u)
            return 0u;
    }
    else
    {
        uint16_t food;
        if (snap->food_x >= DEN_UI_SNAKE_COLS ||
            snap->food_y >= DEN_UI_SNAKE_ROWS)
            return 0u;
        food = sn_xy_index(snap->food_x, snap->food_y);
        for (i = 0u; i < (uint32_t)length; i++)
            if (decoded[i] == food) return 0u;
    }
    return 1u;
}
void den_ui_snake_export(const den_ui_snake *game,
                         den_ui_snake_snapshot *snap) {
    uint32_t i;
    uint32_t extra = 0u;
    uint16_t length;
    uint8_t queue_count;
    uint8_t valid;
    uint8_t *bytes;
    if (game == NULL || snap == NULL) return;
    bytes = (uint8_t *)snap;
    for (i = 0u; i < (uint32_t)sizeof(*snap); i++) bytes[i] = 0u;
    length = game->length;
    valid = (length > 0u && length <= DEN_UI_SNAKE_CELLS_MAX &&
             game->queue_count <= DEN_UI_SNAKE_QUEUE_MAX) ? 1u : 0u;
    queue_count = (game->queue_count <= DEN_UI_SNAKE_QUEUE_MAX)
                      ? game->queue_count : 0u;
    snap->magic[0] = (uint8_t)'S';
    snap->magic[1] = (uint8_t)'N';
    snap->version = 1u;
    snap->flags = (uint8_t)((game->wrap_walls != 0u ? DEN_UI_SNAKE_SNAP_WRAP : 0u) |
                            (game->over != 0u ? DEN_UI_SNAKE_SNAP_OVER : 0u) |
                            (game->paused != 0u ? DEN_UI_SNAKE_SNAP_PAUSED : 0u) |
                            (game->still != 0u ? DEN_UI_SNAKE_SNAP_STILL : 0u) |
                            (uint8_t)(queue_count << DEN_UI_SNAKE_SNAP_QUEUE_SHIFT));
    snap->dir = game->dir;
    snap->next_dir = game->next_dir;
    snap->food_x = game->food_x;
    snap->food_y = game->food_y;
    sn_put_le16(snap->length_le, length);
    sn_put_le32(snap->score_le, game->score);
    sn_put_le32(snap->best_le, game->best);
    sn_put_le32(snap->rng_le, game->rng.state);
    sn_put_le16(snap->accumulator_le, game->accumulator);
    for (i = 0u; i < DEN_UI_SNAKE_QUEUE_MAX; i++)
        if (i < (uint32_t)queue_count) snap->queue[i] = game->queue[i];
    if (valid != 0u)
    {
        for (i = 0u; i < (uint32_t)length; i++)
        {
            uint16_t cell = game->cells[i];
            uint8_t code;
            uint8_t nibble = 0u;
            if (cell >= DEN_UI_SNAKE_CELLS_MAX)
            {
                valid = 0u;
                break;
            }
            if (cell < 254u)
            {
                code = (uint8_t)cell;
            }
            else
            {
                if (extra >= SN_SPECIAL_MAX)
                {
                    valid = 0u;
                    break;
                }
                if (cell < 270u)
                {
                    code = 0xFEu;
                    nibble = (uint8_t)(cell - 254u);
                }
                else
                {
                    code = 0xFFu;
                    nibble = (uint8_t)(cell - 270u);
                }
                if ((extra & 1u) == 0u)
                    snap->overflow[extra >> 1] = nibble;
                else
                    snap->overflow[extra >> 1] |= (uint8_t)(nibble << 4);
                extra++;
            }
            snap->cells[i] = code;
        }
    }
    if (valid == 0u)
    {
        snap->length_le[0] = 0u;
        snap->length_le[1] = 0u;
    }
}
uint8_t den_ui_snake_restore(den_ui_snake *game,
                             const den_ui_snake_snapshot *snap) {
    uint16_t decoded[DEN_UI_SNAKE_CELLS_MAX];
    uint32_t i;
    uint8_t queue_count;
    if (game == NULL || snap == NULL) return 0u;
    if (sn_snapshot_valid(snap, decoded) == 0u) return 0u;
    for (i = 0u; i < DEN_UI_SNAKE_CELLS_MAX; i++) game->cells[i] = decoded[i];
    game->length = sn_get_le16(snap->length_le);
    game->accumulator = sn_get_le16(snap->accumulator_le);
    game->score = sn_get_le32(snap->score_le);
    game->best = sn_get_le32(snap->best_le);
    game->rng.state = sn_get_le32(snap->rng_le);
    game->dir = snap->dir;
    game->next_dir = snap->next_dir;
    game->food_x = snap->food_x;
    game->food_y = snap->food_y;
    queue_count = (uint8_t)((snap->flags & DEN_UI_SNAKE_SNAP_QUEUE_MASK) >>
                            DEN_UI_SNAKE_SNAP_QUEUE_SHIFT);
    game->queue_count = queue_count;
    for (i = 0u; i < DEN_UI_SNAKE_QUEUE_MAX; i++) game->queue[i] = snap->queue[i];
    game->wrap_walls = (snap->flags & DEN_UI_SNAKE_SNAP_WRAP) != 0u ? 1u : 0u;
    game->over = (snap->flags & DEN_UI_SNAKE_SNAP_OVER) != 0u ? 1u : 0u;
    game->paused = (snap->flags & DEN_UI_SNAKE_SNAP_PAUSED) != 0u ? 1u : 0u;
    game->still = (snap->flags & DEN_UI_SNAKE_SNAP_STILL) != 0u ? 1u : 0u;
    game->motion = 0u;
    sn_refresh_texts(game);
    return 1u;
}
/* --- drawing -------------------------------------------------------------- */
static void sn_draw_block(den_ui_frame *frame, uint16_t cell,
                          den_ui_role role, uint8_t inset) {
    uint8_t x, y;
    den_ui_rect r;
    sn_index_xy(cell, &x, &y);
    r.x = (uint16_t)(SN_X0 + (uint32_t)x * SN_CELL + (uint32_t)inset);
    r.y = (uint16_t)(SN_Y0 + (uint32_t)y * SN_CELL + (uint32_t)inset);
    r.w = (uint16_t)(SN_CELL - 2u * (uint32_t)inset);
    r.h = r.w;
    (void)den_ui_fill(frame, r, role);
}
den_err den_ui_snake_draw(den_ui_frame *frame, const den_ui_snake *game) {
    den_ui_rect full;
    den_ui_rect line;
    uint32_t i;
    uint32_t width;
    const char *hint;
    if (frame == NULL || game == NULL) return DEN_ERR_ARGUMENT;
    if (frame->fb == NULL) return DEN_ERR_STATE;
    if (game->length == 0u || game->length > DEN_UI_SNAKE_CELLS_MAX)
        return DEN_ERR_ARGUMENT;
    for (i = 0u; i < (uint32_t)game->length; i++)
        if (game->cells[i] >= DEN_UI_SNAKE_CELLS_MAX) return DEN_ERR_ARGUMENT;
    if ((game->food_x == DEN_UI_SNAKE_NO_FOOD) !=
        (game->food_y == DEN_UI_SNAKE_NO_FOOD))
        return DEN_ERR_ARGUMENT;
    if (game->food_x == DEN_UI_SNAKE_NO_FOOD &&
        (game->length != DEN_UI_SNAKE_CELLS_MAX || game->over == 0u))
        return DEN_ERR_ARGUMENT;
    if (game->food_x != DEN_UI_SNAKE_NO_FOOD &&
        (game->food_x >= DEN_UI_SNAKE_COLS || game->food_y >= DEN_UI_SNAKE_ROWS))
        return DEN_ERR_ARGUMENT;
    full.x = 0u;
    full.y = 0u;
    full.w = DEN_FB_W;
    full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);
    den_ui_albums_draw_header(frame, "Snake", game->status_text,
                              DEN_UI_ROOM_QUIET);
    (void)den_ui_type_draw(frame, DEN_UI_META, SN_X0, (int16_t)SN_SCORE_Y,
                           game->score_text, DEN_UI_MUTED);
    width = den_ui_type_width(DEN_UI_META, game->best_text);
    (void)den_ui_type_draw(frame, DEN_UI_META,
                           (uint16_t)(SN_X0 + SN_BOARD_W -
                                      ((width < SN_BOARD_W) ? width : 0u)),
                           (int16_t)SN_SCORE_Y, game->best_text, DEN_UI_MUTED);
    if (game->food_x != DEN_UI_SNAKE_NO_FOOD)
        sn_draw_block(frame, sn_xy_index(game->food_x, game->food_y),
                      DEN_UI_ACCENT, 4u);
    for (i = (uint32_t)game->length; i > 0u; i--)
    {
        uint32_t at = i - 1u;
        den_ui_role role = (at == 0u) ? DEN_UI_ACCENT : DEN_UI_INK;
        uint8_t inset = (uint8_t)((at == 0u && game->motion != 0u &&
                                   game->still == 0u) ? 0u : 1u);
        sn_draw_block(frame, game->cells[at], role, inset);
    }
    (void)den_ui_hairline(frame, SN_FRAME_X, SN_FRAME_Y, SN_FRAME_W);
    (void)den_ui_hairline(frame, SN_FRAME_X,
                          (uint16_t)(SN_FRAME_Y + SN_FRAME_H - 1u), SN_FRAME_W);
    line.x = SN_FRAME_X;
    line.y = SN_FRAME_Y;
    line.w = 1u;
    line.h = SN_FRAME_H;
    (void)den_ui_fill(frame, line, DEN_UI_HAIRLINE_ROLE);
    line.x = (uint16_t)(SN_FRAME_X + SN_FRAME_W - 1u);
    (void)den_ui_fill(frame, line, DEN_UI_HAIRLINE_ROLE);
    if (game->over != 0u) hint = "Centre or Play: new game · Hold Centre: options";
    else if (game->paused != 0u) hint = "Centre: resume · Hold Centre: options";
    else if (game->wrap_walls != 0u) hint = "Wheel: turn  Play: boost · Hold Centre: options";
    else hint = "Wheel: turn  Centre: pause · Hold Centre: options";
    den_ui_type_draw_centered(frame, DEN_UI_META, (int16_t)SN_FOOTER_Y,
                              hint, DEN_UI_MUTED);
    return DEN_OK;
}
