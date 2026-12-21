/* den_boot_refuse.h — what happens after a refusal's error dwell.
 *
 * §10.5 sends a boot with no eligible slot to §8, and §8.11 accepts that a
 * device in the room stays in the room when no Mac is nearby. A reset loop is
 * not "staying in the room": it re-spins the disk, re-appends the refusal
 * record and re-dwells on every cycle until the battery is empty. This module
 * is the policy that separates a refusal a reset may fix from one it cannot,
 * and the bounded VBUS settle that decides whether a cable is really there
 * before Service Mode is offered.
 *
 * §12.3: this file contains no address and reads no register. The VBUS sample
 * and the clock arrive through readers the caller passes, which is also why
 * the host suite can model a glitching cable without a device.
 */
#ifndef DEN_BOOT_REFUSE_H
#define DEN_BOOT_REFUSE_H

#include <stdint.h>

/* VBUS sample results for den_boot_refuse_vbus_settle(). A failed PMU read
 * is its own value, not a zero: "the read failed" and "the cable is absent"
 * are different facts, and only one of them justifies powering off. */
#define DEN_BOOT_VBUS_ABSENT     0u /* read succeeded, no VBUS present */
#define DEN_BOOT_VBUS_CONNECTED  1u /* read succeeded, VBUS present */
#define DEN_BOOT_VBUS_UNKNOWN    2u /* the PMU read itself failed */

/* VBUS must read the same way for this long before it is trusted. Matches
 * the 100 ms absent-VBUS debounce in den_boot_service_run(), so a brief
 * glitch on the cable neither enters nor exits Service Mode by accident. */
#define DEN_BOOT_REFUSE_VBUS_SETTLE_US 100000u

/* Maximum time to wait for a stable VBUS reading before giving up. Mirrors
 * the 15 s DEN_BOOT_VBUS_DROP_TIMEOUT_US in main.c: long enough for a user
 * to plug in after seeing the error room, short enough that the power-off
 * that follows is always reached (§10.9: every hardware wait is bounded). */
#define DEN_BOOT_REFUSE_VBUS_TIMEOUT_US 15000000u

/* Returns 1 when this refusal is terminal — rebooting cannot change the
 * outcome, and the device must power off (after any Service Mode session)
 * rather than reset. Only NO_IMAGE (step 4, DEN_REFUSE_NO_IMAGE) qualifies:
 * den_bootstate_choose has already marked every eligible slot failed, so
 * the next boot would reach the same refusal. Every other refusal may be
 * transient — a glitched read, a brief brown-out, a timeout — and resets. */
uint8_t den_boot_refuse_is_terminal(uint32_t step, uint32_t detail);

/* Returns 1 when a refusal record should be appended to the 0xDF state log,
 * 0 when it should be skipped. A terminal refusal whose loaded boot state
 * already records the same last_reason has been recorded; appending again
 * on every boot of a loop churns the append-only log without new
 * information (§8.5: the reason is recorded, not recited). */
uint8_t den_boot_refuse_should_log(uint32_t step, uint32_t detail,
                                    uint32_t last_reason, uint8_t state_loaded);

/* Sample VBUS through `vbus_read` until the reading holds the same value
 * for `settle_us` microseconds, or `timeout_us` microseconds elapses.
 *
 * `vbus_read` returns DEN_BOOT_VBUS_CONNECTED, DEN_BOOT_VBUS_ABSENT, or
 * DEN_BOOT_VBUS_UNKNOWN when the PMU read itself failed. A failed read is
 * not proof of absence: it resets the stability window rather than counting
 * toward it, so a PMU that drops reads during a cable attach does not
 * produce a false "connected" or a false "absent".
 *
 * Returns DEN_BOOT_VBUS_CONNECTED or DEN_BOOT_VBUS_ABSENT when a value held
 * stable for the full settle window, or DEN_BOOT_VBUS_UNKNOWN when the
 * timeout elapsed without one. A NULL `vbus_read` returns
 * DEN_BOOT_VBUS_UNKNOWN at once. A NULL `now_us` degrades to a single
 * sample with no stability window. The wait is bounded by `timeout_us`
 * and by an internal sample ceiling, so a clock that stops advancing
 * cannot spin forever (§10.9). */
uint8_t den_boot_refuse_vbus_settle(uint8_t (*vbus_read)(void *),
                                     void *context,
                                     uint32_t (*now_us)(void),
                                     uint32_t settle_us,
                                     uint32_t timeout_us);

#endif /* DEN_BOOT_REFUSE_H */
