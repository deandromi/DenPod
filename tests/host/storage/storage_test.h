/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The storage lane's harness, lane-local on purpose.
 *
 * `tests/host/den_test.h` is a shared file and was being rewritten by another
 * lane while this branch was open; depending on it would have meant carrying a
 * file this lane does not own, and reworking three suites when its shape
 * changed. So this header stands alone — one file, one vocabulary, nothing
 * outside this directory — and if the shared harness settles into a form the
 * lane can use, this file is sixty lines and deletes itself.
 *
 * What it adds over a bare assert is the two things these suites need:
 *  - a case name, because "line 41 failed" in a suite of seventeen says nothing
 *    about which promise broke;
 *  - a 64-bit comparison that prints both values, because §9.8's failures differ
 *    in the top half of a number and a truncated message hides exactly that.
 */
#ifndef STORAGE_TEST_H
#define STORAGE_TEST_H

#include <stdint.h>
#include <stdio.h>

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__,           \
                    #condition);                                               \
            return 1;                                                          \
        }                                                                      \
    } while (0)

#define CHECK_U64(actual, expected)                                            \
    do {                                                                       \
        unsigned long long storage_actual_ = (unsigned long long)(actual);     \
        unsigned long long storage_expected_ = (unsigned long long)(expected); \
        if (storage_actual_ != storage_expected_) {                            \
            fprintf(stderr, "  FAIL %s:%d: %s: 0x%llx expected 0x%llx\n",      \
                    __FILE__, __LINE__, #actual, storage_actual_,              \
                    storage_expected_);                                        \
            return 1;                                                          \
        }                                                                      \
    } while (0)

#define CHECK_STR(actual, expected)                                            \
    do {                                                                       \
        const char *storage_a_ = (actual);                                     \
        const char *storage_e_ = (expected);                                   \
        while (*storage_a_ != '\0' && *storage_a_ == *storage_e_) {            \
            ++storage_a_;                                                      \
            ++storage_e_;                                                      \
        }                                                                      \
        if (*storage_a_ != *storage_e_) {                                      \
            fprintf(stderr, "  FAIL %s:%d: %s is \"%s\"\n", __FILE__,          \
                    __LINE__, #actual, (const char *)(actual));                \
            return 1;                                                          \
        }                                                                      \
    } while (0)

struct storage_case {
    const char *name;
    int (*run)(void);
};

static inline int storage_run(const char *suite,
                              const struct storage_case *cases, int count)
{
    int failed = 0;
    int index;

    for (index = 0; index < count; ++index) {
        if (cases[index].run() != 0) {
            fprintf(stderr, "%s: case \"%s\" failed\n", suite, cases[index].name);
            ++failed;
        }
    }
    if (failed != 0) {
        fprintf(stderr, "%s: %d of %d cases failed\n", suite, failed, count);
        return 1;
    }
    printf("%s: %d cases ok\n", suite, count);
    return 0;
}

#endif
