/* den_ui_motion.h — router-driven motion sampling and frame scheduling. */
#ifndef DEN_UI_MOTION_H_INCLUDED
#define DEN_UI_MOTION_H_INCLUDED

#include "den_ui_router.h"

void den_ui_motion_turn(den_ui_motion *m, const den_ui_router *r,
                        int32_t rows, uint32_t now);
int den_ui_motion_due(const den_ui_motion *m, const den_ui_router *r,
                      uint32_t now);
void den_ui_motion_sample(den_ui_motion *m, const den_ui_router *r,
                          uint32_t now);

#endif /* DEN_UI_MOTION_H_INCLUDED */
