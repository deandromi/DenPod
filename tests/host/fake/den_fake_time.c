/* den_fake_time.c — see the header for which face is which.
 */
#include "den_fake_time.h"

#include <time.h>

static uint32_t s_fake;

void den_fake_time_reset(void)
{
    s_fake = 0u;
}

void den_fake_time_set(uint32_t us)
{
    s_fake = us;
}

void den_fake_time_advance(uint32_t us)
{
    s_fake = (uint32_t)(s_fake + us);
}

uint32_t den_fake_time_read(void)
{
    return s_fake;
}

uint32_t den_fake_time_now(void)
{
    return s_fake;
}

uint32_t den_fake_time_real_read(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
    {
        return 0u;
    }
    /* The low 32 bits of microseconds: 71 minutes of range, which is the range
     * every timestamp in this project is designed around (den_time.h). */
    return (uint32_t)(((uint64_t)ts.tv_sec * 1000000u)
                      + ((uint64_t)ts.tv_nsec / 1000u));
}
