/* den_ui_type.h — §5.2's two families at §5.4's sizes, and the contract an
 * atlas has to meet.
 *
 * The atlas is a build artifact and never a committed file (§5.8). What is
 * committed is this header and the blitter that reads it, so a font can be
 * replaced by regenerating the table and nothing in shared/ui changes.
 *
 * The split is deliberate. den_ui_type.c knows how to find a glyph, measure a
 * string and blend it onto the framebuffer; it does not know how a glyph is
 * drawn, and it never includes the generated file. The atlas is a second
 * translation unit — `den_ui_atlas.c`, produced by tests/host/ui/gen_atlas.py
 * into build/ui/gen — that defines the six `den_ui_font` objects declared
 * here. A device build that has no atlas yet still compiles this module, which
 * is what keeps §13.9's gate honest while the artifact is being regenerated.
 *
 * The encoding is UTF-8 because that is what the library already holds: the
 * HFS+ reader decodes names to UTF-8 (§9.9, den_hfs_unicode.h) and nothing
 * between there and the screen re-encodes them.
 *
 * No divide: a glyph's rows are byte rows of two pixels, and the blend is a
 * shift by four (§1.2).
 */
#ifndef DEN_UI_TYPE_H_INCLUDED
#define DEN_UI_TYPE_H_INCLUDED

#include <stddef.h>
#include <stdint.h>

#include "den_err.h"
#include "den_ui_frame.h"

/* §5.4's scale, one enumerator per size the device sets. The names are the
 * document's, not the family's: the display cut is Playfair black at 34, the
 * name is Playfair at 17, the information line is Plex at 14, the body is
 * Playfair at 12 and the meta line is Plex at 11 (§5.2). */
typedef enum den_ui_style
{
    DEN_UI_DISPLAY = 0, /* 34 px, Playfair black, the letter ladder's size */
    DEN_UI_NAME,        /* 17 px, Playfair, album and artist names */
    DEN_UI_INFO,        /* 14 px, Plex, times and counts */
    DEN_UI_BODY,        /* 12 px, Playfair, the reserved editorial body */
    DEN_UI_META,        /* 11 px, Plex, labels and the eyebrow */
    DEN_UI_TRACK,       /* 23 px, Playfair semibold, current track */
    DEN_UI_STYLE_COUNT
} den_ui_style;

/* One glyph, in the font's pixels. `x` and `y` are the offset from the pen to
 * the bitmap's top-left corner, with y measured up from the baseline, so a
 * glyph with a descender has a negative y and a positive bearing on the left
 * of an italic does not exist here (there is no italic in the first version).
 *
 * `offset` is a byte offset into the font's bitmap: every glyph starts on a
 * byte boundary, which wastes half a byte per glyph and removes the shift that
 * a packed run would need on every row. */
typedef struct den_ui_glyph
{
    uint16_t cp;      /* the code point, and the glyphs are sorted by it */
    uint8_t w;        /* bitmap width in pixels */
    uint8_t h;        /* bitmap height in pixels */
    int8_t x;         /* pen to bitmap left */
    int8_t y;         /* pen to bitmap top, up from the baseline */
    uint8_t advance;  /* pen movement in pixels */
    uint32_t offset;  /* byte offset into the font's bitmap */
} den_ui_glyph;

/* One size of one family. The vertical numbers are the font's, rounded to
 * whole pixels at this size, and they are what a row's baseline is computed
 * from — a screen never guesses an ascent. */
typedef struct den_ui_font
{
    uint8_t size;      /* the pixel size, §5.4 */
    uint8_t line;      /* the natural line box */
    uint8_t ascent;    /* baseline, from the top of the line box */
    uint8_t cap;       /* cap height */
    uint8_t x_height;  /* x-height */
    uint16_t count;    /* glyphs in the table */
    const den_ui_glyph *glyphs;
    const uint8_t *bits; /* 4-bit alpha, two pixels per byte, row-major */
} den_ui_font;

/* The six atlases. Defined by the generated translation unit, never here. */
extern const den_ui_font den_ui_font_display;
extern const den_ui_font den_ui_font_name;
extern const den_ui_font den_ui_font_info;
extern const den_ui_font den_ui_font_body;
extern const den_ui_font den_ui_font_meta;
extern const den_ui_font den_ui_font_track;

/* The font for a style, or NULL for a style outside the table. */
const den_ui_font *den_ui_type_font(den_ui_style style);

/* The width of a UTF-8 string in pixels: the sum of the advances, which is what
 * a layout needs and is not the same as the ink's bounding box. A missing
 * non-combining code point draws '?' and advances by '?'s advance width, so
 * width, fit and drawing all advance the same way; a standalone combining
 * mark is skipped with 0 advance. */
uint32_t den_ui_type_width(den_ui_style style, const char *text);
uint32_t den_ui_type_width_n(den_ui_style style, const char *text, size_t len);

/* Width from first to last painted glyph and the left bearing. */
uint32_t den_ui_type_ink(den_ui_style style, const char *text, int32_t *bearing);
/* The moving pen may begin left of the panel. The frame clip still applies. */
den_err den_ui_type_draw_offset(den_ui_frame *frame, den_ui_style style, int32_t x,
                                int16_t baseline, const char *text, den_ui_role role);

/* Scale one ladder letter about its centre as reveal advances to 256. */
void den_ui_type_ladder(den_ui_frame *frame, uint8_t letter, uint16_t x,
                        int16_t baseline, unsigned reveal);

/* Draw a UTF-8 string with its baseline at `baseline`, the pen starting at x,
 * in one role. Clipped by the frame's viewport like every other fill. The
 * blend is 4-bit and per channel: a glyph pixel is fg*a + dst*(15-a), which is
 * the one thing a 4-bit alpha buys over a mask at 11 pixels. */
den_err den_ui_type_draw(den_ui_frame *frame, den_ui_style style, uint16_t x,
                         int16_t baseline, const char *text,
                         den_ui_role role);

/* Draw a UTF-8 byte slice, ending at len bytes or the first NUL. */
den_err den_ui_type_draw_n(den_ui_frame *frame, den_ui_style style, uint16_t x,
                            int16_t baseline, const char *text, size_t len,
                            den_ui_role role);

/* The same, with tracking: extra pixels after every glyph but the last. Roon's
 * micro-labels are letterspaced and that is most of why they read as labels
 * rather than as small text, so the meta style needs it (§5.2's sans, §5.4's
 * 11 px). Zero tracking is exactly den_ui_type_draw. */
den_err den_ui_type_draw_tracked(den_ui_frame *frame, den_ui_style style,
                                 uint16_t x, int16_t baseline,
                                 const char *text, den_ui_role role,
                                 uint8_t tracking);
uint32_t den_ui_type_width_tracked(den_ui_style style, const char *text,
                                   uint8_t tracking);

/* Draw as much of the string as fits in `width` pixels, stopping on a glyph
 * boundary. This is how a list truncates an album name without an ellipsis the
 * atlas may not carry: the prefix ends before the column and the next glyph is
 * simply not drawn. */
den_err den_ui_type_draw_width(den_ui_frame *frame, den_ui_style style,
                               uint16_t x, int16_t baseline, const char *text,
                               den_ui_role role, uint32_t width);

/* Temporarily narrow the frame's clip horizontally to [x, x + max_w) while
 * drawing `text`, then restore the prior clip. */
void den_ui_type_draw_clipped(den_ui_frame *frame, den_ui_style style,
                              uint16_t x, int16_t baseline, uint16_t max_w,
                              const char *text, den_ui_role role);

/* Center `text` across the full panel width on baseline `y`. */
void den_ui_type_draw_centered(den_ui_frame *frame, den_ui_style style,
                               int16_t y, const char *text, den_ui_role role);

/* The widest prefix of `text` that fits in `width` pixels, as a byte count,
 * never splitting a code point. This is how a list row truncates a long album
 * name without an ellipsis character the atlas may not carry. */
size_t den_ui_type_fit(den_ui_style style, const char *text, uint32_t width);

#endif /* DEN_UI_TYPE_H_INCLUDED */
