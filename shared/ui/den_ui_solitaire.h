/* den_ui_solitaire.h — Klondike solitaire (§4.1's card game), wheel-controlled.
 *
 * The wheel walks a flat list of stops in reading order: Stock, Waste (when
 * it holds cards), the four Foundations, then each Tableau column — one stop
 * per face-up card, top of the fan first, so a whole face-up run is reachable
 * by turning. Centre on the Stock draws (or recycles the Waste); Centre on a
 * card picks it up — a tableau stop picks up the whole face-up run below it —
 * and Centre on a legal destination places it. Centre on the source pile puts
 * the run back. Play quick-sends the cursor card to its Foundation. Menu
 * cancels a hold first (den_ui_solitaire_cancel_hold), so it never leaves the
 * game with cards in hand.
 *
 * Rules are classic Klondike: tableau builds down in alternating colours,
 * empty columns take a King only, foundations build up from the Ace in suit,
 * and a newly exposed tableau card flips automatically. Draw-1 or Draw-3 is
 * the `draw_three` option (the router's overlay toggles the field). The game
 * is won when all four foundations hold thirteen cards.
 *
 * A card byte is (suit << 4) | rank, rank 1..13, suit 0..3 (spades, hearts,
 * diamonds, clubs); 0 is an empty slot. Hearts and diamonds are the red
 * suits. No float and no divide anywhere: the shuffle rejects against a
 * mask, the fan compression counts down by subtraction, and every counter is
 * formatted with den_ui_games_fmt_u32.
 */
#ifndef DEN_UI_SOLITAIRE_H_INCLUDED
#define DEN_UI_SOLITAIRE_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_frame.h"
#include "den_ui_games.h"

#define DEN_UI_SOLITAIRE_COLS 7u
#define DEN_UI_SOLITAIRE_COL_MAX 19u  /* 6 face-down + a 13-card run */
#define DEN_UI_SOLITAIRE_STOCK_MAX 24u
#define DEN_UI_SOLITAIRE_WASTE_MAX 24u
#define DEN_UI_SOLITAIRE_FOUNDATIONS 4u

/* Cursor and hold locations share one encoding. */
typedef enum den_ui_solitaire_pile
{
    DEN_UI_SOL_PILE_STOCK = 0,
    DEN_UI_SOL_PILE_WASTE,
    DEN_UI_SOL_PILE_FOUNDATION, /* where is the suit, 0..3 */
    DEN_UI_SOL_PILE_TABLEAU     /* where is the column, card is the index */
} den_ui_solitaire_pile;

typedef struct den_ui_solitaire
{
    uint8_t stock[DEN_UI_SOLITAIRE_STOCK_MAX]; /* top is stock[count-1] */
    uint8_t waste[DEN_UI_SOLITAIRE_WASTE_MAX]; /* top is waste[count-1] */
    uint8_t tab[DEN_UI_SOLITAIRE_COLS][DEN_UI_SOLITAIRE_COL_MAX];
    uint8_t foundation[DEN_UI_SOLITAIRE_FOUNDATIONS]; /* cards per suit */
    uint8_t stock_count;
    uint8_t waste_count;
    uint8_t tab_count[DEN_UI_SOLITAIRE_COLS];
    uint8_t tab_faceup[DEN_UI_SOLITAIRE_COLS]; /* face-up suffix length */
    uint32_t score;
    uint32_t moves;
    uint8_t cur_kind;  /* den_ui_solitaire_pile */
    uint8_t cur_where; /* suit or column; 0 for stock/waste */
    uint8_t cur_card;  /* card index within a tableau column */
    uint8_t held;      /* 1 when a card or run is in hand */
    uint8_t held_kind; /* den_ui_solitaire_pile, valid when held != 0 */
    uint8_t held_where;
    uint8_t held_card;
    uint8_t draw_three; /* option: draw 3 instead of 1 */
    uint8_t won;
    uint8_t still;
    uint8_t motion;
    den_ui_game_rng rng;
    char status_text[12]; /* "12 / 52" or "Won", for the Games list row */
    char score_text[36];  /* "Score 120  Moves 34" */
} den_ui_solitaire;

/* Fixed-size little-endian snapshot: every multi-byte value is stored as
 * explicit little-endian bytes, so the layout is identical on any host.
 * 220 bytes, under the 256-byte budget. */
typedef struct den_ui_solitaire_snapshot
{
    uint8_t magic[2];     /* 'S', 'L' */
    uint8_t version;      /* 1 */
    uint8_t flags;        /* bit 0: draw_three */
    uint8_t cur_kind;
    uint8_t cur_where;
    uint8_t cur_card;
    uint8_t stock_count;
    uint8_t waste_count;
    uint8_t foundation[DEN_UI_SOLITAIRE_FOUNDATIONS];
    uint8_t tab_count[DEN_UI_SOLITAIRE_COLS];
    uint8_t tab_faceup[DEN_UI_SOLITAIRE_COLS];
    uint8_t stock[DEN_UI_SOLITAIRE_STOCK_MAX];
    uint8_t waste[DEN_UI_SOLITAIRE_WASTE_MAX];
    uint8_t tab[DEN_UI_SOLITAIRE_COLS][DEN_UI_SOLITAIRE_COL_MAX];
    uint8_t score_le[4];
    uint8_t moves_le[4];
    uint8_t rng_le[4];
} den_ui_solitaire_snapshot;

/* Start a session and deal a game from `seed`. init also clears the options;
 * new_game keeps them (a restart within one session). */
void den_ui_solitaire_init(den_ui_solitaire *game, uint32_t seed);
void den_ui_solitaire_new_game(den_ui_solitaire *game, uint32_t seed);

/* The wheel: move the cursor one stop (clamped to one full traverse, then
 * wrapped), across piles and within a column's face-up run. */
void den_ui_solitaire_wheel(den_ui_solitaire *game, int32_t delta);

/* Centre: draw/recycle on the Stock, pick up on a card, place on a legal
 * destination, put back on the source. On a won game, deal again. */
void den_ui_solitaire_press_center(den_ui_solitaire *game);

/* Play: quick-send the cursor card (or the held single card) to its
 * foundation when the rules allow it. */
void den_ui_solitaire_press_play(den_ui_solitaire *game);

/* Abandon a hold without moving anything. Returns 1 when a hold was open
 * (the router then keeps Menu from also leaving the game). */
uint8_t den_ui_solitaire_cancel_hold(den_ui_solitaire *game);

/* 1 when all four foundations hold thirteen cards. */
uint8_t den_ui_solitaire_is_won(const den_ui_solitaire *game);

/* The number of wheel stops right now (at least 1: the Stock). */
uint32_t den_ui_solitaire_stops(const den_ui_solitaire *game);

/* The Games list row text: "12 / 52" while playing, "Won" when done. */
const char *den_ui_solitaire_status(const den_ui_solitaire *game);

/* Serialise the game into `snap`. Any hold in progress is dropped — held
 * cards never leave their source pile, so the snapshot stays consistent. */
void den_ui_solitaire_export(const den_ui_solitaire *game,
                             den_ui_solitaire_snapshot *snap);

/* Restore a snapshot with full validation: magic, version, flags, counts,
 * card encoding, all 52 cards present exactly once, face-up runs in valid
 * descending alternating order. An invalid snapshot is refused (0) and
 * leaves the game untouched. `won` and the cursor are recomputed/clamped,
 * never trusted. On success 1 is returned. */
uint8_t den_ui_solitaire_restore(den_ui_solitaire *game,
                                 const den_ui_solitaire_snapshot *snap);

/* Draw the table into `frame`. */
den_err den_ui_solitaire_draw(den_ui_frame *frame,
                              const den_ui_solitaire *game);

#endif /* DEN_UI_SOLITAIRE_H_INCLUDED */
