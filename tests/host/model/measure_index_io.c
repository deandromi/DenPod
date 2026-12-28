/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Host §12.13 workload over den_disk_read and the fake ATA port. The index
 * occupies a contiguous sector-aligned window. Count DATA-register bytes
 * from ATA so a page fill and a small read are charged for their actual
 * sectors. The file callback counts in den_index include logical bytes only.
 *
 * cc -O2 -std=c99 -Wall -Wextra -Werror -Wconversion -Wshadow -Wundef \
 *   -Itests/host/{model,storage} -Ishared/formats/index -Ishared/model \
 *   -Ishared/services/{storage,state} -Ishared/core \
 *   tests/host/model/{measure_index_io,library_fixture}.c \
 *   tests/host/storage/{den_fake_ata,index_fixture}.c \
 *   shared/services/storage/{den_disk,den_ata,den_block}.c \
 *   shared/formats/index/{den_index,den_index_cache}.c \
 *   shared/model/den_model_library.c -o /tmp/denpod-index-io
 * /tmp/denpod-index-io
 */
#include "den_disk.h"
#include "den_fake_ata.h"
#include "library_fixture.h"

#include <inttypes.h>
#include <stdio.h>

#define TRACKS 10000u
#define SLOTS 1024u /* firmware's 4 MiB cache */
#define HASH_TARGETS 120u

struct measured_port {
    struct den_ata_port fake;
    uint64_t data_bytes;
};

struct io_sample {
    uint64_t reads;
    uint64_t bytes;
    uint64_t sectors;
};

static uint8_t measured_in(void *context, enum den_ata_reg reg)
{
    struct measured_port *port = context;

    if (reg == DEN_ATA_REG_DATA)
        ++port->data_bytes;
    return port->fake.in8(port->fake.context, reg);
}

static void measured_out(void *context, enum den_ata_reg reg, uint8_t value)
{
    struct measured_port *port = context;

    port->fake.out8(port->fake.context, reg, value);
}

static void report(const char *label, const struct den_index *index,
                   const struct measured_port *port, struct io_sample *previous)
{
    struct io_sample current = {
        index->counters.reads, index->counters.bytes,
        port->data_bytes / DEN_BLOCK_SECTOR_BYTES
    };
    printf("%-26s %5" PRIu64 " reads %7" PRIu64 " bytes %5" PRIu64 " sectors\n",
           label, current.reads - previous->reads,
           current.bytes - previous->bytes, current.sectors - previous->sectors);
    *previous = current;
}

static uint64_t load64(const uint8_t *at)
{
    uint64_t value = 0u;

    for (unsigned int i = 0u; i < 8u; ++i)
        value |= (uint64_t)at[i] << (8u * i);
    return value;
}

static int resolve_probes(struct den_model_library *view,
                          const uint64_t *hashes, const uint32_t *records,
                          uint32_t count)
{
    for (uint32_t i = 0u; i < count; ++i) {
        den_model_track found, expected;

        if (den_model_library_reference(view, records[i], &expected) != 0 ||
            den_model_library_find_by_hash(view, hashes[i], &found) != 0 ||
            found != expected)
            return -1;
    }
    return 0;
}

/* Same block size and forward merge as firmware's 64+ distinct-hash path,
 * for this workload's sorted, distinct hashes, all present in the index. */
static int resolve_merge(const struct den_index *index, const uint64_t *hashes,
                         const uint32_t *records)
{
    struct den_index_hash_entry entries[DEN_INDEX_HASH_BATCH];
    uint32_t next = 0u;

    for (uint32_t first = 0u; first < TRACKS && next < HASH_TARGETS;) {
        uint32_t count = TRACKS - first;

        if (count > DEN_INDEX_HASH_BATCH)
            count = DEN_INDEX_HASH_BATCH;
        if (den_index_hash_read(index, first, entries, count) != 0)
            return -1;
        for (uint32_t i = 0u; i < count && next < HASH_TARGETS; ++i) {
            if (entries[i].content_hash < hashes[next])
                continue;
            if (entries[i].content_hash != hashes[next] ||
                entries[i].record != records[next])
                return -1;
            ++next;
        }
        first += count;
    }
    return next == HASH_TARGETS ? 0 : -1;
}

static int measure(struct library_v11 *fixture)
{
    static uint8_t pages[SLOTS * DEN_INDEX_PAGE_BYTES];
    static uint32_t tags[SLOTS];
    struct den_index_cache page_cache;
    struct den_index index;
    struct den_model_library view;
    struct den_fake_ata fake;
    struct measured_port port;
    struct den_ata ata = {0};
    struct den_ata_ident ident;
    struct den_disk disk;
    struct io_sample previous = {0};
    uint64_t hashes[HASH_TARGETS];
    uint32_t records[HASH_TARGETS];
    uint64_t anchors_offset = load64(fixture->bytes + 48u);
    den_lba_t sectors = (fixture->size + DEN_BLOCK_SECTOR_BYTES - 1u) /
                        DEN_BLOCK_SECTOR_BYTES;

    /* Spread A-Z over all artist runs, with anchors on run boundaries. */
    for (uint32_t letter = 0u; letter < 26u; ++letter) {
        uint32_t first = letter * fixture->artists / 26u;
        uint32_t past = (letter + 1u) * fixture->artists / 26u;
        uint8_t *anchor = fixture->bytes + anchors_offset + letter * 8u;

        store32(anchor, first * 10u);
        store32(anchor + 4u, (past - first) * 10u);
    }

    den_fake_ata_init(&fake);
    den_fake_ata_set_drive(&fake, "DenPod index I/O", "1", "0.1", sectors, 1u);
    fake.disk = fixture->bytes;
    fake.disk_bytes = fixture->size;
    fake.clock_step_ms = 0u;
    port = (struct measured_port){ den_fake_ata_port(&fake), 0u };
    ata.port = (struct den_ata_port){ &port, measured_in, measured_out, NULL };
    ata.clock = den_fake_ata_clock;
    ata.clock_context = &fake;
    ata.limit_ms = DEN_ATA_ANSWER_MS;

    if (den_ata_identify(&ata, &ident) != DEN_ATA_OK ||
        den_disk_init(&disk, &ata, &ident, 0u, fixture->size, NULL, NULL) != 0 ||
        den_index_cache_init(&page_cache, pages, tags, SLOTS) != DEN_INDEX_OK)
        return -1;
    port.data_bytes = 0u; /* exclude IDENTIFY */
    if (den_index_open(&index, den_disk_read, &disk, fixture->size) != 0 ||
        den_model_library_open(&view, &index, &page_cache) != 0)
        return -1;
    for (uint32_t letter = 0u; letter < 26u; ++letter) {
        uint32_t found;

        if (den_model_library_letter_entry(&view, (char)('A' + letter),
                                           &found) != 0 ||
            found != letter * fixture->artists / 26u)
            return -1;
    }
    printf("%u tracks, %u artists, %u albums, %u cache pages\n",
           fixture->records, fixture->artists, fixture->albums, SLOTS);
    report("open + A-Z ladder", &index, &port, &previous);

    for (uint32_t row = 255u; row < 287u; ++row) {
        struct den_model_library_entry entry;
        uint32_t first, count, album;

        if (den_model_library_album_at(&view, row, &entry) != 0 ||
            entry.id != fixture->albums - 1u - row ||
            den_model_library_artist_at(&view, row, &entry) != 0 ||
            entry.id != row ||
            den_model_library_artist_album_count(&view, row, &first, &count) != 0 ||
            count != 1u ||
            den_model_library_artist_album_at(&view, first, &album,
                                               &entry) != 0 ||
            album != fixture->albums - 1u - row || entry.id != row)
            return -1;
    }
    report("32-row album/artist window", &index, &port, &previous);

    uint64_t hash_offset = index.header.hash_index_offset;
    for (uint32_t i = 0u; i < HASH_TARGETS; ++i) {
        uint32_t rank = i * (TRACKS - 1u) / (HASH_TARGETS - 1u);
        const uint8_t *raw = fixture->bytes + hash_offset +
                             (uint64_t)rank * DEN_INDEX_HASH_ENTRY_BYTES;

        hashes[i] = load64(raw);
        records[i] = (uint32_t)load64(raw + 8u);
    }
    uint64_t sparse_hashes[20];
    uint32_t sparse_records[20];
    for (uint32_t i = 0u; i < 20u; ++i) {
        sparse_hashes[i] = hashes[i * 6u];
        sparse_records[i] = records[i * 6u];
    }
    if (resolve_probes(&view, sparse_hashes, sparse_records, 20u) != 0)
        return -1;
    report("20 distinct hash probes", &index, &port, &previous);
    if (resolve_merge(&index, hashes, records) != 0)
        return -1;
    report("120 distinct hashes merge", &index, &port, &previous);

    printf("boot bypass: %" PRIu64 " reads / %" PRIu64 " bytes\n",
           index.counters.bypass_reads, index.counters.bypass_bytes);
    return 0;
}

int main(void)
{
    struct library_v11 fixture;

    if (library_v11_build_many_artists(&fixture, TRACKS) != 0)
        return 1;
    int result = measure(&fixture);
    library_v11_free(&fixture);
    if (result != 0)
        fprintf(stderr, "index I/O workload failed\n");
    return result != 0;
}
