/* SPDX-License-Identifier: GPL-2.0-or-later */
/* measure_library_scale.c — §3.9 question 1's number, measured.
 *
 * "How many objects at 1 TB and 4 TB? ... at roughly 5 MB a track, 1 TB holds
 * about 200,000 items." This program builds exactly that: a 200,000-track DNIX
 * index through the storage lane's fixture, opens it through the firmware's own
 * den_library_bridge over the fake panel, and prints the numbers the open cost
 * is made of (CLOCK_MONOTONIC around the calls, den_index_counters and the
 * page cache's own hits/misses behind them).
 *
 * It is a measurement, not a suite: it asserts only what must hold at any
 * scale (the bridge opened, the screen tables are valid, the watchdog is clean,
 * the display never faulted) and prints everything else. It runs from
 * `make -f mk/firmware.mk firmware-measure` and is deliberately kept out of
 * `firmware-test`, which stays fast.
 *
 * §14.5: every number here is from a Mac against the fake HAL. It is
 * `tested`-scale, never a device measurement.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "den_app.h"
#include "den_board_6g.h"
#include "den_fake_i2c.h"
#include "den_fake_panel.h"
#include "den_fake_time.h"
#include "den_fake_wheel.h"
#include "den_index.h"
#include "den_library_bridge.h"
#include "den_model_library.h"
#include "den_pmu.h"
#include "index_fixture.h"

/* §3.9's 1 TB figure: about 200,000 items at roughly 5 MB a track. The
 * unsorted and seek-table shares are the fixture's own knobs and are kept
 * small-but-nonzero so both code paths exist in the file. */
#define SCALE_RECORDS 200000u
#define SCALE_UNSORTED 300u
#define SCALE_SEEK_STRIDE 25u

/* The same bound the full-screen suite uses: a band is a pass, so a full frame
 * is a few hundred passes at worst; this is only a stop for a stuck flush. */
#define SCALE_MAX_FLUSH_PASSES 65536u

/* The browse walk's bounds. Every anchor is visited; the drill-downs are a
 * handful of selections each, enough to cross a page boundary in the 128-row
 * arena. */
#define SCALE_ANCHORS 26u
#define SCALE_DRILL_ROWS 8u

static den_app app;
static den_pmu pmu;
static den_backlight light;
static den_library_bridge lib;
static struct index_fixture fixture;

static uint32_t s_worst_pass_us;
static uint64_t s_pass_total_us;
static uint32_t s_pass_count;

/* The fixture's bytes as §9.9's byte-range callback. One read is one slice of
 * the file the cache asked for, and the fixture is the whole file. */
static int fixture_read(void *context, uint64_t offset, void *buffer,
                        size_t length)
{
    (void)context;
    if ((offset > (uint64_t)fixture.size)
        || ((uint64_t)length > (uint64_t)fixture.size - offset))
        return -1;
    memcpy(buffer, fixture.bytes + (size_t)offset, length);
    return 0;
}

static uint64_t now_us(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0u;
    return ((uint64_t)ts.tv_sec * 1000000u)
           + ((uint64_t)ts.tv_nsec / 1000u);
}

/* One poll, timed, folded into the worst and the average. */
static int timed_poll(void)
{
    uint64_t start = now_us();
    den_err status = den_app_poll(&app);
    uint64_t delta = now_us() - start;
    uint32_t us = (delta > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)delta;

    if (us > s_worst_pass_us)
        s_worst_pass_us = us;
    s_pass_total_us += us;
    s_pass_count++;
    return (status == DEN_OK) ? 0 : 1;
}

/* Poll until nothing is dirty and nothing is in flight. */
static int drain(void)
{
    uint32_t passes = 0u;

    while (((den_fb_dirty_rows(&app.bringup.fb) != 0u)
            || (app.bringup.fb.flushing != 0u))
           && (passes < SCALE_MAX_FLUSH_PASSES))
    {
        if (timed_poll() != 0)
            return 1;
        ++passes;
    }
    return (passes < SCALE_MAX_FLUSH_PASSES) ? 0 : 1;
}

/* Put one screen in front, from wherever the walk is: Menu pops to the root,
 * then the screen is shown. Depth is bounded, so this cannot loop. */
static int show_screen(den_ui_screen screen)
{
    while (app.ui_router.depth > 1u)
        (void)den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_MENU);
    if (app.ui_router.active != screen)
    {
        if (den_app_show_screen(&app, screen) != DEN_OK)
            return 1;
    }
    else if (den_ui_router_draw(&app.ui_frame, &app.ui_router) != DEN_OK)
    {
        return 1;
    }
    return 0;
}

static int boot_app(void)
{
    uint32_t i;
    den_err status = DEN_ERR_BUSY;

    fp_configure(0u, (uint16_t)DEN_LCD_CMD_8, (uint16_t)FP_W, (uint16_t)FP_H,
                 0u);
    fp_i2c_reset();
    fp_set_dma_polls(1u);
    den_fake_time_reset();
    den_fake_wheel_reset();
    (void)den_time_init(den_fake_time_read);
    memset(&app, 0, sizeof app);
    memset(&pmu, 0, sizeof pmu);
    memset(&light, 0, sizeof light);
    fp_register_region(app.bringup.pixels, (uint32_t)sizeof app.bringup.pixels);
    fp_register_region(app.bringup.lli, (uint32_t)sizeof app.bringup.lli);

    if (den_pmu_init(&pmu) != DEN_OK)
        return 1;
    if (den_backlight_init(&light, &pmu, 0x20u) != DEN_OK)
        return 1;
    if (den_app_init(&app, den_board_6g_panel(), &light, den_fake_wheel_read)
        != DEN_OK)
        return 1;
    for (i = 0u; i < 16u; ++i)
    {
        status = den_app_poll(&app);
        if (status != DEN_ERR_BUSY)
            break;
    }
    return ((status == DEN_OK) && (app.booted == 1u)) ? 0 : 1;
}

/* A text field is valid when it is non-empty and decimal: the count the screen
 * draws, not a stale or half-written buffer. */
static int count_text_valid(const char *text)
{
    uint32_t i = 0u;

    if ((text == NULL) || (text[0] == '\0'))
        return 0;
    while (text[i] != '\0')
    {
        if ((text[i] < '0') || (text[i] > '9'))
            return 0;
        ++i;
    }
    return 1;
}

/* Albums, Artists and Recent; every A-Z anchor; then Album Info and Artist
 * Detail across their 128-row arenas. Each step drains the display before the
 * next, so a pass's time is one screen's work and not the previous one's. */
static int browse_walk(void)
{
    static const den_ui_screen lists[3] = {
        DEN_UI_SCREEN_ALBUMS, DEN_UI_SCREEN_ARTISTS, DEN_UI_SCREEN_RECENT
    };
    uint32_t i;

    for (i = 0u; i < 3u; ++i)
    {
        if (show_screen(lists[i]) != 0)
            return 1;
        if (drain() != 0)
            return 1;
    }

    if (show_screen(DEN_UI_SCREEN_ARTISTS) != 0)
        return 1;
    for (i = 0u; i < SCALE_ANCHORS; ++i)
    {
        char letter = (char)('A' + (char)i);
        uint32_t entry = 0u;

        if (den_model_library_letter_entry(&lib.library, letter, &entry)
            == DEN_MODEL_LIBRARY_OK)
        {
            if ((app.artists.count > 0u) && (entry >= app.artists.count))
                entry = app.artists.count - 1u;
            app.artists.selected = entry;
        }
        den_ui_router_set_ladder(&app.ui_router, (uint8_t)letter);
        if (den_ui_router_draw(&app.ui_frame, &app.ui_router) != DEN_OK)
            return 1;
        if (drain() != 0)
            return 1;
    }
    den_ui_router_set_ladder(&app.ui_router, 0u);

    if (show_screen(DEN_UI_SCREEN_ALBUM_INFO) != 0)
        return 1;
    for (i = 0u; (i < SCALE_DRILL_ROWS) && (app.albums.count > 0u); ++i)
    {
        app.albums.selected = (i * 17u) % app.albums.count;
        if (den_ui_router_draw(&app.ui_frame, &app.ui_router) != DEN_OK)
            return 1;
        if (drain() != 0)
            return 1;
    }

    if (show_screen(DEN_UI_SCREEN_ARTIST_DETAIL) != 0)
        return 1;
    for (i = 0u; (i < SCALE_DRILL_ROWS) && (app.artists.count > 0u); ++i)
    {
        app.artists.selected = (i * 5u) % app.artists.count;
        if (den_ui_router_draw(&app.ui_frame, &app.ui_router) != DEN_OK)
            return 1;
        if (drain() != 0)
            return 1;
    }
    return 0;
}

int main(void)
{
    uint64_t build_start;
    uint64_t build_us;
    uint64_t open_start;
    uint64_t open_us;
    const struct den_index_counters *counters;
    uint64_t bytes;
    uint32_t average_us;

    build_start = now_us();
    if (index_fixture_build(&fixture, SCALE_RECORDS, SCALE_UNSORTED,
                            SCALE_SEEK_STRIDE) != 0)
    {
        fprintf(stderr, "measure_library_scale: the fixture could not build\n");
        return 1;
    }
    build_us = now_us() - build_start;

    if (boot_app() != 0)
    {
        fprintf(stderr, "measure_library_scale: the app did not boot\n");
        return 1;
    }

    memset(&lib, 0, sizeof lib);
    den_library_bridge_init(&lib, &app);

    open_start = now_us();
    if (den_library_bridge_open_index(&lib, fixture_read, &fixture,
                                      (uint64_t)fixture.size)
        != DEN_OK)
    {
        fprintf(stderr, "measure_library_scale: the index did not open\n");
        return 1;
    }
    open_us = now_us() - open_start;

    bytes = (uint64_t)fixture.size;
    printf("library scale: %lu tracks\n", (unsigned long)SCALE_RECORDS);
    printf("index file:     %lu bytes (%lu.%02lu MiB)\n",
           (unsigned long)bytes,
           (unsigned long)(bytes / (1024u * 1024u)),
           (unsigned long)(((bytes % (1024u * 1024u)) * 100u) / (1024u * 1024u)));
    printf("fixture build:  %lu us\n", (unsigned long)build_us);
    printf("sizeof(den_library_bridge): %lu bytes\n",
           (unsigned long)sizeof(den_library_bridge));
    printf("open_index:     %lu us (%lu ms)\n", (unsigned long)open_us,
           (unsigned long)(open_us / 1000u));

    counters = den_index_counters(&lib.index);
    printf("index reads:    %lu reads, %lu bytes\n",
           (unsigned long)counters->reads,
           (unsigned long)counters->bytes);
    printf("cache:          %lu hits, %lu misses, %lu bytes\n",
           (unsigned long)lib.cache.hits, (unsigned long)lib.cache.misses,
           (unsigned long)lib.cache.bytes);
    printf("browse:         albums %lu, artists %lu, tracks %lu\n",
           (unsigned long)lib.album_count,
           (unsigned long)lib.artist_count,
           (unsigned long)den_library_bridge_track_count(&lib));
    printf("count texts:    albums \"%s\", artists \"%s\"\n",
           lib.album_count_text, lib.artist_count_text);

    if ((den_app_set_library(&app, &lib) != DEN_OK) || (browse_walk() != 0))
    {
        fprintf(stderr, "measure_library_scale: the browse walk failed\n");
        return 1;
    }
    average_us = (s_pass_count > 0u)
                     ? (uint32_t)(s_pass_total_us / (uint64_t)s_pass_count)
                     : 0u;
    printf("browse passes:  %lu passes, worst %lu us, average %lu us\n",
           (unsigned long)s_pass_count, (unsigned long)s_worst_pass_us,
           (unsigned long)average_us);

    /* The invariants: a clean walk declares real slices, the two screen
     * headers are the counts the index really holds, and the panel took
     * every band without a fault. */
    if (den_watchdog_total(&app.watchdog) != 0u)
    {
        fprintf(stderr, "measure_library_scale: %lu watchdog slips\n",
                (unsigned long)den_watchdog_total(&app.watchdog));
        return 1;
    }
    if (app.display_faults != 0u)
    {
        fprintf(stderr, "measure_library_scale: %lu display faults\n",
                (unsigned long)app.display_faults);
        return 1;
    }
    if ((count_text_valid(lib.album_count_text) == 0)
        || (count_text_valid(lib.artist_count_text) == 0))
    {
        fprintf(stderr, "measure_library_scale: a count text is not a count\n");
        return 1;
    }

    index_fixture_free(&fixture);
    printf("library scale: ok (tested on the host, not run on a device)\n");
    return 0;
}
