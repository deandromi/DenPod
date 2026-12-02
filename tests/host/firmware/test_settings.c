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

    /* §4.7 row 7 before a library is bound: the version alone. */
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_ABOUT].value,
              "0.1.0");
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
              "0.1.0 - 60 trk");

    /* Unbinding puts the version back and nothing else: the row is the
     * program's, and a library that closes is not a failure. */
    CHECK_EQ(den_app_set_library(&app, NULL), DEN_OK);
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_ABOUT].value,
              "0.1.0");

    index_fixture_free(&fixture);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "all seven settings are restored at boot", case_all_seven_are_restored },
        { "a change is stored and survives a reboot",
          case_changes_are_stored_and_restored },
        { "a bound library names the track count",
          case_a_bound_library_names_the_count }
    };

    return den_test_run("settings", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
