/* DenPod bootloader — the entry point and the vector table.
 *
 * This is §13.4's first item and the whole of the assembly in this image: the
 * entry point, the eight exception vectors, the stack, and .bss. Everything
 * else — the MMU table, the clock, the halt — is C, because a file nobody can
 * review by reading it should contain as little as possible.
 *
 * Facts this file depends on, and where they come from:
 *   the first stage jumps to DEN_BOARD_IMAGE_BASE (0x22020800) with the MMU
 *   off and no stack          Rockbox `boot.lds` MOVE_AREA, §1.4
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
    b   den_halt            /* 0x04 undefined instruction */
    b   den_halt            /* 0x08 supervisor call */
    b   den_halt            /* 0x0c prefetch abort */
    b   den_halt            /* 0x10 data abort */
    b   den_halt            /* 0x14 reserved */
    b   den_halt            /* 0x18 IRQ */
    b   den_halt            /* 0x1c FIQ */
    .size den_vectors, . - den_vectors

    .text
    .align 5
    .global den_entry
    .type den_entry, %function
den_entry:
    /* Supervisor mode, IRQ and FIQ masked. Nothing here may be interruptible
     * before there is a stack to interrupt onto. */
    msr     cpsr_c, #0xd3
    ldr     sp, =_stack_end

    /* Copy the vector table to the page virtual 0x0 is mapped to. The donor
     * does the same thing and then remaps IRAM through a MIU register we
     * cannot read on this bench; doing it here means the vectors are present
     * before the table is on, and the table says where they are. */
    ldr     r0, =den_vectors
    ldr     r1, =0x22000000
    ldmia   r0!, {r2-r9}
    stmia   r1!, {r2-r9}

    /* Zero .bss. The first stage loads the payload only, so anything the
     * linker put in .bss arrives as whatever the SRAM held before. */
    ldr     r0, =_bss_start
    ldr     r1, =_bss_end
    mov     r2, #0
1:  cmp     r0, r1
    strcc   r2, [r0], #4
    bcc     1b

    bl      den_main
    /* den_main is noreturn; if it ever returns, stopping is the only safe
     * answer, not a second attempt at boot. */
    .size den_entry, . - den_entry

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
 * in r0 — the 128-byte boot-info page of den_boot_info.h. The caches are made
 * coherent for the page first, because it lives in this image's .bss (MOVE) and
 * the firmware must read the bytes that were stored, not a dirty line.
 *
 * The clean is by MVA and only over the page: an invalidate of the whole data
 * cache after cleaning that page is enough here, because nothing else this
 * image wrote is read again. The MMU and its table stay on (both programs share
 * the map of §12.4) and supervisor mode with IRQ and FIQ masked is inherited.
 */
    .global den_boot_jump
    .type den_boot_jump, %function
den_boot_jump:
    mov     r2, r0                  /* the entry point */
    mov     r0, r1                  /* the firmware's only argument */
    bic     r3, r0, #0x1f           /* the first line containing the page */
    add     r1, r0, #0xa0           /* 128 bytes, rounded up to a line end */
    bic     r1, r1, #0x1f
1:  mcr     p15, 0, r3, c7, c10, 1  /* DCCMVAC: clean this line to memory */
    add     r3, r3, #32
    cmp     r3, r1
    bcc     1b
    mov     r1, #0
    mcr     p15, 0, r1, c7, c10, 4  /* drain the write buffer */
    mcr     p15, 0, r1, c7, c7, 0   /* invalidate both caches */
    mcr     p15, 0, r1, c7, c10, 4  /* drain again, so the branch fetches */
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
 *   c1,c0,0  M (bit 0), C (bit 2), I (bit 12)
 *   c7,c10,4 drain the write buffer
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
    orr     r0, r0, #0x1            /* M: the table takes effect */
    orr     r0, r0, #0x4            /* C: data cache */
    orr     r0, r0, #0x1000         /* I: instruction cache */
    mcr     p15, 0, r0, c1, c0, 0
    nop
    nop
    nop
    nop
    mcr     p15, 0, r0, c7, c10, 4  /* drain the write buffer */
    bx      lr
    .size den_mmu_enable, . - den_mmu_enable

    .ltorg
