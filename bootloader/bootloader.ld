/* DenPod bootloader — where the image goes.
 *
 * One window, 129,024 bytes, and it is not a budget: it is the window the first
 * stage leaves between the end of its 0x800-byte IM3 header and the end of IRAM1
 * (§1.4). The link fails rather than the device. Inside it:
 *
 *   MOVE    0x22020800 .. 0x22038000   96,256 bytes — code, constants, .bss
 *   TTB     0x22038000 .. 0x2203c000   16 KiB — the section table of §12.4
 *   STACK   0x2203c000 .. 0x22040000   16 KiB — the supervisor stack
 *
 * The table and the stack are pinned so that both this script and den_board.h say
 * the same address, and the ASSERTS at the end are what turns "it did not fit"
 * into a build failure.
 */
/* The first stage jumps to the first byte of the payload, which is the
 * vector table; den_vectors branches to den_entry. Naming the vectors as the
 * entry keeps the ELF's entry field honest and lets the image tool check it. */
ENTRY(den_vectors)

MEMORY
{
    MOVE  (rwx) : ORIGIN = 0x22020800, LENGTH = 0x00017800
    TTB   (rw)  : ORIGIN = 0x22038000, LENGTH = 0x00004000
    STACK (rw)  : ORIGIN = 0x2203c000, LENGTH = 0x00004000
}

SECTIONS
{
    .text : {
        _move_start = .;
        KEEP(*(.intvect))
        *(.text*)
        *(.glue_7*)
    } > MOVE

    .rodata : {
        *(.rodata*)
        . = ALIGN(4);
    } > MOVE

    .data : {
        *(.data*)
        . = ALIGN(32);
        _move_end = .;
    } > MOVE

    .bss (NOLOAD) : {
        _bss_start = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        _bss_end = .;
    } > MOVE

    .ttb (NOLOAD) : {
        _ttb_start = .;
        . += 0x00004000;
        _ttb_end = .;
    } > TTB

    .stack (NOLOAD) : {
        _stack_start = .;
        . += 0x00004000;
        _stack_end = .;
    } > STACK

    /DISCARD/ : {
        *(.ARM.attributes)
        *(.comment)
        *(.debug_*)
    }
}

ASSERT(ADDR(.text) == 0x22020800, "the image must start where the first stage jumps")
ASSERT(_bss_end <= 0x22038000, "code outgrew the space below the section table")
ASSERT(_stack_end == 0x22040000, "the stack must end at the top of IRAM1")

/* The real ceiling, and the real spare. The loaded bytes are placed in MOVE, whose
 * length is 0x17800 = 96,256; the spare is LENGTH(MOVE) minus text, rodata and data.
 * 129,024 is the whole window including the 16 KiB table and 16 KiB stack below, so
 * an assert against it here (`_stack_end - ADDR(.text)`) is a tautology and catches
 * nothing. .bss is in MOVE as well and is guarded by _bss_end above. */
ASSERT(SIZEOF(.text) + SIZEOF(.rodata) + SIZEOF(.data) <= LENGTH(MOVE),
       "the loaded image outgrew the MOVE region")
