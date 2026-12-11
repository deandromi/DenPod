/* den_ui_root.h — the DenPod root screen (4px-grid editorial layout).
 *
 * Left:  the §4.1 navigation list — the eight rows of the first version plus
 *        Games (§4.1: "Games join this list when they exist"), 12 px margin,
 *        3 px edge mark on the active row (§5.4). Nine rows at the settled
 *        row height do not fit 240 px, so the list is windowed: eight rows
 *        show whole and the ninth is cut by the panel edge, which is §5.4's
 *        own scroll cue ("a row cut in half means there is more"), and the
 *        window follows the selection so the selected row is always whole.
 * Top:   DenPod wordmark and §5.3's isometric room in the corner (§15.2).
 * Right: top half mirrors the selected row's context; bottom half anchors
 *        Now Playing (56x56 art, title, artist, progress hairline).
 *
 * Sleep timer is inline: pressing Centre on "Sleep timer" moves focus into
 * the right-hand preview pane rather than pushing a new screen; pressing
 * Centre again sets the timer and returns focus to the list.
 */
#ifndef DEN_UI_ROOT_H_INCLUDED
#define DEN_UI_ROOT_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_frame.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define DEN_UI_ROOT_COUNT 9u
#define DEN_UI_ROOT_PREVIEW_ROWS 3u
#define DEN_UI_ROOT_SLEEP_COUNT 4u
#define DEN_UI_ROOT_COVER_SIZE 56u

typedef enum den_ui_root_item
{
    DEN_UI_ROOT_ALBUMS = 0,
    DEN_UI_ROOT_ARTISTS,
    DEN_UI_ROOT_PLAYLISTS,
    DEN_UI_ROOT_PODCASTS,
    DEN_UI_ROOT_AUDIOBOOKS,
    DEN_UI_ROOT_RECENT,
    DEN_UI_ROOT_SLEEP,
    DEN_UI_ROOT_GAMES,
    DEN_UI_ROOT_SETTINGS
} den_ui_root_item;

typedef enum den_ui_root_focus
{
    DEN_UI_ROOT_FOCUS_NAV = 0,
    DEN_UI_ROOT_FOCUS_PREVIEW
} den_ui_root_focus;

typedef enum den_ui_root_sleep
{
    DEN_UI_SLEEP_OFF = 0,
    DEN_UI_SLEEP_15M,
    DEN_UI_SLEEP_30M,
    DEN_UI_SLEEP_ALBUM
} den_ui_root_sleep;

typedef enum den_ui_root_action
{
    DEN_UI_ROOT_ACT_NONE = 0,     /* focus moved inline (e.g. into Sleep timer) */
    DEN_UI_ROOT_ACT_OPEN,         /* open *out_item screen */
    DEN_UI_ROOT_ACT_SLEEP_SET     /* sleep_active updated; focus back in nav */
} den_ui_root_action;

typedef struct den_ui_root_preview
{
    const char *subtitle;
    const char *rows[DEN_UI_ROOT_PREVIEW_ROWS];
    const char *counts[DEN_UI_ROOT_PREVIEW_ROWS];
} den_ui_root_preview;

typedef struct den_ui_root_now_playing
{
    uint8_t active;         /* non-zero when a track is loaded */
    uint8_t playing;        /* non-zero when playing (animates room state) */
    uint8_t progress_255;   /* 0..255 track progress */
    const char *title;
    const char *artist;
    const char *elapsed;
    const char *duration;
    const den_rgb565 *cover_56; /* optional 56x56 RGB565 cover, or NULL */
} den_ui_root_now_playing;

typedef struct den_ui_root
{
    uint8_t selected;       /* den_ui_root_item (0..COUNT-1) */
    uint8_t focus;          /* den_ui_root_focus */
    uint8_t sleep_active;   /* den_ui_root_sleep (0..3) */
    uint8_t sleep_cursor;   /* den_ui_root_sleep (0..3) while in preview */
    den_ui_root_preview previews[DEN_UI_ROOT_COUNT];
    den_ui_root_now_playing now_playing;
    den_ui_room_state room_override; /* QUIET/PLAYING derived if QUIET */
} den_ui_root;

void den_ui_root_init(den_ui_root *root);

/* Move selection in the active pane (nav or inline sleep preview), clamped. */
void den_ui_root_move(den_ui_root *root, int32_t delta);

/* Handle Centre button. On Sleep timer, transfers focus inline to preview
 * without opening a new window. */
den_ui_root_action den_ui_root_press_center(den_ui_root *root,
                                            den_ui_root_item *out_item);

/* Handle Menu button: cancels inline preview focus back to nav; at nav, no-op. */
void den_ui_root_press_menu(den_ui_root *root);

/* Return the label for a root item or sleep option. */
const char *den_ui_root_item_label(den_ui_root_item item);
const char *den_ui_root_sleep_label(den_ui_root_sleep opt);

/* Draw the complete 320x240 root screen into `frame`. */
den_err den_ui_root_draw(den_ui_frame *frame, const den_ui_root *root);

#endif /* DEN_UI_ROOT_H_INCLUDED */
