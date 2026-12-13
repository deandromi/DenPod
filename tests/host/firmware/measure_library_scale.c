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
#include <stdlib.h>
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
static uint32_t s_fixture_reads;

static int fixture_read(void *context, uint64_t offset, void *buffer,
                        size_t length)
{
    (void)context;
    ++s_fixture_reads;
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


/* --- the v1.1 scale fixture --------------------------------------------------
 *
 * The legacy fixture's 200,000 records, re-read as a v1.1 file whose truths
 * are the Wave 3A numbers: 20,000 albums (album 0 carries 500 tracks, the
 * 490 albums after #19,509 carry 9, the rest 10), 5,000 artists of 40 tracks
 * (artist names "Xrtist NNNNN" with X by artist id, artist order sorted by
 * that name), album order the identity (album ids are monotonic in record
 * order), and the four appended directory regions written from those same
 * mappings. Everything the reader checks is derived here from the mapping,
 * not copied from the reader. */
#define SCALE_ALBUMS 20000u
#define SCALE_ARTISTS 5000u
#define SCALE_BIG_ALBUM_TRACKS 500u
#define SCALE_FULL_ALBUMS_END 19510u /* albums [1, 19510) carry 10 tracks */

static void sc_put32(uint8_t *at, uint32_t v)
{
    at[0] = (uint8_t)v;
    at[1] = (uint8_t)(v >> 8);
    at[2] = (uint8_t)(v >> 16);
    at[3] = (uint8_t)(v >> 24);
}

static void sc_put64(uint8_t *at, uint64_t v)
{
    sc_put32(at, (uint32_t)v);
    sc_put32(at + 4, (uint32_t)(v >> 32));
}

static uint64_t sc_header64(const uint8_t *file, uint32_t at)
{
    uint64_t v = 0u;
    uint32_t i;

    for (i = 0u; i < 8u; ++i)
        v |= (uint64_t)file[at + i] << (i * 8u);
    return v;
}

static uint32_t sc_album_of(uint32_t i)
{
    uint32_t p;

    if (i < SCALE_BIG_ALBUM_TRACKS)
        return 0u;
    p = i - SCALE_BIG_ALBUM_TRACKS;
    if (p < (SCALE_FULL_ALBUMS_END - 1u) * 10u)
        return 1u + p / 10u;
    return SCALE_FULL_ALBUMS_END + (p - (SCALE_FULL_ALBUMS_END - 1u) * 10u) / 9u;
}

static uint32_t sc_album_first(uint32_t album)
{
    if (album == 0u)
        return 0u;
    if (album < SCALE_FULL_ALBUMS_END)
        return SCALE_BIG_ALBUM_TRACKS + (album - 1u) * 10u;
    return SCALE_BIG_ALBUM_TRACKS + (SCALE_FULL_ALBUMS_END - 1u) * 10u
           + (album - SCALE_FULL_ALBUMS_END) * 9u;
}

static uint32_t sc_album_tracks(uint32_t album)
{
    if (album == 0u)
        return SCALE_BIG_ALBUM_TRACKS;
    return (album < SCALE_FULL_ALBUMS_END) ? 10u : 9u;
}

static int sc_patch_v11(struct index_fixture *fx)
{
    uint8_t *bytes = fx->bytes;
    uint64_t records_off = sc_header64(bytes, 24);
    uint64_t text_off = sc_header64(bytes, 32);
    uint64_t orders_off = sc_header64(bytes, 40);
    uint32_t *artist_order =
        (uint32_t *)(bytes + orders_off);
    uint32_t *album_order =
        (uint32_t *)(bytes + orders_off + (size_t)SCALE_RECORDS * 4u);
    uint32_t format_counts[7] = { 0 };
    uint64_t artist_dir_off = (uint64_t)fx->size;
    uint64_t album_dir_off =
        artist_dir_off + (uint64_t)SCALE_ARTISTS * DEN_INDEX_ARTIST_DIR_BYTES;
    uint64_t artist_albums_off =
        album_dir_off + (uint64_t)SCALE_ALBUMS * DEN_INDEX_ALBUM_DIR_BYTES;
    uint64_t hash_off =
        artist_albums_off + (uint64_t)SCALE_ALBUMS * DEN_INDEX_ARTIST_ALBUM_BYTES;
    size_t new_size =
        (size_t)(hash_off + (uint64_t)SCALE_RECORDS * DEN_INDEX_HASH_ENTRY_BYTES);
    uint32_t pos = 0u;
    uint32_t cum = 0u;
    uint32_t i;
    uint32_t k;

    for (i = 0u; i < SCALE_RECORDS; ++i)
    {
        uint8_t *rec = bytes + records_off + (size_t)i * DEN_INDEX_RECORD_BYTES;
        uint32_t artist = i / 40u;
        uint32_t artist_off = (uint32_t)rec[12]
                              | ((uint32_t)rec[13] << 8)
                              | ((uint32_t)rec[14] << 16)
                              | ((uint32_t)rec[15] << 24);
        char name[16];

        sc_put32(rec + 44, sc_album_of(i));
        sc_put32(rec + 48, artist);
        (void)snprintf(name, sizeof name, "%crtist %05u",
                       (char)('A' + (char)(artist % 26u)), artist);
        memcpy(bytes + text_off + artist_off, name, 13u);
        album_order[i] = i;
        ++format_counts[rec[38]];
    }
    for (k = 0u; k < 26u; ++k)
    {
        uint32_t a;

        for (a = k; a < SCALE_ARTISTS; a += 26u)
        {
            uint32_t r;

            for (r = 0u; r < 40u; ++r)
                artist_order[pos++] = a * 40u + r;
        }
    }
    if (pos != SCALE_RECORDS)
        return -1;
    /* Anchors over the name-sorted artist order: bucket L starts where its
     * artists' runs start; the digit bucket is empty at the end. */
    cum = 0u;
    for (k = 0u; k < 26u; ++k)
    {
        uint32_t artists_here = 0u;
        uint32_t a;

        for (a = k; a < SCALE_ARTISTS; a += 26u)
            ++artists_here;
        sc_put32(bytes + sc_header64(bytes, 48) + k * 8u, cum);
        sc_put32(bytes + sc_header64(bytes, 48) + k * 8u + 4u,
                 artists_here * 40u);
        cum += artists_here * 40u;
    }
    sc_put32(bytes + sc_header64(bytes, 48) + 26u * 8u, cum);
    sc_put32(bytes + sc_header64(bytes, 48) + 26u * 8u + 4u, 0u);

    bytes = (uint8_t *)realloc(bytes, new_size);
    if (bytes == NULL)
        return -1;
    memset(bytes + fx->size, 0, new_size - fx->size);
    fx->bytes = bytes;
    fx->size = new_size;

    sc_put32(bytes + 76, DEN_INDEX_HEADER_FLAG_DIRS);
    sc_put32(bytes + 128, SCALE_ARTISTS);
    sc_put32(bytes + 132, SCALE_ALBUMS);
    for (k = 0u; k < 7u; ++k)
        sc_put32(bytes + 136u + k * 4u, format_counts[k]);
    sc_put64(bytes + 168, artist_dir_off);
    sc_put64(bytes + 176, (uint64_t)SCALE_ARTISTS * DEN_INDEX_ARTIST_DIR_BYTES);
    sc_put64(bytes + 184, album_dir_off);
    sc_put64(bytes + 192, (uint64_t)SCALE_ALBUMS * DEN_INDEX_ALBUM_DIR_BYTES);
    sc_put64(bytes + 200, artist_albums_off);
    sc_put64(bytes + 208, (uint64_t)SCALE_ALBUMS * DEN_INDEX_ARTIST_ALBUM_BYTES);
    sc_put64(bytes + 216, hash_off);
    sc_put64(bytes + 224, (uint64_t)SCALE_RECORDS * DEN_INDEX_HASH_ENTRY_BYTES);

    cum = 0u;
    pos = 0u;
    for (k = 0u; k < 26u; ++k)
    {
        uint32_t a;

        for (a = k; a < SCALE_ARTISTS; a += 26u)
        {
            uint8_t *at = bytes + artist_dir_off
                          + (uint64_t)pos * DEN_INDEX_ARTIST_DIR_BYTES;

            sc_put32(at, cum);
            sc_put32(at + 4, 40u);
            sc_put32(at + 8, a);
            sc_put32(at + 12, a * 40u);
            cum += 40u;
            ++pos;
        }
    }
    for (k = 0u; k < SCALE_ALBUMS; ++k)
    {
        uint8_t *at = bytes + album_dir_off
                      + (uint64_t)k * DEN_INDEX_ALBUM_DIR_BYTES;
        uint32_t first = sc_album_first(k);

        sc_put32(at, first);
        sc_put32(at + 4, sc_album_tracks(k));
        sc_put32(at + 8, k);
        sc_put32(at + 12, first / 40u);
        sc_put32(at + 16, first);
    }
    for (k = 0u; k < SCALE_ALBUMS; ++k)
    {
        uint8_t *at = bytes + artist_albums_off
                      + (uint64_t)k * DEN_INDEX_ARTIST_ALBUM_BYTES;

        sc_put32(at, sc_album_first(k) / 40u);
        sc_put32(at + 4, k);
    }
    for (i = 0u; i < SCALE_RECORDS; ++i)
    {
        uint8_t *at = bytes + hash_off
                      + (uint64_t)i * DEN_INDEX_HASH_ENTRY_BYTES;

        sc_put64(at, 0x100000000ull + 0x1000u + i);
        sc_put32(at + 8, i);
    }
    return 0;
}

/* The Wave 3A scale claims, checked after the browse walk: the last album
 * and artist open behind their windows, and track #499 of the big album is
 * reachable through the copy accessor. */
static int scale_checks(void)
{
    den_model_track out[2];
    den_model_track expected = DEN_MODEL_TRACK_NONE;
    struct den_model_library_entry entry;
    uint32_t first = 0u;
    uint32_t count = 0u;
    uint32_t global = 0u;

    if ((lib.album_count != SCALE_ALBUMS)
        || (lib.artist_count != SCALE_ARTISTS)
        || (app.albums.count != SCALE_ALBUMS)
        || (app.artists.count != SCALE_ARTISTS))
    {
        fprintf(stderr, "scale: counts are not %u albums / %u artists\n",
                SCALE_ALBUMS, SCALE_ARTISTS);
        return 1;
    }
    /* Enter through Albums so Album Info's selection is albums.selected,
     * not a stale Artist Detail row from the browse walk. */
    app.ui_router.active = DEN_UI_SCREEN_ALBUMS;
    (void)den_library_bridge_service(&lib);
    app.ui_router.active = DEN_UI_SCREEN_ALBUM_INFO;
    app.albums.selected = 0u;
    (void)den_library_bridge_service(&lib);
    if (den_library_bridge_album_track_count(&lib) != SCALE_BIG_ALBUM_TRACKS)
    {
        fprintf(stderr, "scale: the big album is not %u tracks\n",
                SCALE_BIG_ALBUM_TRACKS);
        return 1;
    }
    if (den_library_bridge_copy_album_tracks(&lib, 499u, out, 2u) != 1u)
    {
        fprintf(stderr, "scale: track 499 of the big album did not copy\n");
        return 1;
    }
    if (den_model_library_order_track(&lib.library,
                                     DEN_MODEL_LIBRARY_ORDER_ALBUM, 499u,
                                     &expected) != DEN_MODEL_LIBRARY_OK
        || (out[0] != expected))
    {
        fprintf(stderr, "scale: track 499 is the wrong track\n");
        return 1;
    }
    den_ui_albums_select(&app.albums, SCALE_ALBUMS - 1u);
    app.ui_router.active = DEN_UI_SCREEN_ALBUMS;
    (void)den_library_bridge_service(&lib);
    if ((app.albums.items_base > SCALE_ALBUMS - 1u)
        || (SCALE_ALBUMS - 1u
            >= app.albums.items_base + app.albums.items_window)
        || (app.albums.items[SCALE_ALBUMS - 1u - app.albums.items_base].title
            == NULL))
    {
        fprintf(stderr, "scale: album %u is outside its window\n",
                SCALE_ALBUMS - 1u);
        return 1;
    }
    app.ui_router.active = DEN_UI_SCREEN_ALBUM_INFO;
    (void)den_library_bridge_service(&lib);
    if ((lib.album_loaded_index != SCALE_ALBUMS - 1u)
        || (den_library_bridge_album_track_count(&lib) != 9u))
    {
        fprintf(stderr, "scale: album %u did not drill down\n",
                SCALE_ALBUMS - 1u);
        return 1;
    }
    den_ui_artists_select(&app.artists, SCALE_ARTISTS - 1u);
    app.ui_router.active = DEN_UI_SCREEN_ARTISTS;
    (void)den_library_bridge_service(&lib);
    if ((app.artists.items_base > SCALE_ARTISTS - 1u)
        || (SCALE_ARTISTS - 1u
            >= app.artists.items_base + app.artists.items_window))
    {
        fprintf(stderr, "scale: artist %u is outside its window\n",
                SCALE_ARTISTS - 1u);
        return 1;
    }
    app.ui_router.active = DEN_UI_SCREEN_ARTIST_DETAIL;
    (void)den_library_bridge_service(&lib);
    if (lib.artist_loaded_index != SCALE_ARTISTS - 1u)
    {
        fprintf(stderr, "scale: artist %u did not drill down\n",
                SCALE_ARTISTS - 1u);
        return 1;
    }
    if (den_model_library_artist_at(&lib.library, SCALE_ARTISTS - 1u, &entry)
        != DEN_MODEL_LIBRARY_OK)
        return 1;
    if (den_model_library_artist_album_count(&lib.library, entry.id, &first,
                                             &count) != DEN_MODEL_LIBRARY_OK
        || (app.artist_detail.album_count != count) || (count == 0u))
    {
        fprintf(stderr, "scale: artist %u album count disagrees\n",
                SCALE_ARTISTS - 1u);
        return 1;
    }
    if (den_model_library_artist_album_at(&lib.library,
                                          first + count - 1u, &global, &entry)
        != DEN_MODEL_LIBRARY_OK)
        return 1;
    den_ui_artist_detail_select(&app.artist_detail, count - 1u);
    app.ui_router.active = DEN_UI_SCREEN_ARTIST_DETAIL;
    (void)den_library_bridge_service(&lib);
    if ((app.artist_detail.albums_base > count - 1u)
        || (count - 1u >= app.artist_detail.albums_base
                            + app.artist_detail.albums_window)
        || (lib.artist_album_global[count - 1u
                                    - app.artist_detail.albums_base]
            != global))
    {
        fprintf(stderr, "scale: last artist album row joined wrong\n");
        return 1;
    }
    printf("scale checks:  album %u, artist %u and track 499 all reached\n",
           SCALE_ALBUMS - 1u, SCALE_ARTISTS - 1u);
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
        (void)den_library_bridge_service(&lib);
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
        (void)den_library_bridge_service(&lib);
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
        (void)den_library_bridge_service(&lib);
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
    if (sc_patch_v11(&fixture) != 0)
    {
        fprintf(stderr, "measure_library_scale: the v1.1 patch failed\n");
        return 1;
    }
    s_fixture_reads = 0u;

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
    printf("open bypass:    %lu reads (header + anchors)\n",
           (unsigned long)counters->bypass_reads);
    printf("fixture reads:  %lu callback reads during open_index\n",
           (unsigned long)s_fixture_reads);
    if (counters->bypass_reads >= 10u)
    {
        fprintf(stderr, "measure_library_scale: open bypass reads >= 10\n");
        return 1;
    }
    if (counters->reads >= 12195u)
    {
        fprintf(stderr, "measure_library_scale: open reads >= 12195\n");
        return 1;
    }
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
    if (scale_checks() != 0)
        return 1;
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
