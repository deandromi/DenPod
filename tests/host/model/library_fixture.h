/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The fixture the two library suites share.
 *
 * test_library.c walks the counts, the two plain lists, the reference mapping,
 * the text and the refusals; test_library_lists.c walks §6.2's ladder and the
 * Artist screen's album filter. They were one file until it passed a thousand
 * lines; the cases and their order did not change, and this is the one fixture
 * both open — same index, same cache, same read seam.
 *
 * `struct memory_file` carries a one-shot failure injection for the cursor
 * cases: a read whose range covers `fail_offset` fails on the `fail_after`-th
 * such read (1-based; 0 disables it). It is how a doomed read lands inside a
 * walk instead of only at its beginning.
 */
#ifndef LIBRARY_FIXTURE_H
#define LIBRARY_FIXTURE_H

#include <stddef.h>
#include <stdint.h>

#include "den_index_cache.h"
#include "den_model_library.h"
#include "index_fixture.h"

/* The shared fixture's size: 4,000 tracks, 26 artists, 400 albums. */
#define RECORDS 4000u

struct memory_file
{
    const uint8_t *bytes;
    size_t size;
    uint64_t reads;
    uint64_t fail_offset;
    uint32_t fail_after; /* 1-based matching read to fail; 0 = never */
    uint32_t fail_seen;  /* matching reads seen so far */
};

int memory_read(void *context, uint64_t offset, void *buffer, size_t length);

/* A device that answers nothing: the "missing index" side of the refusal. */
int missing_read(void *context, uint64_t offset, void *buffer, size_t length);

/* One fixture, one open library, shared by the cases that only read. Returns 0
 * when the library is ready, nonzero when the fixture or the open refused. */
int ensure_library(void);

/* The shared fixture's file, caller-owned index and cache, and the open
 * library. The cases read the index header through `library.index` and hand
 * `&index_reader` / `&cache` to refused opens. */
extern struct memory_file file;
extern struct den_index index_reader;
extern struct den_index_cache cache;
extern struct den_model_library library;

void store32(uint8_t *bytes, uint32_t value);

/*
 * A second, smaller index for the edge cases. It has its own cache storage so
 * a page cached from the shared fixture can never answer for this file: the
 * cache's tag is a page number, not a file identity (den_index_cache.h).
 */
int reopen_local(struct den_model_library *local_library,
                 struct memory_file *local_file);
int open_local(struct den_model_library *local_library,
               struct index_fixture *local, struct memory_file *local_file,
               uint32_t records);

#endif /* LIBRARY_FIXTURE_H */
