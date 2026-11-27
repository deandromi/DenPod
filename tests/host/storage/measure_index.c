/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The two numbers §10.9 is waiting for, at the size §9.9 sizes for.
 *
 * §10.9 gives the boot chain 300 ms, 2 s and 100 ms; §9.9 sizes the library at
 * 250,000 objects. The design does not say what opening the index may cost, so
 * this program reports what it does cost on the host rather than asserting a
 * bound nobody has agreed to — a host number is not a device number (§14.5),
 * and the row stays in §14.7 until a device has run it.
 *
 *   make -f mk/storage.mk storage-index-measure
 *
 * Two numbers, both from counters and a monotonic clock:
 *   - open: the bytes and reads the bypass path takes, and the time;
 *   - browse: a full pass over the artist order — one page read per 1,024
 *     positions and one record read per position — with the cache's miss rate.
 */
#include "index_fixture.h"

#include "den_index.h"
#include "den_index_cache.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define RECORDS 250000u
#define UNSORTED 300u
#define SEEK_STRIDE 25u
#define SLOTS 64u

struct memory_file {
    const uint8_t *bytes;
    size_t size;
};

static int memory_read(void *context, uint64_t offset, void *buffer,
                       size_t length)
{
    struct memory_file *file = context;
    if (file == NULL || offset > file->size ||
        (uint64_t)length > file->size - offset)
        return -1;
    memcpy(buffer, file->bytes + offset, length);
    return 0;
}

static uint64_t now_ns(void)
{
    struct timespec time;
    if (clock_gettime(CLOCK_MONOTONIC, &time) != 0)
        return 0;
    return (uint64_t)time.tv_sec * 1000000000ull + (uint64_t)time.tv_nsec;
}

int main(void)
{
    struct index_fixture fixture;
    if (index_fixture_build(&fixture, RECORDS, UNSORTED, SEEK_STRIDE) != 0) {
        fprintf(stderr, "index measure: cannot build the fixture\n");
        return 1;
    }

    struct memory_file file = { fixture.bytes, fixture.size };
    printf("index: %u records, %u with a seek table, %.1f MiB\n", RECORDS,
           fixture.seekable, (double)fixture.size / (1024.0 * 1024.0));

    /* ---- open ---------------------------------------------------------- */
    struct den_index reader;
    const uint64_t opened_at = now_ns();
    const int rc = den_index_open(&reader, memory_read, &file,
                                  (uint64_t)file.size);
    const uint64_t open_ns = now_ns() - opened_at;
    if (rc != DEN_INDEX_OK) {
        fprintf(stderr, "index measure: open failed: %s\n",
                den_index_strerror(rc));
        index_fixture_free(&fixture);
        return 1;
    }

    const struct den_index_counters *counters = den_index_counters(&reader);
    printf("index open: %llu ns, %llu reads, %llu bytes, bypass %llu reads / "
           "%llu bytes\n",
           (unsigned long long)open_ns,
           (unsigned long long)counters->reads,
           (unsigned long long)counters->bytes,
           (unsigned long long)counters->bypass_reads,
           (unsigned long long)counters->bypass_bytes);

    /* ---- browse -------------------------------------------------------- */
    static uint8_t pages[SLOTS * DEN_INDEX_PAGE_BYTES];
    static uint32_t tags[SLOTS];
    struct den_index_cache cache;
    if (den_index_cache_init(&cache, pages, tags, SLOTS) != DEN_INDEX_OK) {
        index_fixture_free(&fixture);
        return 1;
    }

    uint32_t previous_letter = 0;
    uint32_t wrong = 0;
    const uint64_t browse_at = now_ns();
    for (uint32_t position = 0; position < RECORDS; ++position) {
        uint32_t number = 0;
        struct den_index_record record;
        if (den_index_order_position(&reader, &cache, DEN_INDEX_ORDER_ARTIST,
                                     position, &number) != DEN_INDEX_OK)
            ++wrong;
        if (den_index_record(&reader, &cache, number, &record) != DEN_INDEX_OK)
            ++wrong;
        if (record.flags & DEN_INDEX_FLAG_UNSORTED) {
            previous_letter = 26u;
        } else {
            uint32_t letter = index_fixture_artist(number) % 26u;
            if (letter < previous_letter)
                ++wrong;
            previous_letter = letter;
        }
    }
    const uint64_t browse_ns = now_ns() - browse_at;

    printf("index browse: %llu ns for %u positions, %llu hits, %llu misses, "
           "%u permille miss, %llu bytes through the cache, %u out of order\n",
           (unsigned long long)browse_ns, RECORDS,
           (unsigned long long)cache.hits, (unsigned long long)cache.misses,
           den_index_cache_miss_permille(&cache),
           (unsigned long long)cache.bytes, wrong);

    /* ---- the first seek, which is the only time the region is opened ----- */
    const uint64_t before_seek = counters->reads;
    uint64_t position_value = 0;
    const uint64_t seek_at = now_ns();
    const int seek_rc = den_index_seek_anchor(&reader, &cache, 25u, 11u,
                                              &position_value);
    const uint64_t seek_ns = now_ns() - seek_at;
    printf("index first seek: %llu ns, %llu reads, %s, position %llu\n",
           (unsigned long long)seek_ns,
           (unsigned long long)(counters->reads - before_seek),
           den_index_strerror(seek_rc), (unsigned long long)position_value);

    /* What the numbers are being compared against, so the report is readable
     * without the design open: §10.9's 300 ms and §9.9's 250,000 objects. */
    printf("index budget: open is %s of §10.9's 300 ms\n",
           open_ns < 300000000ull ? "inside" : "outside");

    const int failed = wrong != 0 || seek_rc != DEN_INDEX_OK ||
                       counters->bypass_bytes !=
                           DEN_INDEX_HEADER_BYTES + 27u * 8u;

    index_fixture_free(&fixture);
    return failed;
}
