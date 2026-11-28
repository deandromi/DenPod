/* ppm.h — the one PPM writer the host renderers share.
 *
 * Two renderers now write sheets, and a second copy of the 5-6-5 expansion is
 * the same mistake as a second framebuffer: the picture would drift from the
 * panel by one rounding and the drift would be invisible until someone
 * compared them (§3.1.2).
 */
#ifndef DEN_TEST_PPM_H
#define DEN_TEST_PPM_H

#include "den_fb.h"

/* Write the whole 320x240 panel as a binary PPM, expanding each channel the way
 * the panel does — bits replicated, not shifted into the low end. */
int den_test_ppm_write(const char *path, const den_rgb565 *pixels);

#endif /* DEN_TEST_PPM_H */
