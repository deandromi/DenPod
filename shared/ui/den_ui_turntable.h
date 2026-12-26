/* den_ui_turntable.h — the Lyrics pane's record player. */
#ifndef DEN_UI_TURNTABLE_H_INCLUDED
#define DEN_UI_TURNTABLE_H_INCLUDED

#include "den_ui_now_playing.h"

enum { DEN_UI_TURNTABLE_STEP_US = 16384 };

static inline unsigned den_ui_turntable_step(uint32_t rotation)
{
    return (rotation / DEN_UI_TURNTABLE_STEP_US) & 127u;
}

/* Present every third angle when only the platter is moving. */
static inline int den_ui_turntable_due(uint32_t rotation, uint32_t elapsed)
{
    uint32_t phase = rotation & (DEN_UI_TURNTABLE_STEP_US - 1u);
    return elapsed >= 3u * DEN_UI_TURNTABLE_STEP_US - phase;
}

void den_ui_turntable_draw(den_ui_frame *frame, const den_ui_now_playing *np);

#endif /* DEN_UI_TURNTABLE_H_INCLUDED */
