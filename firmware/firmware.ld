/* DenPod firmware — where the image goes (§12.6, §12.8).
 *
 * The bootloader has already done the work this script cannot: the MMU is on,
 * the clock and the PMU are up, the watchdog is armed, and the stack pointer is
 * set (§10.8). What is left is a flat image at the bottom of DRAM, loaded by the
 * companion through §9.6's manifest into the slot the record names.
 *
 * The address is the machine's, not a choice: DRAM begins at 0x08000000
 * (den_board.h, DEN_BOARD_DRAM_BASE) and the slot is 8 MiB, the value the
 * companion mirrors as DEN_IMAGE_MAX_BYTES (bootloader/den_records.h). The
 * numbers below are the ones those two files own; the ASSERTS at the end turn
 * "it did not fit" into a build failure instead of an image a device refuses.
 *
 * Loaded sections sit in place: the image is copied into DRAM, so .data needs no
 * relocation and there is no ROM to copy from. .bss is NOLOAD, and the entry
 * (den_start in main.c) zeroes it in C — §13.4 keeps assembly to the
 * bootloader's entry.S, so there is no second .S here.
 */
/* The first instruction of the image. den_start is in .text.entry and is KEPT
 * below, so the entry field of the ELF and the first byte of the payload are the
 * same place: the bootloader branches to the image base and lands on den_start. */
ENTRY(den_start)

MEMORY
{
    /* 64 MiB of DRAM (den_board.h, DEN_BOARD_DRAM_BASE/SIZE). The slot ceiling
     * is 8 MiB, not the region's length: that is what fits a record. */
    SDRAM (rwx) : ORIGIN = 0x08000000, LENGTH = 0x04000000
}

SECTIONS
{
    .text : {
        KEEP(*(.text.entry))
        *(.text*)
        *(.glue_7*)
    } > SDRAM

    .rodata : {
        *(.rodata*)
        . = ALIGN(4);
    } > SDRAM

    .data : {
        *(.data*)
        . = ALIGN(4);
    } > SDRAM

    .bss (NOLOAD) : {
        /* den_start zeroes from _bss_start to _bss_end, four bytes at a time,
         * so both ends are aligned to the word the loop stores. */
        . = ALIGN(4);
        _bss_start = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        _bss_end = .;
    } > SDRAM

    /* 64 KiB of supervisor stack at the top of DRAM (§12.8).
     * bootloader/entry.S loads sp = 0x0c000000 before branching here, so
     * pinning .stack at 0x0BFF0000 makes den_start keep _stack_end at the
     * exact address the core already holds, while letting the linker assert
     * that .bss never grows into the stack. */
    .stack 0x0BFF0000 (NOLOAD) : {
        _stack_start = .;
        . += 0x00010000;
        _stack_end = .;
    } > SDRAM

    /DISCARD/ : {
        *(.ARM.attributes)
        *(.comment)
        *(.debug_*)
    }
}

ASSERT(ADDR(.text) == 0x08000000, "the image must start at the bottom of DRAM")
ASSERT(_bss_end <= _stack_start, "code and .bss overran the stack")
ASSERT(_stack_end == ORIGIN(SDRAM) + LENGTH(SDRAM),
       "the firmware stack must end at the top of DRAM")
ASSERT(SIZEOF(.text) + SIZEOF(.rodata) + SIZEOF(.data) <= 0x00800000,
       "the loaded image outgrew the 8 MiB slot (DEN_IMAGE_MAX_BYTES)")
