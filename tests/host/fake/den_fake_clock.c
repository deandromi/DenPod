/* den_fake_clock.c — see den_fake_clock.h.
 *
 * This model deliberately refuses an unknown clock address with an abort. A
 * test that reads a wrong address and gets zero is indistinguishable from a
 * gate that is on, which is exactly how two drivers kept two addresses for one
 * block while every suite stayed green.
 */
#include "den_fake_clock.h"

#include <stdio.h>
#include <stdlib.h>

/* PWRCON(i) = 0x3C500048 + 4*i. Source: Rockbox `firmware/export/s5l87xx.h`,
 * repeated here on purpose so the model and the driver are two copies of the
 * chip that must agree (§12.17). */
#define R_PWRCON_BASE 0x3C500048u
#define R_PWRCON_WORDS (DEN_FAKE_CLOCK_GATES / 32u)

static uint32_t s_word[R_PWRCON_WORDS];

static void bad_address(uint32_t address)
{
    fprintf(stderr,
            "fake clock: 0x%08x is not a PWRCON word (0x%08x..0x%08x)\n",
            (unsigned)address, (unsigned)R_PWRCON_BASE,
            (unsigned)(R_PWRCON_BASE + (4u * R_PWRCON_WORDS) - 4u));
    abort();
}

static uint32_t word_of(uint32_t address)
{
    uint32_t offset;

    if (address < R_PWRCON_BASE)
    {
        bad_address(address);
    }
    offset = address - R_PWRCON_BASE;
    if (((offset & 3u) != 0u) || ((offset >> 2) >= R_PWRCON_WORDS))
    {
        bad_address(address);
    }
    return offset >> 2;
}

void den_fake_clock_reset(void)
{
    uint32_t i;

    for (i = 0u; i < R_PWRCON_WORDS; i++)
    {
        s_word[i] = 0xFFFFFFFFu; /* every gate masked off */
    }
}

uint32_t den_fake_clock_read(uint32_t address)
{
    return s_word[word_of(address)];
}

void den_fake_clock_write(uint32_t address, uint32_t value)
{
    s_word[word_of(address)] = value;
}

int den_fake_clock_enabled(uint32_t gate)
{
    if (gate >= DEN_FAKE_CLOCK_GATES)
    {
        return 0;
    }
    return ((s_word[gate >> 5] & (1u << (gate & 31u))) == 0u) ? 1 : 0;
}

void den_fake_clock_set_gate(uint32_t gate, uint8_t enabled)
{
    uint32_t bit;

    if (gate >= DEN_FAKE_CLOCK_GATES)
    {
        fprintf(stderr, "fake clock: gate %u is outside the model\n",
                (unsigned)gate);
        abort();
    }
    bit = 1u << (gate & 31u);
    if (enabled != 0u)
    {
        s_word[gate >> 5] &= ~bit;
    }
    else
    {
        s_word[gate >> 5] |= bit;
    }
}
