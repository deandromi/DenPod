/* den_app_memory_deck.c — Cover Memory's library deck binding.
 *
 * The deck is up to eight borrowed 112x112 RGB565 covers and their album
 * titles, copied out of the library bridge's single 112x112 cache slot when
 * the screen is entered. Static storage, never heap (§12.10) and never
 * stack: 8 * 112 * 112 * 2 = 200,704 bytes in .bss beside the bridge's own
 * cover cache. A slot left NULL renders the built-in museum emblem.
 *
 * Split from den_app.c so the core stays within its line budget; the seams
 * are declared in den_app_memory_deck.h.
 */
#include "den_app_memory_deck.h"

#include "den_library_bridge.h"

#define APP_MEMORY_DECK_SLOTS 8u
#define APP_MEMORY_COVER_PX 112u
#define APP_MEMORY_TITLE_BYTES 48u

static den_rgb565 s_memory_covers[APP_MEMORY_DECK_SLOTS]
                                   [APP_MEMORY_COVER_PX * APP_MEMORY_COVER_PX];
static char s_memory_titles[APP_MEMORY_DECK_SLOTS][APP_MEMORY_TITLE_BYTES];
static const den_rgb565 *s_memory_cover_ptrs[APP_MEMORY_DECK_SLOTS];
static const char *s_memory_title_ptrs[APP_MEMORY_DECK_SLOTS];

void den_app_memory_deck_bind(den_app *app)
{
    den_library_bridge *lib = app->library;
    uint32_t i;
    uint8_t count = 0u;

    for (i = 0u; i < APP_MEMORY_DECK_SLOTS; ++i)
    {
        s_memory_cover_ptrs[i] = NULL;
        s_memory_title_ptrs[i] = NULL;
        s_memory_titles[i][0] = '\0';
    }
    if (lib != NULL && lib->open != 0u)
    {
        for (i = 0u; i < lib->album_win_len && count < APP_MEMORY_DECK_SLOTS;
             ++i)
        {
            uint64_t hash = lib->album_cover_hash[i];
            const den_rgb565 *cover;

            if (hash == 0u)
            {
                continue;
            }
            cover = den_library_bridge_cover_112(lib, hash);
            if (cover != NULL)
            {
                uint32_t b;
                for (b = 0u; b < APP_MEMORY_COVER_PX * APP_MEMORY_COVER_PX; ++b)
                {
                    s_memory_covers[count][b] = cover[b];
                }
                s_memory_cover_ptrs[count] = s_memory_covers[count];
            }
            if (lib->album_titles[i][0] != '\0')
            {
                uint32_t c = 0u;
                while (c + 1u < APP_MEMORY_TITLE_BYTES
                       && lib->album_titles[i][c] != '\0')
                {
                    s_memory_titles[count][c] = lib->album_titles[i][c];
                    ++c;
                }
                s_memory_titles[count][c] = '\0';
                s_memory_title_ptrs[count] = s_memory_titles[count];
            }
            ++count;
        }
    }
    den_ui_memory_set_deck(&app->ui_router.memory,
                           s_memory_cover_ptrs, s_memory_title_ptrs, count);
    app->memory_deck_bound = 1u;
}
