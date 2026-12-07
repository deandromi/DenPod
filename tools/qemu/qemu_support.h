/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DEN_QEMU_SUPPORT_H
#define DEN_QEMU_SUPPORT_H

#include <stdint.h>

void qemu_putc(char c);
void qemu_puts(const char *s);
void qemu_put_hex32(uint32_t v);
void qemu_put_dec(uint32_t v);
void qemu_report_abort(uint32_t kind, uint32_t pc, uint32_t fsr, uint32_t far);

void qemu_semihost_exit(int exit_code) __attribute__((noreturn));
uint32_t qemu_unaligned_ldr32(const void *addr);
int den_qemu_main(void);

#endif /* DEN_QEMU_SUPPORT_H */
