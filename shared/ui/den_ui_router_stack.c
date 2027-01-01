/* den_ui_router_stack.c — the five-screen stack and product-entered screens. */
#include "den_ui_router_stack.h"

uint8_t den_ui_router_screen_allowed(const den_ui_router *router,
                                     den_ui_screen screen)
{
    static const uint8_t allowed[DEN_UI_SCREEN_COUNT] = {
        [DEN_UI_SCREEN_ROOT] = 1u,
        [DEN_UI_SCREEN_ALBUMS] = 1u,
        [DEN_UI_SCREEN_ALBUM_INFO] = 1u,
        [DEN_UI_SCREEN_NOW_PLAYING] = 1u,
        [DEN_UI_SCREEN_CHARGING] = 1u,
        [DEN_UI_SCREEN_SYNC] = 1u,
        [DEN_UI_SCREEN_ERROR] = 1u
    };

    if (router->safe_mode == 0u)
    {
        return 1u;
    }
    return (uint32_t)screen < (uint32_t)DEN_UI_SCREEN_COUNT
        ? allowed[(uint32_t)screen] : 0u;
}

uint8_t den_ui_router_push(den_ui_router *router, den_ui_screen screen)
{
    if (router->depth >= DEN_UI_ROUTER_DEPTH)
    {
        return 0u;
    }
    if ((router->active == DEN_UI_SCREEN_ERROR)
        && (screen != DEN_UI_SCREEN_ERROR))
    {
        router->error_retry_requested = 0u;
    }
    router->stack[router->depth] = screen;
    router->depth++;
    if (screen == DEN_UI_SCREEN_SETTINGS)
    {
        router->category = router->category_row = 0u;
    }
    if (screen == DEN_UI_SCREEN_GAMES)
    {
        router->extras_page = DEN_UI_EXTRAS_GAMES;
        router->similar_open = 0u;
    }
    router->active = screen;
    return 1u;
}

static uint8_t den_ui_router_stack_is_anywhere(den_ui_screen screen)
{
    return (uint8_t)((screen == DEN_UI_SCREEN_NOW_PLAYING)
                     || (screen == DEN_UI_SCREEN_CHARGING)
                     || (screen == DEN_UI_SCREEN_SYNC)
                     || (screen == DEN_UI_SCREEN_ERROR));
}

uint8_t den_ui_router_push_or_replace(den_ui_router *router,
                                      den_ui_screen screen)
{
    if (router->depth < DEN_UI_ROUTER_DEPTH)
    {
        return den_ui_router_push(router, screen);
    }
    if ((router->active == DEN_UI_SCREEN_ERROR)
        && (screen != DEN_UI_SCREEN_ERROR))
    {
        router->error_retry_requested = 0u;
    }
    router->depth = DEN_UI_ROUTER_DEPTH;
    router->stack[DEN_UI_ROUTER_DEPTH - 1u] = screen;
    router->active = screen;
    return 1u;
}

void den_ui_router_pop(den_ui_router *router)
{
    den_ui_screen previous = router->active;
    den_ui_screen next;

    if (router->depth <= 1u)
    {
        next = DEN_UI_SCREEN_ROOT;
        router->depth = 1u;
        router->active = next;
    }
    else
    {
        router->depth--;
        next = router->stack[router->depth - 1u];
        router->active = next;
    }
    if ((previous == DEN_UI_SCREEN_ERROR) && (next != DEN_UI_SCREEN_ERROR))
    {
        router->error_retry_requested = 0u;
    }
}

void den_ui_router_hold(den_ui_router *router)
{
    if (router->active == DEN_UI_SCREEN_ERROR)
    {
        router->error_retry_requested = 0u;
    }
    router->depth = 1u;
    router->stack[0] = DEN_UI_SCREEN_ROOT;
    router->active = DEN_UI_SCREEN_ROOT;
    den_ui_root_press_menu(&router->root);
}

void den_ui_router_set_safe_mode(den_ui_router *router, uint8_t enabled)
{
    if (router == NULL)
    {
        return;
    }
    router->safe_mode = (enabled != 0u) ? 1u : 0u;
    if ((router->safe_mode != 0u)
        && (den_ui_router_screen_allowed(router, router->active) == 0u))
    {
        den_ui_router_hold(router);
    }
}

uint8_t den_ui_router_safe_mode(const den_ui_router *router)
{
    if (router == NULL)
    {
        return 0u;
    }
    return router->safe_mode;
}

den_err den_ui_router_show(den_ui_router *router, den_ui_screen screen)
{
    if (router == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (((uint32_t)screen >= (uint32_t)DEN_UI_SCREEN_COUNT)
        || ((uint32_t)screen == 11u))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (screen != router->active)
    {
        router->history_open = 0u;
        router->game_options = 0u;
        router->confirm_restart = 0u;
    }
    if (screen == DEN_UI_SCREEN_ROOT)
    {
        den_ui_router_hold(router);
        return DEN_OK;
    }
    if (screen == router->active)
    {
        return DEN_OK;
    }
    if (den_ui_router_screen_allowed(router, screen) == 0u)
    {
        return DEN_ERR_STATE;
    }
    if (den_ui_router_stack_is_anywhere(screen) != 0u)
    {
        if (den_ui_router_push_or_replace(router, screen) == 0u)
        {
            return DEN_ERR_STATE;
        }
        return DEN_OK;
    }
    if (den_ui_router_push(router, screen) == 0u)
    {
        return DEN_ERR_STATE;
    }
    return DEN_OK;
}
