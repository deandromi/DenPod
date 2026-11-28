/* den_fake_disk.h — a sector device in memory, with a power cut in it.
 *
 * §14.8 case 2 is "a cut between `trying` and `good`", and a test for it needs a cut
 * that lands *inside* a write, not between two of them. A fake disk that only fails
 * whole writes would prove the easy half and miss the half that matters: the record
 * whose sector is half written.
 *
 * So a cut here does two things at one moment — the sector being written is left
 * half copied, and nothing is ever written again, because that is what losing power
 * is.
 */
#ifndef DEN_FAKE_DISK_H
#define DEN_FAKE_DISK_H

#include <stdint.h>

#include "den_boot_types.h"
#include "den_sector_io.h"

typedef struct den_fake_disk {
    den_sector_io io;       /* first member: see den_sector_io.h */
    uint8_t *bytes;
    uint32_t sectors;
    uint32_t writes;
    uint32_t cut_after;     /* the (cut_after + 1)th write is cut */
    uint8_t  cut_armed;     /* separate, because cutting the *first* write is a case */
    uint32_t fail_next;     /* how many more writes fail, 0xFFFFFFFF for all */
    den_refusal  forced_error;  /* inject a transport failure instead of a cut */
} den_fake_disk;

/* `bytes` must hold `sectors * 512` bytes and outlive the disk. It is taken as it
 * is: a test that starts from zeros is a device that has never been written. */
void den_fake_disk_init(den_fake_disk *disk, uint8_t *bytes, uint32_t sectors);

/* The power goes after `writes` completed writes. */
void den_fake_disk_cut_after(den_fake_disk *disk, uint32_t writes);
void den_fake_disk_clear_cut(den_fake_disk *disk);

/* The transport refuses `count` writes and then heals; 0xFFFFFFFF refuses every
 * write until the next initialisation or clear. This is the failure a retry has to
 * survive, and it is not a power cut: the medium is intact and the device stays on. */
void den_fake_disk_fail_writes(den_fake_disk *disk, uint32_t count, den_refusal error);

#endif /* DEN_FAKE_DISK_H */
