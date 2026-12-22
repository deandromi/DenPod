/* SPDX-License-Identifier: GPL-2.0-or-later */
/* state_media.h — a 64 MB byte array standing in for §9.5's state partition,
 * for the two firmware suites that need one.
 *
 * It is a header because two translation units in this lane each link their own
 * binary: test_prefs drives den_prefs directly, and test_app drives it through
 * the program's boot. The callbacks are the same shape as
 * tests/host/storage/test_state_log.c's, and the allocation is the suite's, not
 * the firmware's (§12.10 forbids the latter).
 *
 * `-Wno-unused-function` is already on the suite's command line, so a case that
 * does not call every helper is not a warning.
 */
#ifndef DEN_TEST_STATE_MEDIA_H
#define DEN_TEST_STATE_MEDIA_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "den_prefs.h"
#include "den_state_log.h"

struct test_state_media
{
    uint8_t *bytes;
    uint32_t size;
    uint32_t writes;
    uint32_t flushes;
    uint32_t fail_after;  /* writes to allow before fail_writes applies */
    uint32_t fail_writes; /* upcoming writes refused; UINT32_MAX for all */
    int ready;
};

static struct test_state_media tsm;

static int32_t tsm_read(void *context, uint64_t offset, void *buffer,
                        uint32_t length)
{
    struct test_state_media *m = (struct test_state_media *)context;

    if (offset > (uint64_t)m->size)
        return -1;
    if ((uint64_t)length > (uint64_t)m->size - offset)
        return -1;
    memcpy(buffer, m->bytes + offset, length);
    return 0;
}

static int32_t tsm_write(void *context, uint64_t offset, const void *data,
                         uint32_t length)
{
    struct test_state_media *m = (struct test_state_media *)context;

    if (offset > (uint64_t)m->size)
        return -1;
    if ((uint64_t)length > (uint64_t)m->size - offset)
        return -1;
    if (m->fail_after > 0u)
    {
        --m->fail_after;
    }
    else if (m->fail_writes > 0u)
    {
        if (m->fail_writes != UINT32_MAX)
        {
            --m->fail_writes;
        }
        return -1;
    }
    memcpy(m->bytes + offset, data, length);
    ++m->writes;
    return (int32_t)length;
}

static int32_t tsm_flush(void *context)
{
    struct test_state_media *m = (struct test_state_media *)context;

    ++m->flushes;
    return 0;
}

static int tsm_init(void)
{
    if (tsm.ready != 0)
        return 0;
    tsm.size = DEN_STATE_PARTITION_BYTES;
    tsm.bytes = (uint8_t *)calloc(1u, (size_t)tsm.size);
    if (tsm.bytes == NULL)
        return -1;
    tsm.ready = 1;
    return 0;
}

static void tsm_reset(void)
{
    memset(tsm.bytes, 0, tsm.size);
    tsm.writes = 0u;
    tsm.flushes = 0u;
    tsm.fail_after = 0u;
    tsm.fail_writes = 0u;
}

static struct den_state_media tsm_handle(void)
{
    struct den_state_media handle;

    handle.context = &tsm;
    handle.read = tsm_read;
    handle.write = tsm_write;
    handle.flush = tsm_flush;
    return handle;
}

/* The companion's act: format both banks, then the caller opens the store. */
static int tsm_format(void)
{
    struct den_state_media handle = tsm_handle();
    struct den_state_log log;

    tsm_reset();
    return den_state_log_format(&log, &handle) == DEN_STATE_OK ? 0 : -1;
}

#endif /* DEN_TEST_STATE_MEDIA_H */
