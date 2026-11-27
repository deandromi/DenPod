/* den_hw_device.c — the device implementation of the register seam.
 *
 * Compiled for arm-elf-eabi-gcc 9.5.0 (§13.11) with -mcpu=arm926ej-s -marm.
 * The CP15 cache loop is the only place outside the entry point and the MMU
 * set-up that carries an instruction the C compiler cannot express; §13.4's
 * closed list covers the entry point, the MMU and "nothing else", so this file
 * is the one item that list has to grow by, and it is named in the PR rather
 * than assumed.
 */
#include "den_hw.h"

#define DEN_CACHE_LINE_BYTES 32u

uint32_t den_hw_read32(uint32_t addr)
{
    return *(volatile uint32_t *)addr;
}

void den_hw_write32(uint32_t addr, uint32_t value)
{
    *(volatile uint32_t *)addr = value;
}

void den_hw_clean_dcache(const void *base, uint32_t bytes)
{
    uint32_t line = (uint32_t)base & ~(DEN_CACHE_LINE_BYTES - 1u);
    uint32_t end = ((uint32_t)base + bytes + DEN_CACHE_LINE_BYTES - 1u)
                   & ~(DEN_CACHE_LINE_BYTES - 1u);

    for (; line < end; line += DEN_CACHE_LINE_BYTES)
    {
        /* DCCMVAC: clean data cache line by MVA to point of coherency. */
        __asm__ volatile ("mcr p15, 0, %0, c7, c10, 1" : : "r" (line) : "memory");
    }
    /* Drain the write buffer so the lines reach DRAM before the DMA starts. */
    __asm__ volatile ("mcr p15, 0, %0, c7, c10, 4" : : "r" (0) : "memory");
}

void den_hw_wait_us(uint32_t us)
{
    /* The S5L8702 timer that owns this is core's, not the HAL's (§12.2); the
     * loop below is a conservative stand-in for a bring-up build and says so.
     * Until core's timer exists, every sequence delay is at least as long as
     * asked for, which is the safe direction: a panel talked to too early is
     * a panel that does nothing, one talked to late is merely slow.
     */
    volatile uint32_t n = us * 12u;
    while (n != 0u)
    {
        n--;
    }
}
