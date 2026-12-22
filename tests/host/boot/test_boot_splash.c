/* Host suite: the boot splash, on the panel model.
 *
 * The claims are the two the design makes about a first picture: every row is
 * in GRAM before the display is told to show anything, and the backlight comes
 * on after that (§10.7). The panel model already refuses to light an empty
 * one — `faults_lit_without_frame` and `faults_light_before_picture` — so a
 * splash that gets the order wrong fails here without this file asserting the
 * order itself.
 *
 * The rest is the mark: §5.3's Vinyl Corner Studio at scale 5, centred, with
 * the accent of its normal state and the blue of its error state. The pixels
 * below are the design's geometry (a 24x24 unit drawing, five pixels per unit),
 * so a later change to what L3a-1 looks like is a failing test rather than a
 * quietly different logo. The diagnostic grid and the three code bands are
 * laid out around the 120x120 window, and one case asserts they never overlap.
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
#define LOW_BATT_RED RGB565(0xC6u, 0x3Au, 0x2Eu)
#define HAIR RGB565(0xDAu, 0xD2u, 0xC2u)

/* The refusal code's bands (den_boot_splash.c): 12x12 pips on an 18 px pitch,
 * the step band at y=186 from x=118, the detail band at y=202 from x=109, and
 * the 8-pip diag band at y=218 from x=91. Each band is centred on x=160. */
#define CODE_PIP 12u
#define CODE_PITCH 18u
#define CODE_STEP_X 118u
#define CODE_STEP_Y 186u
#define CODE_DETAIL_X 109u
#define CODE_DETAIL_Y 202u
#define CODE_DIAG_X 91u
#define CODE_DIAG_Y 218u

static uint16_t step_pip(uint32_t i)
{
    return fp_pixel((uint16_t)(CODE_STEP_X + (i * CODE_PITCH) + (CODE_PIP / 2u)),
                    (uint16_t)(CODE_STEP_Y + (CODE_PIP / 2u)));
}

static uint16_t detail_pip(uint32_t j)
{
    return fp_pixel((uint16_t)(CODE_DETAIL_X + (j * CODE_PITCH) + (CODE_PIP / 2u)),
                    (uint16_t)(CODE_DETAIL_Y + (CODE_PIP / 2u)));
}

static uint16_t diag_pip(uint32_t k)
{
    return fp_pixel((uint16_t)(CODE_DIAG_X + (k * CODE_PITCH) + (CODE_PIP / 2u)),
                    (uint16_t)(CODE_DIAG_Y + (CODE_PIP / 2u)));
}

/* The step-4 grid above the mark (den_boot_splash.c): 5x5 pips on a 9 px
 * horizontal pitch and a 6 px vertical pitch, the row's first byte at x=84 and
 * its second at x=166. The grid spans y=4..50. */
#define GRID_PIP 5u
#define GRID_PITCH 9u
#define GRID_LEFT 84u
#define GRID_RIGHT 166u

static const uint8_t grid_y[8] = { 4u, 10u, 16u, 22u, 28u, 34u, 40u, 46u };

static uint16_t grid_pip(uint32_t group, uint32_t row, uint32_t bit)
{
    uint32_t x = ((group == 0u) ? GRID_LEFT : GRID_RIGHT) + (bit * GRID_PITCH);

    return fp_pixel((uint16_t)(x + (GRID_PIP / 2u)),
                    (uint16_t)(grid_y[row] + (GRID_PIP / 2u)));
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
     * driver's descriptors name: the two pixel buffers and the descriptor arena
     * are the whole of this module's DRAM. The arena matters as soon as a push
     * needs more than one descriptor, which the 120x120 mark does. */
    fp_register_region(splash.row, (uint32_t)sizeof splash.row);
    fp_register_region(splash.logo, (uint32_t)sizeof splash.logo);
    fp_register_region(splash.lli, (uint32_t)sizeof splash.lli);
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

    /* The panel is white outside the 120x120 mark, and the mark is centred. */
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

    /* The 120x120 mark is untouched: the error blue where the door was, the
     * normal-state arcs still gone, and the gap between the mark's window and
     * the first band still white. */
    CHECK_EQ(mark(12u, 5u), ERROR_BLUE);
    CHECK_EQ(mark(7u, 10u), ERROR_BLUE);
    CHECK_EQ(mark(10u, 3u), WHITE);
    CHECK_EQ(fp_pixel(160u, 182u), WHITE);
    CHECK_EQ(fp_pixel(0u, 0u), WHITE);

    /* Step band: pips 0..1 lit for step 2, the rest hairline. */
    CHECK_EQ(step_pip(0u), ERROR_BLUE);
    CHECK_EQ(step_pip(1u), ERROR_BLUE);
    CHECK_EQ(step_pip(2u), HAIR);
    CHECK_EQ(step_pip(3u), HAIR);
    CHECK_EQ(step_pip(4u), HAIR);
    /* A pip is 12 px wide on an 18 px pitch: six white columns between two. */
    CHECK_EQ(fp_pixel(117u, 190u), WHITE);  /* left of the first pip */
    CHECK_EQ(fp_pixel(131u, 190u), WHITE);  /* between pips 0 and 1 */

    /* Detail band: 1,0,0,1,1, then the strap in the accent. */
    CHECK_EQ(detail_pip(0u), ERROR_BLUE);
    CHECK_EQ(detail_pip(1u), HAIR);
    CHECK_EQ(detail_pip(2u), HAIR);
    CHECK_EQ(detail_pip(3u), ERROR_BLUE);
    CHECK_EQ(detail_pip(4u), ERROR_BLUE);
    CHECK_EQ(detail_pip(5u), ACCENT);

    /* The white between the bands is untouched. */
    CHECK_EQ(fp_pixel(160u, 199u), WHITE);
    CHECK_EQ(fp_pixel(160u, 200u), WHITE);
    CHECK_EQ(fp_pixel(160u, 215u), WHITE);

    /* Diag band: 0xA5, MSB first, at x=91 on the same pitch. */
    CHECK_EQ(diag_pip(0u), ERROR_BLUE);
    CHECK_EQ(diag_pip(1u), HAIR);
    CHECK_EQ(diag_pip(2u), ERROR_BLUE);
    CHECK_EQ(diag_pip(3u), HAIR);
    CHECK_EQ(diag_pip(4u), HAIR);
    CHECK_EQ(diag_pip(5u), ERROR_BLUE);
    CHECK_EQ(diag_pip(6u), HAIR);
    CHECK_EQ(diag_pip(7u), ERROR_BLUE);
    /* 8 pips of 12 px on an 18 px pitch are 138 px wide: 91..228, centred, and
     * the 10 px from 230 to the bottom edge are still white. */
    CHECK_EQ(fp_pixel(67u, 216u), WHITE);
    CHECK_EQ(fp_pixel(252u, 216u), WHITE);
    CHECK_EQ(fp_pixel(160u, 232u), WHITE);
    CHECK_EQ(fp_pixel(160u, 239u), WHITE);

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

static int case_grid(void)
{
    static const uint8_t rows[8][2] = {
        { 0x12u, 0x34u }, { 0x56u, 0x78u }, { 0x9au, 0xbcu }, { 0xdeu, 0xf0u },
        { 0x00u, 0xffu }, { 0xffu, 0x00u }, { 0xaau, 0x55u }, { 0x80u, 0x01u }
    };
    static const uint8_t zero[8][2] = { { 0u } };

    clean_panel();
    CHECK_EQ(den_boot_splash_open(&splash), DEN_OK);

    /* Nothing to draw a grid on before a picture exists, and a NULL is a state. */
    CHECK_EQ(den_boot_splash_grid(&splash, rows), DEN_ERR_STATE);

    CHECK_EQ(den_boot_splash_show(&splash), DEN_OK);
    CHECK_EQ(den_boot_splash_error(&splash), DEN_OK);
    CHECK_EQ(den_boot_splash_grid(&splash, rows), DEN_OK);

    /* Row 0's first byte is 0x12 = 0,0,0,1,0,0,1,0 over bits 7..0, so the fourth
     * and seventh pips of the left group are lit. */
    CHECK_EQ(grid_pip(0u, 0u, 0u), HAIR);
    CHECK_EQ(grid_pip(0u, 0u, 3u), ERROR_BLUE);
    CHECK_EQ(grid_pip(0u, 0u, 6u), ERROR_BLUE);
    CHECK_EQ(grid_pip(0u, 0u, 7u), HAIR);
    /* The second byte is its own group of eight, at x=166: 0x34 lights bits 5
     * and 4. */
    CHECK_EQ(grid_pip(1u, 0u, 0u), HAIR);
    CHECK_EQ(grid_pip(1u, 0u, 2u), ERROR_BLUE);
    CHECK_EQ(grid_pip(1u, 0u, 3u), ERROR_BLUE);
    CHECK_EQ(grid_pip(1u, 0u, 4u), HAIR);

    /* A pip is 5 px on a 9 px pitch: four white columns between two, and four
     * white rows on the 6 px vertical pitch. */
    CHECK_EQ(fp_pixel(89u, 5u), WHITE);   /* between pips 0 and 1 */
    CHECK_EQ(fp_pixel(83u, 10u), WHITE);  /* left of the grid */
    CHECK_EQ(fp_pixel(85u, 5u), HAIR);    /* inside pip 0, unlit */
    CHECK_EQ(fp_pixel(84u, 9u), WHITE);   /* between rows 0 and 1 */
    /* Row 7 starts at y=46: its first byte is 0x80, so pip 0 is lit, and the
     * rows below the grid are white up to the mark at y=60. */
    CHECK_EQ(fp_pixel(84u, 46u), ERROR_BLUE);
    CHECK_EQ(fp_pixel(84u, 50u), ERROR_BLUE);
    CHECK_EQ(fp_pixel(84u, 51u), WHITE);
    CHECK_EQ(fp_pixel(84u, 55u), WHITE);
    CHECK_EQ(fp_pixel(84u, 59u), WHITE);

    /* Rows 4..7: the all-0xff row and the two sentinel-bit rows. */
    CHECK_EQ(grid_pip(1u, 4u, 7u), ERROR_BLUE);
    CHECK_EQ(grid_pip(0u, 5u, 7u), ERROR_BLUE);
    CHECK_EQ(grid_pip(1u, 5u, 7u), HAIR);
    CHECK_EQ(grid_pip(0u, 7u, 0u), ERROR_BLUE);
    CHECK_EQ(grid_pip(1u, 7u, 7u), ERROR_BLUE);
    /* The right group's last pip ends at x=233, so the panel beyond it is white. */
    CHECK_EQ(fp_pixel(234u, 47u), WHITE);

    /* The mark and the three bands are separate windows: the grid does not
     * touch them, and a code drawn after it does not touch the grid. */
    CHECK_EQ(den_boot_splash_code(&splash, 4u, 0x03u, 0u, 0x41u), DEN_OK);
    CHECK_EQ(mark(12u, 5u), ERROR_BLUE);
    CHECK_EQ(step_pip(3u), ERROR_BLUE);
    CHECK_EQ(diag_pip(0u), HAIR);           /* 0x41 = 0,1,0,0,0,0,0,1 */
    CHECK_EQ(diag_pip(1u), ERROR_BLUE);
    CHECK_EQ(diag_pip(7u), ERROR_BLUE);
    CHECK_EQ(grid_pip(0u, 0u, 3u), ERROR_BLUE);
    CHECK_EQ(fp_pixel(84u, 58u), WHITE);    /* between the grid and the mark */
    CHECK_EQ(fp_pixel(160u, 182u), WHITE);  /* between the mark and the bands */

    /* A second grid repaints every pip: no lit cell survives a zero row. */
    CHECK_EQ(den_boot_splash_grid(&splash, zero), DEN_OK);
    CHECK_EQ(grid_pip(0u, 0u, 3u), HAIR);
    CHECK_EQ(grid_pip(1u, 4u, 7u), HAIR);
    CHECK_EQ(grid_pip(1u, 7u, 7u), HAIR);
    CHECK_EQ(diag_pip(1u), ERROR_BLUE);

    CHECK_EQ(den_boot_splash_grid(NULL, rows), DEN_ERR_STATE);
    return 0;
}

/* The layout's one hard rule: the grid, the 120x120 mark and the three code
 * bands occupy three disjoint horizontal strips. The bounds below are the
 * same numbers den_boot_splash.c uses; a change that lets one strip grow into
 * another fails here, before it can paint over the mark on a device. */
static int case_layout_no_overlap(void)
{
    static const uint8_t full[8][2] = {
        { 0xffu, 0xffu }, { 0xffu, 0xffu }, { 0xffu, 0xffu }, { 0xffu, 0xffu },
        { 0xffu, 0xffu }, { 0xffu, 0xffu }, { 0xffu, 0xffu }, { 0xffu, 0xffu }
    };
    uint32_t grid_top = grid_y[0];
    uint32_t grid_bottom = (uint32_t)grid_y[7] + GRID_PIP - 1u;
    uint32_t mark_top = PANEL_Y;
    uint32_t mark_bottom = PANEL_Y + DEN_BOOT_SPLASH_LOGO_H - 1u;
    uint32_t code_top = CODE_STEP_Y;
    uint32_t code_bottom = CODE_DIAG_Y + CODE_PIP - 1u;
    uint32_t grid_right = GRID_RIGHT + (7u * GRID_PITCH) + GRID_PIP - 1u;
    uint32_t code_right = CODE_DIAG_X + (7u * CODE_PITCH) + CODE_PIP - 1u;

    CHECK(grid_top < grid_bottom);
    CHECK(grid_bottom < mark_top);       /* at least one clear row above the mark */
    CHECK(mark_bottom < code_top);       /* at least one clear row below it */
    CHECK(code_bottom < (uint32_t)FP_H); /* inside the panel */
    CHECK(grid_right < (uint32_t)FP_W);
    CHECK(code_right < (uint32_t)FP_W);
    /* The three bands themselves do not overlap, on a 16 px vertical pitch. */
    CHECK(CODE_STEP_Y + CODE_PIP <= CODE_DETAIL_Y);
    CHECK(CODE_DETAIL_Y + CODE_PIP <= CODE_DIAG_Y);

    /* And the strips are actually clear on the panel after a full draw. */
    clean_panel();
    CHECK_EQ(den_boot_splash_open(&splash), DEN_OK);
    CHECK_EQ(den_boot_splash_show(&splash), DEN_OK);
    CHECK_EQ(den_boot_splash_grid(&splash, full), DEN_OK);
    CHECK_EQ(den_boot_splash_code(&splash, 5u, 0x1fu, 1u, 0xffu), DEN_OK);

    /* A column through the grid's left group is white in the gap above the
     * mark, and a column through the code's step band is white below it. */
    CHECK_EQ(fp_pixel((uint16_t)GRID_LEFT, (uint16_t)(grid_bottom + 1u)), WHITE);
    CHECK_EQ(fp_pixel((uint16_t)GRID_LEFT, (uint16_t)(mark_top - 1u)), WHITE);
    CHECK_EQ(fp_pixel((uint16_t)CODE_STEP_X, (uint16_t)(mark_bottom + 1u)), WHITE);
    CHECK_EQ(fp_pixel((uint16_t)CODE_STEP_X, (uint16_t)(code_top - 1u)), WHITE);
    CHECK_EQ(fp_pixel((uint16_t)CODE_STEP_X, (uint16_t)(code_bottom + 1u)), WHITE);
    return 0;
}

static int case_pending_dma_refuses_buffer_writes(void)
{
    static const uint8_t rows[8][2] = {{0u}};
    uint16_t row0;
    uint16_t logo0;
    uint32_t hash;

    clean_panel();
    CHECK_EQ(den_boot_splash_open(&splash), DEN_OK);
    CHECK_EQ(den_boot_splash_show(&splash), DEN_OK);
    row0 = splash.row[0];
    logo0 = splash.logo[0];
    hash = fp_hash();

    /* Model the interval after a failed push disable but before ACTIVE falls.
     * Every drawing entry point must refuse before touching its source buffer. */
    splash.lcd.push_pending = 1u;
    CHECK_EQ(den_boot_splash_show(&splash), DEN_ERR_BUSY);
    CHECK_EQ(den_boot_splash_error(&splash), DEN_ERR_BUSY);
    CHECK_EQ(den_boot_splash_low_battery(&splash), DEN_ERR_BUSY);
    CHECK_EQ(den_boot_splash_blank(&splash), DEN_ERR_BUSY);
    CHECK_EQ(den_boot_splash_grid(&splash, rows), DEN_ERR_BUSY);
    CHECK_EQ(den_boot_splash_code(&splash, 1u, 0u, 0u, 0u), DEN_ERR_BUSY);
    CHECK_EQ(splash.row[0], row0);
    CHECK_EQ(splash.logo[0], logo0);
    CHECK_EQ(fp_hash(), hash);

    splash.lcd.push_pending = 0u;
    CHECK_EQ(den_boot_splash_error(&splash), DEN_OK);
    return 0;
}

static int case_low_battery_state(void)
{
    clean_panel();
    CHECK_EQ(den_boot_splash_open(&splash), DEN_OK);
    CHECK_EQ(den_boot_splash_show(&splash), DEN_OK);
    CHECK_EQ(den_boot_splash_low_battery(&splash), DEN_OK);
    CHECK_EQ(mark(12u, 5u), LOW_BATT_RED);
    CHECK_EQ(mark(7u, 11u), LOW_BATT_RED);
    CHECK_EQ(den_boot_splash_blank(&splash), DEN_OK);
    CHECK_EQ(mark(12u, 5u), WHITE);
    return 0;
}

static const struct den_test_case cases[] =
{
    { "picture before light", case_picture_before_light },
    { "mark geometry", case_mark_geometry },
    { "error state", case_error_state },
    { "low battery red room blink", case_low_battery_state },
    { "refusal code pips", case_code_pips },
    { "step-4 grid", case_grid },
    { "layout has no overlap", case_layout_no_overlap },
    { "all four panels", case_panel_types },
    { "refusals", case_refusals },
    { "pending DMA refuses buffer writes", case_pending_dma_refuses_buffer_writes }
};

int main(void)
{
    return den_test_run("boot splash", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
