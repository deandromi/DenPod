/* den_boot_dfu.h — the Menu+Select repair hold, and nothing else.
 *
 * §1.5 gives a first image one recovery path: Apple's first stage, which is
 * reached by the SoC's own DFU gesture and not by anything this program can
 * call. This module does not enter DFU and cannot. It does the one thing the
 * gesture needs from software: while Menu and Select are both held it stays out
 * of the way — no ATA power, no disk open, no jump — so the S5L8702's PMU timer
 * can run its own countdown and reset into DFU cleanly. Releasing either button
 * before that countdown finishes returns to normal boot.
 *
 * The donor shape is Rockbox `bootloader/ipod-s5l87xx.c`'s early button check:
 * a short settle wait, one read, and a loop while the combination is held.
 *
 * §12.3: this file contains no address and reads no register. The raw word and
 * the clock arrive through the two readers the caller passes, which is also why
 * the host suite can model a held wheel without a device.
 */
#ifndef DEN_BOOT_DFU_H
#define DEN_BOOT_DFU_H

#include <stdint.h>

#include "den_wheel.h"

/* A chosen number (§14.2), matching the donor's settle: long enough for the
 * wheel and button lines to stop bouncing after the cold-boot GPIO setup, short
 * enough that a normal boot does not appear to pause. */
#define DEN_BOOT_DFU_SETTLE_US 50000u

/* The hold is the raw contact word, not the decoded button set: at this point
 * in the boot no `den_wheel` has been polled or debounced. Both bits must be
 * present in the same sample. */
#define DEN_BOOT_DFU_HOLD_RAW (DEN_WHEEL_RAW_MENU | DEN_WHEEL_RAW_CENTRE)

/* Wait out the settle window and, if Menu and Select are both held, spin until
 * one is released or the hardware's own DFU timer takes the device. Returns
 * either way; it never returns a status, because there is nothing the caller
 * may do with one and a hold that ends early is simply a normal boot.
 *
 * `wheel_read` is `den_board_6g_wheel_read`'s shape. `now_us` may be NULL, in
 * which case the settle window is not waited and the wheel is sampled once;
 * the counter is optional so a caller without a started clock can still use
 * the check. A NULL `wheel_read` returns immediately — a check that cannot read
 * the wheel must not be the reason a boot stops. */
void den_boot_dfu_wait(uint32_t (*wheel_read)(void), uint32_t (*now_us)(void));

#endif /* DEN_BOOT_DFU_H */
