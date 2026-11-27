/* den_check.h — the four macros a suite needs, and a count that can fail a build.
 *
 * §14.12 says a test that passes because its assertion was weakened is not
 * evidence. The guard against that is not this file; it is that every suite
 * below states what it expects in the same sentence as the promise it belongs
 * to (§14.2). This file only makes a failure loud and the exit code honest.
 */
#ifndef DEN_CHECK_H
#define DEN_CHECK_H

#include <stdio.h>

static int s_checks;
static int s_failures;

#define DEN_CHECK(cond)                                                        \
    do                                                                         \
    {                                                                          \
        s_checks++;                                                            \
        if (!(cond))                                                           \
        {                                                                      \
            s_failures++;                                                      \
            fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);    \
        }                                                                      \
    } while (0)

#define DEN_CHECK_EQ(actual, expected)                                         \
    do                                                                         \
    {                                                                          \
        const long long a_ = (long long)(actual);                              \
        const long long b_ = (long long)(expected);                            \
        s_checks++;                                                            \
        if (a_ != b_)                                                          \
        {                                                                      \
            s_failures++;                                                      \
            fprintf(stderr, "FAIL %s:%d  %s == %s  (%lld != %lld)\n", __FILE__, \
                    __LINE__, #actual, #expected, a_, b_);                     \
        }                                                                      \
    } while (0)

#define DEN_CHECK_STR(actual, expected)                                        \
    do                                                                         \
    {                                                                          \
        const char *a_ = (actual);                                             \
        const char *b_ = (expected);                                           \
        s_checks++;                                                            \
        if ((a_ == 0) || (b_ == 0) || (a_ != b_))                              \
        {                                                                      \
            s_failures++;                                                      \
            fprintf(stderr, "FAIL %s:%d  %s != %s\n", __FILE__, __LINE__,      \
                    #actual, #expected);                                       \
        }                                                                      \
    } while (0)

static int den_check_report(const char *suite)
{
    if (s_failures != 0)
    {
        fprintf(stderr, "%s: %d of %d checks failed\n", suite, s_failures, s_checks);
        return 1;
    }
    printf("%s: %d checks passed\n", suite, s_checks);
    return 0;
}

#endif /* DEN_CHECK_H */
