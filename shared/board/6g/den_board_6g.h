/* den_board_6g.h — the facts of the 6G board, and nothing else.
 *
 * §12.6: board/ contains no shared logic, only the facts of a board — the
 * moment a board file grows an `if`, the abstraction has failed somewhere
 * above it. Selecting a panel is therefore a table index, not a branch.
 */
#ifndef DEN_BOARD_6G_H_INCLUDED
#define DEN_BOARD_6G_H_INCLUDED

#include <stdint.h>

#include "den_lcd.h"

#define DEN_BOARD_6G_PANEL_W 320u
#define DEN_BOARD_6G_PANEL_H 240u
#define DEN_BOARD_6G_PANEL_TYPES 4u

/* The panel this board is fitted with, chosen by the two ID straps on port 6
 * (donor firmware/target/arm/s5l8702/ipod6g/lcd-6g.c lcd_target_get_info). */
const den_lcd_panel *den_board_6g_panel(void);

#endif /* DEN_BOARD_6G_H_INCLUDED */
