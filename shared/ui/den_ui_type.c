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
    &den_ui_font_meta,
    &den_ui_font_track
};

/* The replacement character is U+FFFD; an atlas that does not carry it simply
 * draws nothing, which is the same answer as a name with no glyph — short, not
 * wrong. */
#define UI_REPLACEMENT 0xFFFDu

/* "No limit" for the pen, spelled as the largest value rather than as 0 so a
 * zero width means zero pixels and not everything. */
#define UI_NO_LIMIT 0xFFFFFFFFu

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

static uint8_t ui_is_combining(uint32_t cp)
{
    return ((cp >= 0x0300u) && (cp <= 0x036Fu)) ? 1u : 0u;
}

/* Latin-1 composition of an ASCII base with one combining mark. Only the
 * pairs that have a precomposed Latin-1 code point compose; any other pair
 * leaves the base letter as-is and the mark is skipped on its own. */
static uint8_t ui_compose(uint32_t base, uint32_t mark, uint32_t *out_cp)
{
    uint32_t offset;

    switch (mark)
    {
    case 0x0300u:
        offset = 0u;
        break;
    case 0x0301u:
        offset = 1u;
        break;
    case 0x0302u:
        offset = 2u;
        break;
    case 0x0303u:
        offset = 3u;
        break;
    case 0x0308u:
        offset = 4u;
        break;
    case 0x030Au:
        offset = 5u;
        break;
    default:
        offset = 6u;
        break;
    }

    /* E, I and U have no tilde form in Latin-1, and their diaeresis sits
     * where the tilde would have been in the block: grave, acute,
     * circumflex and diaeresis are four in a row. */
    if ((mark == 0x0303u) &&
        ((base == (uint32_t)'E') || (base == (uint32_t)'e') ||
         (base == (uint32_t)'I') || (base == (uint32_t)'i') ||
         (base == (uint32_t)'U') || (base == (uint32_t)'u')))
    {
        return 0u;
    }
    if ((mark == 0x0308u) &&
        ((base == (uint32_t)'E') || (base == (uint32_t)'e') ||
         (base == (uint32_t)'I') || (base == (uint32_t)'i') ||
         (base == (uint32_t)'U') || (base == (uint32_t)'u')))
    {
        offset = 3u;
    }

    switch (base)
    {
    case 'A':
        if (offset <= 5u)
        {
            *out_cp = 0x00C0u + offset;
            return 1u;
        }
        break;
    case 'a':
        if (offset <= 5u)
        {
            *out_cp = 0x00E0u + offset;
            return 1u;
        }
        break;
    case 'E':
        if (offset <= 3u)
        {
            *out_cp = 0x00C8u + offset;
            return 1u;
        }
        break;
    case 'e':
        if (offset <= 3u)
        {
            *out_cp = 0x00E8u + offset;
            return 1u;
        }
        break;
    case 'I':
        if (offset <= 3u)
        {
            *out_cp = 0x00CCu + offset;
            return 1u;
        }
        break;
    case 'i':
        if (offset <= 3u)
        {
            *out_cp = 0x00ECu + offset;
            return 1u;
        }
        break;
    case 'O':
        if (offset <= 4u)
        {
            *out_cp = 0x00D2u + offset;
            return 1u;
        }
        break;
    case 'o':
        if (offset <= 4u)
        {
            *out_cp = 0x00F2u + offset;
            return 1u;
        }
        break;
    case 'U':
        if (offset <= 3u)
        {
            *out_cp = 0x00D9u + offset;
            return 1u;
        }
        break;
    case 'u':
        if (offset <= 3u)
        {
            *out_cp = 0x00F9u + offset;
            return 1u;
        }
        break;
    case 'N':
        if (mark == 0x0303u)
        {
            *out_cp = 0x00D1u;
            return 1u;
        }
        break;
    case 'n':
        if (mark == 0x0303u)
        {
            *out_cp = 0x00F1u;
            return 1u;
        }
        break;
    case 'C':
        if (mark == 0x0327u)
        {
            *out_cp = 0x00C7u;
            return 1u;
        }
        break;
    case 'c':
        if (mark == 0x0327u)
        {
            *out_cp = 0x00E7u;
            return 1u;
        }
        break;
    case 'Y':
        if (mark == 0x0301u)
        {
            *out_cp = 0x00DDu;
            return 1u;
        }
        break;
    case 'y':
        if (mark == 0x0301u)
        {
            *out_cp = 0x00FDu;
            return 1u;
        }
        if (mark == 0x0308u)
        {
            *out_cp = 0x00FFu;
            return 1u;
        }
        break;
    default:
        break;
    }
    return 0u;
}

/* The one place a run of text becomes a glyph: decode, compose NFD pairs,
 * normalise common punctuation, and fall back to '?' for a code point the
 * atlas does not carry, so width, fit and drawing all advance the same way.
 * Standalone combining marks (U+0300..U+036F) are skipped, consuming their
 * bytes with the glyph that follows (or alone at the end of the run). */
static const den_ui_glyph *ui_resolve_glyph(const den_ui_font *font,
                                            const char *text, size_t len,
                                            size_t *used)
{
    size_t total = 0u;
    size_t step = 0u;
    uint32_t cp = 0u;
    const den_ui_glyph *glyph;

    *used = 1u;
    if ((font == NULL) || (text == NULL))
    {
        return NULL;
    }
    for (;;)
    {
        if ((total >= len) || (text[total] == '\0'))
        {
            *used = (total > 0u) ? total : 1u;
            return NULL;
        }
        cp = ui_utf8(text + total, len - total, &step);
        if (step == 0u)
        {
            step = 1u;
        }
        if (ui_is_combining(cp) == 0u)
        {
            break;
        }
        total += step;
    }
    total += step;

    if ((total < len) && (text[total] != '\0'))
    {
        size_t mark_step = 0u;
        uint32_t mark = ui_utf8(text + total, len - total, &mark_step);
        uint32_t composed = 0u;

        if ((mark_step > 0u) && (ui_compose(cp, mark, &composed) != 0u))
        {
            cp = composed;
            total += mark_step;
        }
    }

    if ((cp == 0x2013u) || (cp == 0x2014u))
    {
        cp = (uint32_t)'-';
    }
    else if ((cp == 0x2018u) || (cp == 0x2019u))
    {
        cp = (uint32_t)'\'';
    }
    else if ((cp == 0x201Cu) || (cp == 0x201Du))
    {
        cp = (uint32_t)'"';
    }

    glyph = ui_glyph(font, cp);
    if (glyph == NULL)
    {
        glyph = ui_glyph(font, (uint32_t)'?');
    }
    *used = total;
    return glyph;
}

static uint32_t ui_width(const den_ui_font *font, const char *text, size_t len,
                         uint8_t tracking)
{
    uint32_t width = 0u;
    size_t i = 0u;

    if ((font == NULL) || (text == NULL))
    {
        return 0u;
    }
    while ((i < len) && (text[i] != '\0'))
    {
        size_t used = 0u;
        const den_ui_glyph *g = ui_resolve_glyph(font, text + i, len - i, &used);

        if (g != NULL)
        {
            width += (uint32_t)g->advance;
            if ((tracking != 0u) && (i + used < len)
                && (text[i + used] != '\0'))
            {
                width += (uint32_t)tracking;
            }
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
    return ui_width(den_ui_type_font(style), text, (size_t)-1, 0u);
}

uint32_t den_ui_type_width_n(den_ui_style style, const char *text, size_t len)
{
    return ui_width(den_ui_type_font(style), text, len, 0u);
}

uint32_t den_ui_type_width_tracked(den_ui_style style, const char *text,
                                   uint8_t tracking)
{
    if (text == NULL)
    {
        return 0u;
    }
    return ui_width(den_ui_type_font(style), text, (size_t)-1, tracking);
}

size_t den_ui_type_fit(den_ui_style style, const char *text, uint32_t width)
{
    const den_ui_font *font = den_ui_type_font(style);
    uint32_t used = 0u;
    size_t i = 0u;

    if ((font == NULL) || (text == NULL))
    {
        return 0u;
    }
    while (text[i] != '\0')
    {
        size_t step = 0u;
        const den_ui_glyph *g = ui_resolve_glyph(font, text + i, (size_t)-1,
                                                 &step);

        if (g != NULL)
        {
            if ((used + (uint32_t)g->advance) > width)
            {
                break;
            }
            used += (uint32_t)g->advance;
        }
        i += step;
    }
    return i;
}

/* 4-bit alpha, three channels. The +8 is the round-to-nearest of a shift by
 * four, and it is the whole of the arithmetic: no divide, no float (§1.2). */
static den_rgb565 ui_mix(den_rgb565 fg, den_rgb565 bg, uint32_t alpha)
{
    const uint32_t a = alpha;
    const uint32_t b = 15u - a;
    uint32_t r = (((((uint32_t)fg >> 11) & 0x1Fu) * a)
                  + ((((uint32_t)bg >> 11) & 0x1Fu) * b) + 8u) >> 4;
    uint32_t g = (((((uint32_t)fg >> 5) & 0x3Fu) * a)
                  + ((((uint32_t)bg >> 5) & 0x3Fu) * b) + 8u) >> 4;
    uint32_t bl = ((((uint32_t)fg & 0x1Fu) * a)
                   + (((uint32_t)bg & 0x1Fu) * b) + 8u) >> 4;

    return (uint16_t)((r << 11) | (g << 5) | bl);
}

static unsigned ladder_alpha(const den_ui_font *font, const den_ui_glyph *g, int x, int y)
{
    if (x<0 || y<0 || x>=g->w || y>=g->h) return 0u;
    unsigned offset = g->offset + (unsigned)y*((g->w+1u)>>1) + ((unsigned)x>>1);
    unsigned pair = font->bits[offset];
    return (x&1) ? pair&15u : pair>>4;
}

/* Sample the display glyph about its centre. Interpolate coverage rather
 * than rounding source coordinates, so thin serifs survive the growth. */
void den_ui_type_ladder(den_ui_frame *frame, uint8_t letter, uint16_t x,
                        int16_t baseline, unsigned reveal)
{
    const den_ui_font *font = den_ui_type_font(DEN_UI_DISPLAY);
    const den_ui_glyph *g = ui_glyph(font,letter);
    if (!g || !frame || !frame->palette || !frame->fb) return;
    int extra = den_ui_between(96,0,reveal);
    for (int j=0;j<g->h;j++)
    {
        int v = j*256 + ((2*j+1-g->h)*extra>>1);
        int sy = v>>8;
        unsigned b = (unsigned)v&255u;
        for (int i=0;i<g->w;i++)
        {
            int u = i*256 + ((2*i+1-g->w)*extra>>1);
            int sx = u>>8;
            unsigned a = (unsigned)u&255u;
            unsigned top = ladder_alpha(font,g,sx,sy)*(256u-a)+ladder_alpha(font,g,sx+1,sy)*a;
            unsigned bottom = ladder_alpha(font,g,sx,sy+1)*(256u-a)+ladder_alpha(font,g,sx+1,sy+1)*a;
            unsigned alpha = (top*(256u-b)+bottom*b+32768u)>>16;
            if (alpha)
                den_ui_frame_fill_clipped_rgb(frame,(uint16_t)(x+g->x+i),
                    (uint16_t)(baseline-g->y+j),1,1,
                    ui_mix(frame->palette->rgb[DEN_UI_ACCENT],frame->palette->rgb[DEN_UI_GROUND],alpha));
        }
    }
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

/* Mark the union of what the glyphs touched, once. A per-glyph mark would count
 * the same row eight times for no extra safety.
 *
 * The mark is the viewport's too, not only the panel's: ui_blit skips every
 * pixel outside frame->clip, so a row outside it was never written and marking
 * it would hand §12.16's dirty path a row with nothing on it. The clip is what a
 * list narrows to one column, so this is the ordinary case, not an edge. */
static void ui_mark(den_ui_frame *frame, int32_t x0, int32_t y0, int32_t x1,
                    int32_t y1)
{
    const int32_t cx0 = (int32_t)frame->clip.x;
    const int32_t cy0 = (int32_t)frame->clip.y;
    const int32_t cx1 = cx0 + (int32_t)frame->clip.w - 1;
    const int32_t cy1 = cy0 + (int32_t)frame->clip.h - 1;

    if ((x1 < x0) || (y1 < y0))
    {
        return;
    }
    if (x0 < 0)
    {
        x0 = 0;
    }
    if (y0 < 0)
    {
        y0 = 0;
    }
    if (x1 >= (int32_t)DEN_FB_W)
    {
        x1 = (int32_t)DEN_FB_W - 1;
    }
    if (y1 >= (int32_t)DEN_FB_H)
    {
        y1 = (int32_t)DEN_FB_H - 1;
    }
    if (x0 < cx0)
    {
        x0 = cx0;
    }
    if (y0 < cy0)
    {
        y0 = cy0;
    }
    if (x1 > cx1)
    {
        x1 = cx1;
    }
    if (y1 > cy1)
    {
        y1 = cy1;
    }
    if ((x1 >= x0) && (y1 >= y0))
    {
        den_fb_mark_rect(frame->fb, (uint16_t)x0, (uint16_t)y0,
                         (uint16_t)((x1 - x0) + 1),
                         (uint16_t)((y1 - y0) + 1));
    }
}

static den_err ui_draw(den_ui_frame *frame, den_ui_style style, int32_t x,
                       int16_t baseline, const char *text, den_ui_role role,
                       uint8_t tracking, uint32_t limit, size_t len)
{
    const den_ui_font *font = den_ui_type_font(style);
    den_rgb565 fg;
    int32_t pen;
    int32_t bx0 = 0;
    int32_t by0 = 0;
    int32_t bx1 = -1;
    int32_t by1 = -1;

    if ((frame == NULL) || (frame->fb == NULL) || (frame->fb->pixels == NULL)
        || (frame->palette == NULL))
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
    fg = frame->palette->rgb[role];

    pen = (int32_t)x;
    while ((len != 0u) && (text[0] != '\0') && (limit != 0u))
    {
        size_t used = 0u;
        const den_ui_glyph *g = ui_resolve_glyph(font, text, len, &used);

        if (g != NULL)
        {
            const uint32_t step = (uint32_t)g->advance;

            if (step > limit)
            {
                break;
            }
            if ((g->w != 0u) && (g->h != 0u))
            {
                const int32_t left = pen + (int32_t)g->x;
                const int32_t top = (int32_t)baseline - (int32_t)g->y;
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
            ui_blit(frame, font, g, pen, (int32_t)baseline, fg);
            pen += (int32_t)step;
            limit -= step;
            if ((tracking != 0u) && (used < len) && (text[used] != '\0'))
            {
                if ((uint32_t)tracking > limit)
                {
                    break;
                }
                pen += (int32_t)tracking;
                limit -= (uint32_t)tracking;
            }
        }
        text += used;
        len -= used;
    }

    ui_mark(frame, bx0, by0, bx1, by1);
    return DEN_OK;
}

/* FreeType's bounding boxes can include blank columns after quantisation.
 * Read the atlas nibble, just as ui_blit does, at the two outside edges. */
static int ink_column(const den_ui_font *font, const den_ui_glyph *g, unsigned col)
{
    const uint8_t *bits = font->bits + g->offset;
    unsigned row, stride = ((unsigned)g->w + 1u) >> 1;
    for (row = 0; row < g->h; ++row)
    {
        unsigned pair = bits[row*stride + (col>>1)];
        if ((col & 1u) ? (pair & 15u) : (pair >> 4)) return 1;
    }
    return 0;
}

uint32_t den_ui_type_ink(den_ui_style style, const char *text, int32_t *bearing)
{
    const den_ui_font *font = den_ui_type_font(style);
    int32_t pen = 0, left = 0, right = 0;
    while (text && *text && font)
    {
        size_t used = 0u;
        const den_ui_glyph *g = ui_resolve_glyph(font, text, (size_t)-1, &used);
        if (g)
        {
            if (g->w && g->h)
            {
                int32_t x = pen + g->x;
                unsigned end = g->w;
                while (end && !ink_column(font,g,end-1u)) --end;
                if (end && (right == left || x < left))
                {
                    unsigned start = 0u;
                    while (start < end && !ink_column(font,g,start)) ++start;
                    if (right == left || x+(int32_t)start < left)
                        left = x+(int32_t)start;
                }
                if (end && x+(int32_t)end > right) right = x+(int32_t)end;
            }
            pen += g->advance;
        }
        text += used;
    }
    if (bearing) *bearing = left;
    return (uint32_t)(right-left);
}

den_err den_ui_type_draw_offset(den_ui_frame *frame, den_ui_style style, int32_t x,
                                int16_t baseline, const char *text, den_ui_role role)
{
    return ui_draw(frame, style, x, baseline, text, role, 0u, UI_NO_LIMIT, (size_t)-1);
}

den_err den_ui_type_draw(den_ui_frame *frame, den_ui_style style, uint16_t x,
                         int16_t baseline, const char *text, den_ui_role role)
{
    return den_ui_type_draw_n(frame, style, x, baseline, text, (size_t)-1, role);
}

den_err den_ui_type_draw_n(den_ui_frame *frame, den_ui_style style, uint16_t x,
                            int16_t baseline, const char *text, size_t len,
                            den_ui_role role)
{
    return ui_draw(frame, style, x, baseline, text, role, 0u, UI_NO_LIMIT, len);
}

den_err den_ui_type_draw_tracked(den_ui_frame *frame, den_ui_style style,
                                 uint16_t x, int16_t baseline,
                                 const char *text, den_ui_role role,
                                 uint8_t tracking)
{
    return ui_draw(frame, style, x, baseline, text, role, tracking,
                   UI_NO_LIMIT, (size_t)-1);
}

den_err den_ui_type_draw_width(den_ui_frame *frame, den_ui_style style,
                               uint16_t x, int16_t baseline, const char *text,
                               den_ui_role role, uint32_t width)
{
    return ui_draw(frame, style, x, baseline, text, role, 0u, width, (size_t)-1);
}

void den_ui_type_draw_clipped(den_ui_frame *frame, den_ui_style style,
                              uint16_t x, int16_t baseline, uint16_t max_w,
                              const char *text, den_ui_role role)
{
    den_ui_rect saved;
    uint32_t right;
    uint32_t s_right;
    uint32_t nx;
    uint32_t nr;
    uint16_t nw;

    if ((frame == NULL) || (text == NULL) || (max_w == 0u))
    {
        return;
    }
    saved = frame->clip;
    right = (uint32_t)x + (uint32_t)max_w;
    s_right = (uint32_t)saved.x + (uint32_t)saved.w;
    nx = (x > saved.x) ? (uint32_t)x : (uint32_t)saved.x;
    nr = (right < s_right) ? right : s_right;
    nw = (nr > nx) ? (uint16_t)(nr - nx) : 0u;
    den_ui_frame_set_clip(frame, (uint16_t)nx, saved.y, nw, saved.h);
    (void)den_ui_type_draw(frame, style, x, baseline, text, role);
    den_ui_frame_set_clip(frame, saved.x, saved.y, saved.w, saved.h);
}

void den_ui_type_draw_centered(den_ui_frame *frame, den_ui_style style,
                               int16_t y, const char *text, den_ui_role role)
{
    uint32_t w;
    uint16_t x;

    if ((frame == NULL) || (text == NULL))
    {
        return;
    }
    w = den_ui_type_width(style, text);
    x = (w < DEN_FB_W) ? (uint16_t)((DEN_FB_W - w) >> 1) : 12u;
    (void)den_ui_type_draw(frame, style, x, y, text, role);
}
