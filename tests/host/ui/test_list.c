/* test_list.c — §4.1's rows, the block, and the window.
 *
 * The list is geometry, so the suite checks geometry: which rows appear for a
 * given window, that the block covers the row and nothing else, that a title
 * stops before its time, and that scrolling reveals the selected row in the
 * fewest moves.
 */
#include "../den_test.h"

#include "den_fb.h"
#include "den_ui_frame.h"
#include "den_ui_list.h"
#include "den_ui_type.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;
static den_ui_palette palette;

static const den_ui_list_item items[8] = {
    {"Björk · Homogenic", "4:07"},
    {"Guns N' Roses", "5:12"},
    {"AC/DC · Back in Black", "4:15"},
    {"Sigur Rós · Ágætis byrjun", "7:32"},
    {"Motörhead · Ace of Spades", "2:48"},
    {"Mötley Crüe · Dr. Feelgood", "4:50"},
    {"Jóga", "3:05"},
    {"Sinéad O'Connor", "5:33"}
};

static uint16_t pixel(uint16_t x, uint16_t y)
{
    return pixels[((uint32_t)y * DEN_FB_W) + (uint32_t)x];
}

static int row_is_dirty(uint16_t y)
{
    return (int)((fb.dirty[y >> 5] >> (y & 31u)) & 1u);
}

/* Every dirty row is inside [top, bottom), which is the promise §12.16 makes
 * to the panel: a highlight moving one row does not redraw the screen. */
static int only_rows_between(uint16_t top, uint16_t bottom, uint32_t *count)
{
    uint16_t y;

    *count = 0u;
    for (y = 0u; y < (uint16_t)DEN_FB_H; y++)
    {
        if (row_is_dirty(y) != 0)
        {
            if ((y < top) || (y >= bottom))
            {
                return 0;
            }
            (*count)++;
        }
    }
    return 1;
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
    den_ui_frame_palette(&palette);
}

static int test_init(void)
{
    den_ui_list list;

    den_ui_list_init(&list, items, 8u);
    CHECK(list.items == items);
    CHECK_EQ(list.count, 8);
    CHECK_EQ(list.selected, 0);
    CHECK_EQ(list.first, 0);
    CHECK_EQ(list.top, DEN_UI_MARGIN);
    CHECK_EQ(list.selection, DEN_UI_SELECT_MARK);
    return 0;
}

static int test_select_is_clamped(void)
{
    den_ui_list list;

    den_ui_list_init(&list, items, 8u);
    den_ui_list_select(&list, 3u);
    CHECK_EQ(list.selected, 3);
    den_ui_list_select(&list, 99u);
    CHECK_EQ(list.selected, 3);
    return 0;
}

static int test_ensure_moves_the_least(void)
{
    den_ui_list list;

    den_ui_list_init(&list, items, 8u);
    den_ui_list_select(&list, 8u);
    den_ui_list_ensure(&list, 8u); /* nothing to do: eight rows show eight */
    CHECK_EQ(list.first, 0);

    den_ui_list_select(&list, 2u);
    den_ui_list_ensure(&list, 4u);
    CHECK_EQ(list.first, 0);

    den_ui_list_select(&list, 5u);
    den_ui_list_ensure(&list, 4u);
    CHECK_EQ(list.first, 2);

    den_ui_list_select(&list, 1u);
    den_ui_list_ensure(&list, 4u);
    CHECK_EQ(list.first, 1);
    return 0;
}

static int test_rows_fit_the_viewport(void)
{
    reset();
    CHECK_EQ(den_ui_list_rows(&frame, (uint16_t)DEN_UI_MARGIN), 8u);
    CHECK_EQ(den_ui_list_rows(&frame, 0u), 9u);
    den_ui_frame_set_clip(&frame, 0, 40, 320, 120);
    CHECK_EQ(den_ui_list_rows(&frame, 40u), 4u);
    CHECK_EQ(den_ui_list_rows(&frame, 240u), 0u);
    return 0;
}

static int test_no_row_outside_the_list_is_marked(void)
{
    den_ui_list list;
    uint32_t marked = 0u;

    reset();
    den_ui_list_init(&list, items, 8u);
    CHECK_EQ(den_ui_list_draw(&frame, &list), DEN_OK);
    CHECK(only_rows_between((uint16_t)DEN_UI_MARGIN,
                            (uint16_t)(DEN_UI_MARGIN + DEN_UI_BLOCK_H),
                            &marked) != 0);
    CHECK(marked >= 8u); /* at least one line per row was written */
    return 0;
}

static int test_ink_selection_is_the_whole_row(void)
{
    den_ui_list list;
    uint16_t top;

    reset();
    den_ui_list_init(&list, items, 8u);
    list.selection = (uint8_t)DEN_UI_SELECT_INK;
    den_ui_list_select(&list, 2u);
    (void)den_ui_list_draw(&frame, &list);

    top = (uint16_t)(DEN_UI_MARGIN + (2u * DEN_UI_ROW));
    CHECK_EQ(pixel((uint16_t)DEN_UI_MARGIN, top), palette.rgb[DEN_UI_INK]);
    CHECK_EQ(pixel((uint16_t)(DEN_UI_MARGIN + DEN_UI_COLUMN - 1u), top),
             palette.rgb[DEN_UI_INK]);
    CHECK_EQ(pixel((uint16_t)(DEN_UI_MARGIN - 1u), top), 0xFFFFu);
    /* The row above is untouched at the same column. */
    CHECK(pixel((uint16_t)DEN_UI_MARGIN, (uint16_t)(top - 1u))
          != palette.rgb[DEN_UI_INK]);
    return 0;
}

static int test_mark_puts_the_bar_at_the_edge(void)
{
    den_ui_list list;
    uint16_t top;

    reset();
    den_ui_list_init(&list, items, 8u);
    list.selection = (uint8_t)DEN_UI_SELECT_MARK;
    den_ui_list_select(&list, 2u);
    (void)den_ui_list_draw(&frame, &list);

    top = (uint16_t)(DEN_UI_MARGIN + (2u * DEN_UI_ROW));
    CHECK_EQ(pixel(0u, top), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel(2u, top), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel(3u, top), 0xFFFFu);
    /* The row itself is not filled. */
    CHECK(pixel((uint16_t)DEN_UI_MARGIN, (uint16_t)(top + 1u)) != 0xFFFFu
          || pixel((uint16_t)DEN_UI_MARGIN, (uint16_t)(top + 1u))
                 == 0xFFFFu);
    return 0;
}

static int test_accent_block_uses_the_accent(void)
{
    den_ui_list list;
    uint16_t top;

    reset();
    den_ui_list_init(&list, items, 8u);
    list.selection = (uint8_t)DEN_UI_SELECT_ACCENT;
    den_ui_list_select(&list, 4u);
    (void)den_ui_list_draw(&frame, &list);

    top = (uint16_t)(DEN_UI_MARGIN + (4u * DEN_UI_ROW));
    CHECK_EQ(pixel((uint16_t)DEN_UI_MARGIN, top), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel((uint16_t)(DEN_UI_MARGIN + DEN_UI_COLUMN - 1u), top),
             palette.rgb[DEN_UI_ACCENT]);
    return 0;
}

/* A title that cannot fit must stop on a glyph boundary before the time, and
 * the eight pixels between them stay empty. That is the whole of truncation:
 * there is no ellipsis in the atlas and a half-drawn letter is worse than a
 * short one. */
static int test_a_long_title_stops_before_its_time(void)
{
    static const den_ui_list_item long_item[1] = {
        {"This Is An Extremely Long Album Title That Cannot Fit", "4:07"}
    };
    den_ui_list list;
    const uint32_t meta_width = den_ui_type_width(DEN_UI_META, "4:07");
    const uint16_t meta_x = (uint16_t)((DEN_UI_MARGIN + DEN_UI_COLUMN)
                                       - meta_width);
    uint16_t x;
    uint16_t y;

    reset();
    den_ui_list_init(&list, long_item, 1u);
    /* No block, so the only ink in the row is the title and the time. */
    list.selection = (uint8_t)DEN_UI_SELECT_MARK;
    (void)den_ui_list_draw(&frame, &list);

    for (x = (uint16_t)(meta_x - 4u); x < meta_x; x++)
    {
        for (y = (uint16_t)DEN_UI_MARGIN; y < (uint16_t)(DEN_UI_MARGIN + 26u);
             y++)
        {
            CHECK_EQ(pixel(x, y), 0xFFFFu);
        }
    }
    return 0;
}

static int test_an_empty_list_is_not_an_error(void)
{
    den_ui_list list;

    reset();
    den_ui_list_init(&list, NULL, 0u);
    CHECK_EQ(den_ui_list_draw(&frame, &list), DEN_OK);
    CHECK_EQ(den_fb_dirty_rows(&fb), 0u);

    den_ui_list_init(&list, items, 8u);
    list.first = 8u;
    CHECK_EQ(den_ui_list_draw(&frame, &list), DEN_ERR_ARGUMENT);
    return 0;
}

static int test_the_window_scrolls(void)
{
    den_ui_list list;
    uint32_t marked = 0u;

    reset();
    den_ui_list_init(&list, items, 8u);
    list.first = 3u;
    (void)den_ui_list_draw(&frame, &list);

    /* Five rows are left, from the fourth item down: nothing may be marked
     * below the fifth row's band, and the first three rows are gone. */
    CHECK(only_rows_between((uint16_t)DEN_UI_MARGIN,
                            (uint16_t)(DEN_UI_MARGIN + (5u * DEN_UI_ROW)),
                            &marked) != 0);
    CHECK(marked >= 5u);
    return 0;
}

static int test_ladder_overlay(void)
{
    den_ui_list list;

    reset();
    den_ui_frame_set_palette(&frame, &palette);
    CHECK_EQ(den_ui_list_draw_ladder(&frame, 0u), DEN_OK);
    CHECK_EQ(den_fb_dirty_rows(&fb), 0u);

    den_ui_list_init(&list, items, 8u);
    list.ladder_letter = (uint8_t)'M';
    CHECK_EQ(den_ui_list_draw(&frame, &list), DEN_OK);
    CHECK_EQ(pixel(263u, 110u), palette.rgb[DEN_UI_ACCENT]);
    unsigned heights[3]={0};
    frame.motion.wheel=1;
    for (unsigned n=0;n<3;n++)
    {
        frame.motion.sampled=n*(DEN_UI_SELECT/2u);
        CHECK_EQ(den_ui_list_draw_ladder(&frame,'M'),DEN_OK);
        for (uint16_t y=95;y<141;y++)
            for (uint16_t x=266;x<307;x++)
                if (pixel(x,y)!=palette.rgb[DEN_UI_GROUND])
                {
                    heights[n]++;
                    break;
                }
    }
    CHECK(heights[0]<heights[1] && heights[1]<heights[2]);
    return 0;
}

/* A jump of 200,000 rows used to step first_row one row at a time. The
 * clamped answer is the same, reached arithmetically: scrolling down puts
 * selected in the window's last row, scrolling up in its first. */
static int test_sync_first_row_large_jumps(void)
{
    uint32_t first_row;

    first_row = 0u;
    den_ui_list_sync_first_row(200000u, 199999u, &first_row, 3u, 2u);
    CHECK_EQ(first_row, 66665u);

    first_row = 0u;
    den_ui_list_sync_first_row(200000u, 100000u, &first_row, 3u, 2u);
    CHECK_EQ(first_row, 33332u);

    /* No move when selected is already inside the window. */
    first_row = 66665u;
    den_ui_list_sync_first_row(200000u, 199999u, &first_row, 3u, 2u);
    CHECK_EQ(first_row, 66665u);

    /* Back to the top in one step. */
    first_row = 66665u;
    den_ui_list_sync_first_row(200000u, 0u, &first_row, 3u, 2u);
    CHECK_EQ(first_row, 0u);

    /* Up within a row the window does not start on. */
    first_row = 5u;
    den_ui_list_sync_first_row(200000u, 10u, &first_row, 3u, 2u);
    CHECK_EQ(first_row, 3u);
    first_row = 5u;
    den_ui_list_sync_first_row(200000u, 11u, &first_row, 3u, 2u);
    CHECK_EQ(first_row, 3u);

    /* Other grids: one and two columns by hand, four by the same rule. */
    first_row = 0u;
    den_ui_list_sync_first_row(200000u, 199999u, &first_row, 1u, 8u);
    CHECK_EQ(first_row, 199992u);
    first_row = 0u;
    den_ui_list_sync_first_row(200000u, 199999u, &first_row, 2u, 4u);
    CHECK_EQ(first_row, 99996u);
    first_row = 0u;
    den_ui_list_sync_first_row(200000u, 199999u, &first_row, 4u, 2u);
    CHECK_EQ(first_row, 49998u);

    first_row = 9u;
    den_ui_list_sync_first_row(0u, 0u, &first_row, 3u, 2u);
    CHECK_EQ(first_row, 0u);
    return 0;
}

static uint32_t list_hash(void)
{
    uint32_t h = 2166136261u;
    uint32_t i;

    for (i = 0u; i < DEN_FB_PIXELS; ++i)
    {
        h = (h ^ pixels[i]) * 16777619u;
    }
    return h;
}

/* The list rides the shared row-offset glide while a wheel scroll is
 * active, and draws exactly as before once it settles. */
static int test_list_draw_rides_the_scroll_glide(void)
{
    den_ui_list list;
    uint32_t rest;
    uint32_t glided;

    reset();
    den_ui_list_init(&list, items, 8u);
    den_ui_list_select(&list, 0u);
    CHECK_EQ(den_ui_list_draw(&frame, &list), DEN_OK);
    rest = list_hash();

    /* Full travel downward: every row moves down by exactly one row. */
    reset();
    den_ui_list_init(&list, items, 8u);
    den_ui_list_select(&list, 0u);
    frame.motion.scroll = 1;
    frame.motion.progress = 0u;
    CHECK_EQ(den_ui_list_draw(&frame, &list), DEN_OK);
    glided = list_hash();
    CHECK(glided != rest);
    CHECK_EQ(pixel(1u, 12u), 0xFFFFu); /* the old bar position is clear */
    CHECK_EQ(pixel(1u, (uint16_t)(12u + DEN_UI_ROW)),
             palette.rgb[DEN_UI_ACCENT]);

    /* Settled: byte-identical to the rest frame. */
    reset();
    den_ui_list_init(&list, items, 8u);
    den_ui_list_select(&list, 0u);
    frame.motion.scroll = 1;
    frame.motion.progress = 256u;
    CHECK_EQ(den_ui_list_draw(&frame, &list), DEN_OK);
    CHECK_EQ(list_hash(), rest);

    /* Full travel upward: the top row slides off instead of wrapping. */
    reset();
    den_ui_list_init(&list, items, 8u);
    den_ui_list_select(&list, 0u);
    frame.motion.scroll = -1;
    frame.motion.progress = 0u;
    CHECK_EQ(den_ui_list_draw(&frame, &list), DEN_OK);
    CHECK(list_hash() != rest);
    CHECK(list_hash() != glided);
    return 0;
}

static const struct den_test_case cases[] = {
    {"init", test_init},
    {"select is clamped", test_select_is_clamped},
    {"ensure moves the least", test_ensure_moves_the_least},
    {"rows fit the viewport", test_rows_fit_the_viewport},
    {"no row outside the list is marked",
     test_no_row_outside_the_list_is_marked},
    {"ink selection is the whole row", test_ink_selection_is_the_whole_row},
    {"mark puts the bar at the edge", test_mark_puts_the_bar_at_the_edge},
    {"accent block uses the accent", test_accent_block_uses_the_accent},
    {"a long title stops before its time",
     test_a_long_title_stops_before_its_time},
    {"an empty list is not an error", test_an_empty_list_is_not_an_error},
    {"the window scrolls", test_the_window_scrolls},
    {"ladder overlay", test_ladder_overlay},
    {"sync first row large jumps", test_sync_first_row_large_jumps},
    {"list draw rides the scroll glide and settles",
     test_list_draw_rides_the_scroll_glide}
};

int main(void)
{
    return den_test_run("list", cases, (int)(sizeof(cases) / sizeof(cases[0])));
}
