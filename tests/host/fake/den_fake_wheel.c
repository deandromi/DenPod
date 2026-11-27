/* den_fake_wheel.c — a switch and an encoder.
 */
#include "den_fake_wheel.h"

#include "den_wheel.h"

static uint32_t s_raw;

void den_fake_wheel_reset(void)
{
    s_raw = 0u;
}

void den_fake_wheel_set_raw(uint32_t raw)
{
    s_raw = raw;
}

uint32_t den_fake_wheel_raw(void)
{
    return s_raw;
}

uint32_t den_fake_wheel_read(void)
{
    return s_raw;
}

void den_fake_wheel_set_phase(uint8_t phase)
{
    const uint8_t bits = (uint8_t)(phase & 3u);

    s_raw = (uint32_t)(s_raw & ~(DEN_WHEEL_RAW_PHASE_A | DEN_WHEEL_RAW_PHASE_B));
    if ((bits & 2u) != 0u)
    {
        s_raw |= DEN_WHEEL_RAW_PHASE_A;
    }
    if ((bits & 1u) != 0u)
    {
        s_raw |= DEN_WHEEL_RAW_PHASE_B;
    }
}

static uint8_t current_phase(void)
{
    uint8_t phase = 0u;

    if ((s_raw & DEN_WHEEL_RAW_PHASE_A) != 0u)
    {
        phase = (uint8_t)(phase | 2u);
    }
    if ((s_raw & DEN_WHEEL_RAW_PHASE_B) != 0u)
    {
        phase = (uint8_t)(phase | 1u);
    }
    return phase;
}

/* The detent sequence, indexed by the current (A << 1) | B. Only one bit
 * changes per step, which is what a quadrature encoder actually produces and
 * what den_wheel.c's decode table expects. */
static const uint8_t k_forward[4] = { 1u, 3u, 0u, 2u };
static const uint8_t k_backward[4] = { 2u, 0u, 3u, 1u };

void den_fake_wheel_quarter(int direction)
{
    const uint8_t phase = current_phase();
    const uint8_t next = (direction >= 0) ? k_forward[phase] : k_backward[phase];

    den_fake_wheel_set_phase(next);
}

void den_fake_wheel_turn(int steps)
{
    uint8_t i;
    int remaining = (steps < 0) ? -steps : steps;
    const int direction = (steps < 0) ? -1 : 1;

    while (remaining > 0)
    {
        for (i = 0u; i < 4u; i++)
        {
            den_fake_wheel_quarter(direction);
        }
        remaining--;
    }
}

void den_fake_wheel_press(uint32_t raw_mask, int down)
{
    if (down != 0)
    {
        s_raw |= raw_mask;
    }
    else
    {
        s_raw = (uint32_t)(s_raw & ~raw_mask);
    }
}
