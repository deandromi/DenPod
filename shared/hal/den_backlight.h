/* den_backlight.h — the light behind the panel, and the one rule about it.
 *
 * §10.7: "the panel may not flash on wake", and §6.6: the sleep is "invisible in
 * both directions". A backlight that comes on before the frame is on the glass
 * produces exactly the white flash the design forbids, so this module has no
 * opinion about when to switch on — it only switches. The order belongs to the
 * one function that already owns the order, den_bringup_*.
 *
 * The values written are the donor's (`backlight-6g.c`), carried as knowledge
 * of a chip (§16.6):
 *
 *   0x2A  LEDCTL    0x05    overvoltage protection on, current limit 500 mA
 *   0x2B  dim step  0x14    T_dimstep = 16 * value / 32768
 *   0x28  brightness        the level, from the caller — see below
 *   0x29  on / off   1 / 0
 *
 * The level is an argument and not a constant here. What brightness a person
 * likes is a setting (§5.5's densities are the neighbouring decision), and this
 * module is not the place to pick one.
 */
#ifndef DEN_BACKLIGHT_H_INCLUDED
#define DEN_BACKLIGHT_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_pmu.h"

/* The PMU registers, named for the reader rather than repeated in the code. */
#define DEN_PMU_REG_BRIGHTNESS 0x28u
#define DEN_PMU_REG_LIGHT_ON 0x29u
#define DEN_PMU_REG_LEDCTL 0x2Au
#define DEN_PMU_REG_DIMSTEP 0x2Bu

/* PCF5063x LEDOUT (0x28) is six bits wide: 0x00 is dark and 0x3F is the
 * brightest the driver gives. The register has no seventh bit — a value with
 * one set is not "brighter", it is a value the chip does not have, and the
 * strings it drives go dark instead. Donor ipod6g.h:250-252 names the field
 * LEDOUT[5:0]. Anything above this is a bug in the caller, so it is refused
 * rather than masked: masking would hide the same mistake a second time. */
#define DEN_BACKLIGHT_LEVEL_MAX 0x3Fu

#define DEN_BACKLIGHT_LEDCTL_VALUE 0x05u
#define DEN_BACKLIGHT_DIMSTEP_VALUE 0x14u

typedef struct den_backlight
{
    den_pmu *pmu;
    uint8_t level;
    uint8_t on;
    uint8_t initialised;
    uint32_t edges; /* how many times the light changed state */
} den_backlight;

/* Program the driver and leave the light **off**. The donor's init switches it
 * on; this one deliberately does not, because at init there is no picture yet
 * and a lit panel with no picture is the flash (§10.7).
 *
 * Returns DEN_ERR_ARGUMENT for a NULL, a level above DEN_BACKLIGHT_LEVEL_MAX
 * (the register is six bits wide), DEN_ERR_STATE for a PMU that was not
 * initialised, and whatever the bus returned. */
den_err den_backlight_init(den_backlight *backlight, den_pmu *pmu, uint8_t level);

/* Bind to a light the bootloader already switched on, for a warm handoff. As
 * with den_lcd_attach(), nothing is written: the PMU keeps the state the
 * bootloader gave it, and the light stays lit while the firmware takes over.
 * `initialised`, `on` and `level` describe that state; there is no OFF write and
 * no OFF/ON toggle. */
den_err den_backlight_attach(den_backlight *backlight, den_pmu *pmu,
                             uint8_t level);

/* On. The caller's obligation — checked by the panel model in the host suite —
 * is that the frame is already on the panel. */
den_err den_backlight_on(den_backlight *backlight);

/* Off. Called before the panel is put to sleep, so the sleep sequence is never
 * visible. Idempotent, because a second off is not an error in a shutdown path
 * and an error there would be reported as a hardware fault. */
den_err den_backlight_off(den_backlight *backlight);

/* Change the level. Takes effect immediately when the light is on, and is
 * remembered when it is off. A level above DEN_BACKLIGHT_LEVEL_MAX is
 * DEN_ERR_ARGUMENT: the register is six bits and an eighth-bit value is a bug,
 * not a brighter setting. */
den_err den_backlight_level(den_backlight *backlight, uint8_t level);

#endif /* DEN_BACKLIGHT_H_INCLUDED */
