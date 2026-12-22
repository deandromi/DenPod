/* den_board_6g.h — the facts of the 6G board, and nothing else.
 *
 * §12.6: board/ contains no shared logic, only the facts of a board — the
 * moment a board file grows an `if`, the abstraction has failed somewhere
 * above it. Selecting a panel is therefore a table index, not a branch.
 */
#ifndef DEN_BOARD_6G_H_INCLUDED
#define DEN_BOARD_6G_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_lcd.h"
#include "den_pmu.h"

#define DEN_BOARD_6G_PANEL_W 320u
#define DEN_BOARD_6G_PANEL_H 240u
#define DEN_BOARD_6G_PANEL_TYPES 4u

/* Program the 6G board's clocks, GPIO pin mux, PMU rails (LCD, backlight NFET,
 * SDRAM) and MIU SDRAM controller from cold boot (donor system_preinit). */
den_err den_board_6g_preinit(den_pmu *pmu);

/* Switch the 6G's ATA disk power rail (PCF50635 AUTOLDO, reg 0x1B). */
den_err den_board_6g_ata_power(den_pmu *pmu, uint8_t on);

/* Enter the PMU's standby/power-off state with a wake on either external
 * supply: cut the ATA rail, enable EXTON1 and EXTON2 in OOCWAKE (0x0D), then
 * write GOSTDBY in OOCSHDWN (0x0C). The donor is ipod6g/power-6g.c power_off()
 * and pmu-6g.c pmu_set_wake_condition()/pmu_enter_standby(). The last write
 * removes the CPU's supply on a device; on the host it is only an I2C byte, so
 * this stays unit-testable. */
den_err den_board_6g_power_off(den_pmu *pmu);

/* Whether a USB host is applying VBUS, from the PCF50635's OOCSTAT (reg 0x12)
 * EXTON2 bit (0x04). OOCSTAT is the OOC comparator's live, debounced level, not
 * a latched edge (PCF50633 user manual, Table 14), so the caller may poll it at
 * any time — including long after boot. The PMU's EXTON2 interrupt is only the
 * edge notification; masking it does not stop OOCSTAT from following the pin,
 * which is why the main loop reads the register instead of taking an interrupt
 * (§12.11). */
den_err den_board_6g_usb_vbus(den_pmu *pmu, uint8_t *connected);

/* Whether the hold switch is engaged, from the PCF50635's GPIOSTAT (reg 0x87)
 * GPIO2 bit (0x02). GPIO2 is active-low on this board: the bit clear is held,
 * set is released (donor ipod6g/pmu-6g.c pmu_read_inputs_gpio()). Returns
 * DEN_ERR_ARGUMENT for a missing or uninitialised PMU or a missing output,
 * `*held` is written only on success, and the bus's error is propagated. */
den_err den_board_6g_hold(den_pmu *pmu, uint8_t *held);

/* Drive the LTC4066's USB current-control pins through the S5L8702's GPIOCMD
 * register (donor ipod6g/power-6g.c usb_charging_maxcurrent_change()):
 * port 11 pin 7 is SUSP (non-zero `suspend` stops any draw over USB), port 11
 * pin 6 is HPWR (non-zero `high_power` selects the 500 mA limit, zero the
 * 100 mA limit), and port 12 pin 1 disables battery charge except at the
 * high-power limit. */
void den_board_6g_usb_power(uint8_t high_power, uint8_t suspend);

/* One reading of the battery: the voltage the PMU measures, the percentage the
 * voltage maps to, and what the charge state machine says.
 *
 * `millivolts` comes from the PCF50635's BATSNS channel in subtractive mode at
 * 10-bit resolution, converted with the donor's own arithmetic
 * (`pmu_adc_raw2mv()`: 2000 mV full scale, 2250 mV offset, divided by 1023).
 * `percent` is the donor's discharge curve (`powermgmt-6g.c`
 * `percent_to_volt_discharge`), interpolated between its eleven points, with
 * 0% at 3500 mV and 100% at 4170 mV and the input clamped to the Li-Ion range
 * 3400..4180 mV. Both are integer from end to end — no divide helper, no float
 * (§1.2, §11.4).
 *
 * `usb_present` is OOCSTAT.EXTON2; `charging` and `full` are the charge state
 * machine's MBC field in MBCS2, with MBCS1's adapter-present bit confirming
 * that a "full" reading still has a supply behind it. The curve is the donor's
 * nominal one, not a measurement of this cell: §14.3's battery item names the
 * discharge measurement that will replace it. */
typedef struct den_battery_status
{
    uint16_t millivolts;
    uint8_t  percent;
    uint8_t  charging;
    uint8_t  full;
    uint8_t  usb_present;
} den_battery_status;

/* Read the battery. Returns DEN_ERR_ARGUMENT for a missing PMU or output,
 * DEN_ERR_STATE for a PMU that was not initialised, DEN_ERR_TIMEOUT when the
 * ADC's ready bit never rose inside the chosen 100 ms / 20,000-poll bounds,
 * and the bus's error if a register read failed. The time bound is chosen, not
 * a hardware measurement (§14.2/§14.7). `out` is written only on success. */
den_err den_board_6g_battery(den_pmu *pmu, den_battery_status *out);

/* The panel this board is fitted with, chosen by the two ID straps on port 6
 * (donor firmware/target/arm/s5l8702/ipod6g/lcd-6g.c lcd_target_get_info). */
const den_lcd_panel *den_board_6g_panel(void);

/* CPU performance levels for `den_board_6g_set_cpu_perf`. The numeric order
 * is the step order: BOOST (216/108/54 MHz) steps up through NORMAL
 * (108/108/54) to CRUISE (54/54/27), and BOOST <-> CRUISE always passes
 * through NORMAL. The boot default is NORMAL. */
enum {
    DEN_BOARD_PERF_BOOST = 0u,
    DEN_BOARD_PERF_NORMAL = 1u,
    DEN_BOARD_PERF_CRUISE = 2u
};

/* Set the CPU/perf level: CLKCON1 dividers, the SM1 (IRAM1) divider and the
 * DOWN1 core voltage together (Rockbox `soc_set_system_divs` values).
 *   BOOST:  CLKCON1 0x00404101, SM1_DIV 3, DOWN1OUT 0x13 (1100 mV)
 *   NORMAL: CLKCON1 0x40404101, SM1_DIV 3, DOWN1OUT 0x13 (1100 mV)
 *   CRUISE: CLKCON1 0x41414301, SM1_DIV 1, DOWN1OUT 0x0F (1000 mV)
 * Voltage ordering is the safety rule: DOWN1OUT is raised BEFORE stepping
 * the clocks up and lowered only AFTER stepping them down, and a move
 * between BOOST and CRUISE steps through NORMAL one level at a time.
 * Reserved CLKCON1 bits (31, 23, 15, 7:6) are preserved; when the [30:24]
 * field changes, CLKCON0's CPU-div bit is cleared and its busy bits are
 * polled with the bounded DEN_CLOCK_SPIN_LIMIT (a fake that never clears
 * them exhausts the count and the call proceeds — it cannot hang).
 * The current level is tracked in board state (default NORMAL) and read
 * back with `den_board_6g_cpu_perf`. Returns DEN_ERR_ARGUMENT for a missing
 * or uninitialised PMU or a level outside the enum, and the PMU bus error
 * if a voltage write is refused (an upward step then never touches the
 * clocks; a downward step's clocks have moved but the voltage is still
 * the higher, safe one).
 * This file is also linked into the bootloader, so the implementation is
 * deliberately only tables and one step helper. */
den_err den_board_6g_set_cpu_perf(den_pmu *pmu, uint8_t level);

/* The perf level the board state currently records. */
uint8_t den_board_6g_cpu_perf(void);

/* Sleep the CPU for up to `max_us` microseconds with zero handlers: Timer F
 * counts the interval on ECLK at 1 MHz (TFPRE 11), VIC0INTENABLE gains the
 * TIMER32 | DMAC0 | WHEEL wake mask, and `den_hw_wfi` parks the core until
 * any enabled VIC IRQ asserts nIRQ — on ARM926EJ-S that ends WFI even with
 * CPSR I=1, so interrupts stay masked and no entry code is touched. Timer F
 * and the VIC0 enables are torn down before returning. `max_us == 0` is an
 * immediate DEN_OK with no register touched. */
den_err den_board_6g_idle_us(uint32_t max_us);

/* Power the clickwheel: the PCF50635 LDO6 rail (reg 0x38) and the CWHEEL
 * clock gate together. On writes LDO6CTL 0x04 — the GPIO2-gated enable the
 * cold-boot table uses — so the rail cannot rise while the hold switch
 * (PMU GPIO2, active-low) is engaged: the call is safe on Hold by
 * construction, and while held the wheel clock gate is left off as well.
 * Off gates the clock first, then clears LDO6CTL. Idempotent: repeating a
 * call rewrites the same values. Returns DEN_ERR_ARGUMENT for a missing or
 * uninitialised PMU, and the bus/clock error otherwise. */
den_err den_board_6g_wheel_power(den_pmu *pmu, uint8_t on);

/* Gate the LCD clock (DEN_CLOCK_GATE_LCD) on or off. DMAC0 is deliberately
 * NOT gated here: DMAC0 channel 0 feeds the LCD but channel 2 feeds I2S
 * audio, so killing DMAC0 to save LCD power would stop playing audio.
 * Never gate DMAC0 from a display-power path while audio may be playing.
 * Returns what the clock gate returns. */
den_err den_board_6g_lcd_clock(uint8_t on);

/* Gate off the SM1 (IRAM1) clock. DenPod executes from DRAM (SMX/SDRAM), so
 * after bring-up nothing runs from IRAM1 and its clock is waste. Call only
 * once no code or stack lives in IRAM1 — the bootloader's early path enables
 * SM1 in `den_board_6g_preinit` and must not call this before its DRAM copy
 * is the one running. Returns what the clock gate returns. */
den_err den_board_6g_disable_unused_sram(void);

/* Enable the S5L8702 clickwheel clock gate, port 14 pin mux, and controller
 * (donor button-clickwheel.c s5l_clickwheel_init). */
den_err den_board_6g_wheel_init(void);

/* Poll the S5L8702 clickwheel RX FIFO and return the current button contacts
 * and quadrature phase bits in den_wheel.h's DEN_WHEEL_RAW_* format. */
uint32_t den_board_6g_wheel_read(void);

#endif /* DEN_BOARD_6G_H_INCLUDED */
