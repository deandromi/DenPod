/* test_snake.c — host suite for den_ui_snake.
 *
 * Host code may use division for test coordinates; the module itself may not.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_snake.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;

static uint16_t host_cell(uint8_t x, uint8_t y)
{
    return (uint16_t)((uint16_t)y * DEN_UI_SNAKE_COLS + (uint16_t)x);
}

static void setup_frame(void)
{
    uint32_t i;
    for (i = 0u; i < DEN_FB_PIXELS; i++) pixels[i] = 0u;
    den_fb_bind(&fb, pixels, NULL);
    den_ui_frame_bind(&frame, &fb);
}

static uint32_t count_nonzero_pixels(void)
{
    uint32_t i, n = 0u;
    for (i = 0u; i < DEN_FB_PIXELS; i++)
        if (pixels[i] != 0u) n++;
    return n;
}

static uint8_t food_is_free(const den_ui_snake *g)
{
    uint32_t i;
    uint16_t food;
    if (g->food_x >= DEN_UI_SNAKE_COLS || g->food_y >= DEN_UI_SNAKE_ROWS)
        return 0u;
    food = host_cell(g->food_x, g->food_y);
    for (i = 0u; i < (uint32_t)g->length; i++)
        if (g->cells[i] == food) return 0u;
    return 1u;
}

static void clear_turns(den_ui_snake *g)
{
    uint32_t i;
    for (i = 0u; i < DEN_UI_SNAKE_QUEUE_MAX; i++) g->queue[i] = 0u;
    g->queue_count = 0u;
    g->next_dir = g->dir;
}

static void craft_one(den_ui_snake *g, uint8_t x, uint8_t y, uint8_t dir)
{
    den_ui_snake_init(g, 19u);
    g->length = 1u;
    g->cells[0] = host_cell(x, y);
    g->dir = dir;
    clear_turns(g);
    g->food_x = 0u;
    g->food_y = 0u;
    g->score = 0u;
    g->best = 0u;
    g->over = 0u;
    g->paused = 0u;
    g->accumulator = 0u;
    g->wrap_walls = 0u;
}

static int test_init_and_options(void)
{
    den_ui_snake g, a, b;

    CHECK(sizeof(den_ui_snake_snapshot) <= 320u);
    den_ui_snake_init(&g, 123u);
    CHECK_EQ(g.length, DEN_UI_SNAKE_INITIAL_LENGTH);
    CHECK_EQ(g.cells[0], host_cell(10u, 7u));
    CHECK_EQ(g.cells[1], host_cell(9u, 7u));
    CHECK_EQ(g.cells[2], host_cell(8u, 7u));
    CHECK_EQ(g.dir, (uint8_t)DEN_UI_SNAKE_RIGHT);
    CHECK_EQ(g.next_dir, (uint8_t)DEN_UI_SNAKE_RIGHT);
    CHECK_EQ(g.score, 0u);
    CHECK_EQ(g.best, 0u);
    CHECK_EQ(g.over, 0u);
    CHECK_EQ(g.paused, 0u);
    CHECK_EQ(g.wrap_walls, 0u);
    CHECK_EQ(den_ui_snake_is_over(&g), 0u);
    CHECK_STR(den_ui_snake_status(&g), "Score 0");
    CHECK_STR(g.best_text, "Best 0");
    CHECK(food_is_free(&g));

    den_ui_snake_init(&a, 123u);
    den_ui_snake_init(&b, 123u);
    CHECK_EQ(a.food_x, b.food_x);
    CHECK_EQ(a.food_y, b.food_y);
    CHECK_EQ(den_ui_snake_set_wrap(&g, 1u), 1u);
    CHECK_EQ(g.wrap_walls, 1u);
    CHECK_EQ(den_ui_snake_set_wrap(&g, 2u), 0u);
    CHECK_EQ(g.wrap_walls, 1u);
    CHECK_EQ(den_ui_snake_set_wrap(NULL, 0u), 0u);

    g.still = 1u;
    den_ui_snake_wheel(&g, 1);
    CHECK_EQ(g.motion, 0u);
    g.still = 0u;
    den_ui_snake_wheel(&g, 1);
    CHECK(g.motion != 0u);
    den_ui_snake_wheel(NULL, 1);
    CHECK_EQ(den_ui_snake_dir(NULL, 0u), 0u);
    CHECK_STR(den_ui_snake_status(NULL), "");
    CHECK_EQ(den_ui_snake_is_over(NULL), 0u);
    return 0;
}

static int test_movement_growth_and_pause(void)
{
    den_ui_snake g;
    uint16_t head;

    den_ui_snake_init(&g, 5u);
    g.food_x = 11u;
    g.food_y = 7u;
    CHECK_EQ(den_ui_snake_tick(&g, 179u), 0u);
    CHECK_EQ(g.cells[0], host_cell(10u, 7u));
    CHECK_EQ(den_ui_snake_tick(&g, 1u), 1u);
    CHECK_EQ(g.cells[0], host_cell(11u, 7u));
    CHECK_EQ(g.length, 4u);
    CHECK_EQ(g.score, 1u);
    CHECK_EQ(g.best, 1u);
    CHECK(food_is_free(&g));
    CHECK_STR(den_ui_snake_status(&g), "Score 1");

    g.food_x = 0u;
    g.food_y = 0u;
    CHECK_EQ(den_ui_snake_tick(&g, 169u), 0u);
    CHECK_EQ(den_ui_snake_tick(&g, 1u), 1u);
    CHECK_EQ(g.cells[0], host_cell(12u, 7u));
    head = g.cells[0];
    den_ui_snake_press_play(&g);
    CHECK(g.cells[0] != head);
    CHECK_EQ(g.accumulator, 0u);

    den_ui_snake_press_center(&g);
    CHECK_EQ(g.paused, 1u);
    CHECK_STR(den_ui_snake_status(&g), "Paused 1");
    head = g.cells[0];
    CHECK_EQ(den_ui_snake_tick(&g, 1000u), 0u);
    CHECK_EQ(g.cells[0], head);
    den_ui_snake_press_play(&g);
    CHECK_EQ(g.cells[0], head);
    den_ui_snake_press_center(&g);
    CHECK_EQ(g.paused, 0u);
    CHECK_STR(den_ui_snake_status(&g), "Score 1");

    g.over = 1u;
    den_ui_snake_press_center(&g);
    CHECK_EQ(g.over, 0u);
    CHECK_EQ(g.score, 0u);
    CHECK_EQ(g.best, 1u);
    CHECK_EQ(g.length, DEN_UI_SNAKE_INITIAL_LENGTH);
    return 0;
}

static int test_food_never_on_body(void)
{
    den_ui_snake g;
    uint32_t seed;
    uint32_t step;

    for (seed = 1u; seed <= 64u; seed++)
    {
        den_ui_snake_init(&g, seed);
        CHECK(food_is_free(&g));
        for (step = 0u; step < 48u && g.over == 0u; step++)
        {
            if ((step % 9u) == 0u) den_ui_snake_wheel(&g, 1);
            if ((step % 13u) == 0u) den_ui_snake_wheel(&g, -1);
            (void)den_ui_snake_tick(&g, 180u);
            if (g.over == 0u) CHECK(food_is_free(&g));
        }
    }
    return 0;
}

static int test_walls_and_wrap(void)
{
    den_ui_snake g;

    craft_one(&g, 19u, 7u, (uint8_t)DEN_UI_SNAKE_RIGHT);
    CHECK_EQ(den_ui_snake_tick(&g, 180u), 1u);
    CHECK_EQ(g.over, 1u);
    CHECK_EQ(g.cells[0], host_cell(19u, 7u));
    CHECK_STR(den_ui_snake_status(&g), "Over 0");

    craft_one(&g, 19u, 7u, (uint8_t)DEN_UI_SNAKE_RIGHT);
    CHECK_EQ(den_ui_snake_set_wrap(&g, 1u), 1u);
    CHECK_EQ(den_ui_snake_tick(&g, 180u), 1u);
    CHECK_EQ(g.over, 0u);
    CHECK_EQ(g.cells[0], host_cell(0u, 7u));

    craft_one(&g, 4u, 0u, (uint8_t)DEN_UI_SNAKE_UP);
    CHECK_EQ(den_ui_snake_set_wrap(&g, 1u), 1u);
    (void)den_ui_snake_tick(&g, 180u);
    CHECK_EQ(g.over, 0u);
    CHECK_EQ(g.cells[0], host_cell(4u, 13u));
    return 0;
}

static int test_self_collision_and_tail(void)
{
    den_ui_snake g;

    den_ui_snake_init(&g, 8u);
    g.length = 5u;
    g.cells[0] = host_cell(5u, 5u);
    g.cells[1] = host_cell(5u, 6u);
    g.cells[2] = host_cell(6u, 6u);
    g.cells[3] = host_cell(6u, 5u);
    g.cells[4] = host_cell(7u, 5u);
    g.dir = (uint8_t)DEN_UI_SNAKE_RIGHT;
    clear_turns(&g);
    g.food_x = 0u;
    g.food_y = 0u;
    g.over = 0u;
    g.accumulator = 0u;
    CHECK_EQ(den_ui_snake_tick(&g, 180u), 1u);
    CHECK_EQ(g.over, 1u);
    CHECK_EQ(g.length, 5u);

    /* The tail is edible only when it vacates on this step. */
    den_ui_snake_init(&g, 8u);
    g.length = 4u;
    g.cells[0] = host_cell(5u, 5u);
    g.cells[1] = host_cell(5u, 6u);
    g.cells[2] = host_cell(6u, 6u);
    g.cells[3] = host_cell(6u, 5u);
    g.dir = (uint8_t)DEN_UI_SNAKE_RIGHT;
    clear_turns(&g);
    g.food_x = 0u;
    g.food_y = 0u;
    g.over = 0u;
    g.accumulator = 0u;
    CHECK_EQ(den_ui_snake_tick(&g, 180u), 1u);
    CHECK_EQ(g.over, 0u);
    CHECK_EQ(g.cells[0], host_cell(6u, 5u));
    CHECK_EQ(g.length, 4u);

    den_ui_snake_init(&g, 8u);
    g.length = 4u;
    g.cells[0] = host_cell(5u, 5u);
    g.cells[1] = host_cell(5u, 6u);
    g.cells[2] = host_cell(6u, 6u);
    g.cells[3] = host_cell(6u, 5u);
    g.dir = (uint8_t)DEN_UI_SNAKE_RIGHT;
    clear_turns(&g);
    g.food_x = 6u;
    g.food_y = 5u;
    g.over = 0u;
    g.accumulator = 0u;
    (void)den_ui_snake_tick(&g, 180u);
    CHECK_EQ(g.over, 1u); /* eating keeps the tail solid */
    return 0;
}

static int test_rapid_turn_queue(void)
{
    den_ui_snake g;

    den_ui_snake_init(&g, 11u);
    g.food_x = 0u;
    g.food_y = 0u;
    den_ui_snake_wheel(&g, 1);
    den_ui_snake_wheel(&g, 1);
    CHECK_EQ(g.queue_count, 2u);
    CHECK_EQ(g.next_dir, (uint8_t)DEN_UI_SNAKE_DOWN);
    CHECK_EQ(den_ui_snake_tick(&g, 180u), 1u);
    CHECK_EQ(g.dir, (uint8_t)DEN_UI_SNAKE_DOWN);
    CHECK_EQ(g.cells[0], host_cell(10u, 8u));
    CHECK_EQ(g.over, 0u);
    CHECK_EQ(g.next_dir, (uint8_t)DEN_UI_SNAKE_LEFT);
    CHECK_EQ(den_ui_snake_tick(&g, 180u), 1u);
    CHECK_EQ(g.dir, (uint8_t)DEN_UI_SNAKE_LEFT);
    CHECK_EQ(g.cells[0], host_cell(9u, 8u));
    CHECK_EQ(g.over, 0u);
    CHECK_EQ(g.queue_count, 0u);

    den_ui_snake_init(&g, 11u);
    CHECK_EQ(den_ui_snake_dir(&g, (uint8_t)DEN_UI_SNAKE_LEFT), 0u);
    CHECK_EQ(g.queue_count, 0u);
    CHECK_EQ(den_ui_snake_dir(&g, (uint8_t)DEN_UI_SNAKE_DOWN), 1u);
    CHECK_EQ(den_ui_snake_dir(&g, (uint8_t)DEN_UI_SNAKE_UP), 0u);
    CHECK_EQ(den_ui_snake_dir(&g, (uint8_t)DEN_UI_SNAKE_LEFT), 1u);
    CHECK_EQ(g.queue_count, 2u);
    return 0;
}

static void make_special_path(den_ui_snake *g)
{
    uint32_t i;
    den_ui_snake_init(g, 77u);
    g->length = 40u;
    for (i = 0u; i < 20u; i++) g->cells[i] = (uint16_t)(279u - i);
    g->cells[20] = 240u;
    for (i = 0u; i < 19u; i++) g->cells[21u + i] = (uint16_t)(241u + i);
    g->dir = (uint8_t)DEN_UI_SNAKE_LEFT;
    clear_turns(g);
    g->food_x = 0u;
    g->food_y = 0u;
    g->score = 0u;
    g->best = 0u;
    g->over = 0u;
    g->paused = 0u;
    g->accumulator = 0u;
    g->wrap_walls = 0u;
}

static void make_full_path(den_ui_snake *g)
{
    uint32_t i = 0u;
    uint8_t x, y;
    den_ui_snake_init(g, 78u);
    for (y = 0u; y < DEN_UI_SNAKE_ROWS; y++)
    {
        if ((y & 1u) == 0u)
        {
            for (x = 0u; x < DEN_UI_SNAKE_COLS; x++) g->cells[i++] = host_cell(x, y);
        }
        else
        {
            for (x = DEN_UI_SNAKE_COLS; x > 0u; x--)
                g->cells[i++] = host_cell((uint8_t)(x - 1u), y);
        }
    }
    g->length = DEN_UI_SNAKE_CELLS_MAX;
    g->dir = (uint8_t)DEN_UI_SNAKE_RIGHT;
    clear_turns(g);
    g->food_x = DEN_UI_SNAKE_NO_FOOD;
    g->food_y = DEN_UI_SNAKE_NO_FOOD;
    g->score = 277u;
    g->best = 277u;
    g->over = 1u;
    g->paused = 0u;
    g->accumulator = 0u;
    g->wrap_walls = 0u;
}

static int test_snapshot_round_trip(void)
{
    den_ui_snake g, b;
    den_ui_snake_snapshot snap, again;

    den_ui_snake_init(&g, 42u);
    g.food_x = 11u;
    g.food_y = 7u;
    (void)den_ui_snake_tick(&g, 180u);
    den_ui_snake_wheel(&g, 1);
    den_ui_snake_wheel(&g, 1);
    g.accumulator = 37u;
    g.still = 1u;
    (void)den_ui_snake_set_wrap(&g, 1u);
    den_ui_snake_press_center(&g);
    den_ui_snake_export(&g, &snap);
    CHECK_EQ(sizeof(snap), 320u);
    den_ui_snake_init(&b, 999u);
    CHECK_EQ(den_ui_snake_restore(&b, &snap), 1u);
    CHECK_EQ(b.length, g.length);
    CHECK_EQ(b.score, g.score);
    CHECK_EQ(b.best, g.best);
    CHECK_EQ(b.dir, g.dir);
    CHECK_EQ(b.next_dir, g.next_dir);
    CHECK_EQ(b.queue_count, g.queue_count);
    CHECK_EQ(b.accumulator, g.accumulator);
    CHECK_EQ(b.wrap_walls, g.wrap_walls);
    CHECK_EQ(b.paused, g.paused);
    CHECK_EQ(b.still, g.still);
    CHECK(memcmp(b.cells, g.cells, sizeof b.cells) == 0);
    CHECK_STR(den_ui_snake_status(&b), den_ui_snake_status(&g));
    den_ui_snake_export(&b, &again);
    CHECK(memcmp(&snap, &again, sizeof snap) == 0);

    /* A portal segment remains serializable if walls later become classic. */
    den_ui_snake_init(&g, 43u);
    g.length = 2u;
    g.cells[0] = host_cell(19u, 7u);
    g.cells[1] = host_cell(18u, 7u);
    g.dir = (uint8_t)DEN_UI_SNAKE_RIGHT;
    clear_turns(&g);
    g.food_x = 0u;
    g.food_y = 0u;
    g.over = 0u;
    g.accumulator = 0u;
    (void)den_ui_snake_set_wrap(&g, 1u);
    (void)den_ui_snake_tick(&g, 180u);
    CHECK_EQ(g.cells[0], host_cell(0u, 7u));
    CHECK_EQ(g.cells[1], host_cell(19u, 7u));
    (void)den_ui_snake_set_wrap(&g, 0u);
    den_ui_snake_export(&g, &snap);
    CHECK_EQ(den_ui_snake_restore(&b, &snap), 1u);
    CHECK(memcmp(b.cells, g.cells, (size_t)g.length * sizeof b.cells[0]) == 0);

    /* All 26 escaped indices occur in this valid serpentine path. */
    make_special_path(&g);
    den_ui_snake_export(&g, &snap);
    CHECK_EQ(den_ui_snake_restore(&b, &snap), 1u);
    CHECK(memcmp(b.cells, g.cells, sizeof b.cells) == 0);
    CHECK_EQ(b.length, 40u);

    make_full_path(&g);
    den_ui_snake_export(&g, &snap);
    CHECK_EQ(den_ui_snake_restore(&b, &snap), 1u);
    CHECK_EQ(b.length, DEN_UI_SNAKE_CELLS_MAX);
    CHECK_EQ(b.food_x, DEN_UI_SNAKE_NO_FOOD);
    CHECK_EQ(b.food_y, DEN_UI_SNAKE_NO_FOOD);
    CHECK(memcmp(b.cells, g.cells, sizeof b.cells) == 0);
    return 0;
}

static int test_snapshot_refuses_corrupt(void)
{
    den_ui_snake g, b;
    den_ui_snake_snapshot snap, bad;
    uint16_t old_head;
    uint16_t old_length;

    den_ui_snake_init(&g, 42u);
    g.food_x = 11u;
    g.food_y = 7u;
    (void)den_ui_snake_tick(&g, 180u);
    den_ui_snake_export(&g, &snap);
    den_ui_snake_init(&b, 999u);
    old_head = b.cells[0];
    old_length = b.length;

#define REFUSED(expr)                                                   \
    do {                                                                \
        bad = snap;                                                     \
        expr;                                                           \
        CHECK_EQ(den_ui_snake_restore(&b, &bad), 0u);                  \
        CHECK_EQ(b.cells[0], old_head);                                 \
        CHECK_EQ(b.length, old_length);                                 \
    } while (0)

    REFUSED(bad.magic[0] = (uint8_t)'X');
    REFUSED(bad.version = 2u);
    REFUSED(bad.flags |= 0x80u);
    REFUSED(bad.dir = 4u);
    REFUSED(bad.next_dir = (uint8_t)(bad.dir + 1u));
    REFUSED(bad.length_le[0] = 0u; bad.length_le[1] = 0u);
    REFUSED(bad.length_le[0] = 281u & 0xFFu; bad.length_le[1] = 281u >> 8);
    REFUSED(bad.food_x = DEN_UI_SNAKE_COLS);
    REFUSED(bad.food_x = 11u; bad.food_y = 7u); /* the head after eating */
    REFUSED(bad.cells[1] = bad.cells[0]);
    REFUSED(bad.cells[279] = 1u);
    REFUSED(bad.rng_le[0] = 0u; bad.rng_le[1] = 0u;
            bad.rng_le[2] = 0u; bad.rng_le[3] = 0u);
    REFUSED(bad.best_le[0] = 0u; bad.best_le[1] = 0u;
            bad.best_le[2] = 0u; bad.best_le[3] = 0u);
    REFUSED(bad.accumulator_le[0] = 180u; bad.accumulator_le[1] = 0u);
#undef REFUSED

    make_special_path(&g);
    den_ui_snake_export(&g, &snap);
    bad = snap;
    bad.cells[0] = 0xFFu;
    bad.overflow[0] = 0x0Fu; /* bank 0xFF only accepts offsets 0..9 */
    CHECK_EQ(den_ui_snake_restore(&b, &bad), 0u);
    return 0;
}

static int test_draw(void)
{
    den_ui_snake g;
    den_ui_frame bare;

    setup_frame();
    den_ui_snake_init(&g, 31u);
    bare.fb = NULL;
    CHECK_EQ(den_ui_snake_draw(NULL, &g), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_snake_draw(&frame, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_snake_draw(&bare, &g), DEN_ERR_STATE);
    CHECK_EQ(den_ui_snake_draw(&frame, &g), DEN_OK);
    CHECK(count_nonzero_pixels() > 1000u);

    den_ui_snake_press_center(&g);
    CHECK_EQ(den_ui_snake_draw(&frame, &g), DEN_OK);
    g.over = 1u;
    CHECK_EQ(den_ui_snake_draw(&frame, &g), DEN_OK);
    make_special_path(&g);
    CHECK_EQ(den_ui_snake_draw(&frame, &g), DEN_OK);
    make_full_path(&g);
    CHECK_EQ(den_ui_snake_draw(&frame, &g), DEN_OK);
    return 0;
}

static const struct den_test_case cases[] = {
    {"init_and_options", test_init_and_options},
    {"movement_growth_and_pause", test_movement_growth_and_pause},
    {"food_never_on_body", test_food_never_on_body},
    {"walls_and_wrap", test_walls_and_wrap},
    {"self_collision_and_tail", test_self_collision_and_tail},
    {"rapid_turn_queue", test_rapid_turn_queue},
    {"snapshot_round_trip", test_snapshot_round_trip},
    {"snapshot_refuses_corrupt", test_snapshot_refuses_corrupt},
    {"draw", test_draw}
};

int main(void)
{
    return den_test_run("snake", cases, sizeof(cases) / sizeof(cases[0]));
}
