/* DenPod firmware — the program itself. See main.h.
 *
 * §10.8's first item is the clock, and it is already running: the bootloader
 * started timer E and the counter survives the jump, so this program installs
 * den_timer_now_us as core's time source instead of initialising a second owner
 * for one counter (den_timer.h). The read needs no state of this image's — the
 * register is the counter — which is what lets one clock serve two images.
 * There is one error vocabulary (§12.15), in shared/core/den_err.h, and this
 * file includes no second one. */
#include "den_backlight.h"
#include "den_board_6g.h"
#include "den_timer.h"
#include "den_app.h"
#include "den_pmu.h"
#include "den_power.h"
#include "main.h"

/* One instance of each, in .bss. §12.10 gives every subsystem an arena sized at
 * compile time rather than an allocator, and this is where the firmware's lives:
 * the framebuffer inside den_app is §12.8's working set (153,600 bytes, derived
 * from the panel, not chosen), and none of these three names is visible outside
 * this program. It is also the one file allowed to know which board it is on
 * (§12.3). */
static den_app       s_app;
static den_pmu       s_pmu;
static den_backlight s_light;

/* §5.5 owns how bright the screen is and no setting exists yet, so this is a
 * provisional value (§14.2): half of the register's 8-bit range, enough to see a
 * test pattern on a bench. The setting replaces it. */
#define DEN_MAIN_LIGHT_LEVEL 0x80u

void den_main(void)
{
    /* §10.8's first item is the clock, and it is already running: the
     * bootloader started timer E and the counter survives the jump. This
     * installs the register read as core's time source; it starts no second
     * counter and needs no per-image state (den_timer.h). */
    if (den_time_init(den_timer_now_us) != DEN_OK) {
        den_power_reset();
    }

    /* The PMU, bound and not initialised: den_pmu_init touches the bus
     * controller — idempotent by its own contract — and writes no register of
     * the power chip. Writing a PMU register this early is how a device loses a
     * rail, which is why the module refuses to guess. */
    if (den_pmu_init(&s_pmu) != DEN_OK) {
        den_power_reset();
    }

    /* The light, programmed and left **off** (§10.7). It comes on inside
     * den_bringup_boot, after the first frame is in GRAM and the display is on,
     * and there is no other call to den_backlight_on in this program. */
    if (den_backlight_init(&s_light, &s_pmu,
                           (uint8_t)DEN_MAIN_LIGHT_LEVEL) != DEN_OK) {
        den_power_reset();
    }

    if (den_app_init(&s_app, den_board_6g_panel(), &s_light) != DEN_OK) {
        den_power_reset();
    }

    /* §12.11's loop: one pass per poll, no sleep, no timer interrupt, and the
     * watchdog inside den_sched measuring each participant against the slice it
     * declared. The only error this loop can see is DEN_ERR_TIMEOUT, and only
     * while §10.8's order is still running: the engine makes a refusal sticky,
     * so it returns that status on every pass after the failed step, and a
     * booted image returns DEN_OK from every pass. So the reset below answers a
     * refused boot — there is no degraded screen to show, because this image
     * has no screen to degrade, and §10.5's three-start rule is how a device
     * comes back from it — and it is not reached once the order has finished. */
    for (;;) {
        if (den_app_poll(&s_app) == DEN_ERR_TIMEOUT) {
            den_power_reset();
        }
    }
}
