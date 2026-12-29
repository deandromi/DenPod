/* den_ui_memory.h — Album Cover Memory, a click-wheel matching game (§4.1).
 *
 * A tactile museum-grade card matching game on the 320x240 panel. The deck
 * is the player's own library: up to eight 112x112 RGB565 album covers are
 * injected with den_ui_memory_set_deck (borrowed pointers, no heap), and any
 * slot left NULL — or the whole deck when fewer than eight covers exist —
 * falls back to one of eight crisp built-in geometric museum emblems drawn
 * with den_ui_art_disc / den_ui_art_ring / den_ui_art_crescent / den_ui_fill.
 *
 * Two board sizes live in the `mode` option (the router's overlay calls
 * den_ui_memory_set_mode): mode 0 deals 4x3 (12 cards, 6 pairs, 48 px cards),
 * mode 1 deals 4x4 (16 cards, 8 pairs, 44 px cards, the default). The wheel
 * walks the cards in reading order, preferring to skip already-matched cards
 * while any unmatched card remains, and wraps at both ends. Centre flips the
 * cursor card; when two mismatched cards are showing it flips them back first
 * and opens the new pick immediately, so fast players never wait. Play flips
 * back a showing mismatch or single, and restarts when the game is won. The
 * tick flips a mismatched pair back automatically after 900 ms.
 *
 * Covers are scaled from 112x112 to the card edge by pure integer Q16
 * stepping — the step is a compile-time constant ((112u << 16) / edge), so
 * there is zero runtime divide and zero float, matching §1.2 and the pinned
 * compiler's refusal of a divide helper in a ui object (mk/ui.mk, §13.9).
 *
 * No float and no divide anywhere: the shuffle rejects against a mask, rows
 * and columns come from counted subtraction, and every counter is formatted
 * with den_ui_games_fmt_u32.
 */
#ifndef DEN_UI_MEMORY_H_INCLUDED
#define DEN_UI_MEMORY_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_frame.h"
#include "den_ui_games.h"

#define DEN_UI_MEMORY_CARDS_MAX 16u
#define DEN_UI_MEMORY_PAIRS_MAX 8u
#define DEN_UI_MEMORY_COVER_SRC 112u  /* source cover edge in pixels */
#define DEN_UI_MEMORY_MISMATCH_MS 900u

/* Board sizes, selectable in options. */
#define DEN_UI_MEMORY_MODE_12 0u   /* 4x3, 12 cards, 6 pairs, 48 px */
#define DEN_UI_MEMORY_MODE_16 1u   /* 4x4, 16 cards, 8 pairs, 44 px (default) */

#define DEN_UI_MEMORY_NONE 0xFFu   /* first_open / second_open: no card */

typedef struct den_ui_memory
{
    uint8_t cards[DEN_UI_MEMORY_CARDS_MAX]; /* pair id 0..7 per card */
    uint16_t matched_mask;   /* bit i set = card i is matched */
    uint8_t mode;            /* DEN_UI_MEMORY_MODE_12 or _MODE_16 */
    uint8_t cursor;          /* 0..card_count-1, reading order */
    uint8_t first_open;      /* first face-up card, DEN_UI_MEMORY_NONE */
    uint8_t second_open;     /* second face-up card, DEN_UI_MEMORY_NONE */
    uint16_t moves;
    uint16_t best_12;        /* best moves on 4x3, 0xFFFF when never won */
    uint16_t best_16;        /* best moves on 4x4, 0xFFFF when never won */
    uint8_t won;
    uint8_t still;
    uint8_t motion;
    uint32_t mismatch_timer_ms; /* counts down to the auto flip-back */
    den_ui_game_rng rng;
    /* Borrowed deck: covers[i] == NULL draws the built-in emblem for pair i.
     * titles[i] may be NULL; it is shown in the footer on a match. */
    const den_rgb565 *covers[DEN_UI_MEMORY_PAIRS_MAX];
    const char *titles[DEN_UI_MEMORY_PAIRS_MAX];
    uint8_t deck_count;
    char status_text[12];  /* "5 / 8" or "Won 11", for the Games list row */
    char header_text[24];  /* "4/8 · 9 moves" or "Won in 12" */
} den_ui_memory;

/* Fixed-size little-endian snapshot: every multi-byte value is stored as
 * explicit little-endian bytes, so the layout is identical on any host.
 * 36 bytes, under the 96-byte budget. */
typedef struct den_ui_memory_snapshot
{
    uint8_t magic[2];     /* 'C', 'M' */
    uint8_t version;      /* 1 */
    uint8_t mode;         /* DEN_UI_MEMORY_MODE_12 or _MODE_16 */
    uint8_t cards[DEN_UI_MEMORY_CARDS_MAX]; /* pair id 0..pairs-1 */
    uint8_t matched_le[2];/* uint16_t matched_mask, little-endian */
    uint8_t cursor;
    uint8_t first_open;   /* DEN_UI_MEMORY_NONE when no card is open */
    uint8_t second_open;  /* DEN_UI_MEMORY_NONE when fewer than two open */
    uint8_t moves_le[2];
    uint8_t best_12_le[2];
    uint8_t best_16_le[2];
    uint8_t won;
    uint8_t rng_le[4];
} den_ui_memory_snapshot;

/* Start a session on the default 4x4 board and deal. init also clears the
 * deck and best scores; new_game keeps them (a restart within one session). */
void den_ui_memory_init(den_ui_memory *game, uint32_t seed);
void den_ui_memory_new_game(den_ui_memory *game, uint32_t seed);

/* Switch the board size and deal a fresh board. Returns 1 when the mode was
 * in range (the board is restarted either way). */
uint8_t den_ui_memory_set_mode(den_ui_memory *game, uint8_t mode);

/* Bind the library deck: up to eight borrowed 112x112 RGB565 covers and
 * optional titles. A NULL cover slot falls back to the built-in emblem.
 * `count` is clamped to DEN_UI_MEMORY_PAIRS_MAX. The pointers are borrowed
 * and must outlive the game; the deck survives new_game and set_mode. */
void den_ui_memory_set_deck(den_ui_memory *game,
                            const den_rgb565 *const covers[DEN_UI_MEMORY_PAIRS_MAX],
                            const char *const titles[DEN_UI_MEMORY_PAIRS_MAX],
                            uint8_t count);

/* The number of cards in play (12 or 16) and of pairs (6 or 8). */
uint32_t den_ui_memory_card_count(const den_ui_memory *game);
uint32_t den_ui_memory_pair_count(const den_ui_memory *game);

/* The wheel: move the cursor in reading order, clamped to one traverse and
 * wrapped at both ends. Already-matched cards are skipped while any
 * unmatched card remains. */
void den_ui_memory_wheel(den_ui_memory *game, int32_t delta);

/* Centre: flip the cursor card. When two mismatched cards are showing they
 * flip back first and the new pick opens immediately. On a matched cursor
 * card nothing flips. On a won game, deal again. */
void den_ui_memory_press_center(den_ui_memory *game);

/* Play: flip back a showing mismatch or a single open card; deal again when
 * the game is won. */
void den_ui_memory_press_play(den_ui_memory *game);

/* Advance the mismatch timer by `dt_ms`. Returns 1 when the timer expired
 * and the mismatched pair flipped back (the caller redraws), 0 otherwise. */
uint8_t den_ui_memory_tick(den_ui_memory *game, uint32_t dt_ms);

/* 1 when every pair is matched. */
uint8_t den_ui_memory_is_over(const den_ui_memory *game);

/* The Games list row text: "5 / 8" while playing, "Won 11" when done. */
const char *den_ui_memory_status(const den_ui_memory *game);

/* Serialise the game into `snap`. Any open cards stay open; the mismatch
 * timer is not persisted (a restored mismatch waits for the next Centre). */
void den_ui_memory_export(const den_ui_memory *game,
                          den_ui_memory_snapshot *snap);

/* Restore a snapshot with full validation: magic, version, mode, every pair
 * id 0..pairs-1 appearing exactly twice, cursor in range, matched_mask
 * symmetric (both cards of a pair share the bit) and consistent with the
 * open cards, first_open/second_open in range and not matched. An invalid
 * snapshot is refused (0) and leaves the game untouched; `won` and the
 * status texts are recomputed, never trusted. On success 1 is returned. */
uint8_t den_ui_memory_restore(den_ui_memory *game,
                              const den_ui_memory_snapshot *snap);

/* Draw the board into `frame`. */
den_err den_ui_memory_draw(den_ui_frame *frame,
                           const den_ui_memory *game);

#endif /* DEN_UI_MEMORY_H_INCLUDED */
