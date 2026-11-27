/* DenPod HAL — the two things a boot can do with power: run, or start again.
 *
 * There is no power-off here. The 6G's power switch is handled by the PMU over
 * I2C, and turning the device off is a service of §10.8, not of an image whose
 * job is to prove it runs. A reset is different: it needs one register write,
 * and it is the difference between a device that can come back and one that
 * has to be left until its battery drains.
 */
#ifndef DEN_POWER_H
#define DEN_POWER_H

/* Reset the SoC. Never returns: the core restarts at the first stage, which is
 * the only recovery path a first image can offer (§1.5).
 *
 * The write is the donor's: `system_reboot()` stores 0x100000 into WDTCON and
 * spins. Its meaning is undocumented; its use is not — it is what reboots this
 * device every time its firmware asks to.
 */
void den_power_reset(void) __attribute__((noreturn));

#endif /* DEN_POWER_H */
