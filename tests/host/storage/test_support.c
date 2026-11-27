/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "test_support.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int test_failures;
int test_checks;

void test_check(int condition, const char *expression, const char *file,
                int line)
{
    ++test_checks;
    if (condition != 0)
        return;
    ++test_failures;
    fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expression);
}

void test_note(const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    vfprintf(stdout, format, arguments);
    va_end(arguments);
    fputc('\n', stdout);
}

int test_finish(const char *suite)
{
    if (test_failures == 0) {
        printf("%s: %d checks, 0 failures\n", suite, test_checks);
        return 0;
    }
    printf("%s: %d checks, %d FAILURES\n", suite, test_checks, test_failures);
    return 1;
}

int test_image_open(struct test_image_file *image, const char *path)
{
    if (image == NULL || path == NULL)
        return -1;

    memset(image, 0, sizeof(*image));
    image->descriptor = open(path, O_RDONLY);
    if (image->descriptor < 0) {
        fprintf(stderr, "cannot open %s\n", path);
        return -1;
    }

    struct stat status;
    if (fstat(image->descriptor, &status) != 0) {
        close(image->descriptor);
        image->descriptor = -1;
        return -1;
    }
    image->size = (uint64_t)status.st_size;
    return 0;
}

void test_image_close(struct test_image_file *image)
{
    if (image != NULL && image->descriptor >= 0) {
        close(image->descriptor);
        image->descriptor = -1;
    }
}

int test_image_read(void *context, uint64_t offset, void *buffer,
                    size_t length)
{
    struct test_image_file *image = context;
    if (image == NULL || image->descriptor < 0)
        return -1;
    if (offset > image->size || (uint64_t)length > image->size - offset)
        return -1;

    uint8_t *out = buffer;
    size_t done = 0;
    while (done < length) {
        ssize_t got = pread(image->descriptor, out + done, length - done,
                            (off_t)(offset + done));
        if (got <= 0)
            return -1;
        done += (size_t)got;
    }

    ++image->reads;
    image->bytes += length;
    return 0;
}

int test_memory_read(void *context, uint64_t offset, void *buffer,
                     size_t length)
{
    struct test_memory_image *image = context;
    if (image == NULL || (buffer == NULL && length != 0))
        return -1;
    if (offset > image->size || (uint64_t)length > image->size - offset)
        return -1;
    memcpy(buffer, image->bytes + offset, length);
    ++image->reads;
    return 0;
}
