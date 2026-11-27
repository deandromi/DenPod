/* den_clock.c — one call, and the reason it is in its own translation unit is
 * in den_clock.h: den_timer.h's error vocabulary cannot share a unit with the
 * display side's. */
#include "den_clock.h"

#include "den_timer.h"

uint32_t den_firmware_clock_us(void)
{
    return den_timer_now_us();
}
