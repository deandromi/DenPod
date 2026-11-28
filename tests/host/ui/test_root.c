/* test_root.c — host suite for den_ui_room and den_ui_root. */
#include <stddef.h>
#include <stdint.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_frame.h"
#include "den_ui_room.h"
#include "den_ui_root.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;
static den_ui_palette palette;

static void setup_frame(void)
{
    uint32_t i;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        pixels[i] = 0u;
    }
    den_fb_bind(&fb, pixels, NULL);
    den_ui_frame_bind(&frame, &fb);
    (void)den_ui_frame_palette_accent(&palette, DEN_UI_ACCENT_TERRACOTTA);
    den_ui_frame_set_palette(&frame, &palette);
}

static int test_room_guards_and_draw(void)
{
    den_ui_frame unbound;
    uint32_t i;
    uint32_t lit = 0u;

    unbound.fb = NULL;
    CHECK_EQ(den_ui_room_draw(&unbound, 0u, 0u, DEN_UI_ROOM_QUIET),
             DEN_ERR_STATE);

    setup_frame();
    CHECK_EQ(den_ui_room_draw(&frame, 0u, 0u, (den_ui_room_state)99),
             DEN_ERR_ARGUMENT);

    (void)den_ui_frame_clear(&frame, DEN_UI_GROUND);
    CHECK_EQ(den_ui_room_draw(&frame, 284u, 4u, DEN_UI_ROOM_PLAYING), DEN_OK);

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        if (pixels[i] != palette.rgb[DEN_UI_GROUND])
        {
            lit++;
        }
    }
    CHECK(lit > 30u);
    return 0;
}

static int test_root_nav_and_clamp(void)
{
    den_ui_root root;
    den_ui_root_item target = DEN_UI_ROOT_SETTINGS;

    den_ui_root_init(&root);
    CHECK_EQ(root.selected, DEN_UI_ROOT_ALBUMS);
    CHECK_EQ(root.focus, DEN_UI_ROOT_FOCUS_NAV);

    den_ui_root_move(&root, -5);
    CHECK_EQ(root.selected, DEN_UI_ROOT_ALBUMS);

    den_ui_root_move(&root, 2);
    CHECK_EQ(root.selected, DEN_UI_ROOT_PLAYLISTS);

    CHECK_EQ(den_ui_root_press_center(&root, &target), DEN_UI_ROOT_ACT_OPEN);
    CHECK_EQ(target, DEN_UI_ROOT_PLAYLISTS);

    den_ui_root_move(&root, 20);
    CHECK_EQ(root.selected, DEN_UI_ROOT_SETTINGS);
    return 0;
}

static int test_root_sleep_inline_focus(void)
{
    den_ui_root root;
    den_ui_root_item target = DEN_UI_ROOT_ALBUMS;

    den_ui_root_init(&root);
    den_ui_root_move(&root, (int32_t)DEN_UI_ROOT_SLEEP);
    CHECK_EQ(root.selected, DEN_UI_ROOT_SLEEP);

    /* Pressing Centre on Sleep timer must NOT open a new window. */
    CHECK_EQ(den_ui_root_press_center(&root, &target), DEN_UI_ROOT_ACT_NONE);
    CHECK_EQ(root.focus, DEN_UI_ROOT_FOCUS_PREVIEW);
    CHECK_EQ(root.sleep_cursor, DEN_UI_SLEEP_OFF);

    /* Wheel moves inside preview only, clamped to 0..3. */
    den_ui_root_move(&root, 2);
    CHECK_EQ(root.sleep_cursor, DEN_UI_SLEEP_30M);
    CHECK_EQ(root.selected, DEN_UI_ROOT_SLEEP);

    den_ui_root_move(&root, 10);
    CHECK_EQ(root.sleep_cursor, DEN_UI_SLEEP_ALBUM);

    /* Menu cancels inline edit back to nav without changing sleep_active. */
    den_ui_root_press_menu(&root);
    CHECK_EQ(root.focus, DEN_UI_ROOT_FOCUS_NAV);
    CHECK_EQ(root.sleep_active, DEN_UI_SLEEP_OFF);

    /* Re-enter preview, pick 15 minutes, confirm with Centre. */
    CHECK_EQ(den_ui_root_press_center(&root, &target), DEN_UI_ROOT_ACT_NONE);
    den_ui_root_move(&root, 1);
    CHECK_EQ(den_ui_root_press_center(&root, &target),
             DEN_UI_ROOT_ACT_SLEEP_SET);
    CHECK_EQ(root.sleep_active, DEN_UI_SLEEP_15M);
    CHECK_EQ(root.focus, DEN_UI_ROOT_FOCUS_NAV);
    return 0;
}

static int test_root_draw_states(void)
{
    den_ui_root root;

    setup_frame();
    den_ui_root_init(&root);

    root.selected = (uint8_t)DEN_UI_ROOT_PLAYLISTS;
    root.previews[DEN_UI_ROOT_PLAYLISTS].subtitle = "12 lists · 184 tracks";
    root.previews[DEN_UI_ROOT_PLAYLISTS].rows[0] = "Late Night";
    root.previews[DEN_UI_ROOT_PLAYLISTS].counts[0] = "24";
    root.previews[DEN_UI_ROOT_PLAYLISTS].rows[1] = "Sunday Morning";
    root.previews[DEN_UI_ROOT_PLAYLISTS].counts[1] = "18";

    root.now_playing.active = 1u;
    root.now_playing.playing = 1u;
    root.now_playing.progress_255 = 85u;
    root.now_playing.title = "So What";
    root.now_playing.artist = "Miles Davis";
    root.now_playing.elapsed = "2:14";
    root.now_playing.duration = "9:22";

    CHECK_EQ(den_ui_root_draw(&frame, &root), DEN_OK);

    /* Draw inline Sleep timer preview state as well. */
    den_ui_root_move(&root, (int32_t)DEN_UI_ROOT_SLEEP -
                                (int32_t)DEN_UI_ROOT_PLAYLISTS);
    (void)den_ui_root_press_center(&root, NULL);
    den_ui_root_move(&root, 1);
    CHECK_EQ(den_ui_root_draw(&frame, &root), DEN_OK);
    return 0;
}

static const struct den_test_case cases[] = {
    { "room_guards_and_draw", test_room_guards_and_draw },
    { "root_nav_and_clamp", test_root_nav_and_clamp },
    { "root_sleep_inline_focus", test_root_sleep_inline_focus },
    { "root_draw_states", test_root_draw_states }
};

int main(void)
{
    return den_test_run("root", cases, sizeof(cases) / sizeof(cases[0]));
}
