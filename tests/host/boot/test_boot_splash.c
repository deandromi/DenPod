/* Host suite: the boot splash, on the panel model.
 *
 * The claims are the two the design makes about a first picture: every row is
 * in GRAM before the display is told to show anything, and the backlight comes
 * on after that (§10.7). The panel model already refuses to light an empty
 * one — `faults_lit_without_frame` and `faults_light_before_picture` — so a
 * splash that gets the order wrong fails here without this file asserting the
 * order itself.
 *
 * The rest is the mark: §5.3's Vinyl Corner Studio at scale 2, centred, with
 * the accent of its normal state and the blue of its error state. The pixels
 * below are the design's geometry (a 24x24 unit drawing, two pixels per unit),
 * so a later change to what L3a-1 looks like is a failing test rather than a
 * quietly different logo.
 */
#include <stdint.h>

#include "den_boot_splash.h"
#include "den_fake_panel.h"
#include "den_test.h"

#define RGB565(r, g, b)                                                    \
    ((uint16_t)((((uint16_t)((r) >> 3)) << 11) |                           \
                (((uint16_t)((g) >> 2)) << 5) | ((uint16_t)((b) >> 3))))

#define WHITE RGB565(0xFFu, 0xFFu, 0xFFu)
#define INK RGB565(0x14u, 0x12u, 0x0Eu)
#define ACCENT RGB565(0xB4u, 0x55u, 0x2Au)
#define ERROR_BLUE RGB565(0x2Eu, 0x5Bu, 0x88u)
#define HAIR RGB565(0xDAu, 0xD2u, 0xC2u)

/* The refusal code's bands (den_boot_splash.c): 16x16 pips on a 24 px pitch,
 * the step band at y=160 from x=104, the detail band at y=184 from x=92, and
 * the 8-pip diag band at y=208 from x=68. */
#define CODE_PIP 16u
#define CODE_PITCH 24u

static uint16_t step_pip(uint32_t i)
{
    return fp_pixel((uint16_t)(104u + (i * CODE_PITCH) + (CODE_PIP / 2u)),
                    (uint16_t)(160u + (CODE_PIP / 2u)));
}

static uint16_t detail_pip(uint32_t j)
{
    return fp_pixel((uint16_t)(92u + (j * CODE_PITCH) + (CODE_PIP / 2u)),
                    (uint16_t)(184u + (CODE_PIP / 2u)));
}

static uint16_t diag_pip(uint32_t k)
{
    return fp_pixel((uint16_t)(68u + (k * CODE_PITCH) + (CODE_PIP / 2u)),
                    (uint16_t)(208u + (CODE_PIP / 2u)));
}

/* A 320x240 panel at 8-bit commands: the model's default type, and the one the
 * board reports when its straps are low. */
#define PANEL_X ((FP_W - DEN_BOOT_SPLASH_LOGO_W) / 2u)
#define PANEL_Y ((FP_H - DEN_BOOT_SPLASH_LOGO_H) / 2u)

static den_boot_splash splash;

/* The unit coordinate (ux, uy) as a pixel inside the mark, two per unit. */
static uint16_t mark(uint32_t ux, uint32_t uy)
{
    return fp_pixel((uint16_t)(PANEL_X + (ux * DEN_BOOT_SPLASH_SCALE)),
                    (uint16_t)(PANEL_Y + (uy * DEN_BOOT_SPLASH_SCALE)));
}

static void configure_panel(uint16_t type)
{
    uint16_t cmd_width = (type >= 2u) ? 1u : 0u;
    uint8_t powers_off = (type >= 2u) ? 1u : 0u;

    fp_configure(type, cmd_width, (uint16_t)FP_W, (uint16_t)FP_H, powers_off);
    /* The DMA model needs to know which host buffers the bus addresses in the
     * driver's descriptors name: the two buffers are the whole of this module's
     * DRAM. */
    fp_register_region(splash.row, (uint32_t)sizeof splash.row);
    fp_register_region(splash.logo, (uint32_t)sizeof splash.logo);
}

static void clean_panel(void)
{
    configure_panel(0u);
}

static int case_picture_before_light(void)
{
    const fp_state *state;

    clean_panel();
    CHECK_EQ(den_boot_splash_open(&splash), DEN_OK);

    /* Open touches no pixel and leaves the light off. */
    state = fp_get();
    CHECK_EQ(state->rows_covered, 0u);
    CHECK_EQ(state->display_on, 0u);
    CHECK_EQ(state->light_on, 0u);
    CHECK_EQ(state->faults_light_before_picture, 0u);

    CHECK_EQ(den_boot_splash_show(&splash), DEN_OK);

    state = fp_get();
    CHECK_EQ(state->rows_covered, (uint8_t)FP_H);
    CHECK_EQ(state->display_on, 1u);
    CHECK_EQ(state->light_on, 1u);
    CHECK_EQ(state->faults_lit_without_frame, 0u);
    CHECK_EQ(state->faults_light_before_picture, 0u);
    CHECK_EQ(state->faults_gram_while_asleep, 0u);
    CHECK_EQ(state->faults_alignment, 0u);
    CHECK_EQ(state->faults_slept_lit, 0u);

    /* The panel is white outside the 48x48 mark, and the mark is centred. */
    CHECK_EQ(fp_pixel(0u, 0u), WHITE);
    CHECK_EQ(fp_pixel((uint16_t)(FP_W - 1u), (uint16_t)(FP_H - 1u)), WHITE);
    CHECK_EQ(fp_pixel((uint16_t)(PANEL_X - 1u), (uint16_t)PANEL_Y), WHITE);
    return 0;
}

static int case_mark_geometry(void)
{
    clean_panel();
    CHECK_EQ(den_boot_splash_open(&splash), DEN_OK);
    CHECK_EQ(den_boot_splash_show(&splash), DEN_OK);

    /* The wall corner where the two outer lines meet: ink when normal. */
    CHECK_EQ(mark(12u, 5u), INK);
    /* The doorway, in the accent of the normal state. */
    CHECK_EQ(mark(7u, 10u), ACCENT);
    /* The record is ink, its label is the accent. */
    CHECK_EQ(mark(10u, 14u), INK);
    CHECK_EQ(mark(11u, 16u), ACCENT);
    /* The double arc above the record exists only in the normal state. */
    CHECK_EQ(mark(10u, 3u), ACCENT);
    CHECK_EQ(mark(9u, 1u), ACCENT);
    /* The mark's own window is bounded: the row above the arcs is white. */
    CHECK_EQ(mark(10u, 0u), WHITE);
    return 0;
}

static int case_error_state(void)
{
    const fp_state *state;

    clean_panel();
    CHECK_EQ(den_boot_splash_open(&splash), DEN_OK);
    CHECK_EQ(den_boot_splash_show(&splash), DEN_OK);
    CHECK_EQ(den_boot_splash_error(&splash), DEN_OK);

    /* The light and the display stay on: the error is a repaint, not a flash. */
    state = fp_get();
    CHECK_EQ(state->display_on, 1u);
    CHECK_EQ(state->light_on, 1u);
    CHECK_EQ(state->rows_covered, (uint8_t)FP_H);
    CHECK_EQ(state->faults_lit_without_frame, 0u);
    CHECK_EQ(state->faults_light_before_picture, 0u);

    /* §5.3's error state: the walls, door and label are the blue, the arcs are
     * gone, and the record itself is still ink. */
    CHECK_EQ(mark(12u, 5u), ERROR_BLUE);
    CHECK_EQ(mark(7u, 10u), ERROR_BLUE);
    CHECK_EQ(mark(11u, 16u), ERROR_BLUE);
    CHECK_EQ(mark(10u, 14u), INK);
    CHECK_EQ(mark(10u, 3u), WHITE);
    CHECK_EQ(mark(9u, 1u), WHITE);
    return 0;
}

static int case_panel_types(void)
{
    uint16_t type;

    /* The board table has four panels and two command sets, and the drawing
     * does not care which: every one is 320x240 and gets the same mark. This is
     * the reachable half of the geometry check — the panel's size comes from the
     * table, not from the model — and it proves both command paths push GRAM. */
    for (type = 0u; type < (uint16_t)DEN_BOARD_6G_PANEL_TYPES; type++)
    {
        const fp_state *state;

        configure_panel(type);
        CHECK_EQ(den_boot_splash_open(&splash), DEN_OK);
        CHECK_EQ(den_boot_splash_show(&splash), DEN_OK);

        state = fp_get();
        CHECK_EQ(state->rows_covered, (uint8_t)FP_H);
        CHECK_EQ(state->display_on, 1u);
        CHECK_EQ(state->light_on, 1u);
        CHECK_EQ(state->faults_lit_without_frame, 0u);
        CHECK_EQ(state->faults_light_before_picture, 0u);
        CHECK_EQ(state->faults_alignment, 0u);
        CHECK_EQ(fp_pixel(10u, 10u), WHITE);
        CHECK_EQ(mark(7u, 10u), ACCENT);

        CHECK_EQ(den_boot_splash_error(&splash), DEN_OK);
        CHECK_EQ(mark(7u, 10u), ERROR_BLUE);
    }
    return 0;
}

static int case_refusals(void)
{
    clean_panel();
    CHECK_EQ(den_boot_splash_open(NULL), DEN_ERR_ARGUMENT);

    CHECK_EQ(den_boot_splash_open(&splash), DEN_OK);

    /* Nothing to repaint before a picture exists. */
    CHECK_EQ(den_boot_splash_error(&splash), DEN_ERR_STATE);
    CHECK_EQ(den_boot_splash_show(NULL), DEN_ERR_STATE);

    CHECK_EQ(den_boot_splash_show(&splash), DEN_OK);
    return 0;
}

static int case_code_pips(void)
{
    clean_panel();
    CHECK_EQ(den_boot_splash_open(&splash), DEN_OK);

    /* Nothing to draw a code on before a picture exists. */
    CHECK_EQ(den_boot_splash_code(&splash, 1u, 0u, 0u, 0u), DEN_ERR_STATE);

    CHECK_EQ(den_boot_splash_show(&splash), DEN_OK);
    CHECK_EQ(den_boot_splash_error(&splash), DEN_OK);

    /* Step 2, detail 0x13 = 1,0,0,1,1 over bits 4..0, CE-ATA set, and diag
     * 0xA5 = 1,0,1,0,0,1,0,1 over bits 7..0. */
    CHECK_EQ(den_boot_splash_code(&splash, 2u, 0x13u, 1u, 0xa5u), DEN_OK);

    /* The 48x48 mark is untouched: the error blue where the door was, the
     * normal-state arcs still gone, and the gap between the mark's window and
     * the first band still white. */
    CHECK_EQ(mark(12u, 5u), ERROR_BLUE);
    CHECK_EQ(mark(7u, 10u), ERROR_BLUE);
    CHECK_EQ(mark(10u, 3u), WHITE);
    CHECK_EQ(fp_pixel(160u, 152u), WHITE);
    CHECK_EQ(fp_pixel(0u, 0u), WHITE);

    /* Step band: pips 0..1 lit for step 2, the rest hairline. */
    CHECK_EQ(step_pip(0u), ERROR_BLUE);
    CHECK_EQ(step_pip(1u), ERROR_BLUE);
    CHECK_EQ(step_pip(2u), HAIR);
    CHECK_EQ(step_pip(3u), HAIR);
    CHECK_EQ(step_pip(4u), HAIR);
    /* A pip is 16 px wide on a 24 px pitch: one white column either side. */
    CHECK_EQ(fp_pixel(103u, 168u), WHITE);
    CHECK_EQ(fp_pixel(120u, 168u), WHITE);

    /* Detail band: 1,0,0,1,1, then the strap in the accent. */
    CHECK_EQ(detail_pip(0u), ERROR_BLUE);
    CHECK_EQ(detail_pip(1u), HAIR);
    CHECK_EQ(detail_pip(2u), HAIR);
    CHECK_EQ(detail_pip(3u), ERROR_BLUE);
    CHECK_EQ(detail_pip(4u), ERROR_BLUE);
    CHECK_EQ(detail_pip(5u), ACCENT);

    /* The white between the bands is untouched. */
    CHECK_EQ(fp_pixel(160u, 176u), WHITE);
    CHECK_EQ(fp_pixel(160u, 200u), WHITE);
    CHECK_EQ(fp_pixel(160u, 204u), WHITE);

    /* Diag band: 0xA5, MSB first, at x=68 on the same pitch. */
    CHECK_EQ(diag_pip(0u), ERROR_BLUE);
    CHECK_EQ(diag_pip(1u), HAIR);
    CHECK_EQ(diag_pip(2u), ERROR_BLUE);
    CHECK_EQ(diag_pip(3u), HAIR);
    CHECK_EQ(diag_pip(4u), HAIR);
    CHECK_EQ(diag_pip(5u), ERROR_BLUE);
    CHECK_EQ(diag_pip(6u), HAIR);
    CHECK_EQ(diag_pip(7u), ERROR_BLUE);
    /* 8 pips of 16 px on a 24 px pitch are 184 px wide: 68..251, centred, and
     * the 16 px from 224 to the bottom edge are still white. */
    CHECK_EQ(fp_pixel(67u, 216u), WHITE);
    CHECK_EQ(fp_pixel(252u, 216u), WHITE);
    CHECK_EQ(fp_pixel(160u, 232u), WHITE);

    /* A second code replaces the first: every pip window is repainted, so no
     * blue or accent survives where the new code has none. */
    CHECK_EQ(den_boot_splash_code(&splash, 5u, 0u, 0u, 0x00u), DEN_OK);
    CHECK_EQ(step_pip(0u), ERROR_BLUE);
    CHECK_EQ(step_pip(4u), ERROR_BLUE);
    CHECK_EQ(detail_pip(0u), HAIR);
    CHECK_EQ(detail_pip(4u), HAIR);
    CHECK_EQ(detail_pip(5u), HAIR);
    CHECK_EQ(diag_pip(0u), HAIR);
    CHECK_EQ(diag_pip(7u), HAIR);
    CHECK_EQ(mark(12u, 5u), ERROR_BLUE);

    /* A NULL is a state, not a crash. */
    CHECK_EQ(den_boot_splash_code(NULL, 1u, 0u, 0u, 0u), DEN_ERR_STATE);
    return 0;
}

static const struct den_test_case cases[] =
{
    { "picture before light", case_picture_before_light },
    { "mark geometry", case_mark_geometry },
    { "error state", case_error_state },
    { "refusal code pips", case_code_pips },
    { "all four panels", case_panel_types },
    { "refusals", case_refusals }
};

int main(void)
{
    return den_test_run("boot splash", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
