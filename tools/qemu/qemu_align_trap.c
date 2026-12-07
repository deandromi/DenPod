/* SPDX-License-Identifier: GPL-2.0-or-later */
/* qemu_align_trap.c — negative self-test proving SCTLR.A = 1 raises Data Abort
 * on an unaligned 32-bit load on ARM926EJ-S. Must exit QEMU non-zero.
 */
#include "qemu_support.h"

static uint8_t s_unaligned_buf[16] __attribute__((aligned(4))) = {
    0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x77u, 0x88u
};

int den_qemu_main(void)
{
    uint32_t val;

    qemu_puts("QEMU-ARM926: triggering intentional unaligned ldr at +1...\n");
    val = qemu_unaligned_ldr32(&s_unaligned_buf[1]);
    qemu_puts("QEMU-ARM926: FAIL unaligned ldr did NOT trap, value=");
    qemu_put_hex32(val);
    qemu_puts("\n");
    return 0;
}
