/* den_fake_hw.h — the host body of `den_hw_wfi`, and its counters.
 *
 * §12.17: den_hw.h has two bodies. The device body (den_hw_device.c) executes
 * the ARM926EJ-S WFI; this one counts it. It deliberately provides ONLY
 * `den_hw_wfi`: each host suite already defines its own den_hw_read32 /
 * write32 / clean_dcache / wait_us model, and a second definition of those
 * would collide. A suite links this file alongside its own den_hw body
 * whenever it links code that can sleep (den_board_6g_idle_us).
 *
 * The wakeup interval is test-controllable: when set, each WFI advances the
 * fake microsecond total by that many microseconds (the sleep ended because
 * that much time passed — a timer expiry, a DMA retirement or a wheel
 * packet, as the suite chooses to tell it). Zero (the reset state) means a
 * WFI costs no fake time, which is the right model for a wake the suite
 * drives by hand.
 */
#ifndef DEN_FAKE_HW_H
#define DEN_FAKE_HW_H

#include <stdint.h>

/* Clear the WFI counter, the fake-time total and the wakeup interval. */
void den_fake_hw_reset(void);

/* How many times `den_hw_wfi` has been called since the reset. */
uint32_t den_fake_hw_wfi_calls(void);

/* Fake microseconds accumulated by WFI sleeps since the reset. */
uint32_t den_fake_hw_time_us(void);

/* Fake microseconds each subsequent WFI advances the total by. */
void den_fake_hw_set_wakeup_us(uint32_t us);

#endif /* DEN_FAKE_HW_H */
