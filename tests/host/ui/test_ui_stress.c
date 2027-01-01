/* test_ui_stress.c - the ui lane under bursts, clips and very large counts.
 *
 * The other ui suites check one screen at a time with a handful of rows. This
 * one asks the questions a real library asks:
 *
 *   bursts       hundreds of wheel detents, ladder jumps, stack pushes and
 *                pops, all four Now Playing views, queue carry, accents and
 *                equalizer sweeps - with the invariants checked after every
 *                event and the frame drawn regularly.
 *   dirty rows   §12.16: a fill marks the rows it wrote and no others. One row
 *                drawn marks one row band, a one-row move redrawn over the old
 *                and new bands marks only those, and a viewport that cuts a
 *                row in the middle marks nothing above or below itself.
 *   counts       16,384 list rows, a 200,000-cover grid and "200000"-style
 *                labels: the selection clamps, the window moves the least
 *                distance, the draw stays inside the framebuffer, and the
 *                worst single frame on the host is far under 33 ms.
 *   the end      the window arithmetic at the top of the 32-bit index space,
 *                where first + rows used to wrap.
 *
 * What it does not cover, and cannot: §5.5's three densities exist in the
 * design, but this lane implements compact rows (den_ui_list) and the covers
 * grid (den_ui_albums) - there is no standard-density row or density setting
 * in shared/ui yet. The two that exist are drawn at their settled geometry.
 *
 * The framebuffer is flanked by guard words: any write past the panel is a
 * failed case rather than a quiet corruption of the next global.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_albums.h"
#include "den_ui_artists.h"
#include "den_ui_equalizer.h"
#include "den_ui_frame.h"
#include "den_ui_list.h"
#include "den_ui_now_playing.h"
#include "den_ui_router.h"
#include "den_ui_settings.h"

#define STRESS_LIST_COUNT 16384u
#define STRESS_ALBUM_COUNT 200000u
#define STRESS_ARTIST_COUNT 16384u
#define STRESS_QUEUE_COUNT 64u
#define STRESS_LYRIC_COUNT 32u
#define STRESS_GUARD_WORDS 16u

#define STRESS_GUARD_BEFORE 0xA5A5A5A5u
#define STRESS_GUARD_AFTER 0x5A5A5A5Au

/* The framebuffer with a guard on each side. den_fb_h refuses an out-of-panel
 * rectangle, and the type blitter clips to the panel, so a changed guard means
 * one of them is wrong - which is exactly what this suite is for. */
static struct
{
    uint32_t before[STRESS_GUARD_WORDS];
    den_rgb565 px[DEN_FB_PIXELS];
    uint32_t after[STRESS_GUARD_WORDS];
} guarded;

static den_rgb565 snapshot[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;
static den_ui_palette palette;

static den_ui_list_item list_items[STRESS_LIST_COUNT];
static den_ui_album_item album_items[STRESS_ALBUM_COUNT];
static den_ui_artist_item artist_items[STRESS_ARTIST_COUNT];
static den_ui_np_queue_item queue_items[STRESS_QUEUE_COUNT];
static const char *lyric_lines[STRESS_LYRIC_COUNT];
static char lyric_buf[STRESS_LYRIC_COUNT][16];

/* The router is a few kilobytes and the suites each need a fresh one; one
 * static copy is re-initialised rather than five stacked copies. */
static den_ui_router router;

static int64_t stress_worst_frame_ns;

static void fill_library(void)
{
    static const char *const titles[4] = {
        "Kind of Blue",
        "A Very Long Album Title That Has To Be Truncated",
        "Homogenic",
        "Blue Train"
    };
    static const char *const metas[3] = { "200000", "4:07", "10000 albums" };
    uint32_t i;

    for (i = 0u; i < STRESS_LIST_COUNT; i++)
    {
        list_items[i].title = titles[i & 3u];
        list_items[i].meta = metas[i % 3u];
    }
    for (i = 0u; i < STRESS_ALBUM_COUNT; i++)
    {
        album_items[i].title = titles[i & 3u];
        album_items[i].artist = "Miles Davis";
        album_items[i].cover_68 = NULL;
        album_items[i].cover_kind = (uint8_t)(i & 5u);
    }
    for (i = 0u; i < STRESS_ARTIST_COUNT; i++)
    {
        artist_items[i].name = titles[i & 3u];
        artist_items[i].meta = metas[i % 3u];
        artist_items[i].monogram = NULL;
    }
    for (i = 0u; i < STRESS_QUEUE_COUNT; i++)
    {
        queue_items[i].number = "02";
        queue_items[i].title = titles[i & 3u];
        queue_items[i].duration = "9:46";
    }
    for (i = 0u; i < STRESS_LYRIC_COUNT; i++)
    {
        (void)snprintf(lyric_buf[i], sizeof lyric_buf[i], "Line %u",
                       (unsigned)i);
        lyric_lines[i] = lyric_buf[i];
    }
}

static void reset_frame(void)
{
    uint32_t i;

    for (i = 0u; i < STRESS_GUARD_WORDS; i++)
    {
        guarded.before[i] = STRESS_GUARD_BEFORE;
        guarded.after[i] = STRESS_GUARD_AFTER;
    }
    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        guarded.px[i] = 0xFFFFu;
    }
    den_fb_bind(&fb, guarded.px, NULL);
    den_ui_frame_bind(&frame, &fb);
    (void)den_ui_frame_palette_accent(&palette, DEN_UI_ACCENT_TERRACOTTA);
    den_ui_frame_set_palette(&frame, &palette);
}

static int guards_ok(void)
{
    uint32_t i;

    for (i = 0u; i < STRESS_GUARD_WORDS; i++)
    {
        if ((guarded.before[i] != STRESS_GUARD_BEFORE) ||
            (guarded.after[i] != STRESS_GUARD_AFTER))
        {
            return 0;
        }
    }
    return 1;
}

static void clear_dirty(void)
{
    uint32_t i;

    for (i = 0u; i < DEN_FB_DIRTY_WORDS; i++)
    {
        fb.dirty[i] = 0u;
    }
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

static int64_t now_ns(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
    {
        return 0;
    }
    return ((int64_t)ts.tv_sec * 1000000000) + (int64_t)ts.tv_nsec;
}

static void note_frame_time(int64_t ns)
{
    if (ns > stress_worst_frame_ns)
    {
        stress_worst_frame_ns = ns;
    }
}

/* The selected index is on the page that starts at first_row * cols. */
static int page_shows(uint32_t selected, uint32_t first_row, uint32_t cols,
                      uint32_t rows)
{
    const uint32_t first = first_row * cols;

    return (int)((selected >= first) && ((selected - first) < (cols * rows)));
}

/* The state a router must be in after any event, burst or not. */
static int router_invariants(const den_ui_router *r)
{
    if ((r->depth < 1u) || (r->depth > DEN_UI_ROUTER_DEPTH))
    {
        return 0;
    }
    if (r->stack[r->depth - 1u] != r->active)
    {
        return 0;
    }
    if ((uint32_t)r->active >= (uint32_t)DEN_UI_SCREEN_COUNT)
    {
        return 0;
    }
    if (r->root.selected >= DEN_UI_ROOT_COUNT)
    {
        return 0;
    }
    if ((r->root.sleep_active >= DEN_UI_ROOT_SLEEP_COUNT) ||
        (r->root.sleep_cursor >= DEN_UI_ROOT_SLEEP_COUNT) ||
        (r->root.sleep_first
         > (uint8_t)(DEN_UI_ROOT_SLEEP_COUNT - DEN_UI_ROOT_SLEEP_VISIBLE)))
    {
        return 0;
    }
    if (r->settings.count > 0u)
    {
        if ((r->settings.selected >= r->settings.count) ||
            (r->settings.first > r->settings.selected) ||
            ((r->settings.selected - r->settings.first)
             >= DEN_UI_SETTINGS_ROWS))
        {
            return 0;
        }
    }
    if (r->equalizer.selected_band >= DEN_UI_EQ_BANDS)
    {
        return 0;
    }
    if (r->now_playing.view >= (uint8_t)DEN_UI_NP_VIEW_COUNT)
    {
        return 0;
    }
    if (r->now_playing.playing > 1u)
    {
        return 0;
    }
    if (r->now_playing.queue_count > 0u)
    {
        if ((r->now_playing.queue_selected >= r->now_playing.queue_count) ||
            (r->now_playing.queue_first > r->now_playing.queue_selected) ||
            ((r->now_playing.queue_selected - r->now_playing.queue_first)
             >= DEN_UI_NP_QUEUE_ROWS))
        {
            return 0;
        }
    }
    if (r->now_playing.lyric_count > DEN_UI_NP_LYRIC_ROWS)
    {
        if (r->now_playing.lyric_first
            > (r->now_playing.lyric_count - DEN_UI_NP_LYRIC_ROWS))
        {
            return 0;
        }
    }
    if ((r->library.albums != NULL) && (r->library.albums->count > 0u))
    {
        if ((r->library.albums->selected >= r->library.albums->count)
            || (page_shows(r->library.albums->selected,
                           r->library.albums->first_row, DEN_UI_ALBUMS_COLS,
                           DEN_UI_ALBUMS_ROWS) == 0))
        {
            return 0;
        }
    }
    if ((r->library.artists != NULL) && (r->library.artists->count > 0u))
    {
        if ((r->library.artists->selected >= r->library.artists->count)
            || (page_shows(r->library.artists->selected,
                           r->library.artists->first_row, DEN_UI_ARTISTS_COLS,
                           DEN_UI_ARTISTS_ROWS) == 0))
        {
            return 0;
        }
    }
    return 1;
}

static den_err fire(den_ui_router *r, den_ui_input_event event, uint32_t times)
{
    uint32_t i;
    den_err err = DEN_OK;

    for (i = 0u; (i < times) && (err == DEN_OK); i++)
    {
        err = den_ui_router_handle_event(r, event);
    }
    return err;
}

static int test_wheel_bursts(void)
{
    den_ui_albums albums;
    uint32_t i;

    reset_frame();
    den_ui_router_init(&router);
    den_ui_albums_init(&albums, album_items, STRESS_ALBUM_COUNT);
    albums.count_text = "200000 albums";
    router.library.albums = &albums;

    /* Root: hundreds each way clamp at both ends, never wrap. */
    CHECK_EQ(fire(&router, DEN_UI_INPUT_WHEEL_CW, 400u), DEN_OK);
    CHECK_EQ(router.root.selected, DEN_UI_ROOT_SETTINGS);
    CHECK_EQ(fire(&router, DEN_UI_INPUT_WHEEL_CCW, 400u), DEN_OK);
    CHECK_EQ(router.root.selected, DEN_UI_ROOT_ALBUMS);
    CHECK(router_invariants(&router));

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ALBUMS);

    for (i = 0u; i < 600u; i++)
    {
        CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_WHEEL_CW),
                 DEN_OK);
        if ((i % 64u) == 63u)
        {
            CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
            CHECK(guards_ok());
            CHECK(router_invariants(&router));
        }
    }
    CHECK_EQ(albums.selected, 600u);

    /* Fast detents are the same move with a bigger delta; the screen's own
     * entry point is where a firmware input layer would hand five to. */
    for (i = 0u; i < 200u; i++)
    {
        den_ui_albums_move(&albums, 5);
    }
    CHECK_EQ(albums.selected, 1600u);
    for (i = 0u; i < 200u; i++)
    {
        den_ui_albums_move(&albums, -5);
    }
    CHECK_EQ(albums.selected, 600u);

    CHECK_EQ(fire(&router, DEN_UI_INPUT_WHEEL_CW, 500u), DEN_OK);
    CHECK_EQ(albums.selected, 1100u);
    CHECK_EQ(fire(&router, DEN_UI_INPUT_WHEEL_CCW, 1100u), DEN_OK);
    CHECK_EQ(albums.selected, 0u);
    CHECK_EQ(fire(&router, DEN_UI_INPUT_WHEEL_CCW, 50u), DEN_OK);
    CHECK_EQ(albums.selected, 0u);

    /* Settings: ten rows, seven on screen, hundreds of detents each way. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU_HOLD), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ROOT);
    den_ui_root_move(&router.root, 8);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SETTINGS);
    CHECK_EQ(fire(&router, DEN_UI_INPUT_WHEEL_CW, 500u), DEN_OK);
    CHECK_EQ(router.category_row, 3u);
    CHECK((router.settings.selected - router.settings.first)
          < DEN_UI_SETTINGS_ROWS);
    CHECK_EQ(fire(&router, DEN_UI_INPUT_WHEEL_CCW, 500u), DEN_OK);
    CHECK_EQ(router.category_row, 0u);
    CHECK_EQ(router.settings.first, 0u);
    CHECK(router_invariants(&router));
    return 0;
}

static int test_ladder_a_to_z(void)
{
    static const char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ#";
    den_ui_albums albums;
    den_ui_artists artists;
    uint32_t i;
    uint32_t marked;

    reset_frame();
    den_ui_router_init(&router);
    den_ui_albums_init(&albums, album_items, STRESS_ALBUM_COUNT);
    den_ui_artists_init(&artists, artist_items, STRESS_ARTIST_COUNT);
    router.library.albums = &albums;
    router.library.artists = &artists;
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);

    for (i = 0u; letters[i] != '\0'; i++)
    {
        const uint8_t glyph = (uint8_t)letters[i];

        den_ui_router_set_ladder(&router, glyph);
        CHECK_EQ(albums.ladder_letter, glyph);
        CHECK_EQ(artists.ladder_letter, glyph);
        CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
        CHECK(guards_ok());
    }
    /* A..Z..# and back to A, then hidden. */
    den_ui_router_set_ladder(&router, (uint8_t)'A');
    CHECK_EQ(albums.ladder_letter, (uint8_t)'A');
    den_ui_router_set_ladder(&router, 0u);
    CHECK_EQ(albums.ladder_letter, 0u);
    CHECK_EQ(artists.ladder_letter, 0u);

    /* The overlay is its own 46x48 box at (262, 94) and marks nothing else. */
    reset_frame();
    clear_dirty();
    CHECK_EQ(den_ui_list_draw_ladder(&frame, (uint8_t)'M'), DEN_OK);
    CHECK(only_rows_between((uint16_t)94u, (uint16_t)142u, &marked) != 0);
    CHECK(marked > 0u);
    CHECK(guards_ok());
    return 0;
}

static int test_stack_depth_burst(void)
{
    den_ui_albums albums;
    uint32_t i;

    reset_frame();
    den_ui_router_init(&router);
    den_ui_albums_init(&albums, album_items, STRESS_ALBUM_COUNT);
    router.library.albums = &albums;

    for (i = 0u; i < 240u; i++)
    {
        switch (i % 8u)
        {
        case 0u:
            (void)den_ui_router_show(&router, DEN_UI_SCREEN_ALBUMS);
            break;
        case 1u:
            (void)den_ui_router_show(&router, DEN_UI_SCREEN_SETTINGS);
            break;
        case 2u:
            (void)den_ui_router_show(&router, DEN_UI_SCREEN_EQUALIZER);
            break;
        case 3u:
            (void)den_ui_router_handle_event(&router, DEN_UI_INPUT_PLAY_HOLD);
            break;
        case 4u:
            (void)den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU);
            break;
        case 5u:
            (void)den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU_HOLD);
            break;
        case 6u:
            (void)den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER_HOLD);
            break;
        default:
            (void)den_ui_router_handle_event(&router, DEN_UI_INPUT_PLAY_PAUSE);
            break;
        }
        CHECK(router_invariants(&router));
        if ((i % 16u) == 0u)
        {
            CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
            CHECK(guards_ok());
        }
    }

    /* A full stack refuses a sixth browsing screen and never loses the top. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU_HOLD), DEN_OK);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ALBUMS), DEN_OK);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_SETTINGS), DEN_OK);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_EQUALIZER), DEN_OK);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ARTISTS), DEN_OK);
    CHECK_EQ(router.depth, DEN_UI_ROUTER_DEPTH);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_PLAYLISTS), DEN_ERR_STATE);
    CHECK_EQ(router.depth, DEN_UI_ROUTER_DEPTH);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ARTISTS);
    /* An anywhere screen replaces the top slot at full depth; Menu then pops. */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    CHECK_EQ(router.depth, DEN_UI_ROUTER_DEPTH);
    CHECK_EQ(router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK(router.depth < DEN_UI_ROUTER_DEPTH);
    CHECK(router_invariants(&router));
    return 0;
}

static int test_now_playing_views_and_queue(void)
{
    uint32_t i;

    reset_frame();
    den_ui_router_init(&router);
    router.now_playing.queue = queue_items;
    router.now_playing.queue_count = STRESS_QUEUE_COUNT;
    router.now_playing.queue_count_text = "64 tracks";
    router.now_playing.lyrics = lyric_lines;
    router.now_playing.lyric_count = STRESS_LYRIC_COUNT;
    router.now_playing.title = "So What";
    router.now_playing.artist = "Miles Davis";
    router.now_playing.album = "Kind of Blue";
    router.now_playing.duration = "09:22";
    router.now_playing.elapsed = "4:41";
    router.now_playing.remaining = "-4:41";
    router.now_playing.format = "FLAC 24/96";

    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);

    /* Four hundred mixed events: Centre cycles FULL, MINIMAL, LYRICS, QUEUE;
     * the wheel moves whatever the view owns; draw every sixteenth. */
    for (i = 0u; i < 400u; i++)
    {
        den_ui_input_event event =
            ((i % 4u) == 0u)
                ? DEN_UI_INPUT_CENTER
                : (((i & 1u) != 0u) ? DEN_UI_INPUT_WHEEL_CW
                                   : DEN_UI_INPUT_WHEEL_CCW);

        CHECK_EQ(den_ui_router_handle_event(&router, event), DEN_OK);
        CHECK(router_invariants(&router));
        if ((i % 16u) == 15u)
        {
            CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
            CHECK(guards_ok());
        }
    }

    /* Queue carry. The firmware's bridge mirrors the model's pick-up in this
     * flag; the wheel moves the carried row, and drop or cancel is the flag
     * going away (the model owns the reorder itself). */
    router.now_playing.view = (uint8_t)DEN_UI_NP_VIEW_QUEUE;
    router.now_playing.queue_selected = 0u;
    router.now_playing.queue_first = 0u;
    router.now_playing.queue_carrying = 1u; /* picked up */
    CHECK_EQ(fire(&router, DEN_UI_INPUT_WHEEL_CW, 300u), DEN_OK);
    CHECK_EQ(router.now_playing.queue_selected, STRESS_QUEUE_COUNT - 1u);
    CHECK((router.now_playing.queue_selected - router.now_playing.queue_first)
          < DEN_UI_NP_QUEUE_ROWS);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
    CHECK(guards_ok());
    router.now_playing.queue_carrying = 0u; /* dropped where it landed */
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);

    router.now_playing.queue_carrying = 1u; /* picked up again, then cancelled */
    CHECK_EQ(fire(&router, DEN_UI_INPUT_WHEEL_CCW, 300u), DEN_OK);
    CHECK_EQ(router.now_playing.queue_selected, 0u);
    router.now_playing.queue_carrying = 0u;
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);

    /* The window arithmetic in the last rows of the index space: the selected
     * row is already visible, so the window must not move at all. */
    router.now_playing.queue_count = UINT32_MAX;
    router.now_playing.queue_selected = UINT32_MAX - 1u;
    router.now_playing.queue_first = UINT32_MAX - 2u;
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    CHECK_EQ(router.now_playing.queue_first, UINT32_MAX - 2u);
    router.now_playing.queue_count = STRESS_QUEUE_COUNT;
    router.now_playing.queue_selected = 0u;
    router.now_playing.queue_first = 0u;

    /* Lyrics: the window stops at count - rows and at zero. */
    router.now_playing.view = (uint8_t)DEN_UI_NP_VIEW_LYRICS;
    CHECK_EQ(fire(&router, DEN_UI_INPUT_WHEEL_CW, 300u), DEN_OK);
    CHECK_EQ(router.now_playing.lyric_first,
             STRESS_LYRIC_COUNT - DEN_UI_NP_LYRIC_ROWS);
    CHECK_EQ(fire(&router, DEN_UI_INPUT_WHEEL_CCW, 300u), DEN_OK);
    CHECK_EQ(router.now_playing.lyric_first, 0u);

    /* Volume: 0..255, and the overlay shows after a turn. */
    router.now_playing.view = (uint8_t)DEN_UI_NP_VIEW_FULL;
    CHECK_EQ(fire(&router, DEN_UI_INPUT_WHEEL_CW, 300u), DEN_OK);
    CHECK_EQ(router.now_playing.volume_255, 255u);
    CHECK_EQ(router.now_playing.volume_visible, 1u);
    CHECK_EQ(fire(&router, DEN_UI_INPUT_WHEEL_CCW, 300u), DEN_OK);
    CHECK_EQ(router.now_playing.volume_255, 0u);

    /* Menu steps back through the views before it leaves. */
    router.now_playing.view = (uint8_t)DEN_UI_NP_VIEW_QUEUE;
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(router.now_playing.view, (uint8_t)DEN_UI_NP_VIEW_FULL);
    CHECK_EQ(router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ROOT);
    CHECK(router_invariants(&router));
    return 0;
}

static int test_accent_and_equalizer_bursts(void)
{
    den_ui_palette ref;
    int8_t bands[DEN_UI_EQ_BANDS];
    uint32_t a;
    uint32_t i;
    uint32_t expected;

    reset_frame();
    den_ui_router_init(&router);

    /* All five accents: the palette is the table's, the row follows, and every
     * one of them draws. */
    for (a = 0u; a < (uint32_t)DEN_UI_ACCENT_COUNT; a++)
    {
        CHECK_EQ(den_ui_router_set_accent(&router, (den_ui_accent)a), DEN_OK);
        CHECK_EQ(den_ui_router_accent(&router), (den_ui_accent)a);
        CHECK_EQ(den_ui_frame_palette_accent(&ref, (den_ui_accent)a), DEN_OK);
        CHECK_EQ(router.palette.rgb[DEN_UI_ACCENT], ref.rgb[DEN_UI_ACCENT]);
        CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
        CHECK(guards_ok());
    }

    /* Centre on "Accent colour" cycles the same five, live. */
    den_ui_root_move(&router.root, 8);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SETTINGS);
    router.category = 2u;
    router.category_row = 2u;
    den_ui_settings_select(&router.settings, DEN_UI_ROUTER_ROW_ACCENT);
    expected = (uint32_t)router.accent;
    for (i = 0u; i < 25u; i++)
    {
        expected = (expected + 1u) % (uint32_t)DEN_UI_ACCENT_COUNT;
        CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER),
                 DEN_OK);
        CHECK_EQ(router.accent, (den_ui_accent)expected);
    }

    /* The equalizer: five bands, each swept to both rails and back, with the
     * router's mirror of the levels checked after every sweep. */
    router.category = 1u;
    router.category_row = 0u;
    den_ui_settings_select(&router.settings, DEN_UI_ROUTER_ROW_EQUALIZER);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_EQUALIZER);
    for (a = 0u; a < DEN_UI_EQ_BANDS; a++)
    {
        CHECK_EQ(router.equalizer.selected_band, a);
        CHECK_EQ(fire(&router, DEN_UI_INPUT_WHEEL_CW, 200u), DEN_OK);
        CHECK_EQ(router.equalizer.levels_db[a], DEN_UI_EQ_MAX_DB);
        CHECK_EQ(den_ui_router_eq_bands(&router, bands), DEN_OK);
        CHECK_EQ(bands[a], DEN_UI_EQ_MAX_DB);
        CHECK_EQ(den_ui_router_is_eq_custom(&router), 1u);
        CHECK_EQ(fire(&router, DEN_UI_INPUT_WHEEL_CCW, 200u), DEN_OK);
        CHECK_EQ(router.equalizer.levels_db[a], DEN_UI_EQ_MIN_DB);
        CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER),
                 DEN_OK);
    }
    CHECK_EQ(router.equalizer.selected_band, 0u);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);

    /* The two densities this lane implements: compact rows and the 3x2 grid. */
    CHECK_EQ(DEN_UI_ROW, 26u);
    CHECK_EQ(DEN_UI_ROWS, 8u);
    CHECK_EQ(DEN_UI_ALBUMS_PAGE, 6u);
    CHECK(guards_ok());
    return 0;
}

static int test_dirty_rows_are_precise(void)
{
    den_ui_list list;
    uint32_t marked;
    uint16_t old_top;
    uint16_t new_top;
    uint16_t y;
    uint32_t in_old;
    uint32_t in_new;
    uint32_t x;

    reset_frame();

    /* One row drawn is one row marked: a list whose only row is index 3. */
    den_ui_list_init(&list, list_items, 4u);
    den_ui_list_select(&list, 3u);
    list.first = 3u;
    clear_dirty();
    CHECK_EQ(den_ui_list_draw(&frame, &list), DEN_OK);
    CHECK(only_rows_between((uint16_t)DEN_UI_MARGIN,
                            (uint16_t)(DEN_UI_MARGIN + DEN_UI_ROW),
                            &marked) != 0);
    CHECK_EQ(marked, DEN_UI_ROW);

    /* A one-row move, redrawn the way a dirty pass would: the viewport is the
     * old band plus the new band, so nothing else may be marked. */
    reset_frame();
    den_ui_list_init(&list, list_items, STRESS_LIST_COUNT);
    den_ui_list_select(&list, 3u);
    den_ui_list_ensure(&list, DEN_UI_ROWS);
    old_top = (uint16_t)(list.top + (3u * DEN_UI_ROW));
    new_top = (uint16_t)(old_top + DEN_UI_ROW);
    den_ui_frame_set_clip(&frame, 0u, old_top, (uint16_t)DEN_FB_W,
                          (uint16_t)(2u * DEN_UI_ROW));
    clear_dirty();
    den_ui_list_select(&list, 4u);
    CHECK_EQ(den_ui_list_draw(&frame, &list), DEN_OK);
    CHECK(only_rows_between(old_top,
                            (uint16_t)(new_top + DEN_UI_ROW),
                            &marked) != 0);
    CHECK(marked <= (2u * DEN_UI_ROW));
    in_old = 0u;
    in_new = 0u;
    for (y = old_top; y < new_top; y++)
    {
        if (row_is_dirty(y) != 0)
        {
            in_old++;
        }
    }
    for (y = new_top; y < (uint16_t)(new_top + DEN_UI_ROW); y++)
    {
        if (row_is_dirty(y) != 0)
        {
            in_new++;
        }
    }
    CHECK_EQ(in_new, DEN_UI_ROW); /* the mark bar fills the selected band */
    CHECK(in_old > 0u);          /* the old band's text is repainted */

    /* A viewport that cuts a row in the middle: the row's ink above the clip
     * must not mark a row, and no pixel outside the clip may change. */
    reset_frame();
    den_ui_list_init(&list, list_items, STRESS_LIST_COUNT);
    den_ui_list_select(&list, 0u);
    den_ui_frame_set_clip(&frame, 0u, (uint16_t)100u, (uint16_t)DEN_FB_W,
                          (uint16_t)10u);
    for (x = 0u; x < DEN_FB_PIXELS; x++)
    {
        snapshot[x] = guarded.px[x];
    }
    clear_dirty();
    CHECK_EQ(den_ui_list_draw(&frame, &list), DEN_OK);
    CHECK(only_rows_between((uint16_t)100u, (uint16_t)110u, &marked) != 0);
    CHECK(marked > 0u);
    for (y = 0u; y < (uint16_t)DEN_FB_H; y++)
    {
        if ((y < 100u) || (y >= 110u))
        {
            for (x = 0u; x < (uint32_t)DEN_FB_W; x++)
            {
                const uint32_t at = ((uint32_t)y * DEN_FB_W) + x;

                CHECK_EQ(guarded.px[at], snapshot[at]);
            }
        }
    }
    CHECK(guards_ok());
    return 0;
}

static int test_clipped_screens_mark_nothing_outside(void)
{
    den_ui_albums albums;
    den_ui_artists artists;
    uint32_t marked;

    reset_frame();
    den_ui_albums_init(&albums, album_items, STRESS_ALBUM_COUNT);
    den_ui_frame_set_clip(&frame, 0u, (uint16_t)40u, (uint16_t)DEN_FB_W,
                          (uint16_t)60u);
    clear_dirty();
    CHECK_EQ(den_ui_albums_draw(&frame, &albums), DEN_OK);
    CHECK(only_rows_between((uint16_t)40u, (uint16_t)100u, &marked) != 0);
    CHECK(marked > 0u);
    CHECK(guards_ok());

    /* The artists tile field goes through the viewport too, not straight at
     * the framebuffer. */
    reset_frame();
    den_ui_artists_init(&artists, artist_items, STRESS_ARTIST_COUNT);
    den_ui_frame_set_clip(&frame, 0u, (uint16_t)40u, (uint16_t)DEN_FB_W,
                          (uint16_t)60u);
    clear_dirty();
    CHECK_EQ(den_ui_artists_draw(&frame, &artists), DEN_OK);
    CHECK(only_rows_between((uint16_t)40u, (uint16_t)100u, &marked) != 0);
    CHECK(marked > 0u);
    CHECK(guards_ok());
    return 0;
}

static int test_high_count_list_is_stable(void)
{
    static const uint32_t picks[5] = { 0u, 1u, 8191u, 8192u,
                                       STRESS_LIST_COUNT - 1u };
    den_ui_list list;
    uint32_t i;
    int64_t worst = 0;

    reset_frame();
    den_ui_list_init(&list, list_items, STRESS_LIST_COUNT);
    CHECK_EQ(den_ui_list_rows(&frame, list.top), DEN_UI_ROWS);

    for (i = 0u; i < 5u; i++)
    {
        den_ui_list_select(&list, picks[i]);
        den_ui_list_ensure(&list, DEN_UI_ROWS);
        CHECK(list.first <= list.selected);
        CHECK((list.selected - list.first) < DEN_UI_ROWS);
        CHECK_EQ(den_ui_list_draw(&frame, &list), DEN_OK);
        CHECK(guards_ok());
    }

    /* The bottom of a 16,384-row list: the window is the last page and the
     * worst frame is measured, not assumed. */
    den_ui_list_select(&list, STRESS_LIST_COUNT - 1u);
    den_ui_list_ensure(&list, DEN_UI_ROWS);
    CHECK_EQ(list.first, STRESS_LIST_COUNT - DEN_UI_ROWS);
    for (i = 0u; i < 128u; i++)
    {
        int64_t t0 = now_ns();
        int64_t dt;

        CHECK_EQ(den_ui_list_draw(&frame, &list), DEN_OK);
        dt = now_ns() - t0;
        note_frame_time(dt);
        if (dt > worst)
        {
            worst = dt;
        }
        den_ui_list_select(&list, (STRESS_LIST_COUNT - 1u) - i);
        den_ui_list_ensure(&list, DEN_UI_ROWS);
    }
    CHECK(worst < 33000000);
    CHECK(guards_ok());
    return 0;
}

static int test_high_count_album_grid_is_stable(void)
{
    den_ui_albums albums;
    den_ui_artists artists;
    uint32_t i;
    int64_t worst = 0;

    reset_frame();
    den_ui_albums_init(&albums, album_items, STRESS_ALBUM_COUNT);
    albums.count_text = "200000 albums";
    den_ui_albums_select(&albums, STRESS_ALBUM_COUNT - 1u);
    CHECK_EQ(albums.selected, STRESS_ALBUM_COUNT - 1u);
    CHECK(page_shows(albums.selected, albums.first_row, DEN_UI_ALBUMS_COLS,
                     DEN_UI_ALBUMS_ROWS));
    CHECK_EQ(den_ui_albums_draw(&frame, &albums), DEN_OK);
    CHECK(guards_ok());

    for (i = 0u; i < 16u; i++)
    {
        int64_t t0 = now_ns();
        int64_t dt;

        CHECK_EQ(den_ui_albums_draw(&frame, &albums), DEN_OK);
        dt = now_ns() - t0;
        note_frame_time(dt);
        if (dt > worst)
        {
            worst = dt;
        }
        den_ui_albums_move(&albums, -12345);
    }
    CHECK(worst < 33000000);

    /* The artists grid is the same arithmetic with a different page. */
    reset_frame();
    den_ui_artists_init(&artists, artist_items, STRESS_ARTIST_COUNT);
    artists.count_text = "10000 albums";
    den_ui_artists_select(&artists, STRESS_ARTIST_COUNT - 1u);
    CHECK(page_shows(artists.selected, artists.first_row, DEN_UI_ARTISTS_COLS,
                     DEN_UI_ARTISTS_ROWS));
    CHECK_EQ(den_ui_artists_draw(&frame, &artists), DEN_OK);
    CHECK(guards_ok());
    return 0;
}

static int test_extreme_count_arithmetic(void)
{
    den_ui_list list;
    den_ui_albums albums;
    den_ui_artists artists;
    den_ui_settings settings;

    /* The window compares distances now, so the last rows of the index space
     * behave like the first: a visible selection does not move the window. */
    den_ui_list_init(&list, NULL, UINT32_MAX);
    list.selected = UINT32_MAX - 5u;
    list.first = UINT32_MAX - 7u;
    den_ui_list_ensure(&list, DEN_UI_ROWS);
    CHECK_EQ(list.first, UINT32_MAX - 7u);
    den_ui_list_ensure(&list, 4u);
    CHECK_EQ(list.first, UINT32_MAX - 7u);

    /* The last page of a 3x2 grid: a row is three items, so first_idx is
     * 1431655764 * 3 and selected - first_idx is 2; first_row stays. The sum
     * first_idx + page would wrap here and the old loop never terminated. */
    den_ui_albums_init(&albums, NULL, UINT32_MAX);
    albums.selected = UINT32_MAX - 1u;
    albums.first_row = 1431655764u; /* floor((2^32 - 2) / 3) */
    den_ui_albums_move(&albums, 0);
    CHECK_EQ(albums.first_row, 1431655764u);

    den_ui_artists_init(&artists, NULL, UINT32_MAX);
    artists.selected = UINT32_MAX - 1u;
    artists.first_row = 1431655764u;
    den_ui_artists_move(&artists, 0);
    CHECK_EQ(artists.first_row, 1431655764u);

    den_ui_settings_init(&settings, NULL, UINT32_MAX);
    settings.selected = UINT32_MAX - 1u;
    settings.first = UINT32_MAX - 3u;
    den_ui_settings_select(&settings, UINT32_MAX - 1u);
    CHECK_EQ(settings.first, UINT32_MAX - 3u);
    return 0;
}

static const struct den_test_case cases[] = {
    { "wheel bursts clamp and never wrap", test_wheel_bursts },
    { "ladder A to Z to A", test_ladder_a_to_z },
    { "stack depth burst", test_stack_depth_burst },
    { "now playing views and queue carry",
      test_now_playing_views_and_queue },
    { "accent and equalizer bursts", test_accent_and_equalizer_bursts },
    { "dirty rows are precise", test_dirty_rows_are_precise },
    { "clipped screens mark nothing outside",
      test_clipped_screens_mark_nothing_outside },
    { "high count list is stable", test_high_count_list_is_stable },
    { "high count album grid is stable",
      test_high_count_album_grid_is_stable },
    { "extreme count arithmetic", test_extreme_count_arithmetic }
};

int main(void)
{
    int rc;

    fill_library();
    rc = den_test_run("ui_stress", cases,
                      (int)(sizeof(cases) / sizeof(cases[0])));
    printf("ui_stress: worst frame %lu us of the 33000 us budget\n",
           (unsigned long)(stress_worst_frame_ns / 1000));
    return rc;
}
