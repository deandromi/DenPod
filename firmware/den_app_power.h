/* den_app_power.h — the power module's contract within the den_app family.
 *
 * Not public API: the public power entry points (den_app_set_charge_hold,
 * den_app_blank_display, den_app_update_battery, the governor triple) are
 * declared in den_app.h. These are the seams the other modules call.
 */
#ifndef DEN_APP_POWER_H_INCLUDED
#define DEN_APP_POWER_H_INCLUDED

#include "den_app.h"

/* Push the router's brightness level to the light, capped by Charge Hold. */
void den_app_power_apply_brightness(den_app *app);

/* A person touched the device: wake the light without moving anything (§3.6)
 * and restart the idle timers. */
void den_app_power_note_activity(den_app *app);

/* §8.9's interaction allowlist, and the pass that closes the router's
 * bypasses at the firmware composition seam. */
uint8_t den_app_power_safe_mode_screen_allowed(den_ui_screen screen);
uint8_t den_app_power_safe_mode_enforce(den_app *app);
uint8_t den_app_power_safe_mode_countdown_cancel(den_app *app);

/* §4.7 row 5's timeout as milliseconds, capped by Charge Hold; 0 is "always
 * on". */
uint32_t den_app_power_backlight_timeout_ms(const den_app *app);

/* The backlight timeout and the §4.1 sleep timer plus §6.6 standby, once per
 * loop pass. */
void den_app_power_service_backlight(den_app *app);
void den_app_power_service_timers(den_app *app);

#endif /* DEN_APP_POWER_H_INCLUDED */
