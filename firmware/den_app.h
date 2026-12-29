/* den_app.h — the firmware's body: §10.8's order once, then §12.11's loop.
 *
 * This is the program of §12.2's last row that is not a layer: it owns no
 * contract of its own, it composes the layers below it and it is the only place
 * that knows the order. Everything it does, it does by calling a module that
 * owns the work:
 *
 *   the panel      den_bringup_* (§10.7, §12.16) — the first frame
 *   the order      den_startup (§10.8's groups, §10.9's limits)
 *   the loop       den_sched and den_watchdog (§12.11's slice and report)
 *   the screen     den_ui_router (§4.3) — which screen is in front, and what a
 *                  button does to that; den_fb's flush state machine pushes the
 *                  dirty rows, one band per pass (§12.12, §12.16)
 *   the wheel      den_input (§6.2's curve, §6.4's buttons, §6.6's hold), which
 *                  owns the one poll of den_wheel the HAL allows (§1.2)
 *   the gaps       den_gaps.c, the steps this image does not run — empty today,
 *                  and the suite's ratchet keeps it that way
 *
 * The router and the input service are both layer 3 and neither knows the other:
 * this file is the seam that turns a `den_input_event` into a
 * `den_ui_input_event` and hands the router the framebuffer. That is the whole
 * of what the firmware decides about the interface, and it is deliberately the
 * smallest thing that can be written — no screen is drawn here (§3.2), no curve
 * is evaluated here (§6.2), and the accent is the router's setting (§5.6).
 *
 * What it deliberately does not do: it does not touch a register (that is the
 * HAL, §12.3) and it does not allocate (one instance is a static, §12.10). The
 * two timers it does own are §4.7's backlight timeout and §4.1's unified sleep
 * timer: both are the router's settings read back through its getters, and
 * both act only by calling the light's own module. The sleep timer reports its
 * expiry in `sleep_expired`; turning the device off is the program's (main.c),
 * because the PMU's power-off is not a screen's act.
 *
 * **The include order below is a reading order, not a compile requirement.**
 * §12.15's one error vocabulary is shared/core/den_err.h, and every header
 * below includes it: the program's own gap list first, then the panel, then the
 * core that orders and slices the loop. Until 2026-11-28 the tree held three
 * mutually exclusive definitions of DEN_OK, and the firmware — the first unit
 * to include a layer-3 service and the layer-1 scheduler together — was the
 * first that could not compile without choosing an order. That defect is gone.
 */
#ifndef DEN_APP_H_INCLUDED
#define DEN_APP_H_INCLUDED

#include <stdint.h>

#include "den_gaps.h" /* <stdint.h> only */

/* --- the board, for the battery reading (§12.6) -------------------------- */
#include "den_board_6g.h"

/* --- the panel and the HAL it drives ------------------------------------- */
#include "den_backlight.h"
#include "den_bringup.h"
#include "den_lcd.h"

/* --- then core: the order, the loop, the clock --------------------------- */
#include "den_sched.h"
#include "den_startup.h"
#include "den_err.h"
#include "den_time.h"
#include "den_watchdog.h"

/* --- then the screen and the wheel ---------------------------------------
 * den_ui_router.h brings the framebuffer seam (den_fb.h → den_lcd.h) and the
 * eighteen screens; den_input.h brings den_wheel.h and the one poll of it. Both
 * are layer 3, and this program is the only place that includes two of them at
 * once — which is exactly what §12.2's last row is for. */
#include "den_input.h"
#include "den_ui_router.h"

/* §10.8's "panel and wheel up" has no limit in §10.9, so this one is chosen and
 * labelled (§14.2). The arithmetic behind it: the longest panel table on this
 * board is panel23_init in board/6g, whose own waits sum to 247,680 µs
 * (6 × 1,280 + 30,000 + 60,000 + 150,000), and the first frame's fill time is
 * the measurement §14.7 is waiting for. Two seconds is about eight times the
 * waits, and reaching it is a refusal (§10.9), not a longer wait. */
#define DEN_APP_PANEL_LIMIT_US 2000000u

/* What the display participant declares per pass. The unit it actually does is
 * one den_fb_flush_step — one window setup and at most one DMA start — and one
 * band of a full frame is 240 rows. The fill time of that band is the
 * measurement §14.7 is waiting for, so this bound cannot be derived from it: it
 * is chosen and provisional, and its job is to be exceeded loudly rather than to
 * be right. A band that takes longer produces a named watchdog slip (§12.11),
 * which is the report this number exists to trigger.
 *
 * 20 ms of §6.7's 33 ms pass, leaving the rest for the input poll and the
 * screens above it. */
#define DEN_APP_DISPLAY_SLICE_US 20000u

/* What the input participant declares per pass. One poll of the wheel, one
 * expiry and the curve's multiply: the unit is a hundred instructions, and this
 * bound is chosen and provisional (§14.2) like the display's. It is the second
 * of §6.7's 33 ms, leaving 9 ms for everything this image does not run yet. */
#define DEN_APP_INPUT_SLICE_US 4000u

/* §4.6's "Menu held goes to the root". The number is not the document's — §4.6
 * says "held" and the device decides what a hold is — so it is chosen and
 * labelled (§14.2): three quarters of a second, about the same as the system
 * keyboards' long-press, and short enough that a person who means it is not
 * kept waiting. A device is what confirms it (§14.7). */
#define DEN_APP_MENU_HOLD_US 750000u
#define DEN_APP_PLAY_HOLD_US 750000u
#define DEN_APP_CENTER_QUEUE_HOLD_US 750000u
#define DEN_APP_SCRUB_HOLD_US 500000u
#define DEN_APP_SCRUB_REPEAT_US 250000u
#define DEN_APP_SAFE_MODE_HOLD_US 3000000u
#define DEN_APP_SAFE_MODE_SECONDS 10u

/* §6.6's auto-standby: a paused/stopped, unplugged device powers off after
 * 90 s idle, or 30 s when the Hold switch is engaged. The user's backlight
 * timeout (default 15 s / 30 s / 60 s / Always on) is separate and unchanged:
 * standby is the power-off that follows a long dark idle, never a shortened
 * backlight. */
#define DEN_APP_AUTO_STANDBY_MS 90000u
#define DEN_APP_HOLD_STANDBY_MS 30000u

typedef struct den_app den_app;

/* The two bridges this program composes (firmware/den_library_bridge.h and
 * den_playback_bridge.h). They are pointers here and not members on purpose:
 * both include this header, and a copy of either inside den_app would leave its
 * own internal pointers behind (the same reason the router's setting table is
 * not copied). */
struct den_library_bridge;
struct den_playback_bridge;

/* The LCD clock-gate seam (Wave 4 power hooks). Bound by main.c to
 * den_board_6g_lcd_clock so the panel's clock gate follows the panel's own
 * sleep: gated off when the panel sleeps on light-off, restored before the
 * panel wakes. `on` non-zero ungates the clock. NULL (the default) leaves
 * the gate exactly as the board code left it. */
typedef void (*den_app_lcd_clock_fn)(void *context, uint8_t on);

/* den_sched.h's first-member idiom, three times: the participant and the step
 * are the first members of their own structs, so each step function recovers its
 * state with a cast the language defines (C99 6.7.2.1p13). The typed pointer
 * back to the program is `the only argument` §12.15 allows a driver to need: the
 * scheduler hands a step only itself. */
typedef struct den_app_panel
{
    den_startup_step step;
    den_app         *app;
} den_app_panel;

typedef struct den_app_display
{
    den_sched_participant part;
    den_app             *app;
} den_app_display;

/* The input participant. Registered before the display, because §11.13 reserves
 * the wheel's slot: a busy painter must not delay the poll §6.7's 33 ms is
 * measured from (den_sched.h's order rule). */
typedef struct den_app_input
{
    den_sched_participant part;
    den_app             *app;
} den_app_input;

/* The states this struct does not keep, because an owner already answers them:
 *
 *   the refusal   den_startup_poll is sticky and den_startup_outcome() reads
 *                 DEN_START_REFUSED; a copy here would be a second answer
 *   the outcome   den_startup_outcome(), likewise
 *   the gap count den_gap_count()
 *   the flush     den_fb.flushing, owned by the display service (§12.12)
 *
 * `panel_error` is the one failure the engine cannot report: den_startup only
 * knows the step failed, and the reason is what the panel call returned. It is
 * a den_err and not a narrowed copy of one (§13.7).
 *
 * `display_faults` counts the flush calls that refused. The host suite reads
 * it; nothing on the device does yet, because §9.5's state log is one of the
 * gaps and a sink that dropped the report would be worse than no sink.
 *
 * Three more states are not here for the same reason: the selection is each
 * screen's own (`ui_router.<screen>.selected`), the accent is the router's
 * (§5.6's setting, §4.7's eighth row), and the framebuffer is den_bringup's.
 * This struct holds the router and the input service; it does not hold a second
 * copy of what either of them answers (§3.1.2). */
struct den_app
{
    den_app_panel        panel;      /* §10.8 group 0 */
    den_app_input        input_step; /* §6.2/§6.4/§6.6, polled first (§11.13) */
    den_app_display      display;    /* the flush state machine, §12.12 */
    den_bringup          bringup;    /* the working set: 153,600-byte framebuffer */
    den_sched            sched;
    den_startup          startup;
    den_watchdog         watchdog;
    den_ui_frame         ui_frame;   /* the surface the screens draw on (§5.4) */
    den_ui_router        ui_router;  /* which screen is in front (§4.3) */
    den_ui_albums        albums;
    den_ui_artists       artists;
    den_ui_playlists     playlists;
    den_ui_podcasts      podcasts;
    den_ui_audiobooks    audiobooks;
    den_ui_album_info    album_info;
    den_ui_artist_detail artist_detail;
    den_ui_playlist_detail playlist_detail;
    den_ui_podcast_detail podcast_detail;
    den_ui_audiobook_detail audiobook_detail;
    den_input            input;      /* the wheel's one poller (§1.2) */
    struct den_prefs    *prefs;      /* §9.5's state partition, or NULL */
    struct den_library_bridge *library;   /* the index's UI tables, or NULL */
    struct den_playback_bridge *playback; /* the audio path, or NULL */
    const den_lcd_panel *panel_table;    /* supplied by the board, never chosen here */
    den_backlight       *light;          /* may be NULL: a build with no PMU */
    den_time_t           album_tick_at;
    den_time_t           preview_at;
    den_time_t           update_shown_at;
    den_time_t           pin_status_at;
    const char          *pin_status;
    den_time_t           menu_down_at;   /* when Menu went down; §4.6's hold */
    den_time_t           last_activity_us; /* the light's idle timer (§4.7 row 5) */
    den_time_t           sleep_deadline_us; /* §4.1's sleep wake time, 0 when none */
    uint64_t             sleep_remaining_us; /* 120 minutes exceeds a 32-bit tick */
    den_time_t           sleep_last_us;   /* previous pass for the countdown */
    uint32_t             display_faults; /* begin/step failures; the suite reads it */
    uint32_t             prefs_faults;   /* accent writes the log refused */
    uint8_t              ui_dirty;       /* a screen was drawn, not yet pushed */
    uint8_t              booted;      /* §10.8's order finished */
    uint8_t              warm_boot;   /* the bootloader left the panel lit (§10.7) */
    uint8_t              menu_down;   /* Menu button currently held across polls */
    uint8_t              menu_hold_fired; /* this press has already held (§4.6) */
    uint8_t              light_off;   /* the backlight timeout put the light out */
    uint8_t              sleep_expired; /* §4.1's timer fired; main.c acts on it */
    uint8_t              sleep_mode_saved; /* last persisted den_ui_root_sleep */
    uint8_t              panel_asleep; /* light-off also slept the panel (Wave 4) */
    uint8_t              auto_standby_due; /* §6.6 idle power-off; main.c acts on it */
    uint8_t              charge_hold; /* main.c's battery load interlock */
    uint8_t              charging_active; /* main.c, after USB/battery polls; blocks standby */
    uint8_t              hold_active; /* §6.6 Hold as of the last input poll */
    uint8_t              pb_clock_dirty; /* last draw was the clock band only */
    uint8_t              redraw_needed_on_wake; /* the picture changed while dark */
    uint8_t              prev_playing; /* playing last pass; pause resets idle */
    den_time_t           last_input_us; /* last input or pause, us (idle ref) */
    uint32_t             draw_clock_only_count; /* clock-band-only redraws */
    den_app_lcd_clock_fn lcd_clock_fn; /* panel clock gate, or NULL */
    void                *lcd_clock_ctx;
    uint8_t              library_serviced;
    uint8_t              library_changed; /* window rebuilt in the current pass */
    uint8_t              sleep_mode_seen; /* the router sleep mode last serviced */
    uint8_t              accent_saved; /* the accent last loaded or persisted */
    uint8_t              backlight_saved; /* §4.7 row 5 index last loaded/persisted */
    uint8_t              brightness_saved; /* Brightness index last loaded/persisted */
    uint8_t              shuffle_saved; /* §4.7 row 4, 0 or 1 */
    uint8_t              repeat_saved;  /* §4.4's repeat word */
    uint8_t              volume_limit_saved; /* §4.7 row 6, level 0..5 */
    uint8_t              playback_speed_saved;
    den_time_t           otg_notice_until;
    uint8_t              eq_preset_saved;    /* §4.4's preset index */
    uint8_t              volume_saved;       /* §4.4's knob, 0..255 */
    uint8_t              battery_always_visible_saved; /* header icon, 0 or 1 */
    uint8_t              album_view_saved;
    uint8_t              player_saved;
    uint8_t              show_format_saved;
    uint8_t              replaygain_saved;
    int8_t               eq_custom_saved[5];
    uint8_t              eq_custom_active_saved;
    uint64_t             settings_ts_saved;
    /* The last game snapshots written to (or read from) the preference log,
     * so a pass compares bytes and appends only when a move changed a game. */
    uint8_t              game_options_saved;
    den_time_t           game_frame_at;
    den_time_t           game_tick_at;   /* last real-time game tick, us */
    uint8_t              memory_deck_bound; /* Cover Memory deck is bound */
    uint8_t              game2048_saved_valid;
    uint8_t              game2048_tiles_saved[16];
    uint32_t             game2048_score_saved;
    uint32_t             game2048_best_saved;
    uint8_t              game2048_aim_saved;
    uint8_t              game2048_over_saved;
    uint8_t              game2048_won_saved;
    uint8_t              game2048_keep_going_saved;
    uint32_t             game2048_rng_saved;
    uint8_t              sudoku_saved_valid;
    uint8_t              sudoku_entries_saved[81];
    uint8_t              sudoku_cursor_saved;
    uint8_t              sudoku_puzzle_saved;
    uint8_t              sudoku_solved_saved;
    /* The three click-wheel games keep their last snapshot bytes here, so a
     * pass compares bytes and appends only when a move changed the game. */
    uint8_t              solitaire_saved_valid;
    uint8_t              solitaire_saved[220];
    uint8_t              minesweeper_saved_valid;
    uint8_t              minesweeper_saved[111];
    uint8_t              othello_saved_valid;
    uint8_t              othello_saved[76];
    /* The four post-Othello games keep their last snapshot bytes the same
     * way: export, byte-compare, append only on change. */
    uint8_t              snake_saved_valid;
    uint8_t              snake_saved[320];
    uint8_t              connect4_saved_valid;
    uint8_t              connect4_saved[59];
    uint8_t              tetris_saved_valid;
    uint8_t              tetris_saved[233];
    uint8_t              memory_saved_valid;
    uint8_t              memory_saved[36];
    den_time_t           play_down_at;
    den_time_t           centre_down_at;
    den_time_t           prev_down_at;
    den_time_t           next_down_at;
    den_time_t           scrub_last_at;
    den_time_t           safe_mode_tick_at;
    uint8_t              play_down;
    uint8_t              play_hold_fired;
    uint8_t              centre_down;
    uint8_t              centre_hold_fired;
    uint8_t              prev_down;
    uint8_t              prev_scrub_active;
    uint8_t              next_down;
    uint8_t              next_scrub_active;
    uint8_t              safe_mode_counting; /* continuous Centre hold; release/invalidation cancels */
    uint8_t              ladder_active;
    /* §3.6's charging screen. The text is the program's because the screen
     * borrows it, and the cached level is what tells "changed" from "same
     * reading" without a second copy of the PMU's answer. */
    char                 battery_percent_text[8];
    char                 battery_track_title[64];
    char                 battery_track_artist[64];
    uint8_t              battery_charging_auto; /* the screen was entered by the cable */
    uint8_t              charging_dismissed;    /* dismissed by press; re-shows after 30 s idle */
    uint8_t              battery_seen;          /* a reading has been displayed */
    uint8_t              battery_usb_present;   /* plugged: usb_present or full */
    uint8_t              battery_usb_data_active; /* last usb_data_active seen */
    uint8_t              battery_percent_255;   /* the bar, 0..255 */
    uint8_t              battery_charging;      /* the state machine's word */
    uint8_t              battery_full;          /* the state machine's full bit */
    /* The last playback picture actually drawn, so den_app_poll redraws
     * only when the visible second, progress byte, play state or track
     * changed. `draw_pending` is the retry owed when a draw refused or
     * the LCD was still flushing: cleared only by a clean draw. */
    uint32_t             last_drawn_elapsed_s;
    uint64_t             last_drawn_track_hash;
    uint8_t              last_drawn_progress_255;
    uint8_t              last_drawn_playing;
    uint8_t              draw_pending;
    /* The Now Playing picture as last drawn, field by field: when only the
     * clock group (elapsed/duration/remaining/progress/vinyl phase) moved,
     * the poll redraws the ~54-row clock band instead of the whole screen. */
    den_ui_now_playing   snap_now_playing;
    uint8_t              snap_valid;
    den_err              panel_error; /* den_bringup_boot's status, DEN_OK when none */
};

/* Build the one instance. Registers exactly the steps this image composes: the
 * panel's bring-up and the input participant; den_gaps.c is the (empty) list of
 * §10.8 steps this image does not run, and the suite's ratchet compares it
 * against this table.
 *
 * `wheel_read` is the raw word from the board — the injection §12.3 requires, so
 * this file contains no address. **NULL means an idle wheel**: the stub answers
 * zero, which is what a build without a board wheel reader must do rather than
 * leave the service with no reader at all (den_wheel.h refuses a NULL). The
 * firmware passes the stub today and `board/6g` will pass the real reader.
 *
 * A NULL `panel` is not refused here. §10.8 puts the judgement in the panel
 * step, and den_bringup_boot already answers DEN_ERR_ARGUMENT for it; keeping
 * that in one place is what lets the suite drive the refusal path a board with
 * no panel table would take.
 *
 * Errors: DEN_ERR_ARGUMENT (a NULL app, or a table that rejected its step),
 * DEN_ERR_FULL (a table with no room — not reachable with two steps, and mapped
 * rather than assumed), and any table's other status. */
den_err den_app_init(den_app *app, const den_lcd_panel *panel,
                     den_backlight *light, den_wheel_read_fn wheel_read);

/* The body of §12.11's loop, once per poll.
 *
 * Before §10.8's order has finished this advances the sequence a group at a
 * time and returns DEN_ERR_BUSY; the pass that finishes it binds the router to
 * the framebuffer, initialises the router and paints the Root screen (§4.1) —
 * the first screen a person sees — and returns DEN_OK. From then on each call is
 * one den_sched pass: the input participant polls the wheel once (§1.2), the
 * display participant does at most one flush step, so a band is the unit at
 * which the loop yields. A pass on which a button or a turn was dispatched
 * redraws through the router, and the dirty rows are what the next passes push
 * (§12.16).
 *
 * Errors: DEN_ERR_ARGUMENT for a NULL app, DEN_ERR_TIMEOUT once the sequence has
 * refused (§10.9: reaching a limit is a refusal, and it is sticky — the caller
 * decides whether to reset, and this module has no reset path). */
den_err den_app_poll(den_app *app);
den_err den_app_poll_paced(den_app *app, int audio_ready);
void den_app_confirm_update(den_app *app);

/* Switch the active screen from outside the input participant (e.g. USB Sync)
 * and request a frame for the display participant. A busy or dark panel
 * draws the new screen when it can next present a frame. */
den_err den_app_show_screen(den_app *app, den_ui_screen screen);

/* §3.6's charging screen, entered by the program rather than by a battery
 * reading: the USB bridge's charger-idle state (a cable with VBUS but no
 * host) calls this once, so the screen is the program's (battery_charging_auto)
 * and a later battery reading's exit rule may leave it. Also clears any
 * earlier button dismissal. A NULL app is a no-op. */
void den_app_force_charging(den_app *app);

/* While held, schedule only input and display. No media or settings work. */
void den_app_set_charge_hold(den_app *app, uint8_t held);

/* Finish pending DMA before sleeping the panel and gating its clock. */
void den_app_blank_display(den_app *app);

/* Bind §9.5's state partition, or unbind it with NULL. A bound store is read
 * once at boot (or immediately when this is called after the boot) to restore
 * §5.6's accent, and written whenever the accent changes. A NULL store — the
 * device today, because no partition-map reader is composed (den_gaps.c) — is
 * not an error: the accent lives for the session and the default boots.
 * DEN_ERR_ARGUMENT only for a NULL app. */
den_err den_app_set_prefs(den_app *app, struct den_prefs *prefs);

/* Say that the bootloader handed over a lit panel (§10.7's warm handoff). The
 * panel step then binds with den_bringup_attach and writes no frame, no GRAM,
 * and no backlight edge; a cold boot keeps den_bringup_boot. Called before the
 * first den_app_poll, and DEN_ERR_ARGUMENT only for a NULL app. */
den_err den_app_set_warm_boot(den_app *app, uint8_t warm);

/* Bind the library's UI tables and the audio path. Both are borrowed; NULL
 * unbinds. Called after the boot, when main has opened the index and the
 * decoders, so a build that has neither still boots. */
den_err den_app_set_library(den_app *app, struct den_library_bridge *library);
den_err den_app_set_playback(den_app *app, struct den_playback_bridge *playback);

/* §3.6's charging screen, one PMU reading at a time. Formats the percentage
 * ("84%") without a divide helper, maps it to the bar's 0..255, mirrors Now
 * Playing's title, artist and state into the screen's bottom bar, and decides
 * whether the cable owns the screen:
 *
 *   - a cable that is charging (or a full battery still on the adapter) while
 *     the Root is in front shows Charging and remembers that it did;
 *   - the screen that shows a cable's state leaves for the Root when the cable
 *     is gone, and only if the program was the one that entered it;
 *   - a screen the person opened is not taken by the cable, which is
 *     `usb_data_active`: the Sync screen owns the cable and Charging stays out.
 *
 * `ui_dirty` is raised when the visible text or bar actually changes, so an
 * idle pass over the same reading costs one comparison. This function owns
 * screen policy only; main.c assigns `charging_active` after USB and battery
 * polling so a stale reading cannot clear a newer VBUS interlock. Errors:
 * DEN_ERR_ARGUMENT for a NULL app or reading, DEN_ERR_STATE before the boot
 * (there is no router to show a screen on). */
den_err den_app_update_battery(den_app *app, const den_battery_status *batt,
                               uint8_t usb_data_active);

/* §4.7 row 7's own text. The program sets it once at boot ("0.2.0") and again
 * when a library is bound or unbound, because the row's second half is the
 * track count. Exposed for the settings suite, which checks the two forms
 * without a drive. Errors: DEN_ERR_ARGUMENT for a NULL app, DEN_ERR_STATE when
 * the text the program would write does not fit DEN_UI_ROUTER_ABOUT_MAX. */
den_err den_app_update_about(den_app *app);

/* Decode and import Companion /.denpod/settings.bin when its timestamp is new.
 * Byte 32's sleep_timer_minutes selects the unified device sleep timer and is
 * stored in prefs so the next boot restores the same root selection. Semantic
 * or setter refusal leaves the live router unchanged. Store refusals are
 * returned with their saved markers left retryable; the timestamp is appended
 * last and remembered only after every settings append succeeds. */
den_err den_app_import_settings_bin(den_app *app, const uint8_t *bytes,
                                    size_t length);

/* Bind the LCD clock gate (Wave 4). main.c binds den_board_6g_lcd_clock at
 * startup; NULL unbinds. A NULL app is a no-op. */
void den_app_set_lcd_clock(den_app *app, den_app_lcd_clock_fn fn,
                           void *context);

/* The power governor's pure policy (Wave 4): no register, no clock read —
 * every input arrives as an argument, so a host suite decides BOOST/NORMAL/
 * CRUISE, the WFI budget and the disk-sleep moment exactly as main.c will.
 * DEN_BOARD_PERF_* are den_board_6g.h's levels.
 *
 * Clocks here are not interchangeable. `now_us` is in den_time_t's wrapping
 * microsecond epoch — the same epoch as `last_input_us`, which is what the
 * 500 ms recent-input window subtracts — and is NOT main.c's fw_clock_ms,
 * whose accumulated milliseconds have a different epoch after the
 * microsecond counter wraps. The disk-sleep pair below is the reverse: both
 * of its arguments are elapsed milliseconds from one accumulated clock
 * (main.c's fw_clock_ms), so their subtraction is wrap-safe in that domain.
 * Each pair must stay within its own epoch. */
uint8_t den_app_desired_cpu_perf(const den_app *app, uint8_t usb_active,
                                 uint8_t disk_sleeping, uint8_t needs_boost,
                                 den_time_t now_us);
uint32_t den_app_desired_idle_us(const den_app *app, uint8_t usb_active,
                                 uint8_t busy_io);
uint8_t den_app_should_sleep_disk(const den_app *app, uint8_t disk_open,
                                  uint8_t disk_sleeping,
                                  uint8_t disk_can_sleep,
                                  uint32_t last_disk_ms, uint32_t now_ms);

/* --- internal to the den_app module family --------------------------------
 *
 * Not public API. These are the seams between den_app.c and its split modules
 * (den_app_input, den_app_power, den_app_settings, den_app_games_state,
 * den_app_import). Each module declares the exports it defines in its own
 * header; the ones den_app.c itself defines are declared here because
 * den_app.h is den_app.c's own header (§13.14). main.c, the bridges and the
 * suites use only the public API above.
 *
 * One millisecond and one minute in den_time_t's microseconds. The timer
 * header owns DEN_US_PER_MS and is main.c's to include (the lane's check keeps
 * the clock adoption in one file); these are the same units, shared by the
 * family members that multiply with them. The idle reference is kept in
 * den_time_t microseconds, never in divided milliseconds: subtracting two
 * already-divided timestamps breaks at the 2^32 µs wrap (a reference just
 * before it and a reading just after it differ by ~49 days in the millisecond
 * domain), so every idle elapsed subtracts in microseconds first and scales
 * the difference. 120 minutes is 7.2e9 µs: it exceeds both a 32-bit tick and
 * den_time.h's signed comparison window, so the sleep timer counts down by
 * wrap-safe unsigned deltas and keeps the deadline separately for diagnostics.
 */
#define APP_US_PER_MS 1000u
#define APP_US_PER_MINUTE 60000000u

/* §15.7's About row and the root's update notice carry the same version
 * string; device builds supply DEN_BUILD_HASH from git HEAD while host
 * simulations default to "dev" (each module that reads it keeps its own
 * #ifndef fallback). */
#define APP_VERSION_TEXT "0.2.0"

/* The one draw door: a clean draw refreshes the snapshot the poll compares
 * against; a refused draw or a draw landed while flushing owes a retry. */
den_err den_app_draw_router(den_app *app);
den_err den_app_paint_router(den_app *app);

/* 1 when the panel can present a frame right now (lit, awake, display on). */
uint8_t den_app_display_visible(const den_app *app);

/* Keep queue carry confined to its view, and display the existing blind player
 * when a new track starts while an identifying pane is selected. */
void den_app_reconcile_player_view(den_app *app);

/* Decimal, no divide helper: the divisor is the constant ten, which the pinned
 * compiler folds into a multiply (§1.2). Returns 0 when the buffer cannot hold
 * the number. */
uint32_t den_app_decimal(char *out, uint32_t capacity, uint32_t value);

#endif /* DEN_APP_H_INCLUDED */

