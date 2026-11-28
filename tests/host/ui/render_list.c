/* render_list.c — §4.1's root list in three selection treatments.
 *
 * The point of the sheet is not three designs; it is one screen with the one
 * decision §5.4 leaves open at the pixel level: what the selected row looks
 * like. The header, the rows, the type and the spacing are identical in all
 * three, so what differs is only the block.
 *
 * The names are the specimen's: they carry the accents, the apostrophe and the
 * slash the atlas has to set, and the times give the meta line something real
 * to be right-aligned against.
 */
#include <stdio.h>

#include "den_fb.h"
#include "den_ui_frame.h"
#include "den_ui_list.h"
#include "den_ui_type.h"
#include "ppm.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;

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

static void begin(void)
{
    uint32_t i;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        pixels[i] = 0u;
    }
    den_fb_bind(&fb, pixels, NULL);
    den_ui_frame_bind(&frame, &fb);
    (void)den_ui_frame_clear(&frame, DEN_UI_GROUND);
}

/* §5.4 leaves 32 pixels for "the margins and the eyebrow". This sheet reads it
 * as 12 pixels of margin and a 20-pixel band holding a tracked label and a
 * count, with the one hairline §5.4 allows under it. */
static void header(const char *title, const char *count)
{
    const uint16_t right = (uint16_t)(DEN_UI_MARGIN + DEN_UI_COLUMN);
    const uint32_t count_width = den_ui_type_width(DEN_UI_META, count);

    (void)den_ui_type_draw_tracked(&frame, DEN_UI_META,
                                   (uint16_t)DEN_UI_MARGIN, 24, title,
                                   DEN_UI_MUTED, 1u);
    (void)den_ui_type_draw(&frame, DEN_UI_META,
                           (uint16_t)(right - count_width), 24, count,
                           DEN_UI_MUTED);
    (void)den_ui_hairline(&frame, (uint16_t)DEN_UI_MARGIN,
                          (uint16_t)(DEN_UI_MARGIN + 20u),
                          (uint16_t)DEN_UI_COLUMN);
}

int main(int argc, char **argv)
{
    /* The fourth sheet is the same screen with the accent replaced, because
     * §5.6 calls the palette a set of values that can be replaced in one table
     * and the choice between a warm accent and a cool one is visual. 0 means
     * "the proposed palette". */
    static const struct
    {
        const char *name;
        den_ui_selection selection;
        den_rgb565 accent;
    } variants[4] = {
        {"list-ink", DEN_UI_SELECT_INK, 0u},
        {"list-accent", DEN_UI_SELECT_ACCENT, 0u},
        {"list-mark", DEN_UI_SELECT_MARK, 0u},
        {"list-roon", DEN_UI_SELECT_ACCENT, 0x4A1Fu}
    };
    /* The one question the sheets have not answered yet: what the times look
     * like when the sans is not there. Playfair's smallest usable size is 12,
     * and §5.7 measures that as the point where its hairlines stop existing —
     * so this sheet is the evidence, not a proposal. */
    const char *dir = (argc > 1) ? argv[1] : ".";
    char path[512];
    uint32_t v;

    for (v = 0u; v < 4u; v++)
    {
        den_ui_list list;
        den_ui_palette palette;

        begin();
        if (variants[v].accent != 0u)
        {
            den_ui_frame_palette(&palette);
            palette.rgb[DEN_UI_ACCENT] = variants[v].accent;
            den_ui_frame_set_palette(&frame, &palette);
        }
        header("ALBUMS", "340");
        den_ui_list_init(&list, items, 8u);
        list.top = (uint16_t)(DEN_UI_MARGIN + 20u);
        list.selection = (uint8_t)variants[v].selection;
        den_ui_list_select(&list, 2u);
        (void)den_ui_list_draw(&frame, &list);

        (void)snprintf(path, sizeof path, "%s/%s.ppm", dir, variants[v].name);
        if (den_test_ppm_write(path, pixels) != 0)
        {
            return 1;
        }
    }

    {
        den_ui_list list;

        begin();
        header("ALBUMS", "340");
        den_ui_list_init(&list, items, 8u);
        list.top = (uint16_t)(DEN_UI_MARGIN + 20u);
        list.meta_style = (uint8_t)DEN_UI_BODY;
        den_ui_list_select(&list, 2u);
        (void)den_ui_list_draw(&frame, &list);
        (void)snprintf(path, sizeof path, "%s/list-serif-times.ppm", dir);
        if (den_test_ppm_write(path, pixels) != 0)
        {
            return 1;
        }

        /* And the same sheet with the time at the name's own size, which is the
         * only sans-free arrangement the measurements leave standing: at 17 the
         * hairlines are 0.52 px and every stem reaches full ink. */
        begin();
        header("ALBUMS", "340");
        den_ui_list_init(&list, items, 8u);
        list.top = (uint16_t)(DEN_UI_MARGIN + 20u);
        list.meta_style = (uint8_t)DEN_UI_NAME;
        den_ui_list_select(&list, 2u);
        (void)den_ui_list_draw(&frame, &list);
        (void)snprintf(path, sizeof path, "%s/list-serif-17.ppm", dir);
        if (den_test_ppm_write(path, pixels) != 0)
        {
            return 1;
        }
    }
    return 0;
}
