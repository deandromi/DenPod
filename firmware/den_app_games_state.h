/* den_app_games_state.h — the game-state module's contract within the den_app
 * family. Not public API: only den_app_settings.c calls these.
 */
#ifndef DEN_APP_GAMES_STATE_H_INCLUDED
#define DEN_APP_GAMES_STATE_H_INCLUDED

#include "den_app.h"

/* Restore the games from the bound store and take their first snapshots. */
void den_app_games_load(den_app *app);

/* Append what changed since the last snapshot; markers advance only on
 * success. */
void den_app_games_persist(den_app *app);

#endif /* DEN_APP_GAMES_STATE_H_INCLUDED */
