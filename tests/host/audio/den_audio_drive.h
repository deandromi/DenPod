/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_audio_drive.h — the six decoders behind one contract, and the feed loop
 * that drives them. Header-only, like den_test.h: every function here is
 * `static`, the suite that includes it owns the translation unit, and nothing
 * outside tests/host/audio/ may use it.
 *
 * The six decoders agree on three verbs, a staging flag and a DONE status, and
 * disagree only in their type names. The wrappers DEFINE_OPS generates are the
 * whole of the difference; `drive` is written once so the format cases cannot
 * drift apart. A suite defines its rows in its own file:
 *
 *     DEFINE_OPS(den_flac, den_flac, DEN_FLAC_MAX_BLOCK, has_frame,
 *                DEN_FLAC_DONE);
 *
 * The feed loop starts the window at `window` bytes and grows it by that amount
 * whenever the decoder asks for more, and at the end of the file the decoder is
 * told so and offered the same window again. A sink sees each decoded unit; an
 * optional slice hook runs after every feed call and is where a chain drains its
 * ring.
 *
 * **The bound is the driver's, not the caller's.** `DEN_AUDIO_DRIVE_MAX_PAIRS`
 * is the largest single unit any of the six can stage (FLAC's 4,608-frame
 * block), the driver's block buffer is exactly that size, and a row that
 * declares a larger bound — or a pull that returns more pairs than its row
 * declared — is refused with DRIVE_BOUND rather than written past. A decoder
 * whose header grows a larger block therefore fails here, in the suite, instead
 * of in a caller's memory.
 */
#ifndef DEN_AUDIO_DRIVE_H
#define DEN_AUDIO_DRIVE_H

#include <stdint.h>

#include "den_aac.h"
#include "den_aiff.h"
#include "den_alac.h"
#include "den_decode.h"
#include "den_flac.h"
#include "den_mp3.h"
#include "den_wav.h"

/* The largest unit any decoder can stage. The block buffer below is this many
 * pairs per channel, and the guard at the top of drive refuses a row that asks
 * for more. */
#define DEN_AUDIO_DRIVE_MAX_PAIRS DEN_FLAC_MAX_BLOCK

typedef struct
{
    const char *name;
    uint32_t    max_pairs;   /* the header's declared bound on one unit */
    void      (*init)(void *decoder);
    int32_t   (*feed)(void *decoder, const uint8_t *bytes, uint32_t len,
                      uint32_t *consumed);
    void      (*finish)(void *decoder);
    int32_t   (*pull)(void *decoder, int16_t *out, uint32_t max_pairs,
                      uint32_t *pairs);
    int       (*staged)(const void *decoder);
    int32_t     done;
} decoder_ops;

#define DEFINE_OPS(tag, type, bound, staged_member, done_value)                \
    static void tag##_init_(void *d)                                           \
    {                                                                          \
        tag##_init((type *)d);                                                 \
    }                                                                          \
    static int32_t tag##_feed_(void *d, const uint8_t *b, uint32_t n,          \
                               uint32_t *c)                                    \
    {                                                                          \
        return tag##_feed((type *)d, b, n, c);                                 \
    }                                                                          \
    static void tag##_finish_(void *d)                                         \
    {                                                                          \
        tag##_finish((type *)d);                                               \
    }                                                                          \
    static int32_t tag##_pull_(void *d, int16_t *o, uint32_t m, uint32_t *p)   \
    {                                                                          \
        return tag##_pull((type *)d, o, m, p);                                 \
    }                                                                          \
    static int tag##_staged_(const void *d)                                    \
    {                                                                          \
        return ((const type *)d)->staged_member != 0u;                         \
    }                                                                          \
    static const decoder_ops OPS_##tag = {                                     \
        #tag, (bound), tag##_init_, tag##_feed_, tag##_finish_, tag##_pull_,   \
        tag##_staged_, (done_value)                                            \
    }

/* The six types are too big to put on a stack a suite can budget, so the
 * driver owns one of each behind a union and re-initialises it per track. */
typedef union
{
    den_flac flac;
    den_alac alac;
    den_wav  wav;
    den_aiff aiff;
    den_mp3  mp3;
    den_aac  aac;
} decoder_storage;

/* A sink sees each decoded unit, and may be called once per feed call whether
 * or not a unit arrived. */
typedef struct
{
    int (*frame)(void *ctx, int16_t *block, uint32_t pairs);
    int (*slice)(void *ctx);
} sink_ops;

/* Internal bug codes, below every decoder's own refusal. */
#define DRIVE_SPIN   (-100)
#define DRIVE_PULL   (-101)
#define DRIVE_BOUND  (-102)
#define DRIVE_SINK   (-103)
#define DRIVE_DRAIN  (-104)
#define DRIVE_FINISH (-105)
#define DRIVE_GUARD  (-106)
#define DRIVE_LEN    (-107)

static int32_t drive(const decoder_ops *ops, const uint8_t *file, uint32_t len,
                     uint32_t window, const sink_ops *sink, void *ctx,
                     uint32_t *feed_calls, uint32_t *max_feed_pairs)
{
    static decoder_storage s_decoder;
    static int16_t s_block[2u * DEN_AUDIO_DRIVE_MAX_PAIRS];
    uint32_t w_start = 0u;
    uint32_t w_len = (window < len) ? window : len;
    uint32_t called_finish = 0u;
    uint32_t guard = 0u;
    int32_t status = ops->done;

    if (ops->max_pairs > DEN_AUDIO_DRIVE_MAX_PAIRS)
    {
        return DRIVE_BOUND;
    }
    ops->init(&s_decoder);

    for (;;)
    {
        uint32_t consumed = 0u;
        uint32_t call_pairs = 0u;
        int32_t st;

        if (guard++ > 4000000u)
        {
            return DRIVE_GUARD;
        }

        if (w_len == 0u)
        {
            if (w_start >= len)
            {
                if (called_finish == 0u)
                {
                    ops->finish(&s_decoder);
                    called_finish = 1u;
                    continue;
                }
                status = ops->done;
                break;
            }
            w_len = (window < (len - w_start)) ? window : (len - w_start);
            continue;
        }

        st = ops->feed(&s_decoder, file + w_start, w_len, &consumed);
        if (consumed > w_len)
        {
            return DRIVE_LEN;
        }
        if (feed_calls != 0)
        {
            (*feed_calls)++;
        }
        w_start += consumed;
        w_len -= consumed;

        while (ops->staged(&s_decoder) != 0)
        {
            uint32_t pairs = 0u;

            if (ops->pull(&s_decoder, s_block, ops->max_pairs, &pairs) != 1)
            {
                return DRIVE_PULL;
            }
            if (pairs > ops->max_pairs)
            {
                return DRIVE_BOUND;
            }
            if (sink->frame(ctx, s_block, pairs) == 0)
            {
                return DRIVE_SINK;
            }
            call_pairs += pairs;
        }

        if ((max_feed_pairs != 0) && (call_pairs > *max_feed_pairs))
        {
            *max_feed_pairs = call_pairs;
        }
        if ((sink->slice != 0) && (sink->slice(ctx) == 0))
        {
            return DRIVE_DRAIN;
        }

        if (st == ops->done)
        {
            status = ops->done;
            break;
        }
        if (st == DEN_DEC_MORE)
        {
            if (called_finish != 0u)
            {
                return DRIVE_FINISH;
            }
            if ((w_start + w_len) >= len)
            {
                ops->finish(&s_decoder);
                called_finish = 1u;
                continue;
            }
            w_len += window;
            if ((w_start + w_len) > len)
            {
                w_len = len - w_start;
            }
            continue;
        }
        if (st == DEN_DEC_OK)
        {
            if ((consumed == 0u) && (call_pairs == 0u))
            {
                return DRIVE_SPIN;
            }
            continue;
        }
        return st; /* a named refusal, reported as itself */
    }
    return status;
}

#endif /* DEN_AUDIO_DRIVE_H */
