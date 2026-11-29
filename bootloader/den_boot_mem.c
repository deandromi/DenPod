/* den_boot_mem.c — see den_boot_mem.h.
 *
 * The compiler is free to emit these as calls even for a struct assignment,
 * because the image is built with -fno-builtin and no libc, so the names are the
 * interface whether or not a header declares them. Each loop is byte-wise on
 * purpose: the ARM926 has no unaligned word load, and a byte loop is correct for
 * every alignment a record or a manifest can hand it.
 */
#include "den_boot_mem.h"

void *memcpy(void *destination, const void *source, size_t count)
{
    unsigned char *to = (unsigned char *)destination;
    const unsigned char *from = (const unsigned char *)source;
    size_t i;

    for (i = 0u; i < count; i++)
    {
        to[i] = from[i];
    }
    return destination;
}

void *memmove(void *destination, const void *source, size_t count)
{
    unsigned char *to = (unsigned char *)destination;
    const unsigned char *from = (const unsigned char *)source;
    size_t i;

    if (to <= from)
    {
        for (i = 0u; i < count; i++)
        {
            to[i] = from[i];
        }
    }
    else
    {
        for (i = count; i > 0u; i--)
        {
            to[i - 1u] = from[i - 1u];
        }
    }
    return destination;
}

void *memset(void *destination, int value, size_t count)
{
    unsigned char *to = (unsigned char *)destination;
    unsigned char byte = (unsigned char)value;
    size_t i;

    for (i = 0u; i < count; i++)
    {
        to[i] = byte;
    }
    return destination;
}
