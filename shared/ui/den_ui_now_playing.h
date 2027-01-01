/* den_ui_now_playing.h — DenPod Now Playing horizontal stack (§4.4).
 *
 * Four views cycled by Centre (§4.4):
 *   FULL    — 112x112 cover, two-line title and metadata
 *             with progress, elapsed and total time, and transient volume bar.
 *   MINIMAL — centered 112x112 cover, title, and artist only.
 *   LYRICS  — turntable plinth with vinyl + tonearm/pickup on the left,
 *             lyrics with accent marker on the right.
 *   QUEUE   — Now Playing mini-card on top + numbered Up Next list below.
 */
#ifndef DEN_UI_NOW_PLAYING_H_INCLUDED
#define DEN_UI_NOW_PLAYING_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_frame.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define DEN_UI_NP_COVER_SIZE 112u
#define DEN_UI_NP_LEVELS 74u
#define DEN_UI_NP_LYRIC_ROWS 5u
#define DEN_UI_NP_QUEUE_ROWS 4u
#define DEN_UI_NP_NOTE_ROWS 9u

typedef enum den_ui_np_view
{
    DEN_UI_NP_VIEW_FULL = 0,
    DEN_UI_NP_VIEW_MINIMAL,
    DEN_UI_NP_VIEW_LYRICS,
    DEN_UI_NP_VIEW_QUEUE,
    DEN_UI_NP_VIEW_NOTES,
    DEN_UI_NP_VIEW_COUNT
} den_ui_np_view;

typedef enum den_ui_np_repeat
{
    DEN_UI_NP_REPEAT_OFF = 0,
    DEN_UI_NP_REPEAT_ALL,
    DEN_UI_NP_REPEAT_ONE
} den_ui_np_repeat;

typedef struct den_ui_np_queue_item
{
    const char *number;   /* UTF-8, Plex 11, e.g. "02" */
    const char *title;    /* UTF-8, Playfair 17 */
    const char *duration; /* UTF-8, Plex 11, right-aligned; NULL for none */
} den_ui_np_queue_item;

enum { DEN_UI_NP_BESIDE, DEN_UI_NP_SLEEVE, DEN_UI_NP_LAYOUT_COUNT };
enum { DEN_UI_NP_STUDIO, DEN_UI_NP_PLAYHEAD, DEN_UI_NP_WAVEFORM, DEN_UI_NP_STYLE_COUNT };

typedef struct den_ui_now_playing
{
    uint32_t revision;          /* non-clock visual and policy changes */
    uint8_t view;               /* den_ui_np_view */
    uint8_t playing;            /* non-zero when playing */
    uint8_t shuffle;            /* non-zero when shuffle is on */
    uint8_t repeat;             /* den_ui_np_repeat */
    uint8_t layout;
    uint8_t progress_style;
    uint8_t waveform[DEN_UI_NP_LEVELS];
    uint8_t bands[8], bpm;
    uint8_t energy;             /* Sonic DNA energy (0..255) */
    uint8_t dynamics;           /* Sonic DNA dynamics (0..255) */
    uint8_t pulse;              /* Sonic DNA rhythmic confidence (0..255) */
    uint8_t waveform_complete;
    uint8_t show_format;        /* §4.4: format/bitrate toggleable in Settings */
    uint8_t progress_255;       /* 0..255 track progress */
    uint8_t volume_255;         /* 0..255 volume level */
    uint8_t volume_visible;     /* non-zero while volume overlay is shown */
    uint8_t volume_ceiling;     /* 0 or 255 = uncapped; else max volume_255 */
    uint8_t playback_speed;     /* 0=1.0x, 1=0.85x, 2=1.15x, 3=1.25x, 4=1.5x */
    uint8_t vinyl_phase;        /* 0..3 rotation phase for vinyl view */
    uint8_t cover_kind;         /* fallback palette index (0..5) */
    uint8_t queue_carrying;     /* non-zero while reordering picked-up row */
    uint8_t scrub_active;       /* non-zero while Prev/Next hold scrubs */
    uint8_t blind_mode;
    uint8_t blind_revealed;
    uint8_t premiere_mode;

    const char *title;
    const char *artist;
    const char *album;
    const char *track_of;       /* e.g. "1 of 5" */
    const char *elapsed;        /* e.g. "4:41" */
    const char *duration;       /* e.g. "09:22" */
    const char *remaining;      /* e.g. "-4:41" */
    const char *format;         /* e.g. "FLAC 24/96" */
    const den_rgb565 *cover_112;/* optional 112x112 RGB565 cover, or NULL.
                                   The scaled-tile cache keys on this pointer
                                   plus the content and the revision, so a
                                   caller that replaces the cover's pixels
                                   under the same pointer must bump revision
                                   (the firmware bridge does, on every
                                   publication). */

    const char *const *lyrics;
    uint32_t lyric_count;
    uint32_t lyric_first;       /* top visible lyric line */
    uint16_t lyric_fraction;
    uint32_t lyric_active;      /* highlighted lyric line */
    uint32_t lyric_selected;    /* wheel-targeted lyric line while browsing */
    uint32_t lyric_seek_index;  /* confirmed lyric line awaiting firmware seek */
    uint8_t lyric_browsing;     /* non-zero while user scrolled to pick a line */
    uint8_t lyric_seek_pending; /* one-shot flag consumed by firmware */

    const char *liner_note;
    uint32_t note_lines;
    uint32_t note_first;

    const den_ui_np_queue_item *queue;
    uint32_t queue_count;
    uint32_t queue_selected;
    uint32_t queue_first;
    const char *queue_count_text;

    den_ui_room_state room_override;
    uint32_t queue_base;          /* logical index of queue[0]; 0 = legacy full array */
    uint32_t queue_window;        /* queue[] length; 0 = unbounded from queue_base */
} den_ui_now_playing;

void den_ui_now_playing_init(den_ui_now_playing *np);

/* Observe direct assignments by callers with shared screen state. If the
 * revision still matches the previous picture, mark any visible change. */
void den_ui_now_playing_sync_revision(den_ui_now_playing *np,
                                      const den_ui_now_playing *previous);

/* The caller owns the NUL-terminated note until the next call. NULL removes
 * the optional view. A new note starts at its first line. */
void den_ui_now_playing_set_liner_note(den_ui_now_playing *np, const char *note);

/* Cycle to the next view in the stack (§4.4), or confirm a browsed
 * lyric line for seek when lyric_browsing is active. */
void den_ui_now_playing_press_center(den_ui_now_playing *np);

/* Consume a pending lyric-line seek confirmed by Centre. Returns 1 and writes
 * *out_index once; 0 otherwise. */
uint8_t den_ui_now_playing_take_lyric_seek(den_ui_now_playing *np,
                                           uint32_t *out_index);

/* Handle Menu (§4.6): returns 0 if it stepped back to FULL from another view,
 * or 1 if already at FULL (caller should leave Now Playing). */
uint8_t den_ui_now_playing_press_menu(den_ui_now_playing *np);

/* Handle wheel delta: adjusts volume in FULL/MINIMAL, scrolls text in
 * LYRICS/NOTES, or scrolls the queue selection in QUEUE. */
void den_ui_now_playing_wheel(den_ui_now_playing *np, int32_t delta);

/* Draw the active Now Playing view into `frame`. */
den_err den_ui_now_playing_draw(den_ui_frame *frame,
                                const den_ui_now_playing *np);

/* Redraw only the FULL view's clock band: the transport deck with its
 * progress line, playback mode and two timestamps. The
 * cover, metadata, header, and volume bar are left untouched, so a
 * one-second tick marks only the deck's rows dirty. The band is drawn by
 * the same code as the full draw, so the pixels are identical to it.
 * DEN_ERR_ARGUMENT in any view other than FULL, where there is no such
 * band; the caller full-draws for every other change. */
den_err den_ui_now_playing_draw_clock(den_ui_frame *frame,
                                      const den_ui_now_playing *np);

#endif /* DEN_UI_NOW_PLAYING_H_INCLUDED */
