/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * HFS+ volume open, read through one callback.
 *
 * Behaviour carried from the previous tree's `hfs_volume.c` (GPL-2.0-or-later),
 * which is the part of that work §16.5 keeps: the header validation, the
 * alternate-header fallback, the fork checks, and the journal probe. What is
 * not carried is the dirty/clean policy: that file had to decide for a writer,
 * and this device has no writer (§9.4). The probe therefore reports the state
 * and never replays anything; the caller refuses (§9.12).
 */
#include "den_hfs_volume.h"


#define DEN_HFS_SIGNATURE 0x482bu /* 'H+' */
#define DEN_HFS_SIGNATURE_HFSX 0x4858u
#define DEN_HFS_VERSION 4u
#define DEN_HFS_ATTR_UNMOUNTED (1u << 8)
#define DEN_HFS_ATTR_INCONSISTENT (1u << 11)
#define DEN_HFS_ATTR_JOURNALED (1u << 13)
#define DEN_HFS_JOURNAL_MAGIC 0x4a4e4c78u
#define DEN_HFS_JOURNAL_ENDIAN 0x12345678u

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static uint64_t be64(const uint8_t *p)
{
    return ((uint64_t)be32(p) << 32) | be32(p + 4);
}

static uint32_t j32(const uint8_t *p, int little)
{
    if (little == 0)
        return be32(p);
    return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[1] << 8) | p[0];
}

static uint64_t j64(const uint8_t *p, int little)
{
    if (little == 0)
        return be64(p);
    return ((uint64_t)j32(p + 4, 1) << 32) | j32(p, 1);
}

static int power2(uint32_t n)
{
    return n != 0 && (n & (n - 1)) == 0;
}

static uint32_t log2_u32(uint32_t n)
{
    uint32_t shift = 0;
    while ((n >> shift) > 1u)
        ++shift;
    return shift;
}

int den_hfs_volume_read(const struct den_hfs_volume *volume, uint64_t offset,
                        void *buffer, size_t length)
{
    if (volume == NULL || volume->read == NULL ||
        (buffer == NULL && length != 0))
        return DEN_HFS_ERR_ARGUMENT;
    if (volume->length == 0 || offset > volume->length ||
        (uint64_t)length > volume->length - offset)
        return DEN_HFS_ERR_FORMAT;
    if ((offset >> volume->log2_block_size) >
        (UINT64_MAX >> volume->log2_block_size))
        return DEN_HFS_ERR_FORMAT;
    return volume->read(volume->context, volume->base + offset, buffer, length)
               ? DEN_HFS_ERR_IO
               : DEN_HFS_OK;
}

uint64_t den_hfs_fork_inline_blocks(const struct den_hfs_fork *fork)
{
    uint64_t sum = 0;
    for (unsigned int i = 0; i < DEN_HFS_EXTENT_COUNT; ++i)
        sum += fork->extents[i].count;
    return sum;
}

int den_hfs_fork_decode(const struct den_hfs_volume *volume, const uint8_t *p,
                        struct den_hfs_fork *fork)
{
    if (volume == NULL || p == NULL || fork == NULL)
        return DEN_HFS_ERR_ARGUMENT;

    fork->size = be64(p);
    fork->blocks = be32(p + 12);
    if (fork->blocks > volume->blocks ||
        fork->size > (uint64_t)fork->blocks * volume->block_size)
        return DEN_HFS_ERR_FORMAT;

    int ended = 0;
    for (unsigned int i = 0; i < DEN_HFS_EXTENT_COUNT; ++i) {
        struct den_hfs_extent *extent = &fork->extents[i];
        extent->start = be32(p + 16 + i * 8);
        extent->count = be32(p + 20 + i * 8);

        if (extent->count == 0) {
            if (extent->start != 0)
                return DEN_HFS_ERR_FORMAT;
            ended = 1;
            continue;
        }
        if (ended != 0 || extent->start == 0 ||
            extent->start >= volume->blocks ||
            extent->count > volume->blocks - extent->start)
            return DEN_HFS_ERR_FORMAT;

        for (unsigned int j = 0; j < i; ++j) {
            const struct den_hfs_extent *old = &fork->extents[j];
            if (extent->start < (uint64_t)old->start + old->count &&
                old->start < (uint64_t)extent->start + extent->count)
                return DEN_HFS_ERR_FORMAT;
        }
    }

    /* Fewer inline blocks than the fork claims is normal: the rest is in the
     * extents-overflow tree (§9.9's index file is far past eight extents on a
     * full volume). More is a lie, and a lie is a malformed image. */
    if (den_hfs_fork_inline_blocks(fork) > fork->blocks)
        return DEN_HFS_ERR_FORMAT;
    return DEN_HFS_OK;
}

int den_hfs_fork_read(const struct den_hfs_volume *volume,
                      const struct den_hfs_fork *fork, uint64_t offset,
                      void *buffer, size_t length)
{
    if (volume == NULL || fork == NULL || (buffer == NULL && length != 0))
        return DEN_HFS_ERR_ARGUMENT;
    if (offset > fork->size || (uint64_t)length > fork->size - offset)
        return DEN_HFS_ERR_FORMAT;
    if (den_hfs_fork_inline_blocks(fork) != fork->blocks)
        return DEN_HFS_ERR_UNSUPPORTED;

    uint8_t *out = buffer;
    for (unsigned int i = 0; i < DEN_HFS_EXTENT_COUNT && length != 0; ++i) {
        const struct den_hfs_extent *extent = &fork->extents[i];
        uint64_t extent_bytes =
            (uint64_t)extent->count << volume->log2_block_size;
        if (offset >= extent_bytes) {
            offset -= extent_bytes;
            continue;
        }

        size_t chunk = length;
        if (extent_bytes - offset < (uint64_t)chunk)
            chunk = (size_t)(extent_bytes - offset);
        int rc = den_hfs_volume_read(
            volume, ((uint64_t)extent->start << volume->log2_block_size) +
                        offset,
            out, chunk);
        if (rc != DEN_HFS_OK)
            return rc;
        out += chunk;
        length -= chunk;
        offset = 0;
    }

    return length == 0 ? DEN_HFS_OK : DEN_HFS_ERR_FORMAT;
}

/*
 * The journal: an HFS+ journal header inside the volume, described by the
 * journal-info block. A volume whose header is set up but whose journal was
 * never initialised is what a fresh macOS format looks like, and it is recorded
 * as such instead of being refused here — the refusal belongs to the caller
 * that is about to trust the catalog.
 */
static int probe_journal(struct den_hfs_volume *volume, uint32_t info_block)
{
    uint8_t info[DEN_HFS_VOLUME_HEADER_SIZE];
    uint8_t header[DEN_HFS_VOLUME_HEADER_SIZE];

    volume->journal_info_offset = (uint64_t)info_block << volume->log2_block_size;
    volume->journal_info_size = volume->block_size;

    int rc = den_hfs_volume_read(volume, volume->journal_info_offset, info,
                                 sizeof(info));
    if (rc != DEN_HFS_OK)
        return rc;

    uint64_t offset = be64(info + 36);
    uint64_t size = be64(info + 44);
    if (size < 1024 || offset < 1536 || (offset & 511u) != 0 ||
        (size & 511u) != 0 || offset > volume->length ||
        size > volume->length - offset)
        return DEN_HFS_ERR_FORMAT;

    rc = den_hfs_volume_read(volume, offset, header, sizeof(header));
    if (rc != DEN_HFS_OK)
        return rc;

    int little = be32(header + 4) == 0x78563412u ? 1 : 0;
    volume->journal_offset = offset;
    volume->journal_size = size;

    if (j32(header + 4, little) != DEN_HFS_JOURNAL_ENDIAN ||
        j32(header, little) != DEN_HFS_JOURNAL_MAGIC) {
        /* Not a journal yet. Clean if the volume says it was unmounted and is
         * not inconsistent; otherwise there is no way to know, and saying so
         * is the only honest answer. */
        if ((volume->attributes & DEN_HFS_ATTR_UNMOUNTED) != 0 &&
            (volume->attributes & DEN_HFS_ATTR_INCONSISTENT) == 0) {
            volume->journal_uninitialized = 1;
            return DEN_HFS_OK;
        }
        volume->journal_dirty = 1;
        return DEN_HFS_OK;
    }

    uint64_t start = j64(header + 8, little);
    uint64_t end = j64(header + 16, little);
    uint32_t list_size = j32(header + 32, little);
    uint32_t header_size = j32(header + 40, little);

    if (!power2(header_size) || header_size < 512 ||
        header_size > DEN_HFS_MAX_NODE_SIZE || size <= header_size ||
        j64(header + 24, little) != size || list_size < 32 ||
        list_size > size - header_size || start < header_size ||
        start >= size || end < header_size || end >= size)
        return DEN_HFS_ERR_FORMAT;

    /*
     * Alignment against the header size, without the divide. `start %
     * header_size` on a divisor read at run time is a library call on this core
     * (§11.4 prices one at tens of cycles), and start and end are 64-bit, so it
     * is the long-division helper. The check above refuses every header size
     * that is not a power of two between 512 and DEN_HFS_MAX_NODE_SIZE, and a
     * power of two divides by a mask at its shift — the same answer as the
     * modulo for each of 512, 1024, 2048, 4096 and 8192, which is every value
     * that can reach this line. The size is 512 in a journal macOS writes and
     * 4096 in the one a newer macOS writes; the others are legal, not typical,
     * and this keeps them accepted rather than narrowing the format.
     */
    uint64_t alignment = ((uint64_t)1 << log2_u32(header_size)) - 1u;
    if ((start & alignment) != 0 || (end & alignment) != 0)
        return DEN_HFS_ERR_FORMAT;

    /*
     * The journal header's checksum covers the 44 bytes up to and including
     * `jhdr_size`, with the checksum field itself zeroed — not the whole 512-byte
     * header. The previous tree summed all 512, which agrees with a header it
     * built by hand and disagreed with every journal macOS wrote; the fixture in
     * tests/host/storage is why this is the 44.
     */
    uint32_t expected = j32(header + 36, little);
    uint32_t sum = 0;
    header[36] = 0;
    header[37] = 0;
    header[38] = 0;
    header[39] = 0;
    for (size_t i = 0; i < 44u; ++i)
        sum = (sum << 8) ^ (sum + header[i]);
    if (~sum != expected)
        return DEN_HFS_ERR_FORMAT;

    /* Transactions present means the journal has not been replayed. */
    volume->journal_dirty = start == end ? 0 : 1;
    return DEN_HFS_OK;
}

static int parse_header(struct den_hfs_volume *volume, const uint8_t *header,
                        uint64_t partition_length)
{
    if (be16(header) == DEN_HFS_SIGNATURE_HFSX)
        return DEN_HFS_ERR_UNSUPPORTED; /* case-sensitive keys are not read */
    if (be16(header) != DEN_HFS_SIGNATURE || be16(header + 2) != DEN_HFS_VERSION)
        return DEN_HFS_ERR_NOT_HFS;

    volume->attributes = be32(header + 4);
    volume->modify_date = be32(header + 20);
    volume->write_count = be32(header + 68);
    volume->block_size = be32(header + 40);
    volume->blocks = be32(header + 44);
    volume->free_blocks = be32(header + 48);

    if (!power2(volume->block_size) || volume->block_size < 512 ||
        volume->blocks == 0 || volume->free_blocks > volume->blocks ||
        (uint64_t)volume->blocks * volume->block_size > partition_length)
        return DEN_HFS_ERR_FORMAT;

    volume->length = (uint64_t)volume->blocks * volume->block_size;
    volume->log2_block_size = log2_u32(volume->block_size);

    if ((volume->attributes & DEN_HFS_ATTR_UNMOUNTED) == 0 ||
        (volume->attributes & DEN_HFS_ATTR_INCONSISTENT) != 0)
        volume->journal_dirty = 1;

    if ((volume->attributes & DEN_HFS_ATTR_JOURNALED) != 0) {
        volume->journaled = 1;
        int rc = probe_journal(volume, be32(header + 12));
        if (rc != DEN_HFS_OK)
            return rc;
    }

    static const size_t fork_offsets[] = { 112, 192, 272, 352, 432 };
    struct den_hfs_fork *forks[] = { &volume->allocation, &volume->extents,
                                     &volume->catalog,
                                     &volume->attributes_file,
                                     &volume->startup };

    for (size_t i = 0; i < sizeof(forks) / sizeof(forks[0]); ++i) {
        int rc = den_hfs_fork_decode(volume, header + fork_offsets[i],
                                     forks[i]);
        if (rc != DEN_HFS_OK)
            return rc;
    }

    /* The three metadata forks are read by this reader and may not overflow:
     * an extents tree that lives in the extents tree cannot be opened. */
    if (den_hfs_fork_inline_blocks(&volume->extents) != volume->extents.blocks)
        return DEN_HFS_ERR_FORMAT;
    if (den_hfs_fork_inline_blocks(&volume->catalog) != volume->catalog.blocks)
        return DEN_HFS_ERR_FORMAT;

    return DEN_HFS_OK;
}

static void volume_reset(struct den_hfs_volume *volume, den_hfs_read_fn read,
                         void *context, uint64_t base, uint64_t length)
{
    *volume = (struct den_hfs_volume){ 0 };
    volume->read = read;
    volume->context = context;
    volume->base = base;
    volume->length = length;
}

int den_hfs_volume_probe(struct den_hfs_volume *volume, den_hfs_read_fn read,
                         void *context, uint64_t base, uint64_t length)
{
    uint8_t header[DEN_HFS_VOLUME_HEADER_SIZE];

    if (volume == NULL || read == NULL || length < 2048 ||
        base > UINT64_MAX - length)
        return DEN_HFS_ERR_ARGUMENT;

    volume_reset(volume, read, context, base, length);

    int rc = den_hfs_volume_read(volume, DEN_HFS_VOLUME_HEADER_OFFSET, header,
                                 sizeof(header));
    if (rc == DEN_HFS_OK &&
        (be16(header) == DEN_HFS_SIGNATURE ||
         be16(header) == DEN_HFS_SIGNATURE_HFSX)) {
        rc = parse_header(volume, header, length);
        if (rc != DEN_HFS_ERR_NOT_HFS && rc != DEN_HFS_ERR_FORMAT &&
            rc != DEN_HFS_ERR_IO)
            return rc;
    } else if (rc == DEN_HFS_OK) {
        rc = DEN_HFS_ERR_NOT_HFS;
    }

    /* The alternate header lives 1024 bytes from the end of the partition and
     * is what survives a scribbled first block. */
    volume_reset(volume, read, context, base, length);
    if (length >= 2048) {
        uint8_t alternate[DEN_HFS_VOLUME_HEADER_SIZE];
        int alt_rc = den_hfs_volume_read(volume, length - 1024, alternate,
                                         sizeof(alternate));
        if (alt_rc == DEN_HFS_OK &&
            be16(alternate) == DEN_HFS_SIGNATURE &&
            be16(alternate + 2) == DEN_HFS_VERSION) {
            alt_rc = parse_header(volume, alternate, length);
            if (alt_rc == DEN_HFS_OK) {
                volume->alternate = 1;
                return DEN_HFS_OK;
            }
            if (alt_rc != DEN_HFS_ERR_NOT_HFS)
                rc = alt_rc;
        }
    }

    volume->length = 0;
    return rc;
}

const char *den_hfs_strerror(int error)
{
    switch (error) {
    case DEN_HFS_OK: return "ok";
    case DEN_HFS_ERR_IO: return "I/O error";
    case DEN_HFS_ERR_NOT_HFS: return "not an HFS+ volume";
    case DEN_HFS_ERR_FORMAT: return "invalid HFS+ structure";
    case DEN_HFS_ERR_UNSUPPORTED: return "unsupported HFS+ feature";
    case DEN_HFS_ERR_DIRTY: return "volume is dirty or needs journal replay";
    case DEN_HFS_ERR_ARGUMENT: return "invalid argument";
    case DEN_HFS_ERR_BUFFER: return "buffer too small";
    case DEN_HFS_ERR_NOT_FOUND: return "entry not found";
    case DEN_HFS_ERR_NOT_DIR: return "not a directory";
    case DEN_HFS_ERR_IS_DIR: return "is a directory";
    case DEN_HFS_ERR_NAME_INVALID: return "invalid HFS+ name";
    default: return "unknown HFS+ error";
    }
}
