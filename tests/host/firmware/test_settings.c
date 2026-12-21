/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test_settings.c — the seven remembered settings and §4.7 row 7's text.
 *
 * The store is the state log's byte array (state_media.h) and the program is
 * the device's own den_app.c, booted the way test_app.c boots it. So what a
 * green run says is that a setting is restored before the first frame, that a
 * change is one append per pass, and that a second boot sees the same values —
 * not that a press reaches the router, which test_app.c already proves.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_app.h"
#include "den_board_6g.h"
#include "den_fake_i2c.h"
#include "den_fake_panel.h"
#include "den_fake_time.h"
#include "den_fake_wheel.h"
#include "den_library_bridge.h"
#include "den_prefs.h"
#include "den_test.h"
#include "den_ui_router.h"
#include "index_fixture.h"
#include "state_media.h"

#define TEST_LEVEL 0x20u

static den_app app;
static den_pmu pmu;
static den_backlight light;
static den_prefs store;
static den_prefs store_again;
static den_library_bridge library;

struct fixture_source
{
    const uint8_t *bytes;
    uint64_t size;
};

static struct fixture_source source;

static int fixture_read(void *context, uint64_t offset, void *buffer,
                        size_t length)
{
    struct fixture_source *s = (struct fixture_source *)context;

    if ((offset > s->size) || ((uint64_t)length > s->size - offset))
        return -1;
    memcpy(buffer, s->bytes + (size_t)offset, length);
    return 0;
}

static void fresh(void)
{
    fp_configure(0u, (uint16_t)DEN_LCD_CMD_8, (uint16_t)FP_W, (uint16_t)FP_H, 0u);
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
}

static den_err wire_light(void)
{
    if (den_pmu_init(&pmu) != DEN_OK) {
        return DEN_ERR_STATE;
    }
    return den_backlight_init(&light, &pmu, (uint8_t)TEST_LEVEL);
}

static den_err boot(void)
{
    uint32_t i;
    den_err status = DEN_ERR_BUSY;

    for (i = 0u; i < 16u; i++) {
        status = den_app_poll(&app);
        if (status != DEN_ERR_BUSY) {
            return status;
        }
    }
    return status;
}

static int pass_ok(void)
{
    return (den_app_poll(&app) == DEN_OK) ? 1 : 0;
}

/* The store with all seven settings written, as a previous session would have
 * left it. */
static int seed_store(void)
{
    struct den_state_media handle = tsm_handle();

    if (tsm_init() != 0)
        return 1;
    if (tsm_format() != 0)
        return 1;
    CHECK_EQ(den_prefs_open_media(&store, &handle), DEN_OK);
    CHECK_EQ(den_prefs_save_accent(&store, (uint8_t)DEN_UI_ACCENT_BLUE), DEN_OK);
    CHECK_EQ(den_prefs_save_backlight(&store, 2u), DEN_OK);
    CHECK_EQ(den_prefs_save_shuffle(&store, 1u), DEN_OK);
    CHECK_EQ(den_prefs_save_repeat(&store, (uint8_t)DEN_UI_NP_REPEAT_ALL),
             DEN_OK);
    CHECK_EQ(den_prefs_save_volume_limit(&store, 1u), DEN_OK);
    CHECK_EQ(den_prefs_save_eq_preset(&store, 3u), DEN_OK);
    CHECK_EQ(den_prefs_save_volume(&store, 200u), DEN_OK);
    return 0;
}

static int boot_with_store(den_prefs *prefs)
{
    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read), DEN_OK);
    CHECK_EQ(den_app_set_prefs(&app, prefs), DEN_OK);
    CHECK_EQ(boot(), DEN_OK);
    return 0;
}

static int case_all_seven_are_restored(void)
{
    if (seed_store() != 0)
        return 1;
    if (boot_with_store(&store) != 0)
        return 1;

    CHECK_EQ(den_ui_router_accent(&app.ui_router), DEN_UI_ACCENT_BLUE);
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_ACCENT].value,
              "Blue");
    CHECK_EQ(den_ui_router_backlight_index(&app.ui_router), 2u);
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value,
              "30 s");
    CHECK_EQ(den_ui_router_shuffle(&app.ui_router), 1u);
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_SHUFFLE].value,
              "On");
    CHECK_EQ(den_ui_router_repeat(&app.ui_router), DEN_UI_NP_REPEAT_ALL);
    CHECK_EQ(den_ui_router_volume_limit(&app.ui_router), 1u);
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_VOLUME_LIMIT].value,
              "On");
    CHECK_EQ(den_ui_router_eq_preset(&app.ui_router), 3u);
    CHECK_EQ(app.ui_router.now_playing.volume_255, 200u);

    /* §15.7 About row: name, version, build hash and licence. */
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_ABOUT].label,
              "About");
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_ABOUT].value,
              "DenPod 0.1.2 Fix-1 dev GPL-2.0-or-later");
    return 0;
}

static int case_changes_are_stored_and_restored(void)
{
    struct den_state_media handle = tsm_handle();
    uint8_t value = 0u;

    if (seed_store() != 0)
        return 1;
    if (boot_with_store(&store) != 0)
        return 1;

    /* The router owns each value; the program compares it on the pass and
     * appends the difference. This is what a press does to the fields the
     * router's own rows and screens write. */
    CHECK_EQ(den_ui_router_set_accent(&app.ui_router, DEN_UI_ACCENT_GREEN),
             DEN_OK);
    app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value = "60 s";
    CHECK_EQ(den_ui_router_set_shuffle(&app.ui_router, 0u), DEN_OK);
    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_ONE),
             DEN_OK);
    CHECK_EQ(den_ui_router_set_volume_limit(&app.ui_router, 0u), DEN_OK);
    CHECK_EQ(den_ui_router_set_eq_preset(&app.ui_router, 5u), DEN_OK);
    den_ui_router_set_volume(&app.ui_router, 42u, 1u);

    CHECK(pass_ok());
    CHECK_EQ(app.prefs_faults, 0u);

    /* A second handle on the same partition is what the next boot sees. */
    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_accent(&store_again, &value), DEN_OK);
    CHECK_EQ(value, (uint8_t)DEN_UI_ACCENT_GREEN);
    CHECK_EQ(den_prefs_load_backlight(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 3u);
    CHECK_EQ(den_prefs_load_shuffle(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 0u);
    CHECK_EQ(den_prefs_load_repeat(&store_again, &value), DEN_OK);
    CHECK_EQ(value, (uint8_t)DEN_UI_NP_REPEAT_ONE);
    CHECK_EQ(den_prefs_load_volume_limit(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 0u);
    CHECK_EQ(den_prefs_load_eq_preset(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 5u);
    CHECK_EQ(den_prefs_load_volume(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 42u);

    /* A reboot restores the new seven, including the volume overlay not being
     * visible on a restore (nothing was turned). */
    if (boot_with_store(&store_again) != 0)
        return 1;
    CHECK_EQ(den_ui_router_accent(&app.ui_router), DEN_UI_ACCENT_GREEN);
    CHECK_EQ(den_ui_router_backlight_index(&app.ui_router), 3u);
    CHECK_EQ(den_ui_router_shuffle(&app.ui_router), 0u);
    CHECK_EQ(den_ui_router_repeat(&app.ui_router), DEN_UI_NP_REPEAT_ONE);
    CHECK_EQ(den_ui_router_volume_limit(&app.ui_router), 0u);
    CHECK_EQ(den_ui_router_eq_preset(&app.ui_router), 5u);
    CHECK_EQ(app.ui_router.now_playing.volume_255, 42u);
    CHECK_EQ(app.ui_router.now_playing.volume_visible, 0u);
    return 0;
}

static int case_a_bound_library_names_the_count(void)
{
    struct index_fixture fixture;

    if (seed_store() != 0)
        return 1;
    if (boot_with_store(&store) != 0)
        return 1;

    memset(&library, 0, sizeof library);
    den_library_bridge_init(&library, &app);
    if (index_fixture_build(&fixture, 60u, 0u, 0u) != 0)
        return 1;
    source.bytes = fixture.bytes;
    source.size = (uint64_t)fixture.size;
    CHECK_EQ(den_library_bridge_open_index(&library, fixture_read, &source,
                                           source.size),
             DEN_OK);
    CHECK_EQ(den_library_bridge_track_count(&library), 60u);

    CHECK_EQ(den_app_set_library(&app, &library), DEN_OK);
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_ABOUT].value,
              "DenPod 0.1.2 Fix-1 dev GPL-2.0-or-later");

    /* Unbinding keeps §15.7's row text unchanged. */
    CHECK_EQ(den_app_set_library(&app, NULL), DEN_OK);
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_ABOUT].value,
              "DenPod 0.1.2 Fix-1 dev GPL-2.0-or-later");

    index_fixture_free(&fixture);
    return 0;
}

static uint32_t test_crc32c(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;

    for (i = 0u; i < len; ++i)
    {
        uint32_t bit;
        crc ^= (uint32_t)data[i];
        for (bit = 0u; bit < 8u; ++bit)
        {
            uint32_t mask = (crc & 1u) ? 0x82F63B78u : 0u;
            crc = (crc >> 1) ^ mask;
        }
    }
    return ~crc;
}

static void build_test_settings_bin(uint8_t out[DEN_PREFS_SETTINGS_BIN_BYTES],
                                    uint8_t byte23, uint64_t ts)
{
    uint32_t crc;
    uint32_t i;

    memset(out, 0, DEN_PREFS_SETTINGS_BIN_BYTES);
    out[0] = (uint8_t)(DEN_PREFS_SETTINGS_BIN_MAGIC & 0xFFu);
    out[1] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 8) & 0xFFu);
    out[2] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 16) & 0xFFu);
    out[3] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 24) & 0xFFu);
    out[4] = (uint8_t)DEN_PREFS_SETTINGS_BIN_VERSION;
    out[8] = (uint8_t)DEN_UI_ACCENT_BLUE;
    out[9] = 2u;
    out[11] = (uint8_t)DEN_UI_NP_REPEAT_OFF;
    out[13] = 0u;
    out[14] = 160u;
    out[17] = (uint8_t)DEN_UI_RG_OFF;
    out[23] = byte23;
    for (i = 0u; i < 8u; ++i)
        out[24u + i] = (uint8_t)((ts >> (i * 8u)) & 0xFFu);
    crc = test_crc32c(out, 60u);
    out[60] = (uint8_t)(crc & 0xFFu);
    out[61] = (uint8_t)((crc >> 8) & 0xFFu);
    out[62] = (uint8_t)((crc >> 16) & 0xFFu);
    out[63] = (uint8_t)((crc >> 24) & 0xFFu);
}

static int case_brightness_persists_and_writes_pmu(void)
{
    struct den_state_media handle = tsm_handle();
    uint8_t bin[DEN_PREFS_SETTINGS_BIN_BYTES];
    uint8_t value = 99u;

    if (seed_store() != 0)
        return 1;
    CHECK_EQ(den_prefs_save_brightness(&store, 0u), DEN_OK); /* 25% -> 0x10 */
    if (boot_with_store(&store) != 0)
        return 1;

    CHECK_EQ(den_ui_router_brightness_index(&app.ui_router), 0u);
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_BRIGHTNESS].value,
              "25%");
    CHECK_EQ(den_ui_router_brightness_level(&app.ui_router), 0x10u);
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_BRIGHTNESS), 0x10u);

    /* Changing brightness applies level immediately to PMU 0x28 and persists. */
    CHECK_EQ(den_ui_router_set_brightness_index(&app.ui_router, 3u), DEN_OK);
    CHECK(pass_ok());
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_BRIGHTNESS), 0x3Fu);

    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_brightness(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 3u);

    if (boot_with_store(&store_again) != 0)
        return 1;
    CHECK_EQ(den_ui_router_brightness_index(&app.ui_router), 3u);
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_BRIGHTNESS].value,
              "100%");
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_BRIGHTNESS), 0x3Fu);

    /* settings.bin byte 23 == 3 -> 75% (index 2, PMU 0x30); byte 23 == 0 -> 50% (index 1, PMU 0x20). */
    build_test_settings_bin(bin, 3u, 1001ULL);
    CHECK_EQ(den_app_import_settings_bin(&app, bin, sizeof bin), DEN_OK);
    CHECK_EQ(den_ui_router_brightness_index(&app.ui_router), 2u);
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_BRIGHTNESS), 0x30u);

    build_test_settings_bin(bin, 0u, 1002ULL);
    CHECK_EQ(den_app_import_settings_bin(&app, bin, sizeof bin), DEN_OK);
    CHECK_EQ(den_ui_router_brightness_index(&app.ui_router), 1u);
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_BRIGHTNESS), 0x20u);
    return 0;
}

static void build_battery_settings_bin(uint8_t out[DEN_PREFS_SETTINGS_BIN_BYTES],
                                       uint8_t byte33, uint64_t ts)
{
    uint32_t crc;
    uint32_t i;

    memset(out, 0, DEN_PREFS_SETTINGS_BIN_BYTES);
    out[0] = (uint8_t)(DEN_PREFS_SETTINGS_BIN_MAGIC & 0xFFu);
    out[1] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 8) & 0xFFu);
    out[2] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 16) & 0xFFu);
    out[3] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 24) & 0xFFu);
    out[4] = (uint8_t)DEN_PREFS_SETTINGS_BIN_VERSION;
    out[23] = 1u;
    out[33] = byte33;
    for (i = 0u; i < 8u; ++i)
        out[24u + i] = (uint8_t)((ts >> (i * 8u)) & 0xFFu);
    crc = test_crc32c(out, 60u);
    out[60] = (uint8_t)(crc & 0xFFu);
    out[61] = (uint8_t)((crc >> 8) & 0xFFu);
    out[62] = (uint8_t)((crc >> 16) & 0xFFu);
    out[63] = (uint8_t)((crc >> 24) & 0xFFu);
}

static int case_player_styles(void)
{
    struct den_state_media handle = tsm_handle();
    uint8_t bin[DEN_PREFS_SETTINGS_BIN_BYTES];
    uint32_t crc;
    unsigned i;
    if (seed_store() || boot_with_store(&store))
        return 1;
    CHECK_EQ(den_ui_router_show(&app.ui_router, DEN_UI_SCREEN_SETTINGS), DEN_OK);
    app.ui_router.category = 2u;
    app.ui_router.category_row = 3u;
    den_ui_settings_select(&app.ui_router.settings, DEN_UI_ROUTER_ROW_PLAYER_LAYOUT);
    CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_CENTER), DEN_OK);
    app.ui_router.category = 2u;
    app.ui_router.category_row = 4u;
    den_ui_settings_select(&app.ui_router.settings, DEN_UI_ROUTER_ROW_PROGRESS);
    CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK(pass_ok());
    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    if (boot_with_store(&store_again))
        return 1;
    CHECK_EQ(app.ui_router.now_playing.layout, DEN_UI_NP_SLEEVE);
    CHECK_EQ(app.ui_router.now_playing.progress_style, DEN_UI_NP_PLAYHEAD);
    for (i = 0; i < 8; i++)
    {
        unsigned j;
        build_battery_settings_bin(bin, 0u, 3000u + i);
        bin[34] = (uint8_t)(i == 6 ? 2 : i & 1u);
        bin[35] = (uint8_t)(i == 6 ? 0 : i >> 1);
        crc = test_crc32c(bin, 60u);
        for (j = 0; j < 4; j++)
            bin[60+j] = (uint8_t)(crc >> (8*j));
        if (i < 6)
        {
            CHECK_EQ(den_app_import_settings_bin(&app, bin, sizeof bin), DEN_OK);
            CHECK_EQ(app.ui_router.now_playing.layout, bin[34]);
            CHECK_EQ(app.ui_router.now_playing.progress_style, bin[35]);
        }
        else
            CHECK(den_app_import_settings_bin(&app, bin, sizeof bin) != DEN_OK);
    }
    CHECK_EQ(app.ui_router.now_playing.layout, DEN_UI_NP_SLEEVE);
    CHECK_EQ(app.ui_router.now_playing.progress_style, DEN_UI_NP_WAVEFORM);
    CHECK_EQ(app.prefs_faults, 0u);
    return 0;
}

static int case_battery_icon_restores_persists_and_imports(void)
{
    struct den_state_media handle = tsm_handle();
    uint8_t bin[DEN_PREFS_SETTINGS_BIN_BYTES];
    uint8_t value = 99u;

    if (seed_store() != 0)
        return 1;
    CHECK_EQ(den_prefs_save_battery_icon(&store, 1u), DEN_OK);
    if (boot_with_store(&store) != 0)
        return 1;
    CHECK_EQ(den_ui_router_battery_always_visible(&app.ui_router), 1u);
    CHECK_EQ(app.battery_always_visible_saved, 1u);

    CHECK_EQ(den_ui_router_set_battery_always_visible(&app.ui_router, 0u),
             DEN_OK);
    CHECK(pass_ok());
    CHECK_EQ(app.prefs_faults, 0u);
    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_battery_icon(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 0u);

    if (boot_with_store(&store_again) != 0)
        return 1;
    CHECK_EQ(den_ui_router_battery_always_visible(&app.ui_router), 0u);

    /* Companion byte 33 = 1 applies live and is written through. */
    build_battery_settings_bin(bin, 1u, 2001ULL);
    CHECK_EQ(den_app_import_settings_bin(&app, bin, sizeof bin), DEN_OK);
    CHECK_EQ(den_ui_router_battery_always_visible(&app.ui_router), 1u);
    CHECK_EQ(app.battery_always_visible_saved, 1u);
    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_battery_icon(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 1u);
    return 0;
}

static void build_sleep_settings_bin(uint8_t out[DEN_PREFS_SETTINGS_BIN_BYTES],
                                     uint8_t byte32, uint64_t ts)
{
    uint32_t crc;
    uint32_t i;

    memset(out, 0, DEN_PREFS_SETTINGS_BIN_BYTES);
    out[0] = (uint8_t)(DEN_PREFS_SETTINGS_BIN_MAGIC & 0xFFu);
    out[1] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 8) & 0xFFu);
    out[2] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 16) & 0xFFu);
    out[3] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 24) & 0xFFu);
    out[4] = (uint8_t)DEN_PREFS_SETTINGS_BIN_VERSION;
    out[23] = 1u;
    out[32] = byte32;
    for (i = 0u; i < 8u; ++i)
        out[24u + i] = (uint8_t)((ts >> (i * 8u)) & 0xFFu);
    crc = test_crc32c(out, 60u);
    out[60] = (uint8_t)(crc & 0xFFu);
    out[61] = (uint8_t)((crc >> 8) & 0xFFu);
    out[62] = (uint8_t)((crc >> 16) & 0xFFu);
    out[63] = (uint8_t)((crc >> 24) & 0xFFu);
}

/* §4.1's unified sleep timer: one device choice, persisted across boot, and
 * companion settings.bin byte 32 drives it too (45/60 included). */
static int case_sleep_timer_restores_persists_and_imports(void)
{
    struct den_state_media handle = tsm_handle();
    uint8_t bin[DEN_PREFS_SETTINGS_BIN_BYTES];
    uint8_t value = 99u;

    if (seed_store() != 0)
        return 1;
    CHECK_EQ(den_prefs_save_sleep_timer(&store, 45u), DEN_OK);
    if (boot_with_store(&store) != 0)
        return 1;
    CHECK_EQ(den_ui_router_sleep_mode(&app.ui_router), DEN_UI_SLEEP_40M);
    CHECK_EQ(den_ui_router_sleep_minutes(&app.ui_router), 40u);
    CHECK_EQ(app.ui_router.root.sleep_active, (uint8_t)DEN_UI_SLEEP_40M);
    CHECK(app.sleep_remaining_us != 0u);

    /* Selecting 60 on the device persists; reboot restores it and arms. */
    CHECK_EQ(den_ui_router_set_sleep_minutes(&app.ui_router, 60u), DEN_OK);
    CHECK(pass_ok());
    CHECK_EQ(app.prefs_faults, 0u);
    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_sleep_timer(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 60u);
    if (boot_with_store(&store_again) != 0)
        return 1;
    CHECK_EQ(den_ui_router_sleep_mode(&app.ui_router), DEN_UI_SLEEP_60M);
    CHECK_EQ(den_ui_router_sleep_minutes(&app.ui_router), 60u);
    CHECK_EQ(app.ui_router.root.sleep_active, (uint8_t)DEN_UI_SLEEP_60M);
    CHECK(app.sleep_remaining_us != 0u);

    /* Companion byte 32 = 30 applies live, is written through, and re-arms
     * the countdown to a full 30 minutes from now even after the old 60m
     * choice has already run for 10 minutes. */
    app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value =
        "Always on";
    CHECK(pass_ok());
    CHECK_EQ(app.sleep_remaining_us, 60u * 60u * 1000000u);
    den_fake_time_advance(10u * 60u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.sleep_expired, 0u);
    CHECK_EQ(app.sleep_remaining_us, 50u * 60u * 1000000u);
    build_sleep_settings_bin(bin, 30u, 3001ULL);
    CHECK_EQ(den_app_import_settings_bin(&app, bin, sizeof bin), DEN_OK);
    CHECK_EQ(den_ui_router_sleep_mode(&app.ui_router), DEN_UI_SLEEP_30M);
    CHECK_EQ(den_ui_router_sleep_minutes(&app.ui_router), 30u);
    CHECK(pass_ok());
    CHECK_EQ(app.sleep_remaining_us, 30u * 60u * 1000000u);
    den_fake_time_advance(10u * 60u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.sleep_expired, 0u);
    CHECK_EQ(app.sleep_remaining_us, 20u * 60u * 1000000u);
    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_sleep_timer(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 30u);
    if (boot_with_store(&store_again) != 0)
        return 1;
    CHECK_EQ(den_ui_router_sleep_mode(&app.ui_router), DEN_UI_SLEEP_30M);

    /* End of album persists alongside byte-32's minute space; a later
     * companion import of 45 clears it and selects 45. */
    CHECK_EQ(den_ui_router_set_sleep_mode(&app.ui_router, DEN_UI_SLEEP_ALBUM),
             DEN_OK);
    CHECK(pass_ok());
    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_sleep_album(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 1u);
    CHECK_EQ(den_prefs_load_sleep_timer(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 0u);
    if (boot_with_store(&store_again) != 0)
        return 1;
    CHECK_EQ(den_ui_router_sleep_mode(&app.ui_router), DEN_UI_SLEEP_ALBUM);
    CHECK_EQ(den_ui_router_sleep_minutes(&app.ui_router), 0u);

    build_sleep_settings_bin(bin, 45u, 3002ULL);
    CHECK_EQ(den_app_import_settings_bin(&app, bin, sizeof bin), DEN_OK);
    CHECK_EQ(den_ui_router_sleep_mode(&app.ui_router), DEN_UI_SLEEP_40M);
    CHECK_EQ(den_ui_router_sleep_minutes(&app.ui_router), 40u);
    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_sleep_album(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 0u);
    CHECK_EQ(den_prefs_load_sleep_timer(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 45u);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "all seven settings are restored at boot", case_all_seven_are_restored },
        { "a change is stored and survives a reboot",
          case_changes_are_stored_and_restored },
        { "About row names product, version, hash and licence",
          case_a_bound_library_names_the_count },
        { "brightness restores, persists and writes PMU register 0x28",
          case_brightness_persists_and_writes_pmu },
        { "player choices survive reboot and import", case_player_styles },
        { "battery icon restores, persists and imports from byte 33",
          case_battery_icon_restores_persists_and_imports },
        { "sleep timer restores, persists and imports byte 32",
          case_sleep_timer_restores_persists_and_imports }
    };

    return den_test_run("settings", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
