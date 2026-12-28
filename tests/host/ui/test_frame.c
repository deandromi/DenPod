/* test_frame.c — the surface, the clip, and §5.4's arithmetic.
 *
 * The panel is not here and neither is the wheel. What is proved is the part a
 * screen depends on before it can draw anything: that a rectangle leaving the
 * viewport writes only what survives, that a fill marks only the rows it wrote
 * (§12.16), and that the row and grid arithmetic is exact at the edges where a
 * scroll cue is made.
 */
#include "../den_test.h"

#include "den_fb.h"
#include "den_ui_frame.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;

static uint16_t pixel(uint16_t x, uint16_t y)
{
    return pixels[((uint32_t)y * DEN_FB_W) + (uint32_t)x];
}

/* The suite may divide: it is a Mac program, and nothing here becomes an object
 * in an image. The device modules may not (§1.2), which is why the conversion in
 * den_ui_frame.c is a table and this one is arithmetic. */
static uint16_t rgb565(unsigned r, unsigned g, unsigned b)
{
    unsigned r5 = ((r * 31u) + 127u) / 255u;
    unsigned g6 = ((g * 63u) + 127u) / 255u;
    unsigned b5 = ((b * 31u) + 127u) / 255u;

    return (uint16_t)((r5 << 11) | (g6 << 5) | b5);
}

/* A fresh bind clears the dirty bits and the counters, so a case can ask about
 * one fill without the previous case's rows in the answer. */
static void reset(void)
{
    uint32_t i;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        pixels[i] = 0xFFFFu;
    }
    den_fb_bind(&fb, pixels, NULL);
    den_ui_frame_bind(&frame, &fb);
}

static int test_tokens(void)
{
    CHECK_EQ(DEN_UI_GRID, 4);
    CHECK_EQ(DEN_UI_MARGIN, 12);
    CHECK_EQ(DEN_UI_COLUMN, 296);
    CHECK_EQ(DEN_UI_COLUMN + (2u * DEN_UI_MARGIN), 320);
    CHECK_EQ(DEN_UI_ROW, 26);
    CHECK_EQ(DEN_UI_ROWS, 8);
    CHECK_EQ(DEN_UI_BLOCK_H, 208);
    CHECK(DEN_UI_BLOCK_H + 32u <= 240u);
    return 0;
}

static int test_palette_matches_section_5_6(void)
{
    den_ui_palette palette;

    den_ui_frame_palette(&palette);
    CHECK_EQ(palette.rgb[DEN_UI_GROUND], rgb565(0xFFu, 0xFFu, 0xFFu));
    CHECK_EQ(palette.rgb[DEN_UI_INK], rgb565(0x14u, 0x12u, 0x0Eu));
    CHECK_EQ(palette.rgb[DEN_UI_MUTED], rgb565(0x6Eu, 0x65u, 0x59u));
    CHECK_EQ(palette.rgb[DEN_UI_HAIRLINE_ROLE], rgb565(0xDAu, 0xD2u, 0xC2u));
    CHECK_EQ(palette.rgb[DEN_UI_ACCENT], rgb565(0xB4u, 0x55u, 0x2Au));
    return 0;
}

/* §5.6 keeps every accent already drawn, and the setting will store an index.
 * The five values are the document's, so the test pins the five rather than
 * counting them: a table that lost one is still full of distinct colours. */
static int test_accent_set_is_the_five_in_the_document(void)
{
    den_ui_palette palette;
    den_ui_palette base;

    CHECK_EQ(den_ui_frame_palette_accent(&palette, DEN_UI_ACCENT_TERRACOTTA),
             DEN_OK);
    CHECK_EQ(palette.rgb[DEN_UI_ACCENT], rgb565(0xB4u, 0x55u, 0x2Au));
    CHECK_EQ(palette.rgb[DEN_UI_GROUND], rgb565(0xFFu, 0xFFu, 0xFFu));

    CHECK_EQ(den_ui_frame_palette_accent(&palette, DEN_UI_ACCENT_BLUE), DEN_OK);
    CHECK_EQ(palette.rgb[DEN_UI_ACCENT], rgb565(0x2Eu, 0x6Fu, 0xC6u));

    CHECK_EQ(den_ui_frame_palette_accent(&palette, DEN_UI_ACCENT_GREEN), DEN_OK);
    CHECK_EQ(palette.rgb[DEN_UI_ACCENT], rgb565(0x3Eu, 0x8Eu, 0x4Eu));

    CHECK_EQ(den_ui_frame_palette_accent(&palette, DEN_UI_ACCENT_RED), DEN_OK);
    CHECK_EQ(palette.rgb[DEN_UI_ACCENT], rgb565(0xC6u, 0x3Au, 0x2Eu));

    CHECK_EQ(den_ui_frame_palette_accent(&palette, DEN_UI_ACCENT_INDIGO),
             DEN_OK);
    CHECK_EQ(palette.rgb[DEN_UI_ACCENT], rgb565(0x4Au, 0x41u, 0xFFu));

    den_ui_frame_palette(&base);
    CHECK_EQ(palette.rgb[DEN_UI_GROUND], base.rgb[DEN_UI_GROUND]);
    CHECK_EQ(palette.rgb[DEN_UI_INK], base.rgb[DEN_UI_INK]);
    return 0;
}

static int test_accent_refuses_what_it_cannot_name(void)
{
    den_ui_palette palette;
    den_ui_palette before;

    den_ui_frame_palette(&before);
    CHECK_EQ(den_ui_frame_palette_accent(NULL, DEN_UI_ACCENT_BLUE),
             DEN_ERR_ARGUMENT);

    den_ui_frame_palette(&palette);
    CHECK_EQ(den_ui_frame_palette_accent(&palette, DEN_UI_ACCENT_COUNT),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(palette.rgb[DEN_UI_ACCENT], before.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(palette.rgb[DEN_UI_GROUND], before.rgb[DEN_UI_GROUND]);
    return 0;
}

static int test_bind_starts_whole_and_grounded(void)
{
    reset();
    CHECK(frame.fb == &fb);
    CHECK_EQ(frame.clip.x, 0);
    CHECK_EQ(frame.clip.y, 0);
    CHECK_EQ(frame.clip.w, 320);
    CHECK_EQ(frame.clip.h, 240);
    CHECK_EQ(frame.fills, 0);
    CHECK_EQ(frame.refused, 0);
    return 0;
}

static int test_clear_fills_the_viewport_only(void)
{
    den_ui_palette palette;

    reset();
    den_ui_frame_palette(&palette);
    den_ui_frame_set_clip(&frame, 12, 8, 296, 100);
    CHECK_EQ(den_ui_frame_clear(&frame, DEN_UI_GROUND), DEN_OK);

    CHECK_EQ(pixel(12, 8), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel(307, 107), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel(11, 8), 0xFFFFu);
    CHECK_EQ(pixel(308, 8), 0xFFFFu);
    CHECK_EQ(pixel(12, 108), 0xFFFFu);
    CHECK_EQ(frame.fills, 1);
    return 0;
}

static int test_fill_clips_at_the_edge(void)
{
    den_ui_palette palette;
    den_ui_rect rect;

    reset();
    den_ui_frame_palette(&palette);
    rect.x = 300;
    rect.y = 10;
    rect.w = 40;
    rect.h = 10;
    CHECK_EQ(den_ui_fill(&frame, rect, DEN_UI_INK), DEN_OK);

    CHECK_EQ(pixel(300, 10), palette.rgb[DEN_UI_INK]);
    CHECK_EQ(pixel(319, 19), palette.rgb[DEN_UI_INK]);
    CHECK_EQ(pixel(299, 10), 0xFFFFu);
    CHECK_EQ(pixel(319, 20), 0xFFFFu);
    CHECK_EQ(frame.clipped, 1);
    CHECK_EQ(frame.refused, 0);
    return 0;
}

static int test_fill_outside_the_panel_draws_nothing(void)
{
    den_ui_rect rect;

    reset();
    rect.x = 400;
    rect.y = 10;
    rect.w = 10;
    rect.h = 10;
    CHECK_EQ(den_ui_fill(&frame, rect, DEN_UI_INK), DEN_OK);
    CHECK_EQ(frame.refused, 1);
    CHECK_EQ(frame.fills, 0);
    CHECK_EQ(pixel(0, 0), 0xFFFFu);
    return 0;
}

static int test_fill_refuses_the_impossible(void)
{
    den_ui_rect rect;
    den_ui_frame unbound;

    reset();
    rect.x = 12;
    rect.y = 12;
    rect.w = 0;
    rect.h = 26;
    CHECK_EQ(den_ui_fill(&frame, rect, DEN_UI_INK), DEN_ERR_ARGUMENT);

    rect.w = 26;
    CHECK_EQ(den_ui_fill(&frame, rect, DEN_UI_ROLE_COUNT), DEN_ERR_ARGUMENT);

    den_ui_frame_bind(&unbound, NULL);
    CHECK_EQ(den_ui_fill(&unbound, rect, DEN_UI_INK), DEN_ERR_STATE);
    return 0;
}

static int test_hairline_is_one_pixel(void)
{
    den_ui_palette palette;

    reset();
    den_ui_frame_palette(&palette);
    CHECK_EQ(den_ui_hairline(&frame, 12, 50, 296), DEN_OK);

    CHECK_EQ(pixel(12, 50), palette.rgb[DEN_UI_HAIRLINE_ROLE]);
    CHECK_EQ(pixel(307, 50), palette.rgb[DEN_UI_HAIRLINE_ROLE]);
    CHECK_EQ(pixel(12, 49), 0xFFFFu);
    CHECK_EQ(pixel(12, 51), 0xFFFFu);
    CHECK_EQ(pixel(11, 50), 0xFFFFu);
    CHECK_EQ(pixel(308, 50), 0xFFFFu);
    return 0;
}

static int test_grid_snaps_both_ways(void)
{
    CHECK_EQ(den_ui_grid_down(0), 0);
    CHECK_EQ(den_ui_grid_down(3), 0);
    CHECK_EQ(den_ui_grid_down(4), 4);
    CHECK_EQ(den_ui_grid_down(7), 4);
    CHECK_EQ(den_ui_grid_up(0), 0);
    CHECK_EQ(den_ui_grid_up(1), 4);
    CHECK_EQ(den_ui_grid_up(4), 4);
    CHECK_EQ(den_ui_grid_up(5), 8);
    CHECK_EQ(den_ui_grid_up(241), 244);
    return 0;
}

static int test_rows_fit_counts_without_dividing(void)
{
    CHECK_EQ(den_ui_rows_fit(12, 240), 8);
    CHECK_EQ(den_ui_rows_fit(0, 240), 9);
    CHECK_EQ(den_ui_rows_fit(12, 38), 1);
    CHECK_EQ(den_ui_rows_fit(12, 37), 0);
    CHECK_EQ(den_ui_rows_fit(40, 12), 0);
    return 0;
}

static int test_row_visible_is_the_scroll_cue(void)
{
    CHECK_EQ(den_ui_row_top(12, 0), 12);
    CHECK_EQ(den_ui_row_top(12, 1), 38);
    CHECK_EQ(den_ui_row_top(12, 8), 220);

    CHECK_EQ(den_ui_row_visible(12, 0, 0, 240), 26);
    CHECK_EQ(den_ui_row_visible(12, 8, 0, 240), 20);
    CHECK_EQ(den_ui_row_visible(12, 9, 0, 240), 0);
    CHECK_EQ(den_ui_row_visible(12, 1, 40, 240), 24);
    CHECK_EQ(den_ui_row_visible(12, 0, 40, 240), 0);
    return 0;
}

static int test_row_top_saturates_at_boundaries(void)
{
    /* 2520 rows end at 65520; the next row crosses the uint16_t edge. */
    CHECK_EQ(den_ui_row_top(0u, 2520u), 65520u);
    CHECK_EQ(den_ui_row_top(0u, 2521u), UINT16_MAX);
    CHECK_EQ(den_ui_row_top(UINT16_MAX, 1u), UINT16_MAX);

    /* This index wraps the old 32-bit product to four, which used to look
     * like a visible row near the top of the panel. */
    CHECK_EQ(den_ui_row_top(0u, 165191050u), UINT16_MAX);
    CHECK_EQ(den_ui_row_visible(0u, 165191050u, 0u, DEN_FB_H), 0u);
    CHECK_EQ(den_ui_row_top(0u, UINT32_MAX), UINT16_MAX);
    CHECK_EQ(den_ui_row_visible(0u, UINT32_MAX, 0u, DEN_FB_H), 0u);

    /* The clip edges remain exact when the row itself crosses uint16_t. */
    CHECK_EQ(den_ui_row_visible(0u, 2520u, 0u, UINT16_MAX), 15u);
    CHECK_EQ(den_ui_row_visible(UINT16_MAX, 0u, 0u, UINT16_MAX), 0u);
    return 0;
}

/* §12.16: a highlight moving one row does not redraw a screen. The frame's job
 * is to not defeat that, and the count is the evidence. */
static int test_fill_marks_only_the_rows_it_wrote(void)
{
    den_ui_rect block;

    reset();
    block.x = 12;
    block.y = 12;
    block.w = 296;
    block.h = 208;
    CHECK_EQ(den_ui_fill(&frame, block, DEN_UI_GROUND), DEN_OK);
    CHECK_EQ(den_fb_dirty_rows(&fb), 208);
    return 0;
}

static int test_blit_writes_span_and_marks_once(void)
{
    static const den_rgb565 src[12] = { 0x1100u, 0x1101u, 0x1102u, 0x1103u,
                                        0x1104u, 0x1105u, 0x1106u, 0x1107u,
                                        0x1108u, 0x1109u, 0x110Au, 0x110Bu };

    reset();
    den_ui_frame_blit_clipped_rgb565(&frame, 10, 20, 4u, 3u, src, 4u);

    CHECK_EQ(pixel(10, 20), src[0]);
    CHECK_EQ(pixel(13, 22), src[11]);
    CHECK_EQ(pixel(9, 20), 0xFFFFu);
    CHECK_EQ(pixel(10, 23), 0xFFFFu);
    CHECK_EQ(den_fb_dirty_rows(&fb), 3u);
    return 0;
}

static int test_blit_clips_to_viewport_and_panel(void)
{
    static const den_rgb565 src[16] = { 0x2000u, 0x2001u, 0x2002u, 0x2003u,
                                        0x2004u, 0x2005u, 0x2006u, 0x2007u,
                                        0x2008u, 0x2009u, 0x200Au, 0x200Bu,
                                        0x200Cu, 0x200Du, 0x200Eu, 0x200Fu };

    /* The frame viewport cuts the left and top of the image. */
    reset();
    den_ui_frame_set_clip(&frame, 12, 12, 4, 4);
    den_ui_frame_blit_clipped_rgb565(&frame, 10, 10, 4u, 4u, src, 4u);
    CHECK_EQ(pixel(12, 12), src[10]);
    CHECK_EQ(pixel(13, 13), src[15]);
    CHECK_EQ(pixel(11, 12), 0xFFFFu);
    CHECK_EQ(pixel(12, 11), 0xFFFFu);
    CHECK_EQ(den_fb_dirty_rows(&fb), 2u);

    /* Off the panel's left and bottom edges: rows 0-1, columns 2-3 only. */
    reset();
    den_ui_frame_blit_clipped_rgb565(&frame, -2, 238, 4u, 4u, src, 4u);
    CHECK_EQ(pixel(0, 238), src[2]);
    CHECK_EQ(pixel(1, 239), src[7]);
    CHECK_EQ(pixel(2, 238), 0xFFFFu);
    CHECK_EQ(den_fb_dirty_rows(&fb), 2u);

    /* The explicit-clip form takes its clip from the caller, not a frame. */
    reset();
    den_ui_frame_blit_rgb565(&fb, 10, 10, 4u, 4u, src, 4u, 11, 12, 2u, 2u);
    CHECK_EQ(pixel(11, 12), src[9]);
    CHECK_EQ(pixel(12, 13), src[14]);
    CHECK_EQ(pixel(10, 12), 0xFFFFu);
    CHECK_EQ(pixel(11, 11), 0xFFFFu);
    CHECK_EQ(den_fb_dirty_rows(&fb), 2u);

    /* Wholly outside the panel draws nothing and marks nothing. */
    reset();
    den_ui_frame_blit_clipped_rgb565(&frame, 400, 0, 4u, 4u, src, 4u);
    CHECK_EQ(pixel(0, 0), 0xFFFFu);
    CHECK_EQ(den_fb_dirty_rows(&fb), 0u);
    return 0;
}

static int test_blit_honours_stride(void)
{
    static const den_rgb565 src[12] = { 0x3000u, 0x3001u, 0x3002u, 0x30FFu,
                                        0x30FFu, 0x30FFu, 0x3010u, 0x3011u,
                                        0x3012u, 0x30FFu, 0x30FFu, 0x30FFu };

    reset();
    den_ui_frame_blit_clipped_rgb565(&frame, 20, 30, 3u, 2u, src, 6u);

    CHECK_EQ(pixel(20, 30), src[0]);
    CHECK_EQ(pixel(22, 30), src[2]);
    CHECK_EQ(pixel(20, 31), src[6]);
    CHECK_EQ(pixel(22, 31), src[8]);
    CHECK_EQ(pixel(23, 30), 0xFFFFu);
    return 0;
}

static int test_focus_outline(void)
{
    reset();
    frame.motion.focus_active=1u;
    den_ui_tile_outline(&frame,12,40,68);
    CHECK_EQ(pixel(10,38),frame.palette->rgb[DEN_UI_ACCENT]);
    CHECK(pixel(46,38)!=frame.palette->rgb[DEN_UI_ACCENT]);
    frame.motion.focus_progress=256u;
    den_ui_tile_outline(&frame,12,40,68);
    CHECK_EQ(pixel(46,38),frame.palette->rgb[DEN_UI_ACCENT]);
    CHECK(pixel(46,40)!=frame.palette->rgb[DEN_UI_ACCENT]);
    return 0;
}

static int test_motion_fade(void)
{
    reset();
    den_ui_rect r={10,10,20,20};
    (void)den_ui_fill(&frame,r,DEN_UI_ACCENT);
    uint16_t color=pixel(10,10);
    den_ui_frame_set_clip(&frame,12,12,4,4);
    den_ui_fade(&frame,r,256);
    CHECK_EQ(pixel(12,12),color);
    den_ui_fade(&frame,r,128);
    CHECK(pixel(12,12)!=color);
    CHECK(pixel(12,12)!=0xffffu);
    CHECK_EQ(pixel(11,12),color);
    CHECK_EQ(pixel(16,12),color);
    den_ui_fade(&frame,r,0);
    CHECK_EQ(pixel(12,12),0xffffu);
    return 0;
}

/* The fade's endpoints are exact and its middle is ordered-dithered:
 * opacity 0 lands every pixel exactly on the ground, opacity 255 leaves the
 * frame untouched, and in between each channel moves monotonically from the
 * ground toward the pixel while the 4x4 Bayer threshold spreads the
 * quantisation spatially instead of banding. */
static int test_fade_bayer_endpoints_monotonic_and_dithered(void)
{
    static const den_rgb565 colours[] = {
        0x0000u, 0xF800u, 0x07E0u, 0x001Fu, 0x1082u, 0xB2A5u, 0x7BEFu
    };
    den_ui_rect one = { 100u, 100u, 1u, 1u };
    unsigned ground = frame.palette->rgb[DEN_UI_GROUND];
    uint32_t ci;
    unsigned opacity;

    reset();
    for (ci = 0u; ci < sizeof colours / sizeof colours[0]; ++ci)
    {
        const den_rgb565 p = colours[ci];
        const unsigned pr = ((unsigned)p >> 11) & 31u;
        const unsigned pg = ((unsigned)p >> 5) & 63u;
        const unsigned pb = (unsigned)p & 31u;
        const unsigned gr = (ground >> 11) & 31u;
        const unsigned gg = (ground >> 5) & 63u;
        const unsigned gb = ground & 31u;
        int pr_prev = -1;
        int pg_prev = -1;
        int pb_prev = -1;

        for (opacity = 0u; opacity <= 255u; ++opacity)
        {
            int r;
            int g;
            int b;

            den_ui_frame_fill_clipped_rgb(&frame, 100u, 100u, 1u, 1u, p);
            den_ui_fade(&frame, one, opacity);
            r = (int)(((unsigned)pixel(100u, 100u) >> 11) & 31u);
            g = (int)(((unsigned)pixel(100u, 100u) >> 5) & 63u);
            b = (int)((unsigned)pixel(100u, 100u) & 31u);

            if (opacity == 0u)
            {
                /* Endpoint: exactly the ground, every channel. */
                CHECK_EQ(pixel(100u, 100u), ground);
            }
            if (opacity == 255u)
            {
                /* Endpoint: untouched. */
                CHECK_EQ(pixel(100u, 100u), p);
            }
            if (pr_prev >= 0)
            {
                /* Monotonic per channel toward the pixel as opacity grows. */
                CHECK((pr >= gr) ? (r >= pr_prev) : (r <= pr_prev));
                CHECK((pg >= gg) ? (g >= pg_prev) : (g <= pg_prev));
                CHECK((pb >= gb) ? (b >= pb_prev) : (b <= pb_prev));
            }
            pr_prev = r;
            pg_prev = g;
            pb_prev = b;
        }
    }

    /* Ordered dither: a 4x4 block of black faded at weight 32 (opacity 126)
     * has V = 992 per red/blue channel, 992 mod 64 = 32, so thresholds below
     * 32 round down and thresholds of 32 or more round up. The old fixed
     * half-LSB bias gave one value across the cell; Bayer gives two. */
    {
        den_ui_rect block = { 20u, 20u, 4u, 4u };
        unsigned seen[32];
        unsigned count = 0u;
        unsigned x;
        unsigned y;

        reset();
        den_ui_frame_fill_clipped_rgb(&frame, 20u, 20u, 4u, 4u, 0x0000u);
        den_ui_fade(&frame, block, 126u);
        for (y = 20u; y < 24u; ++y)
        {
            for (x = 20u; x < 24u; ++x)
            {
                const unsigned r = ((unsigned)pixel((uint16_t)x, (uint16_t)y) >> 11) & 31u;
                unsigned k;

                CHECK(r != 0u);
                CHECK(r != 31u);
                for (k = 0u; k < count; ++k)
                {
                    if (seen[k] == r)
                    {
                        break;
                    }
                }
                if (k == count)
                {
                    seen[count++] = r;
                }
            }
        }
        CHECK(count >= 2u);
    }
    return 0;
}

/* The active wheel-scroll glide travels a full row and settles to exactly
 * zero at rest, in both directions. */
static int test_row_offset_glides_a_full_row_and_settles(void)
{
    den_ui_motion m = {0};
    int prev;
    unsigned p;

    CHECK_EQ(den_ui_row_offset(&m), 0);
    m.scroll = 1;
    m.progress = 256u;
    CHECK_EQ(den_ui_row_offset(&m), 0);
    m.progress = 0u;
    CHECK_EQ(den_ui_row_offset(&m), (int)DEN_UI_ROW);

    prev = den_ui_row_offset(&m);
    for (p = 1u; p <= 256u; ++p)
    {
        const int cur = (m.progress = (uint16_t)p, den_ui_row_offset(&m));
        CHECK(cur <= prev);
        CHECK(cur >= 0);
        prev = cur;
    }
    CHECK_EQ(prev, 0);

    m.scroll = -1;
    m.progress = 0u;
    CHECK_EQ(den_ui_row_offset(&m), -(int)DEN_UI_ROW);
    prev = den_ui_row_offset(&m);
    for (p = 1u; p <= 256u; ++p)
    {
        const int cur = (m.progress = (uint16_t)p, den_ui_row_offset(&m));
        CHECK(cur >= prev);
        CHECK(cur <= 0);
        prev = cur;
    }
    CHECK_EQ(prev, 0);

    m.scroll = 0;
    m.progress = 0u;
    CHECK_EQ(den_ui_row_offset(&m), 0);
    return 0;
}

static const struct den_test_case cases[] = {
    {"focus corners meet without covering the artwork",test_focus_outline},
    {"motion fade stays inside the dirty clip",test_motion_fade},
    {"tokens", test_tokens},
    {"palette matches section 5.6", test_palette_matches_section_5_6},
    {"accent set is the five in the document",
     test_accent_set_is_the_five_in_the_document},
    {"accent refuses what it cannot name",
     test_accent_refuses_what_it_cannot_name},
    {"bind starts whole and grounded", test_bind_starts_whole_and_grounded},
    {"clear fills the viewport only", test_clear_fills_the_viewport_only},
    {"fill clips at the edge", test_fill_clips_at_the_edge},
    {"fill outside the panel draws nothing",
     test_fill_outside_the_panel_draws_nothing},
    {"fill refuses the impossible", test_fill_refuses_the_impossible},
    {"hairline is one pixel", test_hairline_is_one_pixel},
    {"grid snaps both ways", test_grid_snaps_both_ways},
    {"rows fit counts without dividing", test_rows_fit_counts_without_dividing},
    {"row visible is the scroll cue", test_row_visible_is_the_scroll_cue},
    {"row top saturates at boundaries", test_row_top_saturates_at_boundaries},
    {"fill marks only the rows it wrote",
     test_fill_marks_only_the_rows_it_wrote},
    {"blit writes span and marks once", test_blit_writes_span_and_marks_once},
    {"blit clips to viewport and panel", test_blit_clips_to_viewport_and_panel},
    {"blit honours stride", test_blit_honours_stride},
    {"fade endpoints exact, monotonic, Bayer-dithered",
     test_fade_bayer_endpoints_monotonic_and_dithered},
    {"row offset glides a full row and settles",
     test_row_offset_glides_a_full_row_and_settles}
};

int main(void)
{
    return den_test_run("frame", cases, (int)(sizeof(cases) / sizeof(cases[0])));
}
