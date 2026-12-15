/* den_hw_host.c — the register seam, answered by the models in this directory.
 *
 * This is the whole of the host HAL: four functions. Everything above them —
 * the command sequences, the window arithmetic, the descriptor chain, the
 * dirty-row state machine, the wake order and the I2C handshake — is the
 * device's own source, so a green suite says something about the firmware and
 * not about a copy of it (§12.17).
 *
 * Two models, one per block of the address map. The split is by address because
 * that is the only thing the seam carries: den_i2c.c and den_lcd.c both write
 * "a register", and the decoder below is what a chip would be.
 */
#include "den_hw.h"
#include "den_fake_i2c.h"
#include "den_fake_panel.h"

/* The I2C controller of bus 0, from `s5l87xx.h` IIC_BASE 0x3C600000. Bus 1 is
 * three megabytes higher and is not modelled, because nothing in this lane
 * uses it yet — an address that no model answers reads as zero and fails
 * loudly in a suite rather than silently in the field. */
#define FP_I2C_LO 0x3C600000u
#define FP_I2C_HI 0x3C600100u

/* One latched wheel packet. Acknowledge the interrupt to consume it. */
static uint32_t wheel_packet;
static uint32_t wheel_pending;

uint32_t den_hw_read32(uint32_t addr)
{
    if (addr == 0x3C200014u)
        return wheel_pending;
    if (addr == 0x3C200018u)
        return wheel_packet;
    if ((addr >= FP_I2C_LO) && (addr < FP_I2C_HI)) {
        return fp_i2c_read(addr);
    }
    return fp_read(addr);
}

void den_hw_write32(uint32_t addr, uint32_t value)
{
    if (addr == 0x3C200018u) {
        wheel_packet = value;
        wheel_pending = 1u;
        return;
    }
    if (addr == 0x3C200014u) {
        wheel_pending &= ~value;
        return;
    }
    if ((addr >= FP_I2C_LO) && (addr < FP_I2C_HI)) {
        fp_i2c_write(addr, value);
        return;
    }
    fp_write(addr, value);
}

void den_hw_clean_dcache(const void *base, uint32_t bytes)
{
    (void)base;
    fp_note_cache_clean(bytes);
}

void den_hw_wait_us(uint32_t us)
{
    fp_note_wait_us(us);
}
