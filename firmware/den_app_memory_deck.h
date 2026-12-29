/* den_app_memory_deck.h — Cover Memory's library deck binding, split from
 * den_app.c to keep it within its line budget (§1.4's cousin rule).
 *
 * Not public API: only den_app.c calls this.
 */
#ifndef DEN_APP_MEMORY_DECK_H_INCLUDED
#define DEN_APP_MEMORY_DECK_H_INCLUDED

#include "den_app.h"

/* Bind Cover Memory's deck from the library's cached album window, copying
 * each 112x112 cover out of the bridge's single cache slot into static
 * storage so eight distinct covers coexist. Sets app->memory_deck_bound. */
void den_app_memory_deck_bind(den_app *app);

#endif /* DEN_APP_MEMORY_DECK_H_INCLUDED */
