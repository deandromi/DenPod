/* test_art.c — the scanline artwork blitters (den_ui_art_ring/crescent).
 *
 * Each blitter replaced a per-pixel 1x1 fill loop in a screen, so this suite
 * keeps those exact loops as the oracle: the reference draws pixel by pixel
 * the way the replaced code did, and the two framebuffers must come out
 * byte-identical — pixels and dirty rows alike. It also times both sides on
 * the host so the speedup is measured, not assumed.
 *
 * The references draw through den_ui_frame_fill_clipped_rgb with the resolved
 * palette colour where the original loops called den_ui_fill with a role;
 * with the palette fixed for the draw the target pixels are the same.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "../den_test.h"

#include "den_fb.h"
#include "den_ui_art.h"
#include "den_ui_frame.h"

static den_rgb565 px_a[DEN_FB_PIXELS];
static den_rgb565 px_b[DEN_FB_PIXELS];
static den_fb fb_a;
static den_fb fb_b;
static den_ui_frame frame_a;
static den_ui_frame frame_b;
static den_ui_palette palette;

static void reset_both(void)
{
    uint32_t i;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        px_a[i] = 0xFFFFu;
        px_b[i] = 0xFFFFu;
    }
    den_fb_bind(&fb_a, px_a, NULL);
    den_fb_bind(&fb_b, px_b, NULL);
    den_ui_frame_bind(&frame_a, &fb_a);
    den_ui_frame_bind(&frame_b, &fb_b);
    (void)den_ui_frame_palette_accent(&palette, DEN_UI_ACCENT_TERRACOTTA);
    den_ui_frame_set_palette(&frame_a, &palette);
    den_ui_frame_set_palette(&frame_b, &palette);
}

static int same_framebuffers(void)
{
    uint32_t i;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        if (px_a[i] != px_b[i])
        {
            return 0;
        }
    }
    for (i = 0u; i < DEN_FB_DIRTY_WORDS; i++)
    {
        if (fb_a.dirty[i] != fb_b.dirty[i])
        {
            return 0;
        }
    }
    return 1;
}

/* --- the replaced loops, verbatim as the oracle -------------------------- */

/* den_ui_sync.c's click-wheel ring: 18 <= d2 <= 119 about (224, 97). */
static void ref_sync_wheel_ring(den_ui_frame *frame, den_rgb565 colour)
{
    int dy;
    int dx;

    for (dy = -11; dy <= 11; dy++)
    {
        for (dx = -11; dx <= 11; dx++)
        {
            int d = dx * dx + dy * dy;
            if (d >= 18 && d <= 119)
            {
                den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(224 + dx),
                                               (uint16_t)(97 + dy), 1u, 1u,
                                               colour);
            }
        }
    }
}

/* den_ui_sync.c's knocked-out art centre: d2 > 2 && d2 <= 36 && d2 < half^2. */
static void ref_sync_art_hole(den_ui_frame *frame, int x, int y, int half,
                              den_rgb565 colour)
{
    int dy;
    int dx;

    for (dy = -6; dy <= 6; dy++)
    {
        for (dx = -6; dx <= 6; dx++)
        {
            int d = dx * dx + dy * dy;
            if (d > 2 && d <= 36 && d < half * half)
            {
                den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + dx),
                                               (uint16_t)(y + dy), 1u, 1u,
                                               colour);
            }
        }
    }
}

/* den_ui_artists.c's vinyl ring: 289 <= d2 <= 340 about (x+34, y+30). */
static void ref_artists_ring(den_ui_frame *frame, int32_t x, int32_t y,
                             den_rgb565 colour)
{
    int32_t dy;
    int32_t dx;

    for (dy = -18; dy <= 18; dy++)
    {
        for (dx = -18; dx <= 18; dx++)
        {
            int32_t d2 = dx * dx + dy * dy;
            if (d2 >= 289 && d2 <= 340)
            {
                den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 34 + dx),
                                               (uint16_t)(y + 30 + dy), 1u, 1u,
                                               colour);
            }
        }
    }
}

/* den_ui_root.c's crescent moon, for one sleep-preview visibility. */
static void ref_moon(den_ui_frame *frame, int visible, den_rgb565 colour)
{
    int j;
    int i;

    for (j = -7; j <= 7; ++j)
    {
        for (i = -7; i <= 7; ++i)
        {
            if (i * i + j * j <= 49 && (i - 4) * (i - 4) + (j + 3) * (j + 3) > 36 &&
                j < visible - 8)
            {
                den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(294 + i),
                                               (uint16_t)(48 + j), 1u, 1u,
                                               colour);
            }
        }
    }
}

/* Generic annulus oracle: lo2 < d2 <= hi2 over a generous bound. */
static void ref_annulus(den_ui_frame *frame, int32_t cx, int32_t cy,
                        int32_t lo2, int32_t hi2, den_rgb565 colour)
{
    int32_t bound = 0;
    int32_t dy;
    int32_t dx;

    while ((bound + 1) * (bound + 1) <= hi2)
    {
        ++bound;
    }
    ++bound;
    for (dy = -bound; dy <= bound; ++dy)
    {
        for (dx = -bound; dx <= bound; ++dx)
        {
            int32_t d2 = dx * dx + dy * dy;
            if (d2 > lo2 && d2 <= hi2)
            {
                den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(cx + dx),
                                               (uint16_t)(cy + dy), 1u, 1u,
                                               colour);
            }
        }
    }
}

/* Generic crescent oracle: d2 <= r2, offset d2 > or2, row dy < row_end. */
static void ref_crescent(den_ui_frame *frame, int32_t cx, int32_t cy,
                         int32_t r2, int32_t ox, int32_t oy, int32_t or2,
                         int32_t row_end, den_rgb565 colour)
{
    int32_t bound = 0;
    int32_t dy;
    int32_t dx;

    while ((bound + 1) * (bound + 1) <= r2)
    {
        ++bound;
    }
    ++bound;
    for (dy = -bound; dy <= bound; ++dy)
    {
        if (dy >= row_end)
        {
            continue;
        }
        for (dx = -bound; dx <= bound; ++dx)
        {
            int32_t d2 = dx * dx + dy * dy;
            int32_t ox2 = dx - ox;
            int32_t oy2 = dy - oy;
            if (d2 <= r2 && ox2 * ox2 + oy2 * oy2 > or2)
            {
                den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(cx + dx),
                                               (uint16_t)(cy + dy), 1u, 1u,
                                               colour);
            }
        }
    }
}

/* --- equality cases ------------------------------------------------------- */

static int test_ring_matches_sync_wheel_loop(void)
{
    reset_both();
    ref_sync_wheel_ring(&frame_a, palette.rgb[DEN_UI_INK]);
    den_ui_art_ring(&frame_b, 224, 97, 119, 17, palette.rgb[DEN_UI_INK]);
    CHECK(same_framebuffers());
    return 0;
}

static int test_ring_matches_artists_loop(void)
{
    reset_both();
    ref_artists_ring(&frame_a, 40, 60, palette.rgb[DEN_UI_HAIRLINE_ROLE]);
    den_ui_art_ring(&frame_b, 40 + 34, 60 + 30, 340, 288,
                    palette.rgb[DEN_UI_HAIRLINE_ROLE]);
    CHECK(same_framebuffers());
    return 0;
}

static int test_ring_matches_sync_hole_loop(void)
{
    int half;

    for (half = 1; half <= 11; ++half)
    {
        int32_t r2 = half * half - 1;

        reset_both();
        ref_sync_art_hole(&frame_a, 160, 90, half, palette.rgb[DEN_UI_GROUND]);
        if (r2 > 36)
        {
            r2 = 36;
        }
        if (r2 > 2)
        {
            den_ui_art_ring(&frame_b, 160, 90, r2, 2,
                            palette.rgb[DEN_UI_GROUND]);
        }
        CHECK(same_framebuffers());
    }
    return 0;
}

static int test_crescent_matches_moon_loop(void)
{
    int visible;

    for (visible = 1; visible <= 16; ++visible)
    {
        reset_both();
        ref_moon(&frame_a, visible, palette.rgb[DEN_UI_ACCENT]);
        den_ui_art_crescent(&frame_b, 294, 48, 49, 4, -3, 36, visible - 8,
                            palette.rgb[DEN_UI_ACCENT]);
        CHECK(same_framebuffers());
    }
    return 0;
}

static int test_ring_edge_cases_match_oracle(void)
{
    static const struct
    {
        int32_t cx, cy, lo2, hi2;
    } cases[] = {
        { 160, 120, -1, 0 },     /* a single pixel */
        { 160, 120, -1, 25 },    /* a filled disc (inner2 < 0) */
        { 160, 120, 100, 100 },  /* empty: inner2 >= outer2 */
        { 160, 120, 1, 2 },      /* four pixels at d2 = 2 */
        { 160, 120, 0, 1 },      /* the plus-shaped d2 = 1 ring */
        { 160, 120, 288, 340 },  /* the artists ring at another centre */
        { 60, 50, 17, 119 }      /* the sync ring at another centre */
    };
    uint32_t i;

    for (i = 0u; i < sizeof cases / sizeof cases[0]; ++i)
    {
        reset_both();
        ref_annulus(&frame_a, cases[i].cx, cases[i].cy, cases[i].lo2,
                    cases[i].hi2, palette.rgb[DEN_UI_INK]);
        den_ui_art_ring(&frame_b, cases[i].cx, cases[i].cy, cases[i].hi2,
                        cases[i].lo2, palette.rgb[DEN_UI_INK]);
        CHECK(same_framebuffers());
    }
    return 0;
}

static int test_ring_respects_the_viewport_clip(void)
{
    reset_both();
    den_ui_frame_set_clip(&frame_a, 100u, 80u, 40u, 30u);
    den_ui_frame_set_clip(&frame_b, 100u, 80u, 40u, 30u);
    ref_annulus(&frame_a, 120, 95, 17, 119, palette.rgb[DEN_UI_INK]);
    den_ui_art_ring(&frame_b, 120, 95, 119, 17, palette.rgb[DEN_UI_INK]);
    CHECK(same_framebuffers());

    /* A clip that removes the shape entirely marks nothing on either side. */
    reset_both();
    den_ui_frame_set_clip(&frame_a, 0u, 0u, 10u, 10u);
    den_ui_frame_set_clip(&frame_b, 0u, 0u, 10u, 10u);
    ref_annulus(&frame_a, 120, 95, 17, 119, palette.rgb[DEN_UI_INK]);
    den_ui_art_ring(&frame_b, 120, 95, 119, 17, palette.rgb[DEN_UI_INK]);
    CHECK(same_framebuffers());
    return 0;
}

static int test_crescent_edge_cases_match_oracle(void)
{
    static const struct
    {
        int32_t cx, cy, r2, ox, oy, or2, row_end;
    } cases[] = {
        { 160, 120, 25, 0, 0, 400, 1000 },  /* offset disc covers all: empty */
        { 160, 120, 49, 4, -3, 36, 0 },     /* row_end cuts the disc in half */
        { 160, 120, 49, 4, -3, 36, -100 },  /* row_end above the disc: empty */
        { 160, 120, 25, 0, 0, -1, 1000 },   /* or2 < 0: nothing excluded */
        { 160, 120, 25, 30, 0, 36, 1000 },  /* offset disc misses entirely */
        { 294, 48, 49, 4, -3, 36, 8 }       /* the moon at full visibility */
    };
    uint32_t i;

    for (i = 0u; i < sizeof cases / sizeof cases[0]; ++i)
    {
        reset_both();
        ref_crescent(&frame_a, cases[i].cx, cases[i].cy, cases[i].r2,
                     cases[i].ox, cases[i].oy, cases[i].or2, cases[i].row_end,
                     palette.rgb[DEN_UI_ACCENT]);
        den_ui_art_crescent(&frame_b, cases[i].cx, cases[i].cy, cases[i].r2,
                            cases[i].ox, cases[i].oy, cases[i].or2,
                            cases[i].row_end, palette.rgb[DEN_UI_ACCENT]);
        CHECK(same_framebuffers());
    }
    return 0;
}

/* --- measured speedup ------------------------------------------------------ */

static int64_t now_ns(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
    {
        return 0;
    }
    return ((int64_t)ts.tv_sec * 1000000000) + (int64_t)ts.tv_nsec;
}

static int test_blitters_are_measurably_faster(void)
{
    enum { ITERS = 4000 };
    int64_t t0;
    int64_t t1;
    int64_t ref_ns;
    int64_t fast_ns;
    int i;

    reset_both();
    t0 = now_ns();
    for (i = 0; i < ITERS; ++i)
    {
        ref_sync_wheel_ring(&frame_a, palette.rgb[DEN_UI_INK]);
    }
    t1 = now_ns();
    ref_ns = t1 - t0;
    t0 = now_ns();
    for (i = 0; i < ITERS; ++i)
    {
        den_ui_art_ring(&frame_b, 224, 97, 119, 17, palette.rgb[DEN_UI_INK]);
    }
    t1 = now_ns();
    fast_ns = t1 - t0;
    printf("  ring 224,97 r2=119: per-pixel %lld ns vs scanline %lld ns "
           "over %d draws (%lld.%lldx)\n",
           (long long)ref_ns, (long long)fast_ns, ITERS,
           (long long)((ref_ns * 10u) / (fast_ns > 0 ? fast_ns : 1) / 10u),
           (long long)((ref_ns * 10u) / (fast_ns > 0 ? fast_ns : 1) % 10u));
    CHECK(fast_ns < ref_ns);

    reset_both();
    t0 = now_ns();
    for (i = 0; i < ITERS; ++i)
    {
        ref_moon(&frame_a, 16, palette.rgb[DEN_UI_ACCENT]);
    }
    t1 = now_ns();
    ref_ns = t1 - t0;
    t0 = now_ns();
    for (i = 0; i < ITERS; ++i)
    {
        den_ui_art_crescent(&frame_b, 294, 48, 49, 4, -3, 36, 8,
                            palette.rgb[DEN_UI_ACCENT]);
    }
    t1 = now_ns();
    fast_ns = t1 - t0;
    printf("  crescent moon: per-pixel %lld ns vs scanline %lld ns "
           "over %d draws (%lld.%lldx)\n",
           (long long)ref_ns, (long long)fast_ns, ITERS,
           (long long)((ref_ns * 10u) / (fast_ns > 0 ? fast_ns : 1) / 10u),
           (long long)((ref_ns * 10u) / (fast_ns > 0 ? fast_ns : 1) % 10u));
    CHECK(fast_ns < ref_ns);
    return 0;
}

static const struct den_test_case cases[] = {
    { "ring matches the sync click-wheel loop", test_ring_matches_sync_wheel_loop },
    { "ring matches the artists vinyl loop", test_ring_matches_artists_loop },
    { "ring matches the sync art-hole loop for every half",
      test_ring_matches_sync_hole_loop },
    { "crescent matches the moon loop for every visibility",
      test_crescent_matches_moon_loop },
    { "ring edge cases match the oracle", test_ring_edge_cases_match_oracle },
    { "ring respects the viewport clip", test_ring_respects_the_viewport_clip },
    { "crescent edge cases match the oracle",
      test_crescent_edge_cases_match_oracle },
    { "blitters are measurably faster", test_blitters_are_measurably_faster }
};

int main(void)
{
    return den_test_run("art", cases, sizeof(cases) / sizeof(cases[0]));
}
