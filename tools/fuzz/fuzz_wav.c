/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * fuzz_wav.c — the WAV reader behind LLVMFuzzerTestOneInput.
 *
 * The protocol is den_decode.h's, driven from the input itself:
 *
 *   - data[0] picks the feed chunk (1, 7, 64, 512, 4096 bytes or everything
 *     remaining; its high bit means "always offer everything remaining");
 *   - the window slides by exactly *consumed, and after every feed the staged
 *     block is drained with pull until pull has nothing left;
 *   - a MORE that has already been offered the whole remaining file calls
 *     finish once, and a MORE after finish with nothing consumed is a bug;
 *   - a feed that neither consumes nor stages is a bug;
 *   - when data[1] has bit 0 set, a decoded stream is also seeked with a
 *     target from data[2..5] and fed again from the returned offset.
 *
 * Everything large is file-scope static: one den_wav is ~16 KiB and the PCM
 * scratch is 16 KiB, which is not a stack a fuzzer budgets.
 */

#include <stddef.h>
#include <stdint.h>

#include "den_fuzz_common.h"
#include "den_wav.h"

#define FUZZ_MAX_PAIRS 4096u
#define FUZZ_DRAIN_MAX 64u
#define FUZZ_TAIL_FEEDS 256u

static den_wav s_dec;
static int16_t s_out[2u * FUZZ_MAX_PAIRS];

/* Pulls until the staged block is gone. Returns the pairs handed out. */
static uint32_t drain(void)
{
    uint32_t total = 0u;
    uint32_t i;

    for (i = 0u; i < FUZZ_DRAIN_MAX; i++)
    {
        uint32_t pairs = 0u;
        int32_t got = den_wav_pull(&s_dec, s_out, FUZZ_MAX_PAIRS, &pairs);

        if (got != 1)
        {
            break;
        }
        if ((pairs == 0u) || (pairs > FUZZ_MAX_PAIRS))
        {
            den_fuzz_violation("fuzz_wav", "pull returned an impossible count");
        }
        total += pairs;
    }
    if (s_dec.has_frame != 0u)
    {
        den_fuzz_violation("fuzz_wav", "pull did not drain the staged block");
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
        int32_t st = den_wav_feed(&s_dec, data + pos, (uint32_t)window,
                                  &consumed);

        if (consumed > window)
        {
            den_fuzz_violation("fuzz_wav",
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
            den_fuzz_violation("fuzz_wav", "OK with no progress after seek");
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
    den_wav_init(&s_dec);

    for (;;)
    {
        uint32_t consumed = 0u;
        size_t remaining;
        size_t window;
        uint32_t pairs;
        int32_t st;

        if (iters++ > max_iters)
        {
            den_fuzz_spin("fuzz_wav", iters);
        }
        remaining = size - pos;
        if (remaining == 0u)
        {
            if (finished == 0)
            {
                den_wav_finish(&s_dec);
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
        st = den_wav_feed(&s_dec, data + pos, (uint32_t)window, &consumed);
        if (consumed > window)
        {
            den_fuzz_violation("fuzz_wav",
                               "feed consumed more than its window");
        }
        pos += consumed;
        pairs = drain();
        decoded += pairs;

        if (st == DEN_DEC_OK)
        {
            if ((consumed == 0u) && (pairs == 0u))
            {
                den_fuzz_violation("fuzz_wav", "OK with no progress");
            }
            continue;
        }
        if (st == DEN_DEC_MORE)
        {
            if (finished != 0)
            {
                if (consumed == 0u)
                {
                    den_fuzz_violation("fuzz_wav",
                                       "MORE after finish with no progress");
                }
                continue;
            }
            if (window == remaining)
            {
                den_wav_finish(&s_dec);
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
        den_fuzz_violation("fuzz_wav", "feed saw a staged block after drain");
    }

    if ((size >= 8u) && ((data[1] & 1u) != 0u) && (decoded > 0u))
    {
        uint32_t target = den_fuzz_le32(data + 2u);
        uint64_t offset = 0u;

        if (den_wav_seek(&s_dec, target, &offset) == DEN_WAV_OK)
        {
            feed_bounded(data, size, (size_t)offset, data[0]);
        }
    }
    return 0;
}
