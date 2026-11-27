/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Host-side scaffolding for the storage suites. Not firmware: this file reads
 * an image file with pread() and counts every byte, which is how §14.9 gets a
 * number instead of an impression.
 */
#ifndef DEN_TEST_SUPPORT_H
#define DEN_TEST_SUPPORT_H

#include <stddef.h>
#include <stdint.h>

extern int test_failures;
extern int test_checks;

void test_check(int condition, const char *expression, const char *file,
                int line);
void test_note(const char *format, ...);
int test_finish(const char *suite);

#define CHECK(condition) test_check((condition) != 0, #condition, __FILE__, __LINE__)
#define CHECK_EQ(actual, expected)                                            \
    do {                                                                      \
        long long a_ = (long long)(actual);                                   \
        long long e_ = (long long)(expected);                                 \
        if (a_ != e_)                                                         \
            test_note("%s:%d: %s == %lld, expected %lld", __FILE__, __LINE__, \
                      #actual, a_, e_);                                       \
        test_check(a_ == e_, #actual " == " #expected, __FILE__, __LINE__);   \
    } while (0)

/* An image file, read exactly and counted. */
struct test_image_file {
    int descriptor;
    uint64_t size;
    uint64_t reads;
    uint64_t bytes;
};

int test_image_open(struct test_image_file *image, const char *path);
void test_image_close(struct test_image_file *image);

/* den_hfs_read_fn over that file. */
int test_image_read(void *context, uint64_t offset, void *buffer,
                    size_t length);

/* A fixed-size in-memory image, for the malformed cases that are easier to
 * build than to patch. */
struct test_memory_image {
    uint8_t *bytes;
    size_t size;
    uint64_t reads;
};

int test_memory_read(void *context, uint64_t offset, void *buffer,
                     size_t length);

#endif
