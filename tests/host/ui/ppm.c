/* ppm.c — P6, because a PPM needs no library and no encoder between the panel
 * and the picture. `make ui-render` asks sips for the PNG; the PNG is a viewer's
 * business and a build artifact, never a committed file (§14.13).
 */
#include "ppm.h"

#include <stdio.h>

int den_test_ppm_write(const char *path, const den_rgb565 *pixels)
{
    FILE *out;
    uint32_t i;

    out = fopen(path, "wb");
    if (out == NULL)
    {
        fprintf(stderr, "ppm: cannot write %s\n", path);
        return 1;
    }
    (void)fprintf(out, "P6\n%u %u\n255\n", (unsigned)DEN_FB_W,
                  (unsigned)DEN_FB_H);
    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        const den_rgb565 v = pixels[i];
        const uint32_t r5 = ((uint32_t)v >> 11) & 0x1Fu;
        const uint32_t g6 = ((uint32_t)v >> 5) & 0x3Fu;
        const uint32_t b5 = (uint32_t)v & 0x1Fu;
        unsigned char rgb[3];

        /* Replicate the high bits into the low ones, which is what the panel's
         * own expansion does: 5 bits become 8 as (v << 3) | (v >> 2). */
        rgb[0] = (unsigned char)((r5 << 3) | (r5 >> 2));
        rgb[1] = (unsigned char)((g6 << 2) | (g6 >> 4));
        rgb[2] = (unsigned char)((b5 << 3) | (b5 >> 2));
        (void)fwrite(rgb, 1u, 3u, out);
    }
    if (fclose(out) != 0)
    {
        fprintf(stderr, "ppm: cannot close %s\n", path);
        return 1;
    }
    return 0;
}
