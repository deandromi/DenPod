/* SPDX-License-Identifier: GPL-2.0-or-later */
/* qemu_versatile.ld — bare-metal ARM926EJ-S VersatilePB RAM map for QEMU.
 *
 * 0x00000000..0x0000ffff holds the low exception vector table copied by
 * crt0_qemu.S (SCTLR.V = 0). The ELF loads at 0x00010000 inside 64 MiB of
 * VersatilePB RAM so NULL dereferences are kept separate from _start.
 */
ENTRY(_start)

MEMORY
{
    RAM (rwx) : ORIGIN = 0x00010000, LENGTH = 0x03FF0000
}

SECTIONS
{
    .text : {
        KEEP(*(.text.entry))
        *(.text*)
        *(.glue_7*)
    } > RAM

    .rodata : {
        . = ALIGN(4);
        *(.rodata*)
        . = ALIGN(4);
    } > RAM

    .data : {
        . = ALIGN(4);
        *(.data*)
        . = ALIGN(4);
    } > RAM

    .bss (NOLOAD) : {
        . = ALIGN(4);
        _bss_start = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        _bss_end = .;
    } > RAM

    .stack (NOLOAD) : {
        . = ALIGN(8);
        _abort_stack_start = .;
        . += 0x00002000;
        _abort_stack_end = .;
        . = ALIGN(8);
        _stack_start = .;
        . += 0x00040000;
        _stack_end = .;
    } > RAM

    /DISCARD/ : {
        *(.ARM.attributes)
        *(.comment)
        *(.debug_*)
    }
}

ASSERT(ADDR(.text) == 0x00010000, "QEMU ELF must load at 0x00010000")
ASSERT(_stack_end <= ORIGIN(RAM) + LENGTH(RAM), "QEMU image exceeded 64 MiB RAM")
