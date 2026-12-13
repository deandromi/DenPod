/* den_fake_hw.c — see den_fake_hw.h. The host `den_hw_wfi`: count the call,
 * optionally advance the fake time total, and return at once (a host process
 * has nothing to wait for; the suite decides what the wake meant). */
#include "den_fake_hw.h"

#include "den_hw.h"

static uint32_t s_wfi_calls;
static uint32_t s_time_us;
static uint32_t s_wakeup_us;

void den_fake_hw_reset(void)
{
    s_wfi_calls = 0u;
    s_time_us = 0u;
    s_wakeup_us = 0u;
}

uint32_t den_fake_hw_wfi_calls(void)
{
    return s_wfi_calls;
}

uint32_t den_fake_hw_time_us(void)
{
    return s_time_us;
}

void den_fake_hw_set_wakeup_us(uint32_t us)
{
    s_wakeup_us = us;
}

void den_hw_wfi(void)
{
    s_wfi_calls++;
    s_time_us += s_wakeup_us;
}
