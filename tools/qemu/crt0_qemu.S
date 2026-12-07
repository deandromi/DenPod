/* SPDX-License-Identifier: GPL-2.0-or-later */
/* crt0_qemu.S — bare-metal ARM926EJ-S startup with strict alignment (SCTLR.A=1)
 * and ARM semihosting exit for QEMU versatilepb verification.
 */
    .syntax unified
    .arm

    .section .text.entry, "ax", %progbits
    .align 5
    .global _start
    .type _start, %function
_start:
    /* Supervisor mode, IRQ/FIQ masked. */
    msr     cpsr_c, #0xd3

    /* Copy the 64-byte exception vector table to low address 0x00000000. */
    ldr     r0, =qemu_vectors
    ldr     r1, =0x00000000
    ldmia   r0!, {r2-r9}
    stmia   r1!, {r2-r9}
    ldmia   r0!, {r2-r9}
    stmia   r1!, {r2-r9}

    /* Configure Abort and Undefined stacks, then return to Supervisor stack. */
    msr     cpsr_c, #0xd7
    ldr     sp, =_abort_stack_end
    msr     cpsr_c, #0xdb
    ldr     sp, =_abort_stack_end
    msr     cpsr_c, #0xd3
    ldr     sp, =_stack_end

    /* Zero .bss word by word. */
    ldr     r0, =_bss_start
    ldr     r1, =_bss_end
    mov     r2, #0
1:  cmp     r0, r1
    strcc   r2, [r0], #4
    bcc     1b

    /* Clear SCTLR.V (low vectors at 0x0) and enable SCTLR.A (bit 1: strict
     * alignment fault checking, matching §13.6's ARM926 alignment rule). */
    mrc     p15, 0, r0, c1, c0, 0
    bic     r0, r0, #0x2000
    orr     r0, r0, #0x0002
    mcr     p15, 0, r0, c1, c0, 0
    nop
    nop
    nop
    nop

    bl      den_qemu_main
    bl      qemu_semihost_exit
2:  b       2b
    .size _start, . - _start

    .align 5
qemu_vectors:
    ldr     pc, [pc, #24]
    ldr     pc, [pc, #24]
    ldr     pc, [pc, #24]
    ldr     pc, [pc, #24]
    ldr     pc, [pc, #24]
    ldr     pc, [pc, #24]
    ldr     pc, [pc, #24]
    ldr     pc, [pc, #24]
    .word   qemu_reset_hang
    .word   qemu_undef_stub
    .word   qemu_swi_stub
    .word   qemu_prefetch_stub
    .word   qemu_data_stub
    .word   qemu_reserved_stub
    .word   qemu_irq_stub
    .word   qemu_fiq_stub

    .text
qemu_reset_hang:
    mov     r0, #0
    sub     r1, lr, #4
    b       qemu_abort_common

qemu_undef_stub:
    mov     r0, #1
    sub     r1, lr, #4
    b       qemu_abort_common

qemu_swi_stub:
    mov     r0, #2
    sub     r1, lr, #4
    b       qemu_abort_common

qemu_prefetch_stub:
    mov     r0, #3
    sub     r1, lr, #4
    b       qemu_abort_common

qemu_data_stub:
    mov     r0, #4
    sub     r1, lr, #8
    b       qemu_abort_common

qemu_reserved_stub:
    mov     r0, #5
    sub     r1, lr, #4
    b       qemu_abort_common

qemu_irq_stub:
    mov     r0, #6
    sub     r1, lr, #4
    b       qemu_abort_common

qemu_fiq_stub:
    mov     r0, #7
    sub     r1, lr, #4

qemu_abort_common:
    ldr     sp, =_abort_stack_end
    mrc     p15, 0, r2, c5, c0, 0   /* DFSR / IFSR */
    mrc     p15, 0, r3, c6, c0, 0   /* DFAR */
    bl      qemu_report_abort
3:  b       3b

/* void qemu_semihost_exit(int exit_code) __attribute__((noreturn)) */
    .global qemu_semihost_exit
    .type qemu_semihost_exit, %function
qemu_semihost_exit:
    cmp     r0, #0
    ldreq   r1, =0x20026            /* ADP_Stopped_ApplicationExit */
    ldrne   r1, =0x20023            /* ADP_Stopped_RunTimeError */
    mov     r0, #0x18               /* SYS_EXIT */
    svc     #0x123456
4:  b       4b
    .size qemu_semihost_exit, . - qemu_semihost_exit

/* uint32_t qemu_unaligned_ldr32(const void *addr) */
    .global qemu_unaligned_ldr32
    .type qemu_unaligned_ldr32, %function
qemu_unaligned_ldr32:
    ldr     r0, [r0]
    bx      lr
    .size qemu_unaligned_ldr32, . - qemu_unaligned_ldr32

    .ltorg
