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

void den_hw_wfi(void)
{
    uint32_t r0 = 0u;

    /* WFI: wait for interrupt. Exits when an enabled VIC IRQ asserts nIRQ,
     * even with CPSR I=1 (ARM926EJ-S TRM); no handler runs. */
    __asm__ volatile ("mcr p15, 0, %0, c7, c0, 4" : : "r" (r0) : "memory");
}

void den_hw_wait_us(uint32_t us)
{
    /* The S5L8702 runs at 108 MHz after ROM boot and 216 MHz under PLL2.
     * At 216 MHz a three-cycle busy loop takes ~72 iterations per microsecond,
     * ensuring every delay is at least `us` microseconds. Chunk at 59,000,000 us
     * so `chunk * 72u` stays below UINT32_MAX. */
    while (us != 0u)
    {
        uint32_t chunk = (us > 59000000u) ? 59000000u : us;
        volatile uint32_t n = chunk * 72u;

        while (n != 0u)
        {
            n--;
        }
        us -= chunk;
    }
}
