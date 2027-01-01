/* den_ui_turntable.c — static record deck and live overlays. */
#include "den_ui_turntable.h"
#include "den_ui_art.h"

    /* Architectural DenPod plinth & brushed-metal palette */
static const den_rgb565 shadow_col   = DEN_UI_RGB565(0xEBu, 0xE5u, 0xDBu);
static const den_rgb565 plinth_bg    = DEN_UI_RGB565(0xF6u, 0xF3u, 0xEDu);
static const den_rgb565 plinth_hi    = DEN_UI_RGB565(0xFDu, 0xFBu, 0xF7u);
static const den_rgb565 plinth_lo    = DEN_UI_RGB565(0xE6u, 0xDFu, 0xD4u);
static const den_rgb565 walnut_lt    = DEN_UI_RGB565(0xD6u, 0xC9u, 0xB5u);
static const den_rgb565 walnut_dk    = DEN_UI_RGB565(0xC2u, 0xB2u, 0x9Au);
static const den_rgb565 well_dk      = DEN_UI_RGB565(0xD8u, 0xD0u, 0xC2u);
static const den_rgb565 well_lt      = DEN_UI_RGB565(0xEEu, 0xE8u, 0xDEu);
static const den_rgb565 metal_hi     = DEN_UI_RGB565(0xE2u, 0xDCu, 0xD2u);
static const den_rgb565 metal_mid    = DEN_UI_RGB565(0xC8u, 0xC0u, 0xB4u);
static const den_rgb565 metal_dk     = DEN_UI_RGB565(0x8Eu, 0x85u, 0x78u);
static const den_rgb565 anodized     = DEN_UI_RGB565(0x2Eu, 0x2Au, 0x25u);
static const den_rgb565 anodized_hi  = DEN_UI_RGB565(0x4Cu, 0x46u, 0x3Eu);
static const den_rgb565 mat_lip      = DEN_UI_RGB565(0x26u, 0x22u, 0x1Eu);
static const den_rgb565 vinyl_groove = DEN_UI_RGB565(0x21u, 0x1Eu, 0x19u);
static const den_rgb565 vinyl_dead   = DEN_UI_RGB565(0x1Bu, 0x18u, 0x15u);
static const den_rgb565 vinyl_sheen1 = DEN_UI_RGB565(0x2Au, 0x26u, 0x20u);
static const den_rgb565 vinyl_sheen2 = DEN_UI_RGB565(0x39u, 0x34u, 0x2Cu);
static const den_rgb565 vinyl_glint  = DEN_UI_RGB565(0x4Du, 0x46u, 0x3Cu);
static const den_rgb565 label_cream  = DEN_UI_RGB565(0xF6u, 0xF3u, 0xEDu);

static const den_rgb565 arm_shadow   = DEN_UI_RGB565(0xDDu, 0xD5u, 0xC8u);
static const den_rgb565 spec_white   = DEN_UI_RGB565(0xFFu, 0xFFu, 0xFFu);

enum { PLINTH_X = 12, PLINTH_Y = 48, PLINTH_W = 124, PLINTH_H = 176,
       PLATTER_X = 66, PLATTER_Y = 134 };

/* The opaque plinth occupies 43,648 bytes in .bss. Only ink and the
 * hairline colour affect this layer. Cover art, accent, and track state are
 * drawn from the current frame over it, including on a cache hit. */
static den_rgb565 plinth[PLINTH_H * PLINTH_W];
static den_rgb565 base_ink, base_hairline;
static uint8_t base_valid;

static const int8_t sine[128] = {
       0,    6,   12,   19,   25,   31,   37,   43,
      49,   54,   60,   65,   71,   76,   81,   85,
      90,   94,   98,  102,  106,  109,  112,  115,
     117,  120,  122,  123,  125,  126,  126,  127,
     127,  127,  126,  126,  125,  123,  122,  120,
     117,  115,  112,  109,  106,  102,   98,   94,
      90,   85,   81,   76,   71,   65,   60,   54,
      49,   43,   37,   31,   25,   19,   12,    6,
       0,   -6,  -12,  -19,  -25,  -31,  -37,  -43,
     -49,  -54,  -60,  -65,  -71,  -76,  -81,  -85,
     -90,  -94,  -98, -102, -106, -109, -112, -115,
    -117, -120, -122, -123, -125, -126, -126, -127,
    -127, -127, -126, -126, -125, -123, -122, -120,
    -117, -115, -112, -109, -106, -102,  -98,  -94,
     -90,  -85,  -81,  -76,  -71,  -65,  -60,  -54,
     -49,  -43,  -37,  -31,  -25,  -19,  -12,   -6,
};

static const uint8_t platter_half_width[52] = {
    51, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 49, 49,
    49, 49, 48, 48, 48, 47, 47, 46, 46, 46, 45, 45, 44,
    43, 43, 42, 41, 41, 40, 39, 38, 38, 37, 36, 35, 34,
    32, 31, 30, 28, 27, 25, 24, 22, 19, 17, 14, 10, 0,
};

static const uint16_t reciprocal_q16[] = {
    736, 728, 720, 712, 704, 697, 689, 682, 675, 668,
    661, 655, 648, 642, 636, 630, 624, 618, 612, 606,
    601, 595, 590, 585, 579, 574, 569, 564, 560, 555,
    550, 546, 541, 537, 532, 528, 524, 520, 516,
};

static void draw_line_rgb(den_ui_frame *frame, int32_t x0, int32_t y0,
                          int32_t x1, int32_t y1, uint16_t thick,
                          den_rgb565 color)
{
    int32_t dx = (x1 >= x0) ? (x1 - x0) : (x0 - x1);
    int32_t sx = (x0 < x1) ? 1 : -1;
    int32_t dy = (y1 >= y0) ? -(y1 - y0) : -(y0 - y1);
    int32_t sy = (y0 < y1) ? 1 : -1;
    int32_t err = dx + dy;

    for (;;)
    {
        if ((x0 >= 0) && (y0 >= 0))
        {
            den_ui_frame_fill_clipped_rgb(frame, (uint16_t)x0, (uint16_t)y0,
                                          thick, thick, color);
        }
        if ((x0 == x1) && (y0 == y1))
        {
            break;
        }
        {
            int32_t e2 = 2 * err;
            if (e2 >= dy)
            {
                err += dy;
                x0 += sx;
            }
            if (e2 <= dx)
            {
                err += dx;
                y0 += sy;
            }
        }
    }
}

/* Tiny 3x5 silkscreen digits for the turntable's 33/45 RPM fascia mark. */
static void draw_micro_digit(den_ui_frame *frame, uint16_t x, uint16_t y,
                             uint8_t digit, den_rgb565 color)
{
    static const uint8_t d3[5] = { 7u, 1u, 7u, 1u, 7u };
    static const uint8_t d4[5] = { 5u, 5u, 7u, 1u, 1u };
    static const uint8_t d5[5] = { 7u, 4u, 7u, 1u, 7u };
    const uint8_t *rows = (digit == 3u) ? d3 : ((digit == 4u) ? d4 : d5);
    uint16_t r;
    uint16_t c;

    for (r = 0u; r < 5u; ++r)
    {
        for (c = 0u; c < 3u; ++c)
        {
            if ((rows[r] & (uint8_t)(4u >> c)) != 0u)
            {
                den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + c),
                                              (uint16_t)(y + r), 1u, 1u, color);
            }
        }
    }
}

static den_rgb565 platter_colour(int32_t dx, int32_t dy, den_rgb565 ink)
{
    int32_t d2 = dx * dx + dy * dy;
    den_rgb565 col = plinth_bg;

    if (d2 > 2401)
        return dx + dy < 0 ? well_dk : well_lt;
    if (d2 > 2209)
        return dx + dy < 0 ? metal_hi : metal_mid;
    if (d2 > 2116)
        return mat_lip;

    if (d2 > 361)
    {
        int32_t diag = dx - dy;
        int32_t abs_diag = diag < 0 ? -diag : diag;
        if (d2 >= 2025)
        {
            col = mat_lip; /* Lead-in outer bevel */
        }
        else if (d2 <= 441)
        {
            /* Inner run-out deadwax with subtle lock-groove ring */
            col = ((d2 >= 382) && (d2 <= 402)) ? vinyl_sheen1 : vinyl_dead;
        }
        else if (((d2 >= 1255) && (d2 <= 1305)) ||
                 ((d2 >= 750) && (d2 <= 790)))
        {
            /* Smooth silent track-break gap between album tracks */
            col = ink;
        }
        else
        {
            /* Crisp evenly spaced concentric vinyl grooves (no quadratic moire) */
            uint8_t is_ring = (uint8_t)(
                ((d2 >= 1820) && (d2 <= 1875)) ||
                ((d2 >= 1530) && (d2 <= 1580)) ||
                ((d2 >= 1040) && (d2 <= 1082)) ||
                ((d2 >= 890)  && (d2 <= 926))  ||
                ((d2 >= 585)  && (d2 <= 616))  ||
                ((d2 >= 475)  && (d2 <= 502)));
            col = is_ring ? vinyl_groove : ink;
        }

        /* Anisotropic bowtie specular light sheen across upper-left & lower-right */
        if ((d2 > 441) && (d2 < 2025))
        {
            if ((abs_diag * 5) < (d2 >> 5) + 18)
            {
                col = vinyl_sheen2;
            }
            else if ((abs_diag * 3) < (d2 >> 5) + 28)
            {
                col = (col == ink) ? vinyl_sheen1 : vinyl_sheen2;
            }
        }
    }
    else if (d2 > 225)
    {
        col = ((d2 >= 248) && (d2 <= 264)) ? vinyl_sheen1 : vinyl_dead;
    }
    else if (d2 <= 12)
    {
        /* Machined chrome centre spindle (r <= 3) */
        if ((dx == -1) && (dy == -1))
        {
            col = spec_white;
        }
        else if (d2 <= 4)
        {
            col = metal_hi;
        }
        else
        {
            col = ((dx + dy) > 0) ? metal_dk : metal_mid;
        }
    }
    return col;
}

static void draw_base(den_ui_frame *frame, den_rgb565 ink)
{
    den_rgb565 scan[103];

    den_ui_art_soft_card(frame, 12u, 48u, 124u, 176u);

    /* Subtle top/left highlight bevel and bottom/right inner shadow */
    den_ui_frame_fill_clipped_rgb(frame, 13u, 49u, 122u, 1u, plinth_hi);
    den_ui_frame_fill_clipped_rgb(frame, 13u, 49u, 1u, 174u, plinth_hi);
    den_ui_frame_fill_clipped_rgb(frame, 13u, 222u, 122u, 1u, plinth_lo);
    den_ui_frame_fill_clipped_rgb(frame, 134u, 49u, 1u, 174u, plinth_lo);

    /* Warm walnut architectural side cheeks */
    den_ui_frame_fill_clipped_rgb(frame, 13u, 50u, 2u, 172u, walnut_lt);
    den_ui_frame_fill_clipped_rgb(frame, 15u, 50u, 1u, 172u, walnut_dk);
    den_ui_frame_fill_clipped_rgb(frame, 132u, 50u, 1u, 172u, walnut_dk);
    den_ui_frame_fill_clipped_rgb(frame, 133u, 50u, 2u, 172u, walnut_lt);

    /* Recessed horizontal deck fascia line above bottom controls */
    den_ui_frame_fill_clipped_rgb(frame, 17u, 195u, 114u, 1u, plinth_lo);
    den_ui_frame_fill_clipped_rgb(frame, 17u, 196u, 114u, 1u, plinth_hi);

    /* Four recessed corner isolation fasteners */
    {
        static const uint16_t fx[4] = { 19u, 127u, 19u, 127u };
        static const uint16_t fy[4] = { 52u, 52u, 217u, 217u };
        for (unsigned i = 0u; i < 4u; ++i)
        {
            den_ui_frame_fill_clipped_rgb(frame, fx[i], fy[i], 2u, 2u, metal_dk);
            den_ui_frame_fill_clipped_rgb(frame, fx[i], fy[i], 1u, 1u, plinth_hi);
        }
    }

    /* 45-RPM brushed-aluminum spindle adapter resting in top-left recessed pocket */
    den_ui_art_disc(frame, 28, 66, 9, -1, 10, plinth_lo);
    den_ui_art_disc(frame, 28, 66, 8, -1, 9, metal_mid);
    den_ui_art_disc(frame, 27, 65, 6, -1, 7, metal_hi);
    den_ui_art_disc(frame, 28, 66, 3, -1, 4, plinth_bg);
    den_ui_frame_fill_clipped_rgb(frame, 27u, 65u, 2u, 2u, well_dk);

    for (int32_t dy = -51; dy <= 51; ++dy)
    {
        int32_t span = platter_half_width[dy < 0 ? -dy : dy];
        for (int32_t dx = -span; dx <= span; ++dx)
            scan[dx + span] = platter_colour(dx, dy, ink);
        uint16_t width = (uint16_t)(span * 2 + 1);
        den_ui_frame_blit_clipped_rgb565(frame, PLATTER_X - span,
                                         PLATTER_Y + dy, width, 1u, scan, width);
    }
}

static void draw_plinth(den_ui_frame *frame)
{
    den_rgb565 ink = frame->palette->rgb[DEN_UI_INK];
    den_rgb565 hairline = frame->palette->rgb[DEN_UI_HAIRLINE_ROLE];

    den_ui_frame_fill_clipped_rgb(frame, 136u, 50u, 2u, 176u, shadow_col);
    den_ui_frame_fill_clipped_rgb(frame, 14u, 224u, 124u, 2u, shadow_col);

    if (base_valid && ink == base_ink && hairline == base_hairline)
    {
        den_ui_frame_blit_clipped_rgb565(frame, PLINTH_X, PLINTH_Y, PLINTH_W,
                                         PLINTH_H, plinth, PLINTH_W);
        return;
    }
    draw_base(frame, ink);

    /* A partial draw cannot provide the pixels outside its viewport. */
    if (frame->clip.x <= PLINTH_X && frame->clip.y <= PLINTH_Y &&
        (uint32_t)frame->clip.x + frame->clip.w >= PLINTH_X + PLINTH_W &&
        (uint32_t)frame->clip.y + frame->clip.h >= PLINTH_Y + PLINTH_H)
    {
        for (unsigned y = 0; y < PLINTH_H; ++y)
        {
            const den_rgb565 *src = frame->fb->pixels +
                (PLINTH_Y + y) * DEN_FB_W + PLINTH_X;
            for (unsigned x = 0; x < PLINTH_W; ++x)
                plinth[y * PLINTH_W + x] = src[x];
        }
        base_ink = ink;
        base_hairline = hairline;
        base_valid = 1u;
    }
}

/* The rotating sheen is a thin strip in record coordinates. Walk along
 * its major axis and test only the seven minor-axis pixels around v = 0.
 * The larger trig component has magnitude >= 89, so rounding the centre
 * with the Q16 reciprocal keeps the three possible v rows in this strip. */
static void draw_sheen(den_ui_frame *frame, int32_t cos_a, int32_t sin_a)
{
    int32_t abs_cos = cos_a < 0 ? -cos_a : cos_a;
    int32_t abs_sin = sin_a < 0 ? -sin_a : sin_a;
    int32_t along_x = abs_cos >= abs_sin;
    int32_t divisor = along_x ? cos_a : sin_a;
    int32_t other = along_x ? sin_a : cos_a;
    int32_t slope = (divisor > 0 ? -other : other) *
        reciprocal_q16[(along_x ? abs_cos : abs_sin) - 89];

    for (int32_t major = -44; major <= 44; ++major)
    {
        int32_t centre = (major * slope + 32768) >> 16;
        for (int32_t minor = centre - 3; minor <= centre + 3; ++minor)
        {
            int32_t dx = along_x ? major : minor;
            int32_t dy = along_x ? minor : major;
            int32_t d2 = dx * dx + dy * dy;
            int32_t v = (dx * sin_a + dy * cos_a) >> 7;
            int32_t u = (dx * cos_a - dy * sin_a) >> 7;
            den_rgb565 colour;

            if (d2 <= 441 || d2 >= 2025)
                continue;
            if (v == 0 && u > 23 && u < 42)
                colour = vinyl_glint;
            else if (v >= -1 && v <= 1 && u > 25 && u < 40)
                colour = vinyl_sheen2;
            else if (v == 0 && u < -24 && u > -41)
                colour = vinyl_sheen1;
            else
                continue;
            den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(PLATTER_X + dx),
                                          (uint16_t)(PLATTER_Y + dy), 1u, 1u, colour);
        }
    }
}

static void draw_label(den_ui_frame *frame, const den_ui_now_playing *np,
                        int32_t cos_a, int32_t sin_a)
{
    den_rgb565 accent = frame->palette->rgb[DEN_UI_ACCENT];
    den_rgb565 ink = frame->palette->rgb[DEN_UI_INK];
    den_rgb565 label_soft = den_ui_art_mix(accent, label_cream, 10u);

    for (int32_t dy = -15; dy <= 15; ++dy)
    {
        den_rgb565 scan[31];
        int32_t span = 15;
        int32_t gap = -1;
        int32_t dy2 = dy * dy;
        while (span * span + dy2 > 225)
            --span;
        while ((gap + 1) * (gap + 1) + dy2 <= 12)
            ++gap;

        for (int32_t dx = -span; dx <= span; ++dx)
        {
            int32_t d2 = dx * dx + dy2;
            if (d2 <= 12)
                continue; /* The static spindle separates the two spans. */
            int32_t lx = (dx * cos_a - dy * sin_a) >> 7;
            int32_t ly = (dx * sin_a + dy * cos_a) >> 7;
            int32_t abs_lx = lx < 0 ? -lx : lx;
            den_rgb565 col;
            if (np->cover_112 != NULL)
            {
                if (d2 >= 196)
                {
                    col = accent; /* Crisp accent collar around spinning album art */
                }
                else if (d2 <= 25)
                {
                    col = label_cream;
                }
                else
                {
                    int32_t sx = 56 + (lx * 3);
                    int32_t sy = 56 + (ly * 3);
                    if (sx < 0) sx = 0;
                    if (sx > 111) sx = 111;
                    if (sy < 0) sy = 0;
                    if (sy > 111) sy = 111;
                    col = np->cover_112[(uint32_t)sy * 112u + (uint32_t)sx];
                }
            }
            else
            {
                /* DenPod editorial accent label with rotating print stripes */
                col = accent;
                if (d2 >= 200)
                {
                    col = label_cream;
                }
                else if (d2 <= 22)
                {
                    col = label_soft;
                }
                else if ((ly >= -11) && (ly <= -9) && (abs_lx <= 7))
                {
                    col = label_cream;
                }
                else if ((ly == -6) && (abs_lx <= 5))
                {
                    col = label_soft;
                }
                else if ((ly >= 8) && (ly <= 9) && (abs_lx <= 6))
                {
                    col = ink;
                }
            }
            scan[dx + 15] = col;
        }
        uint16_t width = (uint16_t)(gap < 0 ? span * 2 + 1 : span - gap);
        den_ui_frame_blit_clipped_rgb565(frame, PLATTER_X - span, PLATTER_Y + dy,
                                         width, 1u, &scan[15 - span], width);
        if (gap >= 0)
            den_ui_frame_blit_clipped_rgb565(frame, PLATTER_X + gap + 1,
                                             PLATTER_Y + dy, width, 1u,
                                             &scan[16 + gap], width);
    }
}

static void draw_controls(den_ui_frame *frame, const den_ui_now_playing *np,
                          unsigned angle)
{
    const den_rgb565 accent = frame->palette->rgb[DEN_UI_ACCENT];
    const den_rgb565 ink = frame->palette->rgb[DEN_UI_INK];
    const den_rgb565 muted = frame->palette->rgb[DEN_UI_MUTED];
    const den_rgb565 hairline = frame->palette->rgb[DEN_UI_HAIRLINE_ROLE];
    uint8_t playing = np->playing;
    uint8_t speed = np->playback_speed;

    /* 3) 24 Animated strobe dots marching around the machined aluminum rim (r = 49) */
    {
        static const uint8_t strobe_ang[24] = {
              0u,   5u,  11u,  16u,  21u,  27u,  32u,  37u,
             43u,  48u,  53u,  59u,  64u,  69u,  75u,  80u,
             85u,  91u,  96u, 101u, 107u, 112u, 117u, 123u
        };
        for (unsigned i = 0u; i < 24u; ++i)
        {
            unsigned dot_a = ((unsigned)strobe_ang[i] + angle) & 127u;
            int32_t sx = PLATTER_X + ((sine[(dot_a + 32u) & 127u] * 49) >> 7);
            int32_t sy = PLATTER_Y + ((sine[dot_a] * 49) >> 7);
            if ((sx >= 13) && (sx <= 134) && (sy >= 49) && (sy <= 222))
            {
                den_ui_frame_fill_clipped_rgb(frame, (uint16_t)sx, (uint16_t)sy,
                                              2u, 2u, anodized);
            }
        }
    }

    /* Optical strobe prism housing + glowing emitter aiming at platter rim */
    den_ui_frame_fill_clipped_rgb(frame, 17u, 174u, 7u, 9u, anodized);
    den_ui_frame_fill_clipped_rgb(frame, 18u, 175u, 5u, 1u, anodized_hi);
    if (playing != 0u)
    {
        /* Subtle strobe pulse synchronized to platter rotation */
        den_rgb565 glow = ((angle & 3u) == 0u)
                              ? den_ui_art_mix(accent, spec_white, 5u)
                              : accent;
        den_ui_frame_fill_clipped_rgb(frame, 22u, 176u, 3u, 5u, glow);
        den_ui_frame_fill_clipped_rgb(frame, 25u, 177u, 2u, 3u,
                                      den_ui_art_mix(accent, plinth_bg, 9u));
    }
    else
    {
        den_ui_frame_fill_clipped_rgb(frame, 22u, 176u, 2u, 5u, metal_dk);
    }

    /* 4) Vertical pitch fader on right side of plinth (x = 122..131, y = 148..190) */
    den_ui_frame_fill_clipped_rgb(frame, 126u, 150u, 2u, 38u, anodized);
    den_ui_frame_fill_clipped_rgb(frame, 125u, 150u, 1u, 38u, plinth_lo);
    den_ui_frame_fill_clipped_rgb(frame, 128u, 150u, 1u, 38u, plinth_hi);
    for (unsigned i = 0u; i < 5u; ++i)
    {
        uint16_t ty = (uint16_t)(152u + i * 8u);
        den_ui_frame_fill_clipped_rgb(frame, 121u, ty, 3u, 1u,
                                      (i == 2u) ? accent : metal_dk);
    }
    /* Pitch slider thumb: speed 0 sits at the exact zero-detent y=166;
     * slower speeds move down, faster speeds move up the track. */
    {
        static const uint8_t thumb_y[5] = { 166u, 176u, 158u, 150u, 150u };
        uint16_t ty = (speed < 5u) ? thumb_y[speed] : 166u;
        den_ui_frame_fill_clipped_rgb(frame, 122u, ty, 9u, 6u, metal_mid);
        den_ui_frame_fill_clipped_rgb(frame, 122u, ty, 9u, 1u, plinth_hi);
        den_ui_frame_fill_clipped_rgb(frame, 122u, (uint16_t)(ty + 5u), 9u, 1u, metal_dk);
        den_ui_frame_fill_clipped_rgb(frame, 123u, (uint16_t)(ty + 2u), 7u, 1u, ink);
    }

    /* 5) Bottom tactile control fascia (Start/Stop button + 33/45 RPM + DenPod mark) */
    /* Start/Stop beveled keycap */
    den_ui_frame_fill_clipped_rgb(frame, 19u, 200u, 22u, 14u, metal_hi);
    den_ui_frame_fill_clipped_rgb(frame, 19u, 200u, 22u, 1u, plinth_hi);
    den_ui_frame_fill_clipped_rgb(frame, 19u, 213u, 22u, 1u, metal_dk);
    den_ui_frame_fill_clipped_rgb(frame, 40u, 200u, 1u, 14u, metal_dk);
    den_ui_frame_fill_clipped_rgb(frame, 19u, 200u, 1u, 14u, hairline);
    den_ui_frame_fill_clipped_rgb(frame, 24u, 206u, 12u, 2u,
                                  (playing != 0u) ? accent : metal_dk);

    /* 33 / 45 RPM indicators */
    den_ui_frame_fill_clipped_rgb(frame, 47u, 202u, 15u, 11u, plinth_lo);
    den_ui_frame_fill_clipped_rgb(frame, 48u, 203u, 13u, 9u, plinth_bg);
    draw_micro_digit(frame, 50u, 205u, 3u, (playing != 0u) ? ink : muted);
    draw_micro_digit(frame, 55u, 205u, 3u, (playing != 0u) ? ink : muted);
    den_ui_frame_fill_clipped_rgb(frame, 50u, 214u, 9u, 2u,
                                  (playing != 0u) ? accent : hairline);

    den_ui_frame_fill_clipped_rgb(frame, 66u, 202u, 15u, 11u, plinth_lo);
    den_ui_frame_fill_clipped_rgb(frame, 67u, 203u, 13u, 9u, plinth_bg);
    /* The 45 lamp lights when playback runs faster than 1.0x (speed >= 2). */
    {
        den_rgb565 rpm45 = (speed >= 2u) ? accent : muted;
        draw_micro_digit(frame, 69u, 205u, 4u, rpm45);
        draw_micro_digit(frame, 74u, 205u, 5u, rpm45);
    }

    /* Subtle DenPod architectural badge mark on bottom right fascia */
    den_ui_frame_fill_clipped_rgb(frame, 92u, 206u, 28u, 1u, hairline);
    den_ui_frame_fill_clipped_rgb(frame, 92u, 209u, 18u, 1u, metal_mid);
    den_ui_frame_fill_clipped_rgb(frame, 114u, 208u, 4u, 3u,
                                  (playing != 0u) ? accent : muted);

}

static void draw_arm(den_ui_frame *frame, const den_ui_now_playing *np)
{
    const den_rgb565 accent = frame->palette->rgb[DEN_UI_ACCENT];
    const den_rgb565 ink = frame->palette->rgb[DEN_UI_INK];
    const int32_t piv_x = 116;
    const int32_t piv_y = 68;
    unsigned arrive = den_ui_arrival(&frame->motion, 4u);
    unsigned play_t;
    unsigned cue_t;
    int32_t vinyl_x;
    int32_t vinyl_y;
    int32_t tip_x;
    int32_t tip_y;
    int32_t elbow_x;
    int32_t elbow_y;
    int32_t head_x;
    int32_t head_y;

    /* Tonearm rest cradle */
    den_ui_frame_fill_clipped_rgb(frame, 119u, 124u, 6u, 7u, anodized);
    den_ui_frame_fill_clipped_rgb(frame, 120u, 125u, 4u, 2u, metal_mid);

    /* Gimbal circular base & bearing housing */
    den_ui_art_disc(frame, piv_x, piv_y, 11, -1, 12, anodized);
    den_ui_art_disc(frame, piv_x, piv_y, 9, -1, 10, anodized_hi);
    den_ui_art_disc(frame, piv_x, piv_y, 7, -1, 8, metal_mid);
    den_ui_art_disc(frame, piv_x - 1, piv_y - 1, 5, -1, 6, metal_hi);
    den_ui_art_disc(frame, piv_x, piv_y, 3, -1, 4, anodized);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(piv_x - 1),
                                  (uint16_t)(piv_y - 1), 1u, 1u, spec_white);

    /* Counterweight barrel behind the gimbal */
    draw_line_rgb(frame, piv_x + 2, piv_y - 6, piv_x + 6, piv_y - 13, 6u, anodized);
    draw_line_rgb(frame, piv_x + 4, piv_y - 9, piv_x + 6, piv_y - 11, 2u, metal_hi);

    /* Anti-skate micro-dial next to the gimbal */
    den_ui_art_disc(frame, 126, 82, 3, -1, 4, metal_mid);
    den_ui_frame_fill_clipped_rgb(frame, 125u, 81u, 2u, 2u, anodized);

    /* Dynamic cueing: smoothly cues on arrival and Play/Pause toggles */
    if (frame->motion.play_change != 0u)
    {
        play_t = (np->playing != 0u)
                     ? frame->motion.progress
                     : (256u - frame->motion.progress);
    }
    else
    {
        play_t = (np->playing != 0u) ? 256u : 0u;
    }
    cue_t = (arrive * play_t) >> 8;

    /* Track-progress groove sweep: outer groove (103,131) -> inner groove (93,136) */
    vinyl_x = 103 - ((10 * (int32_t)np->progress_255) >> 8);
    vinyl_y = 131 + ((5 * (int32_t)np->progress_255) >> 8);

    /* Interpolate between parked arm rest (120,136) and active vinyl groove */
    tip_x = den_ui_between(120, vinyl_x, cue_t);
    tip_y = den_ui_between(136, vinyl_y, cue_t);

    /* S-shaped tonearm elbow curves gently outward before angling to the groove */
    elbow_x = piv_x + (((tip_x - piv_x) * 128) >> 8) + 7;
    elbow_y = 114;
    head_x = tip_x + 3;
    head_y = tip_y - 5;

    /* Soft cast shadow offset slightly down-right */
    draw_line_rgb(frame, piv_x + 2, piv_y + 3, elbow_x + 2, elbow_y + 3,
                  2u, arm_shadow);
    draw_line_rgb(frame, elbow_x + 2, elbow_y + 3, head_x + 2, head_y + 3,
                  2u, arm_shadow);

    /* Brushed aluminum S-shaped arm tube (dark backing + bright metallic core) */
    draw_line_rgb(frame, piv_x, piv_y, elbow_x, elbow_y, 3u, ink);
    draw_line_rgb(frame, elbow_x, elbow_y, head_x, head_y, 3u, ink);
    draw_line_rgb(frame, piv_x, piv_y, elbow_x, elbow_y, 1u, metal_hi);
    draw_line_rgb(frame, elbow_x, elbow_y, head_x, head_y, 1u, metal_hi);

    /* Anodized headshell bracket + sleek metallic finger lift */
    draw_line_rgb(frame, head_x, head_y, tip_x - 1, tip_y + 1, 5u, anodized);
    draw_line_rgb(frame, head_x + 3, head_y + 1, head_x + 6, head_y - 2,
                  1u, metal_dk);

    /* Accent cartridge body centered directly over (tip_x, tip_y) */
    if ((tip_x >= 3) && (tip_y >= 3))
    {
        den_ui_rect cart;
        cart.x = (uint16_t)(tip_x - 2);
        cart.y = (uint16_t)(tip_y - 2);
        cart.w = 6u;
        cart.h = 6u;
        (void)den_ui_fill(frame, cart, DEN_UI_ACCENT);
        /* Specular metallic top highlight on cartridge + fine stylus needle tip */
        den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(tip_x - 2),
                                      (uint16_t)(tip_y - 2), 6u, 1u,
                                      den_ui_art_mix(accent, spec_white, 5u));
        den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(tip_x - 2),
                                      (uint16_t)(tip_y + 4), 2u, 1u,
                                      anodized);
        den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(tip_x - 2),
                                      (uint16_t)(tip_y + 5), 1u, 1u,
                                      metal_hi);
    }
}

void den_ui_turntable_draw(den_ui_frame *frame, const den_ui_now_playing *np)
{
    if (frame->fb->pixels == NULL || frame->fb->flushing)
        return;

    unsigned angle = den_ui_turntable_step(frame->motion.rotation +
                                           ((uint32_t)np->vinyl_phase << 19));
    int32_t cos_a = sine[(angle + 32u) & 127u];
    int32_t sin_a = sine[angle];

    draw_plinth(frame);
    draw_sheen(frame, cos_a, sin_a);
    draw_label(frame, np, cos_a, sin_a);
    draw_controls(frame, np, angle);
    draw_arm(frame, np);
}
