/* den_app.h — the firmware's body: §10.8's order once, then §12.11's loop.
 *
 * This is the program of §12.2's last row that is not a layer: it owns no
 * contract of its own, it composes the layers below it and it is the only place
 * that knows the order. Everything it does, it does by calling a module that
 * owns the work:
 *
 *   the panel      den_bringup_* (§10.7, §12.16) — a pattern, never a screen
 *   the order      den_startup (§10.8's groups, §10.9's limits)
 *   the loop       den_sched and den_watchdog (§12.11's slice and report)
 *   the screen     den_fb's flush state machine, one step per pass (§12.12)
 *   the gaps       den_gaps.c, the steps this image does not run
 *
 * What it deliberately does not do: it does not touch a register (that is the
 * HAL, §12.3), it does not allocate (one instance is a static, §12.10), and it
 * does not decide when to sleep — there is no idle path to decide with, and
 * §10.6's third budget needs a device.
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

typedef struct den_app den_app;

/* den_sched.h's first-member idiom, twice: the participant and the step are the
 * first members of their own structs, so each step function recovers its state
 * with a cast the language defines (C99 6.7.2.1p13). The typed pointer back to
 * the program is `the only argument` §12.15 allows a driver to need: the
 * scheduler and the startup engine both hand a step only itself. */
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
 * gaps and a sink that dropped the report would be worse than no sink. */
struct den_app
{
    den_app_panel        panel;      /* §10.8 group 0 */
    den_app_display      display;    /* the flush state machine, §12.12 */
    den_bringup          bringup;    /* the working set: 153,600-byte framebuffer */
    den_sched            sched;
    den_startup          startup;
    den_watchdog         watchdog;
    const den_lcd_panel *panel_table;    /* supplied by the board, never chosen here */
    den_backlight       *light;          /* may be NULL: a build with no PMU */
    uint32_t             display_faults; /* begin/step failures; the suite reads it */
    uint8_t              booted;      /* §10.8's order finished */
    den_err              panel_error; /* den_bringup_boot's status, DEN_OK when none */
};

/* Build the one instance. Registers exactly the steps this image composes:
 * today one (the panel), with the rest named in den_gaps.c.
 *
 * A NULL `panel` is not refused here. §10.8 puts the judgement in the panel
 * step, and den_bringup_boot already answers DEN_ERR_ARGUMENT for it; keeping
 * that in one place is what lets the suite drive the refusal path a board with
 * no panel table would take.
 *
 * Errors: DEN_ERR_ARGUMENT (a NULL app, or a table that rejected its step),
 * DEN_ERR_FULL (a table with no room — not reachable with one step, and mapped
 * rather than assumed), and any table's other status. */
den_err den_app_init(den_app *app, const den_lcd_panel *panel,
                     den_backlight *light);

/* The body of §12.11's loop, once per poll.
 *
 * Before §10.8's order has finished this advances the sequence a group at a
 * time and returns DEN_ERR_BUSY; the pass that finishes it paints the display
 * service's own self-test page — a pattern, not a screen (§3.2) — and returns
 * DEN_OK. From then on each call is one den_sched pass, and the display
 * participant does at most one flush step, so a band is the unit at which the
 * loop yields.
 *
 * Errors: DEN_ERR_ARGUMENT for a NULL app, DEN_ERR_TIMEOUT once the sequence has
 * refused (§10.9: reaching a limit is a refusal, and it is sticky — the caller
 * decides whether to reset, and this module has no reset path). */
den_err den_app_poll(den_app *app);

#endif /* DEN_APP_H_INCLUDED */
