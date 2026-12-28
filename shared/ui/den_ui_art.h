/* den_ui_art.h — shared RGB565 artwork primitives. */
#ifndef DEN_UI_ART_H_INCLUDED
#define DEN_UI_ART_H_INCLUDED

#include "den_ui_frame.h"

#define DEN_UI_RGB565(r, g, b) \
    ((den_rgb565)((((uint32_t)(r) >> 3) << 11) | \
                  (((uint32_t)(g) >> 2) << 5) | ((uint32_t)(b) >> 3)))

static inline den_rgb565 den_ui_rgb888_to_565(uint8_t r, uint8_t g, uint8_t b)
{
    return DEN_UI_RGB565(r, g, b);
}

typedef enum den_ui_art_covers
{
    DEN_UI_ART_ALBUM_COVERS,
    DEN_UI_ART_COLLECTION_COVERS
} den_ui_art_covers;

typedef struct den_ui_art_colours
{
    den_rgb565 bg, mid, fg;
} den_ui_art_colours;

const den_ui_art_colours *den_ui_art_cover(den_ui_art_covers covers, uint8_t kind);
den_rgb565 den_ui_art_mix(den_rgb565 a, den_rgb565 b, uint32_t alpha);
void den_ui_art_soft_card(den_ui_frame *frame, uint16_t x, uint16_t y,
                          uint16_t w, uint16_t h);

/* Draw an annulus with each axis clipped to [-radius, end). Use hole2 = -1 for a filled disc. */
void den_ui_art_disc(den_ui_frame *frame, int32_t cx, int32_t cy, int32_t radius,
                     int32_t hole2, int32_t end, den_rgb565 colour);

/* Scanline annulus: every pixel whose squared distance from (cx, cy) falls
 * in (inner2, outer2]; inner2 < 0 fills the whole disc. One horizontal span
 * per row instead of one fill per pixel — the pixels written are exactly
 * the ones a per-pixel d2 test would write, so a converted loop stays
 * byte-for-byte identical while issuing ~radius fills instead of ~r^2. */
void den_ui_art_ring(den_ui_frame *frame, int32_t cx, int32_t cy,
                     int32_t outer2, int32_t inner2, den_rgb565 colour);

/* Scanline crescent: the disc {d2 <= r2} at (cx, cy) minus the offset disc
 * {(d - o)^2 <= or2} centred at (cx + ox, cy + oy), drawn only on rows
 * dy < row_end. Same span-per-row contract as den_ui_art_ring. */
void den_ui_art_crescent(den_ui_frame *frame, int32_t cx, int32_t cy,
                         int32_t r2, int32_t ox, int32_t oy, int32_t or2,
                         int32_t row_end, den_rgb565 colour);

#endif /* DEN_UI_ART_H_INCLUDED */
