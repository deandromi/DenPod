/* test_type.c — the atlas contract, and the blitter that reads it.
 *
 * The atlas itself is generated (tests/host/ui/gen_atlas.py) and never
 * committed, so this suite is also the check on the generator: it is the only
 * thing that proves the emitted table means what den_ui_type.h says it means —
 * a sorted table, a bearing measured up from the baseline, and an advance that
 * lands the next glyph where the pen says.
 */
#include "../den_test.h"

#include "den_fb.h"
#include "den_ui_frame.h"
#include "den_ui_type.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;

static uint16_t pixel(uint16_t x, uint16_t y)
{
    return pixels[((uint32_t)y * DEN_FB_W) + (uint32_t)x];
}

static void reset(void)
{
    uint32_t i;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        pixels[i] = 0xFFFFu;
    }
    den_fb_bind(&fb, pixels, NULL);
    den_ui_frame_bind(&frame, &fb);
    den_ui_frame_set_clip(&frame, 0, 0, (uint16_t)DEN_FB_W, (uint16_t)DEN_FB_H);
}

/* The ink a string actually put on the panel, as a rectangle. Empty is
 * width 0, and that is an answer, not a failure. */
typedef struct ink_box
{
    int32_t x0;
    int32_t y0;
    int32_t x1;
    int32_t y1;
    uint32_t count;
} ink_box;

static ink_box ink(void)
{
    ink_box box;
    uint32_t x;
    uint32_t y;

    box.x0 = (int32_t)DEN_FB_W;
    box.y0 = (int32_t)DEN_FB_H;
    box.x1 = -1;
    box.y1 = -1;
    box.count = 0u;
    for (y = 0u; y < DEN_FB_H; y++)
    {
        for (x = 0u; x < DEN_FB_W; x++)
        {
            if (pixel((uint16_t)x, (uint16_t)y) != 0xFFFFu)
            {
                if ((int32_t)x < box.x0)
                {
                    box.x0 = (int32_t)x;
                }
                if ((int32_t)y < box.y0)
                {
                    box.y0 = (int32_t)y;
                }
                if ((int32_t)x > box.x1)
                {
                    box.x1 = (int32_t)x;
                }
                if ((int32_t)y > box.y1)
                {
                    box.y1 = (int32_t)y;
                }
                box.count++;
            }
        }
    }
    return box;
}

static int test_five_fonts(void)
{
    static const uint8_t sizes[DEN_UI_STYLE_COUNT] = {34u, 17u, 14u, 12u, 11u, 23u};
    uint32_t style;

    for (style = 0u; style < (uint32_t)DEN_UI_STYLE_COUNT; style++)
    {
        const den_ui_font *font = den_ui_type_font((den_ui_style)style);

        CHECK(font != NULL);
        CHECK_EQ(font->size, sizes[style]);
        CHECK(font->count > 90u);
        CHECK(font->glyphs != NULL);
        CHECK(font->bits != NULL);
        CHECK(font->cap > 0u);
        CHECK(font->cap < font->size);
        CHECK(font->x_height < font->cap);
        CHECK(font->line >= font->cap);
    }
    CHECK(den_ui_type_font(DEN_UI_STYLE_COUNT) == NULL);
    return 0;
}

static int test_glyphs_are_sorted_and_fit(void)
{
    uint32_t style;

    for (style = 0u; style < (uint32_t)DEN_UI_STYLE_COUNT; style++)
    {
        const den_ui_font *font = den_ui_type_font((den_ui_style)style);
        uint32_t i;

        for (i = 0u; i < (uint32_t)font->count; i++)
        {
            const den_ui_glyph *g = &font->glyphs[i];

            CHECK(g->w > 0u);
            CHECK(g->advance > 0u);
            if (i > 0u)
            {
                CHECK(font->glyphs[i - 1u].cp < g->cp);
            }
        }
    }
    return 0;
}

static int test_width_is_the_sum_of_advances(void)
{
    const den_ui_font *font = den_ui_type_font(DEN_UI_NAME);
    const char *word = "DenPod";
    uint32_t expect = 0u;
    size_t i;

    for (i = 0u; word[i] != '\0'; i++)
    {
        const uint32_t cp = (uint32_t)(uint8_t)word[i];
        uint32_t lo = 0u;
        uint32_t hi = (uint32_t)font->count;

        while (lo < hi)
        {
            const uint32_t mid = lo + ((hi - lo) >> 1);

            if ((uint32_t)font->glyphs[mid].cp == cp)
            {
                expect += (uint32_t)font->glyphs[mid].advance;
                break;
            }
            if ((uint32_t)font->glyphs[mid].cp < cp)
            {
                lo = mid + 1u;
            }
            else
            {
                hi = mid;
            }
        }
    }
    CHECK_EQ(den_ui_type_width(DEN_UI_NAME, word), expect);
    CHECK(expect > 40u);
    CHECK_EQ(den_ui_type_width(DEN_UI_NAME, ""), 0u);
    return 0;
}

static int test_draw_lands_on_the_baseline(void)
{
    const den_ui_font *font = den_ui_type_font(DEN_UI_DISPLAY);
    ink_box box;

    reset();
    CHECK_EQ(den_ui_type_draw(&frame, DEN_UI_DISPLAY, 20, 100, "H", DEN_UI_INK),
             DEN_OK);
    box = ink();
    CHECK(box.count > 20u);
    CHECK(box.y1 <= 100);
    /* A cap sits above the baseline by the font's cap height; the rasteriser's
     * rounding is allowed one pixel. */
    CHECK(box.y0 >= 100 - (int32_t)font->cap - 1);
    CHECK(box.y0 <= 100 - (int32_t)font->cap + 1);
    CHECK(box.x0 >= 20);
    return 0;
}

static int test_advance_moves_the_pen(void)
{
    const uint32_t wide = den_ui_type_width(DEN_UI_NAME, "HF");
    ink_box two;
    ink_box one;

    reset();
    (void)den_ui_type_draw(&frame, DEN_UI_NAME, 10, 60, "H", DEN_UI_INK);
    one = ink();

    reset();
    (void)den_ui_type_draw(&frame, DEN_UI_NAME, 10, 60, "HF", DEN_UI_INK);
    two = ink();

    /* The second glyph's ink starts after the first's advance, so the pair is
     * wider than either but never wider than their advances. */
    CHECK(two.x1 > one.x1);
    CHECK((uint32_t)(two.x1 - 10) <= wide);
    CHECK(wide > den_ui_type_width(DEN_UI_NAME, "H"));
    return 0;
}

static int test_draw_clips_at_the_viewport(void)
{
    ink_box box;

    reset();
    den_ui_frame_set_clip(&frame, 0, 0, 40, 60);
    CHECK_EQ(den_ui_type_draw(&frame, DEN_UI_NAME, 10, 40, "Homogenic",
                              DEN_UI_INK),
             DEN_OK);
    box = ink();
    CHECK(box.count > 0u);
    CHECK(box.x1 < 40);
    CHECK(box.y1 < 60);
    return 0;
}

static int test_fit_never_splits_a_codepoint(void)
{
    const char *word = "Björk"; /* B j ö(2 bytes) r k = six bytes */
    const uint32_t whole = den_ui_type_width(DEN_UI_NAME, word);
    const uint32_t bj = den_ui_type_width_n(DEN_UI_NAME, word, 2u);

    CHECK_EQ(den_ui_type_fit(DEN_UI_NAME, word, whole), 6u);
    /* One pixel short of the ö: the answer is the two bytes before it, never
     * the first byte of its two-byte sequence. */
    CHECK_EQ(den_ui_type_fit(DEN_UI_NAME, word, bj + 1u), 2u);
    CHECK_EQ(den_ui_type_fit(DEN_UI_NAME, word, 0u), 0u);
    CHECK_EQ(den_ui_type_fit(DEN_UI_NAME, word, whole + 10u), 6u);
    return 0;
}

static int test_a_missing_code_point_falls_back(void)
{
    ink_box box;
    ink_box plain;
    const uint32_t question = den_ui_type_width(DEN_UI_NAME, "?");

    CHECK(question > 0u);
    /* A code point the atlas does not carry (U+4E2D here) advances and
     * draws as '?', so the word around it never collapses. */
    CHECK_EQ(den_ui_type_width(DEN_UI_NAME, "\xE4\xB8\xAD"), question);
    CHECK_EQ(den_ui_type_width(DEN_UI_NAME, "A\xE4\xB8\xAD" "B"),
             den_ui_type_width(DEN_UI_NAME, "A?B"));

    reset();
    CHECK_EQ(den_ui_type_draw(&frame, DEN_UI_NAME, 10, 40, "AB", DEN_UI_INK),
             DEN_OK);
    plain = ink();

    reset();
    CHECK_EQ(den_ui_type_draw(&frame, DEN_UI_NAME, 10, 40, "A\xE4\xB8\xAD" "B",
                              DEN_UI_INK),
             DEN_OK);
    box = ink();
    CHECK(box.count > plain.count);
    CHECK(box.x1 > plain.x1);
    return 0;
}

static int test_nfd_composes_to_latin1(void)
{
    static const char *const pairs[][2] = {
        { "Beyonc\x65\xcc\x81", "Beyonc\xc3\xa9" },
        { "Cafe\xcc\x81", "Caf\xc3\xa9" },
        { "nai\xcc\x88ve", "na\xc3\xafve" },
        { "Espa" "n\xcc\x83" "a", "Espa\xc3\xb1" "a" },
        { "\x41\xcc\x8angstr\x6f\xcc\x88m", "\xc3\x85ngstr\xc3\xb6m" },
        { "\x63\xcc\xa7", "\xc3\xa7" },
        { "\x55\xcc\x88", "\xc3\x9c" }
    };
    uint32_t i;

    for (i = 0u; i < (uint32_t)(sizeof(pairs) / sizeof(pairs[0])); i++)
    {
        CHECK_EQ(den_ui_type_width(DEN_UI_NAME, pairs[i][0]),
                 den_ui_type_width(DEN_UI_NAME, pairs[i][1]));
        CHECK_EQ(den_ui_type_width(DEN_UI_META, pairs[i][0]),
                 den_ui_type_width(DEN_UI_META, pairs[i][1]));
    }

    /* The drawn ink is the precomposed glyph's ink, not the base letter's
     * plus a dropped mark. */
    reset();
    CHECK_EQ(den_ui_type_draw(&frame, DEN_UI_NAME, 10, 60,
                              "Beyonc\xc3\xa9", DEN_UI_INK),
             DEN_OK);
    {
        ink_box want = ink();

        reset();
        CHECK_EQ(den_ui_type_draw(&frame, DEN_UI_NAME, 10, 60,
                                  "Beyonc\x65\xcc\x81", DEN_UI_INK),
                 DEN_OK);
        {
            ink_box got = ink();

            CHECK_EQ(got.count, want.count);
            CHECK_EQ(got.x0, want.x0);
            CHECK_EQ(got.x1, want.x1);
            CHECK_EQ(got.y0, want.y0);
            CHECK_EQ(got.y1, want.y1);
        }
    }
    return 0;
}

static int test_standalone_combining_marks_are_skipped(void)
{
    CHECK_EQ(den_ui_type_width(DEN_UI_NAME, "\xcc\x81"), 0u);
    CHECK_EQ(den_ui_type_width(DEN_UI_NAME, "\xcc\x81" "ab"),
             den_ui_type_width(DEN_UI_NAME, "ab"));
    /* A second acute after a composed pair is standalone and skipped. */
    CHECK_EQ(den_ui_type_width(DEN_UI_NAME, "a\xcc\x81\xcc\x81"),
             den_ui_type_width(DEN_UI_NAME, "\xc3\xa1"));
    return 0;
}

static int test_punctuation_outside_latin1_normalises(void)
{
    CHECK_EQ(den_ui_type_width(DEN_UI_NAME, "\xe2\x80\x93"),
             den_ui_type_width(DEN_UI_NAME, "-"));
    CHECK_EQ(den_ui_type_width(DEN_UI_NAME, "\xe2\x80\x94"),
             den_ui_type_width(DEN_UI_NAME, "-"));
    CHECK_EQ(den_ui_type_width(DEN_UI_NAME, "\xe2\x80\x98"),
             den_ui_type_width(DEN_UI_NAME, "'"));
    CHECK_EQ(den_ui_type_width(DEN_UI_NAME, "\xe2\x80\x99"),
             den_ui_type_width(DEN_UI_NAME, "'"));
    CHECK_EQ(den_ui_type_width(DEN_UI_NAME, "\xe2\x80\x9c"),
             den_ui_type_width(DEN_UI_NAME, "\""));
    CHECK_EQ(den_ui_type_width(DEN_UI_NAME, "\xe2\x80\x9d"),
             den_ui_type_width(DEN_UI_NAME, "\""));
    CHECK_EQ(den_ui_type_width(DEN_UI_NAME, "a\xe2\x80\x94" "b"),
             den_ui_type_width(DEN_UI_NAME, "a-b"));
    return 0;
}

static int test_fit_never_splits_an_nfd_pair(void)
{
    const char *word = "Beyonc\x65\xcc\x81"; /* 6 letters + e + combining */
    const uint32_t whole = den_ui_type_width(DEN_UI_NAME, word);
    const uint32_t prefix = den_ui_type_width(DEN_UI_NAME, "Beyonc");

    CHECK_EQ(den_ui_type_fit(DEN_UI_NAME, word, whole), 9u);
    /* One pixel short of the composed é: the answer stops before the 'e',
     * never between the base letter and its combining mark. */
    CHECK_EQ(den_ui_type_fit(DEN_UI_NAME, word, prefix + 1u), 6u);
    return 0;
}

static int test_blend_stays_between_the_two_roles(void)
{
    den_ui_palette palette;
    ink_box box;
    uint32_t x;
    uint32_t y;
    uint32_t blended = 0u;

    reset();
    den_ui_frame_palette(&palette);
    (void)den_ui_frame_clear(&frame, DEN_UI_GROUND);
    (void)den_ui_type_draw(&frame, DEN_UI_NAME, 10, 40, "S", DEN_UI_INK);
    box = ink();
    CHECK(box.count > 10u);

    /* Every pixel the glyph touched is either a palette colour or a mixture;
     * the mixture must never leave the segment between them, which is what a
     * wrong shift in ui_mix() would do. */
    for (y = 0u; y < DEN_FB_H; y++)
    {
        for (x = 0u; x < DEN_FB_W; x++)
        {
            const den_rgb565 v = pixel((uint16_t)x, (uint16_t)y);

            if ((v != palette.rgb[DEN_UI_GROUND])
                && (v != palette.rgb[DEN_UI_INK]))
            {
                const uint32_t vr = ((uint32_t)v >> 11) & 0x1Fu;
                const uint32_t vg = ((uint32_t)v >> 5) & 0x3Fu;
                const uint32_t vb = (uint32_t)v & 0x1Fu;

                CHECK(vr >= 2u && vr <= 29u);
                CHECK(vg >= 4u && vg <= 59u);
                CHECK(vb >= 2u && vb <= 28u);
                blended++;
            }
        }
    }
    CHECK(blended > 0u);
    return 0;
}

static int test_draw_marks_only_the_rows_it_wrote(void)
{
    reset();
    (void)den_ui_type_draw(&frame, DEN_UI_META, 12, 200, "ALBUMS", DEN_UI_INK);
    CHECK(den_fb_dirty_rows(&fb) < 30u);
    return 0;
}

static int test_draw_refuses_bad_role_and_unbound_pixels(void)
{
    den_ui_frame unbound;
    den_fb empty_fb = {0};

    reset();
    CHECK_EQ(den_ui_type_draw(&frame, DEN_UI_NAME, 12, 40, "X",
                              DEN_UI_ROLE_COUNT),
             DEN_ERR_ARGUMENT);

    den_ui_frame_bind(&unbound, &empty_fb);
    CHECK_EQ(den_ui_type_draw(&unbound, DEN_UI_NAME, 12, 40, "X", DEN_UI_INK),
             DEN_ERR_STATE);
    return 0;
}

/* UT1: an embedded tab is whitespace, not a missing glyph. The atlas starts
 * at 0x20, so before the fix a note's tab drew the '?' fallback; now it
 * resolves to the space glyph, so width, fit and pixels all match a space. */
static int test_tab_renders_as_space(void)
{
    ink_box tab_ink;
    ink_box space_ink;
    uint32_t i;
    uint32_t hash_tab;
    uint32_t hash_space;

    CHECK_EQ(den_ui_type_width(DEN_UI_INFO, "a\tb"),
             den_ui_type_width(DEN_UI_INFO, "a b"));
    CHECK_EQ(den_ui_type_width(DEN_UI_INFO, "\t"),
             den_ui_type_width(DEN_UI_INFO, " "));

    /* Pixel-exact: drawing "a\tb" is byte-identical to drawing "a b". */
    reset();
    CHECK_EQ(den_ui_type_draw(&frame, DEN_UI_INFO, 10u, 40, "a\tb",
                              DEN_UI_INK), DEN_OK);
    hash_tab = 2166136261u;
    for (i = 0u; i < DEN_FB_PIXELS; ++i)
    {
        hash_tab = (hash_tab ^ pixels[i]) * 16777619u;
    }
    tab_ink = ink();

    reset();
    CHECK_EQ(den_ui_type_draw(&frame, DEN_UI_INFO, 10u, 40, "a b",
                              DEN_UI_INK), DEN_OK);
    hash_space = 2166136261u;
    for (i = 0u; i < DEN_FB_PIXELS; ++i)
    {
        hash_space = (hash_space ^ pixels[i]) * 16777619u;
    }
    space_ink = ink();

    CHECK_EQ(hash_tab, hash_space);
    CHECK_EQ(tab_ink.count, space_ink.count);
    CHECK(tab_ink.count != 0u); /* the letters still ink */

    /* A lone tab inks nothing at all, where the '?' fallback drew a glyph. */
    reset();
    CHECK_EQ(den_ui_type_draw(&frame, DEN_UI_INFO, 10u, 40, "\t",
                              DEN_UI_INK), DEN_OK);
    CHECK_EQ(ink().count, 0u);
    return 0;
}

static const struct den_test_case cases[] = {
    {"five fonts", test_five_fonts},
    {"glyphs are sorted and fit", test_glyphs_are_sorted_and_fit},
    {"width is the sum of advances", test_width_is_the_sum_of_advances},
    {"draw lands on the baseline", test_draw_lands_on_the_baseline},
    {"advance moves the pen", test_advance_moves_the_pen},
    {"draw clips at the viewport", test_draw_clips_at_the_viewport},
    {"fit never splits a code point", test_fit_never_splits_a_codepoint},
    {"a missing code point falls back",
     test_a_missing_code_point_falls_back},
    {"nfd composes to latin1", test_nfd_composes_to_latin1},
    {"standalone combining marks are skipped",
     test_standalone_combining_marks_are_skipped},
    {"punctuation outside latin1 normalises",
     test_punctuation_outside_latin1_normalises},
    {"fit never splits an nfd pair", test_fit_never_splits_an_nfd_pair},
    {"blend stays between the two roles", test_blend_stays_between_the_two_roles},
    {"draw marks only the rows it wrote",
     test_draw_marks_only_the_rows_it_wrote},
    {"draw refuses bad role and unbound pixels",
     test_draw_refuses_bad_role_and_unbound_pixels},
    {"a tab renders as a space, never as '?' (UT1)", test_tab_renders_as_space}
};

int main(void)
{
    return den_test_run("type", cases, (int)(sizeof(cases) / sizeof(cases[0])));
}
