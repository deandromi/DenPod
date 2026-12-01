/* den_runtime.h — the two byte primitives the compiler may call.
 *
 * The image is `-nostdlib` and `-fno-builtin`: there is no libc, and no module
 * is allowed to depend on one. GCC still lowers a large struct assignment or a
 * `{0}` initialiser to `memcpy`/`memset` on this target, so the linker demands
 * two symbols regardless of what the sources wrote. They are defined here, in
 * the firmware program's own image, and nowhere else in this lane.
 *
 * This is not a second copy of the bootloader's `den_boot_mem.c`: that file is
 * a different program's image and is not linked here (§12.2 keeps the two
 * programs apart). The declarations match the C library's shapes because the
 * calls the compiler emits use them; the bodies are the smallest loops that
 * work, and the device flags disable the idiom recognition that would turn them
 * back into calls to themselves.
 */
#ifndef DEN_RUNTIME_H_INCLUDED
#define DEN_RUNTIME_H_INCLUDED

#include <stddef.h>

void *memcpy(void *destination, const void *source, size_t count);
void *memset(void *destination, int value, size_t count);

#endif /* DEN_RUNTIME_H_INCLUDED */
