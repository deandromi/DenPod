/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu_support.h"

#define VERSATILE_UART0_DR (*(volatile uint32_t *)0x101F1000u)
#define VERSATILE_UART0_FR (*(volatile uint32_t *)0x101F1018u)
#define UART0_TXFF         (1u << 5)

void qemu_putc(char c)
{
    if (c == '\n')
        qemu_putc('\r');
    while ((VERSATILE_UART0_FR & UART0_TXFF) != 0u)
        ;
    VERSATILE_UART0_DR = (uint32_t)(uint8_t)c;
}

void qemu_puts(const char *s)
{
    while (*s != '\0')
        qemu_putc(*s++);
}

void qemu_put_hex32(uint32_t v)
{
    static const char hex[] = "0123456789abcdef";
    int shift;

    qemu_puts("0x");
    for (shift = 28; shift >= 0; shift -= 4)
        qemu_putc(hex[(v >> (uint32_t)shift) & 0xFu]);
}

void qemu_put_dec(uint32_t v)
{
    char buf[12];
    int idx = 0;

    if (v == 0u) {
        qemu_putc('0');
        return;
    }
    while (v > 0u) {
        uint32_t q = v / 10u;
        uint32_t r = v - q * 10u;
        buf[idx++] = (char)('0' + r);
        v = q;
    }
    while (idx > 0)
        qemu_putc(buf[--idx]);
}

void qemu_report_abort(uint32_t kind, uint32_t pc, uint32_t fsr, uint32_t far)
{
    static const char *const names[8] = {
        "RESET",
        "UNDEF",
        "SWI",
        "PREFETCH ABORT",
        "DATA ABORT",
        "RESERVED",
        "IRQ",
        "FIQ"
    };
    const char *label = (kind < 8u) ? names[kind] : "UNKNOWN";

    qemu_puts("\nQEMU-ARM926: ");
    qemu_puts(label);
    qemu_puts(" pc=");
    qemu_put_hex32(pc);
    qemu_puts(" fsr=");
    qemu_put_hex32(fsr);
    qemu_puts(" far=");
    qemu_put_hex32(far);
    qemu_puts("\n");
    qemu_semihost_exit(1);
}
