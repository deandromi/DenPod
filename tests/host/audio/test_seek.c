/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "den_test.h"

#include "den_audio_drive.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define SEEK_MAX_FILE (1024u * 1024u)
#define SEEK_MAX_PAIRS 60000u

DEFINE_OPS(den_flac, den_flac, DEN_FLAC_MAX_BLOCK, has_frame, DEN_FLAC_DONE);
DEFINE_OPS(den_alac, den_alac, DEN_ALAC_MAX_BLOCK, has_frame, DEN_ALAC_DONE);
DEFINE_OPS(den_wav, den_wav, DEN_WAV_MAX_BLOCK, has_frame, DEN_WAV_DONE);
DEFINE_OPS(den_aiff, den_aiff, DEN_AIFF_MAX_BLOCK, has_frame, DEN_AIFF_DONE);
DEFINE_OPS(den_mp3, den_mp3, DEN_MP3_MAX_SAMPLES, has_frame, DEN_MP3_DONE);
DEFINE_OPS(den_aac, den_aac, DEN_AAC_MAX_SAMPLES, has_frame, DEN_AAC_DONE);

static uint8_t s_file[SEEK_MAX_FILE];
static int16_t s_ref_pcm[2u * SEEK_MAX_PAIRS];
static int16_t s_seek_pcm[2u * SEEK_MAX_PAIRS];
static decoder_storage s_dec;

typedef struct
{
    int16_t *dst;
    uint32_t cap_pairs;
    uint32_t pairs;
} pcm_sink;

static int sink_append(void *ctx, int16_t *block, uint32_t pairs)
{
    pcm_sink *s = (pcm_sink *)ctx;

    if ((s->pairs + pairs) > s->cap_pairs)
    {
        return 0;
    }
    memcpy(&s->dst[2u * s->pairs], block, pairs * 2u * sizeof(int16_t));
    s->pairs += pairs;
    return 1;
}

static int load_corpus_file(const char *path, uint32_t *len_out)
{
    FILE *fp = fopen(path, "rb");
    size_t got;

    if (fp == 0)
    {
        return 0;
    }
    got = fread(s_file, 1, sizeof(s_file), fp);
    fclose(fp);
    if (got == 0u)
    {
        return 0;
    }
    *len_out = (uint32_t)got;
    return 1;
}

static int32_t feed_until_ready(const decoder_ops *ops, void *dec,
                                const uint8_t *file, uint32_t len,
                                uint64_t *pos_io, uint32_t *finished_io)
{
    uint32_t win = 4096u;
    uint32_t guard = 0u;

    while (guard++ < 200000u)
    {
        uint32_t avail;
        uint32_t take;
        uint32_t consumed = 0u;
        int32_t st;

        avail = len - (uint32_t)(*pos_io);
        take = (win < avail) ? win : avail;
        if ((take == 0u) && (*finished_io == 0u))
        {
            ops->finish(dec);
            *finished_io = 1u;
        }
        st = ops->feed(dec, file + (uint32_t)(*pos_io), take, &consumed);
        *pos_io += consumed;
        if (ops->staged(dec) != 0)
        {
            return 1;
        }
        if (st == ops->done)
        {
            return 0;
        }
        if (st == DEN_DEC_MORE)
        {
            if ((*pos_io + take) >= len)
            {
                ops->finish(dec);
                *finished_io = 1u;
            }
            win += 4096u;
            continue;
        }
        if (st < 0)
        {
            return st;
        }
        win = 4096u;
    }
    return -999;
}

static uint32_t drain_after_seek(const decoder_ops *ops, void *dec,
                                 const uint8_t *file, uint32_t len,
                                 uint64_t start_offset, int16_t *out,
                                 uint32_t cap_pairs)
{
    uint64_t pos = start_offset;
    uint32_t fin = 0u;
    uint32_t total = 0u;
    uint32_t guard = 0u;

    while (guard++ < 200000u)
    {
        int32_t ready = feed_until_ready(ops, dec, file, len, &pos, &fin);
        if (ready == 0)
        {
            break;
        }
        if (ready < 0)
        {
            return 0xFFFFFFFFu;
        }
        while (ops->staged(dec) != 0)
        {
            uint32_t pulled = 0u;
            if (ops->pull(dec, &out[2u * total], cap_pairs - total, &pulled) != 1)
            {
                return 0xFFFFFFFFu;
            }
            total += pulled;
        }
    }
    return total;
}

static int case_wav_seek_exact(void)
{
    uint32_t len = 0u;
    pcm_sink full = { s_ref_pcm, SEEK_MAX_PAIRS, 0u };
    sink_ops sink = { sink_append, 0 };
    uint64_t pos = 0u;
    uint32_t fin = 0u;
    uint64_t seek_off = 0u;
    uint32_t target;
    uint32_t got;

    CHECK(load_corpus_file("build/audio/wav_corpus/pad_and_list.wav", &len));
    CHECK_EQ(drive(&OPS_den_wav, s_file, len, 4096u, &sink, &full, 0, 0),
             DEN_WAV_DONE);
    CHECK(full.pairs > 4000u);

    den_wav_init(&s_dec.wav);
    CHECK(feed_until_ready(&OPS_den_wav, &s_dec.wav, s_file, len, &pos, &fin) == 1);

    /* Seek to middle, then back to 0, verify bit-exact PCM both times. */
    target = full.pairs / 2u + 17u;
    CHECK_EQ(den_wav_seek(&s_dec.wav, target, &seek_off), DEN_WAV_OK);
    got = drain_after_seek(&OPS_den_wav, &s_dec.wav, s_file, len, seek_off,
                           s_seek_pcm, SEEK_MAX_PAIRS);
    CHECK_EQ(got, full.pairs - target);
    CHECK(memcmp(s_seek_pcm, &s_ref_pcm[2u * target], got * 4u) == 0);

    CHECK_EQ(den_wav_seek(&s_dec.wav, 0u, &seek_off), DEN_WAV_OK);
    got = drain_after_seek(&OPS_den_wav, &s_dec.wav, s_file, len, seek_off,
                           s_seek_pcm, SEEK_MAX_PAIRS);
    CHECK_EQ(got, full.pairs);
    CHECK(memcmp(s_seek_pcm, s_ref_pcm, full.pairs * 4u) == 0);
    return 0;
}

static int case_aiff_seek_exact(void)
{
    uint32_t len = 0u;
    pcm_sink full = { s_ref_pcm, SEEK_MAX_PAIRS, 0u };
    sink_ops sink = { sink_append, 0 };
    uint64_t pos = 0u;
    uint32_t fin = 0u;
    uint64_t seek_off = 0u;
    uint32_t target;
    uint32_t got;

    CHECK(load_corpus_file("build/audio/aiff_corpus/ssnd_offset.aiff", &len));
    CHECK_EQ(drive(&OPS_den_aiff, s_file, len, 4096u, &sink, &full, 0, 0),
             DEN_AIFF_DONE);
    CHECK(full.pairs > 4000u);

    den_aiff_init(&s_dec.aiff);
    CHECK(feed_until_ready(&OPS_den_aiff, &s_dec.aiff, s_file, len, &pos, &fin) == 1);

    target = full.pairs / 2u + 17u;
    CHECK_EQ(den_aiff_seek(&s_dec.aiff, target, &seek_off), DEN_AIFF_OK);
    got = drain_after_seek(&OPS_den_aiff, &s_dec.aiff, s_file, len, seek_off,
                           s_seek_pcm, SEEK_MAX_PAIRS);
    CHECK_EQ(got, full.pairs - target);
    CHECK(memcmp(s_seek_pcm, &s_ref_pcm[2u * target], got * 4u) == 0);
    return 0;
}

static int case_alac_seek_exact(void)
{
    uint32_t len = 0u;
    pcm_sink full = { s_ref_pcm, SEEK_MAX_PAIRS, 0u };
    sink_ops sink = { sink_append, 0 };
    uint64_t pos = 0u;
    uint32_t fin = 0u;
    uint64_t seek_off = 0u;
    uint32_t actual = 0u;
    uint32_t target;
    uint32_t got;

    CHECK(load_corpus_file("build/audio/alac_corpus/tone_stereo.m4a", &len));
    CHECK_EQ(drive(&OPS_den_alac, s_file, len, 4096u, &sink, &full, 0, 0),
             DEN_ALAC_DONE);
    CHECK(full.pairs > 10000u);

    den_alac_init(&s_dec.alac);
    CHECK(feed_until_ready(&OPS_den_alac, &s_dec.alac, s_file, len, &pos, &fin) == 1);

    target = full.pairs / 2u;
    CHECK_EQ(den_alac_seek(&s_dec.alac, target, &seek_off, &actual), DEN_ALAC_OK);
    CHECK(actual <= target);
    got = drain_after_seek(&OPS_den_alac, &s_dec.alac, s_file, len, seek_off,
                           s_seek_pcm, SEEK_MAX_PAIRS);
    CHECK_EQ(got, full.pairs - actual);
    CHECK(memcmp(s_seek_pcm, &s_ref_pcm[2u * actual], got * 4u) == 0);

    CHECK_EQ(den_alac_seek(&s_dec.alac, 0u, &seek_off, &actual), DEN_ALAC_OK);
    CHECK_EQ(actual, 0u);
    got = drain_after_seek(&OPS_den_alac, &s_dec.alac, s_file, len, seek_off,
                           s_seek_pcm, SEEK_MAX_PAIRS);
    CHECK_EQ(got, full.pairs);
    CHECK(memcmp(s_seek_pcm, s_ref_pcm, full.pairs * 4u) == 0);
    return 0;
}

static int case_flac_seek_exact(void)
{
    uint32_t len = 0u;
    pcm_sink full = { s_ref_pcm, SEEK_MAX_PAIRS, 0u };
    sink_ops sink = { sink_append, 0 };
    uint64_t pos = 0u;
    uint32_t fin = 0u;
    uint64_t mid_off;
    uint32_t got;
    uint32_t pulled = 0u;

    CHECK(load_corpus_file("build/audio/flac_corpus/tone_mid_side.flac", &len));
    CHECK_EQ(drive(&OPS_den_flac, s_file, len, 4096u, &sink, &full, 0, 0),
             DEN_FLAC_DONE);
    CHECK(full.pairs > 8000u);

    den_flac_init(&s_dec.flac);
    CHECK(feed_until_ready(&OPS_den_flac, &s_dec.flac, s_file, len, &pos, &fin) == 1);
    CHECK(s_dec.flac.first_frame_offset > 4u);

    /* Mid-stream seek via frame resync from arbitrary file offset inside audio data. */
    mid_off = s_dec.flac.first_frame_offset +
              ((len - s_dec.flac.first_frame_offset) / 2u);
    CHECK_EQ(den_flac_seek_reset(&s_dec.flac), DEN_FLAC_OK);
    pos = mid_off;
    fin = 0u;
    CHECK(feed_until_ready(&OPS_den_flac, &s_dec.flac, s_file, len, &pos, &fin) == 1);
    CHECK(s_dec.flac.frame_first_sample > 0u);
    CHECK(s_dec.flac.frame_first_sample < full.pairs);
    CHECK_EQ(OPS_den_flac.pull(&s_dec.flac, s_seek_pcm, SEEK_MAX_PAIRS, &pulled), 1);
    CHECK(memcmp(s_seek_pcm, &s_ref_pcm[2u * s_dec.flac.frame_first_sample],
                 pulled * 4u) == 0);

    /* Seek back to start of audio frames: full bit-exact stream. */
    CHECK_EQ(den_flac_seek_reset(&s_dec.flac), DEN_FLAC_OK);
    got = drain_after_seek(&OPS_den_flac, &s_dec.flac, s_file, len,
                           s_dec.flac.first_frame_offset,
                           s_seek_pcm, SEEK_MAX_PAIRS);
    CHECK_EQ(got, full.pairs);
    CHECK(memcmp(s_seek_pcm, s_ref_pcm, full.pairs * 4u) == 0);
    return 0;
}

static int case_aac_seek_m4a_and_adts(void)
{
    uint32_t len = 0u;
    pcm_sink full = { s_ref_pcm, SEEK_MAX_PAIRS, 0u };
    sink_ops sink = { sink_append, 0 };
    uint64_t pos = 0u;
    uint32_t fin = 0u;
    uint64_t seek_off = 0u;
    uint32_t actual = 0u;
    uint32_t target;
    uint32_t got;
    uint32_t skip;

    /* 1. M4A AAC-LC seek + overlap preroll exact match after 1-frame settle. */
    CHECK(load_corpus_file("build/audio/aac_corpus/m4a_stereo_44_128.m4a", &len));
    CHECK_EQ(drive(&OPS_den_aac, s_file, len, 4096u, &sink, &full, 0, 0),
             DEN_AAC_DONE);
    CHECK(full.pairs > 12000u);

    den_aac_init(&s_dec.aac);
    CHECK(feed_until_ready(&OPS_den_aac, &s_dec.aac, s_file, len, &pos, &fin) == 1);

    target = full.pairs / 2u + 333u;
    CHECK_EQ(den_aac_seek(&s_dec.aac, target, &seek_off, &actual), DEN_AAC_OK);
    CHECK_EQ(actual, target);
    got = drain_after_seek(&OPS_den_aac, &s_dec.aac, s_file, len, seek_off,
                           s_seek_pcm, SEEK_MAX_PAIRS);
    CHECK_EQ(got, full.pairs - target);
    /* Preroll packet warmed up MDCT overlap, so sample comparison matches from byte 0. */
    CHECK(memcmp(s_seek_pcm, &s_ref_pcm[2u * target], got * 4u) == 0);

    /* 2. Raw ADTS reset & resume cleanly. */
    CHECK(load_corpus_file("build/audio/aac_corpus/adts_stereo_44_128.aac", &len));
    den_aac_init(&s_dec.aac);
    pos = 0u;
    fin = 0u;
    CHECK(feed_until_ready(&OPS_den_aac, &s_dec.aac, s_file, len, &pos, &fin) == 1);
    CHECK_EQ(den_aac_seek_reset_adts(&s_dec.aac, 4096u), DEN_AAC_OK);
    got = drain_after_seek(&OPS_den_aac, &s_dec.aac, s_file, len, len / 2u,
                           s_seek_pcm, SEEK_MAX_PAIRS);
    skip = (s_dec.aac.bad_frames <= 1u) ? 1u : 0u;
    CHECK(skip == 1u);
    CHECK(got > 2000u);
    return 0;
}

static int case_mp3_seek_restart_and_mid(void)
{
    uint32_t len = 0u;
    pcm_sink full = { s_ref_pcm, SEEK_MAX_PAIRS, 0u };
    sink_ops sink = { sink_append, 0 };
    uint64_t pos = 0u;
    uint32_t fin = 0u;
    uint32_t got;

    CHECK(load_corpus_file("build/audio/mp3_corpus/vbr_v4_stereo.mp3", &len));
    CHECK_EQ(drive(&OPS_den_mp3, s_file, len, 4096u, &sink, &full, 0, 0),
             DEN_MP3_DONE);
    CHECK(full.pairs > 12000u);

    den_mp3_init(&s_dec.mp3);
    CHECK(feed_until_ready(&OPS_den_mp3, &s_dec.mp3, s_file, len, &pos, &fin) == 1);
    CHECK(s_dec.mp3.audio_start_offset > 0u);

    /* Restart from sample 0 at audio_start_offset reproduces exact decoded audio. */
    CHECK_EQ(den_mp3_seek_reset(&s_dec.mp3, 0u), DEN_MP3_OK);
    got = drain_after_seek(&OPS_den_mp3, &s_dec.mp3, s_file, len,
                           s_dec.mp3.audio_start_offset,
                           s_seek_pcm, SEEK_MAX_PAIRS);
    CHECK_EQ(got, full.pairs);
    CHECK(memcmp(s_seek_pcm, s_ref_pcm, got * 4u) == 0);

    /* Mid-stream resync seek produces clean frames (at most 3 reservoir
     * warm-up frames skipped when jumping mid-stream without preroll). */
    CHECK_EQ(den_mp3_seek_reset(&s_dec.mp3, full.pairs / 2u), DEN_MP3_OK);
    got = drain_after_seek(&OPS_den_mp3, &s_dec.mp3, s_file, len,
                           s_dec.mp3.audio_start_offset +
                               ((len - s_dec.mp3.audio_start_offset) / 2u),
                           s_seek_pcm, SEEK_MAX_PAIRS);
    CHECK(got > 2000u);
    CHECK(s_dec.mp3.bad_frames <= 3u);
    return 0;
}

static const struct den_test_case cases[] = {
    { "wav_seek_exact",          case_wav_seek_exact          },
    { "aiff_seek_exact",         case_aiff_seek_exact         },
    { "alac_seek_exact",         case_alac_seek_exact         },
    { "flac_seek_exact",         case_flac_seek_exact         },
    { "aac_seek_m4a_and_adts",   case_aac_seek_m4a_and_adts   },
    { "mp3_seek_restart_and_mid", case_mp3_seek_restart_and_mid },
};

int main(void)
{
    return den_test_run("audio seek", cases, (int)(sizeof(cases) / sizeof(cases[0])));
}
