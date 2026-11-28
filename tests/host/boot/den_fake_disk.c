/* den_fake_disk.c — see den_fake_disk.h. */

#include "den_fake_disk.h"

#include "den_records.h"

static den_refusal fake_read(den_sector_io *self, uint64_t sector, uint32_t count, uint8_t *into)
{
    den_fake_disk *disk = (den_fake_disk *)self;
    uint32_t i;

    if ((into == 0) || (count == 0u)) {
        return DEN_REFUSE_ARGUMENT;
    }
    if ((sector + count) > disk->sectors) {
        return DEN_REFUSE_IO;
    }
    for (i = 0u; i < count * DEN_SECTOR_BYTES; i++) {
        into[i] = disk->bytes[(sector * DEN_SECTOR_BYTES) + i];
    }
    return DEN_REFUSE_NONE;
}

static den_refusal fake_write(den_sector_io *self, uint64_t sector, uint32_t count, const uint8_t *from)
{
    den_fake_disk *disk = (den_fake_disk *)self;
    uint32_t i;

    if ((from == 0) || (count == 0u)) {
        return DEN_REFUSE_ARGUMENT;
    }
    if ((sector + count) > disk->sectors) {
        return DEN_REFUSE_IO;
    }
    if (disk->fail_next != 0u) {
        /* The transport refused this write and may refuse the next ones too; the
         * medium itself is untouched, which is what a transient error is. */
        if (disk->fail_next != 0xFFFFFFFFu) {
            disk->fail_next -= 1u;
        }
        return disk->forced_error;
    }
    if ((disk->cut_armed != 0u) && (disk->writes >= disk->cut_after)) {
        /* The power went during this write. Half the sector reached the platter and
         * the rest did not; every later write fails because the device is off. */
        uint32_t half = (count * DEN_SECTOR_BYTES) / 2u;
        for (i = 0u; i < half; i++) {
            disk->bytes[(sector * DEN_SECTOR_BYTES) + i] = from[i];
        }
        disk->writes++;
        return DEN_REFUSE_IO;
    }
    for (i = 0u; i < count * DEN_SECTOR_BYTES; i++) {
        disk->bytes[(sector * DEN_SECTOR_BYTES) + i] = from[i];
    }
    disk->writes++;
    return DEN_REFUSE_NONE;
}

void den_fake_disk_init(den_fake_disk *disk, uint8_t *bytes, uint32_t sectors)
{
    disk->io.read = fake_read;
    disk->io.write = fake_write;
    disk->io.sector_bytes = DEN_SECTOR_BYTES;
    disk->bytes = bytes;
    disk->sectors = sectors;
    disk->writes = 0u;
    disk->cut_after = 0u;
    disk->cut_armed = 0u;
    disk->fail_next = 0u;
    disk->forced_error = DEN_REFUSE_NONE;
}

void den_fake_disk_cut_after(den_fake_disk *disk, uint32_t writes)
{
    disk->cut_after = writes;
    disk->cut_armed = 1u;
}

void den_fake_disk_fail_writes(den_fake_disk *disk, uint32_t count, den_refusal error)
{
    disk->fail_next = count;
    disk->forced_error = error;
}

void den_fake_disk_clear_cut(den_fake_disk *disk)
{
    disk->cut_after = 0u;
    disk->cut_armed = 0u;
    disk->fail_next = 0u;
    disk->forced_error = DEN_REFUSE_NONE;
}
