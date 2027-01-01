/* den_ui_router.h — which screen is in front, and what a button does to that.
 *
 * Every screen module is already a screen: each draws itself and each owns its
 * own selection, its own scroll and its own view. None of them knows that
 * another exists, and that is deliberate — the alternative is every screen
 * including every other, which §12.2's layers exist to prevent. What is missing
 * is the one thing that must know them all: the place that holds the stack,
 * forwards a button, and hands the chosen screen the framebuffer.
 *
 * This module is that place, and it is deliberately small for the same reason
 * den_ui_frame is small. It draws nothing of its own. Every pixel on the screen
 * is a screen module's, so §3.2's freeze is not re-decided here; the router
 * only sets the palette (§5.6) and dispatches.
 *
 *   §4.2, the depth rule.  The stack has five places including the root, and a
 *                          push into a full stack is refused rather than
 *                          overwriting one. That is the whole enforcement of
 *                          "no path in the product is deeper than five
 *                          screens", and it is here because this is the only
 *                          module that can see a path.
 *   §4.6, the buttons.     Wheel moves the selection in every list; Centre
 *                          opens; Menu pops one level; Menu held goes to the
 *                          root. At the root Menu does nothing, which §4.6
 *                          writes out loud.
 *   §4.7, Settings.        The original seven rows plus the ones the product
 *                          grew: the accent (§5.6), Repeat, ReplayGain,
 *                          Brightness and the header Battery icon. Centre on a
 *                          value row cycles it; Centre on "Equalizer" pushes
 *                          the equalizer.
 *
 * The library screens are not owned here. A list of 250,000 albums belongs to
 * whoever loaded it, and the router holds a pointer to the same struct the
 * screen draws rather than a copy: two copies of a selection disagree the first
 * time one of them is moved (§3.1.2). The system screens — charging, sync,
 * error — are owned, because nothing else does.
 *
 * No divide and no floating point: the stack arithmetic is increments and the
 * only table is §5.6's accent table, which den_ui_frame already owns.
 */
#ifndef DEN_UI_ROUTER_H_INCLUDED
#define DEN_UI_ROUTER_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_album_info.h"
#include "den_ui_albums.h"
#include "den_ui_artist_detail.h"
#include "den_ui_artists.h"
#include "den_ui_audiobook_detail.h"
#include "den_ui_audiobooks.h"
#include "den_ui_charging.h"
#include "den_ui_connect4.h"
#include "den_ui_equalizer.h"
#include "den_ui_error.h"
#include "den_ui_frame.h"
#include "den_ui_game2048.h"
#include "den_ui_memory.h"
#include "den_ui_minesweeper.h"
#include "den_ui_music_game.h"
#include "den_ui_chess.h"
#include "den_ui_games.h"
#include "den_ui_now_playing.h"
#include "den_ui_listening.h"
#include "den_ui_othello.h"
#include "den_ui_playlist_detail.h"
#include "den_ui_playlists.h"
#include "den_ui_podcast_detail.h"
#include "den_ui_podcasts.h"
#include "den_ui_root.h"
#include "den_ui_settings.h"
#include "den_ui_snake.h"
#include "den_ui_solitaire.h"
#include "den_ui_sudoku.h"
#include "den_ui_sync.h"
#include "den_ui_tetris.h"

/* §4.2: root plus four levels, and never a sixth. The fifth slot keeps
 * Root -> Artists -> Artist -> Album -> Now Playing navigable, so Menu from
 * Now Playing returns to Album Info rather than skipping it. */
#define DEN_UI_ROUTER_DEPTH 5u

/* Offline Sonic DNA "Find similar" match rows (Extras -> Sonic DNA). */
#define DEN_UI_SIMILAR_MAX 12u
#define DEN_UI_SIMILAR_ROWS 4u

typedef struct den_ui_similar_item
{
    const char *title;   /* UTF-8, track title */
    const char *artist;  /* UTF-8, artist name (or NULL) */
    const char *match;   /* UTF-8, e.g. "94%" */
} den_ui_similar_item;

/* §4.7's seven rows plus §5.6's accent, Repeat, ReplayGain, Brightness and
 * the header Battery icon and two player choices: fourteen rows, seven visible at a time. */
#define DEN_UI_ROUTER_ROWS 14u
#define DEN_UI_ROUTER_ROW_PLAYER_LAYOUT 12u
#define DEN_UI_ROUTER_ROW_PROGRESS 13u
#define DEN_UI_ROUTER_ROW_ALBUM_VIEW 0u
#define DEN_UI_ROUTER_ROW_FORMAT 1u
#define DEN_UI_ROUTER_ROW_EQUALIZER 2u
#define DEN_UI_ROUTER_ROW_SHUFFLE 3u
#define DEN_UI_ROUTER_ROW_BACKLIGHT 4u
#define DEN_UI_ROUTER_ROW_VOLUME_LIMIT 5u
#define DEN_UI_ROUTER_ROW_ABOUT 6u
#define DEN_UI_ROUTER_ROW_ACCENT 7u
#define DEN_UI_ROUTER_ROW_REPEAT 8u
#define DEN_UI_ROUTER_ROW_REPLAYGAIN 9u
#define DEN_UI_ROUTER_ROW_BRIGHTNESS 10u
#define DEN_UI_ROUTER_ROW_BATTERY_ICON 11u
#define DEN_UI_ROUTER_ROW_PLAYBACK_SPEED 14u
#define DEN_UI_ROUTER_VOLUME_LIMIT_LEVELS 6u
#define DEN_UI_ROUTER_PLAYBACK_SPEED_LEVELS 5u

typedef enum den_ui_rg_mode
{
    DEN_UI_RG_OFF = 0,
    DEN_UI_RG_TRACK,
    DEN_UI_RG_ALBUM,
    DEN_UI_RG_COUNT
} den_ui_rg_mode;

/* §4.7 row 7's text is the router's own, because a version string is formatted
 * somewhere else and the row must still hold it after that caller returns.
 * §15.7 asks for the name, the version, the build hash and the licence, so the
 * buffer holds "DenPod 0.2.0 18a8cdd GPL-2.0-or-later" and a little more; a
 * longer string is refused rather than silently cut. */
#define DEN_UI_ROUTER_ABOUT_MAX 64u

/* Every screen §4.3 names. The order is the table's order, and the value is
 * not an index into anything: the stack stores these names. */
typedef enum den_ui_screen
{
    DEN_UI_SCREEN_ROOT = 0,
    DEN_UI_SCREEN_ALBUMS,
    DEN_UI_SCREEN_ALBUM_INFO,
    DEN_UI_SCREEN_ARTISTS,
    DEN_UI_SCREEN_ARTIST_DETAIL,
    DEN_UI_SCREEN_PLAYLISTS,
    DEN_UI_SCREEN_PLAYLIST_DETAIL,
    DEN_UI_SCREEN_PODCASTS,
    DEN_UI_SCREEN_PODCAST_DETAIL,
    DEN_UI_SCREEN_AUDIOBOOKS,
    DEN_UI_SCREEN_AUDIOBOOK_DETAIL,
    DEN_UI_SCREEN_SETTINGS = 12, /* Retired simulator ID 11 stays unused. */
    DEN_UI_SCREEN_EQUALIZER,
    DEN_UI_SCREEN_NOW_PLAYING,
    DEN_UI_SCREEN_CHARGING,
    DEN_UI_SCREEN_SYNC,
    DEN_UI_SCREEN_ERROR,
    DEN_UI_SCREEN_GAMES,
    DEN_UI_SCREEN_GAME2048,
    DEN_UI_SCREEN_SUDOKU,
    DEN_UI_SCREEN_NEEDLE,
    DEN_UI_SCREEN_CHESS,
    DEN_UI_SCREEN_TIMELINE,
    DEN_UI_SCREEN_SOLITAIRE,
    DEN_UI_SCREEN_MINESWEEPER,
    DEN_UI_SCREEN_OTHELLO,
    DEN_UI_SCREEN_SNAKE,
    DEN_UI_SCREEN_CONNECT4,
    DEN_UI_SCREEN_TETRIS,
    DEN_UI_SCREEN_MEMORY,
    DEN_UI_SCREEN_COUNT
} den_ui_screen;

/* §4.6's buttons, as events rather than hardware codes. Up is the wheel turned
 * anticlockwise; wheel clockwise is down, because a clockwise turn moves a
 * list's selection downward and calling the same motion two names would make
 * every caller choose one of them. The aliases are the wheel's names. */
typedef enum den_ui_input_event
{
    DEN_UI_INPUT_UP = 0,
    DEN_UI_INPUT_WHEEL_CCW = DEN_UI_INPUT_UP,
    DEN_UI_INPUT_DOWN = 1,
    DEN_UI_INPUT_WHEEL_CW = DEN_UI_INPUT_DOWN,
    DEN_UI_INPUT_CENTER = 2,
    DEN_UI_INPUT_MENU,
    DEN_UI_INPUT_MENU_HOLD,
    DEN_UI_INPUT_PLAY_PAUSE,
    DEN_UI_INPUT_PREV,
    DEN_UI_INPUT_NEXT,
    DEN_UI_INPUT_PLAY_HOLD,
    DEN_UI_INPUT_CENTER_HOLD,
    DEN_UI_INPUT_COUNT
} den_ui_input_event;

typedef enum den_ui_extras_page
{
    DEN_UI_EXTRAS_GAMES,
    DEN_UI_EXTRAS_PROFILE,
    DEN_UI_EXTRAS_JOURNEY,
    DEN_UI_EXTRAS_LISTENING
} den_ui_extras_page;

/* The caller's library screens, borrowed and not copied. A NULL pointer is a
 * screen with nothing to show yet; drawing it is DEN_ERR_STATE rather than a
 * second, invented empty state (§3.2). */
typedef struct den_ui_router_library
{
    den_ui_albums *albums;
    den_ui_artists *artists;
    den_ui_playlists *playlists;
    den_ui_podcasts *podcasts;
    den_ui_audiobooks *audiobooks;
    den_ui_album_info *album_info;
    den_ui_artist_detail *artist_detail;
    den_ui_playlist_detail *playlist_detail;
    den_ui_podcast_detail *podcast_detail;
    den_ui_audiobook_detail *audiobook_detail;
} den_ui_router_library;

typedef struct den_ui_router
{
    den_ui_screen active;                 /* what is in front */
    den_ui_screen stack[DEN_UI_ROUTER_DEPTH]; /* stack[0] is the root */
    uint32_t depth;                       /* entries in use, at least 1 */
    den_ui_accent accent;                 /* §5.6, a setting (§4.7 row 7) */
    den_ui_palette palette;               /* accent applied; draw installs it */

    uint8_t category, category_row, history_open, history_index;
    uint8_t playback_speed;
    den_ui_extras_page extras_page;
    /* Five most recent archived rounds per game, little-endian scores. */
    uint8_t rounds[12][5][6];
    /* Three recent actions per archived game, oldest first. Zero means
     * unavailable, including for scores saved before replays existed. */
    uint8_t replay[12][5][3][3], recent[12][3][3];
    uint8_t rounds_dirty;
    char journey[5][64];
    uint8_t journey_count;
    const den_ui_similar_item *similar_items;
    uint8_t similar_count;
    uint8_t similar_open;
    uint8_t similar_selected;
    uint8_t similar_first;
    uint8_t similar_play_pending;
    uint8_t similar_play_index;
    den_ui_listening listening;
    den_ui_root root;                     /* owned screens and root state */
    den_ui_settings settings;
    den_ui_setting_row setting_rows[DEN_UI_ROUTER_ROWS + 1u];
    char about_value[DEN_UI_ROUTER_ABOUT_MAX]; /* §4.7 row 7's own text */
    den_ui_equalizer equalizer;
    den_ui_now_playing now_playing;
    den_ui_charging charging;
    den_ui_sync sync;
    den_ui_error error;
    den_ui_games games;          /* §4.1's pair, owned like settings */
    uint8_t game_options; /* zero closed, 1..6 selected row */
    uint8_t confirm_restart;
    den_ui_chess chess;
    den_ui_music_game quiz[2];
    den_ui_game2048 game2048;
    den_ui_sudoku sudoku;
    den_ui_solitaire solitaire;
    den_ui_minesweeper minesweeper;
    den_ui_othello othello;
    den_ui_snake snake;
    den_ui_connect4 connect4;
    den_ui_tetris tetris;
    den_ui_memory memory;

    uint8_t eq_custom_active;
    uint8_t safe_mode;
    uint8_t error_retry_requested;
    uint8_t battery_percent_255;
    uint8_t battery_charging;
    uint8_t battery_plugged;
    uint8_t battery_always_visible;

    den_ui_router_library library;        /* the caller's, by pointer */
} den_ui_router;

/* Root, §5.6's terracotta accent, the fourteen settings rows with "Accent colour"
 * showing the accent's name, and every owned screen at its own default. The
 * library pointers are NULL: nothing has been loaded into them yet.
 *
 * The settings screen points at `router->setting_rows`, and the About row's
 * value at `router->about_value`, so a router that is copied after init leaves
 * those pointers behind. Initialise it where it lives. */
void den_ui_router_init(den_ui_router *router);

void den_ui_router_set_blind_mode(den_ui_router *router, uint8_t enabled);

/* Apply a §5.6 accent to the router's palette and to the Settings row that
 * shows it. The palette is what den_ui_router_draw installs, so the change is
 * on the next frame and needs no redraw call here. This works immediately
 * after den_ui_router_init, and that is how a remembered accent (§4.7 row 7)
 * is restored at boot.
 * DEN_ERR_ARGUMENT for a NULL router or an accent outside the table. */
den_err den_ui_router_set_accent(den_ui_router *router, den_ui_accent accent);

/* The accent the router currently draws with (§5.6, §4.7's eighth row). This
 * is the value the firmware stores, so restoring a saved accent is read here
 * and written with den_ui_router_set_accent above.
 * DEN_UI_ACCENT_TERRACOTTA for a NULL router: the default is what a reader with
 * no router would draw, so it is a value rather than a refusal. */
den_ui_accent den_ui_router_accent(const den_ui_router *router);

/* §4.7 row 4, "Smart shuffling", as the flag the now playing screen draws: 1
 * when it is on and 0 when it is off. The setter writes the row's "On"/"Off"
 * and `now_playing.shuffle` together, so the screen and the flag cannot
 * disagree. A NULL router reads 0, the initial value; `enabled` above 1 is
 * DEN_ERR_ARGUMENT and changes nothing. */
uint8_t den_ui_router_shuffle(const den_ui_router *router);
den_err den_ui_router_set_shuffle(den_ui_router *router, uint8_t enabled);

/* §4.4's repeat mode, the three words den_ui_np_repeat names. The getter reads
 * `now_playing.repeat` and reports OFF for a value outside the three rather
 * than returning a fourth word; the setter refuses one with DEN_ERR_ARGUMENT.
 * A NULL router reads OFF. */
den_ui_np_repeat den_ui_router_repeat(const den_ui_router *router);
den_err den_ui_router_set_repeat(den_ui_router *router,
                                 den_ui_np_repeat repeat);

/* §4.7 row 6, "Volume limit": 1 when it is on and 0 when it is off. The setter
 * writes the row's "On"/"Off"; a NULL router reads 0 and `enabled` above 1 is
 * DEN_ERR_ARGUMENT. */
uint8_t den_ui_router_volume_limit(const den_ui_router *router);
den_err den_ui_router_set_volume_limit(den_ui_router *router, uint8_t enabled);

/* The grouped Audio selector uses the persisted level codes. */
uint8_t den_ui_router_volume_limit_level(const den_ui_router *router);
den_err den_ui_router_set_volume_limit_level(den_ui_router *router,
                                             uint8_t level);
uint8_t den_ui_router_playback_speed(const den_ui_router *router);
den_err den_ui_router_set_playback_speed(den_ui_router *router, uint8_t speed);

/* §4.4's equalizer preset, as an index into the seven names the companion's
 * menu offers: "Off", "Flat", "Warm", "Rock", "Jazz", "Classical", "Vocal".
 * Preset 0 is Off and leaves the equalizer's header without a name; the rest
 * set `equalizer.preset_name`, which is what the screen shows. The getter
 * reports 0 for a NULL router and for a name outside the table; a preset past
 * the last is DEN_ERR_ARGUMENT. */
#define DEN_UI_ROUTER_EQ_PRESETS 7u
uint8_t den_ui_router_eq_preset(const den_ui_router *router);
den_err den_ui_router_set_eq_preset(den_ui_router *router, uint8_t preset);

/* Album view (0 = Covers, 1 = List), Format & bitrate, ReplayGain, and Custom EQ. */
uint8_t den_ui_router_album_view_list(const den_ui_router *router);
den_err den_ui_router_set_album_view_list(den_ui_router *router,
                                          uint8_t is_list);

uint8_t den_ui_router_show_format(const den_ui_router *router);
den_err den_ui_router_set_player(den_ui_router *router, uint8_t layout, uint8_t style);
den_err den_ui_router_set_show_format(den_ui_router *router, uint8_t enabled);

den_ui_rg_mode den_ui_router_replaygain(const den_ui_router *router);
den_err den_ui_router_set_replaygain(den_ui_router *router,
                                       den_ui_rg_mode mode);

den_err den_ui_router_set_eq_custom(den_ui_router *router,
                                      const int8_t bands_db[DEN_UI_EQ_BANDS]);
uint8_t den_ui_router_is_eq_custom(const den_ui_router *router);
den_err den_ui_router_eq_bands(const den_ui_router *router,
                                 int8_t out_db[DEN_UI_EQ_BANDS]);

void den_ui_router_set_safe_mode(den_ui_router *router, uint8_t enabled);
uint8_t den_ui_router_safe_mode(const den_ui_router *router);

/* Seed both games and deal them (§4.1): 2048 from the seed itself, Sudoku
 * chooses its puzzle from the seed's low bits. Init deals a fixed-seed pair
 * so the screens are never empty; the firmware reseeds from its clock at
 * boot, and a host caller seeds to make a game reproducible. The Games
 * list's row values point into the game states, so they follow with no
 * further wiring. DEN_ERR_ARGUMENT for a NULL router. */
den_err den_ui_router_seed_games(den_ui_router *router, uint32_t seed);

/* Forward §6.5's dynamic letter ladder glyph (0 hides) to bound browse lists. */
void den_ui_router_set_ladder(den_ui_router *router, uint8_t letter);

/* §4.7 row 7, "About": the router copies `text` into its own
 * `about_value` buffer, so a version string formatted into a caller's local at
 * boot is still there when Settings is opened later. NULL, or text that does
 * not fit DEN_UI_ROUTER_ABOUT_MAX including its terminator, is
 * DEN_ERR_ARGUMENT and the old text stays. */
den_err den_ui_router_set_about_value(den_ui_router *router, const char *text);

/* The temporary volume overlay (§4.4): the level and whether it is showing.
 * The wheel moves the same two fields; this is for a value that arrives from
 * somewhere else, such as the companion or a remembered setting. `visible` is
 * stored as 0 or 1, and a NULL router is a no-op. */
void den_ui_router_set_volume(den_ui_router *router, uint8_t vol_255,
                              uint8_t visible);

/* §4.7 row 5, read as the firmware's backlight timer wants it: the current
 * "Backlight timeout" value in milliseconds, and 0 for "Always on" — the panel
 * never dims on a timeout. The row cycles 5 s, 15 s, 30 s, 60 s and Always on,
 * and this getter reads the row rather than a second copy of the cycle, so a
 * changed cycle cannot drift from it. A NULL router, or a value the table does
 * not know, returns DEN_UI_ROUTER_BACKLIGHT_DEFAULT_MS, the initial 15 s. */
#define DEN_UI_ROUTER_BACKLIGHT_DEFAULT_MS 15000u
uint32_t den_ui_router_backlight_timeout_ms(const den_ui_router *router);

/* The same row as an option index, 0..DEN_UI_ROUTER_BACKLIGHT_OPTIONS-1, in
 * the cycle's order: 0 is "5 s", 1 is "15 s", and 4 is "Always on". This is
 * what a companion stores and the firmware restores; the millisecond getter
 * above turns it back into a timer. Both the getter and the setter read and
 * write the row itself, so the cycle, the timer and the stored index cannot
 * drift apart. NULL, or a row value outside the table, reads
 * DEN_UI_ROUTER_BACKLIGHT_DEFAULT_INDEX, the initial 15 s; an index past the
 * last is DEN_ERR_ARGUMENT. */
#define DEN_UI_ROUTER_BACKLIGHT_OPTIONS 5u
#define DEN_UI_ROUTER_BACKLIGHT_DEFAULT_INDEX 1u
uint8_t den_ui_router_backlight_index(const den_ui_router *router);
den_err den_ui_router_set_backlight_index(den_ui_router *router, uint8_t index);

/* §4.7's "Brightness" row: the panel level the backlight dims to. The row
 * cycles four labels, each one PCF5063x level:
 *
 *   0  "25%"    0x10
 *   1  "50%"    0x20   the initial value, and the firmware's default level
 *   2  "75%"    0x30
 *   3  "100%"   0x3F   the chip's maximum, six bits
 *
 * The index getter reads the row itself, so the label a person sees and the
 * number the PMU is given cannot drift; a row outside the table reads 1, the
 * initial value. The level getter is that index through the table, 0x20 for a
 * NULL router. The setter refuses NULL and an index past the last with
 * DEN_ERR_ARGUMENT and changes nothing. */
#define DEN_UI_ROUTER_BRIGHTNESS_OPTIONS 4u
uint8_t den_ui_router_brightness_index(const den_ui_router *router);
den_err den_ui_router_set_brightness_index(den_ui_router *router, uint8_t index);
uint8_t den_ui_router_brightness_level(const den_ui_router *router);

/* The header battery icon's state. The setter normalises `charging` and
 * `plugged` to 0 or 1; DEN_ERR_ARGUMENT for a NULL router. The
 * always-visible setting is the "Battery icon" Settings row: 0 draws the
 * icon only while plugged or charging, 1 draws it always on list/header
 * screens. The draw path suppresses it on Charging (§3.6 owns the battery
 * there), Now Playing (§4.4: the screen does not hold battery, all four views),
 * Sync and Error. A NULL router reads 0; a value above 1 is DEN_ERR_ARGUMENT
 * and changes nothing. */
den_err den_ui_router_set_battery(den_ui_router *router,
                                  uint8_t percent_255, uint8_t charging,
                                  uint8_t plugged);
uint8_t den_ui_router_battery_always_visible(const den_ui_router *router);
den_err den_ui_router_set_battery_always_visible(den_ui_router *router,
                                                 uint8_t always_visible);

/* §4.1's unified sleep timer. sleep_mode is the root's choice: Off, 10 through
 * 120 minutes in tens, or End of album. sleep_minutes is that choice in minutes
 * for the timed modes (10..120 in tens), and 0 for Off and End of album, which
 * is bounded by the album rather than by a clock — read sleep_mode to tell the
 * two 0s apart. A NULL router reads as Off / 0. */
uint32_t den_ui_router_sleep_minutes(const den_ui_router *router);
den_ui_root_sleep den_ui_router_sleep_mode(const den_ui_router *router);

/* Select the timer from outside the inline preview (a restored setting or a
 * companion settings.bin import). The active option and preview cursor move
 * together; an out-of-range mode is DEN_ERR_ARGUMENT and changes nothing. */
den_err den_ui_router_set_sleep_mode(den_ui_router *router,
                                     den_ui_root_sleep mode);

/* The same for the companion's byte-32 minute value: 0 is Off and 10..120 in tens
 * select the matching timed mode. Legacy 15 and 45 round down. Any other value is DEN_ERR_ARGUMENT. */
den_err den_ui_router_set_sleep_minutes(den_ui_router *router,
                                        uint8_t minutes);

/* Cancel §4.1's sleep timer: the active option, the preview cursor and the
 * scroll window return to Off, so the next frame shows "Off" and no row is
 * tagged active. The firmware calls this when the timer fires or the album
 * ends. A NULL router is a no-op. */
void den_ui_router_clear_sleep(den_ui_router *router);

/* Centre on the error screen asks whoever put the error there to retry the
 * operation that failed. The request is one-shot: this reads it and clears
 * it, returning 1u once and 0u thereafter. Leaving the error screen clears
 * any request nobody took, so a stale retry cannot fire on a later error.
 * A NULL router reads 0u. */
uint8_t den_ui_router_take_error_retry(den_ui_router *router);

/* Bind the offline Sonic DNA similar-track rows shown under Extras -> Sonic DNA.
 * The caller owns the array and its strings; passing NULL or count 0 clears it. */
void den_ui_router_set_similar(den_ui_router *router,
                               const den_ui_similar_item *items,
                               uint8_t count);

/* Consume a one-shot "Play similar" confirmation from Extras -> Sonic DNA.
 * Returns 1 and writes *out_start_index (0 = Play all from first match,
 * k = start at match k) once; 0 otherwise. */
uint8_t den_ui_router_take_similar_play(den_ui_router *router,
                                        uint8_t *out_start_index);

/* Show a screen the product enters without a button: charging on a cable, sync
 * on the companion, error on a failure, now playing from a row. Browsing screens
 * past depth 5 return DEN_ERR_STATE (§4.2); anywhere/system screens (Now
 * Playing, Charging, Sync, Error) replace the top slot at depth 5 so playback
 * and cable/error transitions cannot be dropped. DEN_UI_SCREEN_ROOT is Menu held
 * and never a push. DEN_ERR_ARGUMENT for a NULL router or an out-of-range id. */
den_err den_ui_router_show(den_ui_router *router, den_ui_screen screen);

/* Forward one button. The wheel moves what the active screen moves — a list's
 * selection, the equalizer's band value, now playing's volume or queue — and
 * Centre does what the active screen's own Centre means:
 *
 *   root       open the selected row (Sleep timer stays inline, §4.1)
 *   list       open the detail §4.3 gives that list, when it is bound
 *   settings   "Equalizer" pushes the equalizer; "Accent colour" advances the
 *              accent through all five (§5.6), live; other rows do nothing yet
 *   now playing  next view in §4.4's stack
 *   charging/sync  nothing
 *   error        request a retry, taken with den_ui_router_take_error_retry
 *
 * Menu pops one level and does nothing at the root or on the sync screen
 * (§4.6); Menu held clears the
 * stack. Play/Pause toggles the playing flag without leaving the screen, and
 * Prev/Next are the model's business, not the router's.
 *
 * DEN_ERR_ARGUMENT only for a NULL router; an event outside the table is
 * ignored, because a button the product does not have is not an error. */
den_err den_ui_router_handle_event(den_ui_router *router,
                                   den_ui_input_event event);

/* Dispatch an event and report whether it changed the picture. */
int den_ui_router_input(den_ui_router *router, den_ui_input_event event);

/* Install the router's palette on `frame` and draw the active screen through
 * it. DEN_ERR_ARGUMENT for a NULL frame or router, DEN_ERR_STATE for an unbound
 * frame or a library screen whose state has not been pointed at anything. */
/* A local resident row, or 256 when the window is empty. */
unsigned den_ui_router_preview_slot(unsigned index, unsigned count, unsigned base, unsigned window);
int den_ui_router_chess_tick(den_ui_router *r);
void den_ui_motion_turn(den_ui_motion *m, const den_ui_router *r,
                         int32_t rows, uint32_t now);
int den_ui_motion_due(const den_ui_motion *m, const den_ui_router *r, uint32_t now);
void den_ui_motion_sample(den_ui_motion *m, const den_ui_router *r, uint32_t now);
den_err den_ui_router_draw(den_ui_frame *frame, const den_ui_router *router);

#endif /* DEN_UI_ROUTER_H_INCLUDED */
