/* DenPod — the facts of one board, and nothing else (§12.3, §12.6).
 *
 * No code, no `if`, no function. A board file that grows logic means the
 * abstraction failed somewhere above it. Values below are the machine of §1.2
 * and are cited where they come from; nothing here is a measurement of ours
 * except where it says so.
 */
#ifndef DEN_BOARD_H
#define DEN_BOARD_H

/* On-chip SRAM, §1.4. The first stage loads an image into IRAM1 after a
 * 0x800-byte IM3 header, so the payload window is IRAM1_ORIG + 0x800 up to
 * IRAM1_ORIG + IRAM1_SIZE.
 *
 * Source: Rockbox `firmware/export/s5l87xx.h` (IRAM0_ORIG 0x22000000,
 * IRAM0_SIZE 0x20000, IRAM1_ORIG = IRAM0_ORIG + IRAM0_SIZE, IRAM1_SIZE
 * 0x20000) and `firmware/target/arm/s5l8702/boot.lds` (MOVE_AREA =
 * IRAM1_ORIG + IM3HDR_SZ, IM3HDR_SZ 0x800 in `crypto-s5l8702.h`).
 * The arithmetic agrees with §1.4's measured ceiling to the byte:
 * 0x22040000 - 0x22020800 = 129,024. */
#define DEN_BOARD_IRAM0_BASE        0x22000000u
#define DEN_BOARD_IRAM0_SIZE        0x00020000u
#define DEN_BOARD_IRAM1_BASE        0x22020000u
#define DEN_BOARD_IRAM1_SIZE        0x00020000u
#define DEN_BOARD_IMAGE_BASE        0x22020800u
#define DEN_BOARD_IMAGE_MAX         129024u          /* §1.4, measured */

/* The vector page. The table of §12.4 maps virtual 0x0 to this physical
 * section, so the CPU fetches its vectors from here whatever the boot
 * remap register happens to say. */
#define DEN_BOARD_VECTOR_BASE       DEN_BOARD_IRAM0_BASE

/* The translation table itself, 4096 sections of 1 MiB, 4 bytes each.
 * Its address is this project's choice, inside IRAM1 so that the first
 * image touches no DRAM at all; §12.8 leaves stacks and HAL buffers in the
 * working set. */
#define DEN_BOARD_TTB_BASE          0x22038000u
#define DEN_BOARD_TTB_SIZE          0x00004000u

/* DRAM, §1.2. */
#define DEN_BOARD_DRAM_BASE         0x08000000u
#define DEN_BOARD_DRAM_SIZE         0x04000000u

/* The peripheral window. Source: Rockbox `s5l87xx.h` IO_BASE 0x38000000 and
 * `system-s5l8702.c` set_page_tables(), which marks 0x80 sections from there
 * uncached. */
#define DEN_BOARD_IO_BASE           0x38000000u
#define DEN_BOARD_IO_SIZE           0x08000000u

/* The uncached alias of everything below 0x38000000, §12.4.
 * Source: `system-target.h` S5L8702_UNCACHED_ADDR(a) = a + 0x40000000. */
#define DEN_BOARD_UNCACHED_OFFSET   0x40000000u

/* Clocks and timers. Source: Rockbox `system-s5l8702.c` (CLKCON/PWRCON at
 * 0x3c500000, timer E at 0x3c700000) and the bring-up sequence carried in
 * §16.6. */
#define DEN_BOARD_CLK_BASE          0x3c500000u
#define DEN_BOARD_TIMER_BASE        0x3c700000u
#define DEN_BOARD_ECLK_HZ           12000000u        /* OSC0, ÷1 (§1.2 machine) */

#endif /* DEN_BOARD_H */
