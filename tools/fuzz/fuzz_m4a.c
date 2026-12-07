/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * fuzz_m4a.c — the MPEG-4 audio container walk behind LLVMFuzzerTestOneInput.
 *
 * The target is den_m4a_probe plus den_m4a's own feed loop. There is no pull:
 * a packet is staged in the struct and the next feed clears it, so a feed that
 * consumed nothing but left packet_ready set is progress, and one that did
 * neither is a bug.
 *
 * data[0] picks the feed chunk (high bit: always the whole remaining window),
 * the window slides by *consumed, a MORE on the whole remaining file calls
 * finish once, and a MORE after finish with nothing consumed is a bug.
 * data[1] bit 0 asks for den_m4a_seek_packet afterwards, with the target from
 * data[2..5], followed by a bounded feed from the returned offset.
 *
 * The walk is ~160 KiB: file-scope static.
 */

#include <stddef.h>
#include <stdint.h>

#include "den_fuzz_common.h"
#include "den_m4a.h"

#define FUZZ_TAIL_FEEDS 256u

static den_m4a s_dec;

/* A bounded feed pass from `start`, for the post-seek half. */
static void feed_bounded(const uint8_t *data, size_t size, size_t start,
                         uint8_t selector)
{
    size_t pos = start;
    uint32_t guard = 0u;

    while ((pos < size) && (guard++ < FUZZ_TAIL_FEEDS))
    {
        uint32_t consumed = 0u;
        size_t window = den_fuzz_window(selector, size - pos);
        int32_t st = den_m4a_feed(&s_dec, data + pos, (uint32_t)window,
                                  &consumed);

        if (consumed > window)
        {
            den_fuzz_violation("fuzz_m4a",
                               "feed consumed more than its window");
        }
        pos += consumed;
        if ((st == DEN_DEC_DONE) || (st < 0))
        {
            break;
        }
        if (st == DEN_DEC_MORE)
        {
            selector = 0x80u; /* offer everything that remains next time */
        }
        else if ((st == DEN_DEC_OK) && (consumed == 0u) &&
                 (s_dec.packet_ready == 0u))
        {
            den_fuzz_violation("fuzz_m4a", "OK with no progress after seek");
        }
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    size_t pos = 0u;
    size_t max_iters;
    uint32_t iters = 0u;
    int finished = 0;
    int grow = 0;
    uint8_t selector;

    if ((size == 0u) || !den_fuzz_input_fits(size))
    {
        return 0;
    }
    max_iters = DEN_FUZZ_MAX_ITERS(size);
    selector = data[0];
    (void)den_m4a_probe(data, (uint32_t)size);
    den_m4a_init(&s_dec);

    for (;;)
    {
        uint32_t consumed = 0u;
        size_t remaining;
        size_t window;
        int32_t st;

        if (iters++ > max_iters)
        {
            den_fuzz_spin("fuzz_m4a", iters);
        }
        remaining = size - pos;
        if (remaining == 0u)
        {
            if (finished == 0)
            {
                den_m4a_finish(&s_dec);
                finished = 1;
                continue;
            }
            break;
        }
        window = (grow != 0) ? remaining
                            : den_fuzz_window(selector, remaining);
        if (finished != 0)
        {
            window = remaining; /* after finish, judge the whole window */
        }
        st = den_m4a_feed(&s_dec, data + pos, (uint32_t)window, &consumed);
        if (consumed > window)
        {
            den_fuzz_violation("fuzz_m4a",
                               "feed consumed more than its window");
        }
        pos += consumed;

        if (st == DEN_DEC_OK)
        {
            if ((consumed == 0u) && (s_dec.packet_ready == 0u))
            {
                den_fuzz_violation("fuzz_m4a", "OK with no progress");
            }
            continue;
        }
        if (st == DEN_DEC_MORE)
        {
            if (finished != 0)
            {
                if (consumed == 0u)
                {
                    den_fuzz_violation("fuzz_m4a",
                                       "MORE after finish with no progress");
                }
                continue;
            }
            if (window == remaining)
            {
                den_m4a_finish(&s_dec);
                finished = 1;
            }
            grow = 1;
            continue;
        }
        if (st == DEN_DEC_DONE)
        {
            break;
        }
        if (st < 0)
        {
            break; /* a named refusal: the stream is out of scope */
        }
        den_fuzz_violation("fuzz_m4a", "feed reported an unknown status");
    }

    if ((size >= 8u) && ((data[1] & 1u) != 0u))
    {
        uint32_t target = den_fuzz_le32(data + 2u);
        uint64_t offset = 0u;

        if (den_m4a_seek_packet(&s_dec, target, &offset) == DEN_M4A_OK)
        {
            feed_bounded(data, size, (size_t)offset, data[0]);
        }
    }
    return 0;
}
