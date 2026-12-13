/* DenPod bootloader — the entry point and the vector table.
 *
 * This is §13.4's first item and the whole of the assembly in this image: the
 * entry point, the eight exception vectors, the stack, and .bss. Everything
 * else — the MMU table, the clock, the halt — is C, because a file nobody can
 * review by reading it should contain as little as possible.
 *
 * Facts this file depends on, and where they come from:
 *   `--bl-inst` installs the payload in NOR, and the first stage loads the
 *   IM3 body at IRAM0 (0x22000000) and enters its first byte
 *                                          Rockbox `ipod-s5l87xx.c`, §1.4
 *   this image is linked for MOVE (0x22020800)  bootloader.ld, §1.4
 *   virtual 0x0 is mapped to DEN_BOARD_VECTOR_BASE  our own table, den_mmu.c
 *   the payload window ends at 0x22040000   §1.4, 129,024 bytes
 */
    .syntax unified
    .arm

    .section .intvect, "ax", %progbits
    .align 5
    .global den_vectors
den_vectors:
    b   den_entry           /* 0x00 reset: where the first stage jumps */
    ldr pc, =den_halt       /* 0x04 undefined instruction */
    ldr pc, =den_halt       /* 0x08 supervisor call */
    ldr pc, =den_halt       /* 0x0c prefetch abort */
    ldr pc, =den_halt       /* 0x10 data abort */
    ldr pc, =den_halt       /* 0x14 reserved */
    ldr pc, =den_halt       /* 0x18 IRQ */
    ldr pc, =den_halt       /* 0x1c FIQ */
    .ltorg
    .size den_vectors, . - den_vectors

    .align 5
    .global den_entry
    .type den_entry, %function
den_entry:
    /* Supervisor mode, IRQ and FIQ masked. Nothing here may be interruptible
     * before there is a stack to interrupt onto. */
    msr     cpsr_c, #0xd3

    /* The first stage loads the IM3 body at IRAM0 (0x22000000), whereas this
     * image is linked at MOVE (0x22020800); Rockbox's ipod-s5l87xx.c loads the
     * ONB body at IRAM0_ORIG for the same reason. Compute the actual load
     * address PC-relatively and copy [den_vectors .. _move_end] to MOVE before
     * dereferencing any linked literal, matching donor crt0.S. */
_rtpc:
    sub     r11, pc, #8
    sub     r11, r11, #(_rtpc - den_vectors)

    ldr     r2, =_move_start
    cmp     r11, r2
    beq     2f
    ldr     r1, =_move_end
    sub     r3, r1, r2
    add     r0, r11, r3
1:  ldmdb   r0!, {r3-r10}
    stmdb   r1!, {r3-r10}
    cmp     r2, r1
    blt     1b
2:

    /* Copy the vector table (plus its literal word) to IRAM0 (0x22000000),
     * which virtual 0x0 maps to in den_mmu.c. */
    ldr     r0, =_move_start
    ldr     r1, =0x22000000
    ldmia   r0!, {r2-r9}
    stmia   r1!, {r2-r9}
    ldmia   r0!, {r2-r9}
    stmia   r1!, {r2-r9}

    /* Clean and invalidate any BootROM cache lines before leaving caches and
     * MMU disabled and branching into the relocated MOVE copy. */
3:  mrc     p15, 0, r15, c7, c14, 3
    bne     3b
    mov     r0, #0
    mcr     p15, 0, r0, c7, c10, 4  /* drain write buffer */
    mcr     p15, 0, r0, c7, c5, 0   /* invalidate I-cache */
    mrc     p15, 0, r0, c1, c0, 0
    bic     r0, r0, #0x1000         /* disable I-cache */
    bic     r0, r0, #0x0005         /* disable D-cache & MMU */
    bic     r0, r0, #0x2000         /* V=0: the low vectors at virtual 0x0 */
    mcr     p15, 0, r0, c1, c0, 0
    nop
    nop
    nop
    nop
    ldr     pc, =den_relocated
    .ltorg
    .size den_entry, . - den_entry

    .text
    .align 5
den_relocated:
    ldr     sp, =_stack_end

    /* Zero .bss. The first stage loads the payload only, so anything the
     * linker put in .bss arrives as whatever the SRAM held before. */
    ldr     r0, =_bss_start
    ldr     r1, =_bss_end
    mov     r2, #0
4:  cmp     r0, r1
    strcc   r2, [r0], #4
    bcc     4b

    bl      den_main
    /* den_main is noreturn; if it ever returns, stopping is the only safe
     * answer, not a second attempt at boot. Branch explicitly: relying on
     * fallthrough into den_halt below would break if section reordering
     * ever placed anything else between the two. */
    b       den_halt

/* void den_halt(void);
 *
 * Arm the watchdog as a reset and spin. Four instructions, no stack, no C:
 * this is reached from every exception vector and from any mode, including
 * the ones where the stack is what went wrong. The address and the value are
 * the donor's system_reboot(); see main.h for why the answer is a reset and
 * not a loop that never ends.
 */
    .global den_halt
    .type den_halt, %function
den_halt:
    ldr     r0, =0x3c800000         /* WDTCON */
    ldr     r1, =0x00100000         /* the value that resets the SoC */
    str     r1, [r0]
1:  b       1b
    .size den_halt, . - den_halt

/* void den_boot_jump(uint32_t entry, const void *boot_info);
 *
 * §10.3's last step: the verified image is entered as C is, with one argument
 * in r0 — the 128-byte boot-info page of den_boot_info.h. The entire D-cache
 * is cleaned and invalidated (so both `boot_info` in MOVE and the loaded
 * firmware image in SDRAM are coherent), the write buffer is drained, the
 * I-cache is invalidated, and sp is set to 0x0c000000 (the top of 64 MiB DRAM
 * where firmware.ld pins its 64 KiB .stack) before branching to `entry`. The MMU
 * and its table stay on (both programs share the map of §12.4) and supervisor
 * mode with IRQ and FIQ masked is inherited.
 */
    .global den_boot_jump
    .type den_boot_jump, %function
den_boot_jump:
    mov     r2, r0                  /* the entry point */
    mov     r0, r1                  /* the firmware's only argument */
1:  mrc     p15, 0, r15, c7, c14, 3 /* test, clean and invalidate D-cache */
    bne     1b
    mov     r1, #0
    mcr     p15, 0, r1, c7, c10, 4  /* drain the write buffer */
    mcr     p15, 0, r1, c7, c5, 0   /* invalidate I-cache */
    mcr     p15, 0, r1, c7, c10, 4  /* drain again, so the branch fetches */
    mov     sp, #0x0c000000         /* firmware's 64 KiB SDRAM stack top */
    bx      r2
    .size den_boot_jump, . - den_boot_jump

/* void den_mmu_enable(void); — declared in main.h, because it is the program's
 * step, not the HAL's: §13.4's second item is the MMU and cache set-up of §12.4.
 * The table itself is built in C (shared/hal/den_mmu.c) because arithmetic is
 * reviewable and this is not; what is left here is the four cp15 writes that
 * turn it on.
 *
 *   c2,c0,0  TTBR = the table
 *   c3,c0,0  all sixteen domains to manager: no permission faults
 *   c8,c7,0  invalidate the TLB
 *   c7,c7,0  invalidate both caches
 *   c7,c10,4 drain the write buffer
 *   c1,c0,0  M (bit 0), C (bit 2), I (bit 12), V cleared (bit 13)
 *   c7,c10,4 drain the write buffer
 *
 * V (bit 13) is cleared on purpose: the table maps virtual 0x0 to
 * DEN_BOARD_VECTOR_BASE (0x22000000), so exceptions must vector through the
 * low address. With V set the core would fetch from 0xffff0000, which this map
 * leaves unmapped, and every exception would become a prefetch abort.
 *
 * The drain appears twice on purpose, and the first one is the one that is easy
 * to leave out. ARMv5 has no DSB, so the write buffer is drained by an MCR: the
 * *first* drain completes the table writes den_mmu_build() has just made, and
 * without it the MMU can take its first walk before the entry it needs has left
 * the write buffer — a table that is correct in C and empty to the core. The
 * second drain completes it for the next stage, and both are the same
 * instruction: it takes its data from a register the architecture ignores (SBZ),
 * so r0 holding SCTLR is not a contract. Neither is a `nop`-and-hope: the four
 * nops after the enable are the pipeline flush ARMv5 has in place of an ISB.
 */
    .global den_mmu_enable
    .type den_mmu_enable, %function
den_mmu_enable:
    ldr     r0, =_ttb_start
    mcr     p15, 0, r0, c2, c0, 0
    mvn     r0, #0
    mcr     p15, 0, r0, c3, c0, 0
    mov     r0, #0
    mcr     p15, 0, r0, c8, c7, 0
    mcr     p15, 0, r0, c7, c7, 0
    mrc     p15, 0, r0, c1, c0, 0
    bic     r0, r0, #0x2000         /* V=0: virtual 0x0 holds the vectors */
    orr     r0, r0, #0x1            /* M: the table takes effect */
    orr     r0, r0, #0x4            /* C: data cache */
    orr     r0, r0, #0x1000         /* I: instruction cache */
    mcr     p15, 0, r0, c7, c10, 4  /* drain: the table is in memory before the walk */
    mcr     p15, 0, r0, c1, c0, 0
    nop
    nop
    nop
    nop
    mcr     p15, 0, r0, c7, c10, 4  /* drain the write buffer */
    bx      lr
    .size den_mmu_enable, . - den_mmu_enable

    .ltorg
