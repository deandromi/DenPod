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
 * Every fatal signal saves the current input too: SIGABRT (a sanitizer
 * report, or a harness abort) always, and SIGSEGV, SIGBUS, SIGILL and SIGFPE
 * in a sanitizer-less build, each writing the input to
 * <crash-dir>/<signal>.bin before the previous disposition runs, so a
 * violation always leaves its bytes behind. Under ASan only SIGABRT is
 * hooked -- ASan owns the other signals, and with abort_on_error every
 * violation funnels into abort() after its report -- so its diagnostics are
 * never suppressed. Without --crash-dir nothing changes.
 *
 * Usage:
 *
 *     den_fuzz_main --name wav --corpus seeds/wav --iters 10000 --seed 1
 *
 * A libFuzzer-style dictionary (--dict) adds two mutations that write a
 * format's own tokens -- magic words, atom names, sync pairs -- instead of
 * random bytes, so a mutation lands inside a structure instead of erasing it.
 *
 * Exit status is 0 only when every seed replayed and every mutation finished.
 */

#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <errno.h>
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

/* The dictionary's bounds: the driver's, not the file's. */
#define FUZZ_DICT_TOKENS 256u
#define FUZZ_DICT_TOKEN_MAX 64u
#define FUZZ_DICT_LINE 1024u

/* One dictionary token. */
typedef struct
{
    uint8_t bytes[FUZZ_DICT_TOKEN_MAX];
    size_t  len;
} den_fuzz_token;

static den_fuzz_blob *g_corpus;
static size_t g_corpus_count;
static size_t g_corpus_cap;
static den_fuzz_token g_dict[FUZZ_DICT_TOKENS];
static size_t g_dict_count;
static uint64_t g_rng = 1u;

/* What the watchdog needs to describe the input it interrupted. */
static const uint8_t *volatile g_watch_data;
static volatile size_t g_watch_len;
static const char *volatile g_watch_crash;

/* --- crash evidence ------------------------------------------------------ */

/* The fatal signals that mean the current input violated the harness. The
 * handler saves the input, then restores the disposition that was in place
 * when the driver started and re-raises, so the exit status stays the
 * signal's. Only async-signal-safe calls appear in the handler.
 *
 * Under AddressSanitizer only SIGABRT is hooked: ASan owns SIGSEGV and
 * friends, and with abort_on_error (below, and in run_fuzz.py's environment)
 * every violation -- instrumented report or raw bad access -- ends in abort()
 * after ASan has printed its report, so SIGABRT is the one signal that
 * arrives everywhere. Hooking SIGSEGV under ASan would replace its handler
 * and suppress the report. A sanitizer-less build hooks all five, because
 * there is no sanitizer to own them. */
#if defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define FUZZ_UNDER_ASAN 1
#  endif
#endif
#if defined(__SANITIZE_ADDRESS__)
#  define FUZZ_UNDER_ASAN 1
#endif

#define FUZZ_CRASH_SIGNALS 5u
static const int g_crash_signals[FUZZ_CRASH_SIGNALS] = {
    SIGABRT, SIGSEGV, SIGBUS, SIGILL, SIGFPE
};
static const char *const g_crash_names[FUZZ_CRASH_SIGNALS] = {
    "sigabrt", "sigsegv", "sigbus", "sigill", "sigfpe"
};
static char g_crash_paths[FUZZ_CRASH_SIGNALS][4096];
static struct sigaction g_crash_previous[FUZZ_CRASH_SIGNALS];
static volatile sig_atomic_t g_in_crash_handler;

/* How many of the five are hooked in this build. */
static size_t crash_signal_count(void)
{
#ifdef FUZZ_UNDER_ASAN
    return 1u; /* SIGABRT only: ASan owns the rest */
#else
    return FUZZ_CRASH_SIGNALS;
#endif
}

/* Sanitizer defaults, so a direct run (no ASAN_OPTIONS in the environment)
 * still aborts on a violation and lets the handler above save the input.
 * The environment overrides these, as it overrides any default. */
const char *__asan_default_options(void)
{
    return "abort_on_error=1";
}

const char *__ubsan_default_options(void)
{
    return "halt_on_error=1:abort_on_error=1";
}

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

/* --- the dictionary ----------------------------------------------------- */

static int hex_digit(int c)
{
    if (c >= '0' && c <= '9')
    {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f')
    {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F')
    {
        return c - 'A' + 10;
    }
    return -1;
}

/*
 * One libFuzzer dictionary line: a quoted token with \\, \", \xNN, \n, \t
 * and \r escapes. Everything else -- a blank line, a comment, a line that is
 * not a quoted string -- is ignored, and a token longer than the driver's
 * bound is truncated rather than refused, so a dictionary is bounded by
 * construction instead of by its author's care.
 */
static void dict_line(const char *line)
{
    const char *at = line;
    uint8_t token[FUZZ_DICT_TOKEN_MAX];
    size_t len = 0u;

    while (*at == ' ' || *at == '\t' || *at == '\r' || *at == '\n')
    {
        ++at;
    }
    if (*at != '"')
    {
        return;
    }
    ++at;
    while (*at != '\0' && *at != '"')
    {
        uint8_t byte;

        if (*at != '\\')
        {
            byte = (uint8_t)*at;
            ++at;
        }
        else
        {
            ++at;
            if (*at == 'x' || *at == 'X')
            {
                int high;
                int low;

                if (at[1] == '\0' || at[2] == '\0')
                {
                    return;
                }
                high = hex_digit(at[1]);
                low = hex_digit(at[2]);
                if (high < 0 || low < 0)
                {
                    return;
                }
                byte = (uint8_t)((high << 4) | low);
                at += 3;
            }
            else if (*at == 'n')
            {
                byte = (uint8_t)'\n';
                ++at;
            }
            else if (*at == 't')
            {
                byte = (uint8_t)'\t';
                ++at;
            }
            else if (*at == 'r')
            {
                byte = (uint8_t)'\r';
                ++at;
            }
            else if (*at == '\0')
            {
                return;
            }
            else
            {
                byte = (uint8_t)*at;
                ++at;
            }
        }
        if (len < FUZZ_DICT_TOKEN_MAX)
        {
            token[len++] = byte;
        }
    }
    if (len == 0u || g_dict_count >= FUZZ_DICT_TOKENS)
    {
        return;
    }
    memcpy(g_dict[g_dict_count].bytes, token, len);
    g_dict[g_dict_count].len = len;
    g_dict_count += 1u;
}

static void dict_load(const char *path)
{
    FILE *file = fopen(path, "r");
    char line[FUZZ_DICT_LINE];

    if (file == NULL)
    {
        fprintf(stderr, "den_fuzz: cannot open dictionary %s\n", path);
        exit(2);
    }
    while (fgets(line, sizeof line, file) != NULL)
    {
        dict_line(line);
    }
    fclose(file);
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

/* Save the input the violation happened on, then hand the signal back to
 * whatever disposition was here before the driver installed itself. */
static void crash_handler(int sig)
{
    size_t i;
    size_t count = crash_signal_count();
    int fd;

    for (i = 0u; i < count; i++)
    {
        if (g_crash_signals[i] == sig)
        {
            break;
        }
    }
    if (i < count && g_crash_paths[i][0] != '\0'
        && g_in_crash_handler == 0)
    {
        g_in_crash_handler = 1;
        fd = open(g_crash_paths[i], O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0)
        {
            (void)write(fd, (const void *)g_watch_data, g_watch_len);
            (void)close(fd);
        }
    }
    if (i < count)
    {
        (void)sigaction(sig, &g_crash_previous[i], NULL);
    }
    else
    {
        (void)signal(sig, SIG_DFL);
    }
    /* A handler runs with its own signal blocked, so raise() would only
     * queue sig as pending and the _exit() below would run first, never
     * delivering the signal to the restored disposition. Unblock sig so
     * the re-raise takes effect immediately. */
    {
        sigset_t unblocked;

        sigemptyset(&unblocked);
        sigaddset(&unblocked, sig);
        (void)sigprocmask(SIG_UNBLOCK, &unblocked, NULL);
    }
    (void)raise(sig);
    _exit(128 + sig); /* only reached if the restored disposition returned */
}

static void crash_handlers_arm(const char *crash_dir)
{
    size_t i;
    size_t count = crash_signal_count();
    struct sigaction action;

    memset(&action, 0, sizeof action);
    action.sa_handler = crash_handler;
    sigemptyset(&action.sa_mask);
    for (i = 0u; i < count; i++)
    {
        if (snprintf(g_crash_paths[i], sizeof g_crash_paths[i], "%s/%s.bin",
                     crash_dir, g_crash_names[i]) >= (int)sizeof g_crash_paths[i])
        {
            fprintf(stderr, "den_fuzz: crash path too long\n");
            exit(2);
        }
        if (sigaction(g_crash_signals[i], &action, &g_crash_previous[i]) != 0)
        {
            fprintf(stderr, "den_fuzz: cannot install the crash handler\n");
            exit(2);
        }
    }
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

/* Write one dictionary token over the bytes from a random position. */
static void mutate_dict_overwrite(uint8_t *buf, size_t *len)
{
    const den_fuzz_token *token;
    size_t pos;
    size_t n;

    if (*len == 0u || g_dict_count == 0u)
    {
        return;
    }
    token = &g_dict[rng_below(g_dict_count)];
    pos = rng_below(*len);
    n = token->len;
    if (n > *len - pos)
    {
        n = *len - pos;
    }
    memcpy(buf + pos, token->bytes, n);
}

/* Splice one dictionary token in at a random position. */
static void mutate_dict_insert(uint8_t *buf, size_t *len, size_t max_len)
{
    const den_fuzz_token *token;
    size_t room = max_len - *len;
    size_t pos;
    size_t n;

    if (room == 0u || g_dict_count == 0u)
    {
        return;
    }
    token = &g_dict[rng_below(g_dict_count)];
    n = token->len;
    if (n > room)
    {
        n = room;
    }
    pos = (*len == 0u) ? 0u : rng_below(*len + 1u);
    memmove(buf + pos + n, buf + pos, *len - pos);
    memcpy(buf + pos, token->bytes, n);
    *len += n;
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
    size_t choices = (g_dict_count == 0u) ? 9u : 11u;

    switch (rng_below(choices))
    {
    case 0u: mutate_bit(buf, len); break;
    case 1u: mutate_byte(buf, len); break;
    case 2u: mutate_interesting(buf, len); break;
    case 3u: mutate_arith(buf, len); break;
    case 4u: mutate_overwrite(buf, len); break;
    case 5u: mutate_insert(buf, len, max_len); break;
    case 6u: mutate_delete(buf, len); break;
    case 7u: mutate_truncate(buf, len); break;
    case 8u: mutate_crossover(buf, len, max_len); break;
    case 9u: mutate_dict_overwrite(buf, len); break;
    default: mutate_dict_insert(buf, len, max_len); break;
    }
}

/* --- the command line --------------------------------------------------- */

static int parse_size(const char *text, size_t *out)
{
    char *end = NULL;
    unsigned long long value;

    if ((text == NULL) || (out == NULL)
        || (text[0] < '0') || (text[0] > '9'))
    {
        return 0;
    }
    errno = 0;
    value = strtoull(text, &end, 10);
    if ((errno != 0) || (end == text) || (*end != '\0')
        || (value > (unsigned long long)SIZE_MAX))
    {
        return 0;
    }
    *out = (size_t)value;
    return 1;
}

static void usage(const char *program)
{
    fprintf(stderr,
            "usage: %s [--name label] [--corpus dir] [--dict file] "
            "[--iters n] [--seed s] [--max-len bytes] [--crash-dir dir]\n",
            program);
}

int main(int argc, char **argv)
{
    const char *label = "fuzz";
    const char *corpus = NULL;
    const char *dictionary = NULL;
    const char *crash_dir = NULL;
    size_t iters = 1000u;
    size_t max_len = 65536u;
    uint64_t seed = 1u;
    uint8_t *work;
    char crash_path[4096];
    size_t iteration;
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
        else if (strcmp(argv[i], "--dict") == 0 && (i + 1) < argc)
        {
            dictionary = argv[++i];
        }
        else if (strcmp(argv[i], "--iters") == 0 && (i + 1) < argc)
        {
            if (parse_size(argv[++i], &iters) == 0)
            {
                fprintf(stderr, "den_fuzz: --iters needs a non-negative size\n");
                return 2;
            }
        }
        else if (strcmp(argv[i], "--seed") == 0 && (i + 1) < argc)
        {
            seed = strtoull(argv[++i], NULL, 10);
        }
        else if (strcmp(argv[i], "--max-len") == 0 && (i + 1) < argc)
        {
            if (parse_size(argv[++i], &max_len) == 0)
            {
                fprintf(stderr, "den_fuzz: --max-len needs a non-negative size\n");
                return 2;
            }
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
    if (dictionary != NULL)
    {
        dict_load(dictionary);
    }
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
        crash_handlers_arm(crash_dir);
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

    for (iteration = 0u; iteration < iters; iteration++)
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

    printf("%s: corpus=%lu iters=%lu seed=%llu dict=%lu ok\n",
           label, (unsigned long)g_corpus_count, (unsigned long)iters,
           (unsigned long long)seed, (unsigned long)g_dict_count);
    free(work);
    return 0;
}
