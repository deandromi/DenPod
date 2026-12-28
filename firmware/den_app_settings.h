/* den_app_settings.h — the settings module's contract within the den_app
 * family. Not public API: the seams den_app.c, den_app_power.c and
 * den_app_import.c call into den_app_settings.c.
 */
#ifndef DEN_APP_SETTINGS_H_INCLUDED
#define DEN_APP_SETTINGS_H_INCLUDED

#include "den_app.h"

/* Restore every setting from the bound store (or leave the defaults), and
 * append what changed since the last load or write. */
void den_app_settings_load(den_app *app);
void den_app_settings_persist(den_app *app);

/* The sleep timer's own pair: one logical choice carried by two records, its
 * marker advanced only when both appends succeed. */
void den_app_settings_persist_sleep_timer(den_app *app);

/* State key 18 packs layout in bit zero and progress style in bits 1..2. */
uint8_t den_app_settings_player_style(const den_ui_now_playing *np);

#endif /* DEN_APP_SETTINGS_H_INCLUDED */
