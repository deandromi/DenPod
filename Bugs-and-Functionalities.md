# Bugs and Functionalities (Deferred Flash — Bootloader / DFU)

Items below require a DFU flash to run on the physical device; all three have now been **implemented and tested on host** (not yet *run* on hardware per `DenPod.md` §14.5).

## 1. Bootup DenPod logo is too small
- **Area:** `bootloader/` (`den_boot_splash.h`, `den_boot_splash.c`)
- **Status:** **Implemented & tested on host — ready for future DFU flash.**
- **Details:** `DEN_BOOT_SPLASH_SCALE` raised from `2u` (48×48) to `5u` (120×120 px, centered at `x = 100..219, y = 60..179`), keeping `s_splash` in `.dram_bss` (zero `MOVE` IRAM growth). Top diagnostic grid (`y = 4..50`) and bottom code bands (`y = 186..229`) repositioned with zero overlap (`boot splash: 8 cases ok`).

## 2. Black screen flash between bootup logo and firmware
- **Area:** `bootloader/` (`main.c`, `den_boot_info.c`), `shared/hal/` (`den_backlight.c`, `den_lcd.c`), `shared/services/display/` (`den_bringup.c`), `firmware/` (`main.c`, `den_app.c`)
- **Status:** **Implemented & tested on host — ready for future DFU flash.**
- **Details:** Bootloader now passes the wire-encoded `"DENPINFO"` page (`den_boot_info_encode()`) in `r0` to `den_start()` with the splash and backlight left lit. Firmware detects `"DENPINFO"` before zeroing `.bss` and uses `den_backlight_attach()` + `den_bringup_attach()` so the first UI frame renders directly over the white splash without clearing GRAM to black or toggling backlight.

## 3. Emergency `Menu + Select` DFU hold recovery in NOR bootloader
- **Area:** `bootloader/` (`den_boot_dfu.h`, `den_boot_dfu.c`, `main.c`)
- **Status:** **Implemented & tested on host — ready for future DFU flash.**
- **Details:** Added `den_boot_dfu_wait()` right after `den_board_6g_wheel_init()` and before ATA power-up / disk open / jump (`boot dfu: 6 cases ok`), holding quietly while raw `Menu + Centre` contacts stay pressed so S5L8702 hardware DFU can engage without spinning up the drive or entering a firmware bootloop.
