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
 *
 * One section lives outside IRAM1 on purpose: `.dram_bss` sits at the bottom of
 * DRAM (0x08800000), immediately above the 8 MiB firmware slot that starts at
 * 0x08000000. The PL080 DMAC0 in S5L8702 cannot master IRAM, so the boot
 * picture's descriptors and pixel buffers must be in SDRAM for den_lcd to hand
 * them to the DMA controller — the same reason Rockbox's `boot.lds` places its
 * `dma_buf` in DRAM. It is NOLOAD: main.c zeroes it after the MMU is on and
 * SDRAM has been brought up by den_board_6g_preinit(), which is the first moment
 * that memory exists at all.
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
    /* The 1 MiB immediately above the 8 MiB firmware slot (0x08000000 ..
     * 0x08800000). PL080 DMAC0 can master DRAM but not IRAM, so the boot
     * picture's DMA arena lives here rather than in MOVE. */
    DRAM_SCRATCH (rw) : ORIGIN = 0x08800000, LENGTH = 0x00100000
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

    /* The DMAC0 arena: s_splash's descriptors, row and logo. NOLOAD because the
     * bytes arrive as whatever SDRAM held; main.c zeroes this range once the
     * MMU is on and den_board_6g_preinit() has programmed the MIU. */
    .dram_bss (NOLOAD) : {
        _dram_bss_start = .;
        *(.dram_bss*)
        . = ALIGN(4);
        _dram_bss_end = .;
    } > DRAM_SCRATCH

    /DISCARD/ : {
        *(.ARM.attributes)
        *(.comment)
        *(.debug_*)
    }
}

ASSERT(ADDR(.text) == 0x22020800, "the image must start where the first stage jumps")
ASSERT(den_vectors == _move_start, "vectors must sit at the start of MOVE")
ASSERT((den_entry - den_vectors) == 64, "vector block must remain 64 bytes")
ASSERT(((_move_end - _move_start) & 31) == 0, "MOVE copy range must remain 32-byte aligned")
ASSERT(_bss_end <= 0x22038000, "code outgrew the space below the section table")
ASSERT(_stack_end == 0x22040000, "the stack must end at the top of IRAM1")
ASSERT((_ttb_start & 0x3FFF) == 0, "TTB must be 16 KiB aligned")

/* The real ceiling, and the real spare. The loaded bytes are placed in MOVE, whose
 * length is 0x17800 = 96,256; the spare is LENGTH(MOVE) minus text, rodata and data.
 * 129,024 is the whole window including the 16 KiB table and 16 KiB stack below, so
 * an assert against it here (`_stack_end - ADDR(.text)`) is a tautology and catches
 * nothing. .bss is in MOVE as well and is guarded by _bss_end above. */
ASSERT(SIZEOF(.text) + SIZEOF(.rodata) + SIZEOF(.data) <= LENGTH(MOVE),
       "the loaded image outgrew the MOVE region")
