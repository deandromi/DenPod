/* den_ui_art.c — shared RGB565 artwork primitives. */
#include "den_ui_art.h"

#define COVER(bg_r, bg_g, bg_b, mid_r, mid_g, mid_b, fg_r, fg_g, fg_b) \
    { DEN_UI_RGB565(bg_r, bg_g, bg_b), DEN_UI_RGB565(mid_r, mid_g, mid_b), \
      DEN_UI_RGB565(fg_r, fg_g, fg_b) }

const den_ui_art_colours *den_ui_art_cover(den_ui_art_covers covers, uint8_t kind)
{
    static const den_ui_art_colours shared[] = {
        COVER(0x1E, 0x2D, 0x3D, 0x2E, 0x4A, 0x62, 0xE8, 0xDF, 0xCE),
        COVER(0x2C, 0x22, 0x1E, 0x6B, 0x34, 0x23, 0xEF, 0xE6, 0xD8),
        COVER(0x1C, 0x28, 0x26, 0x37, 0x5A, 0x53, 0xE4, 0xEC, 0xE9),
        COVER(0x2B, 0x26, 0x2D, 0x58, 0x4B, 0x5C, 0xED, 0xE7, 0xEE),
        COVER(0x2F, 0x2A, 0x22, 0x75, 0x65, 0x4D, 0xF2, 0xEC, 0xE1)
    };
    static const den_ui_art_colours sixth[] = {
        COVER(0x1E, 0x24, 0x2B, 0x3B, 0x4A, 0x59, 0xE5, 0xEB, 0xF0),
        COVER(0x24, 0x29, 0x2E, 0x4A, 0x58, 0x66, 0xEA, 0xEC, 0xEF)
    };
    uint8_t index = (uint8_t)(kind % 6u);

    return index < 5u ? &shared[index] : &sixth[covers];
}

/* Interpolate two palette colours in sixteenths, keeping the red and
 * blue fields separate from green during the multiply. */
den_rgb565 den_ui_art_mix(den_rgb565 a, den_rgb565 b, uint32_t alpha)
{
    uint32_t inv = 16u - alpha;
    uint32_t rb = (a & 0xF81Fu) * inv + (b & 0xF81Fu) * alpha;
    uint32_t g = (a & 0x07E0u) * inv + (b & 0x07E0u) * alpha;
    return (den_rgb565)(((rb >> 4) & 0xF81Fu) | ((g >> 4) & 0x07E0u));
}

void den_ui_art_soft_card(den_ui_frame *frame, uint16_t x, uint16_t y,
                           uint16_t w, uint16_t h)
{
    den_rgb565 soft = den_ui_rgb888_to_565(0xF6u, 0xF3u, 0xEDu);
    den_ui_rect r;

    den_ui_frame_fill_clipped_rgb(frame, x, y, w, h, soft);

    r.x = x;
    r.y = y;
    r.w = w;
    r.h = 1u;
    (void)den_ui_fill(frame, r, DEN_UI_HAIRLINE_ROLE);

    r.y = (uint16_t)(((uint32_t)y + (uint32_t)h) - 1u);
    (void)den_ui_fill(frame, r, DEN_UI_HAIRLINE_ROLE);

    r.y = y;
    r.w = 1u;
    r.h = h;
    (void)den_ui_fill(frame, r, DEN_UI_HAIRLINE_ROLE);

    r.x = (uint16_t)(((uint32_t)x + (uint32_t)w) - 1u);
    (void)den_ui_fill(frame, r, DEN_UI_HAIRLINE_ROLE);
}

static void disc_span(den_ui_frame *frame, int32_t x, int32_t y,
                      int32_t right, den_rgb565 colour)
{
    if (x < 0)
        x = 0;
    if (x <= right && y >= 0)
        den_ui_frame_fill_clipped_rgb(frame, (uint16_t)x, (uint16_t)y,
                                      (uint16_t)(right - x + 1), 1u, colour);
}
void den_ui_art_disc(den_ui_frame *frame, int32_t cx, int32_t cy, int32_t radius,
                     int32_t hole2, int32_t end, den_rgb565 colour)
{
    int32_t radius2 = radius * radius;
    int32_t span = 0;
    int32_t hole = -1;

    for (int32_t dy = -radius; dy < end; ++dy)
    {
        int32_t dy2 = dy * dy;

        /* Along either half of the circle each endpoint moves monotonically. */
        while ((span + 1) * (span + 1) + dy2 <= radius2)
            ++span;
        while (span * span + dy2 > radius2)
            --span;
        while ((hole + 1) * (hole + 1) + dy2 <= hole2)
            ++hole;
        while (hole >= 0 && hole * hole + dy2 > hole2)
            --hole;
        int32_t right = span < end ? span : end - 1;

        if (hole < 0)
        {
            disc_span(frame, cx - span, cy + dy, cx + right, colour);
        }
        else
        {
            disc_span(frame, cx - span, cy + dy, cx - hole - 1, colour);
            disc_span(frame, cx + hole + 1, cy + dy, cx + right, colour);
        }
    }
}

/* Largest d with d * d <= n, counted rather than divided (§1.2). */
static int32_t art_isqrt(int32_t n)
{
    int32_t d = 0;

    while ((d + 1) * (d + 1) <= n)
    {
        ++d;
    }
    return d;
}

void den_ui_art_ring(den_ui_frame *frame, int32_t cx, int32_t cy,
                     int32_t outer2, int32_t inner2, den_rgb565 colour)
{
    int32_t span = 0;
    int32_t hole = -1;
    int32_t maxdy;
    int32_t dy;

    if ((frame == NULL) || (frame->fb == NULL) || (outer2 < 0))
    {
        return;
    }
    maxdy = art_isqrt(outer2);
    for (dy = -maxdy; dy <= maxdy; ++dy)
    {
        const int32_t dy2 = dy * dy;

        /* Along either half of the circle each endpoint moves monotonically,
         * so the span and the hole walk instead of searching every row. */
        while ((span + 1) * (span + 1) + dy2 <= outer2)
        {
            ++span;
        }
        while (span * span + dy2 > outer2)
        {
            --span;
        }
        if (inner2 >= 0)
        {
            while ((hole + 1) * (hole + 1) + dy2 <= inner2)
            {
                ++hole;
            }
            while ((hole >= 0) && (hole * hole + dy2 > inner2))
            {
                --hole;
            }
        }
        if (hole < 0)
        {
            disc_span(frame, cx - span, cy + dy, cx + span, colour);
        }
        else
        {
            disc_span(frame, cx - span, cy + dy, cx - hole - 1, colour);
            disc_span(frame, cx + hole + 1, cy + dy, cx + span, colour);
        }
    }
}

void den_ui_art_crescent(den_ui_frame *frame, int32_t cx, int32_t cy,
                         int32_t r2, int32_t ox, int32_t oy, int32_t or2,
                         int32_t row_end, den_rgb565 colour)
{
    int32_t span = 0;
    int32_t maxdy;
    int32_t dy;

    if ((frame == NULL) || (frame->fb == NULL) || (r2 < 0))
    {
        return;
    }
    maxdy = art_isqrt(r2);
    for (dy = -maxdy; (dy <= maxdy) && (dy < row_end); ++dy)
    {
        const int32_t dy2 = dy * dy;
        const int32_t oy2 = (dy - oy) * (dy - oy);
        const int32_t rem = or2 - oy2;

        while ((span + 1) * (span + 1) + dy2 <= r2)
        {
            ++span;
        }
        while (span * span + dy2 > r2)
        {
            --span;
        }
        if (rem < 0)
        {
            /* The offset disc does not reach this row. */
            disc_span(frame, cx - span, cy + dy, cx + span, colour);
        }
        else
        {
            /* Excluded dx are exactly [ox - s, ox + s] with s = isqrt(rem). */
            const int32_t s = art_isqrt(rem);
            int32_t left_end = ox - s - 1;
            int32_t right_start = ox + s + 1;

            if (left_end > span)
            {
                left_end = span;
            }
            if (right_start < -span)
            {
                right_start = -span;
            }
            disc_span(frame, cx - span, cy + dy, cx + left_end, colour);
            disc_span(frame, cx + right_start, cy + dy, cx + span, colour);
        }
    }
}
