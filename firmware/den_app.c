/* den_app.c — §10.8's order, once, and §12.11's loop afterwards.
 *
 * The order is den_startup's: steps added in non-decreasing group order, each
 * with §10.9's limit, groups resolved before the next one starts. This file
 * adds one step, because one step has a module: the panel. The others are in
 * den_gaps.c, which is where a reader looks to find out what "the firmware" does
 * not do yet.
 */
#include "den_app.h"

#include <stddef.h>

#include "den_pattern.h"

/* The pass that ends the boot. It is the only picture this image draws, and it
 * is the display service's own report drawn as cells: green, red and grey
 * squares, no letter, no digit, no colour from §5 (§3.2's diagnostic rule).
 *
 * One cell is grey on a healthy panel — DEN_SELFTEST_DIRTY_ROW — because
 * nothing in the display service sets it, and this image will not set it from
 * the loop: the step's place in the report is before display-on, and a row
 * drawn afterwards would make the report's own order a lie. That is a question
 * for the display lane, reported rather than patched. */
static void app_enter_loop(den_app *app)
{
    app->outcome = den_startup_outcome(&app->startup);
    app->booted = 1u;
    den_selftest_page(&app->bringup.fb, &app->bringup.report);
}

/* §10.8's first firmware group: the panel.
 *
 * One call, and the deadline is not consulted, for a reason that is the display
 * service's rather than this file's: den_bringup_boot is a spine, not a state
 * machine — it runs clock, controller, panel init, first frame, display on and
 * the light in one function. It cannot be sliced from above without a second
 * version of it, and den_startup.h states the consequence: its limit is checked
 * on the way in and on the way out, not during (§10.9). The first sliced work
 * this image owns is the flush in the loop below.
 *
 * A failure is reported as DEN_ERR_STATE — the panel is not in the state the
 * sequence needs — because that is the whole truth den_startup needs: the step
 * did not complete. The specific reason is kept in panel_error, where the report
 * can name it. It is not an inspection of the display service's code: it is the
 * den_err that call returned. */
static den_err panel_step(den_startup_step *self, den_time_t deadline)
{
    den_app_panel *panel = (den_app_panel *)self;
    den_app *app = panel->app;
    den_err err;

    (void)deadline;

    if (app->panel_table == NULL)
    {
        app->panel_error = (uint8_t)DEN_ERR_ARGUMENT;
        return DEN_ERR_STATE;
    }

    err = den_bringup_boot(&app->bringup, app->panel_table, app->light);
    if (err != DEN_OK)
    {
        app->panel_error = (uint8_t)err;
        return DEN_ERR_STATE;
    }
    return DEN_OK;
}

/* The loop's one participant, and the reason the loop is a loop rather than a
 * flush call: §12.12 says a transfer in flight is a state machine driven from
 * the yield loop, and den_fb.h names the caller — "on a device the main loop
 * calls den_fb_flush_step itself".
 *
 * At most one step per pass. That is the declared boundary: a band is one
 * window, one DMA start, and the rows it covers, and the framebuffer keeps
 * next_row, so returning between bands loses nothing and a whole screen is
 * pushed over several passes instead of one long one. An idle pass — nothing
 * dirty, nothing in flight — reads the dirty mask and returns without touching
 * the controller.
 *
 * The deadline is not consulted here either, and the honest reason is that the
 * unit is already one step: the scheduler measures it against slice_us and
 * names this participant in the watchdog when a pass overruns (§12.11). Using
 * the deadline would mean looping bands until it passed, which turns the yield
 * into an interval rather than a boundary and makes the slice untestable on a
 * host whose clock only the suite advances. */
static void display_step(den_sched_participant *self, den_time_t deadline)
{
    den_app_display *display = (den_app_display *)self;
    den_app *app = display->app;
    den_fb *fb = &app->bringup.fb;
    uint8_t done = 0u;
    den_err err;

    (void)deadline;

    if (app->booted == 0u)
    {
        return; /* §10.8's order owns the boot; the loop begins after it */
    }

    if (app->flushing == 0u)
    {
        if (den_fb_dirty_rows(fb) == 0u)
        {
            return;
        }
        err = den_fb_flush_begin(fb);
        if (err != DEN_OK)
        {
            app->display_faults++;
            return;
        }
        app->flushing = 1u;
    }

    err = den_fb_flush_step(fb, &done);
    if (err != DEN_OK)
    {
        /* The framebuffer has already dropped its own sequence; this flag is
         * this module's copy of the same fact and must not disagree with it. */
        app->display_faults++;
        app->flushing = 0u;
        return;
    }
    if (done != 0u)
    {
        app->flushing = 0u;
    }
}

den_err den_app_init(den_app *app, const den_lcd_panel *panel,
                     den_backlight *light)
{
    den_err status;

    if (app == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }

    app->panel_table = panel;
    app->light = light;
    app->unbuilt = den_gap_count();
    app->display_faults = 0u;
    app->booted = 0u;
    app->refused = 0u;
    app->outcome = (uint8_t)DEN_START_RUNNING;
    app->flushing = 0u;
    app->panel_error = (uint8_t)DEN_OK;

    /* §10.8 group 0. The limit is the provisional bound from the header, and
     * the expiry is a refusal: a panel that will not come up is the one thing
     * this image promises, so there is nothing to degrade to. */
    app->panel.step.name = "panel";
    app->panel.step.timeout_us = DEN_APP_PANEL_LIMIT_US;
    app->panel.step.step = panel_step;
    app->panel.step.group = 0u;
    app->panel.step.on_expiry = (uint8_t)DEN_START_REFUSE;
    app->panel.app = app;

    /* The only participant, registered first because it is the only one; when
     * the wheel's step lands it goes ahead of this one (§11.13 reserves the
     * slot), and den_sched.h's order rule is what makes that true. */
    app->display.part.name = "display";
    app->display.part.slice_us = DEN_APP_DISPLAY_SLICE_US;
    app->display.part.step = display_step;
    app->display.app = app;

    status = den_startup_init(&app->startup);
    if (status != DEN_OK)
    {
        return status;
    }
    status = den_startup_add(&app->startup, &app->panel.step);
    if (status != DEN_OK)
    {
        return status;
    }

    /* No sink. A slip is counted, named and kept, which is §12.11's half of the
     * contract; the half that reads it on a device has nowhere to write yet —
     * §9.5's state log is one of the gaps, and a sink that dropped the report
     * would be worse than the absence of one. The suite reads the counters. */
    den_watchdog_init(&app->watchdog, NULL);
    status = den_sched_init(&app->sched, &app->watchdog, DEN_SCHED_PASS_DEADLINE_US);
    if (status != DEN_OK)
    {
        return status;
    }
    return den_sched_add(&app->sched, &app->display.part);
}

den_err den_app_poll(den_app *app)
{
    den_err status;

    if (app == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }

    if (app->booted == 0u)
    {
        /* Sticky, so a caller that ignores the first refusal cannot restart the
         * sequence by calling again: §10.9's expiry is a refusal, not a retry. */
        if (app->refused != 0u)
        {
            return DEN_ERR_TIMEOUT;
        }

        status = den_startup_poll(&app->startup, den_time_now());
        if (status == DEN_ERR_TIMEOUT)
        {
            app->refused = 1u;
            app->outcome = (uint8_t)DEN_START_REFUSED;
            return DEN_ERR_TIMEOUT;
        }
        if (den_startup_finished(&app->startup) != 0)
        {
            app_enter_loop(app);
            return DEN_OK;
        }
        return DEN_ERR_BUSY;
    }

    den_sched_pass(&app->sched);
    return DEN_OK;
}
