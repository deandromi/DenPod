/* den_ui_type.c — find a glyph, measure a run, blend it onto the framebuffer.
 *
 * This file contains no drawing of type: the outlines became bitmaps in
 * den_ui_atlas.c, at build time, at exactly the five sizes §5.4 names. What is
 * here is the part that has to be right on the device: the binary search, the
 * integer pen, and a blend that is three multiplies and a shift so that a 4-bit
 * glyph costs less than the framebuffer write it lands in (§1.2, §12.16).
 *
 * The blend is per channel and that is not an accident. A one-bit mask at 11
 * pixels turns Playfair's hairlines into a dotted line and Plex's counters into
 * holes; 4 bits is what makes a serif survive a 320x240 panel, and §5.8 already
 * chose it. The cost is stated in the atlas size, not hidden here.
 */
#include "den_ui_type.h"

static const den_ui_font *const ui_fonts[DEN_UI_STYLE_COUNT] = {
    &den_ui_font_display,
    &den_ui_font_name,
    &den_ui_font_info,
    &den_ui_font_body,
    &den_ui_font_meta
};

/* The replacement character is U+FFFD; an atlas that does not carry it simply
 * draws nothing, which is the same answer as a name with no glyph — short, not
 * wrong. */
#define UI_REPLACEMENT 0xFFFDu

const den_ui_font *den_ui_type_font(den_ui_style style)
{
    if ((uint32_t)style >= (uint32_t)DEN_UI_STYLE_COUNT)
    {
        return NULL;
    }
    return ui_fonts[style];
}

/* One UTF-8 sequence. Overlong forms, surrogate halves and a truncated tail all
 * become UI_REPLACEMENT and consume one byte, so a bad name loses a character
 * and never a line. `used` is always at least one, which is what lets the
 * caller's loop terminate. */
static uint32_t ui_utf8(const char *text, size_t len, size_t *used)
{
    const uint8_t *s = (const uint8_t *)text;
    uint32_t cp;
    size_t n;
    size_t i;

    *used = 1u;
    if (len == 0u)
    {
        return UI_REPLACEMENT;
    }
    if (s[0] < 0x80u)
    {
        return (uint32_t)s[0];
    }
    if ((s[0] & 0xE0u) == 0xC0u)
    {
        cp = (uint32_t)(s[0] & 0x1Fu);
        n = 1u;
    }
    else if ((s[0] & 0xF0u) == 0xE0u)
    {
        cp = (uint32_t)(s[0] & 0x0Fu);
        n = 2u;
    }
    else if ((s[0] & 0xF8u) == 0xF0u)
    {
        cp = (uint32_t)(s[0] & 0x07u);
        n = 3u;
    }
    else
    {
        return UI_REPLACEMENT;
    }
    if (n >= len)
    {
        return UI_REPLACEMENT;
    }
    for (i = 1u; i <= n; i++)
    {
        if ((s[i] & 0xC0u) != 0x80u)
        {
            return UI_REPLACEMENT;
        }
        cp = (cp << 6) | (uint32_t)(s[i] & 0x3Fu);
    }
    *used = n + 1u;
    return cp;
}

/* The glyphs are sorted by code point, so the search is the only thing between
 * a name and its pixels. A linear walk would be 150 comparisons per character
 * and the list redraws on every wheel click (§6.2). */
static const den_ui_glyph *ui_glyph(const den_ui_font *font, uint32_t cp)
{
    uint32_t lo = 0u;
    uint32_t hi;

    if (font == NULL)
    {
        return NULL;
    }
    hi = (uint32_t)font->count;
    while (lo < hi)
    {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t at = (uint32_t)font->glyphs[mid].cp;

        if (at == cp)
        {
            return &font->glyphs[mid];
        }
        if (at < cp)
        {
            lo = mid + 1u;
        }
        else
        {
            hi = mid;
        }
    }
    return NULL;
}

uint32_t den_ui_type_width_n(den_ui_style style, const char *text, size_t len)
{
    const den_ui_font *font = den_ui_type_font(style);
    uint32_t width = 0u;
    size_t i = 0u;

    if ((font == NULL) || (text == NULL))
    {
        return 0u;
    }
    while ((i < len) && (text[i] != '\0'))
    {
        size_t used = 0u;
        const den_ui_glyph *g = ui_glyph(font, ui_utf8(text + i, len - i, &used));

        if (g != NULL)
        {
            width += (uint32_t)g->advance;
        }
        i += used;
    }
    return width;
}

uint32_t den_ui_type_width(den_ui_style style, const char *text)
{
    if (text == NULL)
    {
        return 0u;
    }
    return den_ui_type_width_n(style, text, (size_t)-1);
}

size_t den_ui_type_fit(den_ui_style style, const char *text, uint32_t width)
{
    const den_ui_font *font = den_ui_type_font(style);
    uint32_t used_width = 0u;
    size_t i = 0u;

    if ((font == NULL) || (text == NULL))
    {
        return 0u;
    }
    while (text[i] != '\0')
    {
        size_t used = 0u;
        const den_ui_glyph *g = ui_glyph(font, ui_utf8(text + i, (size_t)-1, &used));

        if (g != NULL)
        {
            if ((used_width + (uint32_t)g->advance) > width)
            {
                break;
            }
            used_width += (uint32_t)g->advance;
        }
        i += used;
    }
    return i;
}

/* 4-bit alpha, three channels. The +8 is the round-to-nearest of a shift by
 * four, and it is the whole of the arithmetic: no divide, no float (§1.2). */
static den_rgb565 ui_mix(den_rgb565 fg, den_rgb565 bg, uint32_t alpha)
{
    const uint32_t a = alpha;
    const uint32_t b = 15u - alpha;
    uint32_t r = (((((uint32_t)fg >> 11) & 0x1Fu) * a)
                  + ((((uint32_t)bg >> 11) & 0x1Fu) * b) + 8u) >> 4;
    uint32_t g = (((((uint32_t)fg >> 5) & 0x3Fu) * a)
                  + ((((uint32_t)bg >> 5) & 0x3Fu) * b) + 8u) >> 4;
    uint32_t bl = ((((uint32_t)fg & 0x1Fu) * a)
                   + (((uint32_t)bg & 0x1Fu) * b) + 8u) >> 4;

    return (uint16_t)((r << 11) | (g << 5) | bl);
}

static void ui_blit(den_ui_frame *frame, const den_ui_font *font,
                    const den_ui_glyph *g, int32_t pen, int32_t baseline,
                    den_rgb565 fg)
{
    const int32_t left = pen + (int32_t)g->x;
    const int32_t top = baseline - (int32_t)g->y;
    const int32_t cx0 = (int32_t)frame->clip.x;
    const int32_t cy0 = (int32_t)frame->clip.y;
    const int32_t cx1 = cx0 + (int32_t)frame->clip.w;
    const int32_t cy1 = cy0 + (int32_t)frame->clip.h;
    int32_t row;

    for (row = 0; row < (int32_t)g->h; row++)
    {
        const int32_t y = top + row;
        const uint8_t *bits;
        int32_t col;

        if ((y < cy0) || (y >= cy1))
        {
            continue;
        }
        /* A glyph starts on a byte boundary and a row is ceil(w/2) bytes, so the
         * row offset is that product — no shift left to get wrong. */
        bits = font->bits + g->offset
               + ((uint32_t)row * (((uint32_t)g->w + 1u) >> 1));

        for (col = 0; col < (int32_t)g->w; col++)
        {
            const int32_t x = left + col;
            uint32_t nibble;
            den_rgb565 *dst;
            den_rgb565 old;

            if ((x < cx0) || (x >= cx1))
            {
                continue;
            }
            nibble = (uint32_t)bits[col >> 1];
            nibble = ((col & 1) == 0) ? (nibble >> 4) : (nibble & 0x0Fu);
            if (nibble == 0u)
            {
                continue;
            }
            dst = &frame->fb->pixels[((uint32_t)y * DEN_FB_W) + (uint32_t)x];
            old = *dst;
            *dst = (nibble == 15u) ? fg : ui_mix(fg, old, nibble);
        }
    }
}

den_err den_ui_type_draw(den_ui_frame *frame, den_ui_style style, uint16_t x,
                         int16_t baseline, const char *text, den_ui_role role)
{
    const den_ui_font *font = den_ui_type_font(style);
    int32_t pen;
    int32_t bx0 = 0;
    int32_t by0 = 0;
    int32_t bx1 = -1;
    int32_t by1 = -1;
    size_t i = 0u;

    if ((frame == NULL) || (frame->fb == NULL) || (frame->palette == NULL))
    {
        return DEN_ERR_STATE;
    }
    /* §12.16's contract: a caller may not write pixels while a flush is in
     * flight, or the rows it marks are rows the state machine has already
     * passed. den_fb_fill_rect refuses; this blitter writes pixels directly and
     * therefore refuses the same way. */
    if (frame->fb->flushing != 0u)
    {
        return DEN_ERR_STATE;
    }
    if ((font == NULL) || (text == NULL)
        || ((uint32_t)role >= (uint32_t)DEN_UI_ROLE_COUNT))
    {
        return DEN_ERR_ARGUMENT;
    }

    pen = (int32_t)x;
    while (text[i] != '\0')
    {
        size_t used = 0u;
        const den_ui_glyph *g = ui_glyph(font, ui_utf8(text + i, (size_t)-1, &used));

        if (g != NULL)
        {
            const int32_t left = pen + (int32_t)g->x;
            const int32_t top = (int32_t)baseline - (int32_t)g->y;

            ui_blit(frame, font, g, pen, (int32_t)baseline,
                    frame->palette->rgb[role]);

            /* The dirty rows are the union of what the glyphs touched, clipped
             * to the panel, and they are marked once: a per-glyph mark would
             * count the same row eight times for no extra safety. */
            if ((g->w != 0u) && (g->h != 0u))
            {
                const int32_t right = left + (int32_t)g->w - 1;
                const int32_t bottom = top + (int32_t)g->h - 1;

                if (bx1 < bx0)
                {
                    bx0 = left;
                    by0 = top;
                    bx1 = right;
                    by1 = bottom;
                }
                else
                {
                    bx0 = (left < bx0) ? left : bx0;
                    by0 = (top < by0) ? top : by0;
                    bx1 = (right > bx1) ? right : bx1;
                    by1 = (bottom > by1) ? bottom : by1;
                }
            }
            pen += (int32_t)g->advance;
        }
        i += used;
    }

    if ((bx1 >= bx0) && (by1 >= by0))
    {
        if (bx0 < 0)
        {
            bx0 = 0;
        }
        if (by0 < 0)
        {
            by0 = 0;
        }
        if (bx1 >= (int32_t)DEN_FB_W)
        {
            bx1 = (int32_t)DEN_FB_W - 1;
        }
        if (by1 >= (int32_t)DEN_FB_H)
        {
            by1 = (int32_t)DEN_FB_H - 1;
        }
        if ((bx1 >= bx0) && (by1 >= by0))
        {
            den_fb_mark_rect(frame->fb, (uint16_t)bx0, (uint16_t)by0,
                             (uint16_t)((bx1 - bx0) + 1),
                             (uint16_t)((by1 - by0) + 1));
        }
    }
    return DEN_OK;
}
