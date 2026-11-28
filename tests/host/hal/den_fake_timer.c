/* den_fake_timer.c — the register block described by den_fake_timer.h.
 *
 * The addresses are the chip's, repeated from `s5l87xx.h` rather than read
 * from den_regs_s5l8702.h, so that the model and the driver are two copies
 * that must agree (§12.17, and the same reason den_fake_panel.c repeats its
 * own).
 */
#include "den_fake_timer.h"

#include "den_fake_clock.h"

/* --- the chip this models -------------------------------------------------- */

#define R_RTIME      0x3C500012u
#define R_PLLMODE    0x3C500044u
#define CLK_BASE     0x3C500000u
#define CLK_END      0x3C500100u
#define R_TECON      0x3C7000A0u
#define R_TECMD      0x3C7000A4u
#define R_TEDATA0    0x3C7000A8u
#define R_TEPRE      0x3C7000B0u
#define R_TECNT      0x3C7000B4u

/* Gate 37 is the timer block. The number is the chip's (CLOCKGATE_TIMER in
 * `s5l87xx.h`) and is repeated here rather than read from den_clock.h, so the
 * model and the driver are two copies that must agree. */
#define GATE_TIMER   37u
#define TECMD_CLEAR  (1u << 1)
#define TECMD_ENABLE (1u << 0)

typedef struct den_fake_timer_model
{
    uint32_t count;
    uint32_t per_read;
    uint32_t rtime;
    uint32_t pllmode;
    uint32_t tecon;
    uint32_t tecmd;
    uint32_t tedata0;
    uint32_t tepre;
    uint32_t writes;
    uint8_t  running;
} den_fake_timer_model;

static den_fake_timer_model m;

/* --- the seam -------------------------------------------------------------- */

uint32_t den_hw_read32(uint32_t address)
{
    if (address == R_TECNT) {
        uint32_t value = m.count;

        if (m.running != 0u) {
            m.count += m.per_read;
        }
        return value;
    }
    if (address == R_RTIME) {
        return m.rtime;
    }
    if (address == R_PLLMODE) {
        return m.pllmode;
    }
    if ((address >= CLK_BASE) && (address < CLK_END)) {
        return den_fake_clock_read(address);
    }
    if (address == R_TECON) {
        return m.tecon;
    }
    if (address == R_TECMD) {
        return m.tecmd;
    }
    if (address == R_TEDATA0) {
        return m.tedata0;
    }
    if (address == R_TEPRE) {
        return m.tepre;
    }
    return 0u;
}

void den_hw_write32(uint32_t address, uint32_t value)
{
    if (address == R_TECNT) {
        m.count = value; /* the suite may place the counter directly */
        return;
    }
    if (address == R_RTIME) {
        /* A 16-bit register behind a 32-bit write. */
        m.rtime = value & 0xFFFFu;
        m.writes++;
        return;
    }
    if (address == R_PLLMODE) {
        m.pllmode = value;
        m.writes++;
        return;
    }
    if ((address >= CLK_BASE) && (address < CLK_END)) {
        den_fake_clock_write(address, value);
        m.writes++;
        return;
    }
    if (address == R_TECON) {
        m.tecon = value;
        m.writes++;
        return;
    }
    if (address == R_TECMD) {
        m.tecmd = value;
        if ((value & TECMD_CLEAR) != 0u) {
            m.count = 0u;
        }
        m.running = ((value & TECMD_ENABLE) != 0u) ? 1u : 0u;
        m.writes++;
        return;
    }
    if (address == R_TEDATA0) {
        m.tedata0 = value;
        m.writes++;
        return;
    }
    if (address == R_TEPRE) {
        m.tepre = value;
        m.writes++;
    }
}

/* A seam body is four functions; the clock uses two of them. */
void den_hw_clean_dcache(const void *base, uint32_t bytes)
{
    (void)base;
    (void)bytes;
}

void den_hw_wait_us(uint32_t us)
{
    (void)us;
}

/* --- the suite's side ------------------------------------------------------ */

void den_fake_timer_reset(void)
{
    m.count = 0u;
    m.per_read = 0u;
    m.rtime = 0u;
    m.pllmode = 0u;
    m.tecon = 0u;
    m.tecmd = 0u;
    m.tedata0 = 0u;
    m.tepre = 0u;
    m.writes = 0u;
    m.running = 0u;
    den_fake_clock_reset();
}

void den_fake_timer_run(uint32_t count)
{
    m.count = count;
    m.running = 1u;
    /* The gates the bootloader left enabled stay enabled. */
    den_fake_clock_reset();
    den_fake_clock_set_gate(GATE_TIMER, 1u);
}

void den_fake_timer_advance(uint32_t us)
{
    if (m.running != 0u) {
        m.count += us;
    }
}

void den_fake_timer_set_per_read(uint32_t us)
{
    m.per_read = us;
}

uint32_t den_fake_timer_writes(void)
{
    return m.writes;
}

int den_fake_timer_running(void)
{
    return (m.running != 0u) ? 1 : 0;
}
