/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * A fixture index, built by the test rather than by the companion.
 *
 * The real writer belongs to the companion lane; this file exists so the reader
 * can be tested against a file with a known answer for every field, and so the
 * 250,000-object measurement of §10.9 can be run before the companion exists.
 * It writes the format of den_index.h and nothing else — no reader logic is
 * shared, so a bug in the reader cannot hide behind the same code on the
 * writing side.
 */
#ifndef INDEX_FIXTURE_H
#define INDEX_FIXTURE_H

#include <stddef.h>
#include <stdint.h>

struct index_fixture {
    uint8_t *bytes;
    size_t size;
    /* What the fixture claims, so a test can check a decode against it. */
    uint32_t records;
    uint32_t unsorted;   /* of which this many carry DEN_INDEX_FLAG_UNSORTED */
    uint32_t seekable;   /* and this many carry a seek table */
};

/*
 * Build `records` tracks: artist names cycling A-Z, ten tracks per album, the
 * last `unsorted` records marked as the Unsorted bucket, and a seek table for
 * every `seek_stride`-th record (0 disables them).
 *
 * Returns 0 and fills `fixture`, or non-zero when it cannot allocate.
 */
int index_fixture_build(struct index_fixture *fixture, uint32_t records,
                        uint32_t unsorted, uint32_t seek_stride);

void index_fixture_free(struct index_fixture *fixture);

/* The expected values of record `i`, in the same order the fixture wrote them. */
uint32_t index_fixture_hash_low(uint32_t i);
uint32_t index_fixture_track(uint32_t i);
uint16_t index_fixture_year(uint32_t i);
uint8_t index_fixture_format(uint32_t i);
uint32_t index_fixture_album(uint32_t i);
uint32_t index_fixture_artist(uint32_t i);
unsigned char index_fixture_letter(uint32_t i);

/* The path the fixture wrote for record `i`, for the text-table case. */
void index_fixture_path(uint32_t i, char *buffer, size_t capacity);

#endif
