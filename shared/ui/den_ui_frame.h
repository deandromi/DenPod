/* den_ui_frame.h — §5.4's grid and §5.6's roles, as the one surface a screen
 * draws on.
 *
 * This module is deliberately thin, and the thinness is the design. The
 * framebuffer already knows how to fill a rectangle and mark the rows it wrote
 * (den_fb.h, §12.16), so this file fills nothing twice (§3.1.2). What it adds is
 * the two things a screen needs and a framebuffer must not know:
 *
 *   the roles   §5.6's palette as five names rather than five hex values, so
 *               replacing the palette is an edit to one table and not a search
 *               through every screen. §5.6 asks for exactly this and the type of
 *               the table is the answer.
 *   the clip    a screen draws inside a viewport smaller than the panel, and the
 *               arithmetic that decides which part of a rectangle survives is
 *               layout's, not the panel's. It is also what keeps §12.16's
 *               dirty-row rule honest: a clipped rectangle marks only the rows
 *               it really wrote, never the screen.
 *
 * The layout numbers are §5.4's and they live here once. The type scale is not
 * here: 34/17/14/11 belong to den_ui_type.h when that module lands, because an
 * atlas and a grid fail in different ways and a number in two files is a number
 * that will disagree with itself.
 *
 * §5.4 leaves 32 pixels out of 240 for "the margins and the eyebrow". Which part
 * of that is margin and which is the eyebrow is a screen's decision and §3.2
 * keeps it with the owner, so this module takes the top of the list as an
 * argument and never places the eyebrow itself.
 *
 * No divide anywhere: this core has no divide instruction (§1.2), so the row
 * arithmetic counts and the grid snapping masks. Four is a power of two and
 * §5.4 makes it the base; if that ever changes, this file changes with it.
 */
#ifndef DEN_UI_FRAME_H_INCLUDED
#define DEN_UI_FRAME_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_fb.h"

/* §5.4, the tokens. One copy, and every screen reads this copy. */
#define DEN_UI_GRID 4u          /* the base grid */
#define DEN_UI_MARGIN 12u       /* the left and right margin */
#define DEN_UI_COLUMN (DEN_FB_W - (2u * DEN_UI_MARGIN)) /* 296 px */
#define DEN_UI_ROW 26u          /* one row of §4.1's list */
#define DEN_UI_ROWS 8u          /* §5.4: eight rows in the compact density */
#define DEN_UI_BLOCK_H (DEN_UI_ROWS * DEN_UI_ROW) /* 208 px */
#define DEN_UI_RULE_PX 1u      /* the only rule §5.4 allows */

/* §5.6: roles, not values. The order is the table's order and nothing outside
 * this module may index it by number. */
typedef enum den_ui_role
{
    DEN_UI_GROUND = 0,   /* the wall: white */
    DEN_UI_INK,          /* names and body: 18:1 against the ground */
    DEN_UI_MUTED,        /* meta text only, never a name */
    DEN_UI_HAIRLINE_ROLE,/* the rule under a list block */
    DEN_UI_ACCENT,       /* once per screen at most */
    DEN_UI_ROLE_COUNT
} den_ui_role;

/* §5.6's accents, as named values rather than five hex literals in five files.
 * The accent is a person's choice in the product and the table is the setting's
 * only storage: the owner asked on 2026-11-28 that every accent already drawn
 * stay available, and this enum is what "available" means. Two of the five —
 * terracotta and indigo — are not §5.3's room colours; the other three are, and
 * choosing one gives the selection the same meaning as a room state. */
typedef enum den_ui_accent
{
    DEN_UI_ACCENT_TERRACOTTA = 0, /* §5.6's default */
    DEN_UI_ACCENT_BLUE,           /* §5.3's error room */
    DEN_UI_ACCENT_GREEN,          /* §5.3's syncing room */
    DEN_UI_ACCENT_RED,            /* §5.3's empty room */
    DEN_UI_ACCENT_INDIGO,         /* a cool accent, not a room colour */
    DEN_UI_ACCENT_COUNT
} den_ui_accent;

typedef struct den_ui_palette
{
    den_rgb565 rgb[DEN_UI_ROLE_COUNT];
} den_ui_palette;

typedef struct den_ui_rect
{
    uint16_t x;
    uint16_t y;
    uint16_t w;
    uint16_t h;
} den_ui_rect;

/* Elapsed time in microseconds. A zeroed frame is a still rendering. */
enum { DEN_UI_PRESS = 144000, DEN_UI_SELECT = 120000, DEN_UI_PAGE = 224000,
       DEN_UI_COVER = 360000, DEN_UI_TRACK_TIME = 384000, DEN_UI_FRAME_US = 16000, DEN_UI_GAME_STEPS = 10 };
typedef struct den_ui_motion
{
    /* Navigation and focus run independently of playback and the wheel. */
    uint32_t page_at, focus_at, tile, rotation, track_at;
    uint8_t track_change;
    uint16_t track_progress;
    uint16_t page_progress, focus_progress;
    uint8_t depth, pane, prior_pane, focus_active, card;
    int8_t direction;
    int16_t focus_y, focus_x, dy, dx, start_y, start_x;
    uint32_t pulse, preview_at;
    uint16_t sweep, preview, rhythm, palette_progress;
    uint8_t prior_home, prior_index, preview_active, last_index;
    uint32_t started, sampled, duration, first, queue, selection;
    uint16_t progress, cover_x, cover_y;
    uint8_t ready, screen, previous, home, phase, playing, volume, carry;
    int16_t marker, origin, scroll;
    int8_t levels[5], from[5];
    uint32_t audible, boot_at, reorder_at;
    uint8_t reorder, pending_order, history_slot, entering;
    int8_t delta[4];
    uint8_t boot, toggle, setting, enabled, intro;
    uint32_t wheel_at, best, record_at, palette_at, end_at, append_at;
    uint8_t wheel, force, moon, chess_from, chess_to, moving, record, ended, append;
    uint8_t colors[2][3][3], prior[2][3][3], palette_valid, blending;
    uint8_t play_change, volume_change, queue_change, home_change, eq_change;
} den_ui_motion;

static inline int den_ui_between(int a, int b, unsigned t)
{
    return a + (((b-a)*(int)t + 128) >> 8);
}

static inline unsigned den_ui_ease(uint32_t elapsed, uint32_t duration)
{
    unsigned t;
    if (elapsed >= duration) return 256u;
    /* Fixed point smoothstep. No runtime division on the player. */
    t = 0u;
    for (unsigned bit=0;bit<8u;bit++)
    {
        elapsed <<= 1;
        t <<= 1;
        if (elapsed >= duration) { elapsed -= duration; ++t; }
    }
    return (t*t*(768u-2u*t)+32768u)>>16;
}

/* The leading edge starts first. Each row has settled by the last sample. */
static inline unsigned den_ui_arrival(const den_ui_motion *m, unsigned index)
{
    if (!m->direction) return 256u;
    unsigned delay = index<8u ? index*8u : 64u;
    return den_ui_ease(m->page_progress>delay ? m->page_progress-delay : 0u,192u);
}

static inline int den_ui_arrival_y(const den_ui_motion *m, unsigned index)
{
    return m->direction*den_ui_between(5,0,den_ui_arrival(m,index));
}



static inline int den_ui_row_offset(const den_ui_motion *m)
{
    /* Active wheel-scroll travel glides across a full row (§5.4's 26 px)
     * on the already-eased progress and settles to exactly 0 at rest
     * (progress 256 or no scroll), so steady-state frames are untouched. */
    return m->scroll * den_ui_between((int)DEN_UI_ROW,0,m->progress);
}

typedef struct den_ui_frame
{
    den_ui_motion motion;
    den_fb *fb;                 /* the one buffer; never this module's */
    const den_ui_palette *palette;
    den_ui_rect clip;           /* the viewport, in panel pixels */
    uint8_t battery_visible;
    uint8_t battery_percent_255;
    uint8_t battery_charging;
    uint32_t fills;             /* fills issued, summed */
    uint32_t clipped;           /* fills the viewport reduced, summed */
    uint32_t refused;           /* fills the viewport removed entirely */
} den_ui_frame;

/* §5.6's proposed values, as §5.6 writes them, converted once. A screen that
 * wants another palette fills one of these and passes it to set_palette; that is
 * the whole cost of changing the look of the product.
 *
 * The palette a frame points at must outlive the frame: set_palette stores the
 * address rather than copying, because a screen owns one palette for its life. */
void den_ui_frame_palette(den_ui_palette *palette);

/* The same palette with one of §5.6's named accents in the accent role. The
 * values are the module's, so the future Settings row stores an enum and not a
 * colour. DEN_ERR_ARGUMENT for a NULL palette or an accent outside the table. */
den_err den_ui_frame_palette_accent(den_ui_palette *palette,
                                    den_ui_accent accent);

/* Bind to a framebuffer. The clip starts as the whole panel and the palette as
 * §5.6's, so a test can draw one rectangle without configuring anything. */
void den_ui_frame_bind(den_ui_frame *frame, den_fb *fb);

void den_ui_frame_set_palette(den_ui_frame *frame,
                              const den_ui_palette *palette);

/* Replace the viewport, clamped to the panel. Zero width or height is legal and
 * means "nothing visible": a screen that has scrolled its list away is not an
 * error. */
void den_ui_frame_set_clip(den_ui_frame *frame, uint16_t x, uint16_t y,
                           uint16_t w, uint16_t h);

/* Fill the whole viewport with one role. A zero-sized viewport succeeds with
 * no fill written. */
den_err den_ui_frame_clear(den_ui_frame *frame, den_ui_role role);

/* Fill a raw RGB565 rectangle, clipped cleanly to the frame's viewport. */
void den_ui_frame_fill_clipped_rgb(den_ui_frame *frame, uint16_t x, uint16_t y,
                                   uint16_t w, uint16_t h, den_rgb565 color);

/* Blit a packed RGB565 image once, instead of one 1x1 fill per pixel. The
 * source rectangle (x, y, width, height) is intersected once with the clip
 * rectangle and once with the panel; each surviving row is then written as
 * one contiguous span and the dirty rows are marked once for the whole
 * image. `pixels` is `stride` pixels per source row (stride >= width), and
 * the pixels written are exactly those the per-pixel fills would have
 * written. A NULL framebuffer, source, or zero dimension draws nothing. */
void den_ui_frame_blit_rgb565(den_fb *fb, int32_t x, int32_t y,
                              uint16_t width, uint16_t height,
                              const den_rgb565 *pixels, uint16_t stride,
                              int32_t clip_x, int32_t clip_y,
                              uint16_t clip_w, uint16_t clip_h);

/* The same blit through a frame, taking the clip from its viewport. This is
 * the form a screen uses, exactly as it uses den_ui_frame_fill_clipped_rgb. */
void den_ui_frame_blit_clipped_rgb565(den_ui_frame *frame, int32_t x,
                                      int32_t y, uint16_t width,
                                      uint16_t height,
                                      const den_rgb565 *pixels,
                                      uint16_t stride);

/* Fill a rectangle, clipped to the viewport. DEN_OK is returned when the
 * rectangle was drawn and also when the clip removed it entirely — nothing to
 * draw is the ordinary case at the edge of a scroll, and the counters say which
 * happened. DEN_ERR_STATE when the frame is not bound, DEN_ERR_ARGUMENT for a
 * zero dimension or a role outside the table. */
den_err den_ui_fill(den_ui_frame *frame, den_ui_rect rect, den_ui_role role);

/* The one rule §5.4 allows: one pixel tall, in the hairline role, at y. */
den_err den_ui_hairline(den_ui_frame *frame, uint16_t x, uint16_t y,
                        uint16_t w);

/* Snap a coordinate to §5.4's grid: down to the line above, up to the line
 * below. A layout does both — a cover's top snaps down, its height snaps up. */
uint16_t den_ui_grid_down(uint16_t v);
uint16_t den_ui_grid_up(uint16_t v);

/* Row arithmetic, with the top of the list given rather than assumed. The
 * result is a panel coordinate and may fall outside the panel: a row past the
 * bottom is a row that is not visible, and the caller asks row_visible. The
 * calculation is wide and saturates at UINT16_MAX rather than wrapping a large
 * logical row index back into the panel. */
uint16_t den_ui_row_top(uint16_t top, uint32_t index);

/* How much of row `index` falls inside [clip_top, clip_bottom): 0 when the row
 * is gone, 26 when it is whole, and the remainder when the edge cuts it. §5.4
 * turns that remainder into the scroll cue — a row cut in half means there is
 * more in that direction — so the number is the feature and not a by-product. */
uint16_t den_ui_row_visible(uint16_t top, uint32_t index, uint16_t clip_top,
                            uint16_t clip_bottom);

void den_ui_tile_outline(den_ui_frame *frame,uint16_t x,uint16_t y,uint16_t side);
/* Fade only pixels inside both the requested region and the dirty clip. */
void den_ui_fade(den_ui_frame *frame, den_ui_rect area, unsigned opacity);

/* How many whole rows fit between two panel coordinates. Counted, not divided:
 * the core has no divide (§1.2) and the loop runs at most eight times. */
uint32_t den_ui_rows_fit(uint16_t top, uint16_t bottom);

#endif /* DEN_UI_FRAME_H_INCLUDED */
