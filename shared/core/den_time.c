/* den_time.c — see den_time.h for why the source is injected and why 32 bits
 * are enough.
 */
#include "den_time.h"

/* §13.14 permits mutable state in core and nowhere above it. There is exactly
 * one clock in the machine, so there is exactly one source pointer here. */
static den_time_read_fn s_read;
static den_time_t s_last;

den_status_t den_time_init(den_time_read_fn read)
{
    if (read == 0)
    {
        return DEN_ERR_INVALID;
    }
    s_read = read;
    s_last = read();
    return DEN_OK;
}

den_time_t den_time_now(void)
{
    if (s_read == 0)
    {
        return s_last;
    }
    s_last = s_read();
    return s_last;
}

den_time_t den_time_since(den_time_t then)
{
    /* Unsigned subtraction: wraps correctly, costs no divide (§1.2). */
    return (den_time_t)(den_time_now() - then);
}

int den_time_reached(den_time_t now, den_time_t deadline)
{
    /* The comparison is on the difference, so a deadline that wrapped is still
     * in the future: a signed view of an unsigned difference is the standard
     * trick and the only place in this project that relies on it. */
    return ((int32_t)(now - deadline) >= 0) ? 1 : 0;
}

uint32_t den_time_max_u32(uint32_t a, uint32_t b)
{
    return (a > b) ? a : b;
}

uint32_t den_time_add_us(den_time_t now, uint32_t us)
{
    return (uint32_t)(now + us);
}
