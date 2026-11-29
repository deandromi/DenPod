/* den_boot_mem.h — the three byte moves a freestanding image needs.
 *
 * The image links with -nostdlib and compiles with -fno-builtin, so a struct
 * assignment or a zeroed buffer is a call to `memcpy`/`memset` that nothing in
 * the toolchain provides (§13.4's closed list has no libc). They are defined
 * here, in C, with the standard names because that is the name the compiler
 * emits — not because this is a libc.
 *
 * Bounded and integer-only, like everything else in an image (§11.4, §1.2).
 */
#ifndef DEN_BOOT_MEM_H
#define DEN_BOOT_MEM_H

#include <stddef.h>

void *memcpy(void *destination, const void *source, size_t count);
void *memmove(void *destination, const void *source, size_t count);
void *memset(void *destination, int value, size_t count);

#endif /* DEN_BOOT_MEM_H */
