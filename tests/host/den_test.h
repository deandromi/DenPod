/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The host suite's only framework: a check that names the line it failed on,
 * and a runner that names the case. There is no allocation, no registration and
 * no output on success beyond one line per case, because §14.2 asks for an
 * answer rather than a report.
 */
#ifndef DEN_TEST_H
#define DEN_TEST_H

#include <stdio.h>

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__,          \
                    #condition);                                               \
            return 1;                                                          \
        }                                                                      \
    } while (0)

#define CHECK_EQ(actual, expected)                                             \
    do {                                                                       \
        unsigned long long den_test_a_ = (unsigned long long)(actual);         \
        unsigned long long den_test_e_ = (unsigned long long)(expected);       \
        if (den_test_a_ != den_test_e_) {                                      \
            fprintf(stderr,                                                    \
                    "  FAIL %s:%d: %s == %s (0x%llx != 0x%llx)\n", __FILE__,   \
                    __LINE__, #actual, #expected, den_test_a_, den_test_e_);   \
            return 1;                                                          \
        }                                                                      \
    } while (0)

#define CHECK_STR(actual, expected)                                            \
    do {                                                                       \
        if (!den_test_same_string((actual), (expected))) {                     \
            fprintf(stderr, "  FAIL %s:%d: %s == \"%s\"\n", __FILE__,          \
                    __LINE__, #actual, (const char *)(expected));              \
            return 1;                                                          \
        }                                                                      \
    } while (0)

struct den_test_case {
    const char *name;
    int (*run)(void);
};

static int den_test_same_string(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static int den_test_run(const char *suite, const struct den_test_case *cases,
                        int count)
{
    int failed = 0;
    int i;

    for (i = 0; i < count; ++i) {
        int result = cases[i].run();
        if (result != 0) {
            fprintf(stderr, "%s: %s failed\n", suite, cases[i].name);
            ++failed;
        }
    }
    if (failed != 0) {
        fprintf(stderr, "%s: %d of %d failed\n", suite, failed, count);
        return 1;
    }
    printf("%s: %d cases ok\n", suite, count);
    return 0;
}

#endif
