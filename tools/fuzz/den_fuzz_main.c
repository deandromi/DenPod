/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_fuzz_main.c — a standalone mutational fuzzer for the DenPod harnesses.
 *
 * Stock Apple clang on macOS ships no libclang_rt.fuzzer archive, so
 * `-fsanitize=fuzzer` is not available on every host this tree is built on.
 * This driver is the fallback: it links against the same harnesses (each
 * defines only LLVMFuzzerTestOneInput) and does the two things a fuzzer must
 * do without coverage feedback:
 *
 *   - replay a corpus, so every known-good or known-interesting input is
 *     executed first and a seed's regression is found before any mutation;
 *   - mutate, deterministically, from a xorshift64* stream seeded by --seed,
 *     so a finding is one command line away from being reproduced.
 *
 * It is host test scaffolding only: it uses the heap for its working buffer
 * and corpus, which the shipped code may never do (§12.10).
 *
 * A watchdog bounds every single input. SIGALRM interrupts a decoder that
 * spins, prints the offending input in hex, optionally saves it under
 * --crash-dir, and exits non-zero. A harness that detects the spin itself
 * aborts with a diagnostic; either way the fuzzer never hangs.
 *
 * Usage:
 *
 *     den_fuzz_main --name wav --corpus seeds/wav --iters 10000 --seed 1
 *
 * Exit status is 0 only when every seed replayed and every mutation finished.
 */

#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "den_fuzz_common.h"

/* Seconds one input may run before the watchdog calls it a spin. Generous:
 * a large input under ASan is slow, an infinite loop is not. */
#define FUZZ_WATCHDOG_SECONDS 10u

/* One corpus entry: bytes and length. The empty input is a legal entry. */
typedef struct
{
    uint8_t *bytes;
    size_t   len;
} den_fuzz_blob;

static den_fuzz_blob *g_corpus;
static size_t g_corpus_count;
static size_t g_corpus_cap;
static uint64_t g_rng = 1u;

/* What the watchdog needs to describe the input it interrupted. */
static const uint8_t *volatile g_watch_data;
static volatile size_t g_watch_len;
static const char *volatile g_watch_crash;

/* --- the corpus --------------------------------------------------------- */

static void corpus_push(const uint8_t *bytes, size_t len)
{
    den_fuzz_blob *grown;
    uint8_t *copy = NULL;

    if (g_corpus_count == g_corpus_cap)
    {
        size_t cap = (g_corpus_cap == 0u) ? 16u : g_corpus_cap * 2u;

        grown = (den_fuzz_blob *)realloc(g_corpus, cap * sizeof(*grown));
        if (grown == NULL)
        {
            fprintf(stderr, "den_fuzz: out of memory for the corpus\n");
            exit(2);
        }
        g_corpus = grown;
        g_corpus_cap = cap;
    }
    if (len != 0u)
    {
        copy = (uint8_t *)malloc(len);
        if (copy == NULL)
        {
            fprintf(stderr, "den_fuzz: out of memory for a seed\n");
            exit(2);
        }
        memcpy(copy, bytes, len);
    }
    g_corpus[g_corpus_count].bytes = copy;
    g_corpus[g_corpus_count].len = len;
    g_corpus_count += 1u;
}

/* The seeds that make the driver useful with no --corpus at all: the empty
 * input, one byte, and the four magic words each container begins with, plus
 * a layer III sync pair and the MPEG-4 atom type. */
static void corpus_builtin(void)
{
    static const uint8_t one[1] = { 0x00u };
    static const uint8_t riff[4] = { 'R', 'I', 'F', 'F' };
    static const uint8_t flac[4] = { 'f', 'L', 'a', 'C' };
    static const uint8_t form[4] = { 'F', 'O', 'R', 'M' };
    static const uint8_t mp3[2] = { 0xFFu, 0xFBu };
    static const uint8_t ftyp[4] = { 'f', 't', 'y', 'p' };

    corpus_push(NULL, 0u);
    corpus_push(one, sizeof one);
    corpus_push(riff, sizeof riff);
    corpus_push(flac, sizeof flac);
    corpus_push(form, sizeof form);
    corpus_push(mp3, sizeof mp3);
    corpus_push(ftyp, sizeof ftyp);
}

static void corpus_file(const char *path)
{
    FILE *file = fopen(path, "rb");
    long length;
    uint8_t *bytes;
    size_t got;

    if (file == NULL)
    {
        fprintf(stderr, "den_fuzz: cannot open %s\n", path);
        exit(2);
    }
    if ((fseek(file, 0, SEEK_END) != 0) || ((length = ftell(file)) < 0) ||
        (fseek(file, 0, SEEK_SET) != 0))
    {
        fprintf(stderr, "den_fuzz: cannot size %s\n", path);
        fclose(file);
        exit(2);
    }
    bytes = (uint8_t *)malloc((size_t)length + 1u);
    if (bytes == NULL)
    {
        fprintf(stderr, "den_fuzz: out of memory reading %s\n", path);
        fclose(file);
        exit(2);
    }
    got = fread(bytes, 1u, (size_t)length, file);
    fclose(file);
    if (got != (size_t)length)
    {
        fprintf(stderr, "den_fuzz: short read on %s\n", path);
        free(bytes);
        exit(2);
    }
    corpus_push(bytes, got);
    free(bytes);
}

/* Every regular, non-hidden file in the directory, in readdir order (which
 * the caller's filesystem decides, so the corpus count is the only thing the
 * summary promises about it). */
static void corpus_dir(const char *dir)
{
    DIR *handle = opendir(dir);
    struct dirent *entry;

    if (handle == NULL)
    {
        fprintf(stderr, "den_fuzz: cannot open corpus directory %s\n", dir);
        exit(2);
    }
    while ((entry = readdir(handle)) != NULL)
    {
        char path[4096];
        struct stat info;

        if (entry->d_name[0] == '.')
        {
            continue;
        }
        if (snprintf(path, sizeof path, "%s/%s", dir, entry->d_name) >=
            (int)sizeof path)
        {
            fprintf(stderr, "den_fuzz: corpus path too long under %s\n", dir);
            exit(2);
        }
        if ((stat(path, &info) != 0) || !S_ISREG(info.st_mode))
        {
            continue;
        }
        corpus_file(path);
    }
    closedir(handle);
}

/* --- the watchdog ------------------------------------------------------- */

/* Runs in signal context: only write(), open(), close() and _exit(), all of
 * which POSIX keeps async-signal-safe, plus a hand-rolled hex dump. */
static void watchdog(int sig)
{
    static const char head[] =
        "den_fuzz: watchdog timeout; offending input (hex):\n";
    static const char digits[] = "0123456789abcdef";
    char line[3u * 16u + 1u];
    size_t i;
    size_t n = 0u;

    (void)sig;
    (void)write(2, head, sizeof head - 1u);
    for (i = 0u; i < g_watch_len; i++)
    {
        line[n++] = digits[(g_watch_data[i] >> 4) & 0x0Fu];
        line[n++] = digits[g_watch_data[i] & 0x0Fu];
        if (((i + 1u) % 16u) == 0u || (i + 1u) == g_watch_len)
        {
            line[n++] = '\n';
            (void)write(2, line, n);
            n = 0u;
        }
        else
        {
            line[n++] = ' ';
        }
    }
    if (g_watch_crash != NULL)
    {
        int fd = open(g_watch_crash, O_WRONLY | O_CREAT | O_TRUNC, 0644);

        if (fd >= 0)
        {
            (void)write(fd, (const void *)g_watch_data, g_watch_len);
            (void)close(fd);
        }
    }
    _exit(134);
}

static void watchdog_arm(void)
{
    struct sigaction action;

    memset(&action, 0, sizeof action);
    action.sa_handler = watchdog;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGALRM, &action, NULL) != 0)
    {
        fprintf(stderr, "den_fuzz: cannot install the watchdog\n");
        exit(2);
    }
}

static void run_one(const uint8_t *data, size_t len)
{
    g_watch_data = data;
    g_watch_len = len;
    alarm(FUZZ_WATCHDOG_SECONDS);
    (void)LLVMFuzzerTestOneInput(data, len);
    alarm(0u);
}

/* --- the mutation engine ------------------------------------------------ */

static uint64_t rng_next(void)
{
    uint64_t x = g_rng;

    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    g_rng = x;
    return x * 2685821657736338717ULL;
}

static size_t rng_below(size_t bound)
{
    return (bound == 0u) ? 0u : (size_t)(rng_next() % (uint64_t)bound);
}

static void mutate_bit(uint8_t *buf, size_t *len)
{
    size_t pos;

    if (*len == 0u)
    {
        return;
    }
    pos = rng_below(*len);
    buf[pos] ^= (uint8_t)(1u << rng_below(8u));
}

static void mutate_byte(uint8_t *buf, size_t *len)
{
    if (*len == 0u)
    {
        return;
    }
    buf[rng_below(*len)] ^= 0xFFu;
}

static void mutate_interesting(uint8_t *buf, size_t *len)
{
    static const uint64_t values[] = {
        0u, 1u, 0xFFFFFFFFFFFFFFFFULL, 0x7Fu, 0x80u, 0xFFu,
        0x7FFFFFFFULL, 0xFFFFFFFFULL
    };
    static const size_t widths[] = { 1u, 2u, 4u };
    uint64_t value = values[rng_below(sizeof values / sizeof values[0])];
    size_t width = widths[rng_below(sizeof widths / sizeof widths[0])];
    size_t pos;
    size_t i;

    if (*len < width)
    {
        return;
    }
    pos = rng_below(*len - width + 1u);
    for (i = 0u; i < width; i++)
    {
        buf[pos + i] = (uint8_t)(value >> (8u * i));
    }
}

static void mutate_arith(uint8_t *buf, size_t *len)
{
    size_t pos;
    size_t delta;

    if (*len == 0u)
    {
        return;
    }
    pos = rng_below(*len);
    delta = 1u + rng_below(35u);
    if ((rng_next() & 1u) != 0u)
    {
        buf[pos] = (uint8_t)(buf[pos] + delta);
    }
    else
    {
        buf[pos] = (uint8_t)(buf[pos] - delta);
    }
}

static void mutate_overwrite(uint8_t *buf, size_t *len)
{
    size_t pos;
    size_t n;
    size_t i;

    if (*len == 0u)
    {
        return;
    }
    pos = rng_below(*len);
    n = 1u + rng_below(*len - pos);
    if (n > 64u)
    {
        n = 64u;
    }
    for (i = 0u; i < n; i++)
    {
        buf[pos + i] = (uint8_t)rng_next();
    }
}

static void mutate_insert(uint8_t *buf, size_t *len, size_t max_len)
{
    uint8_t block[64];
    size_t room = max_len - *len;
    size_t pos;
    size_t n;
    size_t i;

    if (room == 0u)
    {
        return;
    }
    n = 1u + rng_below(64u);
    if (n > room)
    {
        n = room;
    }
    if (*len == 0u)
    {
        pos = 0u;
        for (i = 0u; i < n; i++)
        {
            block[i] = (uint8_t)rng_next();
        }
    }
    else
    {
        pos = rng_below(*len);
        if (n > (*len - pos))
        {
            n = *len - pos;
        }
        for (i = 0u; i < n; i++)
        {
            block[i] = buf[pos + i];
        }
    }
    memmove(buf + pos + n, buf + pos, *len - pos);
    memcpy(buf + pos, block, n);
    *len += n;
}

static void mutate_delete(uint8_t *buf, size_t *len)
{
    size_t pos;
    size_t n;

    if (*len == 0u)
    {
        return;
    }
    pos = rng_below(*len);
    n = 1u + rng_below(*len - pos);
    if (n > 64u)
    {
        n = 64u;
    }
    memmove(buf + pos, buf + pos + n, *len - pos - n);
    *len -= n;
}

static void mutate_truncate(uint8_t *buf, size_t *len)
{
    (void)buf;
    if (*len == 0u)
    {
        return;
    }
    *len = rng_below(*len);
}

static void mutate_crossover(uint8_t *buf, size_t *len, size_t max_len)
{
    const den_fuzz_blob *other;
    size_t cut;
    size_t other_cut;
    size_t tail;
    size_t i;

    if (g_corpus_count == 0u)
    {
        return;
    }
    other = &g_corpus[rng_below(g_corpus_count)];
    cut = rng_below(*len + 1u);
    other_cut = rng_below(other->len + 1u);
    tail = other->len - other_cut;
    if ((cut + tail) > max_len)
    {
        tail = max_len - cut;
    }
    for (i = 0u; i < tail; i++)
    {
        buf[cut + i] = other->bytes[other_cut + i];
    }
    *len = cut + tail;
}

static void mutate_once(uint8_t *buf, size_t *len, size_t max_len)
{
    switch (rng_below(9u))
    {
    case 0u: mutate_bit(buf, len); break;
    case 1u: mutate_byte(buf, len); break;
    case 2u: mutate_interesting(buf, len); break;
    case 3u: mutate_arith(buf, len); break;
    case 4u: mutate_overwrite(buf, len); break;
    case 5u: mutate_insert(buf, len, max_len); break;
    case 6u: mutate_delete(buf, len); break;
    case 7u: mutate_truncate(buf, len); break;
    default: mutate_crossover(buf, len, max_len); break;
    }
}

/* --- the command line --------------------------------------------------- */

static void usage(const char *program)
{
    fprintf(stderr,
            "usage: %s [--name label] [--corpus dir] [--iters n] "
            "[--seed s] [--max-len bytes] [--crash-dir dir]\n", program);
}

int main(int argc, char **argv)
{
    const char *label = "fuzz";
    const char *corpus = NULL;
    const char *crash_dir = NULL;
    size_t iters = 1000u;
    size_t max_len = 65536u;
    uint64_t seed = 1u;
    uint8_t *work;
    char crash_path[4096];
    int i;

    for (i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--name") == 0 && (i + 1) < argc)
        {
            label = argv[++i];
        }
        else if (strcmp(argv[i], "--corpus") == 0 && (i + 1) < argc)
        {
            corpus = argv[++i];
        }
        else if (strcmp(argv[i], "--iters") == 0 && (i + 1) < argc)
        {
            iters = (size_t)strtoull(argv[++i], NULL, 10);
        }
        else if (strcmp(argv[i], "--seed") == 0 && (i + 1) < argc)
        {
            seed = strtoull(argv[++i], NULL, 10);
        }
        else if (strcmp(argv[i], "--max-len") == 0 && (i + 1) < argc)
        {
            max_len = (size_t)strtoull(argv[++i], NULL, 10);
        }
        else if (strcmp(argv[i], "--crash-dir") == 0 && (i + 1) < argc)
        {
            crash_dir = argv[++i];
        }
        else
        {
            usage(argv[0]);
            return 2;
        }
    }
    if (max_len == 0u)
    {
        fprintf(stderr, "den_fuzz: --max-len must be at least one byte\n");
        return 2;
    }

    g_rng = (seed == 0u) ? 1u : seed;
    corpus_builtin();
    if (corpus != NULL)
    {
        corpus_dir(corpus);
    }
    if (crash_dir != NULL)
    {
        (void)mkdir(crash_dir, 0755);
        if (snprintf(crash_path, sizeof crash_path, "%s/timeout.bin",
                     crash_dir) >= (int)sizeof crash_path)
        {
            fprintf(stderr, "den_fuzz: crash path too long\n");
            return 2;
        }
        g_watch_crash = crash_path;
    }

    work = (uint8_t *)malloc(max_len);
    if (work == NULL)
    {
        fprintf(stderr, "den_fuzz: out of memory for the working buffer\n");
        return 2;
    }
    watchdog_arm();

    /* Every seed is executed unchanged first: a corpus entry that regresses
     * is a finding before any mutation is invented. */
    for (i = 0; i < (int)g_corpus_count; i++)
    {
        run_one(g_corpus[i].bytes, g_corpus[i].len);
    }

    for (i = 0; i < (int)iters; i++)
    {
        const den_fuzz_blob *base = &g_corpus[rng_below(g_corpus_count)];
        size_t len = (base->len > max_len) ? max_len : base->len;
        unsigned stacked;

        if (len != 0u)
        {
            memcpy(work, base->bytes, len);
        }
        for (stacked = 1u + (unsigned)rng_below(4u); stacked > 0u; stacked--)
        {
            mutate_once(work, &len, max_len);
        }
        run_one(work, len);
    }

    printf("%s: corpus=%lu iters=%lu seed=%llu ok\n",
           label, (unsigned long)g_corpus_count, (unsigned long)iters,
           (unsigned long long)seed);
    free(work);
    return 0;
}
