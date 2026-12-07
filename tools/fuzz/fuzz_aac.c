/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * fuzz_aac.c — the AAC-LC decoder behind LLVMFuzzerTestOneInput.
 *
 * den_decode.h's protocol, driven from the input: data[0] picks the feed
 * chunk (high bit: always the whole remaining window), the window slides by
 * *consumed, every feed is followed by a full pull drain, a MORE on the whole
 * remaining file calls finish once, and a MORE after finish with nothing
 * consumed is a bug. data[1] bit 0 asks for a seek afterwards, with the
 * target from data[2..5]: den_aac_seek_reset_adts when the stream turned out
 * to be ADTS, den_aac_seek for the .m4a walk, followed by a bounded feed from
 * the returned offset.
 *
 * The decoder is ~174 KiB and the PCM scratch 16 KiB: both file-scope static.
 */

#include <stddef.h>
#include <stdint.h>

#include "den_fuzz_common.h"
#include "den_aac.h"

#define FUZZ_MAX_PAIRS 1024u
#define FUZZ_DRAIN_MAX 64u
#define FUZZ_TAIL_FEEDS 256u

static den_aac s_dec;
static int16_t s_out[2u * FUZZ_MAX_PAIRS];

/* Pulls until the staged frame is gone. Returns the pairs handed out. */
static uint32_t drain(void)
{
    uint32_t total = 0u;
    uint32_t i;

    for (i = 0u; i < FUZZ_DRAIN_MAX; i++)
    {
        uint32_t pairs = 0u;
        int32_t got = den_aac_pull(&s_dec, s_out, FUZZ_MAX_PAIRS, &pairs);

        if (got != 1)
        {
            break;
        }
        if ((pairs == 0u) || (pairs > FUZZ_MAX_PAIRS))
        {
            den_fuzz_violation("fuzz_aac",
                               "pull returned an impossible count");
        }
        total += pairs;
    }
    if (s_dec.has_frame != 0u)
    {
        den_fuzz_violation("fuzz_aac", "pull did not drain the staged frame");
    }
    return total;
}

/* A bounded feed/pull pass from `start`, for the post-seek half. */
static void feed_bounded(const uint8_t *data, size_t size, size_t start,
                         uint8_t selector)
{
    size_t pos = start;
    uint32_t guard = 0u;

    while ((pos < size) && (guard++ < FUZZ_TAIL_FEEDS))
    {
        uint32_t consumed = 0u;
        uint32_t pairs;
        size_t window = den_fuzz_window(selector, size - pos);
        int32_t st = den_aac_feed(&s_dec, data + pos, (uint32_t)window,
                                 &consumed);

        if (consumed > window)
        {
            den_fuzz_violation("fuzz_aac",
                               "feed consumed more than its window");
        }
        pos += consumed;
        pairs = drain();
        if ((st == DEN_DEC_DONE) || (st < 0))
        {
            break;
        }
        if (st == DEN_DEC_MORE)
        {
            selector = 0x80u; /* offer everything that remains next time */
        }
        else if ((st == DEN_DEC_OK) && (consumed == 0u) && (pairs == 0u))
        {
            den_fuzz_violation("fuzz_aac", "OK with no progress after seek");
        }
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    size_t pos = 0u;
    size_t max_iters;
    uint32_t iters = 0u;
    uint32_t decoded = 0u;
    int finished = 0;
    int grow = 0;
    uint8_t selector;

    if ((size == 0u) || !den_fuzz_input_fits(size))
    {
        return 0;
    }
    max_iters = DEN_FUZZ_MAX_ITERS(size);
    selector = data[0];
    den_aac_init(&s_dec);

    for (;;)
    {
        uint32_t consumed = 0u;
        size_t remaining;
        size_t window;
        uint32_t pairs;
        int32_t st;

        if (iters++ > max_iters)
        {
            den_fuzz_spin("fuzz_aac", iters);
        }
        remaining = size - pos;
        if (remaining == 0u)
        {
            if (finished == 0)
            {
                den_aac_finish(&s_dec);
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
        st = den_aac_feed(&s_dec, data + pos, (uint32_t)window, &consumed);
        if (consumed > window)
        {
            den_fuzz_violation("fuzz_aac",
                               "feed consumed more than its window");
        }
        pos += consumed;
        pairs = drain();
        decoded += pairs;

        if (st == DEN_DEC_OK)
        {
            if ((consumed == 0u) && (pairs == 0u))
            {
                den_fuzz_violation("fuzz_aac", "OK with no progress");
            }
            continue;
        }
        if (st == DEN_DEC_MORE)
        {
            if (finished != 0)
            {
                if (consumed == 0u)
                {
                    den_fuzz_violation("fuzz_aac",
                                       "MORE after finish with no progress");
                }
                continue;
            }
            if (window == remaining)
            {
                den_aac_finish(&s_dec);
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
        den_fuzz_violation("fuzz_aac", "feed saw a staged frame after drain");
    }

    if ((size >= 8u) && ((data[1] & 1u) != 0u) && (decoded > 0u))
    {
        uint32_t target = den_fuzz_le32(data + 2u);

        if (s_dec.is_adts != 0u)
        {
            if (den_aac_seek_reset_adts(&s_dec, target) == DEN_AAC_OK)
            {
                feed_bounded(data, size,
                             (size_t)(target % (uint32_t)size), data[0]);
            }
        }
        else
        {
            uint64_t offset = 0u;
            uint32_t actual = 0u;

            if (den_aac_seek(&s_dec, target, &offset, &actual) == DEN_AAC_OK)
            {
                feed_bounded(data, size, (size_t)offset, data[0]);
            }
        }
    }
    return 0;
}
