/* den_ui_frame.c — the palette table and the viewport clip.
 *
 * Two small jobs, and both of them exist because the alternative is a copy in
 * every screen. The palette is here so that §5.6's roles have one table; the
 * clip is here because a rectangle that leaves a viewport must mark only the
 * rows it wrote, and the framebuffer cannot know what the viewport is.
 *
 * The arithmetic is deliberately integer and divide-free (§1.2). The grid is
 * four, so snapping is a mask; the row count is a loop that runs at most eight
 * times. Neither is slow enough to matter and both are exact, which is the point
 * on a machine whose arithmetic is the thing being budgeted.
 */
#include "den_ui_frame.h"

/* §5.6's proposed values. The hex is the document's; the 5-6-5 is the panel's,
 * rounded per channel. A role's value is not a decision this file can make
 * again: replacing the palette is a table edit, and that is what §5.6 asked for.
 *
 *   ground   #FFFFFF   ink      #14120E   muted  #6E6559
 *   hairline #DAD2C2   accent   #B4552A
 *
 * The ground is the owner's, after two attempts on 2026-11-28: beige, then a
 * warm white, and neither was white enough. Pure white is the last step the
 * panel has, and it is neutral rather than cold, so it is not the hospital
 * white the owner refused; the warmth that remains is in the thin elements.
 */
static const den_ui_palette den_ui_palette_proposed = {
    {
        0xFFFFu, /* ground   */
        0x1082u, /* ink      */
        0x6B2Bu, /* muted    */
        0xDE98u, /* hairline */
        0xB2A5u  /* accent   */
    }
};

/* §5.6's five accents, one table because the future setting stores an index and
 * not a colour. The 5-6-5 values are the ones the renderer has drawn since
 * 2026-11-28; the names are the document's. */
static const den_rgb565 den_ui_accents[DEN_UI_ACCENT_COUNT] = {
    0xB2A5u, /* terracotta #B4552A */
    0x3378u, /* blue       #2E6FC6 */
    0x4469u, /* green      #3E8E4E */
    0xC1C6u, /* red        #C63A2E */
    0x4A1Fu  /* indigo     #4A41FF */
};

void den_ui_frame_palette(den_ui_palette *palette)
{
    uint32_t i;

    if (palette == NULL)
    {
        return;
    }
    for (i = 0u; i < (uint32_t)DEN_UI_ROLE_COUNT; i++)
    {
        palette->rgb[i] = den_ui_palette_proposed.rgb[i];
    }
}

den_err den_ui_frame_palette_accent(den_ui_palette *palette, den_ui_accent accent)
{
    if (palette == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((uint32_t)accent >= (uint32_t)DEN_UI_ACCENT_COUNT)
    {
        return DEN_ERR_ARGUMENT;
    }
    den_ui_frame_palette(palette);
    palette->rgb[DEN_UI_ACCENT] = den_ui_accents[accent];
    return DEN_OK;
}

void den_ui_frame_bind(den_ui_frame *frame, den_fb *fb)
{
    if (frame == NULL)
    {
        return;
    }
    frame->motion = (den_ui_motion){0};
    frame->fb = fb;
    frame->palette = &den_ui_palette_proposed;
    frame->clip.x = 0u;
    frame->clip.y = 0u;
    frame->clip.w = (uint16_t)DEN_FB_W;
    frame->clip.h = (uint16_t)DEN_FB_H;
    frame->battery_visible = 0u;
    frame->battery_percent_255 = 0u;
    frame->battery_charging = 0u;
    frame->fills = 0u;
    frame->clipped = 0u;
    frame->refused = 0u;
}

void den_ui_frame_set_palette(den_ui_frame *frame,
                              const den_ui_palette *palette)
{
    if ((frame == NULL) || (palette == NULL))
    {
        return;
    }
    frame->palette = palette;
}

void den_ui_frame_set_clip(den_ui_frame *frame, uint16_t x, uint16_t y,
                           uint16_t w, uint16_t h)
{
    uint32_t x0 = x;
    uint32_t y0 = y;
    uint32_t x1;
    uint32_t y1;

    if (frame == NULL)
    {
        return;
    }

    /* Clamp the far edge to the panel, not the width to a remainder: the edge
     * is what a screen thinks in ("the column ends at 308"), and clamping it
     * keeps x + w from ever wrapping whatever the caller passes. */
    x1 = x0 + w;
    y1 = y0 + h;
    if (x0 > (uint32_t)DEN_FB_W)
    {
        x0 = (uint32_t)DEN_FB_W;
    }
    if (y0 > (uint32_t)DEN_FB_H)
    {
        y0 = (uint32_t)DEN_FB_H;
    }
    if (x1 > (uint32_t)DEN_FB_W)
    {
        x1 = (uint32_t)DEN_FB_W;
    }
    if (y1 > (uint32_t)DEN_FB_H)
    {
        y1 = (uint32_t)DEN_FB_H;
    }
    if (x1 < x0)
    {
        x1 = x0;
    }
    if (y1 < y0)
    {
        y1 = y0;
    }

    frame->clip.x = (uint16_t)x0;
    frame->clip.y = (uint16_t)y0;
    frame->clip.w = (uint16_t)(x1 - x0);
    frame->clip.h = (uint16_t)(y1 - y0);
}

/* Intersect a rectangle with the viewport, in place.
 * Returns 0 when nothing is left, 1 when it was already inside, 2 when the
 * viewport cut it. The third answer is what lets the counters say whether a
 * fill was an edge case or a plain one. */
static uint8_t ui_clip_rect(const den_ui_frame *frame, den_ui_rect *rect)
{
    const uint32_t cx0 = (uint32_t)frame->clip.x;
    const uint32_t cy0 = (uint32_t)frame->clip.y;
    const uint32_t cx1 = cx0 + (uint32_t)frame->clip.w;
    const uint32_t cy1 = cy0 + (uint32_t)frame->clip.h;
    uint32_t x0 = (uint32_t)rect->x;
    uint32_t y0 = (uint32_t)rect->y;
    uint32_t x1 = x0 + (uint32_t)rect->w;
    uint32_t y1 = y0 + (uint32_t)rect->h;
    uint8_t cut = 1u;

    if (x0 < cx0)
    {
        x0 = cx0;
        cut = 2u;
    }
    if (y0 < cy0)
    {
        y0 = cy0;
        cut = 2u;
    }
    if (x1 > cx1)
    {
        x1 = cx1;
        cut = 2u;
    }
    if (y1 > cy1)
    {
        y1 = cy1;
        cut = 2u;
    }
    if ((x1 <= x0) || (y1 <= y0))
    {
        return 0u;
    }

    rect->x = (uint16_t)x0;
    rect->y = (uint16_t)y0;
    rect->w = (uint16_t)(x1 - x0);
    rect->h = (uint16_t)(y1 - y0);
    return cut;
}

den_err den_ui_fill(den_ui_frame *frame, den_ui_rect rect, den_ui_role role)
{
    uint8_t state;

    if ((frame == NULL) || (frame->fb == NULL) || (frame->palette == NULL))
    {
        return DEN_ERR_STATE;
    }
    if (((uint32_t)role >= (uint32_t)DEN_UI_ROLE_COUNT) || (rect.w == 0u)
        || (rect.h == 0u))
    {
        return DEN_ERR_ARGUMENT;
    }

    state = ui_clip_rect(frame, &rect);
    if (state == 0u)
    {
        frame->refused++;
        return DEN_OK;
    }
    if (state == 2u)
    {
        frame->clipped++;
    }

    den_fb_fill_rect(frame->fb, rect.x, rect.y, rect.w, rect.h,
                     frame->palette->rgb[role]);
    frame->fills++;
    return DEN_OK;
}

den_err den_ui_frame_clear(den_ui_frame *frame, den_ui_role role)
{
    den_ui_rect whole;

    if ((frame == NULL) || (frame->fb == NULL) || (frame->palette == NULL))
    {
        return DEN_ERR_STATE;
    }
    if ((uint32_t)role >= (uint32_t)DEN_UI_ROLE_COUNT)
    {
        return DEN_ERR_ARGUMENT;
    }
    whole = frame->clip;
    if ((whole.w == 0u) || (whole.h == 0u))
    {
        frame->refused++;
        return DEN_OK;
    }
    return den_ui_fill(frame, whole, role);
}

void den_ui_frame_fill_clipped_rgb(den_ui_frame *frame, uint16_t x, uint16_t y,
                                   uint16_t w, uint16_t h, den_rgb565 color)
{
    den_ui_rect rect;

    if ((frame == NULL) || (frame->fb == NULL) || (w == 0u) || (h == 0u))
    {
        return;
    }
    rect.x = x;
    rect.y = y;
    rect.w = w;
    rect.h = h;
    if (ui_clip_rect(frame, &rect) == 0u)
    {
        return;
    }
    den_fb_fill_rect(frame->fb, rect.x, rect.y, rect.w, rect.h, color);
}

void den_ui_frame_blit_rgb565(den_fb *fb, int32_t x, int32_t y,
                              uint16_t width, uint16_t height,
                              const den_rgb565 *pixels, uint16_t stride,
                              int32_t clip_x, int32_t clip_y,
                              uint16_t clip_w, uint16_t clip_h)
{
    int64_t dst_x0;
    int64_t dst_y0;
    int64_t dst_x1;
    int64_t dst_y1;
    int64_t row;
    uint32_t copy_w;
    uint32_t copy_h;
    uint32_t src_skip_x;
    uint32_t src_skip_y;
    uint32_t col;

    if ((fb == NULL) || (fb->pixels == NULL) || (fb->flushing != 0u)
        || (pixels == NULL) || (width == 0u) || (height == 0u)
        || (stride == 0u))
    {
        return;
    }

    /* Intersect the source once with the clip and once with the panel, in
     * 64-bit so x + width cannot wrap for any int32 origin. */
    dst_x0 = (int64_t)x;
    dst_y0 = (int64_t)y;
    dst_x1 = (int64_t)x + (int64_t)width;
    dst_y1 = (int64_t)y + (int64_t)height;
    if (dst_x0 < (int64_t)clip_x)
    {
        dst_x0 = (int64_t)clip_x;
    }
    if (dst_y0 < (int64_t)clip_y)
    {
        dst_y0 = (int64_t)clip_y;
    }
    if (dst_x1 > (int64_t)clip_x + (int64_t)clip_w)
    {
        dst_x1 = (int64_t)clip_x + (int64_t)clip_w;
    }
    if (dst_y1 > (int64_t)clip_y + (int64_t)clip_h)
    {
        dst_y1 = (int64_t)clip_y + (int64_t)clip_h;
    }
    if (dst_x0 < 0)
    {
        dst_x0 = 0;
    }
    if (dst_y0 < 0)
    {
        dst_y0 = 0;
    }
    if (dst_x1 > (int64_t)DEN_FB_W)
    {
        dst_x1 = (int64_t)DEN_FB_W;
    }
    if (dst_y1 > (int64_t)DEN_FB_H)
    {
        dst_y1 = (int64_t)DEN_FB_H;
    }
    if ((dst_x1 <= dst_x0) || (dst_y1 <= dst_y0))
    {
        return;
    }

    src_skip_x = (uint32_t)(dst_x0 - (int64_t)x);
    src_skip_y = (uint32_t)(dst_y0 - (int64_t)y);
    copy_w = (uint32_t)(dst_x1 - dst_x0);
    copy_h = (uint32_t)(dst_y1 - dst_y0);

    for (row = 0; row < (int64_t)copy_h; row++)
    {
        den_rgb565 *dst = fb->pixels
                          + (uint32_t)(dst_y0 + row) * (uint32_t)DEN_FB_W
                          + (uint32_t)dst_x0;
        const den_rgb565 *src = pixels
                                + (src_skip_y + (uint32_t)row)
                                      * (uint32_t)stride
                                + src_skip_x;

        for (col = 0u; col < copy_w; col++)
        {
            dst[col] = src[col];
        }
    }
    den_fb_mark_rect(fb, (uint16_t)dst_x0, (uint16_t)dst_y0,
                     (uint16_t)copy_w, (uint16_t)copy_h);
}

void den_ui_frame_blit_clipped_rgb565(den_ui_frame *frame, int32_t x,
                                      int32_t y, uint16_t width,
                                      uint16_t height,
                                      const den_rgb565 *pixels,
                                      uint16_t stride)
{
    if ((frame == NULL) || (frame->fb == NULL))
    {
        return;
    }
    den_ui_frame_blit_rgb565(frame->fb, x, y, width, height, pixels, stride,
                             (int32_t)frame->clip.x, (int32_t)frame->clip.y,
                             frame->clip.w, frame->clip.h);
}

den_err den_ui_hairline(den_ui_frame *frame, uint16_t x, uint16_t y,
                        uint16_t w)
{
    den_ui_rect rule;

    rule.x = x;
    rule.y = y;
    rule.w = w;
    rule.h = (uint16_t)DEN_UI_RULE_PX;
    return den_ui_fill(frame, rule, DEN_UI_HAIRLINE_ROLE);
}

uint16_t den_ui_grid_down(uint16_t v)
{
    return (uint16_t)(v & (uint16_t)~(DEN_UI_GRID - 1u));
}

uint16_t den_ui_grid_up(uint16_t v)
{
    return (uint16_t)((v + (DEN_UI_GRID - 1u))
                      & (uint16_t)~(DEN_UI_GRID - 1u));
}

static uint64_t ui_row_top_wide(uint16_t top, uint32_t index)
{
    return (uint64_t)top + ((uint64_t)index * (uint64_t)DEN_UI_ROW);
}

uint16_t den_ui_row_top(uint16_t top, uint32_t index)
{
    const uint64_t row = ui_row_top_wide(top, index);

    /* Keep the public panel-coordinate type without allowing a large logical
     * row index to wrap back into the visible panel. */
    if (row > (uint64_t)UINT16_MAX)
    {
        return (uint16_t)UINT16_MAX;
    }
    return (uint16_t)row;
}

uint16_t den_ui_row_visible(uint16_t top, uint32_t index, uint16_t clip_top,
                            uint16_t clip_bottom)
{
    const uint64_t row0 = ui_row_top_wide(top, index);
    const uint64_t row1 = row0 + (uint64_t)DEN_UI_ROW;
    const uint64_t from = (row0 > (uint64_t)clip_top)
                              ? row0 : (uint64_t)clip_top;
    const uint64_t to = (row1 < (uint64_t)clip_bottom)
                            ? row1 : (uint64_t)clip_bottom;

    return (uint16_t)((to > from) ? (to - from) : 0u);
}

uint32_t den_ui_rows_fit(uint16_t top, uint16_t bottom)
{
    uint32_t rows = 0u;
    uint32_t y = (uint32_t)top;

    while ((y + (uint32_t)DEN_UI_ROW) <= (uint32_t)bottom)
    {
        rows++;
        y += (uint32_t)DEN_UI_ROW;
    }
    return rows;
}

/* Four brackets close into the normal two-pixel selection outline.
 * Keep the corners visible even while the wheel is spinning. */
void den_ui_tile_outline(den_ui_frame *frame,uint16_t x,uint16_t y,uint16_t side)
{
    unsigned t=frame->motion.focus_active ? frame->motion.focus_progress : 256u;
    uint16_t span=(uint16_t)den_ui_between(12,(side+5)/2,t);
    for (int j=0;j<2;j++)
        for (int i=0;i<2;i++)
        {
            uint16_t sx=(uint16_t)(i ? x+side : x-2);
            uint16_t sy=(uint16_t)(j ? y+side : y-2);
            uint16_t hx=(uint16_t)(i ? sx+2-span : sx);
            uint16_t vy=(uint16_t)(j ? sy+2-span : sy);
            (void)den_ui_fill(frame,(den_ui_rect){hx,sy,span,2},DEN_UI_ACCENT);
            (void)den_ui_fill(frame,(den_ui_rect){sx,vy,2,span},DEN_UI_ACCENT);
        }
}

void den_ui_fade(den_ui_frame *frame, den_ui_rect area, unsigned opacity)
{
    /* 4x4 Bayer ordered-dither matrix, values 0..15. */
    static const uint8_t bayer[4][4] = {
        { 0u,  8u,  2u, 10u},
        {12u,  4u, 14u,  6u},
        { 3u, 11u,  1u,  9u},
        {15u,  7u, 13u,  5u}
    };
    den_fb *fb = frame->fb;
    unsigned left=area.x, top=area.y, right=left+area.w, bottom=top+area.h;
    unsigned weight=(opacity+2u)>>2;
    unsigned ground=frame->palette->rgb[DEN_UI_GROUND];
    if (weight>=64u || !fb->pixels || fb->flushing) return;
    if (left<frame->clip.x) left=frame->clip.x;
    if (top<frame->clip.y) top=frame->clip.y;
    if (right>frame->clip.x+frame->clip.w) right=(unsigned)frame->clip.x+frame->clip.w;
    if (bottom>frame->clip.y+frame->clip.h) bottom=(unsigned)frame->clip.y+frame->clip.h;
    if (right>DEN_FB_W) right=DEN_FB_W;
    if (bottom>DEN_FB_H) bottom=DEN_FB_H;
    if (left>=right || top>=bottom) return;
    unsigned rb=(ground&0xf81fu)*(64u-weight);
    unsigned green=(ground&0x07e0u)*(64u-weight);
    for (unsigned y=top;y<bottom;y++)
    {
        den_rgb565 *row=fb->pixels+y*DEN_FB_W;
        for (unsigned x=left;x<right;x++)
        {
            unsigned pixel=row[x];
            if (pixel==ground) continue;
            /* Ordered dithering instead of a fixed half-LSB round: the
             * rounding threshold varies per pixel over 0..60 sixteenth-LSB
             * steps (mean 30), so an active fade ramps as a dithered
             * gradient rather than 5-6-5 bands (§5.3). The threshold stays
             * below one LSB (64), so weight 0 still lands exactly on the
             * ground and weight >= 64 still returns untouched — the
             * endpoints stay pixel-identical, and for a fixed pixel the
             * blend stays monotonic in the weight. */
            unsigned bias=(unsigned)bayer[y&3u][x&3u]*4u;
            unsigned a=((pixel&0xf81fu)*weight+rb+(bias<<11)+bias)>>6;
            unsigned b=((pixel&0x07e0u)*weight+green+(bias<<5))>>6;
            row[x]=(den_rgb565)((a&0xf81fu)|(b&0x07e0u));
        }
    }
    den_fb_mark_rect(fb,(uint16_t)left,(uint16_t)top,(uint16_t)(right-left),(uint16_t)(bottom-top));
}
