/* den_runtime.c — see den_runtime.h. */
#include "den_runtime.h"

void *memcpy(void *destination, const void *source, size_t count)
{
    unsigned char *to = (unsigned char *)destination;
    const unsigned char *from = (const unsigned char *)source;
    size_t i;

    for (i = 0u; i < count; ++i)
    {
        to[i] = from[i];
    }
    return destination;
}

void *memset(void *destination, int value, size_t count)
{
    unsigned char *to = (unsigned char *)destination;
    unsigned char byte = (unsigned char)value;
    size_t i;

    for (i = 0u; i < count; ++i)
    {
        to[i] = byte;
    }
    return destination;
}
