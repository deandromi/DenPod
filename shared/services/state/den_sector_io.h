/* den_sector_io.h — the one thing the record layer needs from below it.
 *
 * §12.2 puts storage above the HAL and forbids a layer skipping a layer, so the
 * bootloader does not touch an ATA register to read a manifest: it asks for sectors.
 * This is that seam, and it is a typed structure rather than a `void *` because
 * §12.15 forbids the second where a type says the same thing.
 *
 * An implementation embeds `den_sector_io` as its **first** member and may cast a
 * `den_sector_io *` back to its own type. That one cast per driver is the only
 * downcast in the boot chain, and it is the reason the rule above can be kept: the
 * alternative is a `void *` at every call site instead of at one.
 *
 * `read` and `write` are whole sectors, never partial. A record that is half
 * written is a record the CRC catches, not one this layer tries to repair.
 */
#ifndef DEN_SECTOR_IO_H
#define DEN_SECTOR_IO_H

#include <stdint.h>

#include "den_boot_types.h"

typedef struct den_sector_io den_sector_io;

struct den_sector_io {
    den_refusal (*read)(den_sector_io *self, uint64_t sector, uint32_t count, uint8_t *into);
    den_refusal (*write)(den_sector_io *self, uint64_t sector, uint32_t count, const uint8_t *from);

    /* Always 512 for the record format; carried rather than assumed so a
     * 4 KiB-sector disk is a refusal at the top instead of a silent misread. */
    uint32_t sector_bytes;
};

#endif /* DEN_SECTOR_IO_H */
