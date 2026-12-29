/* den_ui_snake.h — Snake, a click-wheel game on the 320x240 museum panel.
 *
 * The board is 20 columns by 14 rows.  The wheel queues quarter turns, Centre
 * pauses/resumes (or deals again after a collision), and Play boosts one step
 * or deals again after game over.  `wrap_walls` selects classic walls (0) or
 * portal walls (1); `still` suppresses the small head motion when set.
 *
 * Body cells are row-major indices, head first.  All arithmetic is integer
 * only: coordinate recovery uses counted subtraction, random rejection uses a
 * power-of-two mask, and decimal text uses den_ui_games_fmt_u32.
 */
#ifndef DEN_UI_SNAKE_H_INCLUDED
#define DEN_UI_SNAKE_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_frame.h"
#include "den_ui_games.h"

#define DEN_UI_SNAKE_COLS 20u
#define DEN_UI_SNAKE_ROWS 14u
#define DEN_UI_SNAKE_CELLS_MAX (DEN_UI_SNAKE_COLS * DEN_UI_SNAKE_ROWS)
#define DEN_UI_SNAKE_CELL_PX 12u
#define DEN_UI_SNAKE_INITIAL_LENGTH 3u
#define DEN_UI_SNAKE_QUEUE_MAX 3u
#define DEN_UI_SNAKE_START_MS 180u
#define DEN_UI_SNAKE_MIN_MS 85u
#define DEN_UI_SNAKE_NO_FOOD 0xFFu

#define DEN_UI_SNAKE_SNAP_WRAP 0x01u
#define DEN_UI_SNAKE_SNAP_OVER 0x02u
#define DEN_UI_SNAKE_SNAP_PAUSED 0x04u
#define DEN_UI_SNAKE_SNAP_STILL 0x08u
#define DEN_UI_SNAKE_SNAP_QUEUE_SHIFT 4u
#define DEN_UI_SNAKE_SNAP_QUEUE_MASK 0x70u

typedef enum den_ui_snake_direction
{
    DEN_UI_SNAKE_UP = 0,
    DEN_UI_SNAKE_RIGHT,
    DEN_UI_SNAKE_DOWN,
    DEN_UI_SNAKE_LEFT
} den_ui_snake_direction;

typedef struct den_ui_snake
{
    uint16_t cells[DEN_UI_SNAKE_CELLS_MAX]; /* head first, row-major indices */
    uint16_t length;                        /* 1..280 */
    uint16_t accumulator;                   /* remainder below the current step */
    uint32_t score;
    uint32_t best;                          /* retained by new_game */
    den_ui_game_rng rng;
    uint8_t dir;                            /* den_ui_snake_direction */
    uint8_t next_dir;                       /* first queued turn, or dir */
    uint8_t food_x;
    uint8_t food_y;                         /* 0xFF,0xFF only on a full board */
    uint8_t queue[DEN_UI_SNAKE_QUEUE_MAX];  /* pending turns, oldest first */
    uint8_t queue_count;                    /* 0..3 */
    uint8_t wrap_walls;                     /* 0 classic, 1 portal */
    uint8_t over;
    uint8_t paused;
    uint8_t still;                          /* 0 animations, 1 reduced motion */
    uint8_t motion;
    char status_text[16];                   /* "Score 12" / "Over 24" */
    char score_text[20];
    char best_text[20];
} den_ui_snake;

/* Fixed-size little-endian snapshot, exactly 320 bytes.  Multi-byte values
 * are byte arrays rather than host-endian integers.
 *
 * A row-major index needs nine bits (there are 280 cells), so cells stores
 * indices 0..253 directly.  0xFE marks indices 254..269 and 0xFF marks
 * 270..279; their four-bit offsets are packed consecutively, two per byte,
 * in overflow.  Thus even a full board fits without truncating coordinates.
 * flags holds wrap/over/paused/still in bits 0..3 and queue_count in bits 4..6.
 */
typedef struct den_ui_snake_snapshot
{
    uint8_t magic[2];       /* 'S', 'N' */
    uint8_t version;        /* 1 */
    uint8_t flags;
    uint8_t dir;
    uint8_t next_dir;
    uint8_t food_x;
    uint8_t food_y;
    uint8_t length_le[2];
    uint8_t score_le[4];
    uint8_t best_le[4];
    uint8_t rng_le[4];
    uint8_t queue[DEN_UI_SNAKE_QUEUE_MAX];
    uint8_t accumulator_le[2];
    uint8_t cells[DEN_UI_SNAKE_CELLS_MAX];
    uint8_t overflow[13];   /* 26 four-bit offsets, at most one per special cell */
} den_ui_snake_snapshot;

/* Start a fresh session.  new_game keeps best, wrap_walls and still. */
void den_ui_snake_init(den_ui_snake *game, uint32_t seed);
void den_ui_snake_new_game(den_ui_snake *game, uint32_t seed);

/* Set portal walls (1) or classic walls (0).  Returns 0 for NULL or an
 * option outside 0..1, and leaves the game unchanged in that case. */
uint8_t den_ui_snake_set_wrap(den_ui_snake *game, uint8_t wrap);

/* Turn one quarter turn clockwise (delta > 0) or counter-clockwise
 * (delta < 0).  Turns are queued, so rapid input cannot become a reversal. */
void den_ui_snake_wheel(den_ui_snake *game, int32_t delta);

/* Queue a direct compass direction.  Repeated directions, 180-degree
 * reversals, a full queue, and input after game over return 0; success returns
 * 1.  The comparison is against the last queued turn, not just the old head
 * direction, which is what makes two quick turns safe. */
uint8_t den_ui_snake_dir(den_ui_snake *game, uint8_t dir);

/* Centre toggles pause/resume, or starts a new game when over. */
void den_ui_snake_press_center(den_ui_snake *game);
/* Play restarts when over, and advances one immediate step while running. */
void den_ui_snake_press_play(den_ui_snake *game);

/* Advance the integer movement accumulator.  Returns 1 exactly when at least
 * one movement/collision step changed the board, otherwise 0. */
uint8_t den_ui_snake_tick(den_ui_snake *game, uint32_t dt_ms);

uint8_t den_ui_snake_is_over(const den_ui_snake *game);
const char *den_ui_snake_status(const den_ui_snake *game);

/* Serialise the current state.  NULL arguments are ignored. */
void den_ui_snake_export(const den_ui_snake *game,
                         den_ui_snake_snapshot *snap);

/* Restore with full validation: magic/version/flags, directions and queue,
 * length 1..280, every coordinate, unique and adjacent body cells, food bounds
 * and separation from the body, score/best consistency, RNG and remainder.
 * An invalid snapshot returns 0 and leaves the game untouched. */
uint8_t den_ui_snake_restore(den_ui_snake *game,
                             const den_ui_snake_snapshot *snap);

/* Draw into a 320x240 frame.  Returns DEN_ERR_ARGUMENT for NULL/invalid state,
 * DEN_ERR_STATE for an unbound framebuffer, and DEN_OK on success. */
den_err den_ui_snake_draw(den_ui_frame *frame, const den_ui_snake *game);

#endif /* DEN_UI_SNAKE_H_INCLUDED */
