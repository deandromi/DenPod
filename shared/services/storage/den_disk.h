/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The disk as a byte range: the adapter between §12.12's ATA state machine and
 * the single callback the HFS+ reader takes.
 *
 * Two contracts meet here and neither is negotiable. The reader asks for
 * arbitrary byte ranges at absolute offsets and expects a blocking answer. The
 * drive answers in sectors, one per poll, and must not be spun on. So this
 * module is the one place allowed to be blocking, and it blocks by calling the
 * caller's yield between polls: the yield loop keeps running, a sector at a
 * time, and a 1.5 MiB file read is a long sequence of short waits rather than a
 * freeze (§11.13, §12.12).
 *
 * The volume window is a base and a length, so a partition on a larger disk is
 * the same code as a whole-disk image: §9.2's music volume is a window, not a
 * device.
 */
#ifndef DEN_DISK_H
#define DEN_DISK_H

#include <stddef.h>
#include <stdint.h>

#include "den_ata.h"
#include "den_block.h"

struct den_disk {
    const struct den_ata *ata;
    const struct den_ata_ident *ident;
    den_offset_t base;   /* first byte of the volume on the disk */
    den_offset_t length; /* how many bytes of it belong to the volume */
    void (*yield)(void *context); /* called between polls; may be NULL */
    void *yield_context;
};

/*
 * Bind a volume window to a drive. Returns -1 when the window does not fit in
 * the drive or the arithmetic would pass 2^64 — a caller error, refused here
 * rather than discovered as a wrap on the tenth read.
 */
int den_disk_init(struct den_disk *disk, const struct den_ata *ata,
                  const struct den_ata_ident *ident, den_offset_t base,
                  den_offset_t length, void (*yield)(void *context),
                  void *yield_context);

/*
 * den_hfs_read_fn: read `length` bytes at `offset` inside the volume. Returns 0
 * on success, -1 on a refusal (§10.9's deadline), a drive error, or a range
 * outside the window — the reader maps all three to its I/O error, and none of
 * them are retried here, because retrying a refused drive is the wait §10.9
 * forbids.
 */
int den_disk_read(void *context, uint64_t offset, void *buffer, size_t length);

#endif
