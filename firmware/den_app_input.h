/* den_app_input.h — the input module's contract within the den_app family.
 *
 * Not public API: main.c, the bridges and the suites use den_app.h alone.
 * These are the seams den_app.c and den_app_power.c call into den_app_input.c.
 */
#ifndef DEN_APP_INPUT_H_INCLUDED
#define DEN_APP_INPUT_H_INCLUDED

#include "den_app.h"

/* The input participant's step, registered by den_app_init (§6.7's first
 * slice: the wheel is polled before the painter, §11.13). */
void den_app_input_step(den_sched_participant *self, den_time_t deadline);

/* Forget every held button without fabricating a release edge (§6.6's Hold
 * engage, and Charge Hold's entry). */
void den_app_input_reset_held(den_app *app);

/* Service the library window once per pass when input did not already. */
void den_app_input_service_library(den_app *app);

#endif /* DEN_APP_INPUT_H_INCLUDED */
