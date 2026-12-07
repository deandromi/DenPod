#ifndef DEN_FUZZ_COMMON_H
#define DEN_FUZZ_COMMON_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_fuzz_common.h — what every DenPod fuzz harness shares.
 *
 * A harness is one translation unit that defines exactly one function:
 *
 *     int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
 *
 * It has no main(), so the same file links against two drivers:
 *
 *   - libFuzzer, with `clang -fsanitize=fuzzer` (where the runtime provides
 *     main and the coverage feedback), and
 *   - den_fuzz_main.c, this repository's standalone mutational driver, for
 *     hosts whose clang ships no libclang_rt.fuzzer archive (stock Apple
 *     clang on macOS is one).
 *
 * So the only thing a harness may assume is the signature above. Everything
 * here is `static inline` or a macro: a header-only helper that each harness
 * compiles into its own unit, with no linker name of its own.
 *
 * The helpers are deliberately small:
 *
 *   den_fuzz_chunk   the six-way chunk selector the streaming protocol uses,
 *                    so one input exercises byte-at-a-time feeding, whole-file
 *                    feeding and four sizes in between;
 *   den_fuzz_window  the same with the "high bit means offer everything left"
 *                    mode, and never larger than what remains;
 *   den_fuzz_le32    a little-endian 32-bit read for fuzz-derived seek targets;
 *   DEN_FUZZ_MAX_ITERS / den_fuzz_spin
 *                    the iteration ceiling. A decoder that neither finishes,
 *                    refuses nor consumes is a bug, and a harness that only
 *                    *waits* would hang the fuzzer instead of reporting it.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* The one entry point a harness defines. Declared here so the standalone
 * driver and every harness agree on it without a second header. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

/* The iteration ceiling for one input: a generous multiple of its size plus
 * a flat allowance. A well-behaved stream needs at most one feed per byte it
 * consumes plus one per unit; anything above this is not progress. */
#define DEN_FUZZ_MAX_ITERS(size) (((size) * 4u) + 1024u)

/* The largest input the decoders' uint32_t window lengths can describe. */
static inline int den_fuzz_input_fits(size_t size)
{
    return size <= (size_t)0xFFFFFFFFu;
}

/* The chunk selector: the first byte picks one of 1, 7, 64, 512, 4096 bytes
 * or "everything that remains". A zero answer is promoted to one so a caller
 * never feeds an empty window by accident. */
static inline size_t den_fuzz_chunk(uint8_t selector, size_t size)
{
    size_t pick;

    switch (selector % 6u)
    {
    case 0u: pick = 1u; break;
    case 1u: pick = 7u; break;
    case 2u: pick = 64u; break;
    case 3u: pick = 512u; break;
    case 4u: pick = 4096u; break;
    default: pick = size; break;
    }
    if (pick == 0u)
    {
        pick = 1u;
    }
    return pick;
}

/* The chunk for one feed: when the selector's high bit is set the window is
 * always everything remaining (the "grow immediately" mode), otherwise it is
 * den_fuzz_chunk's pick, never larger than what remains. */
static inline size_t den_fuzz_window(uint8_t selector, size_t remaining)
{
    size_t chunk;

    if (remaining == 0u)
    {
        return 0u;
    }
    if ((selector & 0x80u) != 0u)
    {
        return remaining;
    }
    chunk = den_fuzz_chunk(selector, remaining);
    return (chunk > remaining) ? remaining : chunk;
}

/* Little-endian 32-bit read; the caller guarantees four bytes. */
static inline uint32_t den_fuzz_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* A harness invariant broke: say which one, then stop the process so the
 * fuzzer keeps the input as a crash. `where` is the harness's own name. */
static inline void den_fuzz_violation(const char *where, const char *what)
{
    fprintf(stderr, "den_fuzz: %s: %s\n", where, what);
    fflush(stderr);
    abort();
}

/* The iteration ceiling was reached without the stream finishing, being
 * refused, or making progress: that is a spin, and it must not hang. */
static inline void den_fuzz_spin(const char *where, size_t iterations)
{
    fprintf(stderr,
            "den_fuzz: %s: no termination after %lu iterations\n",
            where, (unsigned long)iterations);
    fflush(stderr);
    abort();
}

#endif /* DEN_FUZZ_COMMON_H */
