# Bugs and Functionalities (Deferred — Bootloader / DFU)

Items deferred for a later DFU / bootloader pass (no DFU flashing right now).

## 1. Bootup DenPod logo is too small
- **Area:** `bootloader/`
- **Description:** The DenPod logo shown during bootup on the iPod is much too small.
- **Status:** Deferred (requires DFU flash).

## 2. Black screen flash between bootup logo and firmware
- **Area:** `bootloader/` (and handoff to `firmware/`)
- **Description:** After showing the DenPod logo during bootup, the iPod screen turns black first before showing the firmware UI. The transition from bootloader splash to firmware should be smooth without a black flash.
- **Status:** Deferred (requires DFU flash).
